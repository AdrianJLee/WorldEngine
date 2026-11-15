#pragma once

#include "World/Core/Export.h"
#include "World/Math/Curve/CubicBezierCurve.h"
#include <glm/glm.hpp>
#include <string>
#include <filesystem>
#include <vector>
#include <unordered_map>
#include <cstdint>

namespace World
{
	enum class VfxModuleStage : uint8_t
	{
		Emitter = 0,
		Spawn = 1,
		Update = 2,
		Render = 3
	};

	enum class VfxParamType : uint8_t
	{
		Float = 0,
		Vec2 = 1,
		Vec3 = 2,
		Vec4 = 3,
		Bool = 4,
		Int = 5
	};

	enum class VfxParamMode : uint8_t
	{
		Constant = 0,
		RandomRange = 1,
		Curve = 2
	};

	struct WLD_API VfxModuleParam
	{
		std::string Name;
		VfxParamType Type = VfxParamType::Float;
		float FloatVal = 0.0f;
		glm::vec4 VecVal { 0.0f };
		int IntVal = 0;
		bool BoolVal = false;
		float Min = 0.0f;
		float Max = 100.0f;
		float Step = 0.1f;
		std::string Tooltip;

		bool IsExposed = false;
		std::string ExposedName;

		VfxParamMode Mode = VfxParamMode::Constant;
		float RandomMin = 0.0f;
		float RandomMax = 1.0f;
		CubicBezierCurve Curve;
		bool CurveExpanded = true;
		glm::vec4 RandomMinVec { 0.0f };
		glm::vec4 RandomMaxVec { 1.0f };

		bool SplitAxes = false;
		VfxParamMode AxisMode[3] { VfxParamMode::Constant, VfxParamMode::Constant, VfxParamMode::Constant };
		float AxisRandomMin[3] { -10.0f, -10.0f, -10.0f };
		float AxisRandomMax[3] { 10.0f, 10.0f, 10.0f };
		CubicBezierCurve AxisCurve[3];
		bool AxisCurveExpanded[3] { false, false, false };
		int ActiveAxisCurveChannel = 0;

		bool SplitColor = false;
		VfxParamMode ColorMode[4] { VfxParamMode::Constant, VfxParamMode::Constant, VfxParamMode::Constant, VfxParamMode::Constant };
		float ColorRandomMin[4] { 0.0f, 0.0f, 0.0f, 0.0f };
		float ColorRandomMax[4] { 1.0f, 1.0f, 1.0f, 1.0f };
		CubicBezierCurve ColorCurves[4];
		bool ColorCurveExpanded[4] { false, false, false, false };
		int ActiveColorCurveChannel = 0;

		VfxParamMode AlphaMode = VfxParamMode::Curve;
		float AlphaVal = 1.0f;
		float AlphaRandomMin = 0.0f;
		float AlphaRandomMax = 1.0f;
		CubicBezierCurve AlphaCurve;
		bool AlphaCurveExpanded = false;

		std::string GetUniformName() const
		{
			return "u_" + (IsExposed && !ExposedName.empty() ? ExposedName : Name);
		}

		void EnsureCurve()
		{
			if (Curve.KeyframeCount() == 0)
			{
				Curve = CubicBezierCurve::EaseOut();
				Curve.PrecomputeLut(256);
			}
		}

