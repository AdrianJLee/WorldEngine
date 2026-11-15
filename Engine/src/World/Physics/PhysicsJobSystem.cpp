#include "wldpch.h"
#include "World/Physics/PhysicsJobSystem.h"

#include "World/Core/Thread/JobSystem.h"

namespace World
{
	PhysicsJobSystem::PhysicsJobSystem(uint32_t maxBarriers)
		: JPH::JobSystemWithBarrier(maxBarriers)
	{
	}

	PhysicsJobSystem::~PhysicsJobSystem() = default;

	bool PhysicsJobSystem::IsUsable() const
	{
		return World::JobSystem::IsRunning() && World::JobSystem::WorkerCount() > 0;
	}

	int PhysicsJobSystem::GetMaxConcurrency() const
	{
		return static_cast<int>(World::JobSystem::WorkerCount());
	}

	JPH::JobHandle PhysicsJobSystem::CreateJob(const char* inName, JPH::ColorArg inColor,
		const JobFunction& inJobFunction, JPH::uint32 inNumDependencies)
	{
		Job* job = new Job(inName, inColor, this, inJobFunction, inNumDependencies);

		JPH::JobHandle handle(job);
		if (inNumDependencies == 0)
			QueueJob(job);
		return handle;
	}

	void PhysicsJobSystem::FreeJob(Job* inJob)
	{
		delete inJob;
	}

	void PhysicsJobSystem::QueueJob(Job* inJob)
	{
		inJob->AddRef();

		World::JobDecl decl;
		decl.Priority = World::JobPriority::Normal;
		decl.Emplace(inJob);
		decl.Entry = [](void* payload)
		{
			Job* job = *static_cast<Job**>(payload);
			job->Execute();
			job->Release();
		};
		World::JobSystem::Kick(std::move(decl));
	}

	void PhysicsJobSystem::QueueJobs(Job** inJobs, JPH::uint inNumJobs)
	{
		for (JPH::uint i = 0; i < inNumJobs; ++i)
			QueueJob(inJobs[i]);
	}
}
