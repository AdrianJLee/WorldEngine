#include "WUI/Common/AssetInspection.h"

#include "World/Core/Thread/JobSystem.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Texture/TextureData.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Script/Tooling/LuauHighlighter.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiResponsive.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>

namespace World::Editor
{
    namespace
    {
        using namespace Wui;

        constexpr const char* ImageSuffixes = ".wtex|.png|.jpg|.jpeg|.tga|.bmp";

        void PreviewLabel(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme,
            const std::string& text, bool error = false)
        {
            if (area.W <= 0 || area.H <= 0) return;
            WuiAccessNode node;
            node.Id = id;
            node.Kind = "label";
            node.Label = text;
            node.Rect = area;
            node.Interactive = false;
            WuiAccessibility::Get().Register(node);
            ClipScope clip(ctx, area);
            if (error)
                LabelWrapped(ctx, {area.X, area.Y}, text, area.W, theme.Warning, theme.FontSizeBody, theme);
            else
            {
                const auto shown = EllipsizeMiddleToWidth(ctx, text, area.W, theme.FontSizeSmall);
                Label(ctx, {area.X, area.Y + theme.PadSmall}, shown, theme.Text, theme.FontSizeSmall);
                if (shown != text) Tooltip(ctx, area, text);
            }
        }

        class SourceInspection final : public AssetInspection
        {
        public:
            explicit SourceInspection(const AssetSearch::File& file)
            {
                auto path = file.Path;
                if (!AssetSearch::Normalize(path, true)) return;
                std::ifstream stream(AssetSearch::DiskPath(path), std::ios::binary | std::ios::ate);
                const auto size = static_cast<std::streamoff>(stream.tellg());
                // The read-only editor keeps line starts, search and highlighting data as well.
                if (size < 0 || size > 8 * 1024 * 1024) return;
                std::string source(static_cast<size_t>(size), '\0');
                if (!stream.seekg(0).read(source.data(), size) || source.find('\0') != std::string::npos) return;
                if (source.compare(0, 3, "\xef\xbb\xbf") == 0) source.erase(0, 3);
                buffer.SetText(std::move(source));
                identity = HashId((path + "#" + std::to_string(file.Stamp)).c_str());
                luau = AssetSearch::Matches(path, ".lua|.luau");
                if (luau) cache.Update(buffer);
                ready = true;
            }

            void Draw(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme) override
            {
                if (!ready)
                    return PreviewLabel(ctx, id, area, theme, Tr("asset.preview.source_error",
                        "Cannot read this text file. Preview supports text up to 8 MiB."), true);
                const auto title = Tr("asset.preview.source", "Read-only source");
                PreviewLabel(ctx, id, {area.X, area.Y, area.W, theme.ControlHeight}, theme, title);
                WuiCodeEditorOptions options;
                options.ReadOnly = true;
                options.FontSize = theme.FontSizeSmall;
                options.LineHeight = theme.ControlHeight - theme.PadSmall;
                options.GetClipboard = ctx.GetClipboard;
                options.SetClipboard = ctx.SetClipboard;
                options.CompletionIdPrefix = title;
                if (luau)
                    options.Highlight = [this](std::string_view line, std::vector<WuiCodeToken>& tokens)
                    {
                        if (const auto* found = cache.Find(line)) tokens = *found;
                        else tokens.clear();
                    };
                CodeEditor(ctx, id ^ identity, {area.X, area.Y + theme.ControlHeight, area.W,
                    area.H - theme.ControlHeight}, buffer, options);
            }

        private:
            WuiTextBuffer buffer;
            LuauHighlightCache cache;
            WuiId identity = 0;
            bool ready = false, luau = false;
        };

        class LayoutInspection final : public AssetInspection
        {
        public:
            explicit LayoutInspection(std::string path)
            {
                // LoadFile reads .ui.luau through UiLuauDocument's literal-table parser.
                // No runtime UI page, input dispatch, binding evaluation or VM is created.
                UI::UiDocument doc;
                if (AssetSearch::Normalize(path, true) &&
                    UI::UiDocumentIO::LoadFile(AssetSearch::DiskPath(path), doc, &error))
                    ready = screen.Build(doc, &error);
            }

