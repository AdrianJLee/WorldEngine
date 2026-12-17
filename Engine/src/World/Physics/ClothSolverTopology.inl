// All edits are staged. A stroke grazing an existing free boundary, or a
// numerically degenerate subdivision, must leave the live simulation intact.
struct CutPoint
{
	uint32_t Id = Invalid;
	vec2 UV {0.0f}; // coordinates in the parent triangle (not the texture chart)
};

struct CutFace
{
	CutPoint A, B;
};

struct EdgeSample
{
	uint32_t Id;
	float T; // from the lower vertex id toward the higher one
};

struct LocalTriangle
{
	CutPoint P[3];
};

inline float Orient(const vec2& a, const vec2& b, const vec2& c)
{
	const vec2 x = b - a, y = c - a;
	return x.x * y.y - x.y * y.x;
}

// Inserting the two stroke endpoints first guarantees their connecting edge
// in a convex triangle. Any remaining inserts are shared boundary samples.
bool Insert(std::vector<LocalTriangle>& faces, const CutPoint& sample)
{
	for (const auto& face : faces)
		for (const auto& p : face.P)
			if (p.Id == sample.Id) return true;
	const size_t initial = faces.size();
	bool found = false;
	for (size_t i = 0; i < initial; ++i)
	{
		const auto triangle = faces[i];
		const auto* p = triangle.P;
		const float area = Orient(p[0].UV, p[1].UV, p[2].UV);
		if (area <= 0.0f) return false;
		float side[3];
		int edge = 0;
		for (int k = 0; k < 3; ++k)
		{
			side[k] = Orient(p[k].UV, p[(k + 1) % 3].UV, sample.UV);
			if (side[k] < side[edge]) edge = k;
		}
		if (side[edge] < -2e-6f * area) continue;
		found = true;
		const auto& a = p[edge];
		const auto& b = p[(edge + 1) % 3];
		const auto& c = p[(edge + 2) % 3];
		faces[i] = {{a, sample, c}};
		faces.push_back({{sample, b, c}});
		if (side[edge] > 2e-6f * area)
		{
			faces.push_back({{a, b, sample}});
			break;
		}
	}
	return found;
}

// Intersect the finite blade rectangle with the current deformed triangle.
// Double precision avoids losing the barycentric coordinates of narrow slivers.
bool ClipStroke(const vec3& from, const vec3& to, const vec3& axis, float radius, float thickness, const vec3& a, const vec3& b,
	const vec3& c, vec3& first, vec3& last)
{
	using glm::dvec3;
	const dvec3 u = dvec3(b) - dvec3(a), v = dvec3(c) - dvec3(a);
	const dvec3 n = glm::cross(u, v);
	const double n2 = glm::dot(n, n);
	if (n2 < 1e-22) return false;
	auto bary = [&](const dvec3& p)
	{
		const double y = glm::dot(glm::cross(p, v), n) / n2;
		const double z = glm::dot(glm::cross(u, p), n) / n2;
		return dvec3(1.0 - y - z, y, z);
	};
	const dvec3 p0 = dvec3(from) - dvec3(a), p1 = dvec3(to) - dvec3(a);
	const double denom = glm::dot(n, dvec3(axis));
	if (std::abs(denom) < 1e-10 * std::sqrt(n2)) return false;
	const double d0 = glm::dot(n, p0) / denom, d1 = glm::dot(n, p1) / denom;
	const dvec3 start = bary(p0 - d0 * dvec3(axis)), end = bary(p1 - d1 * dvec3(axis));
	double lower = 0.0, upper = 1.0;
	auto intersect = [&](double x, double y)
	{
		if (x >= 0 && y >= 0) return true;
		if (x < 0 && y < 0) return false;
		const double t = x / (x - y);
		if (x < 0) lower = std::max(lower, t);
		else upper = std::min(upper, t);
		return lower < upper;
	};
	for (int i = 0; i < 3; ++i)
	{
		// A child endpoint on a previously cut edge was rounded to a float.
		// A nearly collinear blade must not treat that roundoff as a crossing
		// halfway along the edge, leaving a bridge between the two cuts.
		if (std::max(std::abs(start[i]), std::abs(end[i])) < 2e-5) continue;
		if (!intersect(start[i] + 1e-8, end[i] + 1e-8)) return false;
	}
	const double band = static_cast<double>(radius) + 1e-7;
	if (!intersect(band - d0, band - d1) || !intersect(band + d0, band + d1))
		return false;
	// Snap to nearby existing features within the fabric's physical resolution.
	// A sub-thickness sliver has vanishing mass and an ill-conditioned UV inverse.
	const double resolution = 0.75 * thickness / std::sqrt(n2);
	const dvec3 tolerance = glm::clamp(resolution * dvec3(glm::length(v - u), glm::length(v), glm::length(u)),
		dvec3(2e-5), dvec3(0.12));
	auto snap = [&](const dvec3& raw)
	{
		vec3 w(raw);
		// A point on a shared edge must be snapped from the length of the
		// edge alone. The two incident faces can have different altitudes.
		const bool boundary = std::min(raw.x, std::min(raw.y, raw.z)) < 2e-5;
		for (int k = 0; k < 3; ++k)
			if (w[k] < (boundary ? 2e-5 : tolerance[k])) w[k] = 0.0f;
		return w / (w.x + w.y + w.z);
	};
	first = snap(glm::mix(start, end, lower));
	last = snap(glm::mix(start, end, upper));
	return Square(first - last) > 2e-9f;
}

struct Fracture
{
	ClothSolver& Mesh;
	std::vector<ClothParticle> Particles;
	// Geometry used solely for blade intersections. Every inserted point
	// receives the same barycentric coordinates in both time samples.
	std::vector<vec3> Displayed;
	const vec3& Surface(uint32_t i) const { return Displayed.empty() ? Particles[i].Position : Displayed[i]; }
	std::vector<float> Stress;
	std::vector<float> Contact;
	std::vector<uint32_t> Triangles;
	std::vector<uint32_t> Parents, ChildParents;
	std::unordered_set<uint64_t> Seams;
	// Open edges retain their provenance across another stroke, including
	// when a crossing inserts a new sample partway along one of the lips.
	// Store the short boundary fans contiguously. Recreating a hash node for
	// every old lip on every pointer sample makes a long stroke progressively
	// more expensive, even when the new segment touches just one cell.
	struct Lip { uint32_t End, Next; uint8_t Kind; };
	std::vector<uint32_t> FirstLip;
	std::vector<Lip> PriorEdges;
	std::unordered_map<uint64_t, std::vector<EdgeSample>> Samples;
	bool Valid = true;

