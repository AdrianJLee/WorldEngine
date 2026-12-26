#include "wldpch.h"
#include "World/Physics/Deformation/LocalVolume.h"
#include "World/Physics/Deformation/Volume.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Physics/Physics3D.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <glm/glm.hpp>

namespace World
{
	namespace
	{
		using namespace Deformation;
		using Vec = glm::dvec3;
		using Mat = glm::dmat3;
		using Settings = DeformableComponent;
		constexpr uint32_t Stride[] = {1, 3, 9};
		constexpr double PreviewStep = 1.0 / 60;
		std::atomic<uint64_t> NextRevision{1};

		bool Finite(const Vec& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}

		bool Valid(const Settings& c)
		{
			return c.Enabled && c.AnchorFace < 6 && c.Substeps >= 1 && c.Substeps <= 16
				&& c.Iterations >= 1 && c.Iterations <= 32 && Finite(c.Center) && Finite(c.HalfExtents)
				&& glm::all(glm::greaterThan(c.HalfExtents, glm::vec3(0)))
				&& c.Density >= 1 && c.Density <= 30000 && c.BulkModulus >= 1 && c.BulkModulus <= 1.e8f
				&& c.ShearModulus >= 1 && c.ShearModulus <= 1.e8f && c.Damping >= 0 && c.Damping <= 200
				&& c.GravityScale >= 0 && c.GravityScale <= 5 && c.Pressure >= 0 && c.Pressure <= 50000
				&& c.Falloff >= .01f && c.Falloff <= 1;
		}

		// Fixed updates precede publication of derived presentation transforms.
		bool ReadPose(const entt::registry& r, entt::entity entity, glm::dmat4& world)
		{
			for (int depth = 0; depth < 128 && r.valid(entity); ++depth)
			{
				if (const auto* t = r.try_get<TransformComponent>(entity))
					world = glm::dmat4(t->GetLocalMatrix()) * world;
				const auto* h = r.try_get<HierarchyComponent>(entity);
				if (!h || !h->InheritTransform || h->Parent == entt::null)
					return Finite(world[3]) && std::abs(glm::determinant(Mat(world))) > 1.e-12;
				entity = h->Parent;
			}
			return false;
		}

		struct Domain
		{
			VolumeSolver Solver;
			LocalVolumeFrame Frame;
			Settings Rest;
			Mat Metric{1.0};
			Vec PreviousCenter{}, Velocity{};
			double RestVolume = 0;
			std::array<Vec,27> Local{};
			std::array<double,27> Mass{}, AreaFraction{};
			std::array<VolumeAnchor,9> Anchors{};

			bool SameShape(const Settings& c, const Mat& basis) const
			{
				if (!Frame.Revision || Rest.Center != c.Center || Rest.HalfExtents != c.HalfExtents
					|| Rest.AnchorFace != c.AnchorFace || Rest.Density != c.Density
					|| Rest.BulkModulus != c.BulkModulus || Rest.ShearModulus != c.ShearModulus
					|| Rest.Damping != c.Damping) return false;
				const auto metric = glm::transpose(basis) * basis;
				for (int i=0; i<3; ++i)
					if (glm::length(metric[i]-Metric[i]) > 1.e-5 * glm::length(Metric[i])) return false;
				return true;
			}