		void EnsureColorCurves()
		{
			if (ColorCurves[0].KeyframeCount() == 0)
			{
				float r = (VecVal.x > 0.0f || VecVal.y > 0.0f || VecVal.z > 0.0f) ? VecVal.x : 1.0f;
				ColorCurves[0] = CubicBezierCurve::Linear();
				if (ColorCurves[0].KeyframeCount() >= 2)
				{
					ColorCurves[0].GetKeyframeMut(0).Value = r;
					ColorCurves[0].GetKeyframeMut(1).Value = r;
				}
				ColorCurves[0].PrecomputeLut(256);
			}
			if (ColorCurves[1].KeyframeCount() == 0)
			{
				float g = (VecVal.x > 0.0f || VecVal.y > 0.0f || VecVal.z > 0.0f) ? VecVal.y : 0.8f;
				ColorCurves[1] = CubicBezierCurve::Linear();
				if (ColorCurves[1].KeyframeCount() >= 2)
				{
					ColorCurves[1].GetKeyframeMut(0).Value = g;
					ColorCurves[1].GetKeyframeMut(1).Value = g * 0.4f;
				}
				ColorCurves[1].PrecomputeLut(256);
			}
			if (ColorCurves[2].KeyframeCount() == 0)
			{
				float b = (VecVal.x > 0.0f || VecVal.y > 0.0f || VecVal.z > 0.0f) ? VecVal.z : 0.2f;
				ColorCurves[2] = CubicBezierCurve::Linear();
				if (ColorCurves[2].KeyframeCount() >= 2)
				{
					ColorCurves[2].GetKeyframeMut(0).Value = b;
					ColorCurves[2].GetKeyframeMut(1).Value = 0.0f;
				}
				ColorCurves[2].PrecomputeLut(256);
			}
			if (ColorCurves[3].KeyframeCount() == 0)
			{
				if (AlphaCurve.KeyframeCount() > 0)
				{
					ColorCurves[3] = AlphaCurve;
				}
				else
				{
					ColorCurves[3] = CubicBezierCurve::EaseInOut();
				}
				ColorCurves[3].PrecomputeLut(256);
			}
		}

		void EnsureAlphaCurve()
		{
			EnsureColorCurves();
			AlphaCurve = ColorCurves[3];
		}

		void EnsureAxisCurves()
		{
			for (int a = 0; a < 3; ++a)
			{
				EnsureAxisCurve(a);
			}
		}

		void EnsureAxisCurve(int a)
		{
			if (a >= 0 && a < 3 && AxisCurve[a].KeyframeCount() == 0)
			{
				float v = (&VecVal.x)[a];
				AxisCurve[a] = CubicBezierCurve::Linear();
				if (AxisCurve[a].KeyframeCount() >= 2)
				{
					AxisCurve[a].GetKeyframeMut(0).Value = v;
					AxisCurve[a].GetKeyframeMut(1).Value = v;
				}
				AxisCurve[a].PrecomputeLut(256);
			}
		}

		glm::vec3 EvaluateVec3(float normalizedTime) const
		{
			glm::vec3 res(VecVal);
			if (SplitAxes)
			{
				for (int a = 0; a < 3; ++a)
				{
					if (AxisMode[a] == VfxParamMode::Curve)
						(&res.x)[a] = AxisCurve[a].EvaluateFastLut(normalizedTime);
				}
			}
			else if (Mode == VfxParamMode::Curve)
			{
				res.x = AxisCurve[0].EvaluateFastLut(normalizedTime);
				res.y = AxisCurve[1].EvaluateFastLut(normalizedTime);
				res.z = AxisCurve[2].EvaluateFastLut(normalizedTime);
			}
			return res;
		}

		glm::vec4 EvaluateColor(float normalizedTime) const
		{
			glm::vec4 res = VecVal;
			if (SplitColor)
			{
				for (int c = 0; c < 4; ++c)
				{
					if (ColorMode[c] == VfxParamMode::Curve)
						(&res.x)[c] = ColorCurves[c].EvaluateFastLut(normalizedTime);
				}
			}
			else if (Mode == VfxParamMode::Curve)
			{
				res.r = ColorCurves[0].EvaluateFastLut(normalizedTime);
				res.g = ColorCurves[1].EvaluateFastLut(normalizedTime);
				res.b = ColorCurves[2].EvaluateFastLut(normalizedTime);
				res.a = ColorCurves[3].EvaluateFastLut(normalizedTime);
			}
			return res;
		}


		float Evaluate(float normalizedTime) const
		{
			if (Mode == VfxParamMode::Curve)
			{
				return Curve.Evaluate(normalizedTime);
			}
			return FloatVal;
		}
	};

