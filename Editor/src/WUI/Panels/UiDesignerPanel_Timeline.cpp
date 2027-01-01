#include "wldpch.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiTimeline.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>

namespace World
{
	namespace
	{
		using namespace UI;
		using Rect = Wui::WuiRect;

		std::string T(const char* name, const char* fallback)
		{
			return Wui::Tr(std::string("panel.ui_timeline.") + name, fallback);
		}

		std::string Scalar(float value)
		{
			char data[64];
			const auto result = std::to_chars(data, data + sizeof(data), value);
			return std::string(data, result.ptr);
		}

		struct Lane
		{
			std::string Id;
			UiTimelineTrack Track;
		};

		std::vector<Lane> Lanes(const UiDocument& doc, std::string* problem = nullptr)
		{
			std::vector<Lane> tracks;
			doc.ForEachNode([&](const UiNode& node, const std::string&) {
				for (const auto& prop : node.Props)
				{
					if (prop.Name.rfind("timeline.", 0) != 0) continue;
					UiTimelineTrack track;
					std::string why;
					if (ReadUiTimelineTrack(node, prop, track, why)) tracks.push_back({node.Id, std::move(track)});
					else if (problem && problem->empty()) *problem = node.Id + " / " + prop.Name + " · " + why;
				}
			});
			return tracks;
		}

		bool Number(Wui::WuiContext& ctx, Wui::WuiId id, const Rect& box, float& value,
			float lo, float hi, float step, const std::string& unit, const Wui::WuiTheme& theme)
		{
			const bool edited = Wui::DragFloat(ctx, id, box, value, step, lo, hi, theme);
			if (ctx.Focus() == id) ctx.SetTextInputActive(true);
			if (!unit.empty() && box.W > 64)
				Wui::Label(ctx, {box.X + box.W + 4, box.Y + 4}, unit, theme.TextMuted, theme.FontSizeCaption);
			return edited && std::isfinite(value);
		}
	}

	struct UiDesignerPanel::TimelineEditor
	{
		std::string Owner, NodeId, Field, Clip = "Main";
		std::string Error;
		bool Open = false, Expanded = false, Playing = false, Reverse = false, Preview = false;
		bool Record = false, ToggleTransition = false;
		int Key = 0;
		float TimeMs = 0, RangeMs = 1000;
		size_t First = 0;
		uint64_t Frame = 0;
		std::chrono::steady_clock::time_point Last {};

		void Select(const std::filesystem::path& path, const UiDocument& doc)
		{
			const auto owner = path.generic_u8string() + "/" + doc.DocumentKey;
			if (Owner == owner) return;
			*this = {};
			Owner = owner;
		}

		Wui::WuiId Id(const std::string& name) const
		{
			return Wui::HashId(("ui.timeline/" + Owner + "/" + name).c_str());
		}
	};

	void UiDesignerPanel::ApplyTimelinePreview(UI::UiDocument& doc)
	{
		if (!m_Timeline) return;
		m_Timeline->Select(m_Path, m_Document);
		if (m_Timeline->Preview)
			UI::PreviewUiTimeline(doc, m_Timeline->Clip, m_Timeline->TimeMs, m_PreviewReducedMotion);
	}

	void UiDesignerPanel::DrawTimelineShortcut(Wui::WuiContext& ctx, Rect& row, PanelHost& host,
		const std::string& property, const std::string& value)
	{
		const auto* node = SelectedNode();
		UiTimelineField descriptor;
		if (!node || row.W < 140 || IsUiComponentInstance(*node) || !DescribeUiTimelineField(*node, property, descriptor))
			return;
		if (!m_Timeline) m_Timeline = std::make_shared<TimelineEditor>();
		auto& s = *m_Timeline;
		s.Select(m_Path, m_Document);
		const bool keyed = node->FindProp("timeline." + s.Clip + "." + property) != nullptr;
		const bool smooth = node->FindProp("transition." + property) != nullptr;
		row.W -= 28;
		const Rect mark {row.X + row.W + 4, row.Y + (row.H - 20) / 2, 24, 20};
		const auto tip = T("shortcut", "Record this value at the playhead. Shift-click to toggle a transition.") +
			"\n" + property + " = " + value;
		if (Wui::ButtonEx(ctx, s.Id(node->Id + "/record/" + property), mark, keyed ? "◆" : "◇",
			host.Theme(), !m_ReadOnly && !host.IsReadOnlyMode(), keyed || smooth, tip))
		{
			// Defer writes until the property-row iterator and its borrowed strings are gone.
			s.NodeId = node->Id;
			s.Field = property;
			s.Record = !ctx.Input().Shift;
			s.ToggleTransition = !s.Record;
			s.Open = s.Expanded = true;
			s.Playing = false;
		}
	}

