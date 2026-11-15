#pragma once

#include "World/RHI/RhiDevice.h"

namespace World::Rhi
{
	WLD_API uint32_t FramebufferId(const Handle<Framebuffer>& framebuffer);
	WLD_API uint32_t FramebufferAttachmentId(const Handle<Framebuffer>& framebuffer, size_t index);
	WLD_API int FramebufferReadPixel(const Handle<Framebuffer>& framebuffer, uint32_t attachmentIndex, int x, int y);
	WLD_API bool BlitFramebufferToBackbuffer(const Handle<Framebuffer>& framebuffer, Extent2D extent);
}
