#include "wldpch.h"
#include "World/UI/UiBehavior.h"

#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiFrameState.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiScriptVm.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <cstdlib>

namespace World::UI
{
	namespace
	{
		namespace fs = std::filesystem;
		constexpr size_t kMaxSteps = 32;
		constexpr size_t kMaxTimers = 32;

		bool Fail(std::string& error, std::string reason)
		{
			error = std::move(reason);
			return false;
		}

		bool IsRequest(const std::string& command)
		{
			return !command.empty() && command.size() < kUiCommandEventCommandCapacity &&
				command.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
					std::string::npos && command.rfind("ui.", 0) != 0 && UiCommandRouter::CanBindAction(command);
		}

		bool IsProperty(std::string_view key)
		{
			static constexpr std::string_view fields[] = {
				"text", "label", "visible", "enabled", "disabled", "value", "checked",
				"active", "open", "color", "bg", "tint", "fillColor", "border", "sprite"
			};
			return std::find(std::begin(fields), std::end(fields), key) != std::end(fields);
		}

		bool ValidProperty(const UiNode& node, std::string_view name, const std::string& value)
		{
			if (!IsProperty(name)) return false;
			if (name == "visible" || name == "enabled" || name == "disabled")
				return value == "true" || value == "false" || value == "0" || value == "1";
			const auto* type = UiNodeRegistry::Find(node.Type);
			if (!type || !UiNodeRegistry::DeclaresProperty(*type, name)) return false;
			if (name == "value" && type->Type == "Slider")
			{
				const auto parse = [](const std::string& text, float& value) {
					char* end = nullptr;
					value = std::strtof(text.c_str(), &end);
					return end != text.c_str() && !*end && std::isfinite(value);
				};
				float min = 0, max = 1, supplied = 0;
				const auto* lo = node.FindProp("min");
				const auto* hi = node.FindProp("max");
				return (!lo || parse(lo->Value, min)) && (!hi || parse(hi->Value, max)) &&
					parse(value, supplied) && supplied >= min && supplied <= max;
			}
			if (name == "color" || name == "bg" || name == "border" || name == "fillColor" ||
				name == "tint" || (name == "text" && type->Type == "Button"))
			{
				Wui::WuiColor color;
				return Wui::ParseComponentColor(value, color);
			}
			if (name == "sprite") return value.find_first_of("/\\:") == std::string::npos && value != "..";
			return UiNodeRegistry::ValidatePropertyValue(node.Type, name, value);
		}

		bool TimelineStep(const std::vector<std::string>& step, UiTimelineControl& out)
		{
			if (step.size() < 2 || step[1].empty()) return false;
			out = { step[0], step[1], 0 };
			if (step[0] == "play" || step[0] == "stop" || step[0] == "reverse") return step.size() == 2;
			if (step[0] != "seek" || step.size() != 3) return false;
			const auto& text = step[2];
			const auto end = text.data() + text.size();
			const auto parsed = std::from_chars(text.data(), end, out.TimeMs);
			return parsed.ec == std::errc() && parsed.ptr == end && std::isfinite(out.TimeMs) &&
				out.TimeMs >= 0 && out.TimeMs <= 3600000;
		}

		bool ValidStep(const std::vector<std::string>& step)
		{
			if (step.empty()) return false;
			const auto& kind = step.front();
			if (kind == "back" || kind == "close") return step.size() == 1;
			if (step.size() < 2 || step[1].empty()) return false;
			if (kind == "open") return step.size() == 2 &&
				ResolveUiEntry(step[1], {}).Mode == UiEntryMode::Document;
			if (kind == "request") return (step.size() == 2 || step.size() == 3) && IsRequest(step[1]);
			if (kind == "set") return step.size() == 4 && IsProperty(step[2]);
			if (kind == "call") return step.size() == 2;
			UiTimelineControl control;
			return TimelineStep(step, control);
		}

