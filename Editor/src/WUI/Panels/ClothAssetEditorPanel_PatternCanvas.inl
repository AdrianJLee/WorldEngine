// Same linear color stops as the 3D cloth deformer, converted for the UI.
glm::vec3 PatternColor(float h)
{
	static const glm::vec3 heat[] { { .015f, .05f, .4f }, { 0.f, .72f, .85f },
		{ 1.f, .78f, .04f }, { 1.f, .018f, .01f } };
	const int i = std::min(2, int(h));
	return glm::sqrt(glm::mix(heat[i], heat[i + 1], h - i));
}

// A cached rest-space heat map is one WUI image. Pan, zoom and hover never
// upload a texture, and the number of WUI commands is independent of mesh size.
void ClothPattern::Raster(const Draft& mesh, int channel, const Wui::WuiTheme& theme)
{
	auto& registry = Wui::WuiTextureRegistry::Get();
	if (Texture && registry.Generation() != TextureGeneration)
	{
		TextureId = registry.Register(Texture);
		TextureGeneration = registry.Generation();
	}
	if (channel != Channel || Displayed.lock() != mesh)
	{
		Dirty |= channel != Channel || Values.size() != Points.size();
		Values.resize(Points.size());
		for (size_t i = 0; i < Values.size(); ++i)
		{
			const float value = mesh->Vertices[i].Weights.*Members[channel];
			Dirty |= Values[i] != value;
			Values[i] = value;
		}
		Channel = channel;
		Displayed = mesh;
	}
	auto device = Renderer::GetDevice();
	if (!Dirty || !device) return;

	const auto rgb = [](Wui::WuiColor c) { return glm::vec3(c.R, c.G, c.B); };
	const auto pack = [](glm::vec3 c)
	{
		const auto b = glm::uvec3(glm::clamp(c, 0.f, 1.f) * 255.f + .5f);
		return b.x | (b.y << 8) | (b.z << 16) | 0xff000000u;
	};
	uint32_t palette[2][8][256];
	for (int k = 0; k < 256; ++k)
	{
		const auto color = PatternColor(3.f * k / 255.f);
		for (int layer = 0; layer < 2; ++layer)
		{
			const auto fill = glm::mix(color, rgb(theme.Warning), layer ? .35f : 0.f);
			for (int level = 0; level < 8; ++level)
				palette[layer][level][k] = pack(glm::mix(fill, rgb(theme.WindowBg), level * .075f));
		}
	}
	std::vector<float> heatmap(Values.size());
	for (size_t i = 0; i < Values.size(); ++i)
	{
		const float value = Values[i];
		const float unit = channel == 0 ? value : channel == 1 ? std::log1p(100.f * value) / std::log(10001.f)
			: std::sqrt(value) * .5f;
		heatmap[i] = std::clamp(unit, 0.f, 1.f) * 255.f;
	}

	const int side = Points.size() < 4096 ? 768 : 1024;
	const float size = float(side - 1);
	std::vector<uint32_t> pixels(size_t(side) * side);
	// UVs in a custom model may overlap many thousands of times. Limit
	// overdraw independently of the file vertex cap. Every selectable vertex
	// is still plotted, including when dense faces fall back to point display.
	size_t budget = 16 * pixels.size();
	Dense = false;
	for (size_t k = 0; k < mesh->Indices.size(); k += 3)
	{
		const auto* ids = &mesh->Indices[k];
		auto a = Points[ids[0]], b = Points[ids[1]], c = Points[ids[2]];
		if (Period > 0.f && (std::max({a.x,b.x,c.x}) - std::min({a.x,b.x,c.x})) > .5f * Period)
		{
			if (Wrapped[ids[0]]) a.x += Period;
			if (Wrapped[ids[1]]) b.x += Period;
			if (Wrapped[ids[2]]) c.x += Period;
		}
		a *= size; b *= size; c *= size;
		const auto ab = b - a, ac = c - a;
		const float det = ab.x * ac.y - ab.y * ac.x;
		if (std::abs(det) < 1.e-6f) continue;
		const int x0 = std::max(0, int(std::floor(std::min({a.x,b.x,c.x}))));
		const int y0 = std::max(0, int(std::floor(std::min({a.y,b.y,c.y}))));
		const int x1 = std::min(side - 1, int(std::ceil(std::max({a.x,b.x,c.x}))));
		const int y1 = std::min(side - 1, int(std::ceil(std::max({a.y,b.y,c.y}))));
		if (x1 < x0 || y1 < y0) continue;
		const size_t samples = size_t(x1 - x0 + 1) * (y1 - y0 + 1);
		if (samples > budget) { Dense = true; continue; }
		budget -= samples;
		const float inv = 1.f / det;
		const float altitudeA = std::abs(det) / glm::length(c - b);
		const float altitudeB = std::abs(det) / glm::length(ac);
		const float altitudeC = std::abs(det) / glm::length(ab);
		const float va = heatmap[ids[0]], vb = heatmap[ids[1]], vc = heatmap[ids[2]];
		const float sa = Mask[ids[0]], sb = Mask[ids[1]], sc = Mask[ids[2]];
		for (int y = y0; y <= y1; ++y)
		{
			auto* row = pixels.data() + size_t(y) * side;
			for (int x = x0; x <= x1; ++x)
			{
				const float u = ((x - a.x) * ac.y - (y - a.y) * ac.x) * inv;
				const float v = ((y - a.y) * ab.x - (x - a.x) * ab.y) * inv;
				const float w = 1.f - u - v;
				if (u < -.00001f || v < -.00001f || w < -.00001f) continue;
				const int shade = std::clamp(int(va * w + vb * u + vc * v + .5f), 0, 255);
				const float distance = std::min(w * altitudeA, std::min(u * altitudeB, v * altitudeC));
				const int line = Wire ? std::clamp(int(8.f - 6.f * distance), 0, 7) : 0;
				row[x] = palette[sa * w + sb * u + sc * v > .5f][line][shade];
			}
		}
	}
	const auto light = pack(rgb(theme.TextBright)), outline = pack(rgb(theme.WindowBg));
	const auto selection = pack(rgb(theme.Warning));
	const int dot = std::clamp(int(size / std::sqrt(float(Points.size())) * .12f), 1, 4);
	for (int pass = 0; pass < 2; ++pass)
	{
		if (!pass && !Wire && !Dense && !Degenerate) continue;
		for (uint32_t i = 0; i < Points.size(); ++i)
		{
			if (Mask[i] != pass) continue;
			const int radius = dot + pass * 2;
			Locations(i, [&](glm::vec2 uv)
			{
				const int cx = int(uv.x * size + .5f), cy = int(uv.y * size + .5f);
				for (int y = std::max(0, cy - radius); y <= std::min(side - 1, cy + radius); ++y)
					for (int x = std::max(0, cx - radius); x <= std::min(side - 1, cx + radius); ++x)
					{
						const int d = (x - cx) * (x - cx) + (y - cy) * (y - cy);
						if (d > radius * radius) continue;
						pixels[size_t(y) * side + x] = d > (radius - 1) * (radius - 1) ? outline
							: pass ? selection : Dense || Degenerate ? palette[0][0][int(heatmap[i])] : light;
					}
			});
		}
	}

	Rhi::TextureDesc desc;
	desc.Type = Rhi::TextureType::Texture2D;
	desc.Format = Rhi::Format::R8G8B8A8_UNORM;
	desc.Extent = { uint32_t(side), uint32_t(side), 1 };
	desc.MipLevels = 1;
	desc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
	desc.DebugName = "Cloth.Pattern";
	auto next = device->CreateTexture(desc);
	if (!next) { Release(true); return; }
	next->SetData(pixels.data(), pixels.size() * sizeof(uint32_t));
	if (TextureId && registry.Generation() == TextureGeneration) registry.Update(TextureId, next);
	else TextureId = registry.Register(next);
	TextureGeneration = registry.Generation();
	if (Texture) Renderer::QueueRelease([old = Texture] {});
	Texture = std::move(next);
	Dirty = false;
}

