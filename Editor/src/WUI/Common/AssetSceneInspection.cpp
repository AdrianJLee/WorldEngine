#include "WUI/Common/AssetInspection.h"

#include "World/Asset/WAnimationClipIO.h"
#include "World/Core/Application.h"
#include "World/Gameplay/Prefab/ModelInstance.h"
#include "World/Physics/ClothSystem.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/ParticleAsset.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/SceneCamera.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Scene/Systems/CameraSystem.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <unordered_map>
#include <utility>

namespace World::Editor
{
namespace
{
    using Clock = std::chrono::steady_clock;
    using Wui::WuiContext;
    using Wui::WuiId;
    using Wui::WuiRect;
    using Wui::WuiTheme;

    bool Finite(const glm::vec3& point)
    {
        return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
    }

    struct Bounds
    {
        glm::vec3 Min {}, Max {};
        bool Valid = false;

        void Include(const glm::vec3& point)
        {
            if (!Finite(point)) return;
            Min = Valid ? glm::min(Min, point) : point;
            Max = Valid ? glm::max(Max, point) : point;
            Valid = true;
        }
        glm::vec3 Center() const { return (Min + Max) * .5f; }
        float Radius() const { return Valid ? std::max(.001f, .5f * glm::length(Max - Min)) : 1.f; }
    };

    Ref<Scene> NewStage()
    {
        auto stage = CreateRef<Scene>(Application::Get().GetContext());
        ClothSystem::SetAssetPreview(*stage);
        return stage;
    }

    entt::entity NewObject(entt::registry& registry)
    {
        const auto entity = registry.create();
        registry.emplace<TransformComponent>(entity);
        return entity;
    }

#include "AssetSceneInspection_Motion.inl"

    struct PrefabRow
    {
        entt::entity Entity;
        std::string Name;
        size_t Depth;
    };

    template<typename Component>
    void CopyVisual(const entt::registry& source, entt::entity from, entt::registry& target, entt::entity to)
    {
        if (const auto* component = source.try_get<Component>(from))
            target.emplace<Component>(to, *component);
    }

    bool LoadPrefab(Scene& stage, const std::string& path, std::vector<PrefabRow>& rows)
    {
        // Deserialization can include gameplay, audio and VFX references.
        // Only copy authoring transforms and passive visual data into the
        // rendered stage. Neither scene ever enters runtime or editor update.
        const auto document = NewStage();
        SceneSerializer serializer(document);
        if (!serializer.Deserialize(AssetSearch::DiskPath(path).string())) return false;
        const auto& source = std::as_const(*document).GetRegistry();
        const auto* entities = source.storage<entt::entity>();
        if (!entities) return false;
        auto& target = stage.GetRegistry();
        std::unordered_map<entt::entity, entt::entity> copies;
        for (auto from : *entities)
        {
            const auto to = target.create();
            copies.emplace(from, to);
            CopyVisual<TransformComponent>(source, from, target, to);
            CopyVisual<MeshRendererComponent>(source, from, target, to);
            CopyVisual<SkinnedMeshRendererComponent>(source, from, target, to);
            CopyVisual<WhiteboxComponent>(source, from, target, to);
            CopyVisual<SplineComponent>(source, from, target, to);
            CopyVisual<SpriteComponent>(source, from, target, to);
            CopyVisual<CircleRendererComponent>(source, from, target, to);
            CopyVisual<TilemapComponent>(source, from, target, to);
            CopyVisual<DirectionalLightComponent>(source, from, target, to);
            CopyVisual<PointLightComponent>(source, from, target, to);
            CopyVisual<SpotLight3DComponent>(source, from, target, to);
            CopyVisual<AmbientLightComponent>(source, from, target, to);
            CopyVisual<GlobalLight2DComponent>(source, from, target, to);
            CopyVisual<PointLight2DComponent>(source, from, target, to);
        }
        std::function<void(entt::entity, size_t)> append = [&](entt::entity from, size_t depth)
        {
            const auto* tag = source.try_get<TagComponent>(from);
            std::string name = tag ? StringPool::Get().NameOf(tag->Tag) : std::string();
            if (name.empty()) name = "#" + std::to_string(static_cast<uint32_t>(from));
            rows.push_back({ copies.at(from), std::move(name), depth });
            for (auto child : Hierarchy::ChildrenOf(source, from)) append(child, depth + 1);
        };
        for (auto from : *entities)
        {
            const auto* link = source.try_get<HierarchyComponent>(from);
            if (!link || link->Parent == entt::null || !source.valid(link->Parent))
            {
                append(from, 0);
                continue;
            }
            const auto to = copies.at(from);
            if (!Hierarchy::SetParent(target, to, copies.at(link->Parent))) return false;
            target.get<HierarchyComponent>(to).InheritTransform = link->InheritTransform;
        }
        return !rows.empty() && rows.size() == copies.size();
    }

