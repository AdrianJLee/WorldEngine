// Closest points return affine coordinates. These same weights drive the
// collision gradient, friction, interpolated thickness and reaction impulse.
inline float SegmentParameter(const vec3& p, const vec3& a, const vec3& b)
{
	const vec3 d = b - a;
	const float length2 = Square(d);
	return length2 > 1e-20f ? Unit(glm::dot(p - a, d) / length2) : 0.0f;
}

vec3 ClosestTriangle(const vec3& p, const vec3& a, const vec3& b, const vec3& c)
{
	const vec3 ab = b - a, ac = c - a, ap = p - a;
	const float d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
	if (d1 <= 0 && d2 <= 0) return vec3(1, 0, 0);
	const vec3 bp = p - b;
	const float d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
	if (d3 >= 0 && d4 <= d3) return vec3(0, 1, 0);
	const float vc = d1 * d4 - d3 * d2;
	if (vc <= 0 && d1 >= 0 && d3 <= 0 && d1 > d3)
	{
		const float s = d1 / (d1 - d3);
		return vec3(1 - s, s, 0);
	}
	const vec3 cp = p - c;
	const float d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
	if (d6 >= 0 && d5 <= d6) return vec3(0, 0, 1);
	const float vb = d5 * d2 - d1 * d6;
	if (vb <= 0 && d2 >= 0 && d6 <= 0 && d2 > d6)
	{
		const float s = d2 / (d2 - d6);
		return vec3(1 - s, 0, s);
	}
	const float va = d3 * d6 - d5 * d4;
	if (va <= 0 && d4 >= d3 && d5 >= d6 && d4 - d3 + d5 - d6 > 0)
	{
		const float s = (d4 - d3) / (d4 - d3 + d5 - d6);
		return vec3(0, 1 - s, s);
	}
	const float sum = va + vb + vc;
	if (sum <= 1e-24f)
	{
		const float s = SegmentParameter(p, a, b), t = SegmentParameter(p, a, c), u = SegmentParameter(p, b, c);
		const float dab = Square(p - glm::mix(a, b, s)), dac = Square(p - glm::mix(a, c, t));
		const float dbc = Square(p - glm::mix(b, c, u));
		return dab <= dac && dab <= dbc ? vec3(1 - s, s, 0) : dac <= dbc ? vec3(1 - t, 0, t) : vec3(0, 1 - u, u);
	}
	return vec3(va, vb, vc) / sum;
}

vec2 ClosestSegments(const vec3& a, const vec3& b, const vec3& c, const vec3& d)
{
	const vec3 u = b - a, v = d - c, r = a - c;
	const float uu = Square(u), vv = Square(v), uv = glm::dot(u, v);
	if (uu < 1e-20f) return vec2(0, SegmentParameter(a, c, d));
	if (vv < 1e-20f) return vec2(SegmentParameter(c, a, b), 0);
	const float ur = glm::dot(u, r), vr = glm::dot(v, r);
	const float denom = uu * vv - uv * uv;
	float s = denom > 1e-7f * uu * vv ? Unit((uv * vr - vv * ur) / denom) : 0.0f;
	const float t = (s * uv + vr) / vv;
	if (t < 0) s = Unit(-ur / uu);
	if (t > 1) s = Unit((uv - ur) / uu);
	return vec2(s, Unit(t));
}

// Conservative advancement on the separating axis of the current closest
// features. The extreme projected relative speeds bound all barycentric
// velocities, even when the closest feature changes between two samples.
// The normal pass uses the full contact skin. A redirected trajectory
// gets a second sweep inside that skin, preserving room to slide without
// applying another layer of friction to the same resting contact.
constexpr float InnerSkin = .5f;

template<bool Edges, bool secondary = false>
bool SweepFeatures(const Node& a, const Node& b, const Node& c, const Node& d,
	vec4& coeff, vec3& normal, float& gap, float* hitTime = nullptr)
{
	const vec3 da = a.X - a.Start, db = b.X - b.Start, dc = c.X - c.Start, dd = d.X - d.Start;
	const float bound = (secondary ? InnerSkin : 1.f) * (Edges ? std::max(a.Radius, b.Radius) + std::max(c.Radius, d.Radius)
		: a.Radius + std::max(b.Radius, std::max(c.Radius, d.Radius)));
	float t = 0.0f;
	for (int k = 0; k < 24; ++k)
	{
		const vec3 pa = a.Start + da * t, pb = b.Start + db * t, pc = c.Start + dc * t, pd = d.Start + dd * t;
		vec3 diff;
		if constexpr (Edges)
		{
			const vec2 st = ClosestSegments(pa, pb, pc, pd);
			coeff = vec4(1 - st.x, st.x, st.y - 1, -st.y);
			diff = glm::mix(pa, pb, st.x) - glm::mix(pc, pd, st.y);
		}
		else
		{
			const vec3 bary = ClosestTriangle(pa, pb, pc, pd);
			coeff = vec4(1.0f, -bary);
			diff = (pa - pb) - (pc - pb) * bary.y - (pd - pb) * bary.z;
		}
		const float distance = glm::length(diff);
		if (distance <= bound + 2e-6f)
		{
			if (hitTime) *hitTime = t;
			gap = glm::dot(glm::abs(coeff), vec4(a.Radius, b.Radius, c.Radius, d.Radius));
			if (distance > 1e-8f)
				normal = diff / distance;
			else
			{
				const vec3 velocity = da * coeff.x + db * coeff.y + dc * coeff.z + dd * coeff.w;
				const vec3 axis = Edges ? glm::cross(pb - pa, pd - pc) : glm::cross(pc - pb, pd - pb);
				normal = Direction(axis, Direction(-velocity, vec3(0, 1, 0)));
				if (glm::dot(normal, velocity) > 0) normal = -normal;
			}
			return true;
		}
		const float va = glm::dot(da, diff), vb = glm::dot(db, diff);
		const float vc = glm::dot(dc, diff), vd = glm::dot(dd, diff);
		const float closing = Edges ? std::max(vc, vd) - std::min(va, vb) : std::max(vb, std::max(vc, vd)) - va;
		const float remaining = (distance - bound) * distance;
		if (closing <= 0.0f || remaining > closing * (1.0f - t))
			return false;
		t += remaining / closing;
	}
	return false;
}

constexpr uint32_t TileSize = 4;

// Recognize a lattice from connectivity. Every participating cell must be a
// pair of complementary triangles across a diagonal. A single row of UVs is
// just a hint for the row stride, never sufficient evidence on its own.
std::vector<uint32_t> ClassifyCharts(State& s)
{
	s.Charts.clear();
	const auto& particles = s.Mesh.Particles;
	uint32_t nx = 1;
	while (nx < s.OriginalCount && particles[nx].UV.y == particles[0].UV.y) ++nx;
	if (nx < 3 || s.OriginalCount % nx || s.OriginalCount / nx < 3) return {};
	const uint32_t ny = s.OriginalCount / nx;
	bool closed = false;
	for (const auto& f : s.Faces)
		for (int k = 0; k < 3; ++k)
			if (f.V[k] < s.OriginalCount && f.V[(k + 1) % 3] < s.OriginalCount
				&& ((f.V[k] % nx == 0 && f.V[(k + 1) % 3] % nx == nx - 1)
					|| (f.V[k] % nx == nx - 1 && f.V[(k + 1) % 3] % nx == 0)))
				closed = true;
	s.Columns = nx;
	s.CellsX = closed ? nx : nx - 1;
	s.CellsY = ny - 1;
	const uint32_t width = (s.CellsX + TileSize - 1) / TileSize;
	const uint32_t height = (s.CellsY + TileSize - 1) / TileSize;
	// Avoid quadratic tile-pair enumeration for very large, unpartitioned assets.
	if (width * height > 1024) return {};
	// Include a 2-bit Morton key per axis in each 4x4 group. A stable
	// counting pass builds contiguous spatial subtrees even after edits.
	static_assert(TileSize == 4);
	auto group = [&](uint32_t x, uint32_t y)
	{
		const uint32_t local = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2);
		return ((y / TileSize) * width + x / TileSize) * 16 + local;
	};
	std::vector<uint32_t> groups(s.Faces.size(), width * height * 16);
	std::vector<uint8_t> masks(s.CellsX * s.CellsY, 0);
	for (size_t i = 0; i < s.Faces.size(); ++i)
	{
		const uvec3 v = s.Faces[i].V;
		if (v.x >= s.OriginalCount || v.y >= s.OriginalCount || v.z >= s.OriginalCount)
		{
			// Keep children in the spatial partition of their parent face. They
			// must use the full CCD path, but a succession of strokes should not
			// turn all edited cells into a single enormous overlapping BVH leaf.
			uint32_t x = nx, y = ny, right = 0;
			for (int k = 0; k < 3; ++k)
			{
				const auto& p = particles[v[k]];
				for (int j = 0; j < 3; ++j)
					if (p.SourceWeights[j] > 0.0f)
					{
						x = std::min(x, p.Sources[j] % nx);
						right = std::max(right, p.Sources[j] % nx);
						y = std::min(y, p.Sources[j] / nx);
					}
			}
			if (closed && x == 0 && right == nx - 1) x = nx - 1;
			if (x < s.CellsX && y < s.CellsY)
			{
				groups[i] = group(x, y);
				masks[y * s.CellsX + x] = 255;
			}
			continue;
		}
		const uint32_t y = std::min(v.x / nx, std::min(v.y / nx, v.z / nx));
		uint32_t x = std::min(v.x % nx, std::min(v.y % nx, v.z % nx));
		if (closed && x == 0 && std::max(v.x % nx, std::max(v.y % nx, v.z % nx)) == nx - 1)
			x = nx - 1;
		if (x >= s.CellsX || y >= s.CellsY) continue;
		uint8_t corners = 0;
		for (int k = 0; k < 3; ++k)
		{
			const uint32_t vx = v[k] % nx, vy = v[k] / nx;
			if (vy > y + 1 || (vx != x && vx != (x + 1) % nx)) break;
			corners |= uint8_t(1u << (2 * (vy - y) + (vx != x)));
		}
		if (corners != 7 && corners != 11 && corners != 13 && corners != 14) continue;
		uint8_t& mask = masks[y * s.CellsX + x];
		const uint8_t missing = uint8_t(15 - corners);
		mask = (mask & missing) ? 255 : uint8_t(mask | missing);
		groups[i] = group(x, y);
	}
	size_t complete = 0;
	s.Charts.resize(width * height + 1);
	for (uint32_t i = 0; i < s.Charts.size(); ++i)
	{
		auto& chart = s.Charts[i];
		chart.X = (i % width) * TileSize;
		chart.Y = (i / width) * TileSize;
		chart.Root = Invalid;
		bool valid = i != width * height;
		for (uint32_t y = chart.Y; y < std::min(s.CellsY, chart.Y + TileSize); ++y)
			for (uint32_t x = chart.X; x < std::min(s.CellsX, chart.X + TileSize); ++x)
			{
				const auto mask = masks[y * s.CellsX + x];
				valid &= mask == 6 || mask == 9;
			}
		if (!valid) chart.X = Invalid;
		else ++complete;
	}
	if (complete == 0 && particles.size() == s.OriginalCount)
	{
		s.Charts.clear();
		return {};
	}
	return groups;
}

