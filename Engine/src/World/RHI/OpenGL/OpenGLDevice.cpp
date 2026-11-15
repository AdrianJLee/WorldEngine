#include "wldpch.h"
#include "World/RHI/OpenGL/OpenGLDevice.h"

#include "World/RHI/OpenGL/OpenGLBuffer.h"
#include "World/RHI/OpenGL/OpenGLCommandBuffer.h"
#include "World/RHI/OpenGL/OpenGLCommandQueue.h"
#include "World/RHI/OpenGL/OpenGLDescriptorSet.h"
#include "World/RHI/OpenGL/OpenGLPipeline.h"
#include "World/RHI/OpenGL/OpenGLQueryPool.h"
#include "World/RHI/OpenGL/OpenGLRenderPass.h"
#include "World/RHI/OpenGL/OpenGLSampler.h"
#include "World/RHI/OpenGL/OpenGLShader.h"
#include "World/RHI/OpenGL/OpenGLSwapchain.h"
#include "World/RHI/OpenGL/OpenGLSync.h"
#include "World/RHI/OpenGL/OpenGLTexture.h"

#include <cstring>

namespace World::Rhi::OpenGL
{
	namespace
	{
		bool s_SpirVShaderModules = false;

		std::pair<uint32_t, uint32_t> ParseVersion(const char* version)
		{
			uint32_t major = 4, minor = 6;
			if (version)
				std::sscanf(version, "%u.%u", &major, &minor);
			return { major, minor };
		}
	}

	bool SupportsSpirVShaderModules()
	{
		return s_SpirVShaderModules;
	}