	const bool PeriodicU;

	explicit Fracture(State& state) : Mesh(state.Mesh), Parents(state.SurfaceToFace), PeriodicU(state.PeriodicU)
	{
		const auto& mesh = Mesh;
		// Reserve before copying. A single new corner must not copy the whole
		// deformed cloth twice on the first insertion.
		const size_t capacity = mesh.Particles.size() + 64;
		Particles.reserve(capacity);
		Stress.reserve(capacity);
		Contact.reserve(capacity);
		Particles.assign(mesh.Particles.begin(), mesh.Particles.end());
		Stress.assign(mesh.Stress.begin(), mesh.Stress.end());
		Contact.assign(mesh.Contact.begin(), mesh.Contact.end());
		if (!mesh.EdgeDamage.empty()) FirstLip.assign(capacity, Invalid);
		for (size_t i = 0; i < mesh.EdgeDamage.size(); ++i)
			if (mesh.EdgeDamage[i])
				AddLip(Key(mesh.Indices[i], mesh.Indices[i % 3 == 2 ? i-2 : i+1]), mesh.EdgeDamage[i]);
	}

	void AddLip(uint64_t key, uint8_t kind)
	{
		const uint32_t start = uint32_t(key >> 32);
		if (start >= FirstLip.size()) FirstLip.resize(Particles.size(), Invalid);
		PriorEdges.push_back({uint32_t(key), FirstLip[start], kind});
		FirstLip[start] = uint32_t(PriorEdges.size() - 1);
	}

	uint8_t LipKind(uint64_t key, bool remove = false)
	{
		const uint32_t start = uint32_t(key >> 32);
		if (start >= FirstLip.size()) return 0;
		for (uint32_t i = FirstLip[start]; i != Invalid; i = PriorEdges[i].Next)
		{
			auto& edge = PriorEdges[i];
			if (edge.End != uint32_t(key)) continue;
			const uint8_t kind = edge.Kind;
			if (remove) edge.Kind = 0;
			return kind;
		}
		return 0;
	}

	uint32_t Interpolate(const uvec3& ids, const vec3& weights)
	{
		ClothParticle result;
		result.SourceWeights = vec3(0.0f);
		result.Weights = {0, 0, 0, 0, 0};
		int sources = 0;
		float strain = 0.0f, contact = 0.0f;
		for (int k = 0; k < 3; ++k)
		{
			const float w = weights[k];
			if (w <= 0.0f) continue;
			const auto& p = Particles[ids[k]];
			result.Rest += p.Rest * w;
			result.Position += p.Position * w;
			result.Previous += p.Previous * w;
			result.Velocity += p.Velocity * w;
			result.Target += p.Target * w;
			result.PreviousTarget += p.PreviousTarget * w;
			result.Wind += p.Wind * w;
			auto uv = p.UV;
			if (PeriodicU) uv.x -= std::round(uv.x - Particles[ids.x].UV.x);
			result.UV += uv * w;
			result.Weights.Pin += p.Weights.Pin * w;
			result.Weights.MaxDistance += p.Weights.MaxDistance * w;
			result.Weights.Stiffness += p.Weights.Stiffness * w;
			result.Weights.Thickness += p.Weights.Thickness * w;
			result.Weights.Strength += p.Weights.Strength * w;
			strain += Stress[ids[k]] * w;
			contact += Contact[ids[k]] * w;
			// Every child stays in a single original face. Merge coincident
			// sources, including the second or later cut through that face.
			for (int j = 0; j < 3; ++j)
			{
				const float value = p.SourceWeights[j] * w;
				if (value <= 0.0f) continue;
				int slot = 0;
				while (slot < sources && result.Sources[slot] != p.Sources[j]) ++slot;
				if (slot == 3)
				{
					Valid = false;
					continue;
				}
				if (slot == sources) result.Sources[sources++] = p.Sources[j];
				result.SourceWeights[slot] += value;
			}
		}
		if (PeriodicU) result.UV.x -= std::floor(result.UV.x);
		if (!Displayed.empty())
			Displayed.push_back(Displayed[ids.x]*weights.x + Displayed[ids.y]*weights.y + Displayed[ids.z]*weights.z);
		Particles.push_back(result);
		Stress.push_back(strain);
		Contact.push_back(Unit(contact));
		return static_cast<uint32_t>(Particles.size() - 1);
	}

	CutPoint Endpoint(const uvec3& v, vec3 weights, float thickness)
	{
		static const vec2 corners[] = {{0, 0}, {1, 0}, {0, 1}};
		const vec3 rest = Particles[v.x].Rest * weights.x + Particles[v.y].Rest * weights.y + Particles[v.z].Rest * weights.z;
		// An interior tip just grazing an edge would make a nearly massless
		// fan. Project to the actual closest point in the rest metric. The
		// shared sample below then splits BOTH incident faces at that point.
		if (std::min({weights.x,weights.y,weights.z}) > 0.f)
		{
			float best = .5625f * thickness * thickness;
			for (int k = 0; k < 3; ++k)
			{
				const int j = (k+1)%3;
				const vec3 a = Particles[v[k]].Rest, d = Particles[v[j]].Rest-a;
				const float t = std::clamp(glm::dot(rest-a,d)/std::max(1.e-20f,Square(d)),0.f,1.f);
				const float distance = Square(rest-a-t*d);
				if (distance >= best) continue;
				best = distance;
				weights = vec3(0.f);
				weights[k] = 1.f-t;
				weights[j] = t;
			}
		}
		int nearest = weights.x > 0 ? 0 : weights.y > 0 ? 1 : 2;
		for (int k = 0; k < 3; ++k)
			if (weights[k] > 0 && Square(Particles[v[k]].Rest - rest) < Square(Particles[v[nearest]].Rest - rest))
				nearest = k;
		if (weights[nearest] == 1.0f || Square(Particles[v[nearest]].Rest - rest) <= thickness * thickness)
			return {v[nearest], corners[nearest]};
		for (int k = 0; k < 3; ++k)
		{
			if (weights[k] != 0.0f) continue;
			const int i = (k + 1) % 3, j = (k + 2) % 3;
			const float t = v[i] < v[j] ? weights[j] : weights[i];
			auto& points = Samples[Key(v[i], v[j])];
			const float length = glm::length(Particles[v[i]].Rest - Particles[v[j]].Rest);
			const float tolerance = std::clamp(thickness / length, 3e-5f, 0.15f);
			for (const auto& edge : points)
				if (std::abs(edge.T - t) <= tolerance)
					return {edge.Id, glm::mix(corners[i], corners[j], v[i] < v[j] ? edge.T : 1.0f - edge.T)};
			const uint32_t id = Interpolate(v, weights);
			points.push_back({id, t});
			return {id, vec2(weights.y, weights.z)};
		}
		return {Interpolate(v, weights), vec2(weights.y, weights.z)};
	}

