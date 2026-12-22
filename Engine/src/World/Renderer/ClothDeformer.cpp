#include "wldpch.h"
#include "World/Renderer/ClothDeformer.h"
#include "World/Physics/ClothSystem.h"
#include "World/Core/Thread/JobSystem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>

namespace World::ClothDeformer
{
	namespace
	{
		bool Finite(const glm::vec3& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}

		// A source vertex usually has six neighbours. A forward-star adjacency
		// avoids one hash-table allocation per edge on cutting / tearing frames.
		using Edge = Scratch::Edge;
		static_assert(sizeof(Edge) == 20 && offsetof(Edge, End) == 0 && offsetof(Edge, Next) == 4 &&
			offsetof(Edge, First) == 8 && offsetof(Edge, MinAltitudeSquared) == 12 &&
			offsetof(Edge, Shared) == 16 && offsetof(Edge, Reversed) == 17 && offsetof(Edge, Damage) == 18);

		// reserve(exactSize) would allocate for every small cut on a growing
		// mesh, even though these vectors survive until the view is destroyed.
		template<class T>
		void ReserveForCuts(std::vector<T>& values, size_t needed)
		{
			if (needed > values.capacity()) values.reserve(needed + needed / 8);
		}

		bool HasDamage(const ClothFrame& frame)
		{
			if (frame.EdgeDamage.empty() || frame.EdgeDamage.size() != frame.Indices.size()) return false;
			return frame.CutSegments || frame.TornEdges || std::any_of(frame.EdgeDamage.begin(), frame.EdgeDamage.end(),
				[](uint8_t value) { return value == 1 || value == 2; });
		}

		// Sweep a small closed bevel around each exposed lip. The centre of
		// the profile is the original surface vertex, including its Hermite
		// displacement. Share corners by particle ID, never by UV or position.
		void AddRims(Topology& topology, const std::vector<Edge>& edges,
			std::vector<uint32_t>& corners, size_t damaged, bool thin)
		{
			auto& samples = topology.Samples;
			auto& indices = topology.Indices;
			const uint32_t d = topology.Detail;
			const size_t profiles = damaged * (d + 1u);
			// Six triangles per bevel segment, at most two end caps per edge
			// and one optional loose fibre per profile.
			const size_t extraIndices = thin ? damaged * 6u * d : damaged * (18u * d + 6u) + 3u * profiles;
			constexpr size_t limit = 128u * 1024u * 1024u / sizeof(Control);
			if (samples.size() + 3u * profiles > limit ||
				indices.size() + extraIndices > UINT32_MAX)
			{
				WLD_CORE_WARN("[cloth] Damaged edge geometry exceeds the stream limit, preserving the surface mesh");
				return;
			}
			// Leave the same headroom as the GPU stream when a blade advances
			// one cell at a time. Never move the entire surface for every new
			// strip, or construct a checked STL range for each tiny bevel.
			const size_t required = samples.size() + 3u * profiles;
			if (required > samples.capacity())
				samples.reserve(std::min(limit, required + required / 8));
			const size_t firstIndex = indices.size();
			indices.resize(firstIndex + extraIndices);
			auto* write = indices.data() + firstIndex;
			const auto triangle = [&](uint32_t a, uint32_t b, uint32_t c)
			{
				*write++ = a;
				*write++ = b;
				*write++ = c;
			};
			// Fold a joined flag into the temporary lookup. Indices are
			// bounded by the storage range above, so the high bit is free.
			constexpr uint32_t joined = 1u << 31;
			std::fill(corners.begin(), corners.end(), UINT32_MAX);
			for (const auto& edge : edges)
			{
				if (edge.Shared || !edge.Damage) continue;
				const uint32_t a = d == 1 ? edge.First : samples[edge.First].x;
				const uint32_t b = edge.End;
				if (a == b) continue;
				uint32_t last = 0, lastTop = 0;
				for (uint32_t i = 0; i <= d; ++i)
				{
					const uint32_t j = edge.Reversed ? d - i : i;
					const uint32_t base = j == 0 ? a : (j == d ? b : edge.First + j - 1);
					const bool endpoint = !j || j == d;
					const bool canJoin = endpoint && samples[base].y != samples[base].z;
					uint32_t top = canJoin ? corners[base] : UINT32_MAX;
					if (top == UINT32_MAX)
					{
						auto sample = samples[base];
						top = static_cast<uint32_t>(samples.size());
						if (endpoint)
						{
							if (canJoin) corners[base] = top;
							const uint32_t toward = j ? a : b;
							const uint32_t other = sample.y == toward ? sample.z : sample.y;
							sample.y = i ? toward : other;
							sample.z = i ? other : toward;
						}
						else if (edge.Reversed)
							sample.w |= ReverseEdge;
						if (edge.Damage == 2)
						{
							// The same material point keeps its seed when LOD changes.
							uint32_t seed = sample.x * 0x8da6b343u;
							if (!endpoint) seed ^= sample.y * 0xd8163841u ^ (60u * j / d) * 0x9e3779b9u;
							seed = (seed ^ (seed >> 16u)) * 0x7feb352du;
							sample.w |= Torn | (seed & 0xff000000u);
						}
						samples.emplace_back(sample.x, sample.y, sample.z, sample.w | RimTop);
						if (!thin) samples.emplace_back(sample.x, sample.y, sample.z, sample.w | RimBottom);
						if (!thin && endpoint && !canJoin)
							triangle(base, top, top + 1u);
						if (!thin && (sample.w & Torn))
						{
							samples.emplace_back(sample.x, sample.y, sample.z, sample.w | RimFibre);
							triangle(top, top + 1u, top + 2u);
						}
					}
					else
					{
						corners[base] |= joined;
						top &= ~joined;
					}
					if (i)
					{
						// Walk in face order, across the front roll, exposed
						// cross-section and return lip on the reverse side.
						triangle(last, lastTop, base);
						triangle(base, lastTop, top);
						if (!thin)
						{
							triangle(lastTop, lastTop + 1u, top);
							triangle(top, lastTop + 1u, top + 1u);
							triangle(lastTop + 1u, last, top + 1u);
							triangle(top + 1u, last, base);
						}
					}
					last = base;
					lastTop = top;
				}
			}
			// A cut that terminates at an original hem has no next strip.
			for (uint32_t base = 0; !thin && base < corners.size(); ++base)
			{
				const uint32_t top = corners[base];
				if (!(top & joined)) triangle(base, top, top + 1u);
			}
			indices.resize(static_cast<size_t>(write - indices.data()));
		}

