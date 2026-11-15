#include "GameLayer.h"
#include "World/Core/Application.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Renderer/Legacy/Gfx/RenderCommand.h"

namespace World
{
	GameLayer::GameLayer(WorldContext& context)
		: Layer("GameLayer"), m_Context(&context)
	{

	}
	void GameLayer::OnAttach()
	{
		WLD_TRACE_FUNCTION();
		m_SceneRenderer = CreateRef<SceneRenderer>();

		m_SceneRenderer->Init();

		// Game.dll host layer and session: shares the same GameApp/GameHost path as RuntimeLayer.
		// The start level comes only from the project manifest's start_scene (the entry file of a Level 2.0 level, e.g.
		// scenes/3DTest.wlevel); this is **no longer** hard-coded: the previous hard-coded
		// scenes/PhysicalTest.wd did not exist in any template, so every host launch silently failed to load.
		Gameplay::GameAppDesc desc;
		desc.ProjectId = "worldengine-game";
		desc.FixedStepHz = 60;
		desc.ContentRoot = std::filesystem::current_path();
		std::filesystem::path manifestPath;
		if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			Asset::ProjectManifest manifest;
			std::string manifestError;
			if (Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError))
			{
				if (!manifest.Id.empty())
					desc.ProjectId = manifest.Id;
				desc.ContentRoot = manifest.ResolveContentRoot(manifestPath);
				desc.StartLevel = manifest.StartScene;
			}
			else
			{
				WLD_CORE_ERROR("GameLayer: project manifest '{0}' rejected: {1}",
					manifestPath.string(), manifestError);
			}
		}
		m_Host.Init(desc);
		m_Host.SetRenderer(m_SceneRenderer);

		LoadLevel();

		if (Application::HasInstance())
		{
			auto& window = Application::Get().GetWindow();
			window.Focus();
			window.SetCursorVisible(false);
			window.SetCursorLocked(true);
		}
	}
	void GameLayer::OnDetach()
	{
		WLD_TRACE_FUNCTION();
		if (Application::HasInstance())
		{
			auto& window = Application::Get().GetWindow();
			window.SetCursorLocked(false);
			window.SetCursorVisible(true);
		}
		m_Host.StopRuntime();
		m_Host.Shutdown();
		m_SceneRenderer->Shutdown();
	}
	void GameLayer::OnUpdate(Timestep ts)
	{
		WLD_TRACE_FUNCTION();
		Renderer2D::ResetStats();
		// Exactly the same path as RuntimeLayer: scene OnUpdateRuntime -> main camera submits rendering.
		m_Host.Tick(ts, true);
	}
	void GameLayer::OnUiFrame()
	{

	}
	void GameLayer::OnEvent(Event& event)
	{
		EventDispatcher dispatcher(event);
		// Intercept window resize events to update the camera projection matrix dynamically.
		dispatcher.Dispatch<WindowResizeEvent>(WLD_BIND_EVENT_FN(GameLayer::OnWindowResize));
	}
	bool GameLayer::OnWindowResize(WindowResizeEvent& e)
	{
		// When a standalone game window is resized, the scene camera aspect ratio must be updated in sync.
		if (e.GetWidth() == 0 || e.GetHeight() == 0)
			return false; // Skip while minimized.

		if (const Ref<Scene> scene = m_Host.GetScene())
			scene->OnViewportResize(e.GetWidth(), e.GetHeight());
		return false;
	}

	void GameLayer::LoadLevel()
	{
		// Level source = StartLevel from the session descriptor (the manifest's start_scene, parsed in OnAttach).
		// A missing manifest or missing start_scene yields an empty path; GameHost::LoadLevel reports a readable error instead of
		// silently loading a hard-coded path that does not exist.
		const std::string scenePath = Gameplay::GameApp::Get().Desc().StartLevel;
		if (scenePath.empty())
		{
			WLD_CORE_ERROR("GameLayer: no start level — project.we.yaml is missing or has no start_scene; "
				"not loading any level");
			return;
		}
		// Keep the current scene unchanged when loading fails; missing-camera warnings/viewport sync/runtime start are handled by GameHost.
		m_Host.LoadLevel(scenePath, true);
	}
}