	// A clipped quadrilateral has two possible diagonals. Preserve the blade
	// and every original boundary, but choose the triangulation with the
	// better worst aspect ratio. Never flip between different source faces.
	void ImproveFan(std::vector<LocalTriangle>& local) const
	{
		auto quality = [&](CutPoint a, CutPoint b, CutPoint c)
		{
			if (Orient(a.UV,b.UV,c.UV) <= 1.e-7f) return 0.f;
			const vec3 x = Particles[b.Id].Rest - Particles[a.Id].Rest;
			const vec3 y = Particles[c.Id].Rest - Particles[a.Id].Rest;
			const float perimeter2 = Square(x) + Square(y) + Square(x-y);
			return Square(glm::cross(x,y)) / std::max(1.e-30f,perimeter2*perimeter2);
		};
		for (size_t i = 0; i < local.size(); ++i)
			for (size_t j = i+1; j < local.size(); ++j)
			{
				const auto* p = local[i].P;
				const auto* q = local[j].P;
				for (int k = 0; k < 3; ++k)
				{
					const auto a = p[k], b = p[(k+1)%3], c = p[(k+2)%3];
					int n = 0;
					while (n < 3 && q[n].Id != b.Id) ++n;
					if (n == 3 || q[(n+1)%3].Id != a.Id) continue;
					const auto d = q[(n+2)%3];
					if (Seams.count(Key(a.Id,b.Id))) break;
					const float old = std::min(quality(a,b,c),quality(b,a,d));
					if (std::min(quality(c,d,b),quality(d,c,a)) > 1.01f*old)
					{
						local[i] = {{c,d,b}};
						local[j] = {{d,c,a}};
					}
					break;
				}
			}
	}

	bool Subdivide(const std::vector<uint32_t>& source, const std::vector<CutFace>& cuts,
		std::vector<uint32_t>& output)
	{
		static const vec2 corners[] = {{0, 0}, {1, 0}, {0, 1}};
		std::vector<uint8_t> touched(Particles.size(), 0);
		for (const auto& entry : Samples)
			touched[entry.first >> 32] = touched[uint32_t(entry.first)] = 1;
		std::vector<LocalTriangle> local;
		local.reserve(8);
		output.clear();
		output.reserve(source.size() + Samples.size() * 6);
		ChildParents.clear();
		ChildParents.reserve(Parents.size() + Samples.size() * 2);
		// Most of a sheet survives a local cut unchanged. Copy those runs
		// together, preserving face order for the next segment and for picking.
		size_t unchanged = 0;
		const auto copyThrough = [&](size_t end)
		{
			if (end == unchanged) return;
			const size_t dest = output.size();
			output.resize(dest + end - unchanged);
			std::copy_n(source.data() + unchanged, end - unchanged, output.data() + dest);
			ChildParents.insert(ChildParents.end(), Parents.begin()+unchanged/3, Parents.begin()+end/3);
		};
		for (size_t off = 0; off < source.size(); off += 3)
		{
			const auto* v = source.data() + off;
			const auto& cut = cuts[off / 3];
			if (cut.A.Id == Invalid && !(touched[v[0]] | touched[v[1]] | touched[v[2]]))
				continue;
			copyThrough(off);
			unchanged = off + 3;
			local.clear();
			local.push_back({{{v[0], corners[0]}, {v[1], corners[1]}, {v[2], corners[2]}}});
			if (cut.A.Id != Invalid)
			{
				if (!Insert(local, cut.A) || !Insert(local, cut.B))
					return false;
				Seams.insert(Key(cut.A.Id, cut.B.Id));
			}
			for (int k = 0; k < 3; ++k)
			{
				const int j = (k + 1) % 3;
				const auto it = Samples.find(Key(v[k], v[j]));
				if (it == Samples.end()) continue;
				for (const auto& edge : it->second)
				{
					const float t = v[k] < v[j] ? edge.T : 1.0f - edge.T;
					if (!Insert(local, {edge.Id, glm::mix(corners[k], corners[j], t)}))
						return false;
				}
			}
			if (local.size() > 1) ImproveFan(local);
			for (const auto& triangle : local)
			{
				const auto* p = triangle.P;
				if (Orient(p[0].UV, p[1].UV, p[2].UV) <= 0.0f) return false;
				for (const auto& point : triangle.P) output.push_back(point.Id);
				ChildParents.push_back(Parents[off/3]);
			}
		}
		copyThrough(source.size());
		Parents.swap(ChildParents);
		return Valid;
	}

	// The mesh stays connected until the full polyline has been embedded.
	// A crossing can split an earlier cut edge into several smaller ones.
	// Keep the full ordered chain in the cut set, including both sides of
	// an overlap or a reversal in the same triangle.
	void SplitSeams()
	{
		for (auto& [key, points] : Samples)
		{
			const bool seam = Seams.erase(key) != 0;
			const uint8_t kind = LipKind(key, true);
			if (!seam && !kind) continue;
			auto link = [&](uint32_t a, uint32_t b)
			{
				if (seam) Seams.insert(Key(a,b));
				if (kind) AddLip(Key(a,b), kind);
			};
			std::sort(points.begin(), points.end(), [](const EdgeSample& a, const EdgeSample& b) { return a.T < b.T; });
			uint32_t start = uint32_t(key >> 32);
			for (const auto& point : points)
			{
				link(start, point.Id);
				start = point.Id;
			}
			link(start, uint32_t(key));
		}
	}

	// An already open lip or an exterior edge is not another separation.
	// Check that all the other requested seams survived retriangulation.
	bool KeepInteriorSeams()
	{
		std::unordered_map<uint64_t, uint32_t> uses;
		std::vector<uint8_t> end(Particles.size(), 0);
		uses.reserve(Seams.size());
		for (auto edge : Seams)
		{
			end[edge >> 32] = end[uint32_t(edge)] = 1;
			uses.emplace(edge, 0);
		}
		for (size_t off = 0; off < Triangles.size(); off += 3)
			for (int k = 0; k < 3; ++k)
			{
				const auto a = Triangles[off + k], b = Triangles[off + (k + 1) % 3];
				if (!end[a] || !end[b]) continue;
				const auto it = uses.find(Key(a, b));
				if (it != uses.end()) ++it->second;
			}
		for (const auto& [edge, owners] : uses)
		{
			if (!owners) return false;
			if (owners == 1) Seams.erase(edge);
		}
		return true;
	}

