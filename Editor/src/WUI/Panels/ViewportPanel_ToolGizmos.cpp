#include "WUI/Panels/ViewportPanel_ToolGizmos.h"
#include "wldpch.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/WUI/WuiGizmo.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Core/StringPool.h"

#include <vector>
#include <algorithm>
#include <cmath>

namespace World
{
	bool ManipulateFreeformLight2D(const Wui::GizmoCamera& camera,
		const TransformComponent& transform, FreeformLight2DComponent& light,
		const Wui::WuiRect& viewport, Wui::WuiContext& ctx,
		bool allowManipulation)
	{
		auto pts = light.GetLocalPolygon();
		if (pts.size() < 3)
			return false;
		const Wui::WuiTheme& theme = Wui::CurrentTheme();

		const glm::quat rot = transform.Rotation;
		const size_t n = pts.size();
		std::vector<glm::vec2> screenPts;
		screenPts.reserve(n);
		bool allValid = true;

		for (const auto& localPt : pts)
		{
			const glm::vec3 worldPos = transform.Location + rot * glm::vec3(localPt.x * transform.Scale.x, localPt.y * transform.Scale.y, 0.0f);
			const glm::vec4 clip = camera.ViewProjection * glm::vec4(worldPos, 1.0f);
			if (clip.w <= 1e-4f)
			{
				allValid = false;
				break;
			}
			const glm::vec3 ndc = glm::vec3(clip) / clip.w;
			screenPts.push_back({
				viewport.X + (ndc.x + 1.0f) * 0.5f * viewport.W,
				viewport.Y + (1.0f - ndc.y) * 0.5f * viewport.H
			});
		}

		if (!allValid || screenPts.size() < 3)
			return false;

		const Wui::WuiColor wireColor {
			std::clamp(light.Color.r, 0.35f, 1.0f),
			std::clamp(light.Color.g, 0.35f, 1.0f),
			std::clamp(light.Color.b, 0.35f, 1.0f),
			0.95f
		};
		for (size_t i = 0; i < n; ++i)
		{
			const glm::vec2& p0 = screenPts[i];
			const glm::vec2& p1 = screenPts[(i + 1) % n];
			Wui::LineSegment(ctx, p0, p1, wireColor, 2.0f);
		}

		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		if (ctx.IsHovered(viewport))
		{
			float bestDist = 12.0f;
			for (size_t i = 0; i < n; ++i)
			{
				const float d = glm::length(mouse - screenPts[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = static_cast<int>(i);
				}
			}
		}

		for (size_t i = 0; i < n; ++i)
		{
			const bool isHov = (hovered == static_cast<int>(i));
			const float r = isHov ? 6.5f : 5.0f;
			const Wui::WuiRect hRect { screenPts[i].x - r, screenPts[i].y - r, r * 2.0f, r * 2.0f };
			const Wui::WuiColor hCol = isHov ? theme.Warning : theme.Info;
			const Wui::WuiColor borderCol = theme.TextBright;
			Wui::PanelBackground(ctx, hRect, hCol, r);
			Wui::HighlightOutline(ctx, hRect, borderCol, r, 1.5f);
		}

		struct DragState
		{
			bool dragging = false;
			int activeIndex = -1;
			glm::vec2 startMouse {};
			glm::vec2 startVertex {};
		};
		auto& drag = ctx.Persist<DragState>(Wui::HashId("gizmo.drag.light"), {});

		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.dragging = false;
		if (!allowManipulation) return hovered >= 0;
		if (!drag.dragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport) && hovered >= 0)
		{
			drag.dragging = true;
			drag.activeIndex = hovered;
			drag.startMouse = mouse;
			drag.startVertex = pts[static_cast<size_t>(hovered)];
		}

		if (drag.dragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 mouseDelta = mouse - drag.startMouse;
			const float height = std::max(1.0f, viewport.H);
			float wpp = 0.01f;
			if (camera.IsOrthographic)
				wpp = std::max(0.0001f, camera.OrthographicSize) / height;
			else
				wpp = 2.0f * camera.Distance * std::tan(glm::radians(camera.FovDegrees) * 0.5f) / height;

			const glm::vec3 worldMove = camera.Right * (mouseDelta.x * wpp) - camera.Up * (mouseDelta.y * wpp);
			const glm::quat invRot = glm::conjugate(rot);
			const glm::vec3 unrotated = invRot * worldMove;
			const float sx = (std::abs(transform.Scale.x) > 1e-4f) ? transform.Scale.x : 1.0f;
			const float sy = (std::abs(transform.Scale.y) > 1e-4f) ? transform.Scale.y : 1.0f;
			const glm::vec2 localDelta { unrotated.x / sx, unrotated.y / sy };

			if (static_cast<size_t>(drag.activeIndex) < pts.size())
			{
				pts[static_cast<size_t>(drag.activeIndex)] = drag.startVertex + localDelta;
				light.SetPoints(pts);
			}
		}

		if (drag.dragging && !ctx.Input().MouseDown[0])
		{
			drag.dragging = false;
			drag.activeIndex = -1;
		}

		return drag.dragging || (hovered >= 0);
	}