void State::BuildTree(const std::vector<uint32_t>& parents, const std::vector<Membrane>& previous)
{
	static std::atomic<uint64_t> nextToken {1};
	ContactToken = nextToken.fetch_add(1, std::memory_order_relaxed);
	History.clear();
	HistorySlots.clear();
	const uint32_t count = static_cast<uint32_t>(Faces.size());
	auto oldFeatures = std::move(Features);
	Features.assign(count, 0);
	if (!Dormant.empty())
		for (size_t i=0; i<parents.size(); ++i)
		{
			const uint32_t id=SurfaceToFace[i];
			if (Dormant[Faces[id].V.x]) Features[id]=oldFeatures[parents[i]];
		}
	// These per-rebuild flags are visited for every triangle corner. Byte
	// storage avoids read/modify/write proxies in the feature ownership pass.
	std::vector<uint8_t> seen(Nodes.size(), 0);
	IncidentTips.assign(Edges.size(), glm::uvec2(Invalid));
	for (uint32_t i = 0; i < count; ++i)
	{
		const auto& v = Faces[i].V;
		if (!Dormant.empty() && Dormant[v.x]) continue;
		// Each feature has exactly one owner leaf. This removes repeated contacts
		// without a hash lookup or a global pair buffer in the frame loop.
		for (int k = 0; k < 3; ++k)
		{
			if (!seen[v[k]])
				Features[i] |= uint8_t(1u << k);
			seen[v[k]] = true;
			const uint32_t index = EdgeSlot(v[k], v[(k + 1) % 3]);
			auto& tips = IncidentTips[index];
			const uint32_t tip = v[(k+2)%3];
			if (tips.x == Invalid)
			{
				Features[i] |= uint8_t(8u << k);
				tips.x = tip;
			}
			else
				tips.y = tips.y == Invalid ? tip : tips.x; // ambiguous non-manifold edge
		}
	}
	// Editing only splits or duplicates triangles. Keep the parent hierarchy
	// and replace just the split leaves with balanced children. Update leaf
	// indices after constraint sorting. Only the touched charts lose their
	// injectivity proof. A full repartition bounds depth after repeated edits
	// inside one face or when initializing a different asset.
	const bool scattered = Mesh.Particles.size()>OriginalCount+OriginalCount/3 && Mesh.Performance.AutoPerformance;
	if (!parents.empty() && !Tree.empty() && TreeEdits < (scattered ? 10u : 48u))
	{
		std::vector<uint32_t> offsets(previous.size()+1,0);
		for (auto parent : parents) ++offsets[parent+1];
		std::partial_sum(offsets.begin(),offsets.end(),offsets.begin());
		auto cursor = offsets;
		std::vector<uint32_t> children(count);
		for (size_t i = 0; i < parents.size(); ++i) children[cursor[parents[i]]++] = SurfaceToFace[i];
		const auto oldNodes = static_cast<uint32_t>(Tree.size());
		uint32_t extraDepth = 0;
		auto split = [&](auto&& recurse, uint32_t slot, uint32_t begin, uint32_t end, uint32_t depth) -> void
		{
			extraDepth = std::max(extraDepth, depth);
			Subtrees[slot].Leaves = end-begin;
			if (end == begin+1)
			{
				Tree[slot] = {{},children[begin],Invalid};
				return;
			}
			const uint32_t mid = begin + (end-begin)/2, left = static_cast<uint32_t>(Tree.size());
			const uint32_t chart = Subtrees[slot].ChartId;
			Tree[slot] = {{},left,left+1};
			Tree.resize(left+2);
			Subtrees.resize(left+2,{0,chart});
			recurse(recurse,left,begin,mid,depth+1);
			recurse(recurse,left+1,mid,end,depth+1);
		};
		for (uint32_t node = oldNodes; node-- > 0;)
		{
			const uint32_t a = Tree[node].Left, b = Tree[node].Right;
			if (b != Invalid)
			{
				Subtrees[node].Leaves = Subtrees[a].Leaves + Subtrees[b].Leaves;
				continue;
			}
			const auto first = offsets[a], end = offsets[a+1];
			if (end == first+1 && previous[a].V == Faces[children[first]].V)
			{
				Tree[node].Left = children[first];
				continue;
			}
			const auto chart = Subtrees[node].ChartId;
			if (chart != Invalid) Charts[chart].X = Invalid;
			split(split,node,first,end,0);
		}
		TreeEdits += extraDepth;
		return;
	}
	TreeEdits = 0;
	Tree.clear();
	Tree.reserve(count * 2);
	Subtrees.clear();
	Subtrees.reserve(count * 2);
	std::vector<uint32_t> order(count);
	std::iota(order.begin(), order.end(), 0u);
	// Detached patches can move to opposite sides of the scene and pile
	// up far from their UV neighbours. Repartition in current space.
	Charts.clear();
	auto groups = scattered ? std::vector<uint32_t>{} : ClassifyCharts(*this);
	std::vector<vec3> centers(groups.empty() ? count : 0);
	for (uint32_t i = 0; i < centers.size(); ++i)
	{
		const auto& v = Faces[i].V;
		auto position = [&](uint32_t j) { return scattered ? Mesh.Particles[j].Position : Mesh.Particles[j].Rest; };
		centers[i] = (position(v.x)+position(v.y)+position(v.z))/3.0f;
	}
	if (!groups.empty())
	{
		std::vector<uint32_t> cursor(Charts.size() * 16 + 1, 0);
		for (uint32_t key : groups) ++cursor[key + 1];
		std::partial_sum(cursor.begin(), cursor.end(), cursor.begin());
		for (uint32_t i = 0; i < count; ++i)
		{
			order[cursor[groups[i]]++] = i;
			groups[i] /= 16;
		}
	}
	auto build = [&](auto&& recurse, uint32_t begin, uint32_t end) -> uint32_t
	{
		const uint32_t slot = static_cast<uint32_t>(Tree.size());
		Tree.push_back({{}, order[begin], Invalid});
		Subtrees.push_back({end - begin, Invalid});
		if (!groups.empty())
		{
			const uint32_t lo = groups[order[begin]], hi = groups[order[end - 1]];
			if (lo != hi)
			{
				const auto split = std::lower_bound(order.data() + begin, order.data() + end, (lo + hi + 1) / 2,
					[&](uint32_t id, uint32_t group) { return groups[id] < group; });
				const uint32_t pivot = static_cast<uint32_t>(split - order.data());
				Tree[slot].Left = recurse(recurse, begin, pivot);
				Tree[slot].Right = recurse(recurse, pivot, end);
				return slot;
			}
			Subtrees[slot].ChartId = lo;
			if (Charts[lo].Root == Invalid) Charts[lo].Root = slot;
			if (end - begin > 1)
			{
				const uint32_t mid = begin + (end - begin) / 2;
				Tree[slot].Left = recurse(recurse, begin, mid);
				Tree[slot].Right = recurse(recurse, mid, end);
			}
			return slot;
		}
		if (end - begin == 1)
			return slot;
		// Place the frozen pile below one root. Dynamic-vs-pile sweeps
		// still visit the exact leaves, while pile-vs-pile stops here.
		if (begin == 0 && end == count && DynamicFaces && DynamicFaces < count)
		{
			Tree[slot].Left = recurse(recurse, 0, DynamicFaces);
			Tree[slot].Right = recurse(recurse, DynamicFaces, count);
			return slot;
		}
		vec3 lo = centers[order[begin]], hi = lo;
		for (uint32_t i = begin + 1; i < end; ++i)
		{
			lo = glm::min(lo, centers[order[i]]);
			hi = glm::max(hi, centers[order[i]]);
		}
		const vec3 extents = hi - lo;
		const int axis = extents.x > extents.y ? (extents.x > extents.z ? 0 : 2) : (extents.y > extents.z ? 1 : 2);
		const uint32_t mid = begin + (end - begin) / 2;
		std::nth_element(order.begin() + begin, order.begin() + mid, order.begin() + end, [&](uint32_t a, uint32_t b)
		{
			return centers[a][axis] == centers[b][axis] ? a < b : centers[a][axis] < centers[b][axis];
		});
		Tree[slot].Left = recurse(recurse, begin, mid);
		Tree[slot].Right = recurse(recurse, mid, end);
		return slot;
	};
	build(build, 0, count);
}

