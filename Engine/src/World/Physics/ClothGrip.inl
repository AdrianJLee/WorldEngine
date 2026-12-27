// The cursor drives a finite-mass patch through a damped XPBD spring.
// Keep the relative motion inside the patch free (a point constraint on
// its weighted centre, not a set of pins imposing the original shape).
bool State::CanTear() const
{
	return Step->Tearing && (Step->LocalTearLimit <= 0.f ||
		((Grab == Invalid || ArrestedLimit != Step->LocalTearLimit) && Mesh.TornLength + Epsilon < Step->LocalTearLimit));
}

void State::SetGrip(uint32_t index, const vec3& target)
{
	if (Slipped || !std::isfinite(Square(target))) return;
	const auto& p = Mesh.Particles[index];
	if (p.Weights.Pin >= 1.f || p.Weights.MaxDistance <= 0.f) return;
	if (Grab != index)
	{
		// An attempted split can be forbidden at a corner even with plenty
		// of budget left. Only that pull should turn into a slipping grip.
		// TornLength, not a rejected crack front, persists between grabs.
		ArrestedLimit = 0.f;
		GripDirty = true;
		GripBearing = 0.f;
		GripTravel = vec3(0);
		GripBlocked = GripPeeling = false;
		GripOverload = 0.f;
		Grab = index;
	}
	GrabTarget = target;
}

void State::ReleaseGrip()
{
	// Velocity is the last *solved* displacement. Never infer a release
	// velocity from the remaining cursor error or a stale spring multiplier.
	Grab = Invalid;
	GripPoints.clear();
	GripAnchors.clear();
	GripArea = GripBearing = 0.f;
	GripLambda = GripTravel = vec3(0);
	GripBlocked = GripPeeling = false;
	GripDirty = true;
	GripOverload = 0.f;
	Slipped = false;
}

void State::BuildGrip(float radius)
{
	GripDirty = false;
	GripWidth = radius;
	GripPoints.clear();
	GripQueue.clear();
	GripAnchors.clear();
	GripDistance.assign(Nodes.size(), std::numeric_limits<float>::max());
	GripDistance[Grab] = 0.f;
	GripQueue.emplace_back(0.f, Grab);
	// Integrate the radial kernel over each vertex's dual area. The half
	// cell allowance also handles a footprint smaller than a coarse cell.
	GripPitch = std::sqrt(std::max(Epsilon, Area[Grab]));
	const float support = GripSupport();
	// A long slit can leave the whole load hanging from a single yarn.
	// Reuse this shortest-path solve for the moving support as well. The
	// palm kernel itself still ends at 'support', even on a folded sheet.
	const bool traceLoad = !Lips.empty() && Tethers[Grab].Anchor != Invalid;
	float sum = 0.f;
	while (!GripQueue.empty())
	{
		std::pop_heap(GripQueue.begin(), GripQueue.end(), std::greater<Path>{});
		const auto [d, i] = GripQueue.back();
		GripQueue.pop_back();
		if (d > GripDistance[i]) continue;
		if (traceLoad && Tethers[i].Anchor == i) GripAnchors.push_back(i);
		if (d < support && Nodes[i].InvMass > 0.f)
		{
			const float r = d / support;
			const float w = Area[i] * GripFalloff(r);
			GripPoints.push_back({i, w});
			sum += w;
		}
		for (auto j = NeighbourRows[i].Begin; j < NeighbourRows[i].End; ++j)
		{
			const auto [length, next] = Neighbours[j];
			const float distance = d + length;
			if ((!traceLoad && distance >= support) || distance >= GripDistance[next]) continue;
			GripDistance[next] = distance;
			GripQueue.emplace_back(distance, next);
			std::push_heap(GripQueue.begin(), GripQueue.end(), std::greater<Path>{});
		}
	}
	GripArea = sum;
	GripOffset = vec3(0);
	for (auto& point : GripPoints)
	{
		point.Weight /= sum;
		GripOffset += (Nodes[point.Id].X - Nodes[Grab].X) * point.Weight;
	}
}

