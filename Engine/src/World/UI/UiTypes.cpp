#include "wldpch.h"
#include "World/UI/UiTypes.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace World::UI
{
	namespace
	{
		std::string_view Trim(std::string_view text)
		{
			while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
				text.remove_prefix(1);
			while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
				text.remove_suffix(1);
			return text;
		}
	}


	const char* UiScaleModeName(UiScaleMode mode)
	{
		switch (mode)
		{
		case UiScaleMode::ConstantPixelSize: return "ConstantPixelSize";
		case UiScaleMode::ScaleWithScreenSize: return "ScaleWithScreenSize";
		case UiScaleMode::Expand: return "Expand";
		case UiScaleMode::Shrink: return "Shrink";
		case UiScaleMode::Responsive: return "Responsive";
		}
		return "ScaleWithScreenSize";
	}

	bool ParseUiScaleMode(std::string_view name, UiScaleMode& out)
	{
		const std::string_view text = Trim(name);
		if (text == "ConstantPixelSize" || text == "constant-pixel") { out = UiScaleMode::ConstantPixelSize; return true; }
		if (text == "ScaleWithScreenSize" || text == "scale-with-screen") { out = UiScaleMode::ScaleWithScreenSize; return true; }
		if (text == "Expand" || text == "expand") { out = UiScaleMode::Expand; return true; }
		if (text == "Shrink" || text == "shrink") { out = UiScaleMode::Shrink; return true; }
		if (text == "Responsive" || text == "responsive") { out = UiScaleMode::Responsive; return true; }
		return false;
	}

	Wui::WuiRect UiViewport::DesignRectToPhysical(const Wui::WuiRect& r) const
	{
		const glm::vec2 origin = DesignToPhysical(glm::vec2 { r.X, r.Y });
		return Wui::WuiRect { origin.x, origin.y, r.W * Scale, r.H * Scale };
	}

	UiViewport ComputeUiViewport(const UiDesign& design, const UiSafeArea& safe, const UiSurface& surface)
	{
		UiViewport viewport;
		viewport.DesignResolution = design.Resolution;
		viewport.PhysicalSize = surface.PhysicalSize;

		const float designW = std::max(design.Resolution.x, 1.0f);
		const float designH = std::max(design.Resolution.y, 1.0f);
		const float physicalW = std::max(surface.PhysicalSize.x, 1.0f);
		const float physicalH = std::max(surface.PhysicalSize.y, 1.0f);
		const float dpiScale = !surface.LogicalUnits && surface.DpiScale > 0.0f && std::isfinite(surface.DpiScale)
			? surface.DpiScale : 1.0f;
		viewport.TextScale = std::isfinite(surface.TextScale) ? std::clamp(surface.TextScale, 0.5f, 4.0f) : 1.0f;
		const auto device = glm::max(surface.DeviceInsets, glm::vec4(0));
		const float safeW = std::max(0.0f, physicalW - device.x - device.z);
		const float safeH = std::max(0.0f, physicalH - device.y - device.w);

		const float ratioW = physicalW / designW;
		const float ratioH = physicalH / designH;

		float strategyScale = 1.0f;
		switch (design.ScaleMode)
		{
		case UiScaleMode::ConstantPixelSize:
			strategyScale = 1.0f;
			break;
		case UiScaleMode::Expand:
			strategyScale = std::max(ratioW, ratioH);
			break;
		case UiScaleMode::Shrink:
			strategyScale = std::min(ratioW, ratioH);
			break;
		case UiScaleMode::Responsive:
		{
			const auto low = std::isfinite(surface.MinScale) ? std::clamp(surface.MinScale, 0.125f, 8.0f) : 1.0f;
			const auto high = std::isfinite(surface.MaxScale) ? std::clamp(surface.MaxScale, low, 8.0f) : low;
			const auto requested = std::isfinite(surface.UiScale) ? std::clamp(surface.UiScale, 0.25f, 4.0f) : 1.0f;
			strategyScale = std::clamp(std::min(safeW / designW, safeH / designH) / dpiScale, low, high) * requested;
			break;
		}
		case UiScaleMode::ScaleWithScreenSize:
		{
			// Logarithmic interpolation: Match=0 -> width ratio, Match=1 -> height ratio.
			const float match = std::clamp(design.Match, 0.0f, 1.0f);
			const float logW = std::log2(std::max(ratioW, 1e-6f));
			const float logH = std::log2(std::max(ratioH, 1e-6f));
			strategyScale = std::exp2(logW + (logH - logW) * match);
			break;
		}
		}

		viewport.Scale = std::max(strategyScale * dpiScale, 1e-6f);
		viewport.PhysicalOrigin = surface.PhysicalOrigin;
		viewport.LayoutScale = viewport.Scale;
		viewport.FullRect = { 0, 0, physicalW / viewport.Scale, physicalH / viewport.Scale };

		Wui::WuiRect content { 0.0f, 0.0f, design.Resolution.x, design.Resolution.y };
		// Adaptive aspect ratio scaler (MatchWidthOrHeight):
		if (surface.PhysicalSize.x > 0.0f && surface.PhysicalSize.y > 0.0f &&
			design.ScaleMode != UiScaleMode::ConstantPixelSize)
		{
			content.W = surface.PhysicalSize.x / viewport.Scale;
			content.H = surface.PhysicalSize.y / viewport.Scale;
		}

		if (design.ScaleMode == UiScaleMode::Responsive)
			content = { device.x / viewport.Scale, device.y / viewport.Scale, safeW / viewport.Scale, safeH / viewport.Scale };
		if (safe.Enabled)
		{
			const auto inset = [&](float value) {
				return design.ScaleMode == UiScaleMode::Responsive ? std::max(0.0f, value) : value / viewport.Scale;
			};
			const float left = inset(safe.Left);
			const float top = inset(safe.Top);
			const float right = inset(safe.Right);
			const float bottom = inset(safe.Bottom);
			content.X += left;
			content.Y += top;
			content.W = std::max(content.W - left - right, 0.0f);
			content.H = std::max(content.H - top - bottom, 0.0f);
		}
		viewport.ContentRect = content;
		const float projection = std::isfinite(surface.Projection) && surface.Projection > 0 ? surface.Projection : 1.0f;
		viewport.Scale *= projection;
		viewport.PhysicalSize *= projection;
		return viewport;
	}

	bool HitTestDesign(const Wui::WuiRect& designRect, const UiViewport& viewport, glm::vec2 physicalPoint)
	{
		return designRect.Contains(viewport.PhysicalToDesign(physicalPoint));
	}


	Wui::WuiRect ResolveAnchor(const UiAnchor& anchor, const Wui::WuiRect& parent)
	{
		const float pw = parent.W;
		const float ph = parent.H;

		Wui::WuiRect rect;

		// Point anchor (Min == Max): Offset is pivot relative to anchor position;
		// Stretch anchor (Min != Max): Offset is min corner relative to anchor bounds.
		if (anchor.Min.x == anchor.Max.x)
		{
			rect.W = std::max(anchor.Size.x, 0.0f);
			rect.X = parent.X + anchor.Min.x * pw + anchor.Offset.x - anchor.Pivot.x * rect.W;
		}
		else
		{
			rect.X = parent.X + anchor.Min.x * pw + anchor.Offset.x;
			rect.W = std::max((anchor.Max.x - anchor.Min.x) * pw + anchor.Size.x, 0.0f);
		}

		if (anchor.Min.y == anchor.Max.y)
		{
			rect.H = std::max(anchor.Size.y, 0.0f);
			rect.Y = parent.Y + anchor.Min.y * ph + anchor.Offset.y - anchor.Pivot.y * rect.H;
		}
		else
		{
			rect.Y = parent.Y + anchor.Min.y * ph + anchor.Offset.y;
			rect.H = std::max((anchor.Max.y - anchor.Min.y) * ph + anchor.Size.y, 0.0f);
		}

		return rect;
	}


	const char* UiLayoutKindName(UiLayoutKind kind)
	{
		switch (kind)
		{
		case UiLayoutKind::Absolute: return "Absolute";
		case UiLayoutKind::Column: return "Column";
		case UiLayoutKind::Row: return "Row";
		case UiLayoutKind::Overlay: return "Overlay";
		case UiLayoutKind::Grid: return "Grid";
		case UiLayoutKind::Flex: return "Flex";
		}
		return "Absolute";
	}

	bool ParseUiLayoutKind(std::string_view name, UiLayoutKind& out)
	{
		const std::string_view text = Trim(name);
		if (text == "Absolute" || text == "absolute") { out = UiLayoutKind::Absolute; return true; }
		if (text == "Column" || text == "column") { out = UiLayoutKind::Column; return true; }
		if (text == "Row" || text == "row") { out = UiLayoutKind::Row; return true; }
		if (text == "Overlay" || text == "overlay") { out = UiLayoutKind::Overlay; return true; }
		if (text == "Grid" || text == "grid") { out = UiLayoutKind::Grid; return true; }
		if (text == "Flex" || text == "flex") { out = UiLayoutKind::Flex; return true; }
		return false;
	}

	Wui::WuiRect ApplyPadding(const UiLayoutSpec& spec, const Wui::WuiRect& parent)
	{
		Wui::WuiRect inner;
		inner.X = parent.X + spec.Padding[0];
		inner.Y = parent.Y + spec.Padding[1];
		inner.W = std::max(parent.W - spec.Padding[0] - spec.Padding[2], 0.0f);
		inner.H = std::max(parent.H - spec.Padding[1] - spec.Padding[3], 0.0f);
		return inner;
	}

	Wui::WuiRect SolveChildSlot(const UiLayoutSpec& spec, const Wui::WuiRect& parent,
		std::size_t index, std::size_t count)
	{
		const Wui::WuiRect inner = ApplyPadding(spec, parent);
		if (spec.Kind == UiLayoutKind::Absolute || spec.Kind == UiLayoutKind::Overlay ||
			spec.Kind == UiLayoutKind::Flex || count == 0)
			return inner;

		if (spec.Kind == UiLayoutKind::Column)
		{
			const float total = inner.H - spec.Gap * static_cast<float>(count - 1);
			const float each = std::max(total / static_cast<float>(count), 0.0f);
			return Wui::WuiRect { inner.X, inner.Y + (each + spec.Gap) * static_cast<float>(index), inner.W, each };
		}

		if (spec.Kind == UiLayoutKind::Row)
		{
			const float total = inner.W - spec.Gap * static_cast<float>(count - 1);
			const float each = std::max(total / static_cast<float>(count), 0.0f);
			return Wui::WuiRect { inner.X + (each + spec.Gap) * static_cast<float>(index), inner.Y, each, inner.H };
		}

		// Grid
		const int columns = std::max(spec.Columns, 1);
		const std::size_t cols = static_cast<std::size_t>(columns);
		const std::size_t rows = (count + cols - 1) / cols;
		const float cellW = std::max((inner.W - spec.Gap * static_cast<float>(cols - 1)) / static_cast<float>(cols), 0.0f);
		const float cellH = std::max((inner.H - spec.Gap * static_cast<float>(rows - 1)) / static_cast<float>(rows), 0.0f);
		const std::size_t row = index / cols;
		const std::size_t col = index % cols;
		return Wui::WuiRect {
			inner.X + (cellW + spec.Gap) * static_cast<float>(col),
			inner.Y + (cellH + spec.Gap) * static_cast<float>(row),
			cellW, cellH };
	}


	std::string MakeStableId(std::string_view parentPath, std::string_view type, std::size_t index)
	{
		std::string id;
		if (!parentPath.empty())
		{
			id.assign(parentPath);
			id.push_back('.');
		}
		id.append(type.empty() ? std::string_view("Node") : type);
		id.push_back('#');
		id.append(std::to_string(index));
		return id;
	}

	bool IsValidUiNodeId(std::string_view id)
	{
		if (id.empty())
			return false;
		for (const char c : id)
		{
			const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
			const bool symbol = c == '_' || c == '-' || c == '.' || c == '#';
			if (!alnum && !symbol)
				return false;
		}
		return true;
	}

	bool IsDefaultAnchor(const UiAnchor& anchor)
	{
		return anchor.Min.x == 0.0f && anchor.Min.y == 0.0f &&
			anchor.Max.x == 0.0f && anchor.Max.y == 0.0f &&
			anchor.Pivot.x == 0.5f && anchor.Pivot.y == 0.5f &&
			anchor.Offset.x == 0.0f && anchor.Offset.y == 0.0f &&
			anchor.Size.x == 0.0f && anchor.Size.y == 0.0f &&
			!anchor.RelativeToSafeArea;
	}

	bool IsDefaultLayout(const UiLayoutSpec& spec)
	{
		return spec.Kind == UiLayoutKind::Absolute && spec.Gap == 0.0f && spec.Columns == 2 &&
			!spec.RowMajor && !spec.AutoSize &&
			spec.Padding[0] == 0.0f && spec.Padding[1] == 0.0f &&
			spec.Padding[2] == 0.0f && spec.Padding[3] == 0.0f;
	}


	bool IsUiPropertyTruthy(std::string_view value)
	{
		return value == "1" || value == "true" || value == "True" || value == "yes" || value == "on";
	}

	bool IsUiScrollContainerProps(std::string_view scrollable, std::string_view scroll, std::string_view overflow)
	{
		if (!scrollable.empty() && IsUiPropertyTruthy(scrollable))
			return true;
		if (!scroll.empty() && IsUiPropertyTruthy(scroll))
			return true;
		return overflow == "scroll" || overflow == "auto" || overflow == "Scroll";
	}

	float ClampUiScrollOffset(float offset, float contentSize, float containerSize)
	{
		if (!(offset > 0.0f))
			return 0.0f;
		const float maxOffset = std::max(contentSize - containerSize, 0.0f);
		return std::min(offset, maxOffset);
	}


	std::string FormatUiTokenChain(const std::vector<std::string>& chain)
	{
		std::string text;
		for (std::size_t i = 0; i < chain.size(); ++i)
		{
			if (i > 0)
				text += " -> ";
			text += kUiTokenPrefix;
			text += chain[i];
		}
		return text;
	}

	bool IsUiTokenRef(std::string_view value)
	{
		return !UiTokenRefId(value).empty();
	}

	std::string_view UiTokenRefId(std::string_view value)
	{
		if (value.size() < 2 || value.front() != kUiTokenPrefix)
			return std::string_view();
		return Trim(value.substr(1));
	}

	UiTokenResult ResolveUiTokenValue(std::string_view value, std::string_view propName,
		const UiTokenFinder& find, int maxDepth)
	{
		UiTokenResult result;

		if (!IsUiTokenRef(value))
		{
			result.Value.assign(value);
			result.Ok = true;
			return result;
		}

		result.WasToken = true;
		const int limit = maxDepth > 0 ? maxDepth : 32;
		std::vector<std::string> chain;
		std::string current(value);

		for (int depth = 0;; ++depth)
		{
			const std::string_view id = UiTokenRefId(current);
			if (id.empty())
			{
				result.Error = "invalid token reference '" + current + "' (expected '$name')";
				return result;
			}
			if (std::find(chain.begin(), chain.end(), std::string(id)) != chain.end())
			{
				chain.emplace_back(id);
				result.Chain = FormatUiTokenChain(chain);
				result.Error = "token cycle: " + result.Chain;
				return result;
			}
			if (depth >= limit)
			{
				result.Chain = FormatUiTokenChain(chain);
				result.Error = "token reference chain too deep (> " + std::to_string(limit) + "): " + result.Chain;
				return result;
			}

			chain.emplace_back(id);
			const std::string* next = find ? find(id, propName) : nullptr;
			if (next == nullptr)
			{
				result.Chain = FormatUiTokenChain(chain);
				result.Error = "undefined UI token '$" + std::string(id) + "'";
				if (!propName.empty())
					result.Error += " (no value for property '" + std::string(propName) + "')";
				if (chain.size() > 1)
					result.Error += "; referenced from " + result.Chain;
				return result;
			}
			current = *next;
			if (!IsUiTokenRef(current))
			{
				result.Chain = FormatUiTokenChain(chain);
				result.Value = current;
				result.Ok = true;
				return result;
			}
		}
	}
}
