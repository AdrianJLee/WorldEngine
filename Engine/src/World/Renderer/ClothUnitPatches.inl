// Included inside World::ClothDeformer. A patch is a connected component
// of the material graph. Cache only topology, so even a moving or newly
// awakened patch still gets its live controls in this frame.
struct UnitInput
{
	uint32_t ControlCount;
	const std::vector<uint32_t>& Indices;
	const std::vector<uint8_t>& EdgeDamage;
};

static UnitInput UnitView(const ClothFrame& frame, Scratch& scratch, bool retired)
{
	const uint32_t count = uint32_t(frame.Positions.size());
	if (!retired) return {count,frame.Indices,frame.EdgeDamage};
	// Keep full material IDs. Copy every visible run and its half-edge
	// flags together. Only permanently retired islands leave the mesh.
	auto& visible = scratch.VisibleIndices;
	auto& flags = scratch.VisibleDamage;
	visible.clear();
	flags.clear();
	ReserveForCuts(visible,frame.Indices.size());
	ReserveForCuts(flags,frame.EdgeDamage.size());
	size_t begin = 0;
	const auto copy = [&](size_t end) {
		if (end==begin) return;
		visible.insert(visible.end(),frame.Indices.data()+begin,frame.Indices.data()+end);
		flags.insert(flags.end(),frame.EdgeDamage.data()+begin,frame.EdgeDamage.data()+end);
	};
	for (size_t i = 0; i < frame.Indices.size(); i += 3)
		if (frame.Resting[frame.Indices[i]]==2) { copy(i); begin=i+3; }
	copy(frame.Indices.size());
	return {count,visible,flags};
}

static glm::uvec4 UnitFace(const UnitInput& frame, size_t i)
{
	const auto& v = frame.Indices;
	const auto& d = frame.EdgeDamage;
	return {v[i], v[i+1], v[i+2], uint32_t(d[i]) | (uint32_t(d[i+1]) << 8) | (uint32_t(d[i+2]) << 16)};
}

static void CapturePatches(const UnitInput& frame, const Topology& mesh, Scratch& scratch, UnitPatches& cache)
{
	const uint32_t count = frame.ControlCount;
	const auto& indices = frame.Indices;
	auto& owner = cache.Owner;
	// A previously assembled mesh has only its original capture's roots
	// in order. Additional roots can be interleaved with rim samples.
	const uint32_t prefix = mesh.Layout ? uint32_t(owner.size()) : count;
	owner.resize(count);
	for (uint32_t i = 0; i < count; ++i) owner[i] = i;
	const auto root = [&](uint32_t i) {
		while (owner[i] != i)
		{
			owner[i] = owner[owner[i]];
			i = owner[i];
		}
		return i;
	};
	for (size_t i = 0; i < indices.size(); i += 3)
	{
		const auto x = root(indices[i]), y = root(indices[i+1]), z = root(indices[i+2]);
		const uint32_t first = std::min(x, std::min(y,z));
		owner[x] = owner[y] = owner[z] = first;
	}
	// Parents always precede their children. Convert the forest in place
	// to dense patch IDs, including isolated material vertices.
	uint32_t groups = 0;
	for (uint32_t i = 0; i < count; ++i)
		owner[i] = owner[i] == i ? groups++ : owner[owner[i]];

	// Keep each island's original triangles and all its bevel triangles
	// together. Growing the surface can no longer evict old index ranges.
	auto& offsets = cache.Offsets;
	offsets.assign(groups + 1, glm::uvec3(0));
	offsets[0].y = count;
	for (size_t i = 0; i < indices.size(); i += 3) ++offsets[1 + owner[indices[i]]].x;
	for (size_t i = prefix; i < mesh.Samples.size(); ++i)
		if (mesh.Samples[i].w) ++offsets[1 + owner[mesh.Samples[i].x]].y;
	for (size_t i = 0; i < mesh.Indices.size(); i += 3)
		offsets[1 + owner[mesh.Samples[mesh.Indices[i]].x]].z += 3;
	for (size_t i = 1; i < offsets.size(); ++i) offsets[i] += offsets[i-1];
	auto& cursor = cache.Cursor;
	cursor = offsets;
	cache.Faces.resize(offsets.back().x);
	cache.Samples.resize(offsets.back().y);
	cache.Indices.resize(offsets.back().z);
	for (size_t i = 0; i < indices.size(); i += 3)
		cache.Faces[cursor[owner[indices[i]]].x++] = UnitFace(frame, i);
	std::copy_n(mesh.Samples.data(), prefix, cache.Samples.data());
	auto& remap = scratch.Remap;
	remap.resize(mesh.Samples.size());
	for (uint32_t i = 0; i < prefix; ++i) remap[i] = i;
	for (size_t i = prefix; i < mesh.Samples.size(); ++i)
	{
		const auto& s = mesh.Samples[i];
		const uint32_t slot = s.w ? cursor[owner[s.x]].y++ : s.x;
		cache.Samples[slot] = mesh.Samples[i];
		remap[i] = slot;
	}
	for (size_t i = 0; i < mesh.Indices.size(); i += 3)
	{
		const uint32_t g = owner[mesh.Samples[mesh.Indices[i]].x];
		auto& next = cursor[g].z;
		for (size_t k=0; k<3; ++k) cache.Indices[next++] = remap[mesh.Indices[i+k]];
	}
	cache.Thin = scratch.ThinRims;
	cache.Assemblies = 0;
	cache.Resident.assign(groups,1);
	static std::atomic<uint64_t> nextLayout {1};
	cache.Layout = nextLayout.fetch_add(1,std::memory_order_relaxed);
}