			bool Initialize(const Settings& c, const Mat& basis, const Vec& center)
			{
				Rest = c;
				Metric = glm::transpose(basis) * basis;
				PreviousCenter = center;
				Velocity = Vec(0);
				Frame = {};
				Frame.Center = c.Center;
				Frame.HalfExtents = c.HalfExtents;
				Mass.fill(0);
				AreaFraction.fill(0);
				std::array<Vec,27> points;
				const int axis = c.AnchorFace / 2, fixed = c.AnchorFace % 2 ? 2 : 0;
				uint32_t anchor = 0;
				for (uint32_t i=0; i<27; ++i)
				{
					const glm::ivec3 p(i%3, i/3%3, i/9);
					Local[i] = Vec(p-1) * Vec(c.HalfExtents);
					points[i] = basis * Local[i];
					if (p[axis] == fixed) Anchors[anchor++] = {i,0};
					if (p[axis] == 2-fixed)
					{
						// Integrate pressure over the four quads, sharing each among its corners.
						const int a = (axis+1)%3, b = (axis+2)%3;
						AreaFraction[i] = (p[a]==1 ? .5 : .25) * (p[b]==1 ? .5 : .25);
					}
				}
				// Six consistently triangulated simplices around each cell's body diagonal.
				std::array<VolumeTet,48> tets;
				uint32_t count = 0;
				for (uint32_t i : {0u,1u,3u,4u,9u,10u,12u,13u})
				{
					uint32_t order[] = {1,3,9};
					do
					{
						auto& t = tets[count++];
						t = {{i, i+order[0], i+order[0]+order[1], i+13}};
						auto& v = t.Vertices;
						const double volume = glm::determinant(Mat(points[v[1]]-points[i],
							points[v[2]]-points[i],points[v[3]]-points[i])) / 6;
						if (volume < 0) std::swap(v[1],v[2]);
						for (auto index : v) Mass[index] += c.Density * std::abs(volume) * .25;
					} while (std::next_permutation(order, order+3));
				}
				if (!Solver.Initialize(points.data(),27,tets.data(),count,
					{c.Density,c.BulkModulus,c.ShearModulus,c.Damping}, Anchors.data(),anchor)) return false;
				RestVolume = Solver.SignedVolumeM3();
				return true;
			}

			bool Advance(const Settings& c, const glm::dmat4& world, double gravity, double dt)
			{
				const Mat basis(world);
				const Vec center(world * glm::dvec4(c.Center,1));
				const double radius = glm::length(basis[0])*c.HalfExtents.x +
					glm::length(basis[1])*c.HalfExtents.y + glm::length(basis[2])*c.HalfExtents.z;
				if (!SameShape(c,basis) || glm::length(center-PreviousCenter) > std::max(2*radius, 20*dt))
					if (!Initialize(c,basis,center)) return false;

				// Translating (not rotating) SI frame. Rigidly rotating supports move through
				// this frame. A change of root velocity applies the opposite inertial load.
				const Vec velocity = (center-PreviousCenter)/dt;
				const Vec acceleration = Vec(0,gravity*c.GravityScale,0) - (velocity-Velocity)/dt;
				const Mat inverse = glm::inverse(basis);
				const int axis = c.AnchorFace/2, a = (axis+1)%3, b = (axis+2)%3;
				const double area = 4.0 * c.HalfExtents[a] * c.HalfExtents[b]
					* glm::length(glm::cross(basis[a],basis[b]));
				const Vec pressure = glm::normalize(glm::transpose(inverse)[axis])
					* (c.AnchorFace%2 ? area : -area) * double(c.Pressure);
				std::array<Vec,27> forces;
				std::array<Vec,9> targets;
				for (size_t i=0; i<forces.size(); ++i)
					forces[i] = acceleration*Mass[i] + pressure*AreaFraction[i];
				for (size_t i=0; i<targets.size(); ++i)
					targets[i] = basis * Local[Anchors[i].Vertex];
				const auto substeps = std::max<uint32_t>(c.Substeps, uint32_t(std::ceil(dt * 30)));
				if (!Solver.Step(dt,forces.data(),27,targets.data(),9,substeps,c.Iterations)) return false;
				PreviousCenter = center;
				Velocity = velocity;
				Frame.PeakDisplacementM = 0;
				Frame.Falloff = c.Falloff;
				Frame.VolumeRatio = float(Solver.SignedVolumeM3() / RestVolume);
				for (size_t i=0; i<Local.size(); ++i)
				{
					const Vec delta = Solver.PositionsM()[i] - basis * Local[i];
					Frame.Offsets[i] = glm::vec3(inverse * delta);
					Frame.PeakDisplacementM = std::max(Frame.PeakDisplacementM, float(glm::length(delta)));
					if (!Finite(Frame.Offsets[i])) return false;
				}
				Frame.Revision = NextRevision.fetch_add(1,std::memory_order_relaxed);
				return true;
			}
		};

		struct State
		{
			State() = default;
			State(const State&) = delete;
			State& operator=(const State&) = delete;
			std::unordered_map<entt::entity,std::unique_ptr<Domain>> Active;
			double Accumulator = 0;
		};

		void Drop(entt::registry& r, entt::entity e)
		{
			if (auto* state = r.ctx().find<State>()) state->Active.erase(e);
		}

		bool CanRun(const entt::registry& r, entt::entity e)
		{
			const auto* c = r.valid(e) ? r.try_get<Settings>(e) : nullptr;
			return c && Valid(*c) && r.all_of<TransformComponent>(e)
				&& r.any_of<MeshRendererComponent,SkinnedMeshRendererComponent>(e);
		}
	}

