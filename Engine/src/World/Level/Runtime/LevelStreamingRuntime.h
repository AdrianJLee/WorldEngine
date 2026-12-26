#pragma once

#include "World/Core/Timestep.h"
#include "World/Level/Core/ChunkIndex.h"
#include "World/Level/Core/DeltaState.h"
#include "World/Level/Runtime/ChunkStreamingCoordinator.h"
#include "World/Level/Streaming/SpatialGridDriver.h"

#include <filesystem>
#include <memory>
#include <string>

namespace World
{
	class Scene;
	class WorldContext;
}

namespace World::Level
{
	//
	//
	class WLD_API LevelStreamingRuntime
	{
	public:
		LevelStreamingRuntime();
		~LevelStreamingRuntime();

		//
		//
		bool Initialize(WorldContext& context, const std::string& levelId,
			const std::filesystem::path& physicalDir, std::string* error = nullptr);

		bool IsReady() const;
		const std::string& GetLevelId() const;

		void SetScene(Scene* scene);
		void SetDeltaState(DeltaStateRegistry* deltaState);

		void SetViewDistances(float viewDistance, float unloadDistance);
		void SetTimeBudgetMs(float budgetMs);
		void SetAsyncIO(bool enabled);
		void SetMaxConcurrentLoads(uint32_t maxLoads);
		uint32_t GetMaxConcurrentLoads() const;

		void Update(Timestep frameTime, const glm::vec3& viewPosition, const glm::mat4& viewProjection);
		// Positions are borrowed for this call only. See SpatialGridDriver::MaxObservers.
		bool UpdateObservers(Timestep frameTime, const glm::vec3* positions, size_t count);

		size_t TotalChunks() const;
		size_t LoadedChunks() const;
		size_t ActiveChunks() const;
		size_t ActiveEntityCount() const;

		size_t PendingPrefetches() const;

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