void State::PrepareGrip(float dt)
{
	if (Grab == Invalid) return;
	if (Grab >= Nodes.size() || Nodes[Grab].InvMass == 0.f)
	{
		ReleaseGrip();
		Slipped = true;
		return;
	}
	const float radius = std::clamp(Step->GrabRadius, .01f, .3f);
	// A broad grip can drive most of a buried scrap through its neighbours.
	// When that lift stalls, concentrate traction at the centre, retaining
	// the full footprint and its dual areas. Leave small grips on larger
	// sheets alone: their free material already bends around the palm.
	// Rebase once in the current pose so the switch adds no cursor impulse.
	const bool peel = !GripPeeling && !GripDirty && GripBlocked && GripPoints.size() >= 4 &&
		Grab < LooseIsland.size() && LooseIsland[Grab] != Invalid &&
		2*GripPoints.size() >= Pieces[LooseIsland[Grab]].Count &&
		LoadedHeap() && Tethers[Grab].Anchor == Invalid && GripBearing*Thickness > radius &&
		glm::dot(GripTravel, Step->Gravity) < 0.f;
	GripPeeling |= peel;
	const bool rebuild = GripDirty || peel || GripWidth != radius;
	const vec3 priorCenter = GrabStart;
	if (rebuild) BuildGrip(radius);
	GrabStart = vec3(0);
	for (const auto& point : GripPoints)
		GrabStart += point.Weight * Nodes[point.Id].X;
	const auto& p = Mesh.Particles[Grab];
	const auto tether = Tethers[Grab];
	const float resistance = std::clamp(Step->GrabResistance, .1f, 5.f);
	vec3 requested = GrabTarget;
	const float strain = std::clamp(Step->Material.TearStrain * p.Weights.Strength, .01f, 2.f);
	const float scale = std::max(radius, GripPitch);
	// Lifting towards the support gathers slack into folds. A stiff palm
	// constraint would instead concentrate that shortening in a single
	// ring and interpret its trial stretch as an impact. Allow the gathered
	// material to feed through the grip over half a local mesh pitch.
	const float extension = tether.Anchor == Invalid ? 0.f :
		glm::length(requested - Mesh.Particles[tether.Anchor].Target) - tether.Length;
	const float slackFraction = std::clamp(-extension / (.5f * GripPitch), 0.f, 1.f);
	GripCompliance = resistance * (1.f + 6.f * slackFraction) / 42000.f;
	// A target beyond the breaking length of the whole loaded path can
	// supply fracture work even if the support projection wins this step.
	// Testing the cursor against a single cell instead makes a finer mesh
	// tear sooner under the same pull. Free pieces have no such support.
	// Actual strain is still measured after every solve, including impacts.
	GripTaut = tether.Anchor != Invalid && extension >= strain * tether.Length;
	float overload = 0.f;
	auto limit = [&](const vec3& anchor, float reach)
	{
		const vec3 chord = requested - anchor;
		const float distance = glm::length(chord);
		if (distance <= reach || distance <= Epsilon) return;
		// A taut sheet opposes further pull progressively. A tearable sheet
		// must be allowed to reach its failure strain before the hand slips.
		const float extra = distance - reach;
		const float slack = (scale + reach * strain) / std::sqrt(resistance);
		const float allowance = .15f * slack;
		const float extension = CanTear() ? std::min(extra, slack * 2.f) : extra * allowance / (extra + allowance);
		requested = anchor + chord * ((reach + extension) / distance);
		overload = std::max(overload, extra / std::max(scale, slack));
	};
	if (tether.Anchor != Invalid) limit(Mesh.Particles[tether.Anchor].Target, tether.Length);
	if (!Released[Grab]) limit(p.Target, p.Weights.MaxDistance);
	if (!CanTear() && overload > 1.f)
	{
		GripOverload += dt * std::min(4.f, overload);
		if (GripOverload >= .05f)
		{
			ReleaseGrip();
			Slipped = true;
			return;
		}
	}
	else GripOverload = 0.f;
	// Pulling sideways can exhaust the path to the opposite shoulder
	// before the nearest tether is taut. Otherwise the palm and the
	// support can demand incompatible lengths on every contact pass.
	// Project the request, never the particles. Let a yielding yarn
	// reach its fracture strain and preserve the ordinary slip test.
	if (GripAnchors.size() > 1 && !CanTear())
	{
		const vec3 centre = GrabStart - GripOffset;
		for (int pass = 0; pass < 3; ++pass)
		{
			bool changed = false;
			for (const uint32_t i : GripAnchors)
			{
				const auto& anchor = Mesh.Particles[i].Target;
				const float path = GripDistance[i];
				const float reach = path + std::min(.02f * path, Thickness);
				// Allow the existing strain to relax under the solver. A
				// stationary cursor must not kick an already loaded panel.
				const float max2 = std::max(reach * reach, Square(centre - anchor));
				const vec3 chord = requested - anchor;
				const float d2 = Square(chord);
				if (d2 <= max2 || d2 < 1.e-16f) continue;
				requested = anchor + chord * std::sqrt(max2 / d2);
				changed = true;
			}
			if (!changed) break;
		}
	}
	// Bound the work of a discontinuous pointer sample, independently of
	// render cadence. A tear does not apply the outstanding error as a kick
	// to the much lighter fragment on the next tick.
	vec3 travel = requested + GripOffset - GrabStart;
	const float speed = std::clamp((CanTear() ? 115.f : 58.f) * scale / std::sqrt(resistance), 1.f, 8.f);
	float reach = speed * dt;
	if (tether.Anchor != Invalid && (Step->SelfCollision || Step->InterCollision) && !CanTear())
	{
		// Feed a supported fold through the hand in increments smaller than
		// a cell. A narrow cut sliver still moves with the surrounding palm.
		// A breakable bond must still receive the full traction, including
		// a transverse pull whose chord to the anchor is initially slack.
		const float pitch = std::max(GripPitch, .4f * radius);
		reach = std::min(reach, .5f * pitch * Substeps);
	}
	float len = glm::length(travel);
	// A hand pressing a detached sheet into a supported pile has to
	// shear the material under the palm. Feeding the entire cursor error
	// into that patch on every tick can drive it through several layers
	// before the first reaction. Blend toward the sliding speed on the
	// scale of the palm. A free fall or zero friction has no drag.
	if (LoadedHeap() && tether.Anchor == Invalid && GripBearing > 0.f && len > Epsilon)
	{
		const float gravity = glm::length(Step->Gravity);
		const float mu = std::max(0.f, Step->Material.Friction);
		if (mu > 0.f && gravity > Epsilon)
		{
			const float press = glm::dot(travel, Step->Gravity);
			const float slide = std::min(speed, std::sqrt(gravity * radius)) * dt;
			if (press > 0.f)
			{
				const float load = mu * GripBearing * press / (gravity * len);
				reach = slide + (reach - slide) / (1.f + load);
			}
			// A buried patch must peel out before sliding freely. Blend
			// in shear over one skin of lift. Downward pressure already
			// limits reach above and must not pay for friction twice.
			const vec3 up = -Step->Gravity / gravity;
			const float lift = glm::dot(travel,up);
			const vec3 tangent = travel - lift * up;
			const float span = glm::length(tangent);
			const float peeling = glm::smoothstep(0.f,std::max(Thickness,1.e-6f),lift);
			const float shear = peeling * mu * GripBearing * std::sqrt(std::max(0.f,Thickness) / radius);
			const float limit = slide + (reach - slide) / (1.f + shear);
			if (span > Epsilon && span * std::min(1.f,reach/len) > limit)
			{
				travel = up * lift + tangent * (limit/span);
				len = glm::length(travel);
			}
		}
	}
	// A continuous pull can be stopped by several sleeping receivers
	// sharing one impulse. Compare motion of the same weighted patch, not
	// just its centre vertex, against the previous bounded request.
	GripBlocked = !rebuild && LoadedHeap() && tether.Anchor == Invalid &&
		Square(GripTravel) > Thickness*Thickness && glm::dot(travel,GripTravel) > 0.f &&
		glm::dot(GrabStart-priorCenter,GripTravel) < .125f*Square(GripTravel);
	GripTravel = len > reach ? travel * (reach / len) : travel;
	GripGoal = GrabStart + GripTravel;
}