	const LocalVolumeFrame* LocalVolumeSystem::GetFrame(const Scene& scene, entt::entity e)
	{
		const auto& r = scene.m_Registry;
		const auto* state = r.ctx().find<State>();
		if (!state || !CanRun(r,e) || !scene.IsEntityInActiveDataLayers(e)) return nullptr;
		const auto it = state->Active.find(e);
		return it == state->Active.end() ? nullptr : &it->second->Frame;
	}

	glm::vec3 LocalVolumeSystem::SampleOffset(const LocalVolumeFrame& f, const glm::vec3& point)
	{
		if (!(f.Falloff > 0) || !glm::all(glm::greaterThan(f.HalfExtents,glm::vec3(0)))) return {};
		const auto p = (point-f.Center) / f.HalfExtents;
		const float margin = 1.f - std::max({std::abs(p.x),std::abs(p.y),std::abs(p.z)});
		if (!(margin > 0) || !Finite(p)) return {};
		const auto cell = glm::ivec3(glm::greaterThanEqual(p,glm::vec3(0)));
		const auto fraction = p + 1.f - glm::vec3(cell);
		uint32_t axes[] = {0,1,2};
		std::sort(axes,axes+3,[&](auto a, auto b) { return fraction[a] > fraction[b]; });
		const auto u = fraction[axes[0]], v = fraction[axes[1]], w = fraction[axes[2]];
		const int i = cell.x + 3*cell.y + 9*cell.z;
		const auto j = i + Stride[axes[0]], k = j + Stride[axes[1]];
		return glm::smoothstep(0.f,f.Falloff,margin) * ((1-u)*f.Offsets[i] + (u-v)*f.Offsets[j]
			+ (v-w)*f.Offsets[k] + w*f.Offsets[i+13]);
	}

	void LocalVolumeSystem::FixedUpdate(Scene& scene, float dt)
	{
		if (!std::isfinite(dt) || dt <= 0 || dt > 1) return;
		auto& r = scene.m_Registry;
		auto* state = r.ctx().find<State>();
		if (state)
		{
			for (auto it = state->Active.begin(); it != state->Active.end();)
				if (!CanRun(r,it->first) || !scene.IsEntityInActiveDataLayers(it->first)) it = state->Active.erase(it);
				else ++it;
		}
		for (auto e : std::as_const(r).view<Settings>())
		{
			if (!CanRun(r,e) || !scene.IsEntityInActiveDataLayers(e)) continue;
			glm::dmat4 world(1);
			if (!ReadPose(r,e,world)) { Drop(r,e); continue; }
			if (!state)
			{
				state = &r.ctx().emplace<State>();
				r.on_destroy<Settings>().connect<&Drop>();
			}
			auto& domain = state->Active[e];
			if (!domain) domain = std::make_unique<Domain>();
			float gravity = scene.GetWorldSettings().Gravity;
			if (!std::isfinite(gravity)) gravity = PhysicsSettings::Get().Gravity;
			if (!std::isfinite(gravity)) gravity = Physics3DWorld::kGravity;
			if (!domain->Advance(r.get<Settings>(e),world,gravity,dt)) Drop(r,e);
		}
		if (state && state->Active.empty()) Clear(scene);
	}

	void LocalVolumeSystem::Preview(Scene& scene, float dt)
	{
		if (scene.IsActive() || !std::isfinite(dt) || dt <= 0) return;
		auto* state = scene.m_Registry.ctx().find<State>();
		double elapsed = (state ? state->Accumulator : PreviewStep) + std::min<double>(dt,4*PreviewStep);
		while (elapsed >= PreviewStep)
		{
			FixedUpdate(scene,float(PreviewStep));
			state = scene.m_Registry.ctx().find<State>();
			if (!state) return;
			elapsed -= PreviewStep;
		}
		if (state) state->Accumulator = elapsed;
	}

	void LocalVolumeSystem::Remove(Scene& scene, entt::entity owner) { Drop(scene.m_Registry,owner); }

	void LocalVolumeSystem::Clear(Scene& scene)
	{
		auto& r = scene.m_Registry;
		if (r.ctx().erase<State>()) r.on_destroy<Settings>().disconnect<&Drop>();
	}
}