void ClothPattern::Interact(Context& ctx, const Rect& view, const Wui::WuiTheme& t, bool enabled, bool canSelect)
{
	Hover = UINT32_MAX;
	const auto id = Wui::HashId("cloth.pattern");
	const auto& input = ctx.Input();
	enabled = enabled && !ctx.IsDragActive(nullptr);
	const auto binding = Wui::HashId(ctx.PanelId().c_str());
	const auto select = ctx.RouteDragTarget(id, view, "viewport", enabled && canSelect && !Degenerate, binding);
	const auto pan = ctx.RouteDragTarget(Wui::HashId("cloth.pattern.pan"), view, "viewport", enabled, binding, 2);
	const bool escape = enabled && ctx.WasKeyPressed(KeyCodes::Escape);
	if (LastFrame + 1 != ctx.Frame() || !enabled || ctx.Focus() != id || escape) Gesture = Drag::None;
	LastFrame = ctx.Frame();
	if (!canSelect || Degenerate || escape)
	{
		RampArmed = false;
		if (Gesture != Drag::Pan) Gesture = Drag::None;
	}
	if (!enabled || escape) return;
	ctx.RegisterFocusable(id, view);
	const bool over = ctx.IsHovered(view);
	if (Gesture == Drag::None && over)
	{
		if (input.Wheel != 0)
		{
			const auto anchor = Uv(view, input.MousePos);
			Zoom = std::clamp(Zoom * std::exp(.16f * input.Wheel), .25f, 48.f);
			Center += anchor - Uv(view, input.MousePos);
		}
		if (!input.WantKeyboard && ctx.WasKeyPressed(KeyCodes::F)) Fit();
	}
	if (pan.Pressed && pan.DoubleClicked) Fit();
	else if (Gesture == Drag::None && (pan.Pressed || select.Pressed))
	{
		ctx.SetFocus(id);
		Gesture = pan.Pressed ? Drag::Pan : RampArmed ? Drag::Ramp : Drag::Box;
		Modifier = How(input);
		Start = Last = pan.Pressed ? pan.PressPosition : select.PressPosition;
	}
	const auto& drag = Gesture == Drag::Pan ? pan : select;
	if (Gesture != Drag::None && (drag.Cancelled || (!drag.Held && !drag.Released)))
		Gesture = Drag::None;
	if (Gesture == Drag::None && !over) return;
	const auto mouse = drag.Released ? drag.ReleasePosition : input.MousePos;
	Pointer = glm::clamp(mouse, glm::vec2(view.X, view.Y), glm::vec2(view.X + view.W, view.Y + view.H));
	if (Gesture == Drag::Pan)
	{
		ctx.SetCursor(Wui::WuiCursor::Hand);
		Center -= (mouse - Last) / Scale(view);
		Last = mouse;
		if (!pan.Held) Gesture = Drag::None;
	}
	Center = glm::clamp(Center, glm::vec2(0.f), glm::vec2(1.f));
	if (!canSelect || Degenerate) return;
	if (over && Gesture != Drag::Pan)
	{
		Hover = Nearest(Uv(view, mouse), t.Pad / Scale(view));
		if (Hover != UINT32_MAX) ctx.SetCursor(Wui::WuiCursor::Hand);
	}
	if (Gesture != Drag::Box && Gesture != Drag::Ramp) return;
	if (select.Released && !select.Cancelled)
	{
		const bool click = glm::length(Pointer - Start) <= t.PadSmall;
		if (Gesture == Drag::Ramp)
		{
			if (!click)
			{
				From = Uv(view, Start);
				To = Uv(view, Pointer);
				Apply = Operation::Ramp;
				RampArmed = false;
			}
		}
		else if (click) Pick(Hover, Modifier);
		else
		{
			const auto a = Uv(view, glm::min(Start, Pointer));
			const auto b = Uv(view, glm::max(Start, Pointer));
			if (Modifier == Combine::Replace) std::fill(Mask.begin(), Mask.end(), 0);
			for (uint32_t i = 0; i < Points.size(); ++i)
			{
				bool inside = false;
				Locations(i, [&](glm::vec2 p) { inside |= p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y; });
				if (inside) Set(i, Modifier);
			}
			SelectionChanged();
		}
	}
	if (!select.Held) Gesture = Drag::None;
}

