#include "wldpch.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/HostPresentation.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Application.h"
#include "World/Core/EngineHostMode.h"
#include "World/Renderer/Legacy/Gfx/RenderCommand.h"
#include "World/Renderer/Legacy/Gfx/VertexArray.h"
#include "World/Renderer/Legacy/Gfx/Shader.h"
#include "World/Renderer/Renderer2D.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Renderer/RenderSettings.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/RHI/Vulkan/VulkanSwapchain.h"
#include "World/RHI/Vulkan/VulkanResources.h"
#include "World/RHI/Vulkan/VulkanDevice.h"

#define GLFW_EXPOSE_NATIVE_WIN32
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <chrono>
#include <cstring>

namespace World
{
	Renderer::SceneData* Renderer::m_SceneData = new Renderer::SceneData;
	Rhi::Handle<Rhi::Device> Renderer::m_Device = nullptr;
	static Rhi::Handle<Rhi::DescriptorSetLayout> s_GlobalDescriptorSetLayout;
	static std::string s_BackendName = "opengl";
	static Rhi::Handle<Rhi::RenderPass> s_PresentPass;

	struct PresentTarget
	{
		void* NativeWindow = nullptr;
		bool IsMain = false;
		uint32_t Width = 0, Height = 0;
		bool Dirty = true;
		Rhi::Handle<Rhi::Swapchain> Swapchain;
		Rhi::Handle<Rhi::CommandQueue> Queue;
		std::vector<Rhi::Handle<Rhi::Semaphore>> ImageReady;
		std::vector<Rhi::Handle<Rhi::Semaphore>> FrameStart;
		bool FrameStartPending = false;
		bool AcquireConsumed = false;
		std::vector<Rhi::Handle<Rhi::Semaphore>> PresentReady;
		bool UiSubmitted = false;
		uint64_t UiPresented = 0;
		std::vector<Rhi::Handle<Rhi::Framebuffer>> Framebuffers;
		Rhi::Handle<Rhi::Framebuffer> Framebuffer;
		Rhi::Handle<Rhi::Texture> Image;
		uint32_t ImageIndex = 0;
		void* QueueDevice = nullptr;
	};

	namespace
	{
		PresentTarget s_MainPresent;
		PresentTarget* s_ActivePresent = &s_MainPresent;
		struct PendingPresentCapture
		{
			PresentTarget* Target = nullptr;
			std::filesystem::path Path;
			uint32_t Width = 0;
			uint32_t Height = 0;
		};

		std::vector<PendingPresentCapture>& PendingCaptures()
		{
			static auto* pending = new std::vector<PendingPresentCapture>();
			return *pending;
		}

		std::vector<std::unique_ptr<PresentTarget>> s_AuxPresent;

		std::vector<std::pair<void*, std::function<void()>>>& DeviceReleaseHooks()
		{
			static auto* hooks = new std::vector<std::pair<void*, std::function<void()>>>();
			return *hooks;
		}

		constexpr uint32_t kFramesInFlight = Renderer::FramesInFlight;
		uint64_t s_FrameNumber = 0;
		Rhi::Handle<Rhi::Fence> s_FrameFences[kFramesInFlight];
		bool s_FrameFenceSubmitted[kFramesInFlight] = {};
		bool s_FrameHadSubmission = false;
		Rhi::Handle<Rhi::CommandQueue> s_GlQueue;
		std::vector<std::pair<uint64_t, std::function<void()>>> s_DeferredReleases;

		void RunDeferredReleases(uint64_t frameNumber)
		{
			auto& releases = s_DeferredReleases;
			for (auto it = releases.begin(); it != releases.end();)
			{
				if (it->first <= frameNumber)
				{
					if (it->second)
						it->second();
					it = releases.erase(it);
				}
				else
				{
					++it;
				}
			}
		}

		bool PresentTraceEnabled()
		{
			static const bool enabled = std::getenv("WLD_VK_PRESENT_TRACE") != nullptr;
			return enabled;
		}

		int s_VsyncOverride = -1;
		const char* PresentModeEnv()
		{
			static const char* value = std::getenv("WLD_VK_PRESENT_MODE");
			return value && value[0] ? value : nullptr;
		}

		bool DesiredVsync()
		{
			if (const char* mode = PresentModeEnv())
				if (std::strcmp(mode, "immediate") == 0)
					return false;
			return s_VsyncOverride >= 0 ? (s_VsyncOverride == 1) : RenderSettings::VsyncEnabled();
		}

		Rhi::PresentMode DesiredPresentMode()
		{
			if (const char* mode = PresentModeEnv())
			{
				if (std::strcmp(mode, "immediate") == 0)
					return Rhi::PresentMode::Immediate;
				if (std::strcmp(mode, "mailbox") == 0)
					return Rhi::PresentMode::Mailbox;
				if (std::strcmp(mode, "fifo") == 0)
					return Rhi::PresentMode::Fifo;
			}
			return DesiredVsync() ? Rhi::PresentMode::Fifo : Rhi::PresentMode::Immediate;
		}

		struct FrameTiming
		{
			bool Enabled = false;
			double BeginStamp = 0.0;
			double Fence = 0, Acquire = 0, TransitionIn = 0, Scene = 0, Ui = 0,
				TransitionOut = 0, Present = 0, FenceSubmit = 0, Rebuild = 0, Total = 0;
			uint32_t Frames = 0;
			uint32_t Submits = 0;
			uint32_t Rebuilds = 0;
		};

		FrameTiming& Timing()
		{
			static FrameTiming timing = [] {
				FrameTiming out;
				const char* env = std::getenv("WLD_FRAME_TIMING");
				out.Enabled = env && env[0] != '\0' && env[0] != '0';
				return out;
			}();
			return timing;
		}

		double TimingNowMs()
		{
			return std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		struct TimingScope
		{
			explicit TimingScope(double& sink) : m_Sink(&sink), m_Start(0.0)
			{
				if (Timing().Enabled)
					m_Start = TimingNowMs();
			}
			~TimingScope()
			{
				if (m_Sink && Timing().Enabled)
					*m_Sink += TimingNowMs() - m_Start;
			}
			double* m_Sink;
			double m_Start;
		};

		void TimingCountSubmit()
		{
			FrameTiming& timing = Timing();
			if (timing.Enabled)
				++timing.Submits;
		}

		void TimingBeginFrame()
		{
			FrameTiming& timing = Timing();
			if (timing.Enabled)
				timing.BeginStamp = TimingNowMs();
		}

		void TimingEndFrame()
		{
			FrameTiming& timing = Timing();
			if (!timing.Enabled || timing.BeginStamp <= 0.0)
				return;
			timing.Total += TimingNowMs() - timing.BeginStamp;
			timing.BeginStamp = 0.0;
			if (++timing.Frames < 120)
				return;
			const double frames = static_cast<double>(timing.Frames);
			WLD_CORE_INFO("[frame-timing] total={0:.2f} fence={1:.2f} acquire={2:.2f} transIn={3:.2f} "
				"scene={4:.2f} ui={5:.2f} transOut={6:.2f} present={7:.2f} fenceSubmit={8:.2f} "
				"rebuild={9:.2f} submits/frame={10:.1f} rebuilds/frame={11:.2f} (ms/frame, n={12})",
				timing.Total / frames, timing.Fence / frames, timing.Acquire / frames,
				timing.TransitionIn / frames, timing.Scene / frames, timing.Ui / frames,
				timing.TransitionOut / frames, timing.Present / frames, timing.FenceSubmit / frames,
				timing.Rebuild / frames, static_cast<double>(timing.Submits) / frames,
				static_cast<double>(timing.Rebuilds) / frames, timing.Frames);
			timing.Fence = timing.Acquire = timing.TransitionIn = timing.Scene = timing.Ui = 0.0;
			timing.TransitionOut = timing.Present = timing.FenceSubmit = timing.Rebuild = timing.Total = 0.0;
			timing.Submits = 0;
			timing.Rebuilds = 0;
			timing.Frames = 0;
		}

		template <typename... Args>
		void PresentTrace(const char* format, Args&&... args)
		{
			if (PresentTraceEnabled())
				WLD_CORE_INFO(format, std::forward<decltype(args)>(args)...);
		}

		Rhi::Handle<Rhi::Semaphore> TakePresentWait(PresentTarget& state, uint32_t slot)
		{
			if (state.FrameStartPending && !state.FrameStart.empty())
			{
				state.FrameStartPending = false;
				return state.FrameStart[slot % state.FrameStart.size()];
			}
			if (!state.AcquireConsumed && !state.ImageReady.empty())
			{
				state.AcquireConsumed = true;
				return state.ImageReady[slot % state.ImageReady.size()];
			}
			return nullptr;
		}

		void ReleasePresentState(PresentTarget& state)
		{
			state.Framebuffers.clear();
			state.Framebuffer = nullptr;
			state.Image = nullptr;
			state.Swapchain = nullptr;
			state.Queue = nullptr;
			state.ImageReady.clear();
			state.FrameStart.clear();
			state.PresentReady.clear();
			state.FrameStartPending = false;
			state.AcquireConsumed = false;
			state.UiSubmitted = false;
			state.Dirty = true;
		}

		bool DeviceLost(const Rhi::Handle<Rhi::Device>& device)
		{
			if (!device)
				return false;
			const auto vulkanDevice = std::dynamic_pointer_cast<Rhi::Vulkan::VulkanDevice>(device);
			return vulkanDevice && vulkanDevice->IsDeviceLost();
		}

		// Some WSI implementations block the CPU in vkQueuePresentKHR until
		// rendering finishes. Keep at most one already submitted main image
		// until the next frame actually needs the queue. The CPU can then run
		// animation, physics and extraction while the GPU draws that image.
		// No worker touches a VkQueue, and no second image is acquired first.
		struct PresentOverlap
		{
			Rhi::Handle<Rhi::Semaphore> Ready;
			uint64_t Frame = 0;
			double LastReturn = 0.0;
			uint32_t Blocking = 0;
			bool AcquireOnUse = false;
			bool FlushEditorScene = false;
		};
		PresentOverlap s_Overlap;
		thread_local bool s_CanDrainHostImage = false;
		constexpr uint32_t kBlockingPresents = 3;

		void PresentImage(PresentTarget& state, const Rhi::Handle<Rhi::Semaphore>& wait, uint64_t frame, bool deferred)
		{
			const double start = TimingNowMs();
			state.Swapchain->Present(wait);
			if (const auto vk = std::dynamic_pointer_cast<Rhi::Vulkan::VulkanSwapchain>(state.Swapchain))
			{
				const auto result = vk->LastPresentResult();
				if (wait && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) ++state.UiPresented;
				if (result != VK_SUCCESS) state.Dirty = true;
			}
			const double end = TimingNowMs();
			if (Timing().Enabled) Timing().Present += end - start;
			PresentTrace("[present] presented frame={0} imageIndex={1}", frame, state.ImageIndex);
			if (&state != &s_MainPresent) return;
			if (!deferred)
				s_Overlap.Blocking = end - start > 1.0 ? std::min(kBlockingPresents, s_Overlap.Blocking + 1) : 0;
			static const bool trace = [] {
				const char* env = std::getenv("WLD_VK_PRESENT_TIMING");
				return env && *env && *env != '0';
			}();
			if (trace && s_Overlap.LastReturn > 0.0)
				WLD_CORE_INFO("[present-timing] frame={0} interval_ms={1:.6f} wait_ms={2:.6f} deferred={3} returned_us={4}",
					frame, end - s_Overlap.LastReturn, end - start, int(deferred), static_cast<int64_t>(end * 1000.));
			s_Overlap.LastReturn = end;
		}

		void AcquireMainIfNeeded()
		{
			if (s_Overlap.AcquireOnUse)
				Renderer::BeginFramePresent(&s_MainPresent);
		}

		void WarnDeviceLostSkipOnce(const char* action)
		{
			static bool warned = false;
			if (warned)
				return;
			warned = true;
			WLD_CORE_WARN("[shutdown] Device lost: skipping GPU wait/drain ({0}), continuing CPU resource cleanup in original order",
				action ? action : "?");
		}
	}

