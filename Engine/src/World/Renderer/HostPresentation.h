#pragma once
#include "World/Core/Export.h"

namespace World { class Window; }

// Internal main-loop boundary. Explicit Renderer::Begin/EndFramePresent calls
// (including auxiliary windows and tools) retain their synchronous contract.
namespace World::HostPresentation
{
	// Look up a live native owner on the host thread only. Do not retain it.
	Window* FindWindowOwner(void* nativeWindow);
	void Begin();
	void End();
	// True only on the host thread, between deferring the previous
	// image's presentation and the first use of the graphics queue.
	WLD_API bool CanDrain();
	// Main thread only. Present the submitted image before a blocking
	// scene transition, without acquiring another image or idling the GPU.
	WLD_API void Drain();
}
