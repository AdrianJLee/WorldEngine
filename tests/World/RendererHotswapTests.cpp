#include "World/Core/Core.h"
#include "World/Core/Log.h"
#include "World/Core/Window.h"
#include "World/Core/WorldContext.h"
#include "World/Events/KeyEvent.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer2D.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/RHI/RhiDevice.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/WUI/WuiRhiBackend.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

#ifdef WLD_PLATFORM_WINDOWS
#include <Windows.h>
#endif

namespace
{
	using World::Renderer;
	using World::SceneRenderer;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void SwitchBackend(const char* name)
	{
		WLD_CORE_INFO("[hotswap] shutdown before switch to {0}", name);
		Renderer::Shutdown();
		WLD_CORE_INFO("[hotswap] init {0}", name);
		Renderer::Init(name);
		WLD_CORE_INFO("[hotswap] ready {0}", Renderer::GetBackendName());
	}

	void CheckTimestampReadback()
	{
		using namespace World::Rhi;
		auto device = Renderer::GetDevice();
		auto queue = device->CreateQueue("Timestamp readback");
		auto pool = device->CreateQueryPool(QueryType::Timestamp, 2);
		const uint64_t initial[] = { 0, 0, 0x1122334455667788ull };
		BufferDesc desc;
		desc.Usage = BufferUsageTransferDst;
		desc.Memory = MemoryHint::HostVisible;
		desc.Size = sizeof(initial);
		desc.InitialData = initial;
		auto dst = device->CreateBuffer(desc);
		CHECK(queue && pool && dst);
		queue->ExecuteImmediate([&](CommandBuffer& cmd) {
			cmd.WriteTimestamp(pool, 0);
			cmd.WriteTimestamp(pool, 1);
		});
		// Only the test forces completion, before exercising non-blocking copies.
		queue->WaitIdle();
		const auto copy = [&] {
			queue->ExecuteImmediate([&](CommandBuffer& cmd) { cmd.CopyQueryResults(pool, dst, 0, 2); });
		};
		const auto read = [&](uint64_t offset) {
			uint64_t value = 0;
			const auto* data = dst->Map(offset, sizeof(value));
			CHECK(data && !dst->Map());
			std::memcpy(&value, data, sizeof(value));
			dst->Unmap();
			return value;
		};
		copy();
		const auto first = read(0);
		const auto second = read(8);
		CHECK(first != 0 && second >= first);
		CHECK(!dst->Map(24) && !dst->Map(22, 4));
		// A wider read must retain the unmodified tail and use the GL storage.
		uint64_t combined[3] {};
		const auto* all = dst->Map();
		CHECK(all);
		std::memcpy(combined, all, sizeof(combined));
		dst->Unmap();
		CHECK(combined[0] == first && combined[1] == second && combined[2] == initial[2]);
		dst->SetData(&initial[2], 8, 8);
		CHECK(read(8) == initial[2]);
		copy();
		CHECK(read(8) == second);
		queue->ExecuteImmediate([&](CommandBuffer& cmd) { cmd.UpdateBuffer(dst, initial, 8); });
		CHECK(read(0) == 0 && read(8) == second);
		copy();
		desc.Usage = BufferUsageTransferSrc;
		auto src = device->CreateBuffer(desc);
		queue->ExecuteImmediate([&](CommandBuffer& cmd) { cmd.CopyBuffer(src, dst, 16, 0, 8); });
		CHECK(read(0) == initial[2] && read(8) == second);
		copy();
		// A second GPU copy may arrive while the consumer still reads the
		// previous timestamp pair. Only the next Map may see the newer pair.
		const void* snapshot = dst->Map(0, 16);
		CHECK(snapshot);
		queue->ExecuteImmediate([&](CommandBuffer& cmd) {
			cmd.WriteTimestamp(pool, 0);
			cmd.WriteTimestamp(pool, 1);
		});
		queue->WaitIdle();
		copy();
		std::memcpy(combined, snapshot, 16);
		CHECK(combined[0] == first && combined[1] == second);
		dst->Unmap();
		const auto newer = read(0);
		const auto newerSecond = read(8);
		CHECK(newer > second && newerSecond >= newer);
		copy();
		TextureDesc texDesc;
		texDesc.Extent = { 2, 1, 1 };
		texDesc.Usage = TextureUsageTransferSrc | TextureUsageTransferDst;
		auto tex = device->CreateTexture(texDesc);
		tex->SetData(&initial[2], 8);
		queue->ExecuteImmediate([&](CommandBuffer& cmd) { cmd.CopyTextureToBuffer(tex, dst, 0); });
		CHECK(read(0) == initial[2] && read(8) == newerSecond);
	}
}