		glm::vec4 Heat(float value)
		{
			const glm::vec3 blue(0.015f, 0.05f, 0.4f), cyan(0.0f, 0.72f, 0.85f);
			const glm::vec3 yellow(1.0f, 0.78f, 0.04f), red(1.0f, 0.018f, 0.01f);
			const float t = 3.0f * std::clamp(value, 0.0f, 1.0f);
			return glm::vec4(t < 1.0f ? glm::mix(blue, cyan, t) :
				(t < 2.0f ? glm::mix(cyan, yellow, t - 1.0f) : glm::mix(yellow, red, t - 2.0f)), 1.0f);
		}

		glm::vec4 Visualization(uint8_t view, uint8_t channel, const ClothWeights& w, float stress, float contact)
		{
			if (view == 2) return Heat(w.MaxDistance <= 0.0f ? 1.0f : w.Pin);
			if (view == 3) return Heat(4.0f * std::abs(stress));
			if (view == 5) return Heat(contact);
			if (view != 6) return glm::vec4(1.0f);
			// Log distance preserves contrast over centimetre-scale paint edits
			// while retaining distinct colours all the way out to 100 metres.
			switch (channel)
			{
				case 1: return Heat(std::log1p(100.0f * std::max(0.0f, w.MaxDistance)) / std::log(10001.0f));
				case 2: return Heat(0.5f * std::sqrt(std::max(w.Stiffness, 0.0f)));
				case 3: return Heat(0.5f * std::sqrt(std::max(w.Thickness, 0.0f)));
				case 4: return Heat(0.5f * std::sqrt(std::max(w.Strength, 0.0f)));
				default: return Heat(w.Pin);
			}
		}
	}

