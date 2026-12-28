#pragma once

#include "World/Script/Vm/ScriptRef.h"
#include "World/UI/UiInputRouter.h"

namespace World::LuauDetail
{
	// Decimal strings preserve every bit of both identifiers in double-based VMs.
	inline bool WriteUiActionPayload(ScriptTableRef& event, const UI::UiInputCommand& command, uint64_t activationId)
	{
		return event.IsValid() &&
			event.SetField("version", ScriptValue::Number(1)) &&
			event.SetField("activationId", ScriptValue::String(std::to_string(activationId))) &&
			event.SetField("pageInstance", ScriptValue::String(std::to_string(command.PageInstance))) &&
			event.SetField("documentKey", ScriptValue::String(command.DocumentKey)) &&
			event.SetField("nodeKey", ScriptValue::String(command.NodeKey)) &&
			event.SetField("nodeId", ScriptValue::String(command.NodeId)) &&
			event.SetField("action", ScriptValue::String(command.Command)) &&
			event.SetField("event", ScriptValue::String(command.Event)) &&
			event.SetField("value", ScriptValue::String(command.Value));
	}
}
