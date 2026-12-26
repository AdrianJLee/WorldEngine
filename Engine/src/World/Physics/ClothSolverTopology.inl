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

// Strokes only append material samples and duplicates. Borrow the immutable
// prefix and stage the tail, so a miss or a retrace does not copy the whole
// cloth. No live sizes change before all geometry checks have passed.
template<class T>
struct FractureBuffer
{
	const std::vector<T>& Source;
	std::vector<T> Added;

	explicit FractureBuffer(const std::vector<T>& source) : Source(source) {}
	const T& operator[](size_t i) const { return i<Source.size() ? Source[i] : Added[i-Source.size()]; }
	size_t size() const { return Source.size()+Added.size(); }
	void Prepare(std::vector<T>& target) const
	{
		if (target.capacity()<size()) target.reserve(std::max(size(),target.size()+target.size()/2));
	}
	void AppendTo(std::vector<T>& target) const { target.insert(target.end(),Added.begin(),Added.end()); }
};

struct Fracture
{
	State& Owner;
	ClothSolver& Mesh;
	FractureBuffer<ClothParticle> Particles;
	// Geometry used solely for blade intersections. Every inserted point
	// receives the same barycentric coordinates in both time samples.
	const std::vector<vec3>* Displayed;
	std::vector<vec3> AddedDisplay;
	const vec3& Surface(uint32_t i) const
	{
		if (!Displayed) return Particles[i].Position;
		return i<Displayed->size() ? (*Displayed)[i] : AddedDisplay[i-Displayed->size()];
	}
	FractureBuffer<float> Stress;
	FractureBuffer<float> Contact;
	std::vector<uint32_t> Triangles;
	// Parents are public face numbers until publication. The constraint
	// permutation is applied once, including for a retry before Rebuild.
	std::vector<uint32_t> Parents, ChildParents;
	std::vector<uint32_t> OriginalFaces;
	std::vector<uint8_t> Editable;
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

	const uint32_t Grab, OriginalCount;
	const bool PeriodicU;
	const float Detail, Pressure, BladeRadius;
	vec2 HalfView {0.f};

	explicit Fracture(State& state, std::vector<uint8_t> editable, float radius = 0.f,
		const std::vector<vec3>* displayed = nullptr) : Owner(state), Mesh(state.Mesh),
		Particles(Mesh.Particles), Displayed(displayed), Stress(Mesh.Stress), Contact(Mesh.Contact),
		Editable(std::move(editable)), Grab(state.Grab), OriginalCount(state.OriginalCount), PeriodicU(state.PeriodicU),
		Detail(Mesh.Performance.SimplifyMesh ? std::clamp(Mesh.Performance.MinCutDetail,0.f,.02f) : 0.f),
		Pressure(Mesh.Performance.AutoPerformance ? Unit(Mesh.Performance.Pressure) : 0.f), BladeRadius(radius)
	{
		const auto& mesh = Mesh;
		if (Detail>0.f && Pressure>=.5f && Mesh.ViewHeight)
		{
			const auto& vp = Mesh.ViewProjection;
			const float x = glm::length(vec3(vp[0].x,vp[1].x,vp[2].x));
			const float y = glm::length(vec3(vp[0].y,vp[1].y,vp[2].y));
			if (x>0.f && y>0.f && std::isfinite(x) && std::isfinite(y))
				HalfView = .5f*float(Mesh.ViewHeight)*vec2(y/x,1.f);
		}
		// Every corner of a hit face can become a crack tip. Include its
		// entire topological fan, even when the adjacent faces are outside
		// the sweep. The halo participates in splitting but cannot originate
		// new cuts. Folded or overlapping disconnected sheets stay separate.
		std::vector<uint8_t> marked(mesh.Particles.size(),0);
		for (uint32_t i=0; i<Editable.size(); ++i)
			if (Editable[i])
				for (int k=0; k<3; ++k) marked[mesh.Indices[3*i+k]] = 1;
		for (uint32_t i=0; i<Editable.size(); ++i)
		{
			const auto* v = mesh.Indices.data()+3*i;
			if (marked[v[0]] | marked[v[1]] | marked[v[2]]) OriginalFaces.push_back(i);
		}
		Parents = OriginalFaces;
		Triangles.reserve(3*Parents.size());
		if (!mesh.EdgeDamage.empty()) FirstLip.assign(mesh.Particles.size(), Invalid);
		for (uint32_t i : Parents)
		{
			const auto* v = mesh.Indices.data()+3*i;
			Triangles.insert(Triangles.end(),v,v+3);
			if (!mesh.EdgeDamage.empty())
				for (int k=0; k<3; ++k)
					if (const auto kind = mesh.EdgeDamage[3*i+k]) AddLip(Key(v[k],v[(k+1)%3]),kind);
		}
		const size_t capacity = std::max<size_t>(16,Parents.size()/2);
		Particles.Added.reserve(capacity);
		Stress.Added.reserve(capacity);
		Contact.Added.reserve(capacity);
		if (Displayed) AddedDisplay.reserve(capacity);
	}

