#pragma once

#include "World/Core/Export.h"

#include <glm/vec3.hpp>
#include <cstddef>
#include <cstdint>

namespace World::Deformation
{
	// SI units in one Cartesian frame. The defaults are trial material parameters.
	struct VolumeMaterial
	{
		double DensityKgM3 = 1000.0;
		double BulkModulusPa = 60000.0;
		double ShearModulusPa = 6000.0;
		double DampingPerSecond = 12.0; // exponential velocity drag on dynamic nodes
	};

	struct VolumeTet
	{
		uint32_t Vertices[4]; // det(x1-x0, x2-x0, x3-x0) must be positive
	};

	struct VolumeAnchor
	{
		uint32_t Vertex;
		float ComplianceMPerN = 0.0f; // zero prescribes position, positive is a vector spring
	};

	struct VolumeElementState
	{
		double RestVolumeM3;
		double SignedVolumeM3;
		double PressurePa; // bulk response K(1-J), positive in compression
		double ShearStrain; // Frobenius norm of deviatoric isochoric Green strain
		double MinStretch;
		double MaxStretch;
	};

	static_assert(sizeof(glm::dvec3) == 24 && offsetof(glm::dvec3, x) == 0
		&& offsetof(glm::dvec3, y) == 8 && offsetof(glm::dvec3, z) == 16);
	static_assert(sizeof(VolumeMaterial) == 32 && offsetof(VolumeMaterial, DensityKgM3) == 0
		&& offsetof(VolumeMaterial, BulkModulusPa) == 8 && offsetof(VolumeMaterial, ShearModulusPa) == 16
		&& offsetof(VolumeMaterial, DampingPerSecond) == 24);
	static_assert(sizeof(VolumeTet) == 16 && offsetof(VolumeTet, Vertices) == 0);
	static_assert(sizeof(VolumeAnchor) == 8 && offsetof(VolumeAnchor, Vertex) == 0
		&& offsetof(VolumeAnchor, ComplianceMPerN) == 4);
	static_assert(sizeof(VolumeElementState) == 48 && offsetof(VolumeElementState, RestVolumeM3) == 0
		&& offsetof(VolumeElementState, SignedVolumeM3) == 8 && offsetof(VolumeElementState, PressurePa) == 16
		&& offsetof(VolumeElementState, ShearStrain) == 24 && offsetof(VolumeElementState, MinStretch) == 32
		&& offsetof(VolumeElementState, MaxStretch) == 40);

	enum class VolumeError : uint32_t
	{
		None, NotInitialized, InvalidInput, InvalidMaterial, InvalidVertex, InvalidTet,
		InvalidAnchor, InvalidStep, InvalidForce, InvalidTarget, Inversion, NumericalFailure
	};

	// One CPU domain. Initialization copies all inputs. Failed Initialize/Step calls
	// preserve the last committed state, including targets and reaction forces.
	class WLD_API VolumeSolver
	{
	public:
		VolumeSolver();
		~VolumeSolver();
		VolumeSolver(const VolumeSolver&) = delete;
		VolumeSolver& operator=(const VolumeSolver&) = delete;

		bool Initialize(const glm::dvec3* restPositionsM, uint32_t vertexCount,
			const VolumeTet* tets, uint32_t tetCount, const VolumeMaterial& material,
			const VolumeAnchor* anchors = nullptr, uint32_t anchorCount = 0);
		void Reset(); // rest positions and targets, zero velocities and reactions

		// Loads are constant forces on vertices for this call only. Targets in anchor
		// order interpolate from the previous goals. Omit arrays (nullptr, 0) for
		// zero load / unchanged goals. Request 1..64 substeps of [1 us, 1/30 s]
		// and 1..128 iterations. If the swept volume bound drops to 5% of rest
		// or less, retry with up to 8 times the requested substep count.
		bool Step(double seconds, const glm::dvec3* forcesN = nullptr, uint32_t forceCount = 0,
			const glm::dvec3* targetsM = nullptr, uint32_t targetCount = 0,
			uint32_t substeps = 1, uint32_t iterations = 8);

		// Borrowed until the next successful mutation or destruction. Vertex,
		// anchor and element arrays retain the order supplied to Initialize.
		const glm::dvec3* PositionsM() const;
		const glm::dvec3* VelocitiesMPerS() const;
		const glm::dvec3* AnchorReactionsN() const; // mean force exerted ON each support
		const VolumeElementState* Elements() const;
		double SignedVolumeM3() const;
		uint32_t LastSubsteps() const;
		VolumeError LastError() const;
		uint32_t ErrorIndex() const; // offending input index, tet for inversion, UINT32_MAX if absent

	private:
		struct Impl;
		Impl* m_Impl;
	};
}