static bool MatchPatches(const UnitInput& frame, const Scratch& scratch, UnitPatches& cache)
{
	cache.ReusedFaces = 0;
	const auto& owner = cache.Owner;
	const auto& offsets = cache.Offsets;
	if (owner.empty() || cache.Thin != scratch.ThinRims || owner.size() > frame.ControlCount) return false;
	auto& cursor = cache.Cursor;
	cursor = offsets;
	const auto group = [&](uint32_t id) { return id < owner.size() ? owner[id] : UINT32_MAX; };
	// A split can shift every following face number. Compare the ordered
	// triangles within each old component, not their global offsets.
	// Any cross-component edge invalidates every participant.
	for (size_t i = 0; i < frame.Indices.size(); i += 3)
	{
		const auto face = UnitFace(frame, i);
		const uint32_t a = group(face.x), b = group(face.y), c = group(face.z);
		if (a != b || a != c)
		{
			if (a != UINT32_MAX) cursor[a].x = UINT32_MAX;
			if (b != UINT32_MAX) cursor[b].x = UINT32_MAX;
			if (c != UINT32_MAX) cursor[c].x = UINT32_MAX;
		}
		else if (a != UINT32_MAX)
		{
			auto& next = cursor[a].x;
			if (next < offsets[a+1].x && cache.Faces[next] == face) ++next;
			else next = UINT32_MAX;
		}
	}
	for (size_t g = 0; g + 1 < offsets.size(); ++g)
		if (cursor[g].x == offsets[g+1].x) cache.ReusedFaces += offsets[g+1].x - offsets[g].x;
	if (cache.ReusedFaces * 6 < frame.Indices.size())
	{
		cache.ReusedFaces = 0;
		return false;
	}
	cache.Reuse.assign(frame.ControlCount, 0);
	for (size_t i = 0; i < owner.size(); ++i)
		cache.Reuse[i] = cursor[owner[i]].x == offsets[owner[i]+1].x;
	return true;
}

static void KeepSpan(std::vector<glm::uvec2>& spans, uint32_t first, uint32_t end)
{
	if (first==end) return;
	if (!spans.empty() && spans.back().y==first) spans.back().y=end;
	else spans.emplace_back(first,end);
}

static void KeepResidentRoots(UnitPatches& cache, uint32_t prefix)
{
	// The renderer discards spans below 2 KiB. Probe each candidate
	// backwards: a writable root rules out every start through that root.
	// This skips whole windows on a heavily fragmented sheet.
	constexpr uint32_t minimum = 2048u / sizeof(glm::uvec4);
	const auto resident = [&](uint32_t i) { return cache.Resident[cache.Owner[i]]; };
	uint32_t first = 0;
	while (first + minimum <= prefix)
	{
		uint32_t end = first + minimum;
		uint32_t i = end;
		while (i > first && resident(i-1)) --i;
		if (i != first) { first = i; continue; }
		while (end < prefix && resident(end)) ++end;
		KeepSpan(cache.FixedSamples, first, end);
		first = end + 1;
	}
}

