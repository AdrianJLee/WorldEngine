#pragma once

//
//
//

#include "World/Core/Export.h"
#include "World/UI/UiNavigator.h"
#include "World/UI/UiScreen.h"
#include "World/WUI/WuiContext.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace World { class UiHost; }

namespace World::UI
{
	struct UiInputCommand
	{
		std::string NodeId;
		std::string Event;    // "Click" / ...
		std::string Command;
		std::string Value;
		std::string DocumentKey;
		std::string NodeKey;
		uint64_t PageInstance = 0;
		std::string BehaviorPath;
		std::string BehaviorFunction;
	};

	class UiCommandQueue
	{
	public:
		void Clear() { m_Commands.clear(); }
		void Push(UiInputCommand command) { m_Commands.push_back(std::move(command)); }
		const std::vector<UiInputCommand>& Commands() const { return m_Commands; }
		std::size_t Size() const { return m_Commands.size(); }
		bool Empty() const { return m_Commands.empty(); }
		bool IsSimulation() const { return m_Simulation; }

	private:
		friend class World::UiHost;
		std::vector<UiInputCommand> m_Commands;
		bool m_Simulation = false;
	};

	enum class UiFocusDomain : uint8_t
	{
		Navigation = 0,
		Text = 1,
	};

	struct UiFocusChange
	{
		bool Changed = false;
		std::string From;
		std::string To;
	};

	struct UiInputFrame
	{
		bool PointerConsumed = false;
		bool WheelConsumed = false;
		bool KeyboardConsumed = false;
		bool TextConsumed = false; // Includes editing entered and committed in one sample.
		bool ModalBarrier = false;
		std::string HitId;
		std::string WheelTargetId;
		UiFocusChange Focus;
		std::size_t CommandsEmitted = 0;
	};

	class WLD_API UiInputRouter
	{
	public:
		void SetCommandQueue(UiCommandQueue* queue) { m_Queue = queue; }
		UiCommandQueue* CommandQueue() const { return m_Queue; }

		void SetModalBarrierEnabled(bool enabled) { m_ModalBarrier = enabled; }
		bool ModalBarrierEnabled() const { return m_ModalBarrier; }

		bool Update(const UiScreen& screen, const Wui::WuiInputState& input);
		bool Update(UiScreen& screen, const Wui::WuiInputState& input);
		bool Update(const UiScreen& screen, const Wui::WuiInputState& input, UiCommandQueue& queue);
		bool Update(UiScreen& screen, const Wui::WuiInputState& input, UiCommandQueue& queue);
		bool Update(const UiNavigator& navigator, const Wui::WuiInputState& input);
		bool UpdatePage(const UiScreen& screen, const Wui::WuiInputState& input, uint64_t instance,
			bool modal, UiScreen* scrollTarget = nullptr);
		void Reset();
		void CancelCapture();
		void Refresh(const UiScreen& screen, glm::vec2 pointer);
		uint64_t PageInstance() const { return m_PageInstance; }
		bool HasCapture() const { return m_Dragging || !m_PressedNodeId.empty(); }
		const std::string& PressedId() const { return m_PressedNodeId; }
		bool PressCancelled() const { return m_PressCancelled; }
		static bool CanFocus(const UiScreen& screen, const UiNodeInstance& node);

		const UiInputFrame& LastFrame() const { return m_Frame; }

		bool IsDragging() const { return m_Dragging; }
		const std::string& DraggingId() const { return m_DragNodeId; }
		bool IsEditing() const { return m_Editing; }
		const std::string& EditingNodeId() const { return m_EditingNodeId; }
		const std::string& EditingText() const { return m_EditingText; }
		void SetEditingText(std::string_view nodeId, std::string text);

		const std::string& FocusedId() const { return m_FocusedId; }
		UiFocusDomain FocusDomain() const { return m_Domain; }
		bool SetFocus(const UiScreen& screen, std::string_view nodeId);
		bool SetFocus(const UiScreen& screen, std::string_view nodeId, UiFocusDomain domain);
		void RestoreFocus(const UiScreen& screen, std::string_view nodeId, uint64_t instance);
		void ClearFocus();
		std::vector<std::string> FocusOrder(const UiScreen& screen) const;

		static bool IsInteractiveType(const UiNodeInstance& node);
		static bool IsNodeEnabled(const UiNodeInstance& node);
		static bool IsNodeVisible(const UiNodeInstance& node, const UiViewport& viewport);
		static bool IsFocusable(const UiNodeInstance& node, const UiViewport& viewport);
		static bool IsScrollContainer(const UiNodeInstance& node);

		static const char* ClickEventName() { return "Click"; }
		static const char* ChangeEventName() { return "Change"; }
		static const char* CommitEventName() { return "Commit"; }

	private:
		enum class NavDirection
		{
			Up,
			Down,
			Left,
			Right,
		};

		bool Route(const UiScreen& screen, const Wui::WuiInputState& input, UiScreen* scrollTarget);
		void RoutePointer(const UiScreen& screen, glm::vec2 position, bool pressed, bool released,
			bool held, bool moved, bool otherButton);
		void RouteWheel(const UiScreen& screen, glm::vec2 position, float delta, UiScreen* scrollTarget);
		bool SameControl(const UiNodeInstance& node) const;
		void HandleKeyboard(const UiScreen& screen, const Wui::WuiInputState& input);
		void HandleEditingKeyboard(const UiScreen& screen, const Wui::WuiInputState& input);
		const UiNodeInstance* ResolveTarget(const UiScreen& screen, const UiNodeInstance* hit) const;
		const UiNodeInstance* ResolveScrollContainer(const UiScreen& screen, const UiNodeInstance* hit) const;
		void EmitClick(const UiNodeInstance& node);
		void EmitNodeEvent(const UiNodeInstance& node, std::string_view event, std::string value);
		float SliderValueFromPointer(const UiNodeInstance& node, glm::vec2 designPoint) const;
		void BeginEditing(const UiNodeInstance& node);
		void CommitEditing(const UiScreen& screen);
		void CancelEditing();
		static bool IsSliderNode(const UiNodeInstance& node);
		static bool IsTextFieldNode(const UiNodeInstance& node);
		bool MoveFocusLinear(const UiScreen& screen, int delta);
		bool MoveFocusGeometric(const UiScreen& screen, NavDirection direction);
		void SetFocusedInternal(std::string nodeId, UiFocusDomain domain);
		void ValidateFocus(const UiScreen& screen);

		UiCommandQueue* m_Queue = nullptr;
		const UiScreen* m_Owner = nullptr;
		uint64_t m_PageInstance = 0;
		uint64_t m_InputMount = 0;
		uint64_t m_NavigatorRevision = 0;
		std::string m_PressedNodeId;
		std::string m_PressedNodeKey, m_PressedType, m_PressedDocument;
		uint64_t m_PressedControlGeneration = 0;
		bool m_PressCancelled = false;
		UiInputFrame m_Frame;
		std::string m_FocusedId;
		UiFocusDomain m_Domain = UiFocusDomain::Navigation;
		bool m_ModalBarrier = true;

		bool m_Dragging = false;
		std::string m_DragNodeId;
		bool m_Editing = false;
		std::string m_EditingNodeId;
		std::string m_EditingText;
		std::string m_EditingOriginal;
		std::unordered_map<std::string, std::string> m_TextPresets;
	};
}