		bool LoadModule(const fs::path& root, const std::string& path, const UiBehaviorLoader& loader,
			std::string& bytes, std::string& error)
		{
			if (!IsUiBehaviorPath(path)) return Fail(error, "UI script must be a .luau module inside scripts/ui");
			const auto logical = fs::u8path(path);
			const auto file = root / logical;
			if (!UiPackageOnly())
			{
				std::error_code ec;
				const auto base = fs::weakly_canonical(root, ec);
				if (ec) return Fail(error, path + ": content root unavailable");
				const auto resolved = fs::weakly_canonical(file, ec);
				if (ec || !IsUiBehaviorPath(resolved.lexically_relative(base).generic_u8string()))
					return Fail(error, path + ": UI behavior escapes scripts/ui");
			}
			if (loader)
			{
				if (loader(logical, bytes, error)) return true;
				if (error.empty()) error = path + ": script draft unavailable";
				return false;
			}
			std::vector<uint8_t> data;
			if (!ReadUiBytes(file, data)) return Fail(error, path + ": UI script unavailable");
			bytes.assign(data.begin(), data.end());
			return true;
		}

	}

	bool IsUiBehaviorPath(std::string_view path)
	{
		if (path.size() <= 16 || path.size() > 512 || path.substr(0, 11) != "scripts/ui/" ||
			path.substr(path.size() - 5) != ".luau" || path.find_first_of("\\:*?\"<>|") != std::string_view::npos ||
			path.find("//") != std::string_view::npos ||
			std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 32; })) return false;
		try
		{
			const auto logical = fs::u8path(path.begin(), path.end());
			if (IsUiLayoutModule(logical) || logical.extension() != ".luau") return false;
			for (const auto& part : logical)
			{
				const auto name = part.u8string();
				if (name.empty() || name.front() == '.' || name.back() == '.' || name.back() == ' ') return false;
			}
			return true;
		}
		catch (const std::exception&) { return false; }
	}

	bool DecodeUiSteps(std::string_view command, UiBehaviorSteps& out, std::string& error)
	{
		error.clear();
		if (command.substr(0, kUiStepsPrefix.size()) != kUiStepsPrefix || command.size() > 32 * 1024)
			return Fail(error, "expected ui.steps: followed by an action list up to 32 KiB");
		try
		{
			const auto sequence = YAML::Load(std::string(command.substr(kUiStepsPrefix.size())));
			if (!sequence.IsSequence() || sequence.size() < 1 || sequence.size() > kMaxSteps)
				return Fail(error, "an interaction needs 1 to 32 ordered steps");
			UiBehaviorSteps candidate;
			for (const auto& row : sequence)
			{
				if (!row.IsSequence() || !row.size() || row.size() > 4)
					return Fail(error, "each UI step must be an array of 1 to 4 strings");
				auto& step = candidate.emplace_back();
				for (const auto& part : row)
				{
					if (!part.IsScalar() || part.Scalar().size() > 4096 || part.Scalar().find('\0') != std::string::npos)
						return Fail(error, "expected a scalar UI step argument");
					step.push_back(part.Scalar());
				}
			}
			out = std::move(candidate);
			return true;
		}
		catch (const YAML::Exception&) { return Fail(error, "invalid ui.steps action list"); }
	}

	std::string EncodeUiSteps(const UiBehaviorSteps& steps)
	{
		YAML::Emitter text;
		text << YAML::Flow << YAML::BeginSeq;
		for (const auto& row : steps)
		{
			text << YAML::Flow << YAML::BeginSeq;
			for (const auto& part : row) text << YAML::DoubleQuoted << part;
			text << YAML::EndSeq;
		}
		text << YAML::EndSeq;
		return std::string(kUiStepsPrefix) + text.c_str();
	}

	struct UiBehavior::Impl
	{
		struct Module
		{
			UiScriptVm Vm;
			std::string Source;
		};
		struct Action
		{
			std::string ModulePath;
			UiBehaviorSteps Steps;
		};
		struct Timer
		{
			double Remaining;
			std::string Path;
			std::string Handler;
			UiInputCommand Origin;
		};

		fs::path Root;
		std::map<std::string, Module> Modules;
		std::map<std::pair<std::string, std::string>, Action> Actions;
		// Trigger identity includes the component instance path after expansion.
		// Two instances using the same module cannot overwrite one another's keys.
		std::map<std::pair<std::string, std::string>, std::string> State;
		std::vector<Timer> Timers;

		bool Execute(const UiScreen& screen, UiFrameState& frame, const UiInputCommand& event, const Action& action,
			UiCommandQueue& commands, std::string& error)
		{
			UiPropertyOverrideTable writes;
			decltype(State) changes;
			size_t addedKeys = 0;
			std::vector<UiInputCommand> output;
			std::vector<Timer> timers;
			std::vector<UiTimelineControl> controls;
			const auto module = Modules.find(action.ModulePath);
			std::string handler;
			bool navigated = false;
			size_t operations = 0;
			const auto find = [&](std::string_view key) {
				const auto* node = FindUiNodeByKey(screen, key);
				return node ? node : screen.Find(key);
			};
			const auto get = [&](std::string_view key, std::string_view prop, std::string& result) {
				const auto* node = find(key);
				if (!node || !node->Source || !IsProperty(prop)) return false;
				if (const auto* value = writes.Find(node->Id, prop)) result = *value;
				else if (const auto* value = frame.ScriptOverrides.Find(node->Id, prop)) result = *value;
				else if (const auto* value = node->Source->FindProp(prop)) result = value->Value;
				else return false;
				return true;
			};
			const auto set = [&](std::string_view key, std::string_view prop, std::string value) {
				const auto* node = find(key);
				if (!node || !node->Source || ++operations > 128 || navigated || value.size() > 4096 ||
					!ValidProperty(*node->Source, prop, value))
					return false;
				writes.Set(node->Id, std::string(prop), std::move(value));
				return true;
			};
			const auto getState = [&](std::string_view key, std::string& value) {
				const auto name = std::make_pair(event.NodeKey, std::string(key));
				if (const auto it = changes.find(name); it != changes.end()) value = it->second;
				else if (const auto it = State.find(name); it != State.end()) value = it->second;
				else return false;
				return true;
			};
			const auto setState = [&](std::string_view key, std::string value) {
				if (navigated || ++operations > 128 || key.empty() || key.size() > 128) return false;
				const auto name = std::make_pair(event.NodeKey, std::string(key));
				if (!State.count(name) && !changes.count(name) && State.size() + ++addedKeys > 256) return false;
				changes[name] = std::move(value);
				return true;
			};
			const auto emit = [&](std::string command, std::string value) {
				auto& sent = output.emplace_back(event);
				sent.Command = std::move(command);
				sent.Value = std::move(value);
				sent.BehaviorPath = handler.empty() ? "" : action.ModulePath;
				sent.BehaviorFunction = handler;
			};
			const auto request = [&](std::string command, std::string value) {
				if (!IsRequest(command) || navigated || ++operations > 128 ||
					value.size() > 4096 ||
					std::any_of(output.begin(), output.end(), [&](const auto& sent) { return sent.Command == command; }))
					return false;
				emit(std::move(command), std::move(value));
				return true;
			};
			const auto navigate = [&](std::string command) {
				if (navigated || !UiCommandRouter::IsLocalCommand(command)) return false;
				if (command.rfind("ui.open:", 0) == 0 &&
					ResolveUiEntry(command.substr(8), {}).Mode != UiEntryMode::Document) return false;
				emit(std::move(command), {});
				navigated = true;
				return true;
			};
			const auto after = [&](double seconds, std::string function) {
				if (navigated || !std::isfinite(seconds) || seconds < 0 || seconds > 3600 ||
					Timers.size() + timers.size() >= kMaxTimers || module == Modules.end() ||
					!module->second.Vm.Exports(function)) return false;
				Timer timer { seconds, action.ModulePath, std::move(function), event };
				timer.Origin.Event = "Timer";
				timer.Origin.Value.clear();
				timer.Origin.Command.clear();
				timers.push_back(std::move(timer));
				return true;
			};
			const auto control = [&](UiTimelineControl value) {
				if (navigated || ++operations > 128 || !frame.Timeline.CanControl(value)) return false;
				controls.push_back(std::move(value));
				return true;
			};
			UiScriptContext context { event, get, set, getState, setState, request, navigate, after, control };
			for (const auto& step : action.Steps)
			{
				const auto& op = step[0];
				UiTimelineControl playback;
				if (navigated) return Fail(error, "navigation must be the final step");
				if (TimelineStep(step, playback))
				{
					if (!control(std::move(playback))) return Fail(error, "animation unavailable: " + step[1]);
				}
				else if (op == "set")
				{
					if (!set(step[1], step[2], step[3])) return Fail(error, "invalid UI property or target");
				}
				else if (op == "call")
				{
					handler = step[1];
					if (module == Modules.end() || !module->second.Vm.Invoke(handler, context, error)) return false;
					handler.clear();
				}
				else if (op == "request")
				{
					if (!request(step[1], step.size() > 2 ? step[2] : event.Value))
						return Fail(error, "invalid or duplicate game request");
				}
				else if (!navigate(op == "open" ? "ui.open:" + step[1] : "ui." + op))
					return Fail(error, "invalid UI navigation");
			}
			// Nothing above this point touches a live property, timer, or command sink.
			for (const auto& field : writes.Entries())
				frame.ScriptOverrides.Set(field.NodeId, field.Property, field.Value);
			for (auto& [key, value] : changes) State[key] = std::move(value);
			for (auto& timer : timers) Timers.push_back(std::move(timer));
			for (const auto& change : controls) frame.Timeline.Control(change);
			for (auto& sent : output) commands.Push(std::move(sent));
			return true;
		}
	};

	UiBehavior::UiBehavior() = default;
	UiBehavior::~UiBehavior() = default;

	bool UiBehavior::Prepare(const UiDocument& document, const fs::path& root,
		const UiBehaviorLoader& loader, std::string& error)
	{
		error.clear();
		auto candidate = std::make_unique<Impl>();
		candidate->Root = root;
		std::map<std::string, const UiNode*, std::less<>> targets;
		document.ForEachNode([&](const UiNode& node, const std::string&) {
			targets.emplace(node.Id, &node);
			if (!node.NodeKey.empty()) targets[node.NodeKey] = &node;
		});
		document.ForEachNode([&](const UiNode& node, const std::string& path) {
			if (!error.empty()) return;
			const auto* script = node.FindProp("uiScript");
			const auto modulePath = script ? script->Value : std::string();
			if (!modulePath.empty() && !candidate->Modules.count(modulePath))
			{
				if (candidate->Modules.size() >= 16) { error = "too many UI behavior modules"; return; }
				auto& module = candidate->Modules[modulePath];
				if (!LoadModule(root, modulePath, loader, module.Source, error) ||
					!module.Vm.Load(modulePath, module.Source, !loader && UiPackageOnly(), error))
				{
					if (error.empty()) error = path + ": failed to load UI script";
					return;
				}
			}
			for (const auto& decl : node.On)
			{
				if (decl.Command.rfind(kUiStepsPrefix, 0) != 0) continue;
				if (std::count_if(node.On.begin(), node.On.end(), [&](const auto& item) {
					return item.Event == decl.Event;
				}) != 1) { error = path + ": duplicate UI event " + decl.Event; return; }
				auto& action = candidate->Actions[{ node.Id, decl.Event }];
				action.ModulePath = modulePath;
				if (!DecodeUiSteps(decl.Command, action.Steps, error)) { error = path + ": " + error; return; }
				bool navigated = false;
				for (const auto& step : action.Steps)
				{
					if (navigated) { error = path + ": navigation must be the final step"; return; }
					if (!ValidStep(step)) { error = path + ": invalid UI step " + step.front(); return; }
					navigated = step[0] == "back" || step[0] == "open" || step[0] == "close";
					if (step.front() == "set")
					{
						const auto target = targets.find(step[1]);
						if (target == targets.end()) { error = path + ": unknown UI target " + step[1]; return; }
						if (!ValidProperty(*target->second, step[2], step[3]))
						{ error = path + ": invalid property or value for " + step[1] + "." + step[2]; return; }
					}
					if (step.front() == "call" && (modulePath.empty() ||
						!candidate->Modules.at(modulePath).Vm.Exports(step[1])))
					{ error = path + ": missing UI function " + step[1] + " in " + modulePath; return; }
				}
			}
		});
		if (!error.empty()) return false;
		m_Impl = std::move(candidate);
		return true;
	}

	bool UiBehavior::CheckDependencies(const UiBehaviorLoader& loader, std::string& error) const
	{
		if (!m_Impl) return true;
		for (const auto& [path, module] : m_Impl->Modules)
		{
			std::string source;
			if (!LoadModule(m_Impl->Root, path, loader, source, error)) return false;
			if (source != module.Source) return Fail(error, path + ": behavior changed. Restart simulation to apply");
		}
		return true;
	}

	UiBehaviorSnapshot UiBehavior::SaveState() const
	{
		UiBehaviorSnapshot snapshot;
		if (!m_Impl) return snapshot;
		snapshot.Values = m_Impl->State;
		for (const auto& [path, module] : m_Impl->Modules) snapshot.Modules[path] = module.Source;
		return snapshot;
	}

	bool UiBehavior::RestoreState(const UiBehaviorSnapshot& snapshot)
	{
		if (!m_Impl || snapshot.Modules.size() != m_Impl->Modules.size()) return false;
		for (const auto& [path, source] : snapshot.Modules)
		{
			const auto module = m_Impl->Modules.find(path);
			if (module == m_Impl->Modules.end() || module->second.Source != source) return false;
		}
		m_Impl->State = snapshot.Values;
		return true;
	}

	void UiBehavior::Advance(float seconds)
	{
		if (m_Impl)
			for (auto& timer : m_Impl->Timers) timer.Remaining -= seconds;
	}

	bool UiBehavior::HasTimers() const
	{
		return m_Impl && !m_Impl->Timers.empty();
	}

	void UiBehavior::Process(const UiScreen& screen, UiFrameState& frame, UiCommandQueue& commands, std::string& error)
	{
		if (!m_Impl || (m_Impl->Actions.empty() && m_Impl->Timers.empty())) return;
		auto input = commands.Commands();
		commands.Clear();
		const auto navigated = [&] {
			return !commands.Empty() && UiCommandRouter::IsLocalCommand(commands.Commands().back().Command);
		};
		const auto run = [&](const UiInputCommand& event, const Impl::Action& action) {
			if (frame.Instance != event.PageInstance) return;
			std::string diagnostic;
			if (!m_Impl->Execute(screen, frame, event, action, commands, diagnostic))
				error = event.NodeId + "/" + event.Event + ": " + diagnostic;
		};
		// Navigation ends the current input sample. Leave remaining timers on
		// the page and never execute a newly scheduled zero-delay timer inline.
		auto& timers = m_Impl->Timers;
		for (size_t i = 0, remaining = timers.size(); remaining; --remaining)
		{
			if (timers[i].Remaining > 0) { ++i; continue; }
			const auto timer = std::move(timers[i]);
			timers.erase(timers.begin() + i);
			run(timer.Origin, { timer.Path, { { "call", timer.Handler } } });
			if (navigated()) return;
		}
		for (auto& event : input)
		{
			if (event.PageInstance != frame.Instance) continue;
			const auto it = m_Impl->Actions.find({event.NodeId, event.Event});
			if (it != m_Impl->Actions.end()) run(event, it->second);
			else if (event.Command.rfind(kUiStepsPrefix, 0) != 0) commands.Push(std::move(event));
			if (navigated()) return;
		}
	}
}
