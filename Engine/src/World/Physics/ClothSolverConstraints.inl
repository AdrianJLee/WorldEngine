// Included inside World::ClothDetail. Coloring is a topology operation. Within a
// color no two constraints write the same vertex, including both hinge tips.
inline float Dihedral(const vec3& axis, const vec3& n0, const vec3& n1)
{
	const float y = glm::dot(axis, glm::cross(n0, n1)), x = glm::dot(n0, n1);
	// The alternating series remainder for |y/x| < 1/8 is below 1e-9 rad.
	if (std::abs(y) < 0.125f * x)
	{
		const float q = y / x, q2 = q * q;
		return q * (1.0f - q2 * (1.0f / 3.0f - q2 * (0.2f - q2 / 7.0f)));
	}
	return std::atan2(y, x);
}

// Coarsen the fine coloring into two waves of disjoint vertex ranges, retaining
// color order within each range. A block may touch its own range and the next.
// A sample or duplicate uses its first material source, so each post-cut node
// still belongs to exactly one range. Longer connections use a serial tail.
constexpr uint32_t BlockSize = 160;
template<class T>
std::vector<uint32_t> ColorAndPartition(std::vector<T>& constraints, uint32_t blocks,
	const std::vector<ClothParticle>& particles, std::vector<uint32_t>* inverse = nullptr,
	const std::vector<uint8_t>* dormant = nullptr)
{
	std::vector<uint64_t> used(particles.size(), 0);
	std::vector<uint32_t> colors(1, 0), offsets(blocks + 2, 0);
	std::vector<std::pair<uint32_t, uint32_t>> keys;
	keys.reserve(constraints.size());
	uint32_t overflow = 64;
	for (const T& c : constraints)
	{
		if (dormant && (*dormant)[c.V.x])
		{
			keys.emplace_back(Invalid, Invalid);
			continue;
		}
		uint64_t mask = 0;
		uint32_t lo = Invalid, hi = 0;
		for (int j = 0; j < c.V.length(); ++j)
		{
			mask |= used[c.V[j]];
			const uint32_t id = particles[c.V[j]].Sources.x;
			lo = std::min(lo, id);
			hi = std::max(hi, id);
		}
		uint32_t color = 0;
		while (color < 64 && (mask & (uint64_t(1) << color)))
			++color;
		if (color == 64)
			color = overflow++; // high-valence fan: isolate without wrapping a bit
		else
			for (int j = 0; j < c.V.length(); ++j)
				used[c.V[j]] |= uint64_t(1) << color;
		if (color + 2 > colors.size()) colors.resize(color + 2);
		const uint32_t group = blocks && hi / BlockSize <= lo / BlockSize + 1 ? lo / BlockSize : blocks;
		++colors[color + 1];
		++offsets[group + 1];
		keys.emplace_back(color, group);
	}
	// Sort only integer indices in the first pass. Large constraints move once.
	std::partial_sum(colors.begin(), colors.end(), colors.begin());
	std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
	// Sleeping islands share no vertices with the active graph. They
	// need stable triangle IDs for picking and CCD, but no solver colour.
	std::vector<uint32_t> order(offsets.back());
	std::vector<T> sorted(constraints.size());
	if (inverse) inverse->resize(constraints.size());
	uint32_t tail = offsets.back();
	for (uint32_t i = 0; i < constraints.size(); ++i)
		if (keys[i].first == Invalid)
		{
			if (inverse) (*inverse)[i] = tail;
			sorted[tail++] = constraints[i];
		}
		else order[colors[keys[i].first]++] = i;
	auto cursor = offsets;
	for (uint32_t i : order)
	{
		const auto target = cursor[keys[i].second]++;
		sorted[target] = constraints[i];
		if (inverse) (*inverse)[i] = target;
	}
	constraints.swap(sorted);
	return offsets;
}

uint32_t& State::EdgeSlot(uint32_t a, uint32_t b)
{
	if (a > b) std::swap(a, b);
	const uint32_t mask = static_cast<uint32_t>(EdgeSlots.size()) - 1;
	uint32_t slot = ((a * 0x9e3779b1u) ^ (b * 0x85ebca77u)) & mask;
	while (EdgeSlots[slot] != Invalid)
	{
		const auto& edge = Edges[EdgeSlots[slot]];
		if ((edge.A == a && edge.B == b) || (edge.A == b && edge.B == a)) break;
		slot = (slot + 1) & mask;
	}
	return EdgeSlots[slot];
}

