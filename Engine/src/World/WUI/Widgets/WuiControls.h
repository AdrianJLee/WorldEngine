#pragma once


#include "World/WUI/WuiWidget.h"

#include <functional>
#include <string>
#include <vector>

namespace World::Wui
{
	class WLD_API WuiSeparator final : public WuiWidget
	{
	public:
		float Thickness = 1.0f;
		const WuiTheme* Theme = nullptr;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiIconButton final : public WuiWidget
	{
	public:
		uint64_t TextureId = 0;
		WuiRect Uv { 0, 0, 1, 1 };
		float IconSize = 16.0f;
		std::string Tooltip;
		const WuiTheme* Theme = nullptr;
		std::function<void()> OnClick;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiToggle final : public WuiWidget
	{
	public:
		std::string Label;
		bool* Value = nullptr;
		const WuiTheme* Theme = nullptr;
		std::function<void()> OnChanged;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiSlider final : public WuiWidget
	{
	public:
		float* Value = nullptr;
		float Min = 0.0f;
		float Max = 1.0f;
		const WuiTheme* Theme = nullptr;
		std::function<void()> OnChanged;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiListItem final : public WuiWidget
	{
	public:
		std::string Label;
		bool Selected = false;
		uint64_t IconTexture = 0;
		const WuiTheme* Theme = nullptr;
		std::function<void()> OnSelect;
		std::function<void()> OnActivate;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiTreeItem final : public WuiWidget
	{
	public:
		std::string Label;
		int Depth = 0;
		bool Selected = false;
		bool* Expanded = nullptr;
		const WuiTheme* Theme = nullptr;
		std::function<void()> OnSelect;
		std::function<void()> OnToggle;

		bool Leaf() const { return Expanded == nullptr; }
		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiTabs final : public WuiWidget
	{
	public:
		std::vector<std::string> Labels;
		int* Selected = nullptr;
		const WuiTheme* Theme = nullptr;
		std::function<void(int)> OnChanged;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiTooltip final : public WuiWidget
	{
	public:
		std::string Text;
		WuiRect Anchor;
		const WuiTheme* Theme = nullptr;

		WuiMeasure Measure(const WuiConstraints&) override { MarkClean(); return { 0, 0 }; }
		void Paint(WuiPaintContext& context) override;
	};

	class WLD_API WuiMenuButton final : public WuiWidget
	{
	public:
		std::string Label;
		std::vector<std::string> Items;
		const WuiTheme* Theme = nullptr;
		std::function<void(int)> OnSelect;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};
}
