//
//
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/ComponentLayoutBudget.h"
#include "World/Schema/Schema.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World;
	using namespace World::Schema;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct ExpectedLayout
	{
		const char* Name;
		std::size_t Size;
	};

	const std::vector<ExpectedLayout> kExpectedLayouts = {
		{ "World::UUIDComponent",                 8 },
		{ "World::TagComponent",                  4 },
		{ "World::TransformComponent",           48 },
		{ "World::VelocityComponent",            24 },
		{ "World::SpriteComponent",              64 },
		{ "World::SpriteAnimatorComponent",      32 },
		{ "World::TilemapComponent",             56 },
		{ "World::CircleRendererComponent",      24 },
		{ "World::MeshRendererComponent",        56 },
		{ "World::MaterialSlotOverridesComponent", 16 },
		{ "World::SkinnedMeshRendererComponent", 48 },
		{ "World::AnimationPlayerComponent",     32 },
		{ "World::HierarchyComponent",            8 },
		{ "World::CameraComponent",              36 },
		{ "World::PixelPerfectCameraComponent",   24 },
		{ "World::ParallaxLayerComponent",        32 },
		{ "World::DirectionalLightComponent",    32 },
		{ "World::PointLightComponent",          24 },
		{ "World::SpotLight3DComponent",          32 },
		{ "World::AmbientLightComponent",        16 },
		{ "World::PointLight2DComponent",        48 },
		{ "World::GlobalLight2DComponent",       36 },
		{ "World::ShadowCaster2DComponent",      32 },
		{ "World::FreeformLight2DComponent",      36 },
		{ "World::RigidBody2DComponent",         16 },
		{ "World::BoxCollider2DComponent",       32 },
		{ "World::CircleCollider2DComponent",    28 },
		{ "World::CapsuleCollider2DComponent",   32 },
		{ "World::PolygonCollider2DComponent",   28 },
		{ "World::ChainCollider2DComponent",     24 },
		{ "World::CompositeCollider2DComponent", 16 },
		{ "World::PlatformEffector2DComponent",  16 },
		{ "World::DistanceJoint2DComponent",    40 },
		{ "World::RevoluteJoint2DComponent",    40 },
		{ "World::PrismaticJoint2DComponent",   48 },
		{ "World::WheelJoint2DComponent",       56 },
		{ "World::AreaEffector2DComponent",        28 },
		{ "World::BuoyancyEffector2DComponent",    32 },
		{ "World::SurfaceEffector2DComponent",     16 },
		{ "World::RigidBody3DComponent",         40 },
		{ "World::BoxCollider3DComponent",       24 },
		{ "World::SphereCollider3DComponent",    16 },
		{ "World::CapsuleCollider3DComponent",   20 },
		{ "World::JointComponent",               64 },
		{ "World::MeshCollider3DComponent",      24 },
		{ "World::PartitionVolumeComponent",     24 },
		{ "World::LevelEntityComponent",          4 },
		{ "World::AudioSourceComponent",         40 },
		{ "World::AudioListenerComponent",        8 },
		{ "World::PhysicsMaterialComponent",     32 },
		{ "World::CharacterControllerComponent", 64 },
		{ "World::VirtualCameraComponent",       64 },
		{ "World::PostProcessComponent",         56 },
		{ "World::HealthComponent",              32 },
		{ "World::NetworkIdentityComponent",     24 },
		{ "World::SmartObjectComponent",         44 },
		{ "World::VfxComponent",                 64 },
		{ "World::TerrainComponent",             48 },
		{ "World::FoliageComponent",             48 },
		{ "World::LocalWindComponent",           32 },
		{ "World::EditorOnlyComponent",          4 },
		{ "World::AnimGraphComponent",            48 },
		{ "World::TwoBoneIkComponent",            56 },
		{ "World::FootIkComponent",               16 },
		{ "World::NavMeshAgentComponent",          56 },
		{ "World::NavMeshObstacleComponent",       32 },
		{ "World::NavMeshOffMeshLinkComponent",    32 },
		{ "World::NavMeshAreaModifierComponent",   32 },
		{ "World::MeshLODComponent",               64 },
		{ "World::MeshletComponent",               32 },
		{ "World::DecalComponent",                 48 },
		{ "World::ConvexCollider3DComponent",       32 },
		{ "World::SplineComponent",                 32 },
		{ "World::WhiteboxComponent",               32 },
		{ "World::HLODComponent",                   48 },
		{ "World::RVTComponent",                    32 },
		{ "World::WaterBodyComponent",              48 },
		{ "World::WeatherSystemComponent",          48 },
		{ "World::WeatherVolumeComponent",          48 },
		{ "World::BiomePCGComponent",              48 },
		{ "World::BehaviorTreeComponent",            64 },
		{ "World::BehaviorTreeBindingComponent",     32 },
		{ "World::SelectionLayerComponent",           1 },
		{ "World::PhysicsPaintSourceComponent",       8 },
		{ "World::FoliageInteractionComponent",     32 },
		{ "World::GIProbeVolumeComponent",          48 },
		{ "World::LightingSettingsComponent",       64 },
		{ "World::ReflectionProbeComponent",        64 },
		{ "World::AreaLightComponent",              48 },
		{ "World::VolumetricFogComponent",          64 },
		{ "World::BuoyancyComponent",               32 },
		{ "World::VehicleComponent",                64 },
		{ "World::RagdollComponent",                48 },
		{ "World::MorphTargetComponent",            64 },
		{ "World::BoneSocketAttachmentComponent",   64 },
		{ "World::DeformableComponent",             56 },
		{ "World::SpringBoneComponent",             64 },
		{ "World::AimIkComponent",                  64 },
		{ "World::SequencerComponent",              64 },
		{ "World::FabrikIkComponent",               64 },
		{ "World::MotionMatchingComponent",         64 },
		{ "World::PoseSpaceDeformerComponent",      64 },
		{ "World::CharacterClothComponent",         64 },
		{ "World::ClothComponent",                  64 },
		{ "World::ClothInteractionComponent",       64 },
		{ "World::ClothDamageComponent",            36 },
		{ "World::AnimOptimizationComponent",       64 },
		{ "World::SoftBodyComponent",               48 },
		{ "World::DestructibleComponent",           48 },
	};


	std::size_t ExpectedSizeOf(const std::string& name, bool* found)
	{
		for (const ExpectedLayout& entry : kExpectedLayouts)
		{
			if (name == entry.Name)
			{
				*found = true;
				return entry.Size;
			}
		}
		*found = false;
		return 0;
	}
}