void State::Rebuild(float density, bool patch)
{
	auto& particles = Mesh.Particles;
	const auto& index = Mesh.Indices;
	const size_t count = particles.size();
	RestoreGraph=false;
	Dormant.clear();
	if (patch && HasRest && Mesh.Performance.AutoPerformance && Mesh.Performance.FragmentSleep &&
		(Mesh.ActiveVertices+512<count || Mesh.ActiveVertices<=count-count/4))
	{
		Dormant=Mesh.Resting;
		Dormant.resize(count,0);
		for (const auto& piece : Pieces)
		{
			if (!piece.Asleep || piece.Retired) continue;
			for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
			{
				const auto& w=particles[Members[k]].Weights;
				if (w.Pin<=0.f && w.MaxDistance>0.f) continue;
				WakeVertex(Members[k]);
				for (uint32_t j=piece.First; j<piece.First+piece.Count; ++j) Dormant[Members[j]]=0;
				break;
			}
		}
		RestoreGraph=false;
		for (uint32_t i=0; i<Dormant.size(); ++i)
			if (Dormant[i] && (i>=LooseIsland.size() || LooseIsland[i]>=Pieces.size() ||
				!Pieces[LooseIsland[i]].Asleep))
			{
				Dormant.clear();
				break;
			}
		// An adjacent face can be refined by a shared blade endpoint without
		// itself carrying a new seam. Never classify such a parent as frozen.
		for (size_t i=0; !Dormant.empty() && i<index.size(); i+=3)
		{
			const uint32_t a=index[i], b=index[i+1], c=index[i+2];
			if (!(Dormant[a] | Dormant[b] | Dormant[c])) continue;
			if (Dormant[a] && Dormant[b] && Dormant[c]) continue;
			for (auto v : {a,b,c})
				if (Dormant[v])
				{
					const auto& piece=Pieces[LooseIsland[v]];
					for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
						Dormant[Members[k]]=0;
					WakeVertex(v);
				}
		}
	}
	Nodes.resize(count);
	Forces.resize(count);
	PinLambda.resize(count);
	Swept.resize(count);
	Area.assign(count, 0.0f);
	Mesh.Stress.resize(count, 0.0f);
	Mesh.Contact.resize(count, 0.0f);
	std::vector<Membrane> oldFaces;
	std::vector<Hinge> oldHinges;
	std::vector<uint32_t> parents, firstHinge, nextHinge;
	if (patch)
	{
		oldFaces.swap(Faces);
		oldHinges.swap(Hinges);
		parents.swap(SurfaceToFace);
		firstHinge.assign(count,Invalid);
		nextHinge.resize(oldHinges.size());
		for (uint32_t k = 0; k < oldHinges.size(); ++k)
		{
			const auto a = oldHinges[k].V.x;
			nextHinge[k] = firstHinge[a];
			firstHinge[a] = k;
		}
	}
	else { Faces.clear(); Hinges.clear(); FreeYarn.clear(); }
	Edges.clear();
	Lips.clear();
	Faces.reserve(index.size() / 3);
	Edges.reserve(index.size() / 2 + count);
	Hinges.reserve(index.size() / 2);
	Contacts.clear();
	RigidContacts.clear();
	Contacts.reserve(count);
	RigidContacts.reserve(count);
	size_t slots = 1;
	while (slots < index.size() * 2) slots *= 2;
	EdgeSlots.assign(slots, Invalid);
	std::vector<vec2> freeYarn;
	if (!Mesh.EdgeDamage.empty())
	{
		freeYarn.resize(count,vec2(0));
		for (size_t i = 0; i < index.size(); ++i)
		{
			if (!Mesh.EdgeDamage[i]) continue;
			const uint32_t a = index[i], b = index[i%3 == 2 ? i-2 : i+1];
			if (!Dormant.empty() && Dormant[a]) continue;
			vec2 axis = particles[b].UV - particles[a].UV;
			if (PeriodicU) axis.x -= std::round(axis.x);
			axis = glm::abs(axis);
			const float weight = Mesh.EdgeDamage[i] == 2 ? 1.f : .55f;
			const vec2 yarn = weight * axis / std::max(Epsilon,axis.x+axis.y);
			freeYarn[a] = glm::max(freeYarn[a],yarn);
			freeYarn[b] = glm::max(freeYarn[b],yarn);
		}
	}
	auto changedHem = [&](uint32_t id)
	{
		return !freeYarn.empty() && freeYarn[id] != (id < FreeYarn.size() ? FreeYarn[id] : vec2(0));
	};
	auto addMembrane = [&](const uvec3& ids, size_t faceIndex) -> float
	{
		if (patch)
		{
			const auto& previous = oldFaces[parents[faceIndex]];
			const auto contains = [&](uint32_t id) { return id == ids.x || id == ids.y || id == ids.z; };
			if (contains(previous.V.x) && contains(previous.V.y) && contains(previous.V.z))
			{
				Faces.push_back(previous);
				return previous.Scale * previous.Scale;
			}
		}
		const auto& a = particles[ids.x];
		const auto& b = particles[ids.y];
		const auto& c = particles[ids.z];
		const vec3 ab = b.Rest - a.Rest, ac = c.Rest - a.Rest;
		const float area = glm::length(glm::cross(ab, ac)) * 0.5f;
		const float scale = std::sqrt(area);
		// Columns of the inverse UV Jacobian, normalized against the *scaled*
		// rest metric. A skewed chart retains its rest angle and has zero energy.
		vec2 db = b.UV - a.UV, dc = c.UV - a.UV;
		if (PeriodicU)
		{
			db.x -= std::round(db.x);
			dc.x -= std::round(dc.x);
		}
		vec2 u(dc.y, -db.y), v(-dc.x, db.x);
		if (std::abs(db.x * dc.y - db.y * dc.x) < 1e-12f)
		{
			// Imported meshes can have a collapsed UV island. Use a local rest frame.
			u = vec2(1, 0);
			v = vec2(-glm::dot(ac, ab) / Square(ab), 1);
		}
		const vec3 ru = ab * u.x + ac * u.y, rv = ab * v.x + ac * v.y;
		const float lu = glm::length(ru), lv = glm::length(rv);
		Faces.push_back({ids, u * (scale / lu), v * (scale / lv), scale,
			std::clamp(glm::dot(ru, rv) / (lu * lv), -1.0f, 1.0f), 0.0f, vec3(0)});
		// If two material derivatives lie on edges, use their common pivot
		// as the local origin. Only solver-local order changes. The rendered
		// triangle and the signed hinge keep their source winding.
		if (std::abs(db.x * dc.y - db.y * dc.x) >= 1e-12f)
			for (int k = 0; k < 3; ++k)
			{
				const uint32_t x = ids[k];
				uint32_t y = ids[(k + 1) % 3], z = ids[(k + 2) % 3];
				if (particles[y].UV.y != particles[x].UV.y) std::swap(y, z);
				if (particles[y].UV.y != particles[x].UV.y || particles[z].UV.x != particles[x].UV.x)
					continue;
				const vec3 du = particles[y].Rest - particles[x].Rest, dv = particles[z].Rest - particles[x].Rest;
				const float ku = scale / glm::length(du), kv = scale / glm::length(dv);
				auto& face = Faces.back();
				face.V = {x, y, z};
				face.U = {ku, 0.0f};
				face.Vt = {0.0f, kv};
				face.Cosine = std::clamp(glm::dot(du, dv) * ku * kv / area, -1.0f, 1.0f);
				break;
			}
		return area;
	};
	for (size_t off = 0; off < index.size(); off += 3)
	{
		const uvec3 ids(index[off], index[off + 1], index[off + 2]);
		const float area = addMembrane(ids,off/3);
		if (!Dormant.empty() && Dormant[ids.x])
		{
			const float share=area/3.f;
			Area[ids.x]+=share; Area[ids.y]+=share; Area[ids.z]+=share;
			continue;
		}
		for (int k = 0; k < 3; ++k)
		{
			const uint32_t i = ids[k], j = ids[(k + 1) % 3], tip = ids[(k + 2) % 3];
			Area[i] += area / 3.0f;
			auto& slot = EdgeSlot(i, j);
			if (slot == Invalid)
			{
				slot = static_cast<uint32_t>(Edges.size());
				Edges.push_back({i, j, glm::length(particles[j].Rest - particles[i].Rest), 0.0f, tip});
				if (i >= OriginalCount || j >= OriginalCount)
				{
					vec2 uv = particles[j].UV - particles[i].UV;
					if (PeriodicU) uv.x -= std::round(uv.x);
					const float uv2 = glm::dot(uv, uv);
					Lips.push_back({i, j, Edges.back().RestLength, uv2 > 1e-15f ? uv.x * uv.x / uv2 : 0.5f, 0.0f});
				}
			}
			else
			{
				Edge& edge = Edges[slot];
				if (edge.Other == Invalid || edge.Other == tip)
					continue;
				if (patch && !changedHem(edge.A) && !changedHem(edge.B) && !changedHem(edge.Other) && !changedHem(tip))
				{
					const uvec4 vertices(edge.A,edge.B,edge.Other,tip);
					for (auto k = firstHinge[edge.A]; k != Invalid; k = nextHinge[k])
						if (oldHinges[k].V == vertices)
						{
							Hinges.push_back(oldHinges[k]);
							edge.Other = Invalid;
							break;
						}
					if (edge.Other == Invalid) continue;
				}
				const vec3& origin = particles[edge.A].Rest;
				const vec3 e = particles[edge.B].Rest - origin;
				const vec3 n0 = glm::cross(e, particles[edge.Other].Rest - origin);
				const vec3 n1 = glm::cross(particles[tip].Rest - origin, e);
				// Discrete shell energy uses the distance between adjacent
				// centroids instead of a resolution-dependent edge stiffness.
				const float dual = (glm::length(n0) + glm::length(n1)) / 6.f;
				constexpr float referenceArea = 3.e-5f;
				float scale = dual / referenceArea;
				// Releasing a panel should let the rail pleats unfold. Preserve
				// the exact rest metric and area on both sides of a cut. Only
				// the preferred bending angle belongs to the flat pattern.
				float angle = FlatPattern ? 0.f : Dihedral(e / edge.RestLength, n0, n1);
				if (!freeYarn.empty())
				{
					// Residual twist of the exposed warp/weft relaxes into a
					// small preferred curvature. No position or velocity kick:
					// the same four balanced hinge forces move the loose lip.
					const vec2 weave = .25f * (freeYarn[edge.A] + freeYarn[edge.B] + freeYarn[edge.Other] + freeYarn[tip]);
					const float exposure = std::min(1.f, weave.x + weave.y);
					const float curvature = 12.f * weave.x - 9.f * weave.y;
					const float distance = 2.f * dual / edge.RestLength;
					angle += std::clamp(curvature * distance, -.36f, .36f);
					scale *= 1.f + 3.f * exposure;
				}
				Hinges.push_back({uvec4(edge.A, edge.B, edge.Other, tip), angle, 1.0f / Square(e), 0.0f, 0.0f, scale});
				edge.Other = Invalid;
			}
		}
	}
	FreeYarn.swap(freeYarn);
	Density = density;
	for (size_t i = 0; i < count; ++i)
		particles[i].Mass = Area[i] * density;
	const uint32_t blocks = count < BlockSize * 4 ? 0 : (OriginalCount + BlockSize - 1) / BlockSize;
	// The edge table and rest mesh are now immutable. Chart construction needs
	// the sorted faces, but neither bend ordering nor shortest path propagation.
	std::vector<uint32_t> faces, hinges;
	auto finish = [&](uint32_t job)
	{
		if (job == 0)
		{
			faces = ColorAndPartition(Faces, blocks, particles, &SurfaceToFace, Dormant.empty() ? nullptr : &Dormant);
			DynamicFaces = faces.back();
			BuildTree(parents,oldFaces);
		}
		else if (job == 1)
		{
			hinges = ColorAndPartition(Hinges, blocks, particles);
			std::stable_sort(Lips.begin(), Lips.end(), [](const LipConstraint& a, const LipConstraint& b)
			{
				return a.Length > b.Length;
			});
		}
		else
			RefreshTethers();
	};
	if (count >= 1024 && JobSystem::IsRunning() && JobSystem::ParallelAllowed() && JobSystem::WorkerCount())
		RunBlocks(3, finish);
	else
		for (uint32_t job = 0; job < 3; ++job) finish(job);
	Blocks.clear();
	if (blocks)
		for (uint32_t i = 0; i <= blocks; ++i)
			Blocks.push_back({faces[i], faces[i + 1], hinges[i], hinges[i + 1]});
	Stiffness.resize(count);
	for (size_t i = 0; i < count; ++i)
		Stiffness[i] = particles[i].Weights.Stiffness;
	RefreshStiffness();
	++Mesh.TopologyRevision;
}

