#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace World::Gameplay
{
	enum class FlowState : uint8_t
	{
		Boot = 0,
		MainMenu,
		LevelLoading,
		Playing,
		Paused,
		LevelComplete,
		Shutdown,
	};

	const char* FlowStateName(FlowState state);

	struct FlowTransition
	{
		FlowState From = FlowState::Boot;
		FlowState To = FlowState::Boot;
		uint64_t Frame = 0;
	};

	class WLD_API GameFlow
	{
	public:
		using StateHandler = std::function<void(FlowState previous)>;

		void RegisterState(FlowState state, StateHandler onEnter, StateHandler onExit = {});
		void Start(FlowState initial, uint64_t frame = 0);
		void Request(FlowState next);
		bool ApplyPending(uint64_t frame);

		FlowState Current() const { return m_Current; }
		FlowState Pending() const { return m_Pending; }
		bool HasPending() const { return m_HasPending; }
		const std::vector<FlowTransition>& History() const { return m_History; }

	private:
		struct StateEntry
		{
			StateHandler OnEnter;
			StateHandler OnExit;
		};

		void Enter(FlowState next, uint64_t frame);

		StateEntry m_States[7];
		FlowState m_Current = FlowState::Boot;
		FlowState m_Pending = FlowState::Boot;
		bool m_HasPending = false;
		bool m_Started = false;
		std::vector<FlowTransition> m_History;
	};
}
