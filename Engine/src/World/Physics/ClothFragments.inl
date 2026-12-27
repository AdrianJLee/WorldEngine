// The public mesh retains its material indices. A sleeping piece is a
// read-only, posed collision surface, not a set of pins on the rest sheet.
void State::Regroup(const std::vector<uint32_t>& old)
{
	// A pin edit may change membership without splitting a triangle.
	CachedBounds = false;
	MovingListReady = false;
	auto& previous = PreviousPieces;
	previous.swap(Pieces);
	Pieces.clear();
	Pieces.resize(Impact.size());
	const size_t n = Mesh.Particles.size();
	Mesh.Resting.assign(n,0);
	if (!Mesh.Dust.empty()) Mesh.Dust.resize(n,vec4(0,0,0,1));
	Passive.clear();
	Members.clear();
	SupportOrder.clear();
	Supports.resize(Pieces.size());
	for (auto id : LooseIsland)
		if (id!=Invalid) ++Pieces[id].Count;
	uint32_t end = 0;
	for (auto& piece : Pieces) piece.First = end += piece.Count;
	Members.resize(end);
	for (size_t i=LooseIsland.size(); i-- > 0;)
		if (LooseIsland[i]!=Invalid) Members[--Pieces[LooseIsland[i]].First] = uint32_t(i);
	for (auto& piece : Pieces)
	{
		const uint32_t v = Members[piece.First];
		const auto source = v<old.size() ? v :
			(v-old.size()<CutSources.size() ? CutSources[v-old.size()] : Invalid);
		if (source>=old.size() || old[source]>=previous.size()) continue;
		const auto& prior = previous[old[source]];
		if (v>=old.size() || prior.Count!=piece.Count)
		{
			piece.InheritBearing(prior);
			continue;
		}
		const auto first = piece.First;
		piece = prior;
		piece.First = first;
		if (piece.Asleep)
			for (uint32_t k=first; k<first+piece.Count; ++k)
				Mesh.Resting[Members[k]] = piece.Retired ? 2 : 1;
	}
	CutSources.clear();
	CountPieces();
}

void State::CountPieces()
{
	// Repartitioning may renumber a bearing even when the counts match.
	SettlingCached = PieceCountsDirty = StableBearings = false;
	CheckedSupports = false;
	RestSkin = 0.f;
	RestBounds = {vec3(std::numeric_limits<float>::max()),vec3(-std::numeric_limits<float>::max())};
	Mesh.ActiveVertices = static_cast<uint32_t>(Mesh.Particles.size());
	Mesh.ActiveFragments = Mesh.SleepingFragments = Mesh.RecycledFragments = 0;
	for (const auto& piece : Pieces)
	{
		if (piece.Asleep)
		{
			Mesh.ActiveVertices -= piece.Count;
			RestBounds = RestBounds.Union(piece.Box);
			RestSkin = std::max(RestSkin,piece.SupportSkin);
		}
		if (piece.Retired) ++Mesh.RecycledFragments;
		else if (piece.Asleep) ++Mesh.SleepingFragments;
		else ++Mesh.ActiveFragments;
	}
	HasRest = Mesh.SleepingFragments || Mesh.RecycledFragments;
}

void State::WakeVertex(uint32_t vertex, bool cut)
{
	if (vertex>=LooseIsland.size() || LooseIsland[vertex]==Invalid) return;
	auto& piece = Pieces[LooseIsland[vertex]];
	if (piece.Retired) return;
	piece.Quiet = piece.Age = 0.f;
	piece.Below = {};
	if (!cut) piece.CutSupport=false;
	if (!piece.Asleep) return;
	piece.CutSupport=cut;
	PendingCutSupport |= cut;
	SeamsCurrent=false;
	piece.Asleep = false;
	PieceCountsDirty = true;
	SettlingCached = StableBearings = false;
	MovingListReady = false;
	// A cut supplies no momentum. For an impact, external velocity or
	// moving support the old resting speed no longer bounds this step.
	// CheckImpacts still limits transmitted work by actual incident motion.
	piece.SupportedSpeed = cut ? 0.f : std::numeric_limits<float>::max();
	// A piece put to sleep *after* we built the moving list is still
	// represented by all its vertices and their paths to the BVH root.
	// Membership is per island (Regroup invalidates both lists), and the
	// primary refit records material indices in ascending order. Reuse that
	// schedule when a fresh impact wakes the same piece. A cold island
	// still needs a complete refit before the next sweep.
	if (CachedBounds && !std::binary_search(MovingVertices.begin(), MovingVertices.end(), vertex))
		CachedBounds = false;
	if (vertex<Dormant.size() && Dormant[vertex])
	{
		RestoreGraph = true;
		RefitPatch.clear();
	}
	for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
	{
		const auto v = Members[k];
		Mesh.Resting[v] = 0;
		if (v < FrozenInputs.size() && FrozenInputs[v])
		{
			// Impact or support loss can wake an island between prediction
			// and integration. Recover the exact phase before using its air.
			if (Step && SampleWind)
				Mesh.Particles[v].Wind = SampleWind(Mesh.Particles[v].Position);
			FrozenInputs[v] = 0;
		}
		if (!Mesh.Dust.empty()) Mesh.Dust[v].w = 1.f;
		if (Step && v<Nodes.size())
		{
			const auto& p=Mesh.Particles[v];
			Nodes[v].InvMass = p.Weights.Pin>=1.f || p.Weights.MaxDistance<=0.f
				? 0.f : 1.f/std::max(p.Mass,1.e-12f);
		}
	}
}