	bool Bounds(const ClothFrame& frame, glm::vec3& lo, glm::vec3& hi)
	{
		if (frame.Positions.size() < 3 || frame.Indices.empty() || frame.Indices.size() % 3 != 0)
			return false;
		lo = glm::vec3(std::numeric_limits<float>::max());
		hi = -lo;
		for (size_t i = 0; i < frame.Positions.size(); ++i)
		{
			if (i < frame.Resting.size() && frame.Resting[i] == 2) continue;
			const auto& p = frame.Positions[i];
			if (!Finite(p))
				return false;
			lo = glm::min(lo, p);
			hi = glm::max(hi, p);
		}
		if (lo.x > hi.x) return false;
		const float margin = MaxOffset + (HasDamage(frame) ? MaxRimReach : 0.0f);
		lo -= glm::vec3(margin);
		hi += glm::vec3(margin);
		return true;
	}

	// Build has already validated the indices. Integrate the lengths of dP/du
	// and dP/dv over UV area. Cancelling the Jacobian avoids division by tiny
	// per-triangle areas on cut edges and non-uniform imported tessellations.
	glm::vec2 MeasureUv(const ClothFrame& frame)
	{
		if (frame.TexCoords.size() != frame.Positions.size()) return glm::vec2(0.0f);
		glm::dvec2 sum(0.0);
		double total = 0.0;
		for (size_t k = 0; k + 2 < frame.Indices.size(); k += 3)
		{
			const auto a = frame.Indices[k], b = frame.Indices[k + 1], c = frame.Indices[k + 2];
			if (a < frame.Resting.size() && frame.Resting[a] == 2) continue;
			const auto e1 = frame.Positions[b] - frame.Positions[a];
			const auto e2 = frame.Positions[c] - frame.Positions[a];
			auto d1 = frame.TexCoords[b] - frame.TexCoords[a];
			auto d2 = frame.TexCoords[c] - frame.TexCoords[a];
			// A generated skirt has a welded U wrap between its last and first
			// column. Do not count the seam as a second full-width UV island.
			if (frame.Shape == 3)
			{
				d1.x -= std::round(d1.x);
				d2.x -= std::round(d2.x);
			}
			const float area = std::abs(d1.x * d2.y - d2.x * d1.y);
			if (!(area > 1e-12f)) continue;
			sum.x += glm::length(e1 * d2.y - e2 * d1.y);
			sum.y += glm::length(e2 * d1.x - e1 * d2.x);
			total += area;
		}
		if (total <= 0.0 || !std::isfinite(sum.x) || !std::isfinite(sum.y)) return glm::vec2(0.0f);
		return glm::min(glm::vec2(sum / total), glm::vec2(1000.0f));
	}

#include "World/Renderer/ClothUnitPatches.inl"

	// At unit detail the surface index stream is the solver mesh. No
	// triangle grids, edge samples or altitude comparisons are needed.
	// Keep a compact forward star just long enough to reject all shared
	// edges, including repeated windings and non-manifold fans.
	static void UnitSurface(const UnitInput& frame, Topology& topology, Scratch& scratch, UnitPatches* cache)
	{
		if (cache) cache->SurfaceCount = uint32_t(frame.Indices.size());
		const bool reuse = cache && MatchPatches(frame, scratch, *cache);
		auto& samples = topology.Samples;
		auto& heads = scratch.Heads;
		auto& links = scratch.HalfEdges;
		auto& damaged = scratch.Edges;
		const auto& indices = frame.Indices;
		if (reuse)
		{
			topology.Indices.clear();
			scratch.ChangedFaces.clear();
		}
		else topology.Indices = indices;
		heads.assign(samples.size(), UINT32_MAX);
		links.resize(indices.size());
		damaged.clear();
		// Control indices are bounded by the 128 MiB storage limit.
		constexpr uint32_t shared = 1u << 31;
		const auto visit = [&](uint32_t side, uint32_t a, uint32_t b)
		{
			if (a > b) std::swap(a, b);
			for (uint32_t j = heads[a]; j != UINT32_MAX; j = links[j].y)
				if ((links[j].x & ~shared) == b)
				{
					links[j].x |= shared;
					links[side].x = shared;
					return;
				}
			links[side] = { b, heads[a] };
			heads[a] = side;
		};
		for (uint32_t i = 0; i < indices.size(); i += 3)
		{
			const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
			if (reuse && cache->Reuse[a]) continue;
			if (reuse)
			{
				scratch.ChangedFaces.push_back(i);
				topology.Indices.push_back(a);
				topology.Indices.push_back(b);
				topology.Indices.push_back(c);
			}
			visit(i, a, b);
			visit(i + 2, c, a);
			visit(i + 1, b, c);
		}
		const auto attach = [&](uint32_t v, uint32_t neighbour)
		{
			auto& sample = samples[v];
			if (sample.w == 0) sample.y = neighbour;
			if (sample.w == 1) sample.z = neighbour;
			++sample.w;
		};
		const auto emit = [&](uint32_t side, uint32_t a, uint32_t b)
		{
			if ((links[side].x & shared) || a == b) return;
			attach(a, b);
			attach(b, a);
			const uint8_t kind = frame.EdgeDamage[side];
			if (kind == 1 || kind == 2)
				damaged.push_back({std::max(a,b), UINT32_MAX, std::min(a,b), 0.f, false, a > b, kind});
		};
		// Preserve the general path's visitation order. It determines
		// winding and the fibre seed at joined torn/cut corners.
		const auto emitFace = [&](uint32_t i)
		{
			const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
			emit(i, a, b);
			emit(i + 2, c, a);
			emit(i + 1, b, c);
		};
		if (reuse)
			for (uint32_t i : scratch.ChangedFaces) emitFace(i);
		else
			for (uint32_t i = 0; i < indices.size(); i += 3) emitFace(i);
		for (auto& s : samples)
		{
			if (reuse && cache->Reuse[s.x]) s = cache->Samples[s.x];
			else if (s.w != 2) s.y = s.z = s.x;
			s.w = 0;
		}
		if (!damaged.empty()) AddRims(topology, damaged, heads, damaged.size(), scratch.ThinRims);
		if (cache && !reuse) CapturePatches(frame, topology, scratch, *cache);
	}

