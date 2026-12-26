// The edited pieces were omitted from the compacted graph and have no
// edges to the rest of the sheet. Only their connected components can
// change. Each cold piece can re-enter the graph once per compaction,
// bounding the unused member ranges by the size of the previous mesh.
void State::LabelDetached(size_t oldCount, size_t firstEdge)
{
	const size_t count = Mesh.Particles.size();
	auto& previous = OldIslands;
	previous.clear();
	for (uint32_t v : RebuildVertices)
		previous.push_back(LooseIsland[v < oldCount ? v : CutSources[v-oldCount]]);

	LooseIsland.resize(count, Invalid);
	Released.resize(count);
	Mesh.Resting.resize(count, 0);
	if (!Mesh.Dust.empty()) Mesh.Dust.resize(count, vec4(0,0,0,1));
	for (uint32_t v : RebuildVertices)
	{
		LooseIsland[v] = Invalid;
		Released[v] = AttachedAtRest[Mesh.Particles[v].Sources.x];
	}

	// The component containing the original first member owns the old
	// slot. New slots and members are emitted in ascending vertex order.
	auto& children = PreviousPieces;
	children.clear();
	std::vector<uint32_t> slots, pending;
	const auto firstNew = uint32_t(Pieces.size());
	uint32_t next = firstNew;
	for (size_t k=0; k<RebuildVertices.size(); ++k)
	{
		const auto start = RebuildVertices[k];
		if (LooseIsland[start] != Invalid) continue;
		const auto parent = previous[k];
		const auto& source = Pieces[parent];
		slots.push_back(start == Members[source.First] ? parent : next++);
		const auto label = uint32_t(children.size());
		LooseIsland[start] = label;
		pending.push_back(start);
		uint32_t size = 0;
		while (!pending.empty())
		{
			const auto v = pending.back();
			pending.pop_back();
			++size;
			for (uint32_t j=NeighbourRows[v].Begin; j<NeighbourRows[v].End; ++j)
			{
				const auto u = Neighbours[j].second;
				if (LooseIsland[u] != Invalid) continue;
				LooseIsland[u] = label;
				pending.push_back(u);
			}
		}
		auto& child = children.emplace_back();
		if (start < oldCount && size == source.Count) child = source;
		else child.InheritBearing(source);
		child.First = uint32_t(Members.size());
		child.Count = size;
		Members.resize(Members.size()+size);
	}
	for (uint32_t v : RebuildVertices)
	{
		const auto label = LooseIsland[v];
		Members[children[label].First++] = v;
		LooseIsland[v] = slots[label];
	}
	Pieces.resize(next);
	for (size_t i=0; i<children.size(); ++i)
	{
		children[i].First -= children[i].Count;
		Pieces[slots[i]] = children[i];
	}
	for (uint32_t i=uint32_t(firstEdge); i<Edges.size(); ++i)
		if (Released[Edges[i].A] && Released[Edges[i].B]) LooseEdges.push_back(i);
	if (next != firstNew)
	{
		const size_t existing = SupportOrder.size();
		SupportOrder.resize(next);
		std::iota(SupportOrder.begin()+existing, SupportOrder.end(), uint32_t(existing));
		std::inplace_merge(SupportOrder.begin(), SupportOrder.begin()+firstNew, SupportOrder.end(),
			[&](uint32_t a, uint32_t b) { return Members[Pieces[a].First] < Members[Pieces[b].First]; });
	}
	Impact.assign(next, 0);
	Supports.resize(next);
	CachedBounds = MovingListReady = false;
	Passive.clear();
	CutSources.clear();
	CountPieces();
}

