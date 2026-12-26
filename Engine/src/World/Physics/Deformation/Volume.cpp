#include "wldpch.h"
#include "World/Physics/Deformation/Volume.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <utility>
#include <vector>

namespace World::Deformation
{
	namespace
	{
		using Vec = glm::dvec3;
		using Mat = glm::dmat3;
		using Modes = std::array<double, 6>;

		constexpr double MinJacobian = 0.05;
		constexpr double MinStep = 1.0e-6;
		constexpr double MaxStep = 1.0 / 30.0;

		bool Finite(const Vec& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}

		bool Positive(double x)
		{
			return std::isfinite(x) && x > 0.0;
		}

		struct Element
		{
			VolumeTet Tet;
			Mat RestInverse;
			double RestVolume;
			Modes Lambda;
		};

		struct Frame
		{
			std::vector<Vec> Positions, Velocities, Reactions;
			std::vector<VolumeElementState> Results;
			double Volume = 0.0;
			uint32_t Substeps = 0;
		};

		Mat Edges(const VolumeTet& tet, const std::vector<Vec>& x)
		{
			const auto& v = tet.Vertices;
			return Mat(x[v[1]] - x[v[0]], x[v[2]] - x[v[0]], x[v[3]] - x[v[0]]);
		}

		double Dot(const Mat& a, const Mat& b)
		{
			return glm::dot(a[0], b[0]) + glm::dot(a[1], b[1]) + glm::dot(a[2], b[2]);
		}

		// Five orthonormal modes of a symmetric traceless tensor. Their summed
		// squared amplitudes are invariant under rotation of the material frame.
		const double A = 1.0 / std::sqrt(2.0), B = 1.0 / std::sqrt(6.0);
		const Mat Basis[] = {
			Mat(A,0,0, 0,-A,0, 0,0,0), Mat(B,0,0, 0,B,0, 0,0,-2*B),
			Mat(0,A,0, A,0,0, 0,0,0), Mat(0,0,A, 0,0,0, A,0,0), Mat(0,0,0, 0,0,A, 0,A,0)
		};

		// Principal stretches are the square roots of the extreme eigenvalues of F^T F.
		bool Measure(const Mat& f, double j, const VolumeMaterial& material, VolumeElementState& result)
		{
			const Mat metric = glm::transpose(f) * f;
			const double mean = (metric[0][0] + metric[1][1] + metric[2][2]) / 3.0;
			const Mat deviator = metric - Mat(mean);
			const double norm = std::sqrt(Dot(deviator, deviator));
			result.SignedVolumeM3 = result.RestVolumeM3 * j;
			result.PressurePa = material.BulkModulusPa * (1.0 - j);
			result.ShearStrain = 0.5 * std::pow(j, -2.0 / 3.0) * norm;
			double low = mean, high = mean;
			if (norm > 1.0e-14 * mean)
			{
				const double p = norm / std::sqrt(6.0);
				const double r = 0.5 * glm::determinant(deviator / p);
				const double phi = std::acos(std::clamp(r, -1.0, 1.0)) / 3.0;
				high += 2.0 * p * std::cos(phi);
				low += 2.0 * p * std::cos(phi + 2.09439510239319549);
			}
			if (!Positive(low) || !Positive(high))
				return false;
			result.MinStretch = std::sqrt(low);
			result.MaxStretch = std::sqrt(high);
			return Positive(result.SignedVolumeM3) && std::isfinite(result.PressurePa)
				&& std::isfinite(result.ShearStrain);
		}

		// Cholesky of the local XPBD Schur complement. Positive compliance keeps
		// this block definite even when all four nodes have prescribed positions.
		bool SolveBlock(double (&matrix)[6][6], Modes& rhs)
		{
			for (int i = 0; i < 6; ++i)
			{
				for (int k = 0; k <= i; ++k)
				{
					double value = matrix[i][k];
					for (int m = 0; m < k; ++m)
						value -= matrix[i][m] * matrix[k][m];
					if (k == i)
					{
						if (!Positive(value))
							return false;
						matrix[i][i] = std::sqrt(value);
					}
					else
					{
						matrix[i][k] = value / matrix[k][k];
						rhs[i] -= matrix[i][k] * rhs[k];
					}
				}
				rhs[i] /= matrix[i][i];
			}
			for (int i = 5; i >= 0; --i)
			{
				for (int k = i + 1; k < 6; ++k)
					rhs[i] -= matrix[k][i] * rhs[k];
				rhs[i] /= matrix[i][i];
				if (!std::isfinite(rhs[i]))
					return false;
			}
			return true;
		}
	}

