// {{PluginName}} - editor extension plugin (Editor Extension Plugin template, {{PluginScope}} scope).
//
// Registers one editor command and one panel through WeHostApi::RegisterEditorCommand and
// RegisterEditorPanel. Partial registration is rolled back. Depends only on the public plugin ABI.
#include "World/Plugins/WePluginApi.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>

#if defined(_WIN32)
#  define WE_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#  define WE_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace
{
	using namespace World::Plugins;

	constexpr const char* kPluginId = "{{PluginId}}";
	constexpr const char* kPluginName = "{{PluginName}}";

	WeHostApi& Host()
	{
		static WeHostApi host;
		return host;
	}

	uint32_t g_CommandCount = 0;
	bool g_ShowStatusLine = true;

	void OnHello(void* userData)
	{
		++g_CommandCount;
		const WeHostApi& host = Host();
		if (host.Log && host.UserData)
			host.Log(host.UserData, WePluginLogInfo, "{{PluginDir}}.hello invoked");
		(void)userData;
	}

	int DrawPanel(void* userData, const WeEditorUiApi* ui, void* uiContext)
	{
		(void)userData;
		if (!ui || !uiContext || !ui->Label || !ui->Button || !ui->Separator || !ui->Checkbox)
			return 1;

		ui->Label(uiContext, "{{PluginName}} — editor extension");
		ui->Separator(uiContext);
		ui->Checkbox(uiContext, "status-line", "Show status line", &g_ShowStatusLine);
		if (g_ShowStatusLine)
		{
			static char status[96];
			std::snprintf(status, sizeof(status), "{{PluginDir}}.hello ran %u time(s)", g_CommandCount);
			ui->Label(uiContext, status);
		}
		if (ui->Button(uiContext, "hello", "Run {{PluginDir}}.hello"))
		{
			if (!ui->InvokeCommand || !ui->InvokeCommand(uiContext, "{{PluginDir}}.hello"))
			{
				const WeHostApi& host = Host();
				if (host.Log && host.UserData)
					host.Log(host.UserData, WePluginLogWarn,
						"panel button could not invoke {{PluginDir}}.hello");
			}
		}
		return 0;
	}

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (host.AbiVersion != WE_PLUGIN_ABI_VERSION
			|| host.StructSize < offsetof(WeHostApi, UnregisterEditorPanel)
				+ sizeof(host.UnregisterEditorPanel)
			|| !host.Log || !host.RegisterEditorCommand || !host.UnregisterEditorCommand
			|| !host.RegisterEditorPanel || !host.UnregisterEditorPanel)
		{
			return false;
		}
		Host() = host;

		WeEditorCommandDesc command;
		command.Id = "{{PluginDir}}.hello";
		command.Label = "{{PluginName}}: Hello";
		command.Tooltip = "Runs the {{PluginDir}}.hello plugin command.";
		command.Callback = &OnHello;
		if (!host.RegisterEditorCommand(host.UserData, &command))
		{
			host.Log(host.UserData, WePluginLogError, "editor command registration failed");
			return false;
		}

		WeEditorPanelDesc panel;
		panel.Id = "{{PluginDir}}.panel";
		panel.Title = "{{PluginName}}";
		panel.Draw = &DrawPanel;
		if (!host.RegisterEditorPanel(host.UserData, &panel))
		{
			host.UnregisterEditorCommand(host.UserData, command.Id);
			host.Log(host.UserData, WePluginLogError, "editor panel registration failed");
			return false;
		}
		host.Log(host.UserData, WePluginLogInfo, "registered editor command + panel");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
		const WeHostApi& host = Host();
		if (!host.UserData || !host.UnregisterEditorCommand || !host.UnregisterEditorPanel)
			return;
		host.UnregisterEditorPanel(host.UserData, "{{PluginDir}}.panel");
		host.UnregisterEditorCommand(host.UserData, "{{PluginDir}}.hello");
	}

	const char* const kProvides[] = { "editor.panel", "editor.command" };

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = kPluginId;
		plugin.Name = kPluginName;
		plugin.Version = "1.0.0";
		plugin.MinEngineVersion = ">=2.0";
		plugin.Provides = kProvides;
		plugin.ProvidesCount = 2;
		plugin.Register = &Register;
		plugin.Unregister = &Unregister;
		return plugin;
	}
}

WE_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	if (hostAbiVersion != WE_PLUGIN_ABI_VERSION)
		return nullptr;
	static const WePlugin plugin = MakePlugin();
	return &plugin;
}