// On a rectangular chart F(u,v), let P project onto a local orthonormal
// frame. If sym(P dF) >= k I everywhere, integrating along any straight UV
// segment proves |F(x)-F(y)| >= k |x-y|. Non-incident grid features are at
// least 1/sqrt(2) cells apart. The intervals include both endpoints of every
// swept derivative, so this certificate covers the *whole* linear substep.
bool Separated(const Bounds& u, const Bounds& v, float radius)
{
	const vec3 a = (u.Hi + u.Lo) * 0.5f, b = (v.Hi + v.Lo) * 0.5f;
	const vec3 du = (u.Hi - u.Lo) * 0.5f, dv = (v.Hi - v.Lo) * 0.5f;
	const float margin = 2.828428f * radius + 1e-6f;
	// A fold with steep out-of-plane slopes can still be separated on a
	// coordinate plane, even when its mean tangent is a poor projection.
	auto strongest = [](const vec3& v)
	{
		return v.x > v.y ? (v.x > v.z ? 0 : 2) : (v.y > v.z ? 1 : 2);
	};
	const vec3 ua = glm::abs(a) - du, vb = glm::abs(b) - dv;
	const int i = strongest(ua), j = strongest(vb);
	if (i != j && ua[i] > margin && vb[j] > margin)
	{
		const float skew = std::abs((b[j] < 0 ? -a[j] : a[j]) + (a[i] < 0 ? -b[i] : b[i])) + du[j] + dv[i];
		if ((ua[i] - margin) * (vb[j] - margin) > 0.25f * skew * skew) return true;
	}
	const vec3 x = Direction(a, vec3(0)), y = Direction(b - x * glm::dot(x, b), vec3(0));
	const float minU = glm::dot(a, x) - glm::dot(du, glm::abs(x));
	const float minV = glm::dot(b, y) - glm::dot(dv, glm::abs(y));
	const float skew = std::abs(glm::dot(a, y) + glm::dot(b, x)) + glm::dot(du, glm::abs(y)) + glm::dot(dv, glm::abs(x));
	// Sylvester's criterion on the worst admissible symmetric 2x2 matrix.
	return minU > margin && minV > margin && (minU - margin) * (minV - margin) > 0.25f * skew * skew;
}

void State::PrepareCharts()
{
	for (auto& tile : Charts)
	{
		if (tile.X == Invalid) continue;
		tile.Radius = 0.0f;
		tile.U = tile.V = {vec3(std::numeric_limits<float>::max()), vec3(-std::numeric_limits<float>::max())};
		const uint32_t x1 = std::min(tile.X + TileSize, CellsX), y1 = std::min(tile.Y + TileSize, CellsY);
		for (uint32_t y = tile.Y; y <= y1; ++y)
			for (uint32_t x = tile.X; x <= x1; ++x)
			{
				const uint32_t id = y * Columns + (x == Columns ? 0 : x);
				const Node& p = Nodes[id];
				tile.Radius = std::max(tile.Radius, p.Radius);
				auto include = [&](Bounds& interval, const Node& q)
				{
					const vec3 old = q.Start - p.Start, current = q.X - p.X;
					interval.Lo = glm::min(interval.Lo, glm::min(old, current));
					interval.Hi = glm::max(interval.Hi, glm::max(old, current));
				};
				if (x < x1) include(tile.U, Nodes[x + 1 == Columns ? y * Columns : id + 1]);
				if (y < y1) include(tile.V, Nodes[id + Columns]);
			}
	}
}

// The BVH is ordered by chart before face. For self traversal, stop at a
// pair of chart roots long enough to try the injectivity proof. Never apply
// that proof to an edited region or to a partially missing UV rectangle.
bool SeparatedCharts(const State& s, uint32_t i, uint32_t j)
{
	const auto& a = s.Charts[i];
	const auto& b = s.Charts[j];
	if (a.X == Invalid || b.X == Invalid || b.Y > a.Y + TileSize) return false;
	const uint32_t width = (s.CellsX + TileSize - 1) / TileSize;
	const uint32_t dx = std::max(a.X, b.X) - std::min(a.X, b.X);
	if (dx > TileSize && !(s.Columns == s.CellsX && dx == (width - 1) * TileSize)) return false;
	Bounds u = a.U.Union(b.U), v = a.V.Union(b.V);
	if (dx && a.Y != b.Y)
	{
		const auto& c = s.Charts[i + width];
		const auto& d = s.Charts[j - width];
		if (c.X == Invalid || d.X == Invalid) return false;
		u = u.Union(c.U).Union(d.U);
		v = v.Union(c.V).Union(d.V);
	}
	return Separated(u, v, std::max(a.Radius, b.Radius));
}

template<bool secondary>
void State::QueueContacts(State& other)
{
	// Partition by the number of potential leaf pairs, not by BVH depth or
	// rows of material. A torn tile can now occupy several workers, and an
	// unstructured mesh takes the same path even when it has no chart at all.
	const bool self = this == &other;
	constexpr uint32_t maxPairCost = 1024;
	constexpr uint32_t batchCost = 4096;
	uint32_t cost = 0;
	auto queue = [&](auto&& recurse, uint32_t a, uint32_t b) -> void
	{
		const auto& left = Tree[a];
		const auto& right = other.Tree[b];
		if (SkipPair(a,other,b)) return;
		if constexpr (secondary)
			if (!RedirectedTree[a] && !other.RedirectedTree[b]) return;
		const bool same = self && a == b;
		if (same ? left.Right == Invalid : !left.Box.Overlaps(right.Box)) return;
		const auto x = Subtrees[a], y = other.Subtrees[b];
		const bool charts = !secondary && self && !Charts.empty();
		const bool topA = charts && x.ChartId == Invalid;
		const bool topB = charts && y.ChartId == Invalid;
		if (charts && !topA && !topB && Charts[x.ChartId].Root == a && Charts[y.ChartId].Root == b
			&& SeparatedCharts(*this, x.ChartId, y.ChartId)) return;
		const uint64_t pairs = same ? uint64_t(x.Leaves) * (x.Leaves - 1) / 2 : uint64_t(x.Leaves) * y.Leaves;
		if (topA || topB || pairs > maxPairCost)
		{
			if (same)
			{
				recurse(recurse, left.Left, left.Left);
				recurse(recurse, left.Right, left.Right);
				recurse(recurse, left.Left, left.Right);
			}
			else if (topA != topB ? topA : x.Leaves >= y.Leaves)
			{
				recurse(recurse, left.Left, b);
				recurse(recurse, left.Right, b);
			}
			else
			{
				recurse(recurse, a, right.Left);
				recurse(recurse, a, right.Right);
			}
			return;
		}
		if (!cost || cost + pairs > batchCost)
		{
			if (WorkCount == Work.size()) Work.emplace_back();
			auto& item = Work[WorkCount++];
			item.Other = &other;
			item.Begin = static_cast<uint32_t>(Roots.size());
			cost = 0;
		}
		Roots.emplace_back(a, b);
		Work[WorkCount - 1].End = static_cast<uint32_t>(Roots.size());
		cost += static_cast<uint32_t>(pairs);
	};
	queue(queue, 0, 0);
}

