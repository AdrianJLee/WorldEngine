// Private to AssetSceneInspection.cpp. These samplers never publish an entity
// ID to a runtime animation system or to the process-wide particle registry.
struct RigPreview
{
    Asset::WSkeletonData Skeleton;
    Asset::WAnimationClipData Clip;
    std::vector<JointTransform> Pose;
    std::vector<glm::mat4> World;
    std::vector<size_t> Order;
    std::vector<entt::entity> Joints, Links;
    float Thickness = 0.f;

    bool Open(Scene& stage, std::string path, bool animated)
    {
        if (animated)
        {
            if (!Asset::WAnimationClipIO::ReadFile(path, Clip) ||
                !std::isfinite(Clip.Duration) || Clip.Duration <= 0.f)
                return false;
            path = Clip.SkeletonPath;
            if (!AssetSearch::Normalize(path, true) || !AssetSearch::Matches(path, ".wskeleton"))
                return false;
        }
        if (!Asset::WSkeletonIO::ReadFile(path, Skeleton) || Skeleton.Bones.empty())
            return false;

        // Asset order is not necessarily parent first. Refuse malformed rigs
        // instead of chasing a cycle or sampling unrelated channel indices.
        const size_t count = Skeleton.Bones.size();
        std::vector<bool> resolved(count);
        World.resize(count);
        bool matched = false;
        for (const auto& bone : Skeleton.Bones)
        {
            Pose.push_back(bone.BindPoseLocal);
            matched |= Clip.FindChannel(bone.Name) || Clip.FindChannel(bone.NameStr);
        }
        if (animated && !matched && !Clip.HasRootMotion) return false;
        while (Order.size() < count)
        {
            const auto before = Order.size();
            for (size_t i = 0; i < count; ++i)
            {
                const int parent = Skeleton.Bones[i].ParentIndex;
                if (resolved[i] || (parent >= 0 && (size_t(parent) >= count || !resolved[parent]))) continue;
                resolved[i] = true;
                Order.push_back(i);
            }
            if (Order.size() == before) return false;
        }
        auto& registry = stage.GetRegistry();
        for (const auto& bone : Skeleton.Bones)
        {
            const auto joint = NewObject(registry);
            auto& mesh = registry.emplace<MeshRendererComponent>(joint);
            mesh.Primitive = MeshRendererComponent::PrimitiveShape::Sphere;
            mesh.Color = bone.ParentIndex < 0 ? glm::vec4(1.f, .38f, .08f, 1.f) :
                glm::vec4(.12f, .67f, 1.f, 1.f);
            Joints.push_back(joint);
            entt::entity link = entt::null;
            if (bone.ParentIndex >= 0)
            {
                link = NewObject(registry);
                registry.emplace<MeshRendererComponent>(link).Color = { .67f, .81f, .95f, 1.f };
            }
            Links.push_back(link);
        }
        return Update(stage, 0.f);
    }

    bool Update(Scene& stage, float seconds)
    {
        glm::vec3 translation(0.f);
        glm::quat rotation(1.f, 0.f, 0.f, 0.f);
        // With no separate motion track the sampler returns joint zero as
        // the root output. That transform is already present in the pose.
        if (Clip.Duration > 0.f && !Asset::WAnimationClipIO::SampleAnimationClip(
                Clip, seconds, false, Skeleton, Pose, Clip.RootTranslation.empty() ? nullptr : &translation,
                Clip.RootRotation.empty() ? nullptr : &rotation))
            return false;
        const auto root = glm::translate(glm::mat4(1.f), translation) * glm::mat4_cast(rotation);
        Bounds extent;
        for (size_t i : Order)
        {
            const int parent = Skeleton.Bones[i].ParentIndex;
            World[i] = (parent < 0 ? root : World[parent]) * Pose[i].ToMatrix();
            const glm::vec3 position(World[i][3]);
            if (!Finite(position)) return false;
            extent.Include(position);
        }
        if (Thickness == 0.f) Thickness = std::max(.0001f, extent.Radius() * .014f);
        auto& registry = stage.GetRegistry();
        for (size_t i : Order)
        {
            const glm::vec3 end(World[i][3]);
            registry.get<TransformComponent>(Joints[i]).SetTransform(end,
                glm::quat(1.f, 0.f, 0.f, 0.f), glm::vec3(Thickness));
            if (Links[i] == entt::null) continue;
            const glm::vec3 start(World[static_cast<size_t>(Skeleton.Bones[i].ParentIndex)][3]);
            const float length = glm::distance(start, end);
            const glm::quat direction = length > 1e-6f ?
                glm::quat(glm::vec3(0, 1, 0), (end - start) / length) : glm::quat(1, 0, 0, 0);
            registry.get<TransformComponent>(Links[i]).SetTransform((start + end) * .5f,
                direction, glm::vec3(Thickness, std::max(Thickness, length), Thickness));
        }
        return true;
    }
};

