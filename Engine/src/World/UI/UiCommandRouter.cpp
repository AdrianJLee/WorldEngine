#include "wldpch.h"
#include "World/UI/UiCommandRouter.h"

#include "World/Core/Application.h"
#include "World/Core/Log.h"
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
		bool CopyField(char (&destination)[Capacity], const std::string& text)
		{
			if (text.size() >= Capacity || text.find('\0') != std::string::npos)
				return false;
			std::memcpy(destination, text.c_str(), text.size() + 1);
			return true;
		}

		std::string TrimAscii(const std::string& text)
		{
			const std::size_t first = text.find_first_not_of(" \t\r\n");
			if (first == std::string::npos)
				return {};
			const std::size_t last = text.find_last_not_of(" \t\r\n");
			return text.substr(first, last - first + 1);
		}

		// A navigation callback can call Dispatch again before the host clears
		// its input. Do not consume the same queue twice on that call stack.
		struct DispatchScope
		{
			static thread_local DispatchScope* Current;
			const UiCommandQueue* Queue;
			DispatchScope* Parent;
			explicit DispatchScope(const UiCommandQueue* queue) : Queue(queue), Parent(Current) { Current = this; }
			~DispatchScope() { Current = Parent; }
		};
		thread_local DispatchScope* DispatchScope::Current = nullptr;
	}

	bool UiCommandRouter::IsLocalCommand(const std::string& command)
	{
		const auto trimmed = TrimAscii(command);
		return trimmed == "ui.close" || trimmed == "ui.back" || trimmed.rfind("ui.open:", 0) == 0;
	}

	bool UiCommandRouter::CanBindAction(const std::string& command)
	{
		const std::string trimmed = TrimAscii(command);
		return !trimmed.empty() && command.find('\0') == std::string::npos && !IsLocalCommand(trimmed) &&
			trimmed.rfind(kUiStepsPrefix, 0) != 0 &&
			trimmed != "app.quit" && trimmed != "game.quit";
	}

	UiCommandDispatchResult UiCommandRouter::Dispatch(const UiCommandQueue& queue,
		Gameplay::EventBus& events, UiNavigator* navigator)
	{
		UiCommandDispatchResult result;
		if (queue.IsSimulation() || queue.Empty())
			return result;
		for (auto* scope = DispatchScope::Current; scope; scope = scope->Parent)
			if (scope->Queue == &queue) return result;
		const DispatchScope dispatch(&queue);
		auto* const host = UiHost::GetActive();
		const auto instance = host ? host->PageInstance(host->Screen()) : 0;
		const auto revision = host ? host->Navigator().Revision() : 0;
		// A script can synchronously close or replace its page, clearing the host's queue.
		const auto commands = queue.Commands();
		for (const UiInputCommand& command : commands)
		{
			// The remaining sample belongs to the original stack, even if a
			// callback has already returned to the same underlying page.
			if (host != UiHost::GetActive() || (host && (host->PageInstance(host->Screen()) != instance ||
				host->Navigator().Revision() != revision))) break;
			// Raw behavior declarations must never fall through into the gameplay VM.
			if (TrimAscii(command.Command).rfind(kUiStepsPrefix, 0) == 0) continue;
			if (command.PageInstance)
			{
				if (!host || (navigator && navigator != &host->Navigator()) || !host->FindPage(command.PageInstance))
					continue;
				const auto* top = host->Navigator().TopInteractivePage();
				if (command.PageInstance != (top ? top->Instance : instance)) continue;
			}
			if (IsLocalCommand(command.Command))
			{
				const auto text = TrimAscii(command.Command);
				if (host && navigator == &host->Navigator())
				{
					std::string error;
					host->HandleLocalCommand(text, &error);
					if (!error.empty())
					{
						WLD_CORE_WARN("[ui] local navigation failed: {}", error);
						continue;
					}
				}
				else if (!navigator || text.rfind("ui.open:", 0) == 0 || !navigator->Back())
					continue;
				++result.Dispatched;
				++result.Navigations;
				break;
			}

			static std::atomic<uint64_t> nextActivation { 1 };
			const uint64_t activation = nextActivation.fetch_add(1, std::memory_order_relaxed);
			// Match the original strings. A claimed command never reaches the legacy
			// deferred channel, including when its handler raised an error.
			if (DispatchScriptUiAction(command, activation))
			{
				++result.Dispatched;
				continue;
			}

			UiCommandEvent event;
			if (!CopyField(event.NodeId, command.NodeId) || !CopyField(event.Event, command.Event) ||
				!CopyField(event.Command, command.Command) || !CopyField(event.Value, command.Value))
			{
				WLD_CORE_WARN("[ui] command cannot be represented by the legacy event payload");
				continue;
			}
			++result.Dispatched;
			events.EmitDeferred(event, activation);
			if (navigator == nullptr)
				continue;
			const std::string commandText = TrimAscii(command.Command);
			if (commandText != "app.quit" && commandText != "game.quit")
				continue;
			if (Application::HasInstance())
				Application::Get().Close();
			++result.Navigations;
			break;
		}
		return result;
	}
}
