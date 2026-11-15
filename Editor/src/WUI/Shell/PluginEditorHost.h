#pragma once

#include "World/Plugins/PluginHostServices.h"
#include "World/Plugins/PluginManager.h"
#include "World/Plugins/WePluginApi.h"
#include "World/WUI/WuiCore.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	class EditorShell;

	//
	//
	class PluginEditorHost final : public Plugins::PluginEditorHost
	{
	public:
		explicit PluginEditorHost(EditorShell& shell);

		// ---- Plugins::PluginEditorHost ----
		bool RegisterEditorCommand(const std::string& pluginId, const Plugins::WeEditorCommandDesc& desc,
			Plugins::WeEditorCommandCallback callback, void* userData) override;
		bool UnregisterEditorCommand(const std::string& pluginId, const std::string& id) override;
		bool RegisterEditorPanel(const std::string& pluginId, const Plugins::WeEditorPanelDesc& desc,
			Plugins::PluginEditorPanelRenderFn render, void* userData) override;
		bool UnregisterEditorPanel(const std::string& pluginId, const std::string& id) override;
		int RenderEditorPanelSurface(const Plugins::PluginEditorPanel& panel,
			Plugins::WeEditorPanelDrawFn draw, void* userData) override;

		std::string PanelTitle(const std::string& panelId) const;
		std::vector<std::string> PanelIds() const;
		bool HasPanel(const std::string& panelId) const { return m_Panels.count(panelId) > 0; }
		bool InvokeEditorCommand(const std::string& commandName, std::string* error = nullptr);

	private:
		struct Command
		{
			std::string PluginId;
			std::string RawId;
			Plugins::WeEditorCommandCallback Callback = nullptr;
			void* UserData = nullptr;
		};
		struct Panel
		{
			std::string PluginId;
			std::string RawId;
			std::string DisplayId;
			Plugins::PluginEditorPanelRenderFn Render = nullptr;
			void* UserData = nullptr;
		};

		EditorShell& m_Shell;
		std::unordered_map<std::string, Command> m_Commands;   // key = plugin.command.<pluginId>.<id>
		std::unordered_map<std::string, Panel> m_Panels;       // key = plugin.panel.<pluginId>.<id>
	};
}