	// A single slit starting and ending inside the cloth has two shared tips.
	// A midpoint gives it two independent lips while keeping those tips intact.
	void OpenIsolatedSlits()
	{
		std::vector<uint32_t> degree(Particles.size(), 0);
		for (const uint64_t e : Seams)
		{
			++degree[e >> 32];
			++degree[uint32_t(e)];
		}
		// A single segment between two interior tips needs a midpoint.
		// Determine free boundaries from the staged faces: a stroke can
		// have split a boundary created by an earlier segment.
		bool possible = false;
		for (const uint64_t e : Seams)
			if (degree[e >> 32] == 1 && degree[uint32_t(e)] == 1) { possible = true; break; }
		if (!possible) return;
		std::unordered_map<uint64_t, bool> incident;
		for (size_t off = 0; off < Triangles.size(); off += 3)
			for (int k = 0; k < 3; ++k)
			{
				const uint32_t a = Triangles[off + k], b = Triangles[off + (k + 1) % 3];
				if (degree[a] != 1 && degree[b] != 1) continue;
				const auto pair = incident.emplace(Key(a, b), true);
				if (!pair.second) pair.first->second = false;
			}
		for (const auto& [edge, boundary] : incident)
			if (boundary) degree[edge >> 32] = degree[uint32_t(edge)] = 0;
		std::unordered_map<uint64_t, uint32_t> midpoints;
		const size_t initial = Triangles.size();
		for (size_t off = 0; off < initial; off += 3)
		{
			for (int k = 0; k < 3; ++k)
			{
				const uint32_t a = Triangles[off + k], b = Triangles[off + (k + 1) % 3];
				if (degree[a] != 1 || degree[b] != 1 || !Seams.count(Key(a, b))) continue;
				const auto result = midpoints.emplace(Key(a, b), Invalid);
				if (result.second)
					result.first->second = Interpolate(uvec3(a, b, b), vec3(0.5f, 0.5f, 0));
				const uint32_t mid = result.first->second;
				const uint32_t c = Triangles[off + (k + 2) % 3];
				Triangles[off + (k + 1) % 3] = mid;
				Triangles.insert(Triangles.end(), {mid, b, c});
				Parents.push_back(Parents[off/3]);
				break;
			}
		}
		for (const auto& e : midpoints)
		{
			Seams.erase(e.first);
			Seams.insert(Key(uint32_t(e.first >> 32), e.second));
			Seams.insert(Key(uint32_t(e.first), e.second));
		}
	}

	// Refine the two physical lips, not every face in the cloth. In particular
	// a loop lying within a single original triangle would otherwise release
	// a rigid three-point chip. Split the longest severed span on both sides
	// and use a local fan on small triangular scraps. All interpolation stays
	// in the original face and preserves its piecewise-linear velocity field.
	void RefineBlade(float thickness)
	{
		const float minEdge = std::max(1.e-5f, 3.f * thickness);
		std::unordered_map<uint64_t, uint32_t> mid;
		std::vector<uint8_t> marked(Particles.size(), 0);
		for (const auto key : Seams) marked[key >> 32] = marked[uint32_t(key)] = 1;
		const size_t end = Triangles.size();
		for (size_t off = 0; off < end; off += 3)
		{
			const uvec3 v(Triangles[off], Triangles[off+1], Triangles[off+2]);
			if (marked[v.x] + marked[v.y] + marked[v.z] < 2) continue;
			int borders = 0;
			uint32_t ring[6], n = 0;
			for (int k = 0; k < 3; ++k)
			{
				const auto a = v[k], b = v[(k+1)%3];
				ring[n++] = a;
				const uint64_t key = Key(a,b);
				if (!Seams.count(key)) continue;
				++borders;
				const float length2 = Square(Particles[b].Rest - Particles[a].Rest);
				if (length2 < 4.f * minEdge * minEdge) continue;
				// A shared midpoint is inserted once. Split only edges larger
				// than the collision skin and the local target spacing.
				auto [it, fresh] = mid.emplace(key, Invalid);
				if (fresh) it->second = Interpolate({a,b,b}, {.5f,.5f,0.f});
				ring[n++] = it->second;
			}
			if (n == 3 && borders < 2) continue;
			const auto a = Particles[v.x].Rest, b = Particles[v.y].Rest, c = Particles[v.z].Rest;
			const float longest2 = std::max({Square(b-a),Square(c-b),Square(a-c)});
			const float area2 = Square(glm::cross(b-a,c-a));
			// Avoid a nearly massless centre in a grazing blade sliver.
			if (n <= 4 && (borders == 1 || area2 < 4.f * minEdge * minEdge * longest2))
			{
				if (n == 3) continue;
				int i = 0;
				while (i < 4 && ring[i] < marked.size()) ++i;
				if (i == 4) { Valid = false; return; }
				Triangles[off] = ring[(i+3)%4];
				Triangles[off+1] = ring[i];
				Triangles[off+2] = ring[(i+2)%4];
				Triangles.insert(Triangles.end(), {ring[i],ring[(i+1)%4],ring[(i+2)%4]});
				Parents.push_back(Parents[off/3]);
				continue;
			}
			const uint32_t center = Interpolate(v, vec3(1.f/3.f));
			Triangles[off] = ring[0];
			Triangles[off+1] = ring[1];
			Triangles[off+2] = center;
			for (uint32_t i = 1; i < n; ++i)
			{
				Triangles.insert(Triangles.end(), {ring[i],ring[(i+1)%n],center});
				Parents.push_back(Parents[off/3]);
			}
		}
		for (const auto& [pair, vertex] : mid)
		{
			Seams.erase(pair);
			Seams.insert(Key(uint32_t(pair >> 32), vertex));
			Seams.insert(Key(vertex, uint32_t(pair)));
		}
	}

