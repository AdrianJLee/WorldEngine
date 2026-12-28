#pragma once

//
//
//

#include "World/Core/Export.h"
#include "World/UI/UiInputRouter.h"
#include "World/UI/UiNavigator.h"

#include <cstddef>
#include <type_traits>

namespace World::Gameplay
{
	class EventBus;
}

namespace World::UI
{
	inline constexpr std::size_t kUiCommandEventNodeIdCapacity = 64;
	inline constexpr std::size_t kUiCommandEventEventCapacity = 32;
	inline constexpr std::size_t kUiCommandEventCommandCapacity = 128;
	inline constexpr std::size_t kUiCommandEventValueCapacity = 128;

	struct UiCommandEvent
	{
		char NodeId[kUiCommandEventNodeIdCapacity] {};
		char Event[kUiCommandEventEventCapacity] {};
		char Command[kUiCommandEventCommandCapacity] {};
		char Value[kUiCommandEventValueCapacity] {};
	};

	static_assert(std::is_trivially_copyable_v<UiCommandEvent>,
		"UiCommandEvent is copied byte-wise by EventBus::EmitDeferred");
	static_assert(sizeof(UiCommandEvent) == 352, "The Game DLL consumes the original v1 payload");

	static_assert(sizeof(UiCommandEvent) ==
		kUiCommandEventNodeIdCapacity + kUiCommandEventEventCapacity + kUiCommandEventCommandCapacity +
			kUiCommandEventValueCapacity,
		"UiCommandEvent size drift");
	static_assert(offsetof(UiCommandEvent, NodeId) == 0, "UiCommandEvent.NodeId offset drift");
	static_assert(offsetof(UiCommandEvent, Event) == kUiCommandEventNodeIdCapacity,
		"UiCommandEvent.Event offset drift");
	static_assert(offsetof(UiCommandEvent, Command) ==
		kUiCommandEventNodeIdCapacity + kUiCommandEventEventCapacity,
		"UiCommandEvent.Command offset drift");
	static_assert(offsetof(UiCommandEvent, Value) ==
		kUiCommandEventNodeIdCapacity + kUiCommandEventEventCapacity + kUiCommandEventCommandCapacity,
		"UiCommandEvent.Value offset drift");

	struct UiCommandDispatchResult
	{
		std::size_t Dispatched = 0;
		std::size_t Navigations = 0;
	};

	class WLD_API UiCommandRouter
	{
	public:
		// Built-in navigation is always handled by the host, never by a script action.
		static bool CanBindAction(const std::string& command);
		static bool IsLocalCommand(const std::string& command);
		static UiCommandDispatchResult Dispatch(const UiCommandQueue& queue, Gameplay::EventBus& events,
			UiNavigator* navigator = nullptr);
	};
}
