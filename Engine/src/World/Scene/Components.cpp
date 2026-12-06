#include "wldpch.h"
#include "World/Scene/Components.h"
#include "World/Scene/ComponentLayoutBudget.h"

#include <type_traits>

namespace World
{
	// WP3(PECS 1.1):2D physics runtime handles moved into the Scene-internal tables, so these
	// components are pure data again. Locked here so a future field can not silently
	// reintroduce a non-trivial or runtime-only member.
	static_assert(std::is_trivially_copyable_v<RigidBody2DComponent>,
		"RigidBody2DComponent must stay trivially copyable (no runtime handles)");
	static_assert(std::is_trivially_copyable_v<JointComponent>,
		"JointComponent must stay trivially copyable (no runtime handles)");
	static_assert(sizeof(RigidBody2DComponent) <= 64, "RigidBody2DComponent must stay within one cache line");
	static_assert(sizeof(JointComponent) <= 64, "JointComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<HierarchyComponent>,
		"HierarchyComponent must stay trivially copyable (the child list lives in HierarchyChildrenComponent)");
	static_assert(sizeof(HierarchyComponent) == 8, "HierarchyComponent must stay Parent + InheritTransform");

	static_assert(std::is_trivially_copyable_v<CameraSettings>, "CameraSettings must stay trivially copyable (pure parameters)");
	static_assert(std::is_trivially_copyable_v<CameraComponent>, "CameraComponent must stay trivially copyable (no derived cache)");
	static_assert(sizeof(CameraComponent) <= 64, "CameraComponent must stay within one cache line");

	static_assert(sizeof(PathId) == 4, "PathId must stay a 4-byte POD handle");
	static_assert(std::is_trivially_copyable_v<PathId>, "PathId must stay trivially copyable");
	static_assert(std::is_trivially_copyable_v<MeshCollider3DComponent>,
		"MeshCollider3DComponent must stay trivially copyable (ColliderMode + PathId only)");
	static_assert(std::is_trivially_copyable_v<MeshRendererComponent>,
		"MeshRendererComponent must stay trivially copyable (no heap members)");
	static_assert(sizeof(MeshRendererComponent) <= 64,
		"MeshRendererComponent must fit one cache line");


	static_assert(sizeof(MeshRendererComponent) == 56,
		"MeshRendererComponent must be 56B (hole-free per 4.8 R2); 60/64 here means an interior hole came back");
	static_assert(sizeof(SkinnedMeshRendererComponent) == 48,
		"SkinnedMeshRendererComponent must be 48B (two AssetRef + MeshIndex + CastShadow + padding)");
	static_assert(std::is_trivially_copyable_v<SkinnedMeshRendererComponent>,
		"SkinnedMeshRendererComponent must stay trivially copyable");
	static_assert(sizeof(SkinnedMeshRendererComponent) <= 64,
		"SkinnedMeshRendererComponent must fit one cache line");
	static_assert(sizeof(MorphTargetComponent) == 64,
		"MorphTargetComponent must be 64B (fits one cache line)");
	static_assert(std::is_trivially_copyable_v<MorphTargetComponent>,
		"MorphTargetComponent must stay trivially copyable");
	static_assert(sizeof(BoneSocketAttachmentComponent) == 64,
		"BoneSocketAttachmentComponent must be 64B (fits one cache line)");
	static_assert(std::is_trivially_copyable_v<BoneSocketAttachmentComponent>,
		"BoneSocketAttachmentComponent must stay trivially copyable");
	static_assert(sizeof(SpringBoneComponent) == 64 && std::is_trivially_copyable_v<SpringBoneComponent>,
		"SpringBoneComponent must be 64B trivially copyable");
	static_assert(sizeof(AimIkComponent) == 64 && std::is_trivially_copyable_v<AimIkComponent>,
		"AimIkComponent must be 64B trivially copyable");
	static_assert(sizeof(SequencerComponent) == 64 && std::is_trivially_copyable_v<SequencerComponent>,
		"SequencerComponent must be 64B trivially copyable");
	static_assert(sizeof(FabrikIkComponent) == 64 && std::is_trivially_copyable_v<FabrikIkComponent>,
		"FabrikIkComponent must be 64B trivially copyable");
	static_assert(sizeof(PoseSpaceDeformerComponent) == 64 && std::is_trivially_copyable_v<PoseSpaceDeformerComponent>,
		"PoseSpaceDeformerComponent must be 64B trivially copyable");
	static_assert(sizeof(CharacterClothComponent) == 64 && std::is_trivially_copyable_v<CharacterClothComponent>,
		"CharacterClothComponent must be 64B trivially copyable");
	static_assert(sizeof(AnimOptimizationComponent) == 64 && std::is_trivially_copyable_v<AnimOptimizationComponent>,
		"AnimOptimizationComponent must be 64B trivially copyable");
	static_assert(sizeof(MotionMatchingComponent) == 64 && std::is_trivially_copyable_v<MotionMatchingComponent>,
		"MotionMatchingComponent must be 64B trivially copyable");

