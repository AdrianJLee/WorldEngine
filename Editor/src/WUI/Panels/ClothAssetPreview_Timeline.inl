// Included in namespace World, after ClothAssetPreview::State.
bool ClothAssetPreview::State::CanEditPattern() const
{
	const auto* frame = Frame();
	if (!Source || !Take.Live() || !frame || !frame->Error.empty() || frame->CutSegments || frame->TornEdges ||
		frame->Positions.size() != Source->Vertices.size()) return false;
	if (CheckedTopology != frame->TopologyRevision)
	{
		PatternMatches = frame->Indices == Source->Indices;
		CheckedTopology = frame->TopologyRevision;
	}
	return PatternMatches;
}

bool ClothAssetPreview::IsLive() const { return m_State->Take.Live(); }
bool ClothAssetPreview::CanEditPattern() const { return m_State->CanEditPattern(); }
uint32_t ClothAssetPreview::HoveredVertex() const { return CanEditPattern() ? m_State->Hover : UINT32_MAX; }
uint32_t ClothAssetPreview::TakePickedVertex()
{
	const auto result = m_State->Pick;
	m_State->Pick = UINT32_MAX;
	return CanEditPattern() ? result : UINT32_MAX;
}

void ClothAssetPreview::SetSelection(const std::vector<uint8_t>& selected, uint32_t hover, bool enableSelect, bool maskBrush)
{
	auto& s = *m_State;
	s.SelectVertex = enableSelect;
	s.MaskBrush = maskBrush;
	s.PatternHover = hover;
	if (CanEditPattern() && selected.size() == s.Source->Vertices.size() &&
		std::any_of(selected.begin(), selected.end(), [](uint8_t b) { return b != 0; }))
		s.Selection = selected;
	else s.Selection.clear();
}

void ClothAssetPreview::State::Live()
{
	if (!Take.Live())
	{
		ClothSystem::SetPreviewFrame(*Stage, Cloth, {});
		LastTime = {};
	}
	Take.Cursor = Recording::LiveIndex;
	Take.ShowA = Take.Playing = Take.Dragging = false;
}

void ClothAssetPreview::State::Show(size_t index, bool reference)
{
	if (index >= Take.Frames.size() && !reference) { Live(); return; }
	const auto& sample = reference ? Take.Reference : Take.Frames[index];
	if (!sample.Frame || !ClothSystem::SetPreviewFrame(*Stage, Cloth, sample.Frame)) return;
	Take.ShowA = reference;
	Take.Cursor = index;
	Hover = Pick = UINT32_MAX;
}

void ClothAssetPreview::State::Replay()
{
	if (!Take.Playing || Take.Cursor >= Take.Frames.size()) return;
	const auto now = Clock::now();
	Take.Playhead += std::clamp(std::chrono::duration<double>(now - Take.LastReplay).count(), 0., .25);
	Take.LastReplay = now;
	size_t next = Take.Cursor;
	while (next + 1 < Take.Frames.size() && Take.Frames[next + 1].Seconds <= Take.Playhead) ++next;
	if (next != Take.Cursor) Show(next);
	if (next + 1 == Take.Frames.size()) Take.Playing = false;
}

float ClothAssetPreview::TimelineHeight(const Wui::WuiTheme& theme, float width) const
{
	const int rows = width < 460.f ? 3 : 2;
	return rows * theme.ControlHeight + (rows - 1) * theme.PadSmall;
}

