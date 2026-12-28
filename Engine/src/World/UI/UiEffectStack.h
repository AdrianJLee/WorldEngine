#pragma once

#include "World/Core/Export.h"
#include "World/WUI/WuiCore.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace World { struct UiMaterialProgram; }

namespace World::UI
{
	struct UiDocument;
	struct UiNode;
	struct UiNodePaintContext;

	enum class UiEffectLayer : uint8_t { Background, Content, Foreground, Group };
	enum class UiEffectKind : uint8_t { Frost, Sweep, Tint, Grayscale, Texture, Custom };

	struct UiEffectPass
	{
		std::string Key;
		UiEffectLayer Layer = UiEffectLayer::Content;
		UiEffectKind Kind = UiEffectKind::Tint;
		float Strength = 0.65f, Radius = 8.0f, Speed = 0.7f, Angle = 24.0f, Width = 0.2f;
		Wui::WuiColor Tint {};
		uint64_t TextureId = 0;
		bool Frozen = false;
		std::shared_ptr<const World::UiMaterialProgram> Program;
		bool Enabled = true;
		std::string Texture, Source, Artifact;
	};
	using UiEffectStack = std::vector<UiEffectPass>;

	WLD_API bool IsUiEffectProperty(std::string_view name);
	WLD_API std::string UiEffectProperty(const std::string& key, std::string_view parameter);
	WLD_API UiEffectPass MakeUiEffect(UiEffectKind kind);
	WLD_API bool ReadUiEffects(const UiNode& node, UiEffectStack& out, std::string* error = nullptr);
	WLD_API bool WriteUiEffects(UiNode& node, const UiEffectStack& effects, std::string* error = nullptr);
	// Return false with a diagnostic and the previous complete stack if available.
	// Resolved radius is in device pixels. The other four scalar values are unscaled.
	WLD_API bool ResolveUiEffects(const UiNodePaintContext& ctx, UiEffectStack& out, std::string* error = nullptr);
	WLD_API bool CookUiEffects(UiDocument& document, const std::filesystem::path& archive,
		std::string* error = nullptr);
}
