#include "World/Core/WorldContext.h"
#include "World/Level/Authoring/LevelPackage.h"
#ifdef _MSC_VER
#include <crtdbg.h>
#endif
#include "World/Renderer/CSM.h"
#include "World/Renderer/GIProbeSolver.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/WUI/WuiLocalization.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace World;

static void Check(bool condition, const char* expr, int line)
{
	if (!condition)
		throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expr);
}
#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

static void TestCSMSplitsCalculation()
{
	float splits[4] = { 0.0f };
	CSM::CalculateSplits(0.1f, 200.0f, 0.85f, 4, splits);

	CHECK(splits[0] > 0.1f);
	CHECK(splits[1] > splits[0]);
	CHECK(splits[2] > splits[1]);
	CHECK(splits[3] > splits[2]);
	CHECK(std::abs(splits[3] - 200.0f) < 1e-3f);

	std::cout << "[PASS] TestCSMSplitsCalculation (Splits: "
		<< splits[0] << ", " << splits[1] << ", " << splits[2] << ", " << splits[3] << ")\n";
}

static void TestCSMCascadeMatrices()
{
	CSMConfig config;
	config.CascadeCount = 4;
	config.MaxShadowDistance = 200.0f;
	config.SplitLambda = 0.85f;
	config.ShadowResolution = 2048;

	glm::mat4 camTransform(1.0f);
	glm::vec3 lightDir(0.5f, -1.0f, 0.3f);

	std::array<CSMCascade, kMaxShadowCascades> cascades;
	CSM::BuildCascades(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, camTransform, lightDir, config, cascades);

	for (int i = 0; i < 4; ++i)
	{
		CHECK(cascades[i].SplitDistance > 0.0f);
		CHECK(cascades[i].FrustumSphere.w > 0.0f);
		CHECK(cascades[i].ViewProjection[0][0] != 0.0f);
		CHECK(cascades[i].ViewProjection[1][1] != 0.0f);
		CHECK(cascades[i].ViewProjection[2][2] != 0.0f);
	}

	std::cout << "[PASS] TestCSMCascadeMatrices\n";
}

static void TestLightRigSpotLightPackaging()
{
	std::vector<DirectionalLightData> dirLights = {
		{ { 1.0f, 1.0f, 1.0f }, 1.0f, { 0.0f, -1.0f, 0.0f }, true }
	};
	std::vector<PointLightData> pointLights = {
		{ { 1.0f, 0.5f, 0.2f }, 2.0f, { 10.0f, 5.0f, 10.0f }, 15.0f }
	};
	std::vector<SpotLightData> spotLights = {
		{ { 0.2f, 0.8f, 1.0f }, 3.0f, { 0.0f, 10.0f, 0.0f }, 25.0f, { 0.0f, -1.0f, 0.0f }, 30.0f, 45.0f, false }
	};

	LightRig rig = Renderer3D::BuildLightRig(dirLights, pointLights, spotLights, nullptr, true);

	CHECK(rig.DirectionalLights == 1);
	CHECK(rig.PointLights == 1);
	CHECK(rig.SpotLights == 1);
	CHECK(rig.TotalLights == 3);
	CHECK(rig.ShadowCaster);

	CHECK(rig.Uniforms.LightCounts.x == 1);
	CHECK(rig.Uniforms.LightCounts.y == 1);
	CHECK(rig.Uniforms.LightCounts.w == 1);

	const auto& spotGpu = rig.Uniforms.Lights[2];
	CHECK(spotGpu.PositionType.w == 2.0f);
	CHECK(spotGpu.DirectionRange.w == 25.0f); // Range
	CHECK(std::abs(spotGpu.SpotAngles.x - std::cos(glm::radians(30.0f))) < 1e-4f);
	CHECK(std::abs(spotGpu.SpotAngles.y - std::cos(glm::radians(45.0f))) < 1e-4f);

	std::cout << "[PASS] TestLightRigSpotLightPackaging\n";
}

static void TestSpotLightAndGIProbeComponentLayout()
{
	SpotLight3DComponent comp;
	CHECK(sizeof(comp) == 32);
	CHECK(comp.InnerConeAngle == 30.0f);
	CHECK(comp.OuterConeAngle == 45.0f);
	CHECK(comp.Range == 20.0f);

	GIProbeVolumeComponent giComp;
	CHECK(sizeof(giComp) == 48);
	CHECK(std::is_trivially_copyable_v<GIProbeVolumeComponent>);
	CHECK(giComp.IsEnabled());
	CHECK(giComp.ShowProbesGizmo());
	CHECK(giComp.AutoSyncWeather());
	giComp.SetEnabled(false);
	CHECK(!giComp.IsEnabled());
	giComp.SetEnabled(true);
	CHECK(giComp.IsEnabled());

	std::cout << "[PASS] TestSpotLightAndGIProbeComponentLayout\n";
}

static void TestGIProbeVolumeScaleCoherenceAndOBBFalloff()
{
	// Local Extents = (10, 5, 8), Entity Transform Scale = (2.0, 3.0, 1.5), rotated 45 deg around Y
	const glm::vec3 localExtents(10.0f, 5.0f, 8.0f);
	const glm::vec3 entityScale(2.0f, 3.0f, 1.5f);
	const float yawRad = glm::radians(45.0f);
	const glm::mat3 rot = glm::mat3(glm::rotate(glm::mat4(1.0f), yawRad, glm::vec3(0.0f, 1.0f, 0.0f)));

	GIProbeVolumeData vol;
	vol.Center = glm::vec3(15.0f, 8.0f, -10.0f);
	vol.WorldHalfExtents = localExtents * entityScale; // (20, 15, 12)
	vol.Rotation = rot;
	vol.BlendDistance = 6.0f;
	vol.SkyBounceTint = glm::vec3(0.85f, 0.95f, 1.0f);
	vol.GroundBounceColor = glm::vec3(0.90f, 0.20f, 0.10f);
	vol.BounceIntensity = 2.0f;
	vol.Enabled = true;

	// A point at local (16, 0, 0) along rotated X axis is outside unscaled 10m but inside scaled 20m
	const glm::vec3 axisX = rot[0];
	const glm::vec3 pointInsideScaled = vol.Center + axisX * 16.0f;
	const float wInside = Renderer3D::ComputeGIProbeVolumeWeight(vol, pointInsideScaled);
	CHECK(std::abs(wInside - 1.0f) < 1e-5f);

	// Monotonic smooth Hermite falloff across BlendDistance [20m .. 26m]
	const float wBoundary = Renderer3D::ComputeGIProbeVolumeWeight(vol, vol.Center + axisX * 20.0f);
	const float wBand1 = Renderer3D::ComputeGIProbeVolumeWeight(vol, vol.Center + axisX * 21.5f);
	const float wBandMid = Renderer3D::ComputeGIProbeVolumeWeight(vol, vol.Center + axisX * 23.0f);
	const float wBand2 = Renderer3D::ComputeGIProbeVolumeWeight(vol, vol.Center + axisX * 24.5f);
	const float wOutside = Renderer3D::ComputeGIProbeVolumeWeight(vol, vol.Center + axisX * 26.1f);

	CHECK(std::abs(wBoundary - 1.0f) < 1e-5f);
	CHECK(wBand1 < wBoundary && wBand1 > wBandMid);
	CHECK(std::abs(wBandMid - 0.5f) < 1e-3f);
	CHECK(wBand2 < wBandMid && wBand2 > 0.0f);
	CHECK(std::abs(wOutside) < 1e-5f);

	std::cout << "[PASS] TestGIProbeVolumeScaleCoherenceAndOBBFalloff\n";
}

static void TestGIShadowedColorBleedingAndGGXPBRInvariants()
{
	std::vector<DirectionalLightData> dirLights = {
		{ { 1.0f, 0.96f, 0.90f }, 2.2f, { 0.0f, -1.0f, 0.0f }, true }
	};
	AmbientLightData ambient { { 0.20f, 0.25f, 0.35f }, 0.30f };
	LightRig rig = Renderer3D::BuildLightRig(dirLights, {}, {}, &ambient, true);

	GIProbeVolumeData warmBrickVolume;
	warmBrickVolume.Center = glm::vec3(0.0f, 5.0f, 0.0f);
	warmBrickVolume.WorldHalfExtents = glm::vec3(25.0f, 10.0f, 25.0f);
	warmBrickVolume.BlendDistance = 5.0f;
	warmBrickVolume.SkyBounceTint = glm::vec3(0.30f, 0.45f, 0.85f);
	warmBrickVolume.GroundBounceColor = glm::vec3(0.95f, 0.18f, 0.08f);
	warmBrickVolume.BounceIntensity = 1.8f;
	warmBrickVolume.Enabled = true;
	warmBrickVolume.AutoSyncWeather = false;

	Renderer3D::ConfigureGlobalIllumination(
		rig,
		glm::vec3(0.0f, 4.0f, 8.0f),
		0.55f,
		glm::vec3(0.20f, 0.38f, 0.78f),
		glm::vec3(0.45f, 0.58f, 0.82f),
		glm::vec3(0.18f, 0.16f, 0.14f),
		{ warmBrickVolume },
		1.0f,
		1.0f);

	// 1. Shadowed downward surface (shadowVisibility = 0.0, N = (0, -1, 0)) must receive warm red ground bounce
	const glm::vec3 downwardNormal(0.0f, -1.0f, 0.0f);
	const glm::vec3 upwardNormal(0.0f, 1.0f, 0.0f);
	const glm::vec3 probeCenter(0.0f, 3.0f, 0.0f);

	const glm::vec3 irrDown = Renderer3D::EvaluateGIIrradianceAt(rig.Uniforms, probeCenter, downwardNormal);
	const glm::vec3 irrUp = Renderer3D::EvaluateGIIrradianceAt(rig.Uniforms, probeCenter, upwardNormal);
	CHECK(irrDown.r > irrDown.g && irrDown.g > irrDown.b); // Warm ground bounce dominates downward normal
	CHECK(irrUp.b > irrUp.r);                             // Cool sky bounce dominates upward normal

	const glm::vec3 shadowedSurface = Renderer3D::EvaluatePBRSurfaceLighting(
		rig.Uniforms, probeCenter, downwardNormal, glm::vec3(0.8f), 0.0f, 0.6f, /*shadowVisibility*/ 0.0f, 1.0f);
	CHECK(shadowedSurface.r > 0.05f && shadowedSurface.r > shadowedSurface.b);

	// 2. Camera view-direction specular invariant: moving real camera position changes GGX specular peak
	rig.Uniforms.SkyIrradianceSH[2].w = 0.0f; // raw linear energy comparison without tonemap saturation
	rig.Uniforms.CameraPositionAO = glm::vec4(0.0f, 10.0f, 0.0f, 0.5f); // Directly above surface (aligned with sun reflection)
	const glm::vec3 litAlignedCam = Renderer3D::EvaluatePBRSurfaceLighting(
		rig.Uniforms, glm::vec3(0.0f), upwardNormal, glm::vec3(0.8f), 0.9f, 0.15f, 1.0f, 1.0f);

	rig.Uniforms.CameraPositionAO = glm::vec4(25.0f, 1.0f, 0.0f, 0.5f); // Grazing off-axis camera
	const glm::vec3 litOffAxisCam = Renderer3D::EvaluatePBRSurfaceLighting(
		rig.Uniforms, glm::vec3(0.0f), upwardNormal, glm::vec3(0.8f), 0.9f, 0.15f, 1.0f, 1.0f);

	CHECK(litAlignedCam.r > litOffAxisCam.r * 1.5f);

	std::cout << "[PASS] TestGIShadowedColorBleedingAndGGXPBRInvariants\n";
}

