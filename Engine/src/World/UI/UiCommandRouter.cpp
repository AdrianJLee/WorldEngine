#include "wldpch.h"
#include "World/UI/UiCommandRouter.h"

#include "World/Core/Application.h"
#include "World/Gameplay/Framework/EventBus.h"

#include <algorithm>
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

	UiCommandDispatchResult UiCommandRouter::Dispatch(const UiCommandQueue& queue,
		Gameplay::EventBus& events, UiNavigator* navigator)
	{
		UiCommandDispatchResult result;
		for (const UiInputCommand& command : queue.Commands())
		{
			UiCommandEvent event;
			CopyTruncated(event.NodeId, command.NodeId);
			CopyTruncated(event.Event, command.Event);
			CopyTruncated(event.Command, command.Command);
			CopyTruncated(event.Value, command.Value);
			events.EmitDeferred(event);
			++result.Dispatched;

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