	struct VolumeSolver::Impl
	{
		VolumeMaterial Material;
		std::vector<Vec> Rest;
		std::vector<double> Mass, InverseMass;
		std::vector<Element> Elements;
		std::vector<VolumeAnchor> Anchors;
		std::vector<uint32_t> FixedSupport;
		std::vector<Vec> Goals, SubstepGoals, AnchorLambda, Previous;
		Frame Current, Trial;
		VolumeError Error = VolumeError::None;
		uint32_t Index = UINT32_MAX;

		bool Fail(VolumeError error, uint32_t index = UINT32_MAX)
		{
			Error = error;
			Index = index;
			return false;
		}

		void Reset()
		{
			Current.Positions = Rest;
			Current.Velocities.assign(Rest.size(), Vec(0.0));
			Current.Reactions.assign(Anchors.size(), Vec(0.0));
			for (size_t a = 0; a < Anchors.size(); ++a)
				Goals[a] = Rest[Anchors[a].Vertex];
			Current.Volume = 0.0;
			Current.Substeps = 0;
			Current.Results.resize(Elements.size());
			for (size_t t = 0; t < Elements.size(); ++t)
			{
				const double volume = Elements[t].RestVolume;
				Current.Results[t] = { volume, volume, 0.0, 0.0, 1.0, 1.0 };
				Current.Volume += volume;
			}
			Error = VolumeError::None;
			Index = UINT32_MAX;
		}

		bool Build(const Vec* positions, uint32_t count, const VolumeTet* tets, uint32_t tetCount,
			const VolumeMaterial& material, const VolumeAnchor* anchors, uint32_t anchorCount)
		{
			if (!positions || count < 4 || !tets || !tetCount || anchorCount > count || (!anchors && anchorCount))
				return Fail(VolumeError::InvalidInput);
			if (!Positive(material.DensityKgM3) || !Positive(material.BulkModulusPa)
				|| !Positive(material.ShearModulusPa) || !std::isfinite(material.DampingPerSecond)
				|| material.DampingPerSecond < 0.0)
				return Fail(VolumeError::InvalidMaterial);

			Material = material;
			Rest.assign(positions, positions + count);
			for (uint32_t i = 0; i < count; ++i)
				if (!Finite(Rest[i]))
					return Fail(VolumeError::InvalidVertex, i);

			Mass.resize(count, 0.0);
			Elements.reserve(tetCount);
			std::set<std::array<uint32_t, 4>> seen;
			for (uint32_t t = 0; t < tetCount; ++t)
			{
				const auto& v = tets[t].Vertices;
				std::array<uint32_t, 4> key{ v[0], v[1], v[2], v[3] };
				std::sort(key.begin(), key.end());
				if (key.back() >= count || std::adjacent_find(key.begin(), key.end()) != key.end()
					|| !seen.insert(key).second)
					return Fail(VolumeError::InvalidTet, t);

				const Mat dm = Edges(tets[t], Rest);
				const double det = glm::determinant(dm);
				double longest = 0.0;
				for (int i = 0; i < 4; ++i)
					for (int k = i + 1; k < 4; ++k)
						longest = std::max(longest, glm::length(Rest[v[i]] - Rest[v[k]]));
				// Dimensionless quality test. Reject reversed or nearly flat elements
				// before inversion, without imposing an absolute mesh scale.
				if (!Positive(det) || !(det > 1.0e-7 * longest * longest * longest))
					return Fail(VolumeError::InvalidTet, t);
				const double volume = det / 6.0;
				const Mat inverse = glm::inverse(dm);
				if (!Finite(inverse[0]) || !Finite(inverse[1]) || !Finite(inverse[2])
					|| !Positive(volume * material.BulkModulusPa) || !Positive(volume * material.ShearModulusPa))
					return Fail(VolumeError::InvalidTet, t);
				Elements.push_back({ tets[t], inverse, volume, {} });
				for (uint32_t i : v)
					Mass[i] += 0.25 * volume * material.DensityKgM3;
			}

			InverseMass.resize(count);
			for (uint32_t i = 0; i < count; ++i)
			{
				if (!Positive(Mass[i]) || !Positive(1.0 / Mass[i]))
					return Fail(VolumeError::InvalidVertex, i); // includes orphan vertices
				InverseMass[i] = 1.0 / Mass[i];
			}
			FixedSupport.assign(count, UINT32_MAX);
			std::vector<bool> anchored(count, false);
			for (uint32_t a = 0; a < anchorCount; ++a)
			{
				const auto& anchor = anchors[a];
				const uint32_t i = anchor.Vertex;
				if (i >= count || anchored[i] || !std::isfinite(anchor.ComplianceMPerN) || anchor.ComplianceMPerN < 0)
					return Fail(VolumeError::InvalidAnchor, a);
				anchored[i] = true;
				if (anchor.ComplianceMPerN == 0.0f)
				{
					FixedSupport[i] = a;
					InverseMass[i] = 0.0;
				}
				Anchors.push_back(anchor);
			}
			Goals.resize(anchorCount);
			SubstepGoals.resize(anchorCount);
			AnchorLambda.resize(anchorCount);
			Previous.resize(count);
			Reset();
			if (!Positive(Current.Volume))
				return Fail(VolumeError::InvalidInput);
			Trial = Current;
			return true;
		}