	// Reinsert unchanged runs in their original order. Subdivide emits at
	// least one ordered child per parent, while refinement appends extra
	// faces. Keep the old constraint id for every child so the BVH can patch
	// its leaves and an unmodified membrane can retain its rest coefficients.
	void RestoreExterior(State& state, std::vector<uint8_t>& damage)
	{
		const size_t total = Mesh.Indices.size()+Triangles.size()-3*OriginalFaces.size();
		// Keep a second, unpublished set of buffers. A rejected edit must
		// never expose a partial splice to the simulation or the renderer.
		auto& surface = state.SplicedIndices;
		auto& parents = state.SplicedParents;
		auto& marks = state.SplicedDamage;
		auto prepare = [](auto& data, size_t count)
		{
			data.clear();
			if (data.capacity()<count) data.reserve(std::max(count,data.capacity()+data.capacity()/2));
		};
		prepare(surface,total);
		prepare(parents,total/3);
		prepare(marks,total);
		size_t old = 0, child = 0;
		auto copyThrough = [&](size_t end)
		{
			if (old == end) return;
			surface.insert(surface.end(),Mesh.Indices.data()+3*old,Mesh.Indices.data()+3*end);
			parents.insert(parents.end(),state.SurfaceToFace.data()+old,state.SurfaceToFace.data()+end);
			if (Mesh.EdgeDamage.empty()) marks.insert(marks.end(),3*(end-old),0);
			else marks.insert(marks.end(),Mesh.EdgeDamage.data()+3*old,Mesh.EdgeDamage.data()+3*end);
		};
		auto append = [&]()
		{
			const size_t off = 3*child;
			surface.insert(surface.end(),Triangles.data()+off,Triangles.data()+off+3);
			marks.insert(marks.end(),damage.data()+off,damage.data()+off+3);
			parents.push_back(state.SurfaceToFace[Parents[child++]]);
		};
		for (uint32_t face : OriginalFaces)
		{
			copyThrough(face);
			old = face+1;
			while (child<Parents.size() && Parents[child]==face) append();
		}
		copyThrough(state.SurfaceToFace.size());
		while (child<Parents.size()) append();
		Triangles.swap(surface);
		Parents.swap(parents);
		damage.swap(marks);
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
		if (Displayed)
			AddedDisplay.push_back(Surface(ids.x)*weights.x + Surface(ids.y)*weights.y + Surface(ids.z)*weights.z);
		Particles.Added.push_back(result);
		Stress.Added.push_back(strain);
		Contact.Added.push_back(Unit(contact));
		return static_cast<uint32_t>(Particles.size() - 1);
	}

	// A published cut sample already represents a locally refined region.
	// Under pressure prefer the existing material lattice, up to the blade
	// footprint. Never infer proximity between overlapping, unrelated faces.
	float Resolution(uint32_t id) const
	{
		if (!Mesh.Performance.AutoPerformance || !Detail) return Detail;
		// Keep isolated cuts on a supporting yarn independent of budget
		// fluctuations. Loose scraps and overlapping cuts on an unheld
		// panel can still reuse the lattice under pressure.
		float pressure = LooseSample(id) || Owner.DistributedDamage() ? Pressure : 0.f;
		if (id<Mesh.Resting.size() && Mesh.Resting[id]) pressure = 1.f;
		else if (id>=OriginalCount && id<Mesh.Particles.size()) pressure = std::max(.35f,pressure);
		return Detail + pressure*std::clamp(BladeRadius-Detail,0.f,5.f*Detail);
	}

	// Measure the actual projected contour, including foreshortening of
	// pieces on the floor. With square pixels, the two row norms of the
	// view-projection recover the aspect ratio of the selected view.
	bool ScreenPoint(const vec3& point, vec2& xy) const
	{
		if (!(HalfView.x>0.f)) return false;
		const vec4 p = Mesh.ViewProjection*vec4(point,1.f);
		if (!(p.w>0.f && std::isfinite(p.w) && std::abs(p.x)<p.w && std::abs(p.y)<p.w && std::abs(p.z)<=p.w)) return false;
		xy = HalfView*vec2(p)/p.w;
		return std::isfinite(xy.x) && std::isfinite(xy.y);
	}

	template<class V>
	static float SegmentDistance2(const V& p, const V& a, const V& b)
	{
		const V d = b-a, q = p-a;
		const V delta = q-d*Unit(glm::dot(q,d)/std::max(1.e-20f,glm::dot(d,d)));
		return glm::dot(delta,delta);
	}

	bool LooseSample(uint32_t i) const
	{
		if (i>=Owner.LooseIsland.size() || Owner.LooseIsland[i]==Invalid || Particles[i].Weights.Pin>0.f)
			return false;
		return Grab>=Owner.LooseIsland.size() || Owner.LooseIsland[i]!=Owner.LooseIsland[Grab];
	}