template<bool secondary>
void State::Refit()
{
	if (!secondary && !Unopened.empty())
	{
		// Test the last solved positions, never the tentative end of a
		// grab. Opening is irreversible, even across a subsequent cut.
		// Several strokes may branch at one old corner. Only corners in
		// the same still-closed split can share a contact exemption. Once
		// separated, coincident rest positions are not a reason to ignore CCD.
		FreshCorner.assign(Nodes.size(), Invalid);
		auto group = [&](uint32_t i)
		{
			if (FreshCorner[i] == Invalid) FreshCorner[i] = i;
			while (FreshCorner[i] != i) i = FreshCorner[i];
			return i;
		};
		size_t keep = 0;
		for (const auto pair : Unopened)
		{
			const auto& a = Nodes[pair.x];
			const auto& b = Nodes[pair.y];
			const float gap = a.Radius + b.Radius;
			if (Square(a.Start - b.Start) > gap * gap) continue;
			const auto aGroup = group(pair.x), bGroup = group(pair.y);
			FreshCorner[bGroup] = aGroup;
			Unopened[keep++] = pair;
		}
		Unopened.resize(keep);
		for (const auto pair : Unopened)
		{
			FreshCorner[pair.x] = group(pair.x);
			FreshCorner[pair.y] = group(pair.y);
		}
	}
	if (HasRest) TreeMotion.resize(Tree.size());
	else CachedBounds = false;
	if constexpr (secondary) RedirectedTree.resize(Tree.size());
	else SweepEnd.resize(Nodes.size());
	// Keep full-skin boxes for sleeping leaves in both passes. These are
	// conservative for the inner sweep, whose feature test uses InnerSkin.
	// Sleeping during the life of a cache only adds work to the list.
	// Waking, retiring, edits and changes to the skin invalidate the list.
	const bool cache = !secondary && !CachedBounds && HasRest &&
		(Mesh.ActiveVertices + 256 < Nodes.size() || Mesh.ActiveVertices <= Nodes.size() * 3 / 4);
	if (cache)
	{
		MovingVertices.clear();
		RefitOrder.clear();
		Redirected.assign(Nodes.size(), 0);
		RedirectedTree.assign(Tree.size(), 0);
	}
	auto vertex = [&](size_t i)
	{
		const auto& n = Nodes[i];
		if constexpr (!secondary) SweepEnd[i] = n.X;
		const float radius = (secondary ? InnerSkin : 1.f) * n.Radius;
		Swept[i] = {glm::min(n.X, n.Start) - radius, glm::max(n.X, n.Start) + radius};
	};
	auto refit = [&](size_t i)
	{
		auto& cell = Tree[i];
		if (cell.Right == Invalid)
		{
			const auto& v = Faces[cell.Left].V;
			if (HasRest) TreeMotion[i] = Mesh.Resting[v.x]==2 ? 0 : Mesh.Resting[v.x] ? 2 : 1;
			cell.Box = Swept[v.x].Union(Swept[v.y]).Union(Swept[v.z]);
			if constexpr (secondary) RedirectedTree[i] = Redirected[v.x] | Redirected[v.y] | Redirected[v.z];
		}
		else
		{
			cell.Box = Tree[cell.Left].Box.Union(Tree[cell.Right].Box);
			if (HasRest) TreeMotion[i] = TreeMotion[cell.Left] | TreeMotion[cell.Right];
			if constexpr (secondary) RedirectedTree[i] = RedirectedTree[cell.Left] | RedirectedTree[cell.Right];
		}
	};
	if (CachedBounds)
	{
		for (uint32_t i : MovingVertices) vertex(i);
		for (uint32_t i : RefitOrder) refit(i);
		return;
	}
	for (size_t i = 0; i < Nodes.size(); ++i)
	{
		vertex(i);
		if (cache && !Mesh.Resting[i]) MovingVertices.push_back(uint32_t(i));
	}
	for (size_t i = Tree.size(); i-- > 0;)
	{
		refit(i);
		if (cache && (TreeMotion[i]&1)) RefitOrder.push_back(uint32_t(i));
	}
	CachedBounds = cache;
}

bool State::MarkRedirected(bool first)
{
	if (SweepEnd.empty()) return false;
	Redirected.resize(Nodes.size());
	bool any = false;
	auto mark = [&](size_t i)
	{
		const auto& p = Nodes[i];
		// Refine if either side used a significant part of the remaining
		// skin, or a sliding contact could have changed its closest face.
		const float r = std::max(1.e-5f, p.Radius);
		const float margin = r * (first ? .5f : .08f);
		const bool changed = Square(p.X - SweepEnd[i]) > margin * margin;
		const bool sliding = first && Mesh.Contact[i] > 0.f && Square(p.X - p.Start) > 2.f * r * r;
		Redirected[i] = changed || sliding;
		any |= changed || sliding;
		SweepEnd[i] = p.X;
	};
	ForMovingVertex(mark);
	return any;
}

bool State::ProjectSecondary()
{
	// Restore a separating trajectory, without turning a residual overlap
	// into a second impact. Impulses remain balanced across the two sheets.
	bool moved = false;
	for (auto& c : Secondary)
	{
		Node* p[4];
		ContactNodes(*this, c, p);
		const auto& w = c.Coefficients;
		const vec3 start = (p[1]->Start - p[0]->Start) * w.y + (p[2]->Start - p[0]->Start) * w.z
			+ (p[3]->Start - p[0]->Start) * w.w;
		c.Gap = std::min(c.Gap * InnerSkin, glm::length(start));
	}
	for (int iteration = 0; iteration < 3; ++iteration)
	{
		bool projected = false;
		for (const auto& c : Secondary)
		{
			Node* p[4];
			ContactNodes(*this, c, p);
			const float depth = ContactDepth(c, p);
			if (depth <= 1.e-6f) continue;
			const float inverse = ContactInverseMass(c.Coefficients, p);
			if (inverse <= 0.f) continue;
			const auto impulse = c.Normal * (depth / inverse);
			for (uint32_t k = 0; k < 4; ++k)
			{
				const float w = c.Coefficients[k];
				p[k]->X += impulse * (w * p[k]->InvMass);
				(k < c.Split ? *this : *c.Other).RecordContact(c.V[k], std::abs(w));
			}
			projected = true;
		}
		if (!projected) break;
		moved = true;
	}
	return moved;
}

// Adjacent triangles can each nominate their shared edge in addition to
// the actual face under a sliding point. If walking off the edge into a
// neighbouring face reduces distance, its edge normal would be a false
// sideways stop. Keep free rims, non-manifold fans and positive-time CCD.
inline bool InsideFaceFan(State& s, uint32_t i, uint32_t j, const vec3& toward)
{
	const auto slot=s.EdgeSlot(i,j);
	if (slot==Invalid) return false;
	const auto& tips = s.IncidentTips[slot];
	if (tips.y == Invalid || tips.y == tips.x) return false;
	const vec3& a = s.Nodes[i].Start;
	const vec3 edge = s.Nodes[j].Start - a;
	const vec3 d = toward - glm::dot(edge,toward) / std::max(1.e-20f,Square(edge)) * edge;
	return glm::dot(s.Nodes[tips.x].Start-a,d) > 1.e-5f || glm::dot(s.Nodes[tips.y].Start-a,d) > 1.e-5f;
}

template<bool Edges, bool secondary>
void TestFeatures(State& a, State& b, const uvec4& v, std::vector<Contact>& output, std::vector<Contact>& reverse)
{
	if constexpr (secondary)
		if (!a.Redirected[v.x] && !(Edges ? a : b).Redirected[v.y] && !b.Redirected[v.z] && !b.Redirected[v.w])
			return;
	const Node& n0 = a.Nodes[v.x];
	const Node& n1 = Edges ? a.Nodes[v.y] : b.Nodes[v.y];
	const Node& n2 = b.Nodes[v.z];
	const Node& n3 = b.Nodes[v.w];
	if (n0.InvMass + n1.InvMass + n2.InvMass + n3.InvMass == 0.0f &&
		!a.Fixed(v.x) && !b.Fixed(v.w))
		return;
	vec4 weights;
	vec3 normal;
	float gap = 0.0f, time = 0.0f;
	if (!SweepFeatures<Edges,secondary>(n0, n1, n2, n3, weights, normal, gap, &time))
		return;
	if (&a == &b)
	{
		// Only the actual support of a cut feature can exempt it. An unused
		// corner of the opposing triangle must not cancel a real collision.
		const auto& p = a.Mesh.Particles;
		if (v.x >= a.OriginalCount || v.y >= a.OriginalCount || v.z >= a.OriginalCount || v.w >= a.OriginalCount)
		{
			for (int i = 0; i < (Edges ? 2 : 1); ++i)
				for (int j = Edges ? 2 : 1; j < 4; ++j)
				{
					if (weights[i] == 0.f || weights[j] == 0.f) continue;
					const auto& x = p[v[i]];
					const auto& y = p[v[j]];
					const float rest2 = Square(x.Rest - y.Rest);
					if (rest2 < 1.e-14f && (a.Unopened.empty() || a.FreshCorner[v[i]] == Invalid ||
						a.FreshCorner[v[i]] != a.FreshCorner[v[j]]))
						continue;
					const float near2 = rest2 + 4.0f * gap * gap;
					if (Square(a.Nodes[v[i]].Start - a.Nodes[v[j]].Start) > 2.25f * near2)
						continue;
					for (int m = 0; m < 3; ++m)
						for (int k = 0; k < 3; ++k)
							if (x.SourceWeights[m] > 0 && y.SourceWeights[k] > 0 && x.Sources[m] == y.Sources[k])
								return;
				}
		}
	}
	if (time == 0.f)
	{
		if constexpr (Edges)
		{
			if (weights.x && weights.y && InsideFaceFan(a,v.x,v.y,-normal)) return;
			if (weights.z && weights.w && InsideFaceFan(b,v.z,v.w,normal)) return;
		}
		else if (!weights.y || !weights.z || !weights.w)
		{
			const int i = weights.y ? 1 : 2, j = weights.w ? 3 : 2;
			if (i != j && weights[i] && weights[j] && InsideFaceFan(b,v[i],v[j],normal)) return;
		}
	}
	const float mu = std::sqrt(std::max(0.0f, a.Step->Material.Friction * b.Step->Material.Friction));
	EmitContact(a, b, v, weights, normal, gap, mu, Edges ? 2u : 1u, output, reverse);
}