// A change confined to already detached, dormant panels cannot alter
// the load paths, angles or material coefficients of a hanging sheet.
// Rehydrate the entire affected island, including both sides of the cut.
// The public face order and the material ids used for grabbing stay intact.
bool State::PatchLoose(float density)
{
	const size_t count = Mesh.Particles.size(), oldCount = Nodes.size();
	const auto& index = Mesh.Indices;
	// Large changes are cheaper in the ordinary, parallel compaction.
	// This threshold bounds only the extra serial work, never the stroke.
	if (density != Density || !RestoreGraph || count <= oldCount || count - oldCount > 1024 ||
		DynamicFaces > CompactedFaces + std::max(256u, CompactedFaces/4) ||
		SurfaceToFace.size() != index.size()/3) return false;

	// Paint can change between two edits without a fixed tick in between.
	// Any change of support invalidates the old shortest paths. A dormant
	// component with a soft pin must also leave the compacted graph.
	std::array<bool, MaxMaterialJobs> dirty {};
	MaterialRanges(oldCount, 4096, [&](size_t first, size_t end, uint32_t job)
	{
		for (size_t i = first; i < end; ++i)
		{
			if (i < FrozenInputs.size() && FrozenInputs[i]) continue;
			const auto& w = Mesh.Particles[i].Weights;
			const bool pinned = Mesh.Resting[i] != 2 && (w.Pin >= 1.f || w.MaxDistance <= 0.f);
			if (pinned != (Tethers[i].Anchor == i) || (Dormant[i] == 1 && w.Pin > 0.f))
			{
				dirty[job] = true;
				break;
			}
		}
	});
	if (std::any_of(dirty.begin(), dirty.end(), [](bool flag) { return flag; })) return false;

	RebuildVertices.clear();
	for (uint32_t i = 0; i < oldCount; ++i)
		if (Dormant[i] && !Mesh.Resting[i]) RebuildVertices.push_back(i);
	for (uint32_t i = uint32_t(oldCount); i < count; ++i)
	{
		const auto& w = Mesh.Particles[i].Weights;
		if (w.Pin > 0.f || w.MaxDistance <= 0.f) return false;
		RebuildVertices.push_back(i);
	}
	if (RebuildVertices.size() > 1024) return false;

	const uint32_t firstFace = DynamicFaces, firstBend = uint32_t(Hinges.size());
	const size_t firstEdge = Edges.size(), firstLip = Lips.size();
	WarmSurfaces.clear();
	for (uint32_t i = 0; i < SurfaceToFace.size(); ++i)
	{
		const auto parent = SurfaceToFace[i];
		if (parent >= firstFace && !Mesh.Resting[Faces[parent].V.x]) WarmSurfaces.push_back(i);
	}
	if (WarmSurfaces.empty()) return false;
	if (LooseIsland.size() != oldCount || CutSources.size() != count-oldCount ||
		Members.size()+RebuildVertices.size() >= Invalid || AttachedAtRest.empty()) return false;
	for (uint32_t v : RebuildVertices)
	{
		const auto source = v < oldCount ? v : CutSources[v-oldCount];
		if (source >= oldCount || Dormant[source] != 1 || Mesh.Resting[source] ||
			LooseIsland[source] >= Pieces.size()) return false;
	}

	auto& parents = ParentFaces;
	parents.swap(SurfaceToFace);
	SurfaceToFace.resize(parents.size());
	auto& old = PreviousFaces;
	old.swap(Faces);
	Faces.clear();
	if (Faces.capacity() < parents.size()) Faces.reserve(parents.size()+parents.size()/2);
	Faces.insert(Faces.end(), old.begin(), old.begin()+firstFace);
	Nodes.resize(count);
	Forces.resize(count);
	PinLambda.resize(count);
	Swept.resize(count);
	Stiffness.resize(count);
	Area.resize(count);
	FreeYarn.resize(count, vec2(0));
	Dormant.resize(count);
	Tethers.resize(count, {std::numeric_limits<float>::max(), Invalid});
	if (!LipExposure.empty()) LipExposure.resize(count, 0.f);
	for (auto v : RebuildVertices)
	{
		Dormant[v] = 0;
		Area[v] = 0.f;
		FreeYarn[v] = vec2(0);
		Stiffness[v] = Mesh.Particles[v].Weights.Stiffness;
	}
	const size_t needed = 2 * (firstEdge + 3*WarmSurfaces.size());
	if (needed > EdgeSlots.size())
	{
		size_t slots = EdgeSlots.size();
		while (slots < needed) slots *= 2;
		EdgeSlots.assign(slots, Invalid);
		for (uint32_t i = 0; i < firstEdge; ++i) EdgeSlot(Edges[i].A, Edges[i].B) = i;
	}
	for (auto face : WarmSurfaces)
		for (size_t k = 0; k < 3; ++k) AccumulateHem(3*face+k, FreeYarn);
	for (auto face : WarmSurfaces)
	{
		const auto* t = index.data()+3*face;
		const uvec3 ids {t[0], t[1], t[2]};
		const float area = AddMembrane(ids, &old[parents[face]]);
		for (auto v : {ids.x, ids.y, ids.z}) Area[v] += area/3.f;
		LinkMaterialFace(ids, FreeYarn, {}, {});
	}
	DynamicFaces = uint32_t(Faces.size());
	for (auto v : RebuildVertices) Mesh.Particles[v].Mass = Area[v] * density;

	// Disconnected panels share no solver variables. Retain the original
	// colouring, wave order and ownership of common edges within each
	// panel, without sorting any of the pre-existing rows.
	const auto blocks = Blocks.empty() ? 0u : uint32_t(Blocks.size()-1);
	const auto faces = ColorAndPartition(Faces, blocks, Mesh.Particles, FaceScratch, FaceColours, RebuildVertices, &WarmToFace, firstFace);
	const auto bends = ColorAndPartition(Hinges, blocks, Mesh.Particles, HingeScratch, BendColours, RebuildVertices, nullptr, firstBend);
	if (!Blocks.empty())
	{
		auto append = [&](uint32_t i)
		{
			DetachedBlocks.push_back({faces[i], faces[i+1], bends[i], bends[i+1]});
		};
		for (uint32_t wave = 0; wave < 2; ++wave)
			for (uint32_t i = wave; i < blocks; i += 2)
				if (faces[i] != faces[i+1] || bends[i] != bends[i+1]) append(i);
		append(blocks); // also owns subsequent impact-only wakes
	}
	std::stable_sort(Lips.begin()+firstLip, Lips.end(), [](const LipConstraint& a, const LipConstraint& b) {
		return a.Length > b.Length;
	});
	for (size_t i = 0; i < WarmSurfaces.size(); ++i) SurfaceToFace[WarmSurfaces[i]] = WarmToFace[i];

	// LabelDetached extends the public resting flags. Only the immutable
	// compaction mask may be read by the other worker until the join.
	auto finish = [&](uint32_t job)
	{
		if (!job)
		{
			for (uint32_t i = 0; i < parents.size(); ++i)
			{
				const auto id = parents[i];
				if (id < firstFace) SurfaceToFace[i] = id;
				else if (Dormant[old[id].V.x])
				{
					SurfaceToFace[i] = uint32_t(Faces.size());
					Faces.push_back(old[id]);
				}
			}
			BuildTree(parents, old, firstFace);
		}
		else
		{
			RefreshAdjacency(firstEdge);
			LabelDetached(oldCount, firstEdge);
		}
	};
	if (JobSystem::IsRunning() && JobSystem::ParallelAllowed() && JobSystem::WorkerCount())
		RunBlocks(2, finish);
	else
	{
		finish(0);
		finish(1);
	}
	Contacts.clear();
	RigidContacts.clear();
	RestoreGraph = false;
	GripDirty = true;
	RefreshStiffness(firstFace, firstBend);
	++Mesh.TopologyRevision;
	return true;
}

void State::ProjectTail(float h, bool first)
{
	ProjectBlock(h, first, Blocks.back());
	for (const auto& block : DetachedBlocks) ProjectBlock(h, first, block);
}