	// Only consider terminal sections here. Either end on an intact edge
	// must continue into its neighbour, even on an extremely thin strip.
	bool FollowsLip(const uvec3& v, const vec3& a, const vec3& b, unsigned freeEdges) const
	{
		if (!freeEdges || Pressure<.5f || !(Detail>0.f) || !(BladeRadius>0.f) ||
			std::max({v.x,v.y,v.z})<OriginalCount || !LooseSample(v.x) || !LooseSample(v.y) || !LooseSample(v.z))
			return false;
		for (int k=0; k<3; ++k)
			if (!(freeEdges & (1u<<k)) && (a[k]==0.f || b[k]==0.f)) return false;
		const auto point = [&](const vec3& w) { return Surface(v.x)*w.x+Surface(v.y)*w.y+Surface(v.z)*w.z; };
		const auto rest = [&](const vec3& w) { return Particles[v.x].Rest*w.x+Particles[v.y].Rest*w.y+Particles[v.z].Rest*w.z; };
		const vec3 x = point(a), y = point(b);
		vec2 sx, sy;
		if (!ScreenPoint(x,sx) || !ScreenPoint(y,sy)) return false;
		const float width = std::min(BladeRadius,Resolution(v.x));
		const float limit2 = width*width, pixels2 = 4.f*Pressure*Pressure;
		const vec3 rx = rest(a), ry = rest(b);
		for (int k=0; k<3; ++k)
		{
			// A terminal section can graze two exposed sides of one corner.
			// Bound the deviation of the whole old polyline from the new
			// chord by testing its sole interior vertex in all three metrics.
			const int m = (k+1)%3, n = (k+2)%3;
			vec2 p, q;
			if ((freeEdges & (1u<<m)) && (freeEdges & (1u<<n)) &&
				((a[m]==0.f && b[n]==0.f) || (a[n]==0.f && b[m]==0.f)) &&
				SegmentDistance2(Surface(v[k]),x,y)<=limit2 && SegmentDistance2(Particles[v[k]].Rest,rx,ry)<=limit2 &&
				ScreenPoint(Surface(v[k]),p) && SegmentDistance2(p,sx,sy)<=pixels2) return true;
			if (!(freeEdges & (1u<<k))) continue;
			const auto i = v[m], j = v[n];
			if (SegmentDistance2(x,Surface(i),Surface(j))<=limit2 && SegmentDistance2(y,Surface(i),Surface(j))<=limit2 &&
				SegmentDistance2(rx,Particles[i].Rest,Particles[j].Rest)<=limit2 &&
				SegmentDistance2(ry,Particles[i].Rest,Particles[j].Rest)<=limit2 &&
				ScreenPoint(Surface(i),p) && ScreenPoint(Surface(j),q) &&
				SegmentDistance2(sx,p,q)<=pixels2 && SegmentDistance2(sy,p,q)<=pixels2) return true;
		}
		return false;
	}