struct EffectPreview
{
    struct Layer
    {
        std::unique_ptr<ParticlePool> Pool;
        ParticleEmitterConfig Config;
    };
    ParticleAsset Asset;
    std::vector<Layer> Layers;
    std::vector<entt::entity> Sprites;
    Bounds Envelope;
    size_t Visible = 0;
    float Warmup = 0.f;

    bool Open(const std::string& path)
    {
        if (!ParticleAssetSerializer::Deserialize(AssetSearch::DiskPath(path).string(), Asset))
            return false;
        if (!std::isfinite(Asset.WarmupTime) || !std::isfinite(Asset.Duration)) return false;
        for (const auto& source : Asset.Emitters)
        {
            if (!source.Enabled || !source.MaxParticles) continue;
            // Same authoring limits as the VFX module and warmup controls.
            if (source.MaxParticles > 100000u) return false;
            auto& layer = Layers.emplace_back();
            layer.Pool = std::make_unique<ParticlePool>(source.MaxParticles);
            auto& pool = *layer.Pool;
            pool.SetSeed(Asset.Seed + static_cast<uint32_t>(Layers.size() - 1) * 101u);
            ParticleSystem::ConfigurePoolFromEmitter(&pool, source, Asset);
            // Keep authored plane collision, but never query the live physics
            // scene or retain collision events for gameplay consumers.
            auto& collision = pool.GetCollisionSettings();
            if (collision.Mode == ParticleCollisionMode::WorldRaycast) collision.Mode = ParticleCollisionMode::None;
            collision.EnableEvents = false;
            auto& c = layer.Config;
            c.MaxParticles = source.MaxParticles;
            c.Lifetime = source.Lifetime;
            c.Speed = source.Speed;
            c.SpeedVariance = source.SpeedVariance;
            c.ColorStart = PackColor(source.ColorStart);
            c.ColorEnd = PackColor(source.ColorEnd);
            c.SizeStart = source.SizeStart;
            c.SizeEnd = source.SizeEnd;
            c.Gravity = source.Gravity;
            c.EmitterType = source.EmitterType;
            c.RenderMode = source.FacingMode;
            c.BlendMode = source.Material.BlendMode;
            c.LockToXYPlane = source.LockToXY;
            c.Looping = Asset.Looping && source.EmitterLooping;
            c.EmitterDuration = source.EmitterDuration;
            c.Duration = Asset.Duration;
            c.EmissionRate = source.EmissionMode == VfxEmissionMode::Continuous ? source.EmissionRate : 0.f;
            if (source.EmissionMode == VfxEmissionMode::Single && source.Bursts.empty())
                pool.AddBurst(0.f, source.SingleCount);
            for (const auto& module : source.Modules)
            {
                if (!module.Enabled) continue;
                if (module.Id == "mod.emitter.spawn_rate" && source.EmissionMode == VfxEmissionMode::Continuous)
                    c.EmissionRate = module.GetFloat("SpawnRate", c.EmissionRate);
                else if (module.Id == "mod.emitter.spawn_burst" && pool.GetBursts().empty())
                    pool.AddBurst(0.f, static_cast<uint32_t>(std::clamp(module.GetFloat("SpawnCount", 1.f),
                        0.f, static_cast<float>(c.MaxParticles))));
                else if (module.Id == "mod.spawn.init_particle")
                {
                    c.Lifetime = module.GetFloat("Lifetime", c.Lifetime);
                    c.SizeStart = module.GetFloat("SizeStart", c.SizeStart);
                    c.SizeEnd = module.GetFloat("SizeEnd", c.SizeEnd);
                    c.ColorStart = PackColor(module.GetVec4("ColorStart", source.ColorStart));
                    c.ColorEnd = PackColor(module.GetVec4("ColorEnd", source.ColorEnd));
                }
                else if (module.Id == "mod.spawn.cone")
                {
                    c.Speed = module.GetFloat("InitialSpeed", c.Speed);
                    c.SpeedVariance = module.GetFloat("SpeedVariance", c.SpeedVariance);
                }
                else if (module.Id == "mod.spawn.sphere") c.Speed = module.GetFloat("OutwardSpeed", c.Speed);
                else if (module.Id == "mod.spawn.point" || module.Id == "mod.spawn.box")
                    c.Speed = module.GetFloat("Speed", c.Speed);
                else if (module.Id == "mod.update.gravity") c.Gravity = glm::vec3(module.GetVec4("Gravity", glm::vec4(c.Gravity, 0)));
            }
        }
        if (Layers.empty()) return false;
        Restart();
        return true;
    }

