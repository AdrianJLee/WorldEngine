#pragma once

#include "World/WUI/WuiTree.h"

namespace World::Wui
{
	class WuiEventRouter
	{
	public:
		void Dispatch(WuiContext& ctx, const WuiTree& tree);
		WuiInputState PanelInput(const WuiContext& ctx, const WuiInputState& source, uint64_t scope) const;
		WuiTargetInput Gesture(const WuiTreeNode& node, int button);
		glm::vec2 EdgePosition(uint64_t generation, int button, glm::vec2 fallback) const;
		void Retire(uint64_t scope);
		void CopyPointerEvents(uint64_t generation, uint64_t owner, WuiInputState& out) const;
		bool Take(const WuiTreeNode& node, int button);
		void CaptureInitial(const WuiTreeNode& node, int button);
		void Cancel();
		void CancelPointer(int button);
		void Commit(WuiContext& ctx);
		void Enqueue(std::function<void()> command);

		bool Owns(int button) const { return button >= 0 && button < 3 && m_Owned[button]; }

	private:
		struct Activation
		{
			uint64_t Generation;
			WuiId Id;
			int Button;
			uint64_t Scope, Owner;
			bool Taken = false;
		};
		struct Command
		{
			size_t Order;
			std::function<void()> Run;
		};

		std::array<uint64_t, 3> m_Captured {};
		std::array<bool, 3> m_Double {};
		struct Edge
		{
			uint64_t Generation;
			int Button;
			WuiEventKind Kind;
			glm::vec2 Position;
			bool DoubleClicked = false;
		};
		std::vector<Edge> m_Edges;
		struct TimedEvent
		{
			WuiInputEvent Input;
			std::array<uint64_t, 3> Targets {};
			uint64_t Panel = 0;
			bool Double = false;
		};
		std::vector<TimedEvent> m_Timeline;
		std::array<uint64_t, 3> m_CapturePanel {}, m_RawCapture {}, m_HeldPanel {};
		std::unordered_map<uint64_t, WuiInputState> m_PanelInput;
		uint64_t m_HoverPanel = 0;
		std::array<bool, 3> m_Owned {};
		std::vector<Activation> m_Activations;
		std::vector<Command> m_Commands;
		size_t m_Order = 0;
	};
}
