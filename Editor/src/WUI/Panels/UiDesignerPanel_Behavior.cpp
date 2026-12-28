#include "wldpch.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		std::string Text(const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.ui_behavior.") + key, fallback);
		}

		struct InteractionEditor
		{
			bool Open = false;
			int Trigger = -1;
			int NewOperation = 0;
			std::string Error;
		};

		bool SafeScriptFolder(const fs::path& root)
		{
			std::error_code ec;
			const auto base = fs::weakly_canonical(root, ec);
			if (ec) return false;
			const auto expected = base / "scripts/ui";
			const auto actual = fs::weakly_canonical(expected, ec);
			return !ec && expected == actual;
		}

		bool SavedUiScript(const fs::path& root, const std::string& logical)
		{
			if (!UI::IsUiBehaviorPath(logical)) return false;
			std::error_code ec;
			const auto base = fs::weakly_canonical(root, ec);
			if (ec) return false;
			const auto path = base / fs::u8path(logical);
			if (!fs::is_regular_file(path, ec)) return false;
			const auto resolved = fs::canonical(path, ec);
			return !ec && resolved == path;
		}

		bool WriteNewModule(const fs::path& root, std::string& logical)
		{
			if (!SafeScriptFolder(root)) return false;
			std::error_code ec;
			fs::create_directories(root / "scripts/ui", ec);
			if (ec || !SafeScriptFolder(root)) return false;
			logical = "scripts/ui/Action_" + UI::NewUiKey().substr(0, 10) + ".luau";
			const auto path = root / fs::u8path(logical);
			static const std::string source =
				"-- This module is called explicitly by an interaction step.\n"
				"return {\n"
				"    activate = function(event)\n"
				"        local original = ui.getState(event.key) or ui.get(event.key, \"label\")\n"
				"        if original == nil then\n"
				"            ui.set(event.key, \"disabled\", true)\n"
				"            ui.after(0.35, \"enable\")\n"
				"            return\n"
				"        end\n"
				"        ui.setState(event.key, original)\n"
				"        local selected = ui.getState(\"selected\") ~= event.key\n"
				"        ui.setState(\"selected\", selected and event.key or \"\")\n"
				"        ui.set(event.key, \"label\", selected and (\"✓ \" .. original) or original)\n"
				"    end,\n"
				"    enable = function(event) ui.set(event.key, \"disabled\", false) end,\n"
				"}\n";
#ifdef _WIN32
			auto* file = _wfopen(path.c_str(), L"wbx");
#else
			auto* file = std::fopen(path.c_str(), "wbx");
#endif
			if (!file) return false;
			const auto count = std::fwrite(source.data(), 1, source.size(), file);
			if (std::fclose(file) != 0 || count != source.size()) return false;
			std::ifstream verify(path, std::ios::binary);
			return verify && std::string(std::istreambuf_iterator<char>(verify), {}) == source;
		}
	}

	void UiDesignerPanel::DrawBehaviorProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		PanelHost& host, float& y)
	{
		auto* node = MutableSelectedNode();
		if (!node || rect.W < 64 || UI::IsUiComponentInstance(*node)) return;
		const auto* type = UI::UiNodeRegistry::Find(node->Type);
		if (!type || (!type->Interactive && node->On.empty())) return;
		const auto& theme = host.Theme();
		const auto key = node->NodeKey.empty() ? node->Id : node->NodeKey;
		const auto prefix = "ui.behavior." + m_Path.generic_u8string() + "." + key + ".";
		const auto id = [&](const std::string& part) { return Wui::HashId((prefix + part).c_str()); };
		auto& state = ctx.Persist<InteractionEditor>(id("state"), {});
		const float width = std::max(0.f, rect.W - 16);
		const auto row = [&]() {
			const Wui::WuiRect place { rect.X + 4, y, width, 24 };
			y += 28;
			return place;
		};
		const auto note = [&](const std::string& message, bool warning = false) {
			y += Wui::LabelWrapped(ctx, {rect.X + 4, y}, message, width,
				warning ? theme.Warning : theme.TextMuted, theme.FontSizeSmall, theme, 4) + 8;
		};
		Wui::PropertyGroupHeaderDesc group;
		group.Label = group.A11yLabel = Text("title", "Interaction");
		group.Open = state.Open;
		group.Tooltip = Text("tip", "Run these steps in order. Simulation records game requests without sending them.");
		if (Wui::PropertyGroupHeader(ctx, id("group"), row(), group, theme).Toggled)
		{
			state.Open = !state.Open;
		}
		if (!state.Open) return;
		if (m_ReadOnly || host.IsReadOnlyMode())
		{
			note(Text("readonly", "Stop Play to edit interactions."));
			return;
		}
		const auto field = [&](const std::string& name, const std::string& label, const std::string& tip,
			const std::string& value) {
			auto r = row();
			Wui::PropertyRowDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.A11yValue = value;
			desc.Tooltip = tip;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(r);
			return Wui::PropertyRow(ctx, id(name + ".row"), r, desc, theme).FieldRect;
		};
		const auto edit = [&](const std::string& name, const std::string& label, const std::string& tip,
			std::string& value) {
			const auto inputId = id(name);
			const auto r = field(name, label, tip, value);
			auto& original = ctx.Persist<std::string>(id(name + ".original"), value);
			if (ctx.Focus() != inputId) original = value;
			const auto previous = value;
			Wui::TextFieldA11y info {label, tip};
			bool cancel = false;
			Wui::TextField(ctx, inputId, r, value, theme, &cancel, &info);
			if (cancel) value = original;
			if (ctx.Focus() == inputId) ctx.SetTextInputActive(true);
			return previous != value;
		};
		const auto button = [&](const char* name, const std::string& label, bool enabled, const std::string& tip) {
			return Wui::ButtonEx(ctx, id(name), row(), label, theme, enabled, false, tip);
		};
		const auto changed = [&] {
			NoteNodeEdit(group.Label);
			m_ScreenDirty = m_Dirty = true;
		};
		const auto setModule = [&](const std::string& path) {
			auto& props = node->Props;
			const auto it = std::find_if(props.begin(), props.end(), [](const auto& p) { return p.Name == "uiScript"; });
			if (path.empty()) { if (it != props.end()) props.erase(it); }
			else if (it == props.end()) props.push_back({ "uiScript", path });
			else it->Value = path;
			changed();
		};

		const auto& root = ContentRoot();
		const std::vector<std::string> events { "Click", "Change", "Commit" };
		if (state.Trigger < 0)
			state.Trigger = type->Type == "TextField" ? 2 : type->Type == "Slider" ? 1 : 0;
		const auto trigger = Text("event", "Trigger");
		Wui::Combo(ctx, id("event"), field("event", trigger, group.Tooltip, events[state.Trigger]),
			trigger, events, state.Trigger, theme);
		const auto& event = events[state.Trigger];
		const bool supported = type->Type == "TextField" ? event == "Commit" :
			type->Type == "Slider" ? event != "Click" : event == "Click";
		if (!supported) note(Text("unsupported", "This control does not emit that event."), true);
		const auto* script = node->FindProp("uiScript");
		auto module = script ? script->Value : std::string();
		const auto scriptLabel = Text("module", "UI script");
		Editor::AssetFieldOptions scriptOptions;
		scriptOptions.Extensions = ".luau";
		scriptOptions.Owner = prefix + "script";
		scriptOptions.AllowEngine = false;
		scriptOptions.AcceptPath = [](const std::string& path) { return UI::IsUiBehaviorPath(path); };
		scriptOptions.ValidateCommit = [root](const std::string& path) { return path.empty() || SavedUiScript(root, path); };
		scriptOptions.Tooltip = Text("moduleTip", "Choose a saved .luau file from scripts/ui.");
		const auto scriptRect = field("script", scriptLabel, scriptOptions.Tooltip, module);
		auto picked = module;
		if (Editor::AssetReferenceField(ctx, id("script"), scriptRect, scriptLabel, picked, scriptOptions, host))
		{
			if (picked.empty() || SavedUiScript(root, picked))
			{
				module = picked;
				setModule(module);
				state.Error.clear();
			}
			else state.Error = scriptOptions.Tooltip;
		}
		if (button("new", Text("new", "Create UI script"), supported,
			Text("newTip", "Create and link a module in scripts/ui. An empty trigger also gets an activate step.")))
		{
			std::string path;
			if (WriteNewModule(root, path))
			{
				module = path;
				setModule(module);
				auto binding = std::find_if(node->On.begin(), node->On.end(), [&](const auto& on) { return on.Event == event; });
				if (binding == node->On.end() || binding->Command.empty())
				{
					const auto action = UI::EncodeUiSteps({ { "call", "activate" } });
					if (binding == node->On.end()) node->On.push_back({event, action});
					else binding->Command = action;
				}
				state.NewOperation = 1;
				host.RefreshAssetCatalog(module);
				state.Error.clear();
				host.OpenScriptEditor(module);
			}
			else state.Error = Text("createFailed", "Could not create and verify the UI script.");
		}
		if (button("edit", Text("edit", "Edit linked script"), SavedUiScript(root, module), module))
			host.OpenScriptEditor(module);
		if (!state.Error.empty()) note(state.Error, true);

		auto found = std::find_if(node->On.begin(), node->On.end(), [&](const auto& on) { return on.Event == event; });
		UI::UiBehaviorSteps steps;
		std::string diagnostic;
		if (found != node->On.end() && !found->Command.empty())
		{
			const auto& command = found->Command;
			if (command.rfind(UI::kUiStepsPrefix, 0) == 0)
			{
				if (!UI::DecodeUiSteps(command, steps, diagnostic)) { note(diagnostic, true); return; }
			}
			else if (command == "ui.back" || command == "ui.close") steps.push_back({ command.substr(3) });
			else if (command.rfind("ui.open:", 0) == 0) steps.push_back({ "open", command.substr(8) });
			else if (command == "game.quit" || command == "app.quit")
			{
				note(Text("legacy", "Edit this application command in the On section."));
				return;
			}
			else steps.push_back({ "request", command });
		}
		if (!module.empty() && std::none_of(steps.begin(), steps.end(), [](const auto& step) {
			return step.front() == "call";
		})) note(Text("notCalled", "Add a Call UI function step to run the linked script on this trigger."));
		const std::vector<std::string> kinds { "set", "call", "request", "open", "back", "close",
			"play", "reverse", "stop", "seek" };
		const std::vector<std::string> labels { Text("set", "Set property"), Text("call", "Call UI function"),
			Text("request", "Request game action"), Text("open", "Open page"), Text("back", "Back"), Text("close", "Close"),
			Text("play", "Play animation"), Text("reverse", "Reverse animation"), Text("stop", "Stop animation"),
			Text("seek", "Seek animation") };
		std::vector<std::string> clips;
		m_Document.ForEachNode([&](const UI::UiNode& item, const std::string&) {
			for (const auto& prop : item.Props)
			{
				if (prop.Name.rfind("timeline.", 0) != 0) continue;
				const auto dot = prop.Name.find('.', 9);
				if (dot == std::string::npos || dot == 9) continue;
				auto clip = prop.Name.substr(9, dot - 9);
				if (std::find(clips.begin(), clips.end(), clip) == clips.end()) clips.push_back(std::move(clip));
			}
		});
		const auto makeStep = [&](int operation) {
			std::vector<std::string> step { kinds[operation] };
			if (operation == 0)
			{
				if (const auto* label = node->FindProp("label")) step.insert(step.end(), {key, "label", label->Value});
				else step.insert(step.end(), {key, "visible", "true"});
			}
			else if (operation == 1) step.push_back("activate");
			else if (operation == 2 || operation == 3) step.push_back("");
			else if (operation >= 6)
			{
				step.push_back(clips.empty() ? "Main" : clips.front());
				if (operation == 9) step.push_back("0");
			}
			return step;
		};
		bool dirty = false;
		const auto saveSteps = [&] {
			if (steps.empty()) { if (found != node->On.end()) node->On.erase(found); }
			else if (found != node->On.end()) found->Command = UI::EncodeUiSteps(steps);
			else node->On.push_back({ event, UI::EncodeUiSteps(steps) });
			changed();
		};
		for (size_t i = 0; i < steps.size(); ++i)
		{
			auto& step = steps[i];
			const auto keyBase = event + "." + std::to_string(i) + "." + std::to_string(m_RowBufferGen);
			const auto foundKind = std::find(kinds.begin(), kinds.end(), step.front());
			if (foundKind == kinds.end() || step.size() < makeStep(static_cast<int>(foundKind - kinds.begin())).size())
			{
				note(Text("invalid", "Repair this step in the On section."), true);
				return;
			}
			int operation = static_cast<int>(foundKind - kinds.begin());
			const auto stepLabel = Text("step", "Step") + " " + std::to_string(i + 1);
			if (Wui::Combo(ctx, id(keyBase + ".kind"), field(keyBase, stepLabel, group.Tooltip, labels[operation]),
				stepLabel, labels, operation, theme))
			{
				step = makeStep(operation);
				++m_RowBufferGen;
				dirty = true;
			}
			if (operation == 0)
			{
				std::vector<std::string> targets, targetKeys;
				int target = -1;
				m_Document.ForEachNode([&](const UI::UiNode& item, const std::string&) {
					if (item.Id == step[1] || (!item.NodeKey.empty() && item.NodeKey == step[1]))
						target = static_cast<int>(targets.size());
					targets.push_back(item.Id);
					targetKeys.push_back(item.NodeKey.empty() ? item.Id : item.NodeKey);
				});
				const auto label = Text("target", "Control");
				const auto targetRect = field(keyBase + ".target", label, group.Tooltip, step[1]);
				if (Wui::SearchableCombo(ctx, id(keyBase + ".target"), targetRect, label, targets, target, theme) &&
					target >= 0 && static_cast<size_t>(target) < targetKeys.size())
				{ step[1] = targetKeys[target]; dirty = true; }
				std::vector<std::string> props { "visible", "disabled", "enabled" };
				if (target >= 0 && static_cast<size_t>(target) < targets.size())
					if (const auto* targetNode = m_Document.FindNode(targets[target]))
						if (const auto* targetType = UI::UiNodeRegistry::Find(targetNode->Type))
							for (const auto* p : { "label", "text", "value", "checked", "active", "open",
								"color", "bg", "border", "fillColor", "tint", "sprite" })
								if (UI::UiNodeRegistry::DeclaresProperty(*targetType, p)) props.emplace_back(p);
				int prop = static_cast<int>(std::find(props.begin(), props.end(), step[2]) - props.begin());
				if (static_cast<size_t>(prop) == props.size())
				{
					props.push_back(step[2]);
					note(Text("wrongProp", "Select a property supported by the target control."), true);
				}
				const auto property = Text("property", "Property");
				if (Wui::Combo(ctx, id(keyBase + ".prop"), field(keyBase + ".prop", property, group.Tooltip, step[2]),
					property, props, prop, theme) && prop >= 0 && static_cast<size_t>(prop) < props.size())
				{ step[2] = props[prop]; dirty = true; }
				const auto valueLabel = Text("value", "Value");
				const auto* resolved = target >= 0 && size_t(target) < targets.size() ?
					m_Screen.Document().FindNode(targets[target]) : nullptr;
				const auto* atlas = step[2] == "sprite" && resolved ?
					resolved->FindProp(resolved->Type == "Image" ? "atlas" : "skin") : nullptr;
				if (atlas && fs::u8path(atlas->Value).extension() == ".watlas")
				{
					Editor::AssetFieldOptions options;
					options.Extensions = ".watlas";
					options.Owner = prefix + keyBase + ".sprite." + step[1];
					options.BoundAtlas = atlas->Value;
					const auto box = field(keyBase + ".value", valueLabel, group.Tooltip, step[3]);
					dirty |= Editor::AssetReferenceField(ctx, id(keyBase + ".value"), box, valueLabel, step[3], options, host);
				}
				else dirty |= edit(keyBase + ".value", valueLabel, group.Tooltip, step[3]);
			}
			else if (operation == 1)
			{
				dirty |= edit(keyBase + ".function", Text("function", "Function"), "activate", step[1]);
				if (module.empty()) note(Text("needModule", "Choose a UI script before simulating."), true);
			}
			else if (operation == 2)
			{
				dirty |= edit(keyBase + ".command", Text("command", "Command"), "inventory.use", step[1]);
				std::string argument = step.size() > 2 ? step[2] : std::string();
				if (edit(keyBase + ".argument", Text("argument", "Argument"),
					Text("argumentTip", "Leave blank to forward the event value."), argument))
				{
					step.resize(argument.empty() ? 2 : 3);
					if (!argument.empty()) step[2] = std::move(argument);
					dirty = true;
				}
			}
			else if (operation == 3)
			{
				Editor::AssetFieldOptions options;
				options.Owner = prefix + keyBase + ".page";
				options.Extensions = ".wui|.ui.luau";
				options.AllowEngine = false;
				options.AllowClear = false;
				options.AcceptPath = [](const std::string& path) {
					return UI::ResolveUiEntry(path, {}).Mode == UI::UiEntryMode::Document;
				};
				const auto label = Text("page", "UI page");
				const auto box = field(keyBase + ".page", label, group.Tooltip, step[1]);
				dirty |= Editor::AssetReferenceField(ctx, id(keyBase + ".page"), box, label, step[1], options, host);
			}
			else if (operation >= 6)
			{
				const auto title = Text("clip", "Animation");
				const auto tip = Text("clipTip", "Choose a named timeline clip on this page.");
				if (clips.empty()) dirty |= edit(keyBase + ".clip", title, tip, step[1]);
				else
				{
					auto choices = clips;
					int current = static_cast<int>(std::find(choices.begin(), choices.end(), step[1]) - choices.begin());
					if (static_cast<size_t>(current) == choices.size()) choices.push_back(step[1]);
					if (Wui::SearchableCombo(ctx, id(keyBase + ".clip"), field(keyBase + ".clip", title, tip, step[1]),
						title, choices, current, theme) && current >= 0 && static_cast<size_t>(current) < choices.size())
					{ step[1] = choices[current]; dirty = true; }
				}
				if (operation == 9)
				{
					float time = std::strtof(step[2].c_str(), nullptr);
					if (!std::isfinite(time)) time = 0;
					const auto inputId = id(keyBase + ".time");
					if (Wui::DragBarFloat(ctx, inputId, field(keyBase + ".time", Text("time", "Position"),
						Text("timeTip", "Pause at this position, in milliseconds."), step[2]), time, 0.f, 3600000.f,
						theme, { "ms", 80.f, 0, true }))
					{ step[2] = std::to_string(time); dirty = true; }
					if (ctx.Focus() == inputId) ctx.SetTextInputActive(true);
				}
			}
			auto tools = row();
			tools.W = (tools.W - 8) / 3;
			const auto control = [&](const char* suffix, const char* symbol, const std::string& tip, bool enabled) {
				const bool clicked = Wui::ButtonEx(ctx, id(keyBase + suffix), tools, symbol, theme, enabled, false, tip);
				tools.X += tools.W + 4;
				return clicked;
			};
			if (control(".up", "↑", Text("up", "Move up"), i > 0)) std::swap(steps[i], steps[i - 1]);
			else if (control(".down", "↓", Text("down", "Move down"), i + 1 < steps.size())) std::swap(steps[i], steps[i + 1]);
			else if (control(".remove", "×", Text("remove", "Remove step"), true)) steps.erase(steps.begin() + i);
			else continue;
			++m_RowBufferGen;
			saveSteps();
			return;
		}
		const auto addLabel = Text("newStep", "New step");
		Wui::Combo(ctx, id("newKind"), field("newKind", addLabel, group.Tooltip, labels[state.NewOperation]),
			addLabel, labels, state.NewOperation, theme);
		if (button("add", Text("add", "Add step"), supported && steps.size() < 32, group.Tooltip))
		{
			steps.push_back(makeStep(state.NewOperation));
			dirty = true;
			++m_RowBufferGen;
		}
		if (dirty) saveSteps();
	}
}
