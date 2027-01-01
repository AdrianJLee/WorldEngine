#pragma once
#include "World/Core/Export.h"
#include "World/Renderer/Legacy/Gfx/RendererAPI.h"
#include "World/RHI/Rhi.h"

#include <cstdint>
#include <functional>
#include <string>

namespace World
{
	struct PresentTargetDesc
	{
		void* NativeWindow = nullptr;
		uint32_t Width = 0;
		uint32_t Height = 0;
		std::string DebugName;
	};
	struct PresentTarget;

	struct WLD_API ShaderReloadResult
	{
		uint32_t Owners = 0;
		uint32_t Pipelines = 0;
		uint32_t Failed = 0;
		std::string Error;
	};

	class WLD_API Renderer
	{
	public:
		static void Init();
		static void Init(const std::string& backend);
		static void Shutdown();
		static ShaderReloadResult ReloadShaders();
		static void BeginFrame();
		static void EndFrame();
		static uint32_t FrameSlot();
		static constexpr uint32_t FramesInFlight = 3;
		static uint64_t FrameNumber();
		static void QueueRelease(std::function<void()> release);
		static void WaitForGpu();
		static void OnWindowResize(uint32_t width, uint32_t height);
		static PresentTarget* MainPresentTarget();
		static PresentTarget* CreatePresentTarget(const PresentTargetDesc& desc);
		static void DestroyPresentTarget(PresentTarget* target);
		static void ResizePresentTarget(PresentTarget* target, uint32_t width, uint32_t height);
		static bool BeginFramePresent(PresentTarget* target = nullptr);
		static void EndFramePresent(PresentTarget* target = nullptr);
		// Successful UI deliveries, scoped to one native surface.
		static uint64_t PresentedUiCount(PresentTarget* target = nullptr);
		static void MainWindowSwapped();
		static void WindowSwapped(void* nativeWindow);
		static Rhi::Handle<Rhi::RenderPass> GetPresentRenderPass();
		static Rhi::Handle<Rhi::Framebuffer> GetPresentFramebuffer();
		static Rhi::Handle<Rhi::Texture> GetPresentTarget();
		static void SubmitUi(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer);
		static void SubmitScene(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer,
			const Rhi::Handle<Rhi::Texture>& colorTexture);
		static void SetVsync(bool enabled);
		static bool IsVsyncEnabled();

		static void Submit(const Ref<class Shader>& shader, const Ref<class VertexArray>& vertexArray, const  glm::mat4& transform = glm::mat4(1.0));

		inline static RendererAPI::API GetAPI() { return RendererAPI::GetAPI(); }

		static bool SetRequestedRenderer(const std::string& name);
		static std::string GetBackendName();
		static bool IsDeviceLost();
		static Rhi::Handle<Rhi::Device> GetDevice() { return m_Device; }
		static void RegisterDeviceReleaseHook(void* owner, std::function<void()> hook);
		static void UnregisterDeviceReleaseHook(void* owner);
		static Rhi::Handle<Rhi::DescriptorSetLayout> GetGlobalDescriptorSetLayout();
		static void CaptureFrame(const std::filesystem::path& path);
		static void CaptureFramebuffer(const std::filesystem::path& path, uint32_t fbo, uint32_t width, uint32_t height);
		static void CaptureDefaultFramebuffer(const std::filesystem::path& path, uint32_t width, uint32_t height);
		static bool CaptureTexture(const std::filesystem::path& path,
			const Rhi::Handle<Rhi::Texture>& texture, uint32_t width, uint32_t height);
		static void RequestPresentCapture(class PresentTarget* target,
			const std::filesystem::path& path, uint32_t width, uint32_t height);
		static void FlushPresentCaptures();
		static int DrainGLErrors(const char* tag);
	private:
		struct SceneData
		{
			glm::mat4 ViewProjectionMatrix;
		};

		static SceneData* m_SceneData;
		static Rhi::Handle<Rhi::Device> m_Device;
	};
}


