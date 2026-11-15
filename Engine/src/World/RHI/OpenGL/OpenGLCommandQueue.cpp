#include "wldpch.h"
#include "World/RHI/OpenGL/OpenGLCommandQueue.h"
#include "World/RHI/OpenGL/OpenGLCommandBuffer.h"
#include "World/RHI/OpenGL/OpenGLSync.h"

#include <glad/glad.h>

namespace World::Rhi::OpenGL
{
	void OpenGLCommandQueue::Submit(const SubmitInfo& info)
	{
		for (const Handle<CommandBuffer>& commandBuffer : info.CommandBuffers)
		{
			if (const auto glCommandBuffer = std::dynamic_pointer_cast<OpenGLCommandBuffer>(commandBuffer))
				glCommandBuffer->Replay();
		}
		for (const auto& semaphore : info.WaitSemaphores)
			semaphore->Wait(0);

		if (info.Fence)
			std::static_pointer_cast<OpenGLFence>(info.Fence)->Signal();

		for (const auto& semaphore : info.SignalSemaphores)
			semaphore->Signal(0);
	}

	void OpenGLCommandQueue::WaitIdle()
	{
		glFinish();
	}

	void OpenGLCommandQueue::ExecuteImmediate(const std::function<void(CommandBuffer&)>& record)
	{
		OpenGLCommandBuffer commandBuffer;
		commandBuffer.Begin();
		record(commandBuffer);
		commandBuffer.End();
		commandBuffer.Replay();
	}
}
