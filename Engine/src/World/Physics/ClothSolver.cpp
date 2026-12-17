#include "wldpch.h"
#include "World/Physics/ClothSolver.h"
#include "World/Core/Thread/JobSystem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstring>
#include <cstddef>
#include <limits>
#include <numeric>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace World::ClothDetail
{
	using glm::vec2;
	using glm::vec3;
	using glm::vec4;
	using glm::uvec3;
	using glm::uvec4;
	constexpr uint32_t Invalid = UINT32_MAX;
	constexpr float Epsilon = 1.0e-7f;
	constexpr float Pi = 3.14159265358979323846f;

	inline float Square(const vec3& a) { return glm::dot(a, a); }
	inline bool Finite(const vec3& a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
	inline float Unit(float t) { return std::clamp(t, 0.0f, 1.0f); }
	inline vec3 Direction(const vec3& v, const vec3& fallback)
	{
		const float length2 = Square(v);
		return length2 > 1e-20f ? v / std::sqrt(length2) : fallback;
	}
	inline uint64_t Key(uint32_t a, uint32_t b)
	{
		return (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
	}

	// Only the fields needed by projection live here. Artist data, previous display
	// sample and skinning coordinates stay in ClothParticle throughout a substep.
	struct Node
	{
		vec3 X;
		float InvMass;
		vec3 Start;
		float Radius;
	};
	struct Membrane
	{
		uvec3 V;
		vec2 U, Vt;
		float Scale, Cosine, InverseStiffness;
		vec3 Lambda;
	};
	struct Hinge
	{
		uvec4 V;
		float Angle, InverseLength2, Lambda, InverseStiffness;
		float ComplianceScale;
	};
	struct Edge
	{
		uint32_t A, B;
		float RestLength, PeakLength2;
		uint32_t Other; // opposite vertex of the first incident face, Invalid once paired

		float PeakStrain() const { return std::sqrt(PeakLength2) / RestLength - 1.0f; }
		float FailureStrain(const std::vector<float>& strength, float threshold) const
		{
			return std::max(0.0f, threshold * (strength[A] + strength[B]) * 0.5f);
		}
	};
	struct Tether
	{
		float Length;
		uint32_t Anchor;
	};
	static_assert(sizeof(Tether) == 8 && offsetof(Tether, Length) == 0 && offsetof(Tether, Anchor) == 4);
	struct LipConstraint
	{
		uint32_t A, B;
		float Length, Warp, Lambda;
	};
	static_assert(sizeof(LipConstraint) == 20 && offsetof(LipConstraint, A) == 0 && offsetof(LipConstraint, B) == 4
		&& offsetof(LipConstraint, Length) == 8 && offsetof(LipConstraint, Warp) == 12 && offsetof(LipConstraint, Lambda) == 16);
	struct Block
	{
		uint32_t FaceBegin, FaceEnd, BendBegin, BendEnd;
	};
	static_assert(sizeof(Block) == 16 && offsetof(Block, FaceBegin) == 0 && offsetof(Block, FaceEnd) == 4
		&& offsetof(Block, BendBegin) == 8 && offsetof(Block, BendEnd) == 12);
	static_assert(sizeof(Node) == 32 && offsetof(Node, X) == 0 && offsetof(Node, InvMass) == 12
		&& offsetof(Node, Start) == 16 && offsetof(Node, Radius) == 28);
	static_assert(sizeof(Membrane) == 52 && offsetof(Membrane, V) == 0 && offsetof(Membrane, U) == 12
		&& offsetof(Membrane, Vt) == 20 && offsetof(Membrane, Scale) == 28 && offsetof(Membrane, Cosine) == 32
		&& offsetof(Membrane, InverseStiffness) == 36 && offsetof(Membrane, Lambda) == 40);
	static_assert(sizeof(Hinge) == 36 && offsetof(Hinge, V) == 0 && offsetof(Hinge, Angle) == 16
		&& offsetof(Hinge, InverseLength2) == 20 && offsetof(Hinge, Lambda) == 24 && offsetof(Hinge, InverseStiffness) == 28
		&& offsetof(Hinge, ComplianceScale) == 32);
	static_assert(sizeof(Edge) == 20 && offsetof(Edge, A) == 0 && offsetof(Edge, B) == 4
		&& offsetof(Edge, RestLength) == 8 && offsetof(Edge, PeakLength2) == 12 && offsetof(Edge, Other) == 16);

	struct Bounds
	{
		vec3 Lo, Hi;
		bool Overlaps(const Bounds& b) const
		{
			return Lo.x <= b.Hi.x && Hi.x >= b.Lo.x && Lo.y <= b.Hi.y && Hi.y >= b.Lo.y
				&& Lo.z <= b.Hi.z && Hi.z >= b.Lo.z;
		}
		Bounds Union(const Bounds& b) const { return {glm::min(Lo, b.Lo), glm::max(Hi, b.Hi)}; }
	};
	struct TreeNode
	{
		Bounds Box;
		uint32_t Left, Right; // Right == Invalid denotes a leaf. Left is then a face index.
	};
	static_assert(sizeof(TreeNode) == 32 && offsetof(TreeNode, Box) == 0
		&& offsetof(TreeNode, Left) == 24 && offsetof(TreeNode, Right) == 28);
	struct Subtree
	{
		uint32_t Leaves, ChartId;
	};
	static_assert(sizeof(Subtree) == 8 && offsetof(Subtree, Leaves) == 0 && offsetof(Subtree, ChartId) == 4);

	// A verified rectangular part of the material lattice. Imported irregular
	// topology always uses the general swept BVH, as do cells changed by a cut.
	struct Chart
	{
		Bounds U, V;
		float Radius;
		uint32_t Root, X, Y;
	};
	static_assert(sizeof(Chart) == 64 && offsetof(Chart, U) == 0 && offsetof(Chart, V) == 24
		&& offsetof(Chart, Radius) == 48 && offsetof(Chart, Root) == 52
		&& offsetof(Chart, X) == 56 && offsetof(Chart, Y) == 60);

	struct State;
	struct RigidSweep;
	struct Contact
	{
		State* Other;
		uvec4 V;
		vec4 Coefficients; // point-triangle [1,-a,-b,-c] or edge-edge [1-s,s,t-1,-t]
		vec3 Normal;
		float Gap, Friction;
		uint32_t Split;
	};
	static_assert(sizeof(Contact) == 64 && offsetof(Contact, Other) == 0 && offsetof(Contact, V) == 8
		&& offsetof(Contact, Coefficients) == 24 && offsetof(Contact, Normal) == 40
		&& offsetof(Contact, Gap) == 52 && offsetof(Contact, Friction) == 56 && offsetof(Contact, Split) == 60);

	// One virtual motion per Jolt body across colliders and cloth instances. The
	// host consumes the opposite impulses once, after the complete fixed tick.
	struct BodyMotion
	{
		uint32_t Id;
		ClothStep* Output;
		vec3 Translation {0}, Rotation {0}, OldTranslation {0}, OldRotation {0};
	};
	struct RigidContact
	{
		uvec3 V;
		vec3 Weights;
		vec3 Normal, Start, End;
		uint32_t Collider;
	};
	static_assert(sizeof(RigidContact) == 64 && offsetof(RigidContact, V) == 0
		&& offsetof(RigidContact, Weights) == 12 && offsetof(RigidContact, Normal) == 24
		&& offsetof(RigidContact, Start) == 36 && offsetof(RigidContact, End) == 48
		&& offsetof(RigidContact, Collider) == 60);

	struct ContactLambda
	{
		vec3 Tangent {0};
		float Normal = 0.0f;
		// The contact stencil and inverse masses are constant between the
		// narrow phase and the end of a substep. Fill only for active rows.
		float EffectiveInverseMass = -1.f;
		float Overlap = 0.0f;
		float Compression = std::numeric_limits<float>::max();
		bool Recorded = false;
	};
	static_assert(sizeof(ContactLambda) == 32 && offsetof(ContactLambda, Tangent) == 0 && offsetof(ContactLambda, Normal) == 12
		&& offsetof(ContactLambda, EffectiveInverseMass) == 16 && offsetof(ContactLambda, Overlap) == 20
		&& offsetof(ContactLambda, Compression) == 24 && offsetof(ContactLambda, Recorded) == 28);
	// A warm start has no mesh pointers. Each topology, including one rebuilt
	// in place or allocated at a previous solver's address, has a new token.
	struct ContactHistory
	{
		uint64_t OtherToken;
		uvec4 V;
		vec4 Coefficients;
		vec3 Normal;
		uint32_t Split;
		float Pressure, Gap;
	};
	static_assert(sizeof(ContactHistory) == 64 && offsetof(ContactHistory, OtherToken) == 0 && offsetof(ContactHistory, V) == 8
		&& offsetof(ContactHistory, Coefficients) == 24 && offsetof(ContactHistory, Normal) == 40
		&& offsetof(ContactHistory, Split) == 52 && offsetof(ContactHistory, Pressure) == 56 && offsetof(ContactHistory, Gap) == 60);

	struct PairWork
	{
		State* Other;
		uint32_t Begin, End;
		std::vector<Contact> Forward, Back;
	};

	// Membership is defined by unbroken material edges, never proximity.
	// A supported stack remembers the lower piece by a material vertex.
	struct Fragment
	{
		Bounds Box {};
		vec3 Wind {0}, Gravity {0};
		uint64_t Support = 0;
		uint32_t First = 0, Count = 0, Below = Invalid;
		float Quiet = 0.f, Age = 0.f;
		bool Asleep = false, Retired = false;
	};

	struct State
	{
		explicit State(ClothSolver& mesh);
		~State();
		ClothSolver& Mesh;
		ClothStep* Step = nullptr; // scoped to Advance
		std::vector<Node> Nodes;
		std::vector<Membrane> Faces;
		std::vector<Hinge> Hinges;
		// Physical constraints are colour-sorted, the public triangle list is
		// not. A staged cut carries this map down to every child triangle.
		std::vector<uint32_t> SurfaceToFace;
		std::vector<vec2> FreeYarn;
		uint32_t TreeEdits = 0;
		std::vector<Block> Blocks;
		std::vector<Edge> Edges;
		std::vector<glm::uvec2> IncidentTips;
		std::vector<uint32_t> EdgeSlots;
		std::vector<LipConstraint> Lips;
		// Two corners created at the same material point may leave one
		// another freely once. After opening they are ordinary free edges.
		std::vector<glm::uvec2> Unopened;
		std::vector<uint32_t> FreshCorner;
		std::vector<Tether> Tethers;
		std::vector<LipConstraint> Bridges;
		// Small static stencil of intact bonds around supported slit tips.
		std::vector<uint32_t> NotchEdges;
		// Per connected, supported panel. A detached scrap must not change
		// the loss factor on a neighbouring garment or a different panel.
		std::vector<float> LipExposure;
		std::vector<uint8_t> AttachedAtRest, Released;
		std::vector<uint32_t> LooseIsland, LooseEdges;
		std::vector<Fragment> Pieces;
		std::vector<uint32_t> Members;
		std::vector<uint8_t> TreeMotion;
		// Independent sleeping islands retain immutable triangles and collision
		// ownership, but need no edge graph, bending rows or grip stencils.
		std::vector<uint8_t> Dormant;
		// A material index stays addressable even when its island has no
		// dynamic constraints. Dynamic faces occupy the prefix of Faces.
		uint32_t DynamicFaces = 0;
		std::vector<uint32_t> MovingVertices, RefitOrder;
		bool CachedBounds = false;
		template<class F> void ForMovingVertex(F&& fn) const
		{
			if (CachedBounds)
				for (uint32_t i : MovingVertices) fn(i);
			else
				for (uint32_t i = 0; i < Nodes.size(); ++i) fn(i);
		}
		bool RestoreGraph = false;
		bool WokeOnContact = false;
		void RestoreAwake();
		std::vector<uint32_t> LoadedEdges;
		// Overlapping crack-tip stencils can cover most of a shredded sheet.
		// Limit the extra stretch passes independently of the time grid.
		bool DistributedDamage() const
		{
			return Grab == Invalid && Mesh.Performance.AutoPerformance &&
				Mesh.Performance.Pressure > .25f && NotchEdges.size() * 3 > LoadedEdges.size();
		}
		std::vector<uint32_t> StrainFront[2];
		std::vector<uint8_t> StrainQueued;
		std::vector<uint64_t> Supports;
		std::vector<std::pair<uint64_t,Bounds>> WakeBounds;
		std::vector<uint32_t> Below;
		std::vector<uint8_t> Passive;
		// Each dynamic corner chooses its most loaded resting contact per
		// normal cone. Rows selected by either side stay in the manifold.
		struct PatchRow { uint32_t Index=Invalid; float Load=0.f; };
		std::vector<std::array<PatchRow,6>> PatchRows;
		std::vector<std::pair<uint32_t,uint32_t>> PatchSlots;
		std::vector<uint8_t> KeepRow;
		void ReducePile(std::vector<Contact>& rows);
		bool HasRest = false;
		void Regroup(const std::vector<uint32_t>& old);
		void WakeVertex(uint32_t vertex);
		void PreparePieces();
		void CheckImpacts(float h);
		void Settle(float dt);
		void CountPieces();
		bool Fixed(uint32_t i) const { return HasRest && Mesh.Resting[i]; }
		bool SkipPair(uint32_t a, const State& other, uint32_t b) const
		{
			const uint8_t x = HasRest ? TreeMotion[a] : 1;
			const uint8_t y = other.HasRest ? other.TreeMotion[b] : 1;
			return !x || !y || !((x|y)&1);
		}
		std::vector<uint8_t> Impact;
		std::vector<vec3> Forces, PinLambda;
		std::vector<float> Area, Stiffness, Strength;
		std::vector<Bounds> Swept;
		std::vector<TreeNode> Tree;
		std::vector<Subtree> Subtrees;
		std::vector<uint8_t> Features;
		std::vector<Chart> Charts;
		uint32_t OriginalCount = 0, Columns = 0, CellsX = 0, CellsY = 0;
		bool PeriodicU = false, FlatPattern = false;
		std::vector<Contact> Contacts;
		std::vector<RigidContact> RigidContacts;
		std::vector<ContactLambda> ContactImpulses, RigidImpulses;
		std::vector<uint32_t> RepairRows, RepairDegree;
		std::vector<vec3> SweepEnd;
		std::vector<uint8_t> Redirected, RedirectedTree;
		std::vector<Contact> Secondary;
		uint64_t ContactToken = 0;
		std::vector<ContactHistory> History;
		std::vector<uint32_t> HistorySlots, CurrentSlots;
		std::vector<RigidSweep> Sweeps;
		std::vector<uint32_t> BodyIndices, Touched;
		std::vector<BodyMotion> Bodies;
		std::vector<State*> Active;
		std::vector<State*> Batch;
		using WorkItem = std::pair<State*, uint32_t>;
		std::vector<WorkItem> Waves[2], ContactJobs;
		uint32_t Substeps = 0, Passes = 0, Order = 0, WorkCount = 0;
		std::vector<std::pair<uint32_t, uint32_t>> Roots;
		std::vector<PairWork> Work;
		uint32_t Grab = Invalid;
		vec3 GrabTarget {0}, GrabStart {0};
#include "World/Physics/ClothGripState.inl"
		float Density = 0.0f, Thickness = 0.0f;

		void Rebuild(float density, bool patch = false);
		uint32_t& EdgeSlot(uint32_t a, uint32_t b);
		void RefreshTethers();
		void RefreshStiffness();
		void Begin(float density);
		void Predict(float h, float fraction);
		void PrepareSweeps(float before, float after);
		void RecordContact(uint32_t vertex, float weight);
		void ConstrainPoint(uint32_t index, bool handle);
		void ProjectBlock(float h, bool first, const Block& block);
		void ProjectSupports(float h, float fraction, bool first);
		void ProjectCutLoad(float h, float fraction);
		void BoundCutStrain();
		float LipLimit() const;
		float LimitStretch(const Edge& e, float limit, float relaxation, float compliance);
		void Measure(bool final);
		void Integrate(float h, bool last);
		void BuildTree(const std::vector<uint32_t>& parents, const std::vector<Membrane>& previous);
		template<bool secondary = false> void Refit();
		void PrepareCharts();
		template<bool secondary = false> void QueueContacts(State& other);
		template<bool secondary> void FindContacts(State& other, uint32_t a, uint32_t b, std::vector<Contact>& forward, std::vector<Contact>& back);
		void FindRigid();
		void PrepareContacts();
		void RepairOverlaps();
		bool MarkRedirected(bool first);
		bool ProjectSecondary();
		float ProjectImpactStrain(float h);
		void SaveContacts();
		float Resolve(std::vector<BodyMotion>& bodies, float h, bool measure);
		void Tear();
		uint32_t CutStroke(const vec3* points, size_t count, float radius, const std::vector<vec3>* displayed);
		uint64_t BladeTopology = 0;
		uint32_t BladeTip = Invalid;
		uint32_t CutSurfaceStroke(const ClothBladeRay* rays, size_t count, float radius, bool resume,
			const std::vector<vec3>* displayed, const std::vector<BladeOccluder>& occluders);
	};

	// Independent blocks are often shorter than a worker wakeup. Keep one
	// block on the caller, then help drain the pool until the pass is complete.
	template<class F>
	void RunBlocks(uint32_t count, const F& fn)
	{
		if (!count) return;
		struct BlockTask { const F* Callback; uint32_t Index; };
		struct Join
		{
			JobCounter Counter;
			~Join() { JobSystem::Wait(&Counter); }
		} join;
		for (uint32_t i = 0; i < count - 1; ++i)
		{
			JobDecl task;
			task.Emplace(BlockTask{&fn, i});
			task.Entry = [](void* p)
			{
				const auto& block = *static_cast<BlockTask*>(p);
				(*block.Callback)(block.Index);
			};
			task.Counter = &join.Counter;
			JobSystem::Kick(std::move(task));
		}
		fn(count - 1);
	}

#include "World/Physics/ClothGrip.inl"
#include "World/Physics/ClothSolverConstraints.inl"
#include "World/Physics/ClothContactCache.inl"
#include "World/Physics/ClothSolverContacts.inl"
#include "World/Physics/ClothFragments.inl"
#include "World/Physics/ClothSolverTopology.inl"

	State::State(ClothSolver& mesh) : Mesh(mesh) {}
	State::~State() = default;
}

namespace World
{
	struct ClothSolver::Impl final : ClothDetail::State
	{
		using State::State;
	};

	ClothSolver::ClothSolver() : m_Impl(std::make_unique<Impl>(*this)) {}
	ClothSolver::~ClothSolver() = default;

	bool ClothSolver::Initialize(std::vector<ClothParticle> particles, std::vector<uint32_t> indices,
		const ClothMaterial& material, bool periodicU)
	{
		return Initialize(std::move(particles), std::move(indices), material, periodicU, false);
	}

	bool ClothSolver::Initialize(std::vector<ClothParticle> particles, std::vector<uint32_t> indices,
		const ClothMaterial& material, bool periodicU, bool flatPattern)
	{
		using namespace ClothDetail;
		if (particles.size() < 3 || particles.size() >= Invalid || indices.empty() || indices.size() % 3
			|| indices.size() >= Invalid || !(material.Density > 0.0f) || !std::isfinite(material.Density)
			|| !std::isfinite(material.Thickness) || material.Thickness < 0.0f)
			return false;
		std::vector<bool> used(particles.size(), false);
		for (uint32_t i = 0; i < particles.size(); ++i)
		{
			auto& p = particles[i];
			if (!Finite(p.Rest) || !Finite(p.Position) || !Finite(p.Velocity) || !Finite(p.Target)
				|| !Finite(p.PreviousTarget) || !Finite(p.Wind) || !std::isfinite(p.UV.x) || !std::isfinite(p.UV.y)
				|| !std::isfinite(p.Weights.Pin) || !std::isfinite(p.Weights.MaxDistance)
				|| !std::isfinite(p.Weights.Stiffness) || !std::isfinite(p.Weights.Thickness)
				|| !std::isfinite(p.Weights.Strength))
				return false;
			p.Previous = p.Position;
			p.Sources = uvec3(i);
			p.SourceWeights = vec3(1, 0, 0);
		}
		for (size_t t = 0; t < indices.size(); t += 3)
		{
			const uint32_t a = indices[t], b = indices[t + 1], c = indices[t + 2];
			if (a >= particles.size() || b >= particles.size() || c >= particles.size())
				return false;
			const vec3 n = glm::cross(particles[b].Rest - particles[a].Rest, particles[c].Rest - particles[a].Rest);
			if (!(Square(n) > 1e-20f) || !std::isfinite(Square(n)))
				return false;
			used[a] = used[b] = used[c] = true;
		}
		if (std::find(used.begin(), used.end(), false) != used.end())
			return false;
		Particles = std::move(particles);
		Indices = std::move(indices);
		TornEdges = CutSegments = 0;
		TornLength = 0.0f;
		EdgeDamage.clear();
		m_Impl->ReleaseGrip();
		m_Impl->ArrestedLimit = 0.f;
		MaxPenetration = 0.0f;
		LayerContacts = 0;
		m_Impl->Grab = Invalid;
		m_Impl->OriginalCount = static_cast<uint32_t>(Particles.size());
		m_Impl->PeriodicU = periodicU;
		m_Impl->FlatPattern = flatPattern;
		m_Impl->AttachedAtRest.clear();
		m_Impl->Pieces.clear();
		m_Impl->LooseIsland.clear();
		RecycledFragments = ContactConstraints = 0;
		SolveMs = CollisionMs = TopologyMs = 0.f;
		Resting.clear();
		Dust.clear();
		m_Impl->Unopened.clear();
		m_Impl->FreshCorner.clear();
		m_Impl->Thickness = material.Thickness;
		m_Impl->Rebuild(material.Density);
		Stress.assign(Particles.size(), 0.0f);
		Contact.assign(Particles.size(), 0.0f);
		return true;
	}

	void ClothSolver::SetGrab(uint32_t vertex, const glm::vec3& target)
	{
		if (vertex >= Particles.size() || !ClothDetail::Finite(target))
			return;
		m_Impl->WakeVertex(vertex);
		m_Impl->SetGrip(vertex, target);
	}

	void ClothSolver::ReleaseGrab() { m_Impl->ReleaseGrip(); }
	bool ClothSolver::GripSlipped() const { return m_Impl->Slipped; }

	uint32_t ClothSolver::Cut(const glm::vec3& from, const glm::vec3& to, float radius)
	{
		const glm::vec3 points[] = {from, to};
		return CutSamples(points, 2, radius, nullptr);
	}

	uint32_t ClothSolver::CutStroke(const std::vector<glm::vec3>& points, float radius)
	{
		return CutSamples(points.data(), points.size(), radius, nullptr);
	}

	uint32_t ClothSolver::CutSamples(const glm::vec3* points, size_t samples, float radius,
		const std::vector<glm::vec3>* displayed)
	{
		if (Indices.empty() || samples < 2 || samples > 65 || !std::isfinite(radius) || radius < 0.0f
			|| (displayed && displayed->size() != Particles.size()))
			return 0;
		std::array<glm::vec3, 65> path;
		size_t size = 0;
		for (size_t i = 0; i < samples; ++i)
		{
			const auto& p = points[i];
			if (!ClothDetail::Finite(p)) return 0;
			if (size)
			{
				const float length2 = ClothDetail::Square(p - path[size - 1]);
				if (!std::isfinite(length2)) return 0;
				if (length2 < 1e-14f) continue;
			}
			path[size++] = p;
		}
		if (size < 2) return 0;
		const uint32_t count = m_Impl->CutStroke(path.data(), size, radius, displayed);
		CutSegments += count;
		return count;
	}

	uint32_t ClothSolver::CutSurfaceSamples(const ClothBladeRay* rays, size_t count, float radius,
		bool resume, const std::vector<glm::vec3>* displayed,
		const std::vector<ClothDetail::BladeOccluder>& occluders)
	{
		if (Indices.empty() || (displayed && displayed->size() != Particles.size())) return 0;
		const uint32_t separated = m_Impl->CutSurfaceStroke(rays, count, radius, resume, displayed, occluders);
		CutSegments += separated;
		return separated;
	}

	void ClothSolver::Advance(ClothSolver* const* solvers, ClothStep* const* inputs, size_t count, float dt)
	{
		using namespace ClothDetail;
		if (!inputs || !solvers || !count)
			return;
		State* leader = nullptr;
		for (size_t i = 0; i < count; ++i)
		{
			if (solvers[i]) solvers[i]->LayerContacts = 0;
			if (inputs[i])
			{
				inputs[i]->Feedback.clear();
				inputs[i]->BodyCorrections.clear();
			}
			if (!solvers[i] || !inputs[i] || solvers[i]->Indices.empty())
				continue;
			if (!leader)
			{
				leader = solvers[i]->m_Impl.get();
				leader->Active.clear();
				leader->Bodies.clear();
			}
			auto& s = *solvers[i]->m_Impl;
			if (std::find(leader->Active.begin(), leader->Active.end(), &s) == leader->Active.end())
			{
				s.Step = inputs[i];
				leader->Active.push_back(&s);
			}
		}
		if (!leader)
			return;
		auto& all = leader->Active;
		auto& bodies = leader->Bodies;
		if (!(dt > 0.0f) || !std::isfinite(dt))
		{
			for (State* s : all)
				s->Step = nullptr;
			return;
		}
		// Only coupled solvers need a common time grid. An independent distant
		// cloth keeps its requested lower substep rate when a near garment raises it.
		uint32_t largest = 0, smallest = 64;
		for (State* s : all)
		{
			// A one-step fallback aliases the stiff modes of a supported slit.
			// Detached debris can still use the single swept step.
			s->Substeps = std::clamp(s->Step->Substeps, s->LipExposure.empty() ? 1u : 2u, 64u);
			largest = std::max(largest, s->Substeps);
			smallest = std::min(smallest, s->Substeps);
		}
		if (smallest != largest)
		{
			bool changed;
			do
			{
				changed = false;
				for (size_t i = 0; i < all.size(); ++i)
					for (size_t j = i + 1; j < all.size(); ++j)
					{
						State& a = *all[i];
						State& b = *all[j];
						if (a.Substeps == b.Substeps) continue;
						bool coupled = a.Step->InterCollision && b.Step->InterCollision
							&& (a.Step->CollisionGroup & b.Step->CollisionGroup);
						if (!coupled && a.Step->TwoWay && b.Step->TwoWay)
							for (const auto& x : a.Step->Colliders)
								if (x.Body != Invalid && x.InverseMass > 0.0f)
									for (const auto& y : b.Step->Colliders)
										coupled |= x.Body == y.Body && y.InverseMass > 0.0f;
						if (!coupled) continue;
						a.Substeps = b.Substeps = std::max(a.Substeps, b.Substeps);
						changed = true;
					}
			} while (changed);
		}
		auto integrate = [&](const std::vector<State*>& active, uint32_t steps)
		{
			using Timer = std::chrono::steady_clock;
			const auto started = Timer::now();
			float contactsMs = 0.f;
			bodies.clear();
			uint32_t iterations = 1;
			size_t particleCount = 0, largestSheet = 0;
			for (State* s : active)
			{
				const ClothStep& in = *s->Step;
				s->Begin(in.Material.Density);
				particleCount += s->Nodes.size();
				largestSheet = std::max(largestSheet, s->Nodes.size());
				s->Passes = std::clamp(in.Iterations, s->LipExposure.empty() ? 1u : 3u, 64u);
				iterations = std::max(iterations, s->Passes);
				s->BodyIndices.clear();
				for (const auto& shape : in.Colliders)
				{
					uint32_t slot = Invalid;
					if (in.TwoWay && shape.Body != Invalid && shape.InverseMass > 0.0f)
					{
						slot = 0;
						while (slot < bodies.size() && bodies[slot].Id != shape.Body)
							++slot;
						if (slot == bodies.size())
							bodies.push_back({shape.Body, s->Step});
					}
					s->BodyIndices.push_back(slot);
				}
			}
			const bool parallel = JobSystem::IsRunning() && JobSystem::ParallelAllowed() && JobSystem::WorkerCount() > 0;
			const bool across = parallel && active.size() > 1 && particleCount >= 1024;
			// The membrane, supports and swept tree of a garment are independent
			// until the contact pass. For similarly sized small sheets let a worker
			// keep the data hot through all iterations. A large or dominant sheet
			// still uses the finer two-wave decomposition below.
			const bool perSheet = across && largestSheet <= 12 * BlockSize
				&& largestSheet * active.size() <= 2 * particleCount;
			auto each = [&](auto&& fn)
			{
				if (across)
					RunBlocks(static_cast<uint32_t>(active.size()), [&](uint32_t i) { fn(*active[i]); });
				else
					for (State* s : active)
						fn(*s);
			};
			// Schedule disjoint ranges from all garments in one job counter.
			// Joining inside a per-garment job stalls unrelated cloth on the same pool.
			auto& waves = leader->Waves;
			auto& contactJobs = leader->ContactJobs;
			waves[0].clear();
			waves[1].clear();
			uint32_t order = 0;
			for (State* s : active)
			{
				s->Order = order++;
				if (perSheet) continue;
				if (s->Blocks.empty())
					waves[0].emplace_back(s, Invalid);
				else
					for (uint32_t i = 0; i + 1 < s->Blocks.size(); ++i)
						waves[i % 2].emplace_back(s, i);
			}
			auto run = [&](uint32_t taskCount, auto&& job)
			{
				if (parallel && taskCount > 1 && particleCount >= 1024)
					RunBlocks(taskCount, job);
				else
					for (uint32_t i = 0; i < taskCount; ++i) job(i);
			};
			// Both sweeps use the same parallel partition and stable merge order.
			auto detectContacts = [&](auto pass)
			{
				using Pass = decltype(pass);
				const size_t rigidJobs = Pass::value ? 0 : active.size();
				contactJobs.clear();
				for (size_t i = 0; i < active.size(); ++i)
				{
					State& a = *active[i];
					if (a.Step->InterCollision)
						for (size_t j = i + 1; j < active.size(); ++j)
						{
							State& b = *active[j];
							if (b.Step->InterCollision && (a.Step->CollisionGroup & b.Step->CollisionGroup))
								a.QueueContacts<Pass::value>(b);
						}
					for (uint32_t slot = 0; slot < a.WorkCount; ++slot)
						contactJobs.emplace_back(&a, slot);
				}
				auto detect = [&](uint32_t i)
				{
					if (i < rigidJobs)
					{
						State& s = *active[i];
						if (!s.Step->Colliders.empty()) s.FindRigid();
						return;
					}
					const auto [s, slot] = contactJobs[i - rigidJobs];
					auto& task = s->Work[slot];
					auto& back = task.Other == s ? task.Forward : task.Back;
					for (uint32_t k = task.Begin; k < task.End; ++k)
					{
						const auto [left, right] = s->Roots[k];
						s->FindContacts<Pass::value>(*task.Other, left, right, task.Forward, back);
					}
				};
				// Bound worker wakeups even when a pile of scraps produces thousands
				// of overlapping subtree pairs. Dense jobs are taken as workers finish.
				const auto jobs = static_cast<uint32_t>(rigidJobs + contactJobs.size());
				if (parallel && jobs > 1 && particleCount >= 512)
				{
					alignas(64) std::atomic<uint32_t> cursor {0};
					RunBlocks(std::min(jobs, JobSystem::WorkerCount() + 1u), [&](uint32_t)
					{
						for (;;)
						{
							const uint32_t i = cursor.fetch_add(1, std::memory_order_relaxed);
							if (i >= jobs) break;
							detect(i);
						}
					});
				}
				else
					for (uint32_t i = 0; i < jobs; ++i) detect(i);

				// The order of projection is independent of how workers drained the queue.
				for (const auto& [s, slot] : contactJobs)
				{
					auto& task = s->Work[slot];
					auto append = [](State& owner, auto& rows)
					{
						if (rows.empty()) return;
						auto& destination = Pass::value ? owner.Secondary : owner.Contacts;
						destination.insert(destination.end(), rows.begin(), rows.end());
						rows.clear();
					};
					append(*s, task.Forward);
					append(*task.Other, task.Back);
					task.Other = nullptr;
				}
				contactJobs.clear();
			};
			const float h = dt / steps;
			const bool loaded = std::any_of(active.begin(),active.end(),[](const State* s) {
				return s->Mesh.Performance.Pressure>.66f;
			}) && std::none_of(active.begin(),active.end(),[](const State* s) {
				return !s->Mesh.Performance.AutoPerformance || s->Grab != Invalid || (!s->NotchEdges.empty() && !s->DistributedDamage());
			});
			for (uint32_t n = 0; n < steps; ++n)
			{
				const float before = static_cast<float>(n) / steps, after = static_cast<float>(n + 1) / steps;
				for (auto& b : bodies)
				{
					const vec3 move = b.Translation - b.OldTranslation, turn = b.Rotation - b.OldRotation;
					b.OldTranslation = b.Translation;
					b.OldRotation = b.Rotation;
					b.Translation += move;
					b.Rotation += turn;
				}
				auto prepareCollision = [&](State& s)
				{
					if (!s.NotchEdges.empty()) s.ProjectCutLoad(h, after);
					s.RepairDegree.assign(s.Nodes.size(), 0);
					std::fill(s.Impact.begin(), s.Impact.end(), 0);
					s.Contacts.clear();
					s.RigidContacts.clear();
					s.Roots.clear();
					s.WorkCount = 0;
					if (s.Step->SelfCollision || (active.size() > 1 && s.Step->InterCollision) || !s.Step->Colliders.empty())
						s.Refit();
					else
						s.SweepEnd.clear();
					if (s.Step->SelfCollision)
					{
						s.PrepareCharts();
						s.QueueContacts(s);
					}
				};
				each([&](State& s)
				{
					if (n != 0) s.Integrate(h, false);
					s.PrepareSweeps(before, after);
					s.Predict(h, after);
					if (!perSheet) return;
					for (uint32_t k = 0; k < s.Passes; ++k)
					{
						// Match the order of the parallel waves, including the
						// serial tail for constraints spanning multiple blocks.
						if (s.Blocks.empty())
							s.ProjectBlock(h, k == 0, {0, s.DynamicFaces,
								0, static_cast<uint32_t>(s.Hinges.size())});
						else
						{
							for (uint32_t wave = 0; wave < 2; ++wave)
								for (size_t i = wave; i + 1 < s.Blocks.size(); i += 2)
									s.ProjectBlock(h, k == 0, s.Blocks[i]);
							s.ProjectBlock(h, k == 0, s.Blocks.back());
						}
						s.ProjectSupports(h, after, k == 0);
					}
					prepareCollision(s);
				});
				for (uint32_t k = 0; !perSheet && k < iterations; ++k)
				{
					for (auto& wave : waves)
						run(static_cast<uint32_t>(wave.size()), [&](uint32_t i)
						{
							const auto [s, block] = wave[i];
							if (k >= s->Passes) return;
							if (block != Invalid)
								s->ProjectBlock(h, k == 0, s->Blocks[block]);
							else
								s->ProjectBlock(h, k == 0, {0, s->DynamicFaces,
									0, static_cast<uint32_t>(s->Hinges.size())});
						});
					each([&](State& s)
					{
						if (k < s.Passes)
						{
							if (!s.Blocks.empty()) s.ProjectBlock(h, k == 0, s.Blocks.back());
							s.ProjectSupports(h, after, k == 0);
						}
						if (k + 1 == iterations) prepareCollision(s);
					});
				}
				// Generate contacts from the final unconstrained sweep.
				const auto collisionStart = Timer::now();
				detectContacts(std::false_type{});
				// Waking a scrap changes its inverse mass. No cached multiplier
				// can be applied until all participating islands have woken.
				for (State* s : active)
				{
					s->WokeOnContact=false;
					s->ReducePile(s->Contacts);
				}
				for (State* s : active) s->CheckImpacts(h);
				// The old contact rows index stable material vertices. Preserve
				// them while hydrating the graph, then include the newly mobile
				// corners in the rigid sweep before projecting any impulse.
				for (State* s : active)
					if (s->WokeOnContact)
					{
						if (s->RestoreGraph)
						{
							auto saved=std::move(s->Contacts);
							s->RestoreAwake();
							s->Contacts=std::move(saved);
						}
						s->CountPieces();
						s->Refit();
						s->RigidContacts.clear();
						if (!s->Step->Colliders.empty()) s->FindRigid();
					}
				for (State* s : active)
				{
					s->PrepareContacts();
					s->Mesh.ContactConstraints = uint32_t(s->RigidContacts.size()+s->Contacts.size());
				}
				const bool pile = std::any_of(active.begin(),active.end(),[](const State* s) {
					return std::find(s->Impact.begin(),s->Impact.end(),uint8_t(1)) != s->Impact.end();
				});
				for (uint32_t iteration = 0; iteration < std::max(loaded ? 5u : pile ? 16u : 8u, iterations); ++iteration)
				{
					float residual = 0;
					for (State* s : active)
						residual = std::max(residual, s->Resolve(bodies, h, false));
					if (residual < 1e-5f || (iteration + 1 >= iterations && residual < 0.00025f)) break;
				}
				for (State* s : active) s->RepairOverlaps();
				for (State* s : active)
					if (s->Mesh.CutSegments) s->BoundCutStrain();
				for (State* s : active)
					for (uint32_t index : s->Touched)
						s->ConstrainPoint(index, false);
				// A body or another piece of fabric can deflect the original
				// sweep into a previously clear triangle. Recheck only those
				// branches, including any newly displaced neighbours.
				for (int pass = 0; pass < (loaded ? 2 : 3); ++pass)
				{
					bool redirected = false;
					for (State* s : active)
						if (s->Step->SelfCollision || (active.size() > 1 && s->Step->InterCollision))
							redirected |= s->MarkRedirected(pass == 0);
					if (!redirected) break;
					each([&](State& s)
					{
						s.Roots.clear();
						s.WorkCount = 0;
						s.Secondary.clear();
						if (!s.Step->SelfCollision && !(s.Step->InterCollision && active.size() > 1)) return;
						s.Refit<true>();
						if (s.Step->SelfCollision) s.QueueContacts<true>(s);
					});
					detectContacts(std::true_type{});
					bool moved = false;
					for (State* s : active) moved |= s->ProjectSecondary();
					if (!moved) break;
					for (State* s : active)
					{
						if (!s->Step->SelfCollision && !s->Step->InterCollision) continue;
						if (s->Mesh.CutSegments) s->BoundCutStrain();
						for (uint32_t i : s->Touched)
							if (Square(s->Nodes[i].X - s->SweepEnd[i]) > 1e-14f)
								s->ConstrainPoint(i, false);
					}
				}
				for (State* s : active)
				{
					if (n + 1 == steps) s->Resolve(bodies, h, true);
					s->SaveContacts();
					s->Contacts.clear();
				}
				contactsMs += std::chrono::duration<float,std::milli>(Timer::now()-collisionStart).count();
			}
			each([&](State& s) { s.Integrate(h, true); });
			const float elapsed = std::chrono::duration<float,std::milli>(Timer::now()-started).count();
			// Substeps accumulate a relative rigid trajectory. Sending only the
			// impulse leaves Jolt one step behind, injecting energy at next contact.
			for (const auto& body : bodies)
			{
				if (Square(body.Translation) + Square(body.Rotation) + Square(body.OldTranslation) +
					Square(body.OldRotation) < 1.e-24f) continue;
				body.Output->BodyCorrections.push_back({body.Id, body.Translation, body.Rotation,
					(body.Translation - body.OldTranslation) / h, (body.Rotation - body.OldRotation) / h});
			}
			for (State* s : active)
			{
				s->Mesh.SolveMs = elapsed - contactsMs;
				s->Mesh.CollisionMs = contactsMs;
				s->Settle(dt);
				for (auto& p : s->Mesh.Particles)
					p.PreviousTarget = p.Target;
				const auto tearStart = Timer::now();
				if (s->Step->Tearing)
					s->Tear();
				s->Mesh.TopologyMs = std::chrono::duration<float,std::milli>(Timer::now()-tearStart).count();
				s->Step = nullptr;
			}
		};
		if (smallest == largest)
			integrate(all, largest);
		else
		{
			auto& batch = leader->Batch;
			for (uint32_t steps = smallest; steps <= largest; ++steps)
			{
				batch.clear();
				for (State* s : all)
					if (s->Substeps == steps) batch.push_back(s);
				if (!batch.empty()) integrate(batch, steps);
			}
			batch.clear();
		}
		all.clear();
	}
}
