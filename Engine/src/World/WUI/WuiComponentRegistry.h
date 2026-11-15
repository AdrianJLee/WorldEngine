#pragma once

#include "World/Core/Export.h"
#include "World/WUI/WuiCore.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace World::Wui
{
	struct WuiContext;
	struct WuiTheme;
	struct WuiRect;

	enum class WuiComponentStatus : uint8_t
	{
		Draft = 0,
		Approved = 1,
		Deprecated = 2,
	};

	enum class WuiComponentPropertyGroup : uint8_t
	{
		Content = 0,
		Style = 1,
		Layout = 2,
		Behavior = 3,
	};

	struct WuiComponentProperty
	{
		enum class Kind : uint8_t { Bool = 0, Float = 1, Int = 2, Enum = 3, Text = 4, Color = 5, Size2 = 6 };

		std::string Name;
		Kind Type = Kind::Bool;
		float Min = 0.0f;
		float Max = 1.0f;
		float Step = 0.01f;
		std::vector<std::string> Options;
		std::string DefaultText;

		WuiComponentPropertyGroup Group = WuiComponentPropertyGroup::Content;
		std::string Unit;
		std::string Doc;
		bool StateScoped = false;
		float DefaultNumber = 0.0f;
		WuiColor DefaultColor {};
		glm::vec2 DefaultSize { 0.0f, 0.0f };
		bool EditorHidden = false;
	};

	struct WuiComponentState
	{
		std::string Id;      // "default" / "hover" / "focus" / "pressed" / "disabled" / "error" / "loading"
		std::string Label;
	};

	enum class WuiInteractionKind : uint8_t
	{
		Hover = 0,
		Click = 1,
		Drag = 2,
		Type = 3,
		Scroll = 4,
		Key = 5,
	};

	enum class WuiInteractionExpect : uint8_t
	{
		ValueChange = 0,
		PixelChange = 1,
		Event = 2,
		StateChange = 3,
	};

	struct WuiComponentInteraction
	{
		WuiInteractionKind Kind = WuiInteractionKind::Click;
		std::string TargetId;
		WuiInteractionExpect Expect = WuiInteractionExpect::ValueChange;
		std::string Steps;
		std::string Note;
	};

	struct WuiComponentDraw
	{
		WuiContext* Context = nullptr;
		const WuiTheme* Theme = nullptr;
		WuiRect Rect {};
		std::string State = "default";
		std::vector<std::pair<std::string, std::string>> Properties;
		float UiScale = 1.0f;
		float Density = 1.0f;                             // 1.0 = comfortable,<1 = compact
		std::string Locale = "en";                        // "en" / "zh-CN"
		bool RouteRealInput = false;
	};

	struct WuiComponentDesc
	{
		std::string Id;
		std::string TypeName;
		std::string DisplayName;
		std::string Category;
		WuiComponentStatus Status = WuiComponentStatus::Draft;
		std::string SourceFile;
		std::string A11yNotes;
		std::string SizeNotes;
		std::vector<std::string> ExtraA11yIds;
		std::vector<WuiComponentState> States;
		std::vector<WuiComponentProperty> Properties;
		std::vector<WuiComponentInteraction> Interactions;
		void (*Showcase)(const WuiComponentDraw& draw) = nullptr;
	};

	WLD_API bool ParseComponentColor(const std::string& text, WuiColor& out);
	WLD_API bool ParseComponentSize(const std::string& text, float& width, float& height);
	WLD_API std::string FormatComponentColor(const WuiColor& color);
	WLD_API std::string FormatComponentSize(float width, float height);

	WLD_API bool ParsePreferredComponentSize(std::string_view sizeNotes, glm::vec2& out);
	WLD_API bool PreferredComponentSize(std::string_view componentId, glm::vec2& out);

	class WLD_API WuiComponentRegistry
	{
	public:
		static const std::vector<WuiComponentDesc>& All();
		static const WuiComponentDesc* Find(const std::string& id);
		static void Register(WuiComponentDesc desc);
		static size_t Count();
	};
}
