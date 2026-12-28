// Included after ViewportOcclusionHelper in ViewportPanel.cpp.
namespace
{
	// Gizmo visibility is a yes/no test with a surface bias. The blade needs
	// the actual depth, including blockers between two layers of one garment.
	float BladeMeshLimit(const SceneOccluder& object, const MeshRendererComponent* renderer,
		const glm::vec3& origin, const glm::vec3& direction, float limit)
	{
		const auto start = object.HasInvMatrix ? glm::vec3(object.InvWorldMatrix * glm::vec4(origin, 1)) : origin;
		// Do not normalize after transforming: t remains a world-space distance.
		const auto dir = object.HasInvMatrix ? glm::mat3(object.InvWorldMatrix) * direction : direction;
		auto boxEntry = [&](const glm::vec3& lo, const glm::vec3& hi)
		{
			float nearT = 0.f, farT = limit;
			for (int axis = 0; axis < 3; ++axis)
			{
				if (std::abs(dir[axis]) < 1.e-9f)
				{
					if (start[axis] < lo[axis] || start[axis] > hi[axis]) return limit;
					continue;
				}
				const float a = (lo[axis] - start[axis]) / dir[axis];
				const float b = (hi[axis] - start[axis]) / dir[axis];
				nearT = std::max(nearT, std::min(a, b));
				farT = std::min(farT, std::max(a, b));
				if (nearT > farT) return limit;
			}
			return nearT;
		};
		if (!object.HasInvMatrix) return boxEntry(object.WorldMin, object.WorldMax);
		const auto* mesh = object.MeshData.get();
		if (!mesh || mesh->Nodes.empty())
		{
			if (renderer && !renderer->Mesh.HasPath() && !renderer->Mesh.Identity.IsValid())
			{
				using Shape = MeshRendererComponent::PrimitiveShape;
				if (renderer->Primitive == Shape::Plane)
					return boxEntry({-.5f, 0, -.5f}, {.5f, 0, .5f});
				if (renderer->Primitive == Shape::Sphere)
				{
					const float a = glm::dot(dir, dir), b = glm::dot(start, dir);
					const float c = glm::dot(start, start) - .25f, det = b*b - a*c;
					if (c <= 0.f) return 0.f;
					return det >= 0.f && b < 0.f ? std::min(limit, c / (std::sqrt(det) - b)) : limit;
				}
			}
			return boxEntry(object.LocalMin, object.LocalMax);
		}

		// Reuse the viewport's cached triangle BVH. A pick per sample would
		// wait for the GPU and read back the entire entity ID buffer.
		auto trace = [&](auto&& self, uint32_t index) -> void
		{
			const auto& node = mesh->Nodes[index];
			if (boxEntry(node.Min, node.Max) >= limit) return;
			if (!node.Count)
			{
				self(self, node.First);
				self(self, node.First + 1);
				return;
			}
			for (uint32_t i = node.First; i < node.First + node.Count; ++i)
			{
				const auto& triangle = mesh->Tris[i];
				const auto edge = triangle.B - triangle.A, side = triangle.C - triangle.A;
				const auto h = glm::cross(dir, side);
				const float det = glm::dot(edge, h);
				if (std::abs(det) < 1.e-10f) continue;
				const auto delta = start - triangle.A;
				const float u = glm::dot(delta, h) / det;
				if (u < 0 || u > 1) continue;
				const auto q = glm::cross(delta, edge);
				const float v = glm::dot(dir, q) / det;
				if (v < 0 || u + v > 1) continue;
				const float distance = glm::dot(side, q) / det;
				if (distance >= 0 && distance < limit) limit = distance;
			}
		};
		trace(trace, 0);
		return limit;
	}

	void LimitClothBlade(Scene& scene, entt::entity owner, const ViewportOcclusionHelper& occ, ClothBladeRay& ray)
	{
		const auto& registry = std::as_const(scene).GetRegistry();
		const auto solid = Physics::PhysicsQuerySystem::Raycast(scene, ray.Origin, ray.Direction, ray.Limit);
		if (solid.Hit && solid.Entity != owner && scene.IsEntityInActiveDataLayers(solid.Entity))
			ray.Limit = std::min(ray.Limit, solid.Distance);
		if (!occ.SharedOccluders) return;
		for (const auto& object : *occ.SharedOccluders)
		{
			const auto entity = object.Owner;
			if (entity == owner || !RayOverlapsSegmentAABB(ray.Origin, ray.Direction, ray.Limit + .02f,
				object.WorldMin, object.WorldMax) || !registry.valid(entity) || !scene.IsEntityInActiveDataLayers(entity))
				continue;
			// A converted garment's rest mesh and a capsule's box proxy do not
			// represent the visible surface. The solver clips to the posed cloth.
			const auto* renderer = registry.try_get<MeshRendererComponent>(entity);
			if (!renderer && !object.MeshData &&
				registry.any_of<BoxCollider3DComponent, SphereCollider3DComponent, CapsuleCollider3DComponent>(entity))
				continue;
			if (registry.all_of<ClothComponent>(entity))
			{
				const auto* garment = ClothSystem::GetFrame(scene, entity);
				if (garment && garment->ReplacesSource && garment->TargetSubmesh < 0) continue;
			}
			ray.Limit = BladeMeshLimit(object, renderer, ray.Origin, ray.Direction, ray.Limit);
		}
	}

