// Included in ClothAssetPreview.cpp in namespace World.
void ClothAssetPreview::State::ClipRay(ClothBladeRay& ray) const
{
	// Clip to the actual support and the selected character's visible
	// triangles. The cloth solver handles folds and skeletal collision capsules.
	auto boxEntry = [&](const glm::vec3& lo, const glm::vec3& hi)
	{
		float nearT = 0.f, farT = ray.Limit;
		for (int i = 0; i < 3; ++i)
		{
			const float d = ray.Direction[i], origin = ray.Origin[i];
			if (std::abs(d) < 1.e-8f)
			{
				if (origin < lo[i] || origin > hi[i]) return ray.Limit;
				continue;
			}
			const float a = (lo[i] - origin) / d, b = (hi[i] - origin) / d;
			nearT = std::max(nearT, std::min(a, b));
			farT = std::min(farT, std::max(a, b));
			if (nearT > farT) return ray.Limit;
		}
		return nearT;
	};
	for (Entity object : { Ground, Stand })
	{
		if (!object.HasComponent<BoxCollider3DComponent>()) continue;
		const auto& t = object.GetComponent<TransformComponent>();
		const auto& box = object.GetComponent<BoxCollider3DComponent>();
		const auto extent = glm::abs(t.Scale * box.HalfExtents);
		ray.Limit = boxEntry(t.Location - extent, t.Location + extent);
	}
	if (Body.Nodes.empty()) return;
	auto trace = [&](auto&& visit, uint32_t index) -> void
	{
		const auto& node = Body.Nodes[index];
		if (boxEntry(node.Min, node.Max) >= ray.Limit) return;
		if (!node.Count)
		{
			visit(visit, node.First);
			visit(visit, node.First + 1);
			return;
		}
		for (uint32_t i = node.First; i < node.First + node.Count; ++i)
		{
			const auto& tri = Body.Tris[i];
			const auto ab = tri.B - tri.A, ac = tri.C - tri.A;
			const auto p = glm::cross(ray.Direction, ac);
			const float det = glm::dot(ab, p);
			if (std::abs(det) < 1.e-10f) continue;
			const auto delta = ray.Origin - tri.A;
			const float u = glm::dot(delta, p) / det;
			if (u < 0.f || u > 1.f) continue;
			const auto q = glm::cross(delta, ab);
			const float v = glm::dot(ray.Direction, q) / det;
			if (v < 0.f || u + v > 1.f) continue;
			const float depth = glm::dot(ac, q) / det;
			if (depth >= 0.f) ray.Limit = std::min(ray.Limit, depth);
		}
	};
	trace(trace, 0);
}

Draft ClothAssetPreview::State::Finish()
{
	Draft result;
	if (Stroke.Mode == Tool::Grab) ClothSystem::Release(*Stage, Cloth);
	if (Stroke.Changed && Stroke.Working)
	{
		// Transfer only the painted rest mesh. The preview frame may have
		// additional particles and completely different world-space positions.
		result = Source = std::move(Stroke.Working);
	}
	Stroke = {};
	Action = Drag::None;
	return result;
}

Draft ClothAssetPreview::FinishStroke() { return m_State->Finish(); }