	static bool Subdivide(const ClothFrame& frame, uint32_t detail, Topology& topology, Scratch& scratch, UnitPatches* cache = nullptr)
	{
		const size_t count = frame.Positions.size();
		size_t triangles = frame.Indices.size() / 3;
		if (count < 3 || triangles == 0 || frame.Indices.size() % 3 != 0 ||
			std::any_of(frame.Indices.begin(), frame.Indices.end(), [count](uint32_t i) { return i >= count; }))
			return false;
		// Retirement is permanent for an island. Retain the solver's control
		// numbering in this source topology, but never subdivide retired faces.
		const bool retired = frame.Resting.size() == count &&
			std::find(frame.Resting.begin(), frame.Resting.end(), uint8_t(2)) != frame.Resting.end();
		if (retired)
			for (size_t i = 0; i < frame.Indices.size(); i += 3)
				if (frame.Resting[frame.Indices[i]] == 2) --triangles;

		// Stay below the guaranteed 128 MiB storage range for an 80 B extension
		// stream. Use a conservative bound even for disconnected triangles.
		constexpr size_t maxVertices = 128u * 1024u * 1024u / 80u;
		if (count > maxVertices || triangles > UINT32_MAX / 3u)
			return false;
		uint32_t d = std::clamp(detail, 1u, uint32_t(MaxClothDetail));
		while (d > 1 && count + triangles * ((d + 1u) * (d + 2u) / 2u - 3u) > maxVertices)
			--d;

		auto& samples = topology.Samples;
		auto& indices = topology.Indices;
		topology.Layout = 0;
		topology.Detail = d;
		samples.clear();
		ReserveForCuts(samples, count + triangles * (d * d - 1u) / 2u);
		for (uint32_t i = 0; i < count; ++i)
			samples.emplace_back(i, i, i, 0u);
		const auto* damage = frame.EdgeDamage.size() == frame.Indices.size() ? frame.EdgeDamage.data() : nullptr;
		if (d == 1 && frame.Indices.size() <= UINT32_MAX &&
			(!retired || (cache && frame.RecycledFragments && triangles && HasDamage(frame))))
		{
			if (!retired && !HasDamage(frame)) indices = frame.Indices;
			else
			{
				// Prove the worst case fits before combining independent
				// patches. Larger meshes retain the original overflow policy.
				const bool fits = triangles * 3 <= (maxVertices - count) / 6;
				UnitSurface(UnitView(frame,scratch,retired),topology,scratch,fits ? cache : nullptr);
			}
			return true;
		}
		// Each source face always emits exactly d*d triangles. Cutting changes
		// the shared samples, but never the output span of a single face.
		indices.resize(triangles * 3u * d * d);
		uint32_t* write = indices.data();
		auto& heads = scratch.Heads;
		auto& edges = scratch.Edges;
		heads.assign(count, UINT32_MAX);
		edges.clear();
		ReserveForCuts(edges, triangles * 3 / 2 + count);
		// Edge identity uses simulation *indices*, never positions. A cut may
		// create two coincident vertices which must remain free to separate.
		const auto edgeFirst = [&](uint32_t a, uint32_t b, uint32_t opposite, float altitudeSquared, size_t side)
		{
			const bool reversed = a > b;
			if (a > b) std::swap(a, b);
			for (uint32_t next = heads[a]; next != UINT32_MAX; next = edges[next].Next)
			{
				if (edges[next].End == b)
				{
					edges[next].Shared = true;
					// A freshly cut sliver can abut a regular face. Its shorter
					// altitude must constrain the shared edge, regardless of winding.
					if (altitudeSquared < edges[next].MinAltitudeSquared)
					{
						edges[next].MinAltitudeSquared = altitudeSquared;
						for (uint32_t n = 0; n < d - 1; ++n)
							samples[edges[next].First + n].z = opposite;
					}
					return edges[next].First;
				}
			}
			const uint32_t first = static_cast<uint32_t>(samples.size());
			const uint8_t kind = damage && damage[side] <= 2 ? damage[side] : uint8_t(0);
			// With no interior samples, First stores the canonical start.
			edges.push_back({ b, heads[a], d == 1 ? a : first, altitudeSquared, false, reversed, kind });
			heads[a] = static_cast<uint32_t>(edges.size() - 1);
			for (uint32_t n = 1; n < d; ++n)
				samples.emplace_back(a, b, opposite, n);
			return first;
		};

		for (size_t i = 0; i < frame.Indices.size(); i += 3)
		{
			const uint32_t a = frame.Indices[i], b = frame.Indices[i + 1], c = frame.Indices[i + 2];
			if (retired && frame.Resting[a] == 2) continue;
			uint32_t grid[MaxClothDetail+1][MaxClothDetail+1];
			grid[0][0] = a;
			grid[d][0] = b;
			grid[0][d] = c;
			float altitudeSquared = 0.f;
			if (d > 1)
			{
				const auto e1 = frame.Positions[b] - frame.Positions[a];
				const auto e2 = frame.Positions[c] - frame.Positions[a];
				const auto area = glm::cross(e1, e2);
				const float longestSquared = std::max({ glm::dot(e1, e1), glm::dot(e2, e2), glm::dot(e1 - e2, e1 - e2), 1.e-16f });
				altitudeSquared = glm::dot(area, area) / longestSquared;
			}
			const uint32_t ab = edgeFirst(a, b, c, altitudeSquared, i);
			const uint32_t ac = edgeFirst(c, a, b, altitudeSquared, i + 2);
			const uint32_t bc = edgeFirst(b, c, a, altitudeSquared, i + 1);
			for (uint32_t j = 1; j < d; ++j)
			{
				grid[j][0] = ab + (a < b ? j : d - j) - 1;
				grid[0][j] = ac + (a < c ? j : d - j) - 1;
				grid[d - j][j] = bc + (b < c ? j : d - j) - 1;
				for (uint32_t k = 1; j + k < d; ++k)
				{
					grid[j][k] = static_cast<uint32_t>(samples.size());
					samples.emplace_back(a, b, c, j | (k << 8u));
				}
			}
			for (uint32_t j = 0; j < d; ++j)
				for (uint32_t k = 0; j + k < d; ++k)
				{
					*write++ = grid[j][k];
					*write++ = grid[j + 1][k];
					*write++ = grid[j][k + 1];
					if (j + k + 1 < d)
					{
						*write++ = grid[j + 1][k];
						*write++ = grid[j + 1][k + 1];
						*write++ = grid[j][k + 1];
					}
				}
		}
		// Only one-face edges form a hem. Each control's own sample has
		// two spare index lanes. Store the two neighbours there, never welding
		// coincident vertices on opposite lips of a cut. During construction w
		// counts half-edges. At a branch or open end the tangent is one-sided.
		const auto attach = [&](uint32_t v, uint32_t neighbour)
		{
			auto& sample = samples[v];
			if (sample.w == 0) sample.y = neighbour;
			if (sample.w == 1) sample.z = neighbour;
			++sample.w;
		};
		size_t damaged = 0;
		for (const auto& edge : edges)
		{
			if (edge.Shared) continue;
			const uint32_t a = d == 1 ? edge.First : samples[edge.First].x, b = edge.End;
			if (a == b) continue;
			if (edge.Damage) ++damaged;
			attach(a, b);
			attach(b, a);
			for (uint32_t n = 0; n < d - 1; ++n)
				samples[edge.First + n].w |= 1u << 16u;
		}
		for (uint32_t i = 0; i < count; ++i)
		{
			auto& sample = samples[i];
			if (sample.w != 2) sample.y = sample.z = i;
			sample.w = 0;
		}
		if (damaged) AddRims(topology, edges, heads, damaged, scratch.ThinRims);
		return true;
	}