	// Only the ring needs a point query. The solver clips the entire sweep
	// against the displayed garments and posed capsules.
	bool BladeTipOccluded(const Scene& scene, entt::entity owner, const ClothBladeRay& ray, float depth)
	{
		const auto& registry = scene.GetRegistry();
		for (auto [entity, cloth] : registry.view<ClothComponent>().each())
		{
			if (!cloth.Enabled || scene.IsPendingDestroy(entity) || !scene.IsEntityInActiveDataLayers(entity)) continue;
			ClothHit hit;
			if (entity != owner && ClothSystem::Raycast(scene, entity, ray.Origin, ray.Direction, hit) &&
				hit.Distance <= depth) return true;
			const auto* frame = ClothSystem::GetFrame(scene, entity);
			if (!frame) continue;
			for (const auto& capsule : frame->Capsules)
			{
				// Closest point on the capsule axis projected into the ray's
				// perpendicular plane, then clamp its depth to the sight line.
				const auto a = capsule.PointA - ray.Origin;
				const auto axis = capsule.PointB - capsule.PointA;
				const auto side = axis - ray.Direction * glm::dot(axis, ray.Direction);
				const float len2 = glm::dot(side, side);
				const float u = len2 > 1.e-12f ? std::clamp(-glm::dot(a, side) / len2, 0.f, 1.f) : 0.f;
				const float t = std::clamp(glm::dot(a + axis * u, ray.Direction), 0.f, depth);
				if (CharacterClothSystem::SignedDistanceToCapsule(ray.Origin + t * ray.Direction, capsule) <= 0.f)
					return true;
			}
		}
		return false;
	}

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
			(!eligible || !overScene || textFocus || escape || stroke.Owner != selected ||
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
		const auto toolId = Wui::HashId("viewport.cloth.tool");
		const uint64_t owner = selected.HasComponent<UUIDComponent>()
			? static_cast<uint64_t>(selected.GetComponent<UUIDComponent>().ID) : static_cast<uint64_t>(handle);
		const auto gesture = ctx.RouteDragTarget(toolId, rect, "viewport", enabled && !textFocus,
			owner ^ (uint64_t(mode) << 56));
		if (stroke.Mode != Tool::Select && (gesture.Pressed || gesture.Cancelled ||
			(!gesture.Held && !gesture.Released) || ctx.Focus() != Wui::HashId("viewport")))
			EndStroke(host, stroke);
		// Finalize the last paint sample or grab even if a down/up pair was
		// delivered together or the final ray leaves the cloth silhouette.
		struct FinishOnRelease
		{
			ViewportHost& Host;
			Stroke& Active;
			bool Released;
			~FinishOnRelease()
			{
				if (Released && Active.Mode != Tool::Select) EndStroke(Host, Active);
			}
		} finish { host, stroke, gesture.Released };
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
		auto& access = Wui::WuiAccessibility::Get();
		if (access.Enabled())
		{
			Wui::WuiAccessNode node;
			node.Id = toolId;
			node.Window = ctx.WindowKey();
			node.Panel = ctx.PanelId();
			node.Kind = "viewport";
			node.Label = Wui::Tr("panel.properties.fabric.Tool", "Viewport tool");
			node.Value = "owner=" + std::to_string(owner) + " mode=" + std::to_string(static_cast<int>(mode)) +
				" held=" + std::to_string(gesture.Held) + " cuts=" + std::to_string(frame ? frame->CutSegments : 0);
			node.Tooltip = hint;
			node.Rect = rect;
			node.Enabled = node.Interactive = enabled && !textFocus;
			node.Focused = ctx.Focus() == Wui::HashId("viewport");
			access.Register(node);
		}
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
		if (gesture.Pressed) ctx.SetFocus(Wui::HashId("viewport"));
		if (mode == Tool::Cut)
		{
			// OS focus loss may synthesize a mouse-up. Only accept a real
			// release in the same viewport, never a jump across a hidden tab.
			const char* hidden = std::getenv("WLD_WINDOW_HIDDEN");
			const bool injected = hidden && std::strcmp(hidden, "1") == 0;
			const bool inactive = !injected && Application::HasInstance() &&
				(!Application::Get().GetWindow().IsFocused() || !Application::Get().GetWindow().IsForegroundApp());
			if (inactive || host.IsFlyNavigating() || ctx.Modal() || ctx.IsDragActive(nullptr) || ctx.IsPointerClickConsumed())
			{
				if (stroke.Mode == Tool::Cut) EndStroke(host, stroke);
				return true;
			}
			if (stroke.Mode == Tool::Cut && (ctx.Focus() != Wui::HashId("viewport") ||
				ctx.Frame() != stroke.LastCutFrame + 1))
				EndStroke(host, stroke);
		}
		// Keep the stroke latched until mouse-up. EndStroke then explicitly
		// releases the solver grip before the next press is allowed to grab.
		if (slipped) return true;
		if (!frame || (mode == Tool::Cut && (!frame->Error.empty() || frame->Positions.empty())) ||
			(stroke.Mode == Tool::Grab && stroke.Vertex >= frame->Positions.size()))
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

		const auto pointer = gesture.Pressed && mode != Tool::Cut ? gesture.PressPosition
			: gesture.Released ? gesture.ReleasePosition : input.MousePos;
		const glm::vec2 local = pointer - glm::vec2(rect.X, rect.Y);
		const auto camera = host.GetGizmoCamera();
		const glm::mat4 inv = glm::inverse(camera.ViewProjection);
		auto ray = [&](glm::vec2 at, glm::vec3& origin, glm::vec3& direction)
		{
			const auto projected = inv * glm::vec4(2.f*at.x/rect.W-1.f,1.f-2.f*at.y/rect.H,0.f,1.f);
			if (std::abs(projected.w) < 1.e-7f) return false;
			const glm::vec3 point = glm::vec3(projected)/projected.w;
			direction = glm::normalize(camera.IsOrthographic ? camera.Forward : point-camera.Position);
			origin = camera.IsOrthographic ? point - direction * glm::dot(point-camera.Position,direction) : camera.Position;
			return std::isfinite(glm::dot(origin, origin)) && std::isfinite(glm::dot(direction, direction));
		};
		glm::vec3 origin, direction;
		if (!ray(local,origin,direction))
		{
			if (stroke.Mode == Tool::Cut) EndStroke(host, stroke);
			return true;
		}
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
		if (mode == Tool::Cut)
		{
			// The inspector selects the only editable garment. Arm on blank
			// space too, so a single event can cross both hems of the cloth.
			if (gesture.Pressed && ctx.Focus() == Wui::HashId("viewport"))
			{
				stroke.Owner = selected;
				stroke.Mode = Tool::Cut;
				stroke.LastCursor = gesture.PressPosition - glm::vec2(rect.X, rect.Y);
				work.Error.clear();
			}
			const bool tracking = stroke.Mode == Tool::Cut;
			const float travel = tracking ? glm::distance(stroke.LastCursor, local) : 0.f;
			ClothHit hit;
			const bool onCloth = ClothSystem::Raycast(*scene, handle, origin, direction, hit);
			ClothBladeRay tip { origin, direction };
			if (onCloth || travel > 0.f) LimitClothBlade(*scene, handle, occ, tip);
			if (onCloth && hit.Distance < tip.Limit && hit.Vertex < frame->Positions.size() &&
				!BladeTipOccluded(*scene, handle, tip, hit.Distance))
			{
				// Preserve the press-time ID check for animated geometry which
				// can differ from the cached, unskinned occluder meshes.
				if (tracking && gesture.Pressed)
				{
					const auto front = host.PickEntityAt(local);
					if (front.IsValid() && front != selected)
					{
						EndStroke(host, stroke);
						return true;
					}
				}
				drawFootprint(hit.Vertex, hit.Point);
			}
			if (!tracking) return true;
			stroke.LastCutFrame = ctx.Frame();
			if (travel > 0.f)
			{
				const float spacing = std::max(1.f, rect.H / 180.f);
				const int steps = std::clamp(int(std::ceil(travel / spacing)), 1, 64);
				std::vector<ClothBladeRay> rays(size_t(steps) + 1);
				for (int i = 0; i < steps; ++i)
				{
					auto& sample = rays[i];
					const auto cursor = glm::mix(stroke.LastCursor, local, float(i) / steps);
					if (!ray(cursor, sample.Origin, sample.Direction))
					{
						EndStroke(host, stroke);
						return true;
					}
					LimitClothBlade(*scene, handle, occ, sample);
				}
				rays.back() = tip;
				// One topology edit for the full event. The solver owns material
				// continuity, including gaps, occlusions and same-cloth folds.
				ClothSystem::CutSurfaceStroke(*scene, handle, rays, work.CutRadius, stroke.HasPoint);
				stroke.HasPoint = true;
				stroke.LastCursor = local;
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

		if (gesture.Pressed && stroke.Mode == Tool::Select)
		{
			// The rendered entity ID also rejects animated and skinned occluders.
			const Entity front = host.PickEntityAt(local);
			if (front.IsValid() && front != selected) return true;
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
		if (stroke.Mode != mode || (!gesture.Held && !gesture.Released)) return true;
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