	OpenGLDevice::OpenGLDevice(const DeviceDesc& desc)
		: m_Desc(desc)
	{
		WLD_CORE_ASSERT(glGetString(GL_VERSION) != nullptr, "OpenGL context is not current");

		const auto version = ParseVersion(reinterpret_cast<const char*>(glGetString(GL_VERSION)));
		WLD_CORE_ASSERT(version.first > 4 || (version.first == 4 && version.second >= 6),
			"WorldEngine requires an OpenGL 4.6 core context (got "
			+ std::to_string(version.first) + "." + std::to_string(version.second) + ")");
		m_Capabilities.BackendName = "OpenGL";
		m_Capabilities.RendererName = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
		m_Capabilities.ApiMajor = version.first;
		m_Capabilities.ApiMinor = version.second;
		m_Capabilities.Compute = true;
		m_Capabilities.DrawIndirect = true;
		m_Capabilities.ParallelRecording = true;
		m_Capabilities.MaxFramesInFlight = 1;
		m_Capabilities.MultiDrawIndirect = true;
		m_Capabilities.TimestampQueries = true;
		m_Capabilities.TextureCompressionBC = true;
		m_Capabilities.AnisotropicFiltering = false;
		m_Capabilities.MaxSamplerAnisotropy = 1.0f;
		{
			GLint extensionCount = 0;
			glGetIntegerv(GL_NUM_EXTENSIONS, &extensionCount);
			bool supported = false;
			for (GLint index = 0; index < extensionCount && !supported; ++index)
			{
				const char* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, index));
				supported = extension != nullptr
					&& (std::strcmp(extension, "GL_EXT_texture_filter_anisotropic") == 0
						|| std::strcmp(extension, "GL_ARB_texture_filter_anisotropic") == 0);
			}
			if (supported)
			{
				GLfloat maxAnisotropy = 1.0f;
				glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAnisotropy);
				if (maxAnisotropy >= 1.0f)
				{
					m_Capabilities.AnisotropicFiltering = true;
					m_Capabilities.MaxSamplerAnisotropy = maxAnisotropy;
				}
			}
			bool spirvModules = false;
			for (GLint index = 0; index < extensionCount && !spirvModules; ++index)
			{
				const char* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, index));
				spirvModules = extension != nullptr && std::strcmp(extension, "GL_ARB_gl_spirv") == 0;
			}
			m_Capabilities.SpirVShaderModules = spirvModules;
			s_SpirVShaderModules = spirvModules;
			if (!spirvModules)
			{
				WLD_CORE_WARN("GL_ARB_gl_spirv missing (GL {0}.{1}); SPIR-V shader modules unavailable on this GL driver",
					version.first, version.second);
			}
		}

		GLint value = 0;
		glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &value);
		m_Capabilities.MaxColorAttachments = static_cast<uint32_t>(value);
		glGetIntegerv(GL_MAX_SAMPLES, &value);
		m_Capabilities.MaxSampleCount = value >= 8 ? 8u : static_cast<uint32_t>(value);
		m_Capabilities.MaxIntegerSampleCount = m_Capabilities.MaxSampleCount;
		glGetIntegerv(GL_MAX_TEXTURE_SIZE, &value);
		m_Capabilities.MaxTextureSize = static_cast<uint32_t>(value);
		glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &value);
		m_Capabilities.MaxImageArrayLayers = static_cast<uint32_t>(value);
		glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &value);
		m_Capabilities.MaxUniformBufferSize = static_cast<uint32_t>(value);
		glGetIntegerv(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &value);
		m_Capabilities.MaxStorageBufferSize = static_cast<uint32_t>(value);
		glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &value);
		m_Limits.MinUniformBufferOffsetAlignment = static_cast<uint64_t>(value);
		m_Limits.NonCoherentAtomSize = 1;
		m_Limits.TimestampPeriod = 1.0f;

		WLD_CORE_INFO("OpenGL device created: {0} ({1}.{2})", m_Capabilities.RendererName,
			m_Capabilities.ApiMajor, m_Capabilities.ApiMinor);
	}

	OpenGLDevice::~OpenGLDevice()
	{
		WaitIdle();
	}

	Handle<CommandQueue> OpenGLDevice::CreateQueue(const std::string& name)
	{
		return CreateRef<OpenGLCommandQueue>(name);
	}

	Handle<CommandBuffer> OpenGLDevice::CreateCommandBuffer(const std::string& /*name*/)
	{
		return CreateRef<OpenGLCommandBuffer>();
	}

	Handle<Swapchain> OpenGLDevice::CreateSwapchain(const SwapchainDesc& desc)
	{
		return CreateRef<OpenGLSwapchain>(desc);
	}

	Handle<RenderPass> OpenGLDevice::CreateRenderPass(const RenderPassDesc& desc)
	{
		return CreateRef<OpenGLRenderPass>(desc);
	}

	Handle<Framebuffer> OpenGLDevice::CreateFramebuffer(const FramebufferDesc& desc)
	{
		return CreateRef<OpenGLFramebuffer>(desc);
	}

	Handle<Pipeline> OpenGLDevice::CreatePipeline(const PipelineDesc& desc)
	{
		return CreateRef<OpenGLPipeline>(desc);
	}

	Handle<Shader> OpenGLDevice::CreateShader(const ShaderDesc& desc)
	{
		return CreateRef<OpenGLShader>(desc);
	}

	Handle<Buffer> OpenGLDevice::CreateBuffer(const BufferDesc& desc)
	{
		return CreateRef<OpenGLBuffer>(desc);
	}

	Handle<Texture> OpenGLDevice::CreateTexture(const TextureDesc& desc)
	{
		return CreateRef<OpenGLTexture>(desc);
	}

	Handle<Sampler> OpenGLDevice::CreateSampler(const SamplerDesc& desc)
	{
		return CreateRef<OpenGLSampler>(desc);
	}

	Handle<DescriptorSetLayout> OpenGLDevice::CreateDescriptorSetLayout(const DescriptorSetLayoutDesc& desc)
	{
		return CreateRef<OpenGLDescriptorSetLayout>(desc);
	}

	Handle<DescriptorSet> OpenGLDevice::CreateDescriptorSet(const Handle<DescriptorSetLayout>& layout)
	{
		return CreateRef<OpenGLDescriptorSet>(layout);
	}

	Handle<Fence> OpenGLDevice::CreateFence(bool /*signaled*/)
	{
		return CreateRef<OpenGLFence>();
	}

	Handle<Semaphore> OpenGLDevice::CreateSemaphore(const SemaphoreCreateDesc& desc)
	{
		return CreateRef<OpenGLSemaphore>(desc);
	}

	Handle<QueryPool> OpenGLDevice::CreateQueryPool(QueryType type, uint32_t count)
	{
		return CreateRef<OpenGLQueryPool>(type, count);
	}
}