	void UiDesignerPanel::DrawTimelineProperties(Wui::WuiContext& ctx, const Rect& rect, PanelHost& host, float& y)
	{
		auto* node = MutableSelectedNode();
		if (!node || rect.W < 92 || IsUiComponentInstance(*node)) return;
		if (!m_Timeline) m_Timeline = std::make_shared<TimelineEditor>();
		auto& s = *m_Timeline;
		s.Select(m_Path, m_Document);
		const auto& theme = host.Theme();
		const float width = rect.W - 16;
		const auto row = [&]() { Rect result { rect.X + 4, y, width, 24 }; y += 28; return result; };
		const auto id = [&](const std::string& name) { return s.Id(node->Id + "/field/" + name); };
		Wui::PropertyGroupHeaderDesc title;
		title.Label = title.A11yLabel = T("properties", "Transitions and keyframes");
		title.Tooltip = T("propertiesTip", "Transitions follow changing values. Keyframes animate the selected clip.");
		title.Open = s.Open;
		if (Wui::PropertyGroupHeader(ctx, id("head"), row(), title, theme).Toggled) s.Open = !s.Open;
		if (!s.Open) return;
		const auto note = [&](const std::string& message) {
			y += Wui::LabelWrapped(ctx, {rect.X + 4, y}, message, width, theme.Warning,
				theme.FontSizeSmall, theme, 4) + 8;
		};
		if (m_ReadOnly || host.IsReadOnlyMode())
		{
			s.ToggleTransition = s.Record = false;
			note(T("readOnly", "Stop Play to edit keyframes."));
			return;
		}
		const auto field = [&](const std::string& key, const std::string& label, const std::string& tip,
			const std::string& value, const std::string& unit = std::string()) {
			auto box = row();
			Wui::PropertyRowDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.A11yValue = value + (unit.empty() ? "" : " " + unit);
			desc.Tooltip = tip;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(box);
			auto cell = Wui::PropertyRow(ctx, id(key + ".row"), box, desc, theme).FieldRect;
			if (!unit.empty()) cell.W = std::max(0.f, cell.W - 28);
			return cell;
		};
		const auto button = [&](const std::string& name, const std::string& text, const std::string& tip, bool active = true) {
			return Wui::ButtonEx(ctx, id(name), row(), text, theme, active, false, tip);
		};
		const auto edited = [&] {
			NoteNodeEdit(title.Label);
			m_Dirty = m_ScreenDirty = true;
			s.Error.clear();
		};
		// A removed effect or incompatible control can make a target disappear
		// from the property combo. Keep its diagnostic and a direct repair path.
		for (size_t i = 0; i < node->Props.size(); ++i)
		{
			const auto& prop = node->Props[i];
			if (!IsUiTimelineMetadata(prop.Name)) continue;
			std::string why;
			if (prop.Name.rfind("timeline.", 0) == 0)
			{
				UiTimelineTrack item;
				if (ReadUiTimelineTrack(*node, prop, item, why)) continue;
			}
			else
			{
				UiFieldTransition item;
				if (ReadUiTransition(*node, prop.Name.substr(11), item)) continue;
				why = T("incompatible", "The transition no longer matches the target property.");
			}
			note(node->Id + " / " + prop.Name + " · " + why);
			if (button("invalid/" + prop.Name, T("removeInvalid", "Remove incompatible animation"), why))
			{
				node->Props.erase(node->Props.begin() + i);
				edited();
				return;
			}
		}
		const auto properties = UiTimelineProperties(*node);
		if (properties.empty()) return;
		if (s.NodeId != node->Id)
		{
			s.NodeId = node->Id;
			s.Field.clear();
			s.Key = 0;
			s.Error.clear();
			s.Record = s.ToggleTransition = false;
		}
		auto found = std::find(properties.begin(), properties.end(), s.Field);
		int selected = found == properties.end() ? 0 : static_cast<int>(found - properties.begin());
		const auto property = T("property", "Property");
		const auto propertyBox = Wui::SelectorRect(field("prop", property, title.Tooltip, properties[selected]), Wui::SelectorUse::Property);
		if (Wui::SearchableCombo(ctx, id("prop"), propertyBox,
			property, properties, selected, theme))
		{
			s.Key = 0;
			s.Error.clear();
		}
		if (selected < 0 || static_cast<size_t>(selected) >= properties.size()) return;
		s.Field = properties[selected];
		UiTimelineField descriptor;
		if (!DescribeUiTimelineField(*node, s.Field, descriptor)) return;
		if (IsUiTokenRef(descriptor.Value))
		{
			const auto resolved = ResolveUiToken(m_Document, s.Field, descriptor.Value);
			if (!resolved.Ok) { note(resolved.Error); return; }
			descriptor.Value = resolved.Value;
		}
		const auto tip = T("transitionTip", "Retarget from the displayed value. Default is 180 ms. Zero is immediate.");
		UiFieldTransition transition;
		bool enabled = ReadUiTransition(*node, s.Field, transition);
		bool transitionChanged = Wui::Checkbox(ctx, id("smooth"), row(), T("transition", "Smooth changes"), enabled, theme);
		if (s.ToggleTransition) { enabled = !enabled; transitionChanged = true; s.ToggleTransition = false; }
		const auto curve = [&](const std::string& prefix, std::string& value) {
			std::vector<std::string> choices { "Linear", "EaseInOut" };
			if (std::find(choices.begin(), choices.end(), value) == choices.end()) choices.push_back(value);
			int index = static_cast<int>(std::find(choices.begin(), choices.end(), value) - choices.begin());
			const auto label = T("curve", "Curve");
			const auto curveBox = Wui::SelectorRect(field(prefix, label, title.Tooltip, value), Wui::SelectorUse::Property);
			if (!Wui::Combo(ctx, id(prefix), curveBox, label, choices, index, theme))
				return false;
			value = choices.at(index);
			return true;
		};
		if (enabled)
		{
			const auto duration = field("duration", T("duration", "Duration"), tip, Scalar(transition.DurationMs), "ms");
			transitionChanged |= Number(ctx, id("duration"), duration, transition.DurationMs, 0, 60000, 1, "ms", theme);
			transitionChanged |= curve("ease", transition.Curve);
			transitionChanged |= Wui::Checkbox(ctx, id("game"), row(), T("game", "Use game time"), transition.GameClock, theme);
		}
		if (transitionChanged)
		{
			if (enabled ? WriteUiTransition(*node, s.Field, transition, s.Error) : RemoveUiAnimation(*node, s.Field, {}))
				edited();
		}
		const auto nameBox = field("name", T("clip", "Animation"), T("clipTip", "Use the same name on several controls to play their tracks together."), s.Clip);
		const auto nameId = id("name");
		Wui::TextFieldA11y info { T("clip", "Animation"), "Main" };
		const auto before = s.Clip;
		Wui::TextField(ctx, nameId, nameBox, s.Clip, theme, nullptr, &info);
		if (ctx.Focus() == nameId) ctx.SetTextInputActive(true);
		if (before != s.Clip) { s.Key = 0; s.Playing = s.Preview = false; m_ScreenDirty = true; }
		if (s.Clip.empty() || s.Clip.find_first_of("./\\:") != std::string::npos)
		{
			note(T("nameError", "Enter a clip name without periods, colons or slashes."));
			s.Record = false;
			return;
		}
		UiTimelineTrack track;
		track.Clip = s.Clip;
		track.Property = s.Field;
		const auto* stored = node->FindProp("timeline." + s.Clip + "." + s.Field);
		if (stored && !ReadUiTimelineTrack(*node, *stored, track, s.Error))
		{
			note(s.Error);
			if (button("repair", T("removeTrack", "Remove track"), s.Error) && RemoveUiAnimation(*node, s.Field, s.Clip)) edited();
			return;
		}
		const bool hasTrack = stored != nullptr;
		if (!hasTrack)
		{
			for (const auto& lane : Lanes(m_Document))
				if (lane.Track.Clip == s.Clip)
				{
					track.GameClock = lane.Track.GameClock;
					track.AutoPlay = lane.Track.AutoPlay;
					track.Loop = lane.Track.Loop;
					break;
				}
		}
		const auto save = [&] {
			if (WriteUiTimelineTrack(*node, track, s.Error))
			{
				edited();
				s.Expanded = true;
				s.Preview = true;
				s.Playing = false;
			}
		};
		const auto keyTip = T("keyTip", "Record the current authored value at the playhead. Recording at an existing key replaces its value.");
		bool relative = track.Relative;
		const bool changeBlend = Wui::Checkbox(ctx, id("relative"), row(),
			descriptor.Color ? T("multiply", "Multiply color") : T("offset", "Add to effective value"), relative, theme);
		if (changeBlend && hasTrack) { track.Relative = relative; save(); }
		const bool record = button("add", T("record", "Record key") + " · " + Scalar(std::round(s.TimeMs)) + " ms", keyTip);
		if (record || s.Record || (changeBlend && !hasTrack))
		{
			s.Record = false;
			track.Relative = relative;
			const float at = std::round(s.TimeMs);
			auto key = std::lower_bound(track.Keys.begin(), track.Keys.end(), at, [](const auto& a, float t) { return a.TimeMs < t; });
			const auto value = relative ? (descriptor.Color ? "#FFFFFFFF" : "0") : descriptor.Value;
			if (key == track.Keys.end() || key->TimeMs != at) key = track.Keys.insert(key, { at, value });
			else key->Value = value;
			s.Key = static_cast<int>(key - track.Keys.begin());
			save();
		}
		if (track.Keys.empty()) { if (!s.Error.empty()) note(s.Error); return; }
		std::vector<std::string> times;
		for (const auto& key : track.Keys) times.push_back(Scalar(key.TimeMs) + " ms");
		s.Key = std::clamp(s.Key, 0, static_cast<int>(times.size()) - 1);
		const auto keyLabel = T("key", "Keyframe");
		const auto keyBox = Wui::SelectorRect(field("key", keyLabel, keyTip, times[s.Key]), Wui::SelectorUse::Property);
		if (Wui::Combo(ctx, id("key"), keyBox, keyLabel, times, s.Key, theme))
		{
			s.TimeMs = track.Keys.at(s.Key).TimeMs;
			s.Preview = s.Expanded = m_ScreenDirty = true;
			s.Playing = false;
		}
		auto& key = track.Keys.at(s.Key);
		const auto suffix = s.Clip + "/" + s.Field + "/" + std::to_string(s.Key);
		const auto tbox = field("at", T("time", "Time"), keyTip, Scalar(key.TimeMs), "ms");
		const float earliest = s.Key ? track.Keys[s.Key - 1].TimeMs + 1 : 0;
		const float latest = s.Key + 1 < int(track.Keys.size()) ? track.Keys[s.Key + 1].TimeMs - 1 : 3600000.f;
		if (earliest <= latest && Number(ctx, id("at/" + suffix), tbox, key.TimeMs, earliest, latest, 1, "ms", theme))
		{
			s.TimeMs = key.TimeMs;
			s.RangeMs = std::max(s.RangeMs, s.TimeMs);
			save();
		}
		const auto valueBox = field("value", T("value", "Key value"), s.Field, key.Value, descriptor.Unit);
		if (descriptor.Color)
		{
			Wui::WuiColor c;
			Wui::ParseComponentColor(key.Value, c);
			glm::vec4 rgba {c.R, c.G, c.B, c.A};
			if (Wui::ColorField(ctx, id("value/" + suffix), valueBox, rgba, theme))
			{
				key.Value = Wui::FormatComponentColor({rgba.r, rgba.g, rgba.b, rgba.a});
				s.TimeMs = key.TimeMs;
				save();
			}
		}
		else
		{
			float value = std::strtof(key.Value.c_str(), nullptr);
			const float span = descriptor.Max - descriptor.Min;
			if (Number(ctx, id("value/" + suffix), valueBox, value, relative ? -span : descriptor.Min,
				relative ? span : descriptor.Max, descriptor.Step, descriptor.Unit, theme))
			{
				key.Value = Scalar(descriptor.Integer ? std::round(value) : value);
				s.TimeMs = key.TimeMs;
				save();
			}
		}
		if (curve("keyCurve", track.Curve)) save();
		const auto clockTip = T("clockTip", "These options apply to all tracks in the same clip.");
		const bool options = Wui::Checkbox(ctx, id("clipClock"), row(), T("gameClip", "Game time for clip"), track.GameClock, theme);
		const bool loop = Wui::Checkbox(ctx, id("loop"), row(), T("loop", "Loop clip"), track.Loop, theme);
		const bool autoPlay = Wui::Checkbox(ctx, id("auto"), row(), T("auto", "Play when page opens"), track.AutoPlay, theme);
		if (options || loop || autoPlay)
		{
			CommitNodeEdit();
			const auto original = m_Document;
			auto candidate = original;
			std::string error;
			candidate.ForEachNode([&](UiNode& item, const std::string&) {
				for (const auto& prop : item.Props)
				{
					if (!error.empty() || prop.Name.rfind("timeline." + s.Clip + ".", 0) != 0) continue;
					UiTimelineTrack next;
					if (!ReadUiTimelineTrack(item, prop, next, error)) return;
					next.GameClock = track.GameClock;
					next.AutoPlay = track.AutoPlay;
					next.Loop = track.Loop;
					if (!WriteUiTimelineTrack(item, next, error)) return;
				}
			});
			if (error.empty())
			{
				m_Document = std::move(candidate);
				m_ScreenDirty = true;
				PushDocumentUndo(clockTip, original);
			}
			else s.Error = error;
			return;
		}
		const bool removeKey = button("delete", T("removeKey", "Delete keyframe"), keyTip);
		const bool removeTrack = button("remove", T("removeTrack", "Remove track"), clockTip);
		if (removeTrack || (removeKey && track.Keys.size() == 1))
		{
			if (RemoveUiAnimation(*node, track.Property, track.Clip)) edited();
			s.Key = 0;
		}
		else if (removeKey) { track.Keys.erase(track.Keys.begin() + s.Key); save(); }
		if (!s.Error.empty()) note(s.Error);
	}