Draft ClothAssetPreview::State::Interact(Wui::WuiContext& ctx, const Wui::WuiRect& rect, bool interactive)
{
	const auto& input = ctx.Input();
	CursorRadius = 0.f;
	Hover = UINT32_MAX;
	const bool over = ctx.IsHovered(rect);
	const bool eligible = interactive && !ctx.Modal() && !ctx.IsDragActive(nullptr) &&
		!ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().Active();
	const auto binding = Wui::HashId(Logical.c_str());
	const std::array gestures {
		ctx.RouteDragTarget(PreviewId, rect, "viewport", eligible, binding),
		ctx.RouteDragTarget(Wui::HashId("cloth.preview.cut"), rect, "viewport", eligible, binding, 1),
		ctx.RouteDragTarget(Wui::HashId("cloth.preview.pan"), rect, "viewport", eligible, binding, 2)
	};
	if (!eligible) return Finish();
	const int pressedButton = gestures[2].Pressed ? 2 : gestures[1].Pressed ? 1 : gestures[0].Pressed ? 0 : -1;
	if (Action != Drag::None && (LastFrame + 1 != ctx.Frame() || ctx.Focus() != PreviewId ||
		gestures[Button].Pressed || gestures[Button].Cancelled || (!gestures[Button].Held && !gestures[Button].Released)))
		return Finish();
	const bool press = Action == Drag::None && pressedButton >= 0;
	if (press) Button = pressedButton;
	if (!press && !over && Action == Drag::None) return Finish();
	const auto& gesture = gestures[Button];
	const glm::vec2 origin(rect.X, rect.Y);
	const auto pointer = gesture.Released ? gesture.ReleasePosition : input.MousePos;
	const auto local = (press && Button != 2 && !input.Alt ? gesture.PressPosition : pointer) - origin;
	const auto delta = local - (press ? gesture.PressPosition - origin : Previous);
	Previous = local;
	LastFrame = ctx.Frame();
	if (ctx.WasKeyPressed(KeyCodes::Escape)) return Finish();
	if (Action == Drag::None && over && !input.WantKeyboard && ctx.WasKeyPressed(KeyCodes::F))
		Orbit.FitPending = true;
	if (Action == Drag::None && over && input.Wheel != 0.f)
	{
		Orbit.FramedAspect = 0;
		Orbit.Distance = std::clamp(Orbit.Distance * std::exp(-.13f * input.Wheel), Orbit.Span * .025f,
			Orbit.Span * 24.f);
		Orbit.Update(rect.W / rect.H);
	}
	if (press)
	{
		ctx.SetFocus(PreviewId);
		if (Button == 2) Action = Drag::Pan;
		else if (input.Alt) Action = Drag::Orbit;
	}
	if (Action == Drag::Orbit || Action == Drag::Pan)
	{
		Orbit.FramedAspect = 0;
		ctx.SetCursor(Wui::WuiCursor::Hand);
		if (!press || delta.x != 0.f || delta.y != 0.f)
		{
			if (Action == Drag::Orbit)
			{
				Orbit.Yaw -= delta.x * .008f;
				Orbit.Pitch = std::clamp(Orbit.Pitch + delta.y * .008f, -1.48f, 1.48f);
			}
			else
			{
				const float meters = 2.f * Orbit.Distance * std::tan(OrbitCamera::Fov * .5f) / rect.H;
				Orbit.Center += (Orbit.Up * delta.y - Orbit.Right * delta.x) * meters;
			}
			Orbit.Update(rect.W / rect.H);
		}
		if (!gesture.Held) return Finish();
		return {};
	}
	// Never join cuts across two tabs, a popup or a gap outside the surface.
	const auto* f = Frame();
	if (!Take.Live() || (!press && !over) || !f || !f->Error.empty() || f->Positions.empty()) return Finish();
	auto& work = ClothAuthoring::For(Cloth);
	const Tool selected = work.Mode == Tool::Select ? Tool::Grab : work.Mode;
	const Tool mode = (press || Action == Drag::Tool) && Button == 1 ? Tool::Cut : selected;
	if (Action == Drag::Tool && Stroke.Mode != mode) return Finish();
	const auto& physics = Cloth.GetComponent<ClothInteractionComponent>();
	if ((mode == Tool::Cut && (!physics.Enabled || !physics.Cutting)) ||
		(mode == Tool::Grab && (!physics.Enabled || !physics.AllowGrab))) return Finish();
	const bool smooth = mode == Tool::Smooth || (mode == Tool::Paint && input.Shift);
	const bool brush = mode == Tool::Paint || mode == Tool::Smooth;
	if (brush && !CanEditPattern() && !SelectVertex)
	{
		if (press) work.Error = Wui::Tr("panel.properties.fabric.reset_first", "Reset the cut or torn mesh before painting.");
		return Finish();
	}
	float& radius = brush ? work.Radius : work.CutRadius;
	if (mode != Tool::Grab && !input.WantKeyboard)
	{
		const int sign = int(ctx.WasKeyTriggered(KeyCodes::RightBracket)) - int(ctx.WasKeyTriggered(KeyCodes::LeftBracket));
		if (sign) radius = std::clamp(radius * (sign > 0 ? 1.25f : .8f), brush ? .005f : .001f, brush ? 5.f : .25f);
	}
	auto ray = Orbit.Ray(local, rect);
	ClipRay(ray);
	ClothHit hit;
	const bool visible = ClothSystem::Raycast(*Stage, Cloth, ray.Origin, ray.Direction, hit) &&
		hit.Distance < ray.Limit && hit.Vertex < f->Positions.size();
	if (visible && CanEditPattern()) Hover = hit.Vertex;
	if (brush && !SelectVertex && input.Ctrl && Action == Drag::None)
	{
		if (Hover < f->Weights.size())
		{
			ctx.SetCursor(Wui::WuiCursor::Hand);
			if (press)
			{
				constexpr float ClothWeights::* channels[] = { &ClothWeights::Pin, &ClothWeights::MaxDistance,
					&ClothWeights::Stiffness, &ClothWeights::Thickness, &ClothWeights::Strength };
				work.Values[work.Channel] = f->Weights[Hover].*channels[work.Channel];
			}
		}
		return {};
	}
	if (Action == Drag::None && (!press || Button == 0) && (SelectVertex || (input.Ctrl && mode == Tool::Grab)))
	{
		if (Hover != UINT32_MAX)
		{
			ctx.SetCursor(Wui::WuiCursor::Hand);
			if (press) Pick = Hover;
		}
		return {};
	}
	if (visible || (Action == Drag::Tool && mode == Tool::Grab))
	{
		ctx.SetCursor(Wui::WuiCursor::Hand);
		const float depth = glm::dot(Orbit.Eye - (visible ? hit.Point : Stroke.LastPoint), Orbit.Back);
		const float r = mode == Tool::Grab ? Cloth.GetComponent<ClothDamageComponent>().GrabRadius : radius;
		CursorMode = smooth ? Tool::Smooth : mode;
		if (depth > 0.f) CursorRadius = rect.H * r / (2.f * depth * std::tan(OrbitCamera::Fov * .5f));
	}
	if (press && (mode == Tool::Cut || visible))
	{
		work.Error.clear();
		Stroke.Owner = Cloth;
		Stroke.Mode = mode;
		if (brush && MaskBrush) Stroke.PaintMask = Selection;
		Stroke.LastCursor = local;
		Action = Drag::Tool;
		if (mode == Tool::Grab)
		{
			Stroke.Vertex = hit.Vertex;
			Stroke.LastPoint = hit.Point;
			Stroke.Offset = f->Positions[hit.Vertex] - hit.Point;
			Stroke.PlaneNormal = Orbit.Back;
			if (!ClothSystem::Grab(*Stage, Cloth, hit.Vertex, f->Positions[hit.Vertex]))
			{
				work.Error = Wui::Tr("viewport.cloth.pinned", "Grab a free vertex away from the pinned edge.");
				return Finish();
			}
		}
	}
	if (Action != Drag::Tool) return {};
	if (mode == Tool::Cut)
	{
		const float length = glm::distance(Stroke.LastCursor, local);
		if (length > 0.f)
		{
			// Each pointer event becomes one continuous sweep, including when
			// both endpoints are outside the cloth. The solver owns seam continuity.
			const int steps = std::clamp(int(std::ceil(length / std::max(1.f, rect.H / 180.f))), 1, 64);
			std::vector<ClothBladeRay> samples(size_t(steps) + 1);
			for (int i = 0; i < steps; ++i)
			{
				samples[i] = Orbit.Ray(glm::mix(Stroke.LastCursor, local, float(i) / steps), rect);
				ClipRay(samples[i]);
			}
			samples.back() = ray;
			ClothSystem::CutSurfaceStroke(*Stage, Cloth, samples, radius, Stroke.HasPoint);
			Stroke.HasPoint = true;
			Stroke.LastCursor = local;
		}
	}
	else if (mode == Tool::Grab)
	{
		if (!f->GripSlipped && !press && gesture.Held)
		{
			const float t = glm::dot(Stroke.LastPoint - ray.Origin, Stroke.PlaneNormal) /
				glm::dot(ray.Direction, Stroke.PlaneNormal);
			if (t > 0.f && t < ray.Limit &&
				!ClothSystem::Grab(*Stage, Cloth, Stroke.Vertex, ray.Origin + t * ray.Direction + Stroke.Offset))
				return Finish();
		}
		if (f->GripSlipped) work.Error = Wui::Tr("panel.properties.fabric.slipped",
			"Grip slipped  ·  Release the mouse before grabbing again");
	}
	else if (!visible) Stroke.HasPoint = false;
	else if (!Stroke.HasPoint || glm::distance(hit.Point, Stroke.LastPoint) > work.Radius * .05f)
	{
		// A fast drag can travel more than one brush diameter between frames.
		// Recast intermediate dabs against the visible surface instead of mixing
		// vertex IDs across seams or painting through the character.
		if (Stroke.HasPoint && Stroke.Working)
		{
			const float travel = glm::distance(Stroke.LastCursor, local);
			const float spacing = std::max(1.f, CursorRadius * .65f);
			const int count = std::clamp(int(std::ceil(travel / spacing)), 1, 8);
			for (int i = 1; i < count; ++i)
			{
				auto dab = Orbit.Ray(glm::mix(Stroke.LastCursor, local, float(i) / count), rect);
				ClipRay(dab);
				ClothHit surface;
				if (ClothSystem::Raycast(*Stage, Cloth, dab.Origin, dab.Direction, surface) && surface.Distance < dab.Limit)
					ClothAuthoring::Paint(Stroke, surface, smooth);
			}
		}
		ClothAuthoring::Paint(Stroke, hit, smooth);
		Stroke.HasPoint = true;
		Stroke.LastPoint = hit.Point;
		Stroke.LastCursor = local;
	}
	return gesture.Held ? Draft{} : Finish();
}