	struct WLD_API VfxModule
	{
		std::string Id;
		std::string Name;
		std::string Description;
		VfxModuleStage Stage = VfxModuleStage::Update;
		bool Enabled = true;
		bool IsCustom = false;
		bool ShowGizmo = true;
		std::vector<VfxModuleParam> Parameters;
		std::string SlangSource;

		VfxModuleParam* FindParam(const std::string& name);
		const VfxModuleParam* FindParam(const std::string& name) const;
		float GetFloat(const std::string& name, float def = 0.0f) const;
		glm::vec4 GetVec4(const std::string& name, const glm::vec4& def = glm::vec4(0.0f)) const;
		void SetFloat(const std::string& name, float v);
		void SetVec4(const std::string& name, const glm::vec4& v);

		std::string SerializeToYaml() const;
		static bool DeserializeFromYaml(const std::string& yamlStr, VfxModule& outMod);
	};

	class WLD_API VfxModuleLibrary
	{
	public:
		static std::vector<VfxModule> GetBuiltinModules();

		static VfxModule CreateSpawnRateModule(float rate = 50.0f, uint32_t maxParticles = 500);
		static VfxModule CreateSpawnBurstModule(uint32_t count = 1, float time = 0.0f, uint32_t maxParticles = 500);

		static VfxModule CreateInitParticleModule(float lifetime = 2.0f, float sizeStart = 0.3f, float sizeEnd = 0.05f);
		static VfxModule CreateConeSpawnModule();
		static VfxModule CreateSphereSpawnModule();
		static VfxModule CreateBoxSpawnModule();
		static VfxModule CreatePointSpawnModule();
		static VfxModule CreateRingSpawnModule(float radius = 1.5f, float initialSpeed = 0.0f);
		static VfxModule CreateBeamSpawnModule(const glm::vec3& start = glm::vec3(0.0f, 0.4f, 0.0f), const glm::vec3& end = glm::vec3(0.0f, 0.4f, 8.0f), float jitterStrength = 0.25f, float jitterFreq = 24.0f);

		static VfxModule CreateGravityModule();
		static VfxModule CreateLinearDragModule();
		static VfxModule CreateCurlNoiseModule();
		static VfxModule CreatePointAttractorModule();
		static VfxModule CreateVortexModule();
		static VfxModule CreateSolveVelocityModule();
		static VfxModule CreateScaleOverLifeModule(float startScale = 1.0f, float endScale = 0.0f);
		static VfxModule CreateColorOverLifeModule(const glm::vec4& colorStart = glm::vec4(1.0f), const glm::vec4& colorEnd = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f));
		static VfxModule CreateOrbitModule(float speed = 3.0f, const glm::vec3& axis = { 0.0f, 1.0f, 0.0f }, const glm::vec3& center = { 0.0f, 0.0f, 0.0f });
		static VfxModule CreateJitterModule(float jitterStrength = 2.0f, float jitterSpeed = 20.0f);

				static VfxModule CreateRotationOverLifeModule(float rotSpeed = 1.5f, float initRot = 0.0f);
		static VfxModule CreateVortexTornadoModule(float vortexStrength = 6.0f, float upwardBuoyancy = 4.0f, float coneExpansion = 0.5f);
		static VfxModule CreateShockwaveExpansionModule(float expansionSpeed = 5.0f, float maxRadius = 8.0f, float dissipationRate = 1.2f);
		static VfxModule CreateFlipbookModule(uint32_t tilesX = 4, uint32_t tilesY = 4, float fps = 16.0f, bool loop = true);

		static VfxModule CreateSpriteRendererModule(bool additive = true, bool horizontal = false, float emissive = 2.0f);

		static VfxModule CreateCustomSlangModule(const std::string& customName = "CustomSimulationBlock");

		static std::vector<VfxModule> CreateDefaultEmitterModuleStack();

		static std::filesystem::path GetProjectModulesDirectory();
		static std::vector<VfxModule> LoadProjectCustomModules();
		static bool SaveProjectCustomModule(const VfxModule& mod);
		static bool DeleteProjectCustomModule(const std::string& moduleIdOrName);
	};
}