void State::WakeDependents(bool cut)
{
	if (!HasRest || (StableBearings && (!Step || Step->SelfCollision))) return;
	// A blade can split a supporting patch without displacing it. Track
	// motion from the accepted contact, not from the last check, so slow
	// drift cannot carry the bearing out from under the upper fragment.
	bool stationary = true, changed;
	do
	{
		changed = false;
		for (auto& piece : Pieces)
		{
			if (!piece.Asleep || piece.Retired || !piece.Below.Valid()) continue;
			const auto& at = piece.Below;
			const auto v = at.V;
			const bool intact = std::max({v.x,v.y,v.z}) < LooseIsland.size() &&
				LooseIsland[v.x]!=Invalid && LooseIsland[v.x]==LooseIsland[v.y] &&
				LooseIsland[v.x]==LooseIsland[v.z] && (!Step || Step->SelfCollision);
			if (intact && Mesh.Resting[v.x]==1) continue;
			// Even a tolerated moving witness must be tested next tick.
			stationary = false;
			// Splitting a stationary face partitions its area but supplies
			// no impulse to the next layer. Keep the actual material witness
			// until PreparePieces checks it against the new connectivity.
			// A missing corner, a moving support or a real impact still wakes
			// the dependent. Do not propagate a cut as an impact up a stack.
			if (intact && !Mesh.Resting[v.x] && LoadedHeap() && Mesh.Performance.FragmentSleep &&
				(!cut || Pieces[LooseIsland[v.x]].CutSupport))
			{
				const auto& a = Mesh.Particles[v.x];
				const auto& b = Mesh.Particles[v.y];
				const auto& c = Mesh.Particles[v.z];
				const auto free = [](const auto& p) { return p.Weights.Pin==0.f && p.Weights.MaxDistance>0.f; };
				const float skin = Thickness*std::max(.05f,a.Weights.Thickness);
				const bool held = Grab!=Invalid;
				const float tolerance = held ? .5f*skin : .25f*skin;
				// Measure the accepted motion of the actual supporting point.
				// A grip at the far end need not wake the entire pile.
				if (Square(at.Interpolate(a.Position,b.Position,c.Position)-piece.SupportPosition)<=tolerance*tolerance &&
					(held || Square(at.Interpolate(a.Velocity,b.Velocity,c.Velocity))<.01f) &&
					free(a) && free(b) && free(c)) continue;
			}
			WakeVertex(Members[piece.First],cut);
			changed = true;
		}
	} while (changed);
	StableBearings = stationary;
}

void State::RestoreAwake()
{
	if (!RestoreGraph) return;
	// Rehydrate from the live material triangles. No edit took place: retain
	// the public topology revision, stroke continuity and the displayed pose.
	const auto revision = Mesh.TopologyRevision;
	Rebuild(Density,true);
	Mesh.TopologyRevision = revision;
}

// During a contact solve the only edits allowed are mass changes on entire
// detached islands. Their membrane coefficients, area, material fan and
// membership are still valid. Add their own bonds in the serial tail. A
// normal cut or pin edit continues to use the general graph builder.
void State::RestoreImpactedPieces()
{
	RestoreGraph=false;
	CachedBounds=false;
	const auto& index=Mesh.Indices;
	WarmSurfaces.clear();
	for (uint32_t face=0; face<SurfaceToFace.size(); ++face)
	{
		const auto v=index[3*face];
		if (!Dormant[v] || Mesh.Resting[v]) continue;
		WarmSurfaces.push_back(face);
		if (!Mesh.EdgeDamage.empty())
			for (uint32_t k=0; k<3; ++k) AccumulateHem(3*face+k,FreeYarn);
	}
	if (WarmSurfaces.empty()) return;
	const auto firstEdge=Edges.size(), firstLip=Lips.size();
	const size_t required=2*(firstEdge+3*WarmSurfaces.size());
	if (required>EdgeSlots.size())
	{
		size_t slots=EdgeSlots.size();
		while (slots<required) slots*=2;
		EdgeSlots.assign(slots,Invalid);
		for (uint32_t i=0; i<firstEdge; ++i)
			EdgeSlot(Edges[i].A,Edges[i].B)=i;
	}

	// Fill the active prefix without moving the rest of the sleeping
	// surface. Track both permutations so a cold face displaced twice in
	// one batch is still found at its new position.
	if (FaceLocations.empty())
	{
		FaceLocations.resize(Faces.size());
		for (uint32_t i=0; i<SurfaceToFace.size(); ++i) FaceLocations[SurfaceToFace[i]].Surface=i;
		for (uint32_t i=0; i<Tree.size(); ++i)
			if (Tree[i].Right==Invalid) FaceLocations[Tree[i].Left].Leaf=i;
	}
	for (auto surface : WarmSurfaces)
	{
		const auto source=SurfaceToFace[surface];
		const auto destination=DynamicFaces++;
		if (source!=destination)
		{
			std::swap(FaceLocations[destination],FaceLocations[source]);
			for (const uint32_t slot : {source,destination})
			{
				const auto& location=FaceLocations[slot];
				SurfaceToFace[location.Surface]=slot;
				Tree[location.Leaf].Left=slot;
			}
			std::swap(Faces[destination],Faces[source]);
			std::swap(Features[destination],Features[source]);
			std::swap(FaceFans[destination],FaceFans[source]);
			if (!FaceProjections.empty()) std::swap(FaceProjections[destination],FaceProjections[source]);
		}
		const auto* v=index.data()+3*surface;
		Dormant[v[0]]=Dormant[v[1]]=Dormant[v[2]]=0;
		LinkMaterialFace({v[0],v[1],v[2]},FreeYarn,{},{});
	}
	if (!Blocks.empty())
	{
		auto& tail = DetachedBlocks.empty() ? Blocks.back() : DetachedBlocks.back();
		tail.FaceEnd = DynamicFaces;
		tail.BendEnd = uint32_t(Hinges.size());
	}
	for (uint32_t i=uint32_t(firstEdge); i<Edges.size(); ++i)
		if (Released[Edges[i].A] && Released[Edges[i].B]) LooseEdges.push_back(i);
	std::stable_sort(Lips.begin()+firstLip,Lips.end(),[](const LipConstraint& a,const LipConstraint& b) {
		return a.Length>b.Length;
	});
	// No new path to a pin or grip can originate in a detached piece.
	// Preserve all previously observed peak strains and contact history.
	RefreshAdjacency();
	RefreshStiffness();
}

// A support must remain the same shape in the same pose. Do not key this
// by an index into the broad-phase result, whose order is not persistent.
static uint64_t SupportKey(const ClothCollider& s)
{
	uint64_t key = (uint64_t(s.Body)<<8) | (1u+uint32_t(s.Kind));
	auto add = [&](float value)
	{
		uint32_t bits;
		std::memcpy(&bits,&value,sizeof(bits));
		key = (key ^ bits) * 1099511628211ULL;
	};
	for (const vec3& v : {s.A,s.B,s.C,s.HalfExtents})
	{
		add(v.x); add(v.y); add(v.z);
	}
	add(s.Radius);
	add(s.Rotation.x); add(s.Rotation.y); add(s.Rotation.z); add(s.Rotation.w);
	return key ? key : 1;
}