            void Draw(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme) override
            {
                const auto& doc = screen.Document();
                const auto size = doc.Design.Resolution;
                const float h = theme.ControlHeight;
                if (!ready || !std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0 || size.y <= 0)
                    return Failure(ctx, id, area, theme);
                if (area.H <= h || area.W <= 0) return;
                const float scale = std::min(area.W / size.x, (area.H - h) / size.y);
                auto viewport = UI::ComputeUiViewport(doc, UI::UiSurface {size, 1.0f, 1.0f, scale});
                viewport.PhysicalOrigin = {area.X + (area.W - viewport.PhysicalSize.x) * 0.5f,
                    area.Y + (area.H - h - viewport.PhysicalSize.y) * 0.5f};
                if (!screen.Layout(viewport)) return Failure(ctx, id, area, theme);

                const WuiRect box {viewport.PhysicalOrigin.x, viewport.PhysicalOrigin.y,
                    viewport.PhysicalSize.x, viewport.PhysicalSize.y};
                BarSurface(ctx, box, theme.ContentBg, theme.Border);
                UI::UiPaintOptions options;
                options.InteractivePage = false;
                options.RegisterAccessibility = false;
                options.ReducedMotion = true;
                UI::UiPaintResult paint;
                {
                    ClipScope clip(ctx, box);
                    paint = UI::UiPainter::Paint(ctx, screen, options);
                }
                std::string caption = Tr("asset.preview.layout", "Layout only · Scripts disabled");
                if (!paint.Ok()) caption += " · " + paint.Errors.front().Message;
                else if (!screen.ThemeDiagnostic().empty()) caption += " · " + screen.ThemeDiagnostic();
                else if (!paint.Warnings.empty()) caption += " · " + paint.Warnings.front().Message;
                PreviewLabel(ctx, id, {area.X, area.Y + area.H - h, area.W, h}, theme, caption);
            }

        private:
            void Failure(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme) const
            {
                PreviewLabel(ctx, id, area, theme, Tr("asset.preview.layout_error",
                    "Cannot preview this layout.") + " " + error, true);
            }

            UI::UiScreen screen;
            std::string error;
            bool ready = false;
        };

        struct ImageData
        {
            std::filesystem::path Path;
            bool Container = false;
            std::atomic<bool> Ready {false}, Cancelled {false};
            TextureData Source;

            void Decode()
            {
                // Read exactly the chosen file. The material loader may substitute a
                // sibling .wtex or its 1x1 fallback when a raw source is damaged.
                std::ifstream stream(Path, std::ios::binary | std::ios::ate);
                const auto size = static_cast<std::streamoff>(stream.tellg());
                if (size <= 0 || size > std::numeric_limits<int>::max() || Cancelled.load()) return;
                std::vector<uint8_t> bytes(static_cast<size_t>(size));
                if (!stream.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return;
                if (Container)
                {
                    TextureAssetFile asset;
                    std::string error;
                    if (!ParseTextureAssetBytes(bytes, asset, error) || asset.Payload.empty()) return;
                    bytes = std::move(asset.Payload);
                }
                if (!Cancelled.load()) Source = LoadTextureDataFromMemory(bytes, false);
            }
        };

        class ImageInspection final : public AssetInspection
        {
        public:
            ImageInspection(const AssetSearch::File& file, const std::string& sprite)
            {
                auto path = file.Path;
                if (!AssetSearch::Normalize(path, true)) return;
                atlas = AssetSearch::Matches(path, ".watlas");
                if (atlas)
                {
                    if (file.Width <= 0 || file.Height <= 0 || file.Slices.empty()) return;
                    atlasSize = {file.Width, file.Height};
                    slices = file.Slices;
                    if (!sprite.empty())
                    {
                        const auto it = std::find_if(slices.begin(), slices.end(),
                            [&](const auto& part) { return part.Name == sprite; });
                        if (it == slices.end()) return;
                        selected = &*it;
                    }
                    path = file.Texture;
                    if (!AssetSearch::Normalize(path, true) || !AssetSearch::Matches(path, ImageSuffixes)) return;
                }
                data = std::make_shared<ImageData>();
                data->Path = AssetSearch::DiskPath(path);
                data->Container = AssetSearch::Matches(path, ".wtex");
                // Only a disk path and CPU bytes cross the job boundary. A closed
                // preview can never publish textures or modify another inspection.
                JobDecl job;
                job.Emplace(data);
                job.Entry = [](void* payload)
                {
                    auto& image = **static_cast<std::shared_ptr<ImageData>*>(payload);
                    try { image.Decode(); }
                    catch (const std::exception&) { image.Source.Valid = false; }
                    image.Ready.store(true);
                };
                JobSystem::Kick(std::move(job), JobPriority::Low);
            }

