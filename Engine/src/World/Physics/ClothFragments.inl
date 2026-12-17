// The public mesh retains its material indices. A sleeping piece is a
// read-only, posed collision surface, not a set of pins on the rest sheet.
void State::Regroup(const std::vector<uint32_t>& old)
{
	// A pin edit may change membership without splitting a triangle.
	CachedBounds = false;
	auto previous = std::move(Pieces);
	Pieces.clear();
	Pieces.resize(Impact.size());
	const size_t n = Mesh.Particles.size();
	Mesh.Resting.assign(n,0);
	if (!Mesh.Dust.empty()) Mesh.Dust.resize(n,vec4(0,0,0,1));
	Passive.clear();
	Members.clear();
	Supports.resize(Pieces.size());
	Below.resize(Pieces.size());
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
		if (v>=old.size() || old[v]>=previous.size()) continue;
		const auto& prior = previous[old[v]];
		if (prior.Count!=piece.Count) continue;
		const auto first = piece.First;
		piece = prior;
		piece.First = first;
		if (piece.Asleep)
			for (uint32_t k=first; k<first+piece.Count; ++k)
				Mesh.Resting[Members[k]] = piece.Retired ? 2 : 1;
	}
	CountPieces();
}

void State::CountPieces()
{
	Mesh.ActiveVertices = static_cast<uint32_t>(Mesh.Particles.size());
	Mesh.ActiveFragments = Mesh.SleepingFragments = Mesh.RecycledFragments = 0;
	for (const auto& piece : Pieces)
	{
		if (piece.Asleep) Mesh.ActiveVertices -= piece.Count;
		if (piece.Retired) ++Mesh.RecycledFragments;
		else if (piece.Asleep) ++Mesh.SleepingFragments;
		else ++Mesh.ActiveFragments;
	}
	HasRest = Mesh.SleepingFragments || Mesh.RecycledFragments;
}