void ClothAssetPreview::DrawTimeline(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
{
	using Rect = Wui::WuiRect;
	auto& s = *m_State;
	auto& take = s.Take;
	if (!s.Source || rect.W < 1 || rect.H < 1) return;
	auto& work = Tools();
	auto& component = s.Cloth.GetComponent<ClothComponent>();
	const float h = theme.ControlHeight, gap = theme.PadSmall;
	const bool compact = rect.W < 460.f;
	auto tr = [](const char* id, const char* fallback) { return Wui::Tr(std::string("panel.cloth.") + id, fallback); };
	const bool free = s.Action == State::Drag::None && !ctx.Modal() &&
		!ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().Active();
	const auto button = [&](const char* id, const Rect& r, const std::string& label, const std::string& tip,
		bool enabled, bool selected = false)
	{
		const auto text = Wui::EllipsizeMiddleToWidth(ctx, label, std::max(0.f, r.W - 2 * gap), theme.FontSizeBody);
		return Wui::ButtonEx(ctx, Wui::HashId(id), r, text, theme, enabled && free, selected,
			text == label ? tip : label + "\n" + tip) && enabled && free;
	};
	const auto node = [&](const char* id, const char* kind, const Rect& r, const std::string& label,
		const std::string& value, const std::string& tip, bool interactive)
	{
		Wui::WuiAccessNode n;
		n.Window = ctx.WindowKey();
		n.Panel = ctx.PanelId();
		n.Id = Wui::HashId(id);
		n.Kind = kind;
		n.Label = label;
		n.Value = value;
		n.Tooltip = tip;
		n.Rect = r;
		n.Focused = ctx.Focus() == n.Id;
		n.Interactive = interactive;
		n.Enabled = !interactive || free;
		Wui::WuiAccessibility::Get().Register(n);
	};
	const auto row = [&](int i) { return rect.Y + float(i) * (h + gap); };
	const float cell = compact ? (rect.W - gap * 3) / 4.f : std::clamp(rect.W * .14f, 64.f, 96.f);
	const float x = rect.X, right = rect.X + rect.W;
	const float referenceX = compact ? x + cell + gap : right - cell * 3 - gap * 2;
	const float referenceY = row(compact ? 1 : 0);
	const float field = std::min(128.f, rect.W * (compact ? .4f : .24f));
	const Rect mode {x, row(0), field, h};
	int debug = work.AutoWeights ? 6 : component.DebugView;
	if (Wui::Combo(ctx, Wui::HashId("cloth.timeline.view"), mode, tr("display", "Display"),
		{tr("surface", "Surface"), Wui::Tr("panel.properties.fabric.wire", "Topology"),
		 Wui::Tr("panel.properties.fabric.pins", "Pins"), Wui::Tr("panel.properties.fabric.stress", "Stress"),
		 Wui::Tr("panel.properties.fabric.collision", "Collision"), Wui::Tr("panel.properties.fabric.contacts", "Contacts"),
		 Wui::Tr("panel.properties.fabric.weights", "Weights")}, debug, theme))
	{
		work.AutoWeights = false;
		component.DebugView = static_cast<uint8_t>(debug);
	}
	Wui::Tooltip(ctx, mode, tr("display_tip", "Show the material, topology, pins, stress, colliders, contacts or weights."));
	if (button("cloth.timeline.pin", {referenceX, referenceY, cell, h}, tr("pin", "Pin A"),
		tr("pin_tip", "Pin the visible frame, including cuts and weights, as reference A."), !take.ShowA && s.Frame()))
		take.Pin(*s.Frame());
	if (button("cloth.timeline.compare", {referenceX + cell + gap, referenceY, cell, h},
		take.ShowA ? tr("show_b", "Back to B") : tr("show_a", "View A"),
		tr("compare_tip", "Switch between the pinned frame and the current view. Pin A first."),
		bool(take.Reference.Frame), take.ShowA))
	{
		take.Playing = false;
		s.Show(take.Cursor, !take.ShowA);
	}
	if (button("cloth.timeline.clear", {referenceX + 2 * (cell + gap), referenceY, cell, h},
		tr("clear_record", "Clear"), tr("clear_record_tip", "Clear the recording and reference without resetting the simulation."),
		!take.Frames.empty() || bool(take.Reference.Frame)))
	{
		const bool enabled = take.Enabled;
		s.Live();
		take = {};
		take.Enabled = enabled;
	}
	const float bottom = row(compact ? 2 : 1);
	if (button("cloth.timeline.record", {x, row(1), cell, h},
		take.Enabled ? tr("recording", "Recording") : tr("record", "Record"),
		tr("record_tip", "Keep the last 360 frames within 64 MiB. Click to pause or resume recording."), take.Live(), take.Enabled))
		take.Enabled = !take.Enabled;
	const float playX = compact ? x : x + cell + gap;
	if (button("cloth.timeline.replay", {playX, bottom, cell, h},
		take.Playing ? tr("pause", "Pause") : tr("replay", "Replay"),
		tr("replay_tip", "Replay at the recorded speed without advancing the live simulation."), take.Frames.size() >= 2,
		take.Playing))
	{
		take.Playing = !take.Playing;
		if (take.Playing)
		{
			s.Show(take.Cursor < take.Frames.size() - 1 ? take.Cursor : 0);
			take.Playhead = take.Frames[take.Cursor].Seconds;
			take.LastReplay = Clock::now();
		}
	}
	if (button("cloth.timeline.live", {right - cell, bottom, cell, h}, tr("live", "Live"),
		tr("live_tip", "Resume the original simulation for grabbing, cutting and painting."), !take.Live(), take.Live()))
		s.Live();

	const float statusEnd = compact ? right : referenceX - gap;
	const Rect status {x + field + gap, row(0), std::max(0.f, statusEnd - x - field - gap), h};
	const float timeW = std::min(112.f, rect.W * .21f);
	const Rect stamp {right - cell - timeW - gap, bottom, timeW, h};
	const float start = playX + cell + 2 * gap;
	const Rect chart {start, bottom, std::max(0.f, stamp.X - start - 2 * gap), h};
	if (chart.W > 0)
	{
		const auto id = Wui::HashId("cloth.timeline.scrub");
		const auto tip = tr("scrub_tip", "Drag to review the recording. Use the arrow keys to move by one frame.");
		const size_t count = take.Frames.size();
		const bool enabled = free && count > 0;
		if (enabled) ctx.RegisterFocusable(id, chart);
		const auto scrub = ctx.RouteDragTarget(id, chart, "slider", enabled, Wui::HashId(s.Logical.c_str()));
		if (scrub.Pressed)
		{
			ctx.SetFocus(id);
			take.Dragging = true;
		}
		if (!enabled || ctx.Focus() != id || scrub.Cancelled || (!scrub.Held && !scrub.Released)
			|| ctx.WasKeyPressed(KeyCodes::Escape)) take.Dragging = false;
		if (take.Dragging)
		{
			const auto position = scrub.Released ? scrub.ReleasePosition : ctx.Input().MousePos;
			const float t = std::clamp((position.x - chart.X) / chart.W, 0.f, 1.f);
			const auto next = size_t(std::lround(t * float(count - 1)));
			take.Playing = false;
			if (take.ShowA || next != take.Cursor) s.Show(next);
			if (!scrub.Held) take.Dragging = false;
		}
		if (enabled && ctx.Focus() == id)
		{
			const int step = int(ctx.WasKeyTriggered(KeyCodes::Right)) - int(ctx.WasKeyTriggered(KeyCodes::Left));
			if (step || ctx.WasKeyPressed(KeyCodes::Home) || ctx.WasKeyPressed(KeyCodes::End))
			{
				take.Playing = false;
				const int last = int(count - 1);
				int next = std::clamp((take.Live() ? last : int(std::min(take.Cursor, count - 1))) + step, 0, last);
				if (ctx.WasKeyPressed(KeyCodes::Home)) next = 0;
				if (ctx.WasKeyPressed(KeyCodes::End)) next = last;
				s.Show(size_t(next));
			}
		}
		Wui::PanelBackground(ctx, chart, theme.ContentBg, theme.Radius);
		if (count)
		{
			std::array<float, Recording::MaxFrames> samples {};
			for (size_t i = 0; i < count; ++i) samples[i] = take.Frames[i].Peak;
			Wui::WuiPlot stress;
			stress.Samples = samples.data();
			stress.SampleCount = count;
			stress.LineColor = theme.Warning;
			stress.FillColor = theme.Selection;
			stress.GridColor = theme.Border;
			stress.Arrange(chart);
			Wui::WuiPaintContext paint(ctx);
			stress.Paint(paint);
			// Discrete topological changes and grip intervals remain identifiable
			// even on a low-stress recording.
			const float dx = (chart.W - gap) / float(std::max<size_t>(1, count - 1));
			for (size_t i = 1; i < count; ++i)
			{
				const auto& a = take.Frames[i - 1];
				const auto& b = take.Frames[i];
				const bool cut = b.Frame->CutSegments > a.Frame->CutSegments || b.Frame->TornEdges > a.Frame->TornEdges;
				if (!cut && b.Held == a.Held) continue;
				const auto color = cut ? theme.Danger : theme.Info;
				Wui::BarSurface(ctx, {chart.X + dx * float(i), chart.Y, gap * .5f, gap * 2}, color, color);
			}
			const float f = count == 1 || take.Cursor >= count ? 1.f : float(take.Cursor) / float(count - 1);
			const float at = chart.X + f * std::max(0.f, chart.W - gap);
			const auto tint = take.ShowA ? theme.Warning : take.Live() ? theme.Success : theme.Accent;
			Wui::BarSurface(ctx, {at, chart.Y, gap, chart.H}, tint, tint);
		}
		Wui::DrawFocusRing(ctx, chart, id, theme);
		Wui::Tooltip(ctx, chart, tip);
		node("cloth.timeline.scrub", "slider", chart, tr("timeline", "Cloth timeline"),
			std::to_string(std::min(take.Cursor, count ? count - 1 : 0)), tip, count != 0);
	}
	const auto* frame = s.Frame();
	const float peak = frame ? Recording::PeakStress(*frame) : 0.f;
	const auto count = take.Frames.size();
	char stats[96] {};
	std::snprintf(stats, sizeof(stats), "%.1f%%   /   %u   /   %.1f MiB", peak * 100.f,
		frame ? frame->ContactConstraints : 0u, double(take.Bytes) / (1u << 20));
	const std::string text = take.TooLarge ? tr("too_large", "Frame exceeds the recording limit") :
		Wui::Tr("panel.properties.fabric.stress", "Stress") + " " + stats;
	const auto tip = tr("stress_tip", "Peak strain comes from vertex stress. Contacts come from the current physics solve.");
	if (status.W > theme.Pad)
	{
		Wui::Badge(ctx, status, Wui::EllipsizeMiddleToWidth(ctx, text, status.W - theme.Pad, theme.FontSizeSmall),
			theme.PanelHeader, take.TooLarge ? theme.Warning : theme.Text, theme, theme.FontSizeSmall, false);
		Wui::Tooltip(ctx, status, text + "\n" + tip);
	}
	const auto* current = take.ShowA ? &take.Reference : count ? &take.Frames[std::min(take.Cursor, count - 1)] : nullptr;
	char position[64] {};
	if (current)
	{
		const double t = current->Seconds - (count && !take.ShowA ? take.Frames.front().Seconds : 0.);
		std::snprintf(position, sizeof(position), "%s%.2f s", take.ShowA ? "A  " : "", t);
	}
	const auto positionText = current ? std::string(position) : tr("no_frames", "No recording");
	Wui::Badge(ctx, stamp, Wui::EllipsizeMiddleToWidth(ctx, positionText, std::max(0.f, stamp.W - gap), theme.FontSizeSmall),
		theme.PanelHeader, take.ShowA ? theme.Warning : theme.Text, theme, theme.FontSizeSmall, false);
	node("cloth.timeline.status", "status", status, tr("timeline", "Cloth timeline"),
		std::string("mode=") + (take.ShowA ? "A" : take.Live() ? "live" : take.Playing ? "replay" : "review") +
		" count=" + std::to_string(count) + " index=" + (take.Cursor < count ? std::to_string(take.Cursor) : "-1") +
		" dragging=" + std::to_string(take.Dragging) + " recording=" + std::to_string(take.Enabled) + " reference=" + std::to_string(bool(take.Reference.Frame)) +
		" bytes=" + std::to_string(take.Bytes) + " debug=" + std::to_string(debug) +
		" stress=" + std::to_string(peak) + " contacts=" + std::to_string(frame ? frame->ContactConstraints : 0u), tip, false);
}