	bool Build(const ClothFrame& frame, uint32_t detail, Topology& topology)
	{
		Scratch scratch;
		return Build(frame, detail, topology, scratch);
	}

	bool BuildEdited(const ClothFrame& frame, Topology& topology, Scratch& scratch, UnitPatches& patches)
	{
		patches.ReusedFaces = 0;
		if (frame.Shape == 3) return Build(frame, 1, topology, scratch);
		// Keep the previous output alive while building only the changing
		// part. An ordinary build can hand over its complete arrays directly.
		if (!Subdivide(frame, 1, scratch.Edited, scratch, &patches)) return false;
		if (patches.ReusedFaces) AssemblePatches(patches, scratch, topology);
		else std::swap(topology, scratch.Edited);
		return true;
	}

	bool RefreshEdited(const ClothFrame& frame, const Topology& topology, Scratch& scratch, UnitPatches& patches)
	{
		if (!topology.Layout || topology.Layout!=patches.Layout || topology.Detail!=1 ||
			frame.Shape==3 || frame.Positions.size()!=patches.Reuse.size() ||
			frame.Indices.size()%3 || frame.EdgeDamage.size()!=frame.Indices.size() ||
			(frame.RecycledFragments && frame.Resting.size()!=frame.Positions.size())) return false;
		if (std::any_of(frame.Indices.begin(),frame.Indices.end(),
			[&](uint32_t id) { return id>=frame.Positions.size(); })) return false;
		const auto input = UnitView(frame,scratch,frame.RecycledFragments!=0);
		if (input.Indices.size()!=patches.SurfaceCount) return false;
		// The caller verified the source revision and retirement count.
		// Keep FixedSamples/FixedIndices for the mesh still on screen. A
		// subsequent edit will assemble a new layout and replace both.
		scratch.ThinRims = patches.Thin;
		CapturePatches(input,topology,scratch,patches);
		return true;
	}