	static_assert(sizeof(AnimationPlayerComponent) == 32, "AnimationPlayerComponent must be 32 bytes");
	static_assert(std::is_trivially_copyable_v<AnimationPlayerComponent>, "AnimationPlayerComponent must stay trivially copyable");
	static_assert(sizeof(AnimationPlayerComponent) <= 64, "AnimationPlayerComponent must fit one cache line");

	static_assert(sizeof(TagComponent) == 4, "TagComponent must be exactly one NameId (4 bytes)");
	static_assert(std::is_trivially_copyable_v<TagComponent>, "TagComponent must stay trivially copyable");

	static_assert(std::is_trivially_copyable_v<PhysicsMaterialComponent>,
		"PhysicsMaterialComponent must stay trivially copyable");
	static_assert(sizeof(PhysicsMaterialComponent) <= 64,
		"PhysicsMaterialComponent must stay within one cache line");

	static_assert(std::is_trivially_copyable_v<CharacterControllerComponent>,
		"CharacterControllerComponent must stay trivially copyable");
	static_assert(sizeof(CharacterControllerComponent) <= 64,
		"CharacterControllerComponent must stay within one cache line");

	static_assert(std::is_trivially_copyable_v<VirtualCameraComponent>,
		"VirtualCameraComponent must stay trivially copyable");
	static_assert(sizeof(VirtualCameraComponent) <= 64,
		"VirtualCameraComponent must stay within one cache line");

	static_assert(std::is_trivially_copyable_v<PostProcessComponent>,
		"PostProcessComponent must stay trivially copyable");
	static_assert(sizeof(PostProcessComponent) <= 64,
		"PostProcessComponent must stay within one cache line");

	static_assert(std::is_trivially_copyable_v<HealthComponent>,
		"HealthComponent must stay trivially copyable");
	static_assert(sizeof(HealthComponent) <= 64,
		"HealthComponent must stay within one cache line");

	static_assert(std::is_trivially_copyable_v<SmartObjectComponent>,
		"SmartObjectComponent must stay trivially copyable");
	static_assert(std::is_trivially_copyable_v<BehaviorTreeComponent>,
		"BehaviorTreeComponent must stay trivially copyable");
	static_assert(sizeof(BehaviorTreeComponent) <= 64,
		"BehaviorTreeComponent must stay within one cache line");

	static_assert(sizeof(SmartObjectComponent) <= 64,
		"SmartObjectComponent must stay within one cache line");

	static_assert(std::is_trivially_copyable_v<VfxComponent>,
		"VfxComponent must stay trivially copyable");
	static_assert(sizeof(VfxComponent) == 64,
		"VfxComponent must stay within one cache line");


	static_assert(std::is_trivially_copyable_v<EditorOnlyComponent>,
		"EditorOnlyComponent must stay trivially copyable");
	static_assert(sizeof(EditorOnlyComponent) <= 64,
		"EditorOnlyComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<GIProbeVolumeComponent>,
		"GIProbeVolumeComponent must stay trivially copyable");
	static_assert(sizeof(GIProbeVolumeComponent) <= 64,
		"GIProbeVolumeComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<LightingSettingsComponent>,
		"LightingSettingsComponent must stay trivially copyable");
	static_assert(sizeof(LightingSettingsComponent) <= 64,
		"LightingSettingsComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<ReflectionProbeComponent>,
		"ReflectionProbeComponent must stay trivially copyable");
	static_assert(sizeof(ReflectionProbeComponent) <= 64,
		"ReflectionProbeComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<AreaLightComponent>,
		"AreaLightComponent must stay trivially copyable");
	static_assert(sizeof(AreaLightComponent) <= 64,
		"AreaLightComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<VolumetricFogComponent>,
		"VolumetricFogComponent must stay trivially copyable");
	static_assert(sizeof(VolumetricFogComponent) <= 64,
		"VolumetricFogComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<BuoyancyComponent>,
		"BuoyancyComponent must stay trivially copyable");
	static_assert(sizeof(BuoyancyComponent) <= 64,
		"BuoyancyComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<VehicleComponent>,
		"VehicleComponent must stay trivially copyable");
	static_assert(sizeof(VehicleComponent) <= 64,
		"VehicleComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<RagdollComponent>,
		"RagdollComponent must stay trivially copyable");
	static_assert(sizeof(RagdollComponent) <= 64,
		"RagdollComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<SoftBodyComponent>,
		"SoftBodyComponent must stay trivially copyable");
	static_assert(sizeof(SoftBodyComponent) <= 64,
		"SoftBodyComponent must stay within one cache line");
	static_assert(std::is_trivially_copyable_v<DestructibleComponent>,
		"DestructibleComponent must stay trivially copyable");
	static_assert(sizeof(DestructibleComponent) <= 64,
		"DestructibleComponent must stay within one cache line");
}