static void TestRealLevelAssetGIIntegration()
{
	WorldContext context;
	Ref<Scene> scene;
	const std::filesystem::path levelPath = std::filesystem::path("E:/WorldEngine/templates/project-example/assets/scenes/LightingTest.wlevel");
	if (std::filesystem::exists(levelPath))
	{
		Level::LevelPackage pkg;
		std::string err;
		const bool loaded = pkg.Load(levelPath, &err);
		CHECK(loaded);
		scene = pkg.Instantiate(context);
		CHECK(scene != nullptr);
	}
	else
	{
		scene = CreateRef<Scene>(context);
	}

	Entity probeEnt = Entity::CreateEntity(scene.get(), "Courtyard GI Volume");
	auto& tc = probeEnt.AddComponent<TransformComponent>();
	tc.SetLocation({ 4.0f, 3.0f, -2.0f });
	tc.SetScale({ 1.5f, 2.0f, 1.5f });
	auto& gi = probeEnt.AddComponent<GIProbeVolumeComponent>();
	gi.Extents = { 12.0f, 6.0f, 12.0f };
	gi.BlendDistance = 5.0f;
	gi.BounceIntensity = 1.6f;

	Entity spotEnt = Entity::CreateEntity(scene.get(), "Archway SpotLight");
	auto& stc = spotEnt.AddComponent<TransformComponent>();
	stc.SetLocation({ 2.0f, 6.0f, -1.0f });
	auto& spot = spotEnt.AddComponent<SpotLight3DComponent>();
	spot.Color = { 1.0f, 0.85f, 0.6f };
	spot.Intensity = 4.0f;
	spot.Range = 18.0f;

	scene->EnsureWorldTransforms();
	LightRig extracted;
	std::vector<GIProbeVolumeData> extractedProbes;
	Renderer3D::ExtractSceneLighting(*scene, extracted, &extractedProbes);

	CHECK(extracted.SpotLights >= 1u);
	CHECK(extractedProbes.size() >= 1u);
	CHECK(extracted.Uniforms.GIProbeBounceColor[1].w > 0.5f);

	auto findScaledCourtyardProbe = [](const std::vector<GIProbeVolumeData>& list) -> const GIProbeVolumeData*
	{
		for (const auto& p : list)
		{
			if (std::abs(p.WorldHalfExtents.x - 18.0f) < 1e-3f && std::abs(p.WorldHalfExtents.y - 12.0f) < 1e-3f)
				return &p;
		}
		return nullptr;
	};
	CHECK(findScaledCourtyardProbe(extractedProbes) != nullptr);

	// Round-Trip Persistence (.wlevel + .entity save to disk and reload)
	const std::filesystem::path tmpRoot = std::filesystem::temp_directory_path() / "we-gi-level-roundtrip";
	std::filesystem::remove_all(tmpRoot);
	const std::filesystem::path savedEntry = tmpRoot / "assets" / "scenes" / "GILightingRoundTrip.wlevel";
	{
		Level::LevelPackage outPkg;
		outPkg.CaptureFromScene(*scene, "GILightingRoundTrip", 64);
		std::string saveErr;
		CHECK(outPkg.Save(savedEntry, &saveErr));
	}
	{
		Level::LevelPackage inPkg;
		std::string loadErr;
		CHECK(inPkg.Load(savedEntry, &loadErr));
		Ref<Scene> reloadedScene = inPkg.Instantiate(context);
		CHECK(reloadedScene != nullptr);
		reloadedScene->EnsureWorldTransforms();

		LightRig reloadedRig;
		std::vector<GIProbeVolumeData> reloadedProbes;
		Renderer3D::ExtractSceneLighting(*reloadedScene, reloadedRig, &reloadedProbes);
		CHECK(reloadedRig.SpotLights == extracted.SpotLights);
		CHECK(reloadedProbes.size() == extractedProbes.size());
		const GIProbeVolumeData* restoredCourtyard = findScaledCourtyardProbe(reloadedProbes);
		CHECK(restoredCourtyard != nullptr);
		CHECK(std::abs(restoredCourtyard->BounceIntensity - 1.6f) < 1e-4f);
	}
	std::filesystem::remove_all(tmpRoot);

	std::cout << "[PASS] TestRealLevelAssetGIIntegration\n";
}

static void TestGIShowcaseLevelAndPanelLocalization()
{
	WorldContext context;
	const std::filesystem::path showcasePath = std::filesystem::path("E:/WorldEngine/templates/project-example/assets/scenes/GlobalIlluminationShowcase.wlevel");
	CHECK(std::filesystem::exists(showcasePath));

	Level::LevelPackage pkg;
	std::string err;
	CHECK(pkg.Load(showcasePath, &err));
	CHECK(pkg.GetEntityCount() >= 14u);

	Ref<Scene> scene = pkg.Instantiate(context);
	CHECK(scene != nullptr);
	scene->EnsureWorldTransforms();

	LightRig rig;
	std::vector<GIProbeVolumeData> probes;
	Renderer3D::ExtractSceneLighting(*scene, rig, &probes);
	CHECK(probes.size() >= 2u);
	CHECK(rig.DirectionalLights >= 1u);
	CHECK(rig.SpotLights >= 1u);
	CHECK(rig.PointLights >= 1u);

	const glm::vec3 shadowReceiverPos(-3.8f, 1.2f, -1.5f);
	const glm::vec3 irr = Renderer3D::EvaluateGIIrradianceAt(rig.Uniforms, shadowReceiverPos, glm::vec3(0.0f, -1.0f, 0.0f), &probes);
	CHECK(irr.r > 0.1f && irr.g > 0.05f && irr.b > 0.05f);

	// Verify zh-CN localization coverage for GIProbeVolume panel, hierarchy menu, schema, and literals
	Wui::ClearLocalizationLayers();
	Wui::RegisterLocalizationLayer("engine", "E:/WorldEngine/Engine/assets/localization", 0);
	Wui::RegisterLocalizationLayer("editor", "E:/WorldEngine/Editor/assets/localization", 10);
	Wui::SetLanguage("zh-CN");
	Wui::ReloadLocalization();

	for (const std::string& conflict : Wui::LocalizationConflicts())
	{
		CHECK(conflict.find("giprobe") == std::string::npos);
		CHECK(conflict.find("GIProbeVolume") == std::string::npos);
		CHECK(conflict.find("create_gi_probe_volume") == std::string::npos);
	}
	CHECK(Wui::HasLocalizationKey("schema.component.GIProbeVolumeComponent"));
	CHECK(Wui::HasLocalizationKey("schema.component.GIProbeVolumeComponent.doc"));
	CHECK(Wui::HasLocalizationKey("panel.hierarchy.create_gi_probe_volume"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.badge"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.enabled"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.show_gizmo"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.auto_weather"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.extents"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.blend_dist"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.bounce_intensity"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.sky_tint"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.ground_color"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.grid"));
	CHECK(Wui::Tr("panel.properties.giprobe.enabled", "Enable GI Probe Volume") != "Enable GI Probe Volume");
	CHECK(Wui::LocalizeLiteral("Create Lighting > GI Probe Volume ") != "Create Lighting > GI Probe Volume ");

	Wui::ClearLocalizationLayers();
	Wui::SetLanguage("en");

	std::cout << "[PASS] TestGIShowcaseLevelAndPanelLocalization\n";
}


static void TestM1HdrPostLightingMathAndSettingsRoundTrip()
{
	// 1. LightingSettingsComponent C1 64B POD layout & bitmask flags
	LightingSettingsComponent settings;
	CHECK(sizeof(LightingSettingsComponent) == 64);
	CHECK(std::is_trivially_copyable_v<LightingSettingsComponent>);
	CHECK(settings.IsEnabled());
	CHECK(settings.IsGtaoEnabled());
	CHECK(settings.IsContactShadowsEnabled());
	CHECK(settings.IsBloomEnabled());
	settings.SetGtaoEnabled(false);
	CHECK(!settings.IsGtaoEnabled());
	settings.SetGtaoEnabled(true);
	CHECK(settings.IsGtaoEnabled());
	settings.SetAutoExposureEnabled(true);
	CHECK(settings.IsAutoExposureEnabled());

	// 2. PostLightingUniforms std140 parity
	CHECK(sizeof(PostLightingUniforms) == 656);
	CHECK(sizeof(VolumetricFogUniforms) == 944);

	// 3. Octahedral normal encode/decode precision across 512 Fibonacci sphere directions
	constexpr int kDirs = 512;
	constexpr float kGoldenAngle = 2.39996323f;
	float maxNormalErr = 0.0f;
	for (int idx = 0; idx < kDirs; ++idx)
	{
		const float y = 1.0f - (static_cast<float>(idx) + 0.5f) * (2.0f / static_cast<float>(kDirs));
		const float radius = std::sqrt(std::max(0.0f, 1.0f - y * y));
		const float theta = kGoldenAngle * static_cast<float>(idx);
		const glm::vec3 orig = glm::normalize(glm::vec3(std::cos(theta) * radius, y, std::sin(theta) * radius));
		const glm::vec2 enc = LightingPostProcessMath::OctEncodeNormal(orig);
		const glm::vec3 dec = LightingPostProcessMath::OctDecodeNormal(enc);
		maxNormalErr = std::max(maxNormalErr, glm::length(orig - dec));
	}
	CHECK(maxNormalErr < 1e-4f);

	// 4. Filmic tonemappers (AgX, ACES, PBR Neutral) monotonicity and highlight roll-off
	const glm::vec3 black(0.0f);
	const glm::vec3 dark(0.18f);
	const glm::vec3 mid(1.0f);
	const glm::vec3 bright(5.0f);
	const glm::vec3 extremeRed(100.0f, 1.0f, 0.0f);

	const glm::vec3 agxBlack = LightingPostProcessMath::EvaluateAgXTonemap(black);
	const glm::vec3 agxDark = LightingPostProcessMath::EvaluateAgXTonemap(dark);
	const glm::vec3 agxMid = LightingPostProcessMath::EvaluateAgXTonemap(mid);
	const glm::vec3 agxBright = LightingPostProcessMath::EvaluateAgXTonemap(bright);
	const glm::vec3 agxRed = LightingPostProcessMath::EvaluateAgXTonemap(extremeRed);
	CHECK(agxBlack.r < 0.01f && agxDark.r < agxMid.r && agxMid.r < agxBright.r && agxBright.r <= 1.0f);
	// AgX highlight desaturation invariant: intense HDR red rolls gracefully toward warm white (g > 0.25)
	CHECK(agxRed.r > agxRed.g && agxRed.g > 0.25f && agxRed.r <= 1.0f);

	const glm::vec3 acesMid = LightingPostProcessMath::EvaluateAcesTonemap(mid);
	const glm::vec3 acesBright = LightingPostProcessMath::EvaluateAcesTonemap(bright);
	CHECK(acesMid.r > 0.5f && acesBright.r > acesMid.r && acesBright.r <= 1.0f);

	const glm::vec3 neutralDark = LightingPostProcessMath::EvaluatePbrNeutralTonemap(dark);
	const glm::vec3 neutralBright = LightingPostProcessMath::EvaluatePbrNeutralTonemap(bright);
	CHECK(neutralDark.r < neutralBright.r && neutralBright.r <= 1.0f);

	// 5. Multi-Bounce GTAO physical invariants
	const glm::vec3 redAlbedo(0.85f, 0.15f, 0.12f);
	const glm::vec3 mbZero = LightingPostProcessMath::MultiBounceGtao(0.0f, redAlbedo);
	const glm::vec3 mbHalf = LightingPostProcessMath::MultiBounceGtao(0.5f, redAlbedo);
	const glm::vec3 mbFull = LightingPostProcessMath::MultiBounceGtao(1.0f, redAlbedo);
	CHECK(mbZero.r < 1e-4f && mbZero.g < 1e-4f);
	CHECK(mbFull.r > 0.999f && mbFull.g > 0.999f);
	CHECK(mbHalf.r > 0.5f); // Multi-bounce red is brighter than single-bounce 0.5
	CHECK(mbHalf.r > mbHalf.g); // Color saturation preserved in crevices

	// 6. Dual-Kawase Bloom soft-knee and Karis anti-firefly weight
	const glm::vec3 belowThresh = LightingPostProcessMath::ApplyBloomSoftKnee(glm::vec3(0.4f), 1.15f, 0.5f);
	const glm::vec3 aboveThresh = LightingPostProcessMath::ApplyBloomSoftKnee(glm::vec3(3.0f), 1.15f, 0.5f);
	const glm::vec3 firefly = LightingPostProcessMath::ApplyBloomSoftKnee(glm::vec3(500.0f), 1.15f, 0.5f);
	CHECK(belowThresh.r < 1e-4f);
	CHECK(aboveThresh.r > 1.0f);
	CHECK(firefly.r <= 64.01f);
	CHECK(LightingPostProcessMath::KarisLuminanceWeight(glm::vec3(100.0f)) <
		LightingPostProcessMath::KarisLuminanceWeight(glm::vec3(1.0f)));

	// 7. Exact IEC 61966-2-1 LinearToSrgb curve
	const glm::vec3 srgbMid = LightingPostProcessMath::LinearToSrgbExact(glm::vec3(0.18f, 0.5f, 1.0f));
	CHECK(std::abs(srgbMid.r - 0.461356f) < 0.005f);
	CHECK(std::abs(srgbMid.g - 0.735357f) < 0.005f);
	CHECK(std::abs(srgbMid.b - 1.0f) < 1e-4f);

	// 8. Scene resolution & LightingSettingsComponent schema presence
	WorldContext ctx;
	Scene scene(ctx);
	Entity lightSetEnt = Entity::CreateEntity(&scene, "LightingSettings");
	auto& comp = lightSetEnt.AddComponent<LightingSettingsComponent>();
	comp.ExposureEV = 0.75f;
	comp.TonemapMode = 1;
	comp.BloomIntensity = 0.25f;
	comp.DebugView = 3;
	const LightingSettingsComponent resolved = LightingPostProcessMath::ResolveActiveSettings(&scene);
	CHECK(std::abs(resolved.ExposureEV - 0.75f) < 1e-5f);
	CHECK(resolved.TonemapMode == 1);
	CHECK(std::abs(resolved.BloomIntensity - 0.25f) < 1e-5f);
	CHECK(resolved.DebugView == 3);

	// 9. Verify zh-CN localization coverage for LightingSettingsComponent
	Wui::ClearLocalizationLayers();
	Wui::RegisterLocalizationLayer("engine", (std::filesystem::path(WLD_ROOT_DIR) / "Engine/assets/localization").string(), 0);
	Wui::RegisterLocalizationLayer("editor", (std::filesystem::path(WLD_ROOT_DIR) / "Editor/assets/localization").string(), 10);
	Wui::SetLanguage("zh-CN");
	Wui::ReloadLocalization();
	CHECK(Wui::HasLocalizationKey("schema.component.LightingSettingsComponent"));
	CHECK(Wui::HasLocalizationKey("schema.component.LightingSettingsComponent.doc"));
	CHECK(Wui::HasLocalizationKey("panel.hierarchy.create_lighting_settings"));
	CHECK(Wui::HasLocalizationKey("panel.properties.lighting_settings.badge"));
	CHECK(Wui::HasLocalizationKey("panel.properties.lighting_settings.tonemap_mode"));
	CHECK(Wui::HasLocalizationKey("panel.properties.lighting_settings.debug_view"));
	CHECK(Wui::HasLocalizationKey("panel.properties.lighting_settings.bloom_intensity"));
	CHECK(Wui::Tr("panel.hierarchy.create_lighting_settings", "Lighting & Post-Process Volume") != "Lighting & Post-Process Volume");
	Wui::ClearLocalizationLayers();
	Wui::SetLanguage("en");

	std::cout << "[PASS] TestM1HdrPostLightingMathAndSettingsRoundTrip\n";
}


