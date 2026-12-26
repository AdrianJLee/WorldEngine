#include "wldpch.h"
#include "WUI/Panels/NetworkPanel.h"

#include "App/NetworkPlaySession.h"
#include "World/Utils/Paths.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <type_traits>

namespace World
{
	namespace
	{
		using Phase = NetworkPlaySession::Phase;
		using Wui::Tr;
		using Wui::WuiRect;
		using Wui::HashId;

		std::string PublishError(NetworkPublish::Error error)
		{
			using Error = NetworkPublish::Error;
			switch (error)
			{
				case Error::Project: return Tr("panel.network.no_project", "Open a project with a project.we.yaml manifest first.");
				case Error::Python: return Tr("panel.network.publish.python", "Configure the editor with Python 3.10 or later installed outside the project, then rebuild.");
				case Error::Tool: return Tr("panel.network.publish.tool", "Restore the engine's tools/network folder outside the project.");
				case Error::Build: return Tr("panel.network.publish.build", "Build WorldServer and its Game.dll beside this editor build. Client and host also need Runtime.");
				case Error::Module: return Tr("panel.network.publish.origin", "Game.source does not match the selection. Choose the matching game module or rebuild WorldServer for this project.");
				case Error::Destination: return Tr("panel.network.publish.destination", "Check write access. Use ordinary directories under local/ and an unlinked protocol file.");
				case Error::Launch: return Tr("panel.network.publish.launch", "Could not run the publishing tools. Check the configured Python and temporary directory.");
				case Error::Protocol: return Tr("panel.network.publish.protocol_error", "Check the saved protocol and @net declarations for conflicts, then generate the protocol again.");
				case Error::Package: return Tr("panel.network.publish.package_error", "Packaging failed. Check the startup level and assets, rebuild matching binaries and check free disk space.");
				case Error::Inventory: return Tr("panel.network.publish.inventory_error", "Could not verify network.files.json. Do not distribute this output.");
				default: return {};
			}
		}

		std::string StateName(const std::string& state)
		{
			if (state == "waiting") return Tr("panel.network.waiting", "Waiting");
			if (state == "playing") return Tr("panel.network.playing", "Playing");
			if (state == "connecting") return Tr("panel.network.connecting", "Connecting");
			if (state == "failed") return Tr("panel.network.failed", "Failed");
			if (state == "offline") return Tr("panel.network.offline", "Offline");
			return Tr("panel.network.starting", "Starting");
		}

		std::string PhaseName(Phase phase)
		{
			switch (phase)
			{
				case Phase::Starting: return Tr("panel.network.starting", "Starting");
				case Phase::Connecting: return Tr("panel.network.connecting", "Connecting");
				case Phase::Running: return Tr("panel.network.running", "Running");
				case Phase::Stopping: return Tr("panel.network.stopping", "Stopping");
				default: return Tr("panel.network.idle", "Idle");
			}
		}

		std::string RouteName(const std::string& route)
		{
			if (route == "direct") return Tr("panel.network.direct", "Direct");
			if (route == "relay") return Tr("panel.network.relay", "Relay");
			return Tr("panel.network.unknown", "Unknown route");
		}

		void FitText(Wui::WuiContext& ctx, const WuiRect& bounds, const std::string& value,
			const Wui::WuiColor& color, float size)
		{
			if (bounds.W <= 0) return;
			const auto visible = Wui::EllipsizeMiddleToWidth(ctx, value, bounds.W, size);
			Wui::Label(ctx, { bounds.X, bounds.Y + (bounds.H - size) * 0.5f }, visible, color, size);
			if (value != visible) Wui::Tooltip(ctx, bounds, value);
		}

		void Describe(Wui::WuiId id, const std::string& label, const std::string& tip)
		{
			auto& access = Wui::WuiAccessibility::Get();
			if (!access.Enabled())
				return;
			if (const auto* node = access.Find(id))
			{
				auto field = *node;
				field.Label = label;
				field.Tooltip = tip;
				access.Register(field);
			}
		}

		void Readout(const std::string& id, const WuiRect& rect, const std::string& label,
			const std::string& value, const std::string& states = {})
		{
			auto& access = Wui::WuiAccessibility::Get();
			if (!access.Enabled())
				return;
			Wui::WuiAccessNode node;
			node.Id = HashId(id.c_str());
			node.Window = access.CurrentWindow();
			node.Panel = access.CurrentPanel();
			node.Kind = "label";
			node.Label = label;
			node.Value = value;
			node.States = states;
			node.Interactive = false;
			node.Localized = true;
			node.Rect = rect;
			access.Register(node);
		}
	}

