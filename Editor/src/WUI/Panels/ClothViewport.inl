// Included after ViewportOcclusionHelper in ViewportPanel.cpp.
namespace
{
	bool HandleClothTool(ViewportHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity selected, ClothAuthoring::Stroke& stroke, bool blocked)
	{
		using namespace ClothAuthoring;
		const auto scene = host.GetActiveScene();
		const bool eligible = scene && selected.IsValid() && selected.GetScene() == scene.get() &&
			selected.HasComponent<ClothComponent>() && selected.GetComponent<ClothComponent>().Enabled &&
			!host.IsPlaying() && !host.IsSimulating() && !host.IsReadOnlyMode() && !scene->IsActive() &&
			host.GetEditorToolMode() == EditorToolMode::Select && host.HasRenderedScene() &&
			!host.GetSelectionFilter().IsLayerLocked(SelectionFilter::ClassifyEntityLayer(selected, *scene));
		const bool textFocus = ctx.IsTextInputActive() || Wui::WuiTextFocus::Get().Active();
		const auto& input = ctx.Input();
		const bool overScene = !blocked && ctx.IsHovered(rect) && !input.Alt && !input.MouseDown[1] && !input.MouseDown[2];
		const bool escape = !textFocus && ctx.WasKeyPressed(KeyCodes::Escape) &&
			(overScene || ctx.Focus() == Wui::HashId("viewport"));
		if (stroke.Mode != Tool::Select &&
			(!eligible || !overScene || textFocus || escape || stroke.Owner != selected || !input.MouseDown[0] ||
			 For(selected).Mode != stroke.Mode))
			EndStroke(host, stroke);
		if (!eligible) { SyncWeightPreview({}); return false; }
		auto& work = For(selected);
		if (escape) SetTool(work, Tool::Select);
		SyncWeightPreview(selected);
		if (work.Mode == Tool::Select) return false;

		const auto& theme = host.Theme();
		const auto mode = work.Mode;
		const bool brush = mode == Tool::Paint || mode == Tool::Smooth;
		const bool smooth = mode == Tool::Smooth || (mode == Tool::Paint && input.Shift);
		const auto& reg = std::as_const(*scene).GetRegistry();
		const entt::entity handle = static_cast<entt::entity>(selected);
		const auto* physical = reg.try_get<ClothInteractionComponent>(handle);
		const bool canGrab = !physical || (physical->Enabled && physical->AllowGrab);
		const bool canCut = physical && physical->Enabled && physical->Cutting;
		const bool enabled = brush || (mode == Tool::Grab ? canGrab : canCut);
		const auto* frame = ClothSystem::GetFrame(*scene, handle);
		const bool slipped = stroke.Mode == Tool::Grab && frame && frame->GripSlipped;

		const std::string hint = slipped
			? Wui::Tr("panel.properties.fabric.slipped", "Grip slipped  ·  Release the mouse before grabbing again")
			: mode == Tool::Grab
			? (canGrab ? Wui::Tr("viewport.cloth.grab", "Drag to grab  ·  Release to drop  ·  Esc to exit")
				: Wui::Tr("viewport.cloth.no_grab", "Enable interaction and grabbing in Properties"))
			: mode == Tool::Cut
				? (canCut ? Wui::Tr("viewport.cloth.cut", "Drag to cut  ·  [ ] radius  ·  Esc to exit")
					: Wui::Tr("viewport.cloth.no_cut", "Enable interaction and cutting in Properties"))
				: smooth ? Wui::Tr("viewport.cloth.smooth", "Smooth  ·  [ ] radius  ·  Esc to exit")
					: Wui::Tr("viewport.cloth.paint", "Paint  ·  Shift to smooth  ·  [ ] radius  ·  Esc to exit");
		Wui::ClipScope clip(ctx, rect);
		const float width = std::min(rect.W - theme.Pad * 2, ctx.MeasureTextWidth(hint, theme.FontSizeSmall) + theme.Pad * 2);
		// Leave the lower corners for partition, LOD and axis overlays, including in narrow docks.
		const float top = rect.Y + theme.ControlHeight + theme.Pad * 3;
		const Wui::WuiRect bar { rect.X + (rect.W - width) * 0.5f, top,
			width, theme.ControlHeight };
		if (width > theme.Pad * 2 && bar.Y + bar.H <= rect.Y + rect.H)
		{
			Wui::PanelBackground(ctx, bar, theme.PanelHeader, theme.Radius);
			Wui::Label(ctx, { bar.X + theme.Pad, bar.Y + (bar.H - theme.FontSizeSmall) * 0.5f },
				Wui::EllipsizeMiddleToWidth(ctx, hint, width - theme.Pad * 2, theme.FontSizeSmall),
				enabled && !slipped ? theme.Text : theme.Warning, theme.FontSizeSmall);
			RegisterReadonlyNode(Wui::HashId("viewport.cloth.hint"), "text",
				Wui::Tr("panel.properties.fabric.Tool", "Viewport tool"), hint, bar);
			ctx.RegisterOverlayRect(bar);
		}
		if (!overScene || textFocus || !enabled || ctx.HitTestRaw(bar, input.MousePos))
		{
			if (stroke.Mode != Tool::Select) EndStroke(host, stroke);
			return true;
		}
		// Keep the stroke latched until mouse-up. EndStroke then explicitly
		// releases the solver grip before the next press is allowed to grab.
		if (slipped) return true;
		if (!frame || (stroke.Mode == Tool::Grab && stroke.Vertex >= frame->Positions.size()))
		{
			if (stroke.Mode != Tool::Select) EndStroke(host, stroke);
			return true;
		}
		float& radius = brush ? work.Radius : work.CutRadius;
		if (mode != Tool::Grab)
		{
			const int step = int(ctx.WasKeyTriggered(KeyCodes::RightBracket)) - int(ctx.WasKeyTriggered(KeyCodes::LeftBracket));
			if (step) radius = std::clamp(radius * (step > 0 ? 1.25f : 0.8f), brush ? 0.005f : 0.001f, brush ? 5.0f : 0.25f);
		}

		const glm::vec2 local = input.MousePos - glm::vec2(rect.X, rect.Y);
		const auto camera = host.GetGizmoCamera();
		const glm::mat4 inv = glm::inverse(camera.ViewProjection);
		auto ray = [&](glm::vec2 at, glm::vec3& origin, glm::vec3& direction)
		{
			const auto projected = inv * glm::vec4(2.f*at.x/rect.W-1.f,1.f-2.f*at.y/rect.H,0.f,1.f);
			if (std::abs(projected.w) < 1.e-7f) return false;
			const glm::vec3 point = glm::vec3(projected)/projected.w;
			direction = glm::normalize(camera.IsOrthographic ? camera.Forward : point-camera.Position);
			origin = camera.IsOrthographic ? point - direction * glm::dot(point-camera.Position,direction) : camera.Position;
			return true;
		};
		glm::vec3 origin, direction;
		if (!ray(local,origin,direction)) return true;
		ViewportOcclusionHelper occ;
		occ.EnsureInit(scene, true, camera, rect, handle);
		const auto* damage = reg.try_get<ClothDamageComponent>(handle);
		const float gripRadius = damage && std::isfinite(damage->GrabRadius)
			? std::clamp(damage->GrabRadius, 0.01f, 0.3f) : ClothDamageComponent {}.GrabRadius;
		const auto drawFootprint = [&](uint32_t vertex, const glm::vec3& center)
		{
			// Solver positions and the grip radius are already in world metres.
			glm::vec3 normal = vertex < frame->Normals.size() ? frame->Normals[vertex] : camera.Forward;
			normal = glm::length(normal) > 1e-5f ? glm::normalize(normal) : camera.Forward;
			const auto axis = std::abs(glm::dot(normal, camera.Up)) < 0.98f ? camera.Up : camera.Right;
			const auto u = glm::normalize(glm::cross(normal, axis));
			glm::mat4 basis(1.0f);
			basis[0] = glm::vec4(u, 0);
			basis[1] = glm::vec4(glm::cross(normal, u), 0);
			basis[2] = glm::vec4(normal, 0);
			basis[3] = glm::vec4(center, 1);
			occ.PushOccludedWorldCircle(ctx, basis, glm::vec3(0), mode == Tool::Grab ? gripRadius : radius, 0,
				mode == Tool::Cut ? theme.Danger : smooth ? theme.Success : theme.Accent, theme.PadSmall * 0.5f, handle, 32);
		};
		if (stroke.Mode == Tool::Grab)
		{
			const auto anchor = frame->Positions[stroke.Vertex];
			drawFootprint(stroke.Vertex, anchor);
			// Preserve cursor-to-vertex offset and camera-plane depth, even when the ray leaves the cloth.
			const float denominator = glm::dot(direction, stroke.PlaneNormal);
			if (std::abs(denominator) > 1e-5f)
			{
				const float depth = glm::dot(stroke.LastPoint - origin, stroke.PlaneNormal) / denominator;
				const auto target = origin + depth * direction + stroke.Offset;
				if (depth > 0 && !occ.IsOccluded(target, false, 0, handle))
				{
					if (ClothSystem::Grab(*scene, handle, stroke.Vertex, target))
						occ.PushOccludedWorldSegment(ctx, anchor, target, theme.Warning, theme.PadSmall * 0.5f, handle);
					else EndStroke(host, stroke);
				}
			}
			return true;
		}
		auto visibleHit = [&](const glm::vec3& start, const glm::vec3& dir, ClothHit& hit)
		{
			if (!ClothSystem::Raycast(*scene, handle, start, dir, hit) || occ.IsOccluded(hit.Point, false, 0, handle))
				return false;
			for (auto other : reg.view<ClothComponent>())
			{
				ClothHit nearer;
				if (other != handle && ClothSystem::Raycast(*scene, other, start, dir, nearer) && nearer.Distance < hit.Distance)
					return false;
			}
			return true;
		};
		ClothHit hit;
		if (!visibleHit(origin,direction,hit))
		{
			stroke.HasPoint = false;
			return true;
		}
		if (hit.Vertex >= frame->Positions.size()) return true;
		drawFootprint(hit.Vertex, mode == Tool::Grab ? frame->Positions[hit.Vertex] : hit.Point);

		if (ctx.IsClicked(rect) && stroke.Mode == Tool::Select)
		{
			// The rendered entity ID also rejects animated and skinned occluders.
			const Entity front = host.PickEntityAt(local);
			if (front.IsValid() && front != selected) return true;
			ctx.ConsumePointerClick();
			stroke.Owner = selected;
			stroke.Mode = mode;
			stroke.Vertex = hit.Vertex;
			stroke.PlaneNormal = camera.Forward;
			stroke.Offset = frame->Positions[hit.Vertex] - hit.Point;
			if (mode == Tool::Grab && !ClothSystem::Grab(*scene, handle, hit.Vertex, frame->Positions[hit.Vertex]))
			{
				work.Error = Wui::Tr("viewport.cloth.pinned", "Grab a free vertex away from the pinned edge.");
				stroke = {};
				return true;
			}
			work.Error.clear();
		}
		if (stroke.Mode != mode || !input.MouseDown[0]) return true;
		if (mode == Tool::Cut && stroke.HasPoint && glm::distance(hit.Point, stroke.LastPoint) > 1e-5f)
		{
			// Follow folds instead of cutting a chord through empty space. Keep the
			// segments from this pointer event together, except at a true occlusion.
			const float spacing = std::max(1.f, rect.H/60.f);
			const int steps = std::clamp(int(std::ceil(glm::distance(local,stroke.LastCursor)/spacing)),1,16);
			if (steps == 1) ClothSystem::Cut(*scene,handle,stroke.LastPoint,hit.Point,work.CutRadius);
			else
			{
				std::vector<glm::vec3> points;
				points.reserve(size_t(steps)+1);
				points.push_back(stroke.LastPoint);
				auto flush = [&] {
					if (points.size()>1) ClothSystem::CutStroke(*scene,handle,points,work.CutRadius);
					points.clear();
				};
				for (int i=1;i<steps;++i)
				{
					ClothHit sample;
					glm::vec3 start, dir;
					const auto cursor = glm::mix(stroke.LastCursor,local,float(i)/steps);
					if (ray(cursor,start,dir) && visibleHit(start,dir,sample)) points.push_back(sample.Point);
					else flush();
				}
				points.push_back(hit.Point);
				flush();
			}
		}
		if (brush && (!stroke.HasPoint || glm::distance(hit.Point, stroke.LastPoint) > work.Radius * 0.05f))
		{
			if (Paint(stroke, hit, smooth)) host.MarkDocumentDirty();
		}
		else if (brush) return true; // Accumulate sub-threshold motion until the next dab.
		stroke.HasPoint = true;
		stroke.LastCursor = local;
		stroke.LastPoint = hit.Point;
		return true;
	}
}
