#pragma once
#include "GameAPI.h"
#include "World.h"
#include "World/Gameplay/Runtime/GameHost.h"

namespace World
{
	class GameLayer : public Layer
	{
	public:
		explicit GameLayer(WorldContext& context);
		virtual ~GameLayer() = default;
		virtual void OnAttach() override;
		virtual void OnDetach() override;
		virtual void OnUpdate(Timestep ts) override;
		virtual void OnUiFrame() override;
		virtual void OnEvent(Event& event) override;
	private:
		bool OnWindowResize(WindowResizeEvent& e);
		void LoadLevel();
	private:
		WorldContext* m_Context = nullptr;
		// W1: host consolidation - scene load/update/render all go through Gameplay::GameHost.
		Gameplay::GameHost m_Host;
		Ref<SceneRenderer> m_SceneRenderer;
	};
}