    struct ModelLevel
    {
        std::string Path;
        int Level;
    };

    std::vector<ModelLevel> FindLevels(const std::string& path)
    {
        // Follow MeshLODGenerator's sibling naming convention, including a
        // selection that was itself a generated level. Do not generate LODs.
        std::string base = path.substr(0, path.find_last_of('.'));
        const auto suffix = AssetSearch::Lower(base).rfind("_lod");
        if (suffix != std::string::npos && suffix + 4 < base.size() &&
            base.find_first_not_of("0123456789", suffix + 4) == std::string::npos)
            base.resize(suffix);
        std::vector<ModelLevel> levels;
        for (int level = 0; level <= 8; ++level)
        {
            auto candidate = base + (level ? "_LOD" + std::to_string(level) : "") + ".wmodel";
            if (AssetSearch::Normalize(candidate, true))
                levels.push_back({ std::move(candidate), level });
        }
        return levels;
    }

    class SceneInspection final : public AssetInspection
    {
    public:
        explicit SceneInspection(const AssetSearch::File& file)
            : Path(file.Path), Extension(AssetSearch::Lower(file.Extension))
        {
            Renderer::RegisterDeviceReleaseHook(this, [this] { Release(); });
        }

        ~SceneInspection() override
        {
            Renderer::UnregisterDeviceReleaseHook(this);
            if (View && Renderer::GetDevice()) Renderer::WaitForGpu();
            Release();
        }

        void Draw(WuiContext& ctx, WuiId id, const WuiRect& area, const WuiTheme& theme) override
        {
            if (area.W < theme.ControlHeight || area.H < theme.ControlHeight) return;
            if (!Application::HasInstance() || !Renderer::GetDevice())
            {
                Message(ctx, area, theme, Wui::Tr("asset.preview.noDevice", "Graphics device unavailable"));
                return;
            }
            if (!Attempted)
            {
                Attempted = true;
                try { Ready = Open(); }
                catch (const std::exception&) { Ready = false; }
            }
            if (!Ready)
            {
                Message(ctx, area, theme, Wui::Tr("asset.preview.sceneError", "Cannot load this asset or its dependencies"));
                return;
            }
            id ^= Wui::HashId(Path.c_str());
            WuiRect viewport = area;
            if (area.H >= theme.ControlHeight * 2.f + theme.PadSmall)
            {
                viewport.H -= theme.ControlHeight + theme.PadSmall;
                Controls(ctx, id, {area.X, area.Y + area.H - theme.ControlHeight, area.W, theme.ControlHeight}, theme);
            }
            if (ShowTree && !Rows.empty()) Tree(ctx, id, viewport, theme);
            if (viewport.W < theme.ControlHeight) return;

            Wui::ClipScope clip(ctx, viewport);
            const auto canvas = id ^ Wui::HashId("scene.canvas");
            Interact(ctx, canvas, viewport);
            if (!Texture || LastFrame != ctx.Frame())
            {
                const auto now = Clock::now();
                const float elapsed = LastFrame + 1 == ctx.Frame() && LastTime != Clock::time_point{} ?
                    std::chrono::duration<float>(now - LastTime).count() : 0.f;
                LastTime = now;
                LastFrame = ctx.Frame();
                const float dt = Playing ? std::clamp(elapsed, 0.f, .1f) : 0.f;
                HasImage = Render(viewport, dt, now);
            }
            if (!HasImage)
            {
                Message(ctx, viewport, theme, Wui::Tr("asset.preview.noVisual", "No renderable geometry"));
                return;
            }
            Wui::Image(ctx, viewport, Texture, {0, 1, 1, -1}, theme);
            Wui::DrawFocusRing(ctx, viewport, canvas, theme);
            const auto help = Wui::Tr("asset.preview.orbit", "Drag to rotate, scroll to zoom, double-click to reset");
            Wui::Tooltip(ctx, viewport, help);
            auto& access = Wui::WuiAccessibility::Get();
            if (access.Enabled())
            {
                Wui::WuiAccessNode node;
                node.Id = canvas;
                node.Window = access.CurrentWindow();
                node.Panel = access.CurrentPanel();
                node.Kind = "viewport";
                node.Label = Wui::Tr("asset.preview.scene", "3D asset preview");
                node.Tooltip = help;
                node.Rect = viewport;
                node.Focused = ctx.Focus() == canvas;
                node.Value = Path + " yaw=" + std::to_string(Yaw) + " pitch=" + std::to_string(Pitch) +
                    " zoom=" + std::to_string(Zoom) + " meshes=" + std::to_string(Stage->RenderExtract().Draws.size());
                if (!Levels.empty()) node.Value += " lod=" + std::to_string(Levels[LevelIndex].Level);
                if (!Rows.empty()) node.Value += " entities=" + std::to_string(Rows.size());
                if (Rig) node.Value += " bones=" + std::to_string(Rig->Joints.size());
                if (Effect) node.Value += " particles=" + std::to_string(Effect->Visible);
                if (Timed()) node.Value += " playing=" + std::to_string(Playing) + " seconds=" + std::to_string(Time);
                if (Extension == ".wmat") node.Value += " rim=" + std::to_string(Rim);
                access.Register(node);
            }
        }