	float UiDesignerPanel::DrawTimeline(Wui::WuiContext& ctx, const Rect& rect, PanelHost& host)
	{
		if (rect.W < 120 || rect.H < 100) return 0;
		if (!m_Timeline) m_Timeline = std::make_shared<TimelineEditor>();
		auto& s = *m_Timeline;
		s.Select(m_Path, m_Document);
		const auto& theme = host.Theme();
		const auto id = [&](const std::string& key) { return s.Id("lane/" + key); };
		const bool expanded = s.Expanded && rect.H >= 228 && rect.W >= 288;
		const float height = expanded ? 180.f : 28.f;
		const Rect dock {rect.X, rect.Y + rect.H - height, rect.W, height};
		Wui::ClipScope clip(ctx, dock);
		Wui::PanelBackground(ctx, dock, theme.CardBg);
		const float x = dock.X + 4, end = dock.X + dock.W - 4;
		const float top = dock.Y + 4;
		const auto title = T("timeline", "Timeline");
		const auto toggle = Wui::ButtonEx(ctx, id("show"), {x, top, expanded ? 92.f : dock.W - 8, 20},
			(expanded ? "− " : "+ ") + title, theme, rect.H >= 228 && rect.W >= 288, false,
			T("timelineTip", "Scrub to inspect a frame without firing actions. Record keys in the property inspector."));
		if (toggle)
		{
			s.Expanded = !s.Expanded;
			s.Playing = s.Preview = false;
			m_ScreenDirty = true;
			s.Last = {};
		}
		if (!expanded) return height;
		const auto now = std::chrono::steady_clock::now();
		const float dt = s.Frame == ctx.Frame() || !s.Last.time_since_epoch().count() ? 0 :
			std::clamp(std::chrono::duration<float>(now - s.Last).count(), 0.f, 0.25f);
		s.Frame = ctx.Frame();
		s.Last = now;
		std::string problem;
		auto lanes = Lanes(m_Document, &problem);
		std::vector<std::string> choices;
		for (const auto& lane : lanes)
			if (std::find(choices.begin(), choices.end(), lane.Track.Clip) == choices.end()) choices.push_back(lane.Track.Clip);
		if (std::find(choices.begin(), choices.end(), s.Clip) == choices.end()) choices.push_back(s.Clip);
		int index = static_cast<int>(std::find(choices.begin(), choices.end(), s.Clip) - choices.begin());
		const auto comboLabel = T("clip", "Animation");
		const float transport = 4 * 32.f;
		const auto clipBox = Wui::SelectorRect({x + 96, top, end - x - 96 - transport, 20}, Wui::SelectorUse::Toolbar);
		if (Wui::SearchableCombo(ctx, id("clips"), clipBox,
			comboLabel, choices, index, theme) && index >= 0 && static_cast<size_t>(index) < choices.size())
		{
			s.Clip = choices[index];
			s.TimeMs = 0;
			s.First = 0;
			s.Preview = s.Playing = false;
			m_ScreenDirty = true;
		}
		lanes.erase(std::remove_if(lanes.begin(), lanes.end(), [&](const auto& lane) {
			return lane.Track.Clip != s.Clip;
		}), lanes.end());
		float duration = 0;
		for (const auto& lane : lanes) duration = std::max(duration, lane.Track.Keys.back().TimeMs);
		const bool loop = !lanes.empty() && lanes.front().Track.Loop;
		auto transportButton = [&](int pos, const char* icon, const std::string& tip, bool enabled) {
			return Wui::ButtonEx(ctx, id("transport" + std::to_string(pos)),
				{clipBox.X + clipBox.W + 4 + pos * 32, top, 28, 20}, icon, theme, enabled, false, tip);
		};
		const auto seek = [&](float time) {
			s.TimeMs = std::clamp(time, 0.f, 3600000.f);
			s.Playing = false;
			s.Preview = m_ScreenDirty = true;
		};
		const bool play = transportButton(0, "▶", T("play", "Play forward"), duration > 0 && !m_PreviewReducedMotion);
		const bool reverse = transportButton(1, "◀", T("reverse", "Play backward"), duration > 0 && !m_PreviewReducedMotion);
		if (play || reverse)
		{
			if (!s.Preview || (play && s.TimeMs >= duration) || (reverse && s.TimeMs <= 0))
				s.TimeMs = reverse ? duration : 0;
			s.Playing = s.Preview = m_ScreenDirty = true;
			s.Reverse = reverse;
		}
		if (transportButton(2, "Ⅱ", T("pause", "Pause at the current frame"), s.Playing)) s.Playing = false;
		if (transportButton(3, "■", T("stop", "Stop and restore the current authored values"), s.Preview) ||
			(s.Preview && m_PreviewReducedMotion))
		{
			s.TimeMs = 0;
			s.Preview = s.Playing = false;
			m_ScreenDirty = true;
		}
		if (s.Playing && m_Drag == CanvasDrag::None)
		{
			s.TimeMs += (s.Reverse ? -1 : 1) * 1000 * dt;
			if (duration <= 0 || (s.Reverse ? s.TimeMs <= 0 : s.TimeMs >= duration))
			{
				if (loop && duration > 0)
				{
					s.TimeMs = std::fmod(s.TimeMs, duration);
					if (s.TimeMs < 0) s.TimeMs += duration;
				}
				else
				{
					s.TimeMs = s.Reverse ? 0 : duration;
					s.Playing = false;
				}
			}
			m_ScreenDirty = true;
		}
		const float labels = std::clamp(std::floor(dock.W * 0.28f / 4) * 4, 88.f, 196.f);
		const float left = x + labels + 4;
		const float width = end - left;
		s.RangeMs = std::max({1.f, s.RangeMs, duration});
		float at = s.TimeMs;
		if (Number(ctx, id("at"), {x, top + 24, labels - 28, 20}, at, 0.f, 3600000.f, 1, "ms", theme))
		{
			s.RangeMs = std::max(s.RangeMs, at);
			seek(at);
		}
		const float before = at;
		Wui::SliderFloat(ctx, id("ruler"), {left, top + 24, width, 20}, at, 0, s.RangeMs, theme);
		if (before != at) seek(std::round(at));
		const float handleW = 20;
		const auto px = [&](float t) { return left + (width - handleW) * std::clamp(t / s.RangeMs, 0.f, 1.f); };
		if (lanes.empty())
		{
			const auto hint = !problem.empty() ? problem : T("empty", "Choose a control, then record a key with the diamond next to a property.");
			Wui::LabelWrapped(ctx, { x + 8, top + 60 }, hint, end - x - 16,
				problem.empty() ? theme.TextMuted : theme.Warning, theme.FontSizeSmall, theme, 4);
		}
		const size_t visibleRows = 4;
		const auto last = lanes.size() > visibleRows ? lanes.size() - visibleRows : 0;
		s.First = std::min(s.First, last);
		if (ctx.IsHovered(dock) && ctx.Input().Wheel && last)
		{
			if (ctx.Input().Wheel > 0 && s.First) --s.First;
			if (ctx.Input().Wheel < 0 && s.First < last) ++s.First;
		}
		for (size_t i = s.First; i < lanes.size() && i < s.First + visibleRows; ++i)
		{
			const auto& lane = lanes[i];
			const auto& track = lane.Track;
			const float y = top + 48 + float(i - s.First) * 24;
			const auto channel = lane.Id + "." + track.Property;
			const auto select = [&] {
				CommitNodeEdit();
				ClearSelection();
				m_SelectedId = lane.Id;
				s.NodeId = lane.Id;
				s.Field = track.Property;
				s.Open = true;
				s.Key = 0;
			};
			if (Wui::ButtonEx(ctx, id("select/" + channel), {x, y, labels, 20},
				Wui::EllipsizeMiddleToWidth(ctx, channel, labels - 12, theme.FontSizeSmall),
				theme, true, m_SelectedId == lane.Id && s.Field == track.Property, channel)) select();
			Wui::PanelBackground(ctx, {left, y + 8, width, 4}, theme.TrackBg);
			const float first = px(track.Keys.front().TimeMs), final = px(track.Keys.back().TimeMs);
			Wui::PanelBackground(ctx, {first + 8, y + 8, std::max(4.f, final - first), 4}, theme.Selection);
			Wui::PanelBackground(ctx, {px(s.TimeMs) + 8, y, 4, 20}, theme.Accent);
			float previous = left - handleW;
			for (size_t n = 0; n < track.Keys.size(); ++n)
			{
				const auto& key = track.Keys[n];
				const float position = px(key.TimeMs);
				// Closely spaced keys share a cell. The inspector's time list
				// always exposes every key at full precision.
				if (position < previous + handleW) continue;
				previous = position;
				if (Wui::ButtonEx(ctx, id(channel + "/" + std::to_string(n)), {position, y, handleW, 20},
					"◆", theme, true, std::abs(s.TimeMs - key.TimeMs) < 0.5f,
					Scalar(key.TimeMs) + " ms · " + key.Value))
				{
					select();
					s.Key = static_cast<int>(n);
					seek(key.TimeMs);
				}
			}
		}
		const float footerY = top + 148;
		if (Wui::ButtonEx(ctx, id("up"), {x, footerY, 24, 20}, "↑", theme, s.First > 0, false,
			T("up", "Previous track"))) --s.First;
		if (Wui::ButtonEx(ctx, id("down"), {x + 28, footerY, 24, 20}, "↓", theme, s.First < last, false,
			T("down", "Next track"))) ++s.First;
		const auto progress = std::to_string(lanes.size()) + " · " + Scalar(duration) + " ms";
		Wui::Label(ctx, {x + 56, footerY + 4}, Wui::EllipsizeMiddleToWidth(ctx,
			problem.empty() ? progress : problem, std::max(0.f, end - x - 200), theme.FontSizeCaption),
			problem.empty() ? theme.TextMuted : theme.Warning, theme.FontSizeCaption);
		if (Wui::ButtonEx(ctx, id("fit"), {end - 136, footerY, 64, 20}, T("fit", "Fit"), theme, duration > 0, false,
			T("fitTip", "Fit ruler to the entire animation.")))
		{
			s.RangeMs = duration;
			if (s.TimeMs > duration) seek(duration);
		}
		if (Wui::ButtonEx(ctx, id("more"), {end - 68, footerY, 68, 20}, "×2", theme, s.RangeMs < 3600000, false,
			T("more", "Double the visible time range."))) s.RangeMs = std::min(3600000.f, 2 * s.RangeMs);
		return height;
	}
}