void ClothPattern::DrawMap(Context& ctx, Rect view, const Wui::WuiTheme& theme, uint32_t hot)
{
	Wui::ClipScope clip(ctx, view);
	const float pad = theme.Pad, gap = theme.PadSmall, h = theme.ControlHeight;
	const float step = Scale(view) / std::exp2(std::floor(std::log2(Scale(view) / (2.f * h))));
	const auto origin = Display(view, { 0.f, 0.f });
	const auto grid = theme.PanelHeader;
	for (float x = origin.x + std::ceil((view.X - origin.x) / step) * step; x < view.X + view.W; x += step)
		Wui::LineSegment(ctx, { x, view.Y }, { x, view.Y + view.H }, grid);
	for (float y = origin.y + std::ceil((view.Y - origin.y) / step) * step; y < view.Y + view.H; y += step)
		Wui::LineSegment(ctx, { view.X, y }, { view.X + view.W, y }, grid);
	const auto low = glm::max(origin, glm::vec2(view.X, view.Y));
	const auto high = glm::min(origin + Scale(view), glm::vec2(view.X + view.W, view.Y + view.H));
	if (TextureId && high.x > low.x && high.y > low.y)
	{
		const auto uv = (low - origin) / Scale(view), extent = (high - low) / Scale(view);
		Wui::Image(ctx, { low.x, low.y, high.x - low.x, high.y - low.y }, TextureId,
			{ uv.x, uv.y, extent.x, extent.y }, theme);
	}

	if (Gesture == Drag::Box)
	{
		const auto start = glm::min(Start, Pointer), delta = glm::abs(Start - Pointer);
		const Rect rect { start.x, start.y, delta.x, delta.y };
		Wui::PanelBackground(ctx, rect, theme.Selection);
		Wui::HighlightOutline(ctx, rect, theme.Accent, 0.f, 1.f);
	}
	if (Gesture == Drag::Ramp)
	{
		Wui::LineSegment(ctx, Start, Pointer, theme.WindowBg, gap + 1.f);
		Wui::LineSegment(ctx, Start, Pointer, theme.TextBright, gap * .5f);
		for (const auto& p : { Start, Pointer })
			Wui::HighlightOutline(ctx, { p.x - gap, p.y - gap, pad, pad }, theme.Warning, gap);
	}
	if (hot < Points.size())
	{
		Locations(hot, [&](glm::vec2 uv)
		{
			const auto at = Display(view, uv);
			const Rect marker { at.x - pad, at.y - pad, 2 * pad, 2 * pad };
			Wui::HighlightOutline(ctx, marker, theme.WindowBg, pad, gap);
			Wui::HighlightOutline(ctx, marker, theme.TextBright, pad, gap * .5f);
		});
	}
}