// A swept limb and a folded scrap can have intersecting boxes while
// remaining on opposite sides of a crease. Use the closest point on the
// initial axis only to *choose* a separating direction. Test every corner
// and both endpoints at both times. Linear capsule motion, including a
// changing axis, lies in their convex hull expanded by the radius.
static bool MayTouchRound(const ClothCollider& shape, const Node& a, const Node& b, const Node& c)
{
	const bool capsule = shape.Kind == ClothColliderKind::Capsule;
	const vec3 centre = (a.Start + b.Start + c.Start) / 3.f;
	const vec3 origin = capsule ? glm::mix(shape.OldA,shape.OldB,
		SegmentParameter(centre,shape.OldA,shape.OldB)) : shape.OldA;
	const vec3 weights = ClosestTriangle(origin,a.Start,b.Start,c.Start);
	const vec3 axis = (a.Start-origin)*weights.x + (b.Start-origin)*weights.y + (c.Start-origin)*weights.z;
	const float length2 = Square(axis);
	if (length2 < 1.e-16f) return true;
	auto project = [&](const vec3& point) { return glm::dot(axis,point-origin); };
	float reach = std::max(project(shape.OldA),project(shape.A));
	if (capsule) reach = std::max(reach,std::max(project(shape.OldB),project(shape.B)));
	const float skin = std::max(0.f,shape.Radius) + std::max({a.Radius,b.Radius,c.Radius}) + 2.e-6f;
	return std::min({project(a.Start),project(b.Start),project(c.Start)}) <= reach + skin*std::sqrt(length2);
}

void State::PreparePieces()
{
	if (Pieces.empty()) return;
	const auto& policy = Mesh.Performance;
	const bool enabled = policy.FragmentSleep && policy.AutoPerformance;
	std::fill(Supports.begin(),Supports.end(),0);
	if (policy.Pressure>.15f && enabled) Passive.assign(Nodes.size(),0);
	else Passive.clear();
	WakeBounds.clear();
	// Compare the stationary neighbourhood once for the entire sheet.
	// Adjacent tiles and triangle soups can all touch a single scrap. Only
	// a change to that neighbourhood is an event. A disappearing secondary
	// support must also wake the scrap, even if the primary one remains.
	PreviousSupports.swap(StaticSupports);
	StaticSupports.clear();
	ChangedSolids.clear();
	MovingRounds.clear();
	for (const auto& shape : Step->Colliders)
	{
		const auto bounds = RigidSweep(shape,0.f,1.f).Box;
		const auto key = SupportKey(shape);
		WakeBounds.emplace_back(key,bounds);
		if (shape.InverseMass==0.f && shape.A==shape.OldA && shape.B==shape.OldB &&
			shape.C==shape.OldC && shape.Rotation==shape.OldRotation)
			StaticSupports.emplace_back(key,bounds);
		else if (shape.Kind==ClothColliderKind::Sphere || shape.Kind==ClothColliderKind::Capsule)
			MovingRounds.push_back(uint32_t(WakeBounds.size()-1));
		else
			ChangedSolids.push_back(bounds);
	}
	std::sort(StaticSupports.begin(),StaticSupports.end(),
		[](const auto& a,const auto& b) { return a.first<b.first; });
	if (HasRest)
	{
		auto old = PreviousSupports.begin(), now = StaticSupports.begin();
		while (old!=PreviousSupports.end() || now!=StaticSupports.end())
		{
			if (now==StaticSupports.end() || (old!=PreviousSupports.end() && old->first<now->first))
				ChangedSolids.push_back((old++)->second);
			else if (old==PreviousSupports.end() || now->first<old->first)
				ChangedSolids.push_back((now++)->second);
			else { ++old; ++now; }
		}
	}
	// The support query reads only this island, its member vertices and
	// the common sweep list. Wake in material order after all readers join:
	// a wake invalidates shared bounds and can release dependent pieces.
	// Collect two flags per range to avoid walking an entire resting pile
	// again just to discover that no collider reached it.
	constexpr uint8_t wakeNeeded = 1, checkRound = 2;
	std::array<uint8_t,MaxMaterialJobs> checks {};
	// The last support pass checked every omitted island under this gravity.
	// A capsule can graze the skin without entering the material bounds.
	// Fall back to the full query on any possible hit or change of support.
	const Bounds receivers {RestBounds.Lo-RestSkin,RestBounds.Hi+RestSkin};
	const bool reuse = SettlingCached && CheckedSupports && enabled && CheckedGravity == Step->Gravity &&
		ChangedSolids.empty() && std::none_of(MovingRounds.begin(),MovingRounds.end(),[&](uint32_t index)
		{
			return WakeBounds[index].second.Overlaps(receivers);
		});
	MaterialRanges(reuse ? Settling.size() : Pieces.size(),1024,[&](size_t begin, size_t end, uint32_t job)
	{
		uint8_t pending = 0;
		for (size_t slot=begin; slot<end; ++slot)
		{
			const size_t id = reuse ? Settling[slot] : slot;
			auto& piece = Pieces[id];
			piece.NeedsWake = piece.CheckRounds = false;
			if (piece.Retired) continue;
			if (!piece.Asleep)
			{
				piece.Below = {};
				if (!Passive.empty() && piece.Quiet>0.f && piece.Quiet>.05f*(1.f-policy.Pressure))
					for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
						Passive[Members[k]] = 1;
				continue;
			}
			bool wake = !enabled || Square(Step->Gravity-piece.Gravity)>.0001f;
			const auto base = std::lower_bound(StaticSupports.begin(),StaticSupports.end(),piece.Support,
				[](const auto& item, uint64_t key) { return item.first<key; });
			wake |= base==StaticSupports.end() || base->first!=piece.Support;
			const float skin = piece.SupportSkin;
			// Include the actual contact skin, without adding it to the material
			// diameter used by dust recycling. A new solid can hit the middle
			// of a triangle, even when every corner is outside the collider.
			const Bounds bounds {piece.Box.Lo-skin,piece.Box.Hi+skin};
			for (const auto& box : ChangedSolids)
				if (box.Overlaps(bounds)) { wake=true; break; }
			if (!wake)
				for (uint32_t index : MovingRounds)
					if (WakeBounds[index].second.Overlaps(bounds)) { piece.CheckRounds=true; break; }
			piece.NeedsWake = wake;
			if (wake) pending |= wakeNeeded;
			if (piece.CheckRounds) pending |= checkRound;
		}
		checks[job] = pending;
	});
	// Dormant triangles remain in Faces even after their elastic graph
	// was compacted. Check them once for all candidate pieces, before
	// changing any membership or waking dependents.
	uint8_t pending = 0;
	for (auto flags : checks) pending |= flags;
	if (pending & checkRound)
	{
		for (const auto& face : Faces)
		{
			const auto& v = face.V;
			const auto id = LooseIsland[v.x];
			if (id==Invalid || !Pieces[id].CheckRounds) continue;
			const auto& a = Nodes[v.x];
			const auto& b = Nodes[v.y];
			const auto& c = Nodes[v.z];
			const float skin = std::max({a.Radius,b.Radius,c.Radius}) + 2.e-6f;
			const Bounds box {glm::min(a.Start,glm::min(b.Start,c.Start))-skin,
				glm::max(a.Start,glm::max(b.Start,c.Start))+skin};
			for (uint32_t index : MovingRounds)
			{
				if (!box.Overlaps(WakeBounds[index].second) ||
					!MayTouchRound(Step->Colliders[index],a,b,c)) continue;
				Pieces[id].NeedsWake=true;
				pending |= wakeNeeded;
				Pieces[id].CheckRounds=false;
				break;
			}
		}
	}
	CheckedGravity = Step->Gravity;
	CheckedSupports = enabled && !(pending & wakeNeeded);
	if (pending & wakeNeeded)
		for (auto& piece : Pieces)
			if (piece.NeedsWake) WakeVertex(Members[piece.First]);
	WakeDependents();
	if (PieceCountsDirty) CountPieces();
	// A topology edit invalidates the bounds before the first prediction.
	// The mass pass already knows the complete moving set. Reuse it for
	// wind, support and grip passes before the next spatial refit.
	MovingListReady=HasRest && !CachedBounds && Mesh.ActiveVertices<Nodes.size()/2;
	if (MovingListReady)
	{
		MovingVertices.clear();
		for (uint32_t i=0; i<Nodes.size(); ++i)
			if (!Mesh.Resting[i]) MovingVertices.push_back(i);
	}
}

