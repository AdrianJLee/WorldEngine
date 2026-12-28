#pragma once

#include "World/Plugins/WePluginApi.h"
#include <string>

namespace World::UI
{
	// Registration and drawing both run on the UI thread. The owner is the
	// live host registration, not the plugin id, which can be reused.
	bool RegisterNativeControls(const Plugins::WePlugin& plugin, const void* owner, std::string& error);
	void RemoveNativeControls(const void* owner);
	uint64_t NativeControlGeneration(const std::string& type);
}