// Two overlapping swept AABBs often contain parallel sheets with a real
// air gap. Along either start-face normal, each endpoint of every vertex
// trajectory bounds the entire sweep. Include both skins and CCD tolerance.
bool SeparatedByFace(const State& a, const State& b, const uvec3& av, const uvec3& bv)
{
	const auto& x = a.Nodes[av.x];
	const auto& y = a.Nodes[av.y];
	const auto& z = a.Nodes[av.z];
	const vec3 n = glm::cross(y.Start - x.Start, z.Start - x.Start);
	const float n2 = Square(n);
	if (n2 < 1e-20f) return false;
	const float r = std::max(x.Radius, std::max(y.Radius, z.Radius)) + 2e-6f;
	const float length = std::sqrt(n2);
	const float dx = glm::dot(x.X - x.Start, n), dy = glm::dot(y.X - x.Start, n), dz = glm::dot(z.X - x.Start, n);
	const float low = std::min(std::min(0.0f, dx), std::min(dy, dz)) - r * length;
	const float high = std::max(std::max(0.0f, dx), std::max(dy, dz)) + r * length;
	bool above = true, below = true;
	for (int i = 0; i < 3; ++i)
	{
		const auto& p = b.Nodes[bv[i]];
		const float s = glm::dot(p.Start - x.Start, n), e = glm::dot(p.X - x.Start, n);
		above &= std::min(s, e) > high + p.Radius * length;
		below &= std::max(s, e) < low - p.Radius * length;
		if (!(above || below)) return false;
	}
	return true;
}

template<bool secondary>
void State::FindContacts(State& other, uint32_t a, uint32_t b, std::vector<Contact>& forward, std::vector<Contact>& back)
{
	const bool self = this == &other;
	const auto& left = Tree[a];
	const auto& right = other.Tree[b];
	if (SkipPair(a,other,b)) return;
	if constexpr (secondary)
		if (!RedirectedTree[a] && !other.RedirectedTree[b]) return;
	if (self && a == b)
	{
		if (left.Right == Invalid) return;
		FindContacts<secondary>(other, left.Left, left.Left, forward, back);
		FindContacts<secondary>(other, left.Right, left.Right, forward, back);
		FindContacts<secondary>(other, left.Left, left.Right, forward, back);
		return;
	}
	if (!left.Box.Overlaps(right.Box)) return;
	if (left.Right != Invalid || right.Right != Invalid)
	{
		if (right.Right == Invalid || (left.Right != Invalid
			&& Square(left.Box.Hi - left.Box.Lo) >= Square(right.Box.Hi - right.Box.Lo)))
		{
			FindContacts<secondary>(other, left.Left, b, forward, back);
			FindContacts<secondary>(other, left.Right, b, forward, back);
		}
		else
		{
			FindContacts<secondary>(other, a, right.Left, forward, back);
			FindContacts<secondary>(other, a, right.Right, forward, back);
		}
		return;
	}
	const uvec3 av = Faces[left.Left].V, bv = other.Faces[right.Left].V;
	const uint8_t am = Features[left.Left], bm = other.Features[right.Left];
	if (!am && !bm) return;
	if ((!self || (av.x != bv.x && av.x != bv.y && av.x != bv.z && av.y != bv.x && av.y != bv.y
		&& av.y != bv.z && av.z != bv.x && av.z != bv.y && av.z != bv.z))
		&& (SeparatedByFace(*this, other, av, bv) || SeparatedByFace(other, *this, bv, av))) return;
	for (int i = 0; i < 3; ++i)
	{
		const uint32_t p = av[i], q = bv[i];
		if ((am & (1 << i)) && (!self || (p != bv.x && p != bv.y && p != bv.z)) && Swept[p].Overlaps(right.Box))
			TestFeatures<false, secondary>(*this, other, uvec4(p, bv), forward, back);
		if ((bm & (1 << i)) && (!self || (q != av.x && q != av.y && q != av.z)) && other.Swept[q].Overlaps(left.Box))
			TestFeatures<false, secondary>(other, *this, uvec4(q, av), back, forward);
		if (!(am & (8 << i))) continue;
		const uint32_t r = av[(i + 1) % 3];
		const Bounds edgeBounds = Swept[p].Union(Swept[r]);
		if (!edgeBounds.Overlaps(right.Box)) continue;
		for (int j = 0; j < 3; ++j)
		{
			if (!(bm & (8 << j))) continue;
			const uint32_t s = bv[j], t = bv[(j + 1) % 3];
			if (self && (p == s || p == t || r == s || r == t)) continue;
			if (edgeBounds.Overlaps(other.Swept[s].Union(other.Swept[t])))
				TestFeatures<true, secondary>(*this, other, uvec4(p, r, s, t), forward, back);
		}
	}
}

struct RigidSweep
{
	ClothCollider Shape;
	Bounds Box;
	float AngularBound = 0.0f;

	RigidSweep(const ClothCollider& c, float before, float after) : Shape(c)
	{
		Shape.OldA = glm::mix(c.OldA, c.A, before);
		Shape.OldB = glm::mix(c.OldB, c.B, before);
		Shape.OldC = glm::mix(c.OldC, c.C, before);
		Shape.A = glm::mix(c.OldA, c.A, after);
		Shape.B = glm::mix(c.OldB, c.B, after);
		Shape.C = glm::mix(c.OldC, c.C, after);
		Shape.OldRotation = glm::slerp(c.OldRotation, c.Rotation, before);
		Shape.Rotation = glm::slerp(c.OldRotation, c.Rotation, after);
		Box = {glm::min(Shape.OldA, Shape.A), glm::max(Shape.OldA, Shape.A)};
		if (c.Kind == ClothColliderKind::Capsule || c.Kind == ClothColliderKind::Triangle)
			Box = Box.Union({glm::min(Shape.OldB, Shape.B), glm::max(Shape.OldB, Shape.B)});
		if (c.Kind == ClothColliderKind::Triangle)
			Box = Box.Union({glm::min(Shape.OldC, Shape.C), glm::max(Shape.OldC, Shape.C)});
		vec3 extent(std::max(0.0f, c.Radius));
		if (c.Kind == ClothColliderKind::Box)
		{
			const float radius = glm::length(c.HalfExtents);
			const glm::quat delta = Shape.Rotation * glm::conjugate(Shape.OldRotation);
			AngularBound = 2.0f * radius * std::atan2(glm::length(vec3(delta.x, delta.y, delta.z)), std::abs(delta.w));
			const glm::mat3 axes = glm::mat3_cast(Shape.OldRotation);
			extent = glm::abs(axes[0]) * c.HalfExtents.x + glm::abs(axes[1]) * c.HalfExtents.y
				+ glm::abs(axes[2]) * c.HalfExtents.z + AngularBound;
			extent = glm::min(extent, vec3(radius));
		}
		Box.Lo -= extent;
		Box.Hi += extent;
	}

	// Skeleton capsules carry animated endpoints but no rigid orientation.
	// Transport the contact plane with the medial axis so axial sliding is
	// free even when the bone turns between the incident and final samples.
	static vec3 Swing(const vec3& n, const vec3& from, const vec3& to)
	{
		if (from == to || Square(from) < 1e-16f || Square(to) < 1e-16f) return n;
		const vec3 a = glm::normalize(from), b = glm::normalize(to);
		const float cosine = glm::dot(a, b);
		if (cosine < -0.9999f)
			return Direction(n - 2.0f * a * glm::dot(n, a), n);
		const vec3 axis = glm::cross(a, b), first = glm::cross(axis, n);
		return Direction(n + first + glm::cross(axis, first) / (1.0f + cosine), n);
	}