	bool ManipulateFreeformLight2D(const Wui::GizmoCamera& camera,
		Entity selected, const Wui::WuiRect& viewport, Wui::WuiContext& ctx,
		bool allowManipulation)
	{
		if (!selected.IsValid() || !selected.HasComponent<FreeformLight2DComponent>() || !selected.HasComponent<TransformComponent>())
			return false;
		auto& light = selected.GetComponent<FreeformLight2DComponent>();
		auto& transform = selected.GetComponent<TransformComponent>();
		return ManipulateFreeformLight2D(camera, transform, light, viewport, ctx, allowManipulation);
	}

	bool ManipulatePolygonCollider2D(const Wui::GizmoCamera& camera,
		const TransformComponent& transform, PolygonCollider2DComponent& poly,
		const Wui::WuiRect& viewport, Wui::WuiContext& ctx,
		bool allowManipulation)
	{
		auto pts = poly.GetPoints();
		if (pts.size() < 3)
			return false;
		const Wui::WuiTheme& theme = Wui::CurrentTheme();

		const glm::quat rot = transform.Rotation;
		const size_t n = pts.size();
		std::vector<glm::vec2> screenPts;
		screenPts.reserve(n);
		bool allValid = true;

		for (const auto& localPt : pts)
		{
			const glm::vec3 worldPos = transform.Location + rot * glm::vec3(
				poly.Offset.x + localPt.x * transform.Scale.x,
				poly.Offset.y + localPt.y * transform.Scale.y,
				0.0f
			);
			const glm::vec4 clip = camera.ViewProjection * glm::vec4(worldPos, 1.0f);
			if (clip.w <= 1e-4f)
			{
				allValid = false;
				break;
			}
			const glm::vec3 ndc = glm::vec3(clip) / clip.w;
			screenPts.push_back({
				viewport.X + (ndc.x + 1.0f) * 0.5f * viewport.W,
				viewport.Y + (1.0f - ndc.y) * 0.5f * viewport.H
			});
		}

		if (!allValid || screenPts.size() < 3)
			return false;

		const Wui::WuiColor wireColor = theme.Success;
		for (size_t i = 0; i < n; ++i)
		{
			const glm::vec2& p0 = screenPts[i];
			const glm::vec2& p1 = screenPts[(i + 1) % n];
			Wui::LineSegment(ctx, p0, p1, wireColor, 2.0f);
		}

		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		if (ctx.IsHovered(viewport))
		{
			float bestDist = 12.0f;
			for (size_t i = 0; i < n; ++i)
			{
				const float d = glm::length(mouse - screenPts[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = static_cast<int>(i);
				}
			}
		}

		for (size_t i = 0; i < n; ++i)
		{
			const bool isHov = (hovered == static_cast<int>(i));
			const float r = isHov ? 6.5f : 5.0f;
			const Wui::WuiRect hRect { screenPts[i].x - r, screenPts[i].y - r, r * 2.0f, r * 2.0f };
			const Wui::WuiColor hCol = isHov ? theme.Warning : theme.Success;
			const Wui::WuiColor borderCol = theme.TextBright;
			Wui::PanelBackground(ctx, hRect, hCol, r);
			Wui::HighlightOutline(ctx, hRect, borderCol, r, 1.5f);
		}

		struct DragState
		{
			bool polyDragging = false;
			int polyActiveIndex = -1;
			glm::vec2 polyStartMouse {};
			glm::vec2 polyStartVertex {};
		};
		auto& drag = ctx.Persist<DragState>(Wui::HashId("gizmo.drag.polygon"), {});
		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.polyDragging = false;
		if (!allowManipulation) return hovered >= 0;

		if (!drag.polyDragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport) && hovered >= 0)
		{
			drag.polyDragging = true;
			drag.polyActiveIndex = hovered;
			drag.polyStartMouse = mouse;
			drag.polyStartVertex = pts[static_cast<size_t>(hovered)];
		}

		if (drag.polyDragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 mouseDelta = mouse - drag.polyStartMouse;
			const float height = std::max(1.0f, viewport.H);
			float wpp = 0.01f;
			if (camera.IsOrthographic)
				wpp = std::max(0.0001f, camera.OrthographicSize) / height;
			else
				wpp = 2.0f * camera.Distance * std::tan(glm::radians(camera.FovDegrees) * 0.5f) / height;

			const glm::vec3 worldMove = camera.Right * (mouseDelta.x * wpp) - camera.Up * (mouseDelta.y * wpp);
			const glm::quat invRot = glm::conjugate(rot);
			const glm::vec3 unrotated = invRot * worldMove;
			const float sx = (std::abs(transform.Scale.x) > 1e-4f) ? transform.Scale.x : 1.0f;
			const float sy = (std::abs(transform.Scale.y) > 1e-4f) ? transform.Scale.y : 1.0f;
			const glm::vec2 localDelta { unrotated.x / sx, unrotated.y / sy };

			if (static_cast<size_t>(drag.polyActiveIndex) < pts.size())
			{
				pts[static_cast<size_t>(drag.polyActiveIndex)] = drag.polyStartVertex + localDelta;
				poly.SetPoints(pts);
			}
		}

		if (drag.polyDragging && !ctx.Input().MouseDown[0])
		{
			drag.polyDragging = false;
			drag.polyActiveIndex = -1;
		}

		return drag.polyDragging || (hovered >= 0);
	}

