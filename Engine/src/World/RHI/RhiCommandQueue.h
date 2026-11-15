#pragma once

#include "World/RHI/RhiCore.h"

#include <functional>

namespace World::Rhi
{
	class CommandBuffer;

	struct SubmitInfo
	{
		std::vector<Handle<CommandBuffer>> CommandBuffers;
		std::vector<Handle<class Semaphore>> WaitSemaphores;
		std::vector<Handle<class Semaphore>> SignalSemaphores;
		Handle<class Fence> Fence;
	};

	class WLD_API CommandQueue
	{
	public:
		virtual ~CommandQueue() = default;
		virtual void Submit(const SubmitInfo& info) = 0;
		virtual void WaitIdle() = 0;
		virtual void ExecuteImmediate(const std::function<void(CommandBuffer&)>& record) = 0;
	};
}