	CutPoint Endpoint(const uvec3& v, vec3 weights, float thickness, bool crossesTab)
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
		if (std::min({weights.x,weights.y,weights.z})==0.f)
		{
			// The owners traverse their common edge in opposite directions.
			// At the midpoint of a short edge they must choose the same end.
			for (int k=0; k<3; ++k)
				if (weights[k]>weights[nearest]+1.e-5f ||
					(std::abs(weights[k]-weights[nearest])<=1.e-5f && v[k]<v[nearest])) nearest = k;
		}
		else
			for (int k = 0; k < 3; ++k)
				if (Square(Particles[v[k]].Rest - rest) < Square(Particles[v[nearest]].Rest - rest))
					nearest = k;
		const float distance2 = Square(Particles[v[nearest]].Rest - rest);
		if (weights[nearest] == 1.0f || distance2 <= thickness * thickness)
			return {v[nearest], corners[nearest]};
		// Only increase the weld tolerance for genuinely nearby samples in
		// both metrics. Do not drag a cut onto a loaded anchor, or across a
		// stretched bridge that happens to be short in the rest pattern.
		// A free tab keeps the original cut tolerance until its entire
		// cross-section fits the loaded blade footprint. Beyond that point
		// new sub-pixel splinters only duplicate the same visible boundary.
		float detail = Resolution(v[nearest]);
		if (crossesTab && Pressure<.5f) detail = Detail;
		if (distance2 <= detail*detail && v[nearest]!=Grab && Particles[v[nearest]].Weights.Pin==0.f)
		{
			const vec3 point = Surface(v.x)*weights.x+Surface(v.y)*weights.y+Surface(v.z)*weights.z;
			if (Square(Surface(v[nearest])-point)<=detail*detail)
				return {v[nearest], corners[nearest]};
		}
		for (int k = 0; k < 3; ++k)
		{
			if (weights[k] != 0.0f) continue;
			const int i = (k + 1) % 3, j = (k + 2) % 3;
			const float t = v[i] < v[j] ? weights[j] : weights[i];
			auto& points = Samples[Key(v[i], v[j])];
			const float length = glm::length(Particles[v[i]].Rest - Particles[v[j]].Rest);
			float tolerance = thickness / length;
			if (detail>thickness)
				tolerance = std::max(tolerance, detail/std::max(length,glm::distance(Surface(v[i]),Surface(v[j]))));
			tolerance = std::clamp(tolerance, 3e-5f, 0.15f);
			for (const auto& edge : points)
				if (std::abs(edge.T - t) <= tolerance)
					return {edge.Id, glm::mix(corners[i], corners[j], v[i] < v[j] ? edge.T : 1.0f - edge.T)};
			const uint32_t id = Interpolate(v, weights);
			points.push_back({id, t});
			return {id, vec2(weights.y, weights.z)};
		}
		return {Interpolate(v, weights), vec2(weights.y, weights.z)};
	}

	bool OpenEdge(uint32_t i, uint32_t j)
	{
		if (LipKind(Key(i,j))) return true;
		const auto edge = Owner.EdgeSlot(i,j);
		return edge!=Invalid && Owner.Edges[edge].Other!=Invalid;
	}

	// Two neighbouring sections can both snap to the same old diagonal.
	// On a free triangular cap this may only retrace its exposed perimeter.
	// Do this test after joining sections, never in the middle of a path.
	bool RetracesCap(uint32_t a, uint32_t b, uint32_t tip)
	{
		if (!(HalfView.x>0.f && BladeRadius>0.f) || std::max({a,b,tip})<OriginalCount ||
			!LooseSample(a) || !LooseSample(b) || !LooseSample(tip) ||
			!OpenEdge(a,tip) || !OpenEdge(b,tip)) return false;
		const float width = std::min(BladeRadius,Resolution(tip));
		if (SegmentDistance2(Particles[tip].Rest,Particles[a].Rest,Particles[b].Rest)>width*width ||
			SegmentDistance2(Surface(tip),Surface(a),Surface(b))>width*width) return false;
		vec2 x,y,p;
		return ScreenPoint(Surface(a),x) && ScreenPoint(Surface(b),y) && ScreenPoint(Surface(tip),p) &&
			SegmentDistance2(p,x,y)<=4.f*Pressure*Pressure;
	}

	bool Embed(CutFace& cut, const uvec3& v, const vec3& a, const vec3& b, float thickness)
	{
		// A segment contained in a known free lip cannot separate two
		// faces. In particular, do not subdivide it as collateral damage
		// when a different part of the same stroke really does cut.
		bool firstFree = false, lastFree = false;
		unsigned freeEdges = 0;
		for (int k=0; k<3; ++k)
		{
			if (a[k]!=0.f && b[k]!=0.f && (Pressure<.5f || !Detail)) continue;
			const uint32_t i = v[(k+1)%3], j = v[(k+2)%3];
			if (!OpenEdge(i,j)) continue;
			if (a[k]==0.f && b[k]==0.f) return false;
			freeEdges |= 1u<<k;
			firstFree |= a[k]==0.f;
			lastFree |= b[k]==0.f;
		}
		if (FollowsLip(v,a,b,freeEdges)) return false;
		// Crossing two different free edges can sever the last intact
		// triangle of a tab. Enlarging the tolerance here could redirect
		// both ends onto its perimeter and silently lose a through-cut.
		const size_t start = Particles.size();
		cut.A = Endpoint(v,a,thickness,firstFree && lastFree);
		cut.B = Endpoint(v,b,thickness,firstFree && lastFree);
		bool redundant = cut.A.Id==cut.B.Id ||
			(cut.A.Id<start && cut.B.Id<start && LipKind(Key(cut.A.Id,cut.B.Id)));
		// A crossing may land on two different edges and only afterwards
		// snap onto a single open lip. KeepInteriorSeams would discard the
		// seam but leave its extra particles in a stroke that also cut
		// elsewhere. Test exact membership by id before splitting the lip.
		for (int k=0; k<3 && !redundant; ++k)
		{
			if (!(freeEdges & (1u<<k))) continue;
			const auto i = v[(k+1)%3], j = v[(k+2)%3];
			const auto it = Samples.find(Key(i,j));
			const auto onEdge = [&](uint32_t id)
			{
				return id==i || id==j || (it!=Samples.end() && std::any_of(it->second.begin(),it->second.end(),
					[&](const EdgeSample& sample) { return sample.Id==id; }));
			};
			redundant = onEdge(cut.A.Id) && onEdge(cut.B.Id);
		}
		if (!redundant) return true;
		// Only this face can have seen samples allocated since start.
		if (Particles.size()>start)
		{
			for (int k=0; k<3; ++k)
			{
				const auto it = Samples.find(Key(v[k],v[(k+1)%3]));
				if (it==Samples.end()) continue;
				while (!it->second.empty() && it->second.back().Id>=start) it->second.pop_back();
				if (it->second.empty()) Samples.erase(it);
			}
			const size_t keep = start-Mesh.Particles.size();
			Particles.Added.resize(keep);
			if (Displayed) AddedDisplay.resize(keep);
			Stress.Added.resize(keep);
			Contact.Added.resize(keep);
			if (cut.B.Id>=start) cut.B = {};
		}
		cut.A = {};
		return false;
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
			auto& a = end[edge >> 32];
			auto& b = end[uint32_t(edge)];
			if (a<2) ++a;
			if (b<2) ++b;
			uses.emplace(edge, 0);
		}
		for (size_t off = 0; off < Triangles.size(); off += 3)
			for (int k = 0; k < 3; ++k)
			{
				const auto a = Triangles[off + k], b = Triangles[off + (k + 1) % 3];
				if (!end[a] || !end[b]) continue;
				const auto it = uses.find(Key(a, b));
				if (it == uses.end()) continue;
				++it->second;
				if (end[a]==1 && end[b]==1 && RetracesCap(a,b,Triangles[off+(k+2)%3]))
					Seams.erase(it->first);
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

	// Four similar triangles have three independent hinges without a
	// central particle. Each boundary half retains the original lip kind.
	void QuarterTab(size_t off, const uvec3& v, const uvec3& mid, std::vector<uint8_t>* damage = nullptr)
	{
		const auto parent = Parents[off/3];
		const uint8_t rim[] = {damage ? (*damage)[off] : uint8_t(0),
			damage ? (*damage)[off+1] : uint8_t(0),damage ? (*damage)[off+2] : uint8_t(0)};
		for (int k=0; k<3; ++k)
		{
			const int prev = (k+2)%3;
			if (k==0)
			{
				Triangles[off+1] = mid[k];
				Triangles[off+2] = mid[prev];
				if (damage) (*damage)[off+1] = 0;
			}
			else
			{
				Triangles.insert(Triangles.end(),{v[k],mid[k],mid[prev]});
				Parents.push_back(parent);
				if (damage) damage->insert(damage->end(),{rim[k],0,rim[prev]});
			}
		}
		Triangles.insert(Triangles.end(),{mid.x,mid.y,mid.z});
		Parents.push_back(parent);
		if (damage) damage->insert(damage->end(),{0,0,0});
	}

	// At a distance the shortest dimension determines whether additional
	// folds could be resolved. Keep one physical hinge along the longest
	// span of a narrow tab, and never coarsen a loaded or held triangle.
	int SmallTab(const uvec3& v) const
	{
		if (Pressure<.5f || !Detail || !Mesh.ViewHeight) return -1;
		vec2 image[3];
		float length2 = 0.f;
		int longest = 0;
		for (int k=0; k<3; ++k)
		{
			if (v[k]==Grab || Particles[v[k]].Weights.Pin>0.f) return -1;
			if (!ScreenPoint(Surface(v[k]),image[k])) return -1;
			const float d = Square(Surface(v[k])-Surface(v[(k+1)%3]));
			if (d>length2) { length2 = d; longest = k; }
		}
		if (!(length2>0.f)) return -1;
		const vec3 n = glm::cross(Surface(v.y)-Surface(v.x),Surface(v.z)-Surface(v.x));
		if (Square(n)>=144.f*Detail*Detail*length2) return -1;
		for (int k=0; k<3; ++k)
			if (SegmentDistance2(image[k],image[(k+1)%3],image[(k+2)%3])<36.f*Pressure*Pressure)
				return longest;
		return -1;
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
		// Protect both owners of a closed three-sided chip. It needs real
		// bending degrees of freedom even when the rest of a large cut can
		// omit optional midpoints. Decisions must agree on a shared edge.
		std::unordered_set<uint64_t> tabs;
		if (Detail>0.f)
			for (size_t off=0; off<end; off+=3)
			{
				const auto* v = Triangles.data()+off;
				if (!(marked[v[0]] && marked[v[1]] && marked[v[2]])) continue;
				const uint64_t a = Key(v[0],v[1]), b = Key(v[1],v[2]), c = Key(v[2],v[0]);
				if (!Seams.count(a) || !Seams.count(b) || !Seams.count(c)) continue;
				const int k = SmallTab({v[0],v[1],v[2]});
				if (k>=0) tabs.insert(Key(v[k],v[(k+1)%3]));
				else tabs.insert({a,b,c});
			}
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
				const float spacing = !Detail || tabs.count(key) ? minEdge :
					std::max(minEdge,3.f*std::max(Resolution(a),Resolution(b)));
				if (length2 < 4.f * spacing * spacing) continue;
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
			if (n <= 4 && (borders == 1 || (Detail>0.f && (borders<3 || SmallTab(v)>=0)) ||
				area2 < 4.f * minEdge * minEdge * longest2))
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
			if (Detail>0.f && n==6)
			{
				QuarterTab(off,v,{ring[1],ring[3],ring[5]});
				continue;
			}
			if (Detail>0.f && n==5)
			{
				// Two split sides meet at exactly one corner. Remove the
				// redundant fan centre and use the shorter interior diagonal
				// of the remaining trapezoid. All vertices are samples of a
				// single affine parent, including velocity and skin weights.
				uint32_t i = 0;
				while (i<5 && (ring[(i+4)%5]<marked.size() || ring[(i+1)%5]<marked.size())) ++i;
				if (i==5) { Valid = false; return; }
				Triangles[off] = ring[i];
				Triangles[off+1] = ring[(i+1)%5];
				Triangles[off+2] = ring[(i+4)%5];
				const uint32_t q[] = {ring[(i+1)%5],ring[(i+2)%5],ring[(i+3)%5],ring[(i+4)%5]};
				const int k = Square(Particles[q[0]].Rest-Particles[q[2]].Rest)
					<= Square(Particles[q[1]].Rest-Particles[q[3]].Rest) ? 0 : 1;
				Triangles.insert(Triangles.end(),{q[k],q[k+1],q[k+2],q[k+2],q[(k+3)%4],q[k]});
				const auto parent = Parents[off/3];
				Parents.insert(Parents.end(),2,parent);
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
		// Refine only such loose, physically viable tabs.
		std::vector<uint8_t> attached(Particles.size(), 0);
		for (auto i : Triangles) if (attached[i] < 2) ++attached[i];
		const size_t end = Triangles.size();
		for (size_t off = 0; off < end; off += 3)
		{
			// A halo triangle can appear to be loose only because part of
			// its fan belongs to the untouched exterior.
			if (!Editable[Parents[off/3]]) continue;
			const uvec3 v(Triangles[off], Triangles[off+1], Triangles[off+2]);
			if (attached[v.x] != 1 || attached[v.y] != 1 || attached[v.z] != 1) continue;
			if (Particles[v.x].Weights.Pin > 0.f || Particles[v.y].Weights.Pin > 0.f || Particles[v.z].Weights.Pin > 0.f) continue;
			const vec3 a = Particles[v.x].Rest, b = Particles[v.y].Rest, c = Particles[v.z].Rest;
			const float minSpan = std::max(1.e-5f, 3.f * thickness);
			if (Square(glm::cross(b-a,c-a)) <= minSpan * minSpan * std::max({Square(a-b),Square(a-c),Square(b-c)}))
				continue;
			if (Detail>0.f)
			{
				const int edge = SmallTab(v);
				if (edge>=0)
				{
					const auto i = v[edge], j = v[(edge+1)%3], opposite = v[(edge+2)%3];
					const uint32_t split = Interpolate({i,j,j},{.5f,.5f,0.f});
					const uint8_t cut = damage[off+edge], after = damage[off+(edge+1)%3], before = damage[off+(edge+2)%3];
					Triangles[off] = i;
					Triangles[off+1] = split;
					Triangles[off+2] = opposite;
					Triangles.insert(Triangles.end(),{split,j,opposite});
					Parents.push_back(Parents[off/3]);
					damage[off] = cut;
					damage[off+1] = 0;
					damage[off+2] = before;
					damage.insert(damage.end(),{cut,after,0});
					continue;
				}
				uvec3 mid;
				for (int k=0; k<3; ++k)
					mid[k] = Interpolate({v[k],v[(k+1)%3],v[(k+1)%3]},{.5f,.5f,0.f});
				QuarterTab(off,v,mid,&damage);
				continue;
			}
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
		std::vector<uint32_t> wake;
		for (uint32_t i = 0; i < Triangles.size(); ++i)
		{
			const uint32_t a = Triangles[i], b = Triangles[next(i)];
			const auto key = Key(a,b);
			damage[i] = LipKind(key);
			if (!damage[i] && affected[a] && affected[b] && Seams.count(key))
			{
				damage[i] = tear ? 2 : 1;
				// The staged edit can contain only newly interpolated points
				// here. Resolve the old, still live island via its membrane.
				const auto id = state.Faces[state.SurfaceToFace[Parents[i/3]]].V.x;
				if (wake.empty() || wake.back()!=id) wake.push_back(id);
			}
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
					Particles.Added.push_back(Particles[original]);
					if (Displayed) AddedDisplay.push_back(Surface(original));
					Stress.Added.push_back(Stress[original]);
					Contact.Added.push_back(Contact[original]);
				}
				assigned[original] = true;
			}
			Triangles[i] = output;
		}
		if (tear && !keepConnected) RefineLooseFaces(damage, state.Thickness);
		if (!Valid || Parents.size()*3 != Triangles.size()) return false;
		const size_t originalCount = Mesh.Particles.size();
		std::vector<uint8_t> used(Particles.size() - originalCount, 0);
		std::vector<uint32_t> origins;
		if (state.HasRest && !tear) origins.resize(used.size(),Invalid);
		for (size_t off = 0; off < Triangles.size(); off += 3)
		{
			const auto* v = Triangles.data() + off;
			for (int j = 0; j < 3; ++j)
				if (v[j] >= originalCount)
				{
					used[v[j] - originalCount] = 1;
					if (!origins.empty())
						origins[v[j] - originalCount] = state.Faces[state.SurfaceToFace[Parents[off/3]]].V.x;
				}
			const vec3& a = Particles[v[0]].Rest;
			const vec3& b = Particles[v[1]].Rest;
			const vec3& c = Particles[v[2]].Rest;
			const float area2 = Square(glm::cross(b - a, c - a));
			if (!(area2 > 1e-20f) || !std::isfinite(area2)) return false;
		}
		if (std::find(used.begin(), used.end(), uint8_t(0)) != used.end()) return false;
		// A detached cut cannot change the tensile graph of the hanging
		// sheet. Check the complete splice, not just the two banks of the
		// seam: a grazing section may refine a neighbour without cutting it.
		bool detached = !tear && state.Grab == Invalid && !state.RestoreGraph && state.HasRest &&
			Mesh.Performance.AutoPerformance && Mesh.Performance.FragmentSleep &&
			Mesh.Performance.Pressure > .45f && originalCount == state.Nodes.size() &&
			state.Dormant.size() == originalCount && state.TreeEdits < 10 && state.Charts.empty() &&
			state.HasBladeNotches && !state.FreeYarn.empty() && !Mesh.EdgeDamage.empty();
		if (detached)
		{
			for (size_t i = 0; i < Parents.size(); ++i)
			{
				const size_t old = 3 * Parents[i];
				if (std::equal(Triangles.data() + 3*i, Triangles.data() + 3*i+3, Mesh.Indices.data() + old) &&
					std::equal(damage.data() + 3*i, damage.data() + 3*i+3, Mesh.EdgeDamage.data() + old)) continue;
				const auto id = Mesh.Indices[old];
				if (state.Dormant[id] != 1 || Mesh.Resting[id] != 1)
				{
					detached = false;
					break;
				}
				if (wake.empty() || wake.back() != id) wake.push_back(id);
			}
		}
		RestoreExterior(state,damage);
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
		Particles.Prepare(Mesh.Particles);
		Stress.Prepare(Mesh.Stress);
		Contact.Prepare(Mesh.Contact);
		state.Unopened.insert(state.Unopened.end(), splitCorners.begin(), splitCorners.end());
		state.SeamsCurrent=false;
		Particles.AppendTo(Mesh.Particles);
		Mesh.Indices.swap(Triangles);
		Stress.AppendTo(Mesh.Stress);
		Contact.AppendTo(Mesh.Contact);
		Mesh.EdgeDamage.swap(damage);
		state.SurfaceToFace.swap(Parents);
		state.SplicedIndices.swap(Triangles);
		state.SplicedParents.swap(Parents);
		state.SplicedDamage.swap(damage);
		// A long stroke can commit two shorter ranges before the common
		// rebuild. Parents still address the pre-stroke face array. Keep
		// both ranges in the same material-id space until Regroup.
		if (originalCount == state.Nodes.size())
			state.CutSources.swap(origins);
		else if (!origins.empty())
		{
			state.CutSources.resize(originalCount-state.Nodes.size(),Invalid);
			state.CutSources.insert(state.CutSources.end(),origins.begin(),origins.end());
		}
		state.DetachedEdit = detached;
		for (uint32_t id : wake) state.WakeVertex(id,!tear);
		if (!tear) state.BladeActivity = .12f;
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
		// Select the union of segment bounds before staging particles. A
		// child is contained in the parent AABB in the displayed time sample,
		// so this selection remains conservative for the whole stroke.
		std::array<Bounds,64> neighborhoods;
		for (size_t i=begin; i<end; ++i)
		{
			const float reach = count>2 ? std::max(radius,glm::distance(points[i],points[i+1])) : radius;
			neighborhoods[i] = {glm::min(points[i],points[i+1])-(reach+Epsilon),
				glm::max(points[i],points[i+1])+(reach+Epsilon)};
		}
		Bounds sweep = neighborhoods[begin];
		for (size_t i=begin+1; i<end; ++i) sweep = sweep.Union(neighborhoods[i]);
		std::vector<uint8_t> editable(Mesh.Indices.size()/3,0);
		const auto position = [&](uint32_t i) -> const vec3& {
			return displayed ? (*displayed)[i] : Mesh.Particles[i].Position;
		};
		bool overlap = false;
		for (size_t f=0; f<editable.size(); ++f)
		{
			const auto* v = Mesh.Indices.data()+3*f;
			if (v[0]<Mesh.Resting.size() && Mesh.Resting[v[0]]==2) continue;
			const auto& a = position(v[0]);
			const auto& b = position(v[1]);
			const auto& c = position(v[2]);
			const Bounds box {glm::min(a,glm::min(b,c)),glm::max(a,glm::max(b,c))};
			if (!sweep.Overlaps(box)) continue;
			for (size_t i=begin; i<end; ++i)
				if (neighborhoods[i].Overlaps(box))
				{
					editable[f] = 1;
					overlap = true;
					break;
				}
		}
		if (!overlap) return 0;
		Fracture edit(*this,std::move(editable),radius,displayed);
		std::vector<size_t> candidates;
		StrokeStrip strip;
		std::vector<CutFace> cuts;
		std::vector<uint32_t> output;
		for (size_t segment = begin; segment < end; ++segment)
		{
			const auto& source = edit.Triangles;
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
			const Bounds& neighborhood = neighborhoods[segment];
			const vec3 direction = glm::normalize(to - from);
			vec3 axis(0);
			candidates.clear();
			for (size_t off = 0; off < source.size(); off += 3)
			{
				if (!edit.Editable[edit.Parents[off/3]]) continue;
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
			bool hit = false;
			for (uint32_t i = 0; i < strip.Hits.size(); ++i)
			{
				auto& h = strip.Hits[i];
				const auto* face = source.data() + 3 * h.Face;
				const uvec3 v(face[0], face[1], face[2]);
				if (reach > radius && strip.Hits[strip.Root(i)].Ends != 3
					&& !ClipStroke(from, to, axis, radius, Thickness, edit.Surface(v.x),
						edit.Surface(v.y), edit.Surface(v.z), h.First, h.Last)) continue;
				if (edit.Embed(cuts[h.Face],v,h.First,h.Last,Thickness)) hit = true;
			}
			if (!hit) continue; // Embed already removed every collapsed sample.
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
			if (displayed && end<count-1)
			{
				if (displayed!=&updatedSurface) updatedSurface = *displayed;
				updatedSurface.insert(updatedSurface.end(),edit.AddedDisplay.begin(),edit.AddedDisplay.end());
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
		if (Fixed(e.A)) continue;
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
			for (auto n = NeighbourRows[anchor].Begin; n < NeighbourRows[anchor].End; ++n)
			{
				const uint32_t other = Neighbours[n].second;
				if (other == e.A || other == e.B) continue;
				const auto index = NeighbourEdges[n];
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
	if (!ActiveHems.empty())
	{
		tips.assign(Nodes.size(),vec2(0));
		// Only endpoints of loaded bonds are read below. Cold islands
		// have no such bonds. Restored islands are disjoint and preserve
		// the original half-edge order at every participating vertex.
		for (const auto& hem : ActiveHems)
		{
			const auto a = hem.x, b = hem.y;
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
	if (DynamicFaces > CompactedFaces && std::adjacent_find(overloaded.begin(), overloaded.end(),
		[](const auto& a, const auto& b) { return a.first == b.first && a.second != b.second; }) != overloaded.end())
	{
		// In a tie, use the first occurrence of the bond in material
		// order, as in a full rebuild. Solver-local ids may be appended.
		std::vector<uint32_t> rank(Edges.size(), Invalid);
		for (uint32_t i = 0; i < Mesh.Indices.size(); ++i)
		{
			const auto a = Mesh.Indices[i];
			if (!Dormant.empty() && Dormant[a]) continue;
			const auto slot = EdgeSlot(a, Mesh.Indices[i%3 == 2 ? i-2 : i+1]);
			if (slot != Invalid && rank[slot] == Invalid) rank[slot] = i;
		}
		std::sort(overloaded.begin(), overloaded.end(), [&](const auto& a, const auto& b)
		{
			return a.first == b.first ? rank[a.second] > rank[b.second] : a.first > b.first;
		});
	}
	std::unordered_set<uint64_t> seams;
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
				if (std::abs(glm::dot(d,axis)) < .80f || seams.count(Key(e.A,e.B))) continue;
				if (left == e.A || left == e.B) left = left == e.A ? e.B : e.A;
				else if (right == e.A || right == e.B) right = right == e.A ? e.B : e.A;
				else continue;
			}
			else { left = e.A; right = e.B; axis = d; }
			seams.insert(Key(e.A,e.B));
			length += e.RestLength;
			remaining -= e.RestLength;
			advanced = true;
			break;
		}
		if (!advanced) break;
	}
	if (seams.empty())
	{
		if (local && blocked) ArrestedLimit = Step->LocalTearLimit;
		return;
	}
	std::vector<uint8_t> editable(Mesh.Indices.size()/3,0);
	std::vector<uint8_t> front(Mesh.Particles.size(),0);
	for (auto edge : seams) front[edge>>32] = front[uint32_t(edge)] = 1;
	for (size_t i=0; i<editable.size(); ++i)
	{
		const auto* v = Mesh.Indices.data()+3*i;
		if (front[v[0]]+front[v[1]]+front[v[2]] < 2) continue;
		for (int k=0; k<3; ++k)
			if (seams.count(Key(v[k],v[(k+1)%3]))) { editable[i] = 1; break; }
	}
	const uint32_t count = static_cast<uint32_t>(seams.size());
	Fracture edit(*this,std::move(editable));
	edit.Seams.swap(seams);
	if (edit.Commit(*this,true,local))
	{
		Rebuild(Density,true);
		Mesh.TornEdges += count;
		Mesh.TornLength += length;
	}
	else if (local) ArrestedLimit = Step->LocalTearLimit;
}