void State::WakeVertex(uint32_t vertex)
{
	if (vertex>=LooseIsland.size() || LooseIsland[vertex]==Invalid) return;
	auto& piece = Pieces[LooseIsland[vertex]];
	if (piece.Retired) return;
	piece.Quiet = piece.Age = 0.f;
	piece.Below = Invalid;
	if (!piece.Asleep) return;
	piece.Asleep = false;
	CachedBounds = false;
	if (vertex<Dormant.size() && Dormant[vertex]) RestoreGraph=true;
	for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
	{
		const auto v = Members[k];
		Mesh.Resting[v] = 0;
		if (!Mesh.Dust.empty()) Mesh.Dust[v].w = 1.f;
		if (Step && v<Nodes.size())
		{
			const auto& p=Mesh.Particles[v];
			Nodes[v].InvMass = p.Weights.Pin>=1.f || p.Weights.MaxDistance<=0.f
				? 0.f : 1.f/std::max(p.Mass,1.e-12f);
		}
	}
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

void State::PreparePieces()
{
	if (Pieces.empty()) return;
	const auto& policy = Mesh.Performance;
	const bool enabled = policy.FragmentSleep && policy.AutoPerformance;
	std::fill(Supports.begin(),Supports.end(),0);
	std::fill(Below.begin(),Below.end(),Invalid);
	if (policy.Pressure>.15f && enabled) Passive.assign(Nodes.size(),0);
	else Passive.clear();
	const float sensitivity = std::clamp(policy.WakeSensitivity,.1f,5.f);
	WakeBounds.clear();
	if (HasRest)
		for (const auto& shape : Step->Colliders)
			WakeBounds.emplace_back(SupportKey(shape),RigidSweep(shape,0.f,1.f).Box);
	for (auto& piece : Pieces)
	{
		if (piece.Retired) continue;
		const auto first = Members[piece.First];
		if (!piece.Asleep)
		{
			if (!Passive.empty() && piece.Quiet>0.f && piece.Quiet>.05f*(1.f-policy.Pressure))
				for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
					Passive[Members[k]] = 1;
			continue;
		}
		bool wake = !enabled || Square(Step->Gravity-piece.Gravity)>.0001f;
		bool supported = false;
		float skin=0.f;
		for (uint32_t k=piece.First; !wake && k<piece.First+piece.Count; ++k)
		{
			const auto v = Members[k];
			skin=std::max(skin,Nodes[v].Radius);
			const auto& p = Mesh.Particles[v];
			wake = v==Grab || p.Weights.Pin>0.f || Square(p.Velocity)>1.e-8f ||
				(Step->Material.AirDrag>0.f && Square(p.Wind-piece.Wind)*sensitivity*sensitivity>.36f);
		}
		// Include the actual contact skin, without adding it to the material
		// diameter used by dust recycling. A new solid can hit the middle
		// of a triangle, even when every corner is outside the collider.
		const Bounds bounds {piece.Box.Lo-skin,piece.Box.Hi+skin};
		for (const auto& [key,box] : WakeBounds)
		{
			if (key==piece.Support) { supported=true; continue; }
			if (box.Overlaps(bounds)) { wake=true; break; }
		}
		if (wake || !supported) WakeVertex(first);
	}
	// Releasing a lower piece also removes support from the chain above.
	bool changed;
	do
	{
		changed = false;
		for (auto& piece : Pieces)
			if (piece.Asleep && !piece.Retired && piece.Below!=Invalid &&
				(piece.Below>=Mesh.Resting.size() || Mesh.Resting[piece.Below]!=1))
			{
				WakeVertex(Members[piece.First]);
				changed = true;
			}
	} while (changed);
	CountPieces();
	if (HasRest)
		for (uint32_t i=0; i<Nodes.size(); ++i)
			if (Mesh.Resting[i]) Nodes[i].InvMass = 0.f;
}

// Within a pile, a point inside the skin of many neighbouring tessellation
// features used to generate a separate friction constraint for every one.
// Reduce the resting manifold in material vertex space, never across cloth
// layers. Preserve new CCD hits and the held island. Folds on a garment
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
	for (uint32_t i=0; i<rows.size(); ++i)
	{
		const auto& c = rows[i];
		if (c.Other!=this || (Grab!=Invalid && (LooseIsland[c.V.x]==held || LooseIsland[c.V.w]==held)) ||
			(!dense && (LooseIsland[c.V.x]==Invalid || LooseIsland[c.V.w]==Invalid)))
		{ KeepRow[i]=1; continue; }
		vec3 start(0), motion(0);
		for (int k=0; k<4; ++k)
		{
			const auto& p = Nodes[c.V[k]];
			start += c.Coefficients[k]*p.Start;
			motion += c.Coefficients[k]*(p.X-p.Start);
		}
		const float gap=c.Gap;
		if (Square(start)>gap*gap || Square(motion)>gap*gap)
		{ KeepRow[i]=1; continue; }
		const vec3 n = glm::abs(c.Normal);
		const int axis = n.x>n.y ? (n.x>n.z ? 0 : 2) : (n.y>n.z ? 1 : 2);
		const float load = gap-glm::dot(start+motion,c.Normal);
		for (int k=0; k<4; ++k)
		{
			const float w = c.Coefficients[k];
			if (!w || Fixed(c.V[k])) continue;
			const uint32_t slot=2*axis+(w*c.Normal[axis]<0.f);
			auto& row = PatchRows[c.V[k]][slot];
			if (row.Index==Invalid) PatchSlots.emplace_back(c.V[k],slot);
			const float score = load*std::abs(w);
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

void State::CheckImpacts(float h)
{
	for (const auto& hit : RigidContacts)
	{
		if (Pieces.empty()) break;
		const auto id = LooseIsland[hit.V.x];
		if (id==Invalid || Supports[id]) continue;
		const auto& s = Step->Colliders[hit.Collider];
		if (s.InverseMass==0.f && glm::dot(hit.Normal,Step->Gravity)<-.4f*glm::length(Step->Gravity))
			Supports[id] = SupportKey(s);
	}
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
		const float wake = .45f*h/std::max(.1f,base.Mesh.Performance.WakeSensitivity);
		vec3 motion(0);
		float movingInv=0.f, restingInv=0.f;
		for (int i=0; i<4; ++i)
		{
			const auto& owner=uint32_t(i)<hit.Split ? *this : b;
			const auto& node = owner.Nodes[hit.V[i]];
			const float w=hit.Coefficients[i];
			motion += w*(node.X-node.Start);
			if (owner.Fixed(hit.V[i]))
				restingInv+=w*w/std::max(owner.Mesh.Particles[hit.V[i]].Mass,1.e-12f);
			else movingInv+=w*w*node.InvMass;
		}
		const float approach = -glm::dot(motion,hit.Normal);
		// Estimate the receiving side's change of velocity. A tiny chip
		// sliding into a heavy pile cannot wake the entire pile in turn.
		const float transmitted=approach*restingInv/std::max(1.e-12f,movingInv+restingInv);
		if (transmitted>.5f*wake || (top.Grab!=Invalid && top.Grab==upper) ||
			(approach>1.e-6f && top.Nodes[upper].InvMass==0.f))
		{
			base.WokeOnContact=true;
			base.WakeVertex(bottom);
		}
		else if (&top==&base && top.LooseIsland[upper]!=Invalid &&
			glm::dot(asleep ? -hit.Normal : hit.Normal,Step->Gravity)<-.35f*glm::length(Step->Gravity))
			top.Below[top.LooseIsland[upper]] = bottom;
	}
}

void State::Settle(float dt)
{
	if (Pieces.empty()) return;
	const auto& policy = Mesh.Performance;
	const float pressure = policy.AutoPerformance ? policy.Pressure : 0.f;
	const float wait = glm::mix(.48f,.049f,pressure);
	const float speed = glm::mix(.04f,.19f,pressure);
	for (uint32_t id=0; id<Pieces.size(); ++id)
	{
		auto& piece = Pieces[id];
		if (piece.Retired) continue;
		if (!piece.Asleep)
		{
			if (!policy.AutoPerformance || !policy.FragmentSleep ||
				(Grab!=Invalid && LooseIsland[Grab]==id)) { piece.Quiet=0.f; continue; }
			uint64_t foundation = Supports[id];
			const uint32_t below = Below[id];
			if (!foundation && below!=Invalid && Mesh.Resting[below]==1)
				foundation = Pieces[LooseIsland[below]].Support;
			if (!foundation) { piece.Quiet = 0.f; continue; }
			Bounds box {vec3(1.e30f),vec3(-1.e30f)};
			float mass=0, work=0, maximum=0;
			vec3 wind(0), travel(0);
			bool pinned = false;
			for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
			{
				const auto& p = Mesh.Particles[Members[k]];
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
			// Limit the centre-of-mass drift separately. A folded tab can
			// vibrate against its neighbours without sliding over the floor.
			if (pinned || mass<=0.f || work>mass*speed*speed || maximum>25.f*speed*speed ||
				Square(travel)>mass*mass*dt*dt*speed*speed*.25f)
			{ piece.Quiet=0.f; continue; }
			piece.Quiet += dt;
			// Dissipate tiny residual vibration only while externally supported.
			const bool settle = piece.Quiet>=wait;
			const float damping = settle ? 0.f : std::exp(-dt*(12.f+36.f*pressure));
			for (uint32_t k=piece.First; k<piece.First+piece.Count; ++k)
			{
				const uint32_t v = Members[k];
				Mesh.Particles[v].Velocity *= damping;
				if (settle) Mesh.Resting[v] = 1;
			}
			if (!settle) continue;
			piece.Asleep = true;
			piece.Support = foundation;
			piece.Below = Supports[id] ? Invalid : below;
			piece.Gravity = Step->Gravity;
			piece.Wind = wind/mass;
			piece.Box = box;
		}
		// Test both physical diameter and projection. Long, thin strips
		// cannot disappear just because their area or angular size is small.
		const vec3 center = .5f*(piece.Box.Lo+piece.Box.Hi);
		const float diameter = glm::length(piece.Box.Hi-piece.Box.Lo);
		bool tiny = policy.RecycleDust && Mesh.ViewHeight && diameter<=std::min(.008f,2.5f*Thickness);
		if (tiny)
		{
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
		if (piece.Retired) CachedBounds = false;
	}
	CountPieces();
}