    void Restart()
    {
        Envelope = {};
        for (auto& layer : Layers) layer.Pool->Reset();
        Warmup = std::clamp(Asset.WarmupTime, 0.f, 60.f);
        Advance(1.f / 60.f);
    }

    void Advance(float dt)
    {
        constexpr float step = 1.f / 60.f;
        // Spread a long authored preroll over frames so the picker can still close.
        if (dt > 0.f && Warmup > 0.f)
        {
            const float preroll = std::min(Warmup, .25f);
            Warmup -= preroll;
            dt += preroll;
        }
        while (dt > 0.f)
        {
            const float delta = std::min(dt, step);
            for (auto& layer : Layers) layer.Pool->Update(delta, layer.Config, glm::vec3(0.f));
            dt -= delta;
        }
    }

    // The runtime VfxComponent renderer resolves pools by a process-wide
    // numeric entity key. Submit private textured billboards instead, including
    // the authored flipbook frame, without ever registering that key.
    void Present(Scene& stage, const glm::quat& camera)
    {
        auto& registry = stage.GetRegistry();
        Visible = 0;
        auto submit = [&](const ParticlePool& pool, ParticleRenderMode facing)
        {
            const auto& material = pool.GetMaterialSettings();
            const auto texture = AssetRef::FromPath(material.TexturePath);
            for (const auto& p : pool.GetParticles())
            {
                if (!p.Active || !Finite(p.Position) || !std::isfinite(p.Size.x) || !std::isfinite(p.Size.y)) continue;
                if (Visible == Sprites.size()) Sprites.push_back(NewObject(registry));
                const auto entity = Sprites[Visible++];
                auto& sprite = registry.get_or_emplace<SpriteComponent>(entity);
                sprite.Color = p.Color;
                if (material.BlendMode == ParticleBlendMode::Opaque) sprite.Color.a = 1.f;
                sprite.Texture = texture;
                sprite.SortingLayer = material.SortingLayer;
                sprite.SubTextureName = {};
                if (material.SubUVTilesX > 1 || material.SubUVTilesY > 1)
                    sprite.SubTextureName = StringPool::Get().InternName("__grid:" +
                        std::to_string(material.SubUVTilesX) + ":" + std::to_string(material.SubUVTilesY) +
                        ":" + std::to_string(p.SubUVFrameIndex));
                glm::quat basis = camera;
                glm::vec3 scale(p.Size, 1.f);
                if (facing == ParticleRenderMode::HorizontalQuad)
                    basis = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1, 0, 0));
                else if (facing == ParticleRenderMode::Quad2D)
                    basis = glm::quat(1.f, 0.f, 0.f, 0.f);
                else if (facing == ParticleRenderMode::StretchedVelocity)
                {
                    const auto velocity = glm::inverse(camera) * p.Velocity;
                    if (glm::length(glm::vec2(velocity)) > 1e-5f)
                        basis *= glm::angleAxis(std::atan2(-velocity.x, velocity.y), glm::vec3(0, 0, 1));
                    scale.y = std::max({ scale.y, scale.x * 2.5f, glm::length(p.Velocity) * .12f });
                }
                if (facing != ParticleRenderMode::StretchedVelocity)
                    basis *= glm::angleAxis(p.Rotation, glm::vec3(0, 0, 1));
                registry.get<TransformComponent>(entity).SetTransform(p.Position, basis, scale);
                const glm::vec3 radius(.5f * glm::length(glm::vec2(scale)));
                Envelope.Include(p.Position - radius);
                Envelope.Include(p.Position + radius);
            }
        };
        for (const auto& layer : Layers)
        {
            submit(*layer.Pool, layer.Config.RenderMode);
            if (const auto* secondary = layer.Pool->GetSecondaryPool())
                submit(*secondary, secondary->GetMaterialSettings().FacingMode);
        }
        while (Sprites.size() > Visible)
        {
            registry.destroy(Sprites.back());
            Sprites.pop_back();
        }
    }
};