// A blade partitions matter but does not kick it. Try the old equilibrium
// only after the new islands have had a free elastic prediction. A child
// over a gap must fall. A new impact still sees the exact posed triangles in
// the main sweep and can wake the piece again in this very substep.
bool State::RecheckCutSupports(float h)
{
	const auto& policy = Mesh.Performance;
	if (!PendingCutSupport || !HasRest || WakeBounds.size()!=Sweeps.size() || !policy.FragmentSleep ||
		!policy.AutoPerformance || policy.Pressure<.6f || Square(Step->Gravity)<1.e-8f)
		return false;
	PendingCutSupport=false;
	const vec3 up = -glm::normalize(Step->Gravity);
	const float sensitivity = std::clamp(policy.WakeSensitivity,.1f,5.f);
	const vec3 fall = Step->Gravity*(h*h*std::exp(-std::max(0.f,Step->Material.Damping)*h));
	bool changed = false;
	for (uint32_t i=0; i<Pieces.size(); ++i)
	{
		auto& piece = Pieces[SupportId(i)];
		if (!piece.CutSupport) continue;
		piece.CutSupport=false;
		if (piece.Asleep || !piece.Support || Square(piece.Gravity-Step->Gravity)>.0001f ||
			(Grab!=Invalid && LooseIsland[Grab]==LooseIsland[Members[piece.First]])) continue;
		size_t floor=0;
		while (floor<WakeBounds.size() && WakeBounds[floor].first!=piece.Support) ++floor;
		if (floor==WakeBounds.size()) continue;
		const auto& base=Sweeps[floor];
		const auto& shape=base.Shape;
		if (shape.InverseMass>0.f || shape.A!=shape.OldA || shape.B!=shape.OldB ||
			shape.C!=shape.OldC || shape.Rotation!=shape.OldRotation) continue;

		Bounds box {vec3(1.e30f),vec3(-1.e30f)};
		vec3 centre(0), travel(0);
		float work=0.f, mass=0.f, skin=0.f;
		bool moving=false;
		for (uint32_t j=piece.First; j<piece.First+piece.Count; ++j)
		{
			const auto i=Members[j];
			const auto& n=Nodes[i];
			const auto& p=Mesh.Particles[i];
			const vec3 delta=n.X-n.Start-fall;
			// Test stored energy separately from gravity, a load already
			// balanced by the contact patch. Never cancel a real impulse.
			if (!n.InvMass || p.Weights.Pin>0.f || Square(p.Velocity)>1.e-8f ||
				Square(delta)>9.f*h*h || (Step->Material.AirDrag>0.f &&
				Square(p.Wind-piece.Wind)*sensitivity*sensitivity>.36f))
			{ moving=true; break; }
			skin=std::max(skin,n.Radius);
			mass+=p.Mass;
			work+=p.Mass*Square(delta);
			travel+=p.Mass*delta;
			centre+=p.Mass*n.Start;
			box.Lo=glm::min(box.Lo,n.Start);
			box.Hi=glm::max(box.Hi,n.Start);
		}
		if (moving || mass<=0.f || work>mass*h*h*.36f || Square(travel)>mass*mass*h*h*.0225f) continue;
		const Bounds padded {box.Lo-skin,box.Hi+skin};
		for (const auto& [key,bounds] : WakeBounds)
			if (key!=piece.Support && bounds.Overlaps(padded)) { moving=true; break; }
		if (moving) continue;

		centre/=mass;
		Bounds patch {vec3(1.e30f),vec3(-1.e30f)};
		Bearing support;
		bool grounded=false;
		for (uint32_t j=piece.First; j<piece.First+piece.Count; ++j)
		{
			Node sample=Nodes[Members[j]];
			sample.X=sample.Start;
			RigidContact hit;
			if (base.HitParticle(sample,hit) && glm::dot(hit.Normal,up)>.5f) grounded=true;
			else
			{
				if (!Step->SelfCollision) continue;
				const Bounds point {sample.X-sample.Radius,sample.X+sample.Radius};
				// A piece validated earlier in this pass is also a valid
				// foundation, even before the motion masks have been refitted.
				// Only an actual closest-point contact counts as support.
				auto witness = [&](auto&& visit, uint32_t q) -> uint32_t
				{
					const auto& cell=Tree[q];
					if (!point.Overlaps(cell.Box)) return Invalid;
					if (cell.Right!=Invalid)
					{
						const auto left=visit(visit,cell.Left);
						return left!=Invalid ? left : visit(visit,cell.Right);
					}
					const auto ids=Faces[cell.Left].V;
					if (Mesh.Resting[ids.x]!=1 || Pieces[LooseIsland[ids.x]].Support!=piece.Support) return Invalid;
					const auto& a=Nodes[ids.x];
					const auto& b=Nodes[ids.y];
					const auto& c=Nodes[ids.z];
					const vec3 w=ClosestTriangle(sample.X,a.Start,b.Start,c.Start);
					const vec3 gap=sample.X-(a.Start*w.x+b.Start*w.y+c.Start*w.z);
					const float reach=sample.Radius+a.Radius*w.x+b.Radius*w.y+c.Radius*w.z+2.e-6f;
					const float distance2=Square(gap);
					if (distance2>reach*reach || glm::dot(gap,up)<=.35f*std::sqrt(distance2)) return Invalid;
					support=Bearing::At(ids,w);
					return support.V.x;
				};
				const auto below=witness(witness,0);
				if (below==Invalid) continue;
			}
			const vec3 arm=sample.X-centre;
			const vec3 span=arm-glm::dot(arm,up)*up;
			patch.Lo=glm::min(patch.Lo,span);
			patch.Hi=glm::max(patch.Hi,span);
			// Once a rigid base balances the centre, further witnesses
			// can only expand this interval. The bounds and the kinetic
			// checks above still include the whole piece.
			if (grounded && Square(glm::max(glm::max(patch.Lo,-patch.Hi),vec3(0)))<=4.f*skin*skin)
				break;
		}
		if (!grounded && !support.Valid()) continue;
		// A contact at just the end of a projecting strip cannot support
		// its moment about the newly freed edge.
		if (Square(glm::max(glm::max(patch.Lo,-patch.Hi),vec3(0)))>4.f*skin*skin) continue;
		piece.Asleep=true;
		piece.SupportSkin=skin;
		piece.Box=box;
		piece.SupportedArea=mass/Density;
		piece.Below=grounded ? Bearing{} : support;
		if (!grounded)
		{
			const auto& v=support.V;
			piece.SupportPosition=support.Interpolate(Nodes[v.x].Start,Nodes[v.y].Start,Nodes[v.z].Start);
		}
		piece.Quiet=2.f*h;
		for (uint32_t j=piece.First; j<piece.First+piece.Count; ++j)
		{
			const auto v=Members[j];
			Nodes[v].X=Nodes[v].Start;
			Nodes[v].InvMass=0.f;
			Mesh.Resting[v]=1;
		}
		changed=true;
	}
	if (changed) CountPieces();
	return changed;
}