	bool Build(const ClothFrame& frame, uint32_t detail, Topology& topology, Scratch& scratch)
	{
		if (!Subdivide(frame,detail,topology,scratch)) return false;
		if (frame.Shape != 3 || frame.TexCoords.size() != frame.Positions.size()) return true;
		// The cylindrical skirt is physically welded. Split only the display
		// samples that would interpolate through an entire texture at the wrap.
		auto& samples = topology.Samples;
		auto& indices = topology.Indices;
		auto& u = scratch.U;
		u.resize(samples.size());
		for (size_t i=0;i<samples.size();++i)
		{
			auto& s = samples[i];
			const float a = frame.TexCoords[s.x].x;
			u[i] = a;
			if (!(s.w & 65535u)) continue;
			float b = frame.TexCoords[s.y].x - a, c = frame.TexCoords[s.z].x - a;
			b -= std::round(b);
			c -= std::round(c);
			const float value = a + (b * float(s.w&255u) + c * float((s.w>>8)&255u))/float(topology.Detail);
			u[i] = value - std::floor(value);
			s.w |= PeriodicU;
		}
		auto& copies = scratch.Remap;
		copies.assign(samples.size(),UINT32_MAX);
		for (size_t k=0;k<indices.size();k+=3)
		{
			const float a = u[indices[k]], b = u[indices[k+1]], c = u[indices[k+2]];
			if (std::max({a,b,c})-std::min({a,b,c}) <= .5f) continue;
			for (size_t j=0;j<3;++j)
			{
				auto& index = indices[k+j];
				if (u[index] >= .5f) continue;
				auto& copy = copies[index];
				if (copy == UINT32_MAX)
				{
					if (samples.size() >= 128u*1024u*1024u/sizeof(Control)) return false;
					auto duplicate = samples[index];
					duplicate.w |= HighSide;
					copy = static_cast<uint32_t>(samples.size());
					samples.push_back(duplicate);
				}
				index = copy;
			}
		}
		return true;
	}