static void TestM2SsgiSsrBrdfLutAndReflectionProbeInvariants()
{
	// 1. ReflectionProbeComponent 64B C1 POD layout & bitmask flags
	ReflectionProbeComponent probe;
	CHECK(sizeof(ReflectionProbeComponent) == 64);
	CHECK(std::is_trivially_copyable_v<ReflectionProbeComponent>);
	CHECK(probe.IsEnabled());
	CHECK(probe.ShowGizmo());
	CHECK(probe.UseBoxProjection());
	CHECK(!probe.IsRealtimeUpdate());
	probe.SetRealtimeUpdate(true);
	CHECK(probe.IsRealtimeUpdate());
	probe.SetBoxProjection(false);
	CHECK(!probe.UseBoxProjection());

	// 2. Karis Split-Sum GGX BRDF Integration LUT physical invariants
	const glm::vec2 smoothFront = LightingPostProcessMath::IntegrateBrdfLutSample(0.95f, 0.05f, 64u);
	const glm::vec2 smoothGrazing = LightingPostProcessMath::IntegrateBrdfLutSample(0.08f, 0.05f, 64u);
	const glm::vec2 roughFront = LightingPostProcessMath::IntegrateBrdfLutSample(0.95f, 0.85f, 64u);
	// Energy conservation: scale >= 0, bias >= 0, and for metallic F0=1 -> scale + bias <= 1.05
	CHECK(smoothFront.x > 0.85f && smoothFront.y < 0.10f);
	CHECK(smoothFront.x + smoothFront.y <= 1.05f);
	// Grazing Fresnel surge: bias increases dramatically as NdotV approaches 0 on smooth surfaces
	CHECK(smoothGrazing.y > smoothFront.y + 0.35f);
	CHECK(smoothGrazing.x + smoothGrazing.y <= 1.05f);
	// Rough surface has smaller smooth scale than mirror surface
	CHECK(roughFront.x < smoothFront.x);

	// 3. Dominant ReflectionProbe OBB + Priority resolution
	WorldContext ctx;
	Scene scene(ctx);
	Entity pLow = Entity::CreateEntity(&scene, "OuterProbe");
	pLow.AddComponent<TransformComponent>().SetLocation({ 0.0f, 2.0f, 0.0f });
	auto& rpLow = pLow.AddComponent<ReflectionProbeComponent>();
	rpLow.Extents = { 20.0f, 10.0f, 20.0f };
	rpLow.Priority = 1;
	rpLow.Tint = { 0.8f, 0.9f, 1.0f };
	rpLow.Intensity = 1.0f;

	Entity pHigh = Entity::CreateEntity(&scene, "HeroStudioProbe");
	pHigh.AddComponent<TransformComponent>().SetLocation({ 0.0f, 2.0f, -1.0f });
	auto& rpHigh = pHigh.AddComponent<ReflectionProbeComponent>();
	rpHigh.Extents = { 6.0f, 4.0f, 6.0f };
	rpHigh.Priority = 5;
	rpHigh.Tint = { 1.0f, 0.96f, 0.88f };
	rpHigh.Intensity = 1.35f;

	glm::vec4 tintInt(0.0f), skyParams(0.0f);
	CHECK(LightingPostProcessMath::ResolveDominantReflectionProbe(&scene, glm::vec3(0.0f, 2.0f, 0.0f), tintInt, skyParams));
	CHECK(std::abs(tintInt.w - 1.35f) < 1e-4f);
	CHECK(skyParams.w > 0.5f);

	// 4. Verify zh-CN localization coverage for ReflectionProbeComponent
	Wui::ClearLocalizationLayers();
	Wui::RegisterLocalizationLayer("engine", (std::filesystem::path(WLD_ROOT_DIR) / "Engine/assets/localization").string(), 0);
	Wui::RegisterLocalizationLayer("editor", (std::filesystem::path(WLD_ROOT_DIR) / "Editor/assets/localization").string(), 10);
	Wui::SetLanguage("zh-CN");
	Wui::ReloadLocalization();
	CHECK(Wui::HasLocalizationKey("schema.component.ReflectionProbeComponent"));
	CHECK(Wui::HasLocalizationKey("schema.component.ReflectionProbeComponent.doc"));
	CHECK(Wui::HasLocalizationKey("panel.hierarchy.create_reflection_probe"));
	CHECK(Wui::HasLocalizationKey("panel.properties.reflection_probe.badge"));
	CHECK(Wui::Tr("panel.hierarchy.create_reflection_probe", "Reflection Probe") != "Reflection Probe");
	Wui::ClearLocalizationLayers();
	Wui::SetLanguage("en");

	std::cout << "[PASS] TestM2SsgiSsrBrdfLutAndReflectionProbeInvariants\n";
}


