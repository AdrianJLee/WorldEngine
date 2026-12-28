#pragma once
#include "World.h"
#include "World/Events/KeyEvent.h"
#include "World/Gameplay/Runtime/GameHost.h"
// GameUI(M7b): UiHost has moved into the engine (Editor and Runtime share one implementation).
#include "World/UI/UiHost.h"

#include <map>
#include <memory>
#include <optional>
#include <string>

namespace World
{
	namespace Plugins
	{
		class PluginManager;
	}

	void SetRuntimeAiControlPort(int port);
	int GetRuntimeAiControlPort();

	// W1: host consolidation — scene loading/update/rendering all go through Gameplay::GameHost (see World/Gameplay/Runtime/GameHost.h).
	class RuntimeLayer : public Layer
	{
	public:
		RuntimeLayer();
		// PLUG-T5: destructor is defined in .cpp (the unique_ptr<Plugins::PluginManager> deleter needs a complete type).
		virtual ~RuntimeLayer();
		virtual void OnAttach() override;
		virtual void OnDetach() override;
		virtual void OnUpdate(Timestep ts) override;
		virtual void OnUiFrame() override;
		virtual void OnEvent(Event& event) override;
	private:
		bool OnWindowResize(WindowResizeEvent& e);
		bool OnKeyPressed(KeyPressedEvent& e);
		void CaptureFrameIfRequested();
		void ApplyDevKeyScript();
		// W3c: UI-phase development hooks (script click injection / present capture); see RuntimeLayer.cpp.
		void ApplyDevUiActions();
		// W3c: UI end-of-frame hooks (confirm capture written + auto-quit); must run after FlushPresentCaptures.
		void FinishDevUiFrame();
		void SettleUiPresentation();

		// Runtime AI control channel (--ai-control=<port>)
		void StartAiControlServer();
		void StopAiControlServer();
		void PumpAiControlRequests();
		bool ExecuteRuntimeAiCommand(const std::string& cmd,
			const std::map<std::string, std::string>& args,
			std::string& result,
			std::string& error);
	private:
		Gameplay::GameHost m_Host;
		Ref<SceneRenderer> m_SceneRenderer;
		UiHost m_UiHost;
		Wui::WuiContext m_WuiContext;
		std::optional<uint64_t> m_UiSubmission;
		UiPlatformInputSampler m_UiInputSampler;
		Wui::WuiInputState m_GameUiInput;
		Wui::WuiInputState m_UnclaimedUiInput;
		bool m_GameUiRouted = false;
		uint64_t m_SceneTextureId = 0;
		std::unique_ptr<Plugins::PluginManager> m_PluginManager;
		struct RuntimeAiServerState;
		std::unique_ptr<RuntimeAiServerState> m_AiServer;
		std::string m_AiUiText = "[]";
		glm::vec2 m_AiUiSize { 0.0f, 0.0f };
		float m_LastFrameDeltaSeconds = 1.0f / 60.0f;
		uint32_t m_UpdateFrame = 0;
		uint32_t m_UiFrame = 0;
		bool m_ScriptUiDrawn = false;
		bool m_DevUiCapturePending = false;
		uint32_t m_DevUiArmedFrame = 0;
		uint32_t m_PendingWidth = 0;
		uint32_t m_PendingHeight = 0;
		float m_ResizeDelay = 0.0f;
		bool m_ShowGameHud = false;
	};
}
