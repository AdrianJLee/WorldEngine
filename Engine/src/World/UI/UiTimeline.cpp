#include "wldpch.h"
#include "World/UI/UiTimeline.h"

#include "World/UI/UiAnimator.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiPainter.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <set>
#include <utility>

namespace World::UI
{
	namespace
	{
		constexpr std::string_view kTrack = "timeline.";
		constexpr std::string_view kTransition = "transition.";
		constexpr std::string_view kLayoutFields[] = { "layout.x", "layout.y", "layout.width", "layout.height",
			"layout.gap", "layout.paddingLeft", "layout.paddingTop", "layout.paddingRight", "layout.paddingBottom" };
		constexpr float kMaxTimeMs = 3600000;
		constexpr size_t kMaxKeys = 256;
		constexpr size_t kMaxTracks = 1024;

		bool Fail(std::string& error, const std::string& reason)
		{
			error = reason;
			return false;
		}

		bool Starts(std::string_view text, std::string_view prefix)
		{
			return text.substr(0, prefix.size()) == prefix;
		}

		bool Number(std::string_view text, float& out)
		{
			if (text.empty()) return false;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
			return result.ec == std::errc() && result.ptr == text.data() + text.size() && std::isfinite(out);
		}

		std::string Format(float value)
		{
			char data[64];
			const auto end = std::to_chars(data, data + sizeof(data), value);
			return std::string(data, end.ptr);
		}