	void RefineLooseFaces(std::vector<uint8_t>& damage, float thickness)
	{
		// An edge tear may finish removing a triangular tab. With only its
		// three corners the detached island has no bending degree of freedom.
		// Use a six-triangle fan only for such loose, physically viable tabs.
		std::vector<uint8_t> attached(Particles.size(), 0);
		for (auto i : Triangles) if (attached[i] < 2) ++attached[i];
		const size_t end = Triangles.size();
		for (size_t off = 0; off < end; off += 3)
		{
			const uvec3 v(Triangles[off], Triangles[off+1], Triangles[off+2]);
			if (attached[v.x] != 1 || attached[v.y] != 1 || attached[v.z] != 1) continue;
			if (Particles[v.x].Weights.Pin > 0.f || Particles[v.y].Weights.Pin > 0.f || Particles[v.z].Weights.Pin > 0.f) continue;
			const vec3 a = Particles[v.x].Rest, b = Particles[v.y].Rest, c = Particles[v.z].Rest;
			const float minSpan = std::max(1.e-5f, 3.f * thickness);
			if (Square(glm::cross(b-a,c-a)) <= minSpan * minSpan * std::max({Square(a-b),Square(a-c),Square(b-c)}))
				continue;
			const uint32_t center = Interpolate(v, vec3(1.f/3.f));
			const uint8_t rim[] = {damage[off], damage[off+1], damage[off+2]};
			for (int k = 0; k < 3; ++k)
			{
				const uint32_t i = v[k], j = v[(k+1)%3];
				const uint32_t mid = Interpolate({i,j,j},{.5f,.5f,0.f});
				if (k == 0)
				{
					Triangles[off+1] = mid;
					Triangles[off+2] = center;
					damage[off+1] = damage[off+2] = 0;
				}
				else
				{
					Triangles.insert(Triangles.end(),{i,mid,center});
					Parents.push_back(Parents[off/3]);
					damage.insert(damage.end(),{rim[k],0,0});
				}
				Triangles.insert(Triangles.end(),{mid,j,center});
				Parents.push_back(Parents[off/3]);
				damage.insert(damage.end(),{rim[k],0,0});
			}
		}
	}

	// Connected components of *corners* around a vertex, traversing only
	// unbroken edges. This handles branching cracks, boundary exits and loops.
	bool Commit(State& state, bool tear = false, bool keepConnected = false)
	{
		if (!Valid || Seams.empty()) return false;
		if (!tear) RefineBlade(state.Thickness);
		if (!Valid) return false;
		OpenIsolatedSlits();
		if (!Valid) return false;
		std::vector<uint32_t> parent(Triangles.size());
		std::iota(parent.begin(), parent.end(), 0u);
		auto root = [&](uint32_t i)
		{
			while (i != parent[i])
			{
				parent[i] = parent[parent[i]];
				i = parent[i];
			}
			return i;
		};
		auto join = [&](uint32_t a, uint32_t b) { parent[root(a)] = root(b); };
		auto next = [](uint32_t i) { return i % 3 == 2 ? i - 2 : i + 1; };
		std::vector<uint8_t> affected(Particles.size(), 0);
		for (const uint64_t edge : Seams)
			affected[edge >> 32] = affected[uint32_t(edge)] = true;
		// For each affected corner there are at most two incident edges.
		// Keep the first half-edge in a flat table, even on high-valence fans.
		size_t corners = 0;
		for (uint32_t v : Triangles) corners += affected[v];
		size_t slots = 1;
		while (slots < 2 * std::min(Triangles.size(), 2 * corners)) slots *= 2;
		std::vector<uint32_t> adjacent(slots, Invalid);
		std::vector<uint8_t> fractured(Particles.size(), 0);
		bool separated = false;
		for (uint32_t i = 0; i < Triangles.size(); ++i)
		{
			const uint32_t a = Triangles[i], b = Triangles[next(i)];
			if (!affected[a] && !affected[b]) continue;
			const auto key = Key(a, b);
			size_t slot = ((uint32_t(key >> 32) * 0x9e3779b1u) ^ (uint32_t(key) * 0x85ebca77u)) & (slots - 1);
			while (adjacent[slot] != Invalid)
			{
				const uint32_t old = adjacent[slot];
				if (Key(Triangles[old], Triangles[next(old)]) == key) break;
				slot = (slot + 1) & (slots - 1);
			}
			if (adjacent[slot] == Invalid)
			{
				adjacent[slot] = i;
				continue;
			}
			if (Seams.count(key))
			{
				fractured[a] = fractured[b] = true;
				separated = true;
				continue;
			}
			const uint32_t j = adjacent[slot];
			join(i, Triangles[j] == a ? j : next(j));
			join(next(i), Triangles[j] == b ? j : next(j));
		}
		if (!separated) return false;
		std::vector<uint8_t> damage(Triangles.size(),0);
		for (uint32_t i = 0; i < Triangles.size(); ++i)
		{
			const uint32_t a = Triangles[i], b = Triangles[next(i)];
			const auto key = Key(a,b);
			damage[i] = LipKind(key);
			if (!damage[i] && affected[a] && affected[b] && Seams.count(key))
				damage[i] = tear ? 2 : 1;
		}
		std::vector<uint32_t> vertex(Triangles.size(), Invalid);
		std::vector<uint8_t> assigned(Particles.size(), 0);
		// Keep the handle on the least stretched side of a split corner.
		// Assigning it to the first triangle makes the result depend on
		// index order and can pull the anchored sheet through a loose flap.
		if (state.Grab != Invalid && fractured[state.Grab])
		{
			uint32_t best = Invalid;
			float minimum = std::numeric_limits<float>::max();
			for (uint32_t i = 0; i < Triangles.size(); ++i)
			{
				if (Triangles[i] != state.Grab) continue;
				const auto& handle = Particles[state.Grab];
				auto stretch = [&](uint32_t index)
				{
					const auto& p = Particles[Triangles[index]];
					return Square(handle.Position - p.Position) / std::max(1e-20f, Square(handle.Rest - p.Rest));
				};
				const float value = std::max(stretch(next(i)), stretch(next(next(i))));
				if (value < minimum)
				{
					minimum = value;
					best = root(i);
				}
			}
			if (best != Invalid)
			{
				vertex[best] = state.Grab;
				assigned[state.Grab] = true;
			}
		}
		std::vector<glm::uvec2> splitCorners;
		for (uint32_t i = 0; i < Triangles.size(); ++i)
		{
			const uint32_t original = Triangles[i];
			if (!fractured[original]) continue;
			uint32_t& output = vertex[root(i)];
			if (output == Invalid)
			{
				output = original;
				if (assigned[original])
				{
					output = static_cast<uint32_t>(Particles.size());
					splitCorners.emplace_back(original, output);
					Particles.push_back(Particles[original]);
					if (!Displayed.empty()) Displayed.push_back(Displayed[original]);
					Stress.push_back(Stress[original]);
					Contact.push_back(Contact[original]);
				}
				assigned[original] = true;
			}
			Triangles[i] = output;
		}
		if (tear && !keepConnected) RefineLooseFaces(damage, state.Thickness);
		if (!Valid || Parents.size()*3 != Triangles.size()) return false;
		const size_t originalCount = Mesh.Particles.size();
		std::vector<uint8_t> used(Particles.size() - originalCount, 0);
		for (size_t off = 0; off < Triangles.size(); off += 3)
		{
			const auto* v = Triangles.data() + off;
			for (int j = 0; j < 3; ++j)
				if (v[j] >= originalCount) used[v[j] - originalCount] = 1;
			const vec3& a = Particles[v[0]].Rest;
			const vec3& b = Particles[v[1]].Rest;
			const vec3& c = Particles[v[2]].Rest;
			const float area2 = Square(glm::cross(b - a, c - a));
			if (!(area2 > 1e-20f) || !std::isfinite(area2)) return false;
		}
		if (std::find(used.begin(), used.end(), uint8_t(0)) != used.end()) return false;
		if (keepConnected)
		{
			// A local rip may open the textile, but must not finish cutting
			// off a patch, including one already surrounded by knife cuts.
			auto components = [](const std::vector<uint32_t>& faces, size_t size)
			{
				std::vector<uint32_t> parent(size);
				std::iota(parent.begin(), parent.end(), 0u);
				auto root = [&](uint32_t x)
				{
					while (x != parent[x]) { parent[x] = parent[parent[x]]; x = parent[x]; }
					return x;
				};
				for (size_t i = 0; i < faces.size(); i += 3)
					for (size_t k = 1; k < 3; ++k)
					{
						uint32_t a = root(faces[i]), b = root(faces[i+k]);
						if (a != b) { parent[b] = a; --size; }
					}
				return size;
			};
			if (components(Triangles,Particles.size()) > components(Mesh.Indices,Mesh.Particles.size())) return false;
		}
		// Piecewise-linear velocity integrated with area/3 lumped masses is
		// exact on each child, so both linear momentum and total mass survive.
		state.Unopened.insert(state.Unopened.end(), splitCorners.begin(), splitCorners.end());
		Mesh.Particles.swap(Particles);
		Mesh.Indices.swap(Triangles);
		Mesh.Stress.swap(Stress);
		Mesh.Contact.swap(Contact);
		Mesh.EdgeDamage.swap(damage);
		state.SurfaceToFace.swap(Parents);
		return true;
	}
};

