#include "wldpch.h"
#include "World/WUI/WuiGizmo.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace World::Wui
{
	namespace
	{
		constexpr float kAxisPixels = 64.0f;
		constexpr float kLineThickness = 3.5f;
		constexpr float kArrowSize = 12.0f;
		constexpr float kBoxSize = 11.0f;
		constexpr float kRingPixels = 52.0f;
		constexpr int kRingSegments = 40;
		constexpr float kPickTolerance = 8.0f;


		glm::vec2 WorldToScreen(const GizmoCamera& camera, const glm::vec3& world, const WuiRect& viewport)
		{
			const glm::vec4 clip = camera.ViewProjection * glm::vec4(world, 1.0f);
			if (clip.w <= 1e-6f)
				return { -1e9f, -1e9f };
			const glm::vec3 ndc = glm::vec3(clip) / clip.w;
			return { viewport.X + (ndc.x + 1.0f) * 0.5f * viewport.W,
				viewport.Y + (1.0f - ndc.y) * 0.5f * viewport.H };
		}

		float WorldPerPixel(const GizmoCamera& camera, const WuiRect& viewport)
		{
			const float height = std::max(1.0f, viewport.H);
			if (camera.IsOrthographic)
				return std::max(0.0001f, camera.OrthographicSize) / height;
			return 2.0f * camera.Distance * std::tan(glm::radians(camera.FovDegrees) * 0.5f) / height;
		}

		void PushQuad(WuiContext& ctx, const glm::vec2& a, const glm::vec2& b, const glm::vec2& c,
			const glm::vec2& d, const WuiColor& color)
		{
			WuiDrawCommand command;
			command.Kind = WuiDrawKind::Quad;
			command.Color = color;
			command.Vertices = { a, b, c, d };
			ctx.Commands().push_back(std::move(command));
		}

		void PushLine(WuiContext& ctx, const glm::vec2& from, const glm::vec2& to,
			const WuiColor& color, float thickness)
		{
			const glm::vec2 delta = to - from;
			const float length = glm::length(delta);
			if (length < 0.5f)
				return;
			const glm::vec2 normal { -delta.y / length, delta.x / length };
			const glm::vec2 offset = normal * (thickness * 0.5f);
			PushQuad(ctx, from + offset, to + offset, to - offset, from - offset, color);
		}

		void PushArrow(WuiContext& ctx, const glm::vec2& from, const glm::vec2& to, const WuiColor& color)
		{
			const glm::vec2 delta = to - from;
			const float length = glm::length(delta);
			if (length < 1.0f)
				return;
			const glm::vec2 dir = delta / length;
			const glm::vec2 normal { -dir.y, dir.x };
			const glm::vec2 base = to - dir * kArrowSize;
			PushLine(ctx, from, base, color, kLineThickness);
			PushQuad(ctx, to, base + normal * (kArrowSize * 0.45f), base + normal * (kArrowSize * 0.45f),
				base - normal * (kArrowSize * 0.45f), color);
		}

		void PushBox(WuiContext& ctx, const glm::vec2& center, const WuiColor& color, float size)
		{
			const glm::vec2 half { size * 0.5f, size * 0.5f };
			PushQuad(ctx, center - half, center + glm::vec2 { half.x, -half.y },
				center + half, center + glm::vec2 { -half.x, half.y }, color);
		}
	}

	bool ManipulateGizmo(const GizmoCamera& camera, GizmoOperation operation,
		TransformComponent& transform, const WuiRect& viewport, WuiContext& ctx,
		bool allowManipulation)
	{
		if (operation == GizmoOperation::None)
			return false;

		ClipScope gizmoClip(ctx, viewport);

		const glm::vec2 center = WorldToScreen(camera, transform.Location, viewport);
		if (center.x < -1e8f)
			return false;

		if (center.x < viewport.X - 80.0f || center.x > viewport.X + viewport.W + 80.0f ||
			center.y < viewport.Y - 80.0f || center.y > viewport.Y + viewport.H + 80.0f)
		{
			return false;
		}

		glm::vec3 axisWorld[3] = {
			{ 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }
		};
		{
			const glm::mat3 basis = glm::mat3_cast(transform.Rotation);
			for (int i = 0; i < 3; ++i)
			{
				const float length = glm::length(basis[i]);
				if (length > 1e-5f)
					axisWorld[i] = basis[i] / length;
			}
		}
		const float unit = kAxisPixels * WorldPerPixel(camera, viewport);

		glm::vec2 axisScreen[3] = {};
		bool axisValid[3] = { false, false, false };
		for (int i = 0; i < 3; ++i)
		{
			const glm::vec2 tip = WorldToScreen(camera, transform.Location + axisWorld[i] * unit, viewport);
			const glm::vec2 delta = tip - center;
			if (glm::length(delta) < 6.0f)
				continue;
			axisScreen[i] = glm::normalize(delta);
			axisValid[i] = true;
		}

		auto ringRadiusFor = [&](int axisIndex)
		{
			const glm::vec3& normal = axisWorld[axisIndex];
			const glm::vec3 tangentA = glm::normalize(glm::cross(normal, camera.Up + glm::vec3 { 0.001f, 0.0f, 0.0f }));
			const glm::vec3 tangentB = glm::cross(normal, tangentA);
			const float worldRadius = kRingPixels * WorldPerPixel(camera, viewport);
			std::array<glm::vec2, kRingSegments> points;
			for (int i = 0; i < kRingSegments; ++i)
			{
				const float angle = glm::two_pi<float>() * static_cast<float>(i) / kRingSegments;
				points[i] = WorldToScreen(camera,
					transform.Location + (tangentA * std::cos(angle) + tangentB * std::sin(angle)) * worldRadius,
					viewport);
			}
			return points;
		};

		const glm::vec2 mouse = ctx.Input().MousePos;
		int hoveredAxis = -1;
		int hoveredRing = -1;
		const auto ringDistanceFor = [&](int axisIndex)
		{
			const auto ring = ringRadiusFor(axisIndex);
			float best = 1e9f;
			for (int s = 0; s < kRingSegments; ++s)
			{
				const glm::vec2& a = ring[s];
				const glm::vec2& b = ring[(s + 1) % kRingSegments];
				const glm::vec2 ab = b - a;
				const float lengthSquared = glm::dot(ab, ab);
				const float t = lengthSquared > 1e-6f
					? glm::clamp(glm::dot(mouse - a, ab) / lengthSquared, 0.0f, 1.0f) : 0.0f;
				best = std::min(best, glm::length(mouse - (a + ab * t)));
			}
			return best;
		};
		if (ctx.IsHovered(viewport))
		{
			if (operation == GizmoOperation::Rotate)
			{
				float bestDistance = kPickTolerance + 4.0f;
				for (int i = 0; i < 3; ++i)
				{
					const float distance = ringDistanceFor(i);
					if (distance <= bestDistance)
					{
						bestDistance = distance;
						hoveredRing = i;
					}
				}
			}
			else
			{
				for (int i = 0; i < 3; ++i)
				{
					if (!axisValid[i])
						continue;
					const glm::vec2 toMouse = mouse - center;
					const float along = glm::dot(toMouse, axisScreen[i]);
					if (along < 10.0f || along > kAxisPixels + 12.0f)
						continue;
					const glm::vec2 closest = center + axisScreen[i] * along;
					if (glm::length(mouse - closest) <= kPickTolerance)
					{
						hoveredAxis = i;
						break;
					}
				}
			}
		}

		int order[3] = { 0, 1, 2 };
		std::sort(order, order + 3, [&](int a, int b)
		{
			return glm::dot(axisWorld[a], camera.Forward) > glm::dot(axisWorld[b], camera.Forward);
		});

		const WuiTheme& theme = CurrentTheme();
		const WuiColor axisColors[3] = { theme.AxisX, theme.AxisY, theme.AxisZ };

		const bool centralHandle = operation == GizmoOperation::Scale || operation == GizmoOperation::Rotate;
		if (centralHandle)
			PushBox(ctx, center, hoveredAxis < 0 ? theme.Warning : theme.Accent, kArrowSize);

		for (const int i : order)
		{
			const bool hovered = (operation == GizmoOperation::Rotate) ? (hoveredRing == i) : (hoveredAxis == i);
			const WuiColor color = hovered ? theme.Accent : axisColors[i];
			if (operation == GizmoOperation::Rotate)
			{
				const auto ring = ringRadiusFor(i);
				for (int s = 0; s < kRingSegments; ++s)
					PushLine(ctx, ring[s], ring[(s + 1) % kRingSegments], color, hovered ? 3.5f : 2.5f);
				continue;
			}
			if (!axisValid[i])
				continue;
			const glm::vec2 tip = center + axisScreen[i] * kAxisPixels;
			if (operation == GizmoOperation::Translate)
				PushArrow(ctx, center, tip, color);
			else
			{
				PushLine(ctx, center, tip, color, kLineThickness);
				PushBox(ctx, tip, color, kBoxSize);
			}
		}

		struct DragState
		{
			bool dragging = false;
			int activeAxis = -1;
			glm::vec2 startMouse {};
			glm::vec2 startAxisScreen[3] = {};
			glm::vec2 startCenter {};
			glm::vec3 startLocation {};
			glm::vec3 startScale {};
			glm::vec3 startEuler {};
			float startPointerAngle = 0.0f;
			glm::quat startRotationQuat { 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 rotatePlaneReference { 1.0f, 0.0f, 0.0f };
			float rotateSign = 1.0f;
			glm::vec3 translatePlaneNormal { 0.0f, 1.0f, 0.0f };
			glm::vec3 translateStartHit { 0.0f };
		};
		auto& drag = ctx.Persist<DragState>(HashId("gizmo.drag.transform"), {});
		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.dragging = false;
		if (!allowManipulation) return false;

		const auto screenRay = [&](const glm::vec2& screen, glm::vec3* origin, glm::vec3* direction)
		{
			const glm::mat4 inverse = glm::inverse(camera.ViewProjection);
			const float ndcX = (screen.x - viewport.X) / std::max(1.0f, viewport.W) * 2.0f - 1.0f;
			const float ndcY = 1.0f - (screen.y - viewport.Y) / std::max(1.0f, viewport.H) * 2.0f;
			const glm::vec4 nearClip = inverse * glm::vec4 { ndcX, ndcY, -1.0f, 1.0f };
			const glm::vec4 farClip = inverse * glm::vec4 { ndcX, ndcY, 1.0f, 1.0f };
			const glm::vec3 start = glm::vec3(nearClip) / nearClip.w;
			const glm::vec3 end = glm::vec3(farClip) / farClip.w;
			*origin = start;
			*direction = glm::normalize(end - start);
			return true;
		};
		const auto intersectPlane = [](const glm::vec3& origin, const glm::vec3& direction,
			const glm::vec3& planePoint, const glm::vec3& planeNormal, glm::vec3* hit)
		{
			const float denominator = glm::dot(direction, planeNormal);
			if (std::fabs(denominator) < 1e-5f)
				return false;
			const float t = glm::dot(planePoint - origin, planeNormal) / denominator;
			*hit = origin + direction * t;
			return true;
		};

		if (!drag.dragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport))
		{
			int picked = hoveredAxis;
			if (picked < 0 && operation == GizmoOperation::Rotate)
			{
				picked = hoveredRing;
			}
			else if (picked < 0 && operation == GizmoOperation::Scale
				&& glm::length(mouse - center) <= kArrowSize)
			{
				picked = -2;
			}

			if (picked != -1)
			{
				drag.dragging = true;
				drag.activeAxis = picked;
				drag.startMouse = mouse;
				drag.startCenter = center;
				for (int i = 0; i < 3; ++i)
					drag.startAxisScreen[i] = axisScreen[i];
				drag.startLocation = transform.Location;
				drag.startScale = transform.Scale;
				drag.startEuler = transform.GetEulerAngles();
				drag.startPointerAngle = std::atan2(mouse.y - drag.startCenter.y, mouse.x - drag.startCenter.x);
				drag.rotateSign = (drag.activeAxis >= 0 && drag.activeAxis < 3
					&& glm::dot(axisWorld[drag.activeAxis], -camera.Forward) > 0.0f) ? -1.0f : 1.0f;
				if (operation == GizmoOperation::Rotate && drag.activeAxis >= 0 && drag.activeAxis < 3)
				{
					drag.startRotationQuat = transform.Rotation;
					glm::vec3 rayOrigin {}, rayDirection {}, hit {};
					if (screenRay(mouse, &rayOrigin, &rayDirection)
						&& intersectPlane(rayOrigin, rayDirection, drag.startLocation, axisWorld[drag.activeAxis], &hit))
					{
						const glm::vec3 offset = hit - drag.startLocation;
						if (glm::length(offset) > 1e-4f)
							drag.rotatePlaneReference = glm::normalize(offset);
					}
				}
				else if (operation == GizmoOperation::Translate && drag.activeAxis >= 0 && drag.activeAxis < 3)
				{
					glm::vec3 v = glm::cross(axisWorld[drag.activeAxis], camera.Forward);
					if (glm::dot(v, v) < 1e-5f)
						v = glm::cross(axisWorld[drag.activeAxis], camera.Up);
					if (glm::dot(v, v) < 1e-5f)
						v = glm::cross(axisWorld[drag.activeAxis], camera.Right);
					drag.translatePlaneNormal = glm::normalize(glm::cross(v, axisWorld[drag.activeAxis]));

					glm::vec3 rayOrigin {}, rayDirection {}, hit {};
					if (screenRay(mouse, &rayOrigin, &rayDirection)
						&& intersectPlane(rayOrigin, rayDirection, drag.startLocation, drag.translatePlaneNormal, &hit))
					{
						drag.translateStartHit = hit;
					}
					else
					{
						drag.translateStartHit = drag.startLocation;
					}
				}
			}
		}

		if (drag.dragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 delta = mouse - drag.startMouse;
			const float worldPerPixel = WorldPerPixel(camera, viewport);

			if (operation == GizmoOperation::Translate && drag.activeAxis >= 0 && drag.activeAxis < 3)
			{
				glm::vec3 rayOrigin {}, rayDirection {}, currentHit {};
				if (screenRay(mouse, &rayOrigin, &rayDirection)
					&& intersectPlane(rayOrigin, rayDirection, drag.startLocation, drag.translatePlaneNormal, &currentHit))
				{
					const float axisOffset = glm::dot(currentHit - drag.translateStartHit, axisWorld[drag.activeAxis]);
					transform.Location = drag.startLocation + axisWorld[drag.activeAxis] * axisOffset;
				}
				else
				{
					const float depth = camera.IsOrthographic
						? std::max(0.0001f, camera.OrthographicSize)
						: std::max(0.05f, glm::dot(drag.startLocation - camera.Position, camera.Forward));
					const float wpp = 2.0f * depth * std::tan(glm::radians(camera.FovDegrees) * 0.5f) / std::max(1.0f, viewport.H);
					const float pixels = glm::dot(delta, drag.startAxisScreen[drag.activeAxis]);
					transform.Location = drag.startLocation + axisWorld[drag.activeAxis] * (pixels * wpp);
				}
			}
			else if (operation == GizmoOperation::Scale)
			{
				float drive = 0.0f;
				if (drag.activeAxis >= 0 && drag.activeAxis < 3)
				{
					const glm::vec2 axisDirection = drag.startAxisScreen[drag.activeAxis];
					const float axisLength = glm::length(axisDirection);
					if (axisLength > 0.3f)
						drive = glm::dot(delta, axisDirection / axisLength);
					else
						drive = glm::length(mouse - drag.startCenter) - glm::length(drag.startMouse - drag.startCenter);
				}
				else
				{
					drive = delta.x - delta.y;
				}
				const float amount = 1.0f + drive * 0.006f;
				if (drag.activeAxis == 0)
					transform.Scale.x = std::max(0.01f, drag.startScale.x * amount);
				else if (drag.activeAxis == 1)
					transform.Scale.y = std::max(0.01f, drag.startScale.y * amount);
				else if (drag.activeAxis == 2)
					transform.Scale.z = std::max(0.01f, drag.startScale.z * amount);
				else
					transform.Scale = glm::max(drag.startScale * amount, glm::vec3(0.01f));
			}
			else if (operation == GizmoOperation::Rotate)
			{
				glm::vec3 rayOrigin {}, rayDirection {}, hit {};
				if (drag.activeAxis >= 0 && drag.activeAxis < 3
					&& screenRay(mouse, &rayOrigin, &rayDirection)
					&& intersectPlane(rayOrigin, rayDirection, drag.startLocation, axisWorld[drag.activeAxis], &hit))
				{
					const glm::vec3 current = hit - drag.startLocation;
					if (glm::length(current) > 1e-4f)
					{
						const glm::vec3 currentNormalized = glm::normalize(current);
						const glm::vec3 axis = axisWorld[drag.activeAxis];
						const float angle = std::atan2(
							glm::dot(glm::cross(drag.rotatePlaneReference, currentNormalized), axis),
							glm::dot(drag.rotatePlaneReference, currentNormalized));
						const glm::quat delta = glm::angleAxis(angle, axis);
						transform.SetRotationQuat(delta * drag.startRotationQuat);
						transform.RecalculateTransform();
					}
				}
			}

			if (operation != GizmoOperation::Rotate)
				transform.RecalculateTransform();
		}

		if (drag.dragging && ctx.Input().MouseReleased[0])
			drag.dragging = false;

		const bool hoveringHandle = hoveredAxis >= 0
			|| hoveredRing >= 0
			|| (operation == GizmoOperation::Scale && glm::length(mouse - center) <= kArrowSize)
			|| (operation == GizmoOperation::Rotate && glm::length(mouse - center) <= kArrowSize);
		return drag.dragging || (hoveringHandle && ctx.IsHovered(viewport));
	}

	// =========================================================================
	// =========================================================================
	bool ManipulateRect2D(const GizmoCamera& camera,
		TransformComponent& transform, glm::vec2& pivot, glm::vec2 size,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation)
	{
		const float w = std::max(0.01f, size.x * transform.Scale.x);
		const float h = std::max(0.01f, size.y * transform.Scale.y);
		const float x0 = -pivot.x * w;
		const float x1 = (1.0f - pivot.x) * w;
		const float y0 = -pivot.y * h;
		const float y1 = (1.0f - pivot.y) * h;

		const glm::mat3 rot = glm::mat3_cast(transform.Rotation);
		const glm::vec3 cBL = transform.Location + rot * glm::vec3(x0, y0, 0.0f);
		const glm::vec3 cBR = transform.Location + rot * glm::vec3(x1, y0, 0.0f);
		const glm::vec3 cTR = transform.Location + rot * glm::vec3(x1, y1, 0.0f);
		const glm::vec3 cTL = transform.Location + rot * glm::vec3(x0, y1, 0.0f);
		const glm::vec3 cPivot = transform.Location;

		const glm::vec2 sBL = WorldToScreen(camera, cBL, viewport);
		const glm::vec2 sBR = WorldToScreen(camera, cBR, viewport);
		const glm::vec2 sTR = WorldToScreen(camera, cTR, viewport);
		const glm::vec2 sTL = WorldToScreen(camera, cTL, viewport);
		const glm::vec2 sPivot = WorldToScreen(camera, cPivot, viewport);

		if (sBL.x < -1e8f || sBR.x < -1e8f || sTR.x < -1e8f || sTL.x < -1e8f)
			return false;

		const glm::vec2 sLeft = (sBL + sTL) * 0.5f;
		const glm::vec2 sRight = (sBR + sTR) * 0.5f;
		const glm::vec2 sBottom = (sBL + sBR) * 0.5f;
		const glm::vec2 sTop = (sTL + sTR) * 0.5f;

		const glm::vec2 handles[9] = { sBL, sBR, sTR, sTL, sLeft, sRight, sBottom, sTop, sPivot };

		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		if (ctx.IsHovered(viewport))
		{
			float bestDist = kPickTolerance + 2.0f;
			for (int i = 0; i < 9; ++i)
			{
				const float d = glm::length(mouse - handles[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = i;
				}
			}
		}

		const WuiTheme& theme = CurrentTheme();
		const WuiColor rectCol = theme.Info;
		PushLine(ctx, sBL, sBR, rectCol, 1.8f);
		PushLine(ctx, sBR, sTR, rectCol, 1.8f);
		PushLine(ctx, sTR, sTL, rectCol, 1.8f);
		PushLine(ctx, sTL, sBL, rectCol, 1.8f);

		for (int i = 0; i < 4; ++i)
		{
			PushBox(ctx, handles[i], (hovered == i) ? theme.Accent : theme.TextBright, 8.0f);
		}
		for (int i = 4; i < 8; ++i)
		{
			PushBox(ctx, handles[i], (hovered == i) ? theme.Accent : rectCol, 6.0f);
		}

		PushBox(ctx, sPivot, (hovered == 8) ? theme.Accent : theme.Warning, 7.0f);

		struct DragState
		{
			bool rectDragging = false;
			int rectActiveHandle = -1;
			glm::vec2 rectStartMouse {};
			glm::vec3 rectStartScale {};
			glm::vec2 rectStartPivot {};
		};
		auto& drag = ctx.Persist<DragState>(HashId("gizmo.drag.rect"), {});
		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.rectDragging = false;
		if (!allowManipulation) return false;

		if (!drag.rectDragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport) && hovered >= 0)
		{
			drag.rectDragging = true;
			drag.rectActiveHandle = hovered;
			drag.rectStartMouse = mouse;
			drag.rectStartScale = transform.Scale;
			drag.rectStartPivot = pivot;
		}

		if (drag.rectDragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 mouseDelta = mouse - drag.rectStartMouse;
			const float wpp = WorldPerPixel(camera, viewport);
			const glm::vec3 worldMove = camera.Right * (mouseDelta.x * wpp) - camera.Up * (mouseDelta.y * wpp);
			const glm::vec3 localAxisX = glm::normalize(rot * glm::vec3(1.0f, 0.0f, 0.0f));
			const glm::vec3 localAxisY = glm::normalize(rot * glm::vec3(0.0f, 1.0f, 0.0f));
			const float localDx = glm::dot(worldMove, localAxisX);
			const float localDy = glm::dot(worldMove, localAxisY);

			if (drag.rectActiveHandle == 8)
			{
				float newPx = std::clamp(drag.rectStartPivot.x + localDx / std::max(0.01f, size.x * transform.Scale.x), 0.0f, 1.0f);
				float newPy = std::clamp(drag.rectStartPivot.y + localDy / std::max(0.01f, size.y * transform.Scale.y), 0.0f, 1.0f);
				if (ctx.Input().Ctrl)
				{
					auto snap = [](float v) {
						if (std::abs(v - 0.5f) < 0.15f) return 0.5f;
						return v < 0.5f ? 0.0f : 1.0f;
					};
					newPx = snap(newPx);
					newPy = snap(newPy);
				}
				pivot.x = newPx;
				pivot.y = newPy;
			}
			else
			{
				const float dx = localDx / std::max(0.01f, size.x);
				const float dy = localDy / std::max(0.01f, size.y);

				if (drag.rectActiveHandle == 2) // TR
				{
					transform.Scale.x = std::max(0.01f, drag.rectStartScale.x + dx);
					transform.Scale.y = std::max(0.01f, drag.rectStartScale.y + dy);
				}
				else if (drag.rectActiveHandle == 0) // BL
				{
					transform.Scale.x = std::max(0.01f, drag.rectStartScale.x - dx);
					transform.Scale.y = std::max(0.01f, drag.rectStartScale.y - dy);
				}
				else if (drag.rectActiveHandle == 1) // BR
				{
					transform.Scale.x = std::max(0.01f, drag.rectStartScale.x + dx);
					transform.Scale.y = std::max(0.01f, drag.rectStartScale.y - dy);
				}
				else if (drag.rectActiveHandle == 3) // TL
				{
					transform.Scale.x = std::max(0.01f, drag.rectStartScale.x - dx);
					transform.Scale.y = std::max(0.01f, drag.rectStartScale.y + dy);
				}
				else if (drag.rectActiveHandle == 5) // Right
				{
					transform.Scale.x = std::max(0.01f, drag.rectStartScale.x + dx);
				}
				else if (drag.rectActiveHandle == 4) // Left
				{
					transform.Scale.x = std::max(0.01f, drag.rectStartScale.x - dx);
				}
				else if (drag.rectActiveHandle == 7) // Top
				{
					transform.Scale.y = std::max(0.01f, drag.rectStartScale.y + dy);
				}
				else if (drag.rectActiveHandle == 6) // Bottom
				{
					transform.Scale.y = std::max(0.01f, drag.rectStartScale.y - dy);
				}
				transform.RecalculateTransform();
			}
		}

		if (drag.rectDragging && ctx.Input().MouseReleased[0])
		{
			drag.rectDragging = false;
			drag.rectActiveHandle = -1;
		}

		return drag.rectDragging || (hovered >= 0 && ctx.IsHovered(viewport));
	}

	// =========================================================================
	// =========================================================================
	bool ManipulateBoxCollider2D(const GizmoCamera& camera,
		const TransformComponent& transform, glm::vec2& offset, glm::vec2& size,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation)
	{
		const glm::vec3 centerWorld = transform.Location + glm::vec3(offset.x * transform.Scale.x, offset.y * transform.Scale.y, 0.0f);
		const float hw = (size.x * 0.5f) * std::abs(transform.Scale.x);
		const float hh = (size.y * 0.5f) * std::abs(transform.Scale.y);

		const glm::vec2 sCenter = WorldToScreen(camera, centerWorld, viewport);
		const glm::vec2 sLeft   = WorldToScreen(camera, centerWorld + glm::vec3(-hw, 0.0f, 0.0f), viewport);
		const glm::vec2 sRight  = WorldToScreen(camera, centerWorld + glm::vec3( hw, 0.0f, 0.0f), viewport);
		const glm::vec2 sBottom = WorldToScreen(camera, centerWorld + glm::vec3(0.0f, -hh, 0.0f), viewport);
		const glm::vec2 sTop    = WorldToScreen(camera, centerWorld + glm::vec3(0.0f,  hh, 0.0f), viewport);

		const glm::vec2 sBL = WorldToScreen(camera, centerWorld + glm::vec3(-hw, -hh, 0.0f), viewport);
		const glm::vec2 sBR = WorldToScreen(camera, centerWorld + glm::vec3( hw, -hh, 0.0f), viewport);
		const glm::vec2 sTR = WorldToScreen(camera, centerWorld + glm::vec3( hw,  hh, 0.0f), viewport);
		const glm::vec2 sTL = WorldToScreen(camera, centerWorld + glm::vec3(-hw,  hh, 0.0f), viewport);

		if (sCenter.x < -1e8f || sBL.x < -1e8f || sTR.x < -1e8f)
			return false;

		const glm::vec2 handles[5] = { sLeft, sRight, sBottom, sTop, sCenter };
		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		if (ctx.IsHovered(viewport))
		{
			float bestDist = kPickTolerance + 2.0f;
			for (int i = 0; i < 5; ++i)
			{
				const float d = glm::length(mouse - handles[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = i;
				}
			}
		}

		const WuiTheme& theme = CurrentTheme();
		const WuiColor colGreen = theme.Success;
		PushLine(ctx, sBL, sBR, colGreen, 2.0f);
		PushLine(ctx, sBR, sTR, colGreen, 2.0f);
		PushLine(ctx, sTR, sTL, colGreen, 2.0f);
		PushLine(ctx, sTL, sBL, colGreen, 2.0f);

		for (int i = 0; i < 4; ++i)
			PushBox(ctx, handles[i], (hovered == i) ? theme.Accent : colGreen, 7.0f);
		PushBox(ctx, sCenter, (hovered == 4) ? theme.Accent : theme.Warning, 6.0f);

		struct DragState
		{
			bool boxDragging = false;
			int boxActiveHandle = -1;
			glm::vec2 boxStartMouse {};
			glm::vec2 boxStartSize {};
			glm::vec2 boxStartOffset {};
		};
		auto& drag = ctx.Persist<DragState>(HashId("gizmo.drag.box"), {});
		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.boxDragging = false;
		if (!allowManipulation) return false;

		if (!drag.boxDragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport) && hovered >= 0)
		{
			drag.boxDragging = true;
			drag.boxActiveHandle = hovered;
			drag.boxStartMouse = mouse;
			drag.boxStartSize = size;
			drag.boxStartOffset = offset;
		}

		if (drag.boxDragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 mouseDelta = mouse - drag.boxStartMouse;
			const float wpp = WorldPerPixel(camera, viewport);
			const glm::vec2 worldDelta = mouseDelta * wpp;
			const float sx = std::max(0.001f, std::abs(transform.Scale.x));
			const float sy = std::max(0.001f, std::abs(transform.Scale.y));

			if (drag.boxActiveHandle == 4)
			{
				offset.x = drag.boxStartOffset.x + worldDelta.x / sx;
				offset.y = drag.boxStartOffset.y - worldDelta.y / sy;
			}
			else if (drag.boxActiveHandle == 1) // Right
			{
				size.x = std::max(0.05f, drag.boxStartSize.x + (worldDelta.x * 2.0f) / sx);
			}
			else if (drag.boxActiveHandle == 0) // Left
			{
				size.x = std::max(0.05f, drag.boxStartSize.x - (worldDelta.x * 2.0f) / sx);
			}
			else if (drag.boxActiveHandle == 3) // Top
			{
				size.y = std::max(0.05f, drag.boxStartSize.y - (worldDelta.y * 2.0f) / sy);
			}
			else if (drag.boxActiveHandle == 2) // Bottom
			{
				size.y = std::max(0.05f, drag.boxStartSize.y + (worldDelta.y * 2.0f) / sy);
			}
		}

		if (drag.boxDragging && ctx.Input().MouseReleased[0])
		{
			drag.boxDragging = false;
			drag.boxActiveHandle = -1;
		}

		return drag.boxDragging || (hovered >= 0 && ctx.IsHovered(viewport));
	}

	// =========================================================================
	// =========================================================================
	bool ManipulateCircleCollider2D(const GizmoCamera& camera,
		const TransformComponent& transform, glm::vec2& offset, float& radius,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation)
	{
		const glm::vec3 centerWorld = transform.Location + glm::vec3(offset.x * transform.Scale.x, offset.y * transform.Scale.y, 0.0f);
		const float rWorld = radius * std::max(std::abs(transform.Scale.x), std::abs(transform.Scale.y));
		const glm::vec2 sCenter = WorldToScreen(camera, centerWorld, viewport);

		if (sCenter.x < -1e8f)
			return false;

		const glm::vec2 sRight  = WorldToScreen(camera, centerWorld + glm::vec3( rWorld, 0.0f, 0.0f), viewport);
		const glm::vec2 sTop    = WorldToScreen(camera, centerWorld + glm::vec3(0.0f,  rWorld, 0.0f), viewport);
		const glm::vec2 sLeft   = WorldToScreen(camera, centerWorld + glm::vec3(-rWorld, 0.0f, 0.0f), viewport);
		const glm::vec2 sBottom = WorldToScreen(camera, centerWorld + glm::vec3(0.0f, -rWorld, 0.0f), viewport);

		const glm::vec2 handles[5] = { sRight, sTop, sLeft, sBottom, sCenter };
		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		if (ctx.IsHovered(viewport))
		{
			float bestDist = kPickTolerance + 2.0f;
			for (int i = 0; i < 5; ++i)
			{
				const float d = glm::length(mouse - handles[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = i;
				}
			}
		}

		const WuiTheme& theme = CurrentTheme();
		const WuiColor colGreen = theme.Success;
		constexpr int kSegments = 32;
		glm::vec2 prevPt = WorldToScreen(camera, centerWorld + glm::vec3(rWorld, 0.0f, 0.0f), viewport);
		for (int i = 1; i <= kSegments; ++i)
		{
			const float angle = glm::two_pi<float>() * static_cast<float>(i) / kSegments;
			const glm::vec2 curPt = WorldToScreen(camera, centerWorld + glm::vec3(rWorld * std::cos(angle), rWorld * std::sin(angle), 0.0f), viewport);
			PushLine(ctx, prevPt, curPt, colGreen, 2.0f);
			prevPt = curPt;
		}

		for (int i = 0; i < 4; ++i)
			PushBox(ctx, handles[i], (hovered == i) ? theme.Accent : colGreen, 7.0f);
		PushBox(ctx, sCenter, (hovered == 4) ? theme.Accent : theme.Warning, 6.0f);

		struct DragState
		{
			bool circleDragging = false;
			int circleActiveHandle = -1;
			glm::vec2 circleStartMouse {};
			float circleStartRadius = 0.5f;
			glm::vec2 circleStartOffset {};
		};
		auto& drag = ctx.Persist<DragState>(HashId("gizmo.drag.circle"), {});
		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.circleDragging = false;
		if (!allowManipulation) return false;

		if (!drag.circleDragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport) && hovered >= 0)
		{
			drag.circleDragging = true;
			drag.circleActiveHandle = hovered;
			drag.circleStartMouse = mouse;
			drag.circleStartRadius = radius;
			drag.circleStartOffset = offset;
		}

		if (drag.circleDragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 mouseDelta = mouse - drag.circleStartMouse;
			const float wpp = WorldPerPixel(camera, viewport);
			const glm::vec2 worldDelta = mouseDelta * wpp;
			const float s = std::max(0.001f, std::max(std::abs(transform.Scale.x), std::abs(transform.Scale.y)));

			if (drag.circleActiveHandle == 4)
			{
				offset.x = drag.circleStartOffset.x + worldDelta.x / s;
				offset.y = drag.circleStartOffset.y - worldDelta.y / s;
			}
			else if (drag.circleActiveHandle == 0) // Right
			{
				radius = std::max(0.05f, drag.circleStartRadius + worldDelta.x / s);
			}
			else if (drag.circleActiveHandle == 1) // Top
			{
				radius = std::max(0.05f, drag.circleStartRadius - worldDelta.y / s);
			}
			else if (drag.circleActiveHandle == 2) // Left
			{
				radius = std::max(0.05f, drag.circleStartRadius - worldDelta.x / s);
			}
			else if (drag.circleActiveHandle == 3) // Bottom
			{
				radius = std::max(0.05f, drag.circleStartRadius + worldDelta.y / s);
			}
		}

		if (drag.circleDragging && ctx.Input().MouseReleased[0])
		{
			drag.circleDragging = false;
			drag.circleActiveHandle = -1;
		}

		return drag.circleDragging || (hovered >= 0 && ctx.IsHovered(viewport));
	}

	// =========================================================================
	// =========================================================================
	bool ManipulateCapsuleCollider2D(const GizmoCamera& camera,
		const TransformComponent& transform, glm::vec2& offset, float& radius, float& length, int direction,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation)
	{
		const glm::vec3 centerWorld = transform.Location + glm::vec3(offset.x * transform.Scale.x, offset.y * transform.Scale.y, 0.0f);
		const float s = std::max(0.001f, std::max(std::abs(transform.Scale.x), std::abs(transform.Scale.y)));
		const float rW = radius * s;
		const float halfL = (length * 0.5f) * s;
		const glm::vec2 sCenter = WorldToScreen(camera, centerWorld, viewport);

		if (sCenter.x < -1e8f)
			return false;

		glm::vec2 sCapA {}, sCapB {}, sSideA {}, sSideB {};
		if (direction == 0)
		{
			sCapA = WorldToScreen(camera, centerWorld + glm::vec3(0.0f,  halfL + rW, 0.0f), viewport);
			sCapB = WorldToScreen(camera, centerWorld + glm::vec3(0.0f, -halfL - rW, 0.0f), viewport);
			sSideA = WorldToScreen(camera, centerWorld + glm::vec3( rW, 0.0f, 0.0f), viewport);
			sSideB = WorldToScreen(camera, centerWorld + glm::vec3(-rW, 0.0f, 0.0f), viewport);
		}
		else
		{
			sCapA = WorldToScreen(camera, centerWorld + glm::vec3( halfL + rW, 0.0f, 0.0f), viewport);
			sCapB = WorldToScreen(camera, centerWorld + glm::vec3(-halfL - rW, 0.0f, 0.0f), viewport);
			sSideA = WorldToScreen(camera, centerWorld + glm::vec3(0.0f,  rW, 0.0f), viewport);
			sSideB = WorldToScreen(camera, centerWorld + glm::vec3(0.0f, -rW, 0.0f), viewport);
		}

		const glm::vec2 handles[5] = { sCapA, sCapB, sSideA, sSideB, sCenter };
		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		if (ctx.IsHovered(viewport))
		{
			float bestDist = kPickTolerance + 2.0f;
			for (int i = 0; i < 5; ++i)
			{
				const float d = glm::length(mouse - handles[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = i;
				}
			}
		}

		const WuiTheme& theme = CurrentTheme();
		const WuiColor colGreen = theme.Success;
		if (direction == 0)
		{
			const glm::vec2 sTopL = WorldToScreen(camera, centerWorld + glm::vec3(-rW,  halfL, 0.0f), viewport);
			const glm::vec2 sTopR = WorldToScreen(camera, centerWorld + glm::vec3( rW,  halfL, 0.0f), viewport);
			const glm::vec2 sBotL = WorldToScreen(camera, centerWorld + glm::vec3(-rW, -halfL, 0.0f), viewport);
			const glm::vec2 sBotR = WorldToScreen(camera, centerWorld + glm::vec3( rW, -halfL, 0.0f), viewport);
			PushLine(ctx, sTopL, sBotL, colGreen, 2.0f);
			PushLine(ctx, sTopR, sBotR, colGreen, 2.0f);
			PushLine(ctx, sTopL, sCapA, colGreen, 1.5f);
			PushLine(ctx, sTopR, sCapA, colGreen, 1.5f);
			PushLine(ctx, sBotL, sCapB, colGreen, 1.5f);
			PushLine(ctx, sBotR, sCapB, colGreen, 1.5f);
		}
		else
		{
			const glm::vec2 sLeftT  = WorldToScreen(camera, centerWorld + glm::vec3(-halfL,  rW, 0.0f), viewport);
			const glm::vec2 sLeftB  = WorldToScreen(camera, centerWorld + glm::vec3(-halfL, -rW, 0.0f), viewport);
			const glm::vec2 sRightT = WorldToScreen(camera, centerWorld + glm::vec3( halfL,  rW, 0.0f), viewport);
			const glm::vec2 sRightB = WorldToScreen(camera, centerWorld + glm::vec3( halfL, -rW, 0.0f), viewport);
			PushLine(ctx, sLeftT, sRightT, colGreen, 2.0f);
			PushLine(ctx, sLeftB, sRightB, colGreen, 2.0f);
			PushLine(ctx, sLeftT, sCapB, colGreen, 1.5f);
			PushLine(ctx, sLeftB, sCapB, colGreen, 1.5f);
			PushLine(ctx, sRightT, sCapA, colGreen, 1.5f);
			PushLine(ctx, sRightB, sCapA, colGreen, 1.5f);
		}

		for (int i = 0; i < 4; ++i)
			PushBox(ctx, handles[i], (hovered == i) ? theme.Accent : colGreen, 7.0f);
		PushBox(ctx, sCenter, (hovered == 4) ? theme.Accent : theme.Warning, 6.0f);

		struct DragState
		{
			bool capDragging = false;
			int capActiveHandle = -1;
			glm::vec2 capStartMouse {};
			float capStartLength = 1.0f;
			float capStartRadius = 0.5f;
			glm::vec2 capStartOffset {};
		};
		auto& drag = ctx.Persist<DragState>(HashId("gizmo.drag.capsule"), {});
		if (!allowManipulation || !ctx.Input().MouseDown[0] || ctx.Input().MouseClicked[0])
			drag.capDragging = false;
		if (!allowManipulation) return false;

		if (!drag.capDragging && ctx.Input().MouseClicked[0] && ctx.IsHovered(viewport) && hovered >= 0)
		{
			drag.capDragging = true;
			drag.capActiveHandle = hovered;
			drag.capStartMouse = mouse;
			drag.capStartLength = length;
			drag.capStartRadius = radius;
			drag.capStartOffset = offset;
		}

		if (drag.capDragging && ctx.Input().MouseDown[0])
		{
			const glm::vec2 mouseDelta = mouse - drag.capStartMouse;
			const float wpp = WorldPerPixel(camera, viewport);
			const glm::vec2 worldDelta = mouseDelta * wpp;

			if (drag.capActiveHandle == 4)
			{
				offset.x = drag.capStartOffset.x + worldDelta.x / s;
				offset.y = drag.capStartOffset.y - worldDelta.y / s;
			}
			else if (drag.capActiveHandle == 0 || drag.capActiveHandle == 1)
			{
				if (direction == 0)
				{
					const float deltaL = (drag.capActiveHandle == 0) ? -worldDelta.y * 2.0f : worldDelta.y * 2.0f;
					length = std::max(0.05f, drag.capStartLength + deltaL / s);
				}
				else
				{
					const float deltaL = (drag.capActiveHandle == 0) ? worldDelta.x * 2.0f : -worldDelta.x * 2.0f;
					length = std::max(0.05f, drag.capStartLength + deltaL / s);
				}
			}
			else if (drag.capActiveHandle == 2 || drag.capActiveHandle == 3)
			{
				if (direction == 0)
				{
					const float deltaR = (drag.capActiveHandle == 2) ? worldDelta.x : -worldDelta.x;
					radius = std::max(0.05f, drag.capStartRadius + deltaR / s);
				}
				else
				{
					const float deltaR = (drag.capActiveHandle == 2) ? -worldDelta.y : worldDelta.y;
					radius = std::max(0.05f, drag.capStartRadius + deltaR / s);
				}
			}
		}

		if (drag.capDragging && ctx.Input().MouseReleased[0])
		{
			drag.capDragging = false;
			drag.capActiveHandle = -1;
		}

		return drag.capDragging || (hovered >= 0 && ctx.IsHovered(viewport));
	}
	// =========================================================================
	// =========================================================================
	bool ManipulateAudioSource3D(const GizmoCamera& camera,
		const TransformComponent& transform, float& minDistance, float& maxDistance,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation)
	{
		const glm::vec3 center = transform.Location;
		const glm::vec2 sCenter = WorldToScreen(camera, center, viewport);
		if (sCenter.x < -1e8f) return false;

		const glm::vec3 rightDir = camera.Right;
		const glm::vec3 upDir = camera.Up;

		const glm::vec2 sMinRight = WorldToScreen(camera, center + rightDir * minDistance, viewport);
		const glm::vec2 sMaxRight = WorldToScreen(camera, center + rightDir * maxDistance, viewport);
		const glm::vec2 sMinUp = WorldToScreen(camera, center + upDir * minDistance, viewport);
		const glm::vec2 sMaxUp = WorldToScreen(camera, center + upDir * maxDistance, viewport);

		const glm::vec2 mouse = ctx.Input().MousePos;
		int hovered = -1;
		const glm::vec2 handles[4] = { sMinRight, sMaxRight, sMinUp, sMaxUp };
		if (ctx.IsHovered(viewport))
		{
			float bestDist = kPickTolerance + 3.0f;
			for (int i = 0; i < 4; ++i)
			{
				float d = glm::length(mouse - handles[i]);
				if (d <= bestDist)
				{
					bestDist = d;
					hovered = i;
				}
			}
		}

		const WuiTheme& theme = CurrentTheme();
		const WuiColor colMin = theme.Info;
		const WuiColor colMax = theme.Accent;
		PushBox(ctx, sMinRight, (hovered == 0) ? theme.Warning : colMin, 7.0f);
		PushBox(ctx, sMaxRight, (hovered == 1) ? theme.Warning : colMax, 7.0f);
		PushBox(ctx, sMinUp, (hovered == 2) ? theme.Warning : colMin, 7.0f);
		PushBox(ctx, sMaxUp, (hovered == 3) ? theme.Warning : colMax, 7.0f);

		struct DragState
		{
			int activeHandle = -1;
		};
		auto& drag = ctx.Persist<DragState>(HashId("gizmo.drag.audio"), {});
		if (allowManipulation && ctx.Input().MouseDown[0])
		{
			if (ctx.Input().MouseClicked[0] && hovered >= 0)
				drag.activeHandle = hovered;

			if (drag.activeHandle >= 0)
			{
				float distPx = glm::length(mouse - sCenter);
				float scaleFactor = glm::length(sMaxRight - sCenter) / std::max(maxDistance, 0.001f);
				if (scaleFactor > 1e-4f)
				{
					float newDist = std::max(0.1f, distPx / scaleFactor);
					if (drag.activeHandle == 0 || drag.activeHandle == 2)
					{
						minDistance = std::min(newDist, maxDistance - 0.1f);
					}
					else
					{
						maxDistance = std::max(newDist, minDistance + 0.1f);
					}
				}
				return true;
			}
		}
		else
		{
			drag.activeHandle = -1;
		}

		return false;
	}

}