void ClothPattern::Draw(Context& ctx, Rect area, const Wui::WuiTheme& theme, const Draft& mesh,
	int channel, uint32_t picked3D, bool canSelect)
{
	Raster(mesh, channel, theme);
	const Rect view = Canvas(area, theme);
	const uint32_t hot = !canSelect ? UINT32_MAX : Hover < Points.size() ? Hover : picked3D;
	const float pad = theme.Pad, gap = theme.PadSmall, h = theme.ControlHeight;
	Wui::ClipScope clip(ctx, area);
	Wui::PanelBackground(ctx, area, theme.ContentBg);
	DrawMap(ctx, view, theme, hot);
	const auto help = ClothText("pattern_help", "Click or drag a box. Shift adds, Ctrl toggles, Alt removes. Middle drag pans, wheel zooms, F frames.");
	const auto title = ClothText("pattern", "UV pattern");
	auto info = title + "   " + std::to_string(int(std::round(100.f * Zoom))) + "%";
	if (!TextureId) info = ClothText("map_error", "Could not upload the weight map.");
	else if (Degenerate) info = ClothText("no_uv", "Collapsed UVs. Pick vertices in 3D.");
	else if (!canSelect) info = ClothText("map_locked", "Return to Live and reset cuts to edit.");
	else if (RampArmed) info = ClothText("ramp_hint", "Drag across the UV pattern to set the gradient. Esc cancels.");
	else if (hot < Points.size())
	{
		const auto& vertex = mesh->Vertices[hot];
		char details[112] {};
		std::snprintf(details, sizeof(details), "#%u   UV %.3f, %.3f   |   %.3f", hot,
			vertex.UV.x, vertex.UV.y, vertex.Weights.*Members[channel]);
		info = details;
	}
	else if (Dense) info = ClothText("dense", "Overlapping UVs. Dense regions show points.");
	if (view.Y > area.Y)
	{
		const float size = theme.FontSizeSmall;
		Wui::PanelBackground(ctx, { area.X, area.Y, area.W, h }, theme.PanelHeader);
		Caption(ctx, { area.X + pad, area.Y, area.W - 2 * pad, h }, info, canSelect ? theme.Text : theme.Warning,
			size, "cloth.pattern.info");
		const char* keys[] = { "pin", "distance", "stiffness", "thick", "strength" };
		const char* names[] = { "Pin", "Max distance", "Stiffness", "Thickness", "Strength" };
		const auto name = Wui::Tr(std::string("panel.properties.fabric.") + keys[channel], names[channel]);
		const std::string maximum = channel == 0 ? "1" : channel == 1 ? "100 m" : "4x";
		const std::string minimum = channel >= 3 ? "0.01x" : "0";
		const float rightW = ctx.MeasureTextWidth(maximum, size) + gap;
		const float available = area.W - 2 * pad - rightW - 2 * gap;
		const float y = area.Y + area.H - h;
		const float leftW = std::min(available * .55f, ctx.MeasureTextWidth(name + "   " + minimum, size) + gap);
		const float bar = (available - leftW) / 3.f;
		if (bar > gap)
		{
			Caption(ctx, { area.X + pad, y, leftW, h }, name + "   " + minimum, theme.Text, size, "cloth.pattern.minimum");
			Caption(ctx, { area.X + area.W - pad - rightW, y, rightW, h }, maximum, theme.Text, size, "cloth.pattern.maximum");
			const auto stop = [](int index)
			{
				const auto c = PatternColor(float(index));
				return Wui::WuiColor { c.r, c.g, c.b, 1.f };
			};
			for (int i = 0; i < 3; ++i)
				Wui::GradientFill(ctx, { area.X + pad + leftW + gap + i * bar, y + (h - pad) * .5f, bar, pad },
					stop(i), stop(i + 1), false);
		}
	}
	Wui::WuiAccessNode node;
	node.Id = Wui::HashId("cloth.pattern");
	node.Window = ctx.WindowKey();
	node.Panel = ctx.PanelId();
	node.Kind = "viewport";
	node.Label = title;
	node.Rect = view;
	node.Tooltip = help;
	node.Value = "vertices=" + std::to_string(Points.size()) + " selected=" + std::to_string(Count)
		+ " channel=" + std::to_string(channel) + " hover=" + std::to_string(hot)
		+ " zoom=" + std::to_string(Zoom) + " locked=" + std::to_string(!canSelect)
		+ " centerX=" + std::to_string(Center.x) + " centerY=" + std::to_string(Center.y)
		+ " gesture=" + (Gesture == Drag::Pan ? "pan" : Gesture == Drag::Box ? "box" : Gesture == Drag::Ramp ? "ramp" : "none");
	node.Value += " armed=" + std::to_string(RampArmed);
	if (hot < mesh->Vertices.size())
		node.Value += " weight=" + std::to_string(mesh->Vertices[hot].Weights.*Members[channel]);
	node.Enabled = node.Interactive = canSelect && !Degenerate;
	node.Focused = ctx.Focus() == node.Id;
	Wui::WuiAccessibility::Get().Register(node);
	Wui::DrawFocusRing(ctx, view, node.Id, theme);
}