static void TestM3MultiLightSsboSpotShadowAtlasAndAreaLightInvariants()
{
	// 1. AreaLightComponent 48B C1 POD layout & bitmask flags
	AreaLightComponent area;
	CHECK(sizeof(AreaLightComponent) == 48);
	CHECK(std::is_trivially_copyable_v<AreaLightComponent>);
	CHECK(area.IsEnabled() && area.ShowGizmo() && !area.IsTwoSided() && !area.CastsShadow());
	area.SetTwoSided(true);
	area.SetCastShadow(true);
	CHECK(area.IsTwoSided() && area.CastsShadow());

	// 2. GPU SSBO & LocalShadowUniforms parity
	CHECK(sizeof(GpuLightEx) == 80);
	CHECK(sizeof(LocalShadowUniforms) == 1280);

	// 3. Breaking the 8-light barrier: 1 Dir + 32 Point + 6 Spot (4 shadow casters) + 4 Area = 43 dynamic lights
	std::vector<DirectionalLightData> dirs = { { { 1.0f, 0.95f, 0.85f }, 2.0f, { 0.3f, -0.8f, -0.4f }, true } };
	std::vector<PointLightData> points;
	for (int i = 0; i < 32; ++i)
		points.push_back({ { 1.0f, 0.7f, 0.4f }, 2.5f, { static_cast<float>(i) * 2.0f, 2.5f, 0.0f }, 8.0f });
	std::vector<SpotLightData> spots;
	for (int i = 0; i < 6; ++i)
		spots.push_back({ { 0.9f, 0.95f, 1.0f }, 5.0f, { static_cast<float>(i) * 3.0f, 6.0f, -2.0f }, 18.0f, { 0.0f, -1.0f, 0.0f }, 22.0f, 38.0f, i < 5 });
	std::vector<AreaLightData> areas = {
		{ { 1.0f, 0.96f, 0.9f }, 5.0f, { 0.0f, 5.0f, -1.0f }, { 0.0f, -1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, 4.0f, 1.5f, 20.0f, 1.0f, 0.5f, 0, false, false },
		{ { 0.8f, 0.9f, 1.0f },  4.0f, { 4.0f, 4.0f, -1.0f }, { 0.0f, -1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, 2.0f, 2.0f, 16.0f, 1.0f, 0.6f, 1, false, false },
		{ { 0.2f, 0.85f, 1.0f }, 6.0f, {-4.0f, 3.0f, -1.0f }, { 0.0f, -1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, 3.0f, 0.25f, 14.0f, 1.2f, 0.8f, 2, true, false },
		{ { 1.0f, 0.8f, 0.6f },  3.0f, { 0.0f, 3.0f,  4.0f }, { 0.0f, 0.0f, -1.0f }, { 1.0f, 0.0f, 0.0f }, 2.5f, 1.0f, 15.0f, 1.0f, 0.5f, 0, true, false },
	};

	const LightRig rig = Renderer3D::BuildLightRig(dirs, points, spots, areas, nullptr, true);
	CHECK(rig.DynamicLights.size() == 43u);
	CHECK(rig.DynamicLights.size() == 43u);
	CHECK(((rig.Uniforms.LightCounts.z >> 16u) & 0x1FFu) == 43u);
	CHECK(rig.SpotShadowCount == 5u);
	CHECK(rig.AreaLights == 4u);
	for (uint32_t s = 0; s < 4u; ++s)
	{
		CHECK(rig.LocalShadows.LocalShadowParams[s].w > 0.5f);
		CHECK(std::abs(glm::determinant(rig.LocalShadows.LocalShadowViewProjections[s])) > 1e-6f);
	}
	// Verify shape type codes in packed Area Lights (3=Rect, 4=Disk, 5=Tube)
	CHECK(std::abs(rig.DynamicLights[39].PositionType.w - 3.0f) < 0.01f);
	CHECK(std::abs(rig.DynamicLights[40].PositionType.w - 4.0f) < 0.01f);
	CHECK(std::abs(rig.DynamicLights[41].PositionType.w - 5.0f) < 0.01f);

	// 4. Verify zh-CN localization coverage for AreaLightComponent
	Wui::ClearLocalizationLayers();
	Wui::RegisterLocalizationLayer("engine", (std::filesystem::path(WLD_ROOT_DIR) / "Engine/assets/localization").string(), 0);
	Wui::RegisterLocalizationLayer("editor", (std::filesystem::path(WLD_ROOT_DIR) / "Editor/assets/localization").string(), 10);
	Wui::SetLanguage("zh-CN");
	Wui::ReloadLocalization();
	CHECK(Wui::HasLocalizationKey("schema.component.AreaLightComponent"));
	CHECK(Wui::HasLocalizationKey("schema.component.AreaLightComponent.doc"));
	CHECK(Wui::HasLocalizationKey("panel.hierarchy.create_area_light"));
	CHECK(Wui::HasLocalizationKey("panel.properties.area_light.badge"));
	CHECK(Wui::Tr("panel.hierarchy.create_area_light", "Area Light") != "Area Light");
	Wui::ClearLocalizationLayers();
	Wui::SetLanguage("en");

	std::cout << "[PASS] TestM3MultiLightSsboSpotShadowAtlasAndAreaLightInvariants\n";
}


static void TestM4RaytracedWorldGIBakeAndM5VolumetricFogInvariants()
{
	// 1. M4 GPU SSBO struct layout parity
	CHECK(sizeof(GpuGIProbeVolume) == 128);
	CHECK(sizeof(GpuGIProbeIrradiance) == 144);

	// 2. Real-scene Cornell Box 2-bounce raytraced GI color bleeding & indoor sky occlusion
	WorldContext ctx;
	const std::filesystem::path showcaseLevel = std::filesystem::path(WLD_ROOT_DIR) /
		"templates/project-example/assets/scenes/GlobalIlluminationShowcase.wlevel";
	CHECK(std::filesystem::exists(showcaseLevel));
	Level::LevelPackage pkg;
	std::string err;
	CHECK(pkg.Load(showcaseLevel, &err));
	Ref<Scene> scene = pkg.Instantiate(ctx);
	CHECK(scene != nullptr);

	LightRig rig;
	std::vector<GIProbeVolumeData> probeVolumes;
	Renderer3D::ExtractSceneLighting(*scene, rig, &probeVolumes);
	CHECK(!probeVolumes.empty());

	const std::vector<GIProxySurface> proxies = GIProbeSolver::ExtractSceneProxies(*scene);
	CHECK(proxies.size() >= 8u); // Floor, roof, 3 Cornell walls, 4 spheres
	std::atomic<float> asyncProg { 0.0f };
	const GIBakeResult baked = GIProbeSolver::BakeProbes(proxies, probeVolumes, rig, 64u, true, &asyncProg);
	CHECK(asyncProg.load() > 0.99f);
	GIProbeSolver::PublishLiveBakeResult(baked);
	GIProbeSolver::ReportBakeCompleted(baked.TotalProbeCount, baked.RaysPerProbe, baked.AverageSkyVisibility, baked.BakeDurationMs, true);
	GIBakeStatus completedStatus;
	CHECK(GIProbeSolver::ConsumeCompletedManualNotification(completedStatus));
	CHECK(completedStatus.Generation >= 1u && completedStatus.ProbeCount == baked.TotalProbeCount && completedStatus.LastWasManual);
	glm::vec3 liveLeft(0.0f), liveRight(0.0f);
	CHECK(GIProbeSolver::TrySampleLiveProbeColor(glm::vec3(-4.5f, 1.8f, -1.0f), liveLeft));
	CHECK(GIProbeSolver::TrySampleLiveProbeColor(glm::vec3(4.5f, 1.8f, -1.0f), liveRight));
	CHECK(liveLeft.r > liveLeft.g && liveRight.g > liveRight.r);
	CHECK(baked.TotalProbeCount >= 16u);
	CHECK(baked.Volumes.size() >= 1u);
	CHECK(baked.AverageSkyVisibility > 0.05f && baked.AverageSkyVisibility < 0.99f);

	// Objective Cornell color bleeding invariant: near left crimson wall (-X) red dominates;
	// near right emerald wall (+X) green dominates -- computed purely from real raytraced geometry!
	float leftSkyVis = 1.0f;
	const glm::vec3 leftIrr = GIProbeSolver::SampleBakedIrradiance(
		baked, glm::vec3(-4.5f, 1.8f, -1.0f), glm::vec3(-1.0f, 0.0f, 0.0f), &leftSkyVis);
	const glm::vec3 rightIrr = GIProbeSolver::SampleBakedIrradiance(
		baked, glm::vec3(4.5f, 1.8f, -1.0f), glm::vec3(1.0f, 0.0f, 0.0f), nullptr);
	CHECK(leftIrr.r > leftIrr.g * 1.15f);
	CHECK(rightIrr.g > rightIrr.r * 1.15f);

	// True indoor sky occlusion invariant under the colonnade roof (no unoccluded sky light leaking!)
	float underRoofSkyVis = 1.0f;
	(void)GIProbeSolver::SampleBakedIrradiance(
		baked, glm::vec3(0.0f, 2.2f, -2.5f), glm::vec3(0.0f, 1.0f, 0.0f), &underRoofSkyVis);
	CHECK(underRoofSkyVis < 0.85f);

	// 3. M5 VolumetricFogComponent 64B C1 POD + 928B UBO + Henyey-Greenstein phase physics
	VolumetricFogComponent fog;
	CHECK(sizeof(VolumetricFogComponent) == 64);
	CHECK(std::is_trivially_copyable_v<VolumetricFogComponent>);
	CHECK(sizeof(VolumetricFogUniforms) == 944);
	CHECK(fog.IsEnabled() && fog.IsSunGodRaysEnabled() && fog.IsLocalLightShaftsEnabled() && fog.IsHeightFogEnabled());
	fog.SetSunGodRaysEnabled(false);
	CHECK(!fog.IsSunGodRaysEnabled());
	fog.SetSunGodRaysEnabled(true);
	CHECK(fog.IsSunGodRaysEnabled());

	// Henyey-Greenstein physical invariants
	const float isoPhase = LightingPostProcessMath::EvaluateHenyeyGreenstein(0.5f, 0.0f);
	CHECK(std::abs(isoPhase - (1.0f / (4.0f * 3.14159265f))) < 1e-4f);
	const float forwardGodRay = LightingPostProcessMath::EvaluateHenyeyGreenstein(1.0f, 0.75f);
	const float backScatter = LightingPostProcessMath::EvaluateHenyeyGreenstein(-1.0f, 0.75f);
	CHECK(forwardGodRay > backScatter * 20.0f);

	// 4. Verify zh-CN localization coverage for VolumetricFogComponent & GI Rebuild button
	Wui::ClearLocalizationLayers();
	Wui::RegisterLocalizationLayer("engine", (std::filesystem::path(WLD_ROOT_DIR) / "Engine/assets/localization").string(), 0);
	Wui::RegisterLocalizationLayer("editor", (std::filesystem::path(WLD_ROOT_DIR) / "Editor/assets/localization").string(), 10);
	Wui::SetLanguage("zh-CN");
	Wui::ReloadLocalization();
	CHECK(Wui::HasLocalizationKey("schema.component.VolumetricFogComponent"));
	CHECK(Wui::HasLocalizationKey("schema.component.VolumetricFogComponent.doc"));
	CHECK(Wui::HasLocalizationKey("panel.hierarchy.create_volumetric_fog"));
	CHECK(Wui::HasLocalizationKey("panel.properties.volumetric_fog.badge"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.rebuild"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.baking"));
	CHECK(Wui::HasLocalizationKey("panel.properties.giprobe.baked_status_full"));
	CHECK(Wui::HasLocalizationKey("notice.giprobe.rebuild_started"));
	CHECK(Wui::HasLocalizationKey("notice.giprobe.rebuild_done"));
	CHECK(Wui::Tr("panel.hierarchy.create_volumetric_fog", "Volumetric Fog") != "Volumetric Fog");
	Wui::ClearLocalizationLayers();
	Wui::SetLanguage("en");

	std::cout << "[PASS] TestM4RaytracedWorldGIBakeAndM5VolumetricFogInvariants\n";
}


static void TestP21TemporalHiZAndAutoExposureInvariants()
{
	// 1. TAA flag defaults ON in LightingSettingsComponent while staying strict 64B C1 POD
	LightingSettingsComponent settings;
	CHECK(sizeof(LightingSettingsComponent) == 64);
	CHECK(settings.IsTaaEnabled());
	settings.SetTaaEnabled(false);
	CHECK(!settings.IsTaaEnabled());
	settings.SetTaaEnabled(true);
	CHECK(settings.IsTaaEnabled());

	// 2. Halton(2,3) sub-pixel projection jitter bounds, zero-bias distribution & 16-frame periodicity
	const uint32_t w = 1280u;
	const uint32_t h = 720u;
	glm::vec2 jitterSum(0.0f);
	for (uint32_t f = 0; f < 16u; ++f)
	{
		const glm::vec2 j = LightingPostProcessMath::ComputeHaltonJitter(f, w, h);
		CHECK(std::abs(j.x) <= (1.0f / static_cast<float>(w)) + 1e-6f);
		CHECK(std::abs(j.y) <= (1.0f / static_cast<float>(h)) + 1e-6f);
		jitterSum += j;
	}
	// Periodicity: frame 0 == frame 16
	const glm::vec2 j0 = LightingPostProcessMath::ComputeHaltonJitter(0u, w, h);
	const glm::vec2 j16 = LightingPostProcessMath::ComputeHaltonJitter(16u, w, h);
	CHECK(glm::length(j0 - j16) < 1e-7f);
	// Low discrepancy: mean jitter over 16 frames stays near sub-pixel center
	CHECK(std::abs(jitterSum.x / 16.0f) < (0.25f / static_cast<float>(w)));
	CHECK(std::abs(jitterSum.y / 16.0f) < (0.25f / static_cast<float>(h)));

	// 3. Auto-Exposure physical multiplier & asymmetric eye adaptation convergence
	const float midGrayExp = LightingPostProcessMath::ComputeAutoExposureMultiplier(std::log2(0.18f));
	CHECK(std::abs(midGrayExp - 1.0f) < 1e-4f);
	const float darkRoomExp = LightingPostProcessMath::ComputeAutoExposureMultiplier(std::log2(0.02f));
	const float brightSunExp = LightingPostProcessMath::ComputeAutoExposureMultiplier(std::log2(4.0f));
	CHECK(darkRoomExp > 2.5f && darkRoomExp <= 16.0f);
	CHECK(brightSunExp < 0.25f && brightSunExp >= 0.0625f);

	// Asymmetric adaptation: dark->bright must adapt strictly faster than bright->dark over equal dt
	const float startLog = 0.0f;
	const float brightTarget = 3.0f;
	const float darkTarget = -3.0f;
	const float stepToBright = LightingPostProcessMath::StepEyeAdaptation(startLog, brightTarget, 2.0f, 0.05f);
	const float stepToDark = LightingPostProcessMath::StepEyeAdaptation(startLog, darkTarget, 2.0f, 0.05f);
	CHECK(std::abs(stepToBright - startLog) > std::abs(stepToDark - startLog));
	CHECK(stepToBright > startLog && stepToBright < brightTarget);
	CHECK(stepToDark < startLog && stepToDark > darkTarget);

	// Multi-frame convergence approaches target monotonically
	float adapted = -3.0f;
	for (int f = 0; f < 120; ++f)
		adapted = LightingPostProcessMath::StepEyeAdaptation(adapted, 2.0f, 2.0f, 0.016f);
	CHECK(std::abs(adapted - 2.0f) < 0.05f);

	std::cout << "[PASS] TestP21TemporalHiZAndAutoExposureInvariants\n";
}

static void TestP22ReflectionProbePmremAndMultiScatterInvariants()
{
	// 1. All 6 cubemap face bases must be strictly right-handed orthonormal AND match glm::perspective(90)*glm::lookAt UV projection
	const glm::mat4 proj90 = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
	for (uint32_t face = 0u; face < 6u; ++face)
	{
		glm::vec3 fwd, up, right;
		LightingPostProcessMath::GetReflectionProbeFaceBasis(face, fwd, up, right);
		CHECK(std::abs(glm::length(fwd) - 1.0f) < 1e-5f);
		CHECK(std::abs(glm::length(up) - 1.0f) < 1e-5f);
		CHECK(std::abs(glm::length(right) - 1.0f) < 1e-5f);
		CHECK(std::abs(glm::dot(fwd, up)) < 1e-5f);
		CHECK(glm::length(glm::cross(fwd, up) - right) < 1e-5f);

		const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), fwd, up);
		const glm::mat4 vp = proj90 * view;
		for (int sy = -1; sy <= 1; ++sy)
		{
			for (int sx = -1; sx <= 1; ++sx)
			{
				const glm::vec3 dir = glm::normalize(fwd + right * (0.45f * static_cast<float>(sx)) + up * (0.45f * static_cast<float>(sy)));
				const glm::vec4 clip = vp * glm::vec4(dir, 1.0f);
				CHECK(clip.w > 0.0f);
				const glm::vec2 projectedUV = (glm::vec2(clip.x, clip.y) / clip.w) * 0.5f + 0.5f;
				const float denom = glm::dot(dir, fwd);
				const glm::vec2 analyticUV(
					(glm::dot(dir, right) / denom) * 0.5f + 0.5f,
					(glm::dot(dir, up) / denom) * 0.5f + 0.5f);
				CHECK(glm::length(projectedUV - analyticUV) < 1e-4f);
			}
		}
	}

	// 2. OBB Parallax Box Projection aligns reflected rays to exact room wall intersection
	// Room box [-5,+5]^3 centered at origin; shading point at (0, -4, 0) reflecting along (1, 1, 0)/sqrt(2)
	// Ray hits +X wall at t=5 -> hit point (5, 1, 0) -> parallax direction from center is normalize(5, 1, 0)
	{
		const glm::vec3 hitDir = LightingPostProcessMath::EvaluateParallaxBoxProjection(
			glm::vec3(0.0f, -4.0f, 0.0f),
			glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)),
			glm::vec3(0.0f),
			glm::vec3(5.0f, 5.0f, 5.0f),
			glm::mat3(1.0f),
			1.0f);
		const glm::vec3 expected = glm::normalize(glm::vec3(5.0f, 1.0f, 0.0f));
		CHECK(glm::length(hitDir - expected) < 1e-4f);

		// With boxWeight=0, direction remains pure unprojected infinite reflection
		const glm::vec3 infDir = LightingPostProcessMath::EvaluateParallaxBoxProjection(
			glm::vec3(0.0f, -4.0f, 0.0f),
			glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)),
			glm::vec3(0.0f),
			glm::vec3(5.0f, 5.0f, 5.0f),
			glm::mat3(1.0f),
			0.0f);
		CHECK(glm::length(infDir - glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f))) < 1e-4f);
	}

	// 3. Fdez-Aguera / Kulla-Conty Multi-Scattering GGX strictly recovers rough-metal energy loss while conserving energy <= 1
	{
		const glm::vec3 goldF0(1.0f, 0.76f, 0.33f);
		const glm::vec2 roughBrdf = LightingPostProcessMath::IntegrateBrdfLutSample(0.6f, 0.75f, 128u);
		const glm::vec3 singleScatter = goldF0 * roughBrdf.x + glm::vec3(roughBrdf.y);
		const glm::vec3 multiScatter = LightingPostProcessMath::EvaluateMultiScatterBrdf(goldF0, roughBrdf);
		CHECK(multiScatter.r > singleScatter.r + 0.05f);
		CHECK(multiScatter.g > singleScatter.g + 0.03f);
		CHECK(multiScatter.r <= 1.0f && multiScatter.g <= 1.0f && multiScatter.b <= 1.0f);
		// Pure mirror white metal approaches unit energy reflectance across all roughnesses
		const glm::vec3 whiteMirror = LightingPostProcessMath::EvaluateMultiScatterBrdf(glm::vec3(1.0f), roughBrdf);
		CHECK(whiteMirror.r > 0.92f && whiteMirror.r <= 1.0f);
	}

	// 4. Reflection Probe Recapture request/consume/status state machine
	LightingPostProcessMath::RequestReflectionProbeRecapture();
	CHECK(LightingPostProcessMath::ConsumeReflectionProbeRecaptureRequest());
	CHECK(!LightingPostProcessMath::ConsumeReflectionProbeRecaptureRequest());
	uint32_t genBefore = 0u, resBefore = 0u;
	bool readyBefore = false;
	LightingPostProcessMath::GetReflectionProbeStatus(genBefore, resBefore, readyBefore);
	LightingPostProcessMath::ReportReflectionProbeCaptured(128u);
	uint32_t genAfter = 0u, resAfter = 0u;
	bool readyAfter = false;
	LightingPostProcessMath::GetReflectionProbeStatus(genAfter, resAfter, readyAfter);
	CHECK(readyAfter);
	CHECK(resAfter == 128u);
	CHECK(genAfter == genBefore + 1u);

	std::cout << "[PASS] TestP22ReflectionProbePmremAndMultiScatterInvariants\n";
}