		Mat Gradient(const Element& element, const std::vector<Vec>& x) const
		{
			// F = I + grad(u). Subtracting the rest edges first gives exactly I at rest.
			return Mat(1.0) + (Edges(element.Tet, x) - Edges(element.Tet, Rest)) * element.RestInverse;
		}

		static Mat Cofactor(const Mat& f)
		{
			return Mat(glm::cross(f[1], f[2]), glm::cross(f[2], f[0]), glm::cross(f[0], f[1]));
		}

		bool Project(uint32_t t, double invH2)
		{
			auto& e = Elements[t];
			const auto& v = e.Tet.Vertices;
			const Mat f = Gradient(e, Trial.Positions);
			const Mat cofactor = Cofactor(f);
			const double j = glm::dot(f[0], cofactor[0]);
			if (!std::isfinite(j))
				return Fail(VolumeError::NumericalFailure, t);
			if (j <= MinJacobian)
				return Fail(VolumeError::Inversion, t);

			// Energy / V0 = K/2 (J-1)^2 + G ||dev(J^(-2/3) F^T F / 2)||^2.
			// Each shear mode is orthogonal to pure dilatation. For C = s/2 F:(F B),
			// dC/dF = s F B - (2/3) C F^-T. Chain through F = Ds Dm^-1.
			const double s = std::pow(j, -2.0 / 3.0);
			const Mat inverseT = glm::transpose(e.RestInverse);
			Vec gradients[6][4];
			Modes delta;
			double matrix[6][6]{};
			for (int mode = 0; mode < 6; ++mode)
			{
				double c = j - 1.0;
				Mat derivative = cofactor;
				if (mode != 0)
				{
					const Mat scaled = s * (f * Basis[mode - 1]);
					c = 0.5 * Dot(f, scaled);
					derivative = scaled - (2.0 * c / (3.0 * j)) * cofactor;
				}
				const Mat g = derivative * inverseT;
				auto& row = gradients[mode];
				row[0] = -(g[0] + g[1] + g[2]);
				for (int k = 1; k < 4; ++k)
					row[k] = g[k - 1];

				const double compliance = mode == 0 ? 1.0 / Material.BulkModulusPa : 0.5 / Material.ShearModulusPa;
				const double alpha = compliance * invH2 / e.RestVolume;
				if (!Positive(alpha))
					return Fail(VolumeError::NumericalFailure, t);
				delta[mode] = -(c + alpha * e.Lambda[mode]);
				matrix[mode][mode] = alpha;
				for (int other = 0; other <= mode; ++other)
					for (int k = 0; k < 4; ++k)
						matrix[mode][other] += InverseMass[v[k]] * glm::dot(row[k], gradients[other][k]);
			}
			if (!SolveBlock(matrix, delta))
				return Fail(VolumeError::NumericalFailure, t);
			for (int mode = 0; mode < 6; ++mode)
				e.Lambda[mode] += delta[mode];
			for (int k = 0; k < 4; ++k)
			{
				Vec impulseTimesH(0.0);
				for (int mode = 0; mode < 6; ++mode)
					impulseTimesH += gradients[mode][k] * delta[mode];
				const uint32_t i = v[k];
				if (FixedSupport[i] == UINT32_MAX)
					Trial.Positions[i] += InverseMass[i] * impulseTimesH;
				else
					Trial.Reactions[FixedSupport[i]] += impulseTimesH * invH2;
			}
			return true;
		}