// Within a pile, a point inside the skin of many neighbouring tessellation
// features used to generate a separate friction constraint for every one.
// Reduce the resting manifold in material vertex space, never across cloth
// layers. Preserve new CCD hits and the held panel. Folds on a garment
// still attached to the body can have as many witnesses as a loose pile.
void State::ReducePile(std::vector<Contact>& rows)
{
	if (rows.size()<512 || LooseIsland.empty() || Mesh.Performance.Pressure<.5f) return;
	const uint32_t held = Grab!=Invalid ? LooseIsland[Grab] : Invalid;
	// Keep all anchored contacts until the number of witnesses exceeds
	// two layers of support per active vertex.
	const bool dense=rows.size()>2ull*Mesh.ActiveVertices;
	PatchRows.resize(Nodes.size());
	KeepRow.assign(rows.size(),0);
	PatchSlots.clear();
	// The support geometry is frozen until CheckImpacts. Compute the
	// load and the normal cone of each mobile corner independently.
	// Invalid preserves a row outright. Each nibble otherwise encodes
	// an unused corner (zero) or one of six signed axes (one to six).
	auto classify = [&](const Contact& c) -> PatchCandidate
	{
		// A lifted scrap may span hundreds of stationary triangles. Merge
		// grazing witnesses on its free surfaces as well. Never reduce the
		// grip against another garment or an anchored panel.
		const bool loosePair=LooseIsland[c.V.x]!=Invalid && (c.Other==this && LooseIsland[c.V.w]!=Invalid);
		if (c.Other!=this || (Grab!=Invalid && (!loosePair || !LoadedHeap()) &&
				(LooseIsland[c.V.x]==held || LooseIsland[c.V.w]==held)) ||
			(!dense && (LooseIsland[c.V.x]==Invalid || LooseIsland[c.V.w]==Invalid)))
			return {Invalid,0.f};
		vec3 start(0), motion(0);
		for (int k=0; k<4; ++k)
		{
			const auto& p = Nodes[c.V[k]];
			start += c.Coefficients[k]*p.Start;
			motion += c.Coefficients[k]*(p.X-p.Start);
		}
		const float gap=c.Gap;
		// New impacts and crossings retain their complete sweep. When the
		// moving witnesses merely enter the skin of a loose pile, retain
		// the most restrictive normal in each cone for every moving corner.
		const float separation = glm::dot(start+motion,c.Normal);
		const bool grazing = (EditingDamage || LoadedHeap()) && loosePair && separation>=.05f*gap;
		if (!grazing && (Square(start)>gap*gap || Square(motion)>gap*gap))
			return {Invalid,0.f};
		const vec3 n = glm::abs(c.Normal);
		const int axis = n.x>n.y ? (n.x>n.z ? 0 : 2) : (n.y>n.z ? 1 : 2);
		uint32_t slots = 0;
		for (int k=0; k<4; ++k)
		{
			const float w = c.Coefficients[k];
			if (!w || Fixed(c.V[k])) continue;
			const uint32_t slot = 2*axis+(w*c.Normal[axis]<0.f);
			slots |= (slot+1) << (4*k);
		}
		return {slots,gap-separation};
	};
	const bool split = rows.size() >= 2048 && JobSystem::IsRunning() && JobSystem::ParallelAllowed() &&
		JobSystem::WorkerCount() != 0;
	if (split)
	{
		PatchCandidates.resize(rows.size());
		MaterialRanges(rows.size(),768,[&](size_t first, size_t end, uint32_t)
		{
			for (size_t i=first; i<end; ++i) PatchCandidates[i] = classify(rows[i]);
		});
	}
	// Merge in the original contact order. Equal loads retain their
	// first witness regardless of the number of workers.
	for (uint32_t i=0; i<rows.size(); ++i)
	{
		const auto& c = rows[i];
		const auto candidate = split ? PatchCandidates[i] : classify(c);
		if (candidate.Slots == Invalid) { KeepRow[i]=1; continue; }
		for (uint32_t k=0, mask=candidate.Slots; mask; ++k, mask>>=4)
		{
			if (!(mask&15u)) continue;
			const uint32_t slot = (mask&15u)-1;
			auto& row = PatchRows[c.V[k]][slot];
			if (row.Index==Invalid) PatchSlots.emplace_back(c.V[k],slot);
			const float score = candidate.Load*std::abs(c.Coefficients[k]);
			if (row.Index==Invalid || score>row.Load) row={i,score};
		}
	}
	for (const auto& [v,slot] : PatchSlots)
	{
		auto& row=PatchRows[v][slot];
		KeepRow[row.Index]=1;
		row.Index=Invalid;
	}
	size_t kept=0;
	for (size_t i=0; i<rows.size(); ++i)
		if (KeepRow[i])
		{
			if (i!=kept) rows[kept]=rows[i];
			++kept;
		}
	rows.resize(kept);
}