            ~ImageInspection() override
            {
                if (data) data->Cancelled.store(true);
                if (textureId) ReplaceTexture(nullptr);
            }

            void Draw(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme) override
            {
                if (data && !data->Ready.load())
                    return PreviewLabel(ctx, id, area, theme, Tr("asset.preview.loading", "Loading preview..."));
                if (!data || !data->Source.Valid || data->Source.Pixels.empty())
                    return PreviewLabel(ctx, id, area, theme, atlas ?
                        Tr("asset.preview.atlas_error", "Cannot read the atlas, sprite or source image.") :
                        Tr("asset.preview.image_error", "Cannot decode this image."), true);

                const auto& image = data->Source;
                const float h = theme.ControlHeight, gap = theme.PadSmall;
                const float zoomWidth = 2 * h + 3 * gap + 2 * 48.0f;
                const bool compact = area.W < zoomWidth + gap + 240.0f;
                const float top = area.Y + (compact ? 2 : 1) * (h + gap);
                const float footer = area.Y + area.H - h * (atlas ? 2 : 1);
                const WuiRect canvas {area.X, top, area.W, footer - top - gap};
                if (canvas.W <= 0 || canvas.H <= 0) return;
                ClipScope clip(ctx, area);
                const float channelsWidth = compact ? area.W : area.W - zoomWidth - gap;
                const WuiRect channels {area.X, area.Y, channelsWidth, h};
                Segmented(ctx, id ^ HashId("image.channels"), channels, {"RGBA", "R", "G", "B", "A"}, channel, theme);
                Tooltip(ctx, channels, Tr("asset.preview.channels", "View the original image or one channel in grayscale."));
                if (!Upload())
                    return PreviewLabel(ctx, id, canvas, theme,
                        Tr("asset.preview.upload_error", "Cannot display this texture on the current device."), true);

                const glm::vec2 source {image.Width, image.Height};
                const float fit = std::min(canvas.W / source.x, canvas.H / source.y);
                const WuiRect controls {compact ? area.X : area.X + channelsWidth + gap,
                    compact ? area.Y + h + gap : area.Y, std::min(area.W, zoomWidth), h};
                const WuiRect rect = Navigate(ctx, id, theme, controls, canvas, source, fit);
                const auto& mouse = ctx.Input().MousePos;
                const bool over = ctx.IsHovered(canvas) && rect.Contains(mouse);
                {
                    ClipScope crop(ctx, canvas);
                    BarSurface(ctx, canvas, theme.ContentBg, theme.Border);
                    // A neutral tint preserves actual channel intensities in either theme.
                    Icon(ctx, rect, textureId, {0, 0, 1, 1}, WuiColor {}, theme);
                    if (atlas) Outlines(ctx, rect, canvas, theme, over);
                }

                char summary[160];
                std::snprintf(summary, sizeof(summary), "%u × %u px  ·  %.1f%%", image.Width, image.Height,
                    100.0f * rect.W / source.x);
                std::string info = summary;
                if (over)
                {
                    const auto x = std::min(image.Width - 1, static_cast<uint32_t>((mouse.x - rect.X) / rect.W * source.x));
                    const auto y = std::min(image.Height - 1, static_cast<uint32_t>((mouse.y - rect.Y) / rect.H * source.y));
                    const auto* p = image.Pixels.data() + (static_cast<size_t>(y) * image.Width + x) * 4;
                    std::snprintf(summary, sizeof(summary), "  ·  (%u, %u)  RGBA %d, %d, %d, %d",
                        x, y, p[0], p[1], p[2], p[3]);
                    info += summary;
                }
                else info += "  ·  " + Tr("asset.preview.navigate", "Scroll to zoom, drag to pan");
                PreviewLabel(ctx, id ^ HashId("image.info"), {area.X, footer, area.W, h}, theme, info);
                if (atlas)
                {
                    const auto* part = selected ? selected : hovered;
                    auto detail = TrFormat("asset.preview.sprites", "Sprites: {count}",
                        {{"count", std::to_string(slices.size())}});
                    if (part)
                    {
                        std::snprintf(summary, sizeof(summary), "  ·  (%g, %g)  %g × %g px",
                            part->X, part->Y, part->W, part->H);
                        detail += "  ·  " + part->Name + summary;
                    }
                    PreviewLabel(ctx, id ^ HashId("image.sprite"), {area.X, footer + h, area.W, h}, theme, detail);
                }
            }

