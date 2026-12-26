#pragma once
#include "World/Core/Export.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace World
{
	namespace ClothDetail
	{
		struct SceneInputs;
		// Borrowed for one cut. No ownership or scene dependency in the solver.
		struct BladeOccluder
		{
			const std::vector<glm::vec3>& Positions;
			const std::vector<uint32_t>& Indices;
			glm::vec3 Min, Max;
		};
	}

	// A pointer sample in world space. Limit is the distance in metres to
	// the nearest non-target blocker, independent of the direction's length.
	struct ClothBladeRay
	{
		glm::vec3 Origin {0.f}, Direction {0.f};
		float Limit = 1.e30f;
	};
	static_assert(sizeof(ClothBladeRay) == 28 && offsetof(ClothBladeRay, Origin) == 0
		&& offsetof(ClothBladeRay, Direction) == 12 && offsetof(ClothBladeRay, Limit) == 24);

	// Material units are kg/m^2, inverse constraint stiffness, m, s and dimensionless friction.
	struct ClothMaterial
	{
		float Density = 0.24f;
		float WarpCompliance = 1.0e-7f;
		float WeftCompliance = 2.0e-7f;
		float ShearCompliance = 3.0e-5f;
		float BendCompliance = 0.004f;
		float Damping = 1.5f;
		float Friction = 0.45f;
		float Thickness = 0.003f;
		float TearStrain = 0.45f;
		float AirDrag = 1.0f;
	};

	struct ClothWeights
	{
		float Pin = 0.0f;           // 1 = hard kinematic, intermediate values = soft pin
		float MaxDistance = 10.0f;  // relative to the animated target, in m
		float Stiffness = 1.0f;
		float Thickness = 1.0f;
		float Strength = 1.0f;
	};

	struct ClothParticle
	{
		glm::vec3 Rest {0.0f};       // scaled rest position, in m
		glm::vec3 Position {0.0f};   // world-space
		glm::vec3 Previous {0.0f};   // prior fixed tick, for display interpolation
		glm::vec3 Velocity {0.0f};
		glm::vec3 Target {0.0f};
		glm::vec3 PreviousTarget {0.0f};
		glm::vec3 Wind {0.0f};       // air velocity at this particle
		glm::vec2 UV {0.0f};
		ClothWeights Weights;
		// Rest-space embedding in the original mesh for new cut vertices.
		glm::uvec3 Sources {0u};
		glm::vec3 SourceWeights {1.0f, 0.0f, 0.0f};
		float Mass = 0.0f;
	};

	enum class ClothColliderKind : uint8_t { Sphere, Capsule, Box, Triangle };
	struct ClothCollider
	{
		ClothColliderKind Kind = ClothColliderKind::Sphere;
		uint32_t Body = UINT32_MAX; // opaque owner for feedback
		float Radius = 0.0f;
		float Friction = 0.45f;
		glm::vec3 A {0.0f}, B {0.0f}, C {0.0f}; // center or world points
		glm::vec3 OldA {0.0f}, OldB {0.0f}, OldC {0.0f};
		glm::quat Rotation {1.0f,0.0f,0.0f,0.0f}, OldRotation {1.0f,0.0f,0.0f,0.0f};
		glm::vec3 HalfExtents {0.0f};
		float InverseMass = 0.0f;
		glm::mat3 InverseInertia {0.0f};
		glm::vec3 CenterOfMass {0.0f};
	};
	struct ClothFeedback { uint32_t Body; glm::vec3 Point, Impulse; };
	// Combined position and velocity deltas at the centre of mass. A body shared by
	// several sheets emits one correction after the last coupled substep.
	struct ClothBodyCorrection
	{
		uint32_t Body;
		glm::vec3 Translation, RotationVector, LinearVelocity, AngularVelocity;
	};
	static_assert(sizeof(ClothBodyCorrection) == 52);
	static_assert(offsetof(ClothBodyCorrection,Body) == 0);
	static_assert(offsetof(ClothBodyCorrection,Translation) == 4);
	static_assert(offsetof(ClothBodyCorrection,RotationVector) == 16);
	static_assert(offsetof(ClothBodyCorrection,LinearVelocity) == 28);
	static_assert(offsetof(ClothBodyCorrection,AngularVelocity) == 40);

	struct ClothPerformance
	{
		float WakeSensitivity = 1.f, MinCutDetail = .002f, DustDelay = 5.f, InteractionPriority = 1.f;
		float Pressure = 0.f;
		uint8_t AutoPerformance = 1, FragmentSleep = 1, SimplifyMesh = 1, RecycleDust = 1;
	};
	static_assert(sizeof(ClothPerformance)==24 && offsetof(ClothPerformance,WakeSensitivity)==0
		&& offsetof(ClothPerformance,MinCutDetail)==4 && offsetof(ClothPerformance,DustDelay)==8
		&& offsetof(ClothPerformance,InteractionPriority)==12 && offsetof(ClothPerformance,Pressure)==16
		&& offsetof(ClothPerformance,AutoPerformance)==20 && offsetof(ClothPerformance,FragmentSleep)==21
		&& offsetof(ClothPerformance,SimplifyMesh)==22 && offsetof(ClothPerformance,RecycleDust)==23);

	struct ClothStep
	{
		ClothMaterial Material;
		glm::vec3 Gravity {0.0f,-9.81f,0.0f};
		uint32_t Substeps = 4, Iterations = 2;
		bool SelfCollision = true, InterCollision = true, TwoWay = false, Tearing = false;
		uint32_t CollisionGroup = 1;
		float GrabResistance = 1.0f, GrabRadius = 0.065f;
		float LocalTearLimit = 0.0f; // zero = unrestricted, metres of rest length otherwise
		std::vector<ClothCollider> Colliders;
		std::vector<ClothFeedback> Feedback;
		std::vector<ClothBodyCorrection> BodyCorrections;
	};

	// Solver-owned buffers never enter the ECS or an asset. One instance per cloth, per Scene.
	class WLD_API ClothSolver
	{
	public:
		ClothSolver();
		~ClothSolver();
		ClothSolver(const ClothSolver&) = delete;
		ClothSolver& operator=(const ClothSolver&) = delete;
		bool Initialize(std::vector<ClothParticle> particles, std::vector<uint32_t> indices,
			const ClothMaterial& material, bool periodicU = false);
		// A curtain is flat yardage draped on a rail. Its initial folds
		// define the in-plane metric, not permanent pressed creases.
		bool Initialize(std::vector<ClothParticle> particles, std::vector<uint32_t> indices,
			const ClothMaterial& material, bool periodicU, bool flatPattern);
		// One fixed time step. Update Targets/Wind before calling. Feedback is cleared for each step.
		static void Advance(ClothSolver* const* solvers, ClothStep* const* inputs, size_t count, float dt);
		// Cut along the world-space stroke on the specified surface. Returns number of separated segments.
		uint32_t Cut(const glm::vec3& from, const glm::vec3& to, float radius);
		// Consecutive surface samples of one continuous stroke. 2 to 65 points.
		uint32_t CutStroke(const std::vector<glm::vec3>& points, float radius);
		void SetGrab(uint32_t vertex, const glm::vec3& target);
		// Reconcile brush edits with detached islands, even in a paused preview.
		void WakePaintedSupports();
		void ReleaseGrab();
		bool GripSlipped() const;
		uint32_t EffectiveSubsteps() const;
		uint32_t EffectiveIterations() const;
		// Shared batch timings are charged exactly once by the scene.
		bool OwnsBatchTiming() const;

		std::vector<ClothParticle> Particles;
		std::vector<uint32_t> Indices;
		std::vector<float> Stress; // max tensile strain at each vertex
		std::vector<float> Contact; // contact mask [0,1] for detail limiting and inspection
		float MaxPenetration = 0.0f;
		uint64_t TopologyRevision = 0;
		uint32_t TornEdges = 0, CutSegments = 0;
		float TornLength = 0.0f;
		uint32_t LayerContacts = 0;
		// Per triangle edge (i -> next corner), 0 intact/hem, 1 blade, 2 stress.
		std::vector<uint8_t> EdgeDamage;
		ClothPerformance Performance;
		uint32_t ActiveFragments = 0, SleepingFragments = 0, ActiveVertices = 0;
		uint32_t ContactConstraints = 0, RecycledFragments = 0;
		float SolveMs = 0.f, CollisionMs = 0.f, TopologyMs = 0.f;
		// Latest real view. Without a valid projection even a grain of dust stays.
		glm::mat4 ViewProjection {1.f};
		uint32_t ViewHeight = 0;
		std::vector<uint8_t> Resting;
		std::vector<glm::vec4> Dust; // centroid.xyz, remaining linear scale

	private:
		friend class ClothSystem;
		friend struct ClothDetail::SceneInputs;
		uint32_t CutSamples(const glm::vec3* points, size_t count, float radius,
			const std::vector<glm::vec3>* displayed);
		uint32_t CutSurfaceSamples(const ClothBladeRay* rays, size_t count, float radius,
			bool resume, const std::vector<glm::vec3>* displayed,
			const std::vector<ClothDetail::BladeOccluder>& occluders);
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