// A single moving corner can sweep over many edges of a resting pile.
// Count the fraction of the corner's motion incident on each receiver
// before any receiver changes mass. This affects the wake estimate only.
// All the rows still participate in the normal and friction solve.
void State::MeasureGripContacts(uint32_t held)
{
	GripContacts.resize(Nodes.size());
	const auto& piece=Pieces[held];
	for (uint32_t i=piece.First; i<piece.First+piece.Count; ++i)
		GripContacts[Members[i]]=0.f;
	for (const auto& c : Contacts)
	{
		if (c.Other!=this) continue;
		const bool left=Fixed(c.V.x);
		if (left==Fixed(c.V.w) || LooseIsland[left ? c.V.w : c.V.x]!=held) continue;
		const uint32_t begin=left ? c.Split : 0, end=left ? 4 : c.Split;
		vec3 delta(0);
		for (uint32_t k=begin; k<end; ++k)
		{
			const auto& v=Nodes[c.V[k]];
			delta+=c.Coefficients[k]*(v.X-v.Start);
		}
		const float approach=-glm::dot(delta,c.Normal);
		if (approach<=0.f) continue;
		for (uint32_t k=begin; k<end; ++k)
		{
			const auto& v=Nodes[c.V[k]];
			const float travel=std::max(1.e-6f,glm::length(v.X-v.Start));
			GripContacts[c.V[k]]+=std::abs(c.Coefficients[k])*std::min(1.f,approach/travel);
		}
	}
}

