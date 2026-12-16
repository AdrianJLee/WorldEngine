#include "wldpch.h"
#include "World/Renderer/ClothDeformer.h"
#include "World/Physics/ClothSystem.h"

#include <algorithm>
#include <cmath>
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
		struct Edge
		{
			uint32_t End, Next, First;
			float MinAltitudeSquared;
			bool Shared;
		};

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
		for (const glm::vec3& p : frame.Positions)
		{
			if (!Finite(p))
				return false;
			lo = glm::min(lo, p);
			hi = glm::max(hi, p);
		}
		lo -= glm::vec3(MaxOffset);
		hi += glm::vec3(MaxOffset);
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

	static bool Subdivide(const ClothFrame& frame, uint32_t detail, Topology& topology)
	{
		const size_t count = frame.Positions.size();
		const size_t triangles = frame.Indices.size() / 3;
		if (count < 3 || triangles == 0 || frame.Indices.size() % 3 != 0 ||
			std::any_of(frame.Indices.begin(), frame.Indices.end(), [count](uint32_t i) { return i >= count; }))
			return false;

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
		topology.Detail = d;
		samples.clear();
		samples.reserve(count + triangles * (d * d - 1u) / 2u);
		for (uint32_t i = 0; i < count; ++i)
			samples.emplace_back(i, i, i, 0u);
		if (d == 1)
		{
			indices = frame.Indices;
			return true;
		}
		// Each source face always emits exactly d*d triangles. Cutting changes
		// the shared samples, but never the output span of a single face.
		indices.resize(triangles * 3u * d * d);
		uint32_t* write = indices.data();
		std::vector<uint32_t> heads(count, UINT32_MAX);
		std::vector<Edge> edges;
		edges.reserve(triangles * 3 / 2 + count);
		// Edge identity uses simulation *indices*, never positions. A cut may
		// create two coincident vertices which must remain free to separate.
		const auto edgeFirst = [&](uint32_t a, uint32_t b, uint32_t opposite, float altitudeSquared)
		{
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
			edges.push_back({ b, heads[a], first, altitudeSquared, false });
			heads[a] = static_cast<uint32_t>(edges.size() - 1);
			for (uint32_t n = 1; n < d; ++n)
				samples.emplace_back(a, b, opposite, n);
			return first;
		};

		for (size_t i = 0; i < frame.Indices.size(); i += 3)
		{
			const uint32_t a = frame.Indices[i], b = frame.Indices[i + 1], c = frame.Indices[i + 2];
			uint32_t grid[MaxClothDetail+1][MaxClothDetail+1];
			grid[0][0] = a;
			grid[d][0] = b;
			grid[0][d] = c;
			const auto e1 = frame.Positions[b] - frame.Positions[a];
			const auto e2 = frame.Positions[c] - frame.Positions[a];
			const auto area = glm::cross(e1, e2);
			const float longestSquared = std::max({ glm::dot(e1, e1), glm::dot(e2, e2), glm::dot(e1 - e2, e1 - e2), 1.e-16f });
			const float altitudeSquared = glm::dot(area, area) / longestSquared;
			const uint32_t ab = edgeFirst(a, b, c, altitudeSquared);
			const uint32_t ac = edgeFirst(a, c, b, altitudeSquared);
			const uint32_t bc = edgeFirst(b, c, a, altitudeSquared);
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
		for (const auto& edge : edges)
		{
			if (edge.Shared) continue;
			const uint32_t a = samples[edge.First].x, b = edge.End;
			if (a == b) continue;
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
		return true;
	}

	bool Build(const ClothFrame& frame, uint32_t detail, Topology& topology)
	{
		if (!Subdivide(frame,detail,topology)) return false;
		if (frame.Shape != 3 || frame.TexCoords.size() != frame.Positions.size()) return true;
		// The cylindrical skirt is physically welded. Split only the display
		// samples that would interpolate through an entire texture at the wrap.
		auto& samples = topology.Samples;
		auto& indices = topology.Indices;
		std::vector<float> u(samples.size());
		for (size_t i=0;i<samples.size();++i)
		{
			auto& s = samples[i];
			const float a = frame.TexCoords[s.x].x;
			u[i] = a;
			if (!s.w) continue;
			float b = frame.TexCoords[s.y].x - a, c = frame.TexCoords[s.z].x - a;
			b -= std::round(b);
			c -= std::round(c);
			const float value = a + (b * float(s.w&255u) + c * float((s.w>>8)&255u))/float(topology.Detail);
			u[i] = value - std::floor(value);
			s.w |= PeriodicU;
		}
		std::vector<uint32_t> copies(samples.size(),UINT32_MAX);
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

	void Pack(const ClothFrame& frame, uint8_t debugView, std::vector<Control>& controls)
	{
		controls.resize(frame.Positions.size());
		for (size_t i = 0; i < controls.size(); ++i)
		{
			const glm::vec3 n = i < frame.Normals.size() && Finite(frame.Normals[i])
				? frame.Normals[i] : glm::vec3(0, 0, 1);
			const glm::vec4 t = i < frame.Tangents.size() ? frame.Tangents[i] : glm::vec4(1, 0, 0, 1);
			const glm::vec2 uv = i < frame.TexCoords.size() ? frame.TexCoords[i] : glm::vec2(0);
			const ClothWeights w = i < frame.Weights.size() ? frame.Weights[i] : ClothWeights{};
			const float stress = i < frame.Stress.size() ? frame.Stress[i] : 0.0f;
			const float contact = i < frame.Contact.size() ? frame.Contact[i] : 0.0f;
			controls[i] = {
				glm::vec4(frame.Positions[i], std::isfinite(stress) ? std::abs(stress) : 0.0f),
				glm::vec4(n, std::isfinite(contact) ? contact : 1.0f),
				Finite(glm::vec3(t)) && std::isfinite(t.w) ? t : glm::vec4(1, 0, 0, 1),
				glm::vec4(uv, w.MaxDistance <= 0.0f ? 1.0f : w.Pin, w.Thickness),
				Visualization(debugView, frame.WeightChannel, w, stress, contact)
			};
		}
	}
}