	void Renderer::Init()
	{
		std::string requested = "opengl";
		std::filesystem::path manifestPath;
		if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			std::string manifestError;
			World::Asset::ProjectManifest manifest;
			if (World::Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError))
				requested = manifest.Renderer;
		}
		Init(requested);
	}

	void Renderer::Init(const std::string& backend)
	{
		if (m_Device)
			Shutdown();

		const Rhi::Backend requestedBackend =
			backend == "vulkan" ? Rhi::Backend::Vulkan : Rhi::Backend::OpenGL;
		std::string error;
		Rhi::DeviceDesc deviceDesc;
		bool enableValidation = false;
#if defined(WLD_DEBUG)
		enableValidation = true;
#endif
		if (const char* validation = std::getenv("WLD_VULKAN_VALIDATION"))
			enableValidation = validation[0] != '0';
		deviceDesc.EnableValidation = enableValidation;
		if (enableValidation)
			WLD_CORE_INFO("[rhi] Vulkan validation layers requested (ignored if layers unavailable)");
		m_Device = Rhi::CreateDevice(requestedBackend, deviceDesc, &error);
		if (!m_Device)
		{
			WLD_CORE_WARN("Requested backend '{0}' unavailable ({1}); falling back to OpenGL",
				backend, error);
			error.clear();
			m_Device = Rhi::CreateDevice(Rhi::Backend::OpenGL, {}, &error);
		}
		WLD_CORE_ASSERT(m_Device, "Failed to create RHI device: {0}", error);

		RendererAPI::SetAPI(requestedBackend == Rhi::Backend::Vulkan && m_Device->GetCapabilities().BackendName == "Vulkan"
			? RendererAPI::API::Vulkan : RendererAPI::API::OpenGL);
		s_BackendName = RendererAPI::GetAPI() == RendererAPI::API::Vulkan ? "vulkan" : "opengl";

		RenderCommand::Init();
		Renderer2D::Init();
		Renderer3D::Init();
		const bool vsync = DesiredVsync();
		if (Application::HasInstance())
		{
			Window& window = Application::Get().GetWindow();
			if (window.IsVsync() != vsync)
				window.SetVsync(vsync);
		}
		WLD_CORE_INFO("[render] vsync={0} present_mode={1}", vsync ? "on" : "off",
			vsync ? "fifo" : "immediate");
		WLD_CORE_INFO("RHI backend initialized: {0}", s_BackendName);
	}

	void Renderer::Shutdown()
	{
		WLD_TRACE_FUNCTION();
		PendingCaptures().clear();
		HostPresentation::Drain();
		s_Overlap = {};
		RunDeferredReleases(std::numeric_limits<uint64_t>::max());
		if (m_Device && !DeviceLost(m_Device))
			m_Device->WaitIdle();
		else if (m_Device)
			WarnDeviceLostSkipOnce("Renderer::Shutdown (WaitIdle)");
		for (uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			s_FrameFences[i] = nullptr;
			s_FrameFenceSubmitted[i] = false;
		}
		s_GlQueue = nullptr;
		{
			auto hooks = DeviceReleaseHooks();
			for (auto& [owner, hook] : hooks)
			{
				if (hook)
					hook();
			}
		}
		TerrainRenderer::Shutdown();
		FoliageRenderer::Shutdown();
		Renderer2D::Shutdown();
		Renderer3D::Shutdown();
		RunDeferredReleases(std::numeric_limits<uint64_t>::max());
		s_GlobalDescriptorSetLayout = nullptr;
		s_PresentPass = nullptr;
		ReleasePresentState(s_MainPresent);
		s_MainPresent.Dirty = true;
		for (const std::unique_ptr<PresentTarget>& target : s_AuxPresent)
		{
			ReleasePresentState(*target);
			target->Dirty = true;
		}
		s_ActivePresent = &s_MainPresent;
		m_Device = nullptr;
		s_BackendName = "opengl";
	}

	bool Renderer::SetRequestedRenderer(const std::string& name)
	{
		const std::string requested = name == "vulkan" ? "vulkan" : "opengl";
		return requested != s_BackendName;
	}

	std::string Renderer::GetBackendName()
	{
		return s_BackendName;
	}

	ShaderReloadResult Renderer::ReloadShaders()
	{
		ShaderReloadResult result;
		if (!m_Device)
		{
			result.Error = "RHI device is not initialized";
			return result;
		}
		WLD_TRACE_FUNCTION();

		{
			std::string error;
			const uint32_t pipelines = Renderer2D::ReloadShaders(&error);
			++result.Owners;
			if (pipelines == 0)
			{
				++result.Failed;
				if (result.Error.empty())
					result.Error = "Renderer2D: " + (error.empty() ? std::string("reload failed") : error);
			}
			else
			{
				result.Pipelines += pipelines;
			}
		}
		{
			std::string error;
			const uint32_t pipelines = Renderer3D::ReloadShaders(&error);
			++result.Owners;
			if (pipelines == 0)
			{
				++result.Failed;
				if (result.Error.empty())
					result.Error = "Renderer3D: " + (error.empty() ? std::string("reload failed") : error);
			}
			else
			{
				result.Pipelines += pipelines;
			}
		}
		const uint32_t wuiInstances = Wui::WuiRhiBackend::InvalidateShaders();
		if (wuiInstances > 0)
		{
			++result.Owners;
			result.Pipelines += wuiInstances;
		}

		if (result.Failed > 0)
		{
			WLD_CORE_ERROR("[shader-hot-reload] engine shaders rebuild failed (failed={0}): {1}",
				result.Failed, result.Error);
		}
		WLD_CORE_INFO("[shader-hot-reload] engine shaders rebuilt owners={0} pipelines={1} failed={2}",
			result.Owners, result.Pipelines, result.Failed);
		return result;
	}

	void Renderer::SetVsync(bool enabled)
	{
		s_VsyncOverride = enabled ? 1 : 0;
		WLD_CORE_INFO("[render] vsync toggled: {0}", enabled ? "on" : "off");
		if (Application::HasInstance())
		{
			Window& window = Application::Get().GetWindow();
			if (window.IsVsync() != enabled)
				window.SetVsync(enabled);
		}
		if (s_MainPresent.Swapchain)
			s_MainPresent.Dirty = true;
	}

	bool Renderer::IsVsyncEnabled()
	{
		return DesiredVsync();
	}

	uint32_t Renderer::FrameSlot()
	{
		return static_cast<uint32_t>(s_FrameNumber % kFramesInFlight);
	}

	uint64_t Renderer::FrameNumber()
	{
		return s_FrameNumber;
	}

	void Renderer::BeginFrame()
	{
		if (!m_Device)
			return;
		if (s_BackendName == "vulkan")
		{
			if (const char* simulate = std::getenv("WLD_VK_SIMULATE_DEVICE_LOST"))
			{
				const uint64_t targetFrame = std::strtoull(simulate, nullptr, 10);
				if (targetFrame != 0 && s_FrameNumber == targetFrame)
				{
					if (const auto vulkanDevice = std::dynamic_pointer_cast<Rhi::Vulkan::VulkanDevice>(m_Device))
						vulkanDevice->NotifyDeviceLost("simulated (WLD_VK_SIMULATE_DEVICE_LOST)");
				}
			}
		}
		TimingBeginFrame();
		const uint32_t slot = FrameSlot();
		if (s_BackendName == "vulkan" && s_FrameFenceSubmitted[slot])
		{
			if (DeviceLost(m_Device))
			{
				WarnDeviceLostSkipOnce("Renderer::BeginFrame");
				s_FrameFenceSubmitted[slot] = false;
			}
			else
			{
				TimingScope fenceScope(Timing().Fence);
				if (!s_FrameFences[slot])
					s_FrameFences[slot] = m_Device->CreateFence(false);
				s_FrameFences[slot]->Wait();
				s_FrameFences[slot]->Reset();
				s_FrameFenceSubmitted[slot] = false;
			}
		}
		RunDeferredReleases(s_FrameNumber);
	}

	void Renderer::EndFrame()
	{
		const uint32_t slot = FrameSlot();
		// On a busy desktop a long GL command queue can make SwapBuffers
		// absorb an extra frame at irregular intervals. Let a game opt into a
		// bounded wait on its own submission, without waiting for device idle.
		// Native multi-window editor contexts must keep independent timelines.
		if (m_Device && s_GlQueue && s_BackendName == "opengl" && EngineEnvironment::IsPureGameRuntime())
		{
			const auto waitMs = std::min(RenderSettings::Get().OpenGLPresentWaitMs, Asset::RenderingSettings::MaxPresentWaitMs);
			if (waitMs)
			{
				auto& fence = s_FrameFences[slot];
				if (!fence) fence = m_Device->CreateFence(false);
				if (fence)
				{
					Rhi::SubmitInfo marker;
					marker.Fence = fence;
					s_GlQueue->Submit(marker);
					fence->Wait(uint64_t(waitMs) * 1'000'000u);
					fence->Reset();
				}
			}
		}
		if (s_FrameHadSubmission && !s_FrameFenceSubmitted[slot]
			&& m_Device && s_BackendName == "vulkan" && s_ActivePresent && s_ActivePresent->Queue)
		{
			if (!s_FrameFences[slot])
				s_FrameFences[slot] = m_Device->CreateFence(false);
			Rhi::SubmitInfo submit;
			submit.Fence = s_FrameFences[slot];
			{
				TimingScope submitScope(Timing().FenceSubmit);
				s_ActivePresent->Queue->Submit(submit);
				TimingCountSubmit();
			}
			s_FrameFenceSubmitted[slot] = true;
			// The wait is advisory. Keep the fence alive and submitted until
			// BeginFrame reclaims this slot, including after a timeout.
			if (s_FrameFences[slot] && EngineEnvironment::IsPureGameRuntime() && !DeviceLost(m_Device))
			{
				const auto waitMs = std::min(RenderSettings::Get().VulkanPresentWaitMs, Asset::RenderingSettings::MaxPresentWaitMs);
				if (waitMs)
					s_FrameFences[slot]->Wait(uint64_t(waitMs) * 1'000'000u);
			}
		}
		s_FrameHadSubmission = false;
		++s_FrameNumber;
		TimingEndFrame();
	}

	void Renderer::QueueRelease(std::function<void()> release)
	{
		if (!release)
			return;
		if (!m_Device || s_BackendName != "vulkan")
		{
			release();
			return;
		}
		s_DeferredReleases.emplace_back(s_FrameNumber + kFramesInFlight, std::move(release));
	}

	void Renderer::WaitForGpu()
	{
		HostPresentation::Drain();
		if (!m_Device || s_BackendName != "vulkan")
			return;
		if (DeviceLost(m_Device))
		{
			WarnDeviceLostSkipOnce("Renderer::WaitForGpu (WaitIdle)");
			return;
		}
		m_Device->WaitIdle();
	}

	void Renderer::RegisterDeviceReleaseHook(void* owner, std::function<void()> hook)
	{
		auto& hooks = DeviceReleaseHooks();
		for (auto& [key, existing] : hooks)
		{
			if (key == owner)
			{
				existing = std::move(hook);
				return;
			}
		}
		hooks.emplace_back(owner, std::move(hook));
	}

	void Renderer::UnregisterDeviceReleaseHook(void* owner)
	{
		auto& hooks = DeviceReleaseHooks();
		for (auto it = hooks.begin(); it != hooks.end(); ++it)
		{
			if (it->first == owner)
			{
				hooks.erase(it);
				return;
			}
		}
	}

	Rhi::Handle<Rhi::DescriptorSetLayout> Renderer::GetGlobalDescriptorSetLayout()
	{
		if (!s_GlobalDescriptorSetLayout && m_Device)
		{
			Rhi::DescriptorSetLayoutDesc desc;
			desc.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex), 1 });
			desc.Bindings.push_back({ 2, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.Bindings.push_back({ 3, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.Bindings.push_back({ 6, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.Bindings.push_back({ 7, Rhi::DescriptorType::StorageBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.Bindings.push_back({ 12, Rhi::DescriptorType::StorageBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.Bindings.push_back({ 13, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.Bindings.push_back({ 14, Rhi::DescriptorType::StorageBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.Bindings.push_back({ 15, Rhi::DescriptorType::StorageBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			desc.DebugName = "Global.Set0";
			s_GlobalDescriptorSetLayout = m_Device->CreateDescriptorSetLayout(desc);
		}
		return s_GlobalDescriptorSetLayout;
	}

	void Renderer::OnWindowResize(uint32_t width, uint32_t height)
	{
		RenderCommand::SetViewport(0, 0, width, height);
		s_MainPresent.Dirty = true;
	}

	Rhi::Handle<Rhi::RenderPass> Renderer::GetPresentRenderPass()
	{
		if (!s_PresentPass && m_Device)
		{
			Rhi::RenderPassDesc desc;
			Rhi::RenderPassAttachment color;
			const bool vulkan = s_BackendName == "vulkan";
			color.Format = vulkan ? Rhi::Format::B8G8R8A8_UNORM : Rhi::Format::R8G8B8A8_UNORM;
			color.Samples = Rhi::SampleCount::Count1;
			color.Load = vulkan ? Rhi::LoadOp::Clear : Rhi::LoadOp::Load;
			color.Store = Rhi::StoreOp::Store;
			color.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			color.FinalLayout = vulkan ? Rhi::AttachmentLayout::Present : Rhi::AttachmentLayout::ColorAttachment;
			desc.Attachments = { color };
			Rhi::SubpassDesc subpass;
			subpass.ColorAttachments = { { 0, Rhi::AttachmentLayout::ColorAttachment } };
			desc.Subpasses = { subpass };
			desc.DebugName = "Present";
			s_PresentPass = m_Device->CreateRenderPass(desc);
		}
		return s_PresentPass;
	}

	PresentTarget* Renderer::MainPresentTarget()
	{
		return &s_MainPresent;
	}

	PresentTarget* Renderer::CreatePresentTarget(const PresentTargetDesc& desc)
	{
		auto state = std::make_unique<PresentTarget>();
		state->NativeWindow = desc.NativeWindow;
		state->Width = desc.Width;
		state->Height = desc.Height;
		s_AuxPresent.push_back(std::move(state));
		return s_AuxPresent.back().get();
	}

	void Renderer::DestroyPresentTarget(PresentTarget* target)
	{
		if (!target || target == &s_MainPresent)
			return;
		auto* state = static_cast<PresentTarget*>(target);
		if (s_ActivePresent == state)
			s_ActivePresent = &s_MainPresent;
		auto& pending = PendingCaptures();
		pending.erase(std::remove_if(pending.begin(), pending.end(),
			[target](const auto& request) { return request.Target == target; }), pending.end());
		if (state->Swapchain && m_Device && !DeviceLost(m_Device))
			m_Device->WaitIdle();
		ReleasePresentState(*state);
		s_AuxPresent.erase(std::remove_if(s_AuxPresent.begin(), s_AuxPresent.end(),
			[state](const std::unique_ptr<PresentTarget>& candidate) { return candidate.get() == state; }),
			s_AuxPresent.end());
	}

	void Renderer::ResizePresentTarget(PresentTarget* target, uint32_t width, uint32_t height)
	{
		PresentTarget* state = target ? static_cast<PresentTarget*>(target) : &s_MainPresent;
		if (state->Swapchain && state->Width == width && state->Height == height)
			return;
		state->Width = width;
		state->Height = height;
		state->Dirty = true;
	}

	bool HostPresentation::CanDrain()
	{
		return s_CanDrainHostImage && s_Overlap.Ready && !s_MainPresent.Dirty && s_AuxPresent.empty();
	}

	void HostPresentation::Drain()
	{
		s_CanDrainHostImage = false;
		if (!s_Overlap.Ready) return;
		auto ready = std::move(s_Overlap.Ready);
		if (s_MainPresent.Swapchain && !DeviceLost(Renderer::GetDevice()))
			PresentImage(s_MainPresent, ready, s_Overlap.Frame, true);
	}

	void HostPresentation::Begin()
	{
		if (s_BackendName == "opengl") s_MainPresent.UiSubmitted = false;
		s_Overlap.FlushEditorScene = s_BackendName == "opengl" && !EngineEnvironment::IsPureGameRuntime();
		if (s_Overlap.Ready && !s_MainPresent.Dirty && s_AuxPresent.empty())
		{
			s_CanDrainHostImage = true;
			s_ActivePresent = &s_MainPresent;
			s_Overlap.AcquireOnUse = true;
		}
		else Renderer::BeginFramePresent();
	}

	bool Renderer::BeginFramePresent(PresentTarget* target)
	{
		PresentTarget& state = target ? *static_cast<PresentTarget*>(target) : s_MainPresent;
		if (&state == &s_MainPresent)
		{
			s_Overlap.AcquireOnUse = false;
			HostPresentation::Drain();
		}
		else AcquireMainIfNeeded();
		s_ActivePresent = &state;
		if (!m_Device || s_BackendName != "vulkan")
			return true;
		if (const auto vulkanDevice = std::dynamic_pointer_cast<Rhi::Vulkan::VulkanDevice>(m_Device);
			vulkanDevice && vulkanDevice->IsDeviceLost())
			return false;
		if (state.Dirty || !state.Swapchain)
		{
			if (&state == &s_MainPresent) s_Overlap.Blocking = 0;
			TimingScope rebuildScope(Timing().Rebuild);
			if (Timing().Enabled)
				++Timing().Rebuilds;
			m_Device->WaitIdle();
			ReleasePresentState(state);
			state.Dirty = false;
			void* nativeWindow = state.NativeWindow;
			if (!nativeWindow && Application::HasInstance())
				nativeWindow = Application::Get().GetWindow().GetNativeWindow();
			if (!nativeWindow)
				return false;
			Rhi::SwapchainDesc swapDesc;
			swapDesc.NativeWindow = nativeWindow;
			swapDesc.Format = Rhi::Format::B8G8R8A8_UNORM;
			swapDesc.Present = state.IsMain
				? DesiredPresentMode()
				: (DesiredVsync() ? Rhi::PresentMode::Mailbox : Rhi::PresentMode::Immediate);
			swapDesc.DebugName = state.IsMain ? "MainSwapchain" : "AuxSwapchain";
			state.Swapchain = m_Device->CreateSwapchain(swapDesc);
			state.Queue = m_Device->CreateQueue("Present");
			state.QueueDevice = m_Device.get();
			const uint32_t imageCount = std::max(1u, state.Swapchain->GetImageCount());
			state.ImageReady.clear();
			state.PresentReady.clear();
			state.ImageReady.reserve(kFramesInFlight);
			state.PresentReady.reserve(imageCount);
			state.FrameStart.reserve(kFramesInFlight);
			for (uint32_t i = 0; i < kFramesInFlight; ++i)
			{
				state.ImageReady.push_back(m_Device->CreateSemaphore());
				state.FrameStart.push_back(m_Device->CreateSemaphore());
			}
			for (uint32_t i = 0; i < imageCount; ++i)
			{
				state.PresentReady.push_back(m_Device->CreateSemaphore());
			}
			state.UiSubmitted = false;
		}
		if (!state.Swapchain)
			return false;
		Rhi::AcquireResult acquired;
		{
			TimingScope acquireScope(Timing().Acquire);
			acquired = state.Swapchain->AcquireNext(
				state.ImageReady.empty() ? nullptr : state.ImageReady[FrameSlot() % state.ImageReady.size()]);
		}
		PresentTrace("[present] frame={0} acquire image={1} outOfDate={2} swapchain={3}",
			s_FrameNumber, acquired.ImageIndex, acquired.OutOfDate ? 1 : 0,
			static_cast<int>(state.Swapchain ? 1 : 0));
		PresentTrace("[present] semaphore handles: imageReady={0} frameStart={1}",
			state.ImageReady.empty() ? 0ull : std::static_pointer_cast<Rhi::Vulkan::VulkanSemaphore>(
				state.ImageReady[FrameSlot() % state.ImageReady.size()])->DebugHandle(),
			state.FrameStart.empty() ? 0ull : std::static_pointer_cast<Rhi::Vulkan::VulkanSemaphore>(
				state.FrameStart[FrameSlot() % state.FrameStart.size()])->DebugHandle());
		if (acquired.Failed || acquired.OutOfDate)
		{
			state.FrameStartPending = false;
			state.AcquireConsumed = true;
			state.UiSubmitted = false;
			state.Image = nullptr;
			state.Framebuffer = nullptr;
			state.Dirty = true;
			return false;
		}
		if (acquired.Suboptimal)
			state.Dirty = true;
		state.Image = acquired.Image;
		state.ImageIndex = acquired.ImageIndex;
		state.FrameStartPending = false;
		state.AcquireConsumed = false;
		state.UiSubmitted = false;
		const auto vulkanSwapchain = std::dynamic_pointer_cast<Rhi::Vulkan::VulkanSwapchain>(state.Swapchain);
		if (vulkanSwapchain && state.Image)
		{
			const uint32_t startSlot = FrameSlot();
			const Rhi::Handle<Rhi::Semaphore> acquireSemaphore = state.ImageReady.empty()
				? nullptr : state.ImageReady[startSlot % state.ImageReady.size()];
			const Rhi::Handle<Rhi::Semaphore> frameStartSemaphore = state.FrameStart.empty()
				? nullptr : state.FrameStart[startSlot % state.FrameStart.size()];
			{
				TimingScope transitionScope(Timing().TransitionIn);
				state.FrameStartPending = vulkanSwapchain->TransitionImage(state.ImageIndex,
					VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, frameStartSemaphore, acquireSemaphore);
				if (state.FrameStartPending)
					TimingCountSubmit();
			}
			PresentTrace("[present] transition submitted={0} acquireSem={1} frameStartSem={2}",
				static_cast<int>(state.FrameStartPending),
				acquireSemaphore ? static_cast<uint64_t>(std::static_pointer_cast<Rhi::Vulkan::VulkanSemaphore>(acquireSemaphore)->DebugHandle()) : 0ull,
				frameStartSemaphore ? static_cast<uint64_t>(std::static_pointer_cast<Rhi::Vulkan::VulkanSemaphore>(frameStartSemaphore)->DebugHandle()) : 0ull);
			state.AcquireConsumed = state.FrameStartPending;
			if (!state.FrameStartPending)
			{
				state.Dirty = true;
				state.Image = nullptr;
				state.Framebuffer = nullptr;
				return false;
			}
		}
		if (state.Image)
		{
			if (state.Framebuffers.size() <= state.ImageIndex)
				state.Framebuffers.resize(state.ImageIndex + 1);
			if (!state.Framebuffers[state.ImageIndex])
			{
				Rhi::FramebufferDesc framebufferDesc;
				framebufferDesc.RenderPass = GetPresentRenderPass();
				framebufferDesc.Extent = state.Swapchain->GetExtent();
				framebufferDesc.Attachments = { state.Image };
				framebufferDesc.DebugName = "Present";
				state.Framebuffers[state.ImageIndex] = m_Device->CreateFramebuffer(framebufferDesc);
			}
			state.Framebuffer = state.Framebuffers[state.ImageIndex];
		}
		return true;
	}

	static void EndPresentTarget(PresentTarget* target, bool hostFrame)
	{
		AcquireMainIfNeeded();
		PresentTarget& state = target ? *static_cast<PresentTarget*>(target) : s_MainPresent;
		if (state.FrameStartPending && !state.FrameStart.empty() && state.Queue && s_BackendName == "vulkan")
		{
			const uint32_t slot = Renderer::FrameSlot();
			Rhi::SubmitInfo drain;
			drain.WaitSemaphores = { state.FrameStart[slot % state.FrameStart.size()] };
			{
				TimingScope submitScope(Timing().TransitionOut);
				state.Queue->Submit(drain);
				TimingCountSubmit();
			}
			state.FrameStartPending = false;
			PresentTrace("[present] drained unused frame-start semaphore frame={0} slot={1}", s_FrameNumber, slot);
		}
		const size_t presentIndex = std::min<size_t>(state.ImageIndex,
			state.PresentReady.empty() ? 0 : state.PresentReady.size() - 1);
		if (state.Image && state.Swapchain && !state.PresentReady.empty() && state.PresentReady[presentIndex]
			&& !DeviceLost(Renderer::GetDevice()))
		{
			const auto vulkanSwapchain = std::dynamic_pointer_cast<Rhi::Vulkan::VulkanSwapchain>(state.Swapchain);
			if (vulkanSwapchain && state.Image && !state.UiSubmitted)
			{
				TimingScope transitionScope(Timing().TransitionOut);
				if (vulkanSwapchain->TransitionImage(state.ImageIndex, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
					nullptr, nullptr))
					TimingCountSubmit();
			}
			const Rhi::Handle<Rhi::Semaphore> presentWait =
				state.UiSubmitted ? state.PresentReady[presentIndex] : nullptr;
			if (hostFrame && presentWait && s_Overlap.Blocking >= kBlockingPresents && !state.Dirty
				&& s_AuxPresent.empty() && !RenderSettings::Get().VulkanPresentWaitMs)
			{
				s_Overlap.Frame = s_FrameNumber;
				s_Overlap.Ready = presentWait;
			}
			else PresentImage(state, presentWait, s_FrameNumber, false);
		}
		state.Image = nullptr;
		state.Framebuffer = nullptr;
		if (target)
			s_ActivePresent = &s_MainPresent;
	}

	uint64_t Renderer::PresentedUiCount(PresentTarget* target)
	{
		return (target ? *target : s_MainPresent).UiPresented;
	}

	void Renderer::MainWindowSwapped()
	{
		if (s_MainPresent.UiSubmitted) ++s_MainPresent.UiPresented;
		s_MainPresent.UiSubmitted = false;
	}

	void Renderer::EndFramePresent(PresentTarget* target) { EndPresentTarget(target, false); }
	void HostPresentation::End() { EndPresentTarget(nullptr, true); }

	Rhi::Handle<Rhi::Framebuffer> Renderer::GetPresentFramebuffer()
	{
		AcquireMainIfNeeded();
		return s_ActivePresent ? s_ActivePresent->Framebuffer : Rhi::Handle<Rhi::Framebuffer>();
	}

	Rhi::Handle<Rhi::Texture> Renderer::GetPresentTarget()
	{
		AcquireMainIfNeeded();
		return s_ActivePresent ? s_ActivePresent->Image : Rhi::Handle<Rhi::Texture>();
	}

	void Renderer::SubmitUi(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer)
	{
		AcquireMainIfNeeded();
		if (!m_Device || !commandBuffer)
			return;
		if (s_BackendName != "vulkan")
		{
			if (!s_GlQueue)
				s_GlQueue = m_Device->CreateQueue("GL");
			Rhi::SubmitInfo submit;
			submit.CommandBuffers = { commandBuffer };
			s_GlQueue->Submit(submit);
			if (s_ActivePresent == &s_MainPresent) s_MainPresent.UiSubmitted = true;
			return;
		}
		s_FrameHadSubmission = true;
		PresentTarget& state = s_ActivePresent ? *s_ActivePresent : s_MainPresent;
		if (!state.Queue || !state.Image)
		{
			PresentTrace("[present] skip UI submit frame={0} queue={1} image={2}",
				s_FrameNumber, static_cast<int>(state.Queue ? 1 : 0), static_cast<int>(state.Image ? 1 : 0));
			return;
		}
		Rhi::SubmitInfo submit;
		submit.CommandBuffers = { commandBuffer };
		const uint32_t slot = FrameSlot();
		if (const Rhi::Handle<Rhi::Semaphore> wait = TakePresentWait(state, slot))
			submit.WaitSemaphores = { wait };
		const size_t imageIndex = std::min<size_t>(state.ImageIndex,
			state.PresentReady.empty() ? 0 : state.PresentReady.size() - 1);
		if (!state.PresentReady.empty() && state.PresentReady[imageIndex])
		{
			submit.SignalSemaphores = { state.PresentReady[imageIndex] };
			state.UiSubmitted = true;
		}
		{
			TimingScope submitScope(Timing().Ui);
			state.Queue->Submit(submit);
			TimingCountSubmit();
		}
		PresentTrace("[present] UI submitted frame={0} slot={1} imageIndex={2} signalsPresentReady=1",
			s_FrameNumber, slot, state.ImageIndex);
	}

	void Renderer::SubmitScene(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer,
		const Rhi::Handle<Rhi::Texture>& colorTexture)
	{
		AcquireMainIfNeeded();
		if (!m_Device || !commandBuffer)
			return;
		if (s_BackendName != "vulkan")
		{
			if (!s_GlQueue)
				s_GlQueue = m_Device->CreateQueue("GL");
			Rhi::SubmitInfo submit;
			submit.CommandBuffers = { commandBuffer };
			s_GlQueue->Submit(submit);
			// Start drawing the viewport while the CPU lays out the editor.
			// Some drivers batch the whole scene until SwapBuffers otherwise.
			// Flush once, without waiting or moving the window's swap point.
			if (s_Overlap.FlushEditorScene && colorTexture)
			{
				glFlush();
				s_Overlap.FlushEditorScene = false;
			}
			return;
		}
		s_FrameHadSubmission = true;
		PresentTarget& state = s_ActivePresent ? *s_ActivePresent : s_MainPresent;
		if (!state.Queue || state.QueueDevice != m_Device.get())
		{
			static int dropLogged = 0;
			if (dropLogged < 3)
			{
				++dropLogged;
				WLD_CORE_WARN("[scene] submission dropped: queue={0} deviceMatch={1}",
					state.Queue ? 1 : 0, state.Queue && state.QueueDevice == m_Device.get() ? 1 : 0);
			}
			return;
		}
		Rhi::SubmitInfo submit;
		submit.CommandBuffers = { commandBuffer };
		if (const Rhi::Handle<Rhi::Semaphore> wait = TakePresentWait(state, FrameSlot()))
			submit.WaitSemaphores = { wait };
		{
			TimingScope submitScope(Timing().Scene);
			state.Queue->Submit(submit);
			TimingCountSubmit();
		}
		(void)colorTexture;
	}

	void Renderer::Submit(const Ref<class Shader>& shader, const Ref<class VertexArray>& vertexArray, const  glm::mat4& transform)
	{
		shader->Bind();

		WLD_CORE_ERROR("Fix this.");
		//std::dynamic_pointer_cast<OpenGLShader>(shader)->UploadUniformMat4("u_ViewProjection", m_SceneData->ViewProjectionMatrix);
		//std::dynamic_pointer_cast<OpenGLShader>(shader)->UploadUniformMat4("u_Transform", transform);

		//vertexArray->Bind();
		RenderCommand::DrawIndexed(vertexArray);
	}

	void Renderer::CaptureFrame(const std::filesystem::path& path)
	{
		if (!Application::HasInstance())
			return;
		const uint32_t width = Application::Get().GetWindow().GetWidth();
		const uint32_t height = Application::Get().GetWindow().GetHeight();
		std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 3);
		glReadBuffer(GL_BACK);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
			GL_RGB, GL_UNSIGNED_BYTE, pixels.data());

		std::error_code dirEc;
		std::filesystem::create_directories(path.parent_path(), dirEc);
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		if (!file)
		{
			WLD_CORE_ERROR("[capture] cannot open {0}", path.string());
			return;
		}
		file << "P6\n" << width << " " << height << "\n255\n";
		for (uint32_t row = 0; row < height; ++row)
		{
			const uint32_t sourceRow = height - 1 - row;
			file.write(reinterpret_cast<const char*>(pixels.data() + static_cast<size_t>(sourceRow) * width * 3),
				static_cast<std::streamsize>(width) * 3);
		}
		WLD_CORE_INFO("[capture] wrote {0} ({1}x{2})", path.string(), width, height);
	}

	void Renderer::CaptureFramebuffer(const std::filesystem::path& path, uint32_t fbo, uint32_t width, uint32_t height)
	{
		if (width == 0 || height == 0)
			return;
		GLint previous = 0;
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);

		std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 3);
		glReadBuffer(GL_COLOR_ATTACHMENT0);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
			GL_RGB, GL_UNSIGNED_BYTE, pixels.data());

		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		if (!file)
		{
			WLD_CORE_ERROR("[capture] cannot open {0}", path.string());
			return;
		}
		file << "P6\n" << width << " " << height << "\n255\n";
		for (uint32_t row = 0; row < height; ++row)
		{
			const uint32_t sourceRow = height - 1 - row;
			file.write(reinterpret_cast<const char*>(pixels.data() + static_cast<size_t>(sourceRow) * width * 3),
				static_cast<std::streamsize>(width) * 3);
		}
		glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
		WLD_CORE_INFO("[capture] wrote framebuffer {0} ({1}x{2})", path.string(), width, height);
	}

	namespace
	{
		void WriteRgbImage(const std::filesystem::path& path, uint32_t width, uint32_t height,
			const uint8_t* rgb, bool bottomUp);
	}
	void Renderer::CaptureDefaultFramebuffer(const std::filesystem::path& path, uint32_t width, uint32_t height)
	{
		if (width == 0 || height == 0)
			return;
		std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 3);
		GLint previous = 0, readBuffer = 0, alignment = 0;
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		glGetIntegerv(GL_READ_BUFFER, &readBuffer);
		glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
		glReadBuffer(GL_BACK);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
			GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
		glPixelStorei(GL_PACK_ALIGNMENT, alignment);
		glReadBuffer(static_cast<GLenum>(readBuffer));
		glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous));
		WriteRgbImage(path, width, height, pixels.data(), true);
	}

	void Renderer::RequestPresentCapture(PresentTarget* target, const std::filesystem::path& path,
		uint32_t width, uint32_t height)
	{
		if (path.empty() || width == 0 || height == 0)
			return;
		PendingCaptures().push_back({ target, path, width, height });
	}

	void Renderer::FlushPresentCaptures()
	{
		if (PendingCaptures().empty() || !m_Device)
			return;
		AcquireMainIfNeeded();
		PresentTarget& active = s_ActivePresent ? *s_ActivePresent : s_MainPresent;
		const bool mainTarget = (&active == &s_MainPresent);
		for (size_t i = 0; i < PendingCaptures().size();)
		{
			const PendingPresentCapture pending = PendingCaptures()[i];
			const bool matches = (pending.Target == nullptr) ? mainTarget
				: (pending.Target == &active);
			if (!matches)
			{
				++i;
				continue;
			}
			PendingCaptures().erase(PendingCaptures().begin() + static_cast<std::ptrdiff_t>(i));
			if (s_BackendName != "vulkan")
			{
				if (mainTarget)
					CaptureFrame(pending.Path);
				else if (active.Width == pending.Width && active.Height == pending.Height)
					CaptureDefaultFramebuffer(pending.Path, active.Width, active.Height);
				else
					WLD_CORE_WARN("[capture] floating window resized before readback");
				continue;
			}
			if (!active.Image || !active.Queue || active.QueueDevice != m_Device.get())
			{
				WLD_CORE_WARN("[capture] present target not ready for capture");
				continue;
			}
			const auto& image = active.Image->GetDesc();
			if (!(image.Usage & Rhi::TextureUsageTransferSrc) ||
				image.Extent.Width != pending.Width || image.Extent.Height != pending.Height)
			{
				WLD_CORE_WARN("[capture] present image does not support readback at the requested size");
				continue;
			}
			Rhi::BufferDesc readbackDesc;
			readbackDesc.Size = static_cast<uint64_t>(pending.Width) * pending.Height * 4;
			readbackDesc.Usage = Rhi::BufferUsageTransferDst;
			readbackDesc.Memory = Rhi::MemoryHint::HostVisible;
			readbackDesc.DebugName = "PresentCaptureReadback";
			Rhi::Handle<Rhi::Buffer> readback = m_Device->CreateBuffer(readbackDesc);
			if (!readback)
				continue;
			//
			active.Queue->ExecuteImmediate([&](Rhi::CommandBuffer& cmd)
			{
				Rhi::ResourceBarrier toCopy;
				toCopy.Texture = active.Image;
				toCopy.Before = Rhi::ResourceState::ShaderReadOnly;
				toCopy.After = Rhi::ResourceState::CopySrc;
				cmd.PipelineBarrier({ toCopy });
				cmd.CopyTextureToBuffer(active.Image, readback, 0);
				Rhi::ResourceBarrier backToPresent;
				backToPresent.Texture = active.Image;
				backToPresent.Before = Rhi::ResourceState::CopySrc;
				backToPresent.After = Rhi::ResourceState::Present;
				cmd.PipelineBarrier({ backToPresent });
			});

			const uint8_t* pixels = static_cast<const uint8_t*>(readback->Map());
			if (!pixels)
			{
				WLD_CORE_ERROR("[capture] present readback buffer is not mappable");
				continue;
			}
			std::vector<uint8_t> rgb(static_cast<size_t>(pending.Width) * pending.Height * 3);
			const Rhi::Format sourceFormat = active.Image->GetDesc().Format;
			const bool sourceIsBgra = sourceFormat == Rhi::Format::B8G8R8A8_UNORM
				|| sourceFormat == Rhi::Format::B8G8R8A8_SRGB;
			for (uint32_t y = 0; y < pending.Height; ++y)
			{
				const uint8_t* source = pixels + static_cast<size_t>(y) * pending.Width * 4;
				uint8_t* dest = rgb.data() + static_cast<size_t>(y) * pending.Width * 3;
				for (uint32_t x = 0; x < pending.Width; ++x)
				{
					dest[x * 3 + 0] = sourceIsBgra ? source[x * 4 + 2] : source[x * 4 + 0];
					dest[x * 3 + 1] = source[x * 4 + 1];
					dest[x * 3 + 2] = sourceIsBgra ? source[x * 4 + 0] : source[x * 4 + 2];
				}
			}
			WriteRgbImage(pending.Path, pending.Width, pending.Height, rgb.data(), false);			readback->Unmap();
			WLD_CORE_INFO("[capture] wrote present target {0} ({1}x{2})",
				pending.Path.string(), pending.Width, pending.Height);
		}
	}

		namespace
	{
		uint32_t PngCrc32(const uint8_t* data, size_t length)
		{
			uint32_t crc = 0xFFFFFFFFu;
			for (size_t i = 0; i < length; ++i)
			{
				crc ^= data[i];
				for (int k = 0; k < 8; ++k)
					crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
			}
			return ~crc;
		}

		void PutBE32(std::vector<uint8_t>& out, uint32_t value)
		{
			out.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
			out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
			out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
			out.push_back(static_cast<uint8_t>(value & 0xFF));
		}

		void AppendPngChunk(std::vector<uint8_t>& png, const char type[4], const std::vector<uint8_t>& data)
		{
			PutBE32(png, static_cast<uint32_t>(data.size()));
			const size_t typeStart = png.size();
			for (int i = 0; i < 4; ++i)
				png.push_back(static_cast<uint8_t>(type[i]));
			png.insert(png.end(), data.begin(), data.end());
			PutBE32(png, PngCrc32(png.data() + typeStart, 4 + data.size()));
		}

		bool WritePngRgb(const std::filesystem::path& path, uint32_t width, uint32_t height,
			const uint8_t* rgb, bool bottomUp)
		{
			std::vector<uint8_t> raw;
			raw.reserve((static_cast<size_t>(width) * 3 + 1) * height);
			for (uint32_t y = 0; y < height; ++y)
			{
				const uint32_t sourceRow = bottomUp ? (height - 1 - y) : y;
				const uint8_t* source = rgb + static_cast<size_t>(sourceRow) * width * 3;
				raw.push_back(0);
				raw.insert(raw.end(), source, source + static_cast<size_t>(width) * 3);
			}

			std::vector<uint8_t> zlib;
			zlib.push_back(0x78);
			zlib.push_back(0x01);
			size_t offset = 0;
			while (offset < raw.size())
			{
				const size_t block = std::min<size_t>(65535, raw.size() - offset);
				const bool finalBlock = (offset + block) >= raw.size();
				zlib.push_back(finalBlock ? 1 : 0);
				zlib.push_back(static_cast<uint8_t>(block & 0xFF));
				zlib.push_back(static_cast<uint8_t>((block >> 8) & 0xFF));
				zlib.push_back(static_cast<uint8_t>((~block) & 0xFF));
				zlib.push_back(static_cast<uint8_t>(((~block) >> 8) & 0xFF));
				zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
					raw.begin() + static_cast<std::ptrdiff_t>(offset + block));
				offset += block;
			}
			uint32_t a = 1;
			uint32_t b = 0;
			for (uint8_t byte : raw)
			{
				a = (a + byte) % 65521u;
				b = (b + a) % 65521u;
			}
			PutBE32(zlib, (b << 16) | a);

			std::vector<uint8_t> png = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
			std::vector<uint8_t> ihdr;
			PutBE32(ihdr, width);
			PutBE32(ihdr, height);
			ihdr.push_back(8);
			ihdr.push_back(2);
			ihdr.push_back(0);
			ihdr.push_back(0);
			ihdr.push_back(0);
			AppendPngChunk(png, "IHDR", ihdr);
			AppendPngChunk(png, "IDAT", zlib);
			AppendPngChunk(png, "IEND", {});

			std::error_code ec;
			std::filesystem::create_directories(path.parent_path(), ec);
			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			if (!out)
				return false;
			out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
			return true;
		}

		void WriteRgbImage(const std::filesystem::path& path, uint32_t width, uint32_t height,
			const uint8_t* rgb, bool bottomUp)
		{
			if (path.extension() == ".png")
			{
				if (WritePngRgb(path, width, height, rgb, bottomUp))
					return;
				WLD_CORE_ERROR("[capture] failed to write PNG {0}", path.string());
			}

			std::error_code ec;
			std::filesystem::create_directories(path.parent_path(), ec);
			std::ofstream file(path, std::ios::binary | std::ios::trunc);
			if (!file)
			{
				WLD_CORE_ERROR("[capture] cannot open {0}", path.string());
				return;
			}
			file << "P6\n" << width << " " << height << "\n255\n";
			for (uint32_t y = 0; y < height; ++y)
			{
				const uint32_t sourceRow = bottomUp ? (height - 1 - y) : y;
				file.write(reinterpret_cast<const char*>(rgb + static_cast<size_t>(sourceRow) * width * 3),
					static_cast<std::streamsize>(width) * 3);
			}
		}

		uint32_t CaptureReadbackBytesPerPixel(Rhi::Format format, bool isVulkan)
		{
			using Rhi::Format;
			switch (format)
			{
			case Format::R8_UNORM:
			case Format::R8_SNORM:
			case Format::R8_UINT:
			case Format::R8_SINT:
				return 1;
			case Format::R8G8_UNORM:
			case Format::R8G8_SNORM:
			case Format::R8G8_UINT:
			case Format::R8G8_SINT:
			case Format::R16_UNORM:
			case Format::R16_SNORM:
			case Format::R16_UINT:
			case Format::R16_SINT:
				return 2;
			case Format::R16_SFLOAT:
				return isVulkan ? 2u : 4u;
			case Format::R8G8B8A8_UNORM:
			case Format::B8G8R8A8_UNORM:
			case Format::R8G8B8A8_SRGB:
			case Format::B8G8R8A8_SRGB:
			case Format::R8G8B8A8_SNORM:
			case Format::R8G8B8A8_UINT:
			case Format::R8G8B8A8_SINT:
			case Format::R16G16_UNORM:
			case Format::R16G16_SNORM:
			case Format::R16G16_UINT:
			case Format::R16G16_SINT:
			case Format::R32_UINT:
			case Format::R32_SINT:
			case Format::R32_SFLOAT:
			case Format::R11G11B10_SFLOAT:
				return 4;
			case Format::R16G16_SFLOAT:
				return isVulkan ? 4u : 8u;
			case Format::R10G10B10A2_UNORM:
				return isVulkan ? 4u : 16u;
			case Format::R16G16B16A16_UNORM:
			case Format::R16G16B16A16_SNORM:
			case Format::R16G16B16A16_UINT:
			case Format::R16G16B16A16_SINT:
			case Format::R32G32_UINT:
			case Format::R32G32_SINT:
			case Format::R32G32_SFLOAT:
				return 8;
			case Format::R16G16B16A16_SFLOAT:
				return isVulkan ? 8u : 16u;
			case Format::R32G32B32_SFLOAT:
				return 12;
			case Format::R32G32B32A32_UINT:
			case Format::R32G32B32A32_SINT:
			case Format::R32G32B32A32_SFLOAT:
				return 16;
			default:
				return 0;
			}
		}

		float HalfToFloat(uint16_t bits)
		{
			const uint32_t sign = static_cast<uint32_t>(bits & 0x8000u) << 16;
			const uint32_t exp = (bits >> 10) & 0x1Fu;
			const uint32_t mant = bits & 0x03FFu;
			uint32_t out = 0;
			if (exp == 0)
			{
				if (mant == 0)
				{
					out = sign;
				}
				else
				{
					uint32_t m = mant;
					uint32_t e = 127 - 15 + 1;
					while ((m & 0x0400u) == 0)
					{
						m <<= 1;
						--e;
					}
					m &= 0x03FFu;
					out = sign | (e << 23) | (m << 13);
				}
			}
			else if (exp == 0x1Fu)
			{
				out = sign | 0x7F800000u | (mant << 13);
			}
			else
			{
				out = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
			}
			float result = 0.0f;
			std::memcpy(&result, &out, sizeof(result));
			return result;
		}

		uint8_t FloatToUnorm8(float value)
		{
			if (!std::isfinite(value))
				return (value > 0.0f) ? 255 : 0;
			const float clamped = std::clamp(value, 0.0f, 1.0f);
			return static_cast<uint8_t>(std::round(clamped * 255.0f));
		}

		uint8_t Unorm16ToUnorm8(uint16_t value)
		{
			return static_cast<uint8_t>((static_cast<uint32_t>(value) * 255u + 32767u) / 65535u);
		}

		uint8_t Snorm8ToUnorm8(uint8_t raw)
		{
			int8_t signedVal = 0;
			std::memcpy(&signedVal, &raw, sizeof(signedVal));
			return FloatToUnorm8(static_cast<float>(signedVal) / 127.0f);
		}

		uint8_t Snorm16ToUnorm8(uint16_t raw)
		{
			int16_t signedVal = 0;
			std::memcpy(&signedVal, &raw, sizeof(signedVal));
			return FloatToUnorm8(static_cast<float>(signedVal) / 32767.0f);
		}

		void UnpackCapturedPixel(Rhi::Format format, bool isVulkan, const uint8_t* src,
			uint8_t& outR, uint8_t& outG, uint8_t& outB)
		{
			using Rhi::Format;
			switch (format)
			{
			case Format::R8_UNORM:
			case Format::R8_UINT:
				outR = outG = outB = src[0];
				return;
			case Format::R8_SNORM:
				outR = outG = outB = Snorm8ToUnorm8(src[0]);
				return;
			case Format::R8_SINT:
			{
				int8_t s = 0;
				std::memcpy(&s, src, sizeof(s));
				outR = outG = outB = static_cast<uint8_t>(std::max<int>(0, s));
				return;
			}
			case Format::R8G8_UNORM:
			case Format::R8G8_UINT:
				outR = src[0];
				outG = src[1];
				outB = 0;
				return;
			case Format::R8G8_SNORM:
				outR = Snorm8ToUnorm8(src[0]);
				outG = Snorm8ToUnorm8(src[1]);
				outB = 0;
				return;
			case Format::R8G8_SINT:
			{
				int8_t s[2]{};
				std::memcpy(s, src, sizeof(s));
				outR = static_cast<uint8_t>(std::max<int>(0, s[0]));
				outG = static_cast<uint8_t>(std::max<int>(0, s[1]));
				outB = 0;
				return;
			}
			case Format::R8G8B8A8_UNORM:
			case Format::R8G8B8A8_SRGB:
			case Format::R8G8B8A8_UINT:
			case Format::R32_UINT:
			case Format::R32_SINT:
				outR = src[0];
				outG = src[1];
				outB = src[2];
				return;
			case Format::R8G8B8A8_SNORM:
				outR = Snorm8ToUnorm8(src[0]);
				outG = Snorm8ToUnorm8(src[1]);
				outB = Snorm8ToUnorm8(src[2]);
				return;
			case Format::R8G8B8A8_SINT:
			{
				int8_t s[3]{};
				std::memcpy(s, src, sizeof(s));
				outR = static_cast<uint8_t>(std::max<int>(0, s[0]));
				outG = static_cast<uint8_t>(std::max<int>(0, s[1]));
				outB = static_cast<uint8_t>(std::max<int>(0, s[2]));
				return;
			}
			case Format::B8G8R8A8_UNORM:
			case Format::B8G8R8A8_SRGB:
				outR = src[2];
				outG = src[1];
				outB = src[0];
				return;
			case Format::R16_UNORM:
			{
				uint16_t u = 0;
				std::memcpy(&u, src, sizeof(u));
				outR = outG = outB = Unorm16ToUnorm8(u);
				return;
			}
			case Format::R16_SNORM:
			{
				uint16_t u = 0;
				std::memcpy(&u, src, sizeof(u));
				outR = outG = outB = Snorm16ToUnorm8(u);
				return;
			}
			case Format::R16_UINT:
			{
				uint16_t u = 0;
				std::memcpy(&u, src, sizeof(u));
				outR = outG = outB = static_cast<uint8_t>(std::min<uint32_t>(u, 255u));
				return;
			}
			case Format::R16_SINT:
			{
				int16_t s = 0;
				std::memcpy(&s, src, sizeof(s));
				outR = outG = outB = static_cast<uint8_t>(std::clamp<int>(s, 0, 255));
				return;
			}
			case Format::R16_SFLOAT:
			{
				uint8_t v = 0;
				if (isVulkan)
				{
					uint16_t h = 0;
					std::memcpy(&h, src, sizeof(h));
					v = FloatToUnorm8(HalfToFloat(h));
				}
				else
				{
					float f = 0.0f;
					std::memcpy(&f, src, sizeof(f));
					v = FloatToUnorm8(f);
				}
				outR = outG = outB = v;
				return;
			}
			case Format::R16G16_UNORM:
			{
				uint16_t u[2]{};
				std::memcpy(u, src, sizeof(u));
				outR = Unorm16ToUnorm8(u[0]);
				outG = Unorm16ToUnorm8(u[1]);
				outB = 0;
				return;
			}
			case Format::R16G16_SNORM:
			{
				uint16_t u[2]{};
				std::memcpy(u, src, sizeof(u));
				outR = Snorm16ToUnorm8(u[0]);
				outG = Snorm16ToUnorm8(u[1]);
				outB = 0;
				return;
			}
			case Format::R16G16_UINT:
			{
				uint16_t u[2]{};
				std::memcpy(u, src, sizeof(u));
				outR = static_cast<uint8_t>(std::min<uint32_t>(u[0], 255u));
				outG = static_cast<uint8_t>(std::min<uint32_t>(u[1], 255u));
				outB = 0;
				return;
			}
			case Format::R16G16_SINT:
			{
				int16_t s[2]{};
				std::memcpy(s, src, sizeof(s));
				outR = static_cast<uint8_t>(std::clamp<int>(s[0], 0, 255));
				outG = static_cast<uint8_t>(std::clamp<int>(s[1], 0, 255));
				outB = 0;
				return;
			}
			case Format::R16G16_SFLOAT:
			{
				if (isVulkan)
				{
					uint16_t h[2]{};
					std::memcpy(h, src, sizeof(h));
					outR = FloatToUnorm8(HalfToFloat(h[0]));
					outG = FloatToUnorm8(HalfToFloat(h[1]));
				}
				else
				{
					float f[2]{};
					std::memcpy(f, src, sizeof(f));
					outR = FloatToUnorm8(f[0]);
					outG = FloatToUnorm8(f[1]);
				}
				outB = 0;
				return;
			}
			case Format::R16G16B16A16_UNORM:
			{
				uint16_t u[4]{};
				std::memcpy(u, src, sizeof(u));
				outR = Unorm16ToUnorm8(u[0]);
				outG = Unorm16ToUnorm8(u[1]);
				outB = Unorm16ToUnorm8(u[2]);
				return;
			}
			case Format::R16G16B16A16_SNORM:
			{
				uint16_t u[4]{};
				std::memcpy(u, src, sizeof(u));
				outR = Snorm16ToUnorm8(u[0]);
				outG = Snorm16ToUnorm8(u[1]);
				outB = Snorm16ToUnorm8(u[2]);
				return;
			}
			case Format::R16G16B16A16_UINT:
			{
				uint16_t u[4]{};
				std::memcpy(u, src, sizeof(u));
				outR = static_cast<uint8_t>(std::min<uint32_t>(u[0], 255u));
				outG = static_cast<uint8_t>(std::min<uint32_t>(u[1], 255u));
				outB = static_cast<uint8_t>(std::min<uint32_t>(u[2], 255u));
				return;
			}
			case Format::R16G16B16A16_SINT:
			{
				int16_t s[4]{};
				std::memcpy(s, src, sizeof(s));
				outR = static_cast<uint8_t>(std::clamp<int>(s[0], 0, 255));
				outG = static_cast<uint8_t>(std::clamp<int>(s[1], 0, 255));
				outB = static_cast<uint8_t>(std::clamp<int>(s[2], 0, 255));
				return;
			}
			case Format::R16G16B16A16_SFLOAT:
			{
				if (isVulkan)
				{
					uint16_t h[4]{};
					std::memcpy(h, src, sizeof(h));
					outR = FloatToUnorm8(HalfToFloat(h[0]));
					outG = FloatToUnorm8(HalfToFloat(h[1]));
					outB = FloatToUnorm8(HalfToFloat(h[2]));
				}
				else
				{
					float f[4]{};
					std::memcpy(f, src, sizeof(f));
					outR = FloatToUnorm8(f[0]);
					outG = FloatToUnorm8(f[1]);
					outB = FloatToUnorm8(f[2]);
				}
				return;
			}
			case Format::R32_SFLOAT:
			{
				float f = 0.0f;
				std::memcpy(&f, src, sizeof(f));
				const uint8_t v = FloatToUnorm8(f);
				outR = outG = outB = v;
				return;
			}
			case Format::R32G32_SFLOAT:
			{
				float f[2]{};
				std::memcpy(f, src, sizeof(f));
				outR = FloatToUnorm8(f[0]);
				outG = FloatToUnorm8(f[1]);
				outB = 0;
				return;
			}
			case Format::R32G32_UINT:
			{
				uint32_t u[2]{};
				std::memcpy(u, src, sizeof(u));
				outR = static_cast<uint8_t>(std::min<uint32_t>(u[0], 255u));
				outG = static_cast<uint8_t>(std::min<uint32_t>(u[1], 255u));
				outB = 0;
				return;
			}
			case Format::R32G32_SINT:
			{
				int32_t s[2]{};
				std::memcpy(s, src, sizeof(s));
				outR = static_cast<uint8_t>(std::clamp<int32_t>(s[0], 0, 255));
				outG = static_cast<uint8_t>(std::clamp<int32_t>(s[1], 0, 255));
				outB = 0;
				return;
			}
			case Format::R32G32B32_SFLOAT:
			{
				float f[3]{};
				std::memcpy(f, src, sizeof(f));
				outR = FloatToUnorm8(f[0]);
				outG = FloatToUnorm8(f[1]);
				outB = FloatToUnorm8(f[2]);
				return;
			}
			case Format::R32G32B32A32_SFLOAT:
			{
				float f[4]{};
				std::memcpy(f, src, sizeof(f));
				outR = FloatToUnorm8(f[0]);
				outG = FloatToUnorm8(f[1]);
				outB = FloatToUnorm8(f[2]);
				return;
			}
			case Format::R32G32B32A32_UINT:
			{
				uint32_t u[4]{};
				std::memcpy(u, src, sizeof(u));
				outR = static_cast<uint8_t>(std::min<uint32_t>(u[0], 255u));
				outG = static_cast<uint8_t>(std::min<uint32_t>(u[1], 255u));
				outB = static_cast<uint8_t>(std::min<uint32_t>(u[2], 255u));
				return;
			}
			case Format::R32G32B32A32_SINT:
			{
				int32_t s[4]{};
				std::memcpy(s, src, sizeof(s));
				outR = static_cast<uint8_t>(std::clamp<int32_t>(s[0], 0, 255));
				outG = static_cast<uint8_t>(std::clamp<int32_t>(s[1], 0, 255));
				outB = static_cast<uint8_t>(std::clamp<int32_t>(s[2], 0, 255));
				return;
			}
			case Format::R11G11B10_SFLOAT:
			{
				uint32_t packed = 0;
				std::memcpy(&packed, src, sizeof(packed));
				const uint16_t rHalf = static_cast<uint16_t>((packed & 0x7FFu) << 4);
				const uint16_t gHalf = static_cast<uint16_t>(((packed >> 11) & 0x7FFu) << 4);
				const uint16_t bHalf = static_cast<uint16_t>(((packed >> 22) & 0x3FFu) << 5);
				outR = FloatToUnorm8(HalfToFloat(rHalf));
				outG = FloatToUnorm8(HalfToFloat(gHalf));
				outB = FloatToUnorm8(HalfToFloat(bHalf));
				return;
			}
			case Format::R10G10B10A2_UNORM:
			{
				if (isVulkan)
				{
					uint32_t packed = 0;
					std::memcpy(&packed, src, sizeof(packed));
					outR = FloatToUnorm8(static_cast<float>(packed & 0x3FFu) / 1023.0f);
					outG = FloatToUnorm8(static_cast<float>((packed >> 10) & 0x3FFu) / 1023.0f);
					outB = FloatToUnorm8(static_cast<float>((packed >> 20) & 0x3FFu) / 1023.0f);
				}
				else
				{
					uint32_t u[4]{};
					std::memcpy(u, src, sizeof(u));
					outR = static_cast<uint8_t>(u[0] >> 24);
					outG = static_cast<uint8_t>(u[1] >> 24);
					outB = static_cast<uint8_t>(u[2] >> 24);
				}
				return;
			}
			default:
				outR = 0;
				outG = 0;
				outB = 0;
				return;
			}
		}
	}

	bool Renderer::CaptureTexture(const std::filesystem::path& path,
		const Rhi::Handle<Rhi::Texture>& texture, uint32_t width, uint32_t height)
	{
		if (!m_Device || !texture || width == 0 || height == 0)
			return false;

		const Rhi::TextureDesc& texDesc = texture->GetDesc();
		const bool isVulkan = (s_BackendName == "vulkan");
		const uint32_t bytesPerPixel = CaptureReadbackBytesPerPixel(texDesc.Format, isVulkan);
		if (bytesPerPixel == 0)
		{
			WLD_CORE_WARN("[capture] unsupported texture format {0} for capture",
				static_cast<int>(texDesc.Format));
			return false;
		}

		const uint32_t copyWidth = texDesc.Extent.Width > 0 ? texDesc.Extent.Width : width;
		const uint32_t copyHeight = texDesc.Extent.Height > 0 ? texDesc.Extent.Height : height;
		if (copyWidth == 0 || copyHeight == 0)
			return false;

		Rhi::BufferDesc readbackDesc;
		readbackDesc.Size = static_cast<uint64_t>(copyWidth) * copyHeight * bytesPerPixel;
		readbackDesc.Usage = Rhi::BufferUsageTransferDst;
		readbackDesc.Memory = Rhi::MemoryHint::HostVisible;
		readbackDesc.DebugName = "CaptureReadback";
		Rhi::Handle<Rhi::Buffer> readback = m_Device->CreateBuffer(readbackDesc);
		if (!readback)
		{
			WLD_CORE_ERROR("[capture] failed to create readback buffer");
			return false;
		}
		static Rhi::Handle<Rhi::CommandQueue> s_CaptureQueue;
		if (!s_CaptureQueue)
			s_CaptureQueue = m_Device->CreateQueue("Capture");
		if (!s_CaptureQueue)
			return false;
		m_Device->WaitIdle();

		s_CaptureQueue->ExecuteImmediate([&](Rhi::CommandBuffer& cmd)
		{
			Rhi::ResourceBarrier toCopy;
			toCopy.Texture = texture;
			toCopy.Before = Rhi::ResourceState::ShaderReadOnly;
			toCopy.After = Rhi::ResourceState::CopySrc;
			cmd.PipelineBarrier({ toCopy });
			cmd.CopyTextureToBuffer(texture, readback, 0);
			Rhi::ResourceBarrier back;
			back.Texture = texture;
			back.Before = Rhi::ResourceState::CopySrc;
			back.After = Rhi::ResourceState::ShaderReadOnly;
			cmd.PipelineBarrier({ back });
		});

		const uint8_t* pixels = static_cast<const uint8_t*>(readback->Map());
		if (!pixels)
		{
			WLD_CORE_ERROR("[capture] readback buffer is not mappable on this backend");
			return false;
		}
		std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3, 0);
		const uint32_t outRows = std::min(height, copyHeight);
		const uint32_t outCols = std::min(width, copyWidth);
		for (uint32_t y = 0; y < outRows; ++y)
		{
			const uint8_t* sourceRow = pixels
				+ static_cast<size_t>(copyHeight - 1 - y) * copyWidth * bytesPerPixel;
			uint8_t* dest = rgb.data() + static_cast<size_t>(y) * width * 3;
			for (uint32_t x = 0; x < outCols; ++x)
			{
				const uint8_t* srcPixel = sourceRow + static_cast<size_t>(x) * bytesPerPixel;
				UnpackCapturedPixel(texDesc.Format, isVulkan, srcPixel,
					dest[x * 3 + 0], dest[x * 3 + 1], dest[x * 3 + 2]);
			}
		}
		WriteRgbImage(path, width, height, rgb.data(), false);
		readback->Unmap();
		WLD_CORE_INFO("[capture] wrote texture {0} ({1}x{2})", path.string(), width, height);
		return true;
	}

	int Renderer::DrainGLErrors(const char* tag)
	{
		if (s_BackendName == "vulkan")
			return 0;
		int count = 0;
		for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
		{
			++count;
			if (count <= 8)
				WLD_CORE_WARN("[gl-error] tag={0} code=0x{1}", tag ? tag : "?", error);
		}
		if (count > 8)
			WLD_CORE_WARN("[gl-error] tag={0}: {1} errors occurred (listing first 8)", tag ? tag : "?", count);
		return count;
	}
}