	void RoundSurface(float time, float along, vec3 n, RigidContact& hit) const
	{
		const auto& s = Shape;
		const vec3 oldAxis = s.OldB - s.OldA, axis = s.B - s.A;
		if (s.Kind == ClothColliderKind::Capsule)
			n = Swing(n, glm::mix(oldAxis, axis, time), axis);
		const auto back = s.OldRotation * glm::conjugate(s.Rotation);
		vec3 old = back * n;
		if (s.Kind == ClothColliderKind::Capsule) old = Swing(old, back * axis, oldAxis);
		hit.Normal = n;
		hit.Start = glm::mix(s.OldA, s.OldB, along) + old * s.Radius;
		hit.End = glm::mix(s.A, s.B, along) + n * s.Radius;
	}

	bool HitParticle(const Node& p, RigidContact& hit) const
	{
		const auto& s = Shape;
		const vec3 dx = p.X - p.Start, da = s.A - s.OldA, db = s.B - s.OldB, dc = s.C - s.OldC;
		float t = 0.0f;
		for (int k = 0; k < 32; ++k)
		{
			const vec3 x = p.Start + dx * t, a = s.OldA + da * t;
			float distance = 0.0f;
			vec3 n, local;
			glm::quat q(1, 0, 0, 0);
			if (s.Kind == ClothColliderKind::Box)
			{
				q = glm::slerp(s.OldRotation, s.Rotation, t);
				const vec3 y = glm::conjugate(q) * (x - a);
				local = glm::clamp(y, -s.HalfExtents, s.HalfExtents);
				const vec3 d = y - local;
				distance = glm::length(d);
				if (distance > 1e-9f)
					n = q * (d / distance);
				else
				{
					const vec3 depth = s.HalfExtents - glm::abs(y);
					int axis = depth.y < depth.x ? 1 : 0;
					if (depth.z < depth[axis]) axis = 2;
					vec3 face(0.0f);
					face[axis] = y[axis] >= 0.0f ? 1.0f : -1.0f;
					local[axis] = face[axis] * s.HalfExtents[axis];
					n = q * face;
					distance = -depth[axis];
				}
			}
			else if (s.Kind == ClothColliderKind::Triangle)
			{
				const vec3 b = s.OldB + db * t, c = s.OldC + dc * t;
				local = ClosestTriangle(x, a, b, c);
				const vec3 diff = (x - a) - (b - a) * local.y - (c - a) * local.z;
				distance = glm::length(diff);
				n = Direction(diff, Direction(glm::cross(b - a, c - a), vec3(0, 1, 0)));
				if (distance < 1e-8f && glm::dot(n, dx - da * local.x - db * local.y - dc * local.z) > 0.0f)
					n = -n;
			}
			else
			{
				const vec3 b = s.OldB + db * t;
				local.x = s.Kind == ClothColliderKind::Capsule ? SegmentParameter(x, a, b) : 0.0f;
				const vec3 diff = (x - a) - (b - a) * local.x;
				n = Direction(diff, Direction(glm::mix(da, db, local.x) - dx, vec3(0, 1, 0)));
				distance = glm::length(diff) - s.Radius;
			}
			if (distance <= p.Radius + 2e-6f)
			{
				hit.Normal = n;
				if (s.Kind == ClothColliderKind::Box)
				{
					hit.Start = s.OldA + s.OldRotation * local;
					hit.End = s.A + s.Rotation * local;
					hit.Normal = s.Rotation * (glm::conjugate(q) * n);
				}
				else if (s.Kind == ClothColliderKind::Triangle)
				{
					hit.Start = s.OldA * local.x + s.OldB * local.y + s.OldC * local.z;
					hit.End = s.A * local.x + s.B * local.y + s.C * local.z;
				}
				else RoundSurface(t, local.x, n, hit);
				return true;
			}
			float speed = glm::dot(da - dx, n) + AngularBound;
			if (s.Kind == ClothColliderKind::Capsule || s.Kind == ClothColliderKind::Triangle)
				speed = std::max(speed, glm::dot(db - dx, n));
			if (s.Kind == ClothColliderKind::Triangle)
				speed = std::max(speed, glm::dot(dc - dx, n));
			if (speed <= 0 || distance - p.Radius > speed * (1 - t))
				return false;
			t += (distance - p.Radius) / speed;
		}
		return false;
	}
};

void State::PrepareSweeps(float before, float after)
{
	Sweeps.clear();
	Sweeps.reserve(Step->Colliders.size());
	for (const auto& shape : Step->Colliders)
		Sweeps.emplace_back(shape, before, after);
}

// A box has three contact stencils: cloth point against box surface,
// box corner against cloth face, and box edge against cloth edge. The
// latter two use the same mass, friction and reaction solve as the first.
template<bool EdgePair>
bool SweepBoxFeature(const RigidSweep& sweep, const vec3& localA, const vec3& localB,
	const Node& a, const Node& b, const Node& c, RigidContact& hit)
{
	const auto& s = sweep.Shape;
	const vec3 va = a.X - a.Start, vb = b.X - b.Start, vc = c.X - c.Start;
	const vec3 v = s.A - s.OldA;
	const float radius = std::max(a.Radius, std::max(b.Radius, c.Radius));
	float t = 0.0f;
	for (uint32_t k = 0; k < 32; ++k)
	{
		const auto q = sweep.AngularBound > 0.0f ? glm::slerp(s.OldRotation, s.Rotation, t) : s.Rotation;
		const vec3 center = s.OldA + v * t, r = center + q * localA;
		const vec3 x = a.Start + va * t, y = b.Start + vb * t, z = c.Start + vc * t;
		vec3 diff, local;
		if constexpr (EdgePair)
		{
			const vec3 end = center + q * localB;
			const auto uv = ClosestSegments(x, y, r, end);
			hit.Weights = {1.0f - uv.x, uv.x, 0.0f};
			local = glm::mix(localA, localB, uv.y);
			diff = (x - r) + (y - x) * uv.x - (end - r) * uv.y;
		}
		else
		{
			hit.Weights = ClosestTriangle(r, x, y, z);
			local = localA;
			diff = (x - r) + (y - x) * hit.Weights.y + (z - x) * hit.Weights.z;
		}
		const float distance = glm::length(diff);
		if (distance <= radius + 2e-6f)
		{
			if (std::max(hit.Weights.x, std::max(hit.Weights.y, hit.Weights.z)) >= 0.99999f)
				return false;
			const vec3 axis = EdgePair ? glm::cross(y - x, q * (localB - localA)) : glm::cross(y - x, z - x);
			vec3 n = Direction(diff, Direction(axis, vec3(0, 1, 0)));
			n = glm::conjugate(q) * n;
			const vec3 support = (localA + localB) * 0.5f;
			if (distance < 1e-8f && glm::dot(n, support) < 0.0f) n = -n;
			// Project onto the feature's outward normal cone. Near the end
			// of a cloth edge a small inward component does not invalidate
			// the other supporting plane. A predominantly inward direction
			// belongs to a different feature, such as an adjacent box face.
			for (int j = 0; j < 3; ++j)
				if (support[j] == 0.0f || n[j] * support[j] < 0.0f) n[j] = 0.0f;
			if (Square(n) < 0.25f) return false;
			n = glm::normalize(n);
			hit.Normal = s.Rotation * n;
			hit.Start = s.OldA + s.OldRotation * local;
			hit.End = s.A + s.Rotation * local;
			return true;
		}
		const vec3 n = diff / distance;
		float closing = std::max(glm::dot(v - va, n), glm::dot(v - vb, n));
		if constexpr (!EdgePair) closing = std::max(closing, glm::dot(v - vc, n));
		closing += sweep.AngularBound;
		if (closing <= 0.0f || distance - radius > closing * (1.0f - t)) return false;
		t += (distance - radius) / closing;
	}
	return false;
}

void FindBoxFeatures(State& state, const RigidSweep& sweep, uint32_t collider)
{
	const auto& s = sweep.Shape;
	const auto& tree = state.Tree;
	const auto& nodes = state.Nodes;
	const float radius = glm::length(s.HalfExtents);
	// The maximum distance between an arc and its chord is bounded by
	// r * angle^2 / 8. Include it for broad phase only. Narrow phase
	// evaluates the quaternion on the arc, including both endpoints.
	const float sagitta = sweep.AngularBound * sweep.AngularBound / std::max(8.0f * radius, 1e-12f);
	vec3 local[8];
	Bounds bounds[8];
	for (int i = 0; i < 8; ++i)
	{
		local[i] = s.HalfExtents * vec3(i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1);
		const vec3 start = s.OldA + s.OldRotation * local[i], end = s.A + s.Rotation * local[i];
		bounds[i] = {glm::min(start, end) - sagitta, glm::max(start, end) + sagitta};
	}
	auto visit = [&](auto&& recurse, uint32_t id, int i, int j, const Bounds& box) -> void
	{
		const auto& cell = tree[id];
		if (state.HasRest && !(state.TreeMotion[id]&1)) return;
		if (!box.Overlaps(cell.Box)) return;
		if (cell.Right != Invalid)
		{
			recurse(recurse, cell.Left, i, j, box);
			recurse(recurse, cell.Right, i, j, box);
			return;
		}
		const uvec3 v = state.Faces[cell.Left].V;
		RigidContact hit;
		hit.Collider = collider;
		if (i == j)
		{
			hit.V = v;
			if (SweepBoxFeature<false>(sweep, local[i], local[i], nodes[v.x], nodes[v.y], nodes[v.z], hit))
				state.RigidContacts.push_back(hit);
			return;
		}
		const uint8_t mask = state.Features[cell.Left];
		for (int k = 0; k < 3; ++k)
		{
			if (!(mask & (8u << k))) continue;
			const uint32_t x = v[k], y = v[(k + 1) % 3];
			if (!state.Swept[x].Union(state.Swept[y]).Overlaps(box)) continue;
			hit.V = {x, y, y};
			if (SweepBoxFeature<true>(sweep, local[i], local[j], nodes[x], nodes[y], nodes[y], hit))
				state.RigidContacts.push_back(hit);
		}
	};
	// Query the twenty box features against the root individually. A
	// broad floor with distant edges needs no additional cloth traversal.
	for (int i = 0; i < 8; ++i)
	{
		visit(visit, 0, i, i, bounds[i]);
		for (int bit = 1; bit < 8; bit *= 2)
			if (!(i & bit))
				visit(visit, 0, i, i | bit, bounds[i].Union(bounds[i | bit]));
	}
}

