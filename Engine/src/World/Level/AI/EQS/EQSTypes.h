#pragma once

#include "World/Core/Export.h"
#include "World/Level/AI/EQSCoverSystem.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <vector>
#include <memory>

namespace World
{
	class Scene;
	class TerrainData;
}

namespace World::EQS
{
	enum class TestPurpose : uint8_t
	{
		ScoreOnly = 0,
		FilterOnly = 1,
		FilterAndScore = 2
	};

	enum class ScoringCurve : uint8_t
	{
		Linear = 0,
		Inverse = 1,
		ClampedGaussian = 2,
		StepThreshold = 3
	};

	struct WLD_API EQSCandidateItem
	{
		glm::vec3 Position { 0.0f };
		float TotalScore { 0.0f };
		bool FilteredOut { false };
		int FilteredByTest { -1 };
		std::vector<float> TestScores;
		std::vector<float> TestRawValues;
	};

	struct WLD_API EQSQueryContext
	{
		glm::vec3 QuerierPos { 0.0f };
		glm::vec3 QuerierForward { 0.0f, 0.0f, 1.0f };
		uint32_t QuerierEntityRaw { 0 };
		glm::vec3 ThreatPos { 0.0f };
		glm::vec3 ThreatForward { 0.0f, 0.0f, 1.0f };
		uint32_t ThreatEntityHint { 0 };
		float QueryRadius { 20.0f };
		float GridSpacing { 2.0f };
		float StandingEyeHeight { 1.6f };
		float CrouchingEyeHeight { 0.9f };
		float AgentRadius { 0.35f };
		const Scene* ScenePtr { nullptr };
		const TerrainData* Terrain { nullptr };
		glm::mat4 TerrainWorldTransform { 1.0f };
		std::vector<World::CoverBox> Obstacles;
	};
}
