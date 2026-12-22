#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace World
{
	enum class ClothQualityMode : uint8_t { Adaptive, Full, Budget };

	// Project defaults and isolated preview overrides use the same units.
	// Keep the custom budget when switching to another mode.
	struct ClothQualitySettings
	{
		float BudgetMs = 6.f;
		ClothQualityMode Mode = ClothQualityMode::Adaptive;

		float TargetMs() const
		{
			if (Mode == ClothQualityMode::Full) return 0.f;
			return Mode == ClothQualityMode::Budget && std::isfinite(BudgetMs)
				? std::clamp(BudgetMs, .5f, 16.f) : 6.f;
		}
		ClothQualitySettings Sanitized() const
		{
			return {std::isfinite(BudgetMs) ? std::clamp(BudgetMs,.5f,16.f) : 6.f,
				Mode <= ClothQualityMode::Budget ? Mode : ClothQualityMode::Adaptive};
		}
		bool operator==(const ClothQualitySettings& rhs) const
		{
			return Mode == rhs.Mode && std::abs(BudgetMs - rhs.BudgetMs) < .0001f;
		}
		bool operator!=(const ClothQualitySettings& rhs) const { return !(*this == rhs); }
	};
	static_assert(sizeof(ClothQualitySettings) == 8 && offsetof(ClothQualitySettings, BudgetMs) == 0 &&
		offsetof(ClothQualitySettings, Mode) == 4);

	inline const char* ClothQualityName(ClothQualityMode mode)
	{
		switch (mode)
		{
		case ClothQualityMode::Full: return "full";
		case ClothQualityMode::Budget: return "budget";
		default: return "adaptive";
		}
	}

	enum ClothQualityReason : uint32_t
	{
		ClothQualityDistance = 1, ClothQualityPressure = 2, ClothQualityInteraction = 4,
		ClothQualitySafety = 8, ClothQualitySleeping = 16, ClothQualityHardware = 32
	};
}