void ClothAssetPreview::State::Draw(Wui::WuiContext& ctx, const Wui::WuiRect& rect)
{
	const auto& theme = Wui::CurrentTheme();
	Wui::ClipScope clip(ctx, rect);
	if (!Renderer::GetDevice()) return;
	const auto now = Clock::now();
	Resize(uint32_t(rect.W), uint32_t(rect.H), now);
	const bool continuous = LastDrawFrame + 1 == ctx.Frame() && LastTime != Clock::time_point{};
	const float elapsed = continuous ? std::chrono::duration<float>(now - LastTime).count() : 0.f;
	LastDrawFrame = ctx.Frame();
	LastTime = now;
	float dt = Running && Stroke.Mode != Tool::Paint && Stroke.Mode != Tool::Smooth ? elapsed : 0.f;
	const bool singleStep = AdvanceOne && Take.Live();
	if (singleStep)
	{
		// Round toward the next float so one tick reaches the solver's double
		// accumulator even at fixed frequencies not representable in binary.
		dt = std::nextafter(1.f / std::clamp(PhysicsSettings::Get().FixedStepHz, 1u, 240u), 1.f);
		AdvanceOne = false;
	}
	auto& work = ClothAuthoring::For(Cloth);
	if (Take.Live())
	{
		ClothSystem::SetWeightPreview(*Stage, Cloth, work.AutoWeights);
		ClothSystem::SetWeightChannel(*Stage, Cloth, static_cast<uint8_t>(work.Channel));
		ClothSystem::SetPreviewSelection(*Stage, Cloth, Selection, Hover != UINT32_MAX ? Hover : PatternHover);
	}
	else
	{
		dt = 0.f;
		// Only presentation flags change while reviewing a cached pose. Its
		// original weights, contacts, solver statistics and topology stay intact.
		auto& sample = Take.ShowA ? Take.Reference : Take.Frames[Take.Cursor];
		sample.Frame->WeightPreview = work.AutoWeights;
		sample.Frame->WeightChannel = static_cast<uint8_t>(work.Channel);
	}
	// An append can also evict the oldest sample, leaving the count unchanged.
	// Recording's stored sample time increases strictly even for paused edits.
	const double previous = Timing && !Take.Frames.empty() ? Take.Frames.back().Seconds : -1.;
	const auto stageStart = Timing ? Clock::now() : Clock::time_point{};
	Stage->BeginFrame();
	View->SetDeltaSeconds(dt);
	SceneRendererOptions options;
	options.ShowGrid = true;
	View->BeginScene(Stage.get(), options);
	View->SubmitScene(Camera(Orbit.Projection), Orbit.Transform);
	View->EndScene();
	const auto stageEnd = Timing ? Clock::now() : Clock::time_point{};
	if (Take.Live() && Take.Enabled)
	{
		const float maxDt = 4.f / std::clamp(PhysicsSettings::Get().FixedStepHz, 1u, 240u);
		if (const auto* frame = Frame())
			Take.Record(*frame, std::min(dt, maxDt), Stroke.Mode == Tool::Grab, singleStep);
	}
	const auto recordEnd = Timing ? Clock::now() : Clock::time_point{};
	const auto color = View->GetColorTexture();
	if (!color) return;
	if (Timing && Timing->Rows.size() < Timing->Rows.capacity())
	{
		if (const auto* frame = Frame())
		{
			const auto& extent = color->GetDesc().Extent;
			const bool appended = !Take.Frames.empty() && Take.Frames.back().Seconds > previous;
			const double stageMs = std::chrono::duration<double, std::milli>(stageEnd - stageStart).count();
			const double recordMs = Take.Live() && Take.Enabled
				? std::chrono::duration<double, std::milli>(recordEnd - stageEnd).count() : 0.;
			Timing->Rows.push_back({ Renderer::FrameNumber() + 1, frame->Revision, frame->TopologyRevision,
				Take.Frames.size(), Take.Bytes, appended ? Take.Frames.back().Bytes : 0, frame->Positions.size(),
				stageMs, recordMs, extent.Width, extent.Height, frame->CutSegments, frame->TornEdges,
				Take.Live(), Running, Take.Enabled, appended, Stroke.Mode == Tool::Cut });
		}
	}
	if (Capture && Capture->Tick(color)) Capture.reset();
	auto& registry = Wui::WuiTextureRegistry::Get();
	if (Texture == 0 || Generation != registry.Generation())
	{
		Texture = registry.Register(color);
		Generation = registry.Generation();
	}
	else registry.Update(Texture, color);
	Wui::Image(ctx, rect, Texture, {0, 1, 1, -1}, theme);
	Wui::DrawFocusRing(ctx, rect, PreviewId, theme);
	if (CursorRadius > 0.f)
	{
		// Screen-space cursor, sized from the hit depth. All world-space debug
		// geometry is drawn by the scene renderer with its own depth buffer.
		const float r = std::clamp(CursorRadius, theme.PadSmall, std::max(rect.W, rect.H));
		const auto point = ctx.Input().MousePos;
		const Wui::WuiRect circle {point.x - r, point.y - r, 2.f * r, 2.f * r};
		const auto tint = CursorMode == Tool::Cut ? theme.Danger : CursorMode == Tool::Smooth ? theme.Success :
			CursorMode == Tool::Grab ? theme.Warning : theme.Accent;
		Wui::HighlightOutline(ctx, circle, theme.WindowBg, r, theme.PadSmall);
		Wui::HighlightOutline(ctx, circle, tint, r, theme.PadSmall * .5f);
	}
}

