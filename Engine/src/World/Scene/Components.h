#pragma once

#include "World/Core/StringPool.h"
#include "World/Physics/Physics2DUtils.h"
#include "World/Core/UUID.h"
#include "World/Core/Memory/Memory.h"
#include "World/Scene/Entity.h"
#include "World/Scene/SceneCamera.h"
#include "World/Scene/Systems/TransformSystem.h"
#include "World/Renderer/Camera.h"
#include "World/Schema/Schema.h"
#include "World/Schema/BuiltinAssetOps.h"
#include "World/Animation/AnimGraph.h"

#include <any>
#include <box2d/id.h>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <map>
#include <string>
#include <unordered_map>

namespace World
{
	struct UUIDComponent
	{
		UUID ID;

		UUIDComponent() = default;
		UUIDComponent(const UUID& id) : ID(id) {}

		WE_SCHEMA_BODY(World, UUIDComponent, Component)
			WE_SCHEMA_META(Category("Scene"),
				Core(),
				Doc("Persistence identity written into the entity document so entities can be matched across save and load; every entity is expected to carry one."))
			WE_FIELD(ID, Object, Of(UUID));
		WE_SCHEMA_END
	};

	struct NetworkIdentityComponent
	{
		uint32_t Owner = 0;
		uint32_t Team = 0;
		uint32_t Region = 0;
		float Radius = 0.0f;
		uint32_t RateHz = 20;
		bool SyncTransform = true;
		bool OwnerOnly = false;
		bool Dormant = false;
		bool Enabled = true;

		WE_SCHEMA_BODY(World, NetworkIdentityComponent, Component)
			WE_SCHEMA_META(Category("Network"), Doc("Authoritative transform replication. Entity UUID identifies a preplaced object within one scene epoch."))
			WE_FIELD(Owner, UInt32, Doc("Session player ID. Zero keeps ownership on the authority."));
			WE_FIELD(Team, UInt32, Doc("Nonzero values restrict visibility to the viewer's team."));
			WE_FIELD(Region, UInt32, Doc("Nonzero values restrict visibility to viewers in the same level region."));
			WE_FIELD(Radius, Float, Range(0.0f, 100000.0f), Doc("Relevance radius in local metres. Zero disables distance filtering."));
			WE_FIELD(RateHz, UInt32, Range(1, 120), Doc("Maximum snapshot frequency in Hz. Default 20."));
			WE_FIELD(SyncTransform, Bool, Doc("Replicate position, rotation and scale."));
			WE_FIELD(OwnerOnly, Bool, Doc("Only the owning remote player can receive this object's state."));
			WE_FIELD(Dormant, Bool, Doc("Send an initial state and pause changes until woken."));
			WE_FIELD(Enabled, Bool, Doc("Enable network replication for this entity."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(NetworkIdentityComponent) <= 64 && std::is_trivially_copyable_v<NetworkIdentityComponent>);

	struct HealthComponent
	{
		float CurrentHealth = 100.0f;                // 4B
		float MaxHealth = 100.0f;                    // 4B
		float Shield = 0.0f;                         // 4B
		float MaxShield = 0.0f;                      // 4B
		float Armor = 0.0f;                          // 4B
		float InvulnerableDuration = 0.5f;           // 4B
		float InvulnerableTimer = 0.0f;              // 4B
		bool IsDead = false;                         // 1B
		uint8_t MitigationMode = 0;                  // 1B (0: Hyperbolic, 1: Flat, 2: Percentage, 3: Custom)
		uint8_t Flags = 0;                           // 1B
		uint8_t _Padding[1] { 0 };                   // 1B

		HealthComponent() = default;

		WE_SCHEMA_BODY(World, HealthComponent, Component)
			WE_SCHEMA_META(Category("Gameplay"),
				Doc("Entity health, shields, armor damage mitigation, and invulnerability frames."))
			WE_FIELD(CurrentHealth, Float,
				Doc("Current health points."));
			WE_FIELD(MaxHealth, Float, Range(1.0f, 10000.0f),
				Doc("Maximum health points."));
			WE_FIELD(Shield, Float,
				Doc("Current protective shield points."));
			WE_FIELD(MaxShield, Float, Range(0.0f, 10000.0f),
				Doc("Maximum protective shield points."));
			WE_FIELD(Armor, Float, Range(0.0f, 1000.0f),
				Doc("Armor points for damage reduction formula."));
			WE_FIELD(InvulnerableDuration, Float, Range(0.0f, 5.0f),
				Doc("I-Frame invulnerability duration upon receiving damage."));
			WE_FIELD(IsDead, Bool,
				Doc("True if entity health reached zero."));
		WE_SCHEMA_END
	};

	enum class SmartObjectSlotState : uint8_t
	{
		Available = 0,
		Claimed = 1,
		InUse = 2,
		Cooldown = 3
	};
	WE_ENUM_SCHEMA(World, SmartObjectSlotState, UInt8)
		WE_ENUM_VALUE(Available);
		WE_ENUM_VALUE(Claimed);
		WE_ENUM_VALUE(InUse);
		WE_ENUM_VALUE(Cooldown);
	WE_ENUM_END

	enum class ParticleEmitterType : uint8_t
	{
		Point = 0,
		Line = 1,
		Box = 2,
		Sphere = 3,
		Cone = 4,
		Circle = 5
	};
	WE_ENUM_SCHEMA(World, ParticleEmitterType, UInt8)
		WE_ENUM_VALUE(Point);
		WE_ENUM_VALUE(Line);
		WE_ENUM_VALUE(Box);
		WE_ENUM_VALUE(Sphere);
		WE_ENUM_VALUE(Cone);
		WE_ENUM_VALUE(Circle);
	WE_ENUM_END

	enum class ParticleRenderMode : uint8_t
	{
		Billboard = 0,
		Quad2D = 1,
		StretchedVelocity = 2,
		HorizontalQuad = 3
	};
	WE_ENUM_SCHEMA(World, ParticleRenderMode, UInt8)
		WE_ENUM_VALUE(Billboard);
		WE_ENUM_VALUE(Quad2D);
		WE_ENUM_VALUE(StretchedVelocity);
		WE_ENUM_VALUE(HorizontalQuad);
	WE_ENUM_END

	enum class ParticleBlendMode : uint8_t
	{
		AlphaBlend = 0,
		Additive = 1,
		Multiply = 2,
		Opaque = 3
	};
	WE_ENUM_SCHEMA(World, ParticleBlendMode, UInt8)
		WE_ENUM_VALUE(AlphaBlend);
		WE_ENUM_VALUE(Additive);
		WE_ENUM_VALUE(Multiply);
		WE_ENUM_VALUE(Opaque);
	WE_ENUM_END


	enum class VfxPlaybackState : uint8_t
	{
		Stopped = 0,
		Playing = 1,
		Paused = 2
	};
	WE_ENUM_SCHEMA(World, VfxPlaybackState, UInt8)
		WE_ENUM_VALUE(Stopped);
		WE_ENUM_VALUE(Playing);
		WE_ENUM_VALUE(Paused);
	WE_ENUM_END

	struct VfxComponent
	{
		AssetRef Effect;                                // 16B (Offset 0: R1 8B-aligned reference to .wvfx asset)
		glm::vec4 TintColor { 1.0f, 1.0f, 1.0f, 1.0f }; // 16B (Offset 16: RGBA tint color & HDR emissive boost)
		float PlaybackSpeed = 1.0f;                    // 4B (Offset 32: Simulation rate multiplier 0.0=paused, 1.0=normal)
		float Intensity = 1.0f;                        // 4B (Offset 36: Master emission rate & density multiplier)
		float WarmupTime = 0.0f;                       // 4B (Offset 40: Pre-simulation time on spawn in seconds)
		float CullDistance = 60.0f;                    // 4B (Offset 44: Camera culling distance in meters)
		uint32_t Seed = 0;                             // 4B (Offset 48: Deterministic PRNG seed, 0 = random)
		VfxPlaybackState PlaybackState = VfxPlaybackState::Playing; // 1B (Offset 52: Active playback state)
		bool PlayOnAwake = true;                       // 1B (Offset 53: Auto start playing on scene start)
		bool Looping = true;                           // 1B (Offset 54: Loop playback sequence)
		bool PauseWhenOffscreen = true;                // 1B (Offset 55: Freeze simulation when culled by camera)
		uint8_t _Padding[8] { 0 };                     // 8B (Offset 56..63: Explicit padding to 64B)

		VfxComponent() = default;

		WE_SCHEMA_BODY(World, VfxComponent, Component)
			WE_SCHEMA_META(Category("Effects"),
				Doc("Next-generation unified VFX component for multi-emitter assets, ribbons, meshes and dynamic lights."))
			WE_FIELD(Effect, Asset, Of("VFX"),
				Doc("Bound .wvfx VFX asset defining emitters, ribbons, meshes and dynamic lights."));
			WE_FIELD(TintColor, Vec4, Color(),
				Doc("Global tint color and HDR emissive boost applied to all emitters."));
			WE_FIELD(PlaybackSpeed, Float, Range(0.0f, 10.0f),
				Doc("Simulation playback speed multiplier (0.0 = paused, 1.0 = normal)."));
			WE_FIELD(Intensity, Float, Range(0.0f, 10.0f),
				Doc("Master emission rate and particle density multiplier."));
			WE_FIELD(WarmupTime, Float, Range(0.0f, 30.0f),
				Doc("Pre-simulation time in seconds on spawn so effect begins fully formed."));
			WE_FIELD(CullDistance, Float, Range(1.0f, 1000.0f),
				Doc("Camera distance in meters beyond which particle simulation is paused."));
			WE_FIELD(Seed, UInt32,
				Doc("Deterministic seed for reproducible simulation (0 uses randomized seed)."));
			WE_FIELD(PlaybackState, Enum, Of(VfxPlaybackState),
				Doc("Current playback state (Playing, Paused, Stopped)."));
			WE_FIELD(PlayOnAwake, Bool,
				Doc("Automatically begin playback when the scene starts."));
			WE_FIELD(Looping, Bool,
				Doc("Loop the VFX sequence continuously."));
			WE_FIELD(PauseWhenOffscreen, Bool,
				Doc("Pause simulation when bounding volume is outside camera view frustum."));
		WE_SCHEMA_END
	};

	struct SmartObjectComponent
	{
		glm::vec3 SlotOffset { 0.0f, 0.0f, 0.0f };   // 12B
		float FacingAngleDeg = 0.0f;                 // 4B
		float CooldownDuration = 3.0f;               // 4B
		float CooldownTimer = 0.0f;                  // 4B
		float InteractionDistance = 2.0f;            // 4B
		uint32_t ActivityTag = 0;                    // 4B
		uint32_t ClaimedByEntity = 0;                // 4B
		SmartObjectSlotState SlotState = SmartObjectSlotState::Available; // 1B
		bool Enabled = true;                         // 1B
		uint8_t _Padding[6] { 0 };                   // 6B

		SmartObjectComponent() = default;

		WE_SCHEMA_BODY(World, SmartObjectComponent, Component)
			WE_SCHEMA_META(Category("AI"),
				Doc("Smart Object interaction slot: position alignment, claim/use reservation state machine, and cooldown."))
			WE_FIELD(SlotOffset, Vec3,
				Doc("Interaction slot offset relative to object transform."));
			WE_FIELD(FacingAngleDeg, Float, Range(0.0f, 360.0f),
				Doc("Expected facing direction angle in degrees upon using slot."));
			WE_FIELD(CooldownDuration, Float, Range(0.0f, 60.0f),
				Doc("Cooldown duration after use in seconds."));
			WE_FIELD(InteractionDistance, Float, Range(0.1f, 10.0f),
				Doc("Maximum radius allowing interaction."));
			WE_FIELD(SlotState, Enum, Of(SmartObjectSlotState),
				Doc("Current reservation state (Available, Claimed, InUse, Cooldown)."));
			WE_FIELD(Enabled, Bool,
				Doc("Whether this smart object is actively available for interaction."));
		WE_SCHEMA_END
	};

	struct TagComponent
	{
		NameId Tag;

		TagComponent() = default;
		// Convenience constructor: interns string into NameId.
		explicit TagComponent(const std::string& tag) : Tag(StringPool::Get().InternName(tag)) {}

		WE_SCHEMA_BODY(World, TagComponent, Component)
			WE_SCHEMA_META(Category("Scene"),
				Core(),
				Doc("Human-readable entity label used by the hierarchy, the AI command channel and log messages; not an identifier."))
			WE_FIELD(Tag, Name);
		WE_SCHEMA_END
	};

	struct TransformComponent
	{
		glm::vec3 Location { 0.0f, 0.0f, 0.0f };
		uint32_t Flags { TransformFlags::DirtyLocal | TransformFlags::DirtyWorld };
		glm::quat Rotation { 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale { 1.0f, 1.0f, 1.0f };
		float _Padding { 0.0f };

		TransformComponent() = default;
		TransformComponent(const glm::mat4& transform) { TransformSystem::SetTransform(*this, transform); }
		TransformComponent(const glm::vec3& location, const glm::vec3& rotationEuler = glm::vec3 { 0.0f }, const glm::vec3& scale = glm::vec3 { 1.0f })
		{
			TransformSystem::SetTransform(*this, location, rotationEuler, scale);
		}
		TransformComponent(const glm::vec3& location, const glm::quat& rotation, const glm::vec3& scale = glm::vec3 { 1.0f })
		{
			TransformSystem::SetTransform(*this, location, rotation, scale);
		}

		// Transform evaluation is delegated to TransformSystem with dirty tracking.
		void SetLocation(const glm::vec3& location) { TransformSystem::SetLocation(*this, location); }
		void SetRotation(const glm::vec3& rotationEuler) { TransformSystem::SetRotation(*this, rotationEuler); }
		void SetRotation(const glm::quat& rotation) { TransformSystem::SetRotation(*this, rotation); }
		void SetRotationQuat(const glm::quat& rotationQuat) { TransformSystem::SetRotationQuat(*this, rotationQuat); }
		void SetScale(const glm::vec3& scale) { TransformSystem::SetScale(*this, scale); }
		void SetTransform(const glm::vec3& location, const glm::vec3& rotationEuler, const glm::vec3& scale)
		{
			TransformSystem::SetTransform(*this, location, rotationEuler, scale);
		}
		void SetTransform(const glm::vec3& location, const glm::quat& rotation, const glm::vec3& scale)
		{
			TransformSystem::SetTransform(*this, location, rotation, scale);
		}
		void SetTransform(const glm::mat4& transform) { TransformSystem::SetTransform(*this, transform); }
		void RecalculateTransform() { TransformSystem::Recalculate(*this); }

		// Local transform matrix and Euler angles convenience accessors.
		glm::mat4 GetLocalMatrix() const { return TransformSystem::Compose(Location, Rotation, Scale); }
		glm::mat4 GetTransform() const { return GetLocalMatrix(); }
		operator glm::mat4() const { return GetLocalMatrix(); }
		glm::vec3 GetEulerAngles() const { return TransformSystem::ToEulerRadians(Rotation); }

		// Dirty flag management.
		bool IsDirty() const { return (Flags & (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld)) != 0; }
		void SetDirty() { Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld); }
		void ClearDirty() { Flags &= ~(TransformFlags::DirtyLocal | TransformFlags::DirtyWorld); }

		WE_SCHEMA_BODY(World, TransformComponent, Component)
			WE_SCHEMA_META(Category("Scene"),
				Core(),
				Doc("Local translation/rotation/scale of the entity; 48-byte compact POD."))
			WE_FIELD(Location, Vec3, Group("Transform"),
				Doc("Local position in the parent's space (world units)."));
			WE_FIELD(Rotation, Quat, Group("Transform"),
				Doc("Local rotation stored as quaternion."));
			WE_FIELD(Scale, Vec3, Group("Transform"),
				Doc("Local scale per axis; 1,1,1 = unscaled, negative values mirror."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(TransformComponent) == 48, "TransformComponent must be 48 bytes");
	static_assert(std::is_trivially_copyable_v<TransformComponent>, "TransformComponent must be trivially copyable");

	// VelocityComponent for MovementSystem to drive linear and angular displacements.
	struct VelocityComponent
	{
		glm::vec3 Linear { 0.0f, 0.0f, 0.0f };
		glm::vec3 Angular { 0.0f, 0.0f, 0.0f };

		VelocityComponent() = default;
		VelocityComponent(const glm::vec3& linear, const glm::vec3& angular = glm::vec3 { 0.0f })
			: Linear(linear), Angular(angular) {}

		WE_SCHEMA_BODY(World, VelocityComponent, Component)
			WE_SCHEMA_META(Category("Gameplay"),
				Doc("Linear and angular velocity of the entity for ECS movement systems."))
			WE_FIELD(Linear, Vec3, Group("Velocity"),
				Doc("Linear velocity in world units per second."));
			WE_FIELD(Angular, Vec3, Group("Velocity"),
				Doc("Angular velocity in radians per second."));
		WE_SCHEMA_END
	};

	// 2D Sprite: Texture reference is an interned PathId resolved by TextureLibrary.
	// Supports textures, atlas slices (.watlas), pivot points, flips, sorting layers, and Y-sort.
	struct SpriteComponent
	{
		glm::vec4 Color { 1.0f, 1.0f, 1.0f, 1.0f };
		AssetRef Texture;
		glm::vec2 Pivot { 0.5f, 0.5f };
		NameId SubTextureName;
		float TilingFactor = 1.0f;
		int32_t SortingLayer = 0;
		int32_t OrderInLayer = 0;
		bool FlipX = false;
		bool FlipY = false;
		bool EnableYSort = false;
		uint8_t DrawMode = 0; // 0: Simple, 1: Sliced, 2: Tiled
		NameId NormalMap;

		SpriteComponent() = default;
		SpriteComponent(const glm::vec4& color) : Color(color) {}

		WE_SCHEMA_BODY(World, SpriteComponent, Component)
			WE_SCHEMA_META(Category("Rendering/2D"),
				Doc("2D sprite quad with support for textures, texture atlas sub-sprites, custom pivot, flipping, sorting layers, and 9-slice."))
			WE_FIELD(Color, Vec4, Color(),
				Doc("Tint multiplied into the sprite (alpha < 1 blends with what is behind)."));
			WE_FIELD(Texture, Asset, Of("Texture2D"));
			WE_FIELD(Pivot, Vec2,
				Doc("Normalized pivot point; (0.5, 0.5) = center, (0.5, 0.0) = foot center."));
			WE_FIELD(SubTextureName, Name,
				Doc("Name of the sub-sprite within the referenced TextureAtlas."));
			WE_FIELD(TilingFactor, Float,
				Doc("Repeats the texture UVs; 1 = once across the quad."));
			WE_FIELD(SortingLayer, Int32, Default(0),
				Doc("Render layer priority (Default = 0, Background = -10, Foreground = 10)."));
			WE_FIELD(OrderInLayer, Int32, Default(0),
				Doc("Order within the sorting layer (higher numbers draw on top)."));
			WE_FIELD(FlipX, Bool, Default(false),
				Doc("Horizontally flip sprite graphics."));
			WE_FIELD(FlipY, Bool, Default(false),
				Doc("Vertically flip sprite graphics."));
			WE_FIELD(EnableYSort, Bool, Default(false),
				Doc("Sort depth dynamically based on foot Y position for Top-Down games."));
			WE_FIELD(DrawMode, UInt8, Default(0),
				Doc("Draw mode: 0 = Simple, 1 = Sliced, 2 = Tiled."));
			WE_FIELD(NormalMap, Name,
				Doc("Optional normal map texture path for 2D lighting surface relief."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SpriteComponent) == 64, "SpriteComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<SpriteComponent>, "SpriteComponent must be trivially copyable");

	struct SpriteAnimatorComponent
	{
		AssetRef Animation;
		float Speed = 1.0f;
		float CurrentTime = 0.0f;
		uint32_t CurrentFrame = 0;
		uint8_t LoopMode = 0;
		bool Playing = true;
		bool Finished = false;
		uint8_t Reserved1 = 0;

		SpriteAnimatorComponent() = default;

		WE_SCHEMA_BODY(World, SpriteAnimatorComponent, Component)
			WE_SCHEMA_META(Category("Rendering/2D"),
				Doc("2D flipbook sprite animator that drives SpriteComponent sub-texture frames over time."))
			WE_FIELD(Animation, Asset, Of("SpriteAnimation"));
			WE_FIELD(Speed, Float, Default(1.0f),
				Doc("Playback speed multiplier."));
			WE_FIELD(CurrentTime, Float, Default(0.0f),
				Doc("Current animation elapsed time in seconds."));
			WE_FIELD(CurrentFrame, UInt32, Default(0),
				Doc("Current evaluated frame index."));
			WE_FIELD(LoopMode, UInt8, Default(0),
				Doc("0 = Loop, 1 = Once, 2 = PingPong."));
			WE_FIELD(Playing, Bool, Default(true),
				Doc("Whether the animation is currently playing."));
			WE_FIELD(Finished, Bool, Default(false),
				Doc("Whether a non-looping animation has reached the end."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SpriteAnimatorComponent) == 32, "SpriteAnimatorComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<SpriteAnimatorComponent>, "SpriteAnimatorComponent must be trivially copyable");

	struct TilemapComponent
	{
		glm::vec4 TintColor { 1.0f, 1.0f, 1.0f, 1.0f };
		AssetRef Tilemap;
		glm::vec2 CellSize { 1.0f, 1.0f };
		int32_t SortingLayer = -5;
		int32_t OrderInLayer = 0;
		bool GenerateCollision = true;
		bool ShowGrid = false;
		uint8_t GridType = 0;
		uint8_t ColliderType = 0; // 0 = MergedBoxes, 1 = CompositeChain, 2 = None
		uint32_t Reserved2 = 0;

		TilemapComponent() = default;

		WE_SCHEMA_BODY(World, TilemapComponent, Component)
			WE_SCHEMA_META(Category("Rendering/2D"),
				Doc("2D grid tilemap renderer and merged Box2D static collider generator."))
			WE_FIELD(TintColor, Vec4, Color(),
				Doc("Tint multiplied into all painted tiles."));
			WE_FIELD(Tilemap, Asset, Of("Tilemap"),
				Doc("Tilemap asset (.wtilemap) containing grid cells, atlas binding, and solid mask."));
			WE_FIELD(CellSize, Vec2,
				Doc("World-space size of a single grid cell in meters."));
			WE_FIELD(SortingLayer, Int32, Default(-5),
				Doc("Render layer priority (Background = -10, Tilemap = -5, Default = 0)."));
			WE_FIELD(OrderInLayer, Int32, Default(0),
				Doc("Order within the sorting layer."));
			WE_FIELD(GenerateCollision, Bool, Default(true),
				Doc("Automatically merge contiguous solid tiles into Box2D static box colliders."));
			WE_FIELD(ShowGrid, Bool, Default(false),
				Doc("Draw tile grid overlay in the editor viewport."));
			WE_FIELD(GridType, UInt8, Default(0),
				Doc("0 = Orthogonal, 1 = Isometric, 2 = HexagonalPointy, 3 = HexagonalFlat."));
			WE_FIELD(ColliderType, UInt8, Default(0),
				Doc("Collision mode: 0 = MergedBoxes (greedy rects), 1 = CompositeChain (smooth edge chain), 2 = None."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(TilemapComponent) == 56, "TilemapComponent must be exactly 56 bytes");
	static_assert(std::is_trivially_copyable_v<TilemapComponent>, "TilemapComponent must be trivially copyable");

	struct CircleRendererComponent
	{
		glm::vec4 Color { 1.0f, 1.0f, 1.0f, 1.0f };
		float Thickness = 1.0f;
		float Fade = 0.005f;

		WE_SCHEMA_BODY(World, CircleRendererComponent, Component)
			WE_SCHEMA_META(Category("Rendering/2D"),
				Doc("Flat 2D disc: Thickness is the ring width as a fraction of the radius (1 = filled) and Fade is the normalized edge softness."))
			WE_FIELD(Color, Vec4, Color(),
				Doc("Tint multiplied into the disc."));
			WE_FIELD(Thickness, Float,
				Doc("Ring width as a fraction of the radius: 1 = filled disc, 0.1 = thin ring."));
			WE_FIELD(Fade, Float,
				Doc("Normalized softness of the edge (0 = hard edge)."));
		WE_SCHEMA_END
	};

	struct HierarchyComponent
	{
		entt::entity Parent = entt::null;
		bool InheritTransform = true;

		WE_SCHEMA_BODY(World, HierarchyComponent, Component)
			WE_SCHEMA_META(Category("Scene"),
				Doc("Parent link plus whether the parent transform is inherited. The runtime child list lives in the non-schema HierarchyChildrenComponent."))
			WE_FIELD(Parent, UInt64, Id(0x4849455241524331), Entity32,
				Doc("Parent entity; cleared = the entity is a root."));
			WE_FIELD(InheritTransform, Bool, Id(0x4849455241524332), Default(true),
				Doc("When on, this entity's world transform is parent world x local; off = ignore the parent transform."));
		WE_SCHEMA_END
	};

	struct HierarchyChildrenComponent
	{
		std::vector<entt::entity> Children;
	};

	struct WorldTransformComponent
	{
		glm::mat4 Matrix { 1.0f };
	};

	//
	//
	struct PhysicsInterpolationState
	{
		glm::vec3 PreviousLocation { 0.0f };
		glm::quat PreviousRotation { 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 PreviousScale { 1.0f };
		bool Valid = false;
	};
	static_assert(sizeof(PhysicsInterpolationState) == 44,
		"PhysicsInterpolationState must stay 44B (TRS + Valid) so it fits one cache line");

	struct MeshRendererComponent
	{
		enum class PrimitiveShape
		{
			Cube = 0, Sphere, Plane
		};
		WE_ENUM_SCHEMA(World, PrimitiveShape, Int32)
			WE_ENUM_VALUE(Cube);
			WE_ENUM_VALUE(Sphere);
			WE_ENUM_VALUE(Plane);
		WE_ENUM_END

		PrimitiveShape Primitive = PrimitiveShape::Cube;
		int32_t MeshIndex = 0;
		glm::vec4 Color { 1.0f, 1.0f, 1.0f, 1.0f };
		AssetRef Mesh;
		AssetRef Material;

		WE_SCHEMA_BODY(World, MeshRendererComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("Draws a built-in primitive or an imported mesh; MeshIndex selects the mesh inside the model and an empty Material shades with Color."))
			WE_FIELD(Primitive, Enum, Id(0x4D4553485052494D), Of(PrimitiveShape),
				Doc("Built-in primitive used when Mesh is empty."));
			WE_FIELD(Color, Vec4, Id(0x4D455348434F4C52), Color(),
				Doc("Base color used when Material is empty."));
			WE_FIELD(Mesh, Asset, Id(0x4D45534850415448), Of("Model"),
				Doc("Imported model asset (.wmodel, path relative to the project content root); empty = use Primitive. glTF/GLB are import sources only: import them first and reference the produced .wmodel."));
			WE_FIELD(Material, Asset, Id(0x4D4154455249414C), Of("Material"),
				Doc("Material asset (.wmat); overrides Color and the model's own material slots when set."));
			WE_FIELD(MeshIndex, Int32, Id(0x4D455348494E4458), Default(0));
		WE_SCHEMA_END
	};

	inline const char* PrimitiveShapeName(MeshRendererComponent::PrimitiveShape shape)
	{
		switch (shape)
		{
			case MeshRendererComponent::PrimitiveShape::Cube:   return "Cube";
			case MeshRendererComponent::PrimitiveShape::Sphere: return "Sphere";
			case MeshRendererComponent::PrimitiveShape::Plane:  return "Plane";
		}
		return "Cube";
	}

	inline bool ParsePrimitiveShape(const std::string& text, MeshRendererComponent::PrimitiveShape* out)
	{
		if (!out) return false;
		std::string lower;
		lower.reserve(text.size());
		for (char c : text)
			lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
		if (lower == "cube" || lower == "0")   { *out = MeshRendererComponent::PrimitiveShape::Cube;   return true; }
		if (lower == "sphere" || lower == "1") { *out = MeshRendererComponent::PrimitiveShape::Sphere; return true; }
		if (lower == "plane" || lower == "2")  { *out = MeshRendererComponent::PrimitiveShape::Plane;  return true; }
		return false;
	}

	// Schema transfer values only. The ECS component below owns no containers.
	struct MaterialSlotParameter
	{
		std::string Type, Value, ShaderPath;
		WE_SCHEMA_BODY(World, MaterialSlotParameter, Struct)
			WE_FIELD(Type, String, Doc("Shader declaration type when this parameter was edited."));
			WE_FIELD(Value, String, Doc("Explicit parameter value, including an empty texture path."));
			WE_FIELD(ShaderPath, String, Doc("Original declaring shader, used to isolate incompatible parameters."));
		WE_SCHEMA_END
	};

	struct MaterialSlotRecord
	{
		uint64_t ModelId = 0, SlotId = 0, MaterialId = 0, SlotLayout = 0;
		std::string ModelPath, SlotPath, MaterialPath;
		std::map<std::string, std::string> Fields;
		std::map<std::string, MaterialSlotParameter> Params;
		int32_t MeshIndex = 0, Slot = -1;
		bool Skinned = false;

		WE_SCHEMA_BODY(World, MaterialSlotRecord, Struct)
			WE_FIELD(Skinned, Bool, Default(false));
			WE_FIELD(MeshIndex, Int32, Default(0));
			WE_FIELD(Slot, Int32, Default(-1), Doc("Original index, or -1 for an unslotted mesh."));
			WE_FIELD(ModelPath, String);
			WE_FIELD(ModelId, UInt64);
			WE_FIELD(SlotPath, String);
			WE_FIELD(SlotId, UInt64);
			WE_FIELD(SlotLayout, UInt64, Doc("Ordered slot signature for an explicitly bound ambiguous slot."));
			WE_FIELD(MaterialPath, String);
			WE_FIELD(MaterialId, UInt64);
			WE_FIELD(Fields, Map, Of(String), Doc("Explicit material fields keyed by material document field name."));
			WE_FIELD(Params, Map, Of(MaterialSlotParameter), Doc("Typed shader parameter overrides."));
		WE_SCHEMA_END
	};

	struct MaterialSlotHandle
	{
		Entity Owner;
	};

	struct MaterialSlotOverridesComponent
	{
		MaterialSlotHandle Records;
		WE_SCHEMA_BODY(World, MaterialSlotOverridesComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("Per-mesh material assignments and sparse local overrides. Unmatched slots are retained for rebinding."))
			WE_FIELD(Records, Array, Of(MaterialSlotRecord), Id(0x4D534C4F54530001),
				Doc("Material slots owned by this entity, independent of the shared material and other instances."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(MaterialSlotHandle) == 16 && offsetof(MaterialSlotHandle, Owner) == 0);
	static_assert(sizeof(MaterialSlotOverridesComponent) == 16 && offsetof(MaterialSlotOverridesComponent, Records) == 0);
	static_assert(std::is_trivially_copyable_v<MaterialSlotOverridesComponent>);

	struct SkinnedMeshRendererComponent
	{
		AssetRef Mesh;
		AssetRef Material;
		int32_t MeshIndex = 0;
		uint8_t CastShadow = 1;
		uint8_t SkinningMode = 0; // 0 = Linear Blend Skinning (LBS), 1 = Dual Quaternion Skinning (DQS)
		uint8_t _Padding[10] { 0 };

		WE_SCHEMA_BODY(World, SkinnedMeshRendererComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("Dynamic skinned mesh renderer driven by skeletal bone palette (up to 256 bones, LBS/DQS, 8 weights)."))
			WE_FIELD(Mesh, Asset, Id(0x534B4D4553485041), Of("Model"),
				Doc("Skinned model asset (.wmodel); required — this component draws nothing without it."));
			WE_FIELD(MeshIndex, Int32, Id(0x534B4D4553484958), Default(0));
			WE_FIELD(Material, Asset, Id(0x534B4D4154505448), Of("Material"),
				Doc("Material asset (.wmat); empty = the model's own material slots."));
			WE_FIELD(CastShadow, UInt8, Id(0x534B435354534844), Default(1),
				Doc("Whether this skinned mesh casts dynamic shadows."));
			WE_FIELD(SkinningMode, UInt8, Id(0x534B534B4E4D4F44), Range(0, 1), Default(0),
				Doc("Skinning algorithm: 0 = Linear Blend (LBS), 1 = Dual Quaternion (DQS, preserves joint volume)."));
		WE_SCHEMA_END
	};

	struct MorphTargetComponent
	{
		glm::vec4 Weights0 { 0.0f };             // 16B (offset 0: morph channels 0..3)
		glm::vec4 Weights1 { 0.0f };             // 16B (offset 16: morph channels 4..7)
		uint32_t PackedIndices0 { 0x03020100u }; // 4B  (offset 32: target indices for slots 0..3)
		uint32_t PackedIndices1 { 0x07060504u }; // 4B  (offset 36: target indices for slots 4..7)
		float GlobalWeightScale { 1.0f };        // 4B  (offset 40: multiplier on all morph target weights)
		float BlendSpeed { 12.0f };              // 4B  (offset 44: smoothing speed 1/s, 0 = immediate)
		uint8_t Enabled { 1 };                   // 1B  (offset 48)
		uint8_t OverrideAnimation { 0 };         // 1B  (offset 49: 0=additive/fallback, 1=override clip weights)
		uint8_t ApplyToShadow { 1 };             // 1B  (offset 50: deform shadow caster pass)
		uint8_t ActiveChannelCount { 0 };        // 1B  (offset 51: runtime readback of active morph channels)
		uint8_t _Padding[12] { 0 };              // 12B (offset 52..64)

		float GetChannelWeight(uint32_t slot) const
		{
			if (slot < 4u) return Weights0[static_cast<int>(slot)];
			if (slot < 8u) return Weights1[static_cast<int>(slot - 4u)];
			return 0.0f;
		}
		void SetChannelWeight(uint32_t slot, float value)
		{
			if (slot < 4u) Weights0[static_cast<int>(slot)] = value;
			else if (slot < 8u) Weights1[static_cast<int>(slot - 4u)] = value;
		}
		uint8_t GetChannelTargetIndex(uint32_t slot) const
		{
			if (slot < 4u) return static_cast<uint8_t>((PackedIndices0 >> (slot * 8u)) & 0xFFu);
			if (slot < 8u) return static_cast<uint8_t>((PackedIndices1 >> ((slot - 4u) * 8u)) & 0xFFu);
			return 0u;
		}
		void SetChannelTargetIndex(uint32_t slot, uint8_t targetIndex)
		{
			if (slot < 4u)
			{
				const uint32_t shift = slot * 8u;
				PackedIndices0 = (PackedIndices0 & ~(0xFFu << shift)) | (static_cast<uint32_t>(targetIndex) << shift);
			}
			else if (slot < 8u)
			{
				const uint32_t shift = (slot - 4u) * 8u;
				PackedIndices1 = (PackedIndices1 & ~(0xFFu << shift)) | (static_cast<uint32_t>(targetIndex) << shift);
			}
		}

		WE_SCHEMA_BODY(World, MorphTargetComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Real-time GPU Morph Target / BlendShape controller for facial expressions, lip-sync, and corrective shapes."))
			WE_FIELD(Weights0, Vec4, Id(0x4D52504857475430),
				Doc("Morph target weights for slots 0..3."));
			WE_FIELD(Weights1, Vec4, Id(0x4D52504857475431),
				Doc("Morph target weights for slots 4..7."));
			WE_FIELD(PackedIndices0, UInt32, Id(0x4D52504849445830), Default(0x03020100u),
				Doc("Packed uint8 morph target indices for slots 0..3."));
			WE_FIELD(PackedIndices1, UInt32, Id(0x4D52504849445831), Default(0x07060504u),
				Doc("Packed uint8 morph target indices for slots 4..7."));
			WE_FIELD(GlobalWeightScale, Float, Id(0x4D5250485343414C), Range(0.0f, 4.0f), Default(1.0f),
				Doc("Global multiplier applied to all morph target weights."));
			WE_FIELD(BlendSpeed, Float, Id(0x4D52504853504544), Range(0.0f, 60.0f), Default(12.0f),
				Doc("Weight smoothing speed (1/s); 0 = immediate snapping."));
			WE_FIELD(Enabled, UInt8, Id(0x4D525048454E4142), Default(1),
				Doc("Enable or disable morph target deformation."));
			WE_FIELD(OverrideAnimation, UInt8, Id(0x4D5250484F565244), Default(0),
				Doc("0 = combine with animated morph tracks, 1 = override animated morph tracks."));
			WE_FIELD(ApplyToShadow, UInt8, Id(0x4D52504853484144), Default(1),
				Doc("Whether morph deformation also applies during shadow depth passes."));
			WE_FIELD(ActiveChannelCount, UInt8, Id(0x4D52504841435456), Default(0),
				Doc("Runtime readback: number of non-zero morph targets active this frame."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(MorphTargetComponent) == 64, "MorphTargetComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<MorphTargetComponent>, "MorphTargetComponent must be trivially copyable");
	static_assert(offsetof(MorphTargetComponent, Weights0) == 0, "MorphTargetComponent.Weights0 at 0");
	static_assert(offsetof(MorphTargetComponent, Weights1) == 16, "MorphTargetComponent.Weights1 at 16");
	static_assert(offsetof(MorphTargetComponent, PackedIndices0) == 32, "MorphTargetComponent.PackedIndices0 at 32");
	static_assert(offsetof(MorphTargetComponent, PackedIndices1) == 36, "MorphTargetComponent.PackedIndices1 at 36");
	static_assert(offsetof(MorphTargetComponent, GlobalWeightScale) == 40, "MorphTargetComponent.GlobalWeightScale at 40");
	static_assert(offsetof(MorphTargetComponent, BlendSpeed) == 44, "MorphTargetComponent.BlendSpeed at 44");
	static_assert(offsetof(MorphTargetComponent, Enabled) == 48, "MorphTargetComponent.Enabled at 48");
	static_assert(offsetof(MorphTargetComponent, OverrideAnimation) == 49, "MorphTargetComponent.OverrideAnimation at 49");
	static_assert(offsetof(MorphTargetComponent, ApplyToShadow) == 50, "MorphTargetComponent.ApplyToShadow at 50");
	static_assert(offsetof(MorphTargetComponent, ActiveChannelCount) == 51, "MorphTargetComponent.ActiveChannelCount at 51");

	struct BoneSocketAttachmentComponent
	{
		uint64_t TargetEntityUuid { 0 };            // 8B  (offset 0: target animated character entity UUID; 0 = parent entity)
		NameId SocketOrBoneName;                    // 4B  (offset 8: skeleton socket name or bone node name, e.g. "Hand.R")
		glm::vec3 LocalPositionOffset { 0.0f };     // 12B (offset 12: local translation offset in socket space)
		glm::vec3 LocalRotationEulerDeg { 0.0f };   // 12B (offset 24: local Euler rotation offset in degrees)
		glm::vec3 LocalScale { 1.0f };              // 12B (offset 36: local scale applied on attachment)
		float BlendWeight { 1.0f };                 // 4B  (offset 48: blend weight [0..1] for smooth equip/drop)
		uint8_t Enabled { 1 };                      // 1B  (offset 52)
		uint8_t InheritScale { 1 };                 // 1B  (offset 53: whether to inherit bone/character scale)
		uint8_t AttachedValid { 0 };                // 1B  (offset 54: runtime readback: 1 if bone/socket resolved)
		uint8_t _Padding[9] { 0 };                  // 9B  (offset 55..64)

		WE_SCHEMA_BODY(World, BoneSocketAttachmentComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Attaches this entity (weapon, prop, VFX, camera) to a named SkeletonSocket or bone on an animated character."))
			WE_FIELD(TargetEntityUuid, UInt64, Id(0x4253434B54475455), Default(0),
				Doc("UUID of the target skinned entity (0 = use parent entity)."));
			WE_FIELD(SocketOrBoneName, Name, Id(0x4253434B4E414D45),
				Doc("SkeletonSocket name or bone node name on the target rig (e.g. Hand.R, Head, WeaponSocket)."));
			WE_FIELD(LocalPositionOffset, Vec3, Id(0x4253434B504F534F),
				Doc("Local position offset in socket/bone space (meters)."));
			WE_FIELD(LocalRotationEulerDeg, Vec3, Id(0x4253434B524F544F),
				Doc("Local Euler rotation offset in socket/bone space (degrees)."));
			WE_FIELD(LocalScale, Vec3, Id(0x4253434B53434C4F),
				Doc("Local scale applied to the attached entity."));
			WE_FIELD(BlendWeight, Float, Id(0x4253434B57474854), Range(0.0f, 1.0f), Default(1.0f),
				Doc("Attachment blend weight [0..1] for smooth weapon equip or release."));
			WE_FIELD(Enabled, UInt8, Id(0x4253434B454E4142), Default(1),
				Doc("Whether socket attachment tracking is active."));
			WE_FIELD(InheritScale, UInt8, Id(0x4253434B494E4853), Default(1),
				Doc("Whether to inherit the target bone/entity scale."));
			WE_FIELD(AttachedValid, UInt8, Id(0x4253434B56414C44), Default(0),
				Doc("Runtime readback: 1 when target bone/socket was resolved and applied."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(BoneSocketAttachmentComponent) == 64, "BoneSocketAttachmentComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<BoneSocketAttachmentComponent>, "BoneSocketAttachmentComponent must be trivially copyable");
	static_assert(offsetof(BoneSocketAttachmentComponent, TargetEntityUuid) == 0, "BoneSocketAttachmentComponent.TargetEntityUuid at 0");
	static_assert(offsetof(BoneSocketAttachmentComponent, SocketOrBoneName) == 8, "BoneSocketAttachmentComponent.SocketOrBoneName at 8");
	static_assert(offsetof(BoneSocketAttachmentComponent, LocalPositionOffset) == 12, "BoneSocketAttachmentComponent.LocalPositionOffset at 12");
	static_assert(offsetof(BoneSocketAttachmentComponent, LocalRotationEulerDeg) == 24, "BoneSocketAttachmentComponent.LocalRotationEulerDeg at 24");
	static_assert(offsetof(BoneSocketAttachmentComponent, LocalScale) == 36, "BoneSocketAttachmentComponent.LocalScale at 36");
	static_assert(offsetof(BoneSocketAttachmentComponent, BlendWeight) == 48, "BoneSocketAttachmentComponent.BlendWeight at 48");
	static_assert(offsetof(BoneSocketAttachmentComponent, Enabled) == 52, "BoneSocketAttachmentComponent.Enabled at 52");
	static_assert(offsetof(BoneSocketAttachmentComponent, InheritScale) == 53, "BoneSocketAttachmentComponent.InheritScale at 53");
	static_assert(offsetof(BoneSocketAttachmentComponent, AttachedValid) == 54, "BoneSocketAttachmentComponent.AttachedValid at 54");

	// A localized volume in mesh bind space. Solver buffers are scene-owned.
	struct DeformableComponent
	{
		glm::vec3 Center { 0.0f };
		glm::vec3 HalfExtents { 0.15f };
		float Density { 1000.0f };
		float BulkModulus { 60000.0f };
		float ShearModulus { 6000.0f };
		float Damping { 12.0f };
		float GravityScale { 1.0f };
		float Pressure { 0.0f };
		float Falloff { 0.35f };
		uint8_t Enabled { 0 };
		uint8_t AnchorFace { 4 };
		uint8_t Substeps { 2 };
		uint8_t Iterations { 6 };

		WE_SCHEMA_BODY(World, DeformableComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"), Doc("Local volume on the original mesh. Coordinates are relative to the bind pose."))
			WE_FIELD(Center, Vec3, Id(0x4445464F524D0001), Doc("Centre of the region in model space, in metres."));
			WE_FIELD(HalfExtents, Vec3, Id(0x4445464F524D0002), Doc("Positive half dimensions of the local volume in metres."));
			WE_FIELD(Density, Float, Id(0x4445464F524D0003), Range(1.0f, 30000.0f), Default(1000.0f), Doc("Rest density in kg/m3."));
			WE_FIELD(BulkModulus, Float, Id(0x4445464F524D0004), Range(1.0f, 100000000.0f), Default(60000.0f), Doc("Bulk modulus in Pa."));
			WE_FIELD(ShearModulus, Float, Id(0x4445464F524D0005), Range(1.0f, 100000000.0f), Default(6000.0f), Doc("Resistance to shear in Pa."));
			WE_FIELD(Damping, Float, Id(0x4445464F524D0006), Range(0.0f, 200.0f), Default(12.0f), Doc("Velocity damping per second."));
			WE_FIELD(GravityScale, Float, Id(0x4445464F524D0007), Range(0.0f, 5.0f), Default(1.0f), Doc("Scale applied to scene gravity."));
			WE_FIELD(Pressure, Float, Id(0x4445464F524D0008), Range(0.0f, 50000.0f), Default(0.0f), Doc("Uniform inward test pressure on the free face, in Pa."));
			WE_FIELD(Falloff, Float, Id(0x4445464F524D0009), Range(0.01f, 1.0f), Default(0.35f), Doc("Fraction of each half extent used to blend into the original surface."));
			WE_FIELD(Enabled, UInt8, Id(0x4445464F524D000A), Default(0), Doc("Allocate and run this local volume."));
			WE_FIELD(AnchorFace, UInt8, Id(0x4445464F524D000B), Range(0, 5), Default(4), Doc("Fixed face in model coordinates: -X, +X, -Y, +Y, -Z, +Z."));
			WE_FIELD(Substeps, UInt8, Id(0x4445464F524D000C), Range(1, 16), Default(2), Doc("Solver substeps per fixed tick."));
			WE_FIELD(Iterations, UInt8, Id(0x4445464F524D000D), Range(1, 32), Default(6), Doc("Constraint iterations per substep."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(DeformableComponent) == 56 && std::is_trivially_copyable_v<DeformableComponent>);
	static_assert(offsetof(DeformableComponent, Center) == 0 && offsetof(DeformableComponent, HalfExtents) == 12
		&& offsetof(DeformableComponent, Density) == 24 && offsetof(DeformableComponent, BulkModulus) == 28
		&& offsetof(DeformableComponent, ShearModulus) == 32 && offsetof(DeformableComponent, Damping) == 36
		&& offsetof(DeformableComponent, GravityScale) == 40 && offsetof(DeformableComponent, Pressure) == 44
		&& offsetof(DeformableComponent, Falloff) == 48 && offsetof(DeformableComponent, Enabled) == 52
		&& offsetof(DeformableComponent, AnchorFace) == 53 && offsetof(DeformableComponent, Substeps) == 54
		&& offsetof(DeformableComponent, Iterations) == 55);

	struct SpringBoneComponent
	{
		NameId RootBone;                            // 4B  (offset 0: root bone of secondary dynamics chain)
		float Stiffness { 18.0f };                  // 4B  (offset 4: Hooke return stiffness)
		float Damping { 0.85f };                    // 4B  (offset 8: velocity damping [0..1])
		float GravityScale { 1.0f };                // 4B  (offset 12: gravity sag multiplier)
		float WindInfluence { 0.6f };               // 4B  (offset 16: coupling to scene LocalWindComponent)
		float MaxAngleDeg { 45.0f };                // 4B  (offset 20: cone angle limit per bone in degrees)
		float ColliderRadius { 0.12f };             // 4B  (offset 24: body self-collision sphere radius in meters)
		glm::vec3 GravityDir { 0.0f, -9.81f, 0.0f };// 12B (offset 28: world gravity vector)
		uint8_t Enabled { 1 };                      // 1B  (offset 40)
		uint8_t ChainDepth { 4 };                   // 1B  (offset 41: max child chain depth 1..16)
		uint8_t ActiveBoneCount { 0 };              // 1B  (offset 42: runtime readback controlled bone count)
		uint8_t CollideWithBody { 1 };              // 1B  (offset 43: prevent penetration through torso sphere)
		float LastTipSpeed { 0.0f };                // 4B  (offset 44: runtime readback tip speed m/s)
		uint8_t _Padding[16] { 0 };                 // 16B (offset 48..64)

		WE_SCHEMA_BODY(World, SpringBoneComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Secondary skeletal spring-chain physics (hair, cape, skirt, accessories) with gravity, wind coupling, and body collision."))
			WE_FIELD(RootBone, Name, Id(0x53505242524F4F54),
				Doc("Root bone name of the dynamic spring chain (e.g. Head, Cape_01, Ponytail)."));
			WE_FIELD(Stiffness, Float, Id(0x5350524253544946), Range(0.0f, 200.0f), Default(18.0f),
				Doc("Spring return stiffness pulling bones toward animated pose."));
			WE_FIELD(Damping, Float, Id(0x5350524244414D50), Range(0.0f, 1.0f), Default(0.85f),
				Doc("Velocity damping ratio [0..1] preventing endless oscillation."));
			WE_FIELD(GravityScale, Float, Id(0x5350524247524156), Range(0.0f, 5.0f), Default(1.0f),
				Doc("Gravity droop multiplier."));
			WE_FIELD(WindInfluence, Float, Id(0x5350524257494E44), Range(0.0f, 5.0f), Default(0.6f),
				Doc("Coupling weight to scene LocalWindComponent wind fields."));
			WE_FIELD(MaxAngleDeg, Float, Id(0x53505242414E474C), Range(1.0f, 120.0f), Default(45.0f),
				Doc("Maximum deflection angle from rest/animated direction per bone (degrees)."));
			WE_FIELD(ColliderRadius, Float, Id(0x5350524243524144), Range(0.0f, 1.0f), Default(0.12f),
				Doc("Collision avoidance sphere radius around character torso (meters)."));
			WE_FIELD(GravityDir, Vec3, Id(0x5350524247444952),
				Doc("World-space gravity acceleration vector (m/s^2)."));
			WE_FIELD(Enabled, UInt8, Id(0x53505242454E4142), Default(1),
				Doc("Enable or disable spring bone simulation."));
			WE_FIELD(ChainDepth, UInt8, Id(0x5350524244505448), Range(1, 16), Default(4),
				Doc("Maximum recursive bone chain depth below RootBone."));
			WE_FIELD(ActiveBoneCount, UInt8, Id(0x5350524241435456), Default(0),
				Doc("Runtime readback: number of simulated spring bones."));
			WE_FIELD(CollideWithBody, UInt8, Id(0x53505242434F4C4C), Default(1),
				Doc("Prevent spring chain tips from penetrating character torso collider."));
			WE_FIELD(LastTipSpeed, Float, Id(0x5350524253504544), Default(0.0f),
				Doc("Runtime readback: current tip velocity magnitude (m/s)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SpringBoneComponent) == 64, "SpringBoneComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<SpringBoneComponent>, "SpringBoneComponent must be trivially copyable");
	static_assert(offsetof(SpringBoneComponent, RootBone) == 0, "SpringBoneComponent.RootBone at 0");
	static_assert(offsetof(SpringBoneComponent, Stiffness) == 4, "SpringBoneComponent.Stiffness at 4");
	static_assert(offsetof(SpringBoneComponent, Damping) == 8, "SpringBoneComponent.Damping at 8");
	static_assert(offsetof(SpringBoneComponent, GravityScale) == 12, "SpringBoneComponent.GravityScale at 12");
	static_assert(offsetof(SpringBoneComponent, WindInfluence) == 16, "SpringBoneComponent.WindInfluence at 16");
	static_assert(offsetof(SpringBoneComponent, MaxAngleDeg) == 20, "SpringBoneComponent.MaxAngleDeg at 20");
	static_assert(offsetof(SpringBoneComponent, ColliderRadius) == 24, "SpringBoneComponent.ColliderRadius at 24");
	static_assert(offsetof(SpringBoneComponent, GravityDir) == 28, "SpringBoneComponent.GravityDir at 28");
	static_assert(offsetof(SpringBoneComponent, Enabled) == 40, "SpringBoneComponent.Enabled at 40");
	static_assert(offsetof(SpringBoneComponent, ChainDepth) == 41, "SpringBoneComponent.ChainDepth at 41");
	static_assert(offsetof(SpringBoneComponent, ActiveBoneCount) == 42, "SpringBoneComponent.ActiveBoneCount at 42");
	static_assert(offsetof(SpringBoneComponent, CollideWithBody) == 43, "SpringBoneComponent.CollideWithBody at 43");
	static_assert(offsetof(SpringBoneComponent, LastTipSpeed) == 44, "SpringBoneComponent.LastTipSpeed at 44");

	struct AimIkComponent
	{
		uint64_t TargetEntityUuid { 0 };            // 8B  (offset 0: optional look-at/aim target entity UUID)
		glm::vec3 TargetWorldPos { 0.0f, 1.5f, 5.0f }; // 12B (offset 8: world target position when TargetEntityUuid==0)
		NameId AimBone;                             // 4B  (offset 20: primary aim bone, e.g. Head or Spine2)
		float Weight { 1.0f };                      // 4B  (offset 24: overall IK blend weight [0..1])
		float MaxYawDeg { 70.0f };                  // 4B  (offset 28: anatomical horizontal yaw limit in degrees)
		float MaxPitchDeg { 45.0f };                // 4B  (offset 32: anatomical vertical pitch limit in degrees)
		float SmoothSpeed { 10.0f };                // 4B  (offset 36: exponential smoothing rate 1/s)
		uint8_t Enabled { 1 };                      // 1B  (offset 40)
		uint8_t SpineChainLength { 3 };             // 1B  (offset 41: hierarchical bone distribution count 1..5)
		uint8_t _Padding[22] { 0 };                 // 22B (offset 42..64)

		WE_SCHEMA_BODY(World, AimIkComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Hierarchical Look-At / Aim IK solver distributing yaw/pitch across head, neck, and spine within anatomical limits."))
			WE_FIELD(TargetEntityUuid, UInt64, Id(0x41494D4954475455), Default(0),
				Doc("Optional target entity UUID to look/aim at (0 = use TargetWorldPos)."));
			WE_FIELD(TargetWorldPos, Vec3, Id(0x41494D4954504F53),
				Doc("World-space look-at/aim target point used when TargetEntityUuid is 0."));
			WE_FIELD(AimBone, Name, Id(0x41494D49424F4E45),
				Doc("Primary aiming bone (default Head if empty); parent spine bones share distributed rotation."));
			WE_FIELD(Weight, Float, Id(0x41494D4957474854), Range(0.0f, 1.0f), Default(1.0f),
				Doc("Overall Aim IK blend weight [0..1]."));
			WE_FIELD(MaxYawDeg, Float, Id(0x41494D495941574C), Range(0.0f, 150.0f), Default(70.0f),
				Doc("Maximum horizontal yaw rotation limit (degrees)."));
			WE_FIELD(MaxPitchDeg, Float, Id(0x41494D4950544348), Range(0.0f, 89.0f), Default(45.0f),
				Doc("Maximum vertical pitch rotation limit (degrees)."));
			WE_FIELD(SmoothSpeed, Float, Id(0x41494D49534D5448), Range(0.0f, 60.0f), Default(10.0f),
				Doc("Angular tracking smoothing speed (1/s; 0 = instant)."));
			WE_FIELD(Enabled, UInt8, Id(0x41494D49454E4142), Default(1),
				Doc("Enable or disable Aim/Look-At IK."));
			WE_FIELD(SpineChainLength, UInt8, Id(0x41494D4943484E4C), Range(1, 5), Default(3),
				Doc("Number of parent bones sharing the aim rotation (e.g. 3 = Head + Neck + Chest)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(AimIkComponent) == 64, "AimIkComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<AimIkComponent>, "AimIkComponent must be trivially copyable");
	static_assert(offsetof(AimIkComponent, TargetEntityUuid) == 0, "AimIkComponent.TargetEntityUuid at 0");
	static_assert(offsetof(AimIkComponent, TargetWorldPos) == 8, "AimIkComponent.TargetWorldPos at 8");
	static_assert(offsetof(AimIkComponent, AimBone) == 20, "AimIkComponent.AimBone at 20");
	static_assert(offsetof(AimIkComponent, Weight) == 24, "AimIkComponent.Weight at 24");
	static_assert(offsetof(AimIkComponent, MaxYawDeg) == 28, "AimIkComponent.MaxYawDeg at 28");
	static_assert(offsetof(AimIkComponent, MaxPitchDeg) == 32, "AimIkComponent.MaxPitchDeg at 32");
	static_assert(offsetof(AimIkComponent, SmoothSpeed) == 36, "AimIkComponent.SmoothSpeed at 36");
	static_assert(offsetof(AimIkComponent, Enabled) == 40, "AimIkComponent.Enabled at 40");
	static_assert(offsetof(AimIkComponent, SpineChainLength) == 41, "AimIkComponent.SpineChainLength at 41");

	struct SequencerComponent
	{
		AssetRef SequenceAsset;                  // 16B (offset 0: .wseq cinematic timeline asset)
		float CurrentTime { 0.0f };              // 4B  (offset 16: current timeline playhead in seconds)
		float PlaybackSpeed { 1.0f };            // 4B  (offset 20: playback speed multiplier)
		float Duration { 0.0f };                 // 4B  (offset 24: runtime readback sequence duration in seconds)
		uint32_t ActiveTrackCount { 0 };         // 4B  (offset 28: runtime readback number of active tracks)
		uint8_t Playing { 0 };                   // 1B  (offset 32: 1 = playing, 0 = paused/stopped)
		uint8_t Loop { 0 };                      // 1B  (offset 33: loop sequence upon reaching Duration)
		uint8_t AutoPlay { 1 };                  // 1B  (offset 34: auto-start when entering Play/Runtime)
		uint8_t Loaded { 0 };                    // 1B  (offset 35: runtime readback: 1 if .wseq loaded)
		uint8_t _Padding[28] { 0 };              // 28B (offset 36..64)

		WE_SCHEMA_BODY(World, SequencerComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Cinematic non-linear Sequencer player driving multi-track transforms, skeletal clips, morph targets, cameras, lights, and events (.wseq)."))
			WE_FIELD(SequenceAsset, Asset, Id(0x5345515541535354), Of("Sequence"),
				Doc("Reference to the .wseq cinematic sequence asset."));
			WE_FIELD(CurrentTime, Float, Id(0x5345515554494D45), Range(0.0f, 3600.0f), Default(0.0f),
				Doc("Current playhead time along the timeline (seconds)."));
			WE_FIELD(PlaybackSpeed, Float, Id(0x5345515553504544), Range(0.0f, 10.0f), Default(1.0f),
				Doc("Playback speed multiplier."));
			WE_FIELD(Duration, Float, Id(0x5345515544555241), Default(0.0f),
				Doc("Runtime readback: total duration of loaded sequence (seconds)."));
			WE_FIELD(ActiveTrackCount, UInt32, Id(0x5345515554524B43), Default(0),
				Doc("Runtime readback: count of active timeline tracks."));
			WE_FIELD(Playing, UInt8, Id(0x53455155504C4159), Default(0),
				Doc("Whether the sequence playhead is advancing."));
			WE_FIELD(Loop, UInt8, Id(0x534551554C4F4F50), Default(0),
				Doc("Loop playback when reaching the end."));
			WE_FIELD(AutoPlay, UInt8, Id(0x534551554155544F), Default(1),
				Doc("Automatically start playback on Runtime/Play start."));
			WE_FIELD(Loaded, UInt8, Id(0x534551554C4F4144), Default(0),
				Doc("Runtime readback: 1 when the .wseq asset is successfully loaded."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SequencerComponent) == 64, "SequencerComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<SequencerComponent>, "SequencerComponent must be trivially copyable");
	static_assert(offsetof(SequencerComponent, SequenceAsset) == 0, "SequencerComponent.SequenceAsset at 0");
	static_assert(offsetof(SequencerComponent, CurrentTime) == 16, "SequencerComponent.CurrentTime at 16");
	static_assert(offsetof(SequencerComponent, PlaybackSpeed) == 20, "SequencerComponent.PlaybackSpeed at 20");
	static_assert(offsetof(SequencerComponent, Duration) == 24, "SequencerComponent.Duration at 24");
	static_assert(offsetof(SequencerComponent, ActiveTrackCount) == 28, "SequencerComponent.ActiveTrackCount at 28");

	struct FabrikIkComponent
	{
		uint64_t TargetEntityUuid { 0 };                 // 8B  (offset 0: optional target entity UUID; 0 = use TargetWorldPos)
		glm::vec3 TargetWorldPos { 0.0f, 1.25f, 0.75f }; // 12B (offset 8: world reach target when TargetEntityUuid==0)
		NameId RootBone;                                 // 4B  (offset 20: root bone of multi-bone FABRIK chain, e.g. UpperArm.R)
		NameId TipBone;                                  // 4B  (offset 24: end-effector tip bone, e.g. Hand.R)
		float Weight { 1.0f };                           // 4B  (offset 28: blend weight [0..1])
		float Tolerance { 0.005f };                      // 4B  (offset 32: convergence distance tolerance in meters)
		float LastErrorDist { 0.0f };                    // 4B  (offset 36: runtime readback end-effector error in meters)
		uint8_t MaxIterations { 12 };                    // 1B  (offset 40: FABRIK iteration budget [1..32])
		uint8_t Enabled { 1 };                           // 1B  (offset 41: enable toggle)
		uint8_t ReachedTarget { 0 };                     // 1B  (offset 42: runtime readback 1 if within Tolerance)
		uint8_t ActiveChainBones { 0 };                  // 1B  (offset 43: runtime readback bone count in solved chain)
		uint8_t _Padding[20] { 0 };                      // 20B (offset 44..64)

		WE_SCHEMA_BODY(World, FabrikIkComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Multi-bone Forward And Backward Reaching Inverse Kinematics (FABRIK) solver preserving bone lengths along arbitrary chains."))
			WE_FIELD(TargetEntityUuid, UInt64, Id(0x4641425254475455), Default(0),
				Doc("Optional target entity UUID to reach toward (0 uses TargetWorldPos)."));
			WE_FIELD(TargetWorldPos, Vec3, Id(0x4641425254504F53),
				Doc("World-space reach target position when TargetEntityUuid is 0."));
			WE_FIELD(RootBone, Name, Id(0x46414252524F4F54),
				Doc("Root bone name of the FABRIK chain (e.g. UpperArm.R or Spine1)."));
			WE_FIELD(TipBone, Name, Id(0x4641425254495042),
				Doc("End-effector tip bone name (e.g. Hand.R or Head)."));
			WE_FIELD(Weight, Float, Id(0x4641425257474854), Range(0.0f, 1.0f), Default(1.0f),
				Doc("Blend weight between animated pose and FABRIK solved pose [0..1]."));
			WE_FIELD(Tolerance, Float, Id(0x46414252544F4C45), Range(0.0005f, 0.25f), Default(0.005f),
				Doc("Convergence tolerance distance in meters."));
			WE_FIELD(LastErrorDist, Float, Id(0x4641425245525244), ReadOnly, Default(0.0f),
				Doc("Runtime readback: post-solve distance from tip bone to target (meters)."));
			WE_FIELD(MaxIterations, UInt8, Id(0x4641425249544552), Range(1, 32), Default(12),
				Doc("Maximum forward/backward FABRIK iterations per frame."));
			WE_FIELD(Enabled, UInt8, Id(0x46414252454E4142), Default(1),
				Doc("Enable or disable FABRIK chain solving."));
			WE_FIELD(ReachedTarget, UInt8, Id(0x4641425252434844), ReadOnly, Default(0),
				Doc("Runtime readback: 1 when end-effector is within Tolerance of target."));
			WE_FIELD(ActiveChainBones, UInt8, Id(0x4641425243484E43), ReadOnly, Default(0),
				Doc("Runtime readback: number of bones in the resolved FABRIK chain."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(FabrikIkComponent) == 64, "FabrikIkComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<FabrikIkComponent>, "FabrikIkComponent must be trivially copyable");
	static_assert(offsetof(FabrikIkComponent, TargetEntityUuid) == 0, "FabrikIkComponent.TargetEntityUuid at 0");
	static_assert(offsetof(FabrikIkComponent, TargetWorldPos) == 8, "FabrikIkComponent.TargetWorldPos at 8");
	static_assert(offsetof(FabrikIkComponent, RootBone) == 20, "FabrikIkComponent.RootBone at 20");
	static_assert(offsetof(FabrikIkComponent, TipBone) == 24, "FabrikIkComponent.TipBone at 24");
	static_assert(offsetof(FabrikIkComponent, Weight) == 28, "FabrikIkComponent.Weight at 28");
	static_assert(offsetof(FabrikIkComponent, Tolerance) == 32, "FabrikIkComponent.Tolerance at 32");
	static_assert(offsetof(FabrikIkComponent, LastErrorDist) == 36, "FabrikIkComponent.LastErrorDist at 36");
	static_assert(offsetof(FabrikIkComponent, MaxIterations) == 40, "FabrikIkComponent.MaxIterations at 40");
	static_assert(offsetof(FabrikIkComponent, Enabled) == 41, "FabrikIkComponent.Enabled at 41");
	static_assert(offsetof(FabrikIkComponent, ReachedTarget) == 42, "FabrikIkComponent.ReachedTarget at 42");
	static_assert(offsetof(FabrikIkComponent, ActiveChainBones) == 43, "FabrikIkComponent.ActiveChainBones at 43");

	struct MotionMatchingComponent
	{
		AssetRef DatabaseAsset;                         // 16B (offset 0: .wmm motion matching database asset)
		glm::vec3 DesiredVelocity { 0.0f, 0.0f, 0.0f }; // 12B (offset 16: desired world-space locomotion velocity in m/s)
		float DesiredFacingDeg { 0.0f };                // 4B  (offset 28: desired facing yaw in degrees)
		float InertialBlendDuration { 0.20f };          // 4B  (offset 32: C2 quintic inertialization duration in seconds)
		float TrajectoryWeight { 1.4f };                // 4B  (offset 36: future trajectory matching cost weight)
		float PoseWeight { 0.85f };                     // 4B  (offset 40: foot pose/velocity continuity weight)
		float LastMatchCost { 0.0f };                   // 4B  (offset 44: runtime readback normalized Z-score match cost)
		float CurrentClipTime { 0.0f };                 // 4B  (offset 48: runtime readback active clip time in seconds)
		int32_t ActiveClipIndex { -1 };                 // 4B  (offset 52: runtime readback matched clip index in database)
		uint32_t TotalPoseCount { 0 };                  // 4B  (offset 56: runtime readback total indexed poses in database)
		uint8_t Enabled { 1 };                          // 1B  (offset 60: enable motion matching)
		uint8_t AutoFromVelocity { 1 };                 // 1B  (offset 61: read VelocityComponent/RigidBody when DesiredVelocity is 0)
		uint8_t DatabaseLoaded { 0 };                   // 1B  (offset 62: runtime readback 1 when .wmm database is built)
		uint8_t _Padding { 0 };                         // 1B  (offset 63)

		WE_SCHEMA_BODY(World, MotionMatchingComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("27-dim Z-score Motion Matching locomotion controller driving skeletal poses from a .wmm clip database with quintic PoseInertializer blending."))
			WE_FIELD(DatabaseAsset, Asset, Id(0x4D4D415444424153), Of("MotionMatching"),
				Doc("Reference to the .wmm motion matching database asset."));
			WE_FIELD(DesiredVelocity, Vec3, Id(0x4D4D41544456454C),
				Doc("Desired world-space locomotion velocity in m/s (drives predicted trajectory)."));
			WE_FIELD(DesiredFacingDeg, Float, Id(0x4D4D415446414345), Range(0.0f, 360.0f), Default(0.0f),
				Doc("Desired character facing yaw angle in degrees."));
			WE_FIELD(InertialBlendDuration, Float, Id(0x4D4D4154494E5254), Range(0.05f, 0.8f), Default(0.20f),
				Doc("PoseInertializer quintic transition duration when switching clips (seconds)."));
			WE_FIELD(TrajectoryWeight, Float, Id(0x4D4D41545452414A), Range(0.0f, 5.0f), Default(1.4f),
				Doc("Weight of future trajectory position matching in the 27-dim feature search."));
			WE_FIELD(PoseWeight, Float, Id(0x4D4D4154504F5345), Range(0.0f, 5.0f), Default(0.85f),
				Doc("Weight of foot position/velocity pose continuity matching."));
			WE_FIELD(LastMatchCost, Float, Id(0x4D4D4154434F5354), ReadOnly, Default(0.0f),
				Doc("Runtime readback: best candidate normalized matching cost."));
			WE_FIELD(CurrentClipTime, Float, Id(0x4D4D41544354494D), ReadOnly, Default(0.0f),
				Doc("Runtime readback: current playback time inside matched clip (seconds)."));
			WE_FIELD(ActiveClipIndex, Int32, Id(0x4D4D4154434C4950), ReadOnly, Default(-1),
				Doc("Runtime readback: active matched clip index inside database."));
			WE_FIELD(TotalPoseCount, UInt32, Id(0x4D4D415450434E54), ReadOnly, Default(0),
				Doc("Runtime readback: total indexed motion candidate poses in database."));
			WE_FIELD(Enabled, UInt8, Id(0x4D4D4154454E4142), Default(1),
				Doc("Enable or disable Motion Matching pose evaluation."));
			WE_FIELD(AutoFromVelocity, UInt8, Id(0x4D4D41544155544F), Default(1),
				Doc("When 1 and DesiredVelocity is zero, read velocity from VelocityComponent or RigidBody3DComponent."));
			WE_FIELD(DatabaseLoaded, UInt8, Id(0x4D4D41544C4F4144), ReadOnly, Default(0),
				Doc("Runtime readback: 1 when the .wmm database is built and ready."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(MotionMatchingComponent) == 64, "MotionMatchingComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<MotionMatchingComponent>, "MotionMatchingComponent must be trivially copyable");
	static_assert(offsetof(MotionMatchingComponent, DatabaseAsset) == 0, "MotionMatchingComponent.DatabaseAsset at 0");
	static_assert(offsetof(MotionMatchingComponent, DesiredVelocity) == 16, "MotionMatchingComponent.DesiredVelocity at 16");
	static_assert(offsetof(MotionMatchingComponent, DesiredFacingDeg) == 28, "MotionMatchingComponent.DesiredFacingDeg at 28");
	static_assert(offsetof(MotionMatchingComponent, InertialBlendDuration) == 32, "MotionMatchingComponent.InertialBlendDuration at 32");
	static_assert(offsetof(MotionMatchingComponent, TrajectoryWeight) == 36, "MotionMatchingComponent.TrajectoryWeight at 36");
	static_assert(offsetof(MotionMatchingComponent, PoseWeight) == 40, "MotionMatchingComponent.PoseWeight at 40");
	static_assert(offsetof(MotionMatchingComponent, LastMatchCost) == 44, "MotionMatchingComponent.LastMatchCost at 44");
	static_assert(offsetof(MotionMatchingComponent, CurrentClipTime) == 48, "MotionMatchingComponent.CurrentClipTime at 48");
	static_assert(offsetof(MotionMatchingComponent, ActiveClipIndex) == 52, "MotionMatchingComponent.ActiveClipIndex at 52");
	static_assert(offsetof(MotionMatchingComponent, TotalPoseCount) == 56, "MotionMatchingComponent.TotalPoseCount at 56");
	static_assert(offsetof(MotionMatchingComponent, Enabled) == 60, "MotionMatchingComponent.Enabled at 60");
	static_assert(offsetof(MotionMatchingComponent, AutoFromVelocity) == 61, "MotionMatchingComponent.AutoFromVelocity at 61");
	static_assert(offsetof(MotionMatchingComponent, DatabaseLoaded) == 62, "MotionMatchingComponent.DatabaseLoaded at 62");
	static_assert(offsetof(SequencerComponent, Playing) == 32, "SequencerComponent.Playing at 32");
	static_assert(offsetof(SequencerComponent, Loop) == 33, "SequencerComponent.Loop at 33");
	static_assert(offsetof(SequencerComponent, AutoPlay) == 34, "SequencerComponent.AutoPlay at 34");
	static_assert(offsetof(SequencerComponent, Loaded) == 35, "SequencerComponent.Loaded at 35");

	struct PoseSpaceDeformerComponent
	{
		AssetRef PsdAsset;                          // 16B (offset 0: .wpsd pose-space RBF deformer asset)
		float KernelSigmaDeg { 35.0f };             // 4B  (offset 16: RBF angular falloff width in degrees)
		float Weight { 1.0f };                      // 4B  (offset 20: overall corrective morph blend weight)
		float SmoothSpeed { 15.0f };                // 4B  (offset 24: temporal smoothing rate 1/s)
		float MaxCorrectiveWeight { 0.0f };         // 4B  (offset 28: runtime readback peak corrective weight)
		NameId DriverBone0;                         // 4B  (offset 32: procedural driver bone 0 fallback, e.g. UpperArm.L)
		NameId DriverBone1;                         // 4B  (offset 36: procedural driver bone 1 fallback, e.g. UpperArm.R)
		uint8_t TargetMorphSlot0 { 0 };             // 1B  (offset 40: MorphTargetComponent slot 0..7 driven by DriverBone0)
		uint8_t TargetMorphSlot1 { 1 };             // 1B  (offset 41: MorphTargetComponent slot 0..7 driven by DriverBone1)
		uint8_t KernelType { 0 };                   // 1B  (offset 42: 0 = Gaussian RBF, 1 = ThinPlateSpline RBF)
		uint8_t Enabled { 1 };                      // 1B  (offset 43: enable toggle)
		uint8_t ActivePoseCount { 0 };              // 1B  (offset 44: runtime readback count of active RBF sample poses)
		uint8_t _Padding[19] { 0 };                 // 19B (offset 45..64)

		WE_SCHEMA_BODY(World, PoseSpaceDeformerComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Radial Basis Function (RBF) Pose-Space Deformer driving corrective MorphTarget channels from skeletal joint swing/twist angles (.wpsd)."))
			WE_FIELD(PsdAsset, Asset, Id(0x5053444341535354), Of("PoseSpaceDeformer"),
				Doc("Optional .wpsd RBF pose-space corrective asset (falls back to DriverBone0/1 when empty)."));
			WE_FIELD(KernelSigmaDeg, Float, Id(0x505344435349474D), Range(5.0f, 180.0f), Default(35.0f),
				Doc("Angular RBF Gaussian/TPS kernel width in degrees."));
			WE_FIELD(Weight, Float, Id(0x5053444357474854), Range(0.0f, 2.0f), Default(1.0f),
				Doc("Overall corrective morph weight multiplier."));
			WE_FIELD(SmoothSpeed, Float, Id(0x50534443534D5448), Range(0.0f, 60.0f), Default(15.0f),
				Doc("Exponential smoothing speed for corrective weights (1/s, 0 = instant)."));
			WE_FIELD(MaxCorrectiveWeight, Float, Id(0x505344434D415857), ReadOnly, Default(0.0f),
				Doc("Runtime readback: peak evaluated corrective morph weight this frame."));
			WE_FIELD(DriverBone0, Name, Id(0x5053444344525630),
				Doc("Primary procedural joint driver bone when no .wpsd asset is assigned (e.g. UpperArm.L)."));
			WE_FIELD(DriverBone1, Name, Id(0x5053444344525631),
				Doc("Secondary procedural joint driver bone when no .wpsd asset is assigned (e.g. UpperArm.R)."));
			WE_FIELD(TargetMorphSlot0, UInt8, Id(0x50534443534C5430), Range(0, 7), Default(0),
				Doc("Target MorphTargetComponent channel slot [0..7] driven by DriverBone0."));
			WE_FIELD(TargetMorphSlot1, UInt8, Id(0x50534443534C5431), Range(0, 7), Default(1),
				Doc("Target MorphTargetComponent channel slot [0..7] driven by DriverBone1."));
			WE_FIELD(KernelType, UInt8, Id(0x505344434B524E4C), Range(0, 1), Default(0),
				Doc("RBF interpolation kernel: 0 = Gaussian, 1 = Thin-Plate Biharmonic."));
			WE_FIELD(Enabled, UInt8, Id(0x50534443454E4142), Default(1),
				Doc("Enable or disable RBF pose-space corrective deformation."));
			WE_FIELD(ActivePoseCount, UInt8, Id(0x5053444350434E54), ReadOnly, Default(0),
				Doc("Runtime readback: number of solved RBF sample poses."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PoseSpaceDeformerComponent) == 64, "PoseSpaceDeformerComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<PoseSpaceDeformerComponent>, "PoseSpaceDeformerComponent must be trivially copyable");
	static_assert(offsetof(PoseSpaceDeformerComponent, PsdAsset) == 0, "PoseSpaceDeformerComponent.PsdAsset at 0");
	static_assert(offsetof(PoseSpaceDeformerComponent, KernelSigmaDeg) == 16, "PoseSpaceDeformerComponent.KernelSigmaDeg at 16");
	static_assert(offsetof(PoseSpaceDeformerComponent, Weight) == 20, "PoseSpaceDeformerComponent.Weight at 20");
	static_assert(offsetof(PoseSpaceDeformerComponent, SmoothSpeed) == 24, "PoseSpaceDeformerComponent.SmoothSpeed at 24");
	static_assert(offsetof(PoseSpaceDeformerComponent, MaxCorrectiveWeight) == 28, "PoseSpaceDeformerComponent.MaxCorrectiveWeight at 28");
	static_assert(offsetof(PoseSpaceDeformerComponent, DriverBone0) == 32, "PoseSpaceDeformerComponent.DriverBone0 at 32");
	static_assert(offsetof(PoseSpaceDeformerComponent, DriverBone1) == 36, "PoseSpaceDeformerComponent.DriverBone1 at 36");
	static_assert(offsetof(PoseSpaceDeformerComponent, TargetMorphSlot0) == 40, "PoseSpaceDeformerComponent.TargetMorphSlot0 at 40");
	static_assert(offsetof(PoseSpaceDeformerComponent, TargetMorphSlot1) == 41, "PoseSpaceDeformerComponent.TargetMorphSlot1 at 41");
	static_assert(offsetof(PoseSpaceDeformerComponent, KernelType) == 42, "PoseSpaceDeformerComponent.KernelType at 42");
	static_assert(offsetof(PoseSpaceDeformerComponent, Enabled) == 43, "PoseSpaceDeformerComponent.Enabled at 43");
	static_assert(offsetof(PoseSpaceDeformerComponent, ActivePoseCount) == 44, "PoseSpaceDeformerComponent.ActivePoseCount at 44");

	struct ClothComponent
	{
		AssetRef Fabric {};
		AssetRef Material {};
		uint64_t TargetEntityUuid { 0 };
		float Width { 1.6f };
		float Length { 1.2f };
		float WindScale { 1.0f };
		int32_t TargetSubmesh { -1 };
		uint8_t Columns { 33 };
		uint8_t Rows { 33 };
		uint8_t Shape { 0 };
		uint8_t Preset { 2 };
		uint8_t Enabled { 1 };
		uint8_t Detail { 4 };
		uint8_t DebugView { 0 };
		uint8_t AutoLod { 1 };

		WE_SCHEMA_BODY(World, ClothComponent, Component)
			WE_SCHEMA_META(Category("Physics"), Doc("Real-time fabric geometry, binding and display."))
			WE_FIELD(Fabric, Asset, Id(0x434C4F54480001), Of("Cloth"), Doc("Editable cloth asset. Empty uses the procedural preset."));
			WE_FIELD(Material, Asset, Id(0x434C4F54480002), Of("Material"), Doc("Double-sided fabric material override."));
			WE_FIELD(TargetEntityUuid, UInt64, Id(0x434C4F54480003), Default(0), Doc("Animated binding target. Zero uses the owner."));
			WE_FIELD(Width, Float, Id(0x434C4F54480004), Range(0.05f, 100.0f), Default(1.6f), Doc("Unscaled width in metres."));
			WE_FIELD(Length, Float, Id(0x434C4F54480005), Range(0.05f, 100.0f), Default(1.2f), Doc("Unscaled drop or depth in metres."));
			WE_FIELD(WindScale, Float, Id(0x434C4F54480006), Range(0.0f, 5.0f), Default(1.0f), Doc("Coupling to weather and local wind."));
			WE_FIELD(TargetSubmesh, Int32, Id(0x434C4F54480007), Default(-1), Doc("Source mesh submesh for the custom preset."));
			WE_FIELD(Columns, UInt8, Id(0x434C4F54480008), Range(3, 128), Default(33), Doc("Simulation grid columns."));
			WE_FIELD(Rows, UInt8, Id(0x434C4F54480009), Range(3, 128), Default(33), Doc("Simulation grid rows."));
			WE_FIELD(Shape, UInt8, Id(0x434C4F5448000A), Range(0, 7), Default(0), Doc("0 curtain, 1 flag, 2 cape, 3 skirt, 4 tablecloth, 5 cargo net, 6 custom mesh, 7 scarf."));
			WE_FIELD(Preset, UInt8, Id(0x434C4F5448000B), Range(0, 5), Default(2), Doc("0 silk, 1 cotton, 2 linen, 3 denim, 4 leather, 5 canvas."));
			WE_FIELD(Enabled, UInt8, Id(0x434C4F5448000C), Default(1), Doc("Enable simulation."));
			WE_FIELD(Detail, UInt8, Id(0x434C4F5448000D), Range(1, 6), Default(4), Doc("Render subdivision factor along each triangle edge."));
			WE_FIELD(DebugView, UInt8, Id(0x434C4F5448000E), Range(0, 6), Default(0), Doc("0 off, 1 topology, 2 pins, 3 stress, 4 collision, 5 contacts, 6 weights."));
			WE_FIELD(AutoLod, UInt8, Id(0x434C4F5448000F), Default(1), Doc("Adapt visual detail and secondary simulation at distance."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ClothComponent) == 64 && std::is_trivially_copyable_v<ClothComponent>);
	static_assert(offsetof(ClothComponent, Fabric) == 0);
	static_assert(offsetof(ClothComponent, Material) == 16);
	static_assert(offsetof(ClothComponent, TargetEntityUuid) == 32);
	static_assert(offsetof(ClothComponent, Width) == 40);
	static_assert(offsetof(ClothComponent, Length) == 44);
	static_assert(offsetof(ClothComponent, WindScale) == 48);
	static_assert(offsetof(ClothComponent, TargetSubmesh) == 52);
	static_assert(offsetof(ClothComponent, Columns) == 56);
	static_assert(offsetof(ClothComponent, Rows) == 57);
	static_assert(offsetof(ClothComponent, Shape) == 58);
	static_assert(offsetof(ClothComponent, Preset) == 59);
	static_assert(offsetof(ClothComponent, Enabled) == 60);
	static_assert(offsetof(ClothComponent, Detail) == 61);
	static_assert(offsetof(ClothComponent, DebugView) == 62);
	static_assert(offsetof(ClothComponent, AutoLod) == 63);

	struct ClothInteractionComponent
	{
		float Density { 0.24f };
		float WarpCompliance { 0.0000001f };
		float WeftCompliance { 0.0000002f };
		float ShearCompliance { 0.00003f };
		float BendCompliance { 0.004f };
		float Damping { 1.5f };
		float Friction { 0.45f };
		float Thickness { 0.003f };
		float TearStrain { 0.45f };
		float AirDrag { 1.0f };
		float GravityScale { 1.0f };
		float CapsuleRadius { 0.09f };
		uint32_t CollisionGroup { 1 };
		uint8_t CollideSkeleton { 1 };
		uint8_t CollideWorld { 1 };
		uint8_t SelfCollision { 1 };
		uint8_t InterCollision { 1 };
		uint8_t TwoWay { 0 };
		uint8_t Tearing { 0 };
		uint8_t Cutting { 0 };
		uint8_t Substeps { 4 };
		uint8_t Iterations { 2 };
		uint8_t OverrideMaterial { 0 };
		uint8_t Enabled { 1 };
		uint8_t AllowGrab { 1 };

		WE_SCHEMA_BODY(World, ClothInteractionComponent, Component)
			WE_SCHEMA_META(Category("Physics"), Doc("Cloth contact, fabric overrides and interactive destruction."))
			WE_FIELD(Density, Float, Id(0x434C4F54490001), Range(0.01f, 5.0f), Default(0.24f), Doc("Mass per surface area in kg/m2."));
			WE_FIELD(WarpCompliance, Float, Id(0x434C4F54490002), Range(0.0f, 0.01f), Default(0.0000001f), Doc("Warp stretch compliance."));
			WE_FIELD(WeftCompliance, Float, Id(0x434C4F54490003), Range(0.0f, 0.01f), Default(0.0000002f), Doc("Weft stretch compliance."));
			WE_FIELD(ShearCompliance, Float, Id(0x434C4F54490004), Range(0.0f, 0.1f), Default(0.00003f), Doc("In-plane shear compliance."));
			WE_FIELD(BendCompliance, Float, Id(0x434C4F54490005), Range(0.0f, 1.0f), Default(0.004f), Doc("Dihedral bending compliance."));
			WE_FIELD(Damping, Float, Id(0x434C4F54490006), Range(0.0f, 30.0f), Default(1.5f), Doc("Velocity damping per second."));
			WE_FIELD(Friction, Float, Id(0x434C4F54490007), Range(0.0f, 2.0f), Default(0.45f), Doc("Contact friction coefficient."));
			WE_FIELD(Thickness, Float, Id(0x434C4F54490008), Range(0.0001f, 0.1f), Default(0.003f), Doc("Collision thickness in metres."));
			WE_FIELD(TearStrain, Float, Id(0x434C4F54490009), Range(0.01f, 5.0f), Default(0.45f), Doc("Tensile strain threshold for tearing."));
			WE_FIELD(AirDrag, Float, Id(0x434C4F5449000A), Range(0.0f, 5.0f), Default(1.0f), Doc("Aerodynamic drag coefficient."));
			WE_FIELD(GravityScale, Float, Id(0x434C4F5449000B), Range(0.0f, 5.0f), Default(1.0f), Doc("Scene gravity scale."));
			WE_FIELD(CapsuleRadius, Float, Id(0x434C4F5449000C), Range(0.005f, 1.0f), Default(0.09f), Doc("Base bone collider radius in metres."));
			WE_FIELD(CollisionGroup, UInt32, Id(0x434C4F5449000D), Default(1), Doc("Bit mask for inter-cloth collision."));
			WE_FIELD(CollideSkeleton, UInt8, Id(0x434C4F5449000E), Default(1), Doc("Enable skeletal collision."));
			WE_FIELD(CollideWorld, UInt8, Id(0x434C4F5449000F), Default(1), Doc("Enable rigid and terrain collisions."));
			WE_FIELD(SelfCollision, UInt8, Id(0x434C4F54490010), Default(1), Doc("Prevent self intersection."));
			WE_FIELD(InterCollision, UInt8, Id(0x434C4F54490011), Default(1), Doc("Collide with other cloth layers."));
			WE_FIELD(TwoWay, UInt8, Id(0x434C4F54490012), Default(0), Doc("Transfer impulses to dynamic bodies at their contact points."));
			WE_FIELD(Tearing, UInt8, Id(0x434C4F54490013), Default(0), Doc("Allow stress to split the mesh."));
			WE_FIELD(Cutting, UInt8, Id(0x434C4F54490014), Default(0), Doc("Allow cutting strokes."));
			WE_FIELD(Substeps, UInt8, Id(0x434C4F54490015), Range(1, 12), Default(4), Doc("Substeps per fixed tick."));
			WE_FIELD(Iterations, UInt8, Id(0x434C4F54490016), Range(1, 16), Default(2), Doc("Constraint iterations per substep."));
			WE_FIELD(OverrideMaterial, UInt8, Id(0x434C4F54490017), Default(0), Doc("Use instance material values instead of the fabric preset or asset."));
			WE_FIELD(Enabled, UInt8, Id(0x434C4F54490018), Default(1), Doc("Enable contacts and interaction."));
			WE_FIELD(AllowGrab, UInt8, Id(0x434C4F54490019), Default(1), Doc("Allow world-space grab constraints."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ClothInteractionComponent) == 64 && std::is_trivially_copyable_v<ClothInteractionComponent>);
	static_assert(offsetof(ClothInteractionComponent, Density) == 0);
	static_assert(offsetof(ClothInteractionComponent, WarpCompliance) == 4);
	static_assert(offsetof(ClothInteractionComponent, WeftCompliance) == 8);
	static_assert(offsetof(ClothInteractionComponent, ShearCompliance) == 12);
	static_assert(offsetof(ClothInteractionComponent, BendCompliance) == 16);
	static_assert(offsetof(ClothInteractionComponent, Damping) == 20);
	static_assert(offsetof(ClothInteractionComponent, Friction) == 24);
	static_assert(offsetof(ClothInteractionComponent, Thickness) == 28);
	static_assert(offsetof(ClothInteractionComponent, TearStrain) == 32);
	static_assert(offsetof(ClothInteractionComponent, AirDrag) == 36);
	static_assert(offsetof(ClothInteractionComponent, GravityScale) == 40);
	static_assert(offsetof(ClothInteractionComponent, CapsuleRadius) == 44);
	static_assert(offsetof(ClothInteractionComponent, CollisionGroup) == 48);
	static_assert(offsetof(ClothInteractionComponent, CollideSkeleton) == 52);
	static_assert(offsetof(ClothInteractionComponent, CollideWorld) == 53);
	static_assert(offsetof(ClothInteractionComponent, SelfCollision) == 54);
	static_assert(offsetof(ClothInteractionComponent, InterCollision) == 55);
	static_assert(offsetof(ClothInteractionComponent, TwoWay) == 56);
	static_assert(offsetof(ClothInteractionComponent, Tearing) == 57);
	static_assert(offsetof(ClothInteractionComponent, Cutting) == 58);
	static_assert(offsetof(ClothInteractionComponent, Substeps) == 59);
	static_assert(offsetof(ClothInteractionComponent, Iterations) == 60);
	static_assert(offsetof(ClothInteractionComponent, OverrideMaterial) == 61);
	static_assert(offsetof(ClothInteractionComponent, Enabled) == 62);
	static_assert(offsetof(ClothInteractionComponent, AllowGrab) == 63);

	// Optional extension. Existing scenes without this component keep the
	// original Tearing / Cutting permissions and unlimited crack propagation.
	struct ClothDamageComponent
	{
		float GrabResistance { 1.0f };
		float GrabRadius { 0.065f };
		float LocalTearLimit { 0.16f };
		float WakeSensitivity { 1.0f };
		float MinCutDetail { 0.002f };
		float DustDelay { 5.0f };
		float InteractionPriority { 1.0f };
		uint8_t LimitedTearing { 0 };
		uint8_t AutoPerformance { 1 };
		uint8_t FragmentSleep { 1 };
		uint8_t SimplifyMesh { 1 };
		uint8_t RecycleDust { 1 };

		WE_SCHEMA_BODY(World, ClothDamageComponent, Component)
			WE_SCHEMA_META(Category("Physics"), Doc("Elastic grip, stress fracture limits and fragment simulation settings. Cutting is independent."))
			WE_FIELD(GrabResistance, Float, Id(0x434C4F544A0001), Range(0.1f, 5.0f), Default(1.0f), Doc("Resistance to pointer pulling relative to the material response."));
			WE_FIELD(GrabRadius, Float, Id(0x434C4F544A0002), Range(0.01f, 0.3f), Default(0.065f), Doc("Grip footprint along connected fabric in metres."));
			WE_FIELD(LocalTearLimit, Float, Id(0x434C4F544A0003), Range(0.01f, 5.0f), Default(0.16f), Doc("Maximum cumulative rest length of stress tears in metres. Cuts do not consume this limit."));
			WE_FIELD(LimitedTearing, UInt8, Id(0x434C4F544A0004), Default(0), Doc("Limit stress tearing when enabled in Cloth Interaction."));
			WE_FIELD(WakeSensitivity, Float, Id(0x434C4F544A0005), Range(0.1f, 5.0f), Default(1.0f), Doc("Sensitivity of sleeping fragments to disturbances."));
			WE_FIELD(MinCutDetail, Float, Id(0x434C4F544A0006), Range(0.0f, 0.02f), Default(0.002f), Doc("Distance in metres below which nearby cuts may share detail."));
			WE_FIELD(DustDelay, Float, Id(0x434C4F544A0007), Range(0.0f, 60.0f), Default(5.0f), Doc("Seconds before physically tiny, visually negligible scraps may fade."));
			WE_FIELD(InteractionPriority, Float, Id(0x434C4F544A0008), Range(0.25f, 4.0f), Default(1.0f), Doc("Relative priority of this cloth in the scene simulation budget."));
			WE_FIELD(AutoPerformance, UInt8, Id(0x434C4F544A0009), Default(1), Doc("Adjust simulation work to the scene budget."));
			WE_FIELD(FragmentSleep, UInt8, Id(0x434C4F544A000A), Default(1), Doc("Let supported, settled fragments sleep independently until disturbed."));
			WE_FIELD(SimplifyMesh, UInt8, Id(0x434C4F544A000B), Default(1), Doc("Simplify interior geometry while retaining visible cut edges."));
			WE_FIELD(RecycleDust, UInt8, Id(0x434C4F544A000C), Default(1), Doc("Fade scraps only when both physical and on-screen sizes are negligible."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ClothDamageComponent) == 36 && std::is_trivially_copyable_v<ClothDamageComponent>);
	static_assert(offsetof(ClothDamageComponent, GrabResistance) == 0);
	static_assert(offsetof(ClothDamageComponent, GrabRadius) == 4);
	static_assert(offsetof(ClothDamageComponent, LocalTearLimit) == 8);
	static_assert(offsetof(ClothDamageComponent, WakeSensitivity) == 12);
	static_assert(offsetof(ClothDamageComponent, MinCutDetail) == 16);
	static_assert(offsetof(ClothDamageComponent, DustDelay) == 20);
	static_assert(offsetof(ClothDamageComponent, InteractionPriority) == 24);
	static_assert(offsetof(ClothDamageComponent, LimitedTearing) == 28);
	static_assert(offsetof(ClothDamageComponent, AutoPerformance) == 29);
	static_assert(offsetof(ClothDamageComponent, FragmentSleep) == 30);
	static_assert(offsetof(ClothDamageComponent, SimplifyMesh) == 31);
	static_assert(offsetof(ClothDamageComponent, RecycleDust) == 32);

	struct CharacterClothComponent
	{
		float StretchStiffness { 0.92f };           // 4B  (offset 0: warp/weft XPBD stretch stiffness [0.05..1.0])
		float BendStiffness { 0.25f };              // 4B  (offset 4: dihedral bending stiffness [0.0..1.0])
		float Damping { 0.04f };                    // 4B  (offset 8: aerodynamic velocity damping [0.0..0.95])
		float GravityScale { 1.0f };                // 4B  (offset 12: gravity multiplier [0.0..3.0])
		float WindInfluence { 0.75f };              // 4B  (offset 16: LocalWindComponent coupling factor [0.0..5.0])
		float MaxTetherDist { 0.35f };              // 4B  (offset 20: max vertex drift from skinned reference pose in meters)
		float CapsuleRadius { 0.09f };              // 4B  (offset 24: skeletal body collision capsule radius in meters)
		float PinTopRatio { 0.18f };                // 4B  (offset 28: top vertical fraction pinned to animated reference pose)
		float LastMaxPenetration { 0.0f };          // 4B  (offset 32: runtime readback worst signed capsule penetration in meters)
		float LastAvgSpeed { 0.0f };                // 4B  (offset 36: runtime readback mean cloth vertex speed in m/s)
		int32_t TargetSubmesh { -1 };               // 4B  (offset 40: target submesh index, -1 = auto-detect or procedural cape)
		uint32_t SimulatedVertexCount { 0 };        // 4B  (offset 44: runtime readback simulated vertex count)
		uint8_t Substeps { 4 };                     // 1B  (offset 48: XPBD substeps per frame [1..12])
		uint8_t Enabled { 1 };                      // 1B  (offset 49: enable toggle)
		uint8_t CollideWithSkeleton { 1 };          // 1B  (offset 50: repel cloth vertices against skeletal bone capsules)
		uint8_t ShowCollisionCapsules { 1 };        // 1B  (offset 51: viewport gizmo visibility for collision capsules)
		uint8_t _Padding[12] { 0 };                 // 12B (offset 52..64)

		WE_SCHEMA_BODY(World, CharacterClothComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Anisotropic XPBD character garment/cape cloth solver with max-distance tethers, wind coupling, and continuous skeletal capsule anti-penetration."))
			WE_FIELD(StretchStiffness, Float, Id(0x43434C5453545243), Range(0.05f, 1.0f), Default(0.92f),
				Doc("Structural warp/weft edge stretch stiffness [0.05..1.0]."));
			WE_FIELD(BendStiffness, Float, Id(0x43434C5442454E44), Range(0.0f, 1.0f), Default(0.25f),
				Doc("Dihedral cross-edge bending resistance stiffness [0.0..1.0]."));
			WE_FIELD(Damping, Float, Id(0x43434C5444414D50), Range(0.0f, 0.95f), Default(0.04f),
				Doc("Velocity drag damping ratio per substep [0.0..0.95]."));
			WE_FIELD(GravityScale, Float, Id(0x43434C5447524156), Range(0.0f, 3.0f), Default(1.0f),
				Doc("World gravity acceleration multiplier."));
			WE_FIELD(WindInfluence, Float, Id(0x43434C5457494E44), Range(0.0f, 5.0f), Default(0.75f),
				Doc("Coupling weight to scene LocalWindComponent wind zones."));
			WE_FIELD(MaxTetherDist, Float, Id(0x43434C5454455448), Range(0.01f, 2.0f), Default(0.35f),
				Doc("Maximum allowed distance from animated reference skinning pose (meters)."));
			WE_FIELD(CapsuleRadius, Float, Id(0x43434C5443524144), Range(0.01f, 0.5f), Default(0.09f),
				Doc("Collision capsule radius around torso and leg bones (meters)."));
			WE_FIELD(PinTopRatio, Float, Id(0x43434C5450494E52), Range(0.02f, 0.9f), Default(0.18f),
				Doc("Top vertical band fraction pinned directly to skeletal shoulder/collar pose."));
			WE_FIELD(LastMaxPenetration, Float, Id(0x43434C5450454E45), ReadOnly, Default(0.0f),
				Doc("Runtime readback: post-solve worst capsule penetration depth (meters, 0 = clean)."));
			WE_FIELD(LastAvgSpeed, Float, Id(0x43434C5453504544), ReadOnly, Default(0.0f),
				Doc("Runtime readback: average simulated cloth vertex speed (m/s)."));
			WE_FIELD(TargetSubmesh, Int32, Id(0x43434C545355424D), Default(-1),
				Doc("Target submesh index to simulate (-1 = auto-select garment/cape submesh)."));
			WE_FIELD(SimulatedVertexCount, UInt32, Id(0x43434C5456434E54), ReadOnly, Default(0),
				Doc("Runtime readback: number of simulated cloth vertices."));
			WE_FIELD(Substeps, UInt8, Id(0x43434C5453554253), Range(1, 12), Default(4),
				Doc("XPBD solver substeps per frame."));
			WE_FIELD(Enabled, UInt8, Id(0x43434C54454E4142), Default(1),
				Doc("Enable or disable character cloth simulation."));
			WE_FIELD(CollideWithSkeleton, UInt8, Id(0x43434C54434F4C4C), Default(1),
				Doc("Enable continuous anti-penetration collision against skeletal bone capsules."));
			WE_FIELD(ShowCollisionCapsules, UInt8, Id(0x43434C5453484F57), Default(1),
				Doc("Render depth-occluded collision capsule wireframes in the viewport."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(CharacterClothComponent) == 64, "CharacterClothComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<CharacterClothComponent>, "CharacterClothComponent must be trivially copyable");
	static_assert(offsetof(CharacterClothComponent, StretchStiffness) == 0, "CharacterClothComponent.StretchStiffness at 0");
	static_assert(offsetof(CharacterClothComponent, BendStiffness) == 4, "CharacterClothComponent.BendStiffness at 4");
	static_assert(offsetof(CharacterClothComponent, Damping) == 8, "CharacterClothComponent.Damping at 8");
	static_assert(offsetof(CharacterClothComponent, GravityScale) == 12, "CharacterClothComponent.GravityScale at 12");
	static_assert(offsetof(CharacterClothComponent, WindInfluence) == 16, "CharacterClothComponent.WindInfluence at 16");
	static_assert(offsetof(CharacterClothComponent, MaxTetherDist) == 20, "CharacterClothComponent.MaxTetherDist at 20");
	static_assert(offsetof(CharacterClothComponent, CapsuleRadius) == 24, "CharacterClothComponent.CapsuleRadius at 24");
	static_assert(offsetof(CharacterClothComponent, PinTopRatio) == 28, "CharacterClothComponent.PinTopRatio at 28");
	static_assert(offsetof(CharacterClothComponent, LastMaxPenetration) == 32, "CharacterClothComponent.LastMaxPenetration at 32");
	static_assert(offsetof(CharacterClothComponent, LastAvgSpeed) == 36, "CharacterClothComponent.LastAvgSpeed at 36");
	static_assert(offsetof(CharacterClothComponent, TargetSubmesh) == 40, "CharacterClothComponent.TargetSubmesh at 40");
	static_assert(offsetof(CharacterClothComponent, SimulatedVertexCount) == 44, "CharacterClothComponent.SimulatedVertexCount at 44");
	static_assert(offsetof(CharacterClothComponent, Substeps) == 48, "CharacterClothComponent.Substeps at 48");
	static_assert(offsetof(CharacterClothComponent, Enabled) == 49, "CharacterClothComponent.Enabled at 49");
	static_assert(offsetof(CharacterClothComponent, CollideWithSkeleton) == 50, "CharacterClothComponent.CollideWithSkeleton at 50");
	static_assert(offsetof(CharacterClothComponent, ShowCollisionCapsules) == 51, "CharacterClothComponent.ShowCollisionCapsules at 51");

	struct AnimOptimizationComponent
	{
		float FullRateDist { 15.0f };               // 4B  (offset 0: camera distance <= FullRateDist evaluates at 1/1 in meters)
		float HalfRateDist { 35.0f };               // 4B  (offset 4: camera distance <= HalfRateDist evaluates at 1/2 in meters)
		float QuarterRateDist { 70.0f };            // 4B  (offset 8: camera distance > HalfRateDist evaluates at 1/4 in meters)
		float DisableSecondaryDist { 25.0f };       // 4B  (offset 12: distance beyond which IK/SpringBone/Cloth sleep in meters)
		float LastCameraDist { 0.0f };              // 4B  (offset 16: runtime readback distance to active camera in meters)
		uint32_t TotalEvaluations { 0 };            // 4B  (offset 20: runtime readback cumulative full pose evaluations)
		uint32_t SkippedEvaluations { 0 };          // 4B  (offset 24: runtime readback cumulative URO skipped/interpolated frames)
		uint8_t Enabled { 1 };                      // 1B  (offset 28: enable URO scheduler)
		uint8_t OffscreenRateDivisor { 4 };         // 1B  (offset 29: frame divisor when outside camera frustum [1..8])
		uint8_t InterpolateSkippedFrames { 1 };     // 1B  (offset 30: interpolate between cached poses on skipped frames)
		uint8_t CurrentRateDivisor { 1 };           // 1B  (offset 31: runtime readback active rate divisor 1..8)
		uint8_t SecondaryActive { 1 };              // 1B  (offset 32: runtime readback 1 if secondary IK/Cloth active)
		uint8_t InFrustum { 1 };                    // 1B  (offset 33: runtime readback 1 if inside camera frustum)
		uint8_t _Padding[30] { 0 };                 // 30B (offset 34..64)

		WE_SCHEMA_BODY(World, AnimOptimizationComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Distance and frustum-visibility Update Rate Optimization (URO) scheduler throttling distant skeletal evaluation and sleeping secondary solvers."))
			WE_FIELD(FullRateDist, Float, Id(0x4155524F46554C4C), Range(1.0f, 500.0f), Default(15.0f),
				Doc("Maximum camera distance for every-frame (1/1) pose evaluation (meters)."));
			WE_FIELD(HalfRateDist, Float, Id(0x4155524F48414C46), Range(2.0f, 1000.0f), Default(35.0f),
				Doc("Maximum camera distance for half-rate (1/2) interpolated evaluation (meters)."));
			WE_FIELD(QuarterRateDist, Float, Id(0x4155524F51525452), Range(5.0f, 2000.0f), Default(70.0f),
				Doc("Distance threshold for quarter-rate (1/4) evaluation and beyond (meters)."));
			WE_FIELD(DisableSecondaryDist, Float, Id(0x4155524F53454344), Range(2.0f, 500.0f), Default(25.0f),
				Doc("Camera distance beyond which secondary IK, SpringBone, and Cloth solvers sleep (meters)."));
			WE_FIELD(LastCameraDist, Float, Id(0x4155524F43445354), ReadOnly, Default(0.0f),
				Doc("Runtime readback: measured distance to active camera (meters)."));
			WE_FIELD(TotalEvaluations, UInt32, Id(0x4155524F5445564C), ReadOnly, Default(0),
				Doc("Runtime readback: cumulative full skeletal pose evaluations."));
			WE_FIELD(SkippedEvaluations, UInt32, Id(0x4155524F534B4950), ReadOnly, Default(0),
				Doc("Runtime readback: cumulative skipped/interpolated frames saved by URO."));
			WE_FIELD(Enabled, UInt8, Id(0x4155524F454E4142), Default(1),
				Doc("Enable or disable distance/visibility Update Rate Optimization."));
			WE_FIELD(OffscreenRateDivisor, UInt8, Id(0x4155524F4F464653), Range(1, 8), Default(4),
				Doc("Evaluation frame divisor when character is outside camera frustum [1..8]."));
			WE_FIELD(InterpolateSkippedFrames, UInt8, Id(0x4155524F494E5450), Default(1),
				Doc("Linearly/spherically interpolate cached poses on skipped frames."));
			WE_FIELD(CurrentRateDivisor, UInt8, Id(0x4155524F43444956), ReadOnly, Default(1),
				Doc("Runtime readback: active frame evaluation divisor (1, 2, 4, 8)."));
			WE_FIELD(SecondaryActive, UInt8, Id(0x4155524F53414354), ReadOnly, Default(1),
				Doc("Runtime readback: 1 when secondary IK/SpringBone/Cloth are active."));
			WE_FIELD(InFrustum, UInt8, Id(0x4155524F46525354), ReadOnly, Default(1),
				Doc("Runtime readback: 1 when entity bounds intersect active camera frustum."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(AnimOptimizationComponent) == 64, "AnimOptimizationComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<AnimOptimizationComponent>, "AnimOptimizationComponent must be trivially copyable");
	static_assert(offsetof(AnimOptimizationComponent, FullRateDist) == 0, "AnimOptimizationComponent.FullRateDist at 0");
	static_assert(offsetof(AnimOptimizationComponent, HalfRateDist) == 4, "AnimOptimizationComponent.HalfRateDist at 4");
	static_assert(offsetof(AnimOptimizationComponent, QuarterRateDist) == 8, "AnimOptimizationComponent.QuarterRateDist at 8");
	static_assert(offsetof(AnimOptimizationComponent, DisableSecondaryDist) == 12, "AnimOptimizationComponent.DisableSecondaryDist at 12");
	static_assert(offsetof(AnimOptimizationComponent, LastCameraDist) == 16, "AnimOptimizationComponent.LastCameraDist at 16");
	static_assert(offsetof(AnimOptimizationComponent, TotalEvaluations) == 20, "AnimOptimizationComponent.TotalEvaluations at 20");
	static_assert(offsetof(AnimOptimizationComponent, SkippedEvaluations) == 24, "AnimOptimizationComponent.SkippedEvaluations at 24");
	static_assert(offsetof(AnimOptimizationComponent, Enabled) == 28, "AnimOptimizationComponent.Enabled at 28");
	static_assert(offsetof(AnimOptimizationComponent, OffscreenRateDivisor) == 29, "AnimOptimizationComponent.OffscreenRateDivisor at 29");
	static_assert(offsetof(AnimOptimizationComponent, InterpolateSkippedFrames) == 30, "AnimOptimizationComponent.InterpolateSkippedFrames at 30");
	static_assert(offsetof(AnimOptimizationComponent, CurrentRateDivisor) == 31, "AnimOptimizationComponent.CurrentRateDivisor at 31");
	static_assert(offsetof(AnimOptimizationComponent, SecondaryActive) == 32, "AnimOptimizationComponent.SecondaryActive at 32");
	static_assert(offsetof(AnimOptimizationComponent, InFrustum) == 33, "AnimOptimizationComponent.InFrustum at 33");

	struct AnimationPlayerComponent
	{
		AssetRef Clip;
		float PlaybackSpeed { 1.0f };
		float CurrentTime { 0.0f };
		uint8_t Playing { 1 };
		uint8_t Loop { 1 };
		uint8_t _Padding[6] { 0 };

		WE_SCHEMA_BODY(World, AnimationPlayerComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Simple single animation clip player component."))
			WE_FIELD(Clip, Asset, Id(0x414E494D504C434C), Of("AnimationClip"),
				Doc("Reference to the .wclip animation clip asset."));
			WE_FIELD(PlaybackSpeed, Float, Id(0x414E494D50535044), Range(0.0f, 10.0f), Default(1.0f),
				Doc("Playback speed multiplier."));
			WE_FIELD(CurrentTime, Float, Id(0x414E494D5054494D), Default(0.0f),
				Doc("Current playback time in seconds."));
			WE_FIELD(Playing, UInt8, Id(0x414E494D50504C59), Default(1),
				Doc("Whether the animation is playing."));
			WE_FIELD(Loop, UInt8, Id(0x414E494D504C4F50), Default(1),
				Doc("Whether the animation loops when reaching the end."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(AnimationPlayerComponent) == 32, "AnimationPlayerComponent must be 32 bytes");
	static_assert(std::is_trivially_copyable_v<AnimationPlayerComponent>, "AnimationPlayerComponent must be trivially copyable");
	static_assert(offsetof(AnimationPlayerComponent, Clip) == 0, "Clip offset mismatch");
	static_assert(offsetof(AnimationPlayerComponent, PlaybackSpeed) == 16, "PlaybackSpeed offset mismatch");
	static_assert(offsetof(AnimationPlayerComponent, CurrentTime) == 20, "CurrentTime offset mismatch");
	static_assert(offsetof(AnimationPlayerComponent, Playing) == 24, "Playing offset mismatch");
	static_assert(offsetof(AnimationPlayerComponent, Loop) == 25, "Loop offset mismatch");

	struct CameraComponent
	{
		CameraSettings Camera;
		bool Primary = true;
		bool FixedAspectRatio = false;

		WE_SCHEMA_BODY(World, CameraComponent, Component)
			WE_SCHEMA_META(Category("Camera"),
				Doc("Scene camera settings plus Primary (the camera Play and the runtime render through); FixedAspectRatio keeps the projection from following the viewport size."))
			WE_FIELD(Camera, Object, Of(CameraSettings));
			WE_FIELD(Primary, Bool,
				Doc("The scene renders through the first primary camera in Play and in the runtime."));
			WE_FIELD(FixedAspectRatio, Bool,
				Doc("Keep the projection aspect from the editor instead of following the viewport/window size."));
		WE_SCHEMA_END
	};

	struct PixelPerfectCameraComponent
	{
		glm::ivec2 ReferenceResolution { 320, 180 };
		uint32_t PixelsPerUnit = 16;
		uint32_t CurrentScale = 1;
		bool SnapToPixelGrid = true;
		bool UpscaleRT = false;
		uint16_t Reserved = 0;
		uint32_t Reserved2 = 0;

		PixelPerfectCameraComponent() = default;

		WE_SCHEMA_BODY(World, PixelPerfectCameraComponent, Component)
			WE_SCHEMA_META(Category("Camera"),
				Doc("Pixel-perfect 2D retro camera: calculates integer-multiple viewport scaling and snaps view translation to pixel grid to eliminate jitter and stretching."))
			WE_FIELD(ReferenceResolution, IVec2,
				Doc("Target design reference resolution in pixels (e.g. 320x180, 640x360)."));
			WE_FIELD(PixelsPerUnit, UInt32, Default(16),
				Doc("Pixels Per Unit (PPU): number of pixels in one world meter/unit."));
			WE_FIELD(CurrentScale, UInt32, Default(1),
				Doc("Evaluated integer scaling ratio for the current viewport size."));
			WE_FIELD(SnapToPixelGrid, Bool, Default(true),
				Doc("Snap camera view matrix translation to the pixel grid to eliminate sub-pixel jitter."));
			WE_FIELD(UpscaleRT, Bool, Default(false),
				Doc("Whether to render to a native reference-resolution buffer then upscale with nearest-neighbor filtering."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PixelPerfectCameraComponent) == 24, "PixelPerfectCameraComponent must be exactly 24 bytes");
	static_assert(std::is_trivially_copyable_v<PixelPerfectCameraComponent>, "PixelPerfectCameraComponent must be trivially copyable");

	struct ParallaxLayerComponent
	{
		glm::vec2 ScrollFactor { 0.5f, 0.5f };
		glm::vec2 RepeatSize { 0.0f, 0.0f };
		glm::vec2 Offset { 0.0f, 0.0f };
		bool RepeatX = true;
		bool RepeatY = false;
		uint16_t Reserved = 0;
		uint32_t Reserved2 = 0;

		ParallaxLayerComponent() = default;

		WE_SCHEMA_BODY(World, ParallaxLayerComponent, Component)
			WE_SCHEMA_META(Category("Rendering/2D"),
				Doc("2D Parallax Background Layer: scrolls at a factor of the active camera speed and supports seamless repeating."))
			WE_FIELD(ScrollFactor, Vec2,
				Doc("Scroll speed multiplier relative to camera movement (e.g. 0.1 for distant mountains, 1.2 for foreground)."));
			WE_FIELD(RepeatSize, Vec2,
				Doc("Tile repeat bounds in world units (0 = use sprite bounds)."));
			WE_FIELD(Offset, Vec2,
				Doc("Initial static layer offset."));
			WE_FIELD(RepeatX, Bool, Default(true),
				Doc("Automatically tile horizontally in camera view."));
			WE_FIELD(RepeatY, Bool, Default(false),
				Doc("Automatically tile vertically in camera view."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ParallaxLayerComponent) == 32, "ParallaxLayerComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<ParallaxLayerComponent>, "ParallaxLayerComponent must be trivially copyable");

	//
	struct CameraViewComponent
	{
		Camera View { glm::mat4(1.0f) };
		CameraSettings LastParams {};
		float LastAspectRatio = 1.0f;
		uint32_t LastViewportWidth = 0;
		uint32_t LastViewportHeight = 0;
		bool Valid = false;
	};

	struct DirectionalLightComponent
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 1.0f;
		glm::vec3 Direction { 0.35f, -0.7f, 0.6f };
		bool CastShadow = false;

		WE_SCHEMA_BODY(World, DirectionalLightComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("Sun-style light: Direction is the propagation direction in world space (normalized when packed) and only the first one casts shadows."))
			WE_FIELD(Color, Vec3, Group("Light"), Color(),
				Doc("Linear color of the light (values are decoded with pow 2.2 by the shader)."));
			WE_FIELD(Intensity, Float, Group("Light"), Range(0.0f, 100.0f),
				Doc("Brightness multiplier applied to Color."));
			WE_FIELD(Direction, Vec3, Group("Light"), 
				Doc("Propagation direction in world space (normalized when packed); zero falls back to -Y."));
			WE_FIELD(CastShadow, Bool, Group("Light"),
				Doc("Render a 2048² shadow map with 3x3 PCF; only the first directional light casts shadows."));
		WE_SCHEMA_END
	};

	struct PointLightComponent
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 1.0f;
		float Range = 10.0f;
		bool CastShadow = false;
		uint8_t _Padding[3] { 0, 0, 0 };

		WE_SCHEMA_BODY(World, PointLightComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("Omnidirectional local point light with smooth distance falloff and optional 6-face real-time soft shadows."))
			WE_FIELD(Color, Vec3, Group("Light"), Color(),
				Doc("Linear color of the light (decoded with pow 2.2 by the shader)."));
			WE_FIELD(Intensity, Float, Group("Light"), Range(0.0f, 100.0f),
				Doc("Brightness multiplier applied to Color."));
			WE_FIELD(Range, Float, Group("Light"), Range(0.0f, 1000.0f),
				Doc("Falloff radius in world units: attenuation is (1 - d/Range)^2 and reaches zero at Range."));
			WE_FIELD(CastShadow, Bool, Group("Light"),
				Doc("Render 6-face omnidirectional soft PCF shadows into the unified local shadow atlas."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PointLightComponent) == 24, "PointLightComponent must be exactly 24 bytes");
	static_assert(std::is_trivially_copyable_v<PointLightComponent>, "PointLightComponent must be trivially copyable");


	struct SpotLight3DComponent
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };      // 12B (offset 0)
		float Intensity = 1.0f;                    // 4B  (offset 12)
		float Range = 20.0f;                       // 4B  (offset 16)
		float InnerConeAngle = 30.0f;              // 4B  (offset 20)
		float OuterConeAngle = 45.0f;              // 4B  (offset 24)
		uint8_t CastShadow = 0;                    // 1B  (offset 28)
		uint8_t _Padding[3] { 0 };                 // 3B  (offset 29)

		SpotLight3DComponent() = default;

		WE_SCHEMA_BODY(World, SpotLight3DComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("3D spot light with distance range, cone angles and penumbra falloff."))
			WE_FIELD(Color, Vec3, Group("Light"), Color(),
				Doc("Linear color of the spot light."));
			WE_FIELD(Intensity, Float, Group("Light"), Range(0.0f, 100.0f),
				Doc("Brightness multiplier."));
			WE_FIELD(Range, Float, Group("Light"), Range(0.1f, 1000.0f), Default(20.0f),
				Doc("Maximum illumination range in meters."));
			WE_FIELD(InnerConeAngle, Float, Group("Light"), Range(0.0f, 89.0f), Default(30.0f),
				Doc("Inner cone half-angle in degrees where light is at full intensity."));
			WE_FIELD(OuterConeAngle, Float, Group("Light"), Range(0.1f, 90.0f), Default(45.0f),
				Doc("Outer cone half-angle in degrees where light attenuates to zero."));
			WE_FIELD(CastShadow, UInt8, Group("Light"), Default(0),
				Doc("Whether this spot light casts shadows."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SpotLight3DComponent) == 32, "SpotLight3DComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<SpotLight3DComponent>, "SpotLight3DComponent must be trivially copyable");
	static_assert(offsetof(SpotLight3DComponent, Color) == 0, "Color offset mismatch");
	static_assert(offsetof(SpotLight3DComponent, Intensity) == 12, "Intensity offset mismatch");
	static_assert(offsetof(SpotLight3DComponent, Range) == 16, "Range offset mismatch");
	static_assert(offsetof(SpotLight3DComponent, InnerConeAngle) == 20, "InnerConeAngle offset mismatch");
	static_assert(offsetof(SpotLight3DComponent, OuterConeAngle) == 24, "OuterConeAngle offset mismatch");
	static_assert(offsetof(SpotLight3DComponent, CastShadow) == 28, "CastShadow offset mismatch");
	struct AmbientLightComponent
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 0.25f;

		WE_SCHEMA_BODY(World, AmbientLightComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("Global ambient term without a spatial range: only the first ambient light is used and 0.25 grey applies when the scene has none."))
			WE_FIELD(Color, Vec3, Group("Light"), Color(),
				Doc("Linear ambient color added to every surface (decoded with pow 2.2)."));
			WE_FIELD(Intensity, Float, Group("Light"), Range(0.0f, 100.0f),
				Doc("Ambient strength: 0 = no ambient, 0.25 is the engine default when the scene has none."));
		WE_SCHEMA_END
	};

	struct PointLight2DComponent
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 1.0f;
		float InnerRadius = 0.5f;
		float OuterRadius = 5.0f;
		float FalloffIntensity = 0.5f;
		float InnerAngle = 360.0f;
		float OuterAngle = 360.0f;
		float NormalMapZ = 0.5f;
		int32_t TargetSortingLayer = 0;
		bool CastShadows = true;
		bool AffectAllLayers = true;
		bool Enabled = true;
		uint8_t _Padding = 0;

		PointLight2DComponent() = default;

		WE_SCHEMA_BODY(World, PointLight2DComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("2D point/spot light with inner/outer radius attenuation, angular cone falloff, shadow casting, and normal map Z height."))
			WE_FIELD(Color, Vec3, Color(),
				Doc("Linear RGB color of the 2D light."));
			WE_FIELD(Intensity, Float, Default(1.0f), Range(0.0f, 50.0f),
				Doc("Brightness multiplier applied to the 2D light color."));
			WE_FIELD(InnerRadius, Float, Default(0.5f), Range(0.0f, 500.0f),
				Doc("Inner radius in world units within which light is at full intensity."));
			WE_FIELD(OuterRadius, Float, Default(5.0f), Range(0.05f, 1000.0f),
				Doc("Outer radius in world units where light attenuates to zero."));
			WE_FIELD(FalloffIntensity, Float, Default(0.5f), Range(0.0f, 1.0f),
				Doc("Falloff curve exponent control (0 = linear, 0.5 = smooth quadratic, 1 = steep)."));
			WE_FIELD(InnerAngle, Float, Default(360.0f), Range(0.0f, 360.0f),
				Doc("Inner spot cone angle in degrees (360 = omnidirectional 2D point light)."));
			WE_FIELD(OuterAngle, Float, Default(360.0f), Range(0.0f, 360.0f),
				Doc("Outer spot cone angle in degrees."));
			WE_FIELD(NormalMapZ, Float, Default(0.5f), Range(0.05f, 10.0f),
				Doc("Virtual Z height above the 2D sprite plane used for normal map lighting."));
			WE_FIELD(TargetSortingLayer, Int32, Default(0),
				Doc("Target 2D sorting layer when AffectAllLayers is false."));
			WE_FIELD(CastShadows, Bool, Default(true),
				Doc("Whether this 2D light is occluded by ShadowCaster2D silhouettes."));
			WE_FIELD(AffectAllLayers, Bool, Default(true),
				Doc("Whether this light illuminates all 2D sorting layers."));
			WE_FIELD(Enabled, Bool, Default(true),
				Doc("Whether this 2D light is active."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PointLight2DComponent) == 48, "PointLight2DComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<PointLight2DComponent>, "PointLight2DComponent must be trivially copyable");

	struct GlobalLight2DComponent
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 1.0f;
		glm::vec2 Direction { 0.0f, -1.0f };
		float DirectionIntensity = 0.0f;
		int32_t TargetSortingLayer = 0;
		bool AffectAllLayers = true;
		bool Enabled = true;
		uint8_t _Padding[2] { 0, 0 };

		GlobalLight2DComponent() = default;

		WE_SCHEMA_BODY(World, GlobalLight2DComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("2D global ambient and directional light controlling overall 2D scene illumination and normal map directional relief."))
			WE_FIELD(Color, Vec3, Color(),
				Doc("Global 2D ambient light color."));
			WE_FIELD(Intensity, Float, Default(1.0f), Range(0.0f, 20.0f),
				Doc("Global 2D light intensity multiplier."));
			WE_FIELD(Direction, Vec2,
				Doc("2D directional vector for global normal map relief lighting."));
			WE_FIELD(DirectionIntensity, Float, Default(0.0f), Range(0.0f, 1.0f),
				Doc("Strength of directional normal map shading on 2D sprites (0 = uniform ambient)."));
			WE_FIELD(TargetSortingLayer, Int32, Default(0),
				Doc("Target 2D sorting layer when AffectAllLayers is false."));
			WE_FIELD(AffectAllLayers, Bool, Default(true),
				Doc("Whether global 2D light affects all sorting layers."));
			WE_FIELD(Enabled, Bool, Default(true),
				Doc("Whether this global 2D light is active."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(GlobalLight2DComponent) == 36, "GlobalLight2DComponent must be exactly 36 bytes");
	static_assert(std::is_trivially_copyable_v<GlobalLight2DComponent>, "GlobalLight2DComponent must be trivially copyable");

	struct ShadowCaster2DComponent
	{
		glm::vec2 Offset { 0.0f, 0.0f };
		glm::vec2 Size { 1.0f, 1.0f };
		NameId Points;
		float ShadowIntensity = 0.85f;
		float ExtrusionLength = 12.0f;
		uint8_t ShapeType = 0; // 0 = Box, 1 = Polygon
		bool SelfShadows = false;
		bool CastShadows = true;
		bool ShowGizmo = true;

		ShadowCaster2DComponent() = default;

		inline std::vector<glm::vec2> GetLocalPolygon() const
		{
			if (ShapeType == 1 && Points.IsValid())
			{
				auto pts = Physics2D::ParsePointList(StringPool::Get().NameOf(Points));
				if (pts.size() >= 3)
					return pts;
			}
			const float hx = std::max(Size.x * 0.5f, 0.001f);
			const float hy = std::max(Size.y * 0.5f, 0.001f);
			return {
				{ -hx, -hy },
				{  hx, -hy },
				{  hx,  hy },
				{ -hx,  hy }
			};
		}

		inline void SetPoints(const std::vector<glm::vec2>& points)
		{
			std::string formatted = Physics2D::FormatPointList(points);
			Points = formatted.empty() ? NameId{} : StringPool::Get().InternName(formatted);
		}

		WE_SCHEMA_BODY(World, ShadowCaster2DComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("2D shadow caster hull that extrudes silhouette shadow geometry away from 2D point lights."))
			WE_FIELD(Offset, Vec2,
				Doc("Local 2D center offset of the shadow hull."));
			WE_FIELD(Size, Vec2,
				Doc("Width and height of the shadow hull when ShapeType is Box (0)."));
			WE_FIELD(Points, Name,
				Doc("Semicolon-separated 2D polygon vertices when ShapeType is Polygon (1)."));
			WE_FIELD(ShadowIntensity, Float, Default(0.85f), Range(0.0f, 1.0f),
				Doc("Shadow occlusion darkness in [0, 1] (1 = completely blocks point light)."));
			WE_FIELD(ExtrusionLength, Float, Default(12.0f), Range(0.5f, 200.0f),
				Doc("Distance in world units to extrude silhouette shadow geometry away from lights."));
			WE_FIELD(ShapeType, UInt8, Default(0),
				Doc("Silhouette shape mode: 0 = Box (uses Size), 1 = Polygon (uses Points)."));
			WE_FIELD(SelfShadows, Bool, Default(false),
				Doc("Whether this entity shadows its own sprite surface."));
			WE_FIELD(CastShadows, Bool, Default(true),
				Doc("Whether this shadow caster actively blocks 2D lights."));
			WE_FIELD(ShowGizmo, Bool, Default(true),
				Doc("Draw silhouette and extruded shadow rays in the editor viewport."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ShadowCaster2DComponent) == 32, "ShadowCaster2DComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<ShadowCaster2DComponent>, "ShadowCaster2DComponent must be trivially copyable");

	struct FreeformLight2DComponent
	{
		glm::vec4 Color { 1.0f, 1.0f, 0.9f, 1.0f };
		NameId Points;
		float Intensity = 1.0f;
		float FalloffDistance = 0.5f;
		int32_t TargetSortingLayer = 0;
		bool AffectAllLayers = true;
		bool CastShadows = false;
		bool Enabled = true;
		uint8_t _Padding = 0;

		FreeformLight2DComponent() = default;

		inline std::vector<glm::vec2> GetLocalPolygon() const
		{
			if (Points.IsValid())
			{
				auto pts = Physics2D::ParsePointList(StringPool::Get().NameOf(Points));
				if (pts.size() >= 3)
					return pts;
			}
			return {
				{ -1.0f, -0.7f },
				{  1.0f, -0.7f },
				{  0.6f,  0.8f },
				{ -0.6f,  0.8f }
			};
		}

		inline void SetPoints(const std::vector<glm::vec2>& points)
		{
			std::string formatted = Physics2D::FormatPointList(points);
			Points = formatted.empty() ? NameId{} : StringPool::Get().InternName(formatted);
		}

		WE_SCHEMA_BODY(World, FreeformLight2DComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("2D freeform polygon light: Points defines arbitrary polygon vertices in local space."))
			WE_FIELD(Color, Vec4, Color(),
				Doc("Light tint color and multiplier."));
			WE_FIELD(Points, Name,
				Doc("Semicolon-separated list of 2D vertex coordinates in local space."));
			WE_FIELD(Intensity, Float, Default(1.0f),
				Doc("Light luminous power."));
			WE_FIELD(FalloffDistance, Float, Default(0.5f),
				Doc("Feathered edge falloff distance in world meters."));
			WE_FIELD(TargetSortingLayer, Int32, Default(0),
				Doc("Target sorting layer when AffectAllLayers is false."));
			WE_FIELD(AffectAllLayers, Bool, Default(true),
				Doc("Whether this light affects all 2D sorting layers."));
			WE_FIELD(CastShadows, Bool, Default(false),
				Doc("Whether this light interacts with 2D shadow casters."));
			WE_FIELD(Enabled, Bool, Default(true),
				Doc("Whether this 2D freeform light is active."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(FreeformLight2DComponent) == 36, "FreeformLight2DComponent must be exactly 36 bytes");
	static_assert(std::is_trivially_copyable_v<FreeformLight2DComponent>, "FreeformLight2DComponent must be trivially copyable");


	struct RigidBody2DComponent
	{
		enum class BodyType
		{
			Static = 0, Dynamic, Kinematic
		};
		WE_ENUM_SCHEMA(World, BodyType, Int32)
			WE_ENUM_VALUE(Static);
			WE_ENUM_VALUE(Dynamic);
			WE_ENUM_VALUE(Kinematic);
		WE_ENUM_END

		BodyType Type = BodyType::Static;
		// WP3(PECS 1.1):running-state b2BodyId lives in the Scene-internal table
		// (same shape as 3D's Physics3DWorld::Impl::m_Bodies). The component keeps only
		// schema fields, so copies/prefab instances can never carry another entity's handle.
		bool FixedRotation = false;
		bool Ccd = false;
		std::uint32_t Layer = 1u;
		std::uint32_t Mask = 0xFFFFFFFFu;

		WE_SCHEMA_BODY(World, RigidBody2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("Box2D body: BodyType selects Static/Dynamic/Kinematic and FixedRotation locks the angular degree of freedom."))
			WE_FIELD(Type, Enum, Of(BodyType),
				Doc("Static never moves, Dynamic is driven by forces/gravity, Kinematic moves only through code."));
			WE_FIELD(FixedRotation, Bool,
				Doc("Lock the angular degree of freedom so collisions cannot rotate the body."));
			WE_FIELD(Layer, UInt32,
				Doc("Collision category bits of this body. Two bodies interact only when (LayerA and MaskB) and (LayerB and MaskA) are both non-zero."));
			WE_FIELD(Mask, UInt32,
				Doc("Collision category bits this body accepts. Two bodies interact only when (LayerA and MaskB) and (LayerB and MaskA) are both non-zero."));
			WE_FIELD(Ccd, Bool,
				Doc("Continuous collision detection: sweep this fast body so it cannot tunnel through thin geometry."));
		WE_SCHEMA_END
	};

	struct BoxCollider2DComponent
	{
		glm::vec2 Offset { 0.0f, 0.0f };
		glm::vec2 Size { 0.5f, 0.5f };
		float Density = 1.0f;
		float Friction = 0.5f;
		float Restitution = 0.2f;
		bool ShowCollider = true;
		bool IsSensor = false;

		WE_SCHEMA_BODY(World, BoxCollider2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D box collider simulated by Box2D: Size defines the box in local units (multiplied by the entity transform) and Offset is the local centre offset."))
			WE_FIELD(Offset, Vec2,
				Doc("Centre of the box in local units (scaled by the entity transform)."));
			WE_FIELD(Size, Vec2,
				Doc("Half-extents of the box in local units (scaled by the entity transform)."));
			WE_FIELD(Density, Float,
				Doc("Mass per area: the body mass is density x collider area."));
			WE_FIELD(Friction, Float,
				Doc("Surface friction against other colliders (0 = ice, 1 = rough)."));
			WE_FIELD(Restitution, Float,
				Doc("Bounciness: 0 = no bounce, 1 = perfectly elastic."));
			WE_FIELD(ShowCollider, Bool,
				Doc("Draw the Box2D debug outline for this collider while simulating."));
			WE_FIELD(IsSensor, Bool,
				Doc("Sensor: report overlaps as trigger events but never block or bounce against other bodies."));
		WE_SCHEMA_END
	};

	struct CircleCollider2DComponent
	{
		glm::vec2 Offset { 0.0f, 0.0f };
		float Radius = 0.5f;
		float Density = 1.0f;
		float Friction = 0.5f;
		float Restitution = 0.2f;
		bool ShowCollider = true;
		bool IsSensor = false;

		WE_SCHEMA_BODY(World, CircleCollider2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D circle collider simulated by Box2D: Radius scaled by the entity transform with a local Offset; ShowCollider toggles the physics debug outline."))
			WE_FIELD(Offset, Vec2,
				Doc("Centre of the circle in local units (scaled by the entity transform)."));
			WE_FIELD(Radius, Float,
				Doc("Radius in local units (scaled by the entity transform)."));
			WE_FIELD(Density, Float,
				Doc("Mass per area: the body mass is density x circle area."));
			WE_FIELD(Friction, Float,
				Doc("Surface friction against other colliders (0 = ice, 1 = rough)."));
			WE_FIELD(Restitution, Float,
				Doc("Bounciness: 0 = no bounce, 1 = perfectly elastic."));
			WE_FIELD(ShowCollider, Bool,
				Doc("Draw the Box2D debug outline for this collider while simulating."));
			WE_FIELD(IsSensor, Bool,
				Doc("Sensor: report overlaps as trigger events but never block or bounce against other bodies."));
		WE_SCHEMA_END
	};
	struct CapsuleCollider2DComponent
	{
		glm::vec2 Offset { 0.0f, 0.0f };
		float Radius = 0.25f;
		float Length = 0.5f;
		float Density = 1.0f;
		float Friction = 0.5f;
		float Restitution = 0.0f;
		uint8_t Direction = 0; // 0 = Vertical, 1 = Horizontal
		bool ShowCollider = true;
		bool IsSensor = false;
		uint8_t Reserved = 0;

		WE_SCHEMA_BODY(World, CapsuleCollider2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D capsule collider simulated by Box2D: Radius and Length define a smoothed cylinder shape ideal for characters."))
			WE_FIELD(Offset, Vec2,
				Doc("Centre offset in local units."));
			WE_FIELD(Radius, Float, Default(0.25f),
				Doc("Radius of the capsule end caps."));
			WE_FIELD(Length, Float, Default(0.5f),
				Doc("Length of the cylindrical body between end cap centers."));
			WE_FIELD(Density, Float, Default(1.0f),
				Doc("Mass per area."));
			WE_FIELD(Friction, Float, Default(0.5f),
				Doc("Surface friction against other colliders."));
			WE_FIELD(Restitution, Float, Default(0.0f),
				Doc("Bounciness."));
			WE_FIELD(Direction, UInt8, Default(0),
				Doc("0 = Vertical, 1 = Horizontal."));
			WE_FIELD(ShowCollider, Bool, Default(true),
				Doc("Draw the physics debug outline."));
			WE_FIELD(IsSensor, Bool, Default(false),
				Doc("Sensor mode (triggers only, no physical collision)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(CapsuleCollider2DComponent) == 32, "CapsuleCollider2DComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<CapsuleCollider2DComponent>, "CapsuleCollider2DComponent must be trivially copyable");

	struct PolygonCollider2DComponent
	{
		glm::vec2 Offset { 0.0f, 0.0f };
		NameId Points;
		float Density = 1.0f;
		float Friction = 0.5f;
		float Restitution = 0.0f;
		bool ShowCollider = true;
		bool IsSensor = false;
		uint8_t _Padding[2] { 0, 0 };

		inline std::vector<glm::vec2> GetPoints() const
		{
			if (!Points.IsValid()) return Physics2D::GetDefaultPolygonPoints();
			auto pts = Physics2D::ParsePointList(StringPool::Get().NameOf(Points));
			return pts.size() >= 3 ? pts : Physics2D::GetDefaultPolygonPoints();
		}
		inline void SetPoints(const std::vector<glm::vec2>& points)
		{
			std::string formatted = Physics2D::FormatPointList(points);
			Points = formatted.empty() ? NameId{} : StringPool::Get().InternName(formatted);
		}

		WE_SCHEMA_BODY(World, PolygonCollider2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D polygon collider simulated by Box2D: Points defines arbitrary polygon vertices in local space."))
			WE_FIELD(Offset, Vec2,
				Doc("Centre offset in local units."));
			WE_FIELD(Points, Name,
				Doc("Semicolon-separated list of 2D vertex coordinates (e.g. -0.5,-0.5;0.5,-0.5;0,0.5)."));
			WE_FIELD(Density, Float, Default(1.0f),
				Doc("Mass per area."));
			WE_FIELD(Friction, Float, Default(0.5f),
				Doc("Surface friction against other colliders."));
			WE_FIELD(Restitution, Float, Default(0.0f),
				Doc("Bounciness."));
			WE_FIELD(ShowCollider, Bool, Default(true),
				Doc("Draw the physics debug outline."));
			WE_FIELD(IsSensor, Bool, Default(false),
				Doc("Sensor mode (triggers only, no physical collision)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PolygonCollider2DComponent) == 28, "PolygonCollider2DComponent must be exactly 28 bytes");
	static_assert(std::is_trivially_copyable_v<PolygonCollider2DComponent>, "PolygonCollider2DComponent must be trivially copyable");

	struct ChainCollider2DComponent
	{
		glm::vec2 Offset { 0.0f, 0.0f };
		NameId Points;
		float Friction = 0.5f;
		float Restitution = 0.0f;
		bool Loop = false;
		bool ShowCollider = true;
		bool IsSensor = false;
		uint8_t _Padding[1] { 0 };

		inline std::vector<glm::vec2> GetPoints() const
		{
			if (!Points.IsValid()) return Physics2D::GetDefaultChainPoints();
			auto pts = Physics2D::ParsePointList(StringPool::Get().NameOf(Points));
			return pts.size() >= 2 ? pts : Physics2D::GetDefaultChainPoints();
		}
		inline void SetPoints(const std::vector<glm::vec2>& points)
		{
			std::string formatted = Physics2D::FormatPointList(points);
			Points = formatted.empty() ? NameId{} : StringPool::Get().InternName(formatted);
		}

		WE_SCHEMA_BODY(World, ChainCollider2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D chain/edge collider simulated by Box2D: Points defines connected line segments ideal for terrain contours."))
			WE_FIELD(Offset, Vec2,
				Doc("Centre offset in local units."));
			WE_FIELD(Points, Name,
				Doc("Semicolon-separated list of 2D vertex coordinates (e.g. -2,0;-1,0.5;1,0.5;2,0)."));
			WE_FIELD(Friction, Float, Default(0.5f),
				Doc("Surface friction against other colliders."));
			WE_FIELD(Restitution, Float, Default(0.0f),
				Doc("Bounciness."));
			WE_FIELD(Loop, Bool, Default(false),
				Doc("Whether the chain forms a closed loop."));
			WE_FIELD(ShowCollider, Bool, Default(true),
				Doc("Draw the physics debug outline."));
			WE_FIELD(IsSensor, Bool, Default(false),
				Doc("Sensor mode (triggers only, no physical collision)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ChainCollider2DComponent) == 24, "ChainCollider2DComponent must be exactly 24 bytes");
	static_assert(std::is_trivially_copyable_v<ChainCollider2DComponent>, "ChainCollider2DComponent must be trivially copyable");

	struct CompositeCollider2DComponent
	{
		float Density = 1.0f;
		float Friction = 0.5f;
		float Restitution = 0.0f;
		uint8_t GeometryType = 0; // 0 = Polygons, 1 = OutlineChain
		bool IsSensor = false;
		bool ShowCollider = true;
		uint8_t _Padding = 0;

		WE_SCHEMA_BODY(World, CompositeCollider2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D composite collider: merges Box and Polygon colliders across this entity and its children into a unified collision body."))
			WE_FIELD(Density, Float, Default(1.0f),
				Doc("Mass density per unit area."));
			WE_FIELD(Friction, Float, Default(0.5f),
				Doc("Surface friction against other colliders."));
			WE_FIELD(Restitution, Float, Default(0.0f),
				Doc("Bounciness restitution coefficient."));
			WE_FIELD(GeometryType, UInt8, Default(0),
				Doc("Composite geometry type: 0 = Polygons, 1 = OutlineChain."));
			WE_FIELD(IsSensor, Bool, Default(false),
				Doc("Sensor mode (triggers only, no physical response)."));
			WE_FIELD(ShowCollider, Bool, Default(true),
				Doc("Draw composite debug wireframe."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(CompositeCollider2DComponent) == 16, "CompositeCollider2DComponent must be exactly 16 bytes");
	static_assert(std::is_trivially_copyable_v<CompositeCollider2DComponent>, "CompositeCollider2DComponent must be trivially copyable");

	struct PlatformEffector2DComponent
	{
		float SurfaceArc = 180.0f;
		float RotationalOffset = 0.0f;
		bool OneWay = true;
		bool UseSideFriction = false;
		bool UseSideBounce = false;
		uint8_t _Padding[5] { 0, 0, 0, 0, 0 };

		WE_SCHEMA_BODY(World, PlatformEffector2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D platform effector: modifies collision behavior to enable one-way jump-through platforms."))
			WE_FIELD(SurfaceArc, Float, Default(180.0f),
				Doc("Angle of the solid surface in degrees (default 180 = top hemisphere)."));
			WE_FIELD(RotationalOffset, Float, Default(0.0f),
				Doc("Rotational offset in degrees from the entity up vector."));
			WE_FIELD(OneWay, Bool, Default(true),
				Doc("Whether one-way pass-through collision is enabled."));
			WE_FIELD(UseSideFriction, Bool, Default(false),
				Doc("Whether friction is applied on side contact."));
			WE_FIELD(UseSideBounce, Bool, Default(false),
				Doc("Whether bounce is applied on side contact."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PlatformEffector2DComponent) == 16, "PlatformEffector2DComponent must be exactly 16 bytes");
	static_assert(std::is_trivially_copyable_v<PlatformEffector2DComponent>, "PlatformEffector2DComponent must be trivially copyable");

	struct DistanceJoint2DComponent
	{
		entt::entity ConnectedEntity = entt::null;
		glm::vec2 AnchorSelf { 0.0f, 0.0f };
		glm::vec2 AnchorOther { 0.0f, 0.0f };
		float MinDistance = -1.0f;
		float MaxDistance = -1.0f;
		float Hertz = 0.0f;
		float DampingRatio = 0.7f;
		bool EnableLimit = false;
		bool EnableSpring = false;
		bool EnableCollision = false;
		uint8_t _Padding[1] { 0 };

		DistanceJoint2DComponent() = default;

		WE_SCHEMA_BODY(World, DistanceJoint2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D distance joint: constrains distance between two 2D rigid bodies, with optional min/max distance limits and spring-damper suspension."))
			WE_FIELD(ConnectedEntity, UInt64, Entity32,
				Doc("The target entity to connect with (must have a 2D RigidBody)."));
			WE_FIELD(AnchorSelf, Vec2,
				Doc("Anchor point in this entity local space."));
			WE_FIELD(AnchorOther, Vec2,
				Doc("Anchor point in the connected entity local space."));
			WE_FIELD(MinDistance, Float, 
				Doc("Minimum allowed distance; negative = derived from initial separation."));
			WE_FIELD(MaxDistance, Float, 
				Doc("Maximum allowed distance; negative = derived from initial separation."));
			WE_FIELD(Hertz, Float, Default(0.0f), Range(0.0f, 60.0f),
				Doc("Spring frequency in Hz (0 = rigid rod, > 0 = springy soft constraint)."));
			WE_FIELD(DampingRatio, Float, Default(0.7f), Range(0.0f, 10.0f),
				Doc("Spring damping ratio (0 = no damping, 1 = critical damping)."));
			WE_FIELD(EnableLimit, Bool, Default(false),
				Doc("Whether MinDistance and MaxDistance clamping is active."));
			WE_FIELD(EnableSpring, Bool, Default(false),
				Doc("Whether spring-damper stiffness is active."));
			WE_FIELD(EnableCollision, Bool, Default(false),
				Doc("Whether the two connected bodies can collide with each other."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(DistanceJoint2DComponent) == 40, "DistanceJoint2DComponent must be exactly 40 bytes");
	static_assert(std::is_trivially_copyable_v<DistanceJoint2DComponent>, "DistanceJoint2DComponent must be trivially copyable");

	struct RevoluteJoint2DComponent
	{
		entt::entity ConnectedEntity = entt::null;
		glm::vec2 AnchorSelf { 0.0f, 0.0f };
		glm::vec2 AnchorOther { 0.0f, 0.0f };
		float LowerAngle = 0.0f;
		float UpperAngle = 0.0f;
		float MotorSpeed = 0.0f;
		float MaxMotorTorque = 10.0f;
		bool EnableLimit = false;
		bool EnableMotor = false;
		bool EnableCollision = false;
		uint8_t _Padding[1] { 0 };

		RevoluteJoint2DComponent() = default;

		WE_SCHEMA_BODY(World, RevoluteJoint2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D revolute (hinge/pin) joint: allows rotational motion around a shared anchor point with angle limits and rotational motor."))
			WE_FIELD(ConnectedEntity, UInt64, Entity32,
				Doc("The target entity to connect with (must have a 2D RigidBody)."));
			WE_FIELD(AnchorSelf, Vec2,
				Doc("Pin anchor point in this entity local space."));
			WE_FIELD(AnchorOther, Vec2,
				Doc("Pin anchor point in the connected entity local space."));
			WE_FIELD(LowerAngle, Float, Default(0.0f),
				Doc("Lower rotational angle limit in degrees."));
			WE_FIELD(UpperAngle, Float, Default(0.0f),
				Doc("Upper rotational angle limit in degrees."));
			WE_FIELD(MotorSpeed, Float, Default(0.0f),
				Doc("Target motor rotational speed in degrees per second."));
			WE_FIELD(MaxMotorTorque, Float, Default(10.0f), Range(0.0f, 10000.0f),
				Doc("Maximum motor torque in N*m."));
			WE_FIELD(EnableLimit, Bool, Default(false),
				Doc("Whether angle limits are enforced."));
			WE_FIELD(EnableMotor, Bool, Default(false),
				Doc("Whether the rotational motor is active."));
			WE_FIELD(EnableCollision, Bool, Default(false),
				Doc("Whether the two connected bodies can collide with each other."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(RevoluteJoint2DComponent) == 40, "RevoluteJoint2DComponent must be exactly 40 bytes");
	static_assert(std::is_trivially_copyable_v<RevoluteJoint2DComponent>, "RevoluteJoint2DComponent must be trivially copyable");

	struct PrismaticJoint2DComponent
	{
		entt::entity ConnectedEntity = entt::null;
		glm::vec2 AnchorSelf { 0.0f, 0.0f };
		glm::vec2 AnchorOther { 0.0f, 0.0f };
		glm::vec2 Axis { 1.0f, 0.0f };
		float LowerTranslation = -1.0f;
		float UpperTranslation = 1.0f;
		float MotorSpeed = 0.0f;
		float MaxMotorForce = 50.0f;
		bool EnableLimit = false;
		bool EnableMotor = false;
		bool EnableCollision = false;
		uint8_t _Padding[1] { 0 };

		PrismaticJoint2DComponent() = default;

		WE_SCHEMA_BODY(World, PrismaticJoint2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D prismatic (slider) joint: allows linear motion along a specified axis with translation limits and linear motor."))
			WE_FIELD(ConnectedEntity, UInt64, Entity32,
				Doc("The target entity to connect with (must have a 2D RigidBody)."));
			WE_FIELD(AnchorSelf, Vec2,
				Doc("Anchor point in this entity local space."));
			WE_FIELD(AnchorOther, Vec2,
				Doc("Anchor point in the connected entity local space."));
			WE_FIELD(Axis, Vec2,
				Doc("Sliding translation axis in this entity local space."));
			WE_FIELD(LowerTranslation, Float,
				Doc("Lower translation limit in meters."));
			WE_FIELD(UpperTranslation, Float, Default(1.0f),
				Doc("Upper translation limit in meters."));
			WE_FIELD(MotorSpeed, Float, Default(0.0f),
				Doc("Target linear motor speed in meters per second."));
			WE_FIELD(MaxMotorForce, Float, Default(50.0f), Range(0.0f, 10000.0f),
				Doc("Maximum linear motor force in Newtons."));
			WE_FIELD(EnableLimit, Bool, Default(false),
				Doc("Whether translation limits are enforced."));
			WE_FIELD(EnableMotor, Bool, Default(false),
				Doc("Whether the linear motor is active."));
			WE_FIELD(EnableCollision, Bool, Default(false),
				Doc("Whether the two connected bodies can collide with each other."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PrismaticJoint2DComponent) == 48, "PrismaticJoint2DComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<PrismaticJoint2DComponent>, "PrismaticJoint2DComponent must be trivially copyable");

	struct WheelJoint2DComponent
	{
		entt::entity ConnectedEntity = entt::null;
		glm::vec2 AnchorSelf { 0.0f, 0.0f };
		glm::vec2 AnchorOther { 0.0f, 0.0f };
		glm::vec2 SuspensionAxis { 0.0f, 1.0f };
		float Hertz = 4.0f;
		float DampingRatio = 0.7f;
		float LowerTranslation = -0.2f;
		float UpperTranslation = 0.2f;
		float MotorSpeed = 0.0f;
		float MaxMotorTorque = 20.0f;
		bool EnableLimit = true;
		bool EnableMotor = false;
		bool EnableCollision = false;
		uint8_t _Padding[1] { 0 };

		WheelJoint2DComponent() = default;

		WE_SCHEMA_BODY(World, WheelJoint2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D wheel joint: provides vehicle wheel suspension with spring-damper suspension axis, travel limits, and rotational drive motor."))
			WE_FIELD(ConnectedEntity, UInt64, Entity32,
				Doc("The target entity to connect with (must have a 2D RigidBody)."));
			WE_FIELD(AnchorSelf, Vec2,
				Doc("Wheel mount anchor point in this entity local space."));
			WE_FIELD(AnchorOther, Vec2,
				Doc("Wheel axle anchor point in the connected entity local space."));
			WE_FIELD(SuspensionAxis, Vec2,
				Doc("Suspension shock-absorber axis in this entity local space."));
			WE_FIELD(Hertz, Float, Default(4.0f), Range(0.0f, 60.0f),
				Doc("Suspension spring frequency in Hz."));
			WE_FIELD(DampingRatio, Float, Default(0.7f), Range(0.0f, 10.0f),
				Doc("Suspension spring damping ratio."));
			WE_FIELD(LowerTranslation, Float,
				Doc("Lower suspension travel limit in meters."));
			WE_FIELD(UpperTranslation, Float, Default(0.2f),
				Doc("Upper suspension travel limit in meters."));
			WE_FIELD(MotorSpeed, Float, Default(0.0f),
				Doc("Wheel drive motor target speed in degrees per second."));
			WE_FIELD(MaxMotorTorque, Float, Default(20.0f), Range(0.0f, 10000.0f),
				Doc("Maximum wheel motor torque in N*m."));
			WE_FIELD(EnableLimit, Bool, Default(true),
				Doc("Whether suspension travel limits are enforced."));
			WE_FIELD(EnableMotor, Bool, Default(false),
				Doc("Whether wheel drive motor is active."));
			WE_FIELD(EnableCollision, Bool, Default(false),
				Doc("Whether the two connected bodies can collide with each other."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(WheelJoint2DComponent) == 56, "WheelJoint2DComponent must be exactly 56 bytes");
	static_assert(std::is_trivially_copyable_v<WheelJoint2DComponent>, "WheelJoint2DComponent must be trivially copyable");

	struct AreaEffector2DComponent
	{
		glm::vec2 ForceDirection { 0.0f, 1.0f };
		float ForceMagnitude = 10.0f;
		float LinearDrag = 0.5f;
		float AngularDrag = 0.5f;
		uint8_t ForceMode = 0; // 0 = Directional, 1 = PointAttraction, 2 = PointRepulsion
		bool UseGlobalCoordinates = false;
		bool AffectsInertia = false;
		bool Enabled = true;
		uint8_t _Padding[4] { 0, 0, 0, 0 };

		AreaEffector2DComponent() = default;

		WE_SCHEMA_BODY(World, AreaEffector2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D area effector: applies directional wind forces or point attraction/repulsion to dynamic bodies inside this sensor volume."))
			WE_FIELD(ForceDirection, Vec2,
				Doc("Direction vector of the applied force when in Directional mode."));
			WE_FIELD(ForceMagnitude, Float, Default(10.0f), Range(0.0f, 10000.0f),
				Doc("Magnitude of the force in Newtons (or acceleration if AffectsInertia is true)."));
			WE_FIELD(LinearDrag, Float, Default(0.5f), Range(0.0f, 100.0f),
				Doc("Linear air resistance/drag applied to bodies inside the volume."));
			WE_FIELD(AngularDrag, Float, Default(0.5f), Range(0.0f, 100.0f),
				Doc("Rotational air resistance/drag applied to bodies inside the volume."));
			WE_FIELD(ForceMode, UInt8, Default(0),
				Doc("0 = Directional (constant wind vector), 1 = PointAttraction (towards center), 2 = PointRepulsion (away from center)."));
			WE_FIELD(UseGlobalCoordinates, Bool, Default(false),
				Doc("Whether ForceDirection is in world coordinates (true) or rotates with the entity (false)."));
			WE_FIELD(AffectsInertia, Bool, Default(false),
				Doc("Whether force scales with body mass (acceleration mode) or is constant."));
			WE_FIELD(Enabled, Bool, Default(true),
				Doc("Whether this area effector is active."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(AreaEffector2DComponent) == 28, "AreaEffector2DComponent must be exactly 28 bytes");
	static_assert(std::is_trivially_copyable_v<AreaEffector2DComponent>, "AreaEffector2DComponent must be trivially copyable");

	struct BuoyancyEffector2DComponent
	{
		float Density = 2.0f;
		float SurfaceLevel = 0.0f;
		float LinearDrag = 2.5f;
		float AngularDrag = 1.5f;
		glm::vec2 FlowVelocity { 0.0f, 0.0f };
		bool Enabled = true;
		uint8_t _Padding[7] { 0, 0, 0, 0, 0, 0, 0 };

		BuoyancyEffector2DComponent() = default;

		WE_SCHEMA_BODY(World, BuoyancyEffector2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D buoyancy effector: simulates fluid submersion, counter-gravity buoyancy, and fluid drag resistance."))
			WE_FIELD(Density, Float, Default(2.0f), Range(0.01f, 100.0f),
				Doc("Fluid density relative to body density (higher values cause stronger upward buoyancy floatation)."));
			WE_FIELD(SurfaceLevel, Float, Default(0.0f),
				Doc("Water surface Y height in local coordinates above the entity center."));
			WE_FIELD(LinearDrag, Float, Default(2.5f), Range(0.0f, 100.0f),
				Doc("Fluid linear viscous drag coefficient dampening body velocity."));
			WE_FIELD(AngularDrag, Float, Default(1.5f), Range(0.0f, 100.0f),
				Doc("Fluid rotational drag coefficient dampening spin."));
			WE_FIELD(FlowVelocity, Vec2,
				Doc("Current/river flow velocity vector dragging submerged objects."));
			WE_FIELD(Enabled, Bool, Default(true),
				Doc("Whether this buoyancy effector is active."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(BuoyancyEffector2DComponent) == 32, "BuoyancyEffector2DComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<BuoyancyEffector2DComponent>, "BuoyancyEffector2DComponent must be trivially copyable");

	struct SurfaceEffector2DComponent
	{
		float Speed = 3.0f;
		float ForceScale = 1.0f;
		bool Enabled = true;
		uint8_t _Padding[7] { 0, 0, 0, 0, 0, 0, 0 };

		SurfaceEffector2DComponent() = default;

		WE_SCHEMA_BODY(World, SurfaceEffector2DComponent, Component)
			WE_SCHEMA_META(Category("Physics/2D"),
				Doc("2D surface effector: conveyor belt that propels contacting dynamic bodies along the surface tangent."))
			WE_FIELD(Speed, Float, Default(3.0f), Range(0.0f, 100.0f),
				Doc("Tangent speed in meters per second pushing bodies touching this surface."));
			WE_FIELD(ForceScale, Float, Default(1.0f), Range(0.0f, 10.0f),
				Doc("Scale factor for conveyor friction drive force."));
			WE_FIELD(Enabled, Bool, Default(true),
				Doc("Whether this surface effector is active."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SurfaceEffector2DComponent) == 16, "SurfaceEffector2DComponent must be exactly 16 bytes");
	static_assert(std::is_trivially_copyable_v<SurfaceEffector2DComponent>, "SurfaceEffector2DComponent must be trivially copyable");


	struct RigidBody3DComponent
	{
		enum class MotionType
		{
			Static = 0, Kinematic, Dynamic
		};
		WE_ENUM_SCHEMA(World, MotionType, Int32)
			WE_ENUM_VALUE(Static);
			WE_ENUM_VALUE(Kinematic);
			WE_ENUM_VALUE(Dynamic);
		WE_ENUM_END

		MotionType Type = MotionType::Static;
		float Mass = 1.0f;
		float LinearDamping = 0.0f;
		float AngularDamping = 0.0f;
		float Friction = 0.5f;
		float Restitution = 0.2f;
		bool UseGravity = true;
		bool Ccd = false;
		std::uint32_t Layer = 1u;
		std::uint32_t Mask = 0xFFFFFFFFu;
		bool IsSensor = false;

		WE_SCHEMA_BODY(World, RigidBody3DComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Jolt body: Mass and the damping terms drive Dynamic bodies, UseGravity opts into scene gravity, and Static bodies never move."))
			WE_FIELD(Type, Enum, Id(0x5242334454595045), Of(MotionType),
				Doc("Static never moves, Kinematic moves only through code, Dynamic follows forces and gravity."));
			WE_FIELD(Mass, Float, Id(0x524233444D415353), Range(0.0f, 100000.0f),
				Doc("Mass in kilograms used for Dynamic bodies (the shape only contributes inertia)."));
			WE_FIELD(LinearDamping, Float, Id(0x524233444C4E4450), Range(0.0f, 100.0f),
				Doc("Velocity damping per second: higher values stop a sliding body faster."));
			WE_FIELD(AngularDamping, Float, Id(0x52423344414E4744), Range(0.0f, 100.0f),
				Doc("Spin damping per second: higher values stop a rotating body faster."));
			WE_FIELD(Friction, Float, Id(0x5242334446524943), Range(0.0f, 1.0f),
				Doc("Surface friction against other bodies (0 = ice, 1 = rough)."));
			WE_FIELD(Restitution, Float, Id(0x5242334452455354), Range(0.0f, 1.0f),
				Doc("Bounciness: 0 = no bounce, 1 = perfectly elastic."));
			WE_FIELD(UseGravity, Bool, Id(0x5242334447525654),
				Doc("Apply the scene gravity to this body (see Project Settings ▶ Physics)."));
			WE_FIELD(Layer, UInt32,
				Doc("Collision category bits of this body. Two bodies interact only when (LayerA and MaskB) and (LayerB and MaskA) are both non-zero."));
			WE_FIELD(Mask, UInt32,
				Doc("Collision category bits this body accepts. Two bodies interact only when (LayerA and MaskB) and (LayerB and MaskA) are both non-zero."));
			WE_FIELD(IsSensor, Bool,
				Doc("Sensor: the whole body reports overlaps as trigger events but never blocks or bounces (Jolt sensors are body-wide)."));
			WE_FIELD(Ccd, Bool,
				Doc("Continuous collision detection: sweep this fast body so it cannot tunnel through thin geometry."));
		WE_SCHEMA_END
	};

	struct BoxCollider3DComponent
	{
		glm::vec3 HalfExtents { 0.5f, 0.5f, 0.5f };
		glm::vec3 Offset { 0.0f, 0.0f, 0.0f };

		WE_SCHEMA_BODY(World, BoxCollider3DComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Box shape: HalfExtents are local half sizes scaled by the entity transform and Offset is a local offset applied unscaled."))
			WE_FIELD(HalfExtents, Vec3, Id(0x42334448414C4658),
				Doc("Half size of the box in local units (scaled by the entity transform)."));
			WE_FIELD(Offset, Vec3, Id(0x4233444F46465354),
				Doc("Shape centre offset in local units (not scaled by the entity transform)."));
		WE_SCHEMA_END
	};

	struct SphereCollider3DComponent
	{
		float Radius = 0.5f;
		glm::vec3 Offset { 0.0f, 0.0f, 0.0f };

		WE_SCHEMA_BODY(World, SphereCollider3DComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Sphere shape: Radius in local units with a local Offset applied unscaled."))
			WE_FIELD(Radius, Float, Id(0x5333445241444955), Range(0.0f, 100000.0f),
				Doc("Sphere radius in local units (scaled by the entity transform)."));
			WE_FIELD(Offset, Vec3, Id(0x5333444F46465354),
				Doc("Shape centre offset in local units (not scaled by the entity transform)."));
		WE_SCHEMA_END
	};

	struct CapsuleCollider3DComponent
	{
		float Radius = 0.5f;
		float HalfHeight = 0.5f;
		glm::vec3 Offset { 0.0f, 0.0f, 0.0f };

		WE_SCHEMA_BODY(World, CapsuleCollider3DComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Capsule along the entity's local Y axis: HalfHeight is the cylinder half height excluding the two hemisphere caps."))
			WE_FIELD(Radius, Float, Id(0x4333445241444955), Range(0.0f, 100000.0f),
				Doc("Radius of the capsule and its two hemisphere caps."));
			WE_FIELD(HalfHeight, Float, Id(0x43334448414C4648), Range(0.0f, 100000.0f),
				Doc("Half height of the cylinder segment (excludes the hemisphere caps)."));
			WE_FIELD(Offset, Vec3, Id(0x4333444F46465354),
				Doc("Shape centre offset in local units (not scaled by the entity transform)."));
		WE_SCHEMA_END
	};

	//
	//
	struct JointComponent
	{
		enum class JointKind
		{
			Fixed = 0, Distance, Hinge, Slider, Cone, SwingTwist, SixDOF
		};
		WE_ENUM_SCHEMA(World, JointKind, Int32)
			WE_ENUM_VALUE(Fixed);
			WE_ENUM_VALUE(Distance);
			WE_ENUM_VALUE(Hinge);
			WE_ENUM_VALUE(Slider);
			WE_ENUM_VALUE(Cone);
			WE_ENUM_VALUE(SwingTwist);
			WE_ENUM_VALUE(SixDOF);
		WE_ENUM_END

		entt::entity Connected = entt::null;   // 4B (offset 0)
		JointKind Type = JointKind::Fixed;     // 4B (offset 4)
		glm::vec3 AnchorSelf { 0.0f };         // 12B (offset 8)
		glm::vec3 AnchorOther { 0.0f };        // 12B (offset 20)
		glm::vec3 Axis { 0.0f, 1.0f, 0.0f };   // 12B (offset 32)
		float MinDistance = -1.0f;             // 4B (offset 44)
		float MaxDistance = -1.0f;             // 4B (offset 48)
		// Whether collision between connected rigid bodies is permitted (defaults to false).
		bool EnableCollision = false;          // 1B (offset 52)
		bool EnableMotor = false;              // 1B (offset 53)
		uint16_t ReservedFlags = 0;            // 2B (offset 54..55)
		float MotorTargetVelocity = 0.0f;      // 4B (offset 56)
		float MotorMaxForce = 100.0f;          // 4B (offset 60)
		// WP3:the 2D b2JointId lives in the Scene-internal table; the component keeps only schema fields.

		WE_SCHEMA_BODY(World, JointComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Constraint between this entity and another body. Supports Fixed, Distance, Hinge, Slider, Cone, SwingTwist, and SixDOF with optional motor drive."))
			WE_FIELD(Connected, UInt64, Entity32,
				Doc("The other body of the joint. Both entities must use the same physics backend (2D or 3D)."));
			WE_FIELD(Type, Enum, Of(JointKind),
				Doc("Fixed = weld, Distance = distance range, Hinge = 1D revolute, Slider = 1D prismatic, Cone = cone limit, SwingTwist = anatomical ragdoll cone+twist, SixDOF = 6-DOF constraint."));
			WE_FIELD(AnchorSelf, Vec3,
				Doc("Joint anchor in this entity's local space."));
			WE_FIELD(AnchorOther, Vec3,
				Doc("Joint anchor in the connected entity's local space."));
			WE_FIELD(Axis, Vec3,
				Doc("Primary rotation or sliding axis in this entity's local space."));
			WE_FIELD(MinDistance, Float,
				Doc("Distance/Slider: min separation (m); Hinge/Cone/SwingTwist/SixDOF: min angle or swing cone half-angle (deg)."));
			WE_FIELD(MaxDistance, Float,
				Doc("Distance/Slider: max separation (m); Hinge/Cone/SwingTwist/SixDOF: max angle or twist half-angle (deg)."));
			WE_FIELD(EnableCollision, Bool,
				Doc("Allow the two connected bodies to collide with each other (off by default)."));
			WE_FIELD(EnableMotor, Bool,
				Doc("Enable powered angular or linear motor drive on Hinge, Slider, SwingTwist, or SixDOF joints."));
			WE_FIELD(MotorTargetVelocity, Float,
				Doc("Target motor angular velocity (rad/s) for Hinge/SwingTwist/SixDOF or linear velocity (m/s) for Slider."));
			WE_FIELD(MotorMaxForce, Float, Range(0.0f, 1000000.0f), Default(100.0f),
				Doc("Maximum motor torque (N*m) or linear force (N) applied to reach target velocity."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(JointComponent) == 64, "JointComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<JointComponent>, "JointComponent must be trivially copyable");
	static_assert(offsetof(JointComponent, Connected) == 0, "Connected offset mismatch");
	static_assert(offsetof(JointComponent, Type) == 4, "Type offset mismatch");
	static_assert(offsetof(JointComponent, AnchorSelf) == 8, "AnchorSelf offset mismatch");
	static_assert(offsetof(JointComponent, AnchorOther) == 20, "AnchorOther offset mismatch");
	static_assert(offsetof(JointComponent, Axis) == 32, "Axis offset mismatch");
	static_assert(offsetof(JointComponent, MinDistance) == 44, "MinDistance offset mismatch");
	static_assert(offsetof(JointComponent, MaxDistance) == 48, "MaxDistance offset mismatch");
	static_assert(offsetof(JointComponent, EnableCollision) == 52, "EnableCollision offset mismatch");
	static_assert(offsetof(JointComponent, EnableMotor) == 53, "EnableMotor offset mismatch");
	static_assert(offsetof(JointComponent, MotorTargetVelocity) == 56, "MotorTargetVelocity offset mismatch");
	static_assert(offsetof(JointComponent, MotorMaxForce) == 60, "MotorMaxForce offset mismatch");

	struct MeshCollider3DComponent
	{
		enum class ColliderMode
		{
			ConvexHull = 0, StaticTriangles
		};
		WE_ENUM_SCHEMA(World, ColliderMode, Int32)
			WE_ENUM_VALUE(ConvexHull);
			WE_ENUM_VALUE(StaticTriangles);
		WE_ENUM_END

		ColliderMode Mode = ColliderMode::ConvexHull;
		AssetRef Mesh;

		WE_SCHEMA_BODY(World, MeshCollider3DComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Mesh-derived collision: an empty Mesh uses the entity's MeshRenderer mesh, StaticTriangles only works on Static bodies, and the editor draws no outline for it."))
			WE_FIELD(Mode, Enum, Id(0x4D33444D4F444530), Of(ColliderMode),
				Doc("ConvexHull works on every body type; StaticTriangles is only allowed on Static bodies."));
			WE_FIELD(Mesh, Asset, Id(0x4D33445041544830), Of("Model"),
				Doc("Collision model asset (.wmodel); empty = reuse the MeshRenderer mesh on the same entity. glTF/GLB sources must be imported to .wmodel first."));
		WE_SCHEMA_END
	};

	//
	struct PartitionVolumeComponent
	{
		glm::vec3 HalfExtents { 50.0f, 25.0f, 50.0f };
		uint32_t OverrideCellSize { 16 };
		float OverrideStreamingRadius { 64.0f };
		bool Active { true };
		uint8_t _Padding[3] { 0, 0, 0 };

		PartitionVolumeComponent() = default;
		PartitionVolumeComponent(const glm::vec3& extents, uint32_t cellSize = 16, float radius = 64.0f)
			: HalfExtents(extents), OverrideCellSize(cellSize), OverrideStreamingRadius(radius), Active(true) {}

		bool Contains(const glm::vec3& worldPos, const glm::vec3& volumeCenter) const
		{
			if (!Active) return false;
			const glm::vec3 delta = glm::abs(worldPos - volumeCenter);
			return delta.x <= HalfExtents.x && delta.y <= HalfExtents.y && delta.z <= HalfExtents.z;
		}

		WE_SCHEMA_BODY(World, PartitionVolumeComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("Spatial partition volume that overrides grid cell size and streaming radius for entities inside it."))
			WE_FIELD(HalfExtents, Vec3, Id(0x50564C48414C4658),
				Doc("Half size of the partition volume box in world meters."));
			WE_FIELD(OverrideCellSize, UInt32, Id(0x50564C43454C4C53),
				Doc("Local cell size in meters (e.g. 16m for dense cities)."));
			WE_FIELD(OverrideStreamingRadius, Float, Id(0x50564C5354524144),
				Doc("Local streaming load radius in meters."));
			WE_FIELD(Active, Bool, Id(0x50564C4143544956),
				Doc("Whether this partition volume is currently active."));
		WE_SCHEMA_END
	};

	struct LevelEntityComponent
	{
		uint32_t DataLayerMask { 1 };

		LevelEntityComponent() = default;
		explicit LevelEntityComponent(uint32_t mask) : DataLayerMask(mask) {}

		WE_SCHEMA_BODY(World, LevelEntityComponent, Component)
			WE_SCHEMA_META(Category("Scene"),
				Doc("Level 2.0 data-layer membership: which level data layers this entity belongs to."),
				NotInPrefab())
			WE_FIELD(DataLayerMask, UInt32, Id(0x4C564C4C41594552), Default(1),
				Group("Level"),
				Doc("Bitmask matching the level package manifest DataLayers[].Mask; 0 = always visible."));
		WE_SCHEMA_END
	};


	struct AudioSourceComponent
	{
		AssetRef Sound;
		float Volume = 1.0f;
		float Pitch = 1.0f;
		float MinDistance = 1.0f;
		float MaxDistance = 25.0f;
		bool Spatial3D = true;
		bool Looping = false;
		bool PlayOnAwake = true;
		uint8_t _Padding = 0;

		AudioSourceComponent() = default;

		WE_SCHEMA_BODY(World, AudioSourceComponent, Component)
			WE_SCHEMA_META(Category("Audio"),
				Doc("3D/2D Audio Source: plays a .wsound event or audio clip with distance attenuation and spatial panning."))
			WE_FIELD(Sound, Asset, Of("SoundEvent"),
				Doc("Sound event or audio asset to play."));
			WE_FIELD(Volume, Float, Range(0.0f, 4.0f),
				Doc("Playback volume gain multiplier (1.0 = 0dB)."));
			WE_FIELD(Pitch, Float, Range(0.1f, 4.0f),
				Doc("Playback pitch multiplier (1.0 = normal, 2.0 = +1 octave)."));
			WE_FIELD(MinDistance, Float, Range(0.1f, 1000.0f),
				Doc("Minimum distance in meters where sound plays at full volume."));
			WE_FIELD(MaxDistance, Float, Range(0.5f, 5000.0f),
				Doc("Maximum distance in meters where sound fades out completely."));
			WE_FIELD(Spatial3D, Bool,
				Doc("Enable 3D spatial positioning and distance attenuation."));
			WE_FIELD(Looping, Bool,
				Doc("Whether the sound repeats continuously."));
			WE_FIELD(PlayOnAwake, Bool,
				Doc("Automatically start playing when scene starts."));
		WE_SCHEMA_END
	};

	struct AudioListenerComponent
	{
		float VolumeScale = 1.0f;
		bool Active = true;
		uint8_t _Padding[3] { 0, 0, 0 };

		AudioListenerComponent() = default;

		WE_SCHEMA_BODY(World, AudioListenerComponent, Component)
			WE_SCHEMA_META(Category("Audio"),
				Doc("Audio Listener: receives 3D spatial sound from the scene (usually attached to the Camera)."))
			WE_FIELD(VolumeScale, Float, Range(0.0f, 2.0f),
				Doc("Master volume scaling factor for this listener."));
			WE_FIELD(Active, Bool,
				Doc("Whether this listener actively receives sound."));
		WE_SCHEMA_END
	};

	enum class PhysMatCombineMode : uint8_t
	{
		Average = 0,
		Minimum = 1,
		Multiply = 2,
		Maximum = 3
	};
	WE_ENUM_SCHEMA(World, PhysMatCombineMode, UInt8)
		WE_ENUM_VALUE(Average);
		WE_ENUM_VALUE(Minimum);
		WE_ENUM_VALUE(Multiply);
		WE_ENUM_VALUE(Maximum);
	WE_ENUM_END

	struct PhysicsMaterialComponent
	{
		AssetRef Material;
		float Friction = 0.5f;
		float Restitution = 0.0f;
		PhysMatCombineMode FrictionCombine = PhysMatCombineMode::Average;
		PhysMatCombineMode RestitutionCombine = PhysMatCombineMode::Average;
		uint8_t _Padding[6] { 0, 0, 0, 0, 0, 0 };

		PhysicsMaterialComponent() = default;

		WE_SCHEMA_BODY(World, PhysicsMaterialComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Physics Material properties for friction, bounciness and combine algorithms."))
			WE_FIELD(Material, Asset, Of("PhysicsMaterial"),
				Doc("Path to .wphysmat physical material asset."));
			WE_FIELD(Friction, Float, Range(0.0f, 2.0f),
				Doc("Surface friction coefficient."));
			WE_FIELD(Restitution, Float, Range(0.0f, 1.0f),
				Doc("Surface elasticity / bounciness coefficient."));
			WE_FIELD(FrictionCombine, Enum, Of(PhysMatCombineMode),
				Doc("Friction combine mode when contacting another surface."));
			WE_FIELD(RestitutionCombine, Enum, Of(PhysMatCombineMode),
				Doc("Restitution combine mode when contacting another surface."));
		WE_SCHEMA_END
	};

	struct CharacterControllerComponent
	{
		glm::vec3 Velocity { 0.0f };             // 12B

		float StepOffset = 0.3f;                 // 4B
		float SlopeLimitDeg = 45.0f;             // 4B
		float SkinWidth = 0.02f;                 // 4B
		float CoyoteDuration = 0.12f;            // 4B
		float JumpBufferDuration = 0.10f;        // 4B
		float CoyoteTimer = 0.0f;                // 4B
		float JumpBufferTimer = 0.0f;            // 4B
		float GravityScale = 1.0f;               // 4B
		bool Grounded = false;                   // 1B
		bool IsSliding = false;                  // 1B
		bool LockZPlane = false;                 // 1B
		uint8_t CollisionFlags = 0;              // 1B
		uint32_t CollisionMask = 0xFFFFFFFF;     // 4B
		uint32_t CollisionLayer = 1;             // 4B
		uint8_t _Padding[8] { 0 };               // 8B

		CharacterControllerComponent() = default;

		WE_SCHEMA_BODY(World, CharacterControllerComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Kinematic Character Controller for unified 2D and 3D Move-and-Slide, slope limiting, and jump buffering."))
			WE_FIELD(Velocity, Vec3,
				Doc("Current movement velocity."));
			WE_FIELD(StepOffset, Float, Range(0.0f, 1.0f),
				Doc("Maximum vertical step-up obstacle height."));
			WE_FIELD(SlopeLimitDeg, Float, Range(0.0f, 89.0f),
				Doc("Maximum walkable slope angle in degrees."));
			WE_FIELD(SkinWidth, Float, Range(0.001f, 0.1f),
				Doc("Small margin outward to prevent collision tunneling."));
			WE_FIELD(CoyoteDuration, Float, Range(0.0f, 0.5f),
				Doc("Coyote time window (seconds) allowing jumping after leaving a ledge."));
			WE_FIELD(JumpBufferDuration, Float, Range(0.0f, 0.5f),
				Doc("Jump buffer window (seconds) queuing jump requests before landing."));
			WE_FIELD(GravityScale, Float, Range(0.0f, 5.0f),
				Doc("Gravity scale factor."));
			WE_FIELD(Grounded, Bool,
				Doc("True if currently standing firmly on the ground."));
			WE_FIELD(IsSliding, Bool,
				Doc("True if currently sliding down a steep slope exceeding SlopeLimitDeg."));
			WE_FIELD(LockZPlane, Bool,
				Doc("True if movement is constrained to 2D XY plane."));
		WE_SCHEMA_END
	};

	struct VirtualCameraComponent
	{
		glm::vec3 FollowOffset { 0.0f, 0.0f, 10.0f };   // 12B
		glm::vec3 Damping { 0.1f, 0.1f, 0.1f };          // 12B
		glm::vec2 DeadZone { 0.1f, 0.1f };              // 8B
		float LookaheadTime = 0.0f;                     // 4B
		float ScreenShakeTrauma = 0.0f;                 // 4B
		float ScreenShakeFrequency = 15.0f;             // 4B
		float ScreenShakeDecay = 1.0f;                  // 4B
		int32_t Priority = 10;                          // 4B
		uint32_t FollowTarget = 0;                      // 4B
		uint16_t Flags = 1;                             // 2B (bit 0: Active, bit 1: Confine, bit 2: LockZ)
		uint8_t _Padding[6] { 0 };                      // 6B

		VirtualCameraComponent() = default;

		WE_SCHEMA_BODY(World, VirtualCameraComponent, Component)
			WE_SCHEMA_META(Category("Camera"),
				Doc("Cinemachine-style virtual camera for smooth target tracking, deadzone, lookahead, and screen shake."))
			WE_FIELD(FollowOffset, Vec3,
				Doc("Offset from target position."));
			WE_FIELD(Damping, Vec3,
				Doc("Smooth damping factor for tracking."));
			WE_FIELD(DeadZone, Vec2,
				Doc("Normalized screen-space deadzone half-extents."));
			WE_FIELD(LookaheadTime, Float, Range(0.0f, 2.0f),
				Doc("Target velocity lookahead prediction time in seconds."));
			WE_FIELD(ScreenShakeTrauma, Float, Range(0.0f, 1.0f),
				Doc("Current screen shake trauma value [0, 1]."));
			WE_FIELD(ScreenShakeFrequency, Float, Range(1.0f, 50.0f),
				Doc("Screen shake frequency in Hz."));
			WE_FIELD(ScreenShakeDecay, Float, Range(0.1f, 10.0f),
				Doc("Rate at which trauma decays per second."));
			WE_FIELD(Priority, Int32,
				Doc("Virtual camera activation priority."));
		WE_SCHEMA_END
	};

	struct PostProcessComponent
	{
		glm::vec4 OutlineColor { 1.0f, 1.0f, 0.0f, 1.0f }; // 16B
		float FlashWhiteIntensity = 0.0f;                  // 4B
		float FlashWhiteDecay = 5.0f;                      // 4B
		float OutlineWidth = 0.0f;                         // 4B
		float DissolveProgress = 0.0f;                     // 4B
		float BloomIntensity = 0.0f;                       // 4B
		float BloomThreshold = 1.0f;                       // 4B
		float VignetteIntensity = 0.0f;                    // 4B
		float ChromaticAberration = 0.0f;                  // 4B
		bool Enabled = true;                               // 1B
		bool LutEnabled = false;                           // 1B
		uint8_t _Padding[6] { 0 };                        // 10B

		PostProcessComponent() = default;

		WE_SCHEMA_BODY(World, PostProcessComponent, Component)
			WE_SCHEMA_META(Category("Effects"),
				Doc("Fullscreen post-processing volume settings: hit flash, outline, dissolve, bloom, and color grading."))
			WE_FIELD(OutlineColor, Vec4,
				Doc("Outline silhouette edge color."));
			WE_FIELD(FlashWhiteIntensity, Float, Range(0.0f, 1.0f),
				Doc("Flash-white hit reaction intensity."));
			WE_FIELD(FlashWhiteDecay, Float, Range(0.1f, 20.0f),
				Doc("Flash-white decay speed per second."));
			WE_FIELD(OutlineWidth, Float, Range(0.0f, 10.0f),
				Doc("Silhouette outline width in pixels."));
			WE_FIELD(DissolveProgress, Float, Range(0.0f, 1.0f),
				Doc("Dissolve effect cutoff progress [0, 1]."));
			WE_FIELD(BloomIntensity, Float, Range(0.0f, 5.0f),
				Doc("Dual-Kawase bloom glow intensity."));
			WE_FIELD(BloomThreshold, Float, Range(0.0f, 5.0f),
				Doc("Luminance threshold for bloom extraction."));
			WE_FIELD(VignetteIntensity, Float, Range(0.0f, 1.0f),
				Doc("Vignette border darkening intensity."));
			WE_FIELD(ChromaticAberration, Float, Range(0.0f, 1.0f),
				Doc("Radial chromatic aberration color fringing amount."));
			WE_FIELD(Enabled, Bool,
				Doc("Master toggle for post-processing volume."));
		WE_SCHEMA_END
	};
	struct TerrainComponent
	{
		AssetRef TerrainAsset;                           // 16B (offset 0)
		float CellSize { 1.0f };                         // 4B  (offset 16)
		float HeightScale { 1.0f };                      // 4B  (offset 20)
		float MinHeight { 0.0f };                        // 4B  (offset 24)
		float MaxHeight { 256.0f };                      // 4B  (offset 28)
		uint32_t ChunkResolution { 64 };                 // 4B  (offset 32)
		float LodDistanceRatio { 1.5f };                 // 4B  (offset 36)
		uint32_t LayerCount { 4 };                       // 4B  (offset 40)
		uint8_t CastShadow { 1 };                        // 1B  (offset 44)
		uint8_t ReceiveShadow { 1 };                     // 1B  (offset 45)
		uint8_t HoleCutoutEnabled { 1 };                 // 1B  (offset 46)
		uint8_t EnableCollision { 1 };                   // 1B  (offset 47)

		TerrainComponent() = default;

		WE_SCHEMA_BODY(World, TerrainComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("3D heightfield terrain component with LOD chunks, multi-layer splat blending and collision."))
			WE_FIELD(TerrainAsset, Asset, Of("Terrain"),
				Doc("Reference to the .wterrain data asset containing heightfield and splatmap data."));
			WE_FIELD(CellSize, Float, Range(0.1f, 100.0f),
				Doc("World space grid cell spacing in units."));
			WE_FIELD(HeightScale, Float, Range(0.01f, 100.0f),
				Doc("Vertical scaling multiplier applied to heights."));
			WE_FIELD(MinHeight, Float,
				Doc("Minimum terrain elevation bound."));
			WE_FIELD(MaxHeight, Float,
				Doc("Maximum terrain elevation bound."));
			WE_FIELD(ChunkResolution, UInt32, Range(8, 256),
				Doc("Vertex resolution per terrain chunk quad (e.g. 64x64)."));
			WE_FIELD(LodDistanceRatio, Float, Range(0.5f, 10.0f),
				Doc("Distance transition ratio for chunk CDLOD transitions."));
			WE_FIELD(LayerCount, UInt32, ReadOnly, Default(4),
				Doc("WTER v1 always uses four RGBA material slots. Legacy counts are preserved but do not enable or disable layers."));
			WE_FIELD(CastShadow, UInt8, Default(1),
				Doc("Whether the terrain casts shadows into the scene."));
			WE_FIELD(ReceiveShadow, UInt8, Default(1),
				Doc("Whether the terrain receives shadow maps."));
			WE_FIELD(HoleCutoutEnabled, UInt8, Default(1),
				Doc("Enable cave/tunnel hole cutout rendering."));
			WE_FIELD(EnableCollision, UInt8, Default(1),
				Doc("Enable 3D heightfield physics collision."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(TerrainComponent) == 48, "TerrainComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<TerrainComponent>, "TerrainComponent must be trivially copyable");
	static_assert(offsetof(TerrainComponent, TerrainAsset) == 0, "TerrainAsset offset mismatch");
	static_assert(offsetof(TerrainComponent, CellSize) == 16, "CellSize offset mismatch");
	static_assert(offsetof(TerrainComponent, HeightScale) == 20, "HeightScale offset mismatch");
	static_assert(offsetof(TerrainComponent, MinHeight) == 24, "MinHeight offset mismatch");
	static_assert(offsetof(TerrainComponent, MaxHeight) == 28, "MaxHeight offset mismatch");
	static_assert(offsetof(TerrainComponent, ChunkResolution) == 32, "ChunkResolution offset mismatch");
	static_assert(offsetof(TerrainComponent, LodDistanceRatio) == 36, "LodDistanceRatio offset mismatch");
	static_assert(offsetof(TerrainComponent, LayerCount) == 40, "LayerCount offset mismatch");
	static_assert(offsetof(TerrainComponent, CastShadow) == 44, "CastShadow offset mismatch");
	static_assert(offsetof(TerrainComponent, ReceiveShadow) == 45, "ReceiveShadow offset mismatch");
	static_assert(offsetof(TerrainComponent, HoleCutoutEnabled) == 46, "HoleCutoutEnabled offset mismatch");
	static_assert(offsetof(TerrainComponent, EnableCollision) == 47, "EnableCollision offset mismatch");


	struct FoliageComponent
	{
		AssetRef FoliageAsset;                            // 16B (offset 0)
		float MaxCullDistance { 150.0f };                 // 4B  (offset 16)
		float FadeRange { 20.0f };                        // 4B  (offset 20)
		float WindStrength { 1.0f };                      // 4B  (offset 24)
		float WindFrequency { 1.0f };                     // 4B  (offset 28)
		uint32_t InstanceCount { 0 };                     // 4B  (offset 32)
		uint8_t CastShadow { 1 };                         // 1B  (offset 36)
		uint8_t ReceiveShadow { 1 };                      // 1B  (offset 37)
		uint8_t AlignToNormal { 1 };                      // 1B  (offset 38)
		uint8_t EnableWind { 1 };                         // 1B  (offset 39)
		uint8_t _Padding[8] { 0 };                        // 8B  (offset 40)

		FoliageComponent() = default;

		WE_SCHEMA_BODY(World, FoliageComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("GPU-instanced foliage and vegetation scatter cluster."))
			WE_FIELD(FoliageAsset, Asset, Of("Foliage"),
				Doc("Reference to the .wfoliage asset."));
			WE_FIELD(MaxCullDistance, Float, Range(10.0f, 1000.0f), Default(150.0f),
				Doc("Maximum view distance in meters before foliage is culled."));
			WE_FIELD(FadeRange, Float, Range(1.0f, 100.0f), Default(20.0f),
				Doc("Transition range for screen-door dither distance fade."));
			WE_FIELD(WindStrength, Float, Range(0.0f, 10.0f), Default(1.0f),
				Doc("Global wind bend strength multiplier."));
			WE_FIELD(WindFrequency, Float, Range(0.1f, 10.0f), Default(1.0f),
				Doc("Wind wave oscillation frequency."));
			WE_FIELD(InstanceCount, UInt32, Default(0),
				Doc("Total number of active foliage instances."));
			WE_FIELD(CastShadow, UInt8, Default(1),
				Doc("Whether foliage instances cast shadows."));
			WE_FIELD(ReceiveShadow, UInt8, Default(1),
				Doc("Whether foliage instances receive shadows."));
			WE_FIELD(AlignToNormal, UInt8, Default(1),
				Doc("Whether foliage rotates to align with ground/surface normals."));
			WE_FIELD(EnableWind, UInt8, Default(1),
				Doc("Whether wind sway vertex animation is active."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(FoliageComponent) == 48, "FoliageComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<FoliageComponent>, "FoliageComponent must be trivially copyable");
	static_assert(offsetof(FoliageComponent, FoliageAsset) == 0, "FoliageAsset offset mismatch");
	static_assert(offsetof(FoliageComponent, MaxCullDistance) == 16, "MaxCullDistance offset mismatch");
	static_assert(offsetof(FoliageComponent, FadeRange) == 20, "FadeRange offset mismatch");
	static_assert(offsetof(FoliageComponent, WindStrength) == 24, "WindStrength offset mismatch");
	static_assert(offsetof(FoliageComponent, WindFrequency) == 28, "WindFrequency offset mismatch");
	static_assert(offsetof(FoliageComponent, InstanceCount) == 32, "InstanceCount offset mismatch");
	static_assert(offsetof(FoliageComponent, CastShadow) == 36, "CastShadow offset mismatch");
	static_assert(offsetof(FoliageComponent, ReceiveShadow) == 37, "ReceiveShadow offset mismatch");
	static_assert(offsetof(FoliageComponent, AlignToNormal) == 38, "AlignToNormal offset mismatch");
	static_assert(offsetof(FoliageComponent, EnableWind) == 39, "EnableWind offset mismatch");

	WE_ENUM_SCHEMA(World, RootMotionMode, UInt8)
		WE_ENUM_VALUE(None);
		WE_ENUM_VALUE(Planar);
		WE_ENUM_VALUE(Full);
	WE_ENUM_END

	struct AnimGraphComponent
	{
		AssetRef AnimGraphAsset;                          // 16B (offset 0)
		float PlaybackSpeed { 1.0f };                     // 4B  (offset 16)
		float RootMotionWeight { 1.0f };                  // 4B  (offset 20)
		float RootMotionScale { 1.0f };                   // 4B  (offset 24)
		uint32_t CurrentStateHash { 0 };                  // 4B  (offset 28)
		RootMotionMode RootMotion { RootMotionMode::Planar }; // 1B (offset 32)
		uint8_t EnableRootMotion { 1 };                   // 1B  (offset 33)
		uint8_t _Padding[14] { 0 };                       // 14B (offset 34)

		AnimGraphComponent() = default;

		WE_SCHEMA_BODY(World, AnimGraphComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("3D animation graph state machine with blend spaces, root motion and state transitions."))
			WE_FIELD(AnimGraphAsset, Asset, Id(0x414E494D47525048), Of("AnimGraph"),
				Doc("Reference to the .wanimgraph asset."));
			WE_FIELD(PlaybackSpeed, Float, Id(0x414E494D53504544), Range(0.0f, 10.0f), Default(1.0f),
				Doc("Playback speed multiplier."));
			WE_FIELD(RootMotionWeight, Float, Id(0x414E494D52545754), Range(0.0f, 1.0f), Default(1.0f),
				Doc("Blend weight of root motion displacement into character transform."));
			WE_FIELD(RootMotionScale, Float, Id(0x414E494D52545343), Range(0.0f, 10.0f), Default(1.0f),
				Doc("Scaling multiplier applied to root motion displacement."));
			WE_FIELD(CurrentStateHash, UInt32, Id(0x414E494D53544853), Default(0),
				Doc("Hash of current active state node (readback)."));
			WE_FIELD(RootMotion, Enum, Id(0x414E494D52544D44), Of(RootMotionMode),
				Doc("Root motion mode: None, Planar (horizontal XZ only), or Full (XYZ)."));
			WE_FIELD(EnableRootMotion, UInt8, Id(0x414E494D454E524D), Default(1),
				Doc("Whether root motion extraction is enabled."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(AnimGraphComponent) == 48, "AnimGraphComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<AnimGraphComponent>, "AnimGraphComponent must be trivially copyable");
	static_assert(offsetof(AnimGraphComponent, AnimGraphAsset) == 0, "AnimGraphAsset offset mismatch");
	static_assert(offsetof(AnimGraphComponent, PlaybackSpeed) == 16, "PlaybackSpeed offset mismatch");
	static_assert(offsetof(AnimGraphComponent, RootMotionWeight) == 20, "RootMotionWeight offset mismatch");
	static_assert(offsetof(AnimGraphComponent, RootMotionScale) == 24, "RootMotionScale offset mismatch");
	static_assert(offsetof(AnimGraphComponent, CurrentStateHash) == 28, "CurrentStateHash offset mismatch");
	static_assert(offsetof(AnimGraphComponent, RootMotion) == 32, "RootMotion offset mismatch");
	static_assert(offsetof(AnimGraphComponent, EnableRootMotion) == 33, "EnableRootMotion offset mismatch");

	// -----------------------------------------------------------------------
	//
	// -----------------------------------------------------------------------
	struct TwoBoneIkComponent
	{
		uint64_t OwnerUuid { 0 };                 // 8B  (offset 0)  Owner entity UUID
		uint64_t TargetUuid { 0 };                // 8B  (offset 8)  Optional target entity UUID
		NameId RootBone;                          // 4B  (offset 16) Root bone (thigh/upper arm)
		NameId MidBone;                           // 4B  (offset 20) Mid bone (knee/elbow)
		NameId EndBone;                           // 4B  (offset 24) End bone (foot/hand)
		glm::vec3 TargetPosition { 0.0f };        // 12B (offset 28) Target position in world space
		float Weight { 1.0f };                    // 4B  (offset 40)
		float PoleAngleDeg { 0.0f };              // 4B  (offset 44) Pole vector angle in degrees
		uint8_t Enabled { 1 };                    // 1B  (offset 48)
		uint8_t _Padding[7] { 0 };                // 7B  (offset 49)

		WE_SCHEMA_BODY(World, TwoBoneIkComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Generic two-bone IK target (hip-knee-ankle or shoulder-elbow-wrist); foot IK is an example built on this."))
			WE_FIELD(OwnerUuid, UInt64, Default(0),
				Doc("UUID of the animated entity driven by this IK chain (0 = pick the parent entity)."));
			WE_FIELD(TargetUuid, UInt64, Default(0),
				Doc("Optional UUID of a target entity; when non-zero its world position overrides TargetPosition."));
			WE_FIELD(RootBone, Name,
				Doc("Chain root bone name (e.g. Thigh.L or UpperArm.R)."));
			WE_FIELD(MidBone, Name,
				Doc("Middle joint bone name (e.g. Shin.L or LowerArm.R)."));
			WE_FIELD(EndBone, Name,
				Doc("End effector bone name (e.g. Foot.L or Hand.R)."));
			WE_FIELD(TargetPosition, Vec3,
				Doc("World-space IK target used when TargetUuid is 0."));
			WE_FIELD(Weight, Float, Range(0.0f, 1.0f), Default(1.0f),
				Doc("Blend weight between the animated pose and the IK solution."));
			WE_FIELD(PoleAngleDeg, Float, Default(0.0f),
				Doc("Rotates the knee/elbow pole direction around the chain axis, in degrees."));
			WE_FIELD(Enabled, UInt8, Default(1),
				Doc("Whether this IK chain is solved."));
		WE_SCHEMA_END
	};

	static_assert(sizeof(TwoBoneIkComponent) == 56, "TwoBoneIkComponent must be exactly 56 bytes");
	static_assert(std::is_trivially_copyable_v<TwoBoneIkComponent>, "TwoBoneIkComponent must be trivially copyable");
	static_assert(offsetof(TwoBoneIkComponent, OwnerUuid) == 0, "OwnerUuid offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, TargetUuid) == 8, "TargetUuid offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, RootBone) == 16, "RootBone offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, MidBone) == 20, "MidBone offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, EndBone) == 24, "EndBone offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, TargetPosition) == 28, "TargetPosition offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, Weight) == 40, "Weight offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, PoleAngleDeg) == 44, "PoleAngleDeg offset mismatch");
	static_assert(offsetof(TwoBoneIkComponent, Enabled) == 48, "Enabled offset mismatch");

	// Foot IK: terrain adaptation driver component above the generic IK solver.
	struct FootIkComponent
	{
		float Weight { 1.0f };                    // 4B  (offset 0)
		float FootOffset { 0.0f };                // 4B  (offset 4)  Foot offset above ground (m)
		float MaxPelvisDrop { 0.35f };            // 4B  (offset 8)  Maximum pelvis drop (m)
		uint8_t Enabled { 1 };                    // 1B  (offset 12)
		uint8_t _Padding[3] { 0 };                // 3B  (offset 13)

		WE_SCHEMA_BODY(World, FootIkComponent, Component)
			WE_SCHEMA_META(Category("Animation"),
				Doc("Foot IK example driver built on the generic two-bone IK solver: samples terrain under each foot and issues two IK requests."));
			WE_FIELD(Weight, Float, Range(0.0f, 1.0f), Default(1.0f),
				Doc("Blend weight of both foot IK chains."));
			WE_FIELD(FootOffset, Float, Default(0.0f),
				Doc("Vertical ankle offset above the sampled ground, in meters."));
			WE_FIELD(MaxPelvisDrop, Float, Range(0.0f, 1.0f), Default(0.35f),
				Doc("Example parameter: maximum pelvis drop allowed while keeping both feet planted."));
			WE_FIELD(Enabled, UInt8, Default(1),
				Doc("Whether the foot IK example driver is active."));
		WE_SCHEMA_END
	};

	static_assert(sizeof(FootIkComponent) == 16, "FootIkComponent must be exactly 16 bytes");
	static_assert(std::is_trivially_copyable_v<FootIkComponent>, "FootIkComponent must be trivially copyable");
	static_assert(offsetof(FootIkComponent, Weight) == 0, "FootIk Weight offset mismatch");
	static_assert(offsetof(FootIkComponent, FootOffset) == 4, "FootIk FootOffset offset mismatch");
	static_assert(offsetof(FootIkComponent, MaxPelvisDrop) == 8, "FootIk MaxPelvisDrop offset mismatch");
	static_assert(offsetof(FootIkComponent, Enabled) == 12, "FootIk Enabled offset mismatch");

	struct NavMeshAgentComponent
	{
		glm::vec3 Destination { 0.0f };                   // 12B (offset 0)
		float Speed { 3.5f };                             // 4B  (offset 12)
		float Acceleration { 8.0f };                      // 4B  (offset 16)
		float StoppingDistance { 0.2f };                  // 4B  (offset 20)
		float AgentRadius { 0.5f };                       // 4B  (offset 24)
		float AgentHeight { 1.8f };                       // 4B  (offset 28: Standing physical height in meters)
		float CrouchHeight { 1.0f };                      // 4B  (offset 32: Crouching/lowered physical height in meters)
		uint32_t AreaMask { 0xFFFFFFFF };                 // 4B  (offset 36: Traversable area bitmask)
		uint8_t HasPath { 0 };                            // 1B  (offset 40)
		uint8_t ReachedDestination { 0 };                 // 1B  (offset 41)
		uint8_t AutoRepath { 1 };                         // 1B  (offset 42)
		uint8_t Crouching { 0 };                          // 1B  (offset 43: 0=Standing, 1=Crouching)
		uint8_t PathColorR { 0 };                         // 1B  (offset 44: Custom path color R, 0 = default)
		uint8_t PathColorG { 0 };                         // 1B  (offset 45: Custom path color G)
		uint8_t PathColorB { 0 };                         // 1B  (offset 46: Custom path color B)
		uint8_t PathColorA { 0 };                         // 1B  (offset 47: Custom path color A, 0 = default)
		uint8_t AgentColorR { 0 };                        // 1B  (offset 48: Custom agent color R, 0 = default)
		uint8_t AgentColorG { 0 };                        // 1B  (offset 49: Custom agent color G)
		uint8_t AgentColorB { 0 };                        // 1B  (offset 50: Custom agent color B)
		uint8_t AgentColorA { 0 };                        // 1B  (offset 51: Custom agent color A, 0 = default)
		uint8_t _Padding[4] { 0 };                        // 4B  (offset 52: 8-byte alignment, C1 size <= 64B)

		NavMeshAgentComponent() = default;

		float GetEffectiveHeight() const { return Crouching ? CrouchHeight : AgentHeight; }

		bool HasCustomColor() const { return PathColorA > 0; }
		glm::vec4 GetCustomColor() const {
			return glm::vec4(PathColorR / 255.0f, PathColorG / 255.0f, PathColorB / 255.0f, PathColorA / 255.0f);
		}
		void SetCustomColor(const glm::vec4& col) {
			PathColorR = static_cast<uint8_t>(std::clamp(col.r * 255.0f, 0.0f, 255.0f));
			PathColorG = static_cast<uint8_t>(std::clamp(col.g * 255.0f, 0.0f, 255.0f));
			PathColorB = static_cast<uint8_t>(std::clamp(col.b * 255.0f, 0.0f, 255.0f));
			PathColorA = static_cast<uint8_t>(std::clamp(col.a * 255.0f, 1.0f, 255.0f));
		}
		void ClearCustomColor() { PathColorR = PathColorG = PathColorB = PathColorA = 0; }

		bool HasCustomPathColor() const { return PathColorA > 0; }
		glm::vec4 GetCustomPathColor() const { return GetCustomColor(); }
		void SetCustomPathColor(const glm::vec4& col) { SetCustomColor(col); }
		void ClearCustomPathColor() { ClearCustomColor(); }

		bool HasCustomAgentColor() const { return AgentColorA > 0; }
		glm::vec4 GetCustomAgentColor() const {
			return glm::vec4(AgentColorR / 255.0f, AgentColorG / 255.0f, AgentColorB / 255.0f, AgentColorA / 255.0f);
		}
		void SetCustomAgentColor(const glm::vec4& col) {
			AgentColorR = static_cast<uint8_t>(std::clamp(col.r * 255.0f, 0.0f, 255.0f));
			AgentColorG = static_cast<uint8_t>(std::clamp(col.g * 255.0f, 0.0f, 255.0f));
			AgentColorB = static_cast<uint8_t>(std::clamp(col.b * 255.0f, 0.0f, 255.0f));
			AgentColorA = static_cast<uint8_t>(std::clamp(col.a * 255.0f, 1.0f, 255.0f));
		}
		void ClearCustomAgentColor() { AgentColorR = AgentColorG = AgentColorB = AgentColorA = 0; }

		WE_SCHEMA_BODY(World, NavMeshAgentComponent, Component)
			WE_SCHEMA_META(Category("AI"),
				Doc("3D AI NavMesh navigation agent with continuous geometric clearance and capability filtering."))
			WE_FIELD(Destination, Vec3,
				Doc("Target destination in world space."));
			WE_FIELD(Speed, Float, Range(0.1f, 50.0f), Default(3.5f),
				Doc("Maximum agent traversal speed in meters/sec."));
			WE_FIELD(Acceleration, Float, Range(0.1f, 100.0f), Default(8.0f),
				Doc("Agent acceleration rate."));
			WE_FIELD(StoppingDistance, Float, Range(0.01f, 10.0f), Default(0.2f),
				Doc("Distance from target to consider arrival completed."));
			WE_FIELD(AgentRadius, Float, Range(0.1f, 5.0f), Default(0.5f),
				Doc("Cylindrical agent body radius in meters."));
			WE_FIELD(AgentHeight, Float, Range(0.1f, 10.0f), Default(1.8f),
				Doc("Standing physical body height in meters."));
			WE_FIELD(CrouchHeight, Float, Range(0.1f, 10.0f), Default(1.0f),
				Doc("Crouching/lowered body height in meters when Crouching is active."));
			WE_FIELD(Crouching, UInt8, Default(0),
				Doc("Whether character is currently in crouching/lowered posture."));
			WE_FIELD(AreaMask, UInt32, Default(0xFFFFFFFF),
				Doc("Bitmask of traversable area types (bit N corresponds to AreaType N)."));
			WE_FIELD(HasPath, UInt8, Default(0),
				Doc("Whether the agent currently has a planned path."));
			WE_FIELD(ReachedDestination, UInt8, Default(0),
				Doc("Whether the agent reached its target destination."));
			WE_FIELD(AutoRepath, UInt8, Default(1),
				Doc("Automatically recalculate path if target moves or obstacle blocks."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(NavMeshAgentComponent) == 56, "NavMeshAgentComponent must be exactly 56 bytes");
	static_assert(std::is_trivially_copyable_v<NavMeshAgentComponent>, "NavMeshAgentComponent must be trivially copyable");
	static_assert(offsetof(NavMeshAgentComponent, Destination) == 0, "Destination offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, Speed) == 12, "Speed offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, Acceleration) == 16, "Acceleration offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, StoppingDistance) == 20, "StoppingDistance offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, AgentRadius) == 24, "AgentRadius offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, AgentHeight) == 28, "AgentHeight offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, CrouchHeight) == 32, "CrouchHeight offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, AreaMask) == 36, "AreaMask offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, HasPath) == 40, "HasPath offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, ReachedDestination) == 41, "ReachedDestination offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, AutoRepath) == 42, "AutoRepath offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, Crouching) == 43, "Crouching offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, PathColorR) == 44, "PathColorR offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, PathColorA) == 47, "PathColorA offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, AgentColorR) == 48, "AgentColorR offset mismatch");
	static_assert(offsetof(NavMeshAgentComponent, AgentColorA) == 51, "AgentColorA offset mismatch");

	struct NavMeshObstacleComponent
	{
		glm::vec3 Extents { 1.0f, 1.0f, 1.0f };           // 12B (offset 0)
		uint8_t CarveNavMesh { 1 };                       // 1B  (offset 12)
		uint8_t IsMoving { 0 };                           // 1B  (offset 13)
		uint8_t _Padding[18] { 0 };                       // 18B (offset 14)

		NavMeshObstacleComponent() = default;

		WE_SCHEMA_BODY(World, NavMeshObstacleComponent, Component)
			WE_SCHEMA_META(Category("AI"),
				Doc("Dynamic box obstacle carving holes in 3D NavMesh."))
			WE_FIELD(Extents, Vec3,
				Doc("Half extents of the obstacle bounding box in meters."));
			WE_FIELD(CarveNavMesh, UInt8, Default(1),
				Doc("Whether to dynamically carve an impassable hole in the NavMesh."));
			WE_FIELD(IsMoving, UInt8, Default(0),
				Doc("Whether the obstacle is currently moving."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(NavMeshObstacleComponent) == 32, "NavMeshObstacleComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<NavMeshObstacleComponent>, "NavMeshObstacleComponent must be trivially copyable");
	static_assert(offsetof(NavMeshObstacleComponent, Extents) == 0, "Extents offset mismatch");
	static_assert(offsetof(NavMeshObstacleComponent, CarveNavMesh) == 12, "CarveNavMesh offset mismatch");
	static_assert(offsetof(NavMeshObstacleComponent, IsMoving) == 13, "IsMoving offset mismatch");

	struct NavMeshOffMeshLinkComponent
	{
		glm::vec3 TargetLocation { 0.0f, 0.0f, 0.0f };   // 12B (offset 0: World target position link ends at)
		float Cost = 1.0f;                                // 4B  (offset 12: Traversal cost)
		uint8_t LinkType = 0;                             // 1B  (offset 16: 0=Manual, 1=JumpDown, 2=ClimbUp)
		uint8_t BiDirectional = 1;                        // 1B  (offset 17: Whether traversal is bidirectional)
		uint8_t _Padding[14] { 0 };                       // 14B (offset 18)

		NavMeshOffMeshLinkComponent() = default;

		WE_SCHEMA_BODY(World, NavMeshOffMeshLinkComponent, Component)
			WE_SCHEMA_META(Category("AI"),
				Doc("Off-Mesh Link connecting discontinuous NavMesh areas (e.g. jumps, drops, ladders)."))
			WE_FIELD(TargetLocation, Vec3,
				Doc("Target world position where the jump/link lands. Start position is taken from TransformComponent."));
			WE_FIELD(Cost, Float, Default(1.0f),
				Doc("Pathfinding cost multiplier across this link."));
			WE_FIELD(LinkType, UInt8, Default(0),
				Doc("Link semantic type: 0=Manual, 1=JumpDown, 2=ClimbUp."));
			WE_FIELD(BiDirectional, UInt8, Default(1),
				Doc("Whether navigation agents can traverse in both directions."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(NavMeshOffMeshLinkComponent) == 32, "NavMeshOffMeshLinkComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<NavMeshOffMeshLinkComponent>, "NavMeshOffMeshLinkComponent must be trivially copyable");
	static_assert(offsetof(NavMeshOffMeshLinkComponent, TargetLocation) == 0, "TargetLocation offset mismatch");
	static_assert(offsetof(NavMeshOffMeshLinkComponent, Cost) == 12, "Cost offset mismatch");
	static_assert(offsetof(NavMeshOffMeshLinkComponent, LinkType) == 16, "LinkType offset mismatch");
	static_assert(offsetof(NavMeshOffMeshLinkComponent, BiDirectional) == 17, "BiDirectional offset mismatch");

	struct NavMeshAreaModifierComponent
	{
		glm::vec3 Extents { 1.0f, 1.0f, 1.0f };           // 12B (offset 0: Local half-extents)
		float CostMultiplier = 1.0f;                      // 4B  (offset 12: Cost multiplier)
		float ClearanceHeight = 0.0f;                     // 4B  (offset 16: Headroom clearance in meters; 0 = unconstrained/open air)
		uint8_t AreaType = 0;                             // 1B  (offset 20: 0=Walkable, 1=Road, 2=Mud, 3=Hazard, 4=Impassable, etc.)
		uint8_t _Padding[11] { 0 };                       // 11B (offset 21)

		NavMeshAreaModifierComponent() = default;

		WE_SCHEMA_BODY(World, NavMeshAreaModifierComponent, Component)
			WE_SCHEMA_META(Category("AI"),
				Doc("Volume modifying NavMesh area surface type, cost multiplier, and continuous headroom clearance."))
			WE_FIELD(Extents, Vec3, Default(glm::vec3(1.0f)),
				Doc("Half-extents of the area box. Multiplied by TransformComponent.Scale for world extents."));
			WE_FIELD(CostMultiplier, Float, Default(1.0f),
				Doc("Pathfinding traversal cost multiplier inside this area volume."));
			WE_FIELD(ClearanceHeight, Float, Default(0.0f),
				Doc("Continuous headroom clearance in meters (0 = unconstrained/open air). Agents taller than this cannot pass."));
			WE_FIELD(AreaType, UInt8, Default(0),
				Doc("Surface area type (0=Walkable, 1=Road, 2=Mud, 3=Hazard, 4=Impassable, or project custom)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(NavMeshAreaModifierComponent) == 32, "NavMeshAreaModifierComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<NavMeshAreaModifierComponent>, "NavMeshAreaModifierComponent must be trivially copyable");
	static_assert(offsetof(NavMeshAreaModifierComponent, Extents) == 0, "Extents offset mismatch");
	static_assert(offsetof(NavMeshAreaModifierComponent, CostMultiplier) == 12, "CostMultiplier offset mismatch");
	static_assert(offsetof(NavMeshAreaModifierComponent, ClearanceHeight) == 16, "ClearanceHeight offset mismatch");
	static_assert(offsetof(NavMeshAreaModifierComponent, AreaType) == 20, "AreaType offset mismatch");

	struct MeshLODComponent
	{
		AssetRef CustomMeshOverride;                      // 16B (offset 0)
		float LOD1Distance { 15.0f };                     // 4B  (offset 16)
		float LOD2Distance { 30.0f };                     // 4B  (offset 20)
		float LOD3Distance { 50.0f };                     // 4B  (offset 24)
		float LOD4Distance { 75.0f };                     // 4B  (offset 28)
		float LOD5Distance { 105.0f };                    // 4B  (offset 32)
		float LOD6Distance { 140.0f };                    // 4B  (offset 36)
		float LOD7Distance { 180.0f };                    // 4B  (offset 40)
		float CullDistance { 240.0f };                    // 4B  (offset 44)
		float Hysteresis { 2.0f };                        // 4B  (offset 48)
		float LODBias { 1.0f };                           // 4B  (offset 52)
		float CurrentDistance { 0.0f };                   // 4B  (offset 56)
		int8_t ForcedLOD { -1 };                          // 1B  (offset 60)
		uint8_t MaxLODLevel { 7 };                        // 1B  (offset 61)
		uint8_t CurrentLOD { 0 };                         // 1B  (offset 62)
		uint8_t EnableCrossFade { 1 };                    // 1B  (offset 63)

		float GetLODDistance(int level) const
		{
			if (level <= 0) return 0.0f;
			if (level == 1) return LOD1Distance;
			if (level == 2) return LOD2Distance;
			if (level == 3) return LOD3Distance;
			if (level == 4) return LOD4Distance;
			if (level == 5) return LOD5Distance;
			if (level == 6) return LOD6Distance;
			if (level >= 7) return LOD7Distance;
			return 0.0f;
		}

		void SetLODDistance(int level, float dist)
		{
			if (level == 1) LOD1Distance = dist;
			else if (level == 2) LOD2Distance = dist;
			else if (level == 3) LOD3Distance = dist;
			else if (level == 4) LOD4Distance = dist;
			else if (level == 5) LOD5Distance = dist;
			else if (level == 6) LOD6Distance = dist;
			else if (level >= 7) LOD7Distance = dist;
		}

		MeshLODComponent() = default;

		WE_SCHEMA_BODY(World, MeshLODComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("Multi-level of detail (LOD) dynamic mesh switching with distance culling, bias, and hysteresis."))
			WE_FIELD(CustomMeshOverride, Asset, Of("Mesh"),
				Doc("Optional custom replacement mesh overriding automatic LOD convention."));
			WE_FIELD(LOD1Distance, Float, Range(1.0f, 1000.0f), Default(15.0f),
				Doc("Distance in meters to transition from LOD0 to LOD1."));
			WE_FIELD(LOD2Distance, Float, Range(2.0f, 1500.0f), Default(30.0f),
				Doc("Distance in meters to transition from LOD1 to LOD2."));
			WE_FIELD(LOD3Distance, Float, Range(3.0f, 2000.0f), Default(50.0f),
				Doc("Distance in meters to transition from LOD2 to LOD3."));
			WE_FIELD(LOD4Distance, Float, Range(4.0f, 2500.0f), Default(75.0f),
				Doc("Distance in meters to transition from LOD3 to LOD4."));
			WE_FIELD(LOD5Distance, Float, Range(5.0f, 3000.0f), Default(105.0f),
				Doc("Distance in meters to transition from LOD4 to LOD5."));
			WE_FIELD(LOD6Distance, Float, Range(6.0f, 3500.0f), Default(140.0f),
				Doc("Distance in meters to transition from LOD5 to LOD6."));
			WE_FIELD(LOD7Distance, Float, Range(7.0f, 4000.0f), Default(180.0f),
				Doc("Distance in meters to transition from LOD6 to LOD7."));
			WE_FIELD(CullDistance, Float, Range(10.0f, 5000.0f), Default(240.0f),
				Doc("Maximum distance beyond which mesh is culled."));
			WE_FIELD(Hysteresis, Float, Range(0.0f, 20.0f), Default(2.0f),
				Doc("Distance margin buffer to prevent rapid LOD toggling."));
			WE_FIELD(LODBias, Float, Range(0.1f, 10.0f), Default(1.0f),
				Doc("Instance distance scaling bias (<1.0 switches earlier, >1.0 stays high detail longer)."));
			WE_FIELD(CurrentDistance, Float, Default(0.0f),
				Doc("Live distance to camera in meters."));
			WE_FIELD(ForcedLOD, Int8, Default(-1),
				Doc("Forced LOD override level (-1 for automatic evaluation, 0..7 for forced LOD)."));
			WE_FIELD(MaxLODLevel, UInt8, Default(7),
				Doc("Maximum LOD level allowed for decimation degradation."));
			WE_FIELD(CurrentLOD, UInt8, Default(0),
				Doc("Current active LOD level index (0 to 7, or 255 if culled)."));
			WE_FIELD(EnableCrossFade, UInt8, Default(1),
				Doc("Whether smooth cross-fade transition is enabled."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(MeshLODComponent) == 64, "MeshLODComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<MeshLODComponent>, "MeshLODComponent must be trivially copyable");
	static_assert(offsetof(MeshLODComponent, CustomMeshOverride) == 0, "CustomMeshOverride offset mismatch");
	static_assert(offsetof(MeshLODComponent, LOD1Distance) == 16, "LOD1Distance offset mismatch");
	static_assert(offsetof(MeshLODComponent, LOD2Distance) == 20, "LOD2Distance offset mismatch");
	static_assert(offsetof(MeshLODComponent, LOD3Distance) == 24, "LOD3Distance offset mismatch");
	static_assert(offsetof(MeshLODComponent, LOD4Distance) == 28, "LOD4Distance offset mismatch");
	static_assert(offsetof(MeshLODComponent, LOD5Distance) == 32, "LOD5Distance offset mismatch");
	static_assert(offsetof(MeshLODComponent, LOD6Distance) == 36, "LOD6Distance offset mismatch");
	static_assert(offsetof(MeshLODComponent, LOD7Distance) == 40, "LOD7Distance offset mismatch");
	static_assert(offsetof(MeshLODComponent, CullDistance) == 44, "CullDistance offset mismatch");
	static_assert(offsetof(MeshLODComponent, Hysteresis) == 48, "Hysteresis offset mismatch");
	static_assert(offsetof(MeshLODComponent, LODBias) == 52, "LODBias offset mismatch");
	static_assert(offsetof(MeshLODComponent, CurrentDistance) == 56, "CurrentDistance offset mismatch");
	static_assert(offsetof(MeshLODComponent, ForcedLOD) == 60, "ForcedLOD offset mismatch");
	static_assert(offsetof(MeshLODComponent, MaxLODLevel) == 61, "MaxLODLevel offset mismatch");
	static_assert(offsetof(MeshLODComponent, CurrentLOD) == 62, "CurrentLOD offset mismatch");
	static_assert(offsetof(MeshLODComponent, EnableCrossFade) == 63, "EnableCrossFade offset mismatch");

	struct MeshletComponent
	{
		uint8_t MaxVertices { 64 };                       // 1B  (offset 0)
		uint8_t MaxTriangles { 126 };                     // 1B  (offset 1)
		uint8_t ShowClusters { 1 };                       // 1B  (offset 2)
		uint8_t ShowNormalCones { 1 };                    // 1B  (offset 3)
		uint8_t ShowBoundingSpheres { 0 };                // 1B  (offset 4)
		uint8_t Enabled { 1 };                            // 1B  (offset 5)
		uint8_t UseGpuCulling { 1 };                      // 1B  (offset 6)
		uint8_t UseHiZOcclusion { 1 };                    // 1B  (offset 7: Hi-Z pyramid occlusion culling)
		uint32_t ClusterCount { 0 };                      // 4B  (offset 8)
		uint32_t TriangleCount { 0 };                     // 4B  (offset 12)
		uint32_t VertexCount { 0 };                       // 4B  (offset 16)
		float ConeAngleCutoff { 0.0f };                   // 4B  (offset 20)
		uint32_t VisibleClusterCount { 0 };               // 4B  (offset 24)
		uint32_t CulledClusterCount { 0 };                // 4B  (offset 28)

		MeshletComponent() = default;

		WE_SCHEMA_BODY(World, MeshletComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("GPU-Driven Meshlet hardware cluster partitioning and culling component."))
			WE_FIELD(MaxVertices, UInt8, Range(8, 64), Default(64),
				Doc("Maximum vertex budget per Meshlet cluster (hardware spec limit 64)."));
			WE_FIELD(MaxTriangles, UInt8, Range(4, 126), Default(126),
				Doc("Maximum triangle budget per Meshlet cluster (hardware spec limit 126)."));
			WE_FIELD(ShowClusters, UInt8, Default(1),
				Doc("Whether to render distinct pseudo-colors for each hardware Meshlet cluster."));
			WE_FIELD(ShowNormalCones, UInt8, Default(1),
				Doc("Whether to render backface culling normal cones for each Meshlet cluster."));
			WE_FIELD(ShowBoundingSpheres, UInt8, Default(0),
				Doc("Whether to render hardware culling bounding spheres for each cluster."));
			WE_FIELD(Enabled, UInt8, Default(1),
				Doc("Whether GPU Meshlet cluster subdivision is active."));
			WE_FIELD(ClusterCount, UInt32, ReadOnly,
				Doc("Telemetry: total number of compiled Meshlet clusters."));
			WE_FIELD(TriangleCount, UInt32, ReadOnly,
				Doc("Telemetry: total geometric triangle count."));
			WE_FIELD(VertexCount, UInt32, ReadOnly,
				Doc("Telemetry: total geometric vertex count."));
			WE_FIELD(UseHiZOcclusion, UInt8, Id(0x4D53484C48495A43), Default(1),
				Doc("Enable 5-mip Hi-Z pyramid screen-space occlusion culling in GPU Meshlet compute pass."));
			WE_FIELD(UseGpuCulling, UInt8, Id(0x4D53484C47505543), Default(1),
				Doc("Dispatch GPU compute frustum + normal-cone Meshlet culling (MeshletCull.slang)."));
			WE_FIELD(VisibleClusterCount, UInt32, Id(0x4D53484C56495343), ReadOnly,
				Doc("Telemetry: Meshlet clusters surviving frustum & normal-cone culling this frame."));
			WE_FIELD(CulledClusterCount, UInt32, Id(0x4D53484C43554C43), ReadOnly,
				Doc("Telemetry: Meshlet clusters rejected by frustum or backface normal-cone culling."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(MeshletComponent) == 32, "MeshletComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<MeshletComponent>, "MeshletComponent must be trivially copyable");
	static_assert(offsetof(MeshletComponent, MaxVertices) == 0, "MaxVertices offset mismatch");
	static_assert(offsetof(MeshletComponent, MaxTriangles) == 1, "MaxTriangles offset mismatch");
	static_assert(offsetof(MeshletComponent, ShowClusters) == 2, "ShowClusters offset mismatch");
	static_assert(offsetof(MeshletComponent, ShowNormalCones) == 3, "ShowNormalCones offset mismatch");
	static_assert(offsetof(MeshletComponent, ShowBoundingSpheres) == 4, "ShowBoundingSpheres offset mismatch");
	static_assert(offsetof(MeshletComponent, Enabled) == 5, "Enabled offset mismatch");
	static_assert(offsetof(MeshletComponent, ClusterCount) == 8, "ClusterCount offset mismatch");
	static_assert(offsetof(MeshletComponent, TriangleCount) == 12, "TriangleCount offset mismatch");
	static_assert(offsetof(MeshletComponent, VertexCount) == 16, "VertexCount offset mismatch");
	static_assert(offsetof(MeshletComponent, ConeAngleCutoff) == 20, "ConeAngleCutoff offset mismatch");
	static_assert(offsetof(MeshletComponent, UseGpuCulling) == 6, "UseGpuCulling offset mismatch");
	static_assert(offsetof(MeshletComponent, UseHiZOcclusion) == 7, "UseHiZOcclusion offset mismatch");
	static_assert(offsetof(MeshletComponent, VisibleClusterCount) == 24, "VisibleClusterCount offset mismatch");
	static_assert(offsetof(MeshletComponent, CulledClusterCount) == 28, "CulledClusterCount offset mismatch");

	struct DecalComponent
	{
		AssetRef DecalMaterial;                           // 16B (offset 0)
		glm::vec3 Extents { 1.0f, 1.0f, 1.0f };           // 12B (offset 16)
		float FadeFactor { 1.0f };                        // 4B  (offset 28)
		float NormalAngleCutoff { 60.0f };                // 4B  (offset 32)
		uint8_t AffectTerrain { 1 };                      // 1B  (offset 36)
		uint8_t AffectMeshes { 1 };                       // 1B  (offset 37)
		uint8_t _Padding[10] { 0 };                       // 10B (offset 38)

		DecalComponent() = default;

		WE_SCHEMA_BODY(World, DecalComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("3D projected decal box applying blood, bullet holes, footprints, or puddle details."))
			WE_FIELD(DecalMaterial, Asset, Of("Material"),
				Doc("Material or texture asset projected by this decal."));
			WE_FIELD(Extents, Vec3,
				Doc("Half size extents of the projection box in meters."));
			WE_FIELD(FadeFactor, Float, Range(0.0f, 1.0f), Default(1.0f),
				Doc("Decal opacity fade multiplier."));
			WE_FIELD(NormalAngleCutoff, Float, Range(0.0f, 89.0f), Default(60.0f),
				Doc("Maximum surface angle in degrees before decal fades out to prevent grazing stretching."));
			WE_FIELD(AffectTerrain, UInt8, Default(1),
				Doc("Whether the decal projects onto terrain."));
			WE_FIELD(AffectMeshes, UInt8, Default(1),
				Doc("Whether the decal projects onto static meshes."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(DecalComponent) == 48, "DecalComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<DecalComponent>, "DecalComponent must be trivially copyable");
	static_assert(offsetof(DecalComponent, DecalMaterial) == 0, "DecalMaterial offset mismatch");
	static_assert(offsetof(DecalComponent, Extents) == 16, "Extents offset mismatch");
	static_assert(offsetof(DecalComponent, FadeFactor) == 28, "FadeFactor offset mismatch");
	static_assert(offsetof(DecalComponent, NormalAngleCutoff) == 32, "NormalAngleCutoff offset mismatch");
	static_assert(offsetof(DecalComponent, AffectTerrain) == 36, "AffectTerrain offset mismatch");
	static_assert(offsetof(DecalComponent, AffectMeshes) == 37, "AffectMeshes offset mismatch");

	struct ConvexCollider3DComponent
	{
		AssetRef MeshSource;                              // 16B (offset 0)
		uint32_t HullCount { 1 };                         // 4B  (offset 16)
		uint32_t MaxVerticesPerHull { 32 };               // 4B  (offset 20)
		float ConcavityThreshold { 0.05f };               // 4B  (offset 24)
		uint8_t IsTrigger { 0 };                          // 1B  (offset 28)
		uint8_t _Padding[3] { 0 };                        // 3B  (offset 29)

		ConvexCollider3DComponent() = default;

		WE_SCHEMA_BODY(World, ConvexCollider3DComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Compound convex hull collider generated via convex decomposition."))
			WE_FIELD(MeshSource, Asset, Of("Mesh"),
				Doc("Source mesh asset decomposed into convex hulls."));
			WE_FIELD(HullCount, UInt32, Default(1),
				Doc("Number of convex hull primitives in this compound collider."));
			WE_FIELD(MaxVerticesPerHull, UInt32, Range(8, 128), Default(32),
				Doc("Maximum vertex cap per convex hull."));
			WE_FIELD(ConcavityThreshold, Float, Range(0.001f, 1.0f), Default(0.05f),
				Doc("Concavity tolerance error before splitting hulls."));
			WE_FIELD(IsTrigger, UInt8, Default(0),
				Doc("Whether the collider behaves as a trigger volume."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ConvexCollider3DComponent) == 32, "ConvexCollider3DComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<ConvexCollider3DComponent>, "ConvexCollider3DComponent must be trivially copyable");
	static_assert(offsetof(ConvexCollider3DComponent, MeshSource) == 0, "MeshSource offset mismatch");
	static_assert(offsetof(ConvexCollider3DComponent, HullCount) == 16, "HullCount offset mismatch");
	static_assert(offsetof(ConvexCollider3DComponent, MaxVerticesPerHull) == 20, "MaxVerticesPerHull offset mismatch");
	static_assert(offsetof(ConvexCollider3DComponent, ConcavityThreshold) == 24, "ConcavityThreshold offset mismatch");
	static_assert(offsetof(ConvexCollider3DComponent, IsTrigger) == 28, "IsTrigger offset mismatch");

	struct SplineComponent
	{
		AssetRef SplineMeshAsset;                         // 16B (offset 0)
		float MeshSpacing { 2.0f };                       // 4B  (offset 16)
		float RoadWidth { 4.0f };                         // 4B  (offset 20)
		uint8_t ClosedLoop { 0 };                         // 1B  (offset 24)
		uint8_t GenerateCollision { 1 };                  // 1B  (offset 25)
		uint8_t ExtrudeRoad { 1 };                        // 1B  (offset 26)
		uint8_t Mode { 0 };                               // 1B  (offset 27) (0: CatmullRom, 1: Bezier)
		uint8_t _Padding[4] { 0 };                        // 4B  (offset 28)

		SplineComponent() = default;

		WE_SCHEMA_BODY(World, SplineComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("3D parametric spline path for roads, rivers, fences and patrol rails."))
			WE_FIELD(SplineMeshAsset, Asset, Of("Material"),
				Doc("Material applied to the extruded road surface."));
			WE_FIELD(MeshSpacing, Float, Range(0.1f, 100.0f), Default(2.0f),
				Doc("Distance spacing between extruded mesh segments."));
			WE_FIELD(RoadWidth, Float, Range(0.1f, 50.0f), Default(4.0f),
				Doc("Width of the procedural extruded road surface."));
			WE_FIELD(ClosedLoop, UInt8, Default(0),
				Doc("Whether the spline connects back into a closed loop."));
			WE_FIELD(GenerateCollision, UInt8, Default(1),
				Doc("Whether to generate collision for the extruded surface."));
			WE_FIELD(ExtrudeRoad, UInt8, Default(1),
				Doc("Whether to automatically generate an extruded ribbon mesh."));
			WE_FIELD(Mode, UInt8, Default(0),
				Doc("Spline interpolation mode (0=CatmullRom, 1=Bezier)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SplineComponent) == 32, "SplineComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<SplineComponent>, "SplineComponent must be trivially copyable");
	static_assert(offsetof(SplineComponent, SplineMeshAsset) == 0, "SplineMeshAsset offset mismatch");
	static_assert(offsetof(SplineComponent, MeshSpacing) == 16, "MeshSpacing offset mismatch");
	static_assert(offsetof(SplineComponent, RoadWidth) == 20, "RoadWidth offset mismatch");
	static_assert(offsetof(SplineComponent, ClosedLoop) == 24, "ClosedLoop offset mismatch");
	static_assert(offsetof(SplineComponent, GenerateCollision) == 25, "GenerateCollision offset mismatch");
	static_assert(offsetof(SplineComponent, ExtrudeRoad) == 26, "ExtrudeRoad offset mismatch");
	static_assert(offsetof(SplineComponent, Mode) == 27, "Mode offset mismatch");

	struct WhiteboxComponent
	{
		enum class ShapeType : uint8_t { Box = 0, Cylinder = 1, Sphere = 2, Stairs = 3, Wedge = 4, Arch = 5 };
		uint8_t Shape { 0 };                              // 1B  (offset 0)
		uint8_t Subdivisions { 1 };                       // 1B  (offset 1)
		uint8_t Steps { 8 };                              // 1B  (offset 2)
		uint8_t _Padding0 { 0 };                          // 1B  (offset 3)
		glm::vec3 Dimensions { 2.0f, 2.0f, 2.0f };        // 12B (offset 4)
		float BevelSize { 0.0f };                         // 4B  (offset 16)
		uint8_t GenerateCollision { 1 };                  // 1B  (offset 20)
		uint8_t _Padding[11] { 0 };                       // 11B (offset 21)

		WhiteboxComponent() = default;

		ShapeType GetShapeType() const { return static_cast<ShapeType>(Shape); }
		void SetShapeType(ShapeType type) { Shape = static_cast<uint8_t>(type); }

		WE_SCHEMA_BODY(World, WhiteboxComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("Procedural geometric prototyping brush (Box, Cylinder, Sphere, Stairs, Wedge, Arch)."))
			WE_FIELD(Shape, UInt8, Default(0),
				Doc("Prototype brush shape (0=Box, 1=Cylinder, 2=Sphere, 3=Stairs, 4=Wedge, 5=Arch)."));
			WE_FIELD(Subdivisions, UInt8, Range(1, 64), Default(1),
				Doc("Radial/latitudinal subdivision density."));
			WE_FIELD(Dimensions, Vec3,
				Doc("Prototyping brush dimensions in meters (X, Y, Z)."));
			WE_FIELD(BevelSize, Float, Range(0.0f, 1.0f), Default(0.0f),
				Doc("Bevel chamfer size applied to polygon edges."));
			WE_FIELD(Steps, UInt8, Range(1, 64), Default(8),
				Doc("Number of stair steps (for Stairs shape)."));
			WE_FIELD(GenerateCollision, UInt8, Default(1),
				Doc("Whether to generate static collision for the prototype."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(WhiteboxComponent) == 32, "WhiteboxComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<WhiteboxComponent>, "WhiteboxComponent must be trivially copyable");
	static_assert(offsetof(WhiteboxComponent, Shape) == 0, "Shape offset mismatch");
	static_assert(offsetof(WhiteboxComponent, Subdivisions) == 1, "Subdivisions offset mismatch");
	static_assert(offsetof(WhiteboxComponent, Steps) == 2, "Steps offset mismatch");
	static_assert(offsetof(WhiteboxComponent, Dimensions) == 4, "Dimensions offset mismatch");
	static_assert(offsetof(WhiteboxComponent, BevelSize) == 16, "BevelSize offset mismatch");
	static_assert(offsetof(WhiteboxComponent, GenerateCollision) == 20, "GenerateCollision offset mismatch");

	struct HLODComponent
	{
		AssetRef ProxyMesh;                               // 16B (offset 0)
		float TransitionDistance { 200.0f };              // 4B  (offset 16)
		float CullDistance { 1000.0f };                   // 4B  (offset 20)
		uint32_t ChildEntityCount { 0 };                  // 4B  (offset 24)
		uint8_t IsActive { 0 };                           // 1B  (offset 28)
		uint8_t CastShadow { 1 };                         // 1B  (offset 29)
		uint8_t _Padding[18] { 0 };                       // 18B (offset 30)

		HLODComponent() = default;

		WE_SCHEMA_BODY(World, HLODComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("Hierarchical Level of Detail proxy cluster aggregating distant scene entities."))
			WE_FIELD(ProxyMesh, Asset, Of("Mesh"),
				Doc("Combined distant proxy mesh asset."));
			WE_FIELD(TransitionDistance, Float, Range(50.0f, 5000.0f), Default(200.0f),
				Doc("Distance in meters where individual entities are hidden and proxy is rendered."));
			WE_FIELD(CullDistance, Float, Range(100.0f, 20000.0f), Default(1000.0f),
				Doc("Maximum draw distance of the HLOD proxy."));
			WE_FIELD(IsActive, UInt8, Default(0),
				Doc("Whether the HLOD proxy is currently being drawn."));
			WE_FIELD(CastShadow, UInt8, Default(1),
				Doc("Whether the proxy casts shadows."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(HLODComponent) == 48, "HLODComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<HLODComponent>, "HLODComponent must be trivially copyable");
	static_assert(offsetof(HLODComponent, ProxyMesh) == 0, "ProxyMesh offset mismatch");
	static_assert(offsetof(HLODComponent, TransitionDistance) == 16, "TransitionDistance offset mismatch");
	static_assert(offsetof(HLODComponent, CullDistance) == 20, "CullDistance offset mismatch");
	static_assert(offsetof(HLODComponent, ChildEntityCount) == 24, "ChildEntityCount offset mismatch");
	static_assert(offsetof(HLODComponent, IsActive) == 28, "IsActive offset mismatch");
	static_assert(offsetof(HLODComponent, CastShadow) == 29, "CastShadow offset mismatch");

	struct RVTComponent
	{
		AssetRef VirtualTexture;                          // 16B (offset 0)
		float SoftBlendRadius { 0.5f };                   // 4B  (offset 16)
		uint8_t WriteAlbedo { 1 };                        // 1B  (offset 20)
		uint8_t WriteNormal { 1 };                        // 1B  (offset 21)
		uint8_t WriteRoughness { 1 };                     // 1B  (offset 22)
		uint8_t _Padding[9] { 0 };                        // 9B  (offset 23)

		RVTComponent() = default;

		WE_SCHEMA_BODY(World, RVTComponent, Component)
			WE_SCHEMA_META(Category("Rendering"),
				Doc("Runtime Virtual Texture component for ground caching and soft contact blending."))
			WE_FIELD(VirtualTexture, Asset, Of("Texture"),
				Doc("Target virtual texture container asset."));
			WE_FIELD(SoftBlendRadius, Float, Range(0.01f, 10.0f), Default(0.5f),
				Doc("Edge contact soft blend transition width in meters."));
			WE_FIELD(WriteAlbedo, UInt8, Default(1),
				Doc("Whether to write base color to virtual texture."));
			WE_FIELD(WriteNormal, UInt8, Default(1),
				Doc("Whether to write surface normal to virtual texture."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(RVTComponent) == 32, "RVTComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<RVTComponent>, "RVTComponent must be trivially copyable");
	static_assert(offsetof(RVTComponent, VirtualTexture) == 0, "VirtualTexture offset mismatch");
	static_assert(offsetof(RVTComponent, SoftBlendRadius) == 16, "SoftBlendRadius offset mismatch");
	static_assert(offsetof(RVTComponent, WriteAlbedo) == 20, "WriteAlbedo offset mismatch");
	static_assert(offsetof(RVTComponent, WriteNormal) == 21, "WriteNormal offset mismatch");

	struct WaterBodyComponent
	{
		enum class WaterType : uint8_t { Ocean = 0, Lake = 1, River = 2, Custom = 3 };
		WaterType Type { WaterType::Ocean };              // 1B  (offset 0)
		uint8_t EnableFoam { 1 };                         // 1B  (offset 1: Shoreline and crest foam)
		uint8_t EnableCaustics { 1 };                     // 1B  (offset 2: Underwater optical caustics)
		uint8_t EnableBuoyancy { 1 };                     // 1B  (offset 3: Archimedes physics buoyancy query)
		float WaveSteepness { 0.5f };                     // 4B  (offset 4: Gerstner wave choppiness [0.0..1.0])
		float WaveLength { 20.0f };                       // 4B  (offset 8: Primary wave wavelength in meters [1.0..500.0])
		float WaveSpeed { 2.0f };                         // 4B  (offset 12: Wave propagation velocity in m/s [0.0..50.0])
		float WaterClarity { 15.0f };                     // 4B  (offset 16: Optical Beer-Lambert extinction depth [0.1..100.0])
		glm::vec3 WaterColor { 0.05f, 0.25f, 0.35f };     // 12B (offset 20: Deep water absorption tint)
		float WaveDirectionAngle { 0.0f };                // 4B  (offset 32: Primary wave heading in degrees [0..360])
		float FluidDensity { 1000.0f };                   // 4B  (offset 36: Fluid mass density in kg/m³, 1000 freshwater / 1025 seawater)
		float FluidDamping { 0.5f };                      // 4B  (offset 40: Hydrodynamic drag and damping resistance [0.0..1.0])
		uint8_t WaveOctaves { 4 };                        // 1B  (offset 44: Harmonic wave octave layers [1..8])
		uint8_t GridResolution { 32 };                    // 1B  (offset 45: Surface mesh tessellation density [16..128])
		uint8_t WaveCouplingWind { 1 };                   // 1B  (offset 46: 1=Dynamically couple wave direction/steepness to wind)
		uint8_t _Padding { 0 };                           // 1B  (offset 47)

		WaterBodyComponent() = default;

		WE_SCHEMA_BODY(World, WaterBodyComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("Dynamic physical ocean, lake or river water body with Gerstner waves and buoyancy."))
			WE_FIELD(WaveSteepness, Float, Range(0.0f, 1.0f), Default(0.5f),
				Doc("Steepness sharpness of the Gerstner waves."));
			WE_FIELD(WaveLength, Float, Range(1.0f, 500.0f), Default(20.0f),
				Doc("Primary wave wavelength in meters."));
			WE_FIELD(WaveSpeed, Float, Range(0.0f, 20.0f), Default(2.0f),
				Doc("Wave propagation speed in meters/second."));
			WE_FIELD(WaterClarity, Float, Range(0.1f, 100.0f), Default(15.0f),
				Doc("Depth attenuation distance in meters for optical water absorption."));
			WE_FIELD(WaterColor, Vec3, Color(),
				Doc("Deep water absorption tint color."));
			WE_FIELD(WaveDirectionAngle, Float, Range(0.0f, 360.0f), Default(0.0f),
				Doc("Primary wave propagation direction angle in degrees [0, 360]."));
			WE_FIELD(FluidDensity, Float, Range(100.0f, 3000.0f), Default(1000.0f),
				Doc("Fluid mass density in kg/m³ for buoyancy force calculations."));
			WE_FIELD(FluidDamping, Float, Range(0.0f, 1.0f), Default(0.5f),
				Doc("Fluid hydrodynamic drag and damping resistance factor."));
			WE_FIELD(WaveOctaves, UInt8, Range(1, 8), Default(4),
				Doc("Number of harmonic Gerstner wave octave layers."));
			WE_FIELD(GridResolution, UInt8, Range(16, 128), Default(32),
				Doc("Water surface mesh tessellation resolution per axis."));
			WE_FIELD(WaveCouplingWind, UInt8, Default(1),
				Doc("Whether ocean wave direction and choppiness couple to atmospheric wind."));
			WE_FIELD(EnableFoam, UInt8, Default(1),
				Doc("Enable shoreline foam and wave-tip crest foam."));
			WE_FIELD(EnableCaustics, UInt8, Default(1),
				Doc("Enable underwater optical caustics."));
			WE_FIELD(EnableBuoyancy, UInt8, Default(1),
				Doc("Enable physics buoyancy query integration."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(WaterBodyComponent) == 48, "WaterBodyComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<WaterBodyComponent>, "WaterBodyComponent must be trivially copyable");
	static_assert(offsetof(WaterBodyComponent, Type) == 0, "Type offset mismatch");
	static_assert(offsetof(WaterBodyComponent, EnableFoam) == 1, "EnableFoam offset mismatch");
	static_assert(offsetof(WaterBodyComponent, EnableCaustics) == 2, "EnableCaustics offset mismatch");
	static_assert(offsetof(WaterBodyComponent, EnableBuoyancy) == 3, "EnableBuoyancy offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaveSteepness) == 4, "WaveSteepness offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaveLength) == 8, "WaveLength offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaveSpeed) == 12, "WaveSpeed offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaterClarity) == 16, "WaterClarity offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaterColor) == 20, "WaterColor offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaveDirectionAngle) == 32, "WaveDirectionAngle offset mismatch");
	static_assert(offsetof(WaterBodyComponent, FluidDensity) == 36, "FluidDensity offset mismatch");
	static_assert(offsetof(WaterBodyComponent, FluidDamping) == 40, "FluidDamping offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaveOctaves) == 44, "WaveOctaves offset mismatch");
	static_assert(offsetof(WaterBodyComponent, GridResolution) == 45, "GridResolution offset mismatch");
	static_assert(offsetof(WaterBodyComponent, WaveCouplingWind) == 46, "WaveCouplingWind offset mismatch");

	enum class WeatherType : uint8_t { Clear = 0, Overcast = 1, Rain = 2, Storm = 3, Snow = 4, Custom = 5 };
	WE_ENUM_SCHEMA(World, WeatherType, UInt8)
		WE_ENUM_VALUE(Clear);
		WE_ENUM_VALUE(Overcast);
		WE_ENUM_VALUE(Rain);
		WE_ENUM_VALUE(Storm);
		WE_ENUM_VALUE(Snow);
		WE_ENUM_VALUE(Custom);
	WE_ENUM_END

	struct WeatherSystemComponent
	{
		using WeatherType = World::WeatherType;
		WeatherType CurrentWeather { WeatherType::Clear }; // 1B  (offset 0)
		uint8_t EnableVolumetricCloud { 1 };               // 1B  (offset 1: Volumetric cloud rendering)
		uint8_t EnablePuddles { 1 };                       // 1B  (offset 2: Ground moisture and puddle accumulation)
		uint8_t AutoCycleTime { 0 };                       // 1B  (offset 3: 1=Auto-progress 24h celestial day/night cycle)
		float PrecipitationIntensity { 0.0f };             // 4B  (offset 4: Rain/snow precipitation intensity [0.0..1.0])
		float CloudCoverage { 0.3f };                      // 4B  (offset 8: Sky cloud coverage ratio [0.0..1.0])
		float CloudDensity { 1.0f };                       // 4B  (offset 12: Optical cloud density [0.1..10.0])
		float Wetness { 0.0f };                            // 4B  (offset 16: Accumulated ground wetness [0.0..1.0])
		float WindSpeed { 5.0f };                          // 4B  (offset 20: Atmospheric wind speed in m/s [0.0..50.0])
		glm::vec3 WindDirection { 1.0f, 0.0f, 0.0f };     // 12B (offset 24: Global wind direction vector)
		float TimeOfDay { 12.0f };                         // 4B  (offset 36: Continuous celestial solar time in hours [0.0..24.0])
		float FogDensity { 0.001f };                       // 4B  (offset 40: Atmospheric exponential height fog density [0.0001..0.05])
		float DayCycleSpeed { 0.1f };                      // 4B  (offset 44: Day progression rate in hours per real second)

		WeatherSystemComponent() = default;

		WE_SCHEMA_BODY(World, WeatherSystemComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("Dynamic atmospheric weather, volumetric clouds, precipitation and ground wetness."))
			WE_FIELD(CurrentWeather, Enum, Of(WeatherType),
				Doc("Active global weather state (Clear, Overcast, Rain, Storm, Snow, Custom)."));
			WE_FIELD(PrecipitationIntensity, Float, Range(0.0f, 1.0f), Default(0.0f),
				Doc("Rain/snow precipitation intensity [0, 1]."));
			WE_FIELD(CloudCoverage, Float, Range(0.0f, 1.0f), Default(0.3f),
				Doc("Sky coverage ratio of volumetric clouds."));
			WE_FIELD(CloudDensity, Float, Range(0.1f, 10.0f), Default(1.0f),
				Doc("Optical density of raymarched clouds."));
			WE_FIELD(Wetness, Float, Range(0.0f, 1.0f), Default(0.0f),
				Doc("Accumulated ground wetness and puddle level [0, 1]."));
			WE_FIELD(WindSpeed, Float, Range(0.0f, 50.0f), Default(5.0f),
				Doc("Atmospheric wind velocity in meters/second."));
			WE_FIELD(WindDirection, Vec3,
				Doc("Global wind direction vector."));
			WE_FIELD(TimeOfDay, Float, Range(0.0f, 24.0f), Default(12.0f),
				Doc("Continuous celestial solar time in hours [0.0, 24.0]."));
			WE_FIELD(FogDensity, Float, Range(0.0001f, 0.05f), Default(0.001f),
				Doc("Atmospheric exponential height fog density parameter."));
			WE_FIELD(DayCycleSpeed, Float, Range(0.001f, 10.0f), Default(0.1f),
				Doc("Day progression rate in simulated hours per real-time second."));
			WE_FIELD(AutoCycleTime, UInt8, Default(0),
				Doc("Whether the 24-hour solar day/night cycle automatically progresses over time."));
			WE_FIELD(EnableVolumetricCloud, UInt8, Default(1),
				Doc("Enable raymarched volumetric cloud rendering."));
			WE_FIELD(EnablePuddles, UInt8, Default(1),
				Doc("Enable ground wetness and procedural puddle accumulation."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(WeatherSystemComponent) == 48, "WeatherSystemComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<WeatherSystemComponent>, "WeatherSystemComponent must be trivially copyable");
	static_assert(offsetof(WeatherSystemComponent, CurrentWeather) == 0, "CurrentWeather offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, EnableVolumetricCloud) == 1, "EnableVolumetricCloud offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, EnablePuddles) == 2, "EnablePuddles offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, AutoCycleTime) == 3, "AutoCycleTime offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, PrecipitationIntensity) == 4, "PrecipitationIntensity offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, CloudCoverage) == 8, "CloudCoverage offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, CloudDensity) == 12, "CloudDensity offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, Wetness) == 16, "Wetness offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, WindSpeed) == 20, "WindSpeed offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, WindDirection) == 24, "WindDirection offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, TimeOfDay) == 36, "TimeOfDay offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, FogDensity) == 40, "FogDensity offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, DayCycleSpeed) == 44, "DayCycleSpeed offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, Wetness) == 16, "Wetness offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, WindSpeed) == 20, "WindSpeed offset mismatch");
	static_assert(offsetof(WeatherSystemComponent, WindDirection) == 24, "WindDirection offset mismatch");

	struct WeatherVolumeComponent
	{
		glm::vec3 Extents { 50.0f, 50.0f, 50.0f };       // 12B (offset 0: Box half-extents in meters)
		float BlendDistance { 15.0f };                    // 4B  (offset 12: Margin for smooth boundary fade-in)
		WeatherSystemComponent::WeatherType TargetWeather { WeatherSystemComponent::WeatherType::Rain }; // 1B (offset 16: Local biome weather type)
		uint8_t Priority { 0 };                           // 1B  (offset 17: Higher priority volume overrides lower)
		uint8_t Enabled { 1 };                            // 1B  (offset 18: 1 = Active)
		uint8_t ShapeType { 0 };                          // 1B  (offset 19: 0 = Box, 1 = Sphere)
		float Weight { 1.0f };                            // 4B  (offset 20: Influence strength [0..1])
		float CustomCloudCoverage { -1.0f };              // 4B  (offset 24: < 0 uses TargetWeather default)
		float CustomFogDensity { -1.0f };                 // 4B  (offset 28: < 0 uses TargetWeather default)
		float CustomPrecipitation { -1.0f };              // 4B  (offset 32: < 0 uses TargetWeather default)
		uint8_t _Padding[12] { 0 };                       // 12B (offset 36: Alignment padding to exactly 48 bytes)

		WeatherVolumeComponent() = default;

		WE_SCHEMA_BODY(World, WeatherVolumeComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("Local biome weather trigger volume with boundary distance blending."))
			WE_FIELD(Extents, Vec3,
				Doc("Half-extents of the weather volume bounds in local meters."));
			WE_FIELD(BlendDistance, Float, Range(0.1f, 200.0f), Default(15.0f),
				Doc("Boundary distance over which weather transitions smoothly."));
			WE_FIELD(TargetWeather, Enum, Of(WeatherType),
				Doc("Target local weather state blended inside this volume."));
			WE_FIELD(Weight, Float, Range(0.0f, 1.0f), Default(1.0f),
				Doc("Influence weight of this weather volume."));
			WE_FIELD(Priority, UInt8, Default(0),
				Doc("Priority of volume (higher overrides lower)."));
			WE_FIELD(Enabled, UInt8, Default(1),
				Doc("Whether this volume is currently active."));
			WE_FIELD(ShapeType, UInt8, Default(0),
				Doc("Shape of volume: 0=Box, 1=Sphere."));
			WE_FIELD(CustomCloudCoverage, Float, Range(0.0f, 1.0f), Default(0.0f),
				Doc("Custom cloud coverage ratio override."));
			WE_FIELD(CustomFogDensity, Float, Range(0.0f, 0.05f), Default(0.0f),
				Doc("Custom fog density parameter override."));
			WE_FIELD(CustomPrecipitation, Float, Range(0.0f, 1.0f), Default(0.0f),
				Doc("Custom precipitation intensity override."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(WeatherVolumeComponent) == 48, "WeatherVolumeComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<WeatherVolumeComponent>, "WeatherVolumeComponent must be trivially copyable");
	static_assert(offsetof(WeatherVolumeComponent, Extents) == 0, "Extents offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, BlendDistance) == 12, "BlendDistance offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, TargetWeather) == 16, "TargetWeather offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, Priority) == 17, "Priority offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, Enabled) == 18, "Enabled offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, ShapeType) == 19, "ShapeType offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, Weight) == 20, "Weight offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, CustomCloudCoverage) == 24, "CustomCloudCoverage offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, CustomFogDensity) == 28, "CustomFogDensity offset mismatch");
	static_assert(offsetof(WeatherVolumeComponent, CustomPrecipitation) == 32, "CustomPrecipitation offset mismatch");

	struct BiomePCGComponent
	{
		AssetRef RuleAsset;                               // 16B: Associated PCG rule graph asset path (.wpcggraph)
		float BoundsRadius { 50.0f };                     // 4B: Spatial generation radius (m)
		float BoundsHeight { 40.0f };                     // 4B: Spatial vertical half-height (m)
		float DensityMultiplier { 1.0f };                 // 4B: Spatial density multiplier (0.05..10.0)
		float ClearanceMargin { 0.0f };                   // 4B: Corridor and border clearance margin (m)
		uint32_t Seed { 1337 };                           // 4B: Pseudo-random generation seed
		uint8_t GenerateOnPlay { 1 };                     // 1B: Whether to automatically generate at play
		uint8_t AutoDeformTerrain { 0 };                  // 1B: Whether to deform terrain along splines
		uint8_t LivePreview { 1 };                        // 1B: Viewport point cloud live preview
		uint8_t _Padding[9] { 0 };                        // 9B: Padding aligned to 48 bytes

		BiomePCGComponent() = default;

		WE_SCHEMA_BODY(World, BiomePCGComponent, Component)
			WE_SCHEMA_META(Category("PCG"),
				Doc("Spatial procedural content generation component defining generation volume, seed, density, and rule graph asset."))
			WE_FIELD(RuleAsset, Asset, Of("PCGRule"),
				Doc("Path to PCG rule graph asset (*.wpcggraph)."));
			WE_FIELD(BoundsRadius, Float, Range(1.0f, 2000.0f), Default(50.0f),
				Doc("Radius of procedural generation bounds (m)."));
			WE_FIELD(BoundsHeight, Float, Range(1.0f, 1000.0f), Default(40.0f),
				Doc("Vertical half-height of procedural generation bounds (m)."));
			WE_FIELD(DensityMultiplier, Float, Range(0.05f, 10.0f), Default(1.0f),
				Doc("Global density multiplier for procedural sampling."));
			WE_FIELD(ClearanceMargin, Float, Range(0.0f, 100.0f), Default(0.0f),
				Doc("Clearance margin around corridors and borders (m)."));
			WE_FIELD(Seed, UInt32, Default(1337),
				Doc("Independent pseudo-random generation seed."));
			WE_FIELD(GenerateOnPlay, UInt8, Default(1),
				Doc("Whether to automatically generate at runtime play."));
			WE_FIELD(AutoDeformTerrain, UInt8, Default(0),
				Doc("Whether to adaptively deform terrain along splines."));
			WE_FIELD(LivePreview, UInt8, Default(1),
				Doc("Whether to preview generated points in viewport."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(BiomePCGComponent) == 48, "BiomePCGComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<BiomePCGComponent>, "BiomePCGComponent must be trivially copyable");
	static_assert(offsetof(BiomePCGComponent, RuleAsset) == 0, "RuleAsset offset mismatch");
	static_assert(offsetof(BiomePCGComponent, BoundsRadius) == 16, "BoundsRadius offset mismatch");
	static_assert(offsetof(BiomePCGComponent, BoundsHeight) == 20, "BoundsHeight offset mismatch");
	static_assert(offsetof(BiomePCGComponent, DensityMultiplier) == 24, "DensityMultiplier offset mismatch");
	static_assert(offsetof(BiomePCGComponent, ClearanceMargin) == 28, "ClearanceMargin offset mismatch");
	static_assert(offsetof(BiomePCGComponent, Seed) == 32, "Seed offset mismatch");
	static_assert(offsetof(BiomePCGComponent, GenerateOnPlay) == 36, "GenerateOnPlay offset mismatch");
	static_assert(offsetof(BiomePCGComponent, AutoDeformTerrain) == 37, "AutoDeformTerrain offset mismatch");
	static_assert(offsetof(BiomePCGComponent, LivePreview) == 38, "LivePreview offset mismatch");


	// A persisted asset reference stays separate from the 64-byte per-frame tree state.
	struct BehaviorTreeBindingComponent
	{
		AssetRef Tree;
		AssetRef Blackboard;

		WE_SCHEMA_BODY(World, BehaviorTreeBindingComponent, Component)
			WE_SCHEMA_META(Category("AI"), Doc("Behavior tree asset for this agent. Leave empty to use the registered numeric tree."))
			WE_FIELD(Tree, Asset, Of("BehaviorTree"), Doc("Behavior tree asset (*.wbt). Takes precedence over TreeAssetId."));
			WE_FIELD(Blackboard, Asset, Of("Blackboard"), Doc("Optional per-agent blackboard override (*.wbb). Empty uses the tree defaults."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(BehaviorTreeBindingComponent) == 32 && std::is_trivially_copyable_v<BehaviorTreeBindingComponent>);
	static_assert(offsetof(BehaviorTreeBindingComponent, Tree) == 0);
	static_assert(offsetof(BehaviorTreeBindingComponent, Blackboard) == 16);

	struct SelectionLayerComponent
	{
		uint8_t Layer = 0;

		WE_SCHEMA_BODY(World, SelectionLayerComponent, Component)
			WE_SCHEMA_META(Category("Editor"), Doc("Overrides automatic viewport selection filtering for this entity."))
			WE_FIELD(Layer, UInt8, Range(0, 7), Default(0),
				Doc("0 Auto, 1 Background, 2 Decoration, 3 Trigger, 4 Collision, 5 Light, 6 Character, 7 UI."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SelectionLayerComponent) == 1 && std::is_trivially_copyable_v<SelectionLayerComponent>);
	static_assert(offsetof(SelectionLayerComponent, Layer) == 0);

	struct PhysicsPaintSourceComponent
	{
		uint64_t Batch = 0;

		WE_SCHEMA_BODY(World, PhysicsPaintSourceComponent, Component)
			WE_SCHEMA_META(Category("Physics"), Doc("Identifies entities created together by the physics paint tool."))
			WE_FIELD(Batch, UInt64, Default(0), Doc("Physics paint batch identifier. Zero means unassigned."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(PhysicsPaintSourceComponent) == 8 && std::is_trivially_copyable_v<PhysicsPaintSourceComponent>);
	static_assert(offsetof(PhysicsPaintSourceComponent, Batch) == 0);

	enum class BehaviorStatus : uint8_t
	{
		Inactive = 0,
		Running = 1,
		Success = 2,
		Failure = 3
	};
	WE_ENUM_SCHEMA(World, BehaviorStatus, UInt8)
		WE_ENUM_VALUE(Inactive);
		WE_ENUM_VALUE(Running);
		WE_ENUM_VALUE(Success);
		WE_ENUM_VALUE(Failure);
	WE_ENUM_END

	struct BehaviorTreeComponent
	{
		glm::vec3 BlackboardTargetPos { 0.0f };           // 12B (offset 0)
		float ExecutionTimer { 0.0f };                    // 4B  (offset 12)
		float BlackboardValue { 0.0f };                   // 4B  (offset 16)
		uint32_t TreeAssetId { 0 };                       // 4B  (offset 20)
		uint32_t TargetEntity { 0 };                      // 4B  (offset 24)
		uint32_t BlackboardTag { 0 };                     // 4B  (offset 28)
		uint32_t CurrentNodeIndex { 0 };                  // 4B  (offset 32)
		BehaviorStatus Status { BehaviorStatus::Inactive }; // 1B (offset 36)
		uint8_t Enabled { 1 };                            // 1B  (offset 37)
		uint8_t StateMachineState { 0 };                  // 1B  (offset 38)
		uint8_t ActiveDepth { 0 };                        // 1B  (offset 39: active execution stack depth 0..8)
		uint16_t ActivePath[8] { 0 };                     // 16B (offset 40..55: active execution node path)
		uint32_t BlackboardAssetId { 0 };                 // 4B  (offset 56..59: associated blackboard asset id)
		uint8_t AbortRequested { 0 };                     // 1B  (offset 60: reactive abort request flag)
		uint8_t _Reserved[3] { 0 };                       // 3B  (offset 61..63)

		uint16_t GetPath(uint8_t depth) const { return (depth < 8) ? ActivePath[depth] : 0; }
		void SetPath(uint8_t depth, uint16_t childIndex)
		{
			if (depth < 8)
			{
				ActivePath[depth] = childIndex;
				if (depth >= ActiveDepth)
					ActiveDepth = depth + 1;
			}
		}
		void ClearPath()
		{
			ActiveDepth = 0;
			for (int i = 0; i < 8; ++i) ActivePath[i] = 0;
		}

		BehaviorTreeComponent() = default;

		WE_SCHEMA_BODY(World, BehaviorTreeComponent, Component)
			WE_SCHEMA_META(Category("AI"),
				Doc("AI Behavior Tree and State Machine controller: active node, execution timer, and compact blackboard data."))
			WE_FIELD(BlackboardTargetPos, Vec3,
				Doc("Target world position in blackboard navigation context."));
			WE_FIELD(ExecutionTimer, Float, Range(0.0f, 3600.0f),
				Doc("Elapsed execution or delay timer in seconds for current active node."));
			WE_FIELD(BlackboardValue, Float,
				Doc("Generic numerical blackboard value."));
			WE_FIELD(TreeAssetId, UInt32,
				Doc("Stable identifier of assigned behavior tree asset."));
			WE_FIELD(BlackboardAssetId, UInt32, Default(0),
				Doc("Stable identifier of the assigned blackboard asset."));
			WE_FIELD(TargetEntity, UInt32,
				Doc("Target entity handle in blackboard context."));
			WE_FIELD(BlackboardTag, UInt32,
				Doc("Context tag for semantic filtering or smart object activity."));
			WE_FIELD(CurrentNodeIndex, UInt32,
				Doc("Active running child node index in behavior sequence/selector."));
			WE_FIELD(Status, Enum, Of(BehaviorStatus),
				Doc("Current execution status of the behavior controller."));
			WE_FIELD(Enabled, UInt8, Default(1),
				Doc("Whether this behavior controller is actively ticking."));
			WE_FIELD(StateMachineState, UInt8, Default(0),
				Doc("Finite State Machine active state index for hybrid FSM-BT behavior."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(BehaviorTreeComponent) == 64, "BehaviorTreeComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<BehaviorTreeComponent>, "BehaviorTreeComponent must be trivially copyable");
	static_assert(offsetof(BehaviorTreeComponent, BlackboardTargetPos) == 0, "BlackboardTargetPos offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, ExecutionTimer) == 12, "ExecutionTimer offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, BlackboardValue) == 16, "BlackboardValue offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, TreeAssetId) == 20, "TreeAssetId offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, TargetEntity) == 24, "TargetEntity offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, BlackboardTag) == 28, "BlackboardTag offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, CurrentNodeIndex) == 32, "CurrentNodeIndex offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, Status) == 36, "Status offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, Enabled) == 37, "Enabled offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, StateMachineState) == 38, "StateMachineState offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, ActiveDepth) == 39, "ActiveDepth offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, ActivePath) == 40, "ActivePath offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, BlackboardAssetId) == 56, "BlackboardAssetId offset mismatch");
	static_assert(offsetof(BehaviorTreeComponent, AbortRequested) == 60, "AbortRequested offset mismatch");

	struct FoliageInteractionComponent
	{
		float PushRadius { 1.5f };                        // 4B  (offset 0)
		float PushStrength { 1.0f };                      // 4B  (offset 4)
		float RecoverySpeed { 3.0f };                     // 4B  (offset 8)
		uint8_t LeaveTracks { 1 };                        // 1B  (offset 12)
		uint8_t _Padding[19] { 0 };                       // 19B (offset 13..31)

		FoliageInteractionComponent() = default;

		WE_SCHEMA_BODY(World, FoliageInteractionComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("Physical foliage bending and track deformation when entities traverse vegetation."))
			WE_FIELD(PushRadius, Float, Range(0.1f, 20.0f), Default(1.5f),
				Doc("Radius around the entity where foliage is pushed and bent."));
			WE_FIELD(PushStrength, Float, Range(0.0f, 5.0f), Default(1.0f),
				Doc("Force displacement strength of the foliage bend."));
			WE_FIELD(RecoverySpeed, Float, Range(0.1f, 20.0f), Default(3.0f),
				Doc("Elastic spring recovery rate returning foliage upright."));
			WE_FIELD(LeaveTracks, UInt8, Default(1),
				Doc("Whether traversing leaves flattened tracks behind the entity."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(FoliageInteractionComponent) == 32, "FoliageInteractionComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<FoliageInteractionComponent>, "FoliageInteractionComponent must be trivially copyable");
	static_assert(offsetof(FoliageInteractionComponent, PushRadius) == 0, "PushRadius offset mismatch");
	static_assert(offsetof(FoliageInteractionComponent, PushStrength) == 4, "PushStrength offset mismatch");
	static_assert(offsetof(FoliageInteractionComponent, RecoverySpeed) == 8, "RecoverySpeed offset mismatch");
	static_assert(offsetof(FoliageInteractionComponent, LeaveTracks) == 12, "LeaveTracks offset mismatch");

	enum class LocalWindType : uint8_t
	{
		Directional = 0,
		Radial = 1,
		Vortex = 2
	};
	WE_ENUM_SCHEMA(World, LocalWindType, UInt8)
		WE_ENUM_VALUE(Directional);
		WE_ENUM_VALUE(Radial);
		WE_ENUM_VALUE(Vortex);
	WE_ENUM_END

	struct LocalWindComponent
	{
		glm::vec3 Direction { 1.0f, 0.0f, 0.0f };         // 12B (offset 0..11)
		float Radius { 10.0f };                           // 4B  (offset 12..15)
		float Strength { 2.5f };                          // 4B  (offset 16..19)
		float Speed { 3.0f };                             // 4B  (offset 20..23)
		float Decay { 1.5f };                             // 4B  (offset 24..27)
		LocalWindType Type { LocalWindType::Radial };     // 1B  (offset 28)
		uint8_t ImpulseActive { 0 };                      // 1B  (offset 29)
		uint8_t _Padding[2] { 0 };                        // 2B  (offset 30..31)

		LocalWindComponent() = default;

		WE_SCHEMA_BODY(World, LocalWindComponent, Component)
			WE_SCHEMA_META(Category("Environment"),
				Doc("Local dynamic wind source affecting foliage and vegetation (explosions, vortices, wind tunnels)."));
			WE_FIELD(Direction, Vec3,
				Doc("Primary wind direction or vortex rotation axis."));
			WE_FIELD(Radius, Float, Range(0.5f, 100.0f), Default(10.0f),
				Doc("Effective spherical/cylindrical radius in meters."));
			WE_FIELD(Strength, Float, Range(0.0f, 20.0f), Default(2.5f),
				Doc("Peak wind displacement force."));
			WE_FIELD(Speed, Float, Range(0.1f, 30.0f), Default(3.0f),
				Doc("Oscillation wave frequency or vortex angular speed."));
			WE_FIELD(Decay, Float, Range(0.5f, 4.0f), Default(1.5f),
				Doc("Distance attenuation falloff exponent."));
			WE_FIELD(Type, Enum, Of(LocalWindType),
				Doc("Wind pattern: Directional (wind tunnel), Radial (blast/downwash), Vortex (swirl)."));
			WE_FIELD(ImpulseActive, UInt8, Default(0),
				Doc("Whether this is a decaying transient impulse (e.g. shockwave)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(LocalWindComponent) == 32, "LocalWindComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<LocalWindComponent>, "LocalWindComponent must be trivially copyable");
	static_assert(offsetof(LocalWindComponent, Direction) == 0, "Direction offset mismatch");
	static_assert(offsetof(LocalWindComponent, Radius) == 12, "Radius offset mismatch");
	static_assert(offsetof(LocalWindComponent, Strength) == 16, "Strength offset mismatch");
	static_assert(offsetof(LocalWindComponent, Speed) == 20, "Speed offset mismatch");
	static_assert(offsetof(LocalWindComponent, Decay) == 24, "Decay offset mismatch");
	static_assert(offsetof(LocalWindComponent, Type) == 28, "Type offset mismatch");
	static_assert(offsetof(LocalWindComponent, ImpulseActive) == 29, "ImpulseActive offset mismatch");


	struct EditorOnlyComponent
	{
		uint8_t IncludeChildren { 1 };       // 1B (offset 0): 1 = include all child entities as EditorOnly
		uint8_t Reserved[3] { 0, 0, 0 };     // 3B (offset 1..3): alignment padding to 4 bytes

		EditorOnlyComponent() = default;

		WE_SCHEMA_BODY(World, EditorOnlyComponent, Component)
			WE_SCHEMA_META(Category("Editor"),
				Doc("Marks this entity as editor-only. Stripped during level cooking and ignored in game runtime."));
			WE_FIELD(IncludeChildren, UInt8, Default(1),
				Doc("When enabled, all child entities attached to this entity in the hierarchy are also treated as editor-only."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(EditorOnlyComponent) == 4, "EditorOnlyComponent must be exactly 4 bytes");
	static_assert(std::is_trivially_copyable_v<EditorOnlyComponent>, "EditorOnlyComponent must be trivially copyable");
	static_assert(offsetof(EditorOnlyComponent, IncludeChildren) == 0, "IncludeChildren offset mismatch");

	struct GIProbeVolumeComponent
	{
		glm::vec3 Extents { 20.0f, 10.0f, 20.0f };           // 12B (offset 0: Local half-extents in meters)
		float BlendDistance { 4.0f };                        // 4B  (offset 12: Boundary smooth falloff margin in meters)
		glm::vec3 SkyBounceTint { 0.85f, 0.92f, 1.0f };      // 12B (offset 16: Upper hemisphere sky irradiance tint)
		float BounceIntensity { 1.0f };                      // 4B  (offset 28: Indirect bounce radiance multiplier)
		glm::vec3 GroundBounceColor { 0.32f, 0.28f, 0.22f }; // 12B (offset 32: Lower hemisphere ground/wall color bleeding)
		uint8_t GridCountX { 4 };                            // 1B  (offset 44: Probe grid subdivision along X [1..16])
		uint8_t GridCountY { 2 };                            // 1B  (offset 45: Probe grid subdivision along Y [1..16])
		uint8_t GridCountZ { 4 };                            // 1B  (offset 46: Probe grid subdivision along Z [1..16])
		uint8_t Flags { 7 };                                 // 1B  (offset 47: bit0=Enabled, bit1=ShowProbesGizmo, bit2=AutoSyncWeather)

		GIProbeVolumeComponent() = default;

		bool IsEnabled() const { return (Flags & 0x01u) != 0u; }
		void SetEnabled(bool enabled) { if (enabled) Flags |= 0x01u; else Flags &= static_cast<uint8_t>(~0x01u); }

		bool ShowProbesGizmo() const { return (Flags & 0x02u) != 0u; }
		void SetShowProbesGizmo(bool show) { if (show) Flags |= 0x02u; else Flags &= static_cast<uint8_t>(~0x02u); }

		bool AutoSyncWeather() const { return (Flags & 0x04u) != 0u; }
		void SetAutoSyncWeather(bool sync) { if (sync) Flags |= 0x04u; else Flags &= static_cast<uint8_t>(~0x04u); }

		WE_SCHEMA_BODY(World, GIProbeVolumeComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("3D Global Illumination irradiance probe grid volume with spherical harmonics sky/ground color bleeding and OBB distance blending."))
			WE_FIELD(Extents, Vec3, Group("Volume"),
				Doc("Local half-extents of the GI probe volume in meters (scaled by entity TransformComponent.Scale)."));
			WE_FIELD(BlendDistance, Float, Group("Volume"), Range(0.1f, 200.0f), Default(4.0f),
				Doc("Boundary transition distance in meters over which probe irradiance blends into global sky GI."));
			WE_FIELD(SkyBounceTint, Vec3, Group("Irradiance"), Color(),
				Doc("Sky hemisphere diffuse irradiance tint inside the probe volume."));
			WE_FIELD(BounceIntensity, Float, Group("Irradiance"), Range(0.0f, 10.0f), Default(1.0f),
				Doc("Indirect diffuse and specular bounce radiance multiplier."));
			WE_FIELD(GroundBounceColor, Vec3, Group("Irradiance"), Color(),
				Doc("Ground and surrounding surface bounce color bleeding into shadowed/downward surfaces."));
			WE_FIELD(GridCountX, UInt8, Group("Probes"), Default(4),
				Doc("Number of irradiance probes along local X axis [1..16]."));
			WE_FIELD(GridCountY, UInt8, Group("Probes"), Default(2),
				Doc("Number of irradiance probes along local Y axis [1..16]."));
			WE_FIELD(GridCountZ, UInt8, Group("Probes"), Default(4),
				Doc("Number of irradiance probes along local Z axis [1..16]."));
			WE_FIELD(Flags, UInt8, Group("Probes"), Default(7),
				Doc("Bitmask flags: bit0=Enabled(1), bit1=ShowProbesGizmo(2), bit2=AutoSyncWeather(4)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(GIProbeVolumeComponent) == 48, "GIProbeVolumeComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<GIProbeVolumeComponent>, "GIProbeVolumeComponent must be trivially copyable");
	static_assert(offsetof(GIProbeVolumeComponent, Extents) == 0, "Extents offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, BlendDistance) == 12, "BlendDistance offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, SkyBounceTint) == 16, "SkyBounceTint offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, BounceIntensity) == 28, "BounceIntensity offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, GroundBounceColor) == 32, "GroundBounceColor offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, GridCountX) == 44, "GridCountX offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, GridCountY) == 45, "GridCountY offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, GridCountZ) == 46, "GridCountZ offset mismatch");
	static_assert(offsetof(GIProbeVolumeComponent, Flags) == 47, "Flags offset mismatch");

	struct LightingSettingsComponent
	{
		float ExposureEV { 0.0f };                    // 4B  (offset 0: Exposure value compensation in stops [-6..6])
		float AoIntensity { 1.0f };                   // 4B  (offset 4: Screen-space GTAO occlusion strength [0..2])
		float AoRadius { 0.85f };                     // 4B  (offset 8: GTAO world-space sampling radius in meters [0.1..5])
		float ContactShadowLength { 0.35f };          // 4B  (offset 12: Screen-space contact shadow ray length in meters [0..2])
		float ContactShadowIntensity { 0.70f };       // 4B  (offset 16: Screen-space contact shadow darkening [0..1])
		float BloomIntensity { 0.14f };               // 4B  (offset 20: Physically-based Dual-Kawase HDR bloom intensity [0..4])
		float BloomThreshold { 1.15f };               // 4B  (offset 24: Linear HDR luminance threshold for bloom [0..10])
		float BloomKnee { 0.50f };                    // 4B  (offset 28: Soft threshold knee transition [0..1])
		float SsgiIntensity { 1.0f };                 // 4B  (offset 32: Screen-space global illumination bounce strength [0..3])
		float SsrIntensity { 1.0f };                  // 4B  (offset 36: Screen-space reflection intensity [0..2])
		float Saturation { 1.04f };                   // 4B  (offset 40: Filmic color grading saturation [0..2])
		float Contrast { 1.02f };                     // 4B  (offset 44: Filmic color grading contrast [0.5..2])
		float Temperature { 0.0f };                   // 4B  (offset 48: White balance temperature [-1..1])
		float Tint { 0.0f };                          // 4B  (offset 52: White balance green-magenta tint [-1..1])
		float AutoExposureSpeed { 0.0f };             // 4B  (offset 56: Eye adaptation speed [0=manual EV, >0=auto])
		uint8_t TonemapMode { 0 };                    // 1B  (offset 60: 0=AgX, 1=ACES, 2=Neutral, 3=Reinhard, 4=None)
		uint8_t QualityPreset { 2 };                  // 1B  (offset 61: 0=Low, 1=Medium, 2=High, 3=Ultra)
		uint8_t Flags { 0xBFu };                      // 1B  (offset 62: bit0=Enabled, bit1=GTAO, bit2=ContactShadows, bit3=Bloom, bit4=SSGI, bit5=SSR, bit6=AutoExposure, bit7=TAA)
		uint8_t DebugView { 0 };                      // 1B  (offset 63: 0=FinalLit, 1=GTAO, 2=ContactShadows, 3=WorldNormals, 4=Roughness, 5=Bloom, 6=SSGI, 7=SSR, 8=VolumetricFog, 9=HiZDepth, 10=TemporalVelocity, 11=AutoExposure)

		LightingSettingsComponent() = default;

		bool IsEnabled() const { return (Flags & 0x01u) != 0u; }
		void SetEnabled(bool enabled) { if (enabled) Flags |= 0x01u; else Flags &= static_cast<uint8_t>(~0x01u); }
		bool IsGtaoEnabled() const { return (Flags & 0x02u) != 0u; }
		void SetGtaoEnabled(bool enabled) { if (enabled) Flags |= 0x02u; else Flags &= static_cast<uint8_t>(~0x02u); }
		bool IsContactShadowsEnabled() const { return (Flags & 0x04u) != 0u; }
		void SetContactShadowsEnabled(bool enabled) { if (enabled) Flags |= 0x04u; else Flags &= static_cast<uint8_t>(~0x04u); }
		bool IsBloomEnabled() const { return (Flags & 0x08u) != 0u; }
		void SetBloomEnabled(bool enabled) { if (enabled) Flags |= 0x08u; else Flags &= static_cast<uint8_t>(~0x08u); }
		bool IsSsgiEnabled() const { return (Flags & 0x10u) != 0u; }
		void SetSsgiEnabled(bool enabled) { if (enabled) Flags |= 0x10u; else Flags &= static_cast<uint8_t>(~0x10u); }
		bool IsSsrEnabled() const { return (Flags & 0x20u) != 0u; }
		void SetSsrEnabled(bool enabled) { if (enabled) Flags |= 0x20u; else Flags &= static_cast<uint8_t>(~0x20u); }
		bool IsAutoExposureEnabled() const { return (Flags & 0x40u) != 0u; }
		void SetAutoExposureEnabled(bool enabled) { if (enabled) Flags |= 0x40u; else Flags &= static_cast<uint8_t>(~0x40u); }
		bool IsTaaEnabled() const { return (Flags & 0x80u) != 0u; }
		void SetTaaEnabled(bool enabled) { if (enabled) Flags |= 0x80u; else Flags &= static_cast<uint8_t>(~0x80u); }

		WE_SCHEMA_BODY(World, LightingSettingsComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("HDR cinematic lighting and post-processing settings: GTAO, contact shadows, Dual-Kawase bloom, AgX/ACES tonemapping, color grading, and buffer visualization."))
			WE_FIELD(ExposureEV, Float, Group("Exposure"), Default(0.0f),
				Doc("Manual exposure compensation in stops (EV)."));
			WE_FIELD(AoIntensity, Float, Group("AmbientOcclusion"), Range(0.0f, 2.0f), Default(1.0f),
				Doc("Ground-Truth Ambient Occlusion (GTAO) multi-bounce darkening intensity."));
			WE_FIELD(AoRadius, Float, Group("AmbientOcclusion"), Range(0.1f, 5.0f), Default(0.85f),
				Doc("GTAO world-space horizon search radius in meters."));
			WE_FIELD(ContactShadowLength, Float, Group("AmbientOcclusion"), Range(0.0f, 2.0f), Default(0.35f),
				Doc("Screen-space contact shadow raymarch distance in meters."));
			WE_FIELD(ContactShadowIntensity, Float, Group("AmbientOcclusion"), Range(0.0f, 1.0f), Default(0.70f),
				Doc("Opacity of fine-scale screen-space contact shadows."));
			WE_FIELD(BloomIntensity, Float, Group("Bloom"), Range(0.0f, 4.0f), Default(0.14f),
				Doc("Physically-based 5-mip Dual-Kawase HDR bloom intensity."));
			WE_FIELD(BloomThreshold, Float, Group("Bloom"), Range(0.0f, 10.0f), Default(1.15f),
				Doc("Linear HDR luminance threshold above which highlights bloom."));
			WE_FIELD(BloomKnee, Float, Group("Bloom"), Range(0.0f, 1.0f), Default(0.50f),
				Doc("Soft-knee curve smoothness around the bloom threshold."));
			WE_FIELD(SsgiIntensity, Float, Group("Indirect"), Range(0.0f, 3.0f), Default(1.0f),
				Doc("Screen-space global illumination geometric color bounce multiplier."));
			WE_FIELD(SsrIntensity, Float, Group("Indirect"), Range(0.0f, 2.0f), Default(1.0f),
				Doc("Screen-space glossy and mirror reflection intensity."));
			WE_FIELD(Saturation, Float, Group("ColorGrading"), Range(0.0f, 2.0f), Default(1.04f),
				Doc("Post-tonemap color saturation multiplier."));
			WE_FIELD(Contrast, Float, Group("ColorGrading"), Range(0.5f, 2.0f), Default(1.02f),
				Doc("Post-tonemap filmic contrast around middle gray."));
			WE_FIELD(Temperature, Float, Group("ColorGrading"), Default(0.0f),
				Doc("White balance warm/cool temperature shift."));
			WE_FIELD(Tint, Float, Group("ColorGrading"), Default(0.0f),
				Doc("White balance green/magenta tint shift."));
			WE_FIELD(AutoExposureSpeed, Float, Group("Exposure"), Range(0.0f, 10.0f), Default(0.0f),
				Doc("Eye adaptation speed (0 uses manual ExposureEV)."));
			WE_FIELD(TonemapMode, UInt8, Group("Tonemapping"), Default(0),
				Doc("Filmic tonemapper: 0=AgX, 1=ACES Filmic, 2=PBR Neutral, 3=Reinhard, 4=None."));
			WE_FIELD(QualityPreset, UInt8, Group("Quality"), Default(2),
				Doc("Lighting quality preset: 0=Low, 1=Medium, 2=High, 3=Ultra."));
			WE_FIELD(Flags, UInt8, Group("Quality"), Default(191),
				Doc("Feature bitmask: 1=Enabled, 2=GTAO, 4=ContactShadows, 8=Bloom, 16=SSGI, 32=SSR, 64=AutoExposure, 128=TAA."));
			WE_FIELD(DebugView, UInt8, Group("Debug"), Default(0),
				Doc("Viewport lighting buffer visualization: 0=FinalLit, 1=GTAO, 2=ContactShadows, 3=WorldNormals, 4=Roughness, 5=Bloom, 6=SSGI, 7=SSR, 8=VolumetricFog, 9=HiZDepth, 10=TemporalVelocity, 11=AutoExposure."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(LightingSettingsComponent) == 64, "LightingSettingsComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<LightingSettingsComponent>, "LightingSettingsComponent must be trivially copyable");
	static_assert(offsetof(LightingSettingsComponent, ExposureEV) == 0, "ExposureEV offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, AoIntensity) == 4, "AoIntensity offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, AoRadius) == 8, "AoRadius offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, ContactShadowLength) == 12, "ContactShadowLength offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, ContactShadowIntensity) == 16, "ContactShadowIntensity offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, BloomIntensity) == 20, "BloomIntensity offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, BloomThreshold) == 24, "BloomThreshold offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, BloomKnee) == 28, "BloomKnee offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, SsgiIntensity) == 32, "SsgiIntensity offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, SsrIntensity) == 36, "SsrIntensity offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, Saturation) == 40, "Saturation offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, Contrast) == 44, "Contrast offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, Temperature) == 48, "Temperature offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, Tint) == 52, "Tint offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, AutoExposureSpeed) == 56, "AutoExposureSpeed offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, TonemapMode) == 60, "TonemapMode offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, QualityPreset) == 61, "QualityPreset offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, Flags) == 62, "Flags offset mismatch");
	static_assert(offsetof(LightingSettingsComponent, DebugView) == 63, "DebugView offset mismatch");

	struct ReflectionProbeComponent
	{
		glm::vec3 Extents { 12.0f, 6.0f, 12.0f };       // 12B (offset 0: Local half-extents in meters, scaled by Transform)
		float BlendDistance { 2.5f };                   // 4B  (offset 12: Smooth transition margin in meters)
		glm::vec3 Tint { 1.0f, 1.0f, 1.0f };            // 12B (offset 16: Local specular environment tint)
		float Intensity { 1.0f };                       // 4B  (offset 28: Specular IBL reflection strength multiplier)
		glm::vec3 SkyTint { 0.85f, 0.92f, 1.0f };       // 12B (offset 32: Local upper-hemisphere reflection tint)
		float NearClip { 0.1f };                        // 4B  (offset 44: Probe capture near clip plane in meters)
		float FarClip { 100.0f };                       // 4B  (offset 48: Probe capture far clip plane in meters)
		float BoxProjectionWeight { 1.0f };             // 4B  (offset 52: Box parallax correction blend weight [0..1])
		uint16_t Resolution { 256 };                    // 2B  (offset 56: Cubemap face resolution [64..512])
		uint8_t Priority { 1 };                         // 1B  (offset 58: Probe overlap selection priority [0..255])
		uint8_t Flags { 7 };                            // 1B  (offset 59: bit0=Enabled, bit1=ShowGizmo, bit2=BoxProjection, bit3=RealtimeUpdate)
		uint8_t Reserved[4] { 0, 0, 0, 0 };             // 4B  (offset 60..63: alignment padding)

		ReflectionProbeComponent() = default;

		bool IsEnabled() const { return (Flags & 0x01u) != 0u; }
		void SetEnabled(bool enabled) { if (enabled) Flags |= 0x01u; else Flags &= static_cast<uint8_t>(~0x01u); }
		bool ShowGizmo() const { return (Flags & 0x02u) != 0u; }
		void SetShowGizmo(bool show) { if (show) Flags |= 0x02u; else Flags &= static_cast<uint8_t>(~0x02u); }
		bool UseBoxProjection() const { return (Flags & 0x04u) != 0u; }
		void SetBoxProjection(bool enabled) { if (enabled) Flags |= 0x04u; else Flags &= static_cast<uint8_t>(~0x04u); }
		bool IsRealtimeUpdate() const { return (Flags & 0x08u) != 0u; }
		void SetRealtimeUpdate(bool enabled) { if (enabled) Flags |= 0x08u; else Flags &= static_cast<uint8_t>(~0x08u); }

		WE_SCHEMA_BODY(World, ReflectionProbeComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("Local box-parallax reflection probe volume for PBR specular IBL and screen-space reflection fallback."))
			WE_FIELD(Extents, Vec3, Group("Volume"),
				Doc("Local half-extents of the reflection probe box in meters (scaled by TransformComponent.Scale)."));
			WE_FIELD(BlendDistance, Float, Group("Volume"), Range(0.1f, 100.0f), Default(2.5f),
				Doc("Smooth falloff distance in meters at the probe boundary."));
			WE_FIELD(Tint, Vec3, Group("Reflection"), Color(),
				Doc("Color tint applied to local environment reflections inside the volume."));
			WE_FIELD(Intensity, Float, Group("Reflection"), Range(0.0f, 8.0f), Default(1.0f),
				Doc("Specular environment reflection radiance multiplier."));
			WE_FIELD(SkyTint, Vec3, Group("Reflection"), Color(),
				Doc("Upper-hemisphere reflection tint for glossy and metallic surfaces."));
			WE_FIELD(NearClip, Float, Group("Capture"), Range(0.01f, 10.0f), Default(0.1f),
				Doc("Cubemap capture near clip plane in meters."));
			WE_FIELD(FarClip, Float, Group("Capture"), Range(1.0f, 2000.0f), Default(100.0f),
				Doc("Cubemap capture far clip plane in meters."));
			WE_FIELD(BoxProjectionWeight, Float, Group("Reflection"), Range(0.0f, 1.0f), Default(1.0f),
				Doc("Parallax box-projection correction weight [0=infinite, 1=local room box]."));
			WE_FIELD(Resolution, UInt16, Group("Capture"), Default(256),
				Doc("Environment cubemap face resolution in pixels (64, 128, 256, or 512)."));
			WE_FIELD(Priority, UInt8, Group("Volume"), Default(1),
				Doc("Selection priority when multiple reflection probe volumes overlap."));
			WE_FIELD(Flags, UInt8, Group("Volume"), Default(7),
				Doc("Bitmask flags: 1=Enabled, 2=ShowGizmo, 4=BoxProjection, 8=RealtimeUpdate."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ReflectionProbeComponent) == 64, "ReflectionProbeComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<ReflectionProbeComponent>, "ReflectionProbeComponent must be trivially copyable");
	static_assert(offsetof(ReflectionProbeComponent, Extents) == 0, "Extents offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, BlendDistance) == 12, "BlendDistance offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, Tint) == 16, "Tint offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, Intensity) == 28, "Intensity offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, SkyTint) == 32, "SkyTint offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, NearClip) == 44, "NearClip offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, FarClip) == 48, "FarClip offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, BoxProjectionWeight) == 52, "BoxProjectionWeight offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, Resolution) == 56, "Resolution offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, Priority) == 58, "Priority offset mismatch");
	static_assert(offsetof(ReflectionProbeComponent, Flags) == 59, "Flags offset mismatch");

	struct AreaLightComponent
	{
		glm::vec3 Color { 1.0f, 0.96f, 0.90f };         // 12B (offset 0: Linear emissive panel color)
		float Intensity { 4.0f };                       // 4B  (offset 12: Luminous radiance multiplier)
		float Width { 3.0f };                           // 4B  (offset 16: Rectangle width / Disk diameter / Tube length in meters)
		float Height { 1.5f };                          // 4B  (offset 20: Rectangle height / Tube radius in meters)
		float Range { 20.0f };                          // 4B  (offset 24: Maximum illumination range in meters)
		float SpecularScale { 1.0f };                   // 4B  (offset 28: Specular lobe radiance multiplier)
		float Softness { 0.5f };                        // 4B  (offset 32: Angular edge falloff softness [0..1])
		uint8_t Shape { 0 };                            // 1B  (offset 36: 0=Rectangle, 1=Disk, 2=Tube)
		uint8_t Flags { 5 };                            // 1B  (offset 37: bit0=Enabled, bit1=TwoSided, bit2=ShowGizmo, bit3=CastShadow)
		uint8_t Reserved[10] { 0 };                     // 10B (offset 38..47: alignment padding to 48B)

		AreaLightComponent() = default;

		bool IsEnabled() const { return (Flags & 0x01u) != 0u; }
		void SetEnabled(bool enabled) { if (enabled) Flags |= 0x01u; else Flags &= static_cast<uint8_t>(~0x01u); }
		bool IsTwoSided() const { return (Flags & 0x02u) != 0u; }
		void SetTwoSided(bool twoSided) { if (twoSided) Flags |= 0x02u; else Flags &= static_cast<uint8_t>(~0x02u); }
		bool ShowGizmo() const { return (Flags & 0x04u) != 0u; }
		void SetShowGizmo(bool show) { if (show) Flags |= 0x04u; else Flags &= static_cast<uint8_t>(~0x04u); }
		bool CastsShadow() const { return (Flags & 0x08u) != 0u; }
		void SetCastShadow(bool cast) { if (cast) Flags |= 0x08u; else Flags &= static_cast<uint8_t>(~0x08u); }

		WE_SCHEMA_BODY(World, AreaLightComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("Physically-based 3D Area Light (Rectangle softbox, Disk, or Tube) with energy-normalized representative-point GGX specular and solid-angle diffuse."))
			WE_FIELD(Color, Vec3, Group("Light"), Color(),
				Doc("Linear emissive color of the area light surface."));
			WE_FIELD(Intensity, Float, Group("Light"), Range(0.0f, 100.0f), Default(4.0f),
				Doc("Luminous radiance intensity multiplier."));
			WE_FIELD(Width, Float, Group("Geometry"), Range(0.05f, 100.0f), Default(3.0f),
				Doc("Panel width (Rectangle), diameter (Disk), or length (Tube) in meters."));
			WE_FIELD(Height, Float, Group("Geometry"), Range(0.05f, 100.0f), Default(1.5f),
				Doc("Panel height (Rectangle) or radius (Tube) in meters."));
			WE_FIELD(Range, Float, Group("Light"), Range(0.1f, 500.0f), Default(20.0f),
				Doc("Maximum illumination distance in meters."));
			WE_FIELD(SpecularScale, Float, Group("Light"), Range(0.0f, 4.0f), Default(1.0f),
				Doc("Specular highlight radiance scale on glossy and metallic surfaces."));
			WE_FIELD(Softness, Float, Group("Light"), Range(0.0f, 1.0f), Default(0.5f),
				Doc("Emitter angular falloff softness [0=crisp barn-door, 1=broad softbox]."));
			WE_FIELD(Shape, UInt8, Group("Geometry"), Default(0),
				Doc("Emitter shape: 0=Rectangle, 1=Disk, 2=Tube."));
			WE_FIELD(Flags, UInt8, Group("Light"), Default(5),
				Doc("Bitmask flags: 1=Enabled, 2=TwoSided, 4=ShowGizmo, 8=CastShadow."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(AreaLightComponent) == 48, "AreaLightComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<AreaLightComponent>, "AreaLightComponent must be trivially copyable");
	static_assert(offsetof(AreaLightComponent, Color) == 0, "Color offset mismatch");
	static_assert(offsetof(AreaLightComponent, Intensity) == 12, "Intensity offset mismatch");
	static_assert(offsetof(AreaLightComponent, Width) == 16, "Width offset mismatch");
	static_assert(offsetof(AreaLightComponent, Height) == 20, "Height offset mismatch");
	static_assert(offsetof(AreaLightComponent, Range) == 24, "Range offset mismatch");
	static_assert(offsetof(AreaLightComponent, SpecularScale) == 28, "SpecularScale offset mismatch");
	static_assert(offsetof(AreaLightComponent, Softness) == 32, "Softness offset mismatch");
	static_assert(offsetof(AreaLightComponent, Shape) == 36, "Shape offset mismatch");
	static_assert(offsetof(AreaLightComponent, Flags) == 37, "Flags offset mismatch");

	struct VolumetricFogComponent
	{
		glm::vec3 ScatteringColor { 0.90f, 0.93f, 0.98f }; // 12B (offset 0: Aerosol in-scattering tint)
		float Density { 0.016f };                          // 4B  (offset 12: Base volumetric fog density [0..0.5])
		glm::vec3 EmissiveAmbient { 0.07f, 0.09f, 0.14f }; // 12B (offset 16: Ambient sky in-scattering inside fog)
		float HeightFalloff { 0.14f };                     // 4B  (offset 28: Exponential height density decay [0..2])
		float BaseHeight { 0.0f };                         // 4B  (offset 32: Ground elevation reference in meters)
		float Anisotropy { 0.70f };                        // 4B  (offset 36: Henyey-Greenstein forward scatter g [-0.8..0.95])
		float SunShaftIntensity { 1.40f };                 // 4B  (offset 40: Directional volumetric sun god-ray multiplier [0..8])
		float LocalLightScattering { 1.15f };              // 4B  (offset 44: Volumetric SpotLight cone scattering multiplier [0..4])
		float StartDistance { 1.2f };                      // 4B  (offset 48: Near distance before fog accumulation starts in meters)
		float MaxDistance { 110.0f };                      // 4B  (offset 52: Maximum volumetric raymarch distance in meters)
		float ExtinctionScale { 1.0f };                    // 4B  (offset 56: Beer-Lambert transmittance optical depth multiplier)
		uint8_t RaySteps { 32 };                           // 1B  (offset 60: Raymarch sample steps per pixel [12..64])
		uint8_t Flags { 15 };                              // 1B  (offset 61: bit0=Enabled, bit1=SunGodRays, bit2=LocalLightShafts, bit3=HeightFog)
		uint8_t Reserved[2] { 0, 0 };                      // 2B  (offset 62..63: alignment padding to 64B)

		VolumetricFogComponent() = default;

		bool IsEnabled() const { return (Flags & 0x01u) != 0u; }
		void SetEnabled(bool enabled) { if (enabled) Flags |= 0x01u; else Flags &= static_cast<uint8_t>(~0x01u); }
		bool IsSunGodRaysEnabled() const { return (Flags & 0x02u) != 0u; }
		void SetSunGodRaysEnabled(bool enabled) { if (enabled) Flags |= 0x02u; else Flags &= static_cast<uint8_t>(~0x02u); }
		bool IsLocalLightShaftsEnabled() const { return (Flags & 0x04u) != 0u; }
		void SetLocalLightShaftsEnabled(bool enabled) { if (enabled) Flags |= 0x04u; else Flags &= static_cast<uint8_t>(~0x04u); }
		bool IsHeightFogEnabled() const { return (Flags & 0x08u) != 0u; }
		void SetHeightFogEnabled(bool enabled) { if (enabled) Flags |= 0x08u; else Flags &= static_cast<uint8_t>(~0x08u); }

		WE_SCHEMA_BODY(World, VolumetricFogComponent, Component)
			WE_SCHEMA_META(Category("Lighting"),
				Doc("Physically-based raymarched volumetric fog with Henyey-Greenstein scattering, CSM sun god rays, and spotlight volumetric cones."))
			WE_FIELD(ScatteringColor, Vec3, Group("Atmosphere"), Color(),
				Doc("In-scattering aerosol color tint for volumetric fog and light shafts."));
			WE_FIELD(Density, Float, Group("Atmosphere"), Range(0.0f, 0.5f), Default(0.016f),
				Doc("Base volumetric fog extinction density."));
			WE_FIELD(EmissiveAmbient, Vec3, Group("Atmosphere"), Color(),
				Doc("Ambient sky in-scattering radiance inside shadowed fog volumes."));
			WE_FIELD(HeightFalloff, Float, Group("Atmosphere"), Range(0.0f, 2.0f), Default(0.14f),
				Doc("Exponential vertical density falloff rate above BaseHeight."));
			WE_FIELD(BaseHeight, Float, Group("Atmosphere"), Default(0.0f),
				Doc("Reference ground elevation in meters where fog reaches base density."));
			WE_FIELD(Anisotropy, Float, Group("Scattering"), Default(0.70f),
				Doc("Henyey-Greenstein phase function anisotropy g [-0.8..0.95] controlling forward god-ray glow."));
			WE_FIELD(SunShaftIntensity, Float, Group("Scattering"), Range(0.0f, 8.0f), Default(1.40f),
				Doc("Directional sunlight volumetric god-ray intensity sampled against CSM shadows."));
			WE_FIELD(LocalLightScattering, Float, Group("Scattering"), Range(0.0f, 4.0f), Default(1.15f),
				Doc("Volumetric scattering intensity for spotlight cones and local shadows."));
			WE_FIELD(StartDistance, Float, Group("Range"), Range(0.0f, 100.0f), Default(1.2f),
				Doc("Camera distance in meters before volumetric fog begins accumulating."));
			WE_FIELD(MaxDistance, Float, Group("Range"), Range(5.0f, 500.0f), Default(110.0f),
				Doc("Maximum volumetric raymarch distance in meters."));
			WE_FIELD(ExtinctionScale, Float, Group("Atmosphere"), Range(0.0f, 4.0f), Default(1.0f),
				Doc("Beer-Lambert optical depth transmittance multiplier."));
			WE_FIELD(RaySteps, UInt8, Group("Quality"), Default(32),
				Doc("Number of volumetric raymarch steps per pixel [12..64]."));
			WE_FIELD(Flags, UInt8, Group("Quality"), Default(15),
				Doc("Bitmask flags: 1=Enabled, 2=SunGodRays, 4=LocalLightShafts, 8=HeightFog."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(VolumetricFogComponent) == 64, "VolumetricFogComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<VolumetricFogComponent>, "VolumetricFogComponent must be trivially copyable");
	static_assert(offsetof(VolumetricFogComponent, ScatteringColor) == 0, "ScatteringColor offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, Density) == 12, "Density offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, EmissiveAmbient) == 16, "EmissiveAmbient offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, HeightFalloff) == 28, "HeightFalloff offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, BaseHeight) == 32, "BaseHeight offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, Anisotropy) == 36, "Anisotropy offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, SunShaftIntensity) == 40, "SunShaftIntensity offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, LocalLightScattering) == 44, "LocalLightScattering offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, StartDistance) == 48, "StartDistance offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, MaxDistance) == 52, "MaxDistance offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, ExtinctionScale) == 56, "ExtinctionScale offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, RaySteps) == 60, "RaySteps offset mismatch");
	static_assert(offsetof(VolumetricFogComponent, Flags) == 61, "Flags offset mismatch");

	struct BuoyancyComponent
	{
		glm::vec3 FlowVelocity { 0.0f, 0.0f, 0.0f }; // 12B (offset 0: Water current flow velocity in m/s)
		float FluidDensity { 1000.0f };              // 4B  (offset 12: Fluid density in kg/m^3, water = 1000)
		float BuoyancyScale { 1.2f };                // 4B  (offset 16: Archimedes displaced volume buoyancy multiplier)
		float LinearDrag { 3.0f };                   // 4B  (offset 20: Hydrodynamic linear drag coefficient in water)
		float AngularDrag { 1.5f };                  // 4B  (offset 24: Hydrodynamic angular drag coefficient in water)
		float WaterLevelY { 0.0f };                  // 4B  (offset 28: Fallback water surface elevation Y in meters)

		BuoyancyComponent() = default;

		WE_SCHEMA_BODY(World, BuoyancyComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("3D Archimedes submerged volume buoyancy and hydrodynamic drag interacting with WaterBody Gerstner waves or local water level."))
			WE_FIELD(FlowVelocity, Vec3, Group("Hydrodynamics"),
				Doc("Ambient water current velocity vector (m/s) pushing submerged rigid bodies."));
			WE_FIELD(FluidDensity, Float, Group("Fluid"), Range(10.0f, 10000.0f), Default(1000.0f),
				Doc("Fluid density in kg/m^3 (fresh water = 1000, sea water = 1025, mud = 1500)."));
			WE_FIELD(BuoyancyScale, Float, Group("Fluid"), Range(0.0f, 10.0f), Default(1.2f),
				Doc("Archimedes buoyancy ratio (>1 floats above surface, <1 sinks)."));
			WE_FIELD(LinearDrag, Float, Group("Hydrodynamics"), Range(0.0f, 50.0f), Default(3.0f),
				Doc("Hydrodynamic linear velocity damping applied while submerged."));
			WE_FIELD(AngularDrag, Float, Group("Hydrodynamics"), Range(0.0f, 50.0f), Default(1.5f),
				Doc("Hydrodynamic angular velocity damping applied while submerged."));
			WE_FIELD(WaterLevelY, Float, Group("Fluid"), Default(0.0f),
				Doc("Reference water plane elevation Y (m) used when no WaterBodyComponent volume encloses the entity."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(BuoyancyComponent) == 32, "BuoyancyComponent must be exactly 32 bytes");
	static_assert(std::is_trivially_copyable_v<BuoyancyComponent>, "BuoyancyComponent must be trivially copyable");
	static_assert(offsetof(BuoyancyComponent, FlowVelocity) == 0, "FlowVelocity offset mismatch");
	static_assert(offsetof(BuoyancyComponent, FluidDensity) == 12, "FluidDensity offset mismatch");
	static_assert(offsetof(BuoyancyComponent, BuoyancyScale) == 16, "BuoyancyScale offset mismatch");
	static_assert(offsetof(BuoyancyComponent, LinearDrag) == 20, "LinearDrag offset mismatch");
	static_assert(offsetof(BuoyancyComponent, AngularDrag) == 24, "AngularDrag offset mismatch");
	static_assert(offsetof(BuoyancyComponent, WaterLevelY) == 28, "WaterLevelY offset mismatch");

	struct VehicleComponent
	{
		float Wheelbase { 2.6f };             // 4B (offset 0: Front-to-rear axle distance in meters)
		float TrackWidth { 1.6f };            // 4B (offset 4: Left-to-right wheel track width in meters)
		float WheelRadius { 0.35f };          // 4B (offset 8: Wheel tire radius in meters)
		float SuspensionRestLength { 0.45f }; // 4B (offset 12: Uncompressed suspension strut travel length in meters)
		float SuspensionFrequency { 2.0f };   // 4B (offset 16: Spring natural oscillation frequency in Hz)
		float SuspensionDamping { 0.7f };     // 4B (offset 20: Spring damping ratio zeta, 1.0 = critical damping)
		float MaxEngineTorque { 450.0f };     // 4B (offset 24: Peak engine drive torque in N*m)
		float MaxBrakeTorque { 1200.0f };     // 4B (offset 28: Peak wheel braking torque in N*m)
		float MaxSteerAngleDeg { 35.0f };     // 4B (offset 32: Maximum front wheel Ackermann steering angle in degrees)
		float TireLateralGrip { 2.2f };       // 4B (offset 36: Lateral cornering friction multiplier)
		float TireLongitudinalGrip { 1.8f };  // 4B (offset 40: Longitudinal traction multiplier)
		float ThrottleInput { 0.0f };         // 4B (offset 44: Driver throttle command [-1..1])
		float SteerInput { 0.0f };            // 4B (offset 48: Driver steering command [-1..1])
		float BrakeInput { 0.0f };            // 4B (offset 52: Driver brake command [0..1])
		float CurrentSpeedKmh { 0.0f };       // 4B (offset 56: Telemetry forward speed in km/h)
		uint8_t GroundedWheels { 0 };         // 1B (offset 60: Telemetry count of grounded wheels [0..4])
		uint8_t DriveMode { 0 };              // 1B (offset 61: 0=AWD, 1=RWD, 2=FWD)
		uint8_t Enabled { 1 };                // 1B (offset 62: Vehicle simulation active flag)
		uint8_t Reserved { 0 };               // 1B (offset 63: Alignment padding to 64B)

		VehicleComponent() = default;

		WE_SCHEMA_BODY(World, VehicleComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("4-wheel vehicle dynamics with second-order spring-damper suspension, Ackermann steering, engine torque, and tire friction."))
			WE_FIELD(Wheelbase, Float, Group("Chassis"), Range(0.5f, 20.0f), Default(2.6f),
				Doc("Longitudinal distance between front and rear axles in meters."));
			WE_FIELD(TrackWidth, Float, Group("Chassis"), Range(0.5f, 10.0f), Default(1.6f),
				Doc("Lateral distance between left and right wheels in meters."));
			WE_FIELD(WheelRadius, Float, Group("Chassis"), Range(0.1f, 3.0f), Default(0.35f),
				Doc("Wheel radius in meters."));
			WE_FIELD(SuspensionRestLength, Float, Group("Suspension"), Range(0.05f, 2.0f), Default(0.45f),
				Doc("Uncompressed suspension strut length in meters."));
			WE_FIELD(SuspensionFrequency, Float, Group("Suspension"), Range(0.5f, 10.0f), Default(2.0f),
				Doc("Suspension spring natural frequency in Hz (higher = stiffer spring)."));
			WE_FIELD(SuspensionDamping, Float, Group("Suspension"), Range(0.1f, 2.0f), Default(0.7f),
				Doc("Suspension damping ratio (1.0 = critically damped without overshoot)."));
			WE_FIELD(MaxEngineTorque, Float, Group("Powertrain"), Range(0.0f, 10000.0f), Default(450.0f),
				Doc("Maximum engine drive torque in N*m."));
			WE_FIELD(MaxBrakeTorque, Float, Group("Powertrain"), Range(0.0f, 20000.0f), Default(1200.0f),
				Doc("Maximum braking torque in N*m."));
			WE_FIELD(MaxSteerAngleDeg, Float, Group("Steering"), Range(5.0f, 60.0f), Default(35.0f),
				Doc("Maximum front wheel steering angle in degrees."));
			WE_FIELD(TireLateralGrip, Float, Group("Tires"), Range(0.1f, 10.0f), Default(2.2f),
				Doc("Lateral tire cornering grip coefficient."));
			WE_FIELD(TireLongitudinalGrip, Float, Group("Tires"), Range(0.1f, 10.0f), Default(1.8f),
				Doc("Longitudinal tire acceleration and braking grip coefficient."));
			WE_FIELD(ThrottleInput, Float, Group("Controls"), Default(0.0f),
				Doc("Normalized throttle input [-1..1] (positive = forward, negative = reverse)."));
			WE_FIELD(SteerInput, Float, Group("Controls"), Default(0.0f),
				Doc("Normalized steering input [-1..1] (negative = left, positive = right)."));
			WE_FIELD(BrakeInput, Float, Group("Controls"), Range(0.0f, 1.0f), Default(0.0f),
				Doc("Normalized brake input [0..1]."));
			WE_FIELD(CurrentSpeedKmh, Float, Group("Telemetry"), ReadOnly(), Default(0.0f),
				Doc("Current vehicle chassis speed in km/h."));
			WE_FIELD(GroundedWheels, UInt8, Group("Telemetry"), ReadOnly(), Default(0),
				Doc("Number of wheels currently in contact with the ground [0..4]."));
			WE_FIELD(DriveMode, UInt8, Group("Powertrain"), Default(0),
				Doc("Drivetrain layout: 0 = AWD (All-Wheel Drive), 1 = RWD (Rear-Wheel Drive), 2 = FWD (Front-Wheel Drive)."));
			WE_FIELD(Enabled, UInt8, Group("Controls"), Default(1),
				Doc("Enable 4-wheel suspension and powertrain physics step."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(VehicleComponent) == 64, "VehicleComponent must be exactly 64 bytes");
	static_assert(std::is_trivially_copyable_v<VehicleComponent>, "VehicleComponent must be trivially copyable");
	static_assert(offsetof(VehicleComponent, Wheelbase) == 0, "Wheelbase offset mismatch");
	static_assert(offsetof(VehicleComponent, TrackWidth) == 4, "TrackWidth offset mismatch");
	static_assert(offsetof(VehicleComponent, WheelRadius) == 8, "WheelRadius offset mismatch");
	static_assert(offsetof(VehicleComponent, SuspensionRestLength) == 12, "SuspensionRestLength offset mismatch");
	static_assert(offsetof(VehicleComponent, SuspensionFrequency) == 16, "SuspensionFrequency offset mismatch");
	static_assert(offsetof(VehicleComponent, SuspensionDamping) == 20, "SuspensionDamping offset mismatch");
	static_assert(offsetof(VehicleComponent, MaxEngineTorque) == 24, "MaxEngineTorque offset mismatch");
	static_assert(offsetof(VehicleComponent, MaxBrakeTorque) == 28, "MaxBrakeTorque offset mismatch");
	static_assert(offsetof(VehicleComponent, MaxSteerAngleDeg) == 32, "MaxSteerAngleDeg offset mismatch");
	static_assert(offsetof(VehicleComponent, TireLateralGrip) == 36, "TireLateralGrip offset mismatch");
	static_assert(offsetof(VehicleComponent, TireLongitudinalGrip) == 40, "TireLongitudinalGrip offset mismatch");
	static_assert(offsetof(VehicleComponent, ThrottleInput) == 44, "ThrottleInput offset mismatch");
	static_assert(offsetof(VehicleComponent, SteerInput) == 48, "SteerInput offset mismatch");
	static_assert(offsetof(VehicleComponent, BrakeInput) == 52, "BrakeInput offset mismatch");
	static_assert(offsetof(VehicleComponent, CurrentSpeedKmh) == 56, "CurrentSpeedKmh offset mismatch");
	static_assert(offsetof(VehicleComponent, GroundedWheels) == 60, "GroundedWheels offset mismatch");
	static_assert(offsetof(VehicleComponent, DriveMode) == 61, "DriveMode offset mismatch");
	static_assert(offsetof(VehicleComponent, Enabled) == 62, "Enabled offset mismatch");

	struct RagdollComponent
	{
		glm::vec3 PelvisImpulse { 0.0f, 0.0f, 0.0f }; // 12B (offset 0: World impulse applied to pelvis)
		float TotalMass { 75.0f };                    // 4B  (offset 12: Total articulated ragdoll mass in kg)
		float Height { 1.75f };                       // 4B  (offset 16: Articulated skeleton height in meters)
		float ShoulderWidth { 0.45f };                // 4B  (offset 20: Bi-deltoid shoulder span in meters)
		float SwingLimitDeg { 45.0f };                // 4B  (offset 24: SwingTwist cone limit angle in degrees)
		float TwistLimitDeg { 30.0f };                // 4B  (offset 28: SwingTwist twist limit angle in degrees)
		float PoseStiffness { 0.0f };                 // 4B  (offset 32: Physical animation PD motor stiffness)
		float JointDamping { 2.5f };                  // 4B  (offset 36: Limb angular damping coefficient)
		float CurrentMaxSeparation { 0.0f };          // 4B  (offset 40: Telemetry max joint anchor separation in meters)
		uint8_t Preset { 0 };                         // 1B  (offset 44: 0=Humanoid10Bone, 1=Quadruped, 2=ArticulatedChain)
		uint8_t State { 1 };                          // 1B  (offset 45: 0=Kinematic, 1=DynamicRagdoll, 2=PoweredRagdoll)
		uint8_t SelfCollision { 0 };                  // 1B  (offset 46: Allow collision between non-adjacent limbs)
		uint8_t ActiveBoneCount { 0 };                // 1B  (offset 47: Telemetry count of active Jolt limb bodies)

		RagdollComponent() = default;

		WE_SCHEMA_BODY(World, RagdollComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Articulated multi-bone physical ragdoll using Jolt SwingTwist and Hinge constraints with PD physical animation pose drive."))
			WE_FIELD(PelvisImpulse, Vec3, Group("Activation"),
				Doc("Initial or pending impulse vector (N*s) applied to the ragdoll pelvis."));
			WE_FIELD(TotalMass, Float, Group("Anatomy"), Range(5.0f, 500.0f), Default(75.0f),
				Doc("Total ragdoll body mass in kilograms distributed across articulated limbs."));
			WE_FIELD(Height, Float, Group("Anatomy"), Range(0.4f, 5.0f), Default(1.75f),
				Doc("Total ragdoll stature height in meters."));
			WE_FIELD(ShoulderWidth, Float, Group("Anatomy"), Range(0.15f, 2.0f), Default(0.45f),
				Doc("Shoulder span width in meters."));
			WE_FIELD(SwingLimitDeg, Float, Group("Limits"), Range(5.0f, 120.0f), Default(45.0f),
				Doc("Anatomical SwingTwist cone limit half-angle in degrees."));
			WE_FIELD(TwistLimitDeg, Float, Group("Limits"), Range(5.0f, 90.0f), Default(30.0f),
				Doc("Anatomical SwingTwist twist limit half-angle in degrees."));
			WE_FIELD(PoseStiffness, Float, Group("Motor"), Range(0.0f, 1000.0f), Default(0.0f),
				Doc("Physical animation PD motor stiffness driving limbs toward upright target pose (0 = limp ragdoll)."));
			WE_FIELD(JointDamping, Float, Group("Motor"), Range(0.0f, 50.0f), Default(2.5f),
				Doc("Angular velocity damping across articulated ragdoll limbs."));
			WE_FIELD(CurrentMaxSeparation, Float, Group("Telemetry"), ReadOnly(), Default(0.0f),
				Doc("Maximum joint anchor separation error in meters across all ragdoll constraints."));
			WE_FIELD(Preset, UInt8, Group("Anatomy"), Default(0),
				Doc("Skeleton preset: 0 = Humanoid (10 bones), 1 = Quadruped (8 bones), 2 = Pendulum Chain (5 bones)."));
			WE_FIELD(State, UInt8, Group("Activation"), Default(1),
				Doc("Ragdoll state: 0 = Kinematic/Inactive, 1 = Dynamic Ragdoll, 2 = Powered Active Ragdoll."));
			WE_FIELD(SelfCollision, UInt8, Group("Limits"), Default(0),
				Doc("Enable collision between non-adjacent ragdoll limbs."));
			WE_FIELD(ActiveBoneCount, UInt8, Group("Telemetry"), ReadOnly(), Default(0),
				Doc("Number of articulated Jolt rigid bodies currently active for this ragdoll."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(RagdollComponent) == 48, "RagdollComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<RagdollComponent>, "RagdollComponent must be trivially copyable");
	static_assert(offsetof(RagdollComponent, PelvisImpulse) == 0, "PelvisImpulse offset mismatch");
	static_assert(offsetof(RagdollComponent, TotalMass) == 12, "TotalMass offset mismatch");
	static_assert(offsetof(RagdollComponent, Height) == 16, "Height offset mismatch");
	static_assert(offsetof(RagdollComponent, ShoulderWidth) == 20, "ShoulderWidth offset mismatch");
	static_assert(offsetof(RagdollComponent, SwingLimitDeg) == 24, "SwingLimitDeg offset mismatch");
	static_assert(offsetof(RagdollComponent, TwistLimitDeg) == 28, "TwistLimitDeg offset mismatch");
	static_assert(offsetof(RagdollComponent, PoseStiffness) == 32, "PoseStiffness offset mismatch");
	static_assert(offsetof(RagdollComponent, JointDamping) == 36, "JointDamping offset mismatch");
	static_assert(offsetof(RagdollComponent, CurrentMaxSeparation) == 40, "CurrentMaxSeparation offset mismatch");
	static_assert(offsetof(RagdollComponent, Preset) == 44, "Preset offset mismatch");
	static_assert(offsetof(RagdollComponent, State) == 45, "State offset mismatch");
	static_assert(offsetof(RagdollComponent, SelfCollision) == 46, "SelfCollision offset mismatch");
	static_assert(offsetof(RagdollComponent, ActiveBoneCount) == 47, "ActiveBoneCount offset mismatch");

	struct SoftBodyComponent
	{
		glm::vec3 WindForce { 0.0f, 0.0f, 0.0f }; // 12B (offset 0: External aerodynamic wind force in N)
		float Pressure { 2500.0f };               // 4B  (offset 12: Internal volume pressure coefficient in Pa)
		float EdgeCompliance { 0.0001f };         // 4B  (offset 16: XPBD edge distance compliance)
		float BendCompliance { 0.001f };          // 4B  (offset 20: XPBD shear/bend compliance)
		float VertexMass { 0.25f };               // 4B  (offset 24: Mass per XPBD vertex in kg)
		float LinearDamping { 0.1f };             // 4B  (offset 28: Velocity damping)
		float Restitution { 0.3f };               // 4B  (offset 32: Collision bounce restitution)
		float Friction { 0.5f };                  // 4B  (offset 36: Collision surface friction)
		float CurrentVolumeRatio { 1.0f };        // 4B  (offset 40: Telemetry deformed volume / initial rest volume)
		uint8_t ShapePreset { 0 };                // 1B  (offset 44: 0=PressurizedSphere, 1=SoftCubeLattice, 2=ClothPatch)
		uint8_t GridResolution { 5 };             // 1B  (offset 45: Subdivision resolution [3..12])
		uint8_t SolverIterations { 5 };           // 1B  (offset 46: XPBD constraint solver iterations per step [1..20])
		uint8_t PinTopCorners { 0 };              // 1B  (offset 47: Pin top vertices in world space)

		SoftBodyComponent() = default;

		WE_SCHEMA_BODY(World, SoftBodyComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Jolt XPBD deformable 3D soft body and physical cloth lattice with internal gas pressure, edge/bend compliance, and rigid body collision."))
			WE_FIELD(WindForce, Vec3, Group("Forces"),
				Doc("External aerodynamic wind force vector (N) acting on soft body faces."));
			WE_FIELD(Pressure, Float, Group("XPBD"), Range(0.0f, 50000.0f), Default(2500.0f),
				Doc("Internal gas pressure coefficient (0 = unpressurized cloth/lattice, >0 = inflated deformable ball)."));
			WE_FIELD(EdgeCompliance, Float, Group("XPBD"), Range(0.0f, 1.0f), Default(0.0001f),
				Doc("XPBD edge stretch compliance (0 = inextensible, higher = softer elastic stretch)."));
			WE_FIELD(BendCompliance, Float, Group("XPBD"), Range(0.0f, 1.0f), Default(0.001f),
				Doc("XPBD shear and bending compliance."));
			WE_FIELD(VertexMass, Float, Group("Mass"), Range(0.01f, 50.0f), Default(0.25f),
				Doc("Mass per deformable vertex particle in kilograms."));
			WE_FIELD(LinearDamping, Float, Group("Mass"), Range(0.0f, 10.0f), Default(0.1f),
				Doc("Linear velocity damping per second."));
			WE_FIELD(Restitution, Float, Group("Surface"), Range(0.0f, 1.0f), Default(0.3f),
				Doc("Collision restitution against rigid bodies and terrain."));
			WE_FIELD(Friction, Float, Group("Surface"), Range(0.0f, 1.0f), Default(0.5f),
				Doc("Collision friction against rigid bodies and terrain."));
			WE_FIELD(CurrentVolumeRatio, Float, Group("Telemetry"), ReadOnly(), Default(1.0f),
				Doc("Ratio of current deformed volume to initial rest volume."));
			WE_FIELD(ShapePreset, UInt8, Group("Topology"), Default(0),
				Doc("Topology preset: 0 = Pressurized Sphere, 1 = Deformable Cube, 2 = Cloth Patch."));
			WE_FIELD(GridResolution, UInt8, Group("Topology"), Default(5),
				Doc("Subdivision resolution of the soft body lattice [3..12]."));
			WE_FIELD(SolverIterations, UInt8, Group("XPBD"), Default(5),
				Doc("Number of XPBD constraint solver sub-iterations per step [1..20]."));
			WE_FIELD(PinTopCorners, UInt8, Group("Topology"), Default(0),
				Doc("Pin top corner vertices as static world anchors (useful for hanging cloth or punching bag)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(SoftBodyComponent) == 48, "SoftBodyComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<SoftBodyComponent>, "SoftBodyComponent must be trivially copyable");
	static_assert(offsetof(SoftBodyComponent, WindForce) == 0, "WindForce offset mismatch");
	static_assert(offsetof(SoftBodyComponent, Pressure) == 12, "Pressure offset mismatch");
	static_assert(offsetof(SoftBodyComponent, EdgeCompliance) == 16, "EdgeCompliance offset mismatch");
	static_assert(offsetof(SoftBodyComponent, BendCompliance) == 20, "BendCompliance offset mismatch");
	static_assert(offsetof(SoftBodyComponent, VertexMass) == 24, "VertexMass offset mismatch");
	static_assert(offsetof(SoftBodyComponent, LinearDamping) == 28, "LinearDamping offset mismatch");
	static_assert(offsetof(SoftBodyComponent, Restitution) == 32, "Restitution offset mismatch");
	static_assert(offsetof(SoftBodyComponent, Friction) == 36, "Friction offset mismatch");
	static_assert(offsetof(SoftBodyComponent, CurrentVolumeRatio) == 40, "CurrentVolumeRatio offset mismatch");
	static_assert(offsetof(SoftBodyComponent, ShapePreset) == 44, "ShapePreset offset mismatch");
	static_assert(offsetof(SoftBodyComponent, GridResolution) == 45, "GridResolution offset mismatch");
	static_assert(offsetof(SoftBodyComponent, SolverIterations) == 46, "SolverIterations offset mismatch");
	static_assert(offsetof(SoftBodyComponent, PinTopCorners) == 47, "PinTopCorners offset mismatch");

	struct DestructibleComponent
	{
		glm::vec3 LastImpactNormal { 0.0f, 1.0f, 0.0f }; // 12B (offset 0: World normal of fracturing impact)
		float DamageThreshold { 25.0f };                 // 4B  (offset 12: Impact impulse threshold to trigger fracture)
		float AccumulatedDamage { 0.0f };                // 4B  (offset 16: Current accumulated impact damage)
		float ExplosionImpulse { 6.0f };                 // 4B  (offset 20: Outward radial impulse applied to debris chunks)
		float DebrisLifetime { 10.0f };                  // 4B  (offset 24: Lifetime of spawned debris entities in seconds)
		float ChunkMassScale { 1.0f };                   // 4B  (offset 28: Mass conservation scale across chunks)
		float InheritVelocityScale { 0.85f };            // 4B  (offset 32: Fraction of parent velocity inherited by chunks)
		float FractureRadius { 1.5f };                   // 4B  (offset 36: Spatial spread radius of Voronoi fracture cells)
		uint32_t FractureSeed { 1337u };                 // 4B  (offset 40: Deterministic Voronoi cell generator seed)
		uint8_t ChunkCount { 8 };                        // 1B  (offset 44: Number of convex debris chunks to spawn [4..32])
		uint8_t IsFractured { 0 };                       // 1B  (offset 45: Runtime state 0=Intact, 1=Fractured)
		uint8_t TriggerOnImpact { 1 };                   // 1B  (offset 46: Automatically fracture when collision exceeds threshold)
		uint8_t SpawnedDebrisCount { 0 };                // 1B  (offset 47: Telemetry count of spawned debris entities)

		DestructibleComponent() = default;

		WE_SCHEMA_BODY(World, DestructibleComponent, Component)
			WE_SCHEMA_META(Category("Physics/3D"),
				Doc("Real-time Voronoi/convex rigid body destruction system that fractures into momentum-conserving 3D debris chunks upon high-impulse impact."))
			WE_FIELD(LastImpactNormal, Vec3, Group("Telemetry"), ReadOnly(),
				Doc("World-space normal of the most recent fracturing collision or blast."));
			WE_FIELD(DamageThreshold, Float, Group("Fracture"), Range(0.1f, 10000.0f), Default(25.0f),
				Doc("Collision impulse or damage threshold required to shatter this body."));
			WE_FIELD(AccumulatedDamage, Float, Group("Fracture"), Range(0.0f, 100000.0f), Default(0.0f),
				Doc("Current accumulated structural damage."));
			WE_FIELD(ExplosionImpulse, Float, Group("Debris"), Range(0.0f, 500.0f), Default(6.0f),
				Doc("Outward radial blast speed/impulse imparted to debris chunks upon fracture."));
			WE_FIELD(DebrisLifetime, Float, Group("Debris"), Range(0.0f, 300.0f), Default(10.0f),
				Doc("Lifetime in seconds before spawned debris chunks despawn (0 = permanent)."));
			WE_FIELD(ChunkMassScale, Float, Group("Debris"), Range(0.1f, 10.0f), Default(1.0f),
				Doc("Multiplier applied to each debris chunk's conserved share of parent mass."));
			WE_FIELD(InheritVelocityScale, Float, Group("Debris"), Range(0.0f, 2.0f), Default(0.85f),
				Doc("Fraction of parent linear velocity inherited by spawned debris chunks."));
			WE_FIELD(FractureRadius, Float, Group("Fracture"), Range(0.1f, 50.0f), Default(1.5f),
				Doc("Characteristic radius of the Voronoi fracture pattern in meters."));
			WE_FIELD(FractureSeed, UInt32, Group("Fracture"), Default(1337),
				Doc("Deterministic random seed for Voronoi sub-chunk generation."));
			WE_FIELD(ChunkCount, UInt8, Group("Fracture"), Default(8),
				Doc("Number of 3D convex debris sub-entities spawned on fracture [4..32]."));
			WE_FIELD(IsFractured, UInt8, Group("Telemetry"), ReadOnly(), Default(0),
				Doc("Whether this body has already fractured into debris (0 = Intact, 1 = Shattered)."));
			WE_FIELD(TriggerOnImpact, UInt8, Group("Fracture"), Default(1),
				Doc("Automatically trigger fracture when physical contact impulse exceeds DamageThreshold."));
			WE_FIELD(SpawnedDebrisCount, UInt8, Group("Telemetry"), ReadOnly(), Default(0),
				Doc("Number of live debris entities spawned by the last fracture event."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(DestructibleComponent) == 48, "DestructibleComponent must be exactly 48 bytes");
	static_assert(std::is_trivially_copyable_v<DestructibleComponent>, "DestructibleComponent must be trivially copyable");
	static_assert(offsetof(DestructibleComponent, LastImpactNormal) == 0, "LastImpactNormal offset mismatch");
	static_assert(offsetof(DestructibleComponent, DamageThreshold) == 12, "DamageThreshold offset mismatch");
	static_assert(offsetof(DestructibleComponent, AccumulatedDamage) == 16, "AccumulatedDamage offset mismatch");
	static_assert(offsetof(DestructibleComponent, ExplosionImpulse) == 20, "ExplosionImpulse offset mismatch");
	static_assert(offsetof(DestructibleComponent, DebrisLifetime) == 24, "DebrisLifetime offset mismatch");
	static_assert(offsetof(DestructibleComponent, ChunkMassScale) == 28, "ChunkMassScale offset mismatch");
	static_assert(offsetof(DestructibleComponent, InheritVelocityScale) == 32, "InheritVelocityScale offset mismatch");
	static_assert(offsetof(DestructibleComponent, FractureRadius) == 36, "FractureRadius offset mismatch");
	static_assert(offsetof(DestructibleComponent, FractureSeed) == 40, "FractureSeed offset mismatch");
	static_assert(offsetof(DestructibleComponent, ChunkCount) == 44, "ChunkCount offset mismatch");
	static_assert(offsetof(DestructibleComponent, IsFractured) == 45, "IsFractured offset mismatch");
	static_assert(offsetof(DestructibleComponent, TriggerOnImpact) == 46, "TriggerOnImpact offset mismatch");
	static_assert(offsetof(DestructibleComponent, SpawnedDebrisCount) == 47, "SpawnedDebrisCount offset mismatch");
}