// At d=1 no sample evaluates a subdivided edge. Only the shader's material
// control IDs have to stay fixed. Keep the captured control prefix and pack
// new display samples (including new roots) into the free ranges. No holes.
static void AssemblePatches(UnitPatches& cache, Scratch& scratch, Topology& output)
{
	++cache.Assemblies;
	auto& mesh = scratch.Edited;
	auto& sampleSpans = cache.FixedSamples;
	auto& indexSpans = cache.FixedIndices;
	sampleSpans.clear();
	indexSpans.clear();
	const uint32_t prefix = uint32_t(cache.Owner.size());
	uint32_t samples = uint32_t(mesh.Samples.size()), indices = uint32_t(mesh.Indices.size());
	const auto& offsets = cache.Offsets;
	for (size_t g = 0; g + 1 < offsets.size(); ++g)
		if (cache.Cursor[g].x == offsets[g+1].x)
		{
			samples += offsets[g+1].y - offsets[g].y;
			indices += offsets[g+1].z - offsets[g].z;
		}
	// Once a range becomes writable it cannot be trusted in any older
	// in-flight slot, even if an undo later restores the original faces.
	uint32_t movingSamples = samples, movingIndices = indices;
	bool allResident = true;
	for (size_t g = 0; g + 1 < offsets.size(); ++g)
	{
		const auto lo = offsets[g], hi = offsets[g+1];
		if (cache.Cursor[g].x != hi.x || hi.y>samples || hi.z>indices) cache.Resident[g]=0;
		if (!cache.Resident[g]) { allResident = false; continue; }
		movingSamples -= hi.y-lo.y;
		movingIndices -= hi.z-lo.z;
	}
	// A root's two hem neighbours belong to the same captured component.
	// Decide residency only after invalidating displaced rims and indices.
	if (allResident) KeepSpan(sampleSpans,0,prefix);
	else KeepResidentRoots(cache,prefix);
	size_t sample = mesh.Samples.size(), index = mesh.Indices.size();
	mesh.Samples.resize(movingSamples);
	mesh.Indices.resize(movingIndices);
	for (size_t g = 0; g + 1 < offsets.size(); ++g)
	{
		const auto lo = offsets[g], hi = offsets[g+1];
		if (cache.Resident[g])
		{
			KeepSpan(sampleSpans,lo.y,hi.y);
			KeepSpan(indexSpans,lo.z,hi.z);
			continue;
		}
		if (cache.Cursor[g].x != hi.x) continue;
		std::copy_n(cache.Samples.data() + lo.y, hi.y - lo.y, mesh.Samples.data() + sample);
		for (uint32_t i = lo.z; i < hi.z; ++i)
		{
			const uint32_t id = cache.Indices[i];
			mesh.Indices[index++] = id < prefix ? id : uint32_t(sample)+(id-lo.y);
		}
		sample += hi.y - lo.y;
	}

	const bool resident = output.Layout==cache.Layout && output.Detail==1 &&
		(sampleSpans.empty() || output.Samples.size()>=sampleSpans.back().y) &&
		(indexSpans.empty() || output.Indices.size()>=indexSpans.back().y);
	output.Samples.resize(samples);
	output.Indices.resize(indices);
	if (!resident)
	{
		for (auto span : sampleSpans)
			std::copy_n(cache.Samples.data()+span.x,span.y-span.x,output.Samples.data()+span.x);
		for (auto span : indexSpans)
			std::copy_n(cache.Indices.data()+span.x,span.y-span.x,output.Indices.data()+span.x);
	}
	output.Layout = cache.Layout;
	output.Detail = 1;
	auto& remap = scratch.Remap;
	remap.resize(movingSamples);
	uint32_t from = 0, to = 0;
	const auto fillSamples = [&](uint32_t end) {
		std::copy_n(mesh.Samples.data()+from,end-to,output.Samples.data()+to);
		while (to<end) remap[from++]=to++;
	};
	for (auto span : sampleSpans)
	{
		fillSamples(span.x);
		// Fixed roots still occupy their own slots in the edited input.
		// Only the rim part of a span is absent from that input.
		const uint32_t rootsEnd = std::min(prefix,span.y);
		while (to<rootsEnd) remap[from++]=to++;
		to=span.y;
	}
	fillSamples(samples);
	from = to = 0;
	const auto fillIndices = [&](uint32_t end) {
		while (to<end) output.Indices[to++] = remap[mesh.Indices[from++]];
	};
	for (auto span : indexSpans) { fillIndices(span.x); to=span.y; }
	fillIndices(indices);
}