void State::CheckImpacts(float h)
{
	// The same incident corner can reach hundreds of witnesses in a pile.
	// Apply a virtual normal impulse to the incoming motion for the wake
	// test only. Spending that motion independently at every witness used
	// to wake whole layers even though the first contact stopped the hit.
	const bool pile=LoadedHeap();
	const uint32_t held=pile && Grab<LooseIsland.size() && GripDistance.size()==Nodes.size()
		? LooseIsland[Grab] : Invalid;
	if (held!=Invalid)
	{
		MeasureGripContacts(held);
		// Integrate the incident contact weights over the same dual areas
		// as the grab constraint. A tiny chip does not carry the load of a
		// full palm even if it is surrounded by many triangle witnesses.
		float support=0.f;
		for (const auto& point : GripPoints)
			support+=point.Weight*GripContacts[point.Id];
		const float fraction=Unit(GripArea/(GripWidth*GripWidth));
		const float coverage=glm::smoothstep(.25f,1.f,fraction);
		const float bearing=coverage*support*GripWidth/std::max(Thickness,1.e-5f);
		// Let pressure decay over a few substeps as witnesses change,
		// independently of the display rate. Release clears it immediately.
		GripBearing=std::max(GripBearing*std::exp(-h*36.f),bearing);
	}
	else GripBearing=0.f;
	for (const auto& hit : RigidContacts)
	{
		if (Pieces.empty()) break;
		const auto id = LooseIsland[hit.V.x];
		if (id==Invalid || Supports[id]) continue;
		const auto& s = Step->Colliders[hit.Collider];
		if (s.InverseMass==0.f && glm::dot(hit.Normal,Step->Gravity)<-.4f*glm::length(Step->Gravity))
			Supports[id] = SupportKey(s);
	}
	uint32_t blocker = Invalid;
	float strongest = 0.f;
	// Beyond one skin of compression the hand is pushing against a
	// support. Use the surface's clipped motion, including the reaction
	// from the support, rather than driving through the ground.
	const bool pressing = held!=Invalid && Square(GripTravel)>Thickness*Thickness &&
		glm::dot(GripTravel,Step->Gravity)>0.f;
	for (const auto& hit : Contacts)
	{
		auto& b = *hit.Other;
		if (!HasRest && !b.HasRest) continue;
		const bool asleep = Fixed(hit.V.x);
		if (asleep==b.Fixed(hit.V.w)) continue;
		State& base = asleep ? *this : b;
		State& top = asleep ? b : *this;
		const uint32_t bottom = asleep ? hit.V.x : hit.V.w;
		const uint32_t upper = asleep ? hit.V.w : hit.V.x;
		const uint32_t island = top.LooseIsland.empty() ? Invalid : top.LooseIsland[upper];
		// A detached garment striking a neighbouring pile has the same
		// finite momentum as a scrap striking its own sheet. The receiver
		// determines whether it is supported. The source owns the impulse.
		const bool shared = island != Invalid && base.LoadedHeap();
		bool driven = top.Grab != Invalid && (top.Grab==upper ||
			(island != Invalid && top.LooseIsland[top.Grab] == island));
		const bool grippedPatch = held!=Invalid && &top==&base && island==held;
		if (grippedPatch || (driven && shared && &top!=&base && top.GripDistance.size()==top.Nodes.size()))
		{
			// Only the actual palm kernel injects work this sweep. A remote
			// fold transmits its accepted velocity like any other loose piece.
			driven = false;
			for (uint32_t k=asleep ? hit.Split : 0; k<(asleep ? 4u : hit.Split); ++k)
				if (hit.Coefficients[k] && top.GripDistance[hit.V[k]]<top.GripSupport())
				{
					driven=true;
					break;
				}
		}
		const float wake = .45f*h/std::max(.1f,base.Mesh.Performance.WakeSensitivity);
		auto recordSupport = [&]
		{
			if (&top==&base && island!=Invalid &&
				glm::dot(asleep ? -hit.Normal : hit.Normal,Step->Gravity)<-.35f*glm::length(Step->Gravity))
			{
				const auto& v=hit.V;
				const auto w=glm::abs(hit.Coefficients);
				if (asleep)
					top.Pieces[island].Below = Bearing::At({v.x,v.y,v.x},{w.x,hit.Split==2 ? w.y : 0.f,0.f});
				else
					top.Pieces[island].Below = Bearing::At({v.y,v.z,v.w},{hit.Split==1 ? w.y : 0.f,w.z,w.w});
			}
		};
		if (!driven && island!=Invalid && top.Pieces[island].SupportedSpeed*h <= .5f*wake)
		{
			recordSupport();
			continue;
		}
		vec3 motion(0), incident(0);
		const bool hem = island==Invalid && &top==&base && !FreeTravel.empty();
		if (shared && top.WakeCorrection.empty()) top.WakeCorrection.resize(top.Nodes.size(),vec3(0));
		float movingInv=0.f, restingInv=0.f;
		for (int i=0; i<4; ++i)
		{
			const auto& owner=uint32_t(i)<hit.Split ? *this : b;
			const auto& node = owner.Nodes[hit.V[i]];
			const float w=hit.Coefficients[i];
			motion += w*(node.X-node.Start);
			if (owner.Fixed(hit.V[i]))
				restingInv+=w*w/std::max(owner.Mesh.Particles[hit.V[i]].Mass,1.e-12f);
			else
			{
				// Share the finite incident mass between competing contacts
				// towards the rim. At the grip centre the hand supplies the
				// full load, even under a stack of very small triangles.
				float degree=1.f;
				vec3 incoming;
				if (grippedPatch && driven)
				{
					const float r=Unit(GripDistance[hit.V[i]]/GripSupport());
					degree+=r*r*std::max(0.f,GripContacts[hit.V[i]]-1.f);
					// The membrane can recoil when the palm first touches
					// a settled patch. That projection is not hand motion.
					// Apply the same radial falloff as BuildGrip, preserving
					// the accepted incoming velocity at the free boundary.
					incoming=pressing ? node.X-node.Start : glm::mix(h*owner.Mesh.Particles[hit.V[i]].Velocity,
						GripTravel/float(Substeps),GripFalloff(r));
				}
				else incoming=hem ? FreeTravel[hit.V[i]] :
					!driven && node.InvMass > 0.f ? h*owner.Mesh.Particles[hit.V[i]].Velocity : node.X-node.Start;
				movingInv+=w*w*node.InvMass*degree;
				incident += w*incoming;
				if (shared) incident+=w*top.WakeCorrection[hit.V[i]];
			}
		}
		const float approach = -glm::dot(motion,hit.Normal);
		// Estimate the receiving side's change of velocity. A tiny chip
		// sliding into a heavy pile cannot wake the entire pile in turn.
		// Once a fragment has load-bearing support, bound the wake impulse
		// by the incoming motion it actually carried. A tiny cut element
		// can have a large projected correction even in a stationary heap.
		// A hanging hem can press against a supported scrap for hundreds
		// of frames. The elastic trial displacement can greatly exceed the
		// actual incoming momentum even when both surfaces are motionless.
		// Retain the full contact in the solve, but only transmit incident
		// motion (including gravity, wind and prescribed pin movement) for
		// waking. A live grip or a two-way body still supplies external work.
		float closing = hem ? std::min(approach,-glm::dot(incident,hit.Normal)) : approach;
		if (island != Invalid && !driven)
		{
			const float speed = top.Pieces[island].SupportedSpeed;
			closing = std::min({closing, -glm::dot(incident,hit.Normal), speed*h});
		}
		// A hand applies work during this very sweep. Use that motion,
		// spending it once across witnesses just like an incident velocity.
		// A separating hand on the top scrap does not pull the pile with it.
		if (shared && driven) closing=std::min(closing,-glm::dot(incident,hit.Normal));
		if (shared && closing>0.f)
		{
			// A supported receiver resists a downwards load. Use the
			// tangential component outside the friction cone, retaining
			// compliance under a strong direct impact. Cap the effective
			// inverse mass by a half-island patch so subdividing a triangle
			// cannot make an arbitrary small corner wake its entire sheet.
			const vec3 direction=asleep ? hit.Normal : -hit.Normal;
			const auto& gravity=base.Step->Gravity;
			const float normal=Unit(glm::dot(direction,gravity)/std::max(glm::length(gravity),1.e-5f));
			const float tangent=std::sqrt(std::max(0.f,1.f-normal*normal));
			closing*=std::max(.1f,tangent-hit.Friction*normal);
			const float mass=base.Pieces[base.LooseIsland[bottom]].SupportedArea*base.Density;
			if (mass>0.f) restingInv=std::min(restingInv,2.f/mass);
			if (movingInv>1.e-12f)
			{
				const vec3 impulse=hit.Normal*(closing/(movingInv+restingInv));
				// Material indices on the other side belong to a different
				// array and carry no incident velocity while asleep.
				for (uint32_t k=asleep ? hit.Split : 0; k<(asleep ? 4u : hit.Split); ++k)
				{
					const auto v=hit.V[k];
					top.WakeCorrection[v]+=impulse*(hit.Coefficients[k]*top.Nodes[v].InvMass);
				}
			}
		}
		const float transmitted=closing*restingInv/std::max(1.e-12f,movingInv+restingInv);
		if (grippedPatch && driven && GripBlocked && approach>wake)
		{
			// A sustained hand load can mobilise a supporting scrap even
			// when sharing a single impact over many edges exhausted the
			// incoming velocity. Rank direct witnesses before that sharing.
			const float score=approach*restingInv/std::max(1.e-12f,movingInv+restingInv);
			if (score>strongest) { strongest=score; blocker=bottom; }
		}
		const float threshold = (driven || island==Invalid || !base.LoadedHeap()) ? .5f*wake : wake;
		if (transmitted>threshold || (driven && !shared && (top.Grab==upper || approach>.5f*wake)) ||
			(approach>1.e-6f && top.Nodes[upper].InvMass==0.f))
		{
			base.WokeOnContact=true;
			base.WakeVertex(bottom);
		}
		else recordSupport();
	}
	// At most one additional receiver per blocked palm and substep.
	// The ordinary coupled solve still decides how far either piece moves.
	if (blocker!=Invalid && Fixed(blocker))
	{
		WokeOnContact=true;
		WakeVertex(blocker);
	}
}

