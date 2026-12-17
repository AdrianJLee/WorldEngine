#pragma once
#include "World/Core/Export.h"

// Internal main-loop boundary. Explicit Renderer::Begin/EndFramePresent calls
// (including auxiliary windows and tools) retain their synchronous contract.
namespace World::HostPresentation
{
	void Begin();
	void End();
	// Main thread only. Present the submitted image before a blocking
	// scene transition, without acquiring another image or idling the GPU.
	WLD_API void Drain();
}