    private:
        void Release()
        {
            if (Texture && TextureGeneration == Wui::WuiTextureRegistry::Get().Generation())
                Wui::WuiTextureRegistry::Get().Update(Texture, {});
            Texture = 0;
            if (View) View->Shutdown();
            View.reset();
            if (Stage) Stage->RenderExtract().Clear();
        }

        static void Message(WuiContext& ctx, const WuiRect& area, const WuiTheme& theme, const std::string& text)
        {
            Wui::ClipScope clip(ctx, area);
            Wui::LabelWrapped(ctx, { area.X, area.Y }, text, area.W, theme.TextMuted, theme.FontSizeSmall, theme);
        }

        void Light()
        {
            auto& registry = Stage->GetRegistry();
            if (Key == entt::null)
            {
                if (!registry.view<DirectionalLightComponent>().empty()) return;
                Key = NewObject(registry);
                registry.emplace<DirectionalLightComponent>(Key);
                Fill = NewObject(registry);
                registry.emplace<DirectionalLightComponent>(Fill);
            }
            auto& key = registry.get<DirectionalLightComponent>(Key);
            auto& fill = registry.get<DirectionalLightComponent>(Fill);
            key.Direction = Rim ? glm::vec3(-.7f, -.3f, .65f) : glm::vec3(.45f, -.7f, -.6f);
            key.Color = Rim ? glm::vec3(1.f, .68f, .4f) : glm::vec3(1.f);
            key.Intensity = Rim ? 4.f : 2.2f;
            fill.Direction = Rim ? glm::vec3(.35f, -.4f, -.8f) : glm::vec3(-.6f, -.25f, .8f);
            fill.Color = { .52f, .73f, 1.f };
            fill.Intensity = Rim ? .7f : 1.f;
        }

        bool LoadModel(size_t index)
        {
            auto stage = NewStage();
            if (!Gameplay::InstantiateModelDetailed(Levels[index].Path, *stage).IsValid()) return false;
            Stage = std::move(stage);
            LevelIndex = index;
            Key = Fill = entt::null;
            Light();
            return true;
        }

        bool Open()
        {
            if (!AssetSearch::Normalize(Path, true)) return false;
            if (Extension == ".wmodel")
            {
                Levels = FindLevels(Path);
                const auto selected = std::find_if(Levels.begin(), Levels.end(), [&](const ModelLevel& level)
                    { return AssetSearch::Lower(level.Path) == AssetSearch::Lower(Path); });
                LevelIndex = static_cast<size_t>(selected - Levels.begin());
                if (selected == Levels.end()) Levels.push_back({Path, 0});
                return LoadModel(LevelIndex);
            }
            Stage = NewStage();
            auto& registry = Stage->GetRegistry();
            if (Extension == ".wmat")
            {
                if (!MaterialLibrary::Get().Load(Path)) return false;
                auto& mesh = registry.emplace<MeshRendererComponent>(NewObject(registry));
                mesh.Primitive = MeshRendererComponent::PrimitiveShape::Sphere;
                mesh.Material = AssetRef::FromPath(Path);
            }
            else if (Extension == ".wprefab")
            {
                if (!LoadPrefab(*Stage, Path, Rows)) return false;
                if (registry.view<MeshRendererComponent>().empty() && registry.view<SkinnedMeshRendererComponent>().empty() &&
                    registry.view<WhiteboxComponent>().empty() && registry.view<SplineComponent>().empty())
                    Yaw = Pitch = 0.f;
            }
            else if (Extension == ".wclip" || Extension == ".wskeleton")
            {
                Rig = std::make_unique<RigPreview>();
                if (!Rig->Open(*Stage, Path, Extension == ".wclip")) return false;
            }
            else
            {
                Effect = std::make_unique<EffectPreview>();
                if (!Effect->Open(Path)) return false;
            }
            InitialYaw = Yaw;
            InitialPitch = Pitch;
            Light();
            return true;
        }