void State::RefreshTethers()
{
	const auto& particles = Mesh.Particles;
	const size_t count = particles.size();
	// Multi-source shortest paths give an upper bound on the chord from
	// each vertex to its support. This propagates tensile load across long
	// hanging chains without stiffening compression or tethering cut islands.
	Tethers.assign(count, {std::numeric_limits<float>::max(), Invalid});
	GripDirty = true;
	// Reuse popped storage for subsequent relaxations. Keep the original
	// (distance, vertex) ordering, including deterministic ties at equal cost.
	std::vector<Path> heap;
	heap.reserve(count);
	size_t queued = 0;
	auto enqueue = [&](float distance, uint32_t vertex)
	{
		if (queued == heap.size())
			heap.emplace_back(distance, vertex);
		else
			heap[queued] = {distance, vertex};
		++queued;
		std::push_heap(heap.data(), heap.data() + queued, std::greater<Path>{});
	};
	for (uint32_t i = 0; i < count; ++i)
		if ((i>=Mesh.Resting.size() || Mesh.Resting[i]!=2) &&
			(particles[i].Weights.Pin >= 1.0f || particles[i].Weights.MaxDistance <= 0.0f))
		{
			Tethers[i] = {0.0f, i};
			enqueue(0.0f, i);
		}
	Bridges.clear();
	{
		auto& offsets = NeighbourOffsets;
		offsets.assign(count + 1, 0);
		for (const auto& e : Edges)
		{
			++offsets[e.A + 1];
			++offsets[e.B + 1];
		}
		std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
		auto cursor = offsets;
		auto& graph = Neighbours;
		graph.resize(Edges.size() * 2);
		for (const auto& e : Edges)
		{
			graph[cursor[e.A]++] = {e.RestLength, e.B};
			graph[cursor[e.B]++] = {e.RestLength, e.A};
		}
		// Eliminate the light internal node of a short two-edge chain in the
		// tension solve. Its endpoint distance cannot exceed the sum of the
		// two rest lengths. This bound is local to one connected lip.
		for (uint32_t i = OriginalCount; i < count; ++i)
		{
			for (uint32_t j = offsets[i]; j < offsets[i + 1]; ++j)
			{
				const auto [ab, a] = graph[j];
				if (Area[a] <= 4.0f * Area[i]) continue;
				for (uint32_t k = j + 1; k < offsets[i + 1]; ++k)
				{
					const auto [bc, c] = graph[k];
					if (Area[c] <= 4.0f * Area[i] || EdgeSlot(a, c) != Invalid) continue;
					Bridges.push_back({a, c, ab + bc, 0.5f, 0.0f});
				}
			}
		}
		while (queued)
		{
			std::pop_heap(heap.data(), heap.data() + queued, std::greater<Path>{});
			const auto [length, vertex] = heap[--queued];
			if (length > Tethers[vertex].Length) continue;
			for (uint32_t j = offsets[vertex]; j < offsets[vertex + 1]; ++j)
			{
				const auto [step, next] = graph[j];
				if (length + step >= Tethers[next].Length) continue;
				Tethers[next] = {length + step, Tethers[vertex].Anchor};
				enqueue(length + step, next);
			}
		}
	}
	// A supported open lip may have no sharp crack tip at all. Measure its
	// exposed length along the surviving material graph, including both banks
	// of a slit. Compare it with the two banks of a panel-width slit so
	// extra sampling along a cut cannot increase the damping by itself.
	LipExposure.clear();
	if (!Mesh.EdgeDamage.empty())
	{
		std::vector<float> exposed;
		for (size_t i = 0; i < Mesh.EdgeDamage.size(); ++i)
		{
			if (!Mesh.EdgeDamage[i]) continue;
			const auto a = Mesh.Indices[i], b = Mesh.Indices[i%3 == 2 ? i-2 : i+1];
			if (Tethers[a].Anchor == Invalid) continue;
			if (exposed.empty()) exposed.resize(count, 0.f);
			exposed[a] += glm::distance(particles[a].Rest, particles[b].Rest);
		}
		if (!exposed.empty())
		{
			LipExposure.resize(count, 0.f);
			std::vector<uint32_t> panel;
			for (uint32_t seed = 0; seed < count; ++seed)
			{
				if (exposed[seed] <= 0.f) continue;
				panel.clear();
				float length = 0.f, area = 0.f;
				auto visit = [&](uint32_t v)
				{
					if (exposed[v] < 0.f) return;
					length += exposed[v];
					area += Area[v];
					exposed[v] = -1.f;
					panel.push_back(v);
				};
				visit(seed);
				for (size_t j = 0; j < panel.size(); ++j)
				{
					const auto v = panel[j];
					for (auto k = NeighbourOffsets[v]; k < NeighbourOffsets[v+1]; ++k)
						visit(Neighbours[k].second);
				}
				// A flat pattern has no rest folds to support a free strip.
				// On a shaped shell retain the existing curvature response
				// until cuts expose more than a full panel-width opening.
				const float openings = length / (2.f * std::sqrt(std::max(area, 1.e-12f)));
				const float exposure = std::clamp(openings - (FlatPattern ? 0.f : 1.f), 0.f, 1.f);
				for (auto v : panel) LipExposure[v] = exposure;
			}
		}
	}
	// Two damaged half edges pointing in the same direction meet at a
	// crack tip. A pair pointing in opposite directions is an open lip.
	// Follow only uncut neighbours. No shortcut may span the void.
	NotchEdges.clear();
	if (!Lips.empty() && std::find(Mesh.EdgeDamage.begin(), Mesh.EdgeDamage.end(), uint8_t(1)) != Mesh.EdgeDamage.end())
	{
		std::vector<vec3> direction(count,vec3(0));
		for (size_t i = 0; i < Mesh.EdgeDamage.size(); ++i)
			if (Mesh.EdgeDamage[i] && (Dormant.empty() || !Dormant[Mesh.Indices[i]]))
			{
				const auto a = Mesh.Indices[i], b = Mesh.Indices[i%3 == 2 ? i-2 : i+1];
				const vec3 d = glm::normalize(particles[b].Rest-particles[a].Rest);
				direction[a] += d;
				direction[b] -= d;
			}
		std::vector<uint8_t> ring(count, 0);
		for (size_t i = 0; i < count; ++i)
			if (Square(direction[i]) > 3.f && Tethers[i].Anchor != Invalid) ring[i] = 1;
		constexpr int influenceRings = 6;
		for (int k = 1; k < influenceRings; ++k)
			for (const auto& e : Edges)
			{
				if (ring[e.A] == k && !ring[e.B]) ring[e.B] = uint8_t(k+1);
				if (ring[e.B] == k && !ring[e.A]) ring[e.A] = uint8_t(k+1);
			}
		for (uint32_t i = 0; i < Edges.size(); ++i)
			if (ring[Edges[i].A] && ring[Edges[i].B]) NotchEdges.push_back(i);
	}
	// Only a supported path can transmit load to an attached slit tip.
	// Keep the detached pile out of the repeated long-range sweeps.
	LoadedEdges.clear();
	if (!NotchEdges.empty())
		for (uint32_t i=0; i<Edges.size(); ++i)
			if (Tethers[Edges[i].A].Anchor!=Invalid) LoadedEdges.push_back(i);
	Released.assign(count, 0);
	auto previous = std::move(LooseIsland);
	LooseIsland.clear();
	LooseEdges.clear();
	Impact.clear();
	if (AttachedAtRest.empty())
	{
		AttachedAtRest.resize(count);
		for (size_t i = 0; i < count; ++i)
			AttachedAtRest[i] = Tethers[i].Anchor != Invalid;
		Regroup(previous);
		return;
	}
	for (size_t i = 0; i < count; ++i)
		Released[i] = Tethers[i].Anchor == Invalid && AttachedAtRest[particles[i].Sources.x];
	// Label only newly unsupported components. A collision on one scrap
	// must not change the response of the hanging cloth or another scrap.
	LooseIsland.assign(count, Invalid);
	std::vector<uint32_t> pending;
	for (uint32_t start = 0; start < count; ++start)
	{
		if (Tethers[start].Anchor!=Invalid || LooseIsland[start] != Invalid) continue;
		const auto island = static_cast<uint32_t>(Impact.size());
		Impact.push_back(0);
		if (!Dormant.empty() && Dormant[start] && start<previous.size() && previous[start]<Pieces.size())
		{
			const auto& piece=Pieces[previous[start]];
			for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
				LooseIsland[Members[k]]=island;
			continue;
		}
		LooseIsland[start] = island;
		pending.push_back(start);
		while (!pending.empty())
		{
			const auto i = pending.back();
			pending.pop_back();
			for (auto j = NeighbourOffsets[i]; j < NeighbourOffsets[i+1]; ++j)
			{
				const auto next = Neighbours[j].second;
				if (LooseIsland[next] != Invalid) continue;
				LooseIsland[next] = island;
				pending.push_back(next);
			}
		}
	}
	for (uint32_t i = 0; i < Edges.size(); ++i)
		if (Released[Edges[i].A] && Released[Edges[i].B]) LooseEdges.push_back(i);
	Regroup(previous);
}

