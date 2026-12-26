#include "World/Asset/WModelIO.h"
#include "World/Physics/Deformation/Volume.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World::Deformation;
	using Vec = glm::dvec3;
	using Points = std::array<Vec, 6>;
	constexpr double Dt = 1.0 / 120.0;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	double SignedVolume(const VolumeTet& tet, const Vec* x)
	{
		const auto& v = tet.Vertices;
		const Vec a = x[v[0]];
		return glm::dot(x[v[1]] - a, glm::cross(x[v[2]] - a, x[v[3]] - a)) / 6.0;
	}

	struct Sample
	{
		Points Rest;
		// Back-to-front diagonal shared by four tets. The perimeter runs +X, +Y, -X, -Y.
		VolumeTet Tets[4] = { {{0,1,2,3}}, {{0,1,3,4}}, {{0,1,4,5}}, {{0,1,5,2}} };
		Vec Normal;
		double Depth;
		double Volume = 0.0;
	};

	Sample LoadSample()
	{
		// A numerical specimen from the shipped mesh in bind space. No animation,
		// generated geometry, hard-coded vertex IDs or hand-authored dimensions.
		World::Asset::WModelData model;
		std::string error;
		if (!World::Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", model, &error))
			throw std::runtime_error("mannequin.wmodel: " + error);
		CHECK(model.Skins.size() == 1 && model.Meshes.size() == 1 && model.Meshes[0].SkinIndex == 0);
		CHECK(model.SkinVertices.size() == model.Vertices.size() && model.SkinVertices1.empty());
		const auto& names = model.Skins[0].JointNames;
		const auto joint = std::find(names.begin(), names.end(), "Chest");
		CHECK(joint != names.end());
		const float chest = static_cast<float>(joint - names.begin());

		std::vector<bool> used(model.Vertices.size(), false);
		for (uint32_t index : model.Indices)
		{
			CHECK(index < used.size());
			used[index] = true;
		}
		std::vector<uint32_t> candidates;
		Vec low((std::numeric_limits<double>::max)()), high(-low);
		for (uint32_t i = 0; i < used.size(); ++i)
		{
			if (!used[i])
				continue;
			const auto& skin = model.SkinVertices[i];
			double weight = 0.0;
			for (int k = 0; k < 4; ++k)
				if (skin.Joints[k] == chest)
					weight += skin.Weights[k];
			if (weight <= 0.5)
				continue;
			const Vec p(model.Vertices[i].Position);
			CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
			low = glm::min(low, p);
			high = glm::max(high, p);
			candidates.push_back(i);
		}
		CHECK(candidates.size() >= 6);
		const Vec directions[] = { {0,0,-1}, {0,0,1}, {1,0,0}, {0,1,0}, {-1,0,0}, {0,-1,0} };
		Sample sample;
		std::printf("Chest samples from %zu referenced vertices:", candidates.size());
		for (size_t i = 0; i < sample.Rest.size(); ++i)
		{
			// Use box face centres only as queries. Every resulting node is a mesh vertex.
			const Vec target = 0.5 * (low + high + directions[i] * (high - low));
			const auto distance = [&](uint32_t k)
			{
				const Vec d = Vec(model.Vertices[k].Position) - target;
				return glm::dot(d, d);
			};
			const uint32_t best = *std::min_element(candidates.begin(), candidates.end(),
				[&](uint32_t a, uint32_t b) { return distance(a) < distance(b); });
			sample.Rest[i] = Vec(model.Vertices[best].Position);
			std::printf(" %u", best);
		}
		for (const auto& tet : sample.Tets)
		{
			const double v = SignedVolume(tet, sample.Rest.data());
			CHECK(v > 0.0);
			sample.Volume += v;
		}
		sample.Depth = glm::length(sample.Rest[1] - sample.Rest[0]);
		sample.Normal = (sample.Rest[1] - sample.Rest[0]) / sample.Depth;
		std::printf("  depth=%.6f m  rest=%.9f m^3\n", sample.Depth, sample.Volume);
		return sample;
	}

	void CheckGeometry(const Sample& sample, const VolumeSolver& solver)
	{
		double sum = 0.0;
		for (int t = 0; t < 4; ++t)
		{
			const auto& state = solver.Elements()[t];
			const double rest = SignedVolume(sample.Tets[t], sample.Rest.data());
			const double v = SignedVolume(sample.Tets[t], solver.PositionsM());
			CHECK(std::abs(state.RestVolumeM3 - rest) < 1.0e-10 * rest);
			CHECK(std::abs(state.SignedVolumeM3 - v) < 1.0e-10 * rest);
			CHECK(std::abs(v / rest - 1.0) < 0.02);
			CHECK(state.MinStretch > 0.0 && state.MaxStretch >= state.MinStretch);
			sum += v;
		}
		CHECK(std::abs(sum - solver.SignedVolumeM3()) < 1.0e-10 * sample.Volume);
	}

	double LoadAndRelease(const Sample& sample, int hz)
	{
		const auto& x = sample.Rest;
		VolumeMaterial material;
		const float compliance = static_cast<float>(1.0 / (material.ShearModulusPa * sample.Depth));
		const VolumeAnchor anchors[] = { {0}, {2, compliance}, {3, compliance}, {4, compliance}, {5, compliance} };
		VolumeSolver solver;
		CHECK(solver.Initialize(x.data(), 6, sample.Tets, 4, material, anchors, 5));
		// Projected area of the perimeter fan around the loading axis.
		const double area = 3.0 * sample.Volume / sample.Depth;
		Points forces;
		forces.fill(Vec(0.0));
		forces[1] = -sample.Normal * (0.04 * material.ShearModulusPa * area);
		const auto depth = [&] { return glm::dot(x[1] - solver.PositionsM()[1], sample.Normal); };
		const double h = 1.0 / hz;
		const int frames = hz * 3 / 2;
		double peak = 0.0;
		for (int frame = 0; frame < frames; ++frame)
		{
			CHECK(solver.Step(h, forces.data(), 6));
			CheckGeometry(sample, solver);
			CHECK(glm::length(solver.PositionsM()[0] - x[0]) == 0.0);
			if (frame == 0)
				CHECK(glm::dot(solver.VelocitiesMPerS()[1], forces[1]) > 0.0);
			peak = std::max(peak, depth());
		}

		const double held = depth();
		const double spread = glm::length(solver.PositionsM()[2] - solver.PositionsM()[4]) - glm::length(x[2] - x[4]);
		CHECK(held > 0.005 * sample.Depth && held < 0.1 * sample.Depth);
		CHECK(peak > 1.05 * held && spread > 0.1 * held);
		CHECK(solver.SignedVolumeM3() < sample.Volume);
		Vec total(0.0);
		for (int a = 0; a < 5; ++a)
		{
			const Vec reaction = solver.AnchorReactionsN()[a];
			total += reaction;
			if (a > 0)
			{
				const uint32_t i = anchors[a].Vertex;
				CHECK(glm::length(reaction * static_cast<double>(compliance) - (solver.PositionsM()[i] - x[i])) < 1.0e-10);
			}
		}
		CHECK(glm::length(total - forces[1]) < 0.001 * glm::length(forces[1]));
		std::printf("%d Hz: load=%.4f N  held=%.6f m  peak=%.6f m  spread=%.6f m  V/V0=%.6f  support=%.4f N\n",
			hz, glm::length(forces[1]), held, peak, spread, solver.SignedVolumeM3() / sample.Volume, glm::length(total));

		double rebound = 0.0;
		for (int frame = 0; frame < frames; ++frame)
		{
			CHECK(solver.Step(h)); // the force array must not persist
			CheckGeometry(sample, solver);
			rebound = std::min(rebound, depth());
		}
		CHECK(rebound < -0.02 * held && rebound > -held);
		for (size_t i = 0; i < x.size(); ++i)
		{
			CHECK(glm::length(solver.PositionsM()[i] - x[i]) < 0.001 * held);
			CHECK(glm::length(solver.VelocitiesMPerS()[i]) < 1.0e-4);
		}
		return held;
	}

	const VolumeAnchor Fixed[] = { {0}, {1}, {2}, {3}, {4}, {5} };

	void PrescribeAndHold(VolumeSolver& solver, const Points& target)
	{
		CHECK(solver.Step(Dt, nullptr, 0, target.data(), 6, 4));
		CHECK(solver.Step(Dt)); // stop
		CHECK(solver.Step(Dt)); // stationary, no inertial reaction
		for (size_t i = 0; i < target.size(); ++i)
		{
			CHECK(glm::length(solver.PositionsM()[i] - target[i]) == 0.0);
			CHECK(glm::length(solver.VelocitiesMPerS()[i]) == 0.0);
		}
	}

	void PrescribedDeformations(const Sample& sample)
	{
		const auto& x = sample.Rest;
		const Vec n = sample.Normal;
		const Vec tangent = glm::normalize(glm::cross(n, x[3] - x[5]));
		const VolumeMaterial material;
		VolumeSolver solver;
		CHECK(solver.Initialize(x.data(), 6, sample.Tets, 4, material, Fixed, 6));

		// Simple shear F = I + gamma t n^T, t perpendicular to n. Compare both
		// invariants and the work-conjugate support force against -dU/dgamma.
		const double gamma = 0.15;
		const double shear2 = gamma * gamma * (0.5 + gamma * gamma / 6.0);
		Points target;
		for (size_t i = 0; i < x.size(); ++i)
			target[i] = x[i] + gamma * glm::dot(x[i] - x[0], n) * tangent;
		PrescribeAndHold(solver, target);
		CheckGeometry(sample, solver);
		for (int t = 0; t < 4; ++t)
		{
			const auto& e = solver.Elements()[t];
			CHECK(std::abs(e.PressurePa) < 1.0e-7);
			CHECK(std::abs(e.ShearStrain - std::sqrt(shear2)) < 1.0e-10);
			CHECK(std::abs(e.MaxStretch - e.MinStretch - gamma) < 1.0e-10);
			CHECK(std::abs(e.MaxStretch * e.MinStretch - 1.0) < 1.0e-10);
		}
		double shearWork = 0.0;
		for (size_t i = 0; i < x.size(); ++i)
			shearWork += glm::dot(solver.AnchorReactionsN()[i], tangent) * glm::dot(x[i] - x[0], n);
		const double derivative = sample.Volume * material.ShearModulusPa * gamma * (1.0 + 2.0 * gamma * gamma / 3.0);
		CHECK(std::abs(shearWork + derivative) < 1.0e-8 * derivative);

		solver.Reset();
		const double scale = 0.975;
		for (size_t i = 0; i < x.size(); ++i)
			target[i] = x[0] + scale * (x[i] - x[0]);
		PrescribeAndHold(solver, target);
		const double j = scale * scale * scale;
		const double pressure = material.BulkModulusPa * (1.0 - j);
		CHECK(std::abs(solver.SignedVolumeM3() / sample.Volume - j) < 1.0e-10);
		for (int t = 0; t < 4; ++t)
		{
			const auto& e = solver.Elements()[t];
			CHECK(std::abs(e.PressurePa - pressure) < 1.0e-7);
			CHECK(e.ShearStrain < 1.0e-10);
			CHECK(std::abs(e.MinStretch - scale) < 1.0e-10 && std::abs(e.MaxStretch - scale) < 1.0e-10);
		}
		double dilationWork = 0.0;
		for (size_t i = 0; i < x.size(); ++i)
			dilationWork += glm::dot(solver.AnchorReactionsN()[i], x[i] - x[0]);
		CHECK(std::abs(dilationWork - 3.0 * pressure * sample.Volume * scale * scale) < 1.0e-7);

		// A 120 degree rigid rotation about Z has a safe chord (minimum J=1/4)
		// but requires subdivision of the conservative swept-volume bound.
		solver.Reset();
		for (size_t i = 0; i < x.size(); ++i)
		{
			const Vec d = x[i] - x[0];
			const double s = std::sqrt(0.75);
			target[i] = x[0] + Vec(-0.5*d.x - s*d.y, s*d.x - 0.5*d.y, d.z);
		}
		CHECK(solver.Step(Dt, nullptr, 0, target.data(), 6));
		CHECK(solver.LastSubsteps() > 1);
		CHECK(solver.Step(Dt) && solver.Step(Dt));
		CheckGeometry(sample, solver);
		for (size_t i = 0; i < x.size(); ++i)
		{
			CHECK(glm::length(solver.PositionsM()[i] - target[i]) < 1.0e-12);
			CHECK(glm::length(solver.AnchorReactionsN()[i]) < 1.0e-7);
		}
	}

	void FreeMotion(const Sample& sample)
	{
		VolumeMaterial material;
		VolumeSolver solver;
		CHECK(solver.Initialize(sample.Rest.data(), 6, sample.Tets, 4, material));
		// Convert a uniform acceleration to forces using independent mass lumping.
		const Vec gravity(0.0, -9.81, 0.0);
		Points forces;
		forces.fill(Vec(0.0));
		for (const auto& tet : sample.Tets)
		{
			const double mass = material.DensityKgM3 * SignedVolume(tet, sample.Rest.data());
			for (auto i : tet.Vertices)
				forces[i] += 0.25 * mass * gravity;
		}
		CHECK(solver.Step(Dt, forces.data(), 6));
		for (size_t i = 0; i < forces.size(); ++i)
			CHECK(glm::length(solver.VelocitiesMPerS()[i] - Dt * gravity) < 1.0e-10);
		CHECK(solver.Step(Dt));
		const Vec expected = Dt * std::exp(-material.DampingPerSecond * Dt) * gravity;
		for (size_t i = 0; i < forces.size(); ++i)
			CHECK(glm::length(solver.VelocitiesMPerS()[i] - expected) < 1.0e-10);
		CheckGeometry(sample, solver);
	}

	void MovingSupports(const Sample& sample)
	{
		const auto& x = sample.Rest;
		VolumeMaterial material;
		material.DampingPerSecond = 0.0; // isolate external and support impulses
		const float compliance = static_cast<float>(1.0 / (material.ShearModulusPa * sample.Depth));
		const VolumeAnchor anchors[] = { {1, compliance}, {0} };
		const Vec motion = 0.01 * sample.Depth * sample.Normal;
		const Vec end[] = { x[1] - motion, x[0] + motion };
		const Vec mid[] = { x[1] - 0.5 * motion, x[0] + 0.5 * motion };
		Points forces;
		forces.fill(Vec(0.0));
		forces[0] = material.ShearModulusPa * sample.Depth * motion; // direct load on fixed node

		VolumeSolver combined, split;
		CHECK(combined.Initialize(x.data(), 6, sample.Tets, 4, material, anchors, 2));
		CHECK(split.Initialize(x.data(), 6, sample.Tets, 4, material, anchors, 2));
		CHECK(combined.Step(2.0 * Dt, forces.data(), 6, end, 2, 2));
		CHECK(combined.LastSubsteps() == 2);
		CHECK(split.Step(Dt, forces.data(), 6, mid, 2));
		const Vec first[] = { split.AnchorReactionsN()[0], split.AnchorReactionsN()[1] };
		CHECK(split.Step(Dt, forces.data(), 6, end, 2));
		for (size_t i = 0; i < x.size(); ++i)
		{
			CHECK(glm::length(combined.PositionsM()[i] - split.PositionsM()[i]) < 1.0e-10);
			CHECK(glm::length(combined.VelocitiesMPerS()[i] - split.VelocitiesMPerS()[i]) < 1.0e-9);
		}
		CHECK(glm::length(split.PositionsM()[0] - end[1]) == 0.0);
		CHECK(glm::length(split.AnchorReactionsN()[0]) > 0.0);
		CHECK(glm::length(split.PositionsM()[1] - end[0]
			- static_cast<double>(compliance) * split.AnchorReactionsN()[0]) < 1.0e-10);
		Vec netForce = forces[0];
		for (int a = 0; a < 2; ++a)
		{
			const Vec average = 0.5 * (first[a] + split.AnchorReactionsN()[a]);
			CHECK(glm::length(combined.AnchorReactionsN()[a] - average) < 1.0e-8);
			netForce -= combined.AnchorReactionsN()[a];
		}
		Vec momentum(0.0);
		for (const auto& tet : sample.Tets)
		{
			const double mass = material.DensityKgM3 * SignedVolume(tet, x.data());
			for (auto i : tet.Vertices)
				momentum += 0.25 * mass * combined.VelocitiesMPerS()[i];
		}
		CHECK(glm::length(momentum - (2.0 * Dt) * netForce) < 1.0e-9);
	}

	void RejectInvalidInputs(const Sample& sample)
	{
		VolumeSolver solver;
		const auto& x = sample.Rest;
		const auto& tets = sample.Tets;
		const double nan = std::numeric_limits<double>::quiet_NaN();
		CHECK(!solver.Step(Dt) && solver.LastError() == VolumeError::NotInitialized);
		CHECK(solver.Initialize(x.data(), 6, tets, 4, {}, Fixed, 6));
		CHECK(!solver.Step(nan) && !solver.Step(0.0) && !solver.Step(-Dt) && !solver.Step(1.0));
		CHECK(!solver.Step(Dt, nullptr, 0, nullptr, 0, 0));
		CHECK(!solver.Step(Dt, nullptr, 0, nullptr, 0, 1, 0));
		CHECK(!solver.Step(Dt, x.data(), 5) && !solver.Step(Dt, nullptr, 0, x.data(), 5));
		Points corrupt = x;
		corrupt[2].z = nan;
		CHECK(!solver.Step(Dt, corrupt.data(), 6) && solver.LastError() == VolumeError::InvalidForce);
		CHECK(!solver.Step(Dt, nullptr, 0, corrupt.data(), 6) && solver.LastError() == VolumeError::InvalidTarget);
		CHECK(!solver.Initialize(corrupt.data(), 6, tets, 4, {}) && solver.ErrorIndex() == 2);
		VolumeMaterial invalid;
		invalid.DensityKgM3 = -1.0;
		CHECK(!solver.Initialize(x.data(), 6, tets, 4, invalid));
		invalid = {};
		invalid.ShearModulusPa = nan;
		CHECK(!solver.Initialize(x.data(), 6, tets, 4, invalid));
		const VolumeAnchor duplicate[] = { {0}, {0, 0.01f} };
		CHECK(!solver.Initialize(x.data(), 6, tets, 4, {}, duplicate, 2));
		CHECK(solver.LastError() == VolumeError::InvalidAnchor && solver.ErrorIndex() == 1);
		const VolumeTet bad[] = { {{0,1,2,6}}, {{0,1,2,2}}, {{0,2,1,3}} };
		for (const auto& tet : bad)
		{
			CHECK(!solver.Initialize(x.data(), 6, &tet, 1, {}));
			CHECK(solver.LastError() == VolumeError::InvalidTet && solver.ErrorIndex() == 0);
		}
		const VolumeTet repeated[] = { tets[0], {{1,2,0,3}} };
		CHECK(!solver.Initialize(x.data(), 6, repeated, 2, {}) && solver.ErrorIndex() == 1);
		CHECK(!solver.Initialize(x.data(), 6, tets, 1, {}) && solver.LastError() == VolumeError::InvalidVertex);
		corrupt = x;
		corrupt[1] = x[0] + 1.0e-10 * (x[1] - x[0]);
		CHECK(!solver.Initialize(corrupt.data(), 6, tets, 4, {}) && solver.LastError() == VolumeError::InvalidTet);

		// The original domain must still work after every failed reinitialization.
		Points target = x;
		target[1] -= 0.05 * sample.Depth * sample.Normal;
		CHECK(solver.Step(Dt, nullptr, 0, target.data(), 6, 2));
		const Vec velocity = solver.VelocitiesMPerS()[1];
		const Vec reaction = solver.AnchorReactionsN()[1];
		const double volume = solver.SignedVolumeM3();
		CHECK(glm::length(velocity) > 0.0 && glm::length(reaction) > 0.0);
		corrupt = target;
		corrupt[1] = x[0]; // collapse at the end of an otherwise valid interval
		CHECK(!solver.Step(Dt, nullptr, 0, corrupt.data(), 6, 4));
		CHECK(solver.LastError() == VolumeError::Inversion && solver.ErrorIndex() < 4);
		CHECK(solver.SignedVolumeM3() == volume && solver.LastSubsteps() == 2);
		CHECK(glm::length(solver.PositionsM()[1] - target[1]) == 0.0);
		CHECK(glm::length(solver.VelocitiesMPerS()[1] - velocity) == 0.0);
		CHECK(glm::length(solver.AnchorReactionsN()[1] - reaction) == 0.0);
		CHECK(solver.Step(Dt) && glm::length(solver.PositionsM()[1] - target[1]) == 0.0);

		// Both endpoints are positively oriented. The linear motion collapses halfway.
		for (size_t i = 0; i < target.size(); ++i)
			corrupt[i] = x[0] + Vec(-1.0, -1.0, 1.0) * (target[i] - x[0]);
		CHECK(!solver.Step(Dt, nullptr, 0, corrupt.data(), 6));
		CHECK(solver.LastError() == VolumeError::Inversion);
		solver.Reset();
		CHECK(solver.LastSubsteps() == 0 && solver.LastError() == VolumeError::None);
		CHECK(solver.Step(Dt));
		for (size_t i = 0; i < x.size(); ++i)
		{
			CHECK(glm::length(solver.PositionsM()[i] - x[i]) == 0.0);
			CHECK(glm::length(solver.VelocitiesMPerS()[i]) == 0.0);
			CHECK(glm::length(solver.AnchorReactionsN()[i]) < 1.0e-10);
		}
	}
}

int main()
{
	try
	{
		const Sample sample = LoadSample();
		RejectInvalidInputs(sample);
		FreeMotion(sample);
		MovingSupports(sample);
		PrescribedDeformations(sample);
		const double coarse = LoadAndRelease(sample, 60);
		const double fine = LoadAndRelease(sample, 120);
		CHECK(std::abs(coarse - fine) < 0.03 * fine);
		std::puts("Deformation volume tests passed.");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "Deformation volume test failed: %s\n", error.what());
		return 1;
	}
}
