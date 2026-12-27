#include "wldpch.h"
#include "World/UI/UiCommandRouter.h"

#include "World/Core/Application.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/UI/UiHost.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>

namespace World::UI
{
	namespace
	{
		template <std::size_t Capacity>
		void CopyTruncated(char (&destination)[Capacity], const std::string& text)
		{
			const std::size_t count = std::min(text.size(), Capacity - 1);
			if (count > 0)
				std::memcpy(destination, text.data(), count);
			destination[count] = '\0';
		}

		std::string TrimAscii(const std::string& text)
		{
			const std::size_t first = text.find_first_not_of(" \t\r\n");
			if (first == std::string::npos)
				return {};
			const std::size_t last = text.find_last_not_of(" \t\r\n");
			return text.substr(first, last - first + 1);
		}

		bool IsNavigationCommand(const std::string& command)
		{
			return command == "ui.close" || command == "ui.back" || command == "app.quit" || command == "game.quit";
		}
	}

	bool UiCommandRouter::CanBindAction(const std::string& command)
	{
		const std::string trimmed = TrimAscii(command);
		return !trimmed.empty() && command.find('\0') == std::string::npos && !IsNavigationCommand(trimmed);
	}

	UiCommandDispatchResult UiCommandRouter::Dispatch(const UiCommandQueue& queue,
		Gameplay::EventBus& events, UiNavigator* navigator)
	{
		UiCommandDispatchResult result;
		// A script can synchronously close or replace its page, clearing the host's queue.
		const auto commands = queue.Commands();
		for (const UiInputCommand& command : commands)
		{
			if (const auto* host = UiHost::GetActive(); host && navigator == &host->Navigator() &&
				command.PageInstance != 0 && !host->FindPage(command.PageInstance))
				continue;

			static std::atomic<uint64_t> nextActivation { 1 };
			const uint64_t activation = nextActivation.fetch_add(1, std::memory_order_relaxed);
			++result.Dispatched;
			// Match the original strings. A claimed command never reaches the legacy
			// deferred channel, including when its handler raised an error.
			if (DispatchScriptUiAction(command, activation))
				continue;

			UiCommandEvent event;
			CopyTruncated(event.NodeId, command.NodeId);
			CopyTruncated(event.Event, command.Event);
			CopyTruncated(event.Command, command.Command);
			CopyTruncated(event.Value, command.Value);
			events.EmitDeferred(event);
			if (navigator == nullptr)
				continue;
			const std::string commandText = TrimAscii(command.Command);
			if (!IsNavigationCommand(commandText))
				continue;
			if (commandText == "app.quit" || commandText == "game.quit")
			{
				if (Application::HasInstance())
					Application::Get().Close();
			}
			else if (commandText == "ui.close")
			{
				if (navigator->ModalCount() > 0)
					navigator->PopModal();
				else
					navigator->Pop();
			}
			else
			{
				navigator->Back();
			}
			++result.Navigations;
		}
		return result;
	}
}