int main()
{
	World::Log::Init();
	try
	{
#ifdef WLD_PLATFORM_WINDOWS
		unsigned mouseMoves = 0;
		std::string typed;
#endif
		World::WindowProps props("RendererHotswapTest", 640, 360);
		std::unique_ptr<World::Window> window(World::Window::Create(props));
		window->SetVisible(false);

		std::unique_ptr<World::Window> auxWindow(World::Window::CreateAuxiliary(
			World::WindowProps("RendererHotswapAux", 320, 200), window.get()));
		auxWindow->SetVisible(false);
		World::PresentTargetDesc auxDesc;
		auxDesc.NativeWindow = auxWindow->GetNativeWindow();
		auxDesc.Width = 320;
		auxDesc.Height = 200;
		auxDesc.DebugName = "HotswapAux";
		World::PresentTarget* auxTarget = Renderer::CreatePresentTarget(auxDesc);
		CHECK(auxTarget != nullptr);

		CHECK(window->GetNativeWindow() != nullptr);
		CHECK(Renderer::GetDevice() == nullptr);

		SceneRenderer sceneRenderer;
		World::Wui::WuiRhiBackend wuiBackend;
		World::Wui::WuiInputState wuiInput;

		for (int iteration = 0; iteration < 3; ++iteration)
		{
			SwitchBackend("opengl");
			CHECK(Renderer::GetBackendName() == "opengl");
			CheckTimestampReadback();
			WLD_CORE_INFO("[hotswap] it{0}: sceneRenderer.Init (opengl)", iteration + 1);
			sceneRenderer.Init();
			sceneRenderer.OnResize(320, 180);
			WLD_CORE_INFO("[hotswap] it{0}: window update (opengl)", iteration + 1);
			Renderer::BeginFramePresent(Renderer::MainPresentTarget());
			if (iteration == 0)
			{
				std::string reloadErr;
				CHECK(World::Renderer2D::ReloadShaders(&reloadErr) == 4u);
				World::WorldContext ctx;
				auto scene = World::CreateRef<World::Scene>(ctx);
				World::Entity cube = World::Entity::CreateEntity(scene.get(), "Box");
				cube.AddComponent<World::TransformComponent>().Location = { 0.0f, 0.5f, 0.0f };
				cube.AddComponent<World::MeshRendererComponent>().Primitive = World::MeshRendererComponent::PrimitiveShape::Cube;
				cube.AddComponent<World::BoxCollider3DComponent>();
				cube.AddComponent<World::NavMeshObstacleComponent>();
				cube.AddComponent<World::GIProbeVolumeComponent>();
				cube.AddComponent<World::DecalComponent>();
				cube.AddComponent<World::PartitionVolumeComponent>();
				World::SceneRendererOptions opts;
				opts.ShowSelectionOutline = true;
				opts.ShowEditorWireframes = true;
				opts.ShowNavMesh = true;
				opts.ShowNavObstacles = true;
				opts.ShowWorldPartition = true;
				World::Camera cam(glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f));
				glm::mat4 camXf = glm::inverse(glm::lookAt(glm::vec3(0.0f, 1.5f, 4.0f), glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
				World::Renderer2D::ResetStats();
				sceneRenderer.BeginScene(scene.get(), opts);
				sceneRenderer.SubmitScene(cam, camXf, cube);
				sceneRenderer.EndScene();
				CHECK(World::Renderer2D::GetStats().ThickLineCount > 0u);
			}
			Renderer::EndFramePresent(Renderer::MainPresentTarget());
			WLD_CORE_INFO("[hotswap] it{0}: aux present (opengl)", iteration + 1);
			Renderer::BeginFramePresent(auxTarget);
			Renderer::EndFramePresent(auxTarget);
			wuiBackend.SetViewportSize({ 640.0f, 360.0f });
			if (wuiBackend.BeginFrame(wuiInput))
			{
				wuiBackend.Render({}, {});
			}
			wuiBackend.EndFrame();
			window->OnUpdate();
			auxWindow->OnUpdate();
			WLD_CORE_INFO("[hotswap] it{0}: sceneRenderer.Shutdown (opengl)", iteration + 1);
			sceneRenderer.Shutdown();

			SwitchBackend("vulkan");
			CHECK(Renderer::GetBackendName() == "vulkan");
			WLD_CORE_INFO("[hotswap] it{0}: sceneRenderer.Init (vulkan)", iteration + 1);
			sceneRenderer.Init();
			sceneRenderer.OnResize(320, 180);
			WLD_CORE_INFO("[hotswap] it{0}: window update (vulkan)", iteration + 1);
			Renderer::BeginFramePresent(Renderer::MainPresentTarget());
			if (iteration == 0)
			{
				std::string reloadErr;
				CHECK(World::Renderer2D::ReloadShaders(&reloadErr) == 4u);
				World::WorldContext ctx;
				auto scene = World::CreateRef<World::Scene>(ctx);
				World::Entity cube = World::Entity::CreateEntity(scene.get(), "Box");
				cube.AddComponent<World::TransformComponent>().Location = { 0.0f, 0.5f, 0.0f };
				cube.AddComponent<World::MeshRendererComponent>().Primitive = World::MeshRendererComponent::PrimitiveShape::Cube;
				cube.AddComponent<World::BoxCollider3DComponent>();
				cube.AddComponent<World::NavMeshObstacleComponent>();
				cube.AddComponent<World::GIProbeVolumeComponent>();
				cube.AddComponent<World::DecalComponent>();
				cube.AddComponent<World::PartitionVolumeComponent>();
				World::SceneRendererOptions opts;
				opts.ShowSelectionOutline = true;
				opts.ShowEditorWireframes = true;
				opts.ShowNavMesh = true;
				opts.ShowNavObstacles = true;
				opts.ShowWorldPartition = true;
				World::Camera cam(glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f));
				glm::mat4 camXf = glm::inverse(glm::lookAt(glm::vec3(0.0f, 1.5f, 4.0f), glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
				World::Renderer2D::ResetStats();
				sceneRenderer.BeginScene(scene.get(), opts);
				sceneRenderer.SubmitScene(cam, camXf, cube);
				sceneRenderer.EndScene();
				CHECK(World::Renderer2D::GetStats().ThickLineCount > 0u);
			}
			Renderer::EndFramePresent(Renderer::MainPresentTarget());
			WLD_CORE_INFO("[hotswap] it{0}: aux present (vulkan)", iteration + 1);
			Renderer::BeginFramePresent(auxTarget);
			Renderer::EndFramePresent(auxTarget);
			window->OnUpdate();
			auxWindow->OnUpdate();
			WLD_CORE_INFO("[hotswap] it{0}: sceneRenderer.Shutdown (vulkan)", iteration + 1);
			sceneRenderer.Shutdown();

			std::printf("World.RendererHotswap: iteration %d ok (gl<->vk)\n", iteration + 1);
		}

#ifdef WLD_PLATFORM_WINDOWS
		// Poll through an idle interval, then deliver queued text to both
		// private windows in thread order. Neither window needs OS focus.
		window->SetEventCallback([&typed](World::Event& event) {
			if (event.GetEventType() == World::EventType::KeyTyped)
				typed += static_cast<World::KeyTypedEvent&>(event).GetKeyCode() == 'a' ? 'a' : '?';
		});
		auxWindow->SetEventCallback([&typed](World::Event& event) {
			if (event.GetEventType() == World::EventType::KeyTyped)
				typed += static_cast<World::KeyTypedEvent&>(event).GetKeyCode() == 'b' ? 'b' : '?';
		});
		window->OnUpdate();
		window->OnUpdate();
		CHECK(PostMessageW(static_cast<HWND>(window->GetPlatformWindowHandle()), WM_CHAR, 'a', 1));
		CHECK(PostMessageW(static_cast<HWND>(auxWindow->GetPlatformWindowHandle()), WM_CHAR, 'b', 1));
		window->OnUpdate();
		auxWindow->OnUpdate();
		CHECK(typed == "ab");
		window->SetEventCallback({});
		auxWindow->SetEventCallback({});
#endif
		Renderer::Shutdown();
#ifdef WLD_PLATFORM_WINDOWS
		// WM_MOUSEMOVE can still be queued when the user closes the main
		// window. Its destructor drains Win32 messages after the owner resets
		// the unique_ptr. The old callback must never reach a detached layer.
		auxWindow.reset();
		const auto hwnd = static_cast<HWND>(window->GetPlatformWindowHandle());
		CHECK(hwnd && IsWindow(hwnd));
		window->SetEventCallback([&mouseMoves](World::Event& event) {
			if (event.GetEventType() == World::EventType::MouseMoved) ++mouseMoves;
		});
		SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(31, 21));
		SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(37, 26));
		CHECK(mouseMoves > 0);
		const unsigned delivered = mouseMoves;
		CHECK(PostMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(42, 34)));
		window.reset();
		CHECK(!IsWindow(hwnd));
		CHECK(mouseMoves == delivered);
#endif
		std::printf("World.RendererHotswap: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.RendererHotswap: FAILED: %s\n", error.what());
		return 1;
	}
}