float ClothPattern::Controls(Context& ctx, Rect row, const Wui::WuiTheme& t, const Fabric& mesh, bool enabled, bool keyboard)
{
	const float top = row.Y;
	row.H = t.ControlHeight;
	const float pitch = row.H + t.PadSmall;
	const auto description = ClothText("selection", "Vertex selection") + "   " + std::to_string(Count)
		+ " / " + std::to_string(Mask.size());
	Caption(ctx, row, description, enabled ? t.Text : t.TextMuted, t.FontSizeTitle, "cloth.selection");
	row.Y += pitch;
	const auto lock = ClothText("map_locked", "Return to Live and reset cuts to edit.");
	const auto none = ClothText("need_selection", "Select vertices on the pattern or in 3D first.");
	const auto actionTip = [&](const std::string& tip) { return !enabled ? lock : Count ? tip : none; };
	const bool selected = enabled && Count;
	Buttons set(ctx, t, row, 3);
	if (set.Add("cloth.selectAll", ClothText("all", "All"), enabled ? ClothText("all_tip", "Select all rest vertices. Ctrl+A") : lock, enabled)
		|| (enabled && keyboard && ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::A)))
	{
		std::fill(Mask.begin(), Mask.end(), 1);
		SelectionChanged();
	}
	if (set.Add("cloth.invert", ClothText("invert", "Invert"), enabled ? ClothText("invert_tip", "Swap selected and unselected vertices. Ctrl+I") : lock, enabled)
		|| (enabled && keyboard && ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::I)))
	{
		for (auto& item : Mask) item = !item;
		SelectionChanged();
	}
	if (set.Add("cloth.clear", ClothText("clear", "Clear"), actionTip(ClothText("clear_tip", "Clear this selection without changing any weights.")), selected))
		Pick(UINT32_MAX, Combine::Replace);
	row.Y += pitch;
	Buttons extend(ctx, t, row, 3);
	if (extend.Add("cloth.linked", ClothText("linked", "Linked"), actionTip(ClothText("linked_tip", "Select every connected island touched by the selection.")), selected))
		Extend(mesh, false, true);
	if (extend.Add("cloth.expand", ClothText("grow", "Grow"), actionTip(ClothText("grow_tip", "Extend by one ring of mesh edges.")), selected))
		Extend(mesh, false, false);
	if (extend.Add("cloth.shrink", ClothText("shrink", "Shrink"), actionTip(ClothText("shrink_tip", "Remove one boundary ring from the selection.")), selected))
		Extend(mesh, true, false);
	row.Y += pitch;
	Buttons edit(ctx, t, row, 3);
	if (edit.Add("cloth.fill", ClothText("fill", "Fill"), actionTip(ClothText("fill_tip", "Set selected vertices to the current channel's target value.")), selected))
		Apply = Operation::Fill;
	if (edit.Add("cloth.blur", ClothText("average", "Smooth"), actionTip(ClothText("average_tip", "Blend with the original one-ring mean using brush strength.")), selected))
		Apply = Operation::Smooth;
	if (edit.Add("cloth.ramp", ClothText("ramp", "Gradient"), actionTip(ClothText("ramp_tip", "Drag on the pattern to paint a linear gradient from Start to Target.")),
		selected && !Degenerate, RampArmed)) RampArmed = !RampArmed;
	row.Y += pitch;
	Buttons mask(ctx, t, row, 2);
	if (mask.Add("cloth.boundary", ClothText("boundary", "Open edges"), enabled ? ClothText("boundary_tip",
		"Select all open edges of the rest mesh, including hems and holes. Shift adds to the selection.") : lock, enabled))
	{
		Neighbors(mesh);
		if (!ctx.Input().Shift) std::fill(Mask.begin(), Mask.end(), 0);
		for (size_t i = 0; i < Boundary.size(); ++i)
			if (Boundary[i]) Mask[i] = 1;
		SelectionChanged();
	}
	if (mask.Add("cloth.mask", ClothText("mask", "Paint selection only"), actionTip(ClothText("mask_tip",
		"Protect unselected vertices from 3D paint and smoothing. On by default when a selection exists.")),
		selected, selected && MaskBrush)) MaskBrush = !MaskBrush;
	return row.Y + pitch - top;
}
