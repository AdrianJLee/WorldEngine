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
template<bool Edges>
bool SweepFeatures(const Node& a, const Node& b, const Node& c, const Node& d,
	vec4& coeff, vec3& normal, float& gap)
{
	const vec3 da = a.X - a.Start, db = b.X - b.Start, dc = c.X - c.Start, dd = d.X - d.Start;
	const float bound = Edges ? std::max(a.Radius, b.Radius) + std::max(c.Radius, d.Radius)
		: a.Radius + std::max(b.Radius, std::max(c.Radius, d.Radius));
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

void State::BuildTree()
{
	const uint32_t count = static_cast<uint32_t>(Faces.size());
	Tree.clear();
	Tree.reserve(count * 2);
	Features.assign(count, 0);
	std::vector<uint32_t> order(count);
	std::iota(order.begin(), order.end(), 0u);
	auto groups = ClassifyCharts(*this);
	std::vector<vec3> centers(groups.empty() ? count : 0);
	// These per-rebuild flags are visited for every triangle corner. Byte
	// storage avoids read/modify/write proxies in the feature ownership pass.
	std::vector<uint8_t> seen(Nodes.size(), 0);
	std::vector<uint8_t> edges(Edges.size(), 0);
	for (uint32_t i = 0; i < count; ++i)
	{
		const auto& v = Faces[i].V;
		if (groups.empty()) centers[i] = (Mesh.Particles[v.x].Rest + Mesh.Particles[v.y].Rest + Mesh.Particles[v.z].Rest) / 3.0f;
		// Each feature has exactly one owner leaf. This removes repeated contacts
		// without a hash lookup or a global pair buffer in the frame loop.
		for (int k = 0; k < 3; ++k)
		{
			if (!seen[v[k]])
				Features[i] |= uint8_t(1u << k);
			seen[v[k]] = true;
			const uint32_t index = EdgeSlot(v[k], v[(k + 1) % 3]);
			if (!edges[index])
				Features[i] |= uint8_t(8u << k);
			edges[index] = true;
		}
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

// Edited tiles lose the separation certificate and require full swept
// traversal. Smaller consecutive jobs distribute a long cut across workers
// without changing contact order when the job buffers are merged.
inline uint32_t SelfBatch(const State& s)
{
	return s.Nodes.size() == s.OriginalCount ? 8u : 3u;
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

void State::FindSelfContacts(uint32_t slot)
{
	auto& contacts = SelfWork[slot];
	contacts.clear();
	if (Charts.empty())
	{
		FindContacts(*this, 0, 0, contacts, contacts);
		return;
	}
	const uint32_t width = (CellsX + TileSize - 1) / TileSize;
	auto visit = [&](uint32_t i)
	{
		const Chart& a = Charts[i];
		if (a.Root == Invalid) return;
		for (uint32_t j = i; j < Charts.size(); ++j)
		{
			const Chart& b = Charts[j];
			if (b.Root == Invalid || !Tree[a.Root].Box.Overlaps(Tree[b.Root].Box)) continue;
			if (a.X != Invalid && b.X != Invalid && b.Y <= a.Y + TileSize)
			{
				const uint32_t dx = std::max(a.X, b.X) - std::min(a.X, b.X);
				if (dx <= TileSize || (Columns == CellsX && dx == (width - 1) * TileSize))
				{
					Bounds u = a.U.Union(b.U), v = a.V.Union(b.V);
					float radius = std::max(a.Radius, b.Radius);
					bool complete = true;
					// Two diagonal tiles require the other corners of their UV hull.
					if (dx && a.Y != b.Y)
					{
						const auto& c = Charts[i + width];
						const auto& d = Charts[j - width];
						complete = c.X != Invalid && d.X != Invalid;
						if (complete)
						{
							u = u.Union(c.U).Union(d.U);
							v = v.Union(c.V).Union(d.V);
						}
					}
					if (complete && Separated(u, v, radius)) continue;
				}
			}
			FindContacts(*this, a.Root, b.Root, contacts, contacts);
		}
	};
	const uint32_t batch = SelfBatch(*this);
	const uint32_t end = std::min(static_cast<uint32_t>(Charts.size()), (slot + 1) * batch);
	for (uint32_t i = slot * batch; i < end; ++i) visit(i);
}

void State::Refit()
{
	for (size_t i = 0; i < Nodes.size(); ++i)
	{
		const auto& n = Nodes[i];
		Swept[i] = {glm::min(n.X, n.Start) - n.Radius, glm::max(n.X, n.Start) + n.Radius};
	}
	for (size_t i = Tree.size(); i-- > 0;)
	{
		auto& cell = Tree[i];
		if (cell.Right == Invalid)
		{
			const auto& v = Faces[cell.Left].V;
			cell.Box = Swept[v.x].Union(Swept[v.y]).Union(Swept[v.z]);
		}
		else
			cell.Box = Tree[cell.Left].Box.Union(Tree[cell.Right].Box);
	}
}

template<bool Edges>
void TestFeatures(State& a, State& b, const uvec4& v, std::vector<Contact>& output)
{
	const Node& n0 = a.Nodes[v.x];
	const Node& n1 = Edges ? a.Nodes[v.y] : b.Nodes[v.y];
	const Node& n2 = b.Nodes[v.z];
	const Node& n3 = b.Nodes[v.w];
	if (n0.InvMass + n1.InvMass + n2.InvMass + n3.InvMass == 0.0f)
		return;
	vec4 weights;
	vec3 normal;
	float gap = 0.0f;
	if (!SweepFeatures<Edges>(n0, n1, n2, n3, weights, normal, gap))
		return;
	if (&a == &b)
	{
		// Duplicated cut lips and sub-thickness slivers start coincident. Applying
		// a finite rest offset to these features would launch a newly cut sheet.
		const auto& p = a.Mesh.Particles;
		if (v.x >= a.OriginalCount || v.y >= a.OriginalCount || v.z >= a.OriginalCount || v.w >= a.OriginalCount)
		{
			for (int i = 0; i < (Edges ? 2 : 1); ++i)
				for (int j = Edges ? 2 : 1; j < 4; ++j)
				{
					const auto& x = p[v[i]];
					const auto& y = p[v[j]];
					// Re-enable contact once the two lips have moved away from
					// their original one-ring neighborhood.
					const float near2 = Square(x.Rest - y.Rest) + 4.0f * gap * gap;
					if (Square(a.Nodes[v[i]].Start - a.Nodes[v[j]].Start) > 2.25f * near2)
						continue;
					for (int m = 0; m < 3; ++m)
						for (int k = 0; k < 3; ++k)
							if (x.SourceWeights[m] > 0 && y.SourceWeights[k] > 0 && x.Sources[m] == y.Sources[k])
								return;
				}
		}
	}
	const float mu = std::sqrt(std::max(0.0f, a.Step->Material.Friction * b.Step->Material.Friction));
	output.push_back({&b, v, weights, normal, gap, mu, Edges ? 2u : 1u});
}

void State::FindContacts(State& other, uint32_t a, uint32_t b, std::vector<Contact>& forward, std::vector<Contact>& back)
{
	const bool self = this == &other;
	const auto& left = Tree[a];
	const auto& right = other.Tree[b];
	if (self && a == b)
	{
		if (left.Right == Invalid) return;
		FindContacts(other, left.Left, left.Left, forward, back);
		FindContacts(other, left.Right, left.Right, forward, back);
		FindContacts(other, left.Left, left.Right, forward, back);
		return;
	}
	if (!left.Box.Overlaps(right.Box)) return;
	if (left.Right != Invalid || right.Right != Invalid)
	{
		if (right.Right == Invalid || (left.Right != Invalid
			&& Square(left.Box.Hi - left.Box.Lo) >= Square(right.Box.Hi - right.Box.Lo)))
		{
			FindContacts(other, left.Left, b, forward, back);
			FindContacts(other, left.Right, b, forward, back);
		}
		else
		{
			FindContacts(other, a, right.Left, forward, back);
			FindContacts(other, a, right.Right, forward, back);
		}
		return;
	}
	const uvec3 av = Faces[left.Left].V, bv = other.Faces[right.Left].V;
	const uint8_t am = Features[left.Left], bm = other.Features[right.Left];
	for (int i = 0; i < 3; ++i)
	{
		const uint32_t p = av[i], q = bv[i];
		if ((am & (1 << i)) && (!self || (p != bv.x && p != bv.y && p != bv.z)) && Swept[p].Overlaps(right.Box))
			TestFeatures<false>(*this, other, uvec4(p, bv), forward);
		if ((bm & (1 << i)) && (!self || (q != av.x && q != av.y && q != av.z)) && other.Swept[q].Overlaps(left.Box))
			TestFeatures<false>(other, *this, uvec4(q, av), back);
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
				TestFeatures<true>(*this, other, uvec4(p, r, s, t), forward);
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
				else
				{
					const glm::quat at = glm::slerp(s.OldRotation, s.Rotation, t);
					const vec3 offset = glm::conjugate(at) * (s.Radius * n);
					hit.Start = glm::mix(s.OldA, s.OldB, local.x) + s.OldRotation * offset;
					hit.End = glm::mix(s.A, s.B, local.x) + s.Rotation * offset;
				}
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
			float gap;
			const int corners = s.Kind == ClothColliderKind::Sphere ? 1 : s.Kind == ClothColliderKind::Capsule ? 2 : 3;
			for (int k = 0; k < corners; ++k)
			{
				if (!caps[k].Overlaps(cell.Box)) continue;
				const Node& cap = points[k];
				if (!SweepFeatures<false>(cap, Nodes[v.x], Nodes[v.y], Nodes[v.z], coeff, n, gap))
					continue;
				const vec3 weights(-coeff.y, -coeff.z, -coeff.w);
				if (std::max(weights.x, std::max(weights.y, weights.z)) > 0.99999f)
					continue; // already covered by a point query
				RigidContacts.push_back({v, weights, -n, cap.Start - n * radius, cap.X - n * radius, j});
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
					if (!SweepFeatures<true>(start, end, Nodes[x], Nodes[y], coeff, n, gap)) continue;
					if (coeff.x <= Epsilon || coeff.y <= Epsilon || -coeff.z <= Epsilon || -coeff.w <= Epsilon) continue;
					RigidContacts.push_back({uvec3(x, y, y), vec3(-coeff.z, -coeff.w, 0), -n,
						glm::mix(start.Start, end.Start, coeff.y) - n * radius,
						glm::mix(start.X, end.X, coeff.y) - n * radius, j});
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
					const vec3 slip = Slide((p.X - p.Start) - (hit.End - hit.Start), n);
					const float mu = std::sqrt(std::max(0.0f, Step->Material.Friction * sweep.Shape.Friction));
					correction -= slip * std::min(1.0f, mu * depth / std::max(glm::length(slip), 1e-10f));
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
			Mesh.Contact[index] = 1.0f;
			support = n;
		}
		if (!moved || Sweeps.size() == 1) break;
	}
}

float State::Resolve(std::vector<BodyMotion>& bodies, float h, bool measure, bool polish)
{
	float maximum = 0.0f;
	for (const auto& contact : Contacts)
	{
		const uvec4 v = contact.V;
		const vec4 weights = contact.Coefficients;
		auto& b = contact.Other->Nodes;
		Node* p[] = {&Nodes[v.x], contact.Split == 2 ? &Nodes[v.y] : &b[v.y], &b[v.z], &b[v.w]};
		const vec3 n = contact.Normal;
		const vec3 d = (p[1]->X - p[0]->X) * weights.y + (p[2]->X - p[0]->X) * weights.z
			+ (p[3]->X - p[0]->X) * weights.w;
		const float depth = contact.Gap - glm::dot(d, n);
		if (depth < -2e-6f) continue;
		if (!measure)
			for (uint32_t k = 0; k < 4; ++k)
			{
				auto& owner = k < contact.Split ? *this : *contact.Other;
				owner.RecordContact(v[k], std::abs(weights[k]));
			}
		if (depth <= 0.0f) continue;
		maximum = std::max(maximum, depth);
		if (measure)
		{
			Mesh.MaxPenetration = std::max(Mesh.MaxPenetration, depth);
			auto& otherMax = contact.Other->Mesh.MaxPenetration;
			otherMax = std::max(otherMax, depth);
			continue;
		}
		float w = 0.0f, maxGradient = 0.0f;
		vec3 motion(0);
		for (int k = 0; k < 4; ++k)
		{
			w += p[k]->InvMass * weights[k] * weights[k];
			maxGradient = std::max(maxGradient, p[k]->InvMass * std::abs(weights[k]));
			motion += (p[k]->X - p[k]->Start) * weights[k];
		}
		if (w < 1e-12f) continue;
		// At a kinematic edge a tiny barycentric weight can be the only
		// movable degree of freedom. Exact projection there scales as 1/bary
		// and launches the opposite vertex. Under-relax the entire impulse
		// together, retaining action/reaction and the Coulomb cone.
		w = std::max(w, maxGradient);
		// Friction is solved throughout the requested iterations. Extra
		// self-contact passes only separate the layers, avoiding repeated
		// tangential impulses that lock folded lips against one another.
		vec3 correction = depth * n;
		if (!polish || contact.Other != this)
		{
			const vec3 slip = Slide(motion, n);
			correction -= slip * std::min(1.0f, contact.Friction * depth / std::max(glm::length(slip), 1e-10f));
		}
		correction /= w;
		for (int k = 0; k < 4; ++k)
			p[k]->X += correction * (p[k]->InvMass * weights[k]);
	}
	for (const auto& contact : RigidContacts)
	{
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
		if (!measure && depth >= -2e-6f)
			for (int k = 0; k < 3; ++k)
				RecordContact(contact.V[k], contact.Weights[k]);
		if (depth <= 0.0f) continue;
		maximum = std::max(maximum, depth);
		if (measure)
		{
			Mesh.MaxPenetration = std::max(Mesh.MaxPenetration, depth);
			continue;
		}
		auto inverseMass = [&](const vec3& axis)
		{
			if (!body) return w;
			const vec3 torque = glm::cross(r, axis);
			return w + shape.InverseMass + glm::dot(torque, shape.InverseInertia * torque);
		};
		const float massN = std::max(maxGradient, inverseMass(n));
		if (massN <= 1e-12f) continue;
		const float lambda = depth / massN;
		vec3 impulse = n * lambda;
		const vec3 slip = Slide(motion, n);
		const float length = glm::length(slip);
		if (length > 1e-9f)
		{
			const float friction = std::sqrt(std::max(0.0f, Step->Material.Friction * shape.Friction));
			const vec3 tangent = slip / length;
			impulse -= tangent * std::min(friction * lambda, length / std::max(1e-12f, inverseMass(tangent)));
		}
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
