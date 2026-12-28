#pragma once

//
//

#include "World/Core/Export.h"
#include "World/WUI/WuiCore.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace World::UI
{
	//
	enum class UiScaleMode : uint8_t
	{
		ConstantPixelSize = 0,
		ScaleWithScreenSize,     // Interpolates between width and height aspect ratios by Match parameter
		Expand,
		Shrink,
		Responsive,
	};

	WLD_API const char* UiScaleModeName(UiScaleMode mode);
	WLD_API bool ParseUiScaleMode(std::string_view name, UiScaleMode& out);

	struct UiDesign
	{
		glm::vec2 Resolution { 1920.0f, 1080.0f };
		UiScaleMode ScaleMode = UiScaleMode::ScaleWithScreenSize;
		float Match = 0.5f;
	};

	struct UiSafeArea
	{
		bool Enabled = false;
		float Top = 0.0f;
		float Bottom = 0.0f;
		float Left = 0.0f;
		float Right = 0.0f;
	};

	// ---- RectTransform Anchor & Offset Specification ----
	//
	//                     rect.size = (Max-Min)*parentSize + Size
	//
	// Min=[0,0]/Max=[1,1] + Size=0 provides stretch fill; Pivot resolves when point anchored.
	struct UiAnchor
	{
		glm::vec2 Min { 0.0f, 0.0f };
		glm::vec2 Max { 0.0f, 0.0f };
		glm::vec2 Pivot { 0.5f, 0.5f };
		glm::vec2 Offset { 0.0f, 0.0f };
		glm::vec2 Size { 0.0f, 0.0f };
	bool RelativeToSafeArea = false;
};

	struct UiWorldAnchor
	{
		bool Enabled = false;
		std::string Target;
		glm::vec3 Offset { 0.0f, 0.0f, 0.0f };
		bool KeepOnScreen = false;
	};

	struct UiSurface
	{
		glm::vec2 PhysicalSize { 1280.0f, 720.0f };
		float DpiScale = 1.0f;
		float TextScale = 1.0f;
		float Projection = 1.0f;
		glm::vec4 DeviceInsets { 0.0f }; // left, top, right, bottom in surface units
		glm::vec2 PhysicalOrigin { 0.0f };
		bool LogicalUnits = false;
		float UiScale = 1.0f;
		float MinScale = 1.0f;
		float MaxScale = 2.0f;
	};

	struct WLD_API UiViewport
	{
		glm::vec2 DesignResolution { 1920.0f, 1080.0f };
		glm::vec2 PhysicalSize { 1280.0f, 720.0f };
		glm::vec2 PhysicalOrigin { 0.0f, 0.0f };
		float Scale = 1.0f;
		Wui::WuiRect ContentRect { 0, 0, 1920, 1080 };
		// Scale additionally contains any editor camera projection. LayoutScale
		// never does, so zooming the canvas cannot change wrapping or breakpoints.
		float LayoutScale = 1.0f;
		float TextScale = 1.0f;
		Wui::WuiRect FullRect { 0, 0, 1920, 1080 };

		glm::vec2 DesignToPhysical(glm::vec2 p) const { return PhysicalOrigin + p * Scale; }
		glm::vec2 PhysicalToDesign(glm::vec2 p) const { return (p - PhysicalOrigin) / Scale; }
		Wui::WuiRect DesignRectToPhysical(const Wui::WuiRect& r) const;
	};

	WLD_API UiViewport ComputeUiViewport(const UiDesign& design, const UiSafeArea& safe, const UiSurface& surface);

	WLD_API bool HitTestDesign(const Wui::WuiRect& designRect, const UiViewport& viewport, glm::vec2 physicalPoint);

	WLD_API Wui::WuiRect ResolveAnchor(const UiAnchor& anchor, const Wui::WuiRect& parent);

	enum class UiLayoutKind : uint8_t
	{
		Absolute = 0,
		Column,
		Row,
		Overlay,
		Grid,
		Flex,
	};

	WLD_API const char* UiLayoutKindName(UiLayoutKind kind);
	WLD_API bool ParseUiLayoutKind(std::string_view name, UiLayoutKind& out);

	struct UiLayoutSpec
	{
		UiLayoutKind Kind = UiLayoutKind::Absolute;
		float Gap = 0.0f;
		float Padding[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		int Columns = 2;
		bool RowMajor = false;
		bool AutoSize = false;
	};

	WLD_API Wui::WuiRect ApplyPadding(const UiLayoutSpec& spec, const Wui::WuiRect& parent);
	WLD_API Wui::WuiRect SolveChildSlot(const UiLayoutSpec& spec, const Wui::WuiRect& parent,
		std::size_t index, std::size_t count);

	WLD_API bool IsDefaultAnchor(const UiAnchor& anchor);
	WLD_API bool IsDefaultLayout(const UiLayoutSpec& spec);

	WLD_API std::string MakeStableId(std::string_view parentPath, std::string_view type, std::size_t index);
	WLD_API bool IsValidUiNodeId(std::string_view id);

	//
	WLD_API bool IsUiPropertyTruthy(std::string_view value);
	WLD_API bool IsUiScrollContainerProps(std::string_view scrollable, std::string_view scroll,
		std::string_view overflow);

	WLD_API float ClampUiScrollOffset(float offset, float contentSize, float containerSize);

	//
	//
	inline constexpr char kUiTokenPrefix = '$';

	WLD_API bool IsUiTokenRef(std::string_view value);
	WLD_API std::string_view UiTokenRefId(std::string_view value);

	using UiTokenFinder = std::function<const std::string*(std::string_view tokenId, std::string_view propName)>;

	struct UiTokenResult
	{
		std::string Value;
		std::string Chain;
		std::string Error;
		bool WasToken = false;
		bool Ok = false;
	};

	WLD_API std::string FormatUiTokenChain(const std::vector<std::string>& chain);

	WLD_API UiTokenResult ResolveUiTokenValue(std::string_view value, std::string_view propName,
		const UiTokenFinder& find, int maxDepth = 32);
}