void State::FindRigid()
{
	for (uint32_t j = 0; j < Sweeps.size(); ++j)
	{
		const auto& sweep = Sweeps[j];
		const auto& s = sweep.Shape;
		const Bounds caps[] = {
			{glm::min(s.OldA, s.A) - s.Radius, glm::max(s.OldA, s.A) + s.Radius},
			{glm::min(s.OldB, s.B) - s.Radius, glm::max(s.OldB, s.B) + s.Radius},
			{glm::min(s.OldC, s.C), glm::max(s.OldC, s.C)}
		};
		const float radius = s.Kind == ClothColliderKind::Triangle ? 0.0f : s.Radius;
		const Node points[] = {{s.A, 0.0f, s.OldA, radius}, {s.B, 0.0f, s.OldB, radius}, {s.C, 0.0f, s.OldC, 0.0f}};
		const vec3 segment = s.OldB - s.OldA;
		const float invLength2 = 1.0f / std::max(Square(segment), 1e-20f);
		const float coarseRadius = s.Radius + std::sqrt(std::max(Square(s.A - s.OldA), Square(s.B - s.OldB)));
		auto visit = [&](auto&& recurse, uint32_t index) -> void
		{
			const auto& cell = Tree[index];
			if (HasRest && !(TreeMotion[index]&1)) return;
			if (!cell.Box.Overlaps(sweep.Box)) return;
			if (s.Kind == ClothColliderKind::Capsule)
			{
				const vec3 center = (cell.Box.Hi + cell.Box.Lo) * 0.5f - s.OldA;
				const vec3 d = center - segment * Unit(glm::dot(center, segment) * invLength2);
				const float limit = coarseRadius + 0.5f * glm::length(cell.Box.Hi - cell.Box.Lo);
				if (Square(d) > limit * limit) return;
			}
			if (cell.Right != Invalid)
			{
				recurse(recurse, cell.Left);
				recurse(recurse, cell.Right);
				return;
			}
			const uvec3 v = Faces[cell.Left].V;
			const uint8_t mask = Features[cell.Left];
			for (int k = 0; k < 3; ++k)
			{
				if (!(mask & (1u << k)) || !Swept[v[k]].Overlaps(sweep.Box)) continue;
				if (Nodes[v[k]].InvMass == 0.0f && BodyIndices[j] == Invalid) continue;
				RigidContact hit;
				hit.V = uvec3(v[k]);
				hit.Weights = vec3(1, 0, 0);
				hit.Collider = j;
				if (sweep.HitParticle(Nodes[v[k]], hit))
					RigidContacts.push_back(hit);
			}
			// A small load can pass through the middle of a triangle without
			// touching a vertex. Test sphere centers, capsule caps and triangle
			// corners against faces, plus axes and edges against owned mesh edges.
			if (s.Kind == ClothColliderKind::Box) return;
			vec4 coeff;
			vec3 n;
			float gap, time;
			const int corners = s.Kind == ClothColliderKind::Sphere ? 1 : s.Kind == ClothColliderKind::Capsule ? 2 : 3;
			for (int k = 0; k < corners; ++k)
			{
				if (!caps[k].Overlaps(cell.Box)) continue;
				const Node& cap = points[k];
				if (!SweepFeatures<false>(cap, Nodes[v.x], Nodes[v.y], Nodes[v.z], coeff, n, gap, &time))
					continue;
				const vec3 weights(-coeff.y, -coeff.z, -coeff.w);
				if (std::max(weights.x, std::max(weights.y, weights.z)) > 0.99999f)
					continue; // already covered by a point query
				if (s.Kind == ClothColliderKind::Capsule)
				{
					// An inward cap hemisphere is inside the cylinder. Its
					// plane would oppose motion along the outside of the limb.
					const vec3 axis = glm::mix(segment, s.B - s.A, time);
					if ((k == 0 ? -1.0f : 1.0f) * glm::dot(n, axis) > 1e-6f) continue;
					if (k == 1 && s.A == s.B && s.OldA == s.OldB) continue;
				}
				RigidContact hit {v, weights, -n, cap.Start, cap.X, j};
				if (corners != 3) sweep.RoundSurface(time, static_cast<float>(k), -n, hit);
				RigidContacts.push_back(hit);
			}
			const int segments = corners == 3 ? 3 : corners - 1;
			for (int edge = 0; edge < segments; ++edge)
			{
				const int next = (edge + 1) % corners;
				const Node& start = points[edge];
				const Node& end = points[next];
				const Bounds edgeBox = caps[edge].Union(caps[next]);
				if (!cell.Box.Overlaps(edgeBox)) continue;
				for (int k = 0; k < 3; ++k)
				{
					if (!(mask & (8u << k))) continue;
					const uint32_t x = v[k], y = v[(k + 1) % 3];
					if (!Swept[x].Union(Swept[y]).Overlaps(edgeBox)) continue;
					if (!SweepFeatures<true>(start, end, Nodes[x], Nodes[y], coeff, n, gap, &time)) continue;
					if (coeff.x <= Epsilon || coeff.y <= Epsilon || -coeff.z <= Epsilon || -coeff.w <= Epsilon) continue;
					RigidContact hit {uvec3(x, y, y), vec3(-coeff.z, -coeff.w, 0), -n,
						glm::mix(start.Start, end.Start, coeff.y), glm::mix(start.X, end.X, coeff.y), j};
					if (s.Kind == ClothColliderKind::Capsule) sweep.RoundSurface(time, coeff.y, -n, hit);
					RigidContacts.push_back(hit);
				}
			}
		};
		visit(visit, 0);
		if (s.Kind == ClothColliderKind::Box && Tree[0].Box.Overlaps(sweep.Box))
			FindBoxFeatures(*this, sweep, j);
	}
}

inline vec3 Slide(const vec3& displacement, const vec3& normal)
{
	return displacement - normal * glm::dot(displacement, normal);
}

void State::RecordContact(uint32_t vertex, float weight)
{
	auto& value = Mesh.Contact[vertex];
	if (weight <= value) return;
	if (value == 0.0f && !Step->Colliders.empty() && Nodes[vertex].InvMass > 0.0f)
		Touched.push_back(vertex);
	value = Unit(weight);
}

// Cloth or face contacts can displace a free point into a solid missed by
// its original trajectory. Recheck just the affected vertices. A two-way
// body always stays in the coupled solve, including its reaction impulse.
void State::ConstrainPoint(uint32_t index, bool handle)
{
	auto& p = Nodes[index];
	vec3 support(0);
	for (uint32_t pass = 0; pass < 3; ++pass)
	{
		bool moved = false;
		for (uint32_t j = 0; j < Sweeps.size(); ++j)
		{
			if (BodyIndices[j] != Invalid) continue;
			const auto& sweep = Sweeps[j];
			const Bounds box {glm::min(p.X, p.Start) - p.Radius, glm::max(p.X, p.Start) + p.Radius};
			if (!box.Overlaps(sweep.Box)) continue;
			RigidContact hit;
			if (!sweep.HitParticle(p, hit)) continue;
			const vec3 n = hit.Normal;
			const float depth = p.Radius - glm::dot(p.X - hit.End, n);
			if (depth < -2e-6f) continue;
			if (depth > 2e-6f)
			{
				vec3 correction = depth * n;
				if (!handle)
				{
					const vec3 motion = (p.X - p.Start) - (hit.End - hit.Start);
					const vec3 slip = Slide(motion, n);
					const float compression = std::clamp(-glm::dot(motion, n), 0.0f, depth);
					const float mu = std::sqrt(std::max(0.0f, Step->Material.Friction * sweep.Shape.Friction));
					correction -= slip * std::min(1.0f, mu * compression / std::max(glm::length(slip), 1e-10f));
				}
				// At a corner project onto the new plane while preserving the
				// previous one. Nearly opposite normals have no stable inverse.
				const float blocked = glm::dot(correction, support);
				if (blocked < 0.0f)
				{
					const vec3 tangent = Slide(support, n);
					const float t2 = Square(tangent);
					if (t2 > 0.0625f) correction -= tangent * (blocked / t2);
				}
				p.X += correction;
				moved = true;
			}
			RecordContact(index, 1.0f);
			support = n;
		}
		if (!moved || Sweeps.size() == 1) break;
	}
}

