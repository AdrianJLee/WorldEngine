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
	CHECK(sizeof(PostLightingUniforms) == 416);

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
	CHECK(sizeof(LocalShadowUniforms) == 320);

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
	CHECK(rig.SpotShadowCount == 4u);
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
	CHECK(sizeof(GpuGIProbeIrradiance) == 96);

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
	// near right emerald wall (+X) green dominates — computed purely from real raytraced geometry!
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
	CHECK(sizeof(VolumetricFogUniforms) == 928);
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