void State::Settle(float dt)
{
	PendingCutSupport=false;
	if (Pieces.empty()) return;
	const auto& policy = Mesh.Performance;
	const float pressure = policy.AutoPerformance ? policy.Pressure : 0.f;
	const float wait = glm::mix(.48f,std::max(2.f*dt,.032f),pressure);
	const float speed = glm::mix(.04f,.19f,pressure);
	// Once the quiet timer saturates, a stationary island larger than
	// the physical dust limit cannot change here, even if the camera or
	// thickness changes. A wake or new membership invalidates the list.
	constexpr float maxDustDiameter = .008f;
	// Dust is allocated on the first fade and survives its cancellation.
	// Only the affected pieces need continued visibility checks. The age
	// and diameter tests below keep those in the work list.
	const bool compact = Pieces.size() >= 512 && Mesh.SleepingFragments > Pieces.size()/2;
	const bool reuse = compact && SettlingCached;
	if (!reuse) Settling.clear();
	const size_t scheduled = reuse ? Settling.size() : Pieces.size();
	size_t next = 0;
	for (uint32_t index=0; index<scheduled; ++index)
	{
		const auto id = reuse ? Settling[index] : SupportId(index);
		auto& piece = Pieces[id];
		piece.CutSupport=false;
		if (piece.Retired) continue;
		if (compact)
		{
			if (piece.Asleep && piece.Quiet >= 1.f && piece.Age == 0.f &&
				Square(piece.Box.Hi-piece.Box.Lo) > maxDustDiameter*maxDustDiameter) continue;
			if (reuse) Settling[next++] = id;
			else Settling.push_back(id);
		}
		if (!piece.Asleep)
		{
			piece.SupportedSpeed = std::numeric_limits<float>::max();
			if (!policy.AutoPerformance || !policy.FragmentSleep ||
				(Grab!=Invalid && LooseIsland[Grab]==id)) { piece.Quiet=0.f; continue; }
			uint64_t foundation = Supports[id];
			const auto& below = piece.Below;
			if (!foundation && below.Valid() && Mesh.Resting[below.V.x]==1)
				foundation = Pieces[LooseIsland[below.V.x]].Support;
			if (!foundation) { piece.Quiet = 0.f; continue; }
			Bounds box {vec3(1.e30f),vec3(-1.e30f)};
			float mass=0, work=0, maximum=0, skin=0;
			vec3 wind(0), travel(0);
			bool pinned = false;
			for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
			{
				const auto& p = Mesh.Particles[Members[k]];
				skin = std::max(skin,Nodes[Members[k]].Radius);
				const float speed2 = Square(p.Position-p.Previous)/(dt*dt);
				maximum = std::max(maximum,speed2);
				work += p.Mass*speed2;
				travel += p.Mass*(p.Position-p.Previous);
				pinned |= p.Weights.Pin>0.f;
				wind += p.Mass*p.Wind;
				mass += p.Mass;
				box.Lo = glm::min(box.Lo,p.Position);
				box.Hi = glm::max(box.Hi,p.Position);
			}
			if (!pinned && mass>0.f) piece.SupportedSpeed = std::sqrt(work/mass);
			// Limit the centre-of-mass drift separately. A folded tab can
			// vibrate against its neighbours without sliding over the floor.
			if (pinned || mass<=0.f || work>mass*speed*speed || maximum>25.f*speed*speed ||
				Square(travel)>mass*mass*dt*dt*speed*speed*.25f)
			{ piece.Quiet=0.f; continue; }
			piece.Quiet += dt;
			// Dissipate tiny residual vibration only while externally supported.
			const bool reseated = pressure>.65f && piece.Support==foundation &&
				work<=mass*.0064f && maximum<.04f;
			const bool stableCut = (EditingDamage || LoadedHeap()) && pressure>.7f && maximum<.0625f && work<mass*.0081f &&
				Square(travel)<mass*mass*dt*dt*.0025f;
			const bool settle = piece.Quiet>=wait || reseated || stableCut;
			const float damping = settle ? 0.f : std::exp(-dt*(12.f+36.f*pressure));
			for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
			{
				const uint32_t v = Members[k];
				Mesh.Particles[v].Velocity *= damping;
				if (settle) Mesh.Resting[v] = 1;
			}
			if (!settle) continue;
			piece.Asleep = true;
			PieceCountsDirty = true;
			piece.SupportSkin = skin;
			piece.SupportedArea = mass/Density;
			piece.Support = foundation;
			if (Supports[id]) piece.Below = {};
			else
			{
				const auto& v=below.V;
				piece.SupportPosition=below.Interpolate(Mesh.Particles[v.x].Position,
					Mesh.Particles[v.y].Position,Mesh.Particles[v.z].Position);
			}
			piece.Gravity = Step->Gravity;
			piece.Wind = wind/mass;
			piece.Box = box;
		}
		// Keep recently sleeping pieces ready to absorb a second impact
		// without rebuilding the cold part of an otherwise settled pile.
		piece.Quiet = std::min(1.f,piece.Quiet+dt);
		if (!policy.RecycleDust && Mesh.Dust.empty()) continue;
		// Test both physical diameter and projection. Long, thin strips
		// cannot disappear just because their area or angular size is small.
		const vec3 center = .5f*(piece.Box.Lo+piece.Box.Hi);
		const float size2 = Square(piece.Box.Hi-piece.Box.Lo);
		const float limit = std::min(maxDustDiameter,2.5f*Thickness);
		bool tiny = policy.RecycleDust && Mesh.ViewHeight && size2<=limit*limit;
		if (tiny)
		{
			const float diameter = std::sqrt(size2);
			const auto& vp = Mesh.ViewProjection;
			const vec4 q = vp*vec4(center,1.f);
			const float scale = glm::length(vec3(vp[0].y,vp[1].y,vp[2].y));
			tiny = scale>0.f && std::isfinite(scale) && std::isfinite(q.w) &&
				q.w>diameter && std::abs(q.x)<q.w && std::abs(q.y)<q.w &&
				diameter*scale*float(Mesh.ViewHeight)<4.f*(q.w-diameter);
		}
		piece.Age = tiny ? piece.Age+dt : 0.f;
		if (piece.Age<=policy.DustDelay && Mesh.Dust.empty()) continue;
		const float fade = Unit(1.f-(piece.Age-policy.DustDelay)/.5f);
		if (Mesh.Dust.empty()) Mesh.Dust.resize(Mesh.Particles.size(),vec4(0,0,0,1));
		for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
		{
			const uint32_t v = Members[k];
			Mesh.Dust[v] = vec4(center,fade);
			if (fade<=0.f) Mesh.Resting[v] = 2;
		}
		piece.Retired = fade<=0.f;
		if (piece.Retired)
		{
			PieceCountsDirty = true;
			// A second cut may patch the tree before the next refit. A
			// retired leaf must stop receiving contacts in either path.
			CachedBounds = ReceiverBounds = false;
			RefitPatch.clear();
		}
	}
	if (reuse) Settling.resize(next);
	SettlingCached = compact;
	if (PieceCountsDirty) CountPieces();
}