void State::RefreshStiffness()
{
	for (uint32_t i = 0; i < DynamicFaces; ++i)
	{
		auto& f = Faces[i];
		const float sum = Stiffness[f.V.x] + Stiffness[f.V.y] + Stiffness[f.V.z];
		f.InverseStiffness = sum > Epsilon ? 3.0f / sum : 0.0f;
	}
	for (auto& b : Hinges)
	{
		const float sum = Stiffness[b.V.x] + Stiffness[b.V.y] + Stiffness[b.V.z] + Stiffness[b.V.w];
		b.InverseStiffness = sum > Epsilon ? (4.f / sum) * b.ComplianceScale : 0.f;
	}
}

void State::Begin(float density)
{
	RestoreAwake();
	Thickness = Step->Material.Thickness;
	if (density > 0.0f && std::isfinite(density))
		Density = density;
	Mesh.MaxPenetration = 0.0f;
	Touched.clear();
	std::fill(Mesh.Stress.begin(), Mesh.Stress.end(), 0.0f);
	std::fill(Mesh.Contact.begin(), Mesh.Contact.end(), 0.0f);
	for (Edge& e : Edges)
		e.PeakLength2 = 0.0f;
	bool changedSupport = false, changedStiffness = false;
	// Snapshot live paint values alongside the mass update. The membrane and
	// edge passes no longer walk the entire particle record for every corner.
	if (Step->Tearing) Strength.resize(Nodes.size());
	for (size_t i = 0; i < Nodes.size(); ++i)
	{
		auto& p = Mesh.Particles[i];
		if (Step->Tearing) Strength[i] = p.Weights.Strength;
		changedStiffness |= Stiffness[i] != p.Weights.Stiffness;
		Stiffness[i] = p.Weights.Stiffness;
		p.Previous = p.Position;
		p.Mass = Area[i] * Density;
		const bool pinned = Mesh.Resting[i]!=2 && (p.Weights.Pin >= 1.0f || p.Weights.MaxDistance <= 0.0f);
		// A loose vertex's old animation target can be metres above the
		// pile. Attaching a new pin starts a sweep at the actual surface.
		if (pinned && Tethers[i].Anchor!=i) p.PreviousTarget=p.Position;
		changedSupport |= pinned != (Tethers[i].Anchor == i);
		const float radius = std::max(0.0f, p.Weights.Thickness * Step->Material.Thickness);
		if (CachedBounds && Mesh.Resting[i] && (Nodes[i].X != p.Position || Nodes[i].Radius != radius))
			CachedBounds = false;
		Nodes[i] = {p.Position, pinned ? 0.0f : 1.0f / std::max(p.Mass, 1.0e-12f), p.Position, radius};
	}
	if (changedSupport)
	{
		for (uint32_t i=0; i<Dormant.size(); ++i)
			if (Dormant[i] && (Mesh.Particles[i].Weights.Pin>=1.f || Mesh.Particles[i].Weights.MaxDistance<=0.f))
				WakeVertex(i);
		if (RestoreGraph) RestoreAwake();
		else RefreshTethers();
	}
	if (changedStiffness) RefreshStiffness();
	PreparePieces();
	RestoreAwake();
}

