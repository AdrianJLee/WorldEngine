#pragma once

#include "World/Core/Export.h"
#include "World/Core/Thread/Thread.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/JobSystemWithBarrier.h>

#include <atomic>
#include <cstdint>

namespace World
{
	class WLD_API PhysicsJobSystem final : public JPH::JobSystemWithBarrier
	{
	public:
		static constexpr uint32_t kDefaultMaxJobs = 4096;

		explicit PhysicsJobSystem(uint32_t maxBarriers, uint32_t maxJobs = kDefaultMaxJobs);
		~PhysicsJobSystem() override;

		bool IsUsable() const;
		uint32_t GetMaxJobsCapacity() const { return m_MaxJobs; }
		uint32_t GetActiveJobCount() const { return m_ActiveJobs.load(std::memory_order_relaxed); }
		uint64_t GetTotalJobsExecuted() const { return m_TotalJobsExecuted.load(std::memory_order_relaxed); }

	protected:
		int GetMaxConcurrency() const override;
		JPH::JobHandle CreateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
			JPH::uint32 inNumDependencies) override;
		void FreeJob(Job* inJob) override;
		void QueueJob(Job* inJob) override;
		void QueueJobs(Job** inJobs, JPH::uint inNumJobs) override;

	private:
		using AvailableJobs = JPH::FixedSizeFreeList<Job>;
		AvailableJobs m_Jobs;
		uint32_t m_MaxJobs = kDefaultMaxJobs;
		World::JobCounter m_InFlightCounter;
		std::atomic<uint32_t> m_ActiveJobs { 0 };
		std::atomic<uint64_t> m_TotalJobsExecuted { 0 };
	};
}