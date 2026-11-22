#include "wldpch.h"
#include "World/Physics/PhysicsJobSystem.h"

#include "World/Core/Thread/JobSystem.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace World
{
	PhysicsJobSystem::PhysicsJobSystem(uint32_t maxBarriers, uint32_t maxJobs)
		: JPH::JobSystemWithBarrier(maxBarriers)
		, m_MaxJobs(std::max(64u, maxJobs))
	{
		m_Jobs.Init(m_MaxJobs, m_MaxJobs);
	}

	PhysicsJobSystem::~PhysicsJobSystem()
	{
		// Drain all in-flight worker lambdas before freeing m_Jobs and counters (prevents UAF on Stop())
		if (World::JobSystem::IsRunning())
			World::JobSystem::Wait(&m_InFlightCounter);
	}

	bool PhysicsJobSystem::IsUsable() const
	{
		return World::JobSystem::IsRunning() && World::JobSystem::WorkerCount() > 0;
	}

	int PhysicsJobSystem::GetMaxConcurrency() const
	{
		return static_cast<int>(std::max<std::size_t>(1u, World::JobSystem::WorkerCount()));
	}

	JPH::JobHandle PhysicsJobSystem::CreateJob(const char* inName, JPH::ColorArg inColor,
		const JobFunction& inJobFunction, JPH::uint32 inNumDependencies)
	{
		JPH::uint32 index = AvailableJobs::cInvalidObjectIndex;
		for (;;)
		{
			index = m_Jobs.ConstructObject(inName, inColor, this, inJobFunction, inNumDependencies);
			if (index != AvailableJobs::cInvalidObjectIndex)
				break;
			std::this_thread::yield();
		}

		Job* job = &m_Jobs.Get(index);
		m_ActiveJobs.fetch_add(1u, std::memory_order_relaxed);

		JPH::JobHandle handle(job);
		if (inNumDependencies == 0)
			QueueJob(job);
		return handle;
	}

	void PhysicsJobSystem::FreeJob(Job* inJob)
	{
		if (!inJob)
			return;
		m_ActiveJobs.fetch_sub(1u, std::memory_order_relaxed);
		m_Jobs.DestructObject(inJob);
	}

	void PhysicsJobSystem::QueueJob(Job* inJob)
	{
		inJob->AddRef();

		struct JobPayload
		{
			Job* JobPtr = nullptr;
			std::atomic<uint64_t>* ExecutedCounter = nullptr;
		};

		World::JobDecl decl;
		decl.Priority = World::JobPriority::Normal;
		decl.Counter = &m_InFlightCounter;
		decl.Emplace(JobPayload { inJob, &m_TotalJobsExecuted });
		decl.Entry = [](void* payload)
		{
			const JobPayload data = *static_cast<JobPayload*>(payload);
			if (data.ExecutedCounter)
				data.ExecutedCounter->fetch_add(1u, std::memory_order_relaxed);
			data.JobPtr->Execute();
			data.JobPtr->Release();
		};
		World::JobSystem::Kick(std::move(decl));
	}

	void PhysicsJobSystem::QueueJobs(Job** inJobs, JPH::uint inNumJobs)
	{
		for (JPH::uint i = 0; i < inNumJobs; ++i)
			QueueJob(inJobs[i]);
	}
}