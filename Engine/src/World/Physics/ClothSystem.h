#pragma once
#include "World/Asset/ClothAsset.h"
#include "World/Animation/CharacterCloth.h"
#include "World/Physics/ClothQuality.h"
#include <entt.hpp>

namespace World
{
	class Scene;
	inline constexpr uint8_t MaxClothDetail = 6;
	struct ClothFrame
	{
		// World-space simulation mesh. Render with identity, including bounds and motion.
		std::vector<glm::vec3> Positions, PrevPositions, Normals;
		std::vector<glm::vec4> Tangents;
		std::vector<glm::vec2> TexCoords;
		std::vector<uint32_t> Indices;
		std::vector<uint8_t> EdgeDamage; // parallel to Indices: 0 original, 1 cut, 2 torn
		std::vector<float> Stress, Contact;
		std::vector<ClothWeights> Weights;
		std::vector<ClothBodyCapsule> Capsules;
		std::string MaterialPath;
		std::string Error;
		uint64_t Revision = 0, TopologyRevision = 0;
		float MaxPenetration = 0.0f, MaxSpeed = 0.0f, SolverMs = 0.0f;
		uint32_t TornEdges = 0, CutSegments = 0;
		float TornLength = 0.0f, Thickness = 0.003f;
		uint32_t LayerContacts = 0;
		uint32_t ActiveFragments = 0, SleepingFragments = 0, ActiveVertices = 0;
		uint32_t ContactConstraints = 0, RecycledFragments = 0;
		float SolveMs = 0.f, CollisionMs = 0.f, TopologyMs = 0.f, PublishMs = 0.f;
		float PerformancePressure = 0.f;
		// Non-blocking renderer feedback, consumed on the next simulation tick.
		mutable float GpuMs = -1.f;
		mutable glm::mat4 ViewProjection {1.f};
		mutable uint32_t ViewHeight = 0;
		std::vector<uint8_t> Resting;
		uint64_t RestRevision = 0;
		bool GripSlipped = false;
		uint8_t Detail = 1;
		uint8_t WeightChannel = 0;
		uint8_t Shape = 0, Preset = 2;
		int32_t TargetSubmesh = -1;
		bool Sleeping = false, WeightPreview = false, ReplacesSource = false;
		ClothQualitySettings Quality;
		float CutMs = 0.f;
		uint32_t EffectiveSubsteps = 0, EffectiveIterations = 0;
		mutable uint32_t QualityReasons = 0;
		mutable uint8_t RenderDetail = 0;
	};
	struct ClothHit
	{
		glm::vec3 Point {0.0f};
		float Distance = 0.0f;
		uint32_t Vertex = UINT32_MAX, Triangle = UINT32_MAX;
	};
	class WLD_API ClothSystem
	{
	public:
		static const ClothFrame* GetFrame(const Scene& scene, entt::entity entity);
		static bool Raycast(const Scene& scene, entt::entity entity, const glm::vec3& origin, const glm::vec3& direction, ClothHit& hit);
		static bool Grab(Scene& scene, entt::entity entity, uint32_t vertex, const glm::vec3& worldTarget);
		static bool Release(Scene& scene, entt::entity entity);
		static uint32_t Cut(Scene& scene, entt::entity entity, const glm::vec3& from, const glm::vec3& to, float radius);
		static uint32_t CutStroke(Scene& scene, entt::entity entity, const std::vector<glm::vec3>& points, float radius);
		// Sweep between the first and last pointer rays, using the intermediate
		// samples for occlusion. Resume follows the last tip as the cloth moves.
		static uint32_t CutSurfaceStroke(Scene& scene, entt::entity entity,
			const std::vector<ClothBladeRay>& rays, float radius, bool resume);
		static void Reset(Scene& scene, entt::entity entity);
		static void SetPaused(Scene& scene, entt::entity entity, bool paused);
		static void SetWeightChannel(Scene& scene, entt::entity entity, uint8_t channel);
		// Editor-only visualization. Neither the component nor the saved asset is modified.
		static void SetWeightPreview(Scene& scene, entt::entity entity, bool enabled);
		static void SingleStep(Scene& scene, entt::entity entity);
		static bool IsPaused(const Scene& scene, entt::entity entity);
		// Gets the editable asset (same vertex ordering as the undeformed mesh). Applying it only affects this instance.
		static bool GetAsset(const Scene& scene, entt::entity entity, Asset::ClothAsset& out);
		static const Asset::ClothAsset* PeekAsset(const Scene& scene, entt::entity entity);
		static bool SetPreviewAsset(Scene& scene, entt::entity entity, const Asset::ClothAsset& asset);
		static void ClearPreviewAsset(Scene& scene, entt::entity entity);
		static void InvalidateAsset(const std::string& path);
		// Mark a private bind-pose document before creating its first cloth.
		// Its entity handles are unrelated to the level's animation caches.
		static void SetAssetPreview(Scene& scene);
		static bool IsAssetPreview(const Scene& scene);
		// Only the private bind-pose scene may override project defaults.
		static void SetPreviewQuality(Scene& scene, const ClothQualitySettings* settings);
		// Display-only overrides for a stopped, isolated asset preview. The
		// renderer may read a recorded frame while the live solver stays frozen.
		// Passing an empty frame resumes the unchanged solver state.
		static bool SetPreviewFrame(Scene& scene, entt::entity owner, std::shared_ptr<const ClothFrame> frame);
		static const ClothFrame* GetSimulationFrame(const Scene& scene, entt::entity owner);
		static void SetPreviewSelection(Scene& scene, entt::entity owner, const std::vector<uint8_t>& mask, uint32_t hover);
		static const std::vector<uint8_t>* GetPreviewSelection(const Scene& scene, entt::entity owner, uint32_t& hover);
		static void FixedUpdate(Scene& scene, float dt);
		static void PrepareFrame(Scene& scene, float dt);
		static void Clear(Scene& scene);
	};
}