	bool ManipulatePolygonCollider2D(const Wui::GizmoCamera& camera,
		Entity selected, const Wui::WuiRect& viewport, Wui::WuiContext& ctx,
		bool allowManipulation)
	{
		if (!selected.IsValid() || !selected.HasComponent<PolygonCollider2DComponent>() || !selected.HasComponent<TransformComponent>())
			return false;
		auto& poly = selected.GetComponent<PolygonCollider2DComponent>();
		auto& transform = selected.GetComponent<TransformComponent>();
		return ManipulatePolygonCollider2D(camera, transform, poly, viewport, ctx, allowManipulation);
	}

	bool ManipulateChainCollider2D(const Wui::GizmoCamera& camera,
		const TransformComponent& transform, ChainCollider2DComponent& chain,
		const Wui::WuiRect& viewport, Wui::WuiContext& ctx,
		bool allowManipulation)
	{
		auto pts = chain.GetPoints();
		if (pts.size() < 2)
			return false;
		const Wui::WuiTheme& theme = Wui::CurrentTheme();

		const glm::quat rot = transform.Rotation;
		const size_t n = pts.size();
		std::vector<glm::vec2> screenPts;
		screenPts.reserve(n);
		bool allValid = true;

		for (const auto& localPt : pts)
		{
			const glm::vec3 worldPos = transform.Location + rot * glm::vec3(
				chain.Offset.x + localPt.x * transform.Scale.x,
				chain.Offset.y + localPt.y * transform.Scale.y,
				0.0f
			);
			const glm::vec4 clip = camera.ViewProjection * glm::vec4(worldPos, 1.0f);
			if (clip.w <= 1e-4f)
			{
				allValid = false;
				break;
			}
			const glm::vec3 ndc = glm::vec3(clip) / clip.w;
			screenPts.push_back({
				viewport.X + (ndc.x + 1.0f) * 0.5f * viewport.W,
				viewport.Y + (1.0f - ndc.y) * 0.5f * viewport.H
			});
		}

		if (!allValid || screenPts.size() < 2)
			return false;

		const Wui::WuiColor wireColor = theme.Info;
		const size_t segmentCount = chain.Loop ? n : (n - 1);
		for (size_t i = 0; i < segmentCount; ++i)
		{
			const glm::vec2& p0 = screenPts[i];
			const glm::vec2& p1 = screenPts[(i + 1) % n];
			Wui::LineSegment(ctx, p0, p1, wireColor, 2.0f);
		}

		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		if (ctx.IsHovered(viewport))
		{
			float bestDist = 12.0f;
			for (size_t i = 0; i < n; ++i)
			{
				const float d = glm::length(mouse - screenPts[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = static_cast<int>(i);
				}
			}
		}

		for (size_t i = 0; i < n; ++i)
		{
			const bool isHov = (hovered == static_cast<int>(i));
			const float r = isHov ? 6.5f : 5.0f;
			const Wui::WuiRect hRect { screenPts[i].x - r, screenPts[i].y - r, r * 2.0f, r * 2.0f };
			const Wui::WuiColor hCol = isHov ? theme.Warning : theme.Info;
			const Wui::WuiColor borderCol = theme.TextBright;
			Wui::PanelBackground(ctx, hRect, hCol, r);
			Wui::HighlightOutline(ctx, hRect, borderCol, r, 1.5f);
		}

		struct DragState
		{
			bool chainDragging = false;
			int chainActiveIndex = -1;
			glm::vec2 chainStartMouse {};
			glm::vec2 chainStartVertex {};
		};
		auto& drag = ctx.Persist<DragState>(Wui::HashId("gizmo.drag.chain"), {});
		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.chainDragging = false;
		if (!allowManipulation) return hovered >= 0;

		if (!drag.chainDragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport) && hovered >= 0)
		{
			drag.chainDragging = true;
			drag.chainActiveIndex = hovered;
			drag.chainStartMouse = mouse;
			drag.chainStartVertex = pts[static_cast<size_t>(hovered)];
		}

		if (drag.chainDragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 mouseDelta = mouse - drag.chainStartMouse;
			const float height = std::max(1.0f, viewport.H);
			float wpp = 0.01f;
			if (camera.IsOrthographic)
				wpp = std::max(0.0001f, camera.OrthographicSize) / height;
			else
				wpp = 2.0f * camera.Distance * std::tan(glm::radians(camera.FovDegrees) * 0.5f) / height;

			const glm::vec3 worldMove = camera.Right * (mouseDelta.x * wpp) - camera.Up * (mouseDelta.y * wpp);
			const glm::quat invRot = glm::conjugate(rot);
			const glm::vec3 unrotated = invRot * worldMove;
			const float sx = (std::abs(transform.Scale.x) > 1e-4f) ? transform.Scale.x : 1.0f;
			const float sy = (std::abs(transform.Scale.y) > 1e-4f) ? transform.Scale.y : 1.0f;
			const glm::vec2 localDelta { unrotated.x / sx, unrotated.y / sy };

			if (static_cast<size_t>(drag.chainActiveIndex) < pts.size())
			{
				pts[static_cast<size_t>(drag.chainActiveIndex)] = drag.chainStartVertex + localDelta;
				chain.SetPoints(pts);
			}
		}

		if (drag.chainDragging && !ctx.Input().MouseDown[0])
		{
			drag.chainDragging = false;
			drag.chainActiveIndex = -1;
		}

		return drag.chainDragging || (hovered >= 0);
	}

	bool ManipulateChainCollider2D(const Wui::GizmoCamera& camera,
		Entity selected, const Wui::WuiRect& viewport, Wui::WuiContext& ctx,
		bool allowManipulation)
	{
		if (!selected.IsValid() || !selected.HasComponent<ChainCollider2DComponent>() || !selected.HasComponent<TransformComponent>())
			return false;
		auto& chain = selected.GetComponent<ChainCollider2DComponent>();
		auto& transform = selected.GetComponent<TransformComponent>();
		return ManipulateChainCollider2D(camera, transform, chain, viewport, ctx, allowManipulation);
	}
}
