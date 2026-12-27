// Included inside World::ClothDetail. Coloring is a topology operation. Within a
// color no two constraints write the same vertex, including both hinge tips.
// In the MSVC release build each membrane otherwise calls several small
// projection functions per pass. Keep their arithmetic and reduction order
// identical for the scalar, block-parallel and serial-tail paths.
#if defined(_MSC_VER)
#define WLD_CLOTH_PROJECTION_INLINE __forceinline
#else
#define WLD_CLOTH_PROJECTION_INLINE inline
#endif
WLD_CLOTH_PROJECTION_INLINE float Dihedral(const vec3& axis, const vec3& n0, const vec3& n1)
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
	const std::vector<ClothParticle>& particles, std::vector<T>& sorted, ColourScratch& scratch,
	const std::vector<uint32_t>& vertices, std::vector<uint32_t>* inverse = nullptr, uint32_t first = 0)
{
	auto& used = scratch.Used;
	if (vertices.empty() || vertices.size() * 4 >= particles.size())
		used.assign(particles.size(), 0);
	else
	{
		// No constraint in this pass can refer to a dormant vertex.
		used.resize(particles.size());
		for (uint32_t v : vertices) used[v] = 0;
	}
	std::vector<uint32_t> colors(1, 0), offsets(blocks + 2, 0);
	auto& keys = scratch.Keys;
	keys.clear();
	if (keys.capacity() < constraints.size())
		keys.reserve(std::max(constraints.size(), keys.capacity()+keys.capacity()/2));
	uint32_t overflow = 64;
	const size_t count = constraints.size() - first;
	for (size_t id = first; id < constraints.size(); ++id)
	{
		const T& c = constraints[id];
		uint64_t mask = 0;
		uint32_t lo = Invalid, hi = 0;
		for (int j = 0; j < c.V.length(); ++j)
		{
			mask |= used[c.V[j]];
			const uint32_t id = particles[c.V[j]].Sources.x;
			lo = std::min(lo, id);
			hi = std::max(hi, id);
		}
		// Select the first free colour in the same order as the greedy
		// walk. findLSB returns -1 when all 64 slots are occupied.
		const int available = glm::findLSB(~mask);
		uint32_t color;
		if (available < 0)
			color = overflow++; // high-valence fan: isolate without wrapping a bit
		else
		{
			color = uint32_t(available);
			const uint64_t bit = uint64_t(1) << color;
			for (int j = 0; j < c.V.length(); ++j)
				used[c.V[j]] |= bit;
		}
		if (color + 2 > colors.size()) colors.resize(color + 2);
		const uint32_t group = blocks && hi / BlockSize <= lo / BlockSize + 1 ? lo / BlockSize : blocks;
		++colors[color + 1];
		++offsets[group + 1];
		keys.emplace_back(color, group);
	}
	// Sort only integer indices in the first pass. Large constraints move once.
	std::partial_sum(colors.begin(), colors.end(), colors.begin());
	std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
	auto& order = scratch.Order;
	order.resize(offsets.back());
	sorted.resize(count);
	if (inverse) inverse->resize(count);
	for (uint32_t i = 0; i < count; ++i)
		order[colors[keys[i].first]++] = i;
	auto cursor = offsets;
	for (uint32_t i : order)
	{
		const auto target = cursor[keys[i].second]++;
		sorted[target] = constraints[first+i];
		if (inverse) (*inverse)[i] = first+target;
	}
	if (first)
	{
		std::copy(sorted.begin(), sorted.end(), constraints.begin()+first);
		for (auto& offset : offsets) offset += first;
	}
	else constraints.swap(sorted);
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

void State::AccumulateHem(size_t i, std::vector<vec2>& freeYarn)
{
	const auto& index=Mesh.Indices;
	const auto& particles=Mesh.Particles;
	if (!Mesh.EdgeDamage[i]) return;
	const uint32_t a = index[i], b = index[i%3 == 2 ? i-2 : i+1];
	ActiveHems.emplace_back(a,b);
	vec2 axis = particles[b].UV - particles[a].UV;
	if (PeriodicU) axis.x -= std::round(axis.x);
	axis = glm::abs(axis);
	const float weight = Mesh.EdgeDamage[i] == 2 ? 1.f : .55f;
	const vec2 yarn = weight * axis / std::max(Epsilon,axis.x+axis.y);
	freeYarn[a] = glm::max(freeYarn[a],yarn);
	freeYarn[b] = glm::max(freeYarn[b],yarn);
}

void State::LinkMaterialFace(const uvec3& ids, const std::vector<vec2>& freeYarn,
	const std::vector<uint32_t>& firstHinge, const std::vector<uint32_t>& nextHinge)
{
	const auto& particles=Mesh.Particles;
	auto changedHem = [&](uint32_t id)
	{
		return !freeYarn.empty() && freeYarn[id] != (id < FreeYarn.size() ? FreeYarn[id] : vec2(0));
	};
	for (int k = 0; k < 3; ++k)
	{
		const uint32_t i = ids[k], j = ids[(k + 1) % 3], tip = ids[(k + 2) % 3];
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
			if (!firstHinge.empty() && !changedHem(edge.A) && !changedHem(edge.B) && !changedHem(edge.Other) && !changedHem(tip))
			{
				const uvec4 vertices(edge.A,edge.B,edge.Other,tip);
				for (auto k = firstHinge[edge.A]; k != Invalid; k = nextHinge[k])
					if (PreviousHinges[k].V == vertices)
					{
						Hinges.push_back(PreviousHinges[k]);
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

float State::NewMembrane(const uvec3& ids)
{
	const auto& particles = Mesh.Particles;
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
}

float State::AddMembrane(const uvec3& ids, const Membrane* previous)
{
	if (previous)
	{
		const auto contains = [&](uint32_t id) { return id == ids.x || id == ids.y || id == ids.z; };
		if (contains(previous->V.x) && contains(previous->V.y) && contains(previous->V.z))
		{
			Faces.push_back(*previous);
			return previous->Scale * previous->Scale;
		}
	}
	return NewMembrane(ids);
}

#include "World/Physics/ClothDetachedPatch.inl"

void State::Rebuild(float density, bool patch)
{
	auto& particles = Mesh.Particles;
	const auto& index = Mesh.Indices;
	const size_t count = particles.size();
	// A cut can remove the base of an entire stack. Resolve the support
	// chain against the old material IDs before compacting constraints;
	// otherwise Begin has to undo the just-completed compaction.
	if (patch) WakeDependents(!Step);
	const bool local = DetachedEdit;
	DetachedEdit = false;
	if (patch && local && PatchLoose(density)) return;
	DetachedBlocks.clear();
	RestoreGraph=false;
	Dormant.clear();
	if (patch && HasRest && Mesh.Performance.AutoPerformance && Mesh.Performance.FragmentSleep &&
		(Mesh.ActiveVertices+512<count || Mesh.ActiveVertices<=count-count/4))
	{
		Dormant=Mesh.Resting;
		Dormant.resize(count,0);
		// Workers inspect immutable material and own disjoint ranges of
		// piece members. WakeVertex also changes global flags, so run it
		// only after joining, in the exact original piece order.
		std::array<std::vector<glm::uvec2>, MaxMaterialJobs> pinned;
		MaterialRanges(Pieces.size(), 1024, [&](size_t begin, size_t end, uint32_t job)
		{
			for (size_t i=begin; i<end; ++i)
			{
				const auto& piece = Pieces[i];
				if (!piece.Asleep || piece.Retired) continue;
				if (piece.Quiet<.18f)
				{
					for (uint32_t j=piece.First; j<piece.First+piece.Count; ++j) Dormant[Members[j]]=0;
					continue;
				}
				for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
				{
					// Scene paint invalidates the frozen snapshot before it
					// edits connectivity. Standalone solvers keep the full check.
					const auto v=Members[k];
					if (v<FrozenInputs.size() && FrozenInputs[v]) continue;
					const auto& w=particles[v].Weights;
					if (w.Pin<=0.f && w.MaxDistance>0.f) continue;
					pinned[job].emplace_back(uint32_t(i),Members[k]);
					break;
				}
			}
		});
		for (const auto& batch : pinned)
			for (const auto& entry : batch)
			{
				WakeVertex(entry.y);
				const auto& piece=Pieces[entry.x];
				for (uint32_t j=piece.First; j<piece.First+piece.Count; ++j) Dormant[Members[j]]=0;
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
	// Every changed triangle has already been removed from Dormant,
	// including neighbours split by an endpoint. A cold vertex therefore
	// retains the exact area sum of the same set of material triangles.
	RebuildVertices.clear();
	if (Dormant.empty()) Area.assign(count,0.f);
	else
	{
		Area.resize(count);
		for (uint32_t i=0; i<count; ++i)
			if (!Dormant[i])
			{
				Area[i]=0.f;
				RebuildVertices.push_back(i);
			}
	}
	Mesh.Stress.resize(count, 0.0f);
	Mesh.Contact.resize(count, 0.0f);
	auto& oldFaces = PreviousFaces;
	auto& oldHinges = PreviousHinges;
	oldFaces.clear();
	oldHinges.clear();
	auto& parents = ParentFaces;
	auto& firstHinge = FirstHinge;
	auto& nextHinge = NextHinge;
	parents.clear();
	firstHinge.clear();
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
	WarmSurfaces.clear();
	if (!Dormant.empty())
		for (uint32_t i=0; i<index.size()/3; ++i)
			if (!Dormant[index[3*i]]) WarmSurfaces.push_back(i);
	const size_t activeFaces = Dormant.empty() ? index.size()/3 : WarmSurfaces.size();
	auto reserve = [](auto& buffer, size_t size)
	{
		if (size > buffer.capacity()) buffer.reserve(std::max(size,buffer.capacity()+buffer.capacity()/2));
	};
	reserve(Faces,activeFaces);
	reserve(FaceScratch,index.size()/3);
	reserve(Edges,3*activeFaces);
	reserve(Hinges,activeFaces*3/2);
	Contacts.clear();
	RigidContacts.clear();
	reserve(Contacts,activeFaces);
	reserve(RigidContacts,activeFaces);
	size_t slots = 1;
	while (slots < activeFaces * 6) slots *= 2;
	EdgeSlots.assign(slots, Invalid);
	auto& freeYarn = HemScratch;
	freeYarn.clear();
	auto prepareHem = [&]()
	{
		ActiveHems.clear();
		if (!Mesh.EdgeDamage.empty())
		{
			freeYarn.resize(count,vec2(0));
			for (size_t k = 0; k < activeFaces * 3; ++k)
			{
				const size_t i = Dormant.empty() ? k : 3*WarmSurfaces[k/3]+k%3;
				AccumulateHem(i,freeYarn);
			}
		}
	};
	const uint32_t blocks = count < BlockSize * 4 ? 0 : (OriginalCount + BlockSize - 1) / BlockSize;
	std::vector<uint32_t> faces, hinges;
	auto orderFaces = [&]()
	{
		auto& inverse = Dormant.empty() ? SurfaceToFace : WarmToFace;
		faces = ColorAndPartition(Faces, blocks, particles, FaceScratch, FaceColours, RebuildVertices, &inverse);
		DynamicFaces = CompactedFaces = faces.back();
		if (!Dormant.empty())
		{
			SurfaceToFace.resize(index.size()/3);
			uint32_t live=0;
			for (uint32_t i=0; i<SurfaceToFace.size(); ++i)
			{
				if (!Dormant[index[3*i]]) SurfaceToFace[i]=WarmToFace[live++];
				else
				{
					SurfaceToFace[i]=uint32_t(Faces.size());
					Faces.push_back(oldFaces[parents[i]]);
				}
			}
		}
	};
	// A freshly cut, still airborne panel has no dormant vertices. Its
	// active faces already justify building links and membranes in parallel.
	const bool split = (activeFaces >= 1024 || (!Dormant.empty() && count >= 8192)) && JobSystem::IsRunning() &&
		JobSystem::ParallelAllowed() && JobSystem::WorkerCount();
	auto materialFaces = [&](auto membrane, auto links)
	{
		if constexpr (decltype(links)::value) prepareHem();
		for (size_t face=0; face<activeFaces; ++face)
		{
			const size_t off = 3*(Dormant.empty() ? face : WarmSurfaces[face]);
			const uvec3 ids(index[off],index[off+1],index[off+2]);
			if constexpr (decltype(membrane)::value)
			{
				const float area = AddMembrane(ids, patch ? &oldFaces[parents[off/3]] : nullptr);
				for (const auto i : {ids.x,ids.y,ids.z}) Area[i] += area / 3.f;
			}
			if constexpr (decltype(links)::value) LinkMaterialFace(ids,freeYarn,firstHinge,nextHinge);
		}
	};
	if (split)
	{
		// Material indices are read-only. Neither the dual areas nor the
		// membrane permutation is an input to the edge builder. Join before
		// exposing the edge hash to the BVH and adjacency readers.
		RunBlocks(2,[&](uint32_t job)
		{
			if (job == 0)
			{
				materialFaces(std::true_type{},std::false_type{});
				orderFaces();
			}
			else materialFaces(std::false_type{},std::true_type{});
		});
	}
	else materialFaces(std::true_type{},std::true_type{});
	FreeYarn.swap(freeYarn);
	// A frozen component has exactly the same incident material faces.
	// Its previous mass and stiffness remain valid until a material edit.
	const bool refreshAll = Dormant.empty() || density != Density;
	Density = density;
	Stiffness.resize(count);
	const size_t massCount = refreshAll ? count : RebuildVertices.size();
	for (size_t k = 0; k < massCount; ++k)
	{
		const size_t i = refreshAll ? k : RebuildVertices[k];
		particles[i].Mass = Area[i] * density;
		Stiffness[i] = particles[i].Weights.Stiffness;
	}
	// The edge table and rest mesh are now immutable. Chart construction needs
	// the sorted faces, but neither bend ordering nor shortest path propagation.
	auto finish = [&](uint32_t job)
	{
		if (job == 0)
		{
			if (!split) orderFaces();
			BuildTree(parents,oldFaces);
		}
		else if (job == 1)
		{
			hinges = ColorAndPartition(Hinges, blocks, particles, HingeScratch, BendColours, RebuildVertices);
			std::stable_sort(Lips.begin(), Lips.end(), [](const LipConstraint& a, const LipConstraint& b)
			{
				return a.Length > b.Length;
			});
		}
		else
			RefreshTethers(!Dormant.empty());
	};
	if (count >= 1024 && JobSystem::IsRunning() && JobSystem::ParallelAllowed() && JobSystem::WorkerCount())
		RunBlocks(3, finish);
	else
		for (uint32_t job = 0; job < 3; ++job) finish(job);
	Blocks.clear();
	if (blocks)
		for (uint32_t i = 0; i <= blocks; ++i)
			Blocks.push_back({faces[i], faces[i + 1], hinges[i], hinges[i + 1]});
	RefreshStiffness();
	++Mesh.TopologyRevision;
}

void State::RefreshAdjacency(size_t firstEdge)
{
	const auto count = Mesh.Particles.size();
	auto& rows = NeighbourRows;
	// PatchLoose only appends complete connected components omitted by
	// the preceding compaction. Verify their old rows were empty and no
	// new edge points into a retained row before taking the short path.
	bool append = firstEdge && Neighbours.size() == firstEdge * 2 &&
		rows.size() <= count && !RebuildVertices.empty();
	if (append)
	{
		rows.resize(count);
		for (uint32_t v : RebuildVertices)
		{
			if (rows[v].Begin != rows[v].End) { append = false; break; }
			rows[v] = {Invalid, 0};
		}
		for (size_t i = firstEdge; append && i < Edges.size(); ++i)
		{
			const auto& e = Edges[i];
			append = rows[e.A].Begin == Invalid && rows[e.B].Begin == Invalid;
		}
	}
	if (!append)
	{
		rows.assign(count, {});
		firstEdge = 0;
		Bridges.clear();
	}
	for (size_t i = firstEdge; i < Edges.size(); ++i)
	{
		++rows[Edges[i].A].End;
		++rows[Edges[i].B].End;
	}
	uint32_t next = static_cast<uint32_t>(firstEdge * 2);
	auto reserve = [&](NeighbourRange& row)
	{
		const auto degree = row.End;
		row.Begin = row.End = next;
		next += degree;
	};
	if (append)
		for (uint32_t v : RebuildVertices) reserve(rows[v]);
	else
		for (auto& row : rows) reserve(row);

	Neighbours.resize(next);
	NeighbourEdges.resize(next);
	for (uint32_t i = static_cast<uint32_t>(firstEdge); i < Edges.size(); ++i)
	{
		const auto& e = Edges[i];
		const auto a = rows[e.A].End++, b = rows[e.B].End++;
		NeighbourEdges[a] = NeighbourEdges[b] = i;
		Neighbours[a] = {e.RestLength, e.B};
		Neighbours[b] = {e.RestLength, e.A};
	}

	// The endpoints of a two-edge chain cannot be farther apart than
	// the sum of its rest lengths. New islands have no common vertices
	// with the existing bridges. Keep the order within each island.
	auto bridge = [&](uint32_t i)
	{
		const auto row = rows[i];
		for (uint32_t j = row.Begin; j < row.End; ++j)
		{
			const auto [ab, a] = Neighbours[j];
			if (Area[a] <= 4.0f * Area[i]) continue;
			for (uint32_t k = j + 1; k < row.End; ++k)
			{
				const auto [bc, c] = Neighbours[k];
				if (Area[c] <= 4.0f * Area[i] || EdgeSlot(a, c) != Invalid) continue;
				Bridges.push_back({a, c, ab + bc, 0.5f, 0.0f});
			}
		}
	};
	if (append)
	{
		for (uint32_t v : RebuildVertices)
			if (v >= OriginalCount) bridge(v);
	}
	else
		for (uint32_t i = OriginalCount; i < count; ++i) bridge(i);
}

void State::RefreshTethers(bool useWarmSurfaces)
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
	auto& heap = TetherQueue;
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
	const size_t live = useWarmSurfaces ? RebuildVertices.size() : count;
	auto materialId = [&](size_t k) { return useWarmSurfaces ? RebuildVertices[k] : uint32_t(k); };
	for (size_t k = 0; k < live; ++k)
	{
		const auto i = materialId(k);
		if ((i>=Mesh.Resting.size() || Mesh.Resting[i]!=2) &&
			(particles[i].Weights.Pin >= 1.0f || particles[i].Weights.MaxDistance <= 0.0f))
		{
			Tethers[i] = {0.0f, i};
			enqueue(0.0f, i);
		}
	}
	RefreshAdjacency();
	{
		const auto& graph=Neighbours;
		while (queued)
		{
			std::pop_heap(heap.data(), heap.data() + queued, std::greater<Path>{});
			const auto [length, vertex] = heap[--queued];
			if (length > Tethers[vertex].Length) continue;
			for (uint32_t j = NeighbourRows[vertex].Begin; j < NeighbourRows[vertex].End; ++j)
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
		auto& exposed = ExposureScratch;
		exposed.clear();
		// Dormant islands have no path to a pin. A cut or an impact that
		// restores one appends its hems with its elastic constraints.
		for (const auto& hem : ActiveHems)
		{
			const auto a = hem.x, b = hem.y;
			if (Tethers[a].Anchor == Invalid) continue;
			if (exposed.empty()) exposed.resize(count, 0.f);
			exposed[a] += glm::distance(particles[a].Rest, particles[b].Rest);
		}
		if (!exposed.empty())
		{
			LipExposure.resize(count, 0.f);
			auto& panel = MaterialVisit;
			// The graph contains only active edges. Cold components cannot
			// have a pinned path, and have contributed no exposed length.
			for (size_t k = 0; k < live; ++k)
			{
				const auto seed = materialId(k);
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
					for (auto k = NeighbourRows[v].Begin; k < NeighbourRows[v].End; ++k)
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
	HasBladeNotches = !Lips.empty() &&
		std::find(Mesh.EdgeDamage.begin(), Mesh.EdgeDamage.end(), uint8_t(1)) != Mesh.EdgeDamage.end();
	if (HasBladeNotches)
	{
		auto& direction = DirectionScratch;
		direction.assign(count,vec3(0));
		for (const auto& hem : ActiveHems)
		{
			const auto a = hem.x, b = hem.y;
			if (Tethers[a].Anchor != Invalid)
			{
				const vec3 d = glm::normalize(particles[b].Rest-particles[a].Rest);
				direction[a] += d;
				direction[b] -= d;
			}
		}
		// Multi-source breadth-first traversal visits only surviving yarns
		// within the six rings. The final scan keeps the projection order
		// identical for overlapping tips, including a slit through a fold.
		auto& ring = NotchRing;
		ring.assign(count, 0);
		auto& front = MaterialVisit;
		front.clear();
		for (size_t k = 0; k < live; ++k)
		{
			const auto i = materialId(k);
			if (Square(direction[i]) > 3.f && Tethers[i].Anchor != Invalid)
			{
				ring[i] = 1;
				front.push_back(i);
			}
		}
		constexpr uint8_t influenceRings = 6;
		for (size_t j = 0; j < front.size(); ++j)
		{
			const auto i = front[j];
			if (ring[i] == influenceRings) break;
			const auto row = NeighbourRows[i];
			for (uint32_t k = row.Begin; k < row.End; ++k)
			{
				const auto next = Neighbours[k].second;
				if (ring[next]) continue;
				ring[next] = uint8_t(ring[i] + 1);
				front.push_back(next);
			}
		}
		if (!front.empty())
			for (uint32_t i = 0; i < Edges.size(); ++i)
				if (ring[Edges[i].A] && ring[Edges[i].B]) NotchEdges.push_back(i);
	}
	// Only a supported path can transmit load to an attached slit tip.
	// Keep the detached pile out of the repeated long-range sweeps.
	LoadedEdges.clear();
	if (!NotchEdges.empty())
		for (uint32_t i=0; i<Edges.size(); ++i)
			if (Tethers[Edges[i].A].Anchor!=Invalid) LoadedEdges.push_back(i);
	LabelIslands(useWarmSurfaces);
}

void State::LabelIslands(bool useWarmSurfaces)
{
	const auto& particles = Mesh.Particles;
	const size_t count = particles.size();
	const size_t live = useWarmSurfaces ? RebuildVertices.size() : count;
	auto materialId = [&](size_t k) { return useWarmSurfaces ? RebuildVertices[k] : uint32_t(k); };
	// A frozen island has no route to a pin, and keeps its original
	// release classification. This avoids streaming the full particle
	// record once more only to recover the material source of a cold id.
	if (useWarmSurfaces) Released.resize(count);
	else Released.assign(count, 0);
	auto& previous = OldIslands;
	previous.swap(LooseIsland);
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
	for (size_t k = 0; k < live; ++k)
	{
		const auto i = materialId(k);
		Released[i] = Tethers[i].Anchor == Invalid && AttachedAtRest[particles[i].Sources.x];
	}
	// Label only newly unsupported components. A collision on one scrap
	// must not change the response of the hanging cloth or another scrap.
	LooseIsland.assign(count, Invalid);
	auto& pending = MaterialVisit;
	pending.clear();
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
			for (auto j = NeighbourRows[i].Begin; j < NeighbourRows[i].End; ++j)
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

void State::RefreshStiffness(uint32_t firstFace, size_t firstBend)
{
	for (uint32_t i = firstFace; i < DynamicFaces; ++i)
	{
		auto& f = Faces[i];
		const float sum = Stiffness[f.V.x] + Stiffness[f.V.y] + Stiffness[f.V.z];
		f.InverseStiffness = sum > Epsilon ? 3.0f / sum : 0.0f;
	}
	for (size_t i = firstBend; i < Hinges.size(); ++i)
	{
		auto& b = Hinges[i];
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
	struct Changes
	{
		bool Support = false, Stiffness = false, Targets = false;
		std::vector<uint32_t> Stimulated;
		std::vector<uint32_t> Displaced;
	};
	std::array<Changes,MaxMaterialJobs> changes {};
	const float sensitivity = std::clamp(Mesh.Performance.WakeSensitivity,.1f,5.f);
	auto stimulated = [&](uint32_t v)
	{
		const auto& p = Mesh.Particles[v];
		return v==Grab || p.Weights.Pin>0.f || Square(p.Velocity)>1.e-8f ||
			(Step->Material.AirDrag>0.f && Square(p.Wind-Pieces[LooseIsland[v]].Wind)*sensitivity*sensitivity>.36f);
	};
	// Snapshot live paint values alongside the mass update. The membrane and
	// edge passes no longer walk the entire particle record for every corner.
	if (Step->Tearing) Strength.resize(Nodes.size());
	const auto frozen = HasRest ? FrozenPrefix : 0;
	FrozenPrefix = 0;
	if (SceneStaged && HasRest) FrozenInputs.resize(Nodes.size());
	else FrozenInputs.clear();
	MaterialRanges(Nodes.size(),4096,[&](size_t begin, size_t end, uint32_t job)
	{
		Changes local;
		for (size_t i=begin; i<end; ++i)
		{
			if (i < frozen && FrozenInputs[i] && Mesh.Resting[i] == 1) continue;
			if (!FrozenInputs.empty()) FrozenInputs[i] = 0;
			auto& p = Mesh.Particles[i];
			if (Step->Tearing) Strength[i] = p.Weights.Strength;
			local.Stiffness |= Stiffness[i] != p.Weights.Stiffness;
			Stiffness[i] = p.Weights.Stiffness;
			p.Previous = p.Position;
			p.Mass = Area[i] * Density;
			const bool pinned = Mesh.Resting[i]!=2 && (p.Weights.Pin >= 1.0f || p.Weights.MaxDistance <= 0.0f);
			// Attaching a new pin starts a sweep at the actual surface.
			if (pinned && Tethers[i].Anchor!=i) p.PreviousTarget=p.Position;
			local.Support |= pinned != (Tethers[i].Anchor == i);
			if (!local.Targets) local.Targets = std::memcmp(&p.PreviousTarget, &p.Target, sizeof(vec3)) != 0;
			const float radius = std::max(0.0f, p.Weights.Thickness * Step->Material.Thickness);
			// An edited thickness or pose invalidates the actual supporting
			// contact even on a small sheet with no cached BVH. Remember the
			// old geometry before replacing it. Wake whole pieces after all
			// workers have finished writing their particle ranges.
			if (Mesh.Resting[i] == 1)
			{
				if (Nodes[i].X != p.Position || Nodes[i].Radius != radius)
					local.Displaced.push_back(static_cast<uint32_t>(i));
				else if (stimulated(static_cast<uint32_t>(i)))
					local.Stimulated.push_back(static_cast<uint32_t>(i));
				else if (!FrozenInputs.empty())
				{
					// Relative to the sample just tested, bound the entire
					// oscillation, including multiple overlapping wind sources.
					// Keep uncertain witnesses on the ordinary per-tick path.
					FrozenInputs[i] = WindSwing.empty() || Step->Material.AirDrag <= 0.f ||
						(glm::length(p.Wind-Pieces[LooseIsland[i]].Wind) + WindSwing[i])*sensitivity < .59f;
				}
			}
			Nodes[i] = {p.Position, (pinned || Mesh.Resting[i]) ? 0.0f : 1.0f / std::max(p.Mass, 1.0e-12f), p.Position, radius};
		}
		changes[job] = std::move(local);
	});
	// Snapshot before processing wakes. In particular a newly settled
	// piece must go through one mass pass to synchronize its start pose.
	if (SceneStaged && HasRest)
	{
		SampledSensitivity = Mesh.Performance.WakeSensitivity;
		SampledDrag = Step->Material.AirDrag > 0.f;
		SampledTearing = Step->Tearing;
	}
	SceneStaged = false;
	TargetsChanged = false;
	bool changedSupport = false, changedStiffness = false;
	for (const auto& change : changes)
	{
		changedSupport |= change.Support;
		TargetsChanged |= change.Targets;
		changedStiffness |= change.Stiffness;
		if (!change.Displaced.empty())
		{
			CachedBounds = ReceiverBounds = false;
			RefitPatch.clear();
			for (const uint32_t v : change.Displaced)
				if (Mesh.Resting[v] == 1) WakeVertex(v);
		}
	}
	if (changedSupport)
	{
		for (uint32_t i=0; i<Dormant.size(); ++i)
			if (Dormant[i] && (Mesh.Particles[i].Weights.Pin>=1.f || Mesh.Particles[i].Weights.MaxDistance<=0.f))
				WakeVertex(i);
		if (RestoreGraph) RestoreAwake();
		else RefreshTethers();
		// A pin edit can renumber components or change their membership.
		// Re-evaluate against the new support instead of reusing old ids.
		for (uint32_t v=0; v<Nodes.size(); ++v)
		{
			const auto& p = Mesh.Particles[v];
			Nodes[v].InvMass = Mesh.Resting[v] || p.Weights.Pin>=1.f || p.Weights.MaxDistance<=0.f
				? 0.f : 1.f/std::max(p.Mass,1.e-12f);
			if (Mesh.Resting[v]==1 && stimulated(v)) WakeVertex(v);
		}
	}
	else
	{
		// Wake in material order only after workers have finished the mass
		// snapshot. There is no need to gather every cold particle twice.
		for (const auto& change : changes)
			for (uint32_t v : change.Stimulated)
				if (Mesh.Resting[v]==1) WakeVertex(v);
	}
	if (changedStiffness) RefreshStiffness();
	PreparePieces();
	// Pin edits have already refreshed the tether graph. A wind gust,
	// impact or loss of support only changes the mass of detached islands.
	// A previously built grip cannot reach another disconnected island.
	// Keep its kernel and the loaded graph while restoring those islands
	// locally. A new grip or a changed radius still builds its own stencil.
	const bool retainedGrip = LoadedHeap() && !GripDirty && !GripPoints.empty();
	if (RestoreGraph && !Dormant.empty() && (Grab==Invalid || retainedGrip) &&
		Mesh.Performance.FragmentSleep && Mesh.Performance.AutoPerformance)
		RestoreImpactedPieces();
	else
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
	const bool recordTravel = Grab == Invalid && LoadedHeap() && !HasDynamicLoad && Step->SelfCollision;
	if (recordTravel) FreeTravel.resize(Nodes.size());
	else FreeTravel.clear();
	if (aerodynamics)
	{
		// Dormant islands never contribute a face force or integrate here.
		// A wake invalidates the moving list before the next prediction.
		if ((CachedBounds || MovingListReady) && MovingVertices.size()<Forces.size()/4)
			for (uint32_t i : MovingVertices) Forces[i] = vec3(0);
		else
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
			if (recordTravel) FreeTravel[i] = n.X - n.Start;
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
		if (recordTravel) FreeTravel[i] = velocity * h;
	});
	ProjectGrip(h, fraction, true);
	// A slack grip's trial position is not a tensile impulse. Always measure
	// the actual solved strain at the end of each substep in Integrate.
	if (CanTear() && Grab != Invalid && GripTaut) Measure(false);
}

WLD_CLOTH_PROJECTION_INLINE void ProjectStrain(Node& a, Node& b, Node& c, const vec3& gb, const vec3& gc,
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

WLD_CLOTH_PROJECTION_INLINE vec3 Derivative(const Node& a, const Node& b, const Node& c, const vec2& chart)
{
	return (b.X - a.X) * chart.x + (c.X - a.X) * chart.y;
}

WLD_CLOTH_PROJECTION_INLINE void Stretch(Node& a, Node& b, Node& c, const vec2& chart, float scale, float alpha, float& lambda, float yield)
{
	const vec3 derivative = Derivative(a, b, c, chart);
	const float length = glm::length(derivative);
	if (length <= 1e-10f)
		return;
	const vec3 n = derivative / length;
	ProjectStrain(a, b, c, n * chart.x, n * chart.y, std::min(length - scale, yield), alpha, lambda);
}

// Exact two-node reduction of the XPBD chart derivative k * (b - a).
WLD_CLOTH_PROJECTION_INLINE void StretchEdge(Node& a, Node& b, float k, float scale, float alpha, float& lambda, float yield)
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

// Simultaneously conserve momentum and torque even for very unequal masses.
// The returned displacement is in metres, like the contact residual.
WLD_CLOTH_PROJECTION_INLINE float State::LimitStretch(const Edge& e, float limit, float relaxation, float compliance)
{
	auto& a = Nodes[e.A];
	auto& b = Nodes[e.B];
	const vec3 d = b.X - a.X;
	const float length2 = Square(d), reach = limit * e.RestLength;
	if (length2 <= reach * reach) return 0.f;
	const float w = a.InvMass + b.InvMass, stiffness = Stiffness[e.A] + Stiffness[e.B];
	if (w <= 0.f || stiffness <= Epsilon) return 0.f;
	const float length = std::sqrt(length2);
	// A large hand displacement can overshoot the entire length of
	// a tiny edge. Bound only the over-relaxation, so a correction
	// cannot reverse that edge and send it back through the pile.
	const float extension = length - reach;
	const float correction = Grab==Invalid ? relaxation*extension :
		std::min(relaxation*extension,extension+std::min(.1f*reach,.5f*Thickness));
	const float delta = correction / (w + compliance / stiffness);
	const vec3 impulse = d * (delta / length);
	a.X += a.InvMass * impulse;
	b.X -= b.InvMass * impulse;
	return delta*w;
}

#undef WLD_CLOTH_PROJECTION_INLINE

void State::ProjectBlock(float h, bool first, const Block& block)
{
	const auto& mat = Step->Material;
	const bool tearable = CanTear();
	const float invH2 = 1.0f / (h * h);
	const float warp = std::max(0.0f, mat.WarpCompliance);
	const float weft = std::max(0.0f, mat.WeftCompliance);
	const float shear = std::max(0.0f, mat.ShearCompliance);
	const float flex = std::max(0.0f, mat.BendCompliance) * invH2;
	const float tearStrain = mat.TearStrain;
	// No topology edits or weight writes occur during a projection wave.
	const auto* strengthMap = Strength.data();
	const auto* resting = HasRest ? Mesh.Resting.data() : nullptr;
	const auto* passive = !first && !Passive.empty() ? Passive.data() : nullptr;
	auto* nodes = Nodes.data();
	auto* faces = Faces.data();
	auto* hinges = Hinges.data();
	for (uint32_t i = block.FaceBegin; i < block.FaceEnd; ++i)
	{
		auto& f = faces[i];
		if ((resting && resting[f.V.x]) || (passive && passive[f.V.x]) || f.InverseStiffness == 0.0f)
			continue;
		auto& a = nodes[f.V.x];
		auto& b = nodes[f.V.y];
		auto& c = nodes[f.V.z];
		if (first) f.Lambda = vec3(0);
		const float alpha = invH2 * f.InverseStiffness;
		// Topology updates commit after the complete coupled step. Beyond
		// tensile failure, cap the elastic correction at the failure strain
		// until the crack opens. Measure still sees the full extension.
		float yield = std::numeric_limits<float>::max();
		if (tearable)
		{
			const float strength = strengthMap[f.V.x] + strengthMap[f.V.y] + strengthMap[f.V.z];
			yield = f.Scale * std::max(0.0f, tearStrain * strength / 3.0f);
		}
		if (f.U.y == 0.0f && f.Vt.x == 0.0f && f.U.x > 0.0f && f.Vt.y > 0.0f)
		{
			StretchEdge(a, b, f.U.x, f.Scale, warp * alpha, f.Lambda.x, yield);
			StretchEdge(a, c, f.Vt.y, f.Scale, weft * alpha, f.Lambda.y, yield);
			const vec3 ab = b.X - a.X, ac = c.X - a.X;
			const float factor = f.U.x * f.Vt.y / f.Scale;
			ProjectStrain(a, b, c, ac * factor, ab * factor, std::clamp(glm::dot(ab, ac) * factor - f.Scale * f.Cosine, -yield, yield),
				shear * alpha, f.Lambda.z);
			continue;
		}
		Stretch(a, b, c, f.U, f.Scale, warp * alpha, f.Lambda.x, yield);
		Stretch(a, b, c, f.Vt, f.Scale, weft * alpha, f.Lambda.y, yield);
		const vec3 u = Derivative(a, b, c, f.U), v = Derivative(a, b, c, f.Vt);
		const float inv = 1.0f / f.Scale;
		ProjectStrain(a, b, c, (f.U.x * v + f.Vt.x * u) * inv, (f.U.y * v + f.Vt.y * u) * inv,
			std::clamp(glm::dot(u, v) * inv - f.Scale * f.Cosine, -yield, yield), shear * alpha, f.Lambda.z);
	}
	for (uint32_t i = block.BendBegin; i < block.BendEnd; ++i)
	{
		auto& bend = hinges[i];
		if ((resting && resting[bend.V.x]) || (passive && passive[bend.V.x])) continue;
		if (first)
			bend.Lambda = 0.0f;
		if (bend.InverseStiffness == 0.0f) continue;
		auto& a = nodes[bend.V.x];
		auto& b = nodes[bend.V.y];
		auto& c = nodes[bend.V.z];
		auto& d = nodes[bend.V.w];
		const vec3 e = b.X - a.X, ac = c.X - a.X, ad = d.X - a.X;
		const vec3 n0 = glm::cross(e, ac), n1 = glm::cross(ad, e);
		const float l2 = Square(e), a2 = Square(n0), b2 = Square(n1);
		if (l2 < 1e-16f || a2 < 1e-20f || b2 < 1e-20f)
			continue;
		const float length = std::sqrt(l2);
		float delta = Dihedral(e / length, n0, n1) - bend.Angle;
		// The two faces cannot rotate through one another. Wrapping the
		// error at pi would drive a closed fold further into contact when
		// its preferred angle is on the other side of zero.
		if (std::abs(delta) < 1e-7f && bend.Lambda == 0.0f)
			continue;
		// Analytic signed-angle derivatives. Their sum and net torque are zero.
		const vec3 gc = n0 * (-length / a2), gd = n1 * (-length / b2);
		const vec3 gb = -(glm::dot(ac, e) * gc + glm::dot(ad, e) * gd) / l2;
		const vec3 ga = -gb - gc - gd;
		const float w = a.InvMass * Square(ga) + b.InvMass * Square(gb)
			+ c.InvMass * Square(gc) + d.InvMass * Square(gd);
		if (w < 1e-16f)
			continue;
		const float alpha = flex * bend.InverseLength2 * bend.InverseStiffness;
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
	}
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
	// Lifting a detached piece cannot tension the panel left on the rail.
	const bool dense = DistributedDamage() || PullingLoosePiece();
	// When tip neighbourhoods cover the panel, each "local" sweep is
	// already a panel pass. The post-contact strain frontier below still
	// refines the individual short bonds that have residual extension.
	const bool spreadGrip = ExtensiveGrip();
	const int panelSweeps = EditingDamage ? 1 : dense ? 2 : spreadGrip ? 3 : BusyGrip() ? 8 : 12;
	const int localSweeps = dense ? 1 : spreadGrip ? 2 : 3;
	const int finishSweeps = EditingDamage ? 2 : dense ? 4 : spreadGrip ? 10 : BusyGrip() ? 24 : 48;
	const float fabricLimit = Grab != Invalid && !breakable ? 1.002f : LipLimit();
	const float relaxation = Grab == Invalid ? 1.f : 1.72f;
	auto refine = [&](int sweeps)
	{
		for (int k = 0; k < sweeps; ++k)
		{
			float residual = 0.f;
			for (auto i : NotchEdges)
				residual = std::max(residual, LimitStretch(Edges[i],fabricLimit,relaxation,compliance));
			const bool relaxed = Mesh.Performance.Pressure>.65f && k>=6;
			if (residual < (dense ? .025f : relaxed ? .05f : .001f) * Thickness) break;
		}
	};
	for (int pass = 0; pass < panelSweeps; ++pass)
	{
		float residual = 0.f;
		for (auto id : LoadedEdges)
			residual = std::max(residual, LimitStretch(Edges[id],fabricLimit,relaxation,compliance));
		if (residual < (dense ? .06f : .01f) * Thickness) break;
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
void State::BoundCutStrain(bool beforeContact)
{
	const float limit = LipLimit() + .025f;
	const bool record = CanTear();
	const bool dense = DistributedDamage() || PullingLoosePiece();
	const float tolerance = std::max(1.e-6f, (EditingDamage ? .12f : dense ? .06f : .005f) * Thickness);
	const bool held = BusyGrip();
	const uint8_t refineAfter = held ? 6 : EditingDamage ? 2 : 10;
	const float relativeLimit = held ? .045f : EditingDamage ? .06f : .021f;
	const float absoluteLimit = (held ? .8f : EditingDamage ? .75f : .18f) * Thickness;
	auto& current = StrainFront[0];
	auto& next = StrainFront[1];
	current.clear();
	StrainQueued.assign(Nodes.size(), 0);
	constexpr uint8_t coarsePasses = 8;
	auto project = [&](const Edge& e, std::vector<uint32_t>& work, uint8_t generation)
	{
		const float shift = LimitStretch(e,limit,1.55f,0.f);
		if (shift<=tolerance || (generation>=coarsePasses && dense &&
			shift<.25f*std::min(Thickness,e.RestLength))) return shift;
		// Tighten locally instead of capping the whole solve. A nearly
		// converged long edge may leave the queue, but a tiny load-bearing
		// yarn still gets the full iteration range at the same displacement.
		if (generation>=refineAfter && Mesh.Performance.Pressure>.65f &&
			shift<std::min(relativeLimit*e.RestLength,absoluteLimit)) return shift;
		for (uint32_t i : {e.A, e.B})
			if (Nodes[i].InvMass && StrainQueued[i] != generation)
			{
				StrainQueued[i] = generation;
				work.push_back(i);
			}
		return shift;
	};
	auto correct = [&](const Edge& e, std::vector<uint32_t>& work, uint8_t generation)
	{
		const float shift = project(e,work,generation);
		if (Grab==Invalid || generation>coarsePasses || shift<=0.f || shift<.15f*Thickness) return;

		// Cutting through a corner can put one or two tiny dual areas
		// between two massive panels. Pairwise projections then move the
		// light corner back and forth, transmitting almost no tension.
		// The triangle inequality bounds the chord by the sum of the
		// intact edge lengths. Transfer tension along that chord only
		// while taut. It has no stored rest pose or fracture history.
		const auto light = Area[e.A]<Area[e.B] ? e.A : e.B;
		const auto load = light==e.A ? e.B : e.A;
		if (Area[load]<2.f*Area[light]) return;
		auto span = [&](uint32_t end, float length)
		{
			if (Square(Nodes[end].X-Nodes[load].X)>limit*limit*length*length)
				project(Edge{load,end,length,0.f,Invalid},work,generation);
		};
		for (auto j=NeighbourRows[light].Begin; j<NeighbourRows[light].End; ++j)
		{
			const auto [distance,mid] = Neighbours[j];
			if (mid==load || Stiffness[light]+Stiffness[mid]<=Epsilon) continue;
			if (Area[mid]>2.f*Area[light])
				span(mid,e.RestLength+distance);
			else if (Area[load]>2.f*Area[mid])
				for (auto k=NeighbourRows[mid].Begin; k<NeighbourRows[mid].End; ++k)
				{
					const auto [tail,end] = Neighbours[k];
					if (end==load || end==light || Stiffness[mid]+Stiffness[end]<=Epsilon ||
						Area[end]<2.f*std::max(Area[mid],Area[light])) continue;
					span(end,e.RestLength+distance+tail);
				}
		}
	};
	for (auto& e : Edges)
	{
		// Before a swept edit we have already tested every edge, including
		// tear peaks. After contact, unchanged endpoints have the same strain.
		// Corrections still propagate across the whole connected neighbourhood.
		if (!beforeContact && EditingDamage && !SweepEnd.empty() &&
			Nodes[e.A].X == SweepEnd[e.A] && Nodes[e.B].X == SweepEnd[e.B]) continue;
		if (Fixed(e.A)) continue;
		const float l2 = Square(Nodes[e.A].X - Nodes[e.B].X);
		if (record) e.PeakLength2 = std::max(e.PeakLength2, l2);
		const float reach = limit * e.RestLength;
		if (l2 > reach * reach) correct(e, current, 1);
	}
	// A long damaged strip and a pile of disconnected triangles can
	// coexist. Only recheck bonds incident on a displaced endpoint.
	// A grip adds a projection before every contact pass. Bound work on
	// its repeatedly revisited frontier while the hand is moving. After
	// release the ordinary suspended-strip convergence limit applies.
	const uint8_t iterations = held ? 32 : dense ? coarsePasses : 96;
	for (uint8_t pass = 2; pass <= iterations && !current.empty(); ++pass)
	{
		next.clear();
		for (uint32_t i : current)
			for (auto j = NeighbourRows[i].Begin; j < NeighbourRows[i].End; ++j)
				correct(Edges[NeighbourEdges[j]], next, pass);
		current.swap(next);
	}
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
