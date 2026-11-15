#pragma once

// ============================================================================
//
//
// ============================================================================

#include "World/Plugins/WePluginApi.h"

#include <cstdint>
#include <string>

namespace World::Plugins
{
	struct PluginEditorCommand
	{
		std::string PluginId;
		std::string Id;
		std::string Label;
		std::string Tooltip;
		std::string CommandName;
		uint64_t InvokeCount = 0;
	};

	struct PluginEditorPanel
	{
		std::string PluginId;
		std::string Id;
		std::string DisplayId;
		std::string Title;
	};

	using PluginEditorPanelRenderFn = int (*)(void* host,
		const PluginEditorPanel& panel, WeEditorUiApi* ui, void* uiContext, void* userData);

	class PluginEditorHost
	{
	public:
		virtual ~PluginEditorHost() = default;

		virtual bool RegisterEditorCommand(const std::string& pluginId,
			const WeEditorCommandDesc& desc, WeEditorCommandCallback callback, void* userData) = 0;
		virtual bool UnregisterEditorCommand(const std::string& pluginId, const std::string& id) = 0;

		virtual bool RegisterEditorPanel(const std::string& pluginId,
			const WeEditorPanelDesc& desc, PluginEditorPanelRenderFn render, void* userData) = 0;
		virtual bool UnregisterEditorPanel(const std::string& pluginId, const std::string& id) = 0;

		virtual int RenderEditorPanelSurface(const PluginEditorPanel& panel,
			WeEditorPanelDrawFn draw, void* userData) = 0;
	};
}