        private:
            void ReplaceTexture(const Rhi::Handle<Rhi::Texture>& next)
            {
                auto& registry = WuiTextureRegistry::Get();
                if (textureId && generation == registry.Generation())
                {
                    auto old = registry.Resolve(textureId);
                    registry.Update(textureId, next);
                    if (old) Renderer::QueueRelease([old]() {});
                }
                else
                {
                    generation = registry.Generation();
                    textureId = registry.Register(next);
                }
            }

            bool Upload()
            {
                if (textureId && generation == WuiTextureRegistry::Get().Generation() && uploaded == channel)
                    return true;
                const auto device = Renderer::GetDevice();
                const auto& image = data->Source;
                if (!device || std::max(image.Width, image.Height) > device->GetCapabilities().MaxTextureSize)
                    return false;
                Rhi::TextureDesc desc;
                desc.Type = Rhi::TextureType::Texture2D;
                desc.Format = Rhi::Format::R8G8B8A8_UNORM;
                desc.Extent = {image.Width, image.Height, 1};
                desc.MipLevels = 1;
                desc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
                desc.DebugName = "AssetInspection.Image";
                auto texture = device->CreateTexture(desc);
                if (!texture) return false;
                const auto& rgba = image.Pixels;
                if (channel == 0) texture->SetData(rgba.data(), rgba.size());
                else
                {
                    std::vector<uint8_t> pixels(rgba.size());
                    for (size_t i = 0; i < rgba.size(); i += 4)
                    {
                        pixels[i] = pixels[i+1] = pixels[i+2] = rgba[i + channel - 1];
                        pixels[i+3] = 255;
                    }
                    texture->SetData(pixels.data(), pixels.size());
                }
                ReplaceTexture(texture);
                uploaded = channel;
                return textureId != 0;
            }

