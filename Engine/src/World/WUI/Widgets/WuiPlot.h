#pragma once

#include "World/Core/Export.h"

#include "World/WUI/WuiWidget.h"
#include <cstddef>

namespace World::Wui
{
	class WLD_API WuiPlot final : public WuiWidget
	{
	public:
		enum class Kind { Line, Bars };

		const float* Samples = nullptr;
		size_t SampleCount = 0;
		Kind Style = Kind::Line;
		float MinValue = 0.0f;
		float MaxValue = 0.0f;
		float WarnThreshold = -1.0f;
		WuiColor LineColor { 0.3f, 0.7f, 1.0f, 1.0f };
		WuiColor FillColor { 0.3f, 0.7f, 1.0f, 0.18f };
		WuiColor GridColor { 1.0f, 1.0f, 1.0f, 0.08f };
		WuiColor ThresholdColor { 1.0f, 0.45f, 0.35f, 0.9f };
		float MinHeight = 80.0f;

		const float* Samples2 = nullptr;
		size_t SampleCount2 = 0;
		WuiColor LineColor2 { 1.0f, 0.72f, 0.35f, 1.0f };
		bool FillSecond = false;
		WuiColor FillColor2 { 1.0f, 0.72f, 0.35f, 0.14f };

		struct Guide
		{
			float Value = 0.0f;
			WuiColor Color { 1.0f, 1.0f, 1.0f, 0.35f };
		};
		static constexpr uint32_t kMaxGuides = 4;
		Guide Guides[kMaxGuides];
		uint32_t GuideCount = 0;

		WuiMeasure Measure(const WuiConstraints& constraints) override;
		void Paint(WuiPaintContext& context) override;
	};
}
