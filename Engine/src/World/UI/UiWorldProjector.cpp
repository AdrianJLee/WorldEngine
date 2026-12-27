#include "wldpch.h"
#include "World/UI/UiWorldProjector.h"

#include <algorithm>
#include <cmath>

namespace World::UI
{
	bool ProjectWorldToScreen(const UiWorldCamera& camera, const glm::vec3& world, glm::vec2& outScreen)
	{
		const glm::vec4 clip = camera.ViewProjection * glm::vec4(world, 1.0f);
		if (!(clip.w > 1e-6f))
			return false;
		const glm::vec3 ndc = glm::vec3(clip) / clip.w;
		if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y))
			return false;
		outScreen.x = (ndc.x * 0.5f + 0.5f) * camera.ScreenSize.x;
		outScreen.y = (1.0f - (ndc.y * 0.5f + 0.5f)) * camera.ScreenSize.y;
		return true;
	}

	UiWorldResult ApplyWorldAnchors(UiScreen& screen, const UiViewport& viewport,
		const UiWorldCamera& camera, const UiWorldPositionResolver& resolve)
	{
		UiWorldResult result;
		const std::vector<UiNodeInstance>& nodes = screen.Nodes();

		const auto hideNode = [&](std::size_t index)
		{
			Wui::WuiRect rect = nodes[index].Rect;
			const glm::vec2 old { rect.X, rect.Y };
			rect.X = viewport.ContentRect.X + viewport.ContentRect.W + 1.0e5f;
			rect.Y = viewport.ContentRect.Y + viewport.ContentRect.H + 1.0e5f;
			screen.SetNodeRect(index, rect);
			screen.TranslateSubtree(index, glm::vec2{ rect.X, rect.Y } - old);
		};

		for (std::size_t index = 0; index < nodes.size(); ++index)
		{
			const UiNodeInstance& node = nodes[index];
			if (node.Source == nullptr || !node.Source->World.Enabled)
				continue;

			const UiWorldAnchor& anchor = node.Source->World;
			if (!resolve)
			{
				result.Warnings.push_back("world anchor '" + node.Id + "': no position resolver was provided");
				result.Hidden++;
				hideNode(index);
				continue;
			}

			glm::vec3 worldPosition(0.0f);
			if (!resolve(anchor.Target, worldPosition))
			{
				result.Warnings.push_back("world anchor '" + node.Id + "': target '" + anchor.Target +
					"' could not be resolved this frame (node hidden)");
				result.Hidden++;
				hideNode(index);
				continue;
			}

			glm::vec2 screenPoint(0.0f);
			if (!ProjectWorldToScreen(camera, worldPosition + anchor.Offset, screenPoint))
			{
				result.Warnings.push_back("world anchor '" + node.Id + "': target '" + anchor.Target +
					"' is behind the camera (node hidden)");
				result.Hidden++;
				hideNode(index);
				continue;
			}

			glm::vec2 design = viewport.PhysicalToDesign(screenPoint + viewport.PhysicalOrigin);

			Wui::WuiRect rect = node.Rect;
			if (anchor.KeepOnScreen)
			{
				const Wui::WuiRect& content = viewport.ContentRect;
				design.x = std::clamp(design.x, content.X, content.X + content.W);
				design.y = std::clamp(design.y, content.Y, content.Y + content.H);
			}

			const Wui::WuiRect before = node.Rect;
			rect.X = design.x - node.Source->Anchor.Pivot.x * rect.W;
			rect.Y = design.y - node.Source->Anchor.Pivot.y * rect.H;
			screen.SetNodeRect(index, rect);
			const glm::vec2 delta { rect.X - before.X, rect.Y - before.Y };
			if (delta.x != 0.0f || delta.y != 0.0f)
				screen.TranslateSubtree(index, delta);
			result.Anchored++;
		}

		return result;
	}
}