            WuiRect Navigate(WuiContext& ctx, WuiId id, const WuiTheme& theme, const WuiRect& tools,
                const WuiRect& canvas, glm::vec2 source, float fit)
            {
                const float gap = theme.PadSmall;
                const auto& mouse = ctx.Input().MousePos;
                const glm::vec2 center {canvas.X + canvas.W * 0.5f, canvas.Y + canvas.H * 0.5f};
                const float minimum = std::min(fit, 1.0f), maximum = std::max(fit * 8.0f, 32.0f);
                const auto zoom = [&](float factor, glm::vec2 pivot)
                {
                    const float scale = scaleOverride > 0 ? scaleOverride : fit;
                    scaleOverride = std::clamp(scale * factor, minimum, maximum);
                    pan += (pivot - center - pan) * (1.0f - scaleOverride / scale);
                };
                const float step = std::min(tools.H, (tools.W - 3 * gap) * 0.25f);
                const float button = (tools.W - step * 2 - gap * 3) * 0.5f;
                const float x = tools.X, y = tools.Y, h = tools.H;
                const float scale = scaleOverride > 0 ? scaleOverride : fit;
                if (ButtonEx(ctx, id ^ HashId("image.minus"), {x, y, step, h}, "-", theme,
                    scale > minimum, false, Tr("asset.preview.zoom_out", "Zoom out"))) zoom(0.5f, center);
                if (ButtonEx(ctx, id ^ HashId("image.plus"), {x + step + gap, y, step, h}, "+", theme,
                    scale < maximum, false, Tr("asset.preview.zoom_in", "Zoom in"))) zoom(2.0f, center);
                if (ButtonEx(ctx, id ^ HashId("image.actual"), {x + (step + gap) * 2, y, button, h},
                    "1:1", theme, true, scale == 1.0f, Tr("asset.preview.actual", "Actual size")))
                {
                    scaleOverride = 1.0f;
                    pan = {};
                }
                if (ButtonEx(ctx, id ^ HashId("image.fit"), {x + tools.W - button, y, button, h},
                    Tr("asset.preview.fit", "Fit"), theme, true, scaleOverride == 0.0f))
                {
                    scaleOverride = 0.0f;
                    pan = {};
                }
                if (ctx.IsHovered(canvas) && ctx.Input().Wheel != 0.0f)
                    zoom(std::pow(1.25f, std::clamp(ctx.Input().Wheel, -8.0f, 8.0f)), mouse);
                const auto drag = ctx.RouteDragTarget(id ^ HashId("image.pan"), canvas, "image-pan");
                if (drag.Pressed) dragOrigin = pan;
                if (!drag.Cancelled && (drag.Held || drag.Released))
                    pan = dragOrigin + (drag.Released ? drag.ReleasePosition : mouse) - drag.PressPosition;

                const auto size = source * (scaleOverride > 0 ? scaleOverride : fit);
                const auto limit = glm::max((size - glm::vec2(canvas.W, canvas.H)) * 0.5f, glm::vec2(0));
                pan = glm::clamp(pan, -limit, limit);
                const auto origin = center + pan - size * 0.5f;
                return {origin.x, origin.y, size.x, size.y};
            }

            void Outlines(WuiContext& ctx, const WuiRect& rect, const WuiRect& canvas,
                const WuiTheme& theme, bool over)
            {
                const float sx = rect.W / atlasSize.x, sy = rect.H / atlasSize.y;
                const auto bounds = [&](const AssetSearch::Slice& part)
                {
                    return WuiRect {rect.X + part.X * sx, rect.Y + part.Y * sy, part.W * sx, part.H * sy};
                };
                hovered = nullptr;
                for (const auto& part : slices)
                {
                    const auto box = bounds(part);
                    const auto visible = IntersectRect(box, canvas);
                    if (visible.W <= 0 || visible.H <= 0) continue;
                    if (over && box.Contains(ctx.Input().MousePos)) hovered = &part;
                    if (&part != selected && box.W >= 2 && box.H >= 2)
                        HighlightOutline(ctx, box, theme.TextMuted, 0.0f, 1.0f);
                }
                // Keep the requested candidate pinned. Pointer inspection never
                // changes which sprite the picker's Use action will commit.
                if (hovered && hovered != selected)
                    HighlightOutline(ctx, bounds(*hovered), theme.Warning, 0.0f, 2.0f);
                if (selected)
                {
                    HighlightOutline(ctx, bounds(*selected), theme.WindowBg, 0.0f, 4.0f);
                    HighlightOutline(ctx, bounds(*selected), theme.Accent, 0.0f, 2.0f);
                }
            }

            std::shared_ptr<ImageData> data;
            std::vector<AssetSearch::Slice> slices;
            const AssetSearch::Slice* selected = nullptr;
            const AssetSearch::Slice* hovered = nullptr;
            glm::vec2 atlasSize {}, pan {}, dragOrigin {};
            float scaleOverride = 0;
            int channel = 0, uploaded = -1;
            uint64_t textureId = 0;
            uint32_t generation = 0;
            bool atlas = false;
        };
    }

    InspectionPtr InspectImageAsset(const AssetSearch::File& file, const std::string& sprite)
    {
        if (AssetSearch::Matches(file.Path, ImageSuffixes) || AssetSearch::Matches(file.Path, ".watlas"))
            return std::make_shared<ImageInspection>(file, sprite);
        if (AssetSearch::Matches(file.Path, ".wui|.ui.luau"))
            return std::make_shared<LayoutInspection>(file.Path);
        if (AssetSearch::Matches(file.Path, ".luau|.lua|.slang|.hlsl|.glsl|.txt|.json|.yaml|.yml"))
            return std::make_shared<SourceInspection>(file);
        return nullptr;
    }
}
