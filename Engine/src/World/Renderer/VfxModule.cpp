#include "wldpch.h"
#include "World/Renderer/VfxModule.h"
#include "World/Utils/Paths.h"
#include <yaml-cpp/yaml.h>
#include <fstream>
#include <sstream>
#include <filesystem>


namespace World
{
	VfxModuleParam* VfxModule::FindParam(const std::string& name)
	{
		for (auto& p : Parameters)
		{
			if (p.Name == name) return &p;
		}
		return nullptr;
	}

	const VfxModuleParam* VfxModule::FindParam(const std::string& name) const
	{
		for (const auto& p : Parameters)
		{
			if (p.Name == name) return &p;
		}
		return nullptr;
	}

	float VfxModule::GetFloat(const std::string& name, float def) const
	{
		const auto* p = FindParam(name);
		return p ? p->FloatVal : def;
	}

	glm::vec4 VfxModule::GetVec4(const std::string& name, const glm::vec4& def) const
	{
		const auto* p = FindParam(name);
		return p ? p->VecVal : def;
	}

	void VfxModule::SetFloat(const std::string& name, float v)
	{
		auto* p = FindParam(name);
		if (p) p->FloatVal = v;
	}

	void VfxModule::SetVec4(const std::string& name, const glm::vec4& v)
	{
		auto* p = FindParam(name);
		if (p) p->VecVal = v;
	}

	// =========================================================================
	// =========================================================================