        bool Timed() const { return Effect || (Rig && Rig->Clip.Duration > 0.f); }

        void ResetCamera()
        {
            Yaw = InitialYaw;
            Pitch = InitialPitch;
            Zoom = 1.f;
            Selected = entt::null;
        }

        void Interact(WuiContext& ctx, WuiId id, const WuiRect& viewport)
        {
            ctx.RegisterFocusable(id, viewport);
            const auto drag = ctx.RouteDragTarget(id, viewport, "viewport", true, Wui::HashId(Path.c_str()));
            if (drag.Pressed) Previous = drag.PressPosition;
            if ((drag.Held || drag.Released) && !drag.Cancelled)
            {
                const auto position = drag.Released ? drag.ReleasePosition : ctx.Input().MousePos;
                const auto delta = position - Previous;
                Previous = position;
                Yaw -= delta.x * .012f;
                Pitch = std::clamp(Pitch + delta.y * .012f, -1.52f, 1.52f);
            }
            if (drag.DoubleClicked) ResetCamera();
            if (ctx.IsHovered(viewport) && ctx.Input().Wheel != 0.f)
                Zoom = std::clamp(Zoom * std::exp(ctx.Input().Wheel * .14f), .1f, 12.f);
        }

        void Controls(WuiContext& ctx, WuiId id, const WuiRect& bar, const WuiTheme& theme)
        {
            const float gap = theme.PadSmall;
            const float width = std::min(3.f * bar.H, (bar.W - gap) * .5f);
            WuiRect first { bar.X, bar.Y, width, bar.H };
            WuiRect rest { bar.X + width + gap, bar.Y, bar.W - width - gap, bar.H };
            auto button = [&](const char* key, WuiRect rect, const std::string& label,
                              const std::string& help = {}, bool enabled = true, bool active = false)
            {
                return Wui::ButtonEx(ctx, id ^ Wui::HashId(key), rect,
                    Wui::EllipsizeMiddleToWidth(ctx, label, std::max(0.f, rect.W - theme.Pad), theme.FontSizeBody),
                    theme, enabled, active, help.empty() ? label : help);
            };
            if (Timed())
            {
                if (button("play", first, Playing ? Wui::Tr("asset.preview.pause", "Pause") : Wui::Tr("asset.preview.play", "Play")))
                {
                    Playing = !Playing;
                    if (Playing && Rig && Time >= Rig->Clip.Duration) Time = 0.f;
                }
                if (Effect)
                {
                    if (button("restart", {rest.X, rest.Y, width, rest.H}, Wui::Tr("asset.preview.restart", "Restart")))
                    {
                        Time = 0.f;
                        Playing = true;
                        Effect->Restart();
                    }
                    rest.X += width + gap;
                    rest.W -= width + gap;
                }
                else if (rest.W > bar.H)
                {
                    const float before = Time;
                    const float space = rest.W > 6.f * bar.H ? 3.f * bar.H + gap : 0.f;
                    const WuiRect seek {rest.X, rest.Y, rest.W - space, rest.H};
                    Wui::SliderFloat(ctx, id ^ Wui::HashId("seek"), seek, Time, 0.f, Rig->Clip.Duration, theme);
                    Wui::Tooltip(ctx, seek, Wui::Tr("asset.preview.seek", "Scrub the animation in seconds"));
                    if (Time != before) Playing = false;
                    rest.X += seek.W + gap;
                    rest.W = space - gap;
                }
                if (rest.W >= 2.f * bar.H)
                {
                    char time[32];
                    std::snprintf(time, sizeof(time), "%.2f s", Time);
                    Wui::Label(ctx, {rest.X, rest.Y + .5f * (rest.H - theme.FontSizeSmall)},
                        Wui::EllipsizeMiddleToWidth(ctx, time, rest.W, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
                }
                return;
            }
            if (button("reset", first, Wui::Tr("asset.preview.reset", "Reset"))) ResetCamera();
            if (Extension == ".wmat")
            {
                if (button("lighting", rest, Rim ? Wui::Tr("asset.preview.rim", "Rim light") :
                    Wui::Tr("asset.preview.studio", "Studio light"), Wui::Tr("asset.preview.switchLight", "Switch lighting")))
                {
                    Rim = !Rim;
                    Light();
                }
            }
            else if (!Levels.empty())
            {
                if (button("level", rest, "LOD " + std::to_string(Levels[LevelIndex].Level),
                    Wui::Tr("asset.preview.nextLod", "Cycle available levels of detail"), Levels.size() > 1))
                {
                    const size_t next = (LevelIndex + 1) % Levels.size();
                    bool loaded = false;
                    try { loaded = LoadModel(next); }
                    catch (const std::exception&) { loaded = false; }
                    if (!loaded)
                    {
                        Levels.erase(Levels.begin() + next);
                        if (next < LevelIndex) --LevelIndex;
                    }
                }
            }
            else if (!Rows.empty())
            {
                if (button("tree", rest, Wui::Tr("asset.preview.hierarchy", "Hierarchy") + " (" +
                    std::to_string(Rows.size()) + ")", {}, true, ShowTree)) ShowTree = !ShowTree;
            }
            else if (Rig)
                Message(ctx, rest, theme, Wui::Tr("asset.preview.bones", "Bones") + "  " + std::to_string(Rig->Joints.size()));
        }

        void Tree(WuiContext& ctx, WuiId id, WuiRect& viewport, const WuiTheme& theme)
        {
            const float width = viewport.W < 8.f * theme.ControlHeight ? viewport.W : viewport.W * .4f;
            const WuiRect list {viewport.X, viewport.Y, width, viewport.H};
            std::vector<Wui::ListViewItem> items;
            items.reserve(Rows.size());
            for (const auto& row : Rows)
            {
                auto& item = items.emplace_back();
                item.Id = id ^ Wui::HashId(("tree." + std::to_string(static_cast<uint32_t>(row.Entity))).c_str());
                item.Label = std::string(row.Depth * 2, ' ') + (row.Depth ? "└ " : "") + row.Name;
                item.Selected = row.Entity == Selected;
            }
            const auto result = Wui::ListView(ctx, list, items, theme.ControlHeight, Scroll, theme, id ^ Wui::HashId("rows"));
            const int picked = result.Clicked >= 0 ? result.Clicked : result.KeyMoveTo;
            if (picked >= 0 && static_cast<size_t>(picked) < Rows.size())
            {
                Selected = Rows[picked].Entity;
                Zoom = 1.f;
                if (width == viewport.W) ShowTree = false;
            }
            viewport.X += width + theme.PadSmall;
            viewport.W -= width + theme.PadSmall;
        }

        Bounds FrameBounds() const
        {
            if (Effect) return Effect->Envelope;
            const auto& registry = std::as_const(*Stage).GetRegistry();
            auto include = [&](entt::entity entity)
            {
                return Selected == entt::null || Hierarchy::IsAncestorOf(registry, Selected, entity);
            };
            Bounds box;
            for (const auto& draw : Stage->RenderExtract().Draws)
            {
                if (!include(draw.Entity)) continue;
                box.Include(draw.WorldMin);
                box.Include(draw.WorldMax);
            }
            for (const auto& row : Rows)
            {
                if (!include(row.Entity) || !registry.any_of<SpriteComponent, CircleRendererComponent, TilemapComponent>(row.Entity)) continue;
                const auto* transform = registry.try_get<WorldTransformComponent>(row.Entity);
                if (!transform) continue;
                glm::vec2 pivot(.5f);
                if (const auto* sprite = registry.try_get<SpriteComponent>(row.Entity)) pivot = sprite->Pivot;
                for (int i = 0; i < 4; ++i)
                    box.Include(glm::vec3(transform->Matrix * glm::vec4(float(i & 1) - pivot.x, float(i >> 1) - pivot.y, 0, 1)));
            }
            if (!box.Valid && Selected != entt::null)
                if (const auto* transform = registry.try_get<WorldTransformComponent>(Selected))
                {
                    const glm::vec3 point(transform->Matrix[3]);
                    box.Include(point - glm::vec3(.5f));
                    box.Include(point + glm::vec3(.5f));
                }
            return box;
        }

        bool Render(const WuiRect& area, float dt, Clock::time_point now)
        {
            const auto w = static_cast<uint32_t>(std::round(area.W));
            const auto h = static_cast<uint32_t>(std::round(area.H));
            if (!View)
            {
                View = CreateRef<SceneRenderer>();
                View->OnResize(w, h);
                View->Init();
            }
            else if (PendingWidth != w || PendingHeight != h)
                ResizeAt = now + std::chrono::milliseconds(90);
            else if (now >= ResizeAt && (View->GetRequestedWidth() != w || View->GetRequestedHeight() != h))
                View->OnResize(w, h);
            PendingWidth = w;
            PendingHeight = h;
            const glm::quat cameraRotation = glm::angleAxis(Yaw, glm::vec3(0, 1, 0)) *
                glm::angleAxis(-Pitch, glm::vec3(1, 0, 0));
            Time += dt;
            if (Rig && Rig->Clip.Duration > 0.f)
            {
                if (Time >= Rig->Clip.Duration && Playing)
                {
                    if (Rig->Clip.Loop) Time = std::fmod(Time, Rig->Clip.Duration);
                    else { Time = Rig->Clip.Duration; Playing = false; }
                }
                if (!Rig->Update(*Stage, Time)) return false;
            }
            if (Effect)
            {
                Effect->Advance(dt);
                Effect->Present(*Stage, cameraRotation);
                if (!Effect->Asset.Looping && Effect->Asset.Duration > 0.f &&
                    Time >= Effect->Asset.Duration && !Effect->Visible) Playing = false;
            }

            Stage->BeginFrame();
            Stage->EnsureWorldTransforms();
            View->SetDeltaSeconds(0.f);
            View->BeginScene(Stage.get(), {});
            Stage->EnsureRenderExtract(0.f);
            const Bounds box = FrameBounds();
            if (!box.Valid && !Effect)
            {
                View->EndScene();
                return false;
            }
            const float aspect = area.W / area.H;
            constexpr float fieldOfView = 40.f;
            const float halfFov = std::atan(std::tan(glm::radians(fieldOfView * .5f)) * std::min(1.f, aspect));
            const float distance = box.Radius() * 1.08f / (Zoom * std::sin(halfFov));
            const auto eye = box.Center() + cameraRotation * glm::vec3(0, 0, distance);
            const auto transform = glm::translate(glm::mat4(1.f), eye) * glm::mat4_cast(cameraRotation);
            CameraSettings settings;
            settings.m_ProjectionType = CameraSettings::ProjectionType::Perspective;
            settings.m_PerspectiveFOV = fieldOfView;
            settings.m_PerspectiveNearClip = std::max(.0001f, distance * .001f);
            settings.m_PerspectiveFarClip = distance + box.Radius() * 4.f + 1.f;
            View->SubmitScene(Camera(CameraSystem::ComputeProjection(settings, aspect)), transform);
            View->EndScene();
            const auto color = View->GetColorTexture();
            if (!color) return false;
            auto& registry = Wui::WuiTextureRegistry::Get();
            if (!Texture || TextureGeneration != registry.Generation())
            {
                Texture = registry.Register(color);
                TextureGeneration = registry.Generation();
            }
            else registry.Update(Texture, color);
            return Texture != 0;
        }

        std::string Path, Extension;
        Ref<Scene> Stage;
        Ref<SceneRenderer> View;
        std::unique_ptr<RigPreview> Rig;
        std::unique_ptr<EffectPreview> Effect;
        std::vector<ModelLevel> Levels;
        std::vector<PrefabRow> Rows;
        size_t LevelIndex = 0;
        entt::entity Key = entt::null, Fill = entt::null, Selected = entt::null;
        float Yaw = .45f, Pitch = .22f, Zoom = 1.f, InitialYaw = Yaw, InitialPitch = Pitch;
        float Time = 0.f, Scroll = 0.f;
        glm::vec2 Previous {};
        bool Attempted = false, Ready = false, HasImage = false, Playing = true, ShowTree = false, Rim = false;
        uint64_t Texture = 0, LastFrame = 0;
        uint32_t TextureGeneration = 0, PendingWidth = 0, PendingHeight = 0;
        Clock::time_point LastTime {}, ResizeAt {};
    };
}

InspectionPtr InspectSceneAsset(const AssetSearch::File& file)
{
    const auto ext = AssetSearch::Lower(file.Extension);
    if (ext != ".wmodel" && ext != ".wmat" && ext != ".wprefab" && ext != ".wclip" &&
        ext != ".wskeleton" && ext != ".wvfx" && ext != ".wparticle") return {};
    return std::make_shared<SceneInspection>(file);
}
}