		bool CheckElements(bool final)
		{
			if (final)
				Trial.Volume = 0.0;
			for (uint32_t t = 0; t < Elements.size(); ++t)
			{
				const Mat f = Gradient(Elements[t], Trial.Positions);
				const Mat start = Gradient(Elements[t], Previous);
				const double j = glm::determinant(f);
				// det(start + u*(f-start)) is cubic. Bound the entire swept
				// interval by its four Bernstein coefficients, so two axis flips
				// cannot pass the check just because both endpoints are positive.
				const Mat change = f - start;
				const double b1 = glm::determinant(start) + Dot(Cofactor(start), change) / 3.0;
				const double b2 = j - Dot(Cofactor(f), change) / 3.0;
				if (!std::isfinite(j) || !std::isfinite(b1) || !std::isfinite(b2))
					return Fail(VolumeError::NumericalFailure, t);
				if (j <= MinJacobian || b1 <= MinJacobian || b2 <= MinJacobian)
					return Fail(VolumeError::Inversion, t);
				if (final)
				{
					if (!Measure(f, j, Material, Trial.Results[t]))
						return Fail(VolumeError::NumericalFailure, t);
					Trial.Volume += Trial.Results[t].SignedVolumeM3;
					if (!Positive(Trial.Volume))
						return Fail(VolumeError::NumericalFailure, t);
				}
			}
			return true;
		}

		bool Substep(double h, const Vec* forces, const Vec* targets, uint32_t step, uint32_t iterations)
		{
			const double invH2 = 1.0 / (h * h);
			const double drag = std::exp(-Material.DampingPerSecond * h);
			Previous = Trial.Positions;
			for (uint32_t i = 0; i < Rest.size(); ++i)
			{
				if (FixedSupport[i] != UINT32_MAX)
					continue;
				Trial.Positions[i] += (h * drag) * Trial.Velocities[i];
				if (forces)
					Trial.Positions[i] += (h * h * InverseMass[i]) * forces[i];
				if (!Finite(Trial.Positions[i]))
					return Fail(VolumeError::NumericalFailure, i);
			}
			const bool final = step == Trial.Substeps;
			const double fraction = static_cast<double>(step) / Trial.Substeps;
			for (size_t a = 0; a < Anchors.size(); ++a)
			{
				SubstepGoals[a] = !targets ? Goals[a] : final ? targets[a]
					: (1.0 - fraction) * Goals[a] + fraction * targets[a];
				if (Anchors[a].ComplianceMPerN == 0.0f)
					Trial.Positions[Anchors[a].Vertex] = SubstepGoals[a];
				AnchorLambda[a] = Vec(0.0);
			}
			for (auto& element : Elements)
				element.Lambda.fill(0.0);

			for (uint32_t pass = 0; pass < iterations; ++pass)
			{
				for (uint32_t t = 0; t < Elements.size(); ++t)
					if (!Project(t, invH2))
						return false;
				for (size_t a = 0; a < Anchors.size(); ++a)
				{
					if (Anchors[a].ComplianceMPerN == 0.0f)
						continue;
					const uint32_t i = Anchors[a].Vertex;
					const double alpha = Anchors[a].ComplianceMPerN * invH2;
					const Vec c = Trial.Positions[i] - SubstepGoals[a];
					const Vec delta = -(c + alpha * AnchorLambda[a]) / (InverseMass[i] + alpha);
					AnchorLambda[a] += delta;
					Trial.Positions[i] += InverseMass[i] * delta;
				}
			}
			if (!CheckElements(final))
				return false;

			for (uint32_t i = 0; i < Rest.size(); ++i)
			{
				const Vec velocity = (Trial.Positions[i] - Previous[i]) / h;
				if (!Finite(velocity))
					return Fail(VolumeError::NumericalFailure, i);
				if (FixedSupport[i] != UINT32_MAX)
				{
					// Internal impulses were accumulated during projection. Add the
					// direct load and remove the acceleration of the prescribed mass.
					const Vec inertia = (Mass[i] / h) * (velocity - Trial.Velocities[i]);
					Trial.Reactions[FixedSupport[i]] += (forces ? forces[i] : Vec(0.0)) - inertia;
				}
				Trial.Velocities[i] = velocity;
			}
			for (uint32_t a = 0; a < Anchors.size(); ++a)
			{
				Trial.Reactions[a] -= AnchorLambda[a] * invH2;
				if (!Finite(Trial.Reactions[a]))
					return Fail(VolumeError::NumericalFailure, a);
			}
			return true;
		}

