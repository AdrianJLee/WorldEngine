#include "World/Gameplay/Framework/GamepadBackend.h"
#include "World/Events/DeviceEvent.h"
#include "wldpch.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/InputRemap.h"

#include "World/Core/Log.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <fstream>
#include <string>
#include <tuple>

namespace World::Gameplay
{
	namespace
	{
		const char* DeviceName(InputDevice device)
		{
			switch (device)
			{
			case InputDevice::Mouse:   return "mouse";
			case InputDevice::Gamepad: return "gamepad";
			case InputDevice::Touch:   return "touch";
			default:                   return "key";
			}
		}

		InputDevice ParseDevice(const std::string& name)
		{
			if (name == "mouse") return InputDevice::Mouse;
			if (name == "gamepad") return InputDevice::Gamepad;
			if (name == "touch") return InputDevice::Touch;
			return InputDevice::Key;
		}

		int ParseGamepadAxisIndex(const std::string& axis)
		{
			if (axis == "LX") return 0;
			if (axis == "LY") return 1;
			if (axis == "RX") return 2;
			if (axis == "RY") return 3;
			if (axis == "LT") return 4;
			if (axis == "RT") return 5;
			return -1;
		}
	}

	
	namespace
	{
		InputModifier ParseModifier(const YAML::Node& node)
		{
			InputModifier m;
			std::string type = node["type"] ? node["type"].as<std::string>() : "deadzone";
			if (type == "deadzone")
			{
				m.Type = ModifierType::DeadZone;
				if (node["lower"]) m.LowerThreshold = node["lower"].as<float>();
				if (node["upper"]) m.UpperThreshold = node["upper"].as<float>();
				if (node["radial"]) m.Radial = node["radial"].as<bool>();
			}
			else if (type == "invert")
			{
				m.Type = ModifierType::Invert;
				if (node["x"]) m.InvertX = node["x"].as<bool>();
				if (node["y"]) m.InvertY = node["y"].as<bool>();
				if (node["z"]) m.InvertZ = node["z"].as<bool>();
			}
			else if (type == "scale")
			{
				m.Type = ModifierType::Scale;
				if (node["factor"]) m.Scalar = glm::vec3(node["factor"].as<float>());
			}
			else if (type == "response_curve")
			{
				m.Type = ModifierType::ResponseCurve;
				if (node["exponent"]) m.Exponent = node["exponent"].as<float>();
			}
			else if (type == "swizzle")
			{
				m.Type = ModifierType::Swizzle;
				if (node["order"] && node["order"].IsSequence() && node["order"].size() >= 2)
				{
					m.SwizzleOrder[0] = node["order"][0].as<int>();
					m.SwizzleOrder[1] = node["order"][1].as<int>();
					if (node["order"].size() >= 3) m.SwizzleOrder[2] = node["order"][2].as<int>();
				}
			}
			else if (type == "normalize")
			{
				m.Type = ModifierType::Normalize;
				if (node["max"]) m.MaxLength = node["max"].as<float>();
			}
			return m;
		}

		InputTrigger ParseTrigger(const YAML::Node& node)
		{
			InputTrigger t;
			std::string type = node["type"] ? node["type"].as<std::string>() : "pressed";
			if (type == "pressed") t.Type = TriggerType::Pressed;
			else if (type == "released") t.Type = TriggerType::Released;
			else if (type == "hold")
			{
				t.Type = TriggerType::Hold;
				if (node["duration"]) t.Duration = node["duration"].as<float>();
			}
			else if (type == "tap")
			{
				t.Type = TriggerType::Tap;
				if (node["duration"]) t.Duration = node["duration"].as<float>();
			}
			else if (type == "double_tap")
			{
				t.Type = TriggerType::DoubleTap;
				if (node["interval"]) t.Interval = node["interval"].as<float>();
				if (node["duration"]) t.Duration = node["duration"].as<float>();
			}
			else if (type == "pulse")
			{
				t.Type = TriggerType::Pulse;
				if (node["interval"]) t.Interval = node["interval"].as<float>();
			}
			else if (type == "chord")
			{
				t.Type = TriggerType::Chord;
				if (node["chord_action"]) t.ChordAction = StringPool::Get().InternName(node["chord_action"].as<std::string>());
			}
			if (node["threshold"]) t.ActuationThreshold = node["threshold"].as<float>();
			return t;
		}
	}

	bool InputMap::Load(const std::filesystem::path& path, InputMap* out, std::string* error)
	{
		if (!out)
			return false;
		std::ifstream input(path, std::ios::binary);
		if (!input)
		{
			if (error) *error = "input map not found: " + path.string();
			return false;
		}
		std::ostringstream contents;
		contents << input.rdbuf();
		if (input.bad()) { if (error) *error = "cannot read input map"; return false; }
		return Decode(contents.str(), out, error, path);
	}