void State::ProjectGrip(float h, float fraction, bool predict)
{
	if (Grab == Invalid) return;
	if (predict) GripLambda = GripContactOffset = vec3(0);
	vec3 x(0), motion(0);
	float massInv = 0.f;
	for (const auto& [i, weight] : GripPoints)
	{
		const auto& p = Nodes[i];
		x += p.X * weight;
		motion += (p.X - p.Start) * weight;
		massInv += weight * weight * p.InvMass;
	}
	if (!(massInv > 0.f)) return;
	const vec3 target = glm::mix(GrabStart, GripGoal, fraction) + GripContactOffset;
	const float alpha = massInv * GripCompliance / (h*h);
	const float drag = .002f / h;
	const vec3 dv = motion - GripTravel / float(Substeps);
	vec3 dl = (target - x - alpha * GripLambda - drag * dv) / (massInv * (1.f + drag) + alpha);
	if (!Step->Colliders.empty())
	{
		// Stop the palm at a solid, including its normal displacement on
		// subsequent iterations. Continuing to drive the rest of the grip
		// through a blocked centre would twist the patch around the obstacle.
		auto& centre = Nodes[Grab];
		const float w = centre.InvMass * GripPoints.front().Weight;
		const vec3 start = centre.X;
		centre.X += w * dl;
		const vec3 requested = centre.X;
		ConstrainPoint(Grab, true);
		const vec3 clip = centre.X - requested;
		centre.X = start;
		if (w > Epsilon && Square(clip) > 1.e-15f)
		{
			dl += clip / w;
			GripContactOffset += clip * (massInv / w);
		}
	}
	GripLambda += dl;
	for (const auto& [i, weight] : GripPoints)
	{
		Nodes[i].X += dl * (Nodes[i].InvMass * weight);
		// Clip each sample against the swept rigid surface before measuring
		// stress. A pointer behind a bone cannot tear fabric through it.
		if (i != Grab && !Step->Colliders.empty()) ConstrainPoint(i, true);
	}
}