void State::Predict(float h, float fraction)
{
	if (Grab != Invalid && fraction * Substeps < 1.5f) PrepareGrip(h * Substeps);
	auto& particles = Mesh.Particles;
	const auto& material = Step->Material;
	const float damping = std::exp(-std::max(material.Damping, 0.0f) * h);
	// Unloaded strips lose energy relative to their moving suspension.
	// Bound the additional loss to a time constant of at least 1/12 s.
	// Zero material damping, a held sheet and free flight remain undamped
	// by this term. Apply it to momentum before adding gravity and air.
	const float lipLoss = LipExposure.empty() || Grab != Invalid ? 0.f :
		1.f - std::exp(-std::clamp(8.f * material.Damping, 0.f, 12.f) * h);
	const bool aerodynamics = material.AirDrag > 0.0f;
	if (aerodynamics)
	{
		std::fill(Forces.begin(), Forces.end(), vec3(0));
		for (uint32_t i = 0; i < DynamicFaces; ++i)
		{
			const auto& f = Faces[i];
			if (Fixed(f.V.x)) continue;
			const auto& a = particles[f.V.x];
			const auto& b = particles[f.V.y];
			const auto& c = particles[f.V.z];
			const vec3 air = (a.Wind + b.Wind + c.Wind - a.Velocity - b.Velocity - c.Velocity) / 3.0f;
			const float speed2 = Square(air);
			if (speed2 < 1e-12f)
				continue;
			vec3 areaNormal = glm::cross(b.Position - a.Position, c.Position - a.Position) * 0.5f;
			const float area2 = Square(areaNormal);
			if (area2 < 1e-20f)
				continue;
			float flux = glm::dot(areaNormal, air);
			if (flux < 0.0f)
			{
				areaNormal = -areaNormal;
				flux = -flux;
			}
			// Slits bleed the coherent lift of an intact sheet. On an open
			// strip only the normal airspeed builds pressure. Retaining full
			// lift at grazing incidence pumps energy into a flipping lip.
			const float exposure = LipExposure.empty() ? 0.f : LipExposure[f.V.x];
			const float pressure = exposure >= 1.f ? flux / area2 :
				glm::mix(std::sqrt(speed2 / area2), flux / area2, exposure);
			const vec3 force = (0.5f * 1.225f / 3.0f * material.AirDrag * flux)
				* (0.12f * air + 0.88f * areaNormal * pressure);
			Forces[f.V.x] += force;
			Forces[f.V.y] += force;
			Forces[f.V.z] += force;
		}
	}
	ForMovingVertex([&](uint32_t i)
	{
		auto& n = Nodes[i];
		const auto& p = particles[i];
		n.Start = n.X;
		if (Fixed(i)) return;
		if (n.InvMass == 0.0f)
		{
			n.X = glm::mix(p.PreviousTarget, p.Target, fraction);
			return;
		}
		vec3 velocity = p.Velocity;
		if (lipLoss > 0.f && LipExposure[i] > 0.f)
		{
			const auto& support = particles[Tethers[i].Anchor];
			const vec3 reference = (support.Target - support.PreviousTarget) / (h * Substeps);
			velocity = reference + (velocity - reference) * (1.f - lipLoss * LipExposure[i]);
		}
		velocity = (velocity + Step->Gravity * h) * damping;
		if (aerodynamics)
		{
			const vec3 dv = Forces[i] * (n.InvMass * h);
			// Limit only the aerodynamic impulse, so very light cut slivers cannot
			// outrun the air in a single explicit step. Gravity remains independent.
			const float budget = Square(p.Wind - velocity);
			velocity += Square(dv) > budget ? dv * std::sqrt(budget / Square(dv)) : dv;
		}
		n.X += velocity * h;
	});
	ProjectGrip(h, fraction, true);
	// A slack grip's trial position is not a tensile impulse. Always measure
	// the actual solved strain at the end of each substep in Integrate.
	if (CanTear() && Grab != Invalid && GripTaut) Measure(false);
}

inline void ProjectStrain(Node& a, Node& b, Node& c, const vec3& gb, const vec3& gc,
	float value, float alpha, float& lambda)
{
	const vec3 ga = -(gb + gc);
	const float w = a.InvMass * Square(ga) + b.InvMass * Square(gb) + c.InvMass * Square(gc);
	if (w < 1e-16f)
		return;
	const float dl = -(value + alpha * lambda) / (w + alpha);
	lambda += dl;
	a.X += ga * (a.InvMass * dl);
	b.X += gb * (b.InvMass * dl);
	c.X += gc * (c.InvMass * dl);
}

inline vec3 Derivative(const Node& a, const Node& b, const Node& c, const vec2& chart)
{
	return (b.X - a.X) * chart.x + (c.X - a.X) * chart.y;
}