// Two samples can lie exactly on a fold while their chord leaves the
// material. Lift the blade line only on a continuous strip whose two ends
// actually touch the samples. Nearby disconnected layers retain the finite
// blade radius. Matching uses topological edges, never coincident positions.
struct StripHit
{
	vec3 First, Last;
	uint32_t Face, Parent, Ends;
};

struct StrokeStrip
{
	std::vector<StripHit> Hits;
	std::unordered_map<uint64_t, uint32_t> Links;

	uint32_t Root(uint32_t i)
	{
		while (i != Hits[i].Parent)
		{
			Hits[i].Parent = Hits[Hits[i].Parent].Parent;
			i = Hits[i].Parent;
		}
		return i;
	}

	void Link(uint32_t i, const uint32_t* v, const vec3& w)
	{
		uint32_t a = Invalid, b = Invalid;
		for (int k = 0; k < 3; ++k)
			if (w[k] > 0)
			{
				if (a == Invalid) a = v[k];
				else if (b == Invalid) b = v[k];
				else return;
			}
		const auto result = Links.emplace(Key(a, b == Invalid ? a : b), i);
		if (!result.second)
		{
			const uint32_t x = Root(i), y = Root(result.first->second);
			Hits[y].Parent = x;
			Hits[x].Ends |= Hits[y].Ends;
		}
	}
};

// Integrate the local area normal within the blade bounds. Weighting
// entire overlapping faces makes the direction depend on a previous
// stroke's triangulation and can shave thin splinters off a retraced lip.
vec3 LocalAreaNormal(const vec3& a, const vec3& b, const vec3& c, const Bounds& box)
{
	// A convex triangle clipped by six planes has at most nine vertices.
	// Allow two emissions per input vertex even on a roundoff-degenerate edge.
	vec3 polygon[9] = {a, b, c}, clipped[18];
	int count = 3;
	for (int axis = 0; axis < 3; ++axis)
		for (int side = 0; side < 2; ++side)
		{
			const float plane = side ? box.Hi[axis] : box.Lo[axis];
			int n = 0;
			for (int i = 0; i < count; ++i)
			{
				const vec3 p = polygon[i], q = polygon[(i + 1) % count];
				const float x = p[axis] - plane, y = q[axis] - plane;
				if (side ? x <= 0.0f : x >= 0.0f) clipped[n++] = p;
				if ((x < 0.0f && y > 0.0f) || (x > 0.0f && y < 0.0f))
					clipped[n++] = glm::mix(p, q, x / (x - y));
			}
			if (n < 3) return vec3(0);
			if (n > 9) return glm::cross(b - a, c - a);
			std::copy_n(clipped, n, polygon);
			count = n;
		}
	vec3 normal(0);
	for (int i = 1; i + 1 < count; ++i)
		normal += glm::cross(polygon[i] - polygon[0], polygon[i + 1] - polygon[0]);
	return normal;
}