	bool InputMap::Decode(const std::string& bytes, InputMap* out, std::string* error, const std::filesystem::path& path)
	{
		if (!out) return false;
		try
		{
			const YAML::Node root = YAML::Load(bytes);
			if (!root.IsMap() || (!root["actions"] && !root["axes"] && !root["contexts"]))
				throw std::runtime_error("expected actions, axes or contexts");
			InputMap parsed;

			if (root["actions"])
			{
				for (const YAML::Node& entry : root["actions"])
				{
					InputAction action;
					if (entry["name"]) action.Name = entry["name"].as<std::string>();
					if (action.Name.empty())
					{
						if (error) *error = "input action requires a name: " + path.string();
						return false;
					}
					action.Id = StringPool::Get().InternName(action.Name);
					if (entry["type"])
					{
						std::string typeStr = entry["type"].as<std::string>();
						if (typeStr == "axis1d" || typeStr == "1") action.ValueType = InputActionValueType::Axis1D;
						else if (typeStr == "axis2d" || typeStr == "2") action.ValueType = InputActionValueType::Axis2D;
						else if (typeStr == "axis3d" || typeStr == "3") action.ValueType = InputActionValueType::Axis3D;
						else if (typeStr == "button" || typeStr == "0") action.ValueType = InputActionValueType::Button;
						else throw std::runtime_error("invalid input action type '" + typeStr + "' for " + action.Name);
					}
					for (const YAML::Node& binding : entry["bindings"])
					{
						InputBinding parsedBinding;
						if (binding["device"]) parsedBinding.Device = ParseDevice(binding["device"].as<std::string>());
						if (binding["code"]) parsedBinding.Code = binding["code"].as<int>();
						if (binding["slot"]) parsedBinding.DeviceIndex = static_cast<uint8_t>(binding["slot"].as<int>());
						action.Bindings.push_back(parsedBinding);
					}
					parsed.m_Actions.push_back(std::move(action));
				}
			}

			if (root["axes"])
			{
				for (const YAML::Node& entry : root["axes"])
				{
					InputAxis axis;
					if (entry["name"]) axis.Name = entry["name"].as<std::string>();
					if (entry["positive"]) axis.PositiveAction = entry["positive"].as<std::string>();
					if (entry["negative"]) axis.NegativeAction = entry["negative"].as<std::string>();
					if (entry["gamepad"]) axis.GamepadAxis = entry["gamepad"].as<std::string>();
					axis.HasCustomDeadZone = static_cast<bool>(entry["deadzone"]);
					if (axis.HasCustomDeadZone) axis.DeadZone = entry["deadzone"].as<float>();
					if (axis.Name.empty())
					{
						if (error) *error = "input axis requires a name: " + path.string();
						return false;
					}
					axis.Id = StringPool::Get().InternName(axis.Name);
					if (!axis.PositiveAction.empty())
						axis.PositiveActionId = StringPool::Get().InternName(axis.PositiveAction);
					if (!axis.NegativeAction.empty())
						axis.NegativeActionId = StringPool::Get().InternName(axis.NegativeAction);

					parsed.m_Axes.push_back(std::move(axis));
				}
			}

			if (root["contexts"])
			{
				for (const YAML::Node& ctxNode : root["contexts"])
				{
					std::string ctxName = ctxNode["name"] ? ctxNode["name"].as<std::string>() : "Default";
					int32_t priority = ctxNode["priority"] ? ctxNode["priority"].as<int32_t>() : 0;
					bool consume = ctxNode["consume"] ? ctxNode["consume"].as<bool>() : true;
					const bool autoPush = ctxNode["default"] ? ctxNode["default"].as<bool>() : false;

					InputMappingContext ctx(ctxName, priority, consume);
					ctx.SetAutoPush(autoPush);
					if (ctxNode["mappings"])
					{
						for (const YAML::Node& mNode : ctxNode["mappings"])
						{
							ActionBindingConfig config;
							if (mNode["action"]) config.ActionName = mNode["action"].as<std::string>();
							config.Action = StringPool::Get().InternName(config.ActionName);

							if (mNode["binding"])
							{
								const auto& bNode = mNode["binding"];
								if (bNode["device"]) config.Binding.Device = ParseDevice(bNode["device"].as<std::string>());
								if (bNode["code"]) config.Binding.Code = bNode["code"].as<int>();
								if (bNode["slot"]) config.Binding.DeviceIndex = static_cast<uint8_t>(bNode["slot"].as<int>());
							}

							if (mNode["modifiers"])
							{
								for (const YAML::Node& modNode : mNode["modifiers"])
									config.Modifiers.push_back(ParseModifier(modNode));
							}

							if (mNode["triggers"])
							{
								for (const YAML::Node& trigNode : mNode["triggers"])
									config.Triggers.push_back(ParseTrigger(trigNode));
							}

							ctx.AddMapping(std::move(config));
						}
					}
					parsed.m_Contexts.push_back(std::move(ctx));
				}
			}

			parsed.RebuildIndices();

			if (Log::GetCoreLogger())
			{
				if (parsed.m_Actions.empty())
					WLD_CORE_WARN("[input] '{0}' declares no action: every Input.* query returns false/0",
						path.string());
				for (const InputAction& action : parsed.m_Actions)
				{
					if (!action.Bindings.empty())
						continue;
					bool mappedSomewhere = false;
					for (const InputMappingContext& context : parsed.m_Contexts)
						if (!context.FindMappings(action.Id).empty())
						{
							mappedSomewhere = true;
							break;
						}
					if (!mappedSomewhere)
						WLD_CORE_WARN("[input] action '{0}' is declared but never bound "
							"(no bindings and no context mapping): it can never be triggered",
							action.Name);
				}
				for (const InputMappingContext& context : parsed.m_Contexts)
				{
					std::vector<std::tuple<int, int, uint32_t>> seen;
					for (const ActionBindingConfig& mapping : context.GetMappings())
					{
						if (mapping.ActionName.empty() || !parsed.FindAction(mapping.Action))
							WLD_CORE_WARN("[input] context '{0}' maps unknown action '{1}' "
								"(no such entry under actions:)", context.GetName(), mapping.ActionName);
						const std::tuple<int, int, uint32_t> key{ static_cast<int>(mapping.Binding.Device),
							mapping.Binding.Code, mapping.Action.Value };
						if (std::find(seen.begin(), seen.end(), key) != seen.end())
							WLD_CORE_WARN("[input] context '{0}' binds action '{1}' to ({2}, {3}) more than once "
								"(redundant mapping)", context.GetName(), mapping.ActionName,
								DeviceName(mapping.Binding.Device), mapping.Binding.Code);
						else
							seen.push_back(key);
					}
				}
			}

			*out = std::move(parsed);
			if (error) error->clear();
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error) *error = std::string("input map parse failed: ") + exception.what();
			return false;
		}
	}

	namespace
	{
		const char* TriggerTypeName(TriggerType type)
		{
			switch (type)
			{
			case TriggerType::Pressed: return "pressed";
			case TriggerType::Released: return "released";
			case TriggerType::Hold: return "hold";
			case TriggerType::Tap: return "tap";
			case TriggerType::DoubleTap: return "double_tap";
			case TriggerType::Pulse: return "pulse";
			case TriggerType::Chord: return "chord";
			}
			return "pressed";
		}

		const char* ModifierTypeName(ModifierType type)
		{
			switch (type)
			{
			case ModifierType::DeadZone: return "deadzone";
			case ModifierType::Invert: return "invert";
			case ModifierType::Scale: return "scale";
			case ModifierType::ResponseCurve: return "response_curve";
			case ModifierType::Swizzle: return "swizzle";
			case ModifierType::Normalize: return "normalize";
			}
			return "deadzone";
		}

		void WriteTrigger(YAML::Emitter& out, const InputTrigger& trigger)
		{
			out << YAML::BeginMap;
			out << YAML::Key << "type" << YAML::Value << TriggerTypeName(trigger.Type);
			switch (trigger.Type)
			{
			case TriggerType::Hold:
			case TriggerType::Tap:
				out << YAML::Key << "duration" << YAML::Value << trigger.Duration;
				break;
			case TriggerType::DoubleTap:
				out << YAML::Key << "interval" << YAML::Value << trigger.Interval;
				out << YAML::Key << "duration" << YAML::Value << trigger.Duration;
				break;
			case TriggerType::Pulse:
				out << YAML::Key << "interval" << YAML::Value << trigger.Interval;
				break;
			case TriggerType::Chord:
				if (trigger.ChordAction.IsValid())
					out << YAML::Key << "chord_action" << YAML::Value
						<< StringPool::Get().NameOf(trigger.ChordAction);
				break;
			default:
				break;
			}
			if (trigger.ActuationThreshold != 0.5f)
				out << YAML::Key << "threshold" << YAML::Value << trigger.ActuationThreshold;
			out << YAML::EndMap;
		}

		void WriteModifier(YAML::Emitter& out, const InputModifier& modifier)
		{
			out << YAML::BeginMap;
			out << YAML::Key << "type" << YAML::Value << ModifierTypeName(modifier.Type);
			switch (modifier.Type)
			{
			case ModifierType::DeadZone:
				out << YAML::Key << "lower" << YAML::Value << modifier.LowerThreshold;
				out << YAML::Key << "upper" << YAML::Value << modifier.UpperThreshold;
				out << YAML::Key << "radial" << YAML::Value << modifier.Radial;
				break;
			case ModifierType::Invert:
				out << YAML::Key << "x" << YAML::Value << modifier.InvertX;
				out << YAML::Key << "y" << YAML::Value << modifier.InvertY;
				out << YAML::Key << "z" << YAML::Value << modifier.InvertZ;
				break;
			case ModifierType::Scale:
				out << YAML::Key << "factor" << YAML::Value << modifier.Scalar.x;
				break;
			case ModifierType::ResponseCurve:
				out << YAML::Key << "exponent" << YAML::Value << modifier.Exponent;
				break;
			case ModifierType::Swizzle:
				out << YAML::Key << "order" << YAML::Value << YAML::Flow << YAML::BeginSeq
					<< modifier.SwizzleOrder[0] << modifier.SwizzleOrder[1] << modifier.SwizzleOrder[2]
					<< YAML::EndSeq << YAML::Block;
				break;
			case ModifierType::Normalize:
				out << YAML::Key << "max" << YAML::Value << modifier.MaxLength;
				break;
			}
			out << YAML::EndMap;
		}
	}

	bool InputMap::Encode(const InputMap& map, std::string& bytes, std::string* error)
	{
		try
		{
			YAML::Emitter out;
			out << YAML::BeginMap;
			out << YAML::Key << "version" << YAML::Value << 2;

			out << YAML::Key << "actions" << YAML::Value << YAML::BeginSeq;
			for (const InputAction& action : map.Actions())
			{
				out << YAML::BeginMap;
				out << YAML::Key << "name" << YAML::Value << action.Name;
				static constexpr const char* types[] = { "button", "axis1d", "axis2d", "axis3d" };
				const auto type = static_cast<size_t>(action.ValueType);
				if (type >= std::size(types)) throw std::runtime_error("invalid input action type for " + action.Name);
				out << YAML::Key << "type" << YAML::Value << types[type];
				out << YAML::Key << "bindings" << YAML::Value << YAML::BeginSeq;
				for (const InputBinding& binding : action.Bindings)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "device" << YAML::Value << DeviceName(binding.Device);
					out << YAML::Key << "code" << YAML::Value << binding.Code;
					if (binding.DeviceIndex > 0)
						out << YAML::Key << "slot" << YAML::Value << static_cast<int>(binding.DeviceIndex);
					out << YAML::EndMap;
				}
				out << YAML::EndSeq << YAML::EndMap;
			}
			out << YAML::EndSeq;

			out << YAML::Key << "axes" << YAML::Value << YAML::BeginSeq;
			for (const InputAxis& axis : map.Axes())
			{
				out << YAML::BeginMap;
				out << YAML::Key << "name" << YAML::Value << axis.Name;
				out << YAML::Key << "positive" << YAML::Value << axis.PositiveAction;
				out << YAML::Key << "negative" << YAML::Value << axis.NegativeAction;
				out << YAML::Key << "gamepad" << YAML::Value << axis.GamepadAxis;
				if (axis.HasCustomDeadZone)
					out << YAML::Key << "deadzone" << YAML::Value << axis.DeadZone;
				out << YAML::EndMap;
			}
			out << YAML::EndSeq;

			if (!map.Contexts().empty())
			{
				out << YAML::Key << "contexts" << YAML::Value << YAML::BeginSeq;
				for (const auto& ctx : map.Contexts())
				{
					out << YAML::BeginMap;
					out << YAML::Key << "name" << YAML::Value << ctx.GetName();
					out << YAML::Key << "priority" << YAML::Value << ctx.GetPriority();
					out << YAML::Key << "consume" << YAML::Value << ctx.ConsumesInput();
					out << YAML::Key << "default" << YAML::Value << ctx.IsAutoPush();

					out << YAML::Key << "mappings" << YAML::Value << YAML::BeginSeq;
					for (const auto& m : ctx.GetMappings())
					{
						out << YAML::BeginMap;
						out << YAML::Key << "action" << YAML::Value << m.ActionName;
						out << YAML::Key << "binding" << YAML::Value << YAML::BeginMap;
						out << YAML::Key << "device" << YAML::Value << DeviceName(m.Binding.Device);
						out << YAML::Key << "code" << YAML::Value << m.Binding.Code;
						if (m.Binding.DeviceIndex > 0)
							out << YAML::Key << "slot" << YAML::Value << static_cast<int>(m.Binding.DeviceIndex);
						out << YAML::EndMap;
						if (!m.Modifiers.empty())
						{
							out << YAML::Key << "modifiers" << YAML::Value << YAML::BeginSeq;
							for (const InputModifier& modifier : m.Modifiers)
								WriteModifier(out, modifier);
							out << YAML::EndSeq;
						}
						if (!m.Triggers.empty())
						{
							out << YAML::Key << "triggers" << YAML::Value << YAML::BeginSeq;
							for (const InputTrigger& trigger : m.Triggers)
								WriteTrigger(out, trigger);
							out << YAML::EndSeq;
						}
						out << YAML::EndMap;
					}
					out << YAML::EndSeq;
					out << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}

			out << YAML::EndMap;

			if (!out.good()) throw std::runtime_error(out.GetLastError());
			bytes = out.c_str();
			if (error) error->clear();
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error) *error = std::string("input map write failed: ") + exception.what();
			return false;
		}
	}

	bool InputMap::Save(const std::filesystem::path& path, const InputMap& map, std::string* error)
	{
		return SaveChecked(path, map, {}, error);
	}

	bool InputMap::SaveChecked(const std::filesystem::path& path, const InputMap& map,
		const std::function<bool(std::string&)>& beforeReplace, std::string* error)
	{
		std::string bytes;
		if (!Encode(map, bytes, error)) return false;
		std::error_code ec;
		if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
		if (ec) { if (error) *error = ec.message(); return false; }
		auto temp = path;
		temp += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
		std::ofstream file(temp, std::ios::binary | std::ios::trunc);
		file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		file.close();
		InputMap check;
		std::string verified;
		if (file && Load(temp, &check, error) && Encode(check, verified, error) && verified == bytes)
		{
			std::string conflict;
			if (beforeReplace && !beforeReplace(conflict))
			{
				std::filesystem::remove(temp, ec);
				if (error) *error = conflict.empty() ? "input map destination changed" : std::move(conflict);
				return false;
			}
			std::filesystem::rename(temp, path, ec);
			if (!ec) return true;
		}
		if (error && (ec || error->empty()))
			*error = ec ? ec.message() : "input map failed write or round-trip verification: " + path.u8string();
		std::filesystem::remove(temp, ec);
		return false;
	}

	void InputMap::RebuildIndices() const
	{
		m_ActionIdToIndex.clear();
		m_ActionNameToIndex.clear();
		for (std::size_t i = 0; i < m_Actions.size(); ++i)
		{
			InputAction& action = m_Actions[i];
			if (!action.Id.IsValid() && !action.Name.empty())
				action.Id = StringPool::Get().InternName(action.Name);
			if (action.Id.IsValid())
				m_ActionIdToIndex[action.Id.Value] = i;
			if (!action.Name.empty())
				m_ActionNameToIndex[action.Name] = i;
		}

		m_AxisIdToIndex.clear();
		m_AxisNameToIndex.clear();
		for (std::size_t i = 0; i < m_Axes.size(); ++i)
		{
			InputAxis& axis = m_Axes[i];
			if (!axis.Id.IsValid() && !axis.Name.empty())
				axis.Id = StringPool::Get().InternName(axis.Name);
			if (!axis.PositiveActionId.IsValid() && !axis.PositiveAction.empty())
				axis.PositiveActionId = StringPool::Get().InternName(axis.PositiveAction);
			if (!axis.NegativeActionId.IsValid() && !axis.NegativeAction.empty())
				axis.NegativeActionId = StringPool::Get().InternName(axis.NegativeAction);

			if (axis.Id.IsValid())
				m_AxisIdToIndex[axis.Id.Value] = i;
			if (!axis.Name.empty())
				m_AxisNameToIndex[axis.Name] = i;
		}

		m_IndicesDirty = false;
	}

	const InputAction* InputMap::FindAction(NameId id) const
	{
		EnsureIndices();
		const auto it = m_ActionIdToIndex.find(id.Value);
		return it != m_ActionIdToIndex.end() ? &m_Actions[it->second] : nullptr;
	}

	const InputAction* InputMap::FindAction(const std::string& name) const
	{
		EnsureIndices();
		const auto it = m_ActionNameToIndex.find(name);
		return it != m_ActionNameToIndex.end() ? &m_Actions[it->second] : nullptr;
	}

	const InputAxis* InputMap::FindAxis(NameId id) const
	{
		EnsureIndices();
		const auto it = m_AxisIdToIndex.find(id.Value);
		return it != m_AxisIdToIndex.end() ? &m_Axes[it->second] : nullptr;
	}

	const InputAxis* InputMap::FindAxis(const std::string& name) const
	{
		EnsureIndices();
		const auto it = m_AxisNameToIndex.find(name);
		return it != m_AxisNameToIndex.end() ? &m_Axes[it->second] : nullptr;
	}

	// ---- InputSnapshot ----

	bool InputSnapshot::IsDown(NameId action) const
	{
		const auto it = DownById.find(action.Value);
		return it != DownById.end() && it->second;
	}

	bool InputSnapshot::IsDown(const std::string& action) const
	{
		const auto it = Down.find(action);
		return it != Down.end() && it->second;
	}

	bool InputSnapshot::WasPressed(NameId action) const
	{
		const auto it = PressedById.find(action.Value);
		return it != PressedById.end() && it->second;
	}

	bool InputSnapshot::WasPressed(const std::string& action) const
	{
		const auto it = Pressed.find(action);
		return it != Pressed.end() && it->second;
	}

	bool InputSnapshot::WasReleased(NameId action) const
	{
		const auto it = ReleasedById.find(action.Value);
		return it != ReleasedById.end() && it->second;
	}

	bool InputSnapshot::WasReleased(const std::string& action) const
	{
		const auto it = Released.find(action);
		return it != Released.end() && it->second;
	}

	float InputSnapshot::GetAxis(NameId axis) const
	{
		const auto it = AxesById.find(axis.Value);
		return it != AxesById.end() ? it->second : 0.0f;
	}

	float InputSnapshot::GetAxis(const std::string& axis) const
	{
		const auto it = Axes.find(axis);
		return it != Axes.end() ? it->second : 0.0f;
	}

	// ---- InputService ----

	InputService::InputService()
		: m_InputSource(std::make_shared<DeviceInputSource>())
	{
	}

	void InputService::SetMouseSensitivity(float sensitivity)
	{
		m_MouseSensitivity = std::isfinite(sensitivity) ? std::clamp(sensitivity, 0.05f, 10.0f) : 1.0f;
	}

	void InputService::SetDefaultDeadZone(float deadZone)
	{
		m_DefaultDeadZone = std::isfinite(deadZone) ? std::clamp(deadZone, 0.0f, 0.9f) : 0.15f;
		InvalidateResolve();
	}

	void InputService::SetGamepadEnabled(bool enabled)
	{
		m_GamepadEnabled = enabled;
		if (!enabled)
		{
			for (uint32_t slot = 0; slot < 4; ++slot)
				m_PrevGamepadConnected[slot] = false;
			for (PlayerState& p : m_Players)
			{
				for (uint32_t slot = 0; slot < 4; ++slot)
				{
					p.Current.GamepadConnected[slot] = false;
					p.Current.GamepadButtons[slot] = 0;
					for (int a = 0; a < 6; ++a)
						p.Current.GamepadAxes[slot][a] = 0.0f;
				}
			}
			InvalidateResolve();
		}
	}

	void InputService::SetInputSource(std::shared_ptr<IInputSource> source)
	{
		m_InputSource = source ? std::move(source) : std::make_shared<DeviceInputSource>();
		InvalidateResolve();
	}

	void InputService::Poll(float dt, bool pointerCaptured)
	{
		if (m_Players.empty())
			SetPlayerCount(1);

		for (PlayerState& player : m_Players)
		{
			player.Current.MouseDelta = glm::vec2(0.0f);
			player.Current.ScrollDelta = glm::vec2(0.0f);
		}

		if (m_InputSource)
		{
			if (auto* dev = dynamic_cast<DeviceInputSource*>(m_InputSource.get()))
			{
				dev->SetPointerCaptured(pointerCaptured);
			}
			m_InputSource->Poll(0, m_Players[0].Current, dt);
			InvalidateResolve();
		}
		if (pointerCaptured && !m_Players.empty())
		{
			m_Players[0].Current.MouseButtons = 0;
			m_Players[0].Current.ScrollDelta = glm::vec2(0.0f);
			InvalidateResolve();
		}
		PollDevices();
		UpdateVibration(dt);
	}

	InputFrame InputService::CaptureFrame(uint32_t player, uint32_t frameIndex) const
	{
		InputFrame frame;
		frame.FrameIndex = frameIndex;
		frame.PlayerIndex = player;

		const auto& actions = m_Map.Actions();
		const std::size_t actionCount = std::min(actions.size(), std::size_t(64));
		for (std::size_t i = 0; i < actionCount; ++i)
		{
			if (ActionDown(actions[i].Id, player))
				frame.ActionButtons |= (1ULL << i);
		}

		const auto& axes = m_Map.Axes();
		const std::size_t axisCount = std::min(axes.size(), std::size_t(16));
		for (std::size_t i = 0; i < axisCount; ++i)
		{
			const float val = Axis(axes[i].Id, player);
			frame.QuantizedAxes[i] = static_cast<int16_t>(std::clamp(val, -1.0f, 1.0f) * 32767.0f);
		}

		const PlayerState* pState = GetPlayer(player);
		if (pState)
		{
			frame.MouseX = static_cast<int16_t>(pState->Current.MousePosition.x);
			frame.MouseY = static_cast<int16_t>(pState->Current.MousePosition.y);
			frame.MouseDeltaX = static_cast<int16_t>(pState->Current.MouseDelta.x);
			frame.MouseDeltaY = static_cast<int16_t>(pState->Current.MouseDelta.y);
			frame.ScrollX = static_cast<int16_t>(pState->Current.ScrollDelta.x);
			frame.ScrollY = static_cast<int16_t>(pState->Current.ScrollDelta.y);
		}
		return frame;
	}

	void InputService::ApplyFrame(const InputFrame& frame)
	{
		PlayerState* pState = GetOrCreatePlayer(frame.PlayerIndex);
		if (!pState)
			return;

		pState->Injected.clear();
		const auto& actions = m_Map.Actions();
		const std::size_t actionCount = std::min(actions.size(), std::size_t(64));
		for (std::size_t i = 0; i < actionCount; ++i)
		{
			if ((frame.ActionButtons & (1ULL << i)) != 0)
			{
				ActionInjection inj;
				inj.Value = 1.0f;
				inj.RemainingFrames = 1;
				inj.Fresh = true;
				pState->Injected[actions[i].Id.Value] = inj;
			}
		}

		pState->Current.MousePosition.x = static_cast<float>(frame.MouseX);
		pState->Current.MousePosition.y = static_cast<float>(frame.MouseY);
		pState->Current.MouseDelta.x = static_cast<float>(frame.MouseDeltaX);
		pState->Current.MouseDelta.y = static_cast<float>(frame.MouseDeltaY);
		pState->Current.ScrollDelta.x = static_cast<float>(frame.ScrollX);
		pState->Current.ScrollDelta.y = static_cast<float>(frame.ScrollY);
		InvalidateResolve();
	}

	void InputService::SetMap(InputMap map)
	{
		m_Map = std::move(map);
		m_Map.RebuildIndices();

		m_ContextStack.clear();
		for (const InputMappingContext& context : m_Map.Contexts())
			if (context.IsAutoPush())
				PushContext(context, context.GetPriority());

		InvalidateResolve();
		for (PlayerState& player : m_Players)
		{
			player.Resolved.clear();
			player.PrevDown.clear();
			player.PrevTriggered.clear();
			player.TriggerStates.clear();
			player.ResolvedEpoch = ~0ull;
		}
	}

	void InputService::SetPlayerCount(uint32_t count)
	{
		InvalidateResolve();
		m_Players.resize(count);
	}

	void InputService::Clear()
	{
		InvalidateResolve();
		m_Players.clear();
		m_Snapshot = {};
		m_EndFrameCount = 0;
	}

	InputService::PlayerState* InputService::GetOrCreatePlayer(uint32_t player)
	{
		if (player >= m_Players.size())
			m_Players.resize(player + 1);
		return &m_Players[player];
	}

	const InputService::PlayerState* InputService::GetPlayer(uint32_t player) const
	{
		return player < m_Players.size() ? &m_Players[player] : nullptr;
	}

	const RawInputState* InputService::GetRawState(uint32_t player) const
	{
		const PlayerState* state = GetPlayer(player);
		return state ? &state->Current : nullptr;
	}

	void InputService::SetKeyState(uint32_t player, InputDevice device, int code, bool down)
	{
		InvalidateResolve();
		PlayerState* state = GetOrCreatePlayer(player);
		if (device == InputDevice::Key)
		{
			state->Current.SetKey(code, down);
		}
		else if (device == InputDevice::Mouse)
		{
			state->Current.SetMouseButton(code, down);
		}
		else if (device == InputDevice::Gamepad)
		{
			state->Current.SetGamepadButton(0, code, down);
		}
	}

	void InputService::SetGamepadAxis(uint32_t player, const std::string& axis, float value)
	{
		InvalidateResolve();
		PlayerState* state = GetOrCreatePlayer(player);
		state->NamedGamepadAxes[axis] = value;
		const int index = ParseGamepadAxisIndex(axis);
		if (index >= 0)
			state->Current.SetGamepadAxis(0, index, value);
	}

	void InputService::SetGamepadAxis(uint32_t player, uint32_t axisIndex, float value)
	{
		InvalidateResolve();
		PlayerState* state = GetOrCreatePlayer(player);
		if (axisIndex < 6)
			state->Current.SetGamepadAxis(0, static_cast<int>(axisIndex), value);
	}

	void InputService::EndFrame()
	{
		for (PlayerState& player : m_Players)
		{
			player.Previous = player.Current;
			const std::size_t count = player.Resolved.size();
			for (std::size_t slot = 0; slot < count; ++slot)
			{
				player.PrevDown[slot] = player.Resolved[slot].Down ? 1u : 0u;
				player.PrevTriggered[slot] = player.Resolved[slot].Triggered ? 1u : 0u;
			}
			for (auto it = player.Injected.begin(); it != player.Injected.end();)
			{
				if (!it->second.Observed)
				{
					++it;
				}
				else
				{
					it->second.Fresh = false;
					if (--it->second.RemainingFrames == 0)
						it = player.Injected.erase(it);
					else
						++it;
				}
			}
		}
		InvalidateResolve();
		m_EndFrameCount++;
	}

	void InputService::BuildSnapshot(uint32_t player)
	{
		m_Snapshot = {};
		for (const InputAction& action : m_Map.Actions())
		{
			const bool down = ActionDown(action.Id, player);
			const bool pressed = ActionPressed(action.Id, player);
			const bool released = ActionReleased(action.Id, player);

			m_Snapshot.Down[action.Name] = down;
			m_Snapshot.Pressed[action.Name] = pressed;
			m_Snapshot.Released[action.Name] = released;

			m_Snapshot.DownById[action.Id.Value] = down;
			m_Snapshot.PressedById[action.Id.Value] = pressed;
			m_Snapshot.ReleasedById[action.Id.Value] = released;
		}
		for (const InputAxis& axis : m_Map.Axes())
		{
			const float value = Axis(axis.Id, player);
			m_Snapshot.Axes[axis.Name] = value;
			m_Snapshot.AxesById[axis.Id.Value] = value;
		}
	}


	bool InputService::ActionDown(NameId action, uint32_t player) const
	{
		const ActionState* resolved = ResolvedAction(action, player);
		return resolved != nullptr && resolved->Down;
	}

	bool InputService::ActionDown(const std::string& action, uint32_t player) const
	{
		const InputAction* definition = m_Map.FindAction(action);
		return definition != nullptr && ActionDown(definition->Id, player);
	}

	bool InputService::ActionPressed(NameId action, uint32_t player) const
	{
		const ActionState* resolved = ResolvedAction(action, player);
		return resolved != nullptr && resolved->Pressed;
	}

	bool InputService::ActionPressed(const std::string& action, uint32_t player) const
	{
		const InputAction* definition = m_Map.FindAction(action);
		return definition != nullptr && ActionPressed(definition->Id, player);
	}

	bool InputService::ActionReleased(NameId action, uint32_t player) const
	{
		const ActionState* resolved = ResolvedAction(action, player);
		return resolved != nullptr && resolved->Released;
	}

	bool InputService::ActionReleased(const std::string& action, uint32_t player) const
	{
		const InputAction* definition = m_Map.FindAction(action);
		return definition != nullptr && ActionReleased(definition->Id, player);
	}

	float InputService::Axis(NameId axis, uint32_t player) const
	{
		const PlayerState* state = GetPlayer(player);
		const InputAxis* definition = m_Map.FindAxis(axis);
		if (!state || !definition)
			return 0.0f;

		if (!definition->GamepadAxis.empty())
		{
			const float dz = definition->HasCustomDeadZone ? definition->DeadZone : m_DefaultDeadZone;
			const int axisIndex = ParseGamepadAxisIndex(definition->GamepadAxis);
			if (axisIndex >= 0)
			{
				const float val = state->Current.GetGamepadAxis(0, axisIndex);
				const float filtered = std::fabs(val) < dz ? 0.0f : val;
				if (filtered != 0.0f)
					return std::clamp(filtered, -1.0f, 1.0f);
			}

			const auto it = state->NamedGamepadAxes.find(definition->GamepadAxis);
			if (it != state->NamedGamepadAxes.end())
			{
				const float val = it->second;
				const float filtered = std::fabs(val) < dz ? 0.0f : val;
				if (filtered != 0.0f)
					return std::clamp(filtered, -1.0f, 1.0f);
			}
		}

		float value = 0.0f;
		if (definition->PositiveActionId.IsValid())
		{
			if (const InputAction* positive = m_Map.FindAction(definition->PositiveActionId))
				if (ActionDown(positive->Id, player))
					value += 1.0f;
		}
		else if (!definition->PositiveAction.empty())
		{
			if (const InputAction* positive = m_Map.FindAction(definition->PositiveAction))
				if (ActionDown(positive->Id, player))
					value += 1.0f;
		}

		if (definition->NegativeActionId.IsValid())
		{
			if (const InputAction* negative = m_Map.FindAction(definition->NegativeActionId))
				if (ActionDown(negative->Id, player))
					value -= 1.0f;
		}
		else if (!definition->NegativeAction.empty())
		{
			if (const InputAction* negative = m_Map.FindAction(definition->NegativeAction))
				if (ActionDown(negative->Id, player))
					value -= 1.0f;
		}

		return std::clamp(value, -1.0f, 1.0f);
	}

	float InputService::Axis(const std::string& axis, uint32_t player) const
	{
		const PlayerState* state = GetPlayer(player);
		const InputAxis* definition = m_Map.FindAxis(axis);
		if (!state || !definition)
			return 0.0f;

		return Axis(definition->Id, player);
	}


	void InputService::BindPlayerDevice(uint32_t player, DeviceId device)
	{
		PlayerState* p = GetOrCreatePlayer(player);
		p->BoundDevice = device;
	}

	DeviceId InputService::GetPlayerDevice(uint32_t player) const
	{
		const PlayerState* p = GetPlayer(player);
		return p ? p->BoundDevice : DeviceId{ InputDevice::Key, 0 };
	}

	int32_t InputService::FindPlayerForDevice(DeviceId device) const
	{
		for (uint32_t i = 0; i < static_cast<uint32_t>(m_Players.size()); ++i)
		{
			if (m_Players[i].BoundDevice == device)
				return static_cast<int32_t>(i);
		}
		return -1;
	}

	void InputService::SetVibration(uint32_t player, float leftMotor, float rightMotor, float durationSec)
	{
		PlayerState* p = GetOrCreatePlayer(player);
		p->Vibration.LeftMotor = std::clamp(leftMotor, 0.0f, 1.0f);
		p->Vibration.RightMotor = std::clamp(rightMotor, 0.0f, 1.0f);
		p->Vibration.RemainingDuration = durationSec;

		if (player < 4)
			GamepadBackend::Get().SetVibration(player, p->Vibration.LeftMotor, p->Vibration.RightMotor);
	}

	void InputService::GetVibration(uint32_t player, float* outLeft, float* outRight) const
	{
		const PlayerState* p = GetPlayer(player);
		if (p)
		{
			if (outLeft) *outLeft = p->Vibration.LeftMotor;
			if (outRight) *outRight = p->Vibration.RightMotor;
		}
		else
		{
			if (outLeft) *outLeft = 0.0f;
			if (outRight) *outRight = 0.0f;
		}
	}

	void InputService::UpdateVibration(float dt)
	{
		for (uint32_t i = 0; i < static_cast<uint32_t>(m_Players.size()); ++i)
		{
			PlayerState& p = m_Players[i];
			if (p.Vibration.RemainingDuration > 0.0f)
			{
				p.Vibration.RemainingDuration -= dt;
				if (p.Vibration.RemainingDuration <= 0.0f)
				{
					p.Vibration.LeftMotor = 0.0f;
					p.Vibration.RightMotor = 0.0f;
					p.Vibration.RemainingDuration = 0.0f;
					if (i < 4)
						GamepadBackend::Get().SetVibration(i, 0.0f, 0.0f);
				}
			}
		}
	}

	void InputService::PollDevices()
	{
		if (m_Players.empty())
			SetPlayerCount(1);

		if (!m_GamepadEnabled)
		{
			for (uint32_t slot = 0; slot < 4; ++slot)
			{
				if (m_PrevGamepadConnected[slot])
				{
					m_PrevGamepadConnected[slot] = false;
					DeviceId devId{ InputDevice::Gamepad, static_cast<uint8_t>(slot) };
					DeviceDisconnectedEvent ev(devId);
					if (m_EventCallback) m_EventCallback(ev);
				}
				for (PlayerState& p : m_Players)
				{
					p.Current.GamepadConnected[slot] = false;
					p.Current.GamepadButtons[slot] = 0;
					for (int a = 0; a < 6; ++a)
						p.Current.GamepadAxes[slot][a] = 0.0f;
				}
			}
			return;
		}

		for (uint32_t slot = 0; slot < 4; ++slot)
		{
			GamepadState state;
			const bool connected = GamepadBackend::Get().Poll(slot, state);
			if (connected != m_PrevGamepadConnected[slot])
			{
				m_PrevGamepadConnected[slot] = connected;
				DeviceId devId{ InputDevice::Gamepad, static_cast<uint8_t>(slot) };
				if (connected)
				{
					DeviceConnectedEvent ev(devId);
					if (m_EventCallback) m_EventCallback(ev);
				}
				else
				{
					DeviceDisconnectedEvent ev(devId);
					if (m_EventCallback) m_EventCallback(ev);
				}
			}

			if (connected)
			{
				if (m_PairingMode == DevicePairingMode::AutoClaim && (state.Buttons != 0 || std::fabs(state.Axes[0]) > 0.2f))
				{
					DeviceId devId{ InputDevice::Gamepad, static_cast<uint8_t>(slot) };
					if (FindPlayerForDevice(devId) < 0)
					{
						if (slot < m_Players.size())
							BindPlayerDevice(slot, devId);
					}
				}

				int32_t playerIdx = FindPlayerForDevice(DeviceId{ InputDevice::Gamepad, static_cast<uint8_t>(slot) });
				uint32_t targetPlayer = playerIdx >= 0 ? static_cast<uint32_t>(playerIdx) : slot;
				if (targetPlayer < m_Players.size())
				{
					PlayerState& p = m_Players[targetPlayer];
					p.Current.GamepadButtons[slot] = state.Buttons;
					for (int a = 0; a < 6; ++a)
						p.Current.GamepadAxes[slot][a] = state.Axes[a];
					p.Current.GamepadConnected[slot] = true;
				}
			}
		}
	}


	void InputService::PushContext(InputMappingContext context, int32_t priority)
	{
		context.SetPriority(priority);
		auto it = std::upper_bound(m_ContextStack.begin(), m_ContextStack.end(), context,
			[](const InputMappingContext& a, const InputMappingContext& b) {
				return a.GetPriority() > b.GetPriority();
			});
		m_ContextStack.insert(it, std::move(context));
		InvalidateResolve();
	}

	void InputService::PopContext(NameId contextId)
	{
		for (auto it = m_ContextStack.begin(); it != m_ContextStack.end(); ++it)
		{
			if (it->GetId() == contextId)
			{
				m_ContextStack.erase(it);
				InvalidateResolve();
				break;
			}
		}
	}

	void InputService::PopContext(const std::string& contextName)
	{
		PopContext(StringPool::Get().InternName(contextName));
	}

	bool InputService::HasContext(NameId contextId) const
	{
		for (const auto& ctx : m_ContextStack)
		{
			if (ctx.GetId() == contextId)
				return true;
		}
		return false;
	}

	void InputService::ClearContexts()
	{
		m_ContextStack.clear();
		InvalidateResolve();
	}

	void InputService::EnsurePlayerCaches(const PlayerState& player) const
	{
		const std::size_t count = m_Map.Actions().size();
		if (player.Resolved.size() == count && player.PrevDown.size() == count)
			return;
		player.Resolved.assign(count, ActionState{});
		player.PrevDown.assign(count, 0u);
		player.PrevTriggered.assign(count, 0u);
		player.ResolvedEpoch = ~0ull;
	}

	bool InputService::RawBindingDown(const PlayerState& player, const InputBinding& binding) const
	{
		switch (binding.Device)
		{
		case InputDevice::Key:
			return player.Current.IsKey(binding.Code);
		case InputDevice::Mouse:
			return player.Current.IsMouseButton(binding.Code);
		case InputDevice::Gamepad:
			return player.Current.IsGamepadButton(binding.DeviceIndex, binding.Code);
		default:
			return false;
		}
	}

	std::size_t InputService::ActionSlotOf(NameId action) const
	{
		const std::vector<InputAction>& actions = m_Map.Actions();
		if (actions.empty())
			return 0;
		const InputAction* found = m_Map.FindAction(action);
		if (!found)
			return actions.size();
		return static_cast<std::size_t>(found - actions.data());
	}

	namespace
	{
		uint64_t MakeBindingTriggerKey(uint32_t actionId, uint32_t contextId, std::size_t mappingIndex,
			const InputBinding& binding)
		{
			uint64_t hash = 14695981039346656037ull;
			const auto mix = [&](uint64_t value)
			{
				hash ^= value;
				hash *= 1099511628211ull;
			};
			mix(actionId);
			mix(contextId);
			mix(static_cast<uint64_t>(mappingIndex));
			mix(static_cast<uint64_t>(binding.Device));
			mix(static_cast<uint64_t>(binding.DeviceIndex));
			mix(static_cast<uint64_t>(static_cast<uint32_t>(binding.Code)));
			return hash;
		}
	}

	void InputService::CancelWindowInput()
	{
		// DeviceInputSource polls the native window for player zero only.
		// A replay or an injected input source has no departing window.
		if (m_Players.empty() || !dynamic_cast<DeviceInputSource*>(m_InputSource.get())) return;
		auto& player = m_Players.front();
		EnsurePlayerCaches(player);
		const auto& actions = m_Map.Actions();
		for (std::size_t slot = 0; slot < actions.size(); ++slot)
		{
			const auto& action = actions[slot];
			bool heldByWindow = false, heldByGamepad = false;
			const auto cancel = [&](uint32_t context, std::size_t index, const InputBinding& binding)
			{
				if (binding.Device == InputDevice::Gamepad)
					heldByGamepad |= RawBindingDown(player, binding);
				if (binding.Device != InputDevice::Key && binding.Device != InputDevice::Mouse) return;
				heldByWindow |= RawBindingDown(player, binding);
				// In particular, a tap/release trigger must not interpret loss
				// of the native surface as completion of a physical gesture.
				player.TriggerStates.erase(MakeBindingTriggerKey(action.Id.Value, context, index, binding));
			};
			for (const auto& context : m_ContextStack)
			{
				const auto mappings = context.FindMappings(action.Id);
				for (std::size_t i = 0; i < mappings.size(); ++i)
					cancel(context.GetId().Value, i, mappings[i]->Binding);
			}
			const auto* overrides = InputRemapManager::Get().GetOverride(action.Id);
			const auto& bindings = overrides && !overrides->empty() ? *overrides : action.Bindings;
			for (std::size_t i = 0; i < bindings.size(); ++i)
				cancel(0, i, bindings[i]);
			if (heldByWindow && !heldByGamepad && !player.Injected.count(action.Id.Value))
			{
				player.PrevDown[slot] = player.PrevTriggered[slot] = 0;
				player.Resolved[slot] = {};
			}
		}
		for (auto* sample : { &player.Current, &player.Previous })
		{
			for (auto& keys : sample->Keys) keys = 0;
			sample->MouseButtons = 0;
			sample->MouseDelta = sample->ScrollDelta = sample->MousePosition = glm::vec2(0.0f);
		}
		InvalidateResolve();
	}

	ActionState InputService::EvaluateActionOnStack(const PlayerState& player, NameId action, float dt) const
	{
		if (const auto injected = player.Injected.find(action.Value); injected != player.Injected.end())
		{
			ActionState forced;
			if (injected->second.Value > 0.5f)
			{
				forced.Value = glm::vec3(injected->second.Value, 0.0f, 0.0f);
				forced.Down = true;
				forced.Triggered = injected->second.Fresh;
				forced.Phase = injected->second.Fresh ? TriggerPhase::Triggered : TriggerPhase::Ongoing;
			}
			const_cast<ActionInjection&>(injected->second).Observed = true;
			return forced;
		}

		const auto evaluateMapping = [&](uint64_t triggerKey, const InputBinding& binding,
			const std::vector<InputModifier>& modifiers, const std::vector<InputTrigger>& triggers)
		{
			TriggerState& triggerState = player.TriggerStates[triggerKey];
			ActionState result;
			const bool actuated = RawBindingDown(player, binding);
			glm::vec3 value{ actuated ? 1.0f : 0.0f, 0.0f, 0.0f };
			for (const InputModifier& modifier : modifiers)
				value = modifier.Apply(value, dt);

			TriggerPhase phase = TriggerPhase::None;
			if (!triggers.empty())
			{
				for (const InputTrigger& trig : triggers)
				{
					phase = trig.Evaluate(actuated, dt, triggerState);
					if (phase == TriggerPhase::Triggered)
						break;
				}
			}
			else
			{
				phase = actuated ? (triggerState.WasActuated ? TriggerPhase::Ongoing : TriggerPhase::Triggered)
					: TriggerPhase::None;
				triggerState.WasActuated = actuated;
			}

			if (phase == TriggerPhase::Triggered || phase == TriggerPhase::Ongoing)
			{
				result.Value = value;
				result.Phase = phase;
				result.Triggered = (phase == TriggerPhase::Triggered);
				result.Down = true;
				result.HeldTime = triggerState.HeldTime;
			}
			return result;
		};

		const auto pickBetter = [](ActionState& best, const ActionState& candidate)
		{
			if (!candidate.Down)
				return;
			if (!best.Down || (candidate.Triggered && !best.Triggered))
				best = candidate;
		};

		for (auto it = m_ContextStack.begin(); it != m_ContextStack.end(); ++it)
		{
			const std::vector<const ActionBindingConfig*> mappings = it->FindMappings(action);
			if (mappings.empty())
				continue;
			ActionState best;
			for (std::size_t mappingIdx = 0; mappingIdx < mappings.size(); ++mappingIdx)
			{
				const ActionBindingConfig* config = mappings[mappingIdx];
				const uint64_t triggerKey = MakeBindingTriggerKey(
					action.Value, it->GetId().Value, mappingIdx, config->Binding);
				const ActionState result = evaluateMapping(
					triggerKey, config->Binding, config->Modifiers, config->Triggers);
				pickBetter(best, result);
			}
			if (best.Down)
				return best;
			if (it->ConsumesInput())
				return ActionState{};
		}

		if (const InputAction* definition = m_Map.FindAction(action))
		{
			const auto* overrides = InputRemapManager::Get().GetOverride(action);
			const auto& bindings = (overrides && !overrides->empty()) ? *overrides : definition->Bindings;
			ActionState best;
			for (std::size_t bindingIdx = 0; bindingIdx < bindings.size(); ++bindingIdx)
			{
				const InputBinding& binding = bindings[bindingIdx];
				const uint64_t triggerKey = MakeBindingTriggerKey(action.Value, 0u, bindingIdx, binding);
				const ActionState result = evaluateMapping(triggerKey, binding, {}, {});
				pickBetter(best, result);
			}
			if (best.Down)
				return best;
		}
		return ActionState{};
	}

	void InputService::InjectAction(uint32_t player, NameId action, float value, uint32_t frames)
	{
		PlayerState* state = GetOrCreatePlayer(player);
		ActionInjection injection;
		injection.Value = value;
		injection.RemainingFrames = frames == 0 ? 1u : frames;
		injection.Fresh = true;
		state->Injected[action.Value] = injection;
		InvalidateResolve();
	}

	void InputService::ClearInjection(uint32_t player)
	{
		if (PlayerState* state = GetPlayer(player) ? GetOrCreatePlayer(player) : nullptr)
		{
			state->Injected.clear();
			InvalidateResolve();
		}
	}

	void InputService::ResolvePlayerIfStale(const PlayerState& player) const
	{
		EnsurePlayerCaches(player);
		if (player.ResolvedEpoch == m_ResolveRevision)
			return;
		player.ResolvedEpoch = m_ResolveRevision;

		const std::vector<InputAction>& actions = m_Map.Actions();
		for (std::size_t slot = 0; slot < actions.size(); ++slot)
		{
			ActionState resolved = EvaluateActionOnStack(player, actions[slot].Id, m_FrameDelta);
			resolved.Pressed = resolved.Triggered && player.PrevTriggered[slot] == 0;
			resolved.Released = !resolved.Down && player.PrevDown[slot] != 0;
			player.Resolved[slot] = resolved;
		}
	}

	const ActionState* InputService::ResolvedAction(NameId action, uint32_t player) const
	{
		const PlayerState* state = GetPlayer(player);
		if (!state)
			return nullptr;
		const std::size_t slot = ActionSlotOf(action);
		if (slot >= m_Map.Actions().size())
			return nullptr;
		ResolvePlayerIfStale(*state);
		if (slot >= state->Resolved.size())
			return nullptr;
		return &state->Resolved[slot];
	}

	ActionState InputService::EvaluateActionState(NameId action, uint32_t player, float dt) const
	{
		const PlayerState* state = GetPlayer(player);
		if (!state)
			return ActionState{};
		return EvaluateActionOnStack(*state, action, dt);
	}

}