	bool NetworkPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		return (m_Page == 1 || m_Page == 2) && m_Rules.OnShortcut(keyCode, ctrl, shift, alt);
	}

	void NetworkPanel::DrawDiagnostics(Wui::WuiContext& ctx, const WuiRect& rect, const Wui::WuiTheme& theme)
	{
		using Clock = std::chrono::steady_clock;
		using std::to_string;
		const float pad = theme.Pad, gap = theme.PadSmall, height = theme.ControlHeight;
		const float step = height + gap, x = rect.X + pad, width = rect.W - pad * 2;
		const float body = theme.FontSizeBody, small = theme.FontSizeSmall;
		float y = rect.Y + pad;
		if (width < height * 4 || rect.H <= step + pad * 2) return;
		const auto& settings = m_Session.Settings();
		const auto& trace = m_Session.Trace();
		const auto title = Tr("panel.network.trace.title", "Diagnostics");
		const auto message = [&](const char* id, const std::string& value, const Wui::WuiColor& color)
		{
			const float h = Wui::LabelWrapped(ctx, { x, y }, value, width, color, body, theme, gap);
			Readout(id, { x, y, width, h }, title, value);
		};
		if (m_Session.State() != Phase::Idle || trace.Sources.empty())
		{
			m_Playing = false;
			const auto hint = m_Session.State() != Phase::Idle && settings.RecordTrace
				? Tr("panel.network.trace.running", "Recording locally. Stop all processes on the Session tab to inspect the traces.")
				: m_Session.State() != Phase::Idle
					? Tr("panel.network.trace.stopped_only", "Stop the session before opening a recording.")
					: Tr("panel.network.trace.empty", "No recording available. Enable Record on the Session tab, start a session, then stop it.");
			message("network.trace.hint", hint, theme.TextMuted);
			return;
		}
		std::vector<std::string> roles;
		for (const auto& name : trace.Sources)
			roles.push_back(name == "host" ? Tr("panel.network.host", "Host")
				: name == "server" ? Tr("panel.network.server", "Dedicated")
				: Tr("panel.network.client", "Client") + " " + name.substr(name.find('-') + 1));
		int source = trace.Selected;
		const auto load = trace.Frames.empty() ? Tr("panel.network.trace.load", "Load")
			: Tr("panel.network.trace.reload", "Reload");
		const float loadW = std::min(width * 0.4f, std::max(height * 3, ctx.MeasureTextWidth(load, body) + pad * 3));
		const WuiRect combo { x, y, width - loadW - pad, height };
		const auto sourceLabel = Tr("panel.network.trace.source", "Recorded process");
		const auto path = "local/network-play/" + trace.Run + "/" + trace.Sources[source] + ".jsonl";
		if (trace.Loading)
		{
			message("network.trace.loading", Tr("panel.network.trace.loading", "Reading the recording..."), theme.TextMuted);
			return;
		}
		const bool selected = Wui::Combo(ctx, HashId("network.trace.source"), combo, sourceLabel, roles, source, theme);
		Describe(HashId("network.trace.source"), sourceLabel, path);
		Wui::Tooltip(ctx, combo, path);
		const bool requested = Wui::ButtonEx(ctx, HashId("network.trace.load"),
			{ x + width - loadW, y, loadW, height }, load, theme, true, trace.Frames.empty(),
			Tr("panel.network.trace.load_tip", "Read this process's latest recording from disk. Start at its last sample."));
		y += step;
		if (requested || selected)
		{
			m_TraceScroll = 0;
			m_TraceMs = INT64_MAX;
			m_Playing = false;
			m_Filter.clear();
			m_Session.LoadTrace(source);
			return;
		}
		const WuiRect fileRow { x, y, width, height };
		FitText(ctx, fileRow, path, theme.TextMuted, small);
		Readout("network.trace.file", fileRow, sourceLabel, path, trace.Sources[source]);
		y += step;
		if (!trace.Error.empty())
		{
			message("network.trace.error", trace.Error, theme.Danger);
			return;
		}
		if (trace.Frames.empty()) return;

		const auto& frames = trace.Frames;
		const int64_t duration = frames.back().ElapsedMs;
		const auto now = Clock::now();
		if (m_Playing)
			m_TraceMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_PlayStart).count();
		m_TraceMs = std::clamp<int64_t>(m_TraceMs, 0, duration);
		if (m_TraceMs == duration) m_Playing = false;
		const auto play = m_Playing ? Tr("panel.network.trace.pause", "Pause") : Tr("panel.network.trace.play", "Replay");
		const float playW = std::min(width * 0.36f, height * 4);
		const bool canPlay = frames.size() > 1 && duration > 0;
		const auto playHint = canPlay ? Tr("panel.network.trace.play_tip", "Replay these counters in real time. This does not run the game.")
			: Tr("panel.network.trace.single", "This recording has a single sample.");
		if (Wui::ActionButton(ctx, HashId("network.trace.play"), { x, y, playW, height }, play, theme, canPlay, playHint))
		{
			m_Playing = !m_Playing;
			if (m_TraceMs == duration) m_TraceMs = 0;
			m_PlayStart = now - std::chrono::milliseconds(m_TraceMs);
		}
		const float unit = ctx.MeasureTextWidth("ms", small) + gap;
		const float numberW = std::min(width * 0.36f, height * 5);
		const WuiRect number { x + width - unit - numberW, y, numberW, height };
		const WuiRect slider { x + playW + pad, y, number.X - (x + playW + pad * 2), height };
		const auto timeLabel = Tr("panel.network.trace.time", "Elapsed time");
		const auto timeHint = Tr("panel.network.trace.seek_tip", "Drag or enter milliseconds to inspect the last sample at or before that time.");
		if (canPlay)
		{
			float target = static_cast<float>(m_TraceMs);
			if (slider.W > pad * 2)
			{
				Wui::SliderFloat(ctx, HashId("network.trace.slider"), slider, target, 0, static_cast<float>(duration), theme);
				Describe(HashId("network.trace.slider"), timeLabel, timeHint);
				Wui::Tooltip(ctx, slider, timeHint);
				if (target != static_cast<float>(m_TraceMs))
				{
					m_TraceMs = std::clamp<int64_t>(std::llround(target), 0, duration);
					m_Playing = false;
				}
			}
			if (Wui::DragInt(ctx, HashId("network.trace.time"), number, m_TraceMs, 0, duration, theme)
				|| (ctx.IsHovered(number) && ctx.Input().MouseClicked[0])) m_Playing = false;
			Describe(HashId("network.trace.time"), timeLabel, timeHint);
			Wui::Tooltip(ctx, number, timeHint);
		}
		else
		{
			FitText(ctx, number, to_string(m_TraceMs), theme.Text, body);
			Readout("network.trace.time", number, timeLabel, to_string(m_TraceMs));
		}
		FitText(ctx, { number.X + number.W + gap, y, unit, height }, "ms", theme.TextMuted, small);
		y += step + gap;

		const auto upper = std::upper_bound(frames.begin(), frames.end(), m_TraceMs,
			[](int64_t time, const auto& f) { return time < f.ElapsedMs; });
		const size_t index = upper == frames.begin() ? 0 : static_cast<size_t>(upper - frames.begin() - 1);
		const auto& frame = frames[index];
		const auto& previous = index ? frames[index - 1] : frame;
		const auto rate = [&](uint64_t total, uint64_t before)
		{
			const uint32_t ms = frame.ElapsedMs - previous.ElapsedMs;
			if (ms == 0 || total < before) return std::string("-");
			char value[40] {};
			std::snprintf(value, sizeof(value), "%.0f", static_cast<double>(total - before) * 1000.0 / ms);
			return std::string(value);
		};
		const auto matches = [&](const NetworkPlaySession::Traffic& b)
		{
			return m_Filter.empty() || to_string(b.Peer).find(m_Filter) != std::string::npos
				|| to_string(b.Id).find(m_Filter) != std::string::npos || to_string(b.Object).find(m_Filter) != std::string::npos;
		};
		const float scrollW = pad + gap, lineW = width - scrollW - gap;
		const auto visible = std::count_if(frame.Buckets.begin(), frame.Buckets.end(), matches);
		const float rowH = 3 * height + pad + gap;
		const auto readouts = 6 + (frame.Truncated ? 1 : 0) + (frame.FixedSamples ? 1 : 0);
		const float filterH = step + gap;
		const float contentH = step * readouts + filterH + std::max(height, rowH * static_cast<float>(visible));
		const WuiRect viewport { x, y, width, rect.Y + rect.H - pad - y };
		if (viewport.H <= 0) return;
		Wui::BeginScrollArea(ctx, viewport, contentH, m_TraceScroll, theme, HashId("network.trace.scroll"));
		y -= m_TraceScroll;
		const auto line = [&](const std::string& id, const std::string& text, const Wui::WuiColor& color)
		{
			const WuiRect bounds { x, y, lineW, height };
			FitText(ctx, bounds, text, color, body);
			Readout(id, bounds, title, text, frame.State);
			y += step;
		};
		line("network.trace.sample", Wui::TrFormat("panel.network.trace.sample",
			"{time} / {end} ms    Tick {tick}    Scene {scene}    {state}",
			{ { "time", to_string(frame.ElapsedMs) }, { "end", to_string(duration) }, { "tick", to_string(frame.Tick) },
			  { "scene", to_string(frame.Scene) }, { "state", StateName(frame.State) } }), theme.Text);
		line("network.trace.wire_version", Wui::TrFormat("panel.network.trace.wire_version",
			"Game protocol version    {version}",
			{ { "version", frame.WireVersion ? to_string(*frame.WireVersion)
				: Tr("panel.network.trace.unknown_version", "Unknown") } }), theme.Text);
		line("network.trace.connection", Wui::TrFormat("panel.network.trace.connection",
			"{route}    RTT {rtt} ms    Local ID {local}    Ready {ready}/{players}",
			{ { "route", RouteName(frame.Route) }, { "rtt", to_string(frame.Rtt) }, { "local", to_string(frame.Local) },
			  { "ready", to_string(frame.Ready) }, { "players", to_string(frame.Players) } }), theme.Text);
		line("network.trace.bytes", Wui::TrFormat("panel.network.trace.bytes",
			"RX {in} B ({rx} B/s)    TX {out} B ({tx} B/s)",
			{ { "in", to_string(frame.Received) }, { "rx", rate(frame.Received, previous.Received) },
			  { "out", to_string(frame.Sent) }, { "tx", rate(frame.Sent, previous.Sent) } }), theme.Text);
		line("network.trace.health", Wui::TrFormat("panel.network.trace.health",
			"Queue {queue} B    Dropped {drop}    Rejected {reject}",
			{ { "queue", to_string(frame.Queued) }, { "drop", to_string(frame.Dropped) }, { "reject", to_string(frame.Rejected) } }),
			frame.Dropped || frame.Rejected ? theme.Warning : theme.Text);
		if (frame.FixedSamples)
		{
			const auto milliseconds = [](uint64_t us)
			{
				char value[32] {};
				std::snprintf(value, sizeof(value), "%.3f", static_cast<double>(us) / 1000.0);
				return std::string(value);
			};
			line("network.trace.fixed", Wui::TrFormat("panel.network.trace.fixed",
				"Fixed step    p95 {p95} ms    p99 {p99} ms    {samples} samples",
				{ { "p95", milliseconds(frame.FixedP95Us) }, { "p99", milliseconds(frame.FixedP99Us) },
				  { "samples", to_string(frame.FixedSamples) } }), theme.Text);
		}
		line("network.trace.corrections", Wui::TrFormat("panel.network.trace.corrections",
			"Prediction corrections {count}    Peak {distance} mm",
			{ { "count", to_string(frame.Corrections) }, { "distance", to_string(frame.PeakCorrectionMm) } }), theme.Text);
		if (frame.Truncated)
			line("network.trace.truncated", Tr("panel.network.trace.truncated", "Showing only the first 128 traffic groups."), theme.Warning);
		const Wui::TextFieldA11y filterInfo { Tr("panel.network.trace.filter", "Filter traffic"),
			Tr("panel.network.trace.placeholder", "Filter by peer, message or field ID, or object ID") };
		const float labelW = std::min(lineW * 0.36f, ctx.MeasureTextWidth(filterInfo.Label, body));
		const WuiRect filter { x + labelW + pad, y, lineW - labelW - pad, height };
		FitText(ctx, { x, y, labelW, height }, filterInfo.Label, theme.Text, body);
		const auto filterId = HashId("network.trace.filter");
		Wui::TextField(ctx, filterId, filter, m_Filter, theme, nullptr, &filterInfo);
		if (m_Filter.empty() && ctx.Focus() != filterId)
			FitText(ctx, { filter.X + pad, y, filter.W - 2 * pad, height }, filterInfo.Placeholder, theme.TextMuted, small);
		if (ctx.Focus() == filterId) ctx.SetTextInputActive(true, true);
		const auto filterTip = Tr("panel.network.trace.filter_tip",
			"Match any part of an ID. Leave blank for all traffic. ID 0 groups internal protocol messages.");
		Describe(filterId, filterInfo.Label, filterTip);
		Wui::Tooltip(ctx, filter, filterTip);
		y += filterH;
		size_t rowIndex = 0;
		for (const auto& b : frame.Buckets)
		{
			if (!matches(b)) continue;
			const auto key = "network.trace.bucket." + to_string(rowIndex++);
			const WuiRect row { x, y, lineW, rowH - gap };
			y += rowH;
			if (row.Y + row.H < viewport.Y || row.Y > viewport.Y + viewport.H) continue;
			Wui::PanelBackground(ctx, row, theme.CardBg, theme.Radius);
			const auto identity = Wui::TrFormat("panel.network.trace.identity",
				"Peer {peer}    Message / field {id}    Object {object}",
				{ { "peer", to_string(b.Peer) }, { "id", to_string(b.Id) }, { "object", to_string(b.Object) } });
			const auto before = std::find_if(previous.Buckets.begin(), previous.Buckets.end(), [&](const auto& other)
			{
				return b.Peer == other.Peer && b.Id == other.Id && b.Object == other.Object;
			});
			const auto bytes = Wui::TrFormat("panel.network.trace.bytes", "RX {in} B ({rx} B/s)    TX {out} B ({tx} B/s)",
				{ { "in", to_string(b.In) }, { "rx", rate(b.In, before == previous.Buckets.end() ? 0 : before->In) },
				  { "out", to_string(b.Out) }, { "tx", rate(b.Out, before == previous.Buckets.end() ? 0 : before->Out) } });
			const auto sync = Wui::TrFormat("panel.network.trace.sync", "Baselines {base}    Deltas {delta}    Resyncs {resync}",
				{ { "base", to_string(b.Baseline) }, { "delta", to_string(b.Delta) }, { "resync", to_string(b.Resync) } });
			WuiRect detail { x + pad, row.Y + gap, lineW - pad * 2, height };
			FitText(ctx, detail, identity, theme.Text, body);
			detail.Y += height;
			FitText(ctx, detail, bytes, theme.TextMuted, small);
			detail.Y += height;
			FitText(ctx, detail, sync, theme.TextMuted, small);
			Readout(key, row, identity, identity + "    " + bytes + "    " + sync);
		}
		if (!rowIndex)
			line("network.trace.no_match", Tr("panel.network.trace.no_match", "No matching traffic in this sample."), theme.TextMuted);
		Wui::EndScrollArea(ctx);
		if (contentH > viewport.H)
			Wui::ScrollBar(ctx, HashId("network.trace.bar"), { x + width - scrollW, viewport.Y, scrollW, viewport.H },
				contentH, viewport.H, m_TraceScroll, theme);
	}

	void NetworkPanel::DrawPublish(Wui::WuiContext& ctx, const WuiRect& rect, const Wui::WuiTheme& theme, bool editable)
	{
		using State = NetworkPublish::Phase;
		const float pad = theme.Pad, gap = theme.PadSmall, h = theme.ControlHeight, step = h + gap;
		const float small = theme.FontSizeSmall, body = theme.FontSizeBody;
		const float x = rect.X + pad, width = rect.W - pad * 2;
		float y = rect.Y + pad;
		if (width <= h * 4 || rect.H < step + pad * 2) return;
		const auto current = m_Publish.State();
		const bool busy = m_Publish.Busy();
		const auto& result = m_Publish.Last();
		const bool success = current == State::Published || current == State::Compiled;
		const bool dirty = m_Rules.Dirty(false) || m_Rules.Dirty(true);
		const auto blocked = busy ? Tr("panel.network.publish.busy", "Wait for the current operation to finish.")
			: !editable ? Tr("panel.network.publish.locked", "Stop Play, simulation and network sessions before publishing.")
			: dirty ? Tr("panel.network.publish.dirty", "Save or discard unsaved protocol and service changes first.") : std::string{};
		const auto title = Tr("panel.network.publish.title", "Publish");
		const auto generate = Tr("panel.network.publish.compile", "Generate protocol");
		const auto actionWidth = [&](const std::string& label)
		{
			return std::min((width - gap) * 0.5f, std::max(4 * h, ctx.MeasureTextWidth(label, body) + 3 * pad));
		};
		const float publishW = actionWidth(title), compileW = actionWidth(generate);
		const float toolX = x + width - publishW - gap - compileW;
		const bool stack = toolX - x < h * 6;
		const WuiRect status { x, y, stack ? width : toolX - x - pad, h };
		const char* state = "ready";
		std::string text;
		switch (current)
		{
			case State::Publishing: state = "publishing"; text = Tr("panel.network.publish.publishing", "Publishing..."); break;
			case State::Compiling: state = "compiling"; text = Tr("panel.network.publish.compiling", "Generating..."); break;
			case State::Published: state = "published"; text = Tr("panel.network.publish.published", "Published"); break;
			case State::Compiled: state = "compiled"; text = Tr("panel.network.publish.compiled", "Protocol checked"); break;
			case State::Failed: state = "failed"; text = Tr("panel.network.failed", "Failed"); break;
			default: text = Tr("panel.network.publish.ready", "Ready to publish"); break;
		}
		FitText(ctx, status, text, current == State::Failed ? theme.Danger : success ? theme.Success : theme.Text, body);
		Readout("network.publish.status", status, title, text, state);
		if (stack) y += step;
		const auto action = [&](const char* key, const WuiRect& bounds, const std::string& label, const std::string& tip, bool primary)
		{
			const auto shown = Wui::EllipsizeMiddleToWidth(ctx, label, bounds.W - pad * 2, body);
			const auto& hint = blocked.empty() ? tip : blocked;
			const bool pressed = Wui::ButtonEx(ctx, HashId(key), bounds, shown, theme, blocked.empty(), primary, hint);
			Describe(HashId(key), label, hint);
			return pressed;
		};
		const bool compile = action("network.publish.compile", { toolX, y, compileW, h }, generate,
			Tr("panel.network.publish.compile_tip", "Check saved rules and update network.generated.json from C++ and Luau @net declarations. Does not build game binaries."), false);
		const bool submit = action("network.publish.submit", { x + width - publishW, y, publishW, h }, title,
			Tr("panel.network.publish.submit_tip", "Package this role from saved assets and the project startup level. Each run creates a new local folder."), true);
		y += step + gap;
		const WuiRect viewport { x, y, width, rect.Y + rect.H - pad - y };
		if (viewport.H <= 0) return;
		const float barW = pad + gap;
		const float w = width - barW - gap;
		const float labelW = std::min(w * 0.3f, pad * 14);
		const bool stackedFields = w - labelW - pad < h * 10;
		const std::vector<std::string> roles { Tr("panel.network.client", "Client"), Tr("panel.network.host", "Host"), Tr("panel.network.server", "Dedicated") };
		const std::vector<std::string> modules { Tr("panel.network.publish.skeleton", "Engine skeleton"), Tr("panel.network.publish.native", "Project C++") };
		const auto roleHint = m_PublishRole == 0 ? Tr("panel.network.publish.client", "Runtime.exe includes shared and client content. Authority, host and server content stay out.")
			: m_PublishRole == 1 ? Tr("panel.network.publish.host", "Runtime.exe includes shared, client, host and authority content. Server-only content stays out.")
			: Tr("panel.network.publish.server", "WorldServer.exe includes shared, authority and server content. No client or host content.");
		const auto help = Tr("panel.network.publish.hint", "Save the project first. Publishing uses the startup level on disk. Generate the protocol after changing @net declarations.");
		const auto problem = current == State::Failed ? PublishError(result.Failure) : !busy ? blocked : std::string{};
		const auto paragraphH = [&](const std::string& value)
		{
			return value.empty() ? 0.0f : Wui::MeasureWrappedTextHeight(value, w, body, gap) + pad;
		};
		const float contentH = step * ((stackedFields ? 6 : 4) + (current == State::Published ? 1 : 0))
			+ pad + paragraphH(problem) + paragraphH(roleHint) + paragraphH(help);
		Wui::BeginScrollArea(ctx, viewport, contentH, m_PublishScroll, theme, HashId("network.publish.scroll"));
		y -= m_PublishScroll;
		const auto paragraph = [&](const char* key, const std::string& value, const Wui::WuiColor& color)
		{
			if (value.empty()) return;
			const auto height = Wui::LabelWrapped(ctx, { x, y }, value, w, color, body, theme, gap);
			Readout(key, { x, y, w, height }, title, value);
			y += height + pad;
		};
		paragraph("network.publish.error", problem, current == State::Failed ? theme.Danger : theme.Warning);
		const auto choice = [&](const char* key, const std::string& label, const std::vector<std::string>& options, int& selected,
			const std::string& tip)
		{
			const WuiRect bounds = stackedFields ? WuiRect { x, y + step, w, h } : WuiRect { x + labelW + pad, y, w - labelW - pad, h };
			FitText(ctx, { x, y, stackedFields ? w : labelW, h }, label, theme.Text, body);
			Wui::Tooltip(ctx, { x, y, w, bounds.Y + h - y }, busy ? blocked : tip);
			if (busy)
			{
				FitText(ctx, bounds, options[selected], theme.TextMuted, body);
				Readout(key, bounds, label, options[selected]);
			}
			else
			{
				const auto id = HashId(key);
				if (Wui::Segmented(ctx, id, bounds, options, selected, theme)) m_Publish.Reset();
				Describe(id, label, tip);
				for (size_t i = 0; i < options.size(); ++i)
					Describe(HashId((std::to_string(id) + ".segment." + std::to_string(i)).c_str()), options[i], tip);
			}
			y = bounds.Y + step;
		};
		choice("network.publish.role", Tr("panel.network.publish.role", "Role"), roles, m_PublishRole,
			Tr("panel.network.publish.role_tip", "Choose which executable and content to include in the next package. Defaults to Client."));
		choice("network.publish.module", Tr("panel.network.publish.module", "Game module"), modules, m_PublishModule,
			Tr("panel.network.publish.module_tip", "Script projects use the engine skeleton by default. C++ and mixed projects need a WorldServer build for this exact project."));
		y += gap;
		const auto pathRow = [&](const char* key, const std::string& label, const std::string& value, bool copy)
		{
			const auto caption = Tr("panel.network.publish.copy", "Copy path");
			const float buttonW = copy ? std::min(w * 0.33f, ctx.MeasureTextWidth(caption, body) + 3 * pad) : 0;
			const WuiRect field { x + labelW + pad, y, w - labelW - pad - (copy ? buttonW + pad : 0), h };
			FitText(ctx, { x, y, labelW, h }, label, theme.TextMuted, small);
			FitText(ctx, field, value, theme.Text, small);
			Readout(key, field, label, value);
			if (copy && Wui::ButtonEx(ctx, HashId("network.publish.copy"), { x + w - buttonW, y, buttonW, h },
				Wui::EllipsizeMiddleToWidth(ctx, caption, buttonW - 2 * pad, body), theme, !!ctx.SetClipboard, false,
				Tr("panel.network.publish.copy_tip", "Copy the full output path to the clipboard.")))
				ctx.SetClipboard(value);
			y += step;
		};
		const bool hasOutput = !result.Output.empty();
		const auto path = hasOutput ? result.Output : Paths::ProjectFile("local/network-publish");
		pathRow("network.publish.output", Tr("panel.network.publish.output", "Output"), path.u8string(), hasOutput);
		if (current == State::Published)
		{
			const auto counts = Wui::TrFormat("panel.network.publish.counts", "{files} files    {entries} archive entries    {scripts} scripts",
				{ { "files", std::to_string(result.Files) }, { "entries", std::to_string(result.Entries) }, { "scripts", std::to_string(result.Scripts) } });
			const WuiRect row { x, y, w, h };
			FitText(ctx, row, counts, theme.Text, body);
			Readout("network.publish.counts", row, title, counts);
			y += step;
		}
		pathRow("network.publish.source", Tr("panel.network.publish.source", "Game.dll source"), m_Publish.ModulePath().u8string(), false);
		y += gap;
		paragraph("network.publish.contents", roleHint, theme.Text);
		paragraph("network.publish.hint", help, theme.TextMuted);
		Wui::EndScrollArea(ctx);
		if (contentH > viewport.H)
			Wui::ScrollBar(ctx, HashId("network.publish.bar"), { x + width - barW, viewport.Y, barW, viewport.H },
				contentH, viewport.H, m_PublishScroll, theme);
		if (compile || submit)
		{
			m_PublishScroll = 0;
			m_Publish.Submit(compile, m_PublishRole, m_PublishModule != 0);
		}
	}

	void NetworkPanel::OnRender(Wui::WuiContext& ctx, const WuiRect& panel, PanelHost& host)
	{
		m_Publish.Poll();
		const auto& theme = host.Theme();
		const float pad = theme.Pad, gap = theme.PadSmall, height = theme.ControlHeight;
		const float step = height + gap;
		const float body = theme.FontSizeBody, small = theme.FontSizeSmall;
		if (panel.W <= pad * 4 || panel.H <= step + pad * 2)
			return;
		const auto phase = m_Session.State();
		const bool idle = phase == Phase::Idle;
		const float contentW = std::min(panel.W, pad * 152);
		const float contentX = panel.X + (panel.W - contentW) * 0.5f;
		const WuiRect tabs { contentX + pad, panel.Y + pad, contentW - pad * 2, height };
		const std::vector<std::string> pages {
			Tr("panel.network.session", "Session"),
			Tr("panel.network.protocol", "Protocol") + (m_Rules.Dirty(false) ? " *" : ""),
			Tr("panel.network.services", "Services") + (m_Rules.Dirty(true) ? " *" : ""),
			Tr("panel.network.trace.title", "Diagnostics"),
			Tr("panel.network.publish.title", "Publish")
		};
		// Finish pending numeric edits on the old page before switching.
		const int current = m_Page;
		Wui::Segmented(ctx, HashId("network.page"), tabs, pages, m_Page, theme);
		Describe(HashId("network.page"), Tr("panel.network.title", "Network Play"),
			Tr("panel.network.page_tip", "Launch sessions, edit project rules, inspect recordings or publish a game role."));
		const WuiRect rect { contentX, panel.Y + height + pad, contentW, panel.H - height - pad };
		if (current == 4)
		{
			DrawPublish(ctx, rect, theme, idle && !host.IsReadOnlyMode());
			return;
		}
		if (current == 3)
		{
			DrawDiagnostics(ctx, rect, theme);
			if (m_Page != current) m_Playing = false;
			return;
		}
		if (current != 0)
		{
			m_Rules.Draw(ctx, rect, host, current == 2, idle && !m_Publish.Busy());
			return;
		}
		if (rect.H <= step + pad * 2)
			return;
		auto settings = m_Session.Settings();
		const auto& peers = m_Session.Peers();
		const bool stopping = phase == Phase::Stopping;
		const float x = rect.X + pad;
		const float width = rect.W - pad * 2;
		const auto text = [&](const WuiRect& bounds, const std::string& value, const Wui::WuiColor& color, float size)
		{
			FitText(ctx, bounds, value, color, size);
		};

		// Keep Stop available even when a long player list is scrolled.
		const auto action = idle ? Tr("panel.network.start", "Start session") : Tr("panel.network.stop", "Stop all");
		const float actionW = std::min(width, std::max(height * 5, ctx.MeasureTextWidth(action, body) + pad * 3));
		const WuiRect button { x + width - actionW, rect.Y + pad, actionW, height };
		const auto state = PhaseName(phase);
		const float stateW = ctx.MeasureTextWidth(state, small) + pad * 2;
		const float space = button.X - pad - x;
		if (space > stateW)
		{
			const WuiRect badge { button.X - pad - stateW, button.Y, stateW, height };
			Wui::Badge(ctx, badge, state, theme.ActiveBg,
				phase == Phase::Running ? theme.Success : theme.Text, theme, small);
			Readout("network.state", badge, Tr("panel.network.state", "Session"), state);
			text({ x, button.Y, space - stateW - pad, height }, Tr("panel.network.title", "Network Play"),
				theme.Text, theme.FontSizeHeading);
		}
		const auto actionTip = idle ? Tr("panel.network.start_tip",
			"Use the last saved version of the open level, or the project startup level if unavailable.")
			: (stopping ? Tr("panel.network.stop_wait", "Waiting for the processes to exit.")
				: Tr("panel.network.stop_tip", "Close all players and the server started by this session."));
		const bool pressed = idle ? Wui::ButtonEx(ctx, HashId("network.start"), button, action, theme, true, true, actionTip)
			: Wui::ActionButton(ctx, HashId("network.stop"), button, action, theme, !stopping, actionTip, true);

		const float top = button.Y + height + pad;
		const WuiRect viewport { x, top, width, rect.Y + rect.H - pad - top };
		if (viewport.H <= 0)
			return;
		const float scrollW = pad + gap;
		const float available = width - scrollW - gap;
		const bool columns = available >= pad * 104;
		const float leftW = columns ? std::min(available * 0.42f, pad * 60) : available;
		const float rightW = columns ? available - leftW - pad * 2 : available;
		const float rightX = x + available - rightW;
		const float labelW = std::min(pad * 18, leftW * 0.37f);
		const float fieldX = x + labelW + pad;
		const float fieldW = std::max(0.0f, leftW - labelW - pad);
		const auto pathLabel = Tr("panel.network.path_policy", "Path policy");
		const auto emulationLabel = Tr("panel.network.emulation", "Emulation");
		const std::vector<std::string> paths {
			Tr("panel.network.direct_only", "Direct only"), Tr("panel.network.prefer_direct", "Prefer direct"),
			Tr("panel.network.relay_only", "Relay only")
		};
		const std::vector<std::string> presets {
			Tr("panel.network.emulation_off", "Off"), Tr("panel.network.typical", "Typical WAN"),
			Tr("panel.network.poor", "Poor WAN")
		};
		// Keep the whole selection and the dropdown arrow visible in narrow windows.
		const auto needsFullWidth = [&](const std::string& label, const std::vector<std::string>& items)
		{
			return ctx.MeasureTextWidth(label, body) > labelW || std::any_of(items.begin(), items.end(),
				[&](const auto& item) { return ctx.MeasureTextWidth(item, theme.FontSizeTitle) + height + pad > fieldW; });
		};
		const bool stackChoices = needsFullWidth(pathLabel, paths) || needsFullWidth(emulationLabel, presets);
		const float configH = step * (stackChoices ? 11 : 9) + gap;
		const float peerH = step * 2 + pad;
		const std::string hint = idle
			? Tr("panel.network.intro", "Save changes before starting. Players use the open level on disk, then the project startup level as a fallback.")
			: Tr("panel.network.live_hint", "Closing this panel keeps the session running. Use Stop all to end it.");
		const auto paragraphHeight = [&](const std::string& message, float limit)
		{
			return message.empty() ? 0.0f : Wui::MeasureWrappedTextHeight(message, limit, body, gap) + pad;
		};
		const float noticeH = paragraphHeight(m_Session.Error(), available)
			+ paragraphHeight(m_Session.SettingsWarning(), available);
		const float infoH = step * (idle ? 2 : 3) + paragraphHeight(hint, rightW) + peerH * static_cast<float>(peers.size());
		const float contentH = noticeH + (columns ? std::max(configH, infoH) : configH + pad + infoH);
		Wui::BeginScrollArea(ctx, viewport, contentH, m_Scroll, theme, HashId("network.scroll"));
		float y = top - m_Scroll;
		const auto notice = [&](const char* id, const std::string& message, const Wui::WuiColor& color)
		{
			if (message.empty())
				return;
			const float h = paragraphHeight(message, available);
			Wui::LabelWrapped(ctx, { x, y }, message, available, color, body, theme, gap);
			Readout(id, { x, y, available, h }, Tr("panel.network.title", "Network Play"), message);
			y += h;
		};
		notice("network.error", m_Session.Error(), theme.Danger);
		notice("network.warning", m_Session.SettingsWarning(), theme.Warning);
		const float startY = y;
		const auto setup = Tr("panel.network.setup", "Session settings");
		Wui::SectionHeader(ctx, { x, y, leftW, height }, Wui::EllipsizeMiddleToWidth(ctx, setup, leftW - step, theme.FontSizeTitle),
			theme.Text, theme, theme.FontSizeTitle);
		const NetworkPlaySession::Options defaults;
		const bool modified = settings.Port != defaults.Port || settings.Capacity != defaults.Capacity
			|| settings.Dedicated != defaults.Dedicated || settings.Clients != defaults.Clients
			|| settings.Path != defaults.Path || settings.Emulation != defaults.Emulation
			|| settings.AutoReady != defaults.AutoReady || settings.RecordTrace != defaults.RecordTrace;
		const bool reset = idle && Wui::ResetDefaultButton(ctx, HashId("network.reset"),
			{ x + leftW - height, y, height, height }, modified, theme,
			Tr("panel.network.reset", "Reset settings"), Tr("panel.network.reset_tip", "Restore the default settings for the next session."));
		y += step + gap;
		const auto field = [&](const std::string& label, const std::string& tip, bool stacked = false)
		{
			const WuiRect bounds = stacked ? WuiRect { x, y + step, leftW, height } : WuiRect { fieldX, y, fieldW, height };
			text({ x, y, stacked ? leftW : labelW, height }, label, theme.Text, body);
			Wui::Tooltip(ctx, { x, y, leftW, bounds.Y + height - y }, tip);
			y = bounds.Y + step;
			return bounds;
		};
		const auto lockedTip = Tr("panel.network.locked", "Stop the session to change this setting.");
		const auto modeLabel = Tr("panel.network.mode", "Authority");
		const auto modeTip = idle ? Tr("panel.network.mode_tip",
			"Authority for the next session. The default host is also a player. A dedicated server has no local player.") : lockedTip;
		const auto modeRect = field(modeLabel, modeTip);
		const std::vector<std::string> modes { Tr("panel.network.host", "Host"), Tr("panel.network.server", "Dedicated") };
		int mode = settings.Dedicated ? 1 : 0;
		bool changed = false;
		if (idle)
		{
			changed = Wui::Segmented(ctx, HashId("network.mode"), modeRect, modes, mode, theme);
			settings.Dedicated = mode != 0;
			Describe(HashId("network.mode"), modeLabel, modeTip);
		}
		else
		{
			text(modeRect, modes[mode], theme.TextMuted, body);
			Readout("network.mode", modeRect, modeLabel, modes[mode]);
		}
		const auto number = [&](const char* id, const std::string& name, const std::string& unit,
			const std::string& help, int& value, int lo, int hi)
		{
			const auto& tip = idle ? help : lockedTip;
			auto bounds = field(name, tip);
			if (!idle || hi <= lo)
			{
				text(bounds, std::to_string(value) + " " + unit, theme.TextMuted, body);
				Readout(id, bounds, name, std::to_string(value));
				return;
			}
			if (!unit.empty() && bounds.W >= pad * 16)
			{
				const float unitW = ctx.MeasureTextWidth(unit, small) + gap;
				bounds.W -= unitW + pad;
				text({ bounds.X + bounds.W + pad, bounds.Y, unitW, height }, unit, theme.TextMuted, small);
			}
			int64_t wide = value;
			if (Wui::DragInt(ctx, HashId(id), bounds, wide, lo, hi, theme))
			{
				value = static_cast<int>(wide);
				changed = true;
			}
			Describe(HashId(id), name, tip);
		};
		number("network.port", Tr("panel.network.port", "Port"), {},
			Tr("panel.network.port_tip", "Local port on 127.0.0.1 for the next session. Default 27777, range 1–65535."),
			settings.Port, 1, 65535);
		number("network.capacity", Tr("panel.network.capacity", "Capacity"), Tr("panel.network.players", "players"),
			Tr("panel.network.capacity_tip", "Maximum players in the next session, including a host player. Default 8, range 2–32."),
			settings.Capacity, 2, NetworkPlaySession::MaxPlayers);
		settings.Normalize();
		number("network.clients", Tr("panel.network.clients", "Remote clients"), Tr("panel.network.windows", "windows"),
			Tr("panel.network.clients_tip", "Separate local player windows for the next session. Default 1. Increase capacity for more players."),
			settings.Clients, 1, settings.MaxClients());
		const auto choice = [&](const char* id, const std::string& label, const std::vector<std::string>& items,
			const std::string& help, auto& setting)
		{
			const auto& tip = idle ? help : lockedTip;
			const auto bounds = field(label, tip, stackChoices);
			int index = static_cast<int>(setting);
			if (!idle)
			{
				text(bounds, items[index], theme.TextMuted, body);
				Readout(id, bounds, label, items[index]);
			}
			else if (Wui::Combo(ctx, HashId(id), bounds, label, items, index, theme))
			{
				setting = static_cast<std::decay_t<decltype(setting)>>(index);
				changed = true;
			}
			Describe(HashId(id), label, tip);
		};
		choice("network.pathPolicy", pathLabel, paths, Tr("panel.network.path_policy_tip",
			"Choose the next session's path. Direct only is the default. Prefer direct also gathers TURN candidates. Relay only requires a relay. Both relay modes need TURN settings in the editor environment."),
			settings.Path);
		choice("network.emulation", emulationLabel, presets, Tr("panel.network.emulation_tip",
			"Simulate outbound game traffic in each process next session. Off by default. Typical WAN adds 40 +/- 10 ms one way and 1% real-time loss. Poor WAN adds 80 +/- 30 ms, 5% real-time loss and 2% reordering. Reliable messages stay ordered."),
			settings.Emulation);
		const auto readyTip = idle ? Tr("panel.network.ready_tip",
			"Mark each player ready on joining the next session. Enabled by default. Turn off to test manual readiness.") : lockedTip;
		const auto readyLabel = Tr("panel.network.auto_ready", "Auto-ready");
		const auto readyRect = field(Tr("panel.network.lobby", "Lobby"), readyTip);
		if (idle)
		{
			if (Wui::Checkbox(ctx, HashId("network.ready"), readyRect, readyLabel, settings.AutoReady, theme))
				changed = true;
			Describe(HashId("network.ready"), readyLabel, readyTip);
		}
		else
		{
			const auto readyMode = settings.AutoReady ? readyLabel : Tr("panel.network.manual", "Manual");
			text(readyRect, readyMode, theme.TextMuted, body);
			Readout("network.ready", readyRect, readyLabel, settings.AutoReady ? "true" : "false");
		}
		const auto traceTip = idle ? Tr("panel.network.trace.tip",
			"Record counters at up to 10 Hz for the next session. Off by default. Each process keeps up to 16 MiB locally. No message bodies or tickets.")
			: lockedTip;
		const auto traceLabel = Tr("panel.network.trace.record", "Record");
		const auto traceRect = field(Tr("panel.network.trace.title", "Diagnostics"), traceTip);
		if (idle)
		{
			if (Wui::Checkbox(ctx, HashId("network.record"), traceRect, traceLabel, settings.RecordTrace, theme))
				changed = true;
			Describe(HashId("network.record"), traceLabel, traceTip);
		}
		else
		{
			const auto modeText = settings.RecordTrace ? Tr("panel.network.trace.enabled", "Enabled")
				: Tr("panel.network.trace.disabled", "Off");
			text(traceRect, modeText, theme.TextMuted, body);
			Readout("network.record", traceRect, traceLabel, settings.RecordTrace ? "true" : "false");
		}
		if (reset)
		{
			settings = defaults;
			m_Session.Configure(settings);
		}
		else if (changed)
			m_Session.Configure(settings);

		y = columns ? startY : startY + configH + pad;
		const auto endpoint = "127.0.0.1:" + std::to_string(settings.Port);
		Wui::SectionHeader(ctx, { rightX, y, rightW, height }, endpoint, theme.Text, theme, theme.FontSizeTitle);
		Readout("network.endpoint", { rightX, y, rightW, height }, modeLabel, endpoint);
		y += step;
		const auto summary = peers.empty()
			? Wui::TrFormat("panel.network.preview", "{players} of {capacity} players  /  {processes} processes",
				{ { "players", std::to_string(settings.Clients + (settings.Dedicated ? 0 : 1)) },
				  { "capacity", std::to_string(settings.Capacity) }, { "processes", std::to_string(settings.Clients + 1) } })
			: Wui::TrFormat("panel.network.counts", "{players} of {capacity} players  /  {ready} ready",
				{ { "players", std::to_string(peers.front().Players) }, { "capacity", std::to_string(settings.Capacity) },
				  { "ready", std::to_string(peers.front().Ready) } });
		const WuiRect counts { rightX, y, rightW, height };
		text(counts, summary, theme.Text, body);
		Readout("network.counts", counts, endpoint, summary);
		y += step;
		if (!idle)
		{
			const WuiRect scene { rightX, y, rightW, height };
			text(scene, m_Session.ScenePath(), theme.Text, body);
			Readout("network.scene", scene, Tr("panel.network.trace.level", "Saved level"), m_Session.ScenePath());
			y += step;
		}
		Wui::LabelWrapped(ctx, { rightX, y }, hint, rightW, theme.TextMuted, body, theme, gap);
		y += paragraphHeight(hint, rightW);
		for (size_t i = 0; i < peers.size(); ++i)
		{
			const auto& peer = peers[i];
			const auto role = i == 0 ? modes[mode] : Tr("panel.network.client", "Client") + " " + std::to_string(i);
			const auto title = role + "   /   PID " + std::to_string(peer.Pid) + "   /   " + StateName(peer.State);
			const auto route = RouteName(peer.Route);
			char latency[32] {};
			std::snprintf(latency, sizeof(latency), "%.1f ms", peer.Rtt);
			const auto details = Wui::TrFormat("panel.network.metrics", "{route}   {rtt}   TX {tx}   RX {rx}   ID {id}   Scene {scene}",
				{ { "route", route }, { "rtt", latency }, { "tx", std::to_string(peer.Sent) }, { "rx", std::to_string(peer.Received) },
				  { "id", std::to_string(peer.Local) }, { "scene", std::to_string(peer.Scene) } });
			const WuiRect row { rightX, y, rightW, peerH - gap };
			Wui::PanelBackground(ctx, row, theme.CardBg, theme.Radius);
			const WuiRect headline { row.X + pad, y + gap, row.W - pad * 2, height };
			const WuiRect metrics { headline.X, headline.Y + height, headline.W, height };
			text(headline, title, theme.Text, body);
			text(metrics, details, theme.TextMuted, small);
			const auto id = "network.peer." + std::to_string(i);
			Readout(id, headline, role, title, peer.State);
			Readout(id + ".metrics", metrics, role, details);
			y += peerH;
		}
		Wui::EndScrollArea(ctx);
		if (contentH > viewport.H)
			Wui::ScrollBar(ctx, HashId("network.bar"), { x + width - scrollW, top, scrollW, viewport.H },
				contentH, viewport.H, m_Scroll, theme);
		// A click outside a numeric field commits its pending edit in this frame.
		if (pressed)
		{
			m_Scroll = 0;
			if (idle)
				m_Session.Start(host.GetOpenDocumentPath());
			else
				m_Session.Stop();
		}
	}
}