// Propagate each real segment through the locally subdivided triangles
// from the preceding segment. No constraint, BVH or tether is needed to
// clip and split the next segment. They are rebuilt once upon publication.
uint32_t State::CutStroke(const vec3* points, size_t count, float radius, const std::vector<vec3>* displayed)
{
	std::vector<vec3> updatedSurface;
	auto apply = [&](auto&& recurse, size_t begin, size_t end) -> uint32_t
	{
		Fracture edit(*this);
		if (displayed) edit.Displayed = *displayed;
		std::vector<size_t> candidates;
		StrokeStrip strip;
		std::vector<CutFace> cuts;
		std::vector<uint32_t> output;
		for (size_t segment = begin; segment < end; ++segment)
		{
			const auto& source = edit.Triangles.empty() ? Mesh.Indices : edit.Triangles;
			const vec3 from = points[segment], to = points[segment + 1];
			// Reversal over an identical world segment is idempotent while
			// the sheet has not advanced. Its seam is already in this edit.
			bool repeated = false;
			for (size_t i = begin; i < segment; ++i)
				if ((points[i] == to && points[i + 1] == from) || (points[i] == from && points[i + 1] == to))
				{
					repeated = true;
					break;
				}
			if (repeated) continue;
			const Bounds stroke {glm::min(from, to) - (radius + Epsilon), glm::max(from, to) + (radius + Epsilon)};
			const float reach = count > 2 ? std::max(radius, glm::length(to - from)) : radius;
			const Bounds neighborhood {glm::min(from, to) - (reach + Epsilon), glm::max(from, to) + (reach + Epsilon)};
			const vec3 direction = glm::normalize(to - from);
			vec3 axis(0);
			candidates.clear();
			for (size_t off = 0; off < source.size(); off += 3)
			{
				const auto* v = source.data() + off;
				const vec3& a = edit.Surface(v[0]);
				const vec3& b = edit.Surface(v[1]);
				const vec3& c = edit.Surface(v[2]);
				const Bounds triangle {glm::min(a, glm::min(b, c)), glm::max(a, glm::max(b, c))};
				if (!neighborhood.Overlaps(triangle)) continue;
				candidates.push_back(off);
				if (!stroke.Overlaps(triangle)) continue;
				vec3 normal = count > 2 && radius > 0.0f ? LocalAreaNormal(a, b, c, stroke) : glm::cross(b - a, c - a);
				normal -= direction * glm::dot(normal, direction);
				axis += glm::dot(normal, axis) < 0 ? -normal : normal;
			}
			if (candidates.empty() || Square(axis) < 1e-20f) continue;
			axis = glm::normalize(axis);
			strip.Hits.clear();
			strip.Links.clear();
			const float tolerance = std::max(1e-5f, std::min(radius, Thickness));
			for (const size_t off : candidates)
			{
				const auto* v = source.data() + off;
				const auto& a = edit.Surface(v[0]);
				const auto& b = edit.Surface(v[1]);
				const auto& c = edit.Surface(v[2]);
				vec3 first, last;
				if (!ClipStroke(from, to, axis, reach, Thickness, a, b, c, first, last)) continue;
				const uint32_t i = static_cast<uint32_t>(strip.Hits.size());
				auto point = [&](const vec3& w) { return a * w.x + b * w.y + c * w.z; };
				uint32_t ends = 0;
				if (Square(point(first) - from) <= tolerance * tolerance) ends |= 1;
				if (Square(point(last) - to) <= tolerance * tolerance) ends |= 2;
				strip.Hits.push_back({first, last, static_cast<uint32_t>(off / 3), i, ends});
				if (reach > radius)
				{
					strip.Link(i, v, first);
					strip.Link(i, v, last);
				}
			}
			if (strip.Hits.empty()) continue;
			edit.Samples.clear();
			cuts.assign(source.size() / 3, {});
			const size_t oldSize = edit.Particles.size();
			bool hit = false;
			for (uint32_t i = 0; i < strip.Hits.size(); ++i)
			{
				auto& h = strip.Hits[i];
				const auto* face = source.data() + 3 * h.Face;
				const uvec3 v(face[0], face[1], face[2]);
				if (reach > radius && strip.Hits[strip.Root(i)].Ends != 3
					&& !ClipStroke(from, to, axis, radius, Thickness, edit.Surface(v.x),
						edit.Surface(v.y), edit.Surface(v.z), h.First, h.Last)) continue;
				auto& cut = cuts[h.Face];
				cut.A = edit.Endpoint(v, h.First, Thickness);
				cut.B = edit.Endpoint(v, h.Last, Thickness);
				if (cut.A.Id == cut.B.Id) cut = {};
				else hit = true;
			}
			if (!hit)
			{
				edit.Particles.resize(oldSize);
				if (displayed) edit.Displayed.resize(oldSize);
				edit.Stress.resize(oldSize);
				edit.Contact.resize(oldSize);
				continue;
			}
			edit.SplitSeams();
			if (!edit.Valid || !edit.Subdivide(source, cuts, output))
			{
				edit.Valid = false;
				break;
			}
			edit.Triangles.swap(output);
		}
		if (edit.Valid && !edit.Seams.empty()) edit.Valid = edit.KeepInteriorSeams();
		if (edit.Valid && edit.Seams.empty()) return 0;
		const uint32_t separated = static_cast<uint32_t>(edit.Seams.size());
		if (edit.Valid && edit.Commit(*this))
		{
			// A degenerate stroke may be retried as two shorter strokes. The
			// right half must see the left half's new vertices and open lips.
			if (displayed)
			{
				updatedSurface.swap(edit.Displayed);
				displayed = &updatedSurface;
			}
			return separated;
		}
		if (end - begin == 1) return 0;
		// Ambiguous or numerically degenerate subdivisions are retried in
		// traversal order, down to the original single-segment operation.
		const size_t mid = begin + (end - begin) / 2;
		const uint32_t left = recurse(recurse, begin, mid);
		return left + recurse(recurse, mid, end);
	};
	const uint32_t separated = apply(apply, 0, count - 1);
	if (separated) Rebuild(Density,true);
	return separated;
}

#include "World/Physics/ClothBlade.inl"