// Project accumulated position multipliers onto the unilateral contact and
// its Coulomb disk. A separating contact can give back earlier corrections.
// Repairing overlap already present at the beginning of the step is a
// geometric correction, not a new impact that should clamp tangential travel.
inline vec3 ContactCorrection(ContactLambda& lambda, const vec3& n, float depth, float massN,
	const vec3& motion, float friction, float massT, float& residual)
{
	const float previous = lambda.Normal;
	lambda.Normal = std::max(0.0f, previous + depth / massN);
	const float delta = lambda.Normal - previous;
	const float overlap = std::max(0.0f, depth + glm::dot(motion, n));
	const float limit = friction * std::min(lambda.Compression / massN,
		std::max(0.0f, lambda.Normal - overlap / massN));
	vec3 tangent(0.0f);
	if (limit > 0.0f)
	{
		tangent = lambda.Tangent - Slide(motion, n) / massT;
		const float length2 = Square(tangent);
		if (length2 > limit * limit) tangent *= limit / std::sqrt(length2);
	}
	const vec3 change = tangent - lambda.Tangent;
	lambda.Tangent = tangent;
	residual = std::max(residual, std::max(std::abs(delta) * massN, glm::length(change) * massT));
	return n * delta + change;
}

// When a loose patch hits the floor, neighbouring rows can stop on different
// substeps. Couple their tensile response back into each contact iteration.
// The unilateral correction leaves compression and dihedral motion free:
// the cloth can buckle and pile up without a false burst of tensile damage.
float State::ProjectImpactStrain(float h)
{
	if (Impact.empty() || std::find(Impact.begin(),Impact.end(),uint8_t(1)) == Impact.end()) return 0.f;
	const auto& material = Step->Material;
	const float compliance = std::max(0.f,material.WarpCompliance + material.WeftCompliance) / (h*h);
	float maximum = 0.f;
	for (const auto index : LooseEdges)
	{
		const auto& e = Edges[index];
		if (!Impact[LooseIsland[e.A]]) continue;
		auto& a = Nodes[e.A];
		auto& b = Nodes[e.B];
		const vec3 d = b.X-a.X;
		const float l2 = Square(d), limit = 1.10f*e.RestLength;
		if (l2 <= limit*limit) continue;
		const float w = a.InvMass+b.InvMass;
		const float stiffness = Stiffness[e.A]+Stiffness[e.B];
		if (w <= Epsilon || stiffness <= Epsilon) continue;
		const float length = std::sqrt(l2);
		// Limit the linearization step on slivers. Keep the equal and
		// opposite impulse along the edge, conserving momentum and torque.
		const float amount = .6f*std::min(.25f*e.RestLength,length-limit);
		const vec3 correction = d*(amount/(length*(w + compliance/stiffness)));
		a.X += a.InvMass*correction;
		b.X -= b.InvMass*correction;
		maximum = std::max(maximum,amount);
	}
	return maximum;
}

float State::Resolve(std::vector<BodyMotion>& bodies, float h, bool measure)
{
	float maximum = measure ? 0.f : ProjectImpactStrain(h);
	// A fold can be pushed back through the narrow load path on each
	// contact iteration. Solve both inequalities together, before CCD's
	// redirected sweep, so the final correction cannot stretch a light lip
	// out of proportion to its neighbours.
	if (!measure && !NotchEdges.empty() && (!Contacts.empty() || !RigidContacts.empty()) &&
		!(CanTear() && Grab != Invalid))
	{
		const float compliance = (Step->Material.WarpCompliance + Step->Material.WeftCompliance)/(h*h);
		const bool passive = Mesh.Performance.Pressure>.25f && (Grab==Invalid || Tethers[Grab].Anchor==Invalid);
		for (int pass = 0; pass < (passive ? 1 : 2); ++pass)
			for (const auto id : (passive ? LoadedTips : NotchEdges))
				maximum = std::max(maximum, LimitStretch(Edges[id],1.024f,1.25f,compliance));
	}
	for (size_t i = 0; i < Contacts.size(); ++i)
	{
		const auto& contact = Contacts[i];
		auto& lambda = ContactImpulses[i];
		Node* p[4];
		ContactNodes(*this, contact, p);
		const float depth = ContactDepth(contact, p);
		if (measure)
		{
			Mesh.MaxPenetration = std::max(Mesh.MaxPenetration, depth);
			auto& otherMax = contact.Other->Mesh.MaxPenetration;
			otherMax = std::max(otherMax, depth);
			continue;
		}
		if (depth < -2e-6f && lambda.Normal == 0.0f) continue;
		const auto& weights = contact.Coefficients;
		if (!lambda.Recorded && depth >= -2e-6f)
		{
			for (uint32_t k = 0; k < 4; ++k)
			{
				auto& owner = k < contact.Split ? *this : *contact.Other;
				owner.RecordContact(contact.V[k], std::abs(weights[k]));
			}
			lambda.Recorded = true;
		}
		const float dynamicDepth = depth - lambda.Overlap;
		if (dynamicDepth <= 0.0f && lambda.Normal == 0.0f) continue;
		float& w = lambda.EffectiveInverseMass;
		if (w < 0.f) w = ContactInverseMass(weights,p);
		if (w == 0.f) continue;
		vec3 motion(0);
		for (int k = 0; k < 4; ++k)
			motion += (p[k]->X - p[k]->Start) * weights[k];
		const vec3 correction = ContactCorrection(lambda, contact.Normal, dynamicDepth, w, motion, contact.Friction, w, maximum);
		for (int k = 0; k < 4; ++k)
			p[k]->X += correction * (p[k]->InvMass * weights[k]);
	}
	for (size_t i = 0; i < RigidContacts.size(); ++i)
	{
		const auto& contact = RigidContacts[i];
		auto& lambda = RigidImpulses[i];
		const auto& shape = Step->Colliders[contact.Collider];
		const auto slot = BodyIndices[contact.Collider];
		const vec3 r = contact.End - shape.CenterOfMass;
		const vec3 n = contact.Normal;
		BodyMotion* body = slot == Invalid ? nullptr : &bodies[slot];
		vec3 surface = contact.End, old = contact.Start;
		if (body)
		{
			surface += body->Translation + glm::cross(body->Rotation, r);
			old += body->OldTranslation + glm::cross(body->OldRotation, r);
		}
		vec3 x(0), motion = old - surface;
		float radius = 0.0f, w = 0.0f, maxGradient = 0.0f;
		for (int k = 0; k < 3; ++k)
		{
			const Node& p = Nodes[contact.V[k]];
			const float alpha = contact.Weights[k];
			x += alpha * (p.X - surface);
			motion += alpha * (p.X - p.Start);
			radius += alpha * p.Radius;
			w += p.InvMass * alpha * alpha;
			maxGradient = std::max(maxGradient, p.InvMass * alpha);
		}
		const float depth = radius - glm::dot(x, n);
		if (!measure && !lambda.Recorded && depth >= -2e-6f)
		{
			for (int k = 0; k < 3; ++k)
				RecordContact(contact.V[k], contact.Weights[k]);
			lambda.Recorded = true;
		}
		if (measure)
		{
			Mesh.MaxPenetration = std::max(Mesh.MaxPenetration, depth);
			continue;
		}
		if (depth <= 0.0f && lambda.Normal == 0.0f) continue;
		auto inverseMass = [&](const vec3& axis)
		{
			if (!body) return w;
			const vec3 torque = glm::cross(r, axis);
			return w + shape.InverseMass + glm::dot(torque, shape.InverseInertia * torque);
		};
		const float massN = std::max(maxGradient, inverseMass(n));
		if (massN <= 1e-12f) continue;
		float massT = massN;
		const vec3 slip = Slide(motion, n);
		if (body && Square(slip) > 1e-18f)
			massT = std::max(std::max(1e-12f, maxGradient), inverseMass(glm::normalize(slip)));
		const float friction = std::sqrt(std::max(0.0f, Step->Material.Friction * shape.Friction));
		const vec3 impulse = ContactCorrection(lambda, n, depth, massN, motion, friction, massT, maximum);
		if (Square(impulse) == 0.0f) continue;
		for (int k = 0; k < 3; ++k)
		{
			Node& p = Nodes[contact.V[k]];
			p.X += impulse * (p.InvMass * contact.Weights[k]);
		}
		if (body)
		{
			body->Translation -= impulse * shape.InverseMass;
			body->Rotation -= shape.InverseInertia * glm::cross(r, impulse);
			Step->Feedback.push_back({shape.Body, contact.End, -impulse / h});
		}
	}
	return maximum;
}