static void TestP23PointLightShadowsAtlasAndClusteredForwardInvariants()
{
	// 1. PointLightComponent 24B C1 POD layout & CastShadow flag
	PointLightComponent ptComp;
	CHECK(sizeof(PointLightComponent) == 24);
	CHECK(std::is_trivially_copyable_v<PointLightComponent>);
	CHECK(!ptComp.CastShadow);
	ptComp.CastShadow = true;
	CHECK(ptComp.CastShadow);

	// 2. Unified 4x4 (16-tile) Shadow Atlas: 2 SpotLights (2 tiles) + 2 PointLights (12 tiles) = 14 tiles, zero overlap
	std::vector<DirectionalLightData> dirs { { {1,1,1}, 3.0f, {0.3f,-0.8f,0.4f}, true } };
	std::vector<SpotLightData> spots {
		{ {1,0.9f,0.7f}, 5.0f, {-4,4,0}, 16.0f, {0,-1,0}, 20.0f, 35.0f, true },
		{ {0.7f,0.9f,1}, 5.0f, { 4,4,0}, 16.0f, {0,-1,0}, 20.0f, 35.0f, true }
	};
	std::vector<PointLightData> points {
		{ {1,0.5f,0.2f}, 8.0f, {0,2.5f,-3}, 14.0f, true },
		{ {0.2f,0.8f,1}, 6.0f, {3,2.5f, 3}, 12.0f, true },
		{ {1,1,1},       4.0f, {-3,2.5f,3}, 10.0f, true } // 3rd point light needs 6 tiles (14+6 > 16) -> safely stays unshadowed (-1)
	};
	const LightRig rig = Renderer3D::BuildLightRig(dirs, points, spots, {}, nullptr, true);
	CHECK(rig.SpotShadowCount == 2u);
	CHECK(rig.PointShadowCount == 2u);
	CHECK(rig.TotalLocalShadowTiles == 14u);
	for (uint32_t t = 0u; t < 14u; ++t)
	{
		const glm::vec4& p = rig.LocalShadows.LocalShadowParams[t];
		CHECK(p.w == 1.0f);
		CHECK(std::abs(p.z - 0.25f) < 1e-5f);
		CHECK(p.x >= 0.0f && p.x <= 0.75f + 1e-5f);
		CHECK(p.y >= 0.0f && p.y <= 0.75f + 1e-5f);
	}
	// Verify PointLight #0 got baseSlot=2, PointLight #1 got baseSlot=8, PointLight #2 got -1
	CHECK(std::abs(rig.DynamicLights[1].Extra0.z - 2.0f) < 1e-4f);
	CHECK(std::abs(rig.DynamicLights[2].Extra0.z - 8.0f) < 1e-4f);
	CHECK(rig.DynamicLights[3].Extra0.z < -0.5f);

	// 3. Clustered Forward+ 16x9x16 Light Culling across 128 dynamic lights
	std::vector<PointLightData> manyPoints;
	for (int i = 0; i < 127; ++i)
	{
		const float angle = static_cast<float>(i) * 0.61803399f * 6.2831853f;
		const float radius = 8.0f + static_cast<float>(i % 20) * 6.0f;
		manyPoints.push_back({ {1,1,1}, 3.0f, { std::cos(angle) * radius, 2.0f, -std::abs(std::sin(angle) * radius) - 4.0f }, 5.0f, false });
	}
	const LightRig bigRig = Renderer3D::BuildLightRig(dirs, manyPoints, {}, {}, nullptr, true);
	CHECK(bigRig.DynamicLights.size() == 128u);

	const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 250.0f);
	const glm::mat4 view = glm::lookAt(glm::vec3(0, 3, 10), glm::vec3(0, 3, 0), glm::vec3(0, 1, 0));
	ClusterCullUniforms cu;
	cu.InvProjection = glm::inverse(proj);
	cu.View = view;
	cu.DepthParams = glm::vec4(0.1f, 250.0f, 1.0f / std::log(250.0f / 0.1f), static_cast<float>(bigRig.DynamicLights.size()));
	cu.ScreenParams = glm::vec4(1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f);
	cu.GridParams = glm::uvec4(16u, 9u, 16u, 1u);
	cu.CamForward = glm::vec4(0.0f, 0.0f, -1.0f, 0.0f);

	std::vector<glm::uvec4> grid;
	Renderer3D::BuildClusteredLightGridCpu(cu, bigRig.DynamicLights, grid);
	CHECK(grid.size() == Renderer3D::ClusterGridTotalUvec4);
	CHECK(grid[0].x == 16u && grid[0].y == 9u && grid[0].z == 16u && grid[0].w == 1u);

	uint64_t totalAssigned = 0;
	uint32_t clustersWithDirLight = 0;
	for (uint32_t c = 0; c < Renderer3D::ClusterGridCellCount; ++c)
	{
		const glm::uvec4 w0 = grid[4u + c * 2u];
		const uint32_t count = w0.x & 0xFFu;
		CHECK(count >= 1u && count <= 31u);
		totalAssigned += count;
		// Index 0 is the directional sun light -> must be present in slot 0 of every cluster
		const uint32_t firstIdx = (w0.x >> 8u) & 0xFFu;
		if (firstIdx == 0u)
			++clustersWithDirLight;
	}
	CHECK(clustersWithDirLight == Renderer3D::ClusterGridCellCount);
	const double avgLightsPerCluster = static_cast<double>(totalAssigned) / static_cast<double>(Renderer3D::ClusterGridCellCount);
	// Must aggressively cull 128 lights down to a tiny fraction per cluster!
	CHECK(avgLightsPerCluster < 16.0);

	std::cout << "[PASS] TestP23PointLightShadowsAtlasAndClusteredForwardInvariants (avgLights/cluster=" << avgLightsPerCluster << " vs 128)\n";
}