	VfxModule VfxModuleLibrary::CreateConeSpawnModule()
	{
		VfxModule m;
		m.Id = "mod.spawn.cone";
		m.Name = "Cone Spawn";
		m.Description = "Emit particles within a cone defined by apex angle and base radius, with an initial velocity";
		m.Stage = VfxModuleStage::Spawn;
		m.Enabled = true;

		m.Parameters = {
			{ "ConeAngle", VfxParamType::Float, 30.0f, {}, 0, false, 0.0f, 90.0f, 1.0f, "Cone half-angle (deg)" },
			{ "ConeRadius", VfxParamType::Float, 0.5f, {}, 0, false, 0.0f, 10.0f, 0.05f, "Base disc radius (m)" },
			{ "InitialSpeed", VfxParamType::Float, 5.0f, {}, 0, false, 0.0f, 50.0f, 0.2f, "Base emission speed (m/s)" },
			{ "SpeedVariance", VfxParamType::Float, 1.0f, {}, 0, false, 0.0f, 20.0f, 0.1f, "Emission speed randomization" }
		};

		m.SlangSource = R"(
    float angleRad = radians(u_ConeAngle);
    float u = Hash1D(particleId * 3 + 1);
    float v = Hash1D(particleId * 3 + 2);
    float phi = 6.2831853f * u;
    float sinTheta = sin(angleRad) * sqrt(v);
    float cosTheta = sqrt(max(0.0f, 1.0f - sinTheta * sinTheta));
    float3 localDir = float3(sinTheta * cos(phi), cosTheta, sinTheta * sin(phi));
    
    float diskR = u_ConeRadius * sqrt(Hash1D(particleId * 3 + 0));
    float diskPhi = 6.2831853f * Hash1D(particleId * 3 + 7);
    p.Position = float3(diskR * cos(diskPhi), 0.0f, diskR * sin(diskPhi));
    
    float speed = u_InitialSpeed + (Hash1D(particleId * 7 + 3) * 2.0f - 1.0f) * u_SpeedVariance;
    p.Velocity = localDir * speed;
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateSphereSpawnModule()
	{
		VfxModule m;
		m.Id = "mod.spawn.sphere";
		m.Name = "Sphere Spawn";
		m.Description = "Spawn particles uniformly on or inside a 3D sphere and radiate outward";
		m.Stage = VfxModuleStage::Spawn;
		m.Enabled = true;

		m.Parameters = {
			{ "SphereRadius", VfxParamType::Float, 1.0f, {}, 0, false, 0.05f, 20.0f, 0.1f, "Sphere spawn radius" },
			{ "OutwardSpeed", VfxParamType::Float, 4.0f, {}, 0, false, 0.0f, 50.0f, 0.2f, "Radial outward speed" }
		};

		m.SlangSource = R"(
    float z = 1.0f - 2.0f * Hash1D(particleId * 4 + 1);
    float r = sqrt(max(0.0f, 1.0f - z * z));
    float phi = 6.2831853f * Hash1D(particleId * 4 + 2);
    float3 normalDir = float3(r * cos(phi), z, r * sin(phi));
    p.Position = normalDir * u_SphereRadius;
    p.Velocity = normalDir * u_OutwardSpeed;
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateBoxSpawnModule()
	{
		VfxModule m;
		m.Id = "mod.spawn.box";
		m.Name = "Box Spawn";
		m.Description = "Spawn particles randomly inside a 3D bounding box";
		m.Stage = VfxModuleStage::Spawn;
		m.Enabled = true;

		m.Parameters = {
			{ "BoxExtents", VfxParamType::Vec3, 0.0f, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f), 0, false, 0.05f, 20.0f, 0.1f, "Box half extents [X, Y, Z]" },
			{ "Speed", VfxParamType::Float, 2.0f, {}, 0, false, 0.0f, 30.0f, 0.1f, "Upward drift speed" }
		};

		m.SlangSource = R"(
    // [Module: BoxSpawn]
    p.Position = float3(
        (Hash1D(particleId * 5 + 0) * 2.0f - 1.0f) * u_BoxExtents.x,
        (Hash1D(particleId * 5 + 1) * 2.0f - 1.0f) * u_BoxExtents.y,
        (Hash1D(particleId * 5 + 2) * 2.0f - 1.0f) * u_BoxExtents.z
    );
    p.Velocity = float3(0.0f, u_Speed, 0.0f);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreatePointSpawnModule()
	{
		VfxModule m;
		m.Id = "mod.spawn.point";
		m.Name = "Point Spawn";
		m.Description = "Emit particles from a single origin in a specified direction";
		m.Stage = VfxModuleStage::Spawn;
		m.Enabled = true;

		m.Parameters = {
			{ "Speed", VfxParamType::Float, 5.0f, {}, 0, false, 0.0f, 50.0f, 0.2f, "Emission speed" }
		};

		m.SlangSource = R"(
    // [Module: PointSpawn]
    p.Position = float3(0.0f);
    p.Velocity = float3(0.0f, u_Speed, 0.0f);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateGravityModule()
	{
		VfxModule m;
		m.Id = "mod.update.gravity";
		m.Name = "Gravity Force";
		m.Description = "Apply a constant 3D gravity acceleration vector to particles";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;

		m.Parameters = {
			{ "Gravity", VfxParamType::Vec3, 0.0f, glm::vec4(0.0f, -9.8f, 0.0f, 0.0f), 0, false, -50.0f, 50.0f, 0.2f, "[Gx, Gy, Gz]" }
		};

		m.SlangSource = R"(
    // [Module: GravityForce]
    p.Velocity += u_Gravity.xyz * dt;
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateLinearDragModule()
	{
		VfxModule m;
		m.Id = "mod.update.drag";
		m.Name = "Air Drag";
		m.Description = "Simulate air drag in a fluid medium, resisting high-speed motion";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;

		m.Parameters = {
			{ "LinearDrag", VfxParamType::Float, 0.5f, {}, 0, false, 0.0f, 10.0f, 0.05f, "Air drag coefficient" }
		};

		m.SlangSource = R"(
    // [Module: LinearDrag]
    p.Velocity *= max(0.0f, 1.0f - u_LinearDrag * dt);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateCurlNoiseModule()
	{
		VfxModule m;
		m.Id = "mod.update.curl_noise";
		m.Name = "Curl Noise Turbulence";
		m.Description = "Drive realistic fluid turbulence using a divergence-free 3D curl-noise field";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;

		m.Parameters = {
			{ "NoiseStrength", VfxParamType::Float, 3.0f, {}, 0, false, 0.0f, 30.0f, 0.2f, "Noise force strength", true, "TurbulenceStrength" },
			{ "NoiseFrequency", VfxParamType::Float, 0.8f, {}, 0, false, 0.05f, 10.0f, 0.05f, "Spatial sampling frequency (wavelength scale)" }
		};

		m.SlangSource = R"(
    float3 curl = CurlNoise3D(p.Position * u_NoiseFrequency);
    p.Velocity += curl * (u_NoiseStrength * dt);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreatePointAttractorModule()
	{
		VfxModule m;
		m.Id = "mod.update.attractor";
		m.Name = "Point Attractor";
		m.Description = "Apply an inverse-square gravity attraction (or repulsion) field around a 3D point";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;

		m.Parameters = {
			{ "AttractorCenter", VfxParamType::Vec3, 0.0f, glm::vec4(0.0f, 1.0f, 0.0f, 0.0f), 0, false, -50.0f, 50.0f, 0.1f, "Gravity center (3D)", true, "AttractorPos" },
			{ "AttractorStrength", VfxParamType::Float, 12.0f, {}, 0, false, -50.0f, 100.0f, 0.5f, "Gravity strength (positive attracts, negative repels)", true, "AttractorMass" },
			{ "MinDistance", VfxParamType::Float, 0.2f, {}, 0, false, 0.01f, 5.0f, 0.05f, "Singularity minimum distance (prevents division by near-zero)" }
		};

		m.SlangSource = R"(
    float3 toCenter = u_AttractorCenter.xyz - p.Position;
    float distSq = max(dot(toCenter, toCenter), u_MinDistance * u_MinDistance);
    float3 pullDir = normalize(toCenter);
    p.Velocity += pullDir * (u_AttractorStrength / distSq) * dt;
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateVortexModule()
	{
		VfxModule m;
		m.Id = "mod.update.vortex";
		m.Name = "Vortex Field";
		m.Description = "Drive particles in a tangential tornado motion around a 3D axis";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;

		m.Parameters = {
			{ "VortexAxis", VfxParamType::Vec3, 0.0f, glm::vec4(0.0f, 1.0f, 0.0f, 0.0f), 0, false, -1.0f, 1.0f, 0.05f, "Vortex rotation axis" },
			{ "VortexStrength", VfxParamType::Float, 4.0f, {}, 0, false, -30.0f, 30.0f, 0.2f, "Tangential angular velocity" }
		};

		m.SlangSource = R"(
    float3 normAxis = normalize(u_VortexAxis.xyz);
    float3 tangential = cross(normAxis, p.Position);
    p.Velocity += tangential * (u_VortexStrength * dt);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateSolveVelocityModule()
	{
		VfxModule m;
		m.Id = "mod.update.solve_velocity";
		m.Name = "Solve Velocity & Life";
		m.Description = "Integrate velocity with Euler steps, decrement lifetime, and compute normalized age";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;

		m.Parameters = {
			{ "SpeedDamping", VfxParamType::Float, 0.0f, {}, 0, false, 0.0f, 5.0f, 0.05f, "Velocity damping" }
		};

		m.SlangSource = R"(
    p.Position += p.Velocity * dt;
    p.Life -= dt;
    if (u_SpeedDamping > 0.001f)
        p.Velocity *= max(0.0f, 1.0f - u_SpeedDamping * dt);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateCustomSlangModule(const std::string& customName)
	{
		VfxModule m;
		m.Id = "mod.custom." + std::to_string(rand() % 100000);
		m.Name = customName.empty() ? "Custom Slang" : customName;
		m.Description = "User-authored Slang compute module for custom particle behavior.";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.IsCustom = true;

		m.Parameters = {
			{ "CustomGain", VfxParamType::Float, 2.0f, {}, 0, false, 0.0f, 20.0f, 0.1f, "Custom gain factor", true, "CustomGain" }
		};

		m.SlangSource = R"(
    // [Custom Slang Code Block]
    float wave = sin(p.Position.y * 3.0f + p.Life * 4.0f);
    p.Velocity.x += wave * (u_CustomGain * dt);
    p.Velocity.z += cos(p.Position.y * 3.0f + p.Life * 4.0f) * (u_CustomGain * dt);
)";
		return m;
	}

		// =========================================================================
	// =========================================================================

	VfxModule VfxModuleLibrary::CreateSpawnRateModule(float rate, uint32_t maxParticles)
	{
		VfxModule m;
		m.Id = "mod.emitter.spawn_rate";
		m.Name = "Spawn Rate";
		m.Description = "Controls continuous particle emission per second and maximum capacity (fire/smoke/fountain/sparks)";
		m.Stage = VfxModuleStage::Emitter;
		m.Enabled = true;
		m.Parameters = {
			{ "SpawnRate", VfxParamType::Float, rate, {}, 0, false, 0.0f, 20000.0f, 1.0f, "Particles emitted per second (/s)", true, "EmissionRate" },
			{ "MaxParticles", VfxParamType::Float, static_cast<float>(maxParticles), {}, 0, false, 1.0f, 100000.0f, 10.0f, "(Max Particles)", true, "MaxParticles" }
		};
		m.SlangSource = R"(
    // [Module: SpawnRate]
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateSpawnBurstModule(uint32_t count, float time, uint32_t maxParticles)
	{
		VfxModule m;
		m.Id = "mod.emitter.spawn_burst";
		m.Name = "Spawn Burst";
		m.Description = "Burst a fixed number of particles at a specific time (Count=1 for sigils/shields/rings with no emission overhead)";
		m.Stage = VfxModuleStage::Emitter;
		m.Enabled = true;
		m.Parameters = {
			{ "SpawnCount", VfxParamType::Float, static_cast<float>(count), {}, 0, false, 1.0f, 10000.0f, 1.0f, "Burst particle count (1 for a single sigil/shield)", true, "BurstCount" },
			{ "SpawnTime", VfxParamType::Float, time, {}, 0, false, 0.0f, 99999.0f, 0.1f, "Burst trigger time (s)" },
			{ "MaxParticles", VfxParamType::Float, static_cast<float>(maxParticles), {}, 0, false, 1.0f, 100000.0f, 10.0f, "(Max Particles)", true, "MaxParticles" }
		};
		m.SlangSource = R"(
    // [Module: SpawnBurst]
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateInitParticleModule(float lifetime, float sizeStart, float sizeEnd)
	{
		VfxModule m;
		m.Id = "mod.spawn.init_particle";
		m.Name = "Initialize Particle";
		m.Description = "Set the base lifetime, initial size, and color gradient at spawn";
		m.Stage = VfxModuleStage::Spawn;
		m.Enabled = true;
		m.Parameters = {
			{ "Lifetime", VfxParamType::Float, lifetime, {}, 0, false, 0.01f, 99999.0f, 0.1f, "Base particle lifetime (s)", true, "Lifetime" },
			{ "SizeStart", VfxParamType::Float, sizeStart, {}, 0, false, 0.01f, 20.0f, 0.05f, "Initial size at spawn", true, "SizeStart" },
			{ "SizeEnd", VfxParamType::Float, sizeEnd, {}, 0, false, 0.01f, 20.0f, 0.05f, "Final size at death", true, "SizeEnd" },
			{ "ColorStart", VfxParamType::Vec4, 0.0f, glm::vec4(1.0f, 0.8f, 0.3f, 1.0f), 0, false, 0.0f, 1.0f, 0.05f, "RGBA" },
			{ "ColorEnd", VfxParamType::Vec4, 0.0f, glm::vec4(1.0f, 0.2f, 0.0f, 0.0f), 0, false, 0.0f, 1.0f, 0.05f, "RGBA" }
		};
		m.SlangSource = R"(
    // [Module: InitializeParticle]
    p.MaxLife = u_Lifetime;
    p.Life = u_Lifetime;
    p.Size = float2(u_SizeStart);
    p.Color = u_ColorStart;
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateRotationOverLifeModule(float rotSpeed, float initRot)
	{
		VfxModule m;
		m.Id = "mod.update.rotation_over_life";
		m.Name = "Rotation Over Life";
		m.Description = "Angular velocity over lifetime (rad/s).";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.Parameters = {
			{ "RotationSpeed", VfxParamType::Float, rotSpeed, {}, 0, false, -30.0f, 30.0f, 0.1f, "(rad/s)" },
			{ "InitialRotation", VfxParamType::Float, initRot, {}, 0, false, -3.14159f, 3.14159f, 0.05f, "(rad)" }
		};
		m.SlangSource = R"(
    // [Module: Rotation Over Life]
    p.Rotation += u_RotationSpeed * dt;
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateVortexTornadoModule(float vortexStrength, float upwardBuoyancy, float coneExpansion)
	{
		VfxModule m;
		m.Id = "mod.update.vortex_tornado";
		m.Name = "Vortex Tornado";
		m.Description = "Simulate tornado dynamics: tangential rotation, conical expansion, and strong upward thermal lift";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.Parameters = {
			{ "VortexStrength", VfxParamType::Float, vortexStrength, {}, 0, false, -50.0f, 50.0f, 0.5f, "Tangential angular velocity" },
			{ "UpwardBuoyancy", VfxParamType::Float, upwardBuoyancy, {}, 0, false, 0.0f, 30.0f, 0.2f, "Upward thermal lift acceleration" },
			{ "ConeExpansion", VfxParamType::Float, coneExpansion, {}, 0, false, 0.0f, 5.0f, 0.05f, "(dr/dy)" }
		};
		m.SlangSource = R"(
    // [Module: Vortex Tornado]
    float r = length(p.Position.xz);
    if (r > 0.01f)
    {
        float3 tangent = cross(float3(0.0f, 1.0f, 0.0f), normalize(float3(p.Position.x, 0.0f, p.Position.z)));
        p.Velocity.xz += tangent.xz * (u_VortexStrength * dt);
    }
    p.Velocity.y += u_UpwardBuoyancy * dt;
    p.Velocity.xz += normalize(p.Position.xz) * (u_ConeExpansion * max(0.0f, p.Velocity.y) * dt);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateShockwaveExpansionModule(float expansionSpeed, float maxRadius, float dissipationRate)
	{
		VfxModule m;
		m.Id = "mod.update.shockwave_expansion";
		m.Name = "Shockwave Expansion";
		m.Description = "Simulate a ground shockwave ring expanding radially with ease-out opacity decay";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.Parameters = {
			{ "ExpansionSpeed", VfxParamType::Float, expansionSpeed, {}, 0, false, 0.1f, 30.0f, 0.2f, "Shockwave expansion rate (m/s)" },
			{ "MaxRadius", VfxParamType::Float, maxRadius, {}, 0, false, 0.5f, 50.0f, 0.5f, "Maximum outer ring size" },
			{ "DissipationRate", VfxParamType::Float, dissipationRate, {}, 0, false, 0.0f, 10.0f, 0.1f, "Opacity decay rate" }
		};
		m.SlangSource = R"(
    // [Module: Shockwave Expansion]
    float normLife = clamp(1.0f - (p.Life / max(0.001f, p.MaxLife)), 0.0f, 1.0f);
    p.Size = float2(lerp(0.5f, u_MaxRadius, sqrt(normLife)));
    p.Color.a *= max(0.0f, 1.0f - normLife * u_DissipationRate);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateFlipbookModule(uint32_t tilesX, uint32_t tilesY, float fps, bool loop)
	{
		VfxModule m;
		m.Id = "mod.render.flipbook";
		m.Name = "SubUV Flipbook";
		m.Description = "Flipbook UV animation over lifetime.";
		m.Stage = VfxModuleStage::Render;
		m.Enabled = true;
		m.Parameters = {
			{ "TilesX", VfxParamType::Float, static_cast<float>(tilesX), {}, 0, false, 1.0f, 16.0f, 1.0f, "Sheet columns" },
			{ "TilesY", VfxParamType::Float, static_cast<float>(tilesY), {}, 0, false, 1.0f, 16.0f, 1.0f, "Sheet rows" },
			{ "FPS", VfxParamType::Float, fps, {}, 0, false, 1.0f, 60.0f, 1.0f, "Frame playback rate" },
			{ "AnimationMode", VfxParamType::Float, loop ? 0.0f : 1.0f, {}, 0, false, 0.0f, 1.0f, 1.0f, "Animation mode (0 = looping FPS, 1 = normalized lifetime one-shot)" }
		};
		m.SlangSource = R"(
    // [Module: Flipbook]
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateSpriteRendererModule(bool additive, bool horizontal, float emissive)
	{
		VfxModule m;
		m.Id = "mod.render.sprite";
		m.Name = "Sprite Renderer";
		m.Description = "Configure blend mode (additive/alpha), emissive intensity, and billboard orientation (camera/ground)";
		m.Stage = VfxModuleStage::Render;
		m.Enabled = true;
		m.Parameters = {
			{ "BlendMode", VfxParamType::Float, additive ? 1.0f : 0.0f, {}, 0, false, 0.0f, 1.0f, 1.0f, "Blend mode (0 = AlphaBlend, 1 = Additive)" },
			{ "FacingMode", VfxParamType::Float, horizontal ? 1.0f : 0.0f, {}, 0, false, 0.0f, 1.0f, 1.0f, "Billboard orientation (0 = camera-aligned, 1 = horizontal)" },
			{ "EmissiveBoost", VfxParamType::Float, emissive, {}, 0, false, 0.1f, 20.0f, 0.1f, "HDR", true, "EmissiveBoost" }
		};
		m.SlangSource = R"(
    // [Module: SpriteRenderer]
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateRingSpawnModule(float radius, float initialSpeed)
	{
		VfxModule m;
		m.Id = "mod.spawn.ring";
		m.Name = "Ring Spawn";
		m.Description = "Spawn particles along a horizontal 3D ring (sigil/shield/ring/frost nova)";
		m.Stage = VfxModuleStage::Spawn;
		m.Enabled = true;
		m.Parameters = {
			{ "RingRadius", VfxParamType::Float, radius, {}, 0, false, 0.1f, 20.0f, 0.1f, "Ring spawn radius (m)" },
			{ "InitialSpeed", VfxParamType::Float, initialSpeed, {}, 0, false, 0.0f, 50.0f, 0.2f, "Vertical emission speed (m/s)" }
		};
		m.SlangSource = R"(
    float u = Hash1D(particleId * 11u + 3u);
    float phi = 6.2831853f * u;
    p.Position = float3(cos(phi) * u_RingRadius, 0.0f, sin(phi) * u_RingRadius);
    p.Velocity = float3(0.0f, u_InitialSpeed, 0.0f);
)";
		return m;
	}

	
	VfxModule VfxModuleLibrary::CreateBeamSpawnModule(const glm::vec3& start, const glm::vec3& end, float jitterStrength, float jitterFreq)
	{
		VfxModule m;
		m.Id = "mod.spawn.beam";
		m.Name = "Plasma Lightning Beam";
		m.Description = "Generate a continuous plasma beam and high-voltage arcing between two points (laser/Tesla arc)";
		m.Stage = VfxModuleStage::Spawn;
		m.Enabled = true;
		m.Parameters = {
			{ "BeamStart", VfxParamType::Vec3, 0.0f, glm::vec4(start, 0.0f), 0, false, -50.0f, 50.0f, 0.1f, "(Start)" },
			{ "BeamEnd", VfxParamType::Vec3, 0.0f, glm::vec4(end, 0.0f), 0, false, -50.0f, 50.0f, 0.1f, "(Target)" },
			{ "JitterStrength", VfxParamType::Float, jitterStrength, {}, 0, false, 0.0f, 5.0f, 0.05f, "Arc jitter amplitude (m)" },
			{ "JitterFreq", VfxParamType::Float, jitterFreq, {}, 0, false, 1.0f, 100.0f, 1.0f, "Arc polyline frequency" }
		};
		m.SlangSource = R"(
    float t = Hash1D(particleId * 17u + 5u);
    float3 beamDir = u_BeamEnd - u_BeamStart;
    float beamLen = length(beamDir);
    float3 beamNorm = (beamLen > 1e-4f) ? (beamDir / beamLen) : float3(0, 0, 1);
    float3 upRef = (abs(beamNorm.y) > 0.9f) ? float3(1, 0, 0) : float3(0, 1, 0);
    float3 perpU = normalize(cross(beamNorm, upRef));
    float3 perpV = cross(beamNorm, perpU);

    float envelope = sin(t * 3.14159265f);
    float seedX = Hash1D(particleId * 31u + 7u) * 6.28318f;
    float seedY = Hash1D(particleId * 47u + 13u) * 6.28318f;
    float jx = sin(t * u_JitterFreq + seedX);
    float jy = cos(t * u_JitterFreq * 1.37f + seedY);

    p.Position = lerp(u_BeamStart, u_BeamEnd, t) + (perpU * jx + perpV * jy) * (u_JitterStrength * envelope);
    p.Velocity = beamNorm * 15.0f;
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateScaleOverLifeModule(float startScale, float endScale)
	{
		VfxModule m;
		m.Id = "mod.update.scale_over_life";
		m.Name = "Scale Over Life";
		m.Description = "Scale particle size over normalized lifetime (0-1) to expand or shrink";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.Parameters = {
			{ "StartScale", VfxParamType::Float, startScale, {}, 0, false, 0.0f, 20.0f, 0.05f, "Initial size multiplier" },
			{ "EndScale", VfxParamType::Float, endScale, {}, 0, false, 0.0f, 20.0f, 0.05f, "Final size multiplier" }
		};
		m.SlangSource = R"(
    // [Module: Scale Over Life]
    float normLife = clamp(1.0f - (p.Life / max(0.001f, p.MaxLife)), 0.0f, 1.0f);
    p.Size = lerp(u_StartScale, u_EndScale, normLife);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateColorOverLifeModule(const glm::vec4& colorStart, const glm::vec4& colorEnd)
	{
		VfxModule m;
		m.Id = "mod.update.color_over_life";
		m.Name = "Color Over Life";
		m.Description = "Gradient color and opacity over particle lifetime";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.Parameters = {
			{ "ColorStart", VfxParamType::Vec4, 1.0f, colorStart, 0, false, 0.0f, 1.0f, 0.01f, "(RGBA)" },
			{ "ColorEnd", VfxParamType::Vec4, 1.0f, colorEnd, 0, false, 0.0f, 1.0f, 0.01f, "(RGBA)" }
		};
		m.SlangSource = R"(
    // [Module: Color Over Life]
    float normLife = clamp(1.0f - (p.Life / max(0.001f, p.MaxLife)), 0.0f, 1.0f);
    p.Color = lerp(u_ColorStart, u_ColorEnd, normLife);
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateOrbitModule(float speed, const glm::vec3& axis, const glm::vec3& center)
	{
		VfxModule m;
		m.Id = "mod.update.orbit";
		m.Name = "Orbit Around Center";
		m.Description = "Orbit steadily around a center point and axis (shield/ring/rune)";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.Parameters = {
			{ "OrbitSpeed", VfxParamType::Float, speed, {}, 0, false, -30.0f, 30.0f, 0.2f, "Orbital tangential angular rate" },
			{ "OrbitAxis", VfxParamType::Vec3, 1.0f, glm::vec4(axis, 0.0f), 0, false, -1.0f, 1.0f, 0.1f, "Orbital rotation axis" },
			{ "OrbitCenter", VfxParamType::Vec3, 1.0f, glm::vec4(center, 0.0f), 0, false, -50.0f, 50.0f, 0.5f, "Orbital geometric center" }
		};
		m.SlangSource = R"(
    // [Module: Orbit Around Center]
    float3 toCenter = p.Position - u_OrbitCenter.xyz;
    float dist = length(toCenter);
    if (dist > 0.01f)
    {
        float3 tangent = cross(u_OrbitAxis.xyz, normalize(toCenter));
        p.Velocity = tangent * u_OrbitSpeed;
    }
)";
		return m;
	}

	VfxModule VfxModuleLibrary::CreateJitterModule(float jitterStrength, float jitterSpeed)
	{
		VfxModule m;
		m.Id = "mod.update.jitter";
		m.Name = "Jitter / Electric Arc";
		m.Description = "High-frequency spatial jitter for lightning arcs and energy flicker";
		m.Stage = VfxModuleStage::Update;
		m.Enabled = true;
		m.Parameters = {
			{ "JitterStrength", VfxParamType::Float, jitterStrength, {}, 0, false, 0.0f, 10.0f, 0.1f, "Jitter amplitude" },
			{ "JitterSpeed", VfxParamType::Float, jitterSpeed, {}, 0, false, 1.0f, 100.0f, 1.0f, "Jitter frequency" }
		};
		m.SlangSource = R"(
    // [Module: Jitter / Electric Arc]
    float3 jNoise = Noise3D(p.Position * 4.0f + float3(p.Life * u_JitterSpeed, 0, 0));
    p.Position += jNoise * (u_JitterStrength * dt);
)";
		return m;
	}

	std::vector<VfxModule> VfxModuleLibrary::GetBuiltinModules()
	{
		return {
			CreateSpawnRateModule(),
			CreateSpawnBurstModule(),
			CreateInitParticleModule(),
			CreateConeSpawnModule(),
			CreateSphereSpawnModule(),
			CreateBoxSpawnModule(),
			CreatePointSpawnModule(),
			CreateRingSpawnModule(),
			CreateGravityModule(),
			CreateLinearDragModule(),
			CreateCurlNoiseModule(),
			CreatePointAttractorModule(),
			CreateVortexModule(),
			CreateOrbitModule(),
			CreateScaleOverLifeModule(),
			CreateColorOverLifeModule(),
			CreateJitterModule(),
			CreateRotationOverLifeModule(),
			CreateVortexTornadoModule(),
			CreateShockwaveExpansionModule(),
			CreateFlipbookModule(),
			CreateSolveVelocityModule(),
			CreateSpriteRendererModule(),
			CreateCustomSlangModule("(Custom Slang Block)")
		};
	}

	std::vector<VfxModule> VfxModuleLibrary::CreateDefaultEmitterModuleStack()
	{
		return {
			CreateSpawnRateModule(50.0f),
			CreateInitParticleModule(2.0f, 0.4f, 0.05f),
			CreateConeSpawnModule(),
			CreateGravityModule(),
			CreateLinearDragModule(),
			CreateCurlNoiseModule(),
			CreateRotationOverLifeModule(),
			CreateVortexTornadoModule(),
			CreateShockwaveExpansionModule(),
			CreateFlipbookModule(),
			CreateSolveVelocityModule(),
			CreateSpriteRendererModule(true, false, 2.0f)
		};
	}

	// =========================================================================
	// =========================================================================

	std::string VfxModule::SerializeToYaml() const
	{
		YAML::Emitter out;
		out << YAML::BeginMap;
		out << YAML::Key << "Id" << YAML::Value << Id;
		out << YAML::Key << "Name" << YAML::Value << Name;
		out << YAML::Key << "Description" << YAML::Value << Description;
		out << YAML::Key << "Stage" << YAML::Value << (Stage == VfxModuleStage::Emitter ? "Emitter" : (Stage == VfxModuleStage::Spawn ? "Spawn" : (Stage == VfxModuleStage::Update ? "Update" : "Render")));
		out << YAML::Key << "Enabled" << YAML::Value << Enabled;
		out << YAML::Key << "IsCustom" << YAML::Value << IsCustom;
		out << YAML::Key << "SlangSource" << YAML::Value << SlangSource;

		if (!Parameters.empty())
		{
			out << YAML::Key << "Parameters" << YAML::Value << YAML::BeginSeq;
			for (const auto& p : Parameters)
			{
				out << YAML::BeginMap;
				out << YAML::Key << "Name" << YAML::Value << p.Name;
				out << YAML::Key << "Type" << YAML::Value << static_cast<int>(p.Type);
				out << YAML::Key << "Mode" << YAML::Value << static_cast<int>(p.Mode);
				out << YAML::Key << "RandomMin" << YAML::Value << p.RandomMin;
				out << YAML::Key << "RandomMax" << YAML::Value << p.RandomMax;
				out << YAML::Key << "RandomMinVec" << YAML::Value << YAML::Flow << YAML::BeginSeq << p.RandomMinVec.x << p.RandomMinVec.y << p.RandomMinVec.z << p.RandomMinVec.w << YAML::EndSeq;
				out << YAML::Key << "RandomMaxVec" << YAML::Value << YAML::Flow << YAML::BeginSeq << p.RandomMaxVec.x << p.RandomMaxVec.y << p.RandomMaxVec.z << p.RandomMaxVec.w << YAML::EndSeq;
				out << YAML::Key << "SplitAxes" << YAML::Value << p.SplitAxes;
				out << YAML::Key << "SplitColor" << YAML::Value << p.SplitColor;
				out << YAML::Key << "CurveExpanded" << YAML::Value << p.CurveExpanded;
				out << YAML::Key << "AlphaCurveExpanded" << YAML::Value << p.AlphaCurveExpanded;
				if (p.SplitColor && p.AlphaCurve.KeyframeCount() > 0)
				{
					out << YAML::Key << "AlphaCurveYaml" << YAML::Value << p.AlphaCurve.SerializeToYaml();
				}
				if (p.Mode == VfxParamMode::Curve && p.Curve.KeyframeCount() > 0)
				{
					out << YAML::Key << "CurveYaml" << YAML::Value << p.Curve.SerializeToYaml();
				}
				out << YAML::Key << "FloatVal" << YAML::Value << p.FloatVal;
				out << YAML::Key << "VecVal" << YAML::Value << YAML::Flow << YAML::BeginSeq << p.VecVal.x << p.VecVal.y << p.VecVal.z << p.VecVal.w << YAML::EndSeq;
				out << YAML::Key << "IntVal" << YAML::Value << p.IntVal;
				out << YAML::Key << "BoolVal" << YAML::Value << p.BoolVal;
				out << YAML::Key << "Min" << YAML::Value << p.Min;
				out << YAML::Key << "Max" << YAML::Value << p.Max;
				out << YAML::Key << "Step" << YAML::Value << p.Step;
				out << YAML::Key << "Tooltip" << YAML::Value << p.Tooltip;
				out << YAML::Key << "IsExposed" << YAML::Value << p.IsExposed;
				out << YAML::Key << "ExposedName" << YAML::Value << p.ExposedName;
				out << YAML::EndMap;
			}
			out << YAML::EndSeq;
		}
		out << YAML::EndMap;
		return out.c_str();
	}

	bool VfxModule::DeserializeFromYaml(const std::string& yamlStr, VfxModule& outMod)
	{
		try
		{
			YAML::Node mNode = YAML::Load(yamlStr);
			if (!mNode.IsMap()) return false;
			if (mNode["Id"]) outMod.Id = mNode["Id"].as<std::string>();
			if (mNode["Name"]) outMod.Name = mNode["Name"].as<std::string>();
			if (mNode["Description"]) outMod.Description = mNode["Description"].as<std::string>();
			if (mNode["Stage"])
			{
				std::string st = mNode["Stage"].as<std::string>();
				if (st == "Emitter") outMod.Stage = VfxModuleStage::Emitter;
				else if (st == "Spawn") outMod.Stage = VfxModuleStage::Spawn;
				else if (st == "Render") outMod.Stage = VfxModuleStage::Render;
				else outMod.Stage = VfxModuleStage::Update;
			}
			if (mNode["Enabled"]) outMod.Enabled = mNode["Enabled"].as<bool>();
			if (mNode["IsCustom"]) outMod.IsCustom = mNode["IsCustom"].as<bool>();
			if (mNode["SlangSource"]) outMod.SlangSource = mNode["SlangSource"].as<std::string>();

			outMod.Parameters.clear();
			if (const auto pSeq = mNode["Parameters"])
			{
				if (pSeq.IsSequence())
				{
					for (size_t j = 0; j < pSeq.size(); ++j)
					{
						const auto pNode = pSeq[j];
						VfxModuleParam p;
						if (pNode["Name"]) p.Name = pNode["Name"].as<std::string>();
						if (pNode["Type"]) p.Type = static_cast<VfxParamType>(pNode["Type"].as<int>());
						if (pNode["Mode"]) p.Mode = static_cast<VfxParamMode>(pNode["Mode"].as<int>());
						if (pNode["RandomMin"]) p.RandomMin = pNode["RandomMin"].as<float>();
						if (pNode["RandomMax"]) p.RandomMax = pNode["RandomMax"].as<float>();
						if (pNode["RandomMinVec"] && pNode["RandomMinVec"].IsSequence() && pNode["RandomMinVec"].size() >= 4)
						{
							p.RandomMinVec = glm::vec4(
								pNode["RandomMinVec"][0].as<float>(),
								pNode["RandomMinVec"][1].as<float>(),
								pNode["RandomMinVec"][2].as<float>(),
								pNode["RandomMinVec"][3].as<float>()
							);
						}
						if (pNode["RandomMaxVec"] && pNode["RandomMaxVec"].IsSequence() && pNode["RandomMaxVec"].size() >= 4)
						{
							p.RandomMaxVec = glm::vec4(
								pNode["RandomMaxVec"][0].as<float>(),
								pNode["RandomMaxVec"][1].as<float>(),
								pNode["RandomMaxVec"][2].as<float>(),
								pNode["RandomMaxVec"][3].as<float>()
							);
						}
						if (pNode["CurveYaml"]) p.Curve.DeserializeFromYaml(pNode["CurveYaml"].as<std::string>());
						p.EnsureCurve();
						if (pNode["SplitAxes"]) p.SplitAxes = pNode["SplitAxes"].as<bool>();
						if (pNode["SplitColor"]) p.SplitColor = pNode["SplitColor"].as<bool>();
						if (pNode["CurveExpanded"]) p.CurveExpanded = pNode["CurveExpanded"].as<bool>();
						if (pNode["AlphaCurveExpanded"]) p.AlphaCurveExpanded = pNode["AlphaCurveExpanded"].as<bool>();
						if (pNode["AlphaCurveYaml"]) p.AlphaCurve.DeserializeFromYaml(pNode["AlphaCurveYaml"].as<std::string>());
						if (pNode["FloatVal"]) p.FloatVal = pNode["FloatVal"].as<float>();
						if (pNode["VecVal"] && pNode["VecVal"].IsSequence() && pNode["VecVal"].size() >= 4)
						{
							p.VecVal = glm::vec4(
								pNode["VecVal"][0].as<float>(),
								pNode["VecVal"][1].as<float>(),
								pNode["VecVal"][2].as<float>(),
								pNode["VecVal"][3].as<float>()
							);
						}
						if (pNode["IntVal"]) p.IntVal = pNode["IntVal"].as<int>();
						if (pNode["BoolVal"]) p.BoolVal = pNode["BoolVal"].as<bool>();
						if (pNode["Min"]) p.Min = pNode["Min"].as<float>();
						if (pNode["Max"]) p.Max = pNode["Max"].as<float>();
						if (pNode["Step"]) p.Step = pNode["Step"].as<float>();
						if (pNode["Tooltip"]) p.Tooltip = pNode["Tooltip"].as<std::string>();
						if (pNode["IsExposed"]) p.IsExposed = pNode["IsExposed"].as<bool>();
						if (pNode["ExposedName"]) p.ExposedName = pNode["ExposedName"].as<std::string>();
						outMod.Parameters.push_back(p);
					}
				}
			}
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	// =========================================================================
	// =========================================================================

	std::filesystem::path VfxModuleLibrary::GetProjectModulesDirectory()
	{
		return Paths::AssetRoot() / "vfx" / "modules";
	}

	std::vector<VfxModule> VfxModuleLibrary::LoadProjectCustomModules()
	{
		std::vector<VfxModule> result;
		std::error_code ec;

		const auto scanDir = [&](const std::filesystem::path& dir) {
			if (!std::filesystem::exists(dir, ec)) return;
			for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
			{
				if (entry.is_regular_file(ec) && entry.path().extension() == ".wvfxmod")
				{
					std::ifstream in(entry.path());
					if (in.is_open())
					{
						std::stringstream ss;
						ss << in.rdbuf();
						VfxModule mod;
						if (VfxModule::DeserializeFromYaml(ss.str(), mod))
						{
							mod.IsCustom = true;
							if (mod.Id.empty())
							{
								mod.Id = "mod.custom." + entry.path().stem().string();
							}
							bool exists = false;
							for (const auto& existing : result)
							{
								if (existing.Id == mod.Id || existing.Name == mod.Name)
								{
									exists = true;
									break;
								}
							}
							if (!exists)
							{
								result.push_back(mod);
							}
						}
					}
				}
			}
		};

		scanDir(GetProjectModulesDirectory());

		scanDir(Paths::EngineContentRoot() / "vfx" / "modules");

		return result;
	}

	bool VfxModuleLibrary::SaveProjectCustomModule(const VfxModule& mod)
	{
		std::error_code ec;
		auto dir = GetProjectModulesDirectory();
		std::filesystem::create_directories(dir, ec);

		std::string safeName;
		for (char c : mod.Name)
		{
			if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
				safeName += '_';
			else
				safeName += c;
		}
		if (safeName.empty())
		{
			safeName = mod.Id.empty() ? "CustomModule" : mod.Id;
		}

		auto filepath = dir / (safeName + ".wvfxmod");
		std::ofstream out(filepath);
		if (!out.is_open()) return false;

		out << mod.SerializeToYaml();
		return true;
	}

	bool VfxModuleLibrary::DeleteProjectCustomModule(const std::string& moduleIdOrName)
	{
		std::error_code ec;
		auto dir = GetProjectModulesDirectory();
		if (!std::filesystem::exists(dir, ec)) return false;

		for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
		{
			if (entry.is_regular_file(ec) && entry.path().extension() == ".wvfxmod")
			{
				if (entry.path().stem().string() == moduleIdOrName)
				{
					return std::filesystem::remove(entry.path(), ec);
				}

				std::ifstream in(entry.path());
				if (in.is_open())
				{
					std::stringstream ss;
					ss << in.rdbuf();
					in.close();
					VfxModule mod;
					if (VfxModule::DeserializeFromYaml(ss.str(), mod))
					{
						if (mod.Id == moduleIdOrName || mod.Name == moduleIdOrName)
						{
							return std::filesystem::remove(entry.path(), ec);
						}
					}
				}
			}
		}
		return false;
	}
}