void State::Tear()
{
	if (!CanTear()) return;
	// Open a connected crack front. Give a loaded warp/weft line precedence
	// over a triangulation diagonal. An adjacent yarn can fail across a
	// tensile bond even when the crack itself is perpendicular to the pull.
	const float threshold = std::max(0.0f, Step->Material.TearStrain);
	std::vector<std::pair<float, uint32_t>> overloaded;
	auto direction = [&](uint32_t from, uint32_t to)
	{
		vec2 d = Mesh.Particles[to].UV - Mesh.Particles[from].UV;
		if (PeriodicU) d.x -= std::round(d.x);
		const float length = glm::length(d);
		return length > Epsilon ? d / length : vec2(0.f);
	};
	auto alignment = [](const vec2& d)
	{
		return std::abs(d.x*d.x - d.y*d.y);
	};
	const bool local = Step->LocalTearLimit > 0.f;
	float remaining = local ? Step->LocalTearLimit - Mesh.TornLength : std::numeric_limits<float>::max();
	bool blocked = false;
	auto fractureStrain = [&](const Edge& edge)
	{
		const float peak = edge.PeakStrain();
		if (Impact.empty() || !Released[edge.A] || !Impact[LooseIsland[edge.A]]) return peak;
		// On impact an individual row can be stopped before the next one.
		// Integrate tensile energy (proportional to strain squared) over the
		// tick. Compression supplies no fracture energy. A sufficiently hard
		// impact can still break the textile in a single step.
		const auto& a = Mesh.Particles[edge.A];
		const auto& b = Mesh.Particles[edge.B];
		const float prior = std::clamp(glm::distance(a.Previous,b.Previous)/edge.RestLength-1.f,0.f,std::max(0.f,peak));
		return peak > 0.f ? std::sqrt(.5f*(prior*prior + peak*peak)) : peak;
	};
	for (uint32_t i = 0; i < Edges.size(); ++i)
	{
		const auto& e = Edges[i];
		const float failure = e.FailureStrain(Strength,threshold);
		const float limit = (1.f + failure) * e.RestLength;
		if (e.PeakLength2 <= limit * limit) continue;
		const float strain = fractureStrain(e);
		const float excess = strain - failure;
		if (excess <= 1e-5f) continue;
		if (e.Other != Invalid)
		{
			// A flap with two free edges cannot split along either one. If
			// both fail in tension, propagate the crack across its remaining
			// attachment. An already detached triangle has no such attachment.
			const uint32_t left = EdgeSlot(e.A, e.Other), right = EdgeSlot(e.B, e.Other);
			const bool freeLeft = Edges[left].Other != Invalid, freeRight = Edges[right].Other != Invalid;
			if (freeLeft == freeRight) continue;
			const uint32_t next = freeLeft ? left : right;
			if (next <= i) continue;
			const auto& second = Edges[next];
			const float otherExcess = fractureStrain(second) - second.FailureStrain(Strength, threshold);
			if (otherExcess > 1e-5f && !local)
				overloaded.emplace_back(std::min(excess, otherExcess), freeLeft ? right : left);
			else if (otherExcess > 1e-5f) blocked = true;
			continue;
		}
		// Fracture is defined on material bonds. A diagonal inserted only to
		// triangulate an open lip spans three original sources. Breaking such
		// diagonals recursively would create ever smaller, energy-free cracks.
		const auto& a = Mesh.Particles[e.A];
		const auto& b = Mesh.Particles[e.B];
		uint32_t first = a.Sources.x, second = Invalid;
		bool bond = true;
		for (const auto* p : {&a, &b})
			for (int k = 0; k < 3; ++k)
			{
				const uint32_t source = p->Sources[k];
				if (p->SourceWeights[k] == 0.0f || source == first) continue;
				if (second == Invalid) second = source;
				else if (source != second) bond = false;
			}
		if (!bond || second == Invalid || e.RestLength < Thickness) continue;
		const vec2 axis = direction(e.A,e.B);
		const float yarn = alignment(axis);
		const auto before = overloaded.size();
		// Resolve tension across each of the two yarn families at the
		// loaded bond. The local strength paint affects the receiving yarn.
		for (uint32_t anchor : {e.A, e.B})
			for (auto n = NeighbourOffsets[anchor]; n < NeighbourOffsets[anchor+1]; ++n)
			{
				const uint32_t other = Neighbours[n].second;
				if (other == e.A || other == e.B) continue;
				const auto index = EdgeSlot(anchor,other);
				const auto& next = Edges[index];
				if (next.Other != Invalid || next.RestLength < Thickness ||
					next.RestLength > 2.5f * e.RestLength) continue;
				const vec2 along = direction(anchor,other);
				const float axial = alignment(along);
				if (axial < .80f) continue;
				const float cosine = glm::dot(along,axis);
				const float transverse = strain * (1.f - cosine*cosine);
				const float strength = next.FailureStrain(Strength,threshold);
				if (transverse > strength)
					overloaded.emplace_back(1.15f * axial * (transverse - strength) / std::max(strength,.01f), index);
			}
		// A loaded bond pulls the two lips apart *across* the crack. Also
		// breaking the same bond lengthwise would perforate the grip. Where
		// no transverse seam is available (e.g. an oblique chart or a hem),
		// allow a weaker candidate based on the larger of cos² and sin².
		const float projected = strain * (.5f + .5f * yarn) - failure;
		if (overloaded.size() == before && projected > 1e-5f)
			overloaded.emplace_back(.2f * projected / std::max(.01f,failure), i);
	}
	if (overloaded.empty())
	{
		if (blocked) ArrestedLimit = Step->LocalTearLimit;
		return;
	}
	// Both incident torn half-edges at a tip point back into the crack.
	// Along an open lip the two directions instead cancel.
	std::vector<vec2> tips;
	if (!Mesh.EdgeDamage.empty())
	{
		tips.assign(Nodes.size(),vec2(0));
		for (size_t i = 0; i < Mesh.EdgeDamage.size(); ++i)
		{
			if (!Mesh.EdgeDamage[i]) continue;
			const uint32_t a = Mesh.Indices[i], b = Mesh.Indices[i%3 == 2 ? i-2 : i+1];
			const vec2 d = direction(a,b);
			tips[a] -= d;
			tips[b] += d;
		}
		for (auto& [score,id] : overloaded)
		{
			const auto& e = Edges[id];
			const vec2 d = direction(e.A,e.B);
			const float forward = std::max(glm::dot(tips[e.A],d), -glm::dot(tips[e.B],d));
			score *= 1.f + 2.f * std::max(0.f,forward);
		}
	}
	std::sort(overloaded.begin(), overloaded.end(), std::greater<>());
	Fracture edit(*this);
	edit.Triangles = Mesh.Indices;
	uint32_t left = Invalid, right = Invalid;
	float length = 0.f;
	vec2 axis(0);
	// Limit the fracture speed, not the total length in unrestricted mode.
	// More severe loads can advance several consecutive yarns in one tick.
	const uint32_t advances = overloaded.front().first > 1.f ? 3u : 2u;
	for (uint32_t step = 0; step < advances; ++step)
	{
		bool advanced = false;
		for (const auto& entry : overloaded)
		{
			const auto& e = Edges[entry.second];
			if (e.RestLength > remaining) { blocked = true; continue; }
			const vec2 d = direction(e.A,e.B);
			if (step)
			{
				if (std::abs(glm::dot(d,axis)) < .80f || edit.Seams.count(Key(e.A,e.B))) continue;
				if (left == e.A || left == e.B) left = left == e.A ? e.B : e.A;
				else if (right == e.A || right == e.B) right = right == e.A ? e.B : e.A;
				else continue;
			}
			else { left = e.A; right = e.B; axis = d; }
			edit.Seams.insert(Key(e.A,e.B));
			length += e.RestLength;
			remaining -= e.RestLength;
			advanced = true;
			break;
		}
		if (!advanced) break;
	}
	const uint32_t count = static_cast<uint32_t>(edit.Seams.size());
	if (count && edit.Commit(*this,true,local))
	{
		Rebuild(Density,true);
		Mesh.TornEdges += count;
		Mesh.TornLength += length;
	}
	else if (local && (blocked || count)) ArrestedLimit = Step->LocalTearLimit;
}
