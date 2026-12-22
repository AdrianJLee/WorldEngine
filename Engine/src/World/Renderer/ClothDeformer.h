#pragma once

#include <glm/glm.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace World
{
	struct ClothFrame;

	namespace ClothDeformer
	{
		// ClothDeform.slang reads five vec4's per simulation vertex. No float3
		// array packing assumptions cross the std430 / GL layout boundary.
		struct Control
		{
			glm::vec4 PositionStress;
			glm::vec4 NormalContact;
			glm::vec4 Tangent;
			glm::vec4 UvPinThickness;
			glm::vec4 Color;
		};
		static_assert(sizeof(Control) == 80);
		static_assert(offsetof(Control, PositionStress) == 0);
		static_assert(offsetof(Control, NormalContact) == 16);
		static_assert(offsetof(Control, Tangent) == 32);
		static_assert(offsetof(Control, UvPinThickness) == 48);
		static_assert(offsetof(Control, Color) == 64);

		struct Parameters
		{
			glm::uvec4 Counts; // proxy vertex count, subdivision, valid history, thickness in micrometres
		};
		static_assert(sizeof(Parameters) == 16 && offsetof(Parameters, Counts) == 0);
		static_assert(sizeof(glm::uvec4) == 16);

		struct Topology
		{
			// Samples before source count: x = control, yz = its two hem
			// neighbours (or self), w = 0. Others: xyz = source triangle,
			// w = B | (C << 8) in subdivision steps, bit 16 tags a hem.
			// Bits 17 and 18 unwrap the skirt chart and select the high side
			// of its UV seam. Seam copies use the same geometric sample.
			// A rim copies a surface sample. For a control on the rim, yz
			// are the incoming and outgoing neighbours in face order.
			std::vector<glm::uvec4> Samples;
			std::vector<uint32_t> Indices;
			// Nonzero only for an assembled unit-detail patch layout. New
			// roots can then follow rims, identified by w=0 and their x ID.
			uint64_t Layout = 0;
			uint32_t Detail = 0;
		};

		// One snapshot per edited garment. A unit-detail bevel depends on
		// ordered material triangles and damage, never the current pose.
		struct UnitPatches
		{
			std::vector<uint32_t> Owner, Indices;
			std::vector<glm::uvec4> Faces, Samples;
			std::vector<glm::uvec3> Offsets, Cursor;
			std::vector<uint8_t> Reuse, Resident;
			// Half-open spans that have never moved or changed in this layout.
			std::vector<glm::uvec2> FixedSamples, FixedIndices;
			uint64_t Layout = 0;
			uint32_t ReusedFaces = 0, SurfaceCount = 0, Assemblies = 0;
			bool Thin = false;
		};

		// Reuse these buffers across garments and cuts. None of the scratch
		// references survive Build or Partition, or cross the GPU boundary.
		struct Scratch
		{
			struct Edge
			{
				uint32_t End, Next, First;
				float MinAltitudeSquared;
				bool Shared, Reversed;
				uint8_t Damage;
			};
			std::vector<Edge> Edges;
			// Unit-detail boundary classification, one link per half edge.
			std::vector<glm::uvec2> HalfEdges;
			std::vector<uint32_t> Heads, Remap, ChangedFaces;
			std::vector<uint32_t> VisibleIndices;
			std::vector<uint8_t> VisibleDamage;
			Topology Edited;
			std::vector<float> U;
			bool ThinRims = false;
		};

		// Solver indices are stable. Only the private render stream gets
		// reordered so resting vertices can stay resident in each frame slot.
		struct Partition
		{
			Topology Stream;
			std::vector<uint32_t> ControlSources;
			uint32_t MovingControls = 0, MovingSamples = 0;
		};

		// Shared by all in-flight slots of one live garment. Versions are
		// assigned after comparing every byte consumed by the shader.
		struct ControlPages
		{
			static constexpr size_t Width = 16;
			std::vector<uint64_t> Changed;
			uint64_t Version = 0;

			// Half-open control ranges. Planning does not commit a slot's
			// version: the caller owns it until the last GL write succeeds.
			using GLRanges = std::array<glm::uvec2,96>;
			size_t PlanGLUploads(size_t count, uint64_t uploaded, GLRanges& ranges) const;
		};

		// Bound the Phong/Hermite lift (6 mm) and the normal-displaced fold (2 mm).
		inline constexpr uint32_t PeriodicU = 1u << 17;
		inline constexpr uint32_t HighSide = 1u << 18;
		inline constexpr uint32_t RimTop = 1u << 19;
		inline constexpr uint32_t RimBottom = 2u << 19;
		inline constexpr uint32_t RimFibre = 3u << 19;
		inline constexpr uint32_t RimMask = 3u << 19;
		inline constexpr uint32_t Torn = 1u << 21;
		inline constexpr uint32_t ReverseEdge = 1u << 22;
		// Bits 24..31 carry stable strand variation, independent of frame time.
		inline constexpr float MaxOffset = 0.008f;
		inline constexpr float MaxRimThickness = 0.010f;
		inline constexpr float MaxRimReach = 2.5f * MaxRimThickness;
		bool Bounds(const ClothFrame& frame, glm::vec3& lo, glm::vec3& hi);
		glm::vec2 MeasureUv(const ClothFrame& frame);
		bool Build(const ClothFrame& frame, uint32_t detail, Topology& topology);
		bool Build(const ClothFrame& frame, uint32_t detail, Topology& topology, Scratch& scratch);
		bool BuildEdited(const ClothFrame& frame, Topology& topology, Scratch& scratch, UnitPatches& patches);
		// Rebase only the snapshot, borrowing the matching, unchanged
		// BuildEdited output. The displayed mesh and its slots stay live.
		bool RefreshEdited(const ClothFrame& frame, const Topology& topology, Scratch& scratch, UnitPatches& patches);
		void PartitionResting(const ClothFrame& frame, const Topology& source, Partition& out, Scratch& scratch);
		void Pack(const ClothFrame& frame, uint8_t debugView, std::vector<Control>& controls,
			const Partition* partition = nullptr, bool includeRest = true, ControlPages* pages = nullptr);
	}
}