int main()
{
	try
	{
		Log::Init();

		WorldContext context;
		const std::vector<const TypeSchema*> components = context.Schemas().List(TypeCategory::Component);
		CHECK(!components.empty());

		std::printf("[World.ComponentLayout] registered components: %zu\n", components.size());
		std::printf("  %-46s %6s  %s\n", "component (schema)", "size", "budget 64B");

		std::size_t violations = 0;
		std::size_t drift = 0;
		std::size_t missing = 0;
		for (const TypeSchema* schema : components)
		{
			CHECK(schema != nullptr);
			CHECK(schema->Size > 0);

			const bool overBudget = schema->Size > kComponentCacheLineBytes;
			std::printf("  %-46s %6zu  %s\n", schema->Id.Name.c_str(), schema->Size,
				overBudget ? "EXEMPT?" : "ok");
			if (overBudget)
				++violations;

			bool found = false;
			const std::size_t expected = ExpectedSizeOf(schema->Id.Name, &found);
			if (!found)
			{
				std::printf("      ! no snapshot entry for this component\n");
				++missing;
			}
			else if (expected != schema->Size)
			{
				std::printf("      ! snapshot drift: expected %zu, got %zu\n", expected, schema->Size);
				++drift;
			}
		}

		std::printf("  %-46s %6s  %s\n", "component (non-schema)", "size", "registered budget");
		const struct { const char* Name; std::size_t Size; const char* Budget; } nonSchema[] = {
			{ "World::WorldTransformComponent",    sizeof(WorldTransformComponent),    "== 64" },
			{ "World::CameraViewComponent",        sizeof(CameraViewComponent),        "<= 128 (exempt)" },
			{ "World::PhysicsInterpolationState",  sizeof(PhysicsInterpolationState),  "== 44 (O2 landed; no longer exempt)" },
			{ "World::HierarchyChildrenComponent", sizeof(HierarchyChildrenComponent), "non-trivial by design" },
		};
		for (const auto& entry : nonSchema)
			std::printf("  %-46s %6zu  %s\n", entry.Name, entry.Size, entry.Budget);

		CHECK(sizeof(WorldTransformComponent) == 64);

		CHECK(violations == 0);

		CHECK(missing == 0);
		CHECK(drift == 0);
		CHECK(components.size() == kExpectedLayouts.size());

		static_assert(kComponentCacheLineBytes == 64, "the component budget itself must not be silently raised");

		std::puts("[World.ComponentLayout] All component layout checks passed.");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "[World.ComponentLayout] Test failed: %s\n", e.what());
		return 1;
	}
}


