#pragma once

#include "World/WUI/WuiContext.h"
#include <functional>
#include <string>

namespace World {
class PanelHost;
namespace Editor {
// Logical paths are relative to the project, or engine/ for engine content.
// The caller owns the data and applies any change through its normal undo path.
struct AssetFieldOptions {
    std::string Extensions; // Pipe separated suffixes, including the dot, e.g. ".wtex|.png".
    bool AllowClear = true;
    bool AllowEngine = true;
    bool Enabled = true;
    std::string* Sprite = nullptr; // For a paired .watlas and sprite, or empty for a plain texture.
    std::string BoundAtlas; // Nonempty for a sprite-only field; value is the sprite name.
    std::string Owner; // Stable target identity in addition to the current edit binding.
    std::string Tooltip;
    std::function<bool(const std::string&)> AcceptPath; // Optional, pure additional filter.
    std::vector<std::string> LocalValues;
    std::string EmptyLabel;
    std::function<bool(const std::string&)> ValidateCommit;
};
inline Wui::WuiId AssetFieldPopupId(Wui::WuiId id) { return id ^ Wui::HashId("asset.field.popup"); }
std::string AssetExtensionsForType(const std::string& type);
void FinishAssetFields(Wui::WuiContext& ctx);
bool AssetReferenceField(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
    const std::string& label, std::string& value, const AssetFieldOptions& options, PanelHost& host);
}
}