Draft ClothAssetPreview::Render(Wui::WuiContext& ctx, const Wui::WuiRect& rect, bool interactive)
{
	auto& s = *m_State;
	if (!s.Source || rect.W < 1.f || rect.H < 1.f) return s.Finish();
	s.Replay();
	const float aspect = rect.W / rect.H;
	if (s.Orbit.FitPending || (s.Orbit.FramedAspect > 0.f && s.Orbit.FramedAspect != aspect))
	{
		Bounds box;
		if (const auto* frame = s.Frame(); frame && !frame->Positions.empty())
			for (const auto& point : frame->Positions) box.Add(point);
		else box = s.Rest;
		if (!s.Body.Nodes.empty())
		{
			box.Add(s.Body.LocalMin);
			box.Add(s.Body.LocalMax);
		}
		s.Orbit.Fit(box, aspect);
	}
	else s.Orbit.Update(aspect);
	if (interactive) ctx.RegisterFocusable(PreviewId, rect);
	const Draft changed = s.Interact(ctx, rect, interactive);
	// Preserve the editable topology between strokes, including the release
	// frame. A new pin can otherwise trigger a fracture before the next dab.
	if (changed && s.Running) SetPlaying(false);
	s.Draw(ctx, rect);
	auto& access = Wui::WuiAccessibility::Get();
	if (access.Enabled())
	{
		Wui::WuiAccessNode node;
		node.Id = PreviewId;
		node.Window = access.CurrentWindow();
		node.Panel = access.CurrentPanel();
		node.Kind = "viewport";
		node.Label = Wui::Tr("cloth.preview", "Cloth preview");
		node.Tooltip = Wui::Tr("cloth.preview.help", "Left drag to use the tool, right drag to cut. Alt + drag to orbit, middle drag to pan, wheel to zoom, F to frame.");
		node.Rect = rect;
		node.Focused = ctx.Focus() == PreviewId;
		node.Enabled = node.Interactive = interactive;
		if (const auto* frame = s.Frame())
		{
			node.Value = std::to_string(uint32_t(rect.W)) + "x" + std::to_string(uint32_t(rect.H)) +
				" live=" + std::to_string(IsLive()) + " topology=" + std::to_string(frame->TopologyRevision) +
				" hover=" + std::to_string(s.Hover) + " selected=" +
				std::to_string(std::count_if(s.Selection.begin(), s.Selection.end(), [](uint8_t b) { return b != 0; })) +
				" vertices=" + std::to_string(frame->Positions.size()) + " cuts=" + std::to_string(frame->CutSegments) +
				" torn=" + std::to_string(frame->TornEdges) + " frame=" + std::to_string(frame->Revision) +
				" quality=" + ClothQualityName(frame->Quality.Mode) +
				" inherited=" + std::to_string(!s.Quality) +
				" budgetMs=" + std::to_string(frame->Quality.TargetMs()) +
				" targetMs=" + std::to_string(frame->Quality.TargetMs()) +
				" storedBudgetMs=" + std::to_string(frame->Quality.BudgetMs) +
				" substeps=" + std::to_string(frame->EffectiveSubsteps) + " iterations=" + std::to_string(frame->EffectiveIterations) +
				" detail=" + std::to_string(frame->Detail) + " renderDetail=" + std::to_string(frame->RenderDetail) +
				" qualityReasons=" + std::to_string(frame->QualityReasons) +
				" channel=" + std::to_string(frame->WeightChannel) + " weights=" + std::to_string(frame->WeightPreview) +
				" grabbing=" + std::to_string(s.Stroke.Mode == Tool::Grab) + " playing=" + std::to_string(s.Running) +
				" thickness=" + std::to_string(frame->Thickness) +
				" yaw=" + std::to_string(s.Orbit.Yaw) + " pitch=" + std::to_string(s.Orbit.Pitch) +
				" centerX=" + std::to_string(s.Orbit.Center.x) + " centerY=" + std::to_string(s.Orbit.Center.y) +
				" centerZ=" + std::to_string(s.Orbit.Center.z) + " gesture=" +
				(s.Action == State::Drag::Pan ? "pan" : s.Action == State::Drag::Orbit ? "orbit" :
					s.Action == State::Drag::Tool ? "tool" : "none");
			if (const auto* asset = ClothSystem::PeekAsset(*s.Stage, s.Cloth))
				node.Value += " density=" + std::to_string(asset->Fabric.Density);
			if (!frame->Weights.empty() && frame->WeightChannel < 5)
			{
				constexpr float ClothWeights::* channels[] = { &ClothWeights::Pin, &ClothWeights::MaxDistance,
					&ClothWeights::Stiffness, &ClothWeights::Thickness, &ClothWeights::Strength };
				const auto member = channels[frame->WeightChannel];
				double sum = 0, outside = 0;
				for (size_t i = 0; i < frame->Weights.size(); ++i)
				{
					const float value = frame->Weights[i].*member;
					sum += value;
					if (i >= s.Selection.size() || !s.Selection[i]) outside += value;
				}
				node.Value += " masked=" + std::to_string(s.MaskBrush && !s.Selection.empty())
					+ " outsideSum=" + std::to_string(outside);
				node.Value += " weightMean=" + std::to_string(sum / frame->Weights.size());
			}
		}
		access.Register(node);
	}
	return changed;
}