static void TestP24PhysicalSkyAtmosphereAndFroxelVolumetricInvariants()
{
	// 1. std140 UBO size parity for SkyAtmosphere & 3D Froxel Volumetrics
	CHECK(sizeof(SkyAtmosphereUniforms) == 64);
	CHECK(sizeof(FroxelVolumetricUniforms) == 1856);
	CHECK(sizeof(FroxelResolveUniforms) == 96);

	// 2. Hillaire (2020) Physical Sky Atmosphere invariants:
	//    a) Noon zenith sky must exhibit strong Rayleigh blue dominance (B > G > R)
	//    b) Transmittance strictly in (0, 1] and strictly lower near horizon than at zenith
	//    c) Sunset/Golden-hour sun transmittance must redden strongly (T.r > T.g > T.b)
	glm::vec3 transZenith(0.0f), transHorizon(0.0f), transSunset(0.0f);
	const glm::vec3 noonSun = glm::normalize(glm::vec3(0.2f, 0.92f, 0.33f));
	const glm::vec3 zenithSky = LightingPostProcessMath::EvaluatePhysicalSkyAtmosphere(
		glm::vec3(0.0f, 1.0f, 0.0f), noonSun, glm::vec3(1.0f), 20.0f, 0.1f, &transZenith);
	const glm::vec3 horizonSky = LightingPostProcessMath::EvaluatePhysicalSkyAtmosphere(
		glm::normalize(glm::vec3(0.99f, 0.06f, 0.0f)), noonSun, glm::vec3(1.0f), 20.0f, 0.1f, &transHorizon);
	CHECK(zenithSky.b > zenithSky.g && zenithSky.g > zenithSky.r);
	CHECK(transZenith.r > 0.0f && transZenith.r <= 1.0f && transZenith.b > 0.0f && transZenith.b <= 1.0f);
	CHECK(transHorizon.b < transZenith.b);
	CHECK(horizonSky.r + horizonSky.g + horizonSky.b > 0.05f);

	const glm::vec3 sunsetSun = glm::normalize(glm::vec3(0.995f, 0.08f, 0.0f));
	const glm::vec3 sunsetLook = LightingPostProcessMath::EvaluatePhysicalSkyAtmosphere(
		sunsetSun, sunsetSun, glm::vec3(1.0f), 20.0f, 0.1f, &transSunset);
	CHECK(transSunset.r > transSunset.g && transSunset.g > transSunset.b);
	CHECK(sunsetLook.r > sunsetLook.b);

	// 3. 3D Froxel exponential slice <-> linear depth exact invertibility & monotonic slice thickness
	const float sDist = 1.2f;
	const float mDist = 120.0f;
	float prevD = sDist;
	float prevThick = 0.0f;
	for (uint32_t z = 1u; z <= 64u; ++z)
	{
		const float frac = static_cast<float>(z) / 64.0f;
		const float d = LightingPostProcessMath::FroxelSliceToDepth(frac, sDist, mDist);
		const float backFrac = LightingPostProcessMath::DepthToFroxelSlice(d, sDist, mDist);
		CHECK(std::abs(backFrac - frac) < 1e-4f);
		const float thick = d - prevD;
		CHECK(thick > prevThick - 1e-5f);
		prevD = d;
		prevThick = thick;
	}
	CHECK(std::abs(prevD - mDist) < 1e-3f);

	std::cout << "[PASS] TestP24PhysicalSkyAtmosphereAndFroxelVolumetricInvariants\n";
}

