#include "wldpch.h"
#include "World/Physics/ClothSolver.h"
#include "World/Core/Thread/JobSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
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
	static_assert(sizeof(Hinge) == 32 && offsetof(Hinge, V) == 0 && offsetof(Hinge, Angle) == 16
		&& offsetof(Hinge, InverseLength2) == 20 && offsetof(Hinge, Lambda) == 24 && offsetof(Hinge, InverseStiffness) == 28);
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

	struct PairWork
	{
		State *A, *B;
		uint32_t Left, Right;
		std::vector<Contact> Forward, Back;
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
		std::vector<Block> Blocks;
		std::vector<Edge> Edges;
		std::vector<uint32_t> EdgeSlots;
		std::vector<LipConstraint> Lips;
		std::vector<Tether> Tethers;
		std::vector<LipConstraint> Bridges;
		std::vector<uint8_t> AttachedAtRest, Released;
		std::vector<vec3> Forces, PinLambda;
		std::vector<float> Area, Stiffness, Strength;
		std::vector<Bounds> Swept;
		std::vector<TreeNode> Tree;
		std::vector<uint8_t> Features;
		std::vector<Chart> Charts;
		uint32_t OriginalCount = 0, Columns = 0, CellsX = 0, CellsY = 0;
		bool PeriodicU = false;
		std::vector<Contact> Contacts;
		std::vector<std::vector<Contact>> SelfWork;
		std::vector<RigidContact> RigidContacts;
		std::vector<RigidSweep> Sweeps;
		std::vector<uint32_t> BodyIndices, Touched;
		std::vector<BodyMotion> Bodies;
		std::vector<State*> Active;
		std::vector<State*> Batch;
		using WorkItem = std::pair<State*, uint32_t>;
		std::vector<WorkItem> Waves[2], SelfJobs;
		uint32_t Substeps = 0;
		std::vector<PairWork> Work;
		uint32_t Grab = Invalid;
		vec3 GrabTarget {0}, GrabStart {0};
		float Density = 0.0f, Thickness = 0.0f;

		void Rebuild(float density);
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
		void Measure(bool final);
		void Integrate(float h, bool last);
		void BuildTree();
		void Refit();
		void PrepareCharts();
		void FindSelfContacts(uint32_t slot);
		void FindContacts(State& other, uint32_t a, uint32_t b, std::vector<Contact>& forward, std::vector<Contact>& back);
		void FindRigid();
		float Resolve(std::vector<BodyMotion>& bodies, float h, bool measure, bool polish = false);
		void Tear();
		uint32_t CutStroke(const vec3* points, size_t count, float radius);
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

#include "World/Physics/ClothSolverConstraints.inl"
#include "World/Physics/ClothSolverContacts.inl"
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
		MaxPenetration = 0.0f;
		m_Impl->Grab = Invalid;
		m_Impl->OriginalCount = static_cast<uint32_t>(Particles.size());
		m_Impl->PeriodicU = periodicU;
		m_Impl->AttachedAtRest.clear();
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
		m_Impl->Grab = vertex;
		m_Impl->GrabTarget = target;
	}

	void ClothSolver::ReleaseGrab() { m_Impl->Grab = ClothDetail::Invalid; }

	uint32_t ClothSolver::Cut(const glm::vec3& from, const glm::vec3& to, float radius)
	{
		if (Indices.empty() || !ClothDetail::Finite(from) || !ClothDetail::Finite(to)
			|| !std::isfinite(radius) || radius < 0.0f || !std::isfinite(ClothDetail::Square(to - from))
			|| ClothDetail::Square(to - from) < 1e-14f)
			return 0;
		const glm::vec3 points[] = {from, to};
		const uint32_t count = m_Impl->CutStroke(points, 2, radius);
		CutSegments += count;
		return count;
	}

	uint32_t ClothSolver::CutStroke(const std::vector<glm::vec3>& points, float radius)
	{
		if (Indices.empty() || points.size() < 2 || points.size() > 65 || !std::isfinite(radius) || radius < 0.0f)
			return 0;
		std::array<glm::vec3, 65> path;
		size_t size = 0;
		for (const auto& p : points)
		{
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
		const uint32_t count = m_Impl->CutStroke(path.data(), size, radius);
		CutSegments += count;
		return count;
	}

	void ClothSolver::Advance(ClothSolver* const* solvers, ClothStep* const* inputs, size_t count, float dt)
	{
		using namespace ClothDetail;
		if (!inputs || !solvers || !count)
			return;
		State* leader = nullptr;
		for (size_t i = 0; i < count; ++i)
		{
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
			s->Substeps = std::clamp(s->Step->Substeps, 1u, 64u);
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
			bodies.clear();
			uint32_t iterations = 1;
			size_t particleCount = 0;
			for (State* s : active)
			{
				const ClothStep& in = *s->Step;
				s->Begin(in.Material.Density);
				particleCount += s->Nodes.size();
				iterations = std::max(iterations, std::min(in.Iterations, 64u));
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
			auto& selfJobs = leader->SelfJobs;
			waves[0].clear();
			waves[1].clear();
			selfJobs.clear();
			for (State* s : active)
			{
				if (s->Blocks.empty())
					waves[0].emplace_back(s, Invalid);
				else
					for (uint32_t i = 0; i + 1 < s->Blocks.size(); ++i)
						waves[i % 2].emplace_back(s, i);
				if (!s->Step->SelfCollision) continue;
				const uint32_t tiles = static_cast<uint32_t>(s->Charts.size());
				const uint32_t batch = SelfBatch(*s);
				s->SelfWork.resize(std::max(1u, (tiles + batch - 1) / batch));
				for (uint32_t i = 0; i < s->SelfWork.size(); ++i)
					selfJobs.emplace_back(s, i);
			}
			auto run = [&](uint32_t taskCount, auto&& job)
			{
				if (parallel && taskCount > 1 && particleCount >= 1024)
					RunBlocks(taskCount, job);
				else
					for (uint32_t i = 0; i < taskCount; ++i) job(i);
			};
			const float h = dt / steps;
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
				each([&](State& s)
				{
					if (n != 0) s.Integrate(h, false);
					s.PrepareSweeps(before, after);
					s.Predict(h, after);
				});
				for (uint32_t k = 0; k < iterations; ++k)
				{
					for (auto& wave : waves)
						run(static_cast<uint32_t>(wave.size()), [&](uint32_t i)
						{
							const auto [s, block] = wave[i];
							if (k >= std::max(1u, s->Step->Iterations)) return;
							if (block != Invalid)
								s->ProjectBlock(h, k == 0, s->Blocks[block]);
							else
								s->ProjectBlock(h, k == 0, {0, static_cast<uint32_t>(s->Faces.size()),
									0, static_cast<uint32_t>(s->Hinges.size())});
						});
					each([&](State& s)
					{
						if (k < std::max(1u, s.Step->Iterations))
						{
							if (!s.Blocks.empty()) s.ProjectBlock(h, k == 0, s.Blocks.back());
							s.ProjectSupports(h, after, k == 0);
						}
						if (k + 1 != iterations) return;
						s.Contacts.clear();
						s.RigidContacts.clear();
						if (s.Step->SelfCollision || (active.size() > 1 && s.Step->InterCollision) || !s.Step->Colliders.empty())
							s.Refit();
						if (s.Step->SelfCollision) s.PrepareCharts();
					});
				}
				// Generate contacts from the final unconstrained sweep. Projecting a
				// late elastic constraint after the CCD query could create a new crossing.
				uint32_t jobs = 0;
				auto& work = leader->Work;
				for (size_t i = 0; i < active.size(); ++i)
					for (size_t j = i + 1; j < active.size(); ++j)
					{
						State& a = *active[i];
						State& b = *active[j];
						if (!a.Step->InterCollision || !b.Step->InterCollision || !(a.Step->CollisionGroup & b.Step->CollisionGroup))
							continue;
						auto queue = [&](auto&& recurse, uint32_t left, uint32_t right, uint32_t depth) -> void
						{
							const auto& x = a.Tree[left];
							const auto& y = b.Tree[right];
							if (!x.Box.Overlaps(y.Box)) return;
							if (depth && (x.Right != Invalid || y.Right != Invalid))
							{
								if (y.Right == Invalid || (x.Right != Invalid && Square(x.Box.Hi - x.Box.Lo) > Square(y.Box.Hi - y.Box.Lo)))
								{
									recurse(recurse, x.Left, right, depth - 1);
									recurse(recurse, x.Right, right, depth - 1);
								}
								else
								{
									recurse(recurse, left, y.Left, depth - 1);
									recurse(recurse, left, y.Right, depth - 1);
								}
								return;
							}
							if (jobs == work.size()) work.emplace_back();
							auto& item = work[jobs++];
							item.A = &a;
							item.B = &b;
							item.Left = left;
							item.Right = right;
							item.Forward.clear();
							item.Back.clear();
						};
						queue(queue, 0, 0, across ? 5u : 0u);
					}
				auto detect = [&](uint32_t i)
				{
					if (i < active.size())
					{
						State& s = *active[i];
						if (!s.Step->Colliders.empty()) s.FindRigid();
						return;
					}
					i -= static_cast<uint32_t>(active.size());
					if (i < selfJobs.size())
					{
						const auto [s, slot] = selfJobs[i];
						s->FindSelfContacts(slot);
						return;
					}
					auto& task = work[i - selfJobs.size()];
					task.A->FindContacts(*task.B, task.Left, task.Right, task.Forward, task.Back);
				};
				run(static_cast<uint32_t>(active.size() + selfJobs.size()) + jobs, detect);
				for (const auto& [s, slot] : selfJobs)
				{
					const auto& contacts = s->SelfWork[slot];
					if (!contacts.empty())
						s->Contacts.insert(s->Contacts.end(), contacts.begin(), contacts.end());
				}
				// Merge in traversal order, independent of worker scheduling.
				for (uint32_t i = 0; i < jobs; ++i)
				{
					auto& task = work[i];
					task.A->Contacts.insert(task.A->Contacts.end(), task.Forward.begin(), task.Forward.end());
					task.B->Contacts.insert(task.B->Contacts.end(), task.Back.begin(), task.Back.end());
				}
				for (uint32_t iteration = 0; iteration < std::max(8u, iterations); ++iteration)
				{
					float depth = 0;
					for (State* s : active)
						depth = std::max(depth, s->Resolve(bodies, h, false, iteration >= iterations));
					if (depth < 1e-5f || (iteration + 1 >= iterations && depth < 0.00025f)) break;
				}
				for (State* s : active)
					for (uint32_t index : s->Touched)
						s->ConstrainPoint(index, false);
				if (n + 1 == steps)
					for (State* s : active)
						s->Resolve(bodies, h, true);
			}
			each([&](State& s) { s.Integrate(h, true); });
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
				for (auto& p : s->Mesh.Particles)
					p.PreviousTarget = p.Target;
				if (s->Step->Tearing)
					s->Tear();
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
