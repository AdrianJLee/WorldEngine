#include "PluginTestSupport.h"

#include <cstddef>
#include <stdexcept>
#include <string>

using namespace World::Plugins;

namespace
{
	constexpr const char* kCommandId = "test.throwingeditorui.ping";
	constexpr const char* kPanelId = "test.throwingeditorui.panel";

	void OnCommand(void*)
	{
		WeTestPlugin::Log("throwing editor command invoked");
	}

	int DrawPanel(void*, const WeEditorUiApi* ui, void* uiContext)
	{
		if (ui && uiContext && ui->Label)
			ui->Label(uiContext, "throwing editor panel");
		return 0;
	}

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (!WeTestPlugin::HostApiIsCompatible(host)
			|| host.StructSize < offsetof(WeHostApi, UnregisterEditorPanel)
				+ sizeof(host.UnregisterEditorPanel)
			|| !host.RegisterEditorCommand || !host.RegisterEditorPanel)
		{
			WeTestPlugin::Log("host editor surface missing; rejected", WePluginLogError);
			return false;
		}
		WeTestPlugin::Host() = host;

		WeEditorCommandDesc command;
		command.Id = kCommandId;
		command.Label = "Throwing Editor Command";
		command.Callback = &OnCommand;
		host.RegisterEditorCommand(host.UserData, &command);

		WeEditorPanelDesc panel;
		panel.Id = kPanelId;
		panel.Title = "Throwing Editor Panel";
		panel.Draw = &DrawPanel;
		host.RegisterEditorPanel(host.UserData, &panel);

		WeTestPlugin::Log("registered then throwing");
		throw std::runtime_error("PLUG-T3b editor registration failure");
	}

	void Unregister(World::WorldContext&)
	{
		WeTestPlugin::Log("unregister-after-editor-throw");
	}

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = "test.throwingeditorui";
		plugin.Name = "Test Throwing Editor UI";
		plugin.Version = "1.0.0";
		plugin.Register = &Register;
		plugin.Unregister = &Unregister;
		return plugin;
	}
}

WE_TEST_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	return WeTestPlugin::Query(hostAbiVersion, &MakePlugin);
}