static void TestP25TriangleBvhDdgiChebyshevLtcAndBentNormals()
{
	// 1. DDGI 144B GpuGIProbeIrradiance layout parity
	CHECK(sizeof(GpuGIProbeIrradiance) == 144);

	// 2. True Triangle-Mesh SAH-BVH + Chebyshev Visibility Anti-Light-Leak test:
	//    Construct a thin 0.2m dividing wall at x=0 (made of real GITriangles!) separating
	//    a pitch-black enclosed room (x in [-4, 0], with roof/walls/floor) from an open sunlit courtyard (x in [0, +4]).
	std::vector<GIProxySurface> proxies;
	auto addTriBox = [&](const glm::vec3& c, const glm::vec3& h, const glm::vec3& albedo)
	{
		GIProxySurface s;
		s.Center = c;
		s.HalfExtents = h;
		s.AlbedoLinear = albedo;
		// 12 world-space triangles forming an exact closed box (exercises SAH-BVH + Moller-Trumbore!)
		const glm::vec3 v[8] = {
			c + glm::vec3(-h.x, -h.y, -h.z), c + glm::vec3( h.x, -h.y, -h.z),
			c + glm::vec3( h.x,  h.y, -h.z), c + glm::vec3(-h.x,  h.y, -h.z),
			c + glm::vec3(-h.x, -h.y,  h.z), c + glm::vec3( h.x, -h.y,  h.z),
			c + glm::vec3( h.x,  h.y,  h.z), c + glm::vec3(-h.x,  h.y,  h.z)
		};
		const int idx[12][3] = {
			{0,2,1},{0,3,2}, {4,5,6},{4,6,7},
			{0,1,5},{0,5,4}, {2,3,7},{2,7,6},
			{0,4,7},{0,7,3}, {1,2,6},{1,6,5}
		};
		for (int f = 0; f < 12; ++f)
		{
			GITriangle tri;
			tri.V0 = v[idx[f][0]];
			tri.V1 = v[idx[f][1]];
			tri.V2 = v[idx[f][2]];
			tri.Normal = glm::normalize(glm::cross(tri.V1 - tri.V0, tri.V2 - tri.V0));
			s.Triangles.push_back(tri);
		}
		proxies.push_back(std::move(s));
	};
	// Enclosed dark alcove on x in [-4, 0] separated by thin 0.2m wall at x=0
	addTriBox({  0.0f, 2.0f,  0.0f }, { 0.1f, 2.2f, 4.0f }, { 0.45f, 0.45f, 0.45f }); // Thin center wall
	addTriBox({ -4.0f, 2.0f,  0.0f }, { 0.2f, 2.2f, 4.0f }, { 0.45f, 0.45f, 0.45f }); // West wall
	addTriBox({ -2.0f, 2.0f, -4.0f }, { 2.2f, 2.2f, 0.2f }, { 0.45f, 0.45f, 0.45f }); // North wall
	addTriBox({ -2.0f, 2.0f,  4.0f }, { 2.2f, 2.2f, 0.2f }, { 0.45f, 0.45f, 0.45f }); // South wall
	addTriBox({ -2.0f, 4.1f,  0.0f }, { 2.2f, 0.15f, 4.2f }, { 0.45f, 0.45f, 0.45f }); // Roof over dark room ONLY
	addTriBox({  0.0f,-0.15f, 0.0f }, { 6.0f, 0.15f, 5.0f }, { 0.70f, 0.68f, 0.62f }); // Floor across both

	GIProbeVolumeData vol;
	vol.Center = { 0.0f, 2.0f, 0.0f };
	vol.WorldHalfExtents = { 3.5f, 1.8f, 3.0f };
	vol.GridCountX = 4; vol.GridCountY = 2; vol.GridCountZ = 2;
	vol.BounceIntensity = 1.0f;

	std::vector<DirectionalLightData> dirs { { { 1.0f, 0.96f, 0.90f }, 4.5f, { -0.35f, -0.85f, 0.25f }, true } };
	LightRig rig = Renderer3D::BuildLightRig(dirs, {}, {}, {}, nullptr, true);
	Renderer3D::ConfigureGlobalIllumination(rig, { 0, 2, 6 }, 1.0f, { 0.35f, 0.58f, 0.95f }, { 0.75f, 0.85f, 0.98f }, { 0.25f, 0.22f, 0.18f }, { vol });

	const GIBakeResult baked = GIProbeSolver::BakeProbes(proxies, { vol }, rig, 64u, true);
	CHECK(baked.TriangleCount == 72u);
	CHECK(baked.TotalProbeCount == 16u);
	CHECK(baked.Probes[0].DepthVar.w > 0.5f);

	float darkSkyVis = 1.0f, sunlitSkyVis = 0.0f;
	const glm::vec3 darkSide = GIProbeSolver::SampleBakedIrradiance(baked, { -0.45f, 1.6f, 0.0f }, { -1.0f, 0.0f, 0.0f }, &darkSkyVis);
	const glm::vec3 sunlitSide = GIProbeSolver::SampleBakedIrradiance(baked, { 1.8f, 1.6f, 0.0f }, { 1.0f, 0.0f, 0.0f }, &sunlitSkyVis);
	const float darkLuma = glm::dot(darkSide, glm::vec3(0.2126f, 0.7152f, 0.0722f));
	const float sunlitLuma = glm::dot(sunlitSide, glm::vec3(0.2126f, 0.7152f, 0.0722f));
	// Chebyshev visibility must crush thin-wall light leak so dark alcove stays dramatically darker than sunlit courtyard!
	CHECK(sunlitLuma > 0.4f);
	CHECK(darkLuma < sunlitLuma * 0.25f);
	CHECK(darkSkyVis < 0.25f && sunlitSkyVis > 0.55f);

	// 3. Heitz (2016) LTC Horizon-Clipped Polygonal Area Light Solid Angle invariants
	const float smallQuad = LightingPostProcessMath::EvaluateLtcRectSolidAngle(
		{ -0.5f, -0.5f, 2.0f }, {  0.5f, -0.5f, 2.0f }, {  0.5f,  0.5f, 2.0f }, { -0.5f,  0.5f, 2.0f });
	const float largeQuad = LightingPostProcessMath::EvaluateLtcRectSolidAngle(
		{ -2.0f, -2.0f, 2.0f }, {  2.0f, -2.0f, 2.0f }, {  2.0f,  2.0f, 2.0f }, { -2.0f,  2.0f, 2.0f });
	const float horizonStraddle = LightingPostProcessMath::EvaluateLtcRectSolidAngle(
		{ -1.0f, -1.0f, -1.0f }, {  1.0f, -1.0f, -1.0f }, {  1.0f,  1.0f,  1.0f }, { -1.0f,  1.0f,  1.0f });
	const float belowHorizon = LightingPostProcessMath::EvaluateLtcRectSolidAngle(
		{ -1.0f, -1.0f, -2.0f }, {  1.0f, -1.0f, -2.0f }, {  1.0f,  1.0f, -2.0f }, { -1.0f,  1.0f, -2.0f });
	CHECK(smallQuad > 0.01f && smallQuad < largeQuad && largeQuad <= 1.0f);
	CHECK(horizonStraddle > 0.0f && horizonStraddle < 1.0f);
	CHECK(belowHorizon == 0.0f);

	// 4. GTAO Bent-Normal Cone-Intersection Specular Occlusion invariants
	const float alignedOpen = LightingPostProcessMath::ComputeBentNormalSpecAO({ 0, 1, 0 }, { 0, 1, 0 }, 0.6f, 0.15f);
	const float occludedCorner = LightingPostProcessMath::ComputeBentNormalSpecAO({ 1, 0, 0 }, { 0, 1, 0 }, 0.3f, 0.15f);
	CHECK(alignedOpen > occludedCorner + 0.25f);
	CHECK(occludedCorner >= 0.0f && alignedOpen <= 1.0f);

	std::cout << "[PASS] TestP25TriangleBvhDdgiChebyshevLtcAndBentNormals (darkLuma=" << darkLuma << ", sunlitLuma=" << sunlitLuma << ", tris=" << baked.TriangleCount << ")\n";
}
static void TestT3UltimateCsmSnappingMultiModelBsdfAndMultiProbeBlending()
{
	// 1. Rotational & Translational Invariance + Exact Texel-Grid Snapping of CSM Cascades
	CSMConfig csmCfg;
	csmCfg.CascadeCount = 4;
	csmCfg.MaxShadowDistance = 200.0f;
	csmCfg.SplitLambda = 0.85f;
	csmCfg.ShadowResolution = 1024;
	const glm::vec3 sunDir = glm::normalize(glm::vec3(-0.38f, -0.82f, 0.42f));

	std::array<CSMCascade, kMaxShadowCascades> baseCascades;
	const glm::mat4 baseCam = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 5.0f, 0.0f));
	CSM::BuildCascades(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, baseCam, sunDir, csmCfg, baseCascades);

	const glm::vec3 staticWorldAnchor(7.31f, 1.42f, -11.85f);
	auto projectToTexelUV = [&](const glm::mat4& vp, uint32_t res) -> glm::vec2
	{
		const glm::vec4 clip = vp * glm::vec4(staticWorldAnchor, 1.0f);
		const glm::vec2 uv = (glm::vec2(clip) / clip.w) * 0.5f + 0.5f;
		return uv * static_cast<float>(res);
	};
	const glm::vec2 baseTexel0 = projectToTexelUV(baseCascades[0].ViewProjection, csmCfg.ShadowResolution);

	for (int step = 1; step <= 8; ++step)
	{
		const float angleYaw = static_cast<float>(step) * 0.41f;
		const float anglePitch = std::sin(static_cast<float>(step) * 0.73f) * 0.35f;
		const glm::vec3 camOffset(static_cast<float>(step) * 1.37f, 5.0f + static_cast<float>(step) * 0.29f, -static_cast<float>(step) * 0.91f);
		glm::mat4 movedCam = glm::translate(glm::mat4(1.0f), camOffset);
		movedCam = glm::rotate(movedCam, angleYaw, glm::vec3(0.0f, 1.0f, 0.0f));
		movedCam = glm::rotate(movedCam, anglePitch, glm::vec3(1.0f, 0.0f, 0.0f));

		std::array<CSMCascade, kMaxShadowCascades> movedCascades;
		CSM::BuildCascades(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, movedCam, sunDir, csmCfg, movedCascades);

		for (uint32_t c = 0; c < 4; ++c)
		{
			// Bounding sphere radius must be bit-for-bit invariant under arbitrary 3D camera rotation & translation
			CHECK(std::abs(movedCascades[c].FrustumSphere.w - baseCascades[c].FrustumSphere.w) < 1e-6f);
		}

		// Static world points must shift by exact integer texels in light space (zero sub-texel shadow edge swimming)
		const glm::vec2 movedTexel0 = projectToTexelUV(movedCascades[0].ViewProjection, csmCfg.ShadowResolution);
		const glm::vec2 deltaTexels = movedTexel0 - baseTexel0;
		const float fracErrX = std::abs(deltaTexels.x - std::round(deltaTexels.x));
		const float fracErrY = std::abs(deltaTexels.y - std::round(deltaTexels.y));
		CHECK(fracErrX < 1e-3f);
		CHECK(fracErrY < 1e-3f);
	}

	// 2. Holbert Normal Offset Shadow Bias Invariants
	const glm::vec3 basePos(10.0f, 2.0f, -4.0f);
	const glm::vec3 upNormal(0.0f, 1.0f, 0.0f);
	const glm::vec3 parallelOffset = LightingPostProcessMath::ComputeNormalOffsetShadowPosition(basePos, upNormal, upNormal, 0u);
	CHECK(glm::distance(parallelOffset, basePos) < 1e-6f);
	const glm::vec3 grazingLight(1.0f, 0.0f, 0.0f);
	const float offC0 = glm::distance(LightingPostProcessMath::ComputeNormalOffsetShadowPosition(basePos, upNormal, grazingLight, 0u), basePos);
	const float offC2 = glm::distance(LightingPostProcessMath::ComputeNormalOffsetShadowPosition(basePos, upNormal, grazingLight, 2u), basePos);
	CHECK(offC0 > 0.01f && offC2 > offC0 * 2.0f);

	// 3. 4 Major AAA Surface Shading Models Physical Invariants
	const glm::vec3 N(0.0f, 1.0f, 0.0f);
	const glm::vec3 T(1.0f, 0.0f, 0.0f);
	const glm::vec3 B(0.0f, 0.0f, 1.0f);
	const glm::vec3 V = glm::normalize(glm::vec3(0.0f, 0.85f, 0.52f));
	const glm::vec3 L_T = glm::normalize(glm::vec3(0.65f, 0.70f, -0.30f));
	const glm::vec3 L_B = glm::normalize(glm::vec3(0.0f, 0.70f, 0.15f));
	const glm::vec3 rad(3.0f);

	// 3a. Anisotropic GGX: stretching along Tangent widens specular lobe along T vs isotropic symmetry
	const glm::vec3 isoT = LightingPostProcessMath::EvaluateAnisotropicGGXDirect(N, T, B, glm::vec3(0, 1, 0), glm::normalize(glm::vec3(0.45f, 0.85f, 0.0f)), glm::vec3(0.9f), 1.0f, 0.25f, 0.0f, rad);
	const glm::vec3 isoB = LightingPostProcessMath::EvaluateAnisotropicGGXDirect(N, T, B, glm::vec3(0, 1, 0), glm::normalize(glm::vec3(0.0f, 0.85f, 0.45f)), glm::vec3(0.9f), 1.0f, 0.25f, 0.0f, rad);
	CHECK(glm::distance(isoT, isoB) < 1e-5f);

	const glm::vec3 anisoAlongT = LightingPostProcessMath::EvaluateAnisotropicGGXDirect(N, T, B, glm::vec3(0, 1, 0), glm::normalize(glm::vec3(0.45f, 0.85f, 0.0f)), glm::vec3(0.9f), 1.0f, 0.25f, 0.75f, rad);
	const glm::vec3 anisoAlongB = LightingPostProcessMath::EvaluateAnisotropicGGXDirect(N, T, B, glm::vec3(0, 1, 0), glm::normalize(glm::vec3(0.0f, 0.85f, 0.45f)), glm::vec3(0.9f), 1.0f, 0.25f, 0.75f, rad);
	CHECK(anisoAlongT.r > anisoAlongB.r * 2.5f);

	// 3b. Charlie Cloth Sheen: grazing angle produces strong microfiber retro-reflection boost
	const glm::vec3 V_grazing = glm::normalize(glm::vec3(0.96f, 0.28f, 0.0f));
	const glm::vec3 L_grazing = glm::normalize(glm::vec3(0.88f, 0.26f, 0.40f));
	const glm::vec3 clothNoSheen = LightingPostProcessMath::EvaluateClothSheenDirect(N, V_grazing, L_grazing, glm::vec3(0.2f, 0.1f, 0.4f), 0.5f, 0.0f, glm::vec3(1.0f), rad);
	const glm::vec3 clothFullSheen = LightingPostProcessMath::EvaluateClothSheenDirect(N, V_grazing, L_grazing, glm::vec3(0.2f, 0.1f, 0.4f), 0.5f, 1.0f, glm::vec3(1.0f), rad);
	CHECK(glm::length(clothFullSheen) > glm::length(clothNoSheen) * 1.35f);

	// 3c. Subsurface Scattering & Back-Lit Foliage Transmission: back-lit surface (NdotL < 0) transmits light
	const glm::vec3 L_back = glm::normalize(glm::vec3(0.0f, -0.45f, -0.89f));
	const glm::vec3 V_front = glm::normalize(glm::vec3(0.0f, 0.25f, 0.96f));
	const glm::vec3 noSssBack = LightingPostProcessMath::EvaluateSubsurfaceTransmissionDirect(N, V_front, L_back, glm::vec3(0.35f, 0.65f, 0.20f), glm::vec3(0.9f, 1.0f, 0.3f), 0.5f, 0.0f, rad);
	const glm::vec3 foliageSssBack = LightingPostProcessMath::EvaluateSubsurfaceTransmissionDirect(N, V_front, L_back, glm::vec3(0.35f, 0.65f, 0.20f), glm::vec3(0.9f, 1.0f, 0.3f), 0.5f, 0.90f, rad);
	CHECK(glm::length(noSssBack) < 1e-6f);
	CHECK(foliageSssBack.g > 0.15f);

	// 3d. Clearcoat Energy Conservation across parameter grid
	for (float coat : { 0.0f, 0.5f, 1.0f })
	{
		for (float metal : { 0.0f, 0.5f, 1.0f })
		{
			float totalRefl = 0.0f;
			const glm::vec3 lit = LightingPostProcessMath::EvaluateClearcoatEnergyConservingDirect(
				N, V, L_T, glm::vec3(0.85f), metal, 0.25f, coat, 0.06f, glm::vec3(1.0f), &totalRefl);
			CHECK(totalRefl >= 0.0f && totalRefl <= 1.0001f);
			CHECK(lit.r >= 0.0f && lit.g >= 0.0f && lit.b >= 0.0f);
		}
	}

	// 4. Multi-Reflection Probe Priority-Weighted Spatial Blending
	WorldContext probeCtx;
	Ref<Scene> probeScene = CreateRef<Scene>(probeCtx);
	Entity eProbeA = Entity::CreateEntity(probeScene.get(), "WarmHallProbe");
	auto& tcA = eProbeA.AddComponent<TransformComponent>();
	tcA.SetLocation({ 0.0f, 2.0f, 0.0f });
	auto& rpA = eProbeA.AddComponent<ReflectionProbeComponent>();
	rpA.Extents = { 5.0f, 4.0f, 5.0f };
	rpA.BlendDistance = 4.0f;
	rpA.Tint = { 1.0f, 0.50f, 0.20f };
	rpA.Intensity = 1.5f;
	rpA.Priority = 1;

	Entity eProbeB = Entity::CreateEntity(probeScene.get(), "CoolAtriumProbe");
	auto& tcB = eProbeB.AddComponent<TransformComponent>();
	tcB.SetLocation({ 6.0f, 2.0f, 0.0f });
	auto& rpB = eProbeB.AddComponent<ReflectionProbeComponent>();
	rpB.Extents = { 5.0f, 4.0f, 5.0f };
	rpB.BlendDistance = 4.0f;
	rpB.Tint = { 0.20f, 0.60f, 1.0f };
	rpB.Intensity = 3.5f;
	rpB.Priority = 1;

	probeScene->EnsureWorldTransforms();
	ResolvedReflectionProbe resA, resMid, resB;
	CHECK(LightingPostProcessMath::ResolveDominantReflectionProbeEx(probeScene.get(), { -4.5f, 2.0f, 0.0f }, resA));
	CHECK(LightingPostProcessMath::ResolveDominantReflectionProbeEx(probeScene.get(), {  3.0f, 2.0f, 0.0f }, resMid));
	CHECK(LightingPostProcessMath::ResolveDominantReflectionProbeEx(probeScene.get(), { 10.5f, 2.0f, 0.0f }, resB));

	CHECK(resMid.OverlappingProbeCount == 2u);
	CHECK(resMid.Tint.r < resA.Tint.r && resMid.Tint.r > resB.Tint.r);
	CHECK(resMid.Tint.b > resA.Tint.b && resMid.Tint.b < resB.Tint.b);
	CHECK(resMid.Intensity > resA.Intensity && resMid.Intensity < resB.Intensity);

	// Low-roughness (0.06) peak highlight & Anisotropy=0->0.002 C0 continuity check (1e-12 denominator floor)
	const glm::vec3 peakAniso0 = LightingPostProcessMath::EvaluateAnisotropicGGXDirect(N, T, B, N, N, glm::vec3(0.95f), 1.0f, 0.06f, 0.0f, glm::vec3(1.0f));
	const glm::vec3 peakAnisoEps = LightingPostProcessMath::EvaluateAnisotropicGGXDirect(N, T, B, N, N, glm::vec3(0.95f), 1.0f, 0.06f, 0.002f, glm::vec3(1.0f));
	CHECK(peakAniso0.r > 100.0f);
	CHECK(std::abs(peakAniso0.r - peakAnisoEps.r) / peakAniso0.r < 0.01f);

	const glm::vec3 peakCoat = LightingPostProcessMath::EvaluateClearcoatEnergyConservingDirect(N, N, N, glm::vec3(0.2f), 0.0f, 0.5f, 1.0f, 0.06f, glm::vec3(1.0f));
	CHECK(peakCoat.r > 2.0f);

	// 3-Tier Reflection Probe Priority Alpha-Over C0 boundary continuity
	Entity eProbeC = Entity::CreateEntity(probeScene.get(), "TopPriorityAccentProbe");
	auto& tcC = eProbeC.AddComponent<TransformComponent>();
	tcC.SetLocation({ 0.0f, 2.0f, 0.0f });
	auto& rpC = eProbeC.AddComponent<ReflectionProbeComponent>();
	rpC.Extents = { 1.0f, 2.0f, 2.0f };
	rpC.BlendDistance = 2.0f;
	rpC.Tint = { 0.10f, 1.0f, 0.10f };
	rpC.Intensity = 6.0f;
	rpC.Priority = 3;
	rpB.Priority = 2; // Now A=P1, B=P2, C=P3
	probeScene->EnsureWorldTransforms();

	ResolvedReflectionProbe resBeforeEdge, resAfterEdge;
	// C outer boundary is at x = 1.0 + 2.0 = 3.0m
	CHECK(LightingPostProcessMath::ResolveDominantReflectionProbeEx(probeScene.get(), { 3.01f, 2.0f, 0.0f }, resBeforeEdge));
	CHECK(LightingPostProcessMath::ResolveDominantReflectionProbeEx(probeScene.get(), { 2.95f, 2.0f, 0.0f }, resAfterEdge));
	CHECK(std::abs(resBeforeEdge.Intensity - resAfterEdge.Intensity) < 0.05f);

	std::cout << "[PASS] TestT3UltimateCsmSnappingMultiModelBsdfAndMultiProbeBlending\n";
}
static void TestT4ViewportZeroJitterVelocityDilationAndFroxelGiInjectionInvariants()
{
	// 1. Viewport Zero-Jitter Closest-Depth Velocity Dilation Invariant:
	//    On any sloped surface (terrain, floor, wall), closestDepth in a 3x3 window is at a 1-texel neighbor
	//    closestUV = centerUV + (dx, dy) * texel. Under a stationary camera, dilated reprojection MUST map
	//    centerUV -> centerUV (0.000 px shift), never crawling toward closestUV!
	const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
	const glm::mat4 invProj = glm::inverse(proj);
	const glm::mat4 camWorld = glm::translate(glm::mat4(1.0f), glm::vec3(2.5f, 4.0f, 8.0f));
	const glm::mat4 view = glm::inverse(camWorld);
	const glm::mat4 unjitteredVP = proj * view;

	const glm::vec2 centerUV(0.37f, 0.62f);
	const glm::vec2 texel(1.0f / 1920.0f, 1.0f / 1080.0f);
	const glm::vec2 closestNeighborUV = centerUV + glm::vec2(texel.x, -texel.y);

	for (float depthSample : { 0.25f, 0.65f, 0.92f })
	{
		const glm::vec2 stationaryPrevUV = LightingPostProcessMath::ComputeDilatedTaaReprojectionUV(
			centerUV, closestNeighborUV, depthSample, invProj, camWorld, unjitteredVP, true);
		const glm::vec2 pixelDrift = (stationaryPrevUV - centerUV) * glm::vec2(1920.0f, 1080.0f);
		CHECK(glm::length(pixelDrift) < 1e-3f);
	}

	// Verify moving camera produces accurate dilated foreground velocity applied to centerUV
	const glm::mat4 prevCamWorld = glm::translate(glm::mat4(1.0f), glm::vec3(1.5f, 4.0f, 8.0f));
	const glm::mat4 prevUnjitteredVP = proj * glm::inverse(prevCamWorld);
	const glm::vec2 movingPrevUV = LightingPostProcessMath::ComputeDilatedTaaReprojectionUV(
		centerUV, closestNeighborUV, 0.50f, invProj, camWorld, prevUnjitteredVP, true);
	CHECK(movingPrevUV.x > centerUV.x + 0.01f);

	// 2. 3D Froxel Volumetric Fog DDGI Probe Irradiance & Sky Occlusion Injection Invariant
	std::vector<GIProxySurface> proxies;
	auto addBox = [&](const glm::vec3& c, const glm::vec3& h, const glm::vec3& albedo, const glm::vec3& emissive = glm::vec3(0.0f))
	{
		GIProxySurface s;
		s.Center = c;
		s.HalfExtents = h;
		s.AlbedoLinear = albedo;
		s.EmissiveLinear = emissive;
		const glm::vec3 v[8] = {
			c + glm::vec3(-h.x, -h.y, -h.z), c + glm::vec3( h.x, -h.y, -h.z),
			c + glm::vec3( h.x,  h.y, -h.z), c + glm::vec3(-h.x,  h.y, -h.z),
			c + glm::vec3(-h.x, -h.y,  h.z), c + glm::vec3( h.x, -h.y,  h.z),
			c + glm::vec3( h.x,  h.y,  h.z), c + glm::vec3(-h.x,  h.y,  h.z)
		};
		const int idx[12][3] = {
			{0,2,1},{0,3,2}, {4,5,6},{4,6,7},
			{0,1,5},{0,5,4}, {2,3,7},{2,7,6},
			{0,4,7},{0,7,3}, {1,2,6},{1,6,5}
		};
		for (int f = 0; f < 12; ++f)
		{
			GITriangle tri;
			tri.V0 = v[idx[f][0]];
			tri.V1 = v[idx[f][1]];
			tri.V2 = v[idx[f][2]];
			tri.Normal = glm::normalize(glm::cross(tri.V1 - tri.V0, tri.V2 - tri.V0));
			s.Triangles.push_back(tri);
		}
		proxies.push_back(std::move(s));
	};
	// Enclosed dark cave on x in [-4, 0] with warm red-orange glowing wall, open sunlit courtyard on x in [0, +4]
	addBox({  0.0f, 2.0f,  0.0f }, { 0.15f, 2.2f, 4.0f }, { 0.35f, 0.35f, 0.35f });
	addBox({ -4.0f, 2.0f,  0.0f }, { 0.20f, 2.2f, 4.0f }, { 0.90f, 0.15f, 0.08f }, { 1.6f, 0.20f, 0.05f });
	addBox({ -2.0f, 2.0f, -4.0f }, { 2.2f,  2.2f, 0.2f }, { 0.35f, 0.35f, 0.35f });
	addBox({ -2.0f, 2.0f,  4.0f }, { 2.2f,  2.2f, 0.2f }, { 0.35f, 0.35f, 0.35f });
	addBox({ -2.0f, 4.1f,  0.0f }, { 2.2f, 0.15f, 4.2f }, { 0.35f, 0.35f, 0.35f });
	addBox({  0.0f,-0.15f, 0.0f }, { 6.0f, 0.15f, 5.0f }, { 0.65f, 0.65f, 0.65f });

	GIProbeVolumeData vol;
	vol.Center = { 0.0f, 2.0f, 0.0f };
	vol.WorldHalfExtents = { 3.6f, 1.8f, 3.0f };
	vol.GridCountX = 4; vol.GridCountY = 2; vol.GridCountZ = 2;
	vol.BounceIntensity = 1.0f;

	std::vector<DirectionalLightData> dirs { { { 1.0f, 0.96f, 0.90f }, 4.0f, { -0.30f, -0.88f, 0.20f }, true } };
	LightRig rig = Renderer3D::BuildLightRig(dirs, {}, {}, {}, nullptr, true);
	Renderer3D::ConfigureGlobalIllumination(rig, { 0, 2, 6 }, 1.0f, { 0.35f, 0.58f, 0.95f }, { 0.75f, 0.85f, 0.98f }, { 0.25f, 0.22f, 0.18f }, { vol });
	const GIBakeResult baked = GIProbeSolver::BakeProbes(proxies, { vol }, rig, 64u, true);

	const glm::vec3 baseSkyFog(0.20f, 0.28f, 0.42f);
	float caveSkyVis = 1.0f, outdoorSkyVis = 0.0f;
	const glm::vec3 caveFog = LightingPostProcessMath::EvaluateFroxelDDGIInScattering({ -2.2f, 1.8f, 0.0f }, baseSkyFog, baked, &caveSkyVis);
	const glm::vec3 outdoorFog = LightingPostProcessMath::EvaluateFroxelDDGIInScattering({ 2.2f, 1.8f, 0.0f }, baseSkyFog, baked, &outdoorSkyVis);

	CHECK(caveSkyVis < 0.25f && outdoorSkyVis > 0.55f);
	// Inside the red-lit cave, red GI bounce dominates blue sky ambient, whereas outdoors blue sky + sun bounce is much brighter
	CHECK(caveFog.r > caveFog.b * 1.15f);
	CHECK(outdoorFog.b > caveFog.b * 2.0f);

	std::cout << "[PASS] TestT4ViewportZeroJitterVelocityDilationAndFroxelGiInjectionInvariants (caveSky=" << caveSkyVis << ", outdoorSky=" << outdoorSkyVis << ")\n";
}
int main()
{
	try
	{
		std::cout << "Starting World.Lighting3D tests...\n";
		TestCSMSplitsCalculation();
		TestCSMCascadeMatrices();
		TestLightRigSpotLightPackaging();
		TestSpotLightAndGIProbeComponentLayout();
		TestGIProbeVolumeScaleCoherenceAndOBBFalloff();
		TestGIShadowedColorBleedingAndGGXPBRInvariants();
		TestRealLevelAssetGIIntegration();
		TestGIShowcaseLevelAndPanelLocalization();
		TestM1HdrPostLightingMathAndSettingsRoundTrip();
	TestP21TemporalHiZAndAutoExposureInvariants();
	TestP22ReflectionProbePmremAndMultiScatterInvariants();
	TestP23PointLightShadowsAtlasAndClusteredForwardInvariants();
	TestP24PhysicalSkyAtmosphereAndFroxelVolumetricInvariants();
	TestP25TriangleBvhDdgiChebyshevLtcAndBentNormals();
	TestT3UltimateCsmSnappingMultiModelBsdfAndMultiProbeBlending();
	TestT4ViewportZeroJitterVelocityDilationAndFroxelGiInjectionInvariants();
		TestM2SsgiSsrBrdfLutAndReflectionProbeInvariants();
		TestM3MultiLightSsboSpotShadowAtlasAndAreaLightInvariants();
		TestM4RaytracedWorldGIBakeAndM5VolumetricFogInvariants();
		std::cout << "All World.Lighting3D tests passed successfully!\n";
		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << "[FAIL] World.Lighting3D: " << e.what() << "\n";
		return 1;
	}
}