inline void Stretch(Node& a, Node& b, Node& c, const vec2& chart, float scale, float alpha, float& lambda, float yield)
{
	const vec3 derivative = Derivative(a, b, c, chart);
	const float length = glm::length(derivative);
	if (length <= 1e-10f)
		return;
	const vec3 n = derivative / length;
	ProjectStrain(a, b, c, n * chart.x, n * chart.y, std::min(length - scale, yield), alpha, lambda);
}

// Exact two-node reduction of the XPBD chart derivative k * (b - a).
inline void StretchEdge(Node& a, Node& b, float k, float scale, float alpha, float& lambda, float yield)
{
	const vec3 edge = b.X - a.X;
	const float length = glm::length(edge);
	const float w = (a.InvMass + b.InvMass) * k * k;
	if (w < 1e-16f || length * k <= 1e-10f) return;
	const float dl = -(std::min(length * k - scale, yield) + alpha * lambda) / (w + alpha);
	lambda += dl;
	const vec3 correction = edge * (k * dl / length);
	a.X -= correction * a.InvMass;
	b.X += correction * b.InvMass;
}

void State::ProjectBlock(float h, bool first, const Block& block)
{
	const auto& mat = Step->Material;
	const bool tearable = CanTear();
	const float invH2 = 1.0f / (h * h);
	auto membrane = [&](uint32_t i)
	{
		auto& f = Faces[i];
		if (Fixed(f.V.x) || (!first && !Passive.empty() && Passive[f.V.x])) return;
		auto& a = Nodes[f.V.x];
		auto& b = Nodes[f.V.y];
		auto& c = Nodes[f.V.z];
		if (f.InverseStiffness == 0.0f)
			return;
		if (first) f.Lambda = vec3(0);
		const float alpha = invH2 * f.InverseStiffness;
		// Topology updates commit after the complete coupled step. Beyond
		// tensile failure, cap the elastic correction at the failure strain
		// until the crack opens. Measure still sees the full extension.
		float yield = std::numeric_limits<float>::max();
		if (tearable)
		{
			const float strength = Strength[f.V.x] + Strength[f.V.y] + Strength[f.V.z];
			yield = f.Scale * std::max(0.0f, mat.TearStrain * strength / 3.0f);
		}
		if (f.U.y == 0.0f && f.Vt.x == 0.0f && f.U.x > 0.0f && f.Vt.y > 0.0f)
		{
			StretchEdge(a, b, f.U.x, f.Scale, std::max(0.0f, mat.WarpCompliance) * alpha, f.Lambda.x, yield);
			StretchEdge(a, c, f.Vt.y, f.Scale, std::max(0.0f, mat.WeftCompliance) * alpha, f.Lambda.y, yield);
			const vec3 ab = b.X - a.X, ac = c.X - a.X;
			const float factor = f.U.x * f.Vt.y / f.Scale;
			ProjectStrain(a, b, c, ac * factor, ab * factor, std::clamp(glm::dot(ab, ac) * factor - f.Scale * f.Cosine, -yield, yield),
				std::max(0.0f, mat.ShearCompliance) * alpha, f.Lambda.z);
			return;
		}
		Stretch(a, b, c, f.U, f.Scale, std::max(0.0f, mat.WarpCompliance) * alpha, f.Lambda.x, yield);
		Stretch(a, b, c, f.Vt, f.Scale, std::max(0.0f, mat.WeftCompliance) * alpha, f.Lambda.y, yield);
		const vec3 u = Derivative(a, b, c, f.U), v = Derivative(a, b, c, f.Vt);
		const float inv = 1.0f / f.Scale;
		ProjectStrain(a, b, c, (f.U.x * v + f.Vt.x * u) * inv, (f.U.y * v + f.Vt.y * u) * inv,
			std::clamp(glm::dot(u, v) * inv - f.Scale * f.Cosine, -yield, yield), std::max(0.0f, mat.ShearCompliance) * alpha, f.Lambda.z);
	};
	auto hinge = [&](uint32_t i)
	{
		auto& bend = Hinges[i];
		if (Fixed(bend.V.x) || (!first && !Passive.empty() && Passive[bend.V.x])) return;
		auto& a = Nodes[bend.V.x];
		auto& b = Nodes[bend.V.y];
		auto& c = Nodes[bend.V.z];
		auto& d = Nodes[bend.V.w];
		if (first)
			bend.Lambda = 0.0f;
		const vec3 e = b.X - a.X, ac = c.X - a.X, ad = d.X - a.X;
		const vec3 n0 = glm::cross(e, ac), n1 = glm::cross(ad, e);
		const float l2 = Square(e), a2 = Square(n0), b2 = Square(n1);
		if (bend.InverseStiffness == 0.0f || l2 < 1e-16f || a2 < 1e-20f || b2 < 1e-20f)
			return;
		const float length = std::sqrt(l2);
		float delta = Dihedral(e / length, n0, n1) - bend.Angle;
		// The two faces cannot rotate through one another. Wrapping the
		// error at pi would drive a closed fold further into contact when
		// its preferred angle is on the other side of zero.
		if (std::abs(delta) < 1e-7f && bend.Lambda == 0.0f)
			return;
		// Analytic signed-angle derivatives. Their sum and net torque are zero.
		const vec3 gc = n0 * (-length / a2), gd = n1 * (-length / b2);
		const vec3 gb = -(glm::dot(ac, e) * gc + glm::dot(ad, e) * gd) / l2;
		const vec3 ga = -gb - gc - gd;
		const float w = a.InvMass * Square(ga) + b.InvMass * Square(gb)
			+ c.InvMass * Square(gc) + d.InvMass * Square(gd);
		if (w < 1e-16f)
			return;
		const float alpha = std::max(0.0f, mat.BendCompliance) * invH2 * bend.InverseLength2 * bend.InverseStiffness;
		float dl = -(delta + alpha * bend.Lambda) / (w + alpha);
		// A bent sliver can rotate through an entire fold in one linearized
		// projection. For large angles confine the Newton step to one eighth
		// of the rest edge. Scaling the multiplier (including its XPBD history)
		// preserves the balance of the four forces and their moments.
		constexpr float trust = 0.125f;
		if (std::abs(delta) > trust)
		{
			const float max2 = std::max(std::max(Square(ga) * a.InvMass * a.InvMass, Square(gb) * b.InvMass * b.InvMass),
				std::max(Square(gc) * c.InvMass * c.InvMass, Square(gd) * d.InvMass * d.InvMass));
			const float ratio2 = dl * dl * max2 * bend.InverseLength2;
			if (ratio2 > trust * trust) dl *= trust / std::sqrt(ratio2);
		}
		bend.Lambda += dl;
		a.X += ga * (a.InvMass * dl);
		b.X += gb * (b.InvMass * dl);
		c.X += gc * (c.InvMass * dl);
		d.X += gd * (d.InvMass * dl);
	};
	for (uint32_t i = block.FaceBegin; i < block.FaceEnd; ++i) membrane(i);
	for (uint32_t i = block.BendBegin; i < block.BendEnd; ++i) hinge(i);
}