	void PartitionResting(const ClothFrame& frame, const Topology& source, Partition& out, Scratch& scratch)
	{
		const size_t count = frame.Positions.size();
		auto& remap = scratch.Remap;
		remap.assign(count, UINT32_MAX);
		auto& stream = out.Stream;
		stream.Layout = 0;
		stream.Detail = source.Detail;
		stream.Samples.clear();
		stream.Indices.clear();
		ReserveForCuts(stream.Samples, source.Samples.size());
		ReserveForCuts(stream.Indices, source.Indices.size());
		auto& sources = out.ControlSources;
		sources.clear();
		ReserveForCuts(sources, count);
		// An island changes state as a unit, including both hem neighbours
		// and the opposite control used to bound each interpolated edge.
		for (uint8_t state = 0; state <= 1; ++state)
		{
			for (uint32_t i = 0; i < count; ++i)
			{
				if (frame.Resting[i] != state) continue;
				remap[i] = static_cast<uint32_t>(sources.size());
				sources.push_back(i);
			}
			if (!state) out.MovingControls = static_cast<uint32_t>(sources.size());
		}
		// HemTangentDelta uses u_Samples[controlId].yz, so the control
		// prefix stays in lockstep with the packed control buffer. At d=1
		// there are no interpolated edges and even these samples can move.
		const auto append = [&](uint32_t i)
		{
			auto s = source.Samples[i];
			s.x = remap[s.x];
			s.y = remap[s.y];
			s.z = remap[s.z];
			stream.Samples.push_back(s);
		};
		if (source.Detail > 1)
			for (uint32_t i : sources) append(i);
		const uint32_t first = source.Detail > 1 ? static_cast<uint32_t>(count) : 0;
		auto& slots = scratch.Heads;
		slots.resize(source.Samples.size());
		for (uint32_t i = 0; i < first; ++i) slots[i] = remap[i];
		for (uint8_t state = 0; state <= 1; ++state)
		{
			for (uint32_t i = first; i < source.Samples.size(); ++i)
			{
				if (frame.Resting[source.Samples[i].x] != state) continue;
				slots[i] = static_cast<uint32_t>(stream.Samples.size());
				append(i);
			}
			if (!state) out.MovingSamples = out.MovingControls ? static_cast<uint32_t>(stream.Samples.size()) : 0;
		}
		// Preserve face order, including both sides of the seam, rim caps
		// and any torn fibres. No sorting of the shared scene snapshot.
		if (sources.size() == count)
		{
			stream.Indices.resize(source.Indices.size());
			std::transform(source.Indices.begin(), source.Indices.end(), stream.Indices.begin(),
				[&](uint32_t id) { return slots[id]; });
			return;
		}
		for (size_t i = 0; i < source.Indices.size(); i += 3)
		{
			if (frame.Resting[source.Samples[source.Indices[i]].x] == 2) continue;
			for (size_t j = 0; j < 3; ++j) stream.Indices.push_back(slots[source.Indices[i + j]]);
		}
	}

	static inline Control MakeControl(const glm::vec3& p, const glm::vec3& n, const glm::vec4& t, const glm::vec2& uv,
		const ClothWeights& w, float stress, float contact, const glm::vec4& color)
	{
		return {
			glm::vec4(p, std::isfinite(stress) ? std::abs(stress) : 0.0f),
			glm::vec4(Finite(n) ? n : glm::vec3(0, 0, 1), std::isfinite(contact) ? contact : 1.0f),
			Finite(glm::vec3(t)) && std::isfinite(t.w) ? t : glm::vec4(1, 0, 0, 1),
			glm::vec4(uv, w.MaxDistance <= 0.0f ? 1.0f : w.Pin, w.Thickness),
			color
		};
	}

