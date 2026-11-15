#pragma once

#include "World/RHI/RhiCore.h"

namespace World::Rhi
{
	struct Capabilities
	{
		std::string BackendName;
		std::string RendererName;
		uint32_t ApiMajor = 0;
		uint32_t ApiMinor = 0;

		bool DescriptorIndexing = false;
		bool BindlessTextures = false;
		bool Compute = false;
		bool DrawIndirect = false;
		bool MultiDrawIndirect = false;
		bool PushConstants = false;
		bool TimelineSemaphores = false;
		bool AnisotropicFiltering = false;
		float MaxSamplerAnisotropy = 1.0f;
		bool DepthBiasClamp = false;
		bool TimestampQueries = false;
		bool MeshShaders = false;
		bool RayTracing = false;
		bool ParallelRecording = false;
		uint32_t MaxFramesInFlight = 1;
		bool SamplerMirrorClampToEdge = false;
		bool TextureCompressionBC = false;
		bool SpirVShaderModules = false;
		uint32_t MaxColorAttachments = 4;
		uint32_t MaxSampleCount = 1;
		uint32_t MaxIntegerSampleCount = 1;
		uint32_t MaxTextureSize = 4096;
		uint32_t MaxImageArrayLayers = 256;
		uint32_t MaxUniformBufferSize = 64 * 1024;
		uint32_t MaxStorageBufferSize = 128 * 1024 * 1024;
		uint32_t MaxPushConstantSize = 128;
	};
}
