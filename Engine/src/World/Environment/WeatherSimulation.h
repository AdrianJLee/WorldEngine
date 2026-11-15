#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"

#include <glm/glm.hpp>
#include <string>

namespace World
{
	struct WeatherProfile
	{
		std::string Name { "Clear Sky" };
		float CloudCoverage { 0.15f };
		float CloudDensity { 1.0f };
		float PrecipitationIntensity { 0.0f };
		float FogDensity { 0.0008f };
		float WindSpeed { 5.0f };
		glm::vec3 WindDirection { 1.0f, 0.0f, 0.2f };
		glm::vec3 AmbientColor { 0.25f, 0.30f, 0.40f };
		glm::vec4 SkyClearColor { 0.35f, 0.55f, 0.85f, 1.0f };
	};

	struct WeatherAtmosphereParams
	{
		glm::vec3 SunLightColor { 1.0f, 0.96f, 0.88f };
		float SunLightIntensity { 1.25f };
		glm::vec3 SunDirection { 0.45f, -0.75f, 0.45f };
		float SunElevation { 45.0f };
		float SunAzimuth { 135.0f };

		glm::vec3 MoonLightColor { 0.70f, 0.82f, 1.0f };
		float MoonLightIntensity { 0.08f };
		glm::vec3 MoonDirection { -0.45f, 0.75f, -0.45f };
		float MoonElevation { -45.0f };

		float StarVisibility { 0.0f };

		glm::vec3 AmbientColor { 0.25f, 0.30f, 0.40f };
		glm::vec4 SkyClearColor { 0.35f, 0.55f, 0.85f, 1.0f };
		glm::vec4 SkyZenithColor { 0.18f, 0.35f, 0.75f, 1.0f };
		glm::vec4 SkyHorizonColor { 0.55f, 0.65f, 0.85f, 1.0f };
		glm::vec4 SkyGroundColor { 0.12f, 0.15f, 0.20f, 1.0f };
		float SunDiscSize { 0.045f };
		float MoonDiscSize { 0.038f };
		float CloudScale { 1.25f };
		float CloudSoftness { 0.5f };
		float FogDensity { 0.0005f };
		glm::vec3 FogColor { 0.6f, 0.7f, 0.85f };

		float CloudCoverage { 0.2f };
		float CloudDensity { 1.0f };
		glm::vec4 CloudColor { 1.0f, 1.0f, 1.0f, 0.6f };
		glm::vec2 CloudDriftOffset { 0.0f, 0.0f };

		glm::vec3 WindVelocity { 5.0f, 0.0f, 0.0f };

		float PrecipitationIntensity { 0.0f };
		int PrecipitationType { 0 };                       // 0 = None, 1 = Rain, 2 = Snow, 3 = Storm
	};

	class WLD_API WeatherSimulation
	{
	public:
		static void Update(WeatherSystemComponent& comp, float dt);

		static void BlendTowards(WeatherSystemComponent& comp, const WeatherProfile& targetProfile, float blendAlpha);

		static WeatherAtmosphereParams ComputeAtmosphereParams(const WeatherSystemComponent& comp, float sceneTime = 0.0f);

		static float SampleCloudShadow(
			const glm::vec3& worldPos,
			const WeatherAtmosphereParams& weather,
			float sceneTime);

		static WeatherAtmosphereParams EvaluateLocalWeather(
			const WeatherSystemComponent& globalWeather,
			const glm::vec3& queryPosition,
			const std::vector<std::pair<glm::mat4, WeatherVolumeComponent>>& activeVolumes,
			float sceneTime);
	};
}