	size_t ControlPages::PlanGLUploads(size_t count, uint64_t uploaded, GLRanges& ranges) const
	{
		if (!count) return 0;
		if (uploaded && uploaded<=Version && Changed.size()==(count+Width-1)/Width)
		{
			// Bridge up to 4 KiB of unchanged data per gap. With many
			// scattered pieces try 16 KiB before falling back to a single
			// write. Never issue partial GL calls while deciding the budget.
			for (size_t gap : {4096u/sizeof(Control),16384u/sizeof(Control)})
			{
				size_t writes = 0, page = 0;
				for (; page<Changed.size(); ++page)
				{
					if (Changed[page]<=uploaded) continue;
					const size_t begin = page*Width;
					const uint32_t end = uint32_t(std::min(count,begin+Width));
					if (writes && begin-ranges[writes-1].y<=gap)
						ranges[writes-1].y = end;
					else
					{
						if (writes==ranges.size()) break;
						ranges[writes++] = {uint32_t(begin),end};
					}
				}
				if (page==Changed.size()) return writes;
			}
		}
		ranges[0] = {0u,uint32_t(count)};
		return 1;
	}

	void Pack(const ClothFrame& frame, uint8_t debugView, std::vector<Control>& controls,
		const Partition* partition, bool includeRest, ControlPages* pages)
	{
		const size_t previous = controls.size();
		controls.resize(partition ? partition->ControlSources.size() : frame.Positions.size());
		const size_t count = partition && !includeRest ? partition->MovingControls : controls.size();
		constexpr size_t width = ControlPages::Width;
		const size_t blocks = (count+width-1)/width;
		if (pages)
		{
			++pages->Version;
			pages->Changed.resize(blocks,pages->Version);
		}
		// No graphics API access on workers. Finish the entire staging
		// array (or the moving prefix of a partition) before upload.
		const uint32_t ranges = count>=8192 && JobSystem::IsRunning() && JobSystem::ParallelAllowed()
			? std::min({8u,JobSystem::WorkerCount()+1,uint32_t(count/4096)}) : 1;
		auto packRange = [&](uint32_t range)
		{
			const auto make = [&](size_t dst)
			{
				const size_t i = partition ? partition->ControlSources[dst] : dst;
				const glm::vec3 n = i < frame.Normals.size() ? frame.Normals[i] : glm::vec3(0, 0, 1);
				const glm::vec4 t = i < frame.Tangents.size() ? frame.Tangents[i] : glm::vec4(1, 0, 0, 1);
				const glm::vec2 uv = i < frame.TexCoords.size() ? frame.TexCoords[i] : glm::vec2(0);
				const ClothWeights w = i < frame.Weights.size() ? frame.Weights[i] : ClothWeights{};
				const float stress = i < frame.Stress.size() ? frame.Stress[i] : 0.0f;
				const float contact = i < frame.Contact.size() ? frame.Contact[i] : 0.0f;
				return MakeControl(frame.Positions[i], n, t, uv, w, stress, contact,
					Visualization(debugView, frame.WeightChannel, w, stress, contact));
			};
			if (!pages)
			{
				const size_t begin=range*count/ranges, end=(range+1)*count/ranges;
				for (size_t dst = begin; dst < end; ++dst) controls[dst] = make(dst);
				return;
			}
			// Assign whole pages to workers. Sleeping is not proof of equal
			// normals, contact, weights or position during a fade or wake.
			std::array<Control,ControlPages::Width> packed;
			const size_t first = range*blocks/ranges, last = (range+1)*blocks/ranges;
			for (size_t block = first; block < last; ++block)
			{
				const size_t begin = block*width, size = std::min(width,count-begin);
				for (size_t i=0; i<size; ++i) packed[i] = make(begin+i);
				const size_t bytes = size*sizeof(Control);
				if (begin+size<=previous && !std::memcmp(controls.data()+begin,packed.data(),bytes)) continue;
				std::memcpy(controls.data()+begin,packed.data(),bytes);
				pages->Changed[block] = pages->Version;
			}
		};
		if (ranges>1) JobSystem::ParallelFor(ranges,1u,packRange);
		else packRange(0);
	}
}