		bool ClipName(std::string_view name)
		{
			return !name.empty() && name.size() <= 96 && name.find_first_of(".:/\\") == std::string_view::npos &&
				std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; });
		}

		std::string Property(std::string_view clip, std::string_view name)
		{
			return (clip.empty() ? std::string(kTransition) : std::string(kTrack) + std::string(clip) + ".") +
				std::string(name);
		}

		std::string_view Target(std::string_view name)
		{
			if (Starts(name, kTransition)) return name.substr(kTransition.size());
			if (!Starts(name, kTrack)) return {};
			const auto dot = name.find('.', kTrack.size());
			return dot == std::string_view::npos ? std::string_view() : name.substr(dot + 1);
		}

		void Set(UiNode& node, std::string key, std::string value)
		{
			for (auto& prop : node.Props)
				if (prop.Name == key) { prop.Value = std::move(value); return; }
			node.Props.push_back({ std::move(key), std::move(value) });
		}

		template<class Node>
		auto LayoutValue(Node& node, std::string_view field) -> decltype(&node.Anchor.Offset.x)
		{
			if (field == "layout.x") return &node.Anchor.Offset.x;
			if (field == "layout.y") return &node.Anchor.Offset.y;
			if (field == "layout.width") return &node.Anchor.Size.x;
			if (field == "layout.height") return &node.Anchor.Size.y;
			if (field == "layout.gap") return &node.Layout.Gap;
			for (int i = 0; i < 4; ++i)
				if (field == kLayoutFields[5 + i]) return &node.Layout.Padding[i];
			return nullptr;
		}

		bool EffectField(const UiNode& node, std::string_view name, UiTimelineField& out)
		{
			const auto dot = name.rfind('.');
			if (dot == std::string_view::npos || dot <= 5) return false;
			const auto* order = node.FindProp("uiFx.order");
			const auto key = std::string(name.substr(5, dot - 5));
			if (!order || key.find(',') != std::string::npos ||
				("," + order->Value + ",").find("," + key + ",") == std::string::npos) return false;
			const auto* kind = node.FindProp("uiFx." + key + ".kind");
			if (!kind) return false;
			const auto& type = kind->Value;
			const auto field = name.substr(dot + 1);
			if (field == "strength") out.Value = "0.65";
			else if (field == "radius" && type == "frost") out = { "8", "px", 0, 32, 0.5f };
			else if (field == "speed" && (type == "sweep" || type == "custom")) out = { "0.7", "Hz", -4, 4, 0.05f };
			else if (field == "angle" && type == "sweep") out = { "24", "°", -180, 180, 1 };
			else if (field == "width" && (type == "sweep" || type == "custom")) out = { "0.2", "", 0.01f, 1, 0.01f };
			else if (field == "tint" && type != "frost" && type != "grayscale")
			{ out.Value = "#FFFFFFFF"; out.Color = true; }
			else return false;
			return true;
		}

		using Channels = glm::vec4;
		bool Parse(const UiTimelineField& field, const std::string& text, Channels& out, bool relative = false)
		{
			if (field.Color)
			{
				Wui::WuiColor color;
				if (!Wui::ParseComponentColor(text, color)) return false;
				out = Channels(color.R, color.G, color.B, color.A);
				return true;
			}
			float value = 0;
			if (!Number(text, value) || (field.Integer && std::trunc(value) != value)) return false;
			if (relative ? std::fabs(value) > field.Max - field.Min : value < field.Min || value > field.Max) return false;
			out = Channels(value);
			return true;
		}

		std::string Encode(const UiTimelineField& field, const Channels& value)
		{
			if (field.Color)
			{
				const auto c = glm::clamp(value, Channels(0), Channels(1));
				return Wui::FormatComponentColor({ c.r, c.g, c.b, c.a });
			}
			const auto scalar = std::clamp(value.x, field.Min, field.Max);
			return Format(field.Integer ? std::round(scalar) : scalar);
		}

		float Curve(const std::string& curve, float t)
		{
			const auto fn = UiAnimator::FindCurve(curve);
			const float y = fn ? fn(std::clamp(t, 0.f, 1.f)) : t;
			return std::isfinite(y) ? std::clamp(y, 0.f, 1.f) : t;
		}

		bool CheckTrack(const UiNode& node, const UiTimelineTrack& track, std::string& error)
		{
			UiTimelineField field;
			if (!ClipName(track.Clip) || !UiAnimator::FindCurve(track.Curve))
				return Fail(error, "invalid clip name or curve");
			if (!DescribeUiTimelineField(node, track.Property, field))
				return Fail(error, "missing or non-animatable property");
			if (track.Keys.empty() || track.Keys.size() > kMaxKeys)
				return Fail(error, "expected 1 to 256 keyframes");
			float last = -1;
			Channels value;
			for (const auto& key : track.Keys)
			{
				if (!std::isfinite(key.TimeMs) || key.TimeMs < 0 || key.TimeMs > kMaxTimeMs || key.TimeMs <= last)
					return Fail(error, "keyframe times must increase, in 0..3600000 ms");
				if (!Parse(field, key.Value, value, track.Relative))
					return Fail(error, "invalid or out of range keyframe at " + Format(key.TimeMs) + " ms");
				last = key.TimeMs;
			}
			return true;
		}

		bool Bit(const YAML::Node& v, bool& out)
		{
			if (!v.IsScalar() || (v.Scalar() != "0" && v.Scalar() != "1")) return false;
			out = v.Scalar() == "1";
			return true;
		}
	}

	bool IsUiTimelineMetadata(std::string_view key)
	{
		return Starts(key, kTrack) || Starts(key, kTransition);
	}

	bool UiTimelineOwnsProperty(const UiNode& node, std::string_view painted)
	{
		if (painted.size() >= 2 && painted[painted.size() - 2] == '.' &&
			std::string_view("rgba").find(painted.back()) != std::string_view::npos)
			painted.remove_suffix(2);
		if (painted == "background") painted = "bg";
		for (const auto& prop : node.Props)
		{
			const auto field = Target(prop.Name);
			if (field == painted || (field.size() > painted.size() && Starts(field, painted) &&
				field[painted.size()] == '.')) return true;
		}
		return false;
	}

	bool DescribeUiTimelineField(const UiNode& node, std::string_view name, UiTimelineField& out)
	{
		out = {};
		if (const auto* number = LayoutValue(node, name))
		{
			// Stretch anchors legitimately have negative size deltas.
			out = { Format(*number), "px", name == "layout.gap" || Starts(name, "layout.padding") ? 0.f : -65536.f,
				65536.f, 1.f, false, false, true };
			if ((name == "layout.width" && node.Anchor.Min.x == node.Anchor.Max.x) ||
				(name == "layout.height" && node.Anchor.Min.y == node.Anchor.Max.y)) out.Min = 0;
			return true;
		}
		if (Starts(name, "uiFx."))
		{
			if (!EffectField(node, name, out)) return false;
		}
		else
		{
			const auto* type = UiNodeRegistry::Find(node.Type);
			if (!type) return false;
			auto base = name;
			if (type->Type == "Button" && (Starts(name, "bg.") || Starts(name, "border.") || Starts(name, "text.")))
			{
				const auto dot = name.find('.');
				base = name.substr(0, dot);
				const auto state = name.substr(dot + 1);
				if (state != "default" && state != "hover" && state != "pressed" && state != "disabled" &&
					state != "focus") return false;
			}
			const auto* descriptor = UiNodeRegistry::FindProperty(node.Type, base);
			using Kind = Wui::WuiComponentProperty::Kind;
			if (descriptor && descriptor->Type == Kind::Color)
			{
				out.Color = true;
				out.Value = Wui::FormatComponentColor(descriptor->DefaultColor);
			}
			else if (descriptor && (descriptor->Type == Kind::Int || descriptor->Type == Kind::Float))
			{
				out.Integer = descriptor->Type == Kind::Int;
				out.Unit = descriptor->Unit;
				out.Step = descriptor->Step > 0 ? descriptor->Step : 0.01f;
				out.Value = Format(descriptor->DefaultNumber);
				out.Min = descriptor->Min;
				out.Max = descriptor->Max;
				if (type->Type == "Slider" && name == "value")
				{
					if (const auto* p = node.FindProp("min"); p && !Number(p->Value, out.Min)) return false;
					if (const auto* p = node.FindProp("max"); p && !Number(p->Value, out.Max)) return false;
				}
				if (out.Max <= out.Min) return false;
			}
			else if (UiNodeRegistry::DeclaresProperty(*type, base) &&
				(base == "fillColor" || base == "trackColor" || base == "knobColor" || base == "bg" ||
					base == "color" || base == "border" || base == "tint"))
			{
				out.Color = true;
				out.Value = "#FFFFFFFF";
			}
			else if (UiNodeRegistry::DeclaresProperty(*type, name) && (name == "radius" || name == "basis" ||
				name == "grow" || name == "fontSize" || name == "trackHeight" || name == "knobSize"))
				out = { "0", name == "grow" ? "" : "px", 0, 65536, 1 };
			else return false;
		}
		if (const auto* prop = node.FindProp(name)) out.Value = prop->Value;
		Channels decoded;
		return IsUiTokenRef(out.Value) || Parse(out, out.Value, decoded);
	}

	std::vector<std::string> UiTimelineProperties(const UiNode& node)
	{
		std::vector<std::string> names;
		const auto add = [&](std::string_view name) {
			UiTimelineField field;
			if (DescribeUiTimelineField(node, name, field) &&
				std::find(names.begin(), names.end(), name) == names.end()) names.emplace_back(name);
		};
		for (const auto& prop : node.Props) add(prop.Name);
		for (const auto field : kLayoutFields) add(field);
		if (const auto* component = UiNodeRegistry::Component(node.Type))
			for (const auto& prop : component->Properties) if (!prop.EditorHidden) add(prop.Name);
		if (const auto* order = node.FindProp("uiFx.order"))
		{
			for (size_t start = 0; start < order->Value.size();)
			{
				const auto end = order->Value.find(',', start);
				const auto key = order->Value.substr(start, end - start);
				for (const auto* param : { "strength", "radius", "speed", "angle", "width", "tint" })
					add("uiFx." + key + "." + param);
				if (end == std::string::npos) break;
				start = end + 1;
			}
		}
		return names;
	}

	bool ReadUiTimelineTrack(const UiNode& node, const UiProp& prop, UiTimelineTrack& out, std::string& error)
	{
		error.clear();
		if (!Starts(prop.Name, kTrack) || prop.Value.size() > 32768 || Target(prop.Name).empty())
			return Fail(error, "invalid track declaration");
		try
		{
			const auto data = YAML::Load(prop.Value);
			if (!data.IsSequence() || data.size() < 7 || data.size() > 6 + kMaxKeys ||
				!data[0].IsScalar() || data[0].Scalar() != node.Type || !data[1].IsScalar())
				return Fail(error, "track schema or target type changed");
			UiTimelineTrack track;
			track.Clip = prop.Name.substr(kTrack.size(), prop.Name.find('.', kTrack.size()) - kTrack.size());
			track.Property = std::string(Target(prop.Name));
			track.Curve = data[1].Scalar();
			if (!Bit(data[2], track.GameClock) || !Bit(data[3], track.Relative) ||
				!Bit(data[4], track.Loop) || !Bit(data[5], track.AutoPlay)) return Fail(error, "invalid track options");
			for (size_t i = 6; i < data.size(); ++i)
			{
				const auto key = data[i];
				float time = 0;
				if (!key.IsSequence() || key.size() != 2 || !key[0].IsScalar() || !key[1].IsScalar() ||
					!Number(key[0].Scalar(), time)) return Fail(error, "invalid keyframe");
				track.Keys.push_back({ time, key[1].Scalar() });
			}
			if (!CheckTrack(node, track, error)) return false;
			out = std::move(track);
			return true;
		}
		catch (const YAML::Exception&) { return Fail(error, "invalid timeline data"); }
	}

	bool WriteUiTimelineTrack(UiNode& node, const UiTimelineTrack& track, std::string& error)
	{
		error.clear();
		if (!CheckTrack(node, track, error)) return false;
		const auto name = Property(track.Clip, track.Property);
		for (const auto& prop : node.Props)
		{
			if (!Starts(prop.Name, kTrack) || Target(prop.Name) != track.Property || prop.Name == name || track.Relative)
				continue;
			UiTimelineTrack other;
			std::string diagnostic;
			if (ReadUiTimelineTrack(node, prop, other, diagnostic) && !other.Relative)
				return Fail(error, "absolute track already owned by " + other.Clip);
		}
		YAML::Emitter text;
		text << YAML::Flow << YAML::BeginSeq << YAML::DoubleQuoted << node.Type << YAML::DoubleQuoted << track.Curve
			<< int(track.GameClock) << int(track.Relative) << int(track.Loop) << int(track.AutoPlay);
		for (const auto& key : track.Keys)
			text << YAML::Flow << YAML::BeginSeq << Format(key.TimeMs) << YAML::DoubleQuoted << key.Value << YAML::EndSeq;
		text << YAML::EndSeq;
		if (!text.good() || text.size() > 32768) return Fail(error, "track source exceeds 32 KiB");
		Set(node, name, text.c_str());
		return true;
	}

	bool ReadUiTransition(const UiNode& node, const std::string& property, UiFieldTransition& out)
	{
		const auto* source = node.FindProp(Property({}, property));
		UiTimelineField field;
		if (!source || source->Value.size() > 512 || !DescribeUiTimelineField(node, property, field)) return false;
		try
		{
			const auto data = YAML::Load(source->Value);
			UiFieldTransition result;
			if (!data.IsSequence() || data.size() != 4 || !data[0].IsScalar() || data[0].Scalar() != node.Type ||
				!data[1].IsScalar() || !Number(data[1].Scalar(), result.DurationMs) || result.DurationMs < 0 ||
				result.DurationMs > 60000 || !data[2].IsScalar() || !UiAnimator::FindCurve(data[2].Scalar()) ||
				!Bit(data[3], result.GameClock)) return false;
			result.Curve = data[2].Scalar();
			out = std::move(result);
			return true;
		}
		catch (const YAML::Exception&) { return false; }
	}

	bool WriteUiTransition(UiNode& node, const std::string& property, const UiFieldTransition& value, std::string& error)
	{
		error.clear();
		UiTimelineField field;
		if (!DescribeUiTimelineField(node, property, field) || !std::isfinite(value.DurationMs) ||
			value.DurationMs < 0 || value.DurationMs > 60000 || !UiAnimator::FindCurve(value.Curve))
			return Fail(error, "transition needs a numeric or color property, a valid curve and 0..60000 ms");
		YAML::Emitter out;
		out << YAML::Flow << YAML::BeginSeq << YAML::DoubleQuoted << node.Type << Format(value.DurationMs)
			<< YAML::DoubleQuoted << value.Curve << int(value.GameClock) << YAML::EndSeq;
		Set(node, Property({}, property), out.c_str());
		return true;
	}

	bool RemoveUiAnimation(UiNode& node, const std::string& property, const std::string& clip)
	{
		const auto key = Property(clip, property);
		const auto found = std::find_if(node.Props.begin(), node.Props.end(), [&](const auto& p) { return p.Name == key; });
		if (found == node.Props.end()) return false;
		node.Props.erase(found);
		return true;
	}

	bool ApplyUiTimelineLayout(UiNode& node, std::string_view property, const std::string& value)
	{
		auto* target = LayoutValue(node, property);
		float number = 0;
		if (!target || !Number(value, number)) return false;
		*target = number;
		return true;
	}

	struct UiTimeline::Impl
	{
		struct Clip
		{
			float Time = 0;
			float Duration = 0;
			bool Game = false;
			bool Loop = false;
			bool AutoPlay = false;
			bool Playing = false;
			bool Active = false;
			bool Reversed = false;
		};
		struct Track
		{
			std::string Name;
			bool Relative = false;
			std::string CurveName;
			std::vector<std::pair<float, Channels>> Keys;

			Channels At(float time) const
			{
				if (time <= Keys.front().first) return Keys.front().second;
				const auto next = std::upper_bound(Keys.begin(), Keys.end(), time, [](float t, const auto& key) {
					return t < key.first;
				});
				if (next == Keys.end()) return Keys.back().second;
				const auto& prev = *(next - 1);
				return glm::mix(prev.second, next->second, Curve(CurveName, (time - prev.first) / (next->first - prev.first)));
			}
		};
		struct Channel
		{
			std::string Stable;
			UiTimelineField Field;
			bool HasTransition = false;
			bool Initialized = false;
			bool Reduced = false;
			bool Absolute = false;
			bool Invalid = false;
			UiFieldTransition Transition;
			float Elapsed = 0;
			Channels From { 0 }, Target { 0 }, Display { 0 };
			std::vector<Track> Tracks;
		};
		std::map<std::string, Clip> Clips;
		std::map<std::pair<std::string, std::string>, Channel> ChannelsByField;
		std::vector<std::string> Issues;
		bool Reduced = false;
		float UiDeltaMs = 0, GameDeltaMs = 0;
	};

	UiTimeline::UiTimeline() = default;
	UiTimeline::~UiTimeline() = default;
	UiTimeline::UiTimeline(UiTimeline&&) noexcept = default;
	UiTimeline& UiTimeline::operator=(UiTimeline&&) noexcept = default;

	void UiTimeline::Attach(const UiDocument& document)
	{
		m_Impl = std::make_unique<Impl>();
		auto& impl = *m_Impl;
		size_t count = 0;
		document.ForEachNode([&](const UiNode& node, const std::string&) {
			for (const auto& prop : node.Props)
			{
				if (!IsUiTimelineMetadata(prop.Name)) continue;
				const auto issue = [&](const std::string& why) {
					if (impl.Issues.size() < 64) impl.Issues.push_back(node.Id + "/" + prop.Name + ": " + why);
				};
				if (++count > kMaxTracks) { issue("timeline track limit exceeded"); break; }
				const auto name = std::string(Target(prop.Name));
				UiTimelineField field;
				if (name.empty() || !DescribeUiTimelineField(node, name, field))
				{ issue("target property unavailable"); continue; }
				if (IsUiTokenRef(field.Value))
				{
					const auto resolved = ResolveUiToken(document, name, field.Value);
					if (!resolved.Ok) { issue("unresolved value token"); continue; }
					field.Value = resolved.Value;
				}
				Channels base;
				if (!Parse(field, field.Value, base)) { issue("invalid base value"); continue; }
				auto& channel = impl.ChannelsByField[{node.Id, name}];
				channel.Stable = node.NodeKey.empty() ? node.Id : node.NodeKey;
				channel.Field = std::move(field);
				const auto* reduce = node.FindProp("reducedMotion");
				channel.Reduced = reduce && IsUiPropertyTruthy(reduce->Value);
				if (Starts(prop.Name, kTransition))
				{
					if (channel.HasTransition || !ReadUiTransition(node, name, channel.Transition))
						issue("invalid transition or incompatible control type");
					else channel.HasTransition = true;
					continue;
				}
				UiTimelineTrack track;
				std::string error;
				if (!ReadUiTimelineTrack(node, prop, track, error)) { issue(error); continue; }
				if (!track.Relative && channel.Absolute) { issue("duplicate absolute track"); continue; }
				auto [it, inserted] = impl.Clips.try_emplace(track.Clip);
				auto& clip = it->second;
				if (inserted)
				{
					clip.AutoPlay = clip.Playing = clip.Active = track.AutoPlay;
					clip.Game = track.GameClock;
					clip.Loop = track.Loop;
				}
				else if (clip.Game != track.GameClock || clip.Loop != track.Loop || clip.AutoPlay != track.AutoPlay)
				{ issue("clip clock, loop or autoplay disagrees with another track"); continue; }
				clip.Duration = std::max(clip.Duration, track.Keys.back().TimeMs);
				channel.Absolute |= !track.Relative;
				auto& added = channel.Tracks.emplace_back();
				added.Name = track.Clip;
				added.Relative = track.Relative;
				added.CurveName = track.Curve;
				for (const auto& key : track.Keys)
				{
					Channels value;
					Parse(channel.Field, key.Value, value, track.Relative);
					added.Keys.emplace_back(key.TimeMs, value);
				}
			}
		});
	}

	void UiTimeline::KeepPlayback(const UiTimeline& previous)
	{
		if (!m_Impl || !previous.m_Impl) return;
		m_Impl->Reduced = previous.m_Impl->Reduced;
		for (auto& [name, clip] : m_Impl->Clips)
		{
			const auto it = previous.m_Impl->Clips.find(name);
			if (it != previous.m_Impl->Clips.end() && clip.Duration == it->second.Duration &&
				clip.Game == it->second.Game && clip.Loop == it->second.Loop) clip = it->second;
		}
		for (auto& [id, channel] : m_Impl->ChannelsByField)
		{
			const auto it = previous.m_Impl->ChannelsByField.find(id);
			if (it == previous.m_Impl->ChannelsByField.end() || it->second.Stable != channel.Stable ||
				channel.Field.Color != it->second.Field.Color) continue;
			const auto& old = it->second;
			channel.Initialized = old.Initialized;
			channel.Elapsed = old.Elapsed;
			channel.Display = old.Display;
			channel.From = old.From;
			channel.Target = old.Target;
		}
	}

	bool UiTimeline::CanControl(const UiTimelineControl& command) const
	{
		if (!m_Impl || !m_Impl->Clips.count(command.Clip)) return false;
		if (command.Command == "seek") return std::isfinite(command.TimeMs) && command.TimeMs >= 0 &&
			command.TimeMs <= kMaxTimeMs;
		return command.Command == "play" || command.Command == "reverse" || command.Command == "stop";
	}

	bool UiTimeline::Control(const UiTimelineControl& command)
	{
		if (!CanControl(command)) return false;
		auto& clip = m_Impl->Clips.at(command.Clip);
		if (command.Command == "stop")
		{
			clip.Active = clip.Playing = false;
			clip.Time = 0;
		}
		else if (command.Command == "seek")
		{
			clip.Time = std::clamp(command.TimeMs, 0.f, clip.Duration);
			clip.Active = true;
			clip.Playing = false;
		}
		else
		{
			clip.Reversed = command.Command == "reverse";
			if (!clip.Active) clip.Time = clip.Reversed ? clip.Duration : 0;
			clip.Active = clip.Playing = true;
		}
		return true;
	}

	void UiTimeline::Advance(float uiSeconds, float gameSeconds, bool reducedMotion)
	{
		if (!m_Impl) return;
		m_Impl->Reduced = reducedMotion;
		const auto elapsed = [&](bool game) {
			const float dt = game ? gameSeconds : uiSeconds;
			return std::isfinite(dt) && dt > 0 ? std::min(dt, 86400.f) * 1000 : 0.f;
		};
		for (auto& [name, clip] : m_Impl->Clips)
		{
			if (!clip.Playing) continue;
			const auto dt = elapsed(clip.Game);
			if (reducedMotion || clip.Duration <= 0)
			{
				clip.Time = clip.Reversed ? 0 : clip.Duration;
				clip.Active = clip.Playing = false;
				continue;
			}
			if (!dt) continue;
			clip.Time += clip.Reversed ? -dt : dt;
			if (clip.Loop)
			{
				clip.Time = std::fmod(clip.Time, clip.Duration);
				if (clip.Time < 0) clip.Time += clip.Duration;
			}
			else if (clip.Reversed ? clip.Time <= 0 : clip.Time >= clip.Duration)
			{
				clip.Time = clip.Reversed ? 0 : clip.Duration;
				clip.Playing = clip.Active = false;
			}
		}
		// Read a changed binding before applying this frame's time. Otherwise a
		// retarget could continue moving toward the old goal for one frame.
		m_Impl->UiDeltaMs = std::min(60000.f, m_Impl->UiDeltaMs + elapsed(false));
		m_Impl->GameDeltaMs = std::min(60000.f, m_Impl->GameDeltaMs + elapsed(true));
	}

	void UiTimeline::Compose(UiPropertyOverrideTable& effective)
	{
		if (!m_Impl) return;
		const float uiMs = std::exchange(m_Impl->UiDeltaMs, 0.f);
		const float gameMs = std::exchange(m_Impl->GameDeltaMs, 0.f);
		for (auto& [id, channel] : m_Impl->ChannelsByField)
		{
			const auto& field = channel.Field;
			const auto* value = effective.Find(id.first, id.second);
			Channels target;
			if (!Parse(field, value ? *value : field.Value, target))
			{
				if (!channel.Invalid && m_Impl->Issues.size() < 64)
					m_Impl->Issues.push_back(id.first + "/" + id.second + ": invalid bound value, track suspended");
				channel.Invalid = true;
				channel.Initialized = false;
				if (field.Layout) effective.Set(id.first, id.second, field.Value);
				continue;
			}
			channel.Invalid = false;
			const bool reduced = channel.Reduced || m_Impl->Reduced;
			const bool smooth = channel.HasTransition && channel.Transition.DurationMs > 0 && !reduced;
			if (!channel.Initialized || !smooth)
			{
				channel.Initialized = true;
				channel.From = channel.Display = channel.Target = target;
				channel.Elapsed = channel.Transition.DurationMs;
			}
			else if (channel.Target != target)
			{
				channel.From = channel.Display;
				channel.Target = target;
				channel.Elapsed = 0;
			}
			if (smooth && channel.Elapsed < channel.Transition.DurationMs)
			{
				const auto& transition = channel.Transition;
				channel.Elapsed = std::min(transition.DurationMs,
					channel.Elapsed + (transition.GameClock ? gameMs : uiMs));
				channel.Display = glm::mix(channel.From, channel.Target,
					Curve(transition.Curve, channel.Elapsed / transition.DurationMs));
			}
			auto shown = channel.Display;
			bool animated = smooth && channel.Elapsed < channel.Transition.DurationMs;
			// One absolute owner, followed by explicitly relative transforms.
			for (int pass = 0; pass < 2 && !reduced; ++pass)
				for (const auto& track : channel.Tracks)
				{
					if (track.Relative != (pass == 1)) continue;
					const auto& clip = m_Impl->Clips.at(track.Name);
					if (!clip.Active) continue;
					const auto sample = track.At(clip.Time);
					if (!track.Relative) shown = sample;
					else if (field.Color) shown *= sample;
					else shown += sample;
					animated = true;
				}
			// The authored anchor/layout is stored outside Props. Reapply its
			// current base after a stop, end or reduced-motion change as well.
			if (animated || field.Layout) effective.Set(id.first, id.second, Encode(field, shown));
		}
	}

	float UiTimeline::TimeMs(const std::string& name) const
	{
		if (!m_Impl) return 0;
		const auto it = m_Impl->Clips.find(name);
		return it == m_Impl->Clips.end() ? 0 : it->second.Time;
	}

	bool UiTimeline::Playing(const std::string& name) const
	{
		if (!m_Impl) return false;
		const auto it = m_Impl->Clips.find(name);
		return it != m_Impl->Clips.end() && it->second.Playing;
	}

	const std::vector<std::string>& UiTimeline::Diagnostics() const
	{
		static const std::vector<std::string> empty;
		return m_Impl ? m_Impl->Issues : empty;
	}

	void PreviewUiTimeline(UiDocument& preview, const std::string& clip, float timeMs, bool reducedMotion)
	{
		UiTimeline timeline;
		timeline.Attach(preview);
		// A preview is only a sample; suppress unrelated autoplay clips.
		preview.ForEachNode([&](const UiNode& node, const std::string&) {
			for (const auto& prop : node.Props)
			{
				if (!Starts(prop.Name, kTrack)) continue;
				const auto end = prop.Name.find('.', kTrack.size());
				timeline.Control({ "stop", prop.Name.substr(kTrack.size(), end - kTrack.size()) });
			}
		});
		if (!timeline.Control({ "seek", clip, timeMs })) return;
		timeline.Advance(0, 0, reducedMotion);
		UiPropertyOverrideTable overrides;
		timeline.Compose(overrides);
		preview.ForEachNode([&](UiNode& node, const std::string&) {
			for (const auto& entry : overrides.Entries())
				if (node.Id == entry.NodeId && !ApplyUiTimelineLayout(node, entry.Property, entry.Value))
					Set(node, entry.Property, entry.Value);
		});
	}
}
