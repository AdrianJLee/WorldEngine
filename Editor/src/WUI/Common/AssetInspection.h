#pragma once

#include "WUI/Common/AssetSearchIndex.h"
#include "World/WUI/WuiWidgets.h"
#include <memory>

namespace World::Editor
{
    // Never invoked for hover, thumbnail generation or selection. Each instance
    // belongs to one open inspector and must stop its own playback on destruction.
    class AssetInspection
    {
    public:
        virtual ~AssetInspection() = default;
        virtual void Draw(Wui::WuiContext&, Wui::WuiId, const Wui::WuiRect&, const Wui::WuiTheme&) = 0;
    };
    using InspectionPtr = std::shared_ptr<AssetInspection>;
    InspectionPtr InspectSceneAsset(const AssetSearch::File& file);
    InspectionPtr InspectMediaAsset(const AssetSearch::File& file);
    InspectionPtr InspectImageAsset(const AssetSearch::File& file, const std::string& sprite);
}