		bool Step(double seconds, const Vec* forces, uint32_t forceCount, const Vec* targets,
			uint32_t targetCount, uint32_t substeps, uint32_t iterations)
		{
			if (Rest.empty())
				return Fail(VolumeError::NotInitialized);
			if (!Positive(seconds) || substeps == 0 || substeps > 64 || iterations == 0 || iterations > 128
				|| seconds / substeps < MinStep || seconds / substeps > MaxStep)
				return Fail(VolumeError::InvalidStep);
			if ((forces ? forceCount != Rest.size() : forceCount != 0)
				|| (targets ? targetCount != Anchors.size() : targetCount != 0))
				return Fail(VolumeError::InvalidInput);
			for (uint32_t i = 0; i < forceCount; ++i)
				if (!Finite(forces[i]))
					return Fail(VolumeError::InvalidForce, i);
			for (uint32_t a = 0; a < targetCount; ++a)
				if (!Finite(targets[a]))
					return Fail(VolumeError::InvalidTarget, a);

			// Stage the whole interval. A rejected substep cannot leak an earlier
			// partial motion, an old multiplier or a partial impulse to the caller.
			for (uint32_t count = substeps; ; count *= 2)
			{
				Trial = Current;
				Trial.Substeps = count;
				std::fill(Trial.Reactions.begin(), Trial.Reactions.end(), Vec(0.0));
				const double h = seconds / count;
				uint32_t step = 1;
				for (; step <= count; ++step)
					if (!Substep(h, forces, targets, step, iterations))
						break;
				if (step > count)
					break;
				if (Error != VolumeError::Inversion || count == 8 * substeps || h * 0.5 < MinStep)
					return false;
			}
			for (auto& reaction : Trial.Reactions)
				reaction /= static_cast<double>(Trial.Substeps);
			if (targetCount)
				std::copy_n(targets, targetCount, Goals.begin());
			std::swap(Current, Trial);
			Error = VolumeError::None;
			Index = UINT32_MAX;
			return true;
		}
	};

	VolumeSolver::VolumeSolver() : m_Impl(new Impl) {}
	VolumeSolver::~VolumeSolver() { delete m_Impl; }

	bool VolumeSolver::Initialize(const Vec* positions, uint32_t count, const VolumeTet* tets,
		uint32_t tetCount, const VolumeMaterial& material, const VolumeAnchor* anchors, uint32_t anchorCount)
	{
		Impl candidate;
		if (!candidate.Build(positions, count, tets, tetCount, material, anchors, anchorCount))
			return m_Impl->Fail(candidate.Error, candidate.Index);
		*m_Impl = std::move(candidate);
		return true;
	}

	void VolumeSolver::Reset() { m_Impl->Reset(); }

	bool VolumeSolver::Step(double seconds, const Vec* forces, uint32_t forceCount, const Vec* targets,
		uint32_t targetCount, uint32_t substeps, uint32_t iterations)
	{
		return m_Impl->Step(seconds, forces, forceCount, targets, targetCount, substeps, iterations);
	}

	const Vec* VolumeSolver::PositionsM() const { return m_Impl->Current.Positions.data(); }
	const Vec* VolumeSolver::VelocitiesMPerS() const { return m_Impl->Current.Velocities.data(); }
	const Vec* VolumeSolver::AnchorReactionsN() const { return m_Impl->Current.Reactions.data(); }
	const VolumeElementState* VolumeSolver::Elements() const { return m_Impl->Current.Results.data(); }
	double VolumeSolver::SignedVolumeM3() const { return m_Impl->Current.Volume; }
	uint32_t VolumeSolver::LastSubsteps() const { return m_Impl->Current.Substeps; }
	VolumeError VolumeSolver::LastError() const { return m_Impl->Error; }
	uint32_t VolumeSolver::ErrorIndex() const { return m_Impl->Index; }
}