void State::ProjectSupports(float h, float fraction, bool first)
{
	ProjectGrip(h, fraction, false);
	const auto& mat = Step->Material;
	const auto& particles = Mesh.Particles;
	const float invH2 = 1.0f / (h * h);
	// A long-range tether accelerates the membrane solve. It must not act
	// as an unbreakable second attachment while the yarns under the hand
	// are parting. Let that shortcut relax over two 60 Hz steps.
	const bool yielding = Grab != Invalid && GripTaut && CanTear();
	const bool relaxFracture = Step->Tearing || Mesh.TornEdges != 0;
	constexpr float recoveryRate = 30.f;
	constexpr float release = 1.f / recoveryRate;
	const float retained = std::max(0.f, 1.f - recoveryRate * h);
	ForMovingVertex([&](uint32_t i)
	{
		auto& n = Nodes[i];
		if (n.InvMass == 0.0f)
			return;
		const auto& p = particles[i];
		if (Released[i] && p.Weights.Pin <= 0.0f) return;
		const vec3 target = glm::mix(p.PreviousTarget, p.Target, fraction);
		const auto tether = Tethers[i];
		if (tether.Anchor != Invalid && Nodes[tether.Anchor].InvMass == 0.0f && p.Weights.Stiffness > Epsilon)
		{
			const vec3 chord = n.X - Nodes[tether.Anchor].X;
			const float length2 = Square(chord);
			if (length2 > tether.Length * tether.Length)
			{
				float alpha = 0.5f * (mat.WarpCompliance + mat.WeftCompliance) * invH2
					* tether.Length * tether.Length / (Area[i] * p.Weights.Stiffness);
				if (yielding && GripDistance[i] < GripWidth + GripPitch)
					alpha += n.InvMass * release * release * invH2;
				// When the nearest anchor changes or the grip opens, remove
				// pre-existing extension gradually. This cap is unilateral
				// and never damps slack folds or the actual elastic forces.
				float reach = tether.Length;
				if (relaxFracture)
				{
					const float prior = glm::distance(n.Start, Nodes[tether.Anchor].Start);
					reach += std::max(0.f,prior - tether.Length) * retained;
				}
				n.X -= chord * (std::max(0.f,1.f - reach / std::sqrt(length2)) * n.InvMass / (n.InvMass + alpha));
			}
		}
		if (p.Weights.Pin > 0.0f)
		{
			if (first)
				PinLambda[i] = vec3(0);
			const float tau = 0.07f * (1.0f - p.Weights.Pin) / p.Weights.Pin;
			const float alpha = n.InvMass * tau * tau * invH2;
			const vec3 dl = -(n.X - target + alpha * PinLambda[i]) / (n.InvMass + alpha);
			PinLambda[i] += dl;
			n.X += n.InvMass * dl;
		}
		const vec3 diff = n.X - target;
		const float limit = p.Weights.MaxDistance;
		if (Square(diff) > limit * limit)
			n.X = target + diff * (limit / glm::length(diff));
	});
	// A cut can turn a well-conditioned triangle into a high-aspect-ratio
	// sliver. Project the directional metric on its edges as well so the short
	// dimension is constrained even when the two chart gradients nearly cancel.
	auto projectEdge = [&](LipConstraint& edge, bool limit)
	{
		auto& a = Nodes[edge.A];
		auto& b = Nodes[edge.B];
		const float w = a.InvMass + b.InvMass;
		const float stiffness = Stiffness[edge.A] + Stiffness[edge.B];
		if (first) edge.Lambda = 0.0f;
		if (w == 0.0f || stiffness <= Epsilon) return;
		const vec3 chord = b.X - a.X;
		const float length = glm::length(chord);
		if (length < 1e-10f) return;
		const float u = edge.Warp, v = 1.0f - u;
		const float compliance = u * u * mat.WarpCompliance + v * v * mat.WeftCompliance + u * v * mat.ShearCompliance;
		const float alpha = 2.0f * invH2 * compliance / stiffness;
		float extension = length - edge.Length;
		if (CanTear())
		{
			const float strength = (Strength[edge.A] + Strength[edge.B]) * 0.5f;
			extension = std::min(extension, std::max(0.0f, mat.TearStrain * strength) * edge.Length);
		}
		float dl = -(extension + alpha * edge.Lambda) / (w + alpha);
		if (limit) dl = std::min(dl, -edge.Lambda);
		edge.Lambda += dl;
		const vec3 correction = chord * (dl / length);
		a.X -= a.InvMass * correction;
		b.X += b.InvMass * correction;
	};
	for (auto& edge : Bridges) projectEdge(edge, true);
	for (auto& edge : Lips) projectEdge(edge, false);
}


// A point support at the rail is a poor upper bound after a long incision:
// the slack from the entire garment can be concentrated in the last few mm.
// Transport the palm's motion along intact paths, then converge the taut yarns
// locally. Free pieces never receive the external support term.
void State::ProjectCutLoad(float h, float fraction)
{
	const auto& mat = Step->Material;
	const float compliance = (mat.WarpCompliance + mat.WeftCompliance) / (h * h);
	const bool breakable = CanTear();
	// Capture the trial traction before limiting the displayable geometry.
	// A cut can leave a single supporting diagonal that is not itself a
	// breakable yarn. Such a diagonal still has to carry the panel.
	if (breakable) Measure(false);
	if (!breakable && Grab != Invalid && Tethers[Grab].Anchor != Invalid)
	{
		const vec3 origin = GrabStart + fraction * GripTravel + GripContactOffset - GripOffset;
		ForMovingVertex([&](uint32_t i)
		{
			auto& n = Nodes[i];
			const float length = GripDistance[i];
			if (length < Epsilon || length == std::numeric_limits<float>::max() || !n.InvMass || Stiffness[i] <= Epsilon)
				return;
			const vec3 d = n.X - origin;
			const float l2 = Square(d);
			if (l2 <= length * length) return;
			const float alpha = .5f * compliance * length * length / (Area[i] * Stiffness[i]);
			n.X -= d * (.68f * (1.f - length / std::sqrt(l2)) * n.InvMass / (n.InvMass + alpha));
		});
	}
	// A loaded notch is a connected path. Picking only the currently taut
	// edges makes adjacent rows take turns carrying the load, injecting a
	// two-step oscillation even in still air. Keep the stencil fixed, use
	// over-relaxation only while pulling, and stop on the local residual.
	// LoadedEdges and NotchEdges exclude detached islands at construction.
	const bool dense = DistributedDamage();
	const int panelSweeps = dense ? 4 : 12;
	const int localSweeps = dense ? 1 : 3;
	const int finishSweeps = dense ? 8 : 48;
	const float fabricLimit = Grab != Invalid && !breakable ? 1.002f : LipLimit();
	const float relaxation = Grab == Invalid ? 1.f : 1.72f;
	auto refine = [&](int sweeps)
	{
		for (int k = 0; k < sweeps; ++k)
		{
			float residual = 0.f;
			for (auto i : NotchEdges)
				residual = std::max(residual, LimitStretch(Edges[i],fabricLimit,relaxation,compliance));
			if (residual < .001f * Thickness) break;
		}
	};
	for (int pass = 0; pass < panelSweeps; ++pass)
	{
		float residual = 0.f;
		for (auto id : LoadedEdges)
			residual = std::max(residual, LimitStretch(Edges[id],fabricLimit,relaxation,compliance));
		if (residual < .01f * Thickness) break;
		refine(localSweeps);
	}
	refine(finishSweeps-localSweeps);
}

