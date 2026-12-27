#include "World/Asset/ClothAsset.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Physics/ClothSolver.h"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace
{
	using namespace World;
	using glm::vec3;
	constexpr float Dt = 1.0f / 60.0f;

	void Require(bool condition, const char* message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	std::vector<ClothParticle> Particles(const Asset::ClothAsset& data)
	{
		std::vector<ClothParticle> particles;
		for (const auto& v : data.Vertices)
		{
			ClothParticle p;
			p.Rest = p.Position = p.Target = p.PreviousTarget = v.Position;
			p.Weights = v.Weights;
			p.UV = v.UV;
			particles.push_back(p);
		}
		return particles;
	}

	void Tick(ClothSolver& solver, ClothStep& input)
	{
		ClothSolver* solvers[] = {&solver};
		ClothStep* inputs[] = {&input};
		ClothSolver::Advance(solvers, inputs, 1, Dt);
	}

	struct Totals
	{
		double Mass = 0;
		glm::dvec3 Momentum {0};
		explicit Totals(const ClothSolver& s)
		{
			for (const auto& p : s.Particles)
			{
				Require(p.Mass > 0.0f, "unused or massless particle");
				Mass += p.Mass;
				Momentum += glm::dvec3(p.Velocity) * double(p.Mass);
			}
		}
	};

	size_t Islands(const ClothSolver& solver, std::vector<uint8_t>* supported = nullptr,
		std::vector<size_t>* labels = nullptr)
	{
		std::vector<size_t> parent(solver.Particles.size());
		std::iota(parent.begin(), parent.end(), size_t(0));
		auto root = [&](size_t i)
		{
			while (i != parent[i])
			{
				parent[i] = parent[parent[i]];
				i = parent[i];
			}
			return i;
		};
		for (size_t i = 0; i < solver.Indices.size(); i += 3)
		{
			const auto* t = solver.Indices.data() + i;
			for (int j = 0; j < 3; ++j)
				Require(t[j] < parent.size(), "invalid cut triangle index");
			parent[root(t[1])] = root(t[0]);
			parent[root(t[2])] = root(t[0]);
		}
		size_t count = 0;
		for (size_t i = 0; i < parent.size(); ++i)
			count += root(i) == i;
		if (supported)
		{
			supported->assign(parent.size(), 0);
			for (size_t i = 0; i < parent.size(); ++i)
			{
				const auto& weights = solver.Particles[i].Weights;
				if (weights.Pin >= 1.f || weights.MaxDistance <= 0.f) (*supported)[root(i)] = 1;
			}
			for (size_t i = 0; i < parent.size(); ++i) (*supported)[i] = (*supported)[root(i)];
		}
		if (labels)
		{
			labels->resize(parent.size());
			for (size_t i = 0; i < parent.size(); ++i) (*labels)[i] = root(i);
		}
		return count;
	}

	void CheckEmbedding(const ClothSolver& solver, const Asset::ClothAsset& data)
	{
		for (const auto& p : solver.Particles)
		{
			vec3 rest(0);
			glm::vec2 uv(0);
			for (int k = 0; k < 3; ++k)
			{
				Require(p.Sources[k] < data.Vertices.size(), "cut escaped original mesh");
				const auto& v = data.Vertices[p.Sources[k]];
				rest += v.Position * p.SourceWeights[k];
				uv += v.UV * p.SourceWeights[k];
			}
			Require(glm::length(p.Rest - rest) < 2e-6f && glm::length(p.UV - uv) < 2e-6f,
				"cut did not preserve skin embedding or UV");
		}
	}

	void CheckMotion(const Asset::ClothAsset& data)
	{
		auto particles = Particles(data);
		ClothSolver curtain;
		ClothStep input;
		input.Material = data.Fabric;
		input.SelfCollision = false;
		Require(curtain.Initialize(particles, data.Indices, input.Material), "could not initialize curtain");
		double area = 0;
		for (size_t i = 0; i < data.Indices.size(); i += 3)
		{
			const auto* t = data.Indices.data() + i;
			const vec3 a = particles[t[0]].Rest;
			area += 0.5 * glm::length(glm::cross(particles[t[1]].Rest - a, particles[t[2]].Rest - a));
		}
		Require(std::abs(Totals(curtain).Mass - area * data.Fabric.Density) < area * 1e-6, "area mass mismatch");
		for (int tick = 1; tick <= 12; ++tick)
		{
			for (auto& p : curtain.Particles)
			{
				p.Wind = vec3(0, 0, 3);
				if (p.Weights.Pin == 1.0f)
					p.Target.x = p.Rest.x + tick * data.Fabric.Thickness;
			}
			Tick(curtain, input);
		}
		float maxPin = 0, drift = 0;
		size_t pinned = 0, free = 0;
		for (const auto& p : curtain.Particles)
		{
			Require(std::isfinite(glm::length(p.Velocity)), "wind integration diverged");
			if (p.Weights.Pin == 1.0f)
			{
				maxPin = std::max(maxPin, glm::length(p.Position - p.Target));
				++pinned;
			}
			else
			{
				drift += p.Position.z - p.Rest.z;
				++free;
			}
		}
		Require(pinned && free && maxPin <= 0.001f, "animated rail error exceeds 1 mm");
		Require(drift / free > data.Fabric.Thickness, "deformation does not follow the wind");
		for (auto& p : particles)
		{
			p.Weights.Pin = 0.0f;
			p.Weights.MaxDistance = 1.0f;
		}
		input.Material.AirDrag = input.Material.Damping = 0.0f;
		Require(curtain.Initialize(particles, data.Indices, input.Material), "free sheet initialization failed");
		for (int i = 0; i < 6; ++i) Tick(curtain, input);
		const auto totals = Totals(curtain);
		const double vy = totals.Momentum.y / totals.Mass;
		Require(std::abs(vy - input.Gravity.y * 6 * Dt) < 0.002, "center of mass violates free fall");
		std::cout << "rail error=" << maxPin << " m, wind drift=" << drift / free << " m, gravity vy=" << vy << '\n';
	}

	// Extract an actual interior patch, retaining its metric, UV and density.
	// Its inradius defines the load and the CCD test displacement.
	struct Patch
	{
		std::vector<ClothParticle> P;
		vec3 Center, Normal;
		float Radius;
		explicit Patch(const Asset::ClothAsset& data)
		{
			const auto all = Particles(data);
			const size_t base = 3 * (data.Indices.size() / 6);
			for (int i = 0; i < 3; ++i)
			{
				P.push_back(all[data.Indices[base + i]]);
				Require(P.back().Weights.Pin == 0, "expected free interior face");
			}
			const vec3 a = P[0].Rest, b = P[1].Rest, c = P[2].Rest;
			Center = (a + b + c) / 3.0f;
			const vec3 area = glm::cross(b - a, c - a);
			Normal = glm::normalize(area);
			Radius = glm::length(area) / (glm::length(a - b) + glm::length(b - c) + glm::length(c - a));
		}
	};

	ClothStep ContactInput(const Asset::ClothAsset& data)
	{
		ClothStep input;
		input.Material = data.Fabric;
		input.Material.Damping = input.Material.AirDrag = 0.0f;
		input.Gravity = vec3(0);
		input.Substeps = 1;
		input.Iterations = 4;
		return input;
	}

	void CheckCollision(const Asset::ClothAsset& data)
	{
		const Patch patch(data);
		auto input = ContactInput(data);
		ClothSolver sheet;
		const float travel = patch.Radius * 2.0f;
		ClothCollider load;
		load.Body = 7;
		load.Radius = patch.Radius * 0.5f;
		load.OldA = patch.Center + patch.Normal * travel;
		load.CenterOfMass = load.A = patch.Center - patch.Normal * travel;
		input.Colliders.push_back(load);
		Require(sheet.Initialize(patch.P, {0, 1, 2}, input.Material), "cannot initialize contact patch");
		Tick(sheet, input);
		const vec3 center = (sheet.Particles[0].Position + sheet.Particles[1].Position + sheet.Particles[2].Position) / 3.0f;
		const float clearance = glm::dot(load.A - center, patch.Normal) - load.Radius;
		Require(clearance >= data.Fabric.Thickness - 0.0001f, "swept sphere passed through face interior");
		Require(input.Feedback.empty() && input.BodyCorrections.empty(), "one-way contact emitted a reaction");
		Require(sheet.Contact.size() == 3 && *std::min_element(sheet.Contact.begin(), sheet.Contact.end()) > 0.0f,
			"face-interior reaction failed to reach all contact weights");
		Require(sheet.Initialize(patch.P, {0, 1, 2}, input.Material), "cannot reset load test");
		const auto original = Totals(sheet);
		input.TwoWay = true;
		input.Colliders[0].InverseMass = float(1.0 / original.Mass);
		Tick(sheet, input);
		glm::dvec3 reaction(0);
		for (const auto& f : input.Feedback)
		{
			Require(f.Body == load.Body, "reaction routed to the wrong body");
			reaction += glm::dvec3(f.Impulse);
		}
		const auto after = Totals(sheet);
		Require(glm::dot(reaction, glm::dvec3(patch.Normal)) > 0.0, "missing opposite load impulse");
		Require(glm::length(after.Momentum + reaction) < 0.001 * glm::length(reaction), "two-way momentum imbalance");
		Require(input.BodyCorrections.size() == 1 && input.BodyCorrections.front().Body == load.Body,
			"missing rigid body position correction");
		const auto correction = input.BodyCorrections.front();
		const vec3 velocity = vec3(reaction) * input.Colliders[0].InverseMass;
		Require(glm::length(correction.LinearVelocity - velocity) < 1e-4f * glm::length(velocity)
			&& glm::length(correction.Translation - Dt * velocity) < 1e-4f * Dt * glm::length(velocity),
			"single-substep body motion disagrees with the opposite impulse");
		Require(sheet.Initialize(patch.P, {0, 1, 2}, input.Material), "cannot reset eccentric load test");
		const vec3 arm = patch.P[0].Rest - patch.Center;
		input.Colliders[0].CenterOfMass += arm;
		input.Colliders[0].InverseInertia = glm::mat3(float(2.0 / (original.Mass * glm::dot(arm, arm))));
		Tick(sheet, input);
		glm::dvec3 eccentric(0);
		for (const auto& f : input.Feedback) eccentric += glm::dvec3(f.Impulse);
		Require(glm::length(eccentric) > 0.0 && glm::length(eccentric) < 0.9 * glm::length(reaction),
			"off-center load ignored rotational inverse mass");
		vec3 spin(0);
		for (const auto& f : input.Feedback)
			spin += input.Colliders[0].InverseInertia * glm::cross(f.Point - input.Colliders[0].CenterOfMass, f.Impulse);
		Require(input.BodyCorrections.size() == 1 && glm::length(spin) > 0.0f
			&& glm::length(input.BodyCorrections[0].AngularVelocity - spin) < 1e-4f * glm::length(spin)
			&& glm::length(input.BodyCorrections[0].RotationVector - Dt * spin) < 1e-4f * Dt * glm::length(spin),
			"rotational feedback disagrees with angular impulse");
		input.Colliders.clear();
		Tick(sheet, input);
		Require(input.Feedback.empty() && input.BodyCorrections.empty()
			&& *std::max_element(sheet.Contact.begin(), sheet.Contact.end()) == 0.0f,
			"contact or reaction leaked across fixed steps");
		// Two real patches at distinct distances from the same load. The shared
		// body advances on one substep grid and contributes one host correction.
		ClothSolver back;
		auto lower = patch.P;
		for (auto& p : lower) p.Position -= patch.Normal * data.Fabric.Thickness;
		Require(sheet.Initialize(patch.P, {0, 1, 2}, input.Material) && back.Initialize(lower, {0, 1, 2}, input.Material),
			"cannot initialize shared rigid load");
		load.InverseMass = float(0.5 / original.Mass);
		input.Colliders.push_back(load);
		input.InterCollision = false;
		ClothStep other = input;
		other.Substeps = 2;
		ClothSolver* solvers[] = {&sheet, &back};
		ClothStep* inputs[] = {&input, &other};
		ClothSolver::Advance(solvers, inputs, 2, Dt);
		Require(!input.Feedback.empty() && !other.Feedback.empty()
			&& input.BodyCorrections.size() + other.BodyCorrections.size() == 1,
			"shared rigid body skipped a sheet or applied two corrections");
		const auto& shared = input.BodyCorrections.empty() ? other.BodyCorrections[0] : input.BodyCorrections[0];
		glm::dvec3 total(0);
		for (const auto* step : inputs)
			for (const auto& f : step->Feedback) total += glm::dvec3(f.Impulse);
		Require(shared.Body == load.Body && glm::length(shared.LinearVelocity - vec3(total) * load.InverseMass)
				< 0.001f * glm::length(shared.LinearVelocity)
			&& glm::length(Totals(sheet).Momentum + Totals(back).Momentum + total) < 0.001 * glm::length(total),
			"shared-body reaction failed conservation of momentum");
		std::cout << "swept clearance=" << clearance << " m, reaction=" << glm::length(reaction) << " Ns\n";
	}

	void CheckGrabSurfaces(const Asset::ClothAsset& data)
	{
		const Patch patch(data);
		const auto origin = patch.P[0].Position;
		const auto tangent = glm::normalize(patch.P[1].Rest - patch.P[0].Rest);
		const auto normal = patch.Normal;
		const float radius = patch.Radius * 0.5f;
		const float gap = radius + patch.P[0].Weights.Thickness * data.Fabric.Thickness;
		auto step = ContactInput(data);
		ClothSolver sheet;
		for (const auto kind : {ClothColliderKind::Sphere, ClothColliderKind::Capsule})
		{
			Require(sheet.Initialize(patch.P, {0, 1, 2}, data.Fabric), "grab contact setup failed");
			ClothCollider shape;
			shape.Kind = kind;
			shape.Radius = radius;
			const vec3 center = origin - normal * (2.0f * gap);
			const vec3 axis = kind == ClothColliderKind::Capsule ? tangent * patch.Radius : vec3(0);
			shape.OldA = shape.A = center - axis;
			shape.OldB = shape.B = center + axis;
			step.Colliders.assign(1, shape);
			// Both endpoints of the requested motion are outside. The sweep
			// crosses the entire solid and the capsule also has tangential slip.
			const vec3 target = origin - normal * (4.0f * gap) + axis * 0.5f;
			sheet.SetGrab(0, target);
			Tick(sheet, step);
			const vec3 grabbed = sheet.Particles[0].Position;
			const float span = glm::length(axis);
			// A compliant contact slides along the curved surface. Measure
			// the capsule clearance, not the infinite plane at first impact.
			const auto distance = [&](const vec3& point) {
				const vec3 d = point - center;
				return glm::length(d - tangent * std::clamp(glm::dot(tangent,d),-span,span));
			};
			Require(glm::dot(grabbed-center,normal) > 0.f && distance(grabbed) >= gap - 1.e-5f &&
				distance(grabbed) < gap + data.Fabric.Thickness && sheet.Contact[0] == 1.0f,
				"elastic handle failed to stop on the incident surface");
			const float slip = glm::dot(grabbed - origin,tangent);
			const float requested = glm::dot(target - origin,tangent);
			Require(std::abs(slip-requested) < .2f * data.Fabric.Thickness &&
				(span == 0.f || slip > .8f * requested), "contact discarded tangential grab motion");
			Require(step.Feedback.empty() && step.BodyCorrections.empty(), "one-way grab emitted impulses");
			sheet.ReleaseGrab();
			Tick(sheet, step);
			Require(distance(sheet.Particles[0].Position) >= gap - 1e-5f, "released handle entered the solid");
		}

		// A moving ball pushes one vertex towards an offset stationary ball.
		// The latter does not intersect the vertex's uncorrected trajectory.
		Require(sheet.Initialize(patch.P, {0, 1, 2}, data.Fabric), "late contact setup failed");
		ClothCollider moving, fixed;
		moving.Radius = fixed.Radius = radius;
		moving.Friction = fixed.Friction = 0.0f;
		moving.OldA = origin + normal * (2.0f * gap);
		moving.A = origin + normal * (0.5f * gap);
		fixed.OldA = fixed.A = origin + (tangent * 0.55f - normal * 1.12f) * gap;
		Require(glm::length(fixed.A - origin) > gap && glm::length(moving.A - fixed.A) > 2.0f * radius,
			"late contact fixture starts overlapped");
		step.Colliders = {moving, fixed};
		Tick(sheet, step);
		Require(glm::length(sheet.Particles[0].Position - fixed.A) >= gap - 1e-5f
			&& glm::length(sheet.Particles[0].Position - moving.A) >= gap - 1e-5f
			&& glm::dot(sheet.Particles[0].Position - origin, normal) < 0.0f,
			"a point entered a second sphere during contact projection");
	}

	void CheckBoxFeatures(const Asset::ClothAsset& data)
	{
		const Patch patch(data);
		auto step = ContactInput(data);
		const float shell = data.Fabric.Thickness;
		const auto normal = patch.Normal;
		const auto u = glm::normalize(patch.P[1].Rest - patch.P[0].Rest);
		const auto v = glm::cross(normal, u);
		const auto frame = glm::quat_cast(glm::mat3(u, v, normal));
		ClothSolver sheet;
		ClothCollider box;
		box.Kind = ClothColliderKind::Box;
		box.Body = 11;
		box.Friction = 0.0f;
		auto center = [&](const glm::quat& q, float separation)
		{
			const vec3 tip = -glm::sign(glm::conjugate(q) * normal) * box.HalfExtents;
			return patch.Center + normal * separation - q * tip;
		};
		// The only contact is a rotating box corner over the interior
		// of a real triangle. No cloth vertex lies in its sweep.
		box.HalfExtents = vec3(0.22f * patch.Radius);
		box.OldRotation = glm::angleAxis(0.45f, u) * glm::angleAxis(0.52f, v) * frame;
		box.Rotation = glm::angleAxis(0.28f, normal) * box.OldRotation;
		box.OldA = center(box.OldRotation, 2.0f * shell);
		box.CenterOfMass = box.A = center(box.Rotation, -0.5f * shell);
		for (const auto& p : patch.P)
			Require(glm::length(p.Rest - patch.Center) > 2.0f * glm::length(box.HalfExtents) + shell,
				"box corner test also touches a cloth vertex");
		auto setup = [&]()
		{
			step.Colliders.assign(1, box);
			Require(sheet.Initialize(patch.P, {0, 1, 2}, data.Fabric), "box feature setup failed");
		};
		setup();
		Tick(sheet, step);
		const auto& p = sheet.Particles;
		const vec3 face = glm::normalize(glm::cross(p[1].Position - p[0].Position, p[2].Position - p[0].Position));
		const float gap = glm::dot(box.A - p[0].Position, face)
			- glm::dot(glm::abs(glm::conjugate(box.Rotation) * face), box.HalfExtents);
		Require(gap >= shell - 0.0001f && *std::min_element(sheet.Contact.begin(), sheet.Contact.end()) > 0.0f,
			"rotating corner passed through a face interior");

		step.TwoWay = true;
		box.InverseMass = float(1.0 / Totals(sheet).Mass);
		setup();
		Tick(sheet, step);
		glm::dvec3 reaction(0);
		for (const auto& f : step.Feedback) reaction += glm::dvec3(f.Impulse);
		Require(step.BodyCorrections.size() == 1 && step.BodyCorrections.front().Body == box.Body
			&& glm::dot(glm::dvec3(normal), reaction) > 0.0
			&& glm::length(Totals(sheet).Momentum + reaction) < 0.001 * glm::length(reaction),
			"box corner failed to transfer an equal and opposite impulse");

		// A long tilted box spans the face. Its lower edge crosses two
		// cloth edges, while all eight box corners and cloth points miss.
		step.TwoWay = false;
		box.InverseMass = 0;
		const float span = std::max(glm::length(patch.P[1].Rest - patch.P[0].Rest),
			glm::length(patch.P[2].Rest - patch.P[0].Rest));
		const float half = 0.2f * patch.Radius;
		box.HalfExtents = {2.0f * span, half, half};
		box.OldRotation = box.Rotation = glm::angleAxis(0.785398163f, u) * frame;
		const float support = half * std::sqrt(2.0f);
		box.OldA = patch.Center + normal * (support + 2.0f * shell);
		box.A = patch.Center + normal * (support - 0.5f * shell);
		for (const auto& point : patch.P)
			Require(std::abs(glm::dot(point.Rest - patch.Center, v)) > support + shell,
				"box edge test also touches a cloth vertex");
		setup();
		Tick(sheet, step);
		int crossings = 0;
		for (int i = 0; i < 3; ++i)
		{
			const vec3 a = p[i].Position, b = p[(i + 1) % 3].Position;
			const float x = glm::dot(a - box.A, v), y = glm::dot(b - box.A, v);
			if (x * y >= 0.0f) continue;
			const vec3 crossing = glm::mix(a, b, x / (x - y));
			Require(glm::dot(box.A - crossing, normal) >= support + shell - 0.0001f,
				"oriented box edge crossed the interior of a cloth edge");
			++crossings;
		}
		Require(crossings == 2, "expected two incident edges");
	}

	// Clip each triangle to the four vertical side planes. Linear height
	// reaches its minimum at a clipped polygon vertex, including crossings
	// where neither a cloth point nor a table corner is inside the other.
	float TableGap(const ClothSolver& sheet, const ClothCollider& table)
	{
		float gap = std::numeric_limits<float>::max();
		const auto inverse = glm::conjugate(table.Rotation);
		for (size_t i = 0; i < sheet.Indices.size(); i += 3)
		{
			vec3 polygon[8], output[8];
			for (int k = 0; k < 3; ++k)
				polygon[k] = inverse * (sheet.Particles.at(sheet.Indices[i + k]).Position - table.A);
			int count = 3;
			for (int axis : {0, 2})
				for (float sign : {-1.0f, 1.0f})
				{
					int next = 0;
					for (int k = 0; k < count; ++k)
					{
						const vec3 a = polygon[k], b = polygon[(k + 1) % count];
						const float x = table.HalfExtents[axis] - sign * a[axis];
						const float y = table.HalfExtents[axis] - sign * b[axis];
						if (x >= 0.0f) output[next++] = a;
						if (x * y < 0.0f) output[next++] = glm::mix(a, b, x / (x - y));
					}
					std::copy_n(output, next, polygon);
					count = next;
				}
			for (int k = 0; k < count; ++k)
				gap = std::min(gap, polygon[k].y - table.HalfExtents.y);
		}
		return gap;
	}

	void CheckTable(const Asset::ClothAsset& data)
	{
		// ClothShowcase entities 030-032. The top is deliberately narrower
		// than the cloth, and its rim does not coincide with a grid line.
		auto particles = Particles(data);
		for (auto& p : particles)
		{
			p.Position += vec3(-0.5f, 0.835f, 0.0f);
			p.PreviousTarget = p.Target = p.Position;
		}
		ClothStep step;
		step.Material = data.Fabric;
		step.Substeps = 3;
		step.Iterations = 2;
		ClothCollider table;
		table.Kind = ClothColliderKind::Box;
		table.OldA = table.A = {-0.5f, 0.775f, 0.0f};
		table.HalfExtents = {0.59f, 0.045f, 0.59f};
		table.Friction = 0.65f;
		for (float yaw : {0.0f, 0.235f})
		{
			table.OldRotation = table.Rotation = glm::angleAxis(yaw, vec3(0, 1, 0));
			auto base = table;
			base.OldA = base.A = {-0.5f, 0.365f, 0.0f};
			base.HalfExtents = {0.24f, 0.365f, 0.24f};
			step.Colliders = {table, base};
			ClothSolver cloth;
			Require(cloth.Initialize(particles, data.Indices, data.Fabric), "tablecloth initialization failed");
			float lowestGap = TableGap(cloth, table);
			const float top = table.A.y + table.HalfExtents.y;
			float lowestY = top, approachSpeed = 0.0f, finalSpeed = 0.0f;
			for (int tick = 0; tick < 90; ++tick)
			{
				Tick(cloth, step);
				lowestGap = std::min(lowestGap, TableGap(cloth, table));
				finalSpeed = 0.0f;
				for (const auto& p : cloth.Particles)
				{
					const float speed = glm::length(p.Velocity);
					Require(std::isfinite(speed) && std::isfinite(glm::length(p.Position)), "nonfinite tablecloth");
					lowestY = std::min(lowestY, p.Position.y);
					finalSpeed = std::max(finalSpeed, speed);
				}
				approachSpeed = std::max(approachSpeed, finalSpeed);
			}
			Require(lowestGap > 0.25f * data.Fabric.Thickness && TableGap(cloth, table) < 1.25f * data.Fabric.Thickness,
				"table rim penetrated the cloth or the cloth floated above the support");
			const float overhang = std::abs(particles.front().Rest.x) - table.HalfExtents.x;
			Require(top - lowestY > 0.5f * overhang && finalSpeed < 0.5f * approachSpeed,
				"tablecloth did not drape and settle");
			std::cout << "table yaw=" << yaw << ", minimum face clearance=" << lowestGap << " m, final max speed="
				<< finalSpeed << " m/s\n";
		}
	}

	// Reuse the real linen cells and independent rotated supports below.
	// Only the edit budget differs. Both solvers see the same motion before
	// the first cut into the settled pile, and no ticks between the cuts.
	void CheckSleepingRecuts(const std::vector<ClothParticle>& linen, const std::vector<uint32_t>& indices,
		ClothStep step, float lift)
	{
		const auto count = static_cast<uint32_t>(step.Colliders.size());
		const float shell = step.Material.Thickness;
		const vec3 up(0,1,0);
		ClothSolver ordinary, busy;
		for (auto* s : {&ordinary, &busy})
		{
			s->Performance.AutoPerformance = s->Performance.FragmentSleep = 1;
			s->Performance.Pressure = 0.f;
			Require(s->Initialize(linen,indices,step.Material), "recut linen setup failed");
			for (uint32_t i=0; i<count; ++i)
				Require(s->Cut(linen[4*i+1].Position,linen[4*i+2].Position,shell)>0,
					"recut fixture did not release a tab");
			Require(Islands(*s)==2*count && s->ActiveFragments==count, "missing initial recut islands");
			for (int i=0; i<240 && s->SleepingFragments<count; ++i) Tick(*s,step);
			Require(s->SleepingFragments==count && !s->ActiveFragments && !s->RecycledFragments &&
				s->ActiveVertices*4<=3*s->Particles.size(), "recut pile did not settle");
			// Give the suspended material nonzero momentum, without applying
			// an impulse to the sleeping pieces or editing their velocities.
			for (auto& p : s->Particles) if (p.Weights.Pin>=1.f) p.Target += up*shell;
			Tick(*s,step);
			const Totals moving(*s);
			Require(s->SleepingFragments==count && glm::length(moving.Momentum)>moving.Mass*1.e-6,
				"moving the rail disturbed the pile or left no momentum to test");
		}
		const auto settled = busy.Particles;
		const auto asleep = busy.Resting;
		const auto initial = Totals(busy);
		const auto revision = busy.TopologyRevision;
		const auto cuts = busy.CutSegments;
		busy.Performance.Pressure = 1.f;
		auto checkRail = [&]()
		{
			for (uint32_t i=0; i<count; ++i)
			{
				const auto& p = busy.Particles[4*i+3];
				Require(p.Weights.Pin==1.f && glm::length(p.Position-p.Target)<1.e-6f &&
					p.Target==settled[4*i+3].Target, "recut displaced a suspended anchor");
			}
		};
		// The first edit rebuilds around the other sleeping islands. The
		// next two must split distinct cold triangles in their posed space.
		constexpr uint32_t recuts = 3;
		for (uint32_t k=0; k<recuts; ++k)
		{
			const uint32_t tip = 4*k;
			const auto corner = std::find(busy.Indices.begin(),busy.Indices.end(),tip);
			Require(corner!=busy.Indices.end(), "missing settled recut tip");
			const auto i = size_t(corner-busy.Indices.begin()), face = i-i%3;
			const auto b = busy.Indices[face+(i+1)%3], c = busy.Indices[face+(i+2)%3];
			const auto& box = step.Colliders[k];
			for (auto v : {tip,b,c})
			{
				const auto& p = busy.Particles[v];
				const vec3 local = glm::conjugate(box.Rotation)*(p.Position-box.A);
				Require(busy.Resting[v]==1 && ordinary.Resting[v]==1 && p.Position==settled[v].Position &&
					std::abs(local.x)<box.HalfExtents.x && std::abs(local.z)<box.HalfExtents.z &&
					local.y>box.HalfExtents.y && local.y<box.HalfExtents.y+2.f*shell,
					"recut target was not fully asleep on its own support");
			}
			const vec3 start = settled[tip].Position, end = .5f*(settled[b].Position+settled[c].Position);
			const size_t oldSize = busy.Particles.size();
			const auto segments = busy.Cut(start,end,shell);
			const auto reference = ordinary.Cut(start,end,shell);
			const auto changed = k+1;
			Require(segments==1 && reference==segments && busy.CutSegments==cuts+changed &&
				busy.TopologyRevision==revision+changed && busy.Particles.size()>oldSize &&
				Islands(busy)==2*count+changed && busy.ActiveFragments==2*changed &&
				busy.SleepingFragments==count-changed && !busy.RecycledFragments && !busy.Resting[tip],
				"sleeping recut missed, duplicated a seam or woke unrelated pieces");
			Require(busy.Indices==ordinary.Indices && busy.EdgeDamage==ordinary.EdgeDamage &&
				busy.Resting==ordinary.Resting && busy.Particles.size()==ordinary.Particles.size() &&
				busy.ActiveVertices==ordinary.ActiveVertices, "recut topology diverged from ordinary rebuild");
			const Totals after(busy);
			Require(std::abs(after.Mass-initial.Mass)<initial.Mass*1.e-6 &&
				glm::length(after.Momentum-initial.Momentum)<initial.Mass*1.e-6,
				"sleeping recut changed mass or momentum");
			for (size_t v=0; v<busy.Particles.size(); ++v)
			{
				const auto& p = busy.Particles[v];
				const auto& other = ordinary.Particles[v];
				vec3 rest(0);
				glm::vec2 uv(0);
				for (int j=0; j<3; ++j)
				{
					const auto& source = linen.at(p.Sources[j]);
					rest += source.Rest*p.SourceWeights[j];
					uv += source.UV*p.SourceWeights[j];
				}
				Require(glm::length(p.Rest-rest)<2.e-6f && glm::length(p.UV-uv)<2.e-6f &&
					p.Position==other.Position && p.Velocity==other.Velocity &&
					std::abs(p.Mass-other.Mass)<other.Mass*1.e-5f, "recut corrupted the material embedding");
				if (v<asleep.size() && asleep[v] && settled[v].Sources.x/4>k)
					Require(busy.Resting[v]==1 && p.Position==settled[v].Position && p.Velocity==vec3(0),
						"recut disturbed an untouched sleeping island");
			}
			checkRail();
		}

		// Grab a newly published lip immediately. Do not give the solver a
		// spare tick to repair missing connectivity or stale inverse masses.
		const auto grip = uint32_t(busy.Particles.size()-1);
		const vec3 from = busy.Particles[grip].Position;
		busy.SetGrab(grip,from+up*lift);
		Tick(busy,step);
		Require(!busy.GripSlipped() && !busy.Resting[grip] && busy.Particles[grip].Position.y-from.y>.25f*shell,
			"new recut lip did not respond to an immediate grab");
		busy.ReleaseGrab();
		// Both children of the first recut must still use the actual support.
		std::vector<uint8_t> supported;
		std::vector<size_t> labels;
		Require(Islands(busy,&supported,&labels)==2*count+recuts, "grabbing a recut lip changed connectivity");
		std::vector<size_t> children;
		std::vector<size_t> sizes(labels.size());
		for (size_t i=0; i<busy.Particles.size(); ++i)
			if (!supported[i] && busy.Particles[i].Sources.x/4==0)
			{
				children.push_back(i);
				++sizes[labels[i]];
			}
		// Refinement adds real bending vertices along a long cut. Verify
		// connectivity rather than assuming a fixed tessellation per child.
		Require(std::count_if(sizes.begin(), sizes.end(), [](size_t n) { return n >= 3; }) == 2 &&
			std::none_of(sizes.begin(), sizes.end(), [](size_t n) { return n == 1 || n == 2; }),
			"the first recut did not leave two independent material patches");
		auto grounded = [&]() {
			return std::all_of(children.begin(),children.end(),[&](size_t v) { return busy.Resting[v]==1; });
		};
		for (int i=0; i<180 && !grounded(); ++i) Tick(busy,step);
		Require(grounded(), "recut children never settled back on their support");
		const auto beforeDrop = busy.Particles;
		step.Colliders.erase(step.Colliders.begin());
		// Allow three free-fall times through one material thickness.
		const float dropWindow = 3.f*std::sqrt(2.f*shell/-step.Gravity.y);
		for (float t=0.f; t<dropWindow; t+=Dt) Tick(busy,step);
		for (auto v : children)
			Require(!busy.Resting[v] && beforeDrop[v].Position.y-busy.Particles[v].Position.y>shell &&
				busy.Particles[v].Velocity.y<0.f, "recut child stayed suspended after support removal");
		for (size_t v=0; v<asleep.size(); ++v)
			if (asleep[v] && settled[v].Sources.x/4>=recuts)
				Require(busy.Resting[v]==1 && busy.Particles[v].Position==settled[v].Position &&
					busy.Particles[v].Velocity==vec3(0), "support removal disturbed a distant sleeping tab");
		checkRail();
		Require(Islands(busy)==2*count+recuts && busy.TopologyRevision==revision+recuts &&
			std::abs(Totals(busy).Mass-initial.Mass)<initial.Mass*1.e-6, "recut interaction lost material");
	}

	void CheckSleepThickness(const std::vector<ClothParticle>& linen, const std::vector<uint32_t>& indices,
		ClothStep step)
	{
		ClothSolver s;
		const auto count = step.Colliders.size();
		const float shell = step.Material.Thickness;
		Require(s.Initialize(linen,indices,step.Material), "thickness fixture initialization failed");
		for (size_t k=0; k<count; ++k)
			Require(s.Cut(linen[4*k+1].Position,linen[4*k+2].Position,shell)>0,
				"thickness fixture did not release a linen tab");
		for (int i=0; i<240 && s.SleepingFragments<count; ++i) Tick(s,step);
		std::vector<size_t> labels;
		Require(Islands(s,nullptr,&labels)==2*count && s.SleepingFragments==count && s.Resting[0]==1 &&
			s.Resting[4]==1, "paint test requires two independently supported, sleeping tabs");
		const auto initial = s.Particles;
		const auto asleep = s.Resting;
		const auto revision = s.TopologyRevision;
		const auto& box = step.Colliders.front();
		auto gap = [&](const vec3& point)
		{
			const auto local = glm::conjugate(box.Rotation)*(point-box.A);
			Require(std::abs(local.x)<box.HalfExtents.x && std::abs(local.z)<box.HalfExtents.z,
				"painted linen slipped off the support");
			return local.y-box.HalfExtents.y;
		};
		// A smaller radius leaves air under an unchanged sleeping pose.
		// Then widen the skin past its old size to require an upward correction.
		for (float scale : {.5f,1.5f})
		{
			const auto before = s.Particles;
			for (size_t i=0; i<labels.size(); ++i)
				if (labels[i]==labels[0])
					s.Particles[i].Weights.Thickness = scale*initial[i].Weights.Thickness;
			for (int frame=0; frame<180; ++frame)
			{
				Tick(s,step);
				Require(s.TopologyRevision==revision && s.Particles.size()==labels.size(),
					"painting thickness changed the linen topology");
				for (size_t i=0; i<labels.size(); ++i)
					if (asleep[i] && labels[i]!=labels[0])
						Require(s.Resting[i]==1 && s.Particles[i].Position==initial[i].Position &&
							s.Particles[i].Velocity==vec3(0), "local thickness paint disturbed another sleeping tab");
				if (s.SleepingFragments==count) break;
			}
			for (size_t i=0; i<labels.size(); ++i)
				if (labels[i]==labels[0])
				{
					const float radius = shell*scale*initial[i].Weights.Thickness;
					const float old = gap(before[i].Position), now = gap(s.Particles[i].Position);
					Require(s.Resting[i]==1 && std::abs(now-radius)<.1f*radius &&
						(scale<1.f ? old-now : now-old)>.25f*shell,
						"sleeping tab did not settle at the painted contact radius");
				}
		}
	}

	void CheckFragmentSleep(const Asset::ClothAsset& data, bool thicknessOnly=false)
	{
		// Six copies of the same two-face linen cell, each clamped at its
		// far corner. A cut along the common diagonal releases one triangle.
		// Use separate supports in one solver so a global wake or a reset
		// cannot pass as a local response to any of the five stimuli.
		const Patch patch(data);
		const size_t base = 3*(data.Indices.size()/6);
		const auto* ids = data.Indices.data()+base;
		Require(base+6<=data.Indices.size() && ids[3]==ids[2] && ids[4]==ids[1],
			"expected the opposite half of the linen cell");
		auto cell = patch.P;
		cell.push_back(Particles(data).at(ids[5]));
		cell.back().Weights.Pin = 1.f;
		const vec3 x = glm::normalize(cell[1].Rest-cell[0].Rest), z = glm::cross(x,patch.Normal);
		const vec3 up(0,1,0);
		const float span = glm::length(cell[2].Rest-cell[1].Rest);
		const float shell = data.Fabric.Thickness;
		constexpr uint32_t count = 6;
		ClothStep step;
		step.Material = data.Fabric;
		std::vector<ClothParticle> particles;
		std::vector<uint32_t> indices;
		for (uint32_t k=0; k<count; ++k)
		{
			ClothCollider box;
			box.Kind = ClothColliderKind::Box;
			box.Body = k+1;
			box.OldA = box.A = {4.f*span*(float(k)-2.5f),.775f,0.f};
			box.OldRotation = box.Rotation = glm::angleAxis(.235f,up);
			box.HalfExtents = {1.5f*span,.045f,span};
			box.Friction = .65f;
			step.Colliders.push_back(box);
			for (auto p : cell)
			{
				const vec3 d = p.Rest-patch.Center;
				p.Position = box.A+up*(box.HalfExtents.y+2.5f*span)
					+vec3(glm::dot(d,x),glm::dot(d,patch.Normal),glm::dot(d,z));
				p.Target = p.PreviousTarget = p.Position;
				particles.push_back(p);
			}
			const auto i = 4*k;
			indices.insert(indices.end(),{i,i+1,i+2,i+2,i+1,i+3});
		}
		CheckSleepThickness(particles,indices,step);
		if (thicknessOnly) return;
		CheckSleepingRecuts(particles,indices,step,patch.Radius);
		// A moving limb can pass through the empty corner of a resting
		// triangle's box. Then sweep the very same limb through its interior,
		// farther than one skin from every vertex, in a single tick.
		{
			ClothStep sweep=step;
			sweep.Colliders.resize(1);
			ClothSolver tab;
			Require(tab.Initialize({particles.begin(),particles.begin()+4},{0,1,2,2,1,3},data.Fabric) &&
				tab.Cut(particles[1].Position,particles[2].Position,shell)>0,
				"could not detach the capsule witness");
			for (int i=0; i<180 && !tab.SleepingFragments; ++i) Tick(tab,sweep);
			const auto mask=tab.Resting;
			std::vector<vec3> piece;
			for (size_t i=0; i<mask.size(); ++i)
				if (mask[i]) piece.push_back(tab.Particles[i].Position);
			Require(piece.size()>=3 && tab.SleepingFragments==1, "capsule witness never settled");
			const auto& mesh=tab.Indices;
			size_t first=0;
			while (first<mesh.size() && !mask[mesh[first]]) first+=3;
			Require(first+2<mesh.size(), "sleeping linen lost its surface");
			const vec3 face[] = {tab.Particles[mesh[first]].Position,tab.Particles[mesh[first+1]].Position,
				tab.Particles[mesh[first+2]].Position};
			const vec3 centre=(face[0]+face[1]+face[2])/3.f;
			vec3 lo=centre, hi=centre;
			for (auto p : piece) { lo=glm::min(lo,p); hi=glm::max(hi,p); }
			vec3 corner=centre;
			float clearance=0.f;
			for (int i=0; i<3; ++i)
			{
				vec3 axis=glm::normalize(glm::cross(up,face[(i+1)%3]-face[i]));
				if (glm::dot(axis,centre-face[i])>0.f) axis=-axis;
				const vec3 candidate {axis.x>0.f ? hi.x : lo.x,centre.y,axis.z>0.f ? hi.z : lo.z};
				float distance=span;
				for (auto p : piece) distance=std::min(distance,glm::dot(axis,candidate-p));
				if (distance>clearance) { clearance=distance; corner=candidate; }
			}
			ClothCollider limb;
			limb.Kind=ClothColliderKind::Capsule;
			limb.Radius=shell;
			Require(clearance>limb.Radius+shell, "empty corner lacks a separating plane");
			for (const auto& p : piece)
				Require(glm::length(glm::cross(p-centre,up))>shell+limb.Radius,
					"capsule must meet the interior before any corner");
			auto move = [&](const vec3& x)
			{
				limb.OldA=x-up*(4.f*shell);
				limb.A=x+up*(3.f*shell);
				limb.OldB=limb.OldA-up*span;
				limb.B=limb.A-up*span;
				sweep.Colliders.resize(1);
				sweep.Colliders.push_back(limb);
				Tick(tab,sweep);
			};
			move(corner);
			Require(tab.Resting==mask, "a swept capsule woke linen through empty space");
			move(centre);
			float lift=0.f;
			for (size_t i=0; i<mask.size(); ++i)
				if (mask[i]) lift=std::max(lift,tab.Particles[i].Position.y-hi.y);
			Require(!tab.SleepingFragments && lift>shell,
				"an interior capsule sweep did not wake and lift the resting triangle");
		}
		// Two free pieces of the same linen resting on one another. The
		// lower one can be sliced without delivering an impulse to the top.
		// Removing their common foundation must still release both layers.
		{
			ClothStep pile = step;
			pile.Colliders.resize(1);
			const auto& base = pile.Colliders.front();
			const float floor = base.A.y+base.HalfExtents.y;
			std::vector<ClothParticle> pair(particles.begin(),particles.begin()+4);
			for (uint32_t i=0; i<4; ++i)
			{
				auto p = particles[i];
				p.Position += up*span;
				p.Target = p.PreviousTarget = p.Position;
				pair.push_back(p);
			}
			ClothSolver stack;
			stack.Performance.Pressure = 1.f;
			Require(stack.Initialize(pair,{0,1,2,2,1,3,4,5,6,6,5,7},data.Fabric) &&
				stack.Cut(pair[1].Position,pair[2].Position,shell)>0 &&
				stack.Cut(pair[5].Position,pair[6].Position,shell)>0 && Islands(stack)==4,
				"failed to release two overlapping linen triangles");
			for (int i=0; i<240 && stack.SleepingFragments<2; ++i) Tick(stack,pile);
			const auto pose = stack.Particles;
			Require(stack.SleepingFragments==2 && stack.Resting[0] && stack.Resting[4] &&
				pose[0].Position.y-floor<1.5f*shell && pose[4].Position.y-floor>2.f*shell,
				"upper linen tab was not supported by the lower one");
			const auto corner = std::find(stack.Indices.begin(),stack.Indices.end(),0u);
			Require(corner!=stack.Indices.end(), "lower tab missing");
			const auto slot = size_t(corner-stack.Indices.begin());
			const auto triangle = slot-slot%3;
			const auto b = stack.Indices[triangle+(slot+1)%3], c = stack.Indices[triangle+(slot+2)%3];
			const auto middle = .5f*(pose[b].Position+pose[c].Position);
			Require(stack.Cut(pose[0].Position,middle,.25f*shell)>0 && Islands(stack)==5 &&
				!stack.Resting[0] && stack.Resting[4] && stack.Particles[4].Position==pose[4].Position,
				"a cut in a stationary base woke the uncut upper layer");
			for (int i=0; i<15; ++i) Tick(stack,pile);
			Require(stack.Resting[4] && std::abs(stack.Particles[4].Position.y-pose[4].Position.y)<shell,
				"recutting the base lost the supported layer");
			const auto upper = stack.Particles[4].Position;
			pile.Colliders.clear();
			for (int i=0; i<6; ++i) Tick(stack,pile);
			Require(!stack.Resting[4] && !stack.Resting[0] &&
				stack.Particles[4].Position.y<upper.y-2.f*shell && stack.Particles[4].Velocity.y<0.f,
				"upper layer remained suspended after removing the foundation");
		}
		// Split one support under the middle of the real cell. Both tiles
		// overlap the resting triangle. A stable neighbour must not wake it
		// every tick, or become invisible when it subsequently moves.
		{
			ClothStep tiled = step;
			ClothCollider left = step.Colliders.front(), right = left;
			left.HalfExtents.x *= .5f;
			right.HalfExtents.x = left.HalfExtents.x;
			right.Body = count+1;
			const vec3 axis = left.Rotation*vec3(1,0,0);
			const vec3 seam = left.A;
			left.A = left.OldA = seam-axis*left.HalfExtents.x;
			right.A = right.OldA = seam+axis*right.HalfExtents.x;
			tiled.Colliders = {left,right};
			ClothSolver tab;
			Require(tab.Initialize({particles.begin(),particles.begin()+4},{0,1,2,2,1,3},data.Fabric) &&
				tab.Cut(particles[1].Position,particles[2].Position,shell)>0,
				"failed to release linen above the tile seam");
			for (int i=0; i<180 && !tab.SleepingFragments; ++i) Tick(tab,tiled);
			const auto pose = tab.Particles;
			const auto asleep = tab.Resting;
			float lo = span, hi = -span;
			for (size_t v=0; v<pose.size(); ++v)
				if (asleep[v])
				{
					const float distance = glm::dot(pose[v].Position-seam,axis);
					lo = std::min(lo,distance);
					hi = std::max(hi,distance);
				}
			Require(tab.SleepingFragments==1 && lo<-shell && hi>shell,
				"the supported triangle did not straddle both floor tiles");
			for (int i=0; i<12; ++i)
			{
				std::swap(tiled.Colliders[0],tiled.Colliders[1]);
				Tick(tab,tiled);
				Require(tab.SleepingFragments==1 && tab.Resting==asleep,
					"a second stationary support repeatedly woke a resting triangle");
				for (size_t v=0; v<pose.size(); ++v)
					if (asleep[v]) Require(tab.Particles[v].Position==pose[v].Position,
						"reordering unchanged tiles disturbed the supported triangle");
			}
			tiled.Colliders[1].A += up*(3.f*shell);
			Tick(tab,tiled);
			bool lifted = false;
			for (size_t v=0; v<pose.size(); ++v)
				if (asleep[v] && glm::dot(pose[v].Position-seam,axis)>shell)
					lifted |= tab.Particles[v].Position.y>pose[v].Position.y+shell;
			Require(!tab.SleepingFragments && lifted, "the moving tile failed to lift the supported triangle");
		}
		ClothSolver s;
		Require(s.Initialize(particles,indices,data.Fabric), "linen sleep setup failed");
		const double mass = Totals(s).Mass;
		for (uint32_t k=0; k<count; ++k)
			Require(s.Cut(particles[4*k+1].Position,particles[4*k+2].Position,shell)>0,
				"failed to release linen tab");
		Require(Islands(s)==2*count && s.ActiveFragments==count, "missing detached linen tabs");
		const auto revision = s.TopologyRevision;
		const auto cuts = s.CutSegments;
		s.Performance.FragmentSleep = 0;
		for (int i=0; i<75; ++i) Tick(s,step);
		Require(!s.SleepingFragments && s.ActiveVertices==s.Particles.size(),
			"disabled fragment sleep still froze a supported tab");
		s.Performance.FragmentSleep = 1;
		for (int i=0; i<180 && s.SleepingFragments<count; ++i) Tick(s,step);
		Require(s.SleepingFragments==count && !s.ActiveFragments && !s.RecycledFragments,
			"detached linen did not settle on the rotated supports");
		const auto resting = s.Resting;
		const auto settled = s.Particles;
		Require(resting.size()==settled.size() && s.ActiveVertices+
			std::count(resting.begin(),resting.end(),uint8_t(1))==settled.size(),
			"sleep statistics disagree with physical vertex membership");
		for (uint32_t k=0; k<count; ++k)
		{
			const auto& box = step.Colliders[k];
			const auto tip = 4*k;
			const float gap = TableGap(s,box);
			Require(resting[tip]==1 && !resting[tip+3] && particles[tip].Position.y-settled[tip].Position.y>span
				&& gap>.25f*shell && gap<1.5f*shell, "tab slept in midair or inside its support");
		}
		for (int i=0; i<12; ++i) Tick(s,step);
		for (size_t i=0; i<resting.size(); ++i)
			if (resting[i]) Require(s.Resting[i]==1 && s.Particles[i].Position==settled[i].Position &&
				s.Particles[i].Velocity==vec3(0), "a sleeping tab drifted or returned to its rest pose");
		Require(s.TopologyRevision==revision && s.CutSegments==cuts, "sleep changed the cut mesh");

		constexpr uint32_t grip=0, wind=4, drop=8, hit=12, blade=16, witness=20;
		// Use a current, actually sleeping triangle. Cut from its free tip to
		// the opposite edge. The hidden rest pose is well above this blade.
		auto corner = std::find(s.Indices.begin(),s.Indices.end(),blade);
		Require(corner!=s.Indices.end(), "missing sleeping blade target");
		const size_t index = size_t(corner-s.Indices.begin()), face = index-index%3;
		const auto& b = settled[s.Indices[face+(index+1)%3]];
		const auto& c = settled[s.Indices[face+(index+2)%3]];
		Require(s.Cut(settled[blade].Position,.5f*(b.Position+c.Position),shell)>0 &&
			s.TopologyRevision==revision+1 && s.CutSegments>cuts && Islands(s)==2*count+1 &&
			!s.Resting[blade] && s.SleepingFragments==count-1, "recut missed or woke unrelated tabs");
		Require(std::abs(Totals(s).Mass-mass)<mass*1.e-6, "recut lost material");

		s.SetGrab(grip,settled[grip].Position+up*patch.Radius);
		Require(!s.Resting[grip] && s.Resting[wind] && s.Resting[drop] && s.Resting[hit] && s.Resting[witness],
			"grab did not wake only its own detached tab");
		// At normal incidence the wind pressure exceeds the linen weight
		// per square metre. A horizontal sweep hits a different free tip.
		const float speed = std::sqrt(8.f*data.Fabric.Density*glm::length(step.Gravity)/(1.225f*data.Fabric.AirDrag));
		for (auto& p : s.Particles) if (p.Sources.x/4==wind/4) p.Wind = up*speed;
		const vec3 tip = settled[hit].Position;
		const vec3 push = glm::normalize((step.Colliders[hit/4].A-tip)*vec3(1,0,1));
		ClothCollider sphere;
		sphere.Radius = .75f*shell;
		sphere.OldA = tip-push*(sphere.Radius+3.f*shell);
		sphere.A = tip-push*(.25f*sphere.Radius);
		step.Colliders.erase(step.Colliders.begin()+drop/4);
		step.Colliders.push_back(sphere);
		Tick(s,step);
		Require(!s.Resting[grip] && s.Particles[grip].Position.y-settled[grip].Position.y>.25f*shell,
			"grab did not lift the sleeping linen");
		Require(!s.Resting[wind] && s.Particles[wind].Position.y-settled[wind].Position.y>.25f*shell,
			"updraft did not lift its sleeping tab");
		Require(!s.Resting[drop] && settled[drop].Position.y-s.Particles[drop].Position.y>.25f*shell &&
			s.Particles[drop].Velocity.y<0.f, "removed support did not release the sleeping tab into gravity");
		Require(!s.Resting[hit] && glm::dot(s.Particles[hit].Position-tip,push)>.25f*shell &&
			glm::length(s.Particles[hit].Position-sphere.A)>=sphere.Radius+.75f*shell,
			"moving sphere failed to push the sleeping tip clear in the sweep direction");
		Require(s.SleepingFragments==1 && s.Resting[witness]==1 &&
			s.Particles[witness].Position==settled[witness].Position && s.TopologyRevision==revision+1,
			"independent interaction reset the mesh or woke a distant tab");
		s.ReleaseGrab();
		// The preceding cut exported the other supported triangles as static
		// proxies. A newly painted hard constraint must own its first tick.
		auto& painted=s.Particles[witness];
		painted.Weights.Pin=1.f;
		painted.Target=painted.Position+up*shell;
		Tick(s,step);
		Require(!s.Resting[witness] && glm::length(painted.Position-painted.Target)<1.e-6f &&
			s.TopologyRevision==revision+1, "a reactivated hard pin slipped or changed topology");
		painted.Weights.Pin=0.f;
		Tick(s,step);
		Require(std::abs(Totals(s).Mass-mass)<mass*1.e-6 && Islands(s)==2*count+1,
			"restoring or clearing a pin changed the detached mesh");
		for (int i=0; i<180 && !s.Resting[witness]; ++i) Tick(s,step);
		Require(s.Resting[witness]==1,"unpinning a proxy left the supported piece awake indefinitely");
		s.Performance.FragmentSleep = 0;
		Tick(s,step);
		Require(!s.SleepingFragments && !s.Resting[witness] && s.ActiveVertices==s.Particles.size(),
			"switching sleep off did not reactivate the existing pile");
	}

	// Two independently supported scraps meet edge to edge. No moving
	// collider or grip can wake the receiver before the cloth impact.
	void CheckSleepingImpact(const Asset::ClothAsset& data, float pressure, bool gentle, bool reverse)
	{
		const Patch patch(data);
		const size_t base = 3*(data.Indices.size()/6);
		const auto* ids = data.Indices.data()+base;
		Require(base+6<=data.Indices.size() && ids[3]==ids[2] && ids[4]==ids[1],
			"missing opposite linen face for the impact test");
		auto cell = patch.P;
		cell.push_back(Particles(data).at(ids[5]));
		cell.back().Weights.Pin = 1.f;
		const auto edge = cell[1].Rest-cell[0].Rest;
		const auto along = glm::normalize(edge);
		const auto inward = glm::cross(patch.Normal,along);
		const float span = glm::distance(cell[1].Rest,cell[2].Rest);
		const float skin = data.Fabric.Thickness;
		ClothCollider floor;
		floor.Kind = ClothColliderKind::Box;
		floor.A = floor.OldA = vec3(0,-span,0);
		floor.HalfExtents = vec3(3*span,span,3*span);
		floor.Friction = 0.f;
		ClothStep step;
		step.Material = data.Fabric;
		step.Material.Damping = step.Material.AirDrag = 0.f;
		step.Colliders = {floor};
		step.Substeps = 2;
		step.SelfCollision = false;
		ClothSolver sender, receiver;
		float incident = 0.f;
		for (auto* s : {&sender,&receiver})
		{
			s->Performance.Pressure = pressure;
			const float side = s==&sender ? -1.f : 1.f;
			const float clearance = gentle ? 1.04f*skin : 3.f*skin;
			auto panel = cell;
			for (auto& p : panel)
			{
				const vec3 d = p.Rest-cell[0].Rest;
				p.Position = {side*(clearance+glm::dot(d,inward)), 2.5f*span+glm::dot(d,patch.Normal),
					side*glm::dot(d-.5f*edge,along)};
				p.Target = p.PreviousTarget = p.Position;
			}
			Require(s->Initialize(panel,{0,1,2,2,1,3},data.Fabric) &&
				s->Cut(panel[1].Position,panel[2].Position,skin)>0 && Islands(*s)==2,
				"impact test did not detach a linen triangle");
			for (int tick=0; tick<180 && !s->SleepingFragments; ++tick)
			{
				Tick(*s,step);
				if (s==&sender) incident = std::max(incident,-s->Particles[0].Velocity.y);
			}
			Require(s->Resting[0]==1 && s->SleepingFragments==1 && !s->Resting[3] &&
				std::abs(s->Particles[0].Position.y-skin)<.5f*skin,
				"impact test requires supported, sleeping linen on both sides");
		}
		const auto from = sender.Resting, to = receiver.Resting;
		const float gap = receiver.Particles[0].Position.x-sender.Particles[0].Position.x;
		Require(gap>2*skin && gap-2*skin<incident*Dt, "incident sweep does not reach the other scrap");
		auto other = step;
		ClothSolver* pair[] = {&sender,&receiver};
		ClothStep* inputs[] = {&step,&other};
		if (reverse) std::swap(pair[0],pair[1]);
		if (gentle)
		{
			// A slow grip closes the small air gap and puts a real load on
			// the neighbour. Touching it must not make the entire resting
			// receiver follow the hand. Test both contact ownership orders.
			const auto before = receiver.Particles;
			const vec3 start = sender.Particles[0].Position;
			sender.SetGrab(0,start+vec3(.35f*skin,0,0));
			ClothSolver::Advance(pair,inputs,2,Dt);
			Require(sender.LayerContacts>0 && sender.LayerContacts==receiver.LayerContacts &&
				!sender.Resting[0] && sender.Particles[0].Position.x>start.x,
				"slow grip did not actually load the neighbouring sheet");
			for (size_t i=0; i<to.size(); ++i)
				if (to[i])
					Require(receiver.Resting[i] && receiver.Particles[i].Position==before[i].Position &&
						receiver.Particles[i].Velocity==vec3(0), "gentle cross-sheet contact woke a supported scrap");
			return;
		}
		// Redirect the speed measured in the actual drop into an external
		// horizontal impulse. The frictionless floor supplies no x impulse.
		for (size_t i=0; i<from.size(); ++i)
			if (from[i]) sender.Particles[i].Velocity = vec3(incident,0,0);
		struct Motion { double Mass=0, Centre=0, Momentum=0; };
		auto measure = [](const ClothSolver& s, const std::vector<uint8_t>& tab)
		{
			Motion m;
			for (size_t i=0; i<tab.size(); ++i)
				if (tab[i])
				{
					const auto& p = s.Particles[i];
					m.Mass += p.Mass;
					m.Centre += double(p.Mass)*p.Position.x;
					m.Momentum += double(p.Mass)*p.Velocity.x;
				}
			Require(m.Mass>0, "sleeping impact lost its material mass");
			m.Centre /= m.Mass;
			return m;
		};
		const auto incoming = measure(sender,from), resting = measure(receiver,to);
		Require(resting.Momentum==0 && incoming.Momentum>0, "impact started with a moving receiver");
		ClothSolver::Advance(pair,inputs,2,Dt);
		const auto outgoing = measure(sender,from), hit = measure(receiver,to);
		Require(!sender.Resting[0] && !receiver.Resting[0] && sender.LayerContacts>0 &&
			sender.LayerContacts==receiver.LayerContacts, "sleeping receiver missed a same-tick swept impact");
		Require(hit.Centre>resting.Centre+.1f*skin && hit.Momentum>.05*incoming.Momentum &&
			outgoing.Momentum<.95*incoming.Momentum, "incident momentum did not reach the sleeping scrap");
		Require(std::abs(outgoing.Momentum+hit.Momentum-incoming.Momentum)<.05*incoming.Momentum,
			"horizontal momentum was not conserved through wake and contact");
	}

	void CheckSleepingImpact(const Asset::ClothAsset& data)
	{
		CheckSleepingImpact(data,0.f,false,false);
		for (bool reverse : {false,true})
		{
			CheckSleepingImpact(data,1.f,false,reverse);
			CheckSleepingImpact(data,1.f,true,reverse);
		}
	}

	glm::uvec3 ReleaseGrain(ClothSolver& s, const std::vector<ClothParticle>& p,
		const ClothMaterial& material, uint32_t copies, uint32_t columns = 0)
	{
		const float shell = material.Thickness, span = glm::distance(p[2].Rest,p[1].Rest);
		std::vector<ClothParticle> linen;
		std::vector<uint32_t> indices;
		if (!columns) columns = copies;
		for (uint32_t i=0; i<copies; ++i)
			for (auto vertex : p)
			{
				vertex.Position.x += 2.f*span*(i%columns);
				vertex.Position.z += 2.f*span*(i/columns);
				vertex.Target = vertex.PreviousTarget = vertex.Position;
				indices.push_back(uint32_t(linen.size()));
				linen.push_back(vertex);
			}
		Require(s.Initialize(linen,indices,material), "dust fixture initialization failed");
		const vec3 tip = p[0].Position;
		const vec3 a = glm::normalize(p[1].Position-tip), b = glm::normalize(p[2].Position-tip);
		Require(s.Cut(tip+1.25f*shell*a,tip+1.25f*shell*b,shell)>0 && Islands(s)==copies+1,
			"blade did not separate the linen grain from its larger neighbour");
		auto it = std::find(s.Indices.begin(),s.Indices.end(),0u);
		Require(it!=s.Indices.end(), "cut removed the original corner");
		const size_t face = 3*(size_t(it-s.Indices.begin())/3);
		const glm::uvec3 chip(s.Indices[face],s.Indices[face+1],s.Indices[face+2]);
		// A tangential release separates the fresh lips before touchdown.
		for (int k=0; k<3; ++k) s.Particles[chip[k]].Velocity = -glm::normalize(a+b)*(span/(12.f*Dt));
		s.Performance.DustDelay = 6.f*Dt;
		return chip;
	}

	void CheckRetiredReceiver(const Asset::ClothAsset& data, const std::vector<ClothParticle>& p,
		ClothStep step, uint32_t pixels, const glm::mat4& projection)
	{
		constexpr uint32_t copies = 4;
		const float shell = step.Material.Thickness;
		const vec3 up(0,1,0);
		ClothSolver live, retired;
		const auto chip = ReleaseGrain(live,p,step.Material,copies);
		Require(ReleaseGrain(retired,p,step.Material,copies)==chip, "dust controls cut different grains");
		auto split = [&](ClothSolver& s, uint32_t tip)
		{
			const auto revision = s.TopologyRevision;
			const auto islands = Islands(s);
			const auto mid = .5f*(s.Particles[tip+1].Position+s.Particles[tip+2].Position);
			Require(s.Resting[tip]==1 && s.Cut(s.Particles[tip].Position,mid,shell)>0 &&
				s.TopologyRevision==revision+1 && Islands(s)==islands+1 && !s.Resting[tip] &&
				s.ActiveVertices*4<=3*s.Particles.size(), "recut did not split a separate sleeping patch");
		};
		for (auto* s : {&live,&retired})
		{
			for (int i=0; i<180 && s->SleepingFragments<copies+1; ++i) Tick(*s,step);
			Require(s->SleepingFragments==copies+1 && !s->ActiveVertices && s->Resting[0]==1,
				"dust and neighbouring linen must settle before compaction");
			// The first recut compacts the other resting panels. Their next
			// sweeps establish static receivers while the grain fades.
			s->Performance.Pressure = 1.f;
			split(*s,3);
			s->ViewProjection = projection;
			s->ViewHeight = pixels;
			s->Performance.RecycleDust = s==&retired;
		}
		for (int i=0; i<60 && retired.Resting[0]!=2; ++i)
		{
			Tick(live,step);
			Tick(retired,step);
		}
		Require(retired.Resting[0]==2 && retired.RecycledFragments==1 && retired.Dust.at(0).w==0.f &&
			live.Resting[0]==1 && !live.RecycledFragments, "dust controls did not straddle retirement");
		// No intervening tick may refresh the receiver tree before this cut.
		split(retired,6);
		split(live,6);
		std::vector<ClothParticle> incoming;
		for (int k=0; k<3; ++k)
		{
			const auto v = chip[k];
			auto grain = live.Particles[v];
			Require(live.Resting[v]==1 && retired.Resting[v]==2 && retired.Dust.at(v).w==0.f &&
				grain.Position==retired.Particles[v].Position, "recut moved or revived the dust witness");
			grain.Position += up*(3.f*shell);
			grain.Target = grain.PreviousTarget = grain.Position;
			grain.Velocity = -up*(4.f*shell/Dt);
			incoming.push_back(grain);
		}
		// A second copy of the actual cut triangle crosses the grain's
		// plane. Only the receiver has a table. The probe has no other load.
		ClothSolver free, probe;
		auto flight = ContactInput(data);
		flight.Substeps = step.Substeps;
		Require(free.Initialize(incoming,{0,1,2},flight.Material), "free dust probe setup failed");
		Tick(free,flight);
		for (auto* s : {&live,&retired})
		{
			Require(probe.Initialize(incoming,{0,1,2},flight.Material), "dust impact probe setup failed");
			ClothSolver* pair[] = {s,&probe};
			ClothStep* inputs[] = {&step,&flight};
			ClothSolver::Advance(pair,inputs,2,Dt);
			for (int k=0; k<3; ++k)
			{
				const auto& from = free.Particles[k];
				const auto& hit = probe.Particles[k];
				Require(from.Position.y<incoming[k].Position.y-3.f*shell,
					"free probe never crossed the grain plane");
				if (s==&live)
					Require(probe.LayerContacts && probe.LayerContacts==live.LayerContacts &&
						hit.Position.y>from.Position.y+shell, "a live grain did not arrest the incoming linen");
				else
					Require(!probe.LayerContacts && !retired.LayerContacts && hit.Position==from.Position &&
						hit.Velocity==from.Velocity, "retired dust remained a collision receiver after a cold recut");
			}
		}
	}

	// Cross the large-pile threshold with the same real linen triangle and
	// blade as the visibility test. The tiny corner keeps changing while
	// the supported neighbours have left the settling work list.
	void CheckSleepingDustPile(const std::vector<ClothParticle>& p, ClothStep step,
		uint32_t pixels, const glm::mat4& nearView, const glm::mat4& farView)
	{
		constexpr uint32_t side = 24, count = side*side;
		const float span = glm::distance(p[2].Rest,p[1].Rest);
		auto& table = step.Colliders.front();
		const float halfWidth = span*(side-1);
		table.A.x = table.A.z = halfWidth;
		table.OldA = table.A;
		// Enclose the square of patches even in the rotated support frame.
		table.HalfExtents.x = table.HalfExtents.z = std::sqrt(2.f)*(halfWidth+2.f*span);
		ClothSolver s;
		const auto grain = ReleaseGrain(s,p,step.Material,count,side);
		s.Performance.Pressure = 1.f;
		s.Performance.RecycleDust = true;
		s.ViewHeight = pixels;
		s.ViewProjection = nearView;
		auto advance = [&](int frames) { while (frames-- > 0) Tick(s,step); };
		advance(180);
		Require(s.SleepingFragments==count+1 && !s.ActiveVertices, "linen pile did not settle on the table");
		const auto farCorner = 3*(count-1);
		const vec3 rest = s.Particles[farCorner].Position;
		s.ViewProjection = farView;
		advance(12);
		Require(s.Dust.at(0).w>0.f && s.Dust.at(0).w<1.f, "resting grain did not start fading");
		s.ViewProjection = nearView;
		advance(2);
		Require(s.Dust.at(0).w==1.f && !s.RecycledFragments, "cached pile did not cancel a visible fade");
		s.ViewProjection = farView;
		advance(90);
		Require(s.RecycledFragments==1 && s.SleepingFragments==count && s.Particles[farCorner].Position==rest,
			"retirement disturbed the large sleeping neighbours");
		for (int i=0; i<3; ++i)
			Require(s.Resting[grain[i]]==2 && s.Dust.at(grain[i]).w==0.f, "grain retirement was incomplete");
		s.SetGrab(3,s.Particles[3].Position+vec3(0,span,0));
		advance(20);
		Require(!s.Resting[3] && s.Particles[3].Position.y>rest.y+.25f*span &&
			s.Resting[farCorner]==1 && s.Particles[farCorner].Position==rest,
			"grabbing one sleeping patch failed or disturbed the opposite corner");
		s.ReleaseGrab();
		advance(120);
		Require(s.SleepingFragments==count, "released patch failed to rejoin the sleeping pile");
		step.Colliders.clear();
		advance(6);
		Require(!s.SleepingFragments && s.Particles[farCorner].Position.y<rest.y-.25f*span &&
			s.RecycledFragments==1 && s.Resting[0]==2, "cached pile floated after its support disappeared");
	}

	void CheckDustVisibility(const Asset::ClothAsset& data, bool receiverOnly=false)
	{
		// Cut a real corner slightly beyond the material skin. The other
		// side is on the same support and will also project below one pixel
		// at a distance, but its physical diameter must protect it.
		const Patch patch(data);
		auto p = patch.P;
		const vec3 up(0,1,0), x = glm::normalize(p[1].Rest-p[0].Rest), z = glm::cross(x,patch.Normal);
		const float shell = data.Fabric.Thickness, span = glm::length(p[2].Rest-p[1].Rest);
		for (auto& v : p)
		{
			const vec3 d = v.Rest-patch.Center;
			v.Position = {glm::dot(d,x),.835f,glm::dot(d,z)};
			v.Target = v.PreviousTarget = v.Position;
		}
		ClothCollider table;
		table.Kind = ClothColliderKind::Box;
		table.OldA = table.A = {0,.775f,0};
		table.OldRotation = table.Rotation = glm::angleAxis(.235f,up);
		table.HalfExtents = {.59f,.045f,.59f};
		table.Friction = .65f;
		ClothStep step;
		step.Material = data.Fabric;
		step.Colliders.push_back(table);
		const auto view = glm::lookAt(table.A+up*span*4.f,table.A,vec3(0,0,-1));
		constexpr uint32_t pixels = 1440;
		const float close = span*2.f, farSpan = span*float(pixels)*2.f;
		auto frame = [&](float height)
		{
			return glm::ortho(-height*.5f,height*.5f,-height*.5f,height*.5f,shell,8.f*span)*view;
		};
		CheckRetiredReceiver(data,p,step,pixels,frame(farSpan));
		CheckSleepingDustPile(p,step,pixels,frame(close),frame(farSpan));
		if (receiverOnly) return;
		ClothSolver s;
		const auto chip = ReleaseGrain(s,p,data.Fabric,1);
		auto advance = [&](int frames) { for (int i=0; i<frames; ++i) Tick(s,step); };
		for (int i=0; i<180 && s.SleepingFragments<2; ++i) Tick(s,step);
		Require(s.SleepingFragments==2 && s.Resting[0]==1 && s.Resting[1]==1 &&
			TableGap(s,table)>.25f*shell && TableGap(s,table)<1.5f*shell,
			"both sides of the dust cut must first settle on the table");
		vec3 lo = s.Particles[0].Position, hi = lo;
		for (int k=0; k<3; ++k)
		{
			const auto& v = s.Particles[chip[k]].Position;
			lo = glm::min(lo,v);
			hi = glm::max(hi,v);
		}
		const float diameter = glm::length(hi-lo);
		const float large = glm::distance(s.Particles[1].Position,s.Particles[2].Position);
		Require(diameter>shell && diameter<2.5f*shell && large>2.5f*shell,
			"fixture must straddle the physical dust threshold");
		Require(diameter*float(pixels)/close>2.f && large*float(pixels)/farSpan<1.f,
			"the two views do not cross the screen-space dust threshold");
		auto intact = [&]() {
			return s.RecycledFragments==0 && s.SleepingFragments==2 &&
				(s.Dust.empty() || (s.Dust.at(0).w==1.f && s.Dust.at(1).w==1.f));
		};
		s.ViewProjection = frame(farSpan);
		s.ViewHeight = 0;
		advance(48);
		Require(intact(), "missing view dimensions were treated as a subpixel projection");
		s.ViewHeight = pixels;
		// A singular projection may retain a perfectly valid homogeneous
		// depth. A missing vertical scale is not evidence of a tiny image.
		for (int i=0; i<4; ++i) s.ViewProjection[i][1] = 0.f;
		advance(48);
		Require(intact(), "zero projection scale was treated as a subpixel image");
		s.ViewProjection = frame(close);
		advance(48);
		Require(intact(), "a small but visible cloth fragment was recycled");
		s.ViewProjection = frame(farSpan);
		s.Performance.RecycleDust = 0;
		advance(48);
		Require(intact(), "disabled dust recycling still removed a sleeping fragment");
		s.Performance.RecycleDust = 1;
		advance(5);
		Require(intact(), "dust started fading before its configured delay");
		advance(12);
		Require(!s.Dust.empty() && s.Dust.at(0).w>0.f && s.Dust.at(0).w<1.f && s.Dust.at(1).w==1.f &&
			s.RecycledFragments==0, "subpixel dust did not fade independently of the large fragment");
		s.ViewProjection = frame(close);
		Tick(s,step);
		Require(intact(), "returning to a close view did not cancel the pending fade");
		s.ViewProjection = frame(farSpan);
		advance(48);
		Require(s.RecycledFragments==1 && s.SleepingFragments==1 && s.Resting[0]==2 && s.Resting[1]==1 &&
			s.Dust.at(0).w==0.f && s.Dust.at(1).w==1.f, "dust required both physical and projected smallness");
		// Rebuilding after a cut elsewhere must not revive retired geometry.
		const auto before = s.TopologyRevision;
		const vec3 centre = .5f*(s.Particles[1].Position+s.Particles[2].Position);
		const vec3 along = glm::normalize(glm::cross(up,s.Particles[1].Position-s.Particles[2].Position));
		Require(s.Cut(centre-span*along,centre+span*along,shell)>0 && s.TopologyRevision==before+1 &&
			s.RecycledFragments==1 && s.Resting[0]==2 && s.Dust.at(0).w==0.f,
			"cutting a surviving piece resurrected a previously recycled grain");
	}

	void CheckMovingSurfaces(const Asset::ClothAsset& data)
	{
		const Patch p(data);
		const vec3 a = p.P[0].Rest, b = p.P[1].Rest, c = p.P[2].Rest;
		const vec3 tangent = glm::normalize(b - a);
		const vec3 normal = p.Normal, bitangent = glm::cross(normal, tangent);
		const float span = std::max(glm::length(b - a), glm::length(c - a));
		const vec3 travel = normal * span;
		const float shell = data.Fabric.Thickness;
		ClothSolver cloth;
		auto input = ContactInput(data);
		input.Material.Friction = 1.0f;
		auto project = [&](const ClothCollider& shape)
		{
			input.Colliders.assign(1, shape);
			Require(cloth.Initialize(p.P, {0, 1, 2}, input.Material), "contact initialization failed");
			Tick(cloth, input);
			Require(*std::max_element(cloth.Contact.begin(), cloth.Contact.end()) > 0.0f, "missing moving shape contact");
		};
		ClothCollider capsule;
		capsule.Kind = ClothColliderKind::Capsule;
		capsule.Radius = p.Radius;
		capsule.OldA = a + travel;
		capsule.OldB = b + travel;
		capsule.A = a - travel;
		capsule.B = b - travel;
		project(capsule);
		for (int i = 0; i < 2; ++i)
			Require(glm::dot(capsule.A - cloth.Particles[i].Position, normal) >= capsule.Radius + shell - 0.0001f,
				"swept capsule crossed an edge");
		ClothCollider box;
		box.Kind = ClothColliderKind::Box;
		box.OldA = p.Center + travel;
		box.A = p.Center - travel;
		box.HalfExtents = vec3(2 * span, 2 * span, p.Radius);
		const auto frame = glm::quat_cast(glm::mat3(tangent, bitangent, normal));
		box.OldRotation = glm::angleAxis(-0.35f, normal) * frame;
		box.Rotation = glm::angleAxis(0.40f, normal) * frame;
		project(box);
		for (const auto& point : cloth.Particles)
		{
			const vec3 local = glm::conjugate(box.Rotation) * (point.Position - box.A);
			Require(local.z <= -box.HalfExtents.z - shell + 0.0001f, "swept rotating box missed its incident face");
		}
		ClothCollider ground;
		ground.Kind = ClothColliderKind::Triangle;
		ground.OldA = p.Center + 3.0f * (a - p.Center) + travel;
		ground.OldB = p.Center + 3.0f * (b - p.Center) + travel;
		ground.OldC = p.Center + 3.0f * (c - p.Center) + travel;
		const vec3 slide = tangent * p.Radius;
		ground.A = ground.OldA - 2.0f * travel + slide;
		ground.B = ground.OldB - 2.0f * travel + slide;
		ground.C = ground.OldC - 2.0f * travel + slide;
		auto displacement = [&]()
		{
			vec3 center(0);
			for (const auto& point : cloth.Particles)
			{
				Require(glm::dot(ground.A - point.Position, normal) >= shell - 0.0001f, "triangle sweep crossed fabric");
				center += point.Position / 3.0f;
			}
			return glm::dot(center - p.Center, tangent);
		};
		ground.Friction = 0.0f;
		project(ground);
		const float freeSlip = displacement();
		ground.Friction = 1.0f;
		project(ground);
		const float stick = displacement();
		Require(std::abs(freeSlip) < 0.0001f && std::abs(stick - p.Radius) < 0.0001f,
			"Coulomb friction failed the moving support test");
		// This support fits strictly inside the face. A point-only query from
		// cloth vertices cannot see it, even with a swept signed-distance test.
		ground.OldA = p.Center + 0.2f * (a - p.Center) + travel;
		ground.OldB = p.Center + 0.2f * (b - p.Center) + travel;
		ground.OldC = p.Center + 0.2f * (c - p.Center) + travel;
		ground.A = ground.OldA - 2.0f * travel;
		ground.B = ground.OldB - 2.0f * travel;
		ground.C = ground.OldC - 2.0f * travel;
		project(ground);
		const vec3 displaced = (cloth.Particles[0].Position + cloth.Particles[1].Position + cloth.Particles[2].Position) / 3.0f;
		Require(glm::dot(ground.A - displaced, normal) > 0, "small triangle passed through a cloth face");
	}

	void CheckLayers(const Asset::ClothAsset& data)
	{
		const Patch patch(data);
		auto a = ContactInput(data), b = ContactInput(data);
		a.CollisionGroup = 3;
		b.CollisionGroup = 2;
		auto below = patch.P, above = patch.P;
		for (auto& p : below)
			p.Weights.Pin = 1.0f;
		for (auto& p : above)
		{
			p.Position += patch.Normal * (2.0f * patch.Radius);
			p.Rest = p.Target = p.PreviousTarget = p.Position;
			p.Velocity = patch.Normal * (-4.0f * patch.Radius / Dt);
		}
		ClothSolver first, second;
		Require(first.Initialize(below, {0, 1, 2}, data.Fabric) && second.Initialize(above, {0, 1, 2}, data.Fabric),
			"could not initialize layered cloth");
		ClothSolver* pair[] = {&first, &second};
		ClothStep* inputs[] = {&a, &b};
		ClothSolver::Advance(pair, inputs, 2, Dt);
		Require(*std::max_element(first.Contact.begin(), first.Contact.end()) > 0.0f
			&& *std::max_element(second.Contact.begin(), second.Contact.end()) > 0.0f, "missing layer masks");
		auto clearance = [&](const ClothSolver& s, size_t offset)
		{
			for (size_t i = 0; i < 3; ++i)
			{
				const vec3 delta = s.Particles[offset + i].Position - patch.P[i].Position;
				Require(glm::dot(delta, patch.Normal) >= 2 * data.Fabric.Thickness - 0.0001f,
					"layer CCD failed to maintain the combined thickness");
			}
		};
		clearance(second, 0);
		Require(first.LayerContacts > 0 && first.LayerContacts == second.LayerContacts,
			"layer pressure was not reported symmetrically");
		// Keep the support's pressure history and recycle the other solver
		// with the same indices. A new generation must give exactly the same
		// result as a cold impact, including the friction displacement.
		const auto cold = second.Particles;
		Require(second.Initialize(above, {0,1,2},data.Fabric), "could not replace opposing layer");
		ClothSolver::Advance(pair,inputs,2,Dt);
		for (size_t i=0; i<cold.size(); ++i)
			Require(second.Particles[i].Position == cold[i].Position && second.Particles[i].Velocity == cold[i].Velocity,
				"contact cache referenced replaced geometry");
		b.CollisionGroup = 4;
		for (auto& p : second.Particles) p.Velocity = patch.Normal * (-patch.Radius / Dt);
		ClothSolver::Advance(pair,inputs,2,Dt);
		Require(!first.LayerContacts && !second.LayerContacts, "masked contact retained pressure");
		for (size_t i=0; i<cold.size(); ++i)
			Require(glm::dot(second.Particles[i].Position-cold[i].Position,patch.Normal) < -.9f*patch.Radius,
				"disabled layer still opposed motion");
		below.insert(below.end(), above.begin(), above.end());
		Require(first.Initialize(below, {0, 1, 2, 3, 4, 5}, data.Fabric), "could not initialize self collision");
		Tick(first, a);
		clearance(first, 3);
	}

	// Put two pieces of the actual fabric inside the contact skin with no
	// incident normal speed. Fixing an old overlap must not launch either
	// piece or spend an imaginary friction impulse on their tangential slip.
	void CheckLayerRecovery(const Asset::ClothAsset& data)
	{
		const Patch patch(data);
		auto a = ContactInput(data), b = a;
		a.Material.Friction = b.Material.Friction = 1.f;
		const auto along = glm::normalize(patch.P[1].Rest - patch.P[0].Rest);
		const float skin = data.Fabric.Thickness;
		auto lower = patch.P, upper = patch.P;
		const auto travel = .25f * skin * along;
		for (auto& p : upper)
		{
			p.Position += skin * patch.Normal;
			p.Rest = p.Target = p.PreviousTarget = p.Position;
			p.Velocity = travel / Dt;
		}
		ClothSolver first, second;
		Require(first.Initialize(lower, {0,1,2}, data.Fabric) && second.Initialize(upper, {0,1,2}, data.Fabric),
			"overlapping cloth setup failed");
		const auto momentum = Totals(second).Momentum;
		ClothSolver* pair[] = {&first,&second};
		ClothStep* inputs[] = {&a,&b};
		ClothSolver::Advance(pair,inputs,2,Dt);
		for (int i = 0; i < 3; ++i)
		{
			const auto& x = first.Particles[i];
			const auto& y = second.Particles[i];
			Require(glm::dot(y.Position - x.Position,patch.Normal) > skin,
				"overlap correction did not move the sheets apart");
			Require(glm::length(x.Velocity * Dt) < .001f * skin &&
				glm::length(y.Velocity * Dt - travel) < .001f * skin,
				"old compression launched the cloth or arrested free slip");
			const auto centerShift = (x.Position - lower[i].Position) + (y.Position - upper[i].Position);
			Require(glm::length(centerShift - travel) < .001f * skin, "overlap correction moved the centre of mass");
		}
		Require(glm::length(Totals(first).Momentum + Totals(second).Momentum - momentum) < .001 * glm::length(momentum),
			"split contact lost momentum");
		// Shared corner constraints divide the available correction. Measure
		// convergence over multiple steps instead of demanding an instant pop.
		for (int i = 1; i < 12; ++i) ClothSolver::Advance(pair,inputs,2,Dt);
		Require(first.MaxPenetration < .1f * skin && second.MaxPenetration < .1f * skin,
			"two freely sliding sheets retained their original compression");
	}

	void CheckEdgeCrossing(const Asset::ClothAsset& data)
	{
		// Rotate two copies of the same triangle around their first edges.
		// Only the two edge interiors cross. All four endpoints remain outside
		// the other triangle's swept bounds in one tangential direction.
		const Patch patch(data);
		auto fixed = patch.P, moving = patch.P;
		const vec3 midpoint = (fixed[0].Rest + fixed[1].Rest) * 0.5f;
		const vec3 u = glm::normalize(fixed[1].Rest - fixed[0].Rest);
		const vec3 v = glm::cross(patch.Normal, u);
		const vec3 offset = patch.Normal * patch.Radius;
		for (int i = 0; i < 3; ++i)
		{
			const vec3 delta = fixed[i].Rest - midpoint;
			const float x = glm::dot(delta, u), y = glm::dot(delta, v);
			auto& p = fixed[i];
			p.Position = p.Rest = p.Target = p.PreviousTarget = midpoint + u * x - patch.Normal * y;
			p.Weights.Pin = 1.0f;
			auto& q = moving[i];
			q.Position = q.Rest = q.Target = q.PreviousTarget = midpoint + v * x + patch.Normal * y + offset;
			q.Velocity = -2.0f * offset / Dt;
		}
		ClothSolver a, b;
		Require(a.Initialize(fixed, {0, 1, 2}, data.Fabric) && b.Initialize(moving, {0, 1, 2}, data.Fabric),
			"edge collision setup failed");
		auto first = ContactInput(data), second = ContactInput(data);
		ClothSolver* solvers[] = {&a, &b};
		ClothStep* inputs[] = {&first, &second};
		ClothSolver::Advance(solvers, inputs, 2, Dt);
		const vec3 end = (b.Particles[0].Position + b.Particles[1].Position) * 0.5f;
		Require(glm::dot(end - midpoint, patch.Normal) >= data.Fabric.Thickness * 2 - 1e-4f,
			"edge interiors passed through each other");
		Require(b.Contact[0] > 0 && b.Contact[1] > 0 && b.Contact[2] == 0, "unexpected edge contact stencil");
	}

	void CheckFiberAxes(const Asset::ClothAsset& data)
	{
		const Patch patch(data);
		int i = 0;
		while (i < 3 && patch.P[i].UV.y != patch.P[(i + 1) % 3].UV.y) ++i;
		Require(i < 3, "missing warp edge");
		const int j = (i + 1) % 3;
		const vec3 warp = patch.P[i].Rest - patch.P[j].Rest;
		auto residual = [&](float warpCompliance, float weftCompliance)
		{
			auto input = ContactInput(data);
			// Converge the coupled shear mode before comparing constitutive
			// residuals. Otherwise the last shear projection dominates the error.
			input.Iterations = 12;
			input.Material.WarpCompliance = warpCompliance;
			input.Material.WeftCompliance = weftCompliance;
			auto particles = patch.P;
			const vec3 axis = glm::normalize(warp);
			for (auto& p : particles)
				p.Position += axis * (glm::dot(p.Rest - patch.Center, axis) * 0.20f);
			ClothSolver cloth;
			Require(cloth.Initialize(particles, {0, 1, 2}, input.Material), "warp test setup failed");
			Tick(cloth, input);
			return std::abs(glm::length(cloth.Particles[i].Position - cloth.Particles[j].Position) - glm::length(warp));
		};
		const float rigid = residual(0.0f, 0.01f), compliant = residual(0.01f, 0.0f);
		Require(compliant > 1e-6f && rigid < 0.1f * compliant, "warp and weft compliance lost their UV axes");

		// A weight brush may change stiffness without a topology revision.
		auto input = ContactInput(data);
		input.Material.WarpCompliance = 0;
		input.Iterations = 12;
		ClothSolver live;
		Require(live.Initialize(patch.P, {0, 1, 2}, input.Material), "live weight setup failed");
		const uint64_t revision = live.TopologyRevision;
		for (auto& p : live.Particles)
		{
			p.Weights.Stiffness = 0;
			p.Weights.MaxDistance = glm::length(warp);
			p.Position += glm::normalize(warp) * (0.2f * glm::dot(p.Rest - patch.Center, glm::normalize(warp)));
		}
		auto error = [&]()
		{
			return std::abs(glm::length(live.Particles[i].Position - live.Particles[j].Position) - glm::length(warp));
		};
		const float loaded = error();
		Tick(live, input);
		Require(std::abs(error() - loaded) < 1e-6f, "zero stiffness retained a cached elastic force");
		for (auto& p : live.Particles) p.Weights.Stiffness = 1;
		Tick(live, input);
		Require(error() < 0.1f * loaded && live.TopologyRevision == revision, "stiffness edit did not reach live constraints");
	}

	void CheckFreeCorner(const Asset::ClothAsset& data)
	{
		// Extract two adjacent faces of a real cell. Pull its free tip normal to
		// the first face. Only the other three vertices are clamped, so the
		// shared edge itself never stretches.
		const auto all = Particles(data);
		const size_t first = 3 * (data.Indices.size() / 6);
		const auto* ids = data.Indices.data() + first;
		std::vector<ClothParticle> p {all[ids[0]], all[ids[1]], all[ids[2]]};
		std::vector<uint32_t> triangles {0, 1, 2};
		uint32_t tip = 0;
		for (size_t i = 0; i < data.Indices.size(); i += 3)
		{
			if (i == first) continue;
			uint32_t local[3], outside = 0, shared = 0, sum = 0;
			for (int j = 0; j < 3; ++j)
			{
				const uint32_t v = data.Indices[i + j];
				local[j] = static_cast<uint32_t>(std::find(ids, ids + 3, v) - ids);
				if (local[j] == 3) outside = v;
				else { ++shared; sum += local[j]; }
			}
			if (shared != 2) continue;
			p.push_back(all[outside]);
			triangles.insert(triangles.end(), local, local + 3);
			tip = 3 - sum;
			break;
		}
		Require(p.size() == 4 && tip < 3, "expected an adjacent face for the free corner");
		float reach = 0.0f;
		for (uint32_t i = 0; i < p.size(); ++i)
		{
			p[i].Weights.Pin = i == tip ? 0.0f : 1.0f;
			if (i < 3) reach = std::max(reach, glm::length(p[i].Rest - p[tip].Rest));
		}
		auto step = ContactInput(data);
		step.Tearing = true;
		ClothSolver cloth;
		Require(cloth.Initialize(p, triangles, data.Fabric), "cannot initialize the free corner");
		const double mass = Totals(cloth).Mass;
		const uint64_t initial = cloth.TopologyRevision;
		auto invalid = p;
		invalid[tip].Weights.Strength = std::numeric_limits<float>::quiet_NaN();
		Require(!cloth.Initialize(invalid, triangles, data.Fabric) && cloth.TopologyRevision == initial,
			"nonfinite material weights replaced the live mesh");
		Tick(cloth, step);
		Require(cloth.TornEdges == 0 && Islands(cloth) == 1, "unstressed corner detached at rest");
		const auto normal = glm::normalize(glm::cross(p[1].Rest - p[0].Rest, p[2].Rest - p[0].Rest));
		cloth.SetGrab(tip, p[tip].Position + normal * reach * (1.0f + data.Fabric.TearStrain));
		Tick(cloth, step);
		Require(cloth.TornEdges == 1 && Islands(cloth) == 2 && cloth.Indices.size() == 6,
			"overstrained free corner kept pulling on its last attachment");
		Require(std::abs(Totals(cloth).Mass - mass) < mass * 1e-6, "free corner fracture lost mass");
		const uint64_t separated = cloth.TopologyRevision;
		Tick(cloth, step);
		Require(cloth.TopologyRevision == separated && cloth.TornEdges == 1 && cloth.Particles.size() == 6,
			"an isolated triangle continued to fracture");

		// Keep the grab stationary and lower only the painted failure threshold.
		// The shorter free edge is loaded to half its original yield strain.
		Require(cloth.Initialize(p, triangles, data.Fabric), "cannot reset for live strength paint");
		const float pitch = std::min(glm::distance(p[tip].Rest, p[(tip + 1) % 3].Rest),
			glm::distance(p[tip].Rest, p[(tip + 2) % 3].Rest));
		const float ratio = 1.0f + data.Fabric.TearStrain * 0.5f;
		const float height = pitch * std::sqrt(ratio * ratio - 1.0f);
		cloth.SetGrab(tip, p[tip].Rest + normal * height);
		Tick(cloth, step);
		Require(cloth.TornEdges == 0 && Islands(cloth) == 1, "sub-yield grab broke the unpainted corner");
		const float longStrain = std::sqrt(1.0f + height * height / (reach * reach)) - 1.0f;
		for (auto& vertex : cloth.Particles)
			vertex.Weights.Strength = 0.5f * longStrain / data.Fabric.TearStrain;
		Tick(cloth, step);
		Require(cloth.TornEdges == 1 && Islands(cloth) == 2, "strength paint did not affect the next fixed step");
		Require(std::abs(Totals(cloth).Mass - mass) < mass * 1e-6, "strength paint changed the fabric mass");
	}

	void CheckParallelSupports(const Asset::ClothAsset& curtain)
	{
		// Strike different pleats in one tick. Every collider range must
		// have real face-interior work, including the last partial range.
		const auto points=Particles(curtain);
		uint32_t cols=1;
		while (cols<points.size() && points[cols].UV.y==points.front().UV.y) ++cols;
		Require(cols>=16 && points.size()%cols==0, "unexpected pleat lattice");
		const auto row=uint32_t(points.size()/cols)/2;
		ClothSolver serial, parallel;
		auto run=[&](ClothSolver& s)
		{
			Require(s.Initialize(points,curtain.Indices,curtain.Fabric), "parallel collider setup failed");
			auto step=ContactInput(curtain);
			step.TwoWay=true;
			for (uint32_t col=1; col+1<cols; col+=3)
			{
				const auto base=6*(row*(cols-1)+col);
				Require(base+3<=curtain.Indices.size(), "missing interior linen face");
				const auto* ids=curtain.Indices.data()+base;
				const vec3 a=points[ids[0]].Position, b=points[ids[1]].Position, c=points[ids[2]].Position;
				const vec3 area=glm::cross(b-a,c-a);
				const float radius=glm::length(area)/(glm::length(b-a)+glm::length(c-a)+glm::length(b-c));
				const auto n=glm::normalize(area);
				const auto center=(a+b+c)/3.f;
				ClothCollider impact;
				impact.Body=col;
				impact.Radius=radius*.5f;
				impact.OldA=center+n*(2.f*radius);
				impact.CenterOfMass=impact.A=center-n*radius;
				impact.InverseMass=2.f/(curtain.Fabric.Density*glm::length(area));
				step.Colliders.push_back(impact);
			}
			Tick(s,step);
			Require(step.BodyCorrections.size()==step.Colliders.size(), "lost an independent rigid reaction");
			for (size_t i=0; i<step.Colliders.size(); ++i)
			{
				const auto& body=step.Colliders[i];
				const auto& change=step.BodyCorrections[i];
				Require(change.Body==body.Body && glm::dot(change.LinearVelocity,body.OldA-body.A)>0.f,
					"rigid reaction opposed the wrong trajectory");
			}
			return step.BodyCorrections;
		};
		auto expected=run(serial);
		std::vector<ClothBodyCorrection> actual;
		JobSystem::Init(3);
		try { actual=run(parallel); }
		catch (...) { JobSystem::Shutdown(); throw; }
		JobSystem::Shutdown();
		Require(actual.size()==expected.size() && serial.Contact==parallel.Contact &&
			serial.ContactConstraints==parallel.ContactConstraints, "parallel rigid contact manifold changed");
		for (size_t i=0; i<expected.size(); ++i)
			Require(actual[i].Body==expected[i].Body && actual[i].Translation==expected[i].Translation &&
				actual[i].LinearVelocity==expected[i].LinearVelocity, "parallel rigid feedback changed");
		for (size_t i=0; i<points.size(); ++i)
			Require(serial.Particles[i].Position==parallel.Particles[i].Position &&
				serial.Particles[i].Velocity==parallel.Particles[i].Velocity, "parallel rigid projection changed");
		std::cout << "Serial and parallel cloth reactions match on " << actual.size() << " loaded pleats.\n";
	}

	void CheckRestingTreeParity(const Asset::ClothAsset& curtain)
	{
		// Pack opposed pairs of actual linen triangles over a frictionless
		// floor. Enough leaves to split the tree across multiple job ranges.
		const Patch patch(curtain);
		const auto edge = patch.P[1].Rest-patch.P[0].Rest;
		const auto along = glm::normalize(edge), across = glm::cross(patch.Normal,along);
		const float span = glm::distance(patch.P[1].Rest,patch.P[2].Rest);
		const float skin = curtain.Fabric.Thickness;
		constexpr uint32_t side = 46, pieces = 2*side*side;
		std::vector<ClothParticle> points;
		std::vector<uint32_t> indices;
		for (uint32_t i=0; i<pieces; ++i)
		{
			const auto tile = i/2;
			const auto centre = vec3(float(tile%side),0,float(tile/side))*4.f*span;
			const float sign = i%2 ? 1.f : -1.f;
			for (auto p : patch.P)
			{
				const auto d = p.Rest-patch.P[0].Rest;
				p.Position = centre + vec3(sign*(3.f*skin+glm::dot(d,across)),skin,sign*glm::dot(d-.5f*edge,along));
				p.Target = p.PreviousTarget = p.Position;
				p.Weights.Pin = 1.f;
				indices.push_back(uint32_t(points.size()));
				points.push_back(p);
			}
		}
		auto run = [&](ClothSolver& s)
		{
			ClothCollider floor;
			floor.Kind = ClothColliderKind::Box;
			floor.A = floor.OldA = vec3(0,-span,0);
			floor.HalfExtents = vec3(4*side*span,span,4*side*span);
			floor.Friction = 0.f;
			ClothStep step;
			step.Material = curtain.Fabric;
			step.Material.Damping = step.Material.AirDrag = 0.f;
			step.Substeps = 1;
			step.Colliders = {floor};
			Require(s.Initialize(points,indices,curtain.Fabric),"resting tree initialization failed");
			for (auto& p : s.Particles) { p.Weights.Pin = 0.f; p.Weights.MaxDistance = span; }
			s.WakePaintedSupports();
			s.Performance.Pressure = 1.f;
			for (int i=0; i<30 && s.SleepingFragments!=pieces; ++i) Tick(s,step);
			Require(s.SleepingFragments==pieces,"linen patches did not settle on the floor");
			Tick(s,step); // a primary refit with no moving leaves
			const uint32_t from = 6*(side+1)*(side/2), to = from+3;
			const auto before = s.Particles[to].Position;
			const float gap = before.x-s.Particles[from].Position.x;
			// Redirect the speed from a one-cell drop along the support.
			const float speed = std::sqrt(2.f*glm::length(step.Gravity)*span);
			Require(gap>2*skin && gap-2*skin<speed*Dt,"resting impact does not span the clearance");
			for (uint32_t i=from; i<to; ++i) s.Particles[i].Velocity.x = speed;
			Tick(s,step);
			Require(!s.Resting[from] && !s.Resting[to] && s.SleepingFragments==pieces-2 &&
				s.Particles[to].Position.x>before.x && s.Particles[to].Velocity.x>0.f,
				"impact missed its sleeping neighbour or woke an unrelated patch");
			Tick(s,step); // reuse both paths after the impact

			// Drive alternate pairs through the same measured clearance while
			// lifting one corner. Exercise parallel contact batches against
			// a mix of sleeping and moving receivers on the same sheet.
			const auto start = s.Particles[0].Position;
			s.SetGrab(0, start+vec3(speed*Dt,skin,0));
			for (uint32_t i=0; i<points.size(); i+=12)
				for (uint32_t j=0; j<3; ++j) s.Particles[i+j].Velocity.x = speed;
			Tick(s,step);
			Require(s.ActiveVertices>=512 && s.SleepingFragments && s.Particles[0].Position.x>start.x,
				"held linen did not produce a mixed moving and sleeping pile");
			for (uint32_t i=12; i<points.size(); i+=12)
				Require(!s.Resting[i+3] && s.Particles[i+3].Position.x>points[i+3].Position.x &&
					s.Particles[i+3].Velocity.x>0.f, "a swept linen pair lost its contact impulse");
			s.ReleaseGrab();
			Tick(s,step);
		};
		ClothSolver serial, parallel;
		run(serial);
		JobSystem::Init(3);
		try { run(parallel); }
		catch (...) { JobSystem::Shutdown(); throw; }
		JobSystem::Shutdown();
		Require(serial.Resting==parallel.Resting && serial.Contact==parallel.Contact &&
			serial.ContactConstraints==parallel.ContactConstraints,"parallel refit changed the resting contact set");
		for (size_t i=0; i<points.size(); ++i)
			Require(serial.Particles[i].Position==parallel.Particles[i].Position &&
				serial.Particles[i].Velocity==parallel.Particles[i].Velocity,"parallel refit changed the impact response");
		std::cout << "Serial and parallel wake paths match across " << pieces << " linen patches.\n";
	}

	void CheckPileContactParity(const Asset::ClothAsset& curtain)
	{
		CheckRestingTreeParity(curtain);
		// Release several copies of the actual pleated linen from their rails.
		// Alternate newly arriving layers with already compressed ones so
		// the same tick has both swept hits and reducible support contacts.
		const auto panel = Particles(curtain);
		const auto skin = curtain.Fabric.Thickness;
		const auto span = glm::distance(panel.front().Rest,panel.back().Rest);
		constexpr uint32_t layers = 5;
		std::vector<ClothParticle> stack;
		std::vector<uint32_t> triangles;
		for (uint32_t layer=0; layer<layers; ++layer)
		{
			const auto first = uint32_t(stack.size());
			const float depth = float(layer)-.5f*(layers-1);
			for (auto p : panel)
			{
				p.Rest.z += (depth*2.2f + (layer%2)*.4f)*skin;
				p.Position = p.Target = p.PreviousTarget = p.Rest;
				p.Velocity.z = -depth*.9f*skin/Dt;
				stack.push_back(p);
			}
			for (auto v : curtain.Indices) triangles.push_back(first+v);
		}
		auto run = [&](ClothSolver& solver, float pressure)
		{
			auto step = ContactInput(curtain);
			Require(solver.Initialize(stack,triangles,curtain.Fabric), "linen stack initialization failed");
			for (auto& p : solver.Particles)
			{
				p.Weights.Pin = 0.f;
				p.Weights.MaxDistance = span;
			}
			solver.WakePaintedSupports();
			solver.Performance.Pressure = pressure;
			const Totals before(solver);
			Tick(solver,step);
			Require(solver.ActiveFragments==layers && solver.ContactConstraints>=2048,
				"released linen did not produce a dense self-contact manifold");
			const Totals after(solver);
			Require(glm::length(after.Momentum-before.Momentum)<.01*before.Mass*skin/Dt,
				"internal pile contacts injected net momentum");
			double forward=0.;
			for (size_t i=0; i<panel.size(); ++i)
				forward += solver.Particles[i].Velocity.z;
			Require(forward<.95*panel.size()*stack.front().Velocity.z,
				"outer linen layer passed through its neighbour without slowing");
		};
		ClothSolver full, serial, parallel;
		Require(!JobSystem::IsRunning(),"pile reference unexpectedly has workers");
		run(full,0.f);
		run(serial,1.f);
		Require(serial.ContactConstraints<full.ContactConstraints,
			"linen stack did not exercise support contact reduction");
		JobSystem::Init(3);
		try { run(parallel,1.f); }
		catch (...) { JobSystem::Shutdown(); throw; }
		JobSystem::Shutdown();
		Require(serial.ContactConstraints==parallel.ContactConstraints && serial.Contact==parallel.Contact,
			"parallel reduction changed the selected contact witnesses");
		for (size_t i=0; i<stack.size(); ++i)
			Require(serial.Particles[i].Position==parallel.Particles[i].Position &&
				serial.Particles[i].Velocity==parallel.Particles[i].Velocity,
				"parallel reduction changed the pile trajectory");
		std::cout << "Dense linen contacts match on " << serial.ContactConstraints << " constraints.\n";
	}

	void CheckProjectionParity(const Asset::ClothAsset& curtain, const Asset::ClothAsset& skirt)
	{
		// Exercise both a torn, open panel and a periodic garment in the same
		// substep. Space the panels by the measured rail span.
		const auto panel = Particles(curtain);
		auto garment = Particles(skirt);
		const auto ends = std::minmax_element(panel.begin(), panel.end(),
			[](const auto& a, const auto& b) { return a.Rest.x < b.Rest.x; });
		const float span = ends.second->Rest.x - ends.first->Rest.x;
		for (auto& p : garment)
		{
			p.Rest.x += span;
			p.Position = p.PreviousTarget = p.Target = p.Rest;
		}
		const auto run = [&](ClothSolver& a, ClothSolver& b)
		{
			Require(a.Initialize(panel, curtain.Indices, curtain.Fabric)
				&& b.Initialize(garment, skirt.Indices, skirt.Fabric, true), "parallel cloth setup failed");
			const double mass = Totals(a).Mass;
			ClothStep left, right;
			left.Material = curtain.Fabric;
			right.Material = skirt.Fabric;
			left.Substeps = right.Substeps = 2;
			left.Iterations = right.Iterations = 3;
			left.Tearing = true;
			ClothSolver* solvers[] = { &a, &b };
			ClothStep* steps[] = { &left, &right };
			const uint32_t middle = static_cast<uint32_t>(panel.size() / 2);
			const float pitch = glm::distance(panel[middle].Rest, panel[middle + 1].Rest);
			a.SetGrab(middle, panel[middle].Position + vec3(0, 0, pitch * (2.0f + curtain.Fabric.TearStrain)));
			for (int frame = 0; frame < 16; ++frame)
			{
				ClothSolver::Advance(solvers, steps, 2, Dt);
				if (frame == 0) a.ReleaseGrab();
			}
			Require(a.TornEdges > 0 && a.Particles.size() > panel.size(), "parallel trajectory did not tear");
			Require(std::abs(Totals(a).Mass - mass) < mass * 1e-6, "parallel tear lost mass");
		};
		ClothSolver serial[2], parallel[2];
		Require(!JobSystem::IsRunning(), "serial reference unexpectedly has workers");
		run(serial[0], serial[1]);
		JobSystem::Init(3);
		try { run(parallel[0], parallel[1]); }
		catch (...) { JobSystem::Shutdown(); throw; }
		JobSystem::Shutdown();
		for (int i = 0; i < 2; ++i)
		{
			const auto& a = serial[i];
			const auto& b = parallel[i];
			Require(a.TornEdges == b.TornEdges && a.Indices == b.Indices && a.Particles.size() == b.Particles.size(),
				"parallel projection changed the fracture topology");
			for (size_t j = 0; j < a.Particles.size(); ++j)
				Require(a.Particles[j].Position == b.Particles[j].Position && a.Particles[j].Velocity == b.Particles[j].Velocity,
					"parallel projection changed the physical trajectory");
		}
	}

	void CheckRepeatedGrab(const Asset::ClothAsset& data)
	{
		const auto particles = Particles(data);
		uint32_t columns = 1;
		while (columns < particles.size() && particles[columns].UV.y == particles[0].UV.y) ++columns;
		const uint32_t rows = static_cast<uint32_t>(particles.size()) / columns;
		Require(columns >= 8 && rows >= 4 && columns * rows == particles.size(), "expected a curtain lattice");
		ClothSolver cloth;
		ClothStep step;
		step.Material = data.Fabric;
		step.Substeps = 3;
		step.Iterations = 2;
		step.Tearing = true;
		Require(cloth.Initialize(particles, data.Indices, data.Fabric), "repeated grab initialization failed");
		const double mass = Totals(cloth).Mass;
		double peakEnergy = 0;
		float maxDepth = 0, maxSpeed = 0;
		auto advance = [&]()
		{
			Tick(cloth, step);
			const Totals totals(cloth);
			Require(std::abs(totals.Mass - mass) < mass * 1e-6, "repeated tearing changed cloth mass");
			double energy = 0;
			for (const auto& p : cloth.Particles)
			{
				const float speed = glm::length(p.Velocity);
				Require(std::isfinite(speed) && std::isfinite(glm::length(p.Position)), "nonfinite torn cloth state");
				if (p.Weights.Pin >= 1.0f)
					Require(glm::length(p.Position - p.Target) <= 0.001f, "repeated tears displaced the support");
				maxSpeed = std::max(maxSpeed, speed);
				energy += 0.5 * p.Mass * speed * speed;
			}
			maxDepth = std::max(maxDepth, cloth.MaxPenetration);
			return energy;
		};
		const uint32_t row = rows / 4;
		const vec3 span = particles[row * columns + columns - 1].Rest - particles[row * columns].Rest;
		const vec3 travel = vec3(0.12f, -0.14f, 0.28f) * glm::length(span);
		// Replay a stress interaction using the actual span and material. The
		// handle must stay on the moving side of each duplicated corner.
		for (uint32_t stroke = 0; stroke < 3; ++stroke)
		{
			const uint32_t id = row * columns + (stroke + 1) * (columns - 1) / 4;
			const vec3 origin = cloth.Particles[id].Position;
			const uint32_t previous = cloth.TornEdges;
			for (int n = 1; n <= 9; ++n)
			{
				const vec3 target = origin + travel * (n / 9.0f);
				cloth.SetGrab(id, target);
				peakEnergy = std::max(peakEnergy, advance());
				const auto response = cloth.Particles[id].Position - origin;
				Require(!cloth.GripSlipped() && glm::dot(response, travel) > .2f * glm::dot(target-origin,travel) &&
					glm::length(cloth.Particles[id].Position-target) < .35f * glm::length(travel),
					"elastic grip did not follow the pulled side of a crack");
			}
			cloth.ReleaseGrab();
			Require(cloth.TornEdges > previous, "repeated overstrain did not propagate a crack");
			advance();
		}
		CheckEmbedding(cloth, data);
		step.Gravity = vec3(0);
		double relaxed = 0;
		for (int n = 0; n < 12; ++n) relaxed = advance();
		Require(peakEnergy > 0 && relaxed < peakEnergy, "released torn cloth failed to dissipate kinetic energy");
		Require(maxSpeed < 4.0f * glm::length(travel) / (9.0f * Dt), "a failed bond launched a fragment");
		Require(maxDepth < 2.0f * data.Fabric.Thickness, "torn layers crossed through both contact skins");
		std::cout << "repeated tears=" << cloth.TornEdges << ", peak speed=" << maxSpeed
			<< " m/s, peak depth=" << maxDepth << " m, released/loaded kinetic energy=" << relaxed / peakEnergy << '\n';
	}

	// A sideways pull stays within the nearest support's reach while
	// loading the opposite shoulder. Audit intact edges at both pins
	// independently of the solver's tether and grip caches.
	void CheckCrossShoulderGrip(const Asset::ClothAsset& data)
	{
		const auto sheet = Particles(data);
		uint32_t cols = 1;
		while (cols < sheet.size() && sheet[cols].UV.y == sheet.front().UV.y) ++cols;
		const auto rows = uint32_t(sheet.size()/cols);
		Require(cols >= 9 && rows >= 12 && cols*rows == sheet.size(), "cape grip lattice");
		const float width = glm::distance(sheet[0].Rest,sheet[cols-1].Rest);
		const float drop = glm::distance(sheet[0].Rest,sheet[(rows-1)*cols].Rest);
		const uint32_t row = rows/2;
		std::vector<vec3> stroke;
		for (uint32_t x=cols/2-2; x<=cols/2+2; ++x)
			stroke.push_back(glm::mix(sheet[row*cols+x].Rest,sheet[(row+1)*cols+x].Rest,.45f));
		for (int side : {-1,1})
		{
			ClothSolver s;
			Require(s.Initialize(sheet,data.Indices,data.Fabric), "cape shoulder setup");
			ClothStep step;
			step.Material = data.Fabric;
			step.Substeps = 2;
			step.Iterations = 3;
			step.Tearing = false;
			s.Performance.Pressure = 1.f;
			Require(s.CutStroke(stroke,.012f)>0 && Islands(s)==1, "missing connected cape slit");
			const auto cuts = s.CutSegments;
			const auto grip = (rows-4)*cols+(side<0 ? 2u : cols-3);
			for (int i=0; i<62; ++i) Tick(s,step);
			const auto start = s.Particles[grip].Position;
			const vec3 pull(side*1.1f*width,.14f*drop,.085f*drop);
			const vec3 direction = glm::normalize(pull);
			float progress = 0.f, shoulder = 0.f, extension = 0.f, settled = 0.f;
			size_t pinnedEdges = 0;
			for (int i=0; i<160; ++i)
			{
				const float t = std::min(1.f,i/42.f);
				if (i<72) s.SetGrab(grip,start+pull*(t*t*(3.f-2.f*t)));
				else if (i==72) s.ReleaseGrab();
				Tick(s,step);
				Require(!s.GripSlipped(), "ordinary diagonal drag slipped");
				if (i<72)
					progress = std::max(progress,glm::dot(s.Particles[grip].Position-start,direction));
				if (i<36 || (i>=72 && i<138)) continue;
				for (size_t j=0; j<s.Indices.size(); ++j)
				{
					const auto& a = s.Particles[s.Indices[j]];
					const auto& b = s.Particles[s.Indices[j%3==2 ? j-2 : j+1]];
					const float rest = glm::distance(a.Rest,b.Rest);
					const float length = glm::distance(a.Position,b.Position);
					Require(std::isfinite(length), "invalid loaded cape edge");
					if (i>=138) settled = std::max(settled,length-rest);
					else
					{
						if (rest>2.f*step.Material.Thickness)
							extension = std::max(extension,length/rest-1.f);
						if ((a.Weights.Pin>=1.f) != (b.Weights.Pin>=1.f))
						{
							++pinnedEdges;
							shoulder = std::max(shoulder,length-rest);
						}
					}
				}
			}
			const float remaining = glm::dot(s.Particles[grip].Position-start,direction);
			std::cout << "Cross-shoulder pull " << side << ": travel=" << progress
				<< " m, excess at pin=" << shoulder << " m, extension=" << extension
				<< ", settled excess=" << settled << " m, remaining travel=" << remaining << " m\n";
			Require(progress>.7f*glm::length(pull) && std::abs(remaining)<.2f*progress,
				"cape failed to follow and recover from a diagonal lift");
			Require(pinnedEdges && shoulder<step.Material.Thickness && extension<.12f &&
				settled<step.Material.Thickness, "diagonal grip overextended the shoulder");
			Require(s.CutSegments==cuts && !s.TornEdges && Islands(s)==1, "diagonal lift changed cape topology");
		}
	}

	// Leave one cell at the selvage, or two cells between two opposed cuts.
	// A pin-to-palm chord alone says nothing about the load below that cut.
	void CheckNotchLoad(const Asset::ClothAsset& data)
	{
		const auto sheet = Particles(data);
		uint32_t columns = 1;
		while (columns < sheet.size() && sheet[columns].UV.y == sheet[0].UV.y) ++columns;
		const auto rows = uint32_t(sheet.size()/columns);
		Require(columns >= 9 && rows >= 12 && columns*rows == sheet.size(), "invalid cape lattice");
		const auto row = rows/2;
		const float drop = glm::distance(sheet.front().Rest,sheet[(rows-1)*columns].Rest);
		const float pitch = glm::distance(sheet[row*columns].Rest,sheet[row*columns+1].Rest);
		for (int test = 0; test < 4; ++test)
		{
			const bool center = test == 1;
			const uint32_t column = center ? columns/2 : 1;
			const auto grip = (row-2)*columns+column;
			ClothStep step;
			step.Material = data.Fabric;
			step.Substeps = 2;
			step.Iterations = 3;
			step.Tearing = test >= 2;
			step.LocalTearLimit = test == 2 ? .16f : 0.f;
			ClothSolver s;
			Require(s.Initialize(sheet,data.Indices,data.Fabric), "cape notch setup");
			const double initial = Totals(s).Mass;
			auto slit = [&](uint32_t first, uint32_t end)
			{
				std::vector<vec3> path;
				for (uint32_t i = first; i <= end; ++i)
					path.push_back(glm::mix(sheet[row*columns+i].Rest,sheet[(row+1)*columns+i].Rest,.53f));
				Require(s.CutStroke(path,.012f)>0, "blade did not leave a real notch");
			};
			if (center) slit(0,column-1);
			slit(center ? column+1 : column,columns-1);
			Require(Islands(s)==1, "partial blade stroke detached the panel");
			const auto cuts = s.CutSegments;
			auto hem = [&]
			{
				double sum = 0., mass = 0.;
				for (const auto& p : s.Particles)
					if (p.UV.y > .7f) { sum += double(p.Mass)*p.Position.y; mass += p.Mass; }
				return float(sum/mass);
			};
			for (int i = 0; i < 75; ++i) Tick(s,step);
			const auto start = s.Particles[grip].Position;
			const float rest = hem();
			float stretch = 0.f;
			const auto middle = glm::mix(sheet[row*columns+column].Rest,sheet[(row+1)*columns+column].Rest,.53f);
			size_t samples = 0;
			for (int i = 1; i <= 120; ++i)
			{
				s.SetGrab(grip,start + (drop*std::min(i/35.f,1.f))*vec3(-.18f,.56f,.12f));
				Tick(s,step);
				if (i <= 90 || step.Tearing) continue;
				for (size_t k = 0; k < s.Indices.size(); ++k)
				{
					const auto& a = s.Particles[s.Indices[k]];
					const auto& b = s.Particles[s.Indices[k%3 == 2 ? k-2 : k+1]];
					if (glm::distance(a.Rest,middle) > 2.f*pitch) continue;
					stretch = std::max(stretch,glm::distance(a.Position,b.Position)/glm::distance(a.Rest,b.Rest)-1.f);
					++samples;
				}
			}
			const auto rise = s.Particles[grip].Position.y-start.y;
			const auto carried = hem()-rest;
			std::cout << "Load path " << test << ": lift=" << rise << " lower panel=" << carried
				<< " m, peak neck extension=" << stretch << ", torn=" << s.TornLength << " m, islands=" << Islands(s) << '\n';
			Require(s.CutSegments==cuts && std::abs(Totals(s).Mass-initial)<initial*1.e-6, "lost cut or material under load");
			if (!step.Tearing)
			{
				Require(samples && stretch<=.10f && Islands(s)==1 && !s.TornEdges, "intact neck stretched or tore");
				Require(rise>2.f*pitch && carried>.7f*rise && std::abs(carried-rise)<pitch, "grip failed to lift lower panel");
			}
			else if (step.LocalTearLimit>0.f)
				Require(s.TornEdges && s.TornLength<=step.LocalTearLimit && Islands(s)==1, "local notch tear escaped limit");
			else
				Require(s.TornEdges && Islands(s)>1 && carried < -drop, "overloaded notch failed to release its load");
			s.ReleaseGrab();
			if (step.Tearing) continue;
			for (int i=0; i<210; ++i) Tick(s,step);
			Require(s.CutSegments==cuts && std::abs(hem()-rest)<pitch, "released neck failed to settle");
		}
	}

	void CheckCutLipMotion(const Asset::ClothAsset& data)
	{
		const auto sheet = Particles(data);
		uint32_t columns = 1;
		while (columns < sheet.size() && sheet[columns].UV.y == sheet[0].UV.y) ++columns;
		const auto row = uint32_t(sheet.size()/columns)/2;
		ClothStep input;
		input.Material = data.Fabric;
		input.Substeps = 2;
		input.Iterations = 3;
		input.Tearing = true;
		ClothSolver s;
		Require(s.Initialize(sheet,data.Indices,data.Fabric,false,true), "cut linen setup");
		std::vector<vec3> path;
		for (uint32_t i=1; i<columns; ++i)
			path.push_back(glm::mix(sheet[row*columns+i].Rest,sheet[(row+1)*columns+i].Rest,.53f));
		Require(s.CutStroke(path,.012f)>0 && Islands(s)==1, "missing curtain notch");
		const auto vertices = s.Particles.size();
		std::vector<vec3> last(vertices);
		float early = 0.f, late = 0.f;
		// A lip can swing slowly under gravity. Track the per-step velocity
		// reversal of individual new corners rather than the panel's speed.
		for (int tick=0; tick<420; ++tick)
		{
			Tick(s,input);
			Require(s.Particles.size()==vertices, "stationary notch kept fracturing");
			for (size_t i=sheet.size(); i<vertices; ++i)
			{
				const auto v = s.Particles[i].Velocity;
				const float displacement = glm::length(v-last[i])*Dt;
				Require(std::isfinite(displacement), "non-finite lip motion");
				if (tick<90) early = std::max(early,displacement);
				if (tick>=360) late = std::max(late,displacement);
				last[i] = v;
			}
		}
		std::cout << "Linen lip peak second difference " << early << " -> " << late << " m\n";
		Require(early>data.Fabric.Thickness && late<.1f*data.Fabric.Thickness && late<.05f*early,
			"persistent high-frequency oscillation of the cut lip");
	}

	// Pull across the remaining bridge, not along the uncut length of the
	// panel. Check rendered positions as well as virtual material traction:
	// a triangulation diagonal may carry load but never qualify as a tear.
	void CheckCutRelease(const Asset::ClothAsset& data)
	{
		const auto sheet = Particles(data);
		uint32_t columns = 1;
		while (columns < sheet.size() && sheet[columns].UV.y == sheet.front().UV.y) ++columns;
		Require(columns >= 5 && sheet.size() % columns == 0 && sheet.size() / columns >= 4, "curtain lattice");
		const auto row = uint32_t(sheet.size() / columns) / 2, middle = columns / 2;
		const float span = glm::distance(sheet.front().Rest, sheet[columns-1].Rest);
		for (int test = 0; test < 6; ++test)
		{
			ClothStep input;
			input.Material = data.Fabric;
			input.Substeps = 2;
			input.Iterations = 3;
			input.Tearing = test % 3 != 0;
			input.LocalTearLimit = test % 3 == 1 ? .16f : 0.f;
			ClothSolver cloth;
			cloth.Performance.Pressure = 1.f;
			Require(cloth.Initialize(sheet, data.Indices, data.Fabric, false, true), "curtain bridge setup");
			const double mass = Totals(cloth).Mass;
			auto slit = [&](uint32_t first, uint32_t last, float t)
			{
				std::vector<vec3> path;
				for (auto x = first; x <= last; ++x)
				{
					const auto i = row * columns + x;
					path.push_back(glm::mix(sheet[i].Rest, sheet[i+columns].Rest, t));
				}
				Require(cloth.CutStroke(path, .012f) > 0, "blade missed one side of the bridge");
			};
			slit(0, middle-1, .47f);
			slit(middle+1, columns-1, test >= 3 ? .79f : .47f);
			Require(Islands(cloth) == 1, "cut must leave one load path");
			const auto grip = (row+1)*columns + middle;
			const vec3 start = cloth.Particles[grip].Position;
			std::vector<vec3> older;
			float ratio = 0, peak = 0, late = 0, travel = 0;
			constexpr int release = 57;
			for (int tick = 0; tick < release + 600; ++tick)
			{
				if (tick >= 4 && tick < release)
					cloth.SetGrab(grip, start + span * std::min(1.f, (tick-3)/32.f) * vec3(-1.3f, .06f, .02f));
				if (tick == release) cloth.ReleaseGrab();
				Tick(cloth, input);
				if (tick < release)
					travel = std::max(travel, start.x - cloth.Particles[grip].Position.x);
				for (size_t k = 0; k < cloth.Indices.size(); ++k)
				{
					const auto& a = cloth.Particles[cloth.Indices[k]];
					const auto& b = cloth.Particles[cloth.Indices[k%3 == 2 ? k-2 : k+1]];
					const float len = glm::distance(a.Position,b.Position), rest = glm::distance(a.Rest,b.Rest);
					Require(std::isfinite(len) && rest > 0, "invalid bridge geometry");
					ratio = std::max(ratio, len / rest);
					peak = std::max(peak, len - rest);
				}
				if (tick < release + 539) continue;
				if (older.empty()) older.resize(cloth.Particles.size());
				Require(older.size() == cloth.Particles.size(), "free crack growth after release");
				for (size_t i = 0; i < older.size(); ++i)
				{
					const auto& p = cloth.Particles[i];
					// Ignore pieces that have fallen completely out of the
					// fixture. There is no floor in this solver-only test.
					if (tick >= release + 540 && p.Position.y > sheet.back().Rest.y - span)
						late = std::max(late, glm::length(p.Position - 2.f*p.Previous + older[i]));
					older[i] = p.Previous;
				}
			}
			const auto pieces = Islands(cloth);
			std::cout << "Slit pull " << test << ": travel=" << travel << " ratio=" << ratio
				<< " excess=" << peak << " m late=" << late << " m pieces=" << pieces
				<< " tear=" << cloth.TornLength << " m\n";
			Require(travel > span / columns, "grip did not move the cloth");
			Require(ratio < 2.f && peak < .5f * span / (columns-1), "cut sprouted a long spike");
			Require(late < .5f * data.Fabric.Thickness, "hanging cut keeps chattering after ten seconds");
			Require(std::abs(Totals(cloth).Mass - mass) < mass * 1.e-6, "bridge lost fabric");
			if (!input.Tearing) Require(!cloth.TornEdges && pieces == 1, "protected bridge split");
			else if (input.LocalTearLimit > 0)
				Require(cloth.TornEdges && cloth.TornLength <= input.LocalTearLimit + 1.e-6f && pieces == 1,
					"local damage did not arrest");
			else Require(cloth.TornEdges && pieces > 1, "unrestricted pull failed to detach cloth");
		}
	}

	// Open slits, acute tips and a long hanging tongue on the pleated
	// ClothShowcase curtain. Sample the material surface, not a flat plane.
	void CutLinenSlits(ClothSolver& cloth, const std::vector<ClothParticle>& sheet)
	{
		constexpr int cols = 29;
		Require(sheet.size() == cols*cols && sheet[cols].UV.y > sheet[0].UV.y, "showcase curtain grid changed");
		auto point = [&](float x, float y)
		{
			const int i = std::min(cols-2, int(x)), j = std::min(cols-2, int(y));
			const int v = i + j*cols;
			return glm::mix(glm::mix(sheet[v].Rest, sheet[v+1].Rest, x-i),
				glm::mix(sheet[v+cols].Rest, sheet[v+cols+1].Rest, x-i), y-j);
		};
		auto cut = [&](float x, float y, float endX, float endY)
		{
			std::vector<vec3> path;
			const int n = int(std::max(std::abs(x-endX), std::abs(y-endY))*1.5f) + 1;
			for (int i = 0; i <= n; ++i)
			{
				const float t = float(i)/n;
				path.push_back(point(x+t*(endX-x), y+t*(endY-y)));
			}
			Require(cloth.CutStroke(path, .012f) > 0, "stroke missed pleated curtain");
		};
		cut(28, 8.1f, 24.15f, 8.68f);
		cut(28, 14.3f, 20.45f, 16.74f);
		cut(4.05f, 8.85f, 15.48f, 7.18f);
		cut(11.8f, 12.4f, 18.24f, 10.2f);
		cut(0, 11.05f, 8.75f, 12.17f);
		cut(8.5f, 12.7f, 14.1f, 22.95f);
		cut(14.1f, 22.95f, 22.04f, 15.87f);
		cut(23.35f, 17.01f, 27.1f, 21.1f);
		cut(27.1f, 21.1f, 26.5f, 28.f);
	}

	// The same damaged curtain must take four physical substeps alone
	// and next to a held curtain with a disjoint collision mask.
	void CheckIndependentGrip(const Asset::ClothAsset& data)
	{
		const auto linen = Particles(data);
		ClothSolver held, together, alone;
		for (auto* s : {&held, &together, &alone})
		{
			s->Performance.Pressure = 1.f;
			Require(s->Initialize(linen,data.Indices,data.Fabric,false,true), "grip isolation setup failed");
			CutLinenSlits(*s,linen);
			Require(s->CutSegments >= 9 && s->Particles.size() > linen.size(), "missing real slit geometry");
		}
		ClothStep a;
		a.Material = data.Fabric;
		a.Substeps = 4;
		a.Iterations = 3;
		a.CollisionGroup = 1;
		auto b = a;
		b.CollisionGroup = 2;
		auto single = b;
		ClothSolver* pair[] = {&held,&together};
		ClothStep* steps[] = {&a,&b};
		// Co-locate the cloths deliberately. Only their collision masks
		// exclude interaction, and they share no rigid body.
		constexpr uint32_t grab = 3*29+14;
		const auto start = held.Particles[grab].Position;
		const float pitch = glm::distance(start,held.Particles[grab+1].Position);
		held.SetGrab(grab,start+vec3(0,0,pitch));
		const auto initial = alone.Particles;
		float travel = 0.f;
		for (int tick=0; tick<4; ++tick)
		{
			if (tick==2) held.ReleaseGrab();
			Tick(alone,single);
			ClothSolver::Advance(pair,steps,2,Dt);
			if (tick<2)
				Require(!held.GripSlipped() && held.EffectiveSubsteps()==1,
					"damaged curtain did not enter the held one-step path");
			if (tick==1)
				Require(held.Particles[grab].Position.z > start.z + data.Fabric.Thickness,
					"grip did not move the damaged linen toward its target");
			Require(alone.EffectiveSubsteps()==single.Substeps && together.EffectiveSubsteps()==single.Substeps &&
				together.EffectiveIterations()==alone.EffectiveIterations() && !held.LayerContacts && !together.LayerContacts,
				"independent grip or release changed another collision group's precision");
			Require(together.Indices==alone.Indices && together.EdgeDamage==alone.EdgeDamage &&
				together.Particles.size()==alone.Particles.size() && alone.Particles.size()==initial.size(),
				"independent grip changed the other curtain's slit topology");
			for (size_t i=0; i<initial.size(); ++i)
			{
				const auto& p = together.Particles[i];
				const auto& ref = alone.Particles[i];
				Require(p.Position==ref.Position && p.Velocity==ref.Velocity,
					"independent grip changed the other curtain's physical trajectory");
				if (!ref.Weights.Pin) travel = std::max(travel,glm::distance(ref.Position,initial[i].Position));
			}
		}
		Require(travel>data.Fabric.Thickness, "independent reference curtain did not move");
	}

	void CheckHangingLips(const Asset::ClothAsset& data)
	{
		const auto sheet = Particles(data);
		constexpr int cols = 29;
		for (int test = 0; test < 4; ++test)
		{
			const bool pressure = test < 2, breeze = (test & 1) != 0;
			ClothSolver cloth;
			ClothStep input;
			input.Material = data.Fabric;
			input.Tearing = true;
			input.Substeps = pressure ? 1 : 2;
			input.Iterations = pressure ? 2 : 3;
			cloth.Performance.Pressure = pressure ? 1.f : 0.f;
			Require(cloth.Initialize(sheet, data.Indices, data.Fabric, false, true), "slit setup");
			const double mass = Totals(cloth).Mass;
			CutLinenSlits(cloth,sheet);
			// Fixture coordinates relative to the rod (entity 007). The floor
			// is at world zero and entity 011 supplies the studio cross breeze.
			ClothCollider floor;
			floor.Kind = ClothColliderKind::Box;
			floor.A = floor.OldA = vec3(0, -1.88f, 0);
			floor.HalfExtents = {3, .1f, 3};
			floor.Friction = .5f;
			input.Colliders = {floor};
			float peak = 0, low = 1.e9f, high = -1.e9f;
			double rms = 0;
			std::vector<uint8_t> supported;
			std::vector<vec3> older;
			uint64_t revision = 0;
			constexpr int samples = 120;
			for (int tick = 0; tick < 600; ++tick)
			{
				if (breeze)
					for (auto& p : cloth.Particles)
					{
						const float r = glm::length(p.Position + vec3(.31f, .58f, -.09f)) / 3.5f;
						const float speed = 2.35f * std::pow(std::max(0.f, 1.f-r), 1.25f)
							* (1.f + .14f * std::sin(tick*Dt*2.8f - 4.f*r));
						p.Wind = glm::normalize(vec3(.64f, .07f, .77f)) * speed;
					}
				Tick(cloth, input);
				if (tick < 600-samples-1) continue;
				if (older.empty())
				{
					Islands(cloth, &supported);
					older.reserve(supported.size());
					for (const auto& p : cloth.Particles) older.push_back(p.Previous);
					revision = cloth.TopologyRevision;
					continue;
				}
				Require(revision == cloth.TopologyRevision && older.size() == cloth.Particles.size(),
					"unforced crack still growing after eight seconds");
				double square = 0, weight = 0;
				for (size_t i = 0; i < older.size(); ++i)
				{
					if (!supported[i]) continue;
					const auto& p = cloth.Particles[i];
					const float d = glm::length(p.Position - 2.f*p.Previous + older[i]);
					Require(std::isfinite(d), "invalid suspended lip");
					older[i] = p.Previous;
					peak = std::max(peak, d);
					square += p.Mass*d*d;
					weight += p.Mass;
				}
				Require(weight > mass*.25 && supported[8*cols+28], "lost suspended test region");
				rms += std::sqrt(square/weight);
				const float z = cloth.Particles[8*cols+28].Position.z;
				low = std::min(low, z);
				high = std::max(high, z);
			}
			const float thickness = data.Fabric.Thickness;
			std::cout << "Nine cuts pressure=" << pressure << " breeze=" << breeze << " peak=" << peak
				<< " m mean RMS=" << rms/samples << " m right lip travel=" << high-low << " m\n";
			Require(std::abs(Totals(cloth).Mass - mass) < mass*1.e-6, "slits lost mass");
			Require(peak < (breeze ? 2.5f : .5f)*thickness && rms/samples < thickness*(breeze ? .02f : .003f),
				"sustained chatter on suspended cut edges");
			if (breeze) Require(high-low > thickness, "wind no longer moves the supported lip");
		}
	}

	void CheckCutStroke(const Asset::ClothAsset& data)
	{
		auto particles = Particles(data);
		for (auto& p : particles) p.Velocity = vec3(p.UV.x, -p.UV.y, p.Rest.x * p.Rest.y);
		uint32_t columns = 1;
		while (columns < particles.size() && particles[columns].UV.y == particles[0].UV.y) ++columns;
		const uint32_t rows = static_cast<uint32_t>(particles.size() / columns);
		Require(columns >= 17 && rows >= 8 && columns * rows == particles.size(), "expected the curtain lattice");
		const float radius = 0.012f; // ClothShowcase blade radius, metres
		const uint32_t row = rows / 2;
		auto point = [&](uint32_t x)
		{
			return glm::mix(particles[row * columns + x].Position, particles[(row + 1) * columns + x].Position, 0.47f);
		};
		ClothSolver cloth;
		auto reset = [&]() { Require(cloth.Initialize(particles, data.Indices, data.Fabric), "stroke setup failed"); };
		reset();
		const Totals initial(cloth);
		auto bladeLength = [&]()
		{
			Require(cloth.EdgeDamage.size() == cloth.Indices.size(), "missing half-edge provenance");
			double length = 0;
			for (size_t i = 0; i < cloth.EdgeDamage.size(); ++i)
			{
				if (!cloth.EdgeDamage[i]) continue;
				Require(cloth.EdgeDamage[i] == 1, "a crossing blade changed an old cut into a tear");
				const auto& a = cloth.Particles[cloth.Indices[i]];
				const auto& b = cloth.Particles[cloth.Indices[i%3 == 2 ? i-2 : i+1]];
				length += glm::distance(a.Rest,b.Rest);
			}
			return length;
		};
		auto verify = [&](size_t islands)
		{
			Require(Islands(cloth) == islands, "stroke has a gap, unexpected branch or unused vertex");
			const Totals now(cloth);
			Require(std::abs(now.Mass - initial.Mass) < initial.Mass * 1e-6, "stroke changed mass");
			Require(glm::length(now.Momentum - initial.Momentum) < initial.Mass * 1e-6, "stroke changed momentum");
			CheckEmbedding(cloth, data);
			for (const auto& p : cloth.Particles)
			{
				vec3 velocity(0);
				for (int i = 0; i < 3; ++i) velocity += particles[p.Sources[i]].Velocity * p.SourceWeights[i];
				Require(glm::length(velocity - p.Velocity) < 2e-6f, "cut injected velocity into a new lip");
			}
		};
		std::vector<vec3> path;
		for (uint32_t i = 0; i <= 16; ++i) path.push_back(point(i * (columns - 1) / 16));
		const auto revision = cloth.TopologyRevision;
		auto bad = path;
		bad.back().z = std::numeric_limits<float>::quiet_NaN();
		Require(!cloth.CutStroke(bad, radius) && !cloth.CutStroke({}, radius)
			&& !cloth.CutStroke({path.front()}, radius) && !cloth.CutStroke(std::vector<vec3>(66, path.front()), radius)
			&& !cloth.CutStroke(path, -radius) && !cloth.CutStroke(path, std::numeric_limits<float>::infinity())
			&& !cloth.CutStroke({path.front(), path.front()}, radius)
			&& cloth.TopologyRevision == revision && cloth.CutSegments == 0 && cloth.Indices == data.Indices,
			"invalid stroke modified live topology");
		path.insert(path.begin() + 2, path[1]);
		const auto separated = cloth.CutStroke(path, radius);
		Require(separated > 0 && cloth.CutSegments == separated && cloth.TopologyRevision == revision + 1,
			"continuous stroke did not rebuild exactly once");
		verify(2);
		Require(!cloth.CutStroke(path, radius) && cloth.TopologyRevision == revision + 1, "retrace cut the free lips again");
		verify(2);
		const double firstLips = bladeLength();
		Require(firstLips > 0, "first cut left no marked material edges");

		// A new stroke crossing both lips must cut both of the existing islands.
		const uint32_t middle = columns / 2;
		std::vector<vec3> cross;
		for (uint32_t i = 0; i <= 16; ++i)
			cross.push_back(particles[(i * (rows - 1) / 16) * columns + middle].Position);
		Require(cloth.CutStroke(cross, radius) > 0 && cloth.TopologyRevision == revision + 2,
			"crossing a previous stroke did not separate both lips");
		verify(4);
		// The second stroke follows a full material column. Both old lips
		// survive it and both new lips must span the original column.
		double columnLength = 0;
		for (uint32_t y = 1; y < rows; ++y)
			columnLength += glm::distance(particles[y * columns + middle].Rest,
				particles[(y-1) * columns + middle].Rest);
		Require(std::abs(bladeLength() - firstLips - 2.0 * columnLength) < 1e-5,
			"crossing a prior blade lost a cut edge or marked an interior edge");

		// An L-shaped stroke doubles back to its exact start. An endpoint
		// shortcut would have zero length and miss the entire corner.
		reset();
		path.clear();
		const uint32_t turn = columns * 4 / 7;
		for (uint32_t i = 0; i <= 8; ++i) path.push_back(point(i * turn / 8));
		for (uint32_t i = 1; i <= 7; ++i)
			path.push_back(particles[(row + i * (rows - 1 - row) / 7) * columns + turn].Position);
		const size_t n = path.size();
		for (size_t i = n - 1; i > 0; --i) path.push_back(path[i - 1]);
		const auto beforeTurn = cloth.TopologyRevision;
		Require(cloth.CutStroke(path, radius) > 0 && cloth.TopologyRevision == beforeTurn + 1, "reversal lost a bend");
		verify(2);
		size_t copies = 0;
		for (const auto& p : cloth.Particles) copies += glm::distance(p.Position, point(turn)) < data.Fabric.Thickness;
		Require(copies >= 2, "stroke shortcut the actual bend");

		// Cross the sheet twice in one polyline. The second diagonal splits
		// the first at its interior. Retriangulation must not change the blade
		// normal enough to shave another sliver from the same path.
		reset();
		path.clear();
		auto sample = [&](uint32_t x, float y)
		{
			const uint32_t j = static_cast<uint32_t>(y);
			return glm::mix(particles[j * columns + x].Position, particles[(j + 1) * columns + x].Position, y - j);
		};
		const uint32_t half = (columns - 1) / 2;
		const float lower = float(rows - 1) * (5.0f / 28.0f);
		const float delta = float(rows - 1) * 0.6f / float(half);
		const float upper = lower + float(half) * delta;
		for (uint32_t i = 0; i <= half; ++i) path.push_back(sample(2 * i, lower + float(i) * delta));
		for (uint32_t i = 1; i <= half; ++i) path.push_back(sample(columns - 1, upper - float(i) * delta));
		for (uint32_t i = 1; i <= half; ++i) path.push_back(sample(columns - 1 - 2 * i, lower + float(i) * delta));
		const auto beforeCrossing = cloth.TopologyRevision;
		Require(cloth.CutStroke(path, radius) && cloth.TopologyRevision == beforeCrossing + 1, "self-crossing stroke failed");
		verify(4);
		Require(!cloth.CutStroke(path, radius) && cloth.TopologyRevision == beforeCrossing + 1, "self-crossing retrace added cuts");
		verify(4);

		// Multiple segments inside one original face must create an interior
		// slit, then a detached patch when the same path is closed.
		const Patch patch(data);
		const auto x = patch.P[0].Position, y = patch.P[1].Position, z = patch.P[2].Position;
		path = {0.7f*x + 0.15f*y + 0.15f*z, 0.2f*x + 0.15f*y + 0.65f*z, 0.2f*x + 0.65f*y + 0.15f*z};
		reset();
		Require(cloth.CutStroke(path, radius) > 0 && cloth.Particles.size() >= particles.size() + 4,
			"interior turn did not create independent lips");
		verify(1);
		reset();
		path.push_back(path.front());
		Require(cloth.CutStroke(path, radius) > 0, "interior loop was not cut");
		verify(2);
		// Find the isolated triangle cut from inside one original face by
		// flooding from the supported side. It must have real bend DOFs.
		std::vector<uint8_t> attached(cloth.Particles.size(), 0);
		attached[0] = 1;
		bool changed;
		do
		{
			changed = false;
			for (size_t i = 0; i < cloth.Indices.size(); i += 3)
			{
				const auto* v = cloth.Indices.data()+i;
				if (!attached[v[0]] && !attached[v[1]] && !attached[v[2]]) continue;
				for (int k = 0; k < 3; ++k)
					if (!attached[v[k]]) { attached[v[k]] = 1; changed = true; }
			}
		} while (changed);
		Require(std::count(attached.begin(),attached.end(),0) >= 5, "cut tab is one rigid triangle");
		Require(cloth.EdgeDamage.size() == cloth.Indices.size() &&
			std::count(cloth.EdgeDamage.begin(),cloth.EdgeDamage.end(),1) >= 6 &&
			std::count(cloth.EdgeDamage.begin(),cloth.EdgeDamage.end(),2) == 0, "a blade left a torn or unmarked lip");
		auto height = [&] {
			double moment = 0, mass = 0;
			for (size_t i = 0; i < attached.size(); ++i)
				if (!attached[i])
				{
					const auto& p = cloth.Particles[i];
					mass += p.Mass;
					moment += double(p.Mass) * p.Position.y;
				}
			return moment / mass;
		};
		const auto start = height();
		ClothStep step;
		step.Material = data.Fabric;
		float fold = 0.f;
		for (int frame = 0; frame < 18; ++frame)
		{
			Tick(cloth,step);
			vec3 reference(0);
			for (size_t i = 0; i < cloth.Indices.size(); i += 3)
			{
				const auto* v = cloth.Indices.data()+i;
				if (attached[v[0]]) continue;
				const vec3 a = cloth.Particles[v[0]].Position;
				const auto normal = glm::normalize(glm::cross(cloth.Particles[v[1]].Position-a,cloth.Particles[v[2]].Position-a));
				if (reference == vec3(0)) reference = normal;
				else fold = std::max(fold,glm::length(normal-reference));
			}
		}
		Require(start-height() > patch.Radius && fold > 1.e-3f, "detached tab did not fall and bend independently");
		std::cout << "Free tab drop=" << start-height() << " m, normal variation=" << fold << '\n';
		for (const auto& p : cloth.Particles)
			Require(p.Mass > 0 && std::isfinite(glm::length(p.Velocity)), "nonfinite state after stroke");
	}

	void CheckDamageModes(const Asset::ClothAsset& data)
	{
		const auto sheet = Particles(data);
		uint32_t cols = 1;
		while (cols < sheet.size() && sheet[cols].UV.y == sheet[0].UV.y) ++cols;
		const uint32_t rows = static_cast<uint32_t>(sheet.size()) / cols;
		Require(cols*rows == sheet.size() && rows > 4, "damage fixture has no rail");
		const float drop = glm::distance(sheet[cols/2].Rest,sheet[(rows-1)*cols+cols/2].Rest);
		const auto mid = uint32_t(sheet.size()/2);
		const float pitch = glm::distance(sheet[mid].Rest,sheet[mid+1].Rest);
		auto response = [&](float resistance, float radius)
		{
			ClothSolver s;
			Require(s.Initialize(sheet,data.Indices,data.Fabric), "grip fixture");
			auto input = ContactInput(data);
			input.Substeps = 2;
			input.GrabResistance = resistance;
			input.GrabRadius = radius;
			s.SetGrab(mid,sheet[mid].Position+vec3(0,0,pitch*.6f));
			Tick(s,input);
			return vec3(s.Particles[mid].Position.z-sheet[mid].Position.z,
				s.Particles[mid+1].Position.z-sheet[mid+1].Position.z,
				s.Particles[mid+cols].Position.z-sheet[mid+cols].Position.z);
		};
		const auto soft = response(.25f,pitch), resistant = response(4.f,pitch);
		const auto spread = response(1.f,2.f*pitch), small = response(1.f,.3f*pitch);
		Require(soft.x > resistant.x && resistant.x > 0.f, "grip resistance did not reduce travel");
		Require(spread.y + spread.z > small.y + small.z, "wider grip did not load the adjacent yarns");
		{
			// Hold the two neighbours of the curtain's last corner. Breaking
			// the remaining seam would detach the tab, which local mode must
			// reject without making the rest of the panel indestructible.
			auto panel = sheet;
			const auto tip = uint32_t(panel.size() - 1);
			Require(std::count(data.Indices.begin(), data.Indices.end(), tip) == 1, "expected a single-face corner");
			panel[tip-cols].Weights.Pin = panel[tip-1].Weights.Pin = 1.f;
			ClothStep input;
			input.Material = data.Fabric;
			input.Substeps = 2;
			input.Iterations = 3;
			input.Tearing = true;
			input.LocalTearLimit = .16f;
			input.GrabRadius = .25f * drop / float(rows - 1);
			ClothSolver s;
			Require(s.Initialize(panel,data.Indices,data.Fabric,false,true), "local pull fixture");
			for (int k = 0; k < 90; ++k) Tick(s,input);
			auto pull = [&](uint32_t id)
			{
				const vec3 start = s.Particles[id].Position;
				for (int k = 1; k <= 24; ++k)
				{
					s.SetGrab(id,start + vec3(drop * float(k) / 24.f,0,0));
					Tick(s,input);
				}
				Require(s.GripSlipped(), "local tear did not release a blocked grip");
				s.ReleaseGrab();
				for (int k = 0; k < 30; ++k) Tick(s,input);
			};
			pull(tip);
			Require(!s.TornEdges && s.TornLength == 0.f && Islands(s) == 1, "local mode detached a corner");
			pull((rows/2)*cols + cols/4);
			Require(s.TornEdges && s.TornLength > 0.f && s.TornLength <= input.LocalTearLimit && Islands(s) == 1,
				"a blocked corner prevented a new local tear elsewhere");
		}
		{
			// Keep pulling the same patch, first within the available length
			// and then beyond yield. A one-cell trial strain used to punch
			// a hole on the first few centimetres of this motion.
			ClothSolver s;
			ClothStep input;
			input.Material = data.Fabric;
			input.Substeps = 2;
			input.Iterations = 3;
			input.Tearing = true;
			Require(s.Initialize(sheet,data.Indices,data.Fabric,false,true), "yarn fracture setup");
			for (int k = 0; k < 90; ++k) Tick(s,input);
			const auto id = ((rows-1)*3/7)*cols + cols/2-1;
			const auto origin = s.Particles[id].Position;
			const float reach = glm::distance(sheet[id].Rest,sheet[id%cols].Rest);
			const vec3 travel = reach * vec3(.28f, -.14f, .06f);
			for (int k = 1; k <= 50; ++k)
			{
				s.SetGrab(id,origin + travel * (float(k)/50.f));
				Tick(s,input);
			}
			Require(!s.TornEdges && glm::dot(s.Particles[id].Position-origin,travel) > .25f*glm::dot(travel,travel),
				"a slow sub-yield pull punched through the grip or failed to move the cloth");
			const vec3 overload = drop * vec3(.25f,-.40f,.425f);
			for (int k = 1; k <= 72; ++k)
			{
				s.SetGrab(id,origin + glm::mix(travel,overload,float(k)/72.f));
				Tick(s,input);
			}
			s.ReleaseGrab();
			float yarn = 0.f, total = 0.f;
			for (size_t j = 0; j < s.EdgeDamage.size(); ++j)
			{
				if (s.EdgeDamage[j] != 2) continue;
				const auto& a = s.Particles[s.Indices[j]];
				const auto& b = s.Particles[s.Indices[j%3 == 2 ? j-2 : j+1]];
				const auto uv = glm::abs(a.UV-b.UV);
				const float length = glm::distance(a.Rest,b.Rest);
				total += length;
				if (std::min(uv.x,uv.y) < 1e-5f) yarn += length;
			}
			std::cout << "Sustained pull: crack=" << s.TornLength << " m, yarn-aligned lips=" << yarn
				<< " of " << total << " m, pieces=" << Islands(s) << '\n';
			Require(s.TornLength > 2.f*pitch && yarn > .8f*total &&
				std::abs(total - 2.f*s.TornLength) < 1e-4f,
				"a sustained pull failed to propagate along yarns or lost a fracture lip");
		}
		for (unsigned mode = 0; mode < 3; ++mode)
		{
			ClothSolver s;
			ClothStep input;
			input.Material = data.Fabric;
			input.Substeps = 2;
			input.Iterations = 3;
			input.Tearing = mode != 0;
			input.LocalTearLimit = mode == 1 ? .16f : 0.f;
			Require(s.Initialize(sheet,data.Indices,data.Fabric,false,true), "damage mode setup");
			const double mass = Totals(s).Mass;
			const auto topology = s.TopologyRevision;
			// A flat pattern relaxes from its authored hanging pose even with
			// no user input. Compare against its settled shape under gravity.
			for (int k = 0; k < 90; ++k) Tick(s,input);
			const auto settled = s.Particles;
			Require(!s.TornEdges, "rail pleats tore under their own weight");
			float worstRecovery = 0.f, lastLength = 0.f;
			int slips = 0;
			for (int cycle = 0; cycle < 20; ++cycle)
			{
				const auto id = ((rows-1)*3/5)*cols + (cols-1)*(2+((cycle*3)%7))/10;
				const vec3 origin = s.Particles[id].Position;
				const vec3 travel = drop * vec3(cycle%2 ? -.76f : .76f,-.88f,.46f);
				float peakTravel = 0.f;
				for (int j = 1; j <= 14; ++j)
				{
					s.SetGrab(id,origin+travel*(float(j)/14.f));
					Tick(s,input);
					peakTravel = std::max(peakTravel,glm::distance(s.Particles[id].Position,origin));
				}
				Require(peakTravel > pitch, "long pull failed to load the cloth");
				if (s.GripSlipped()) ++slips;
				s.ReleaseGrab();
				Require(!s.GripSlipped(), "grip failed to rearm after release");
				for (int j = 0; j < 36; ++j) Tick(s,input);
				double drift = 0;
				for (size_t i=0; i<s.Particles.size(); ++i)
				{
					const auto& p = s.Particles[i];
					Require(std::isfinite(glm::length(p.Position)) && std::isfinite(glm::length(p.Velocity)), "unstable recovery");
					if (p.Weights.Pin >= 1.f) Require(glm::distance(p.Position,p.Target)<.001f, "pulled support moved");
					glm::vec3 reference(0);
					for (int j=0; j<3; ++j) reference += p.SourceWeights[j]*settled[p.Sources[j]].Position;
					drift += double(p.Mass) * glm::distance(p.Position,reference);
				}
				worstRecovery = std::max(worstRecovery,float(drift/mass));
				Require(std::abs(Totals(s).Mass-mass) < mass*1.e-6 && s.TornLength >= lastLength,
					"a tear lost mass or healed on release");
				lastLength = s.TornLength;
				if (mode == 0) Require(!s.TornEdges && s.TopologyRevision == topology, "protected cloth tore or reset");
				if (mode == 1) Require(s.TornLength <= input.LocalTearLimit && Islands(s) == 1, "local tear escaped its budget");
				if (mode != 2) Require(worstRecovery < pitch, "released sheet accumulated a permanent fold");
			}
			if (mode != 2) Require(slips == 20, "overloaded grip did not slip");
			if (mode == 1) Require(s.TornLength > 0 && s.TornEdges, "no local damage");
			if (mode == 2) Require(s.TornLength > .16f && Islands(s)>1, "unrestricted tearing did not separate material");
			if (mode) Require(std::count(s.EdgeDamage.begin(),s.EdgeDamage.end(),2) > 0, "no frayed boundary");
			std::cout << "20 pulls mode=" << mode << " slips=" << slips << " crack=" << s.TornLength
				<< " m, pieces=" << Islands(s) << ", max mass-weighted displacement=" << worstRecovery << " m\n";
		}
	}

	void CheckPeriodicStroke(const Asset::ClothAsset& skirt)
	{
		const auto p = Particles(skirt);
		uint32_t columns = 1;
		while (columns < p.size() && p[columns].UV.y == p[0].UV.y) ++columns;
		Require(columns >= 4 && p.size() >= 4 * columns, "expected a closed skirt lattice");
		const size_t base = (p.size() / columns / 2) * columns;
		std::vector<vec3> points;
		for (uint32_t x : {columns - 2, columns - 1, 0u, 1u})
			points.push_back(glm::mix(p[base + x].Position, p[base + columns + x].Position, 0.4f));
		ClothSolver cloth;
		Require(cloth.Initialize(p, skirt.Indices, skirt.Fabric, true) && cloth.CutStroke(points, 0.012f) > 0,
			"periodic skirt stroke was not cut");
		bool seam = false;
		for (size_t i = p.size(); i < cloth.Particles.size(); ++i)
		{
			const auto& q = cloth.Particles[i];
			float lo = 1.0f, hi = 0.0f;
			for (int j = 0; j < 3; ++j)
				if (q.SourceWeights[j] > 0)
				{
					lo = std::min(lo, p[q.Sources[j]].UV.x);
					hi = std::max(hi, p[q.Sources[j]].UV.x);
				}
			if (hi - lo < 0.5f) continue;
			seam = true;
			Require(q.UV.x >= hi - 1e-5f || q.UV.x <= lo + 1e-5f, "periodic U interpolated across the long arc");
		}
		Require(seam, "no cut samples crossed the periodic seam");
	}

	void CheckTopology(const Asset::ClothAsset& data)
	{
		auto particles = Particles(data);
		vec3 lo = particles.front().Rest, hi = lo;
		for (auto& p : particles)
		{
			lo = glm::min(lo, p.Rest);
			hi = glm::max(hi, p.Rest);
			p.Velocity = vec3(p.UV.x, -p.UV.y, p.Rest.x * p.Rest.y);
		}
		ClothSolver cloth;
		Require(cloth.Initialize(particles, data.Indices, data.Fabric), "cannot initialize topology test");
		const auto original = Totals(cloth);
		const uint64_t revision = cloth.TopologyRevision;
		const float height = glm::mix(lo.y, hi.y, 0.463f);
		const float reach = hi.z - lo.z + data.Fabric.Thickness;
		const float z = (lo.z + hi.z) * 0.5f;
		const uint32_t cuts = cloth.Cut({lo.x - reach, height, z}, {hi.x + reach, height, z}, reach);
		Require(cuts > 0 && cloth.TopologyRevision > revision && cloth.Indices.size() > data.Indices.size(),
			"finite stroke did not subdivide the mesh");
		Require(Islands(cloth) == 2, "boundary-to-boundary cut must produce two islands");
		const auto after = Totals(cloth);
		Require(std::abs(after.Mass - original.Mass) < original.Mass * 1e-6, "cut changed total mass");
		Require(glm::length(after.Momentum - original.Momentum) < original.Mass * 1e-6, "cut changed momentum");
		CheckEmbedding(cloth, data);
		std::cout << "cut segments=" << cuts << ", mass error=" << after.Mass - original.Mass
			<< " kg, momentum error=" << glm::length(after.Momentum - original.Momentum) << " Ns\n";
		ClothStep input = ContactInput(data);
		input.SelfCollision = false;
		for (auto& p : cloth.Particles)
		{
			p.Velocity = vec3(0, -2 * data.Fabric.Thickness / Dt, 0);
			p.Weights.MaxDistance = data.Fabric.Thickness;
		}
		Tick(cloth, input);
		const auto& bottom = cloth.Particles[particles.size() - 1];
		Require(bottom.Target.y - bottom.Position.y > 1.8f * data.Fabric.Thickness,
			"detached island remained tethered to its former animation target");
		// An interior stroke needs two independent lips and two still-connected
		// tips. Verify it separately from the complete boundary-to-boundary split.
		const Patch patch(data);
		ClothSolver slit;
		Require(slit.Initialize(patch.P, {0, 1, 2}, data.Fabric), "slit test setup failed");
		const vec3 offset = glm::normalize(patch.P[1].Rest - patch.P[0].Rest) * (0.4f * patch.Radius);
		Require(slit.Cut(patch.Center - offset, patch.Center + offset, data.Fabric.Thickness) == 1
			&& slit.Particles.size() >= 7 && Islands(slit) == 1, "interior stroke failed to leave connected tips");
		input.Tearing = true;
		Require(cloth.Initialize(Particles(data), data.Indices, data.Fabric), "cannot reset for tearing");
		const uint32_t middle = uint32_t(particles.size() / 2);
		const float span = glm::length(particles[middle].Rest - particles[middle + 1].Rest);
		cloth.SetGrab(middle, particles[middle].Position + vec3(0, 0, span * (2.0f + data.Fabric.TearStrain)));
		Tick(cloth, input);
		cloth.ReleaseGrab();
		Require(cloth.TornEdges > 0 && cloth.Particles.size() > particles.size(), "tension did not open a crack");
		Require(std::abs(Totals(cloth).Mass - original.Mass) < original.Mass * 1e-6, "tear lost fabric");
		CheckEmbedding(cloth, data);
	}
}

int main(int argc, char** argv)
{
	try
	{
		World::Asset::ClothAsset data;
		std::string error;
		auto path = std::filesystem::path("templates/project-example/assets/cloth/curtain.wcloth");
		if (!std::filesystem::exists(path))
			path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / path;
		if (!World::Asset::ClothAssetIO::ReadFile(std::filesystem::absolute(path).u8string(), data, &error))
			throw std::runtime_error("curtain.wcloth: " + error);
		Require(data.Id != 0 && data.Vertices.size() > 3 && data.Indices.size() >= 6, "missing curtain geometry");
		if (argc == 2 && std::string(argv[1]) == "--dust-receiver")
		{
			CheckDustVisibility(data,true);
			return 0;
		}
		if (argc == 2 && std::string(argv[1]) == "--sleep-thickness")
		{
			CheckFragmentSleep(data,true);
			return 0;
		}
		if (argc == 2 && std::string(argv[1]) == "--grip-wake")
		{
			CheckFragmentSleep(data);
			CheckIndependentGrip(data);
			CheckSleepingImpact(data);
			return 0;
		}
		if (argc == 2 && std::string(argv[1]) == "--pile-contacts")
		{
			CheckPileContactParity(data);
			return 0;
		}
		if (argc == 2 && std::string(argv[1]) == "--cut-release")
		{
			CheckCutRelease(data);
			CheckHangingLips(data);
			return 0;
		}
		CheckMotion(data);
		CheckCollision(data);
		CheckMovingSurfaces(data);
		CheckGrabSurfaces(data);
		CheckBoxFeatures(data);
		World::Asset::ClothAsset table;
		path = path.parent_path() / "tablecloth.wcloth";
		if (!World::Asset::ClothAssetIO::ReadFile(std::filesystem::absolute(path).u8string(), table, &error))
			throw std::runtime_error("tablecloth.wcloth: " + error);
		CheckTable(table);
		CheckFragmentSleep(data);
		CheckSleepingImpact(data);
		CheckIndependentGrip(data);
		CheckDustVisibility(data);
		CheckLayers(data);
		CheckLayerRecovery(data);
		CheckEdgeCrossing(data);
		CheckFiberAxes(data);
		CheckTopology(data);
		CheckCutStroke(data);
		CheckCutLipMotion(data);
		World::Asset::ClothAsset cape;
		path = path.parent_path() / "cape.wcloth";
		if (!World::Asset::ClothAssetIO::ReadFile(std::filesystem::absolute(path).u8string(), cape, &error))
			throw std::runtime_error("cape.wcloth: " + error);
		CheckNotchLoad(cape);
		CheckCrossShoulderGrip(cape);
		World::Asset::ClothAsset skirt;
		path = path.parent_path() / "skirt.wcloth";
		if (!World::Asset::ClothAssetIO::ReadFile(std::filesystem::absolute(path).u8string(), skirt, &error))
			throw std::runtime_error("skirt.wcloth: " + error);
		CheckPeriodicStroke(skirt);
		CheckParallelSupports(data);
		CheckPileContactParity(data);
		CheckProjectionParity(data, skirt);
		CheckFreeCorner(data);
		CheckRepeatedGrab(data);
		CheckDamageModes(data);
		std::cout << "ClothSolver passed\n";
		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << "ClothSolver: " << e.what() << '\n';
		return 1;
	}
}
