#pragma once

#include "World/Core/Export.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystemWithBarrier.h>

#include <cstdint>

namespace World
{
	//
	//
	//
	class WLD_API PhysicsJobSystem final : public JPH::JobSystemWithBarrier
	{
	public:
		explicit PhysicsJobSystem(uint32_t maxBarriers);
		~PhysicsJobSystem() override;

		bool IsUsable() const;

	protected:
		int GetMaxConcurrency() const override;
		JPH::JobHandle CreateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
			JPH::uint32 inNumDependencies) override;
		void FreeJob(Job* inJob) override;
		void QueueJob(Job* inJob) override;
		void QueueJobs(Job** inJobs, JPH::uint inNumJobs) override;
	};
}