float State::LipLimit() const
{
	// Leave shear slack on an unloaded diagonal. Under traction a yielding
	// yarn carries strain until the end-of-tick fracture commit.
	return CanTear() && Grab != Invalid
		? 1.f + std::clamp(Step->Material.TearStrain, .06f, .18f) : 1.024f;
}

// The material trial strain drives damage. Until a split commits, even
// non-fracturing triangulation edges must have a finite tensile response.
// Apply before the redirected CCD sweep so it also sees the correction.
void State::BoundCutStrain()
{
	const float limit = LipLimit() + .025f;
	const bool record = CanTear();
	const float tolerance = std::max(1.e-6f, .005f * Thickness);
	auto& current = StrainFront[0];
	auto& next = StrainFront[1];
	current.clear();
	StrainQueued.assign(Nodes.size(), 0);
	auto correct = [&](const Edge& e, std::vector<uint32_t>& work, uint8_t generation)
	{
		if (LimitStretch(e, limit, 1.55f, 0.f) <= tolerance) return;
		for (uint32_t i : {e.A, e.B})
			if (Nodes[i].InvMass && StrainQueued[i] != generation)
			{
				StrainQueued[i] = generation;
				work.push_back(i);
			}
	};
	for (auto& e : Edges)
	{
		if (Fixed(e.A)) continue;
		const float l2 = Square(Nodes[e.A].X - Nodes[e.B].X);
		if (record) e.PeakLength2 = std::max(e.PeakLength2, l2);
		const float reach = limit * e.RestLength;
		if (l2 > reach * reach) correct(e, current, 1);
	}
	// A long damaged strip and a pile of disconnected triangles can
	// coexist. Only recheck bonds incident on a displaced endpoint.
	const uint8_t iterations = DistributedDamage() ? 24 : 96;
	for (uint8_t pass = 2; pass <= iterations && !current.empty(); ++pass)
	{
		next.clear();
		for (uint32_t i : current)
			for (auto j = NeighbourOffsets[i]; j < NeighbourOffsets[i+1]; ++j)
				correct(Edges[EdgeSlot(i, Neighbours[j].second)], next, pass);
		current.swap(next);
	}
}

// Simultaneously conserve momentum and torque even for very unequal masses.
// The returned displacement is in metres, like the contact residual.
float State::LimitStretch(const Edge& e, float limit, float relaxation, float compliance)
{
	auto& a = Nodes[e.A];
	auto& b = Nodes[e.B];
	const vec3 d = b.X - a.X;
	const float length2 = Square(d), reach = limit * e.RestLength;
	if (length2 <= reach * reach) return 0.f;
	const float w = a.InvMass + b.InvMass, stiffness = Stiffness[e.A] + Stiffness[e.B];
	if (w <= 0.f || stiffness <= Epsilon) return 0.f;
	const float length = std::sqrt(length2);
	const float delta = relaxation * (length - reach) / (w + compliance / stiffness);
	const vec3 impulse = d * (delta / length);
	a.X += a.InvMass * impulse;
	b.X -= b.InvMass * impulse;
	return delta*w;
}

void State::Measure(bool final)
{
	// Maximize length squared on all prediction and projection samples. Publish
	// strain once, after the last contact solve, before the fracture commit.
	for (auto& e : Edges)
	{
		if (Fixed(e.A)) continue;
		e.PeakLength2 = std::max(e.PeakLength2, Square(Nodes[e.A].X - Nodes[e.B].X));
		if (!final) continue;
		const float strain = e.PeakStrain();
		Mesh.Stress[e.A] = std::max(Mesh.Stress[e.A], strain);
		Mesh.Stress[e.B] = std::max(Mesh.Stress[e.B], strain);
	}
}

void State::Integrate(float h, bool last)
{
	if (last || Step->Tearing) Measure(last);
	ForMovingVertex([&](uint32_t i)
	{
		auto& p = Mesh.Particles[i];
		auto& n = Nodes[i];
		if (!Finite(n.X))
			n.X = n.Start;
		p.Velocity = (n.X - n.Start) / h;
		p.Position = n.X;
	});
	// Damp only relative axial vibration of cut elements. Each impulse is
	// central and cannot remove rigid translation, rotation or hinge motion.
	if (Mesh.CutSegments)
	{
		const float damping = 1.f - std::exp(-90.f*h);
		for (const auto& e : Lips)
		{
			auto& a = Mesh.Particles[e.A];
			auto& b = Mesh.Particles[e.B];
			const vec3 d = b.Position-a.Position;
			const float length2 = Square(d);
			const float w = Nodes[e.A].InvMass + Nodes[e.B].InvMass;
			if (length2 < 1.e-12f || !w) continue;
			const vec3 impulse = d * (damping * glm::dot(a.Velocity-b.Velocity,d)/(w*length2));
			a.Velocity -= Nodes[e.A].InvMass * impulse;
			b.Velocity += Nodes[e.B].InvMass * impulse;
		}
	}
	// A failed bond can return at most its elastic extension per substep.
	// Dissipate excess closing speed, never the opening motion that propagates
	// the crack. The impulse is central and equal/opposite for two free nodes.
	if (Step->Tearing)
		for (const auto& e : Edges)
		{
			const float yield = e.FailureStrain(Strength, Step->Material.TearStrain);
			const float limit = e.RestLength * (1.0f + yield);
			if (e.PeakLength2 <= limit * limit) continue;
			const Node& x = Nodes[e.A];
			const Node& y = Nodes[e.B];
			const float w = x.InvMass + y.InvMass;
			if (w <= 0.f) continue;
			auto& a = Mesh.Particles[e.A];
			auto& b = Mesh.Particles[e.B];
			const vec3 d = y.X - x.X;
			const float approach = glm::dot(a.Velocity - b.Velocity, d);
			if (approach <= 0.f) continue;
			const float length = glm::length(d);
			if (length <= 1e-8f) continue;
			const float rebound = yield * e.RestLength / h;
			if (approach <= rebound * length) continue;
			const vec3 impulse = d * ((approach - rebound * length) / (length * length * w));
			a.Velocity -= x.InvMass * impulse;
			b.Velocity += y.InvMass * impulse;
		}
}
