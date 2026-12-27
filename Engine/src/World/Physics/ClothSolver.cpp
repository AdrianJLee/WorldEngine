#include "wldpch.h"
#include "World/Physics/ClothSolver.h"
#include "World/Physics/ClothSceneInputs.h"
#include "World/Core/Thread/JobSystem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdlib>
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

	constexpr uint32_t MaxMaterialJobs = 6;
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

	// A material point on a supporting face, edge or corner. A triangle
	// can pivot about any vertex, including one with zero contact weight.
	// Keep only the participating corners, in stable material coordinates.
	struct Bearing
	{
		uvec3 V {Invalid};
		vec2 W {0};
		bool Valid() const { return V.x!=Invalid; }
		static Bearing At(const uvec3& ids, const vec3& w)
		{
			const int a = w.x>=w.y ? (w.x>=w.z ? 0 : 2) : (w.y>=w.z ? 1 : 2);
			const int b = (a+1)%3, c = (a+2)%3;
			const float total = w.x+w.y+w.z;
			if (!(total>0.f)) return {};
			return {{ids[a],w[b]>0.f ? ids[b] : ids[a],w[c]>0.f ? ids[c] : ids[a]},
				vec2(w[b],w[c])/total};
		}
		vec3 Interpolate(const vec3& a, const vec3& b, const vec3& c) const
		{
			return a + W.x*(b-a) + W.y*(c-a);
		}
	};

	// Membership is defined by unbroken material edges, never proximity.
	struct Fragment
	{
		Bounds Box {};
		vec3 Wind {0}, Gravity {0}, SupportPosition {0};
		uint64_t Support = 0;
		Bearing Below {};
		uint32_t First = 0, Count = 0;
		float Quiet = 0.f, Age = 0.f;
		// RMS speed over a complete accepted tick. Internal constraint
		// projections are not evidence of incoming impact energy.
		float SupportedSpeed = std::numeric_limits<float>::max();
		// Store area, since a change in density must affect the next impact
		// even if this island has not advanced since the change.
		float SupportedArea = 0.f;
		// The support envelope retains its full contact skin. A changed
		// radius or pose always wakes the piece before testing this box.
		float SupportSkin = 0.f;
		bool Asleep = false, Retired = false, CutSupport = false, NeedsWake = false, CheckRounds = false;

		void InheritBearing(const Fragment& parent)
		{
			// A child has to establish its own contact patch. Only the
			// candidate bearing and the incident conditions survive a cut.
			if (!parent.CutSupport || !parent.Support) return;
			CutSupport = true;
			Support = parent.Support;
			Gravity = parent.Gravity;
			Wind = parent.Wind;
			SupportedSpeed = 0.f;
		}
	};

	// A rigid body and every swept cloth pair that actually generated a
	// constraint are barriers to independent projection. Path compression
	// and ordered assembly preserve the serial solve order inside each set.
	struct ContactIslands
	{
		struct Group
		{
			std::vector<State*> Sheets;
			uint32_t Sweeps = 0;
		};
		std::vector<uint32_t> Parent, BodyOwner, RootIndex;
		std::vector<Group> Groups;
		uint32_t Count = 0;

		void Begin(size_t size, size_t bodies)
		{
			Parent.resize(size);
			std::iota(Parent.begin(),Parent.end(),0u);
			BodyOwner.assign(bodies,Invalid);
			RootIndex.assign(size,Invalid);
			Count = 0;
			if (Groups.size()<size) Groups.resize(size);
		}
		uint32_t Root(uint32_t i)
		{
			while (i!=Parent[i])
			{
				Parent[i] = Parent[Parent[i]];
				i = Parent[i];
			}
			return i;
		}
		void Join(uint32_t a, uint32_t b)
		{
			a=Root(a); b=Root(b);
			if (a!=b) Parent[std::max(a,b)] = std::min(a,b);
		}
		void Bind(uint32_t sheet, uint32_t body)
		{
			if (body==Invalid) return;
			if (BodyOwner[body]==Invalid) BodyOwner[body]=sheet;
			else Join(sheet,BodyOwner[body]);
		}
		void Append(uint32_t sheet, State* s)
		{
			auto& index = RootIndex[Root(sheet)];
			if (index==Invalid)
			{
				index=Count++;
				Groups[index].Sheets.clear();
				Groups[index].Sweeps=0;
			}
			Groups[index].Sheets.push_back(s);
		}
	};

	// Topology changes often arrive on consecutive presentations. Keep the
	// colour sort independent for membranes and bends: they run concurrently.
	struct ColourScratch
	{
		std::vector<uint64_t> Used;
		std::vector<uint32_t> Order;
		std::vector<std::pair<uint32_t, uint32_t>> Keys;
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
		// Stable storage across cuts. The cold tail bypasses coloring and
		// is copied directly from the preceding material permutation.
		std::vector<Membrane> PreviousFaces, FaceScratch;
		std::vector<Hinge> PreviousHinges, HingeScratch;
		ColourScratch FaceColours, BendColours;
		std::vector<uint32_t> ParentFaces, FirstHinge, NextHinge, OldIslands;
		std::vector<uint32_t> SplicedIndices, SplicedParents;
		std::vector<uint8_t> SplicedDamage;
		std::vector<vec2> HemScratch;
		std::vector<vec3> DirectionScratch;
		std::vector<float> ExposureScratch;
		std::vector<uint32_t> MaterialVisit;
		std::vector<uint8_t> NotchRing;
		std::vector<uint32_t> WarmSurfaces, WarmToFace;
		// Valid only for the current Rebuild. A later paint edit scans all vertices.
		std::vector<uint32_t> RebuildVertices;
		// Physical constraints are colour-sorted, the public triangle list is
		// not. A staged cut carries this map down to every child triangle.
		std::vector<uint32_t> SurfaceToFace;
		std::vector<vec2> FreeYarn;
		// Directed, damaged half-edges of the current elastic graph. A
		// detached splice can renumber faces, but not existing material ids.
		std::vector<glm::uvec2> ActiveHems;
		uint32_t TreeEdits = 0;
		std::vector<Block> Blocks;
		// Complete disconnected graphs appended after the last compaction.
		// Project these in their own two waves after the original blocks.
		std::vector<Block> DetachedBlocks;
		std::vector<Edge> Edges;
		std::vector<glm::uvec2> IncidentTips;
		std::vector<uint32_t> EdgeSlots;
		std::vector<LipConstraint> Lips;
		// Two corners created at the same material point may leave one
		// another freely once. After opening they are ordinary free edges.
		std::vector<glm::uvec2> Unopened;
		std::vector<uint32_t> FreshCorner;
		// Subset of Unopened which can change while the other endpoints
		// stay asleep. The full connectivity remains in FreshCorner.
		std::vector<glm::uvec2> MovingSeams;
		bool SeamsCurrent = false, PendingCutSupport = false;
		void UpdateSeams();
		std::vector<Tether> Tethers;
		std::vector<LipConstraint> Bridges;
		// Small static stencil of intact bonds around supported slit tips.
		std::vector<uint32_t> NotchEdges;
		// Per connected, supported panel. A detached scrap must not change
		// the loss factor on a neighbouring garment or a different panel.
		std::vector<float> LipExposure;
		std::vector<uint8_t> AttachedAtRest, Released;
		std::vector<uint32_t> LooseIsland, LooseEdges;
		std::vector<Fragment> Pieces, PreviousPieces;
		std::vector<uint32_t> Members;
		// Local splices keep existing piece ids. A bearing may be accepted
		// earlier in the same pass, so both support passes must still visit
		// the pieces in order of their first material vertex.
		std::vector<uint32_t> SupportOrder;
		uint32_t SupportId(uint32_t i) const { return SupportOrder.empty() ? i : SupportOrder[i]; }
		// Ordered subset still requiring the end-of-tick settle/dust pass.
		// An unchanged support neighbourhood may reuse it as well. Wind,
		// grabs and moving cloth still reach all sleeping receivers.
		std::vector<uint32_t> Settling;
		bool SettlingCached = false, PieceCountsDirty = false, StableBearings = false;
		bool CheckedSupports = false;
		float RestSkin = 0.f;
		vec3 CheckedGravity {0.f};
		// A sleeping vertex is reusable only after a complete input snapshot
		// in that pose. WakeVertex revokes it even for a one-tick wake.
		std::vector<uint8_t> FrozenInputs;
		std::vector<float> WindSwing;
		SceneInputs::WindSampler SampleWind;
		size_t FrozenPrefix = 0;
		bool SceneStaged = false, SampledTearing = false, SampledDrag = false;
		float SampledSensitivity = 0.f;
		Bounds RestBounds {};
		std::vector<uint8_t> TreeMotion;
		// Independent sleeping islands retain immutable triangles and collision
		// ownership, but need no edge graph, bending rows or grip stencils.
		std::vector<uint8_t> Dormant;
		// A material index stays addressable even when its island has no
		// dynamic constraints. Dynamic faces occupy the prefix of Faces.
		uint32_t DynamicFaces = 0;
		std::vector<uint32_t> MovingVertices, RefitOrder;
		bool CachedBounds = false;
		bool MovingListReady = false;
		template<class F> void ForMovingVertex(F&& fn) const
		{
			if (CachedBounds || MovingListReady)
				for (uint32_t i : MovingVertices) fn(i);
			else
				for (uint32_t i = 0; i < Nodes.size(); ++i) fn(i);
		}
		bool RestoreGraph = false;
		bool WokeOnContact = false;
		void RestoreAwake();
		void RestoreImpactedPieces();
		void WakeDependents(bool cut = false);
		std::vector<uint32_t> LoadedEdges;
		// Parallel to Neighbours. The strain propagation frontier already
		// knows the incident edge, even on a high-valence cut corner.
		std::vector<uint32_t> NeighbourEdges;
		// Overlapping crack-tip stencils can cover most of a shredded sheet.
		// Limit the extra stretch passes independently of the time grid.
		bool DistributedDamage() const
		{
			return Grab == Invalid && Mesh.Performance.AutoPerformance &&
				Mesh.Performance.Pressure > .25f && NotchEdges.size() * 3 > LoadedEdges.size();
		}
		bool PullingLoosePiece() const
		{
			return Grab<Tethers.size() && Tethers[Grab].Anchor==Invalid &&
				Mesh.Performance.AutoPerformance && Mesh.Performance.Pressure>.65f;
		}
		bool BusyGrip() const
		{
			return Grab!=Invalid && Mesh.Performance.AutoPerformance && Mesh.Performance.Pressure>.65f;
		}
		bool LoadedHeap() const
		{
			return HasRest && Mesh.Performance.AutoPerformance && Mesh.Performance.Pressure>.5f;
		}
		bool ExtensiveGrip() const
		{
			return BusyGrip() && Mesh.CutSegments && NotchEdges.size()*3>LoadedEdges.size();
		}
		// One large step can excite the high-frequency modes of a hanging
		// lip indefinitely. Use it only during a burst of real edits and
		// restore the fine time grid while the damaged cloth settles.
		float BladeActivity = 0.f, GripActivity = 0.f;
		bool EditingDamage = false;
		bool SweptDamageStep(bool cutting) const
		{
			return cutting && Mesh.Performance.Pressure > .68f && DistributedDamage();
		}
		std::vector<uint32_t> StrainFront[2];
		std::vector<uint8_t> StrainQueued;
		std::vector<uint64_t> Supports;
		using SupportBounds = std::pair<uint64_t,Bounds>;
		std::vector<SupportBounds> WakeBounds, StaticSupports, PreviousSupports;
		std::vector<Bounds> ChangedSolids;
		std::vector<uint32_t> MovingRounds;
		std::vector<uint8_t> Passive;
		// Each dynamic corner chooses its most loaded resting contact per
		// normal cone. Rows selected by either side stay in the manifold.
		struct PatchRow { uint32_t Index=Invalid; float Load=0.f; };
		struct PatchCandidate { uint32_t Slots; float Load; };
		static_assert(sizeof(PatchCandidate) == 8 && offsetof(PatchCandidate, Slots) == 0 &&
			offsetof(PatchCandidate, Load) == 4);
		std::vector<std::array<PatchRow,6>> PatchRows;
		std::vector<PatchCandidate> PatchCandidates;
		std::vector<std::pair<uint32_t,uint32_t>> PatchSlots;
		std::vector<uint8_t> KeepRow;
		void ReducePile(std::vector<Contact>& rows);
		bool HasRest = false, TargetsChanged = false;
		void Regroup(const std::vector<uint32_t>& old);
		void WakeVertex(uint32_t vertex, bool cut = false);
		void PreparePieces();
		bool RecheckCutSupports(float h);
		// Original point of the split face, used only until relabeling.
		std::vector<uint32_t> CutSources;
		// Keep the inertial displacement separate from the subsequent
		// membrane and bending projections for the sleeping-impact test.
		std::vector<vec3> WakeCorrection, FreeTravel;
		std::vector<float> GripContacts;
		void MeasureGripContacts(uint32_t held);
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
		bool ProjectedContacts = false;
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
		// Each range owns its output until all swept tests have joined.
		// Preserve collider order when concatenating for the coupled solve.
		struct SolidRange
		{
			State* Owner;
			uint32_t First, End, Part;
		};
		std::vector<SolidRange> SolidJobs;
		std::vector<std::vector<RigidContact>> SolidRows;
		std::vector<ContactLambda> ContactImpulses, RigidImpulses;
		std::vector<uint32_t> RepairRows, RepairDegree;
		std::vector<vec3> SweepEnd;
		std::vector<uint8_t> Redirected, RedirectedTree;
		std::vector<Contact> Secondary, LayerGuards;
		uint64_t ContactToken = 0;
		std::vector<ContactHistory> History;
		std::vector<uint32_t> HistorySlots, CurrentSlots;
		std::vector<RigidSweep> Sweeps;
		std::vector<uint32_t> BodyIndices, Touched;
		bool HasDynamicLoad = false;
		std::vector<BodyMotion> Bodies;
		std::vector<State*> Active;
		std::vector<State*> Batch;
		std::vector<uint32_t> SweepOrder;
		std::vector<std::pair<uint32_t,uint32_t>> SheetPairs;
		struct GridPlan
		{
			uint32_t Steps = 1;
			bool Held = false, Blade = false, Pulling = false;
			bool Busy = false, Pressure = false, Constrained = false, AllAdaptive = true;
			bool BusyGrip() const { return Busy && AllAdaptive; }
			bool ShortSweep() const { return BusyGrip() || (Pressure && !Constrained); }
		};
		std::vector<GridPlan> GridPlans;
		uint32_t Grid = 0;
		ContactIslands Islands;
		using WorkItem = std::pair<State*, uint32_t>;
		std::vector<WorkItem> Waves[2], ContactJobs;
		uint32_t Substeps = 0, Passes = 0, Order = 0, WorkCount = 0;
		std::vector<std::pair<uint32_t, uint32_t>> Roots;
		std::vector<PairWork> Work;
#include "World/Physics/ClothContactWorkspace.inl"
		uint32_t Grab = Invalid;
		vec3 GrabTarget {0}, GrabStart {0};
#include "World/Physics/ClothGripState.inl"
		std::vector<Path> TetherQueue;
		float Density = 0.0f, Thickness = 0.0f;

		void Rebuild(float density, bool patch = false);
		uint32_t& EdgeSlot(uint32_t a, uint32_t b);
		void AccumulateHem(size_t i, std::vector<vec2>& freeYarn);
		void LinkMaterialFace(const uvec3& ids, const std::vector<vec2>& freeYarn,
			const std::vector<uint32_t>& firstHinge, const std::vector<uint32_t>& nextHinge);
		void RefreshAdjacency(size_t firstEdge = 0);
		void RefreshTethers(bool useWarmSurfaces = false);
		float NewMembrane(const uvec3& ids);
		float AddMembrane(const uvec3& ids, const Membrane* previous);
		void LabelIslands(bool useWarmSurfaces);
		bool PatchLoose(float density);
		void LabelDetached(size_t oldCount, size_t firstEdge);
		void ProjectTail(float h, bool first);
		bool DetachedEdit = false, HasBladeNotches = false;
		uint32_t CompactedFaces = 0;
		void RefreshStiffness(uint32_t firstFace = 0, size_t firstBend = 0);
		void Begin(float density);
		void Predict(float h, float fraction);
		void PrepareSweeps(float before, float after);
		void PredictSupports();
		void RecordContact(uint32_t vertex, float weight);
		void ConstrainPoint(uint32_t index, bool handle);
		void ProjectBlock(float h, bool first, const Block& block);
		void ProjectSupports(float h, float fraction, bool first);
		void ProjectCutLoad(float h, float fraction);
		void BoundCutStrain(bool beforeContact = false);
		float LipLimit() const;
		float LimitStretch(const Edge& e, float limit, float relaxation, float compliance);
		void Measure(bool final);
		void Integrate(float h, bool last);
		void BuildTree(const std::vector<uint32_t>& parents, const std::vector<Membrane>& previous, uint32_t unchanged = 0);
		template<bool secondary = false, bool wakeOnly = false> void Refit();
		void PrepareCharts();
		template<bool secondary = false> void QueueContacts(State& other);
		template<bool secondary, bool dynamicSelf = false>
		void FindContacts(State& other, uint32_t a, uint32_t b, std::vector<Contact>& forward, std::vector<Contact>& back);
		template<bool secondary>
		void TestLeaves(State& other, uint32_t a, uint32_t b, std::vector<Contact>& forward, std::vector<Contact>& back);
		void FindRigid();
		void FindRigidRange(uint32_t first, uint32_t end, std::vector<RigidContact>& out);
		void PrepareContacts();
		void RepairOverlaps();
		bool MarkRedirected(bool first);
		bool ProjectSecondary();
		float ProtectLayers();
		float ProjectImpactStrain(float h);
		void SaveContacts();
		float Resolve(std::vector<BodyMotion>& bodies, float h, bool measure);
		void Tear();
		uint32_t CutStroke(const vec3* points, size_t count, float radius, const std::vector<vec3>* displayed);
		// A stroke refreshes the entire local fan before reading it.
		// Projections outside the fan can belong to an older displayed pose.
		std::vector<glm::dvec4> BladeProjection;
		std::vector<uint8_t> BladeSides;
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

	// Cuts append material ids even when most of the sheet is at rest.
	// Partition linear scans by their actual footprint, independently of
	// the much smaller dynamic projection graph. All reductions stay ordered.
	template<typename F>
	void MaterialRanges(size_t size, size_t grain, const F& fn)
	{
		if (size < 2*grain || !JobSystem::IsRunning() || !JobSystem::ParallelAllowed() ||
			!JobSystem::WorkerCount())
		{
			fn(0, size, 0u);
			return;
		}
		const uint32_t jobs = std::min({MaxMaterialJobs, JobSystem::WorkerCount()+1,
			static_cast<uint32_t>(size/grain)});
		RunBlocks(jobs,[&](uint32_t j) { fn(size*j/jobs, size*(j+1)/jobs, j); });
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

	ClothDetail::SceneInputs ClothDetail::SceneInputs::Stage(ClothSolver& solver, const ClothStep& step,
		size_t unchanged, glm::vec3& low, glm::vec3& high, WindSampler sample)
	{
		auto& s = *solver.m_Impl;
		// A preview sample need not be followed by an advance. Only the
		// preceding *consumed* snapshot can prove a particle is unchanged.
		const bool reuse = !s.SceneStaged && unchanged && s.HasRest && s.FrozenInputs.size() >= unchanged &&
			s.Thickness == step.Material.Thickness && s.Density == step.Material.Density &&
			s.SampledTearing == step.Tearing && s.SampledDrag == (step.Material.AirDrag > 0.f) &&
			s.SampledSensitivity == solver.Performance.WakeSensitivity;
		s.SceneStaged = true;
		s.FrozenPrefix = reuse ? unchanged : 0;
		s.SampleWind = std::move(sample);
		if (s.HasRest && s.SampleWind) s.WindSwing.resize(solver.Particles.size());
		else s.WindSwing.clear();
		if (reuse)
		{
			low = s.RestBounds.Lo;
			high = s.RestBounds.Hi;
		}
		return {reuse ? s.FrozenInputs.data() : nullptr, s.WindSwing.empty() ? nullptr : s.WindSwing.data()};
	}

	ClothSolver::ClothSolver() : m_Impl(std::make_unique<Impl>(*this)) {}
	ClothSolver::~ClothSolver() = default;
	uint32_t ClothSolver::EffectiveSubsteps() const { return m_Impl->Substeps; }
	uint32_t ClothSolver::EffectiveIterations() const { return m_Impl->Passes; }
	bool ClothSolver::OwnsBatchTiming() const { return m_Impl->Order == 0; }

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
		m_Impl->BladeActivity = m_Impl->GripActivity = 0.f;
		MaxPenetration = 0.0f;
		LayerContacts = 0;
		m_Impl->Grab = Invalid;
		m_Impl->OriginalCount = static_cast<uint32_t>(Particles.size());
		m_Impl->PeriodicU = periodicU;
		m_Impl->FlatPattern = flatPattern;
		m_Impl->AttachedAtRest.clear();
		m_Impl->Pieces.clear();
		m_Impl->StaticSupports.clear();
		m_Impl->FrozenInputs.clear();
		m_Impl->SampleWind = {};
		m_Impl->FrozenPrefix = 0;
		m_Impl->SceneStaged = false;
		m_Impl->LooseIsland.clear();
		m_Impl->CutSources.clear();
		RecycledFragments = ContactConstraints = 0;
		SolveMs = CollisionMs = TopologyMs = 0.f;
		Resting.clear();
		Dust.clear();
		m_Impl->Unopened.clear();
		m_Impl->FreshCorner.clear();
		m_Impl->MovingSeams.clear();
		m_Impl->SeamsCurrent = m_Impl->PendingCutSupport = false;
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

	void ClothSolver::WakePaintedSupports()
	{
		auto& s = *m_Impl;
		s.FrozenInputs.clear();
		s.FrozenPrefix = 0;
		if (s.Tethers.size()!=Particles.size() || Resting.size()!=Particles.size()) return;
		bool changed = false, woke = false;
		for (uint32_t i=0; i<Particles.size(); ++i)
		{
			if (Resting[i]==2) continue;
			auto& p = Particles[i];
			const bool pin = p.Weights.Pin>=1.f || p.Weights.MaxDistance<=0.f;
			if (pin != (s.Tethers[i].Anchor==i))
			{
				if (pin) p.PreviousTarget=p.Position;
				changed = true;
			}
			if (Resting[i] && (pin || p.Weights.Pin>0.f))
			{
				// A single painted corner changes the basis of its incident
				// triangles. Never move it inside a frozen render partition.
				s.WakeVertex(i);
				woke = true;
			}
		}
		if (s.RestoreGraph && (changed || woke)) s.RestoreAwake();
		else if (changed) s.RefreshTethers();
		else if (woke) s.CountPieces();
	}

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
			if (!s.Step)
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
			{
				s->SampleWind = {};
				s->Step = nullptr;
			}
			return;
		}
		// Only coupled solvers need a common time grid. An independent distant
		// cloth keeps its requested lower substep rate when a near garment raises it.
		uint32_t largest = 0, smallest = 64;
		// Each collision-mask bit and each two-way body represents a
		// clique. Joining its members to one representative preserves
		// transitive coupling without repeated all-pairs searches.
		auto& sets = leader->Islands;
		sets.Begin(all.size(),0);
		std::array<uint32_t,32> owner;
		owner.fill(Invalid);
		std::unordered_map<uint32_t,uint32_t> rigid;
		for (uint32_t i=0; i<all.size(); ++i)
		{
			const auto& step = *all[i]->Step;
			if (step.InterCollision)
				for (uint32_t bits=step.CollisionGroup, k=0; bits; bits>>=1, ++k)
					if (bits&1u)
					{
						if (owner[k]==Invalid) owner[k]=i;
						else sets.Join(owner[k],i);
					}
			if (step.TwoWay)
				for (const auto& shape : step.Colliders)
				{
					if (shape.Body==Invalid || !(shape.InverseMass>0.f)) continue;
					const auto entry=rigid.emplace(shape.Body,i);
					if (!entry.second) sets.Join(entry.first->second,i);
				}
		}
		// Store the scheduling component separately. The contact solver
		// reuses the disjoint set for the actual witnesses of each sweep.
		// A blade or a held piece must not change the time grid of another
		// component just because both were submitted in one scene tick.
		auto& plans = leader->GridPlans;
		plans.assign(all.size(), {});
		for (uint32_t i=0; i<all.size(); ++i)
		{
			auto& s = *all[i];
			s.Grid = sets.Root(i);
			auto& plan = plans[s.Grid];
			const bool held = s.ExtensiveGrip();
			s.GripActivity = held ? .32f : std::max(0.f,s.GripActivity-dt);
			plan.Pulling |= held || (s.GripActivity>0.f && s.DistributedDamage());
			plan.Blade |= s.BladeActivity>0.f;
			plan.Held |= s.Grab!=Invalid;
		}
		for (State* s : all)
		{
			auto& plan = plans[s->Grid];
			s->EditingDamage = s->SweptDamageStep(plan.Blade && !plan.Held);
			// During a costly pull, sweep the whole tick, then restore the
			// fine grid after the release transient. Maintain the requested
			// integration rate for moving bodies and narrow suspended slits.
			const bool pullingDamage = plan.Pulling && s->Mesh.Performance.Pressure>.68f &&
				(s->ExtensiveGrip() || s->DistributedDamage()) &&
				std::none_of(s->Step->Colliders.begin(),s->Step->Colliders.end(),
					[](const auto& shape) { return shape.InverseMass>0.f; });
			const uint32_t minimum = s->LipExposure.empty() || s->EditingDamage || pullingDamage ? 1u : 2u;
			s->BladeActivity = std::max(0.f,s->BladeActivity-dt);
			const uint32_t requested = pullingDamage ? 1u : std::clamp(s->Step->Substeps,minimum,64u);
			plan.Steps = std::max(plan.Steps,requested);
		}
		for (State* s : all)
		{
			s->Substeps = plans[s->Grid].Steps;
			largest = std::max(largest,s->Substeps);
			smallest = std::min(smallest,s->Substeps);
		}
		auto integrate = [&](const std::vector<State*>& active, uint32_t steps)
		{
			using Timer = std::chrono::steady_clock;
			const auto started = Timer::now();
			static const bool trace = [] {
				const char* value = std::getenv("WLD_CLOTH_STEP_TIMING");
				return value && *value && *value != '0';
			}();
			// One record per physical batch. Do not multiply shared time by
			// garment count, or miss earlier ticks in a catch-up frame.
			auto stamp = started;
			auto charge = [&](float& value)
			{
				if (!trace) return;
				const auto now = Timer::now();
				value += std::chrono::duration<float, std::milli>(now-stamp).count();
				stamp = now;
			};
			float setup = 0, predict = 0, detectMs = 0, prepare = 0, resolve = 0, repair = 0;
			float redirect = 0, secondary = 0, save = 0, finish = 0, restore = 0;
			size_t raw = 0, kept = 0, redirects = 0, redirectRows = 0, sweeps = 0, rebuilds = 0;
			uint32_t torn = 0;
			float contactsMs = 0.f;
			bodies.clear();
			uint32_t iterations = 1;
			size_t particleCount = 0, largestSheet = 0;
			bool sparseEdit = false;
			// Each solver appears only once. Mass, pin and wake checks read
			// private material state, even when two sheets share a rigid body.
			// Keep body deduplication and the feedback reduction ordered.
			const bool parallel = JobSystem::IsRunning() && JobSystem::ParallelAllowed() && JobSystem::WorkerCount() > 0;
			const bool parallelSetup = parallel && active.size() > 1 &&
				(active.size() >= 4 || std::any_of(active.begin(), active.end(),
					[](const State* s) { return s->Nodes.size() >= 4096; }));
			auto beginSheet = [&](uint32_t i)
			{
				auto& s = *active[i];
				s.Begin(s.Step->Material.Density);
			};
			if (parallelSetup) RunBlocks(static_cast<uint32_t>(active.size()), beginSheet);
			else for (uint32_t i = 0; i < active.size(); ++i) beginSheet(i);
			for (State* s : active)
			{
				const ClothStep& in = *s->Step;
				// The partition still addresses material vertices, but sleeping
				// leaves do not execute membrane, bending or support iterations.
				const size_t moving = s->Mesh.ActiveVertices;
				particleCount += moving;
				largestSheet = std::max(largestSheet, moving);
				sparseEdit |= s->EditingDamage && moving < s->Nodes.size()/8;
				const uint32_t minimum = s->LipExposure.empty() ? 1u : s->EditingDamage ? 2u : 3u;
				s->Passes = std::clamp(in.Iterations, minimum, 64u);
				iterations = std::max(iterations, s->Passes);
				s->BodyIndices.clear();
				s->HasDynamicLoad = false;
				for (const auto& shape : in.Colliders)
				{
					uint32_t slot = Invalid;
					if (in.TwoWay && shape.Body != Invalid && shape.InverseMass > 0.0f)
					{
						s->HasDynamicLoad = true;
						slot = 0;
						while (slot < bodies.size() && bodies[slot].Id != shape.Body)
							++slot;
						if (slot == bodies.size())
							bodies.push_back({shape.Body, s->Step});
					}
					s->BodyIndices.push_back(slot);
				}
			}
			charge(setup);
			const bool across = parallel && active.size() > 1 && particleCount >= 1024;
			// The membrane, supports and swept tree of a garment are independent
			// until the contact pass. For similarly sized small sheets let a worker
			// keep the data hot through all iterations. A large or dominant sheet
			// still uses the finer two-wave decomposition below.
			// A sparse cut can refit its changed leaves while the other
			// sheets are still solving. Avoid a barrier at every wave here.
			const bool perSheet = across && largestSheet <= (sparseEdit ? 14 : 8) * BlockSize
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
			auto& islands = leader->Islands;
			// Both sweeps use the same parallel partition and stable merge order.
			auto detectContacts = [&](auto pass, bool finalSweep = false)
			{
				using Pass = decltype(pass);
				auto& solids = leader->SolidJobs;
				solids.clear();
				if constexpr (!Pass::value)
					for (State* s : active)
					{
						const auto count=static_cast<uint32_t>(s->Sweeps.size());
						if (!count) continue;
						// A garment may have many bone capsules and a wide
						// contact fan. Do not serialize them on one worker.
						const uint32_t parts = parallel && count>=4 && s->Mesh.ActiveVertices>=512
							? std::min({8u,JobSystem::WorkerCount()+1u,(count+1)/2}) : 1u;
						if (s->SolidRows.size()<parts-1) s->SolidRows.resize(parts-1);
						for (uint32_t j=0; j<parts; ++j)
						{
							if (j) s->SolidRows[j-1].clear();
							solids.push_back({s,count*j/parts,count*(j+1)/parts,j});
						}
					}
				const size_t rigidJobs = solids.size();
				contactJobs.clear();
				// Use the actual swept bounds, after membrane projection. A
				// deflection can reach a new layer, so repeat for inner sweeps.
				// Small sets use the cheap direct loop with no sort or allocation.
				bool sweep = active.size()>=8;
				if (sweep)
				{
					auto& order=leader->SweepOrder;
					auto& pairs=leader->SheetPairs;
					order.clear();
					pairs.clear();
					Bounds span {vec3(1.e30f),vec3(-1.e30f)};
					for (uint32_t i=0; i<active.size(); ++i)
					{
						const auto& s=*active[i];
						if (!s.Step->InterCollision || !s.Step->CollisionGroup || (finalSweep && plans[s.Grid].ShortSweep())) continue;
						order.push_back(i);
						span=span.Union(s.Tree[0].Box);
					}
					const auto size=span.Hi-span.Lo;
					const int axis=size.x>=size.y && size.x>=size.z ? 0 : size.y>=size.z ? 1 : 2;
					auto bound=[&](uint32_t id)->const Bounds& {return active[id]->Tree[0].Box;};
					std::sort(order.begin(),order.end(),[&](uint32_t i,uint32_t j) {
						return bound(i).Lo[axis]<bound(j).Lo[axis];
					});
					for (size_t k=0; sweep && k<order.size(); ++k)
					{
						const auto i=order[k];
						const auto& box=bound(i);
						for (size_t l=k+1; l<order.size(); ++l)
						{
							const auto j=order[l];
							if (bound(j).Lo[axis]>box.Hi[axis]) break;
							if (!(active[i]->Step->CollisionGroup & active[j]->Step->CollisionGroup) ||
								!box.Overlaps(bound(j))) continue;
							// In a dense stack the direct walk costs less than sorting
							// a quadratic candidate list. No jobs have been queued yet.
							if (pairs.size()>=8*order.size()) { sweep=false; break; }
							pairs.emplace_back(std::min(i,j),std::max(i,j));
						}
					}
					// Match the original projection order even if sheets swap
					// places or have identical minima along the sweep axis.
					if (sweep)
					{
						std::sort(pairs.begin(),pairs.end());
						for (const auto& [i,j]:pairs) active[i]->QueueContacts<Pass::value>(*active[j]);
					}
				}
				for (size_t i = 0; i < active.size(); ++i)
				{
					State& a = *active[i];
					if (!sweep && a.Step->InterCollision && !(finalSweep && plans[a.Grid].ShortSweep()))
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
						const auto& task=solids[i];
						auto& s=*task.Owner;
						s.FindRigidRange(task.First,task.End,task.Part ? s.SolidRows[task.Part-1] : s.RigidContacts);
						return;
					}
					const auto [s, slot] = contactJobs[i - rigidJobs];
					auto& task = s->Work[slot];
					auto& back = task.Other == s ? task.Forward : task.Back;
					// A fully moving branch needs no sleep checks, even in an
					// inner sweep. Retired leaves have a zero mask, so a parent
					// with mask 1 alone cannot rule them out.
					const bool localSelf = s == task.Other && !s->Mesh.RecycledFragments;
					for (uint32_t k = task.Begin; k < task.End; ++k)
					{
						const auto [left, right] = s->Roots[k];
						if (localSelf && (!s->HasRest || (s->TreeMotion[left] == 1 && s->TreeMotion[right] == 1)))
							s->FindContacts<Pass::value, true>(*s, left, right, task.Forward, back);
						else
							s->FindContacts<Pass::value>(*task.Other, left, right, task.Forward, back);
					}
				};
				// A compact pile can give a few dozen batches most of the
				// work. Aim for four batches per lane so workers can steal
				// the remaining dense regions as they finish.
				const auto jobs = static_cast<uint32_t>(rigidJobs + contactJobs.size());
				if (parallel && jobs > 1 && particleCount >= 512)
				{
					alignas(64) std::atomic<uint32_t> cursor {0};
					const auto lanes = std::clamp(1u + (jobs - 1u) / 4u, 10u, 18u);
					RunBlocks(std::min({jobs, JobSystem::WorkerCount() + 1u, lanes}), [&](uint32_t)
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
				for (const auto& task : solids)
				{
					if (!task.Part) continue;
					auto& s=*task.Owner;
					const auto& rows=s.SolidRows[task.Part-1];
					s.RigidContacts.insert(s.RigidContacts.end(),rows.begin(),rows.end());
				}
				for (const auto& [s, slot] : contactJobs)
				{
					auto& task = s->Work[slot];
					if constexpr (!Pass::value)
						if (task.Other!=s && (!task.Forward.empty() || !task.Back.empty()))
							islands.Join(s->Order,task.Other->Order);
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
			for (const auto* s : active)
			{
				auto& plan = plans[s->Grid];
				const auto& policy = s->Mesh.Performance;
				plan.Busy |= s->BusyGrip();
				plan.Pressure |= policy.Pressure>.66f;
				plan.Constrained |= !policy.AutoPerformance || s->HasDynamicLoad || s->Grab!=Invalid ||
					(!s->NotchEdges.empty() && !s->DistributedDamage());
				plan.AllAdaptive &= policy.AutoPerformance && !s->HasDynamicLoad && policy.Pressure>.65f;
			}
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
					// A burst of cuts can put almost every edge in a notch
					// stencil. Project that load before saving the swept pose.
					// Only contact corrections then need a new strain frontier.
					if (s.EditingDamage && s.Mesh.CutSegments) s.BoundCutStrain(true);
					s.RepairDegree.assign(s.Nodes.size(), 0);
					std::fill(s.Impact.begin(), s.Impact.end(), 0);
					s.Contacts.clear();
					s.LayerGuards.clear();
					s.RigidContacts.clear();
					s.Roots.clear();
					s.WorkCount = 0;
					if (s.Step->SelfCollision || (active.size() > 1 && s.Step->InterCollision) || !s.Step->Colliders.empty())
					{
						s.Refit();
						if (s.RecheckCutSupports(h)) s.Refit();
					}
					else
					{
						s.SweepEnd.clear();
						s.ReceiverBounds = false;
						s.RefitPatch.clear();
					}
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
					if ((s.EditingDamage || s.LoadedHeap()) && !s.Pieces.empty()) s.PredictSupports();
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
							s.ProjectTail(h, k == 0);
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
							if (!s.Blocks.empty()) s.ProjectTail(h, k == 0);
							s.ProjectSupports(h, after, k == 0);
						}
						if (k + 1 == iterations) prepareCollision(s);
					});
				}
				// Generate contacts from the final unconstrained sweep.
				const auto collisionStart = Timer::now();
				islands.Begin(active.size(),bodies.size());
				for (State* s : active)
					for (const auto body : s->BodyIndices)
						islands.Bind(s->Order,body);
				charge(predict);
				detectContacts(std::false_type{});
				for (State* s : active) islands.Append(s->Order,s);
				auto groups = [&](auto&& action)
				{
					run(islands.Count,[&](uint32_t index) { action(islands.Groups[index]); });
				};
				charge(detectMs);
				// Waking a scrap changes its inverse mass. No cached multiplier
				// can be applied until all participating islands have woken.
				for (State* s : active)
				{
					s->WokeOnContact=false;
					// Contacts can be owned by either sheet. Start one incident
					// motion budget per moving point, before visiting any pair.
					s->WakeCorrection.clear();
					if (trace) raw += s->Contacts.size();
					s->ReducePile(s->Contacts);
					if (trace) kept += s->Contacts.size();
				}
				for (State* s : active) s->CheckImpacts(h);
				// The old contact rows index stable material vertices. Preserve
				// them while hydrating the graph, then include the newly mobile
				// corners in the rigid sweep before projecting any impulse.
				for (State* s : active)
					if (s->WokeOnContact)
					{
						s->WakeDependents();
						if (s->RestoreGraph)
						{
							charge(prepare);
							s->RestoreImpactedPieces();
							charge(restore);
							++rebuilds;
						}
						s->CountPieces();
						// The accepted positions, skin and triangle memberships are
						// unchanged since the primary sweep. Only the set of mobile
						// receivers and the rigid queries have changed.
						s->Refit<false,true>();
						s->RigidContacts.clear();
						if (!s->Step->Colliders.empty()) s->FindRigid();
					}
				groups([](ContactIslands::Group& group)
				{
					for (State* s : group.Sheets)
					{
						s->PrepareContacts();
						if (group.Sheets.size()>1)
							for (const auto& row:s->Contacts)
								if (row.Other!=s) s->LayerGuards.push_back(row);
						s->Mesh.ContactConstraints = uint32_t(s->RigidContacts.size()+s->Contacts.size());
					}
				});
				charge(prepare);
				groups([&](ContactIslands::Group& group)
				{
					bool pile = false, constrained = false, pressure = false;
					uint32_t minimum = 1;
					for (const auto* s : group.Sheets)
					{
						pile |= std::find(s->Impact.begin(),s->Impact.end(),uint8_t(1)) != s->Impact.end();
						pressure |= s->Mesh.Performance.Pressure>.66f;
						constrained |= !s->Mesh.Performance.AutoPerformance || s->HasDynamicLoad || s->Grab!=Invalid ||
							(!s->NotchEdges.empty() && !s->DistributedDamage());
						minimum = std::max(minimum,s->Passes);
					}
					const bool busyGrip = plans[group.Sheets.front()->Grid].BusyGrip();
					const uint32_t bound = std::max(pressure && !constrained ? 5u : pile && !busyGrip ? 16u : 8u, minimum);
					for (uint32_t i=0; i<bound; ++i)
					{
						float residual = 0.f;
						for (State* s : group.Sheets)
							residual = std::max(residual, s->Resolve(bodies,h,false));
						++group.Sweeps;
						if (residual<1.e-5f || (i+1>=minimum && residual<.00025f)) break;
					}
				});
				if (trace)
					for (uint32_t i=0; i<islands.Count; ++i) sweeps+=islands.Groups[i].Sweeps;
				charge(resolve);
				groups([](ContactIslands::Group& group)
				{
					for (State* s : group.Sheets) s->RepairOverlaps();
				});
				// Repair writes both sheets. After the barrier each tension
				// frontier and its body projection touch only one sheet.
				each([](State& s)
				{
					if (s.Mesh.CutSegments) s.BoundCutStrain();
					for (uint32_t index : s.Touched)
						s.ConstrainPoint(index,false);
				});
				// A body or another piece of fabric can deflect the original
				// sweep into a previously clear triangle. Recheck only those
				// branches, including any newly displaced neighbours.
				charge(repair);
				for (int pass = 0; pass < 3; ++pass)
				{
					bool redirected = false;
					for (State* s : active)
						if ((pass<2 || !plans[s->Grid].ShortSweep()) &&
							(s->Step->SelfCollision || (active.size() > 1 && s->Step->InterCollision)))
							redirected |= s->MarkRedirected(pass == 0);
					if (!redirected) break;
					each([&](State& s)
					{
						s.Roots.clear();
						s.WorkCount = 0;
						s.Secondary.clear();
						if (pass==2 && plans[s.Grid].ShortSweep()) return;
						if (!s.Step->SelfCollision && !(s.Step->InterCollision && active.size() > 1)) return;
						s.Refit<true>();
						if (s.Step->SelfCollision) s.QueueContacts<true>(s);
					});
					charge(redirect);
					detectContacts(std::true_type{},pass==2);
					charge(secondary);
					++redirects;
					if (trace) for (auto* s : active) redirectRows += s->Secondary.size();
					bool moved = false;
					for (State* s : active) s->ProjectedContacts = false;
					for (State* s : active)
					{
						// ProjectSecondary consumes its original gap. Retain the
						// primary skin for the final, friction-free layer check.
						if (active.size()>1)
							for (const auto& row:s->Secondary)
								if (row.Other!=s) s->LayerGuards.push_back(row);
						moved |= s->ProjectSecondary();
					}
					if (!moved) break;
					each([&](State& s)
					{
						if (pass==2 && plans[s.Grid].ShortSweep()) return;
						if (!s.Step->SelfCollision && !s.Step->InterCollision) return;
						if ((s.EditingDamage || s.DistributedDamage()) && !s.ProjectedContacts) return;
						if (s.Mesh.CutSegments) s.BoundCutStrain();
						for (uint32_t i : s.Touched)
							if (Square(s.Nodes[i].X - s.SweepEnd[i]) > 1e-14f)
								s.ConstrainPoint(i,false);
					});
				}
				// Redirected contacts can join two primary islands. Resolve
				// their shared rows in material order after all jobs finish.
				for (int pass=0; active.size()>1 && pass<8; ++pass)
				{
					float residual=0.f;
					for (State* s:active) residual=std::max(residual,s->ProtectLayers());
					if (residual<=1.e-6f) break;
				}
				charge(redirect);
				groups([&](ContactIslands::Group& group)
				{
					for (State* s : group.Sheets)
					{
						if (n + 1 == steps) s->Resolve(bodies, h, true);
						s->SaveContacts();
						s->Contacts.clear();
					}
				});
				charge(save);
				contactsMs += std::chrono::duration<float,std::milli>(Timer::now()-collisionStart).count();
			}
			// Contact writes to other sheets have finished. Inspect support
			// and settle on the worker that just integrated this sheet.
			each([&](State& s)
			{
				s.Integrate(h, true);
				s.Settle(dt);
			});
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
				if (s->TargetsChanged) MaterialRanges(s->Mesh.Particles.size(),8192,[&](size_t begin, size_t end, uint32_t)
				{
					auto& particles = s->Mesh.Particles;
					for (size_t i=begin; i<end; ++i) particles[i].PreviousTarget = particles[i].Target;
				});
				const auto tearStart = Timer::now();
				const uint32_t beforeTear = s->Mesh.TornEdges;
				if (s->Step->Tearing)
					s->Tear();
				torn += s->Mesh.TornEdges - beforeTear;
				s->Mesh.TopologyMs = std::chrono::duration<float,std::milli>(Timer::now()-tearStart).count();
				s->SampleWind = {};
				s->Step = nullptr;
			}
			if (trace)
			{
				charge(finish);
				WLD_CORE_INFO("[cloth-step] sheets={} vertices={} substeps={} predict_ms={} detect_ms={} prepare_ms={} "
					"restore_ms={} solve_ms={} repair_ms={} secondary_ms={} redirect_ms={} save_ms={} finish_ms={} "
					"raw={} kept={} sweeps={} redirects={} secondary_rows={} rebuilds={} torn={} setup_ms={}",
					active.size(), std::accumulate(active.begin(),active.end(),size_t(0),
						[](size_t count, const State* s) { return count+s->Nodes.size(); }),
					steps, predict, detectMs, prepare, restore, resolve, repair, secondary,
					redirect, save, finish, raw, kept, sweeps, redirects, redirectRows, rebuilds, torn, setup);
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
