// A vertex on a shared edge can be found by two triangles and again by
// multiple edge pairs. Reduce only zero-weight corners. Distinct positive
// weights (including sharp folds and very small cut triangles) survive.
template<bool secondary>
void EmitContact(State& a, State& b, const uvec4& v, const vec4& weights, const vec3& n,
	float gap, float friction, uint32_t split, std::vector<Contact>& forward, std::vector<Contact>& back)
{
	if (weights.x && weights.y && weights.z && weights.w)
	{
		forward.push_back({&b, v, weights, n, gap, friction, split});
		return;
	}
	// Each side has at most two nonzero weights and at least one side
	// is a point. Select the first and last nonzero corners on each side.
	const int a0 = weights.x ? 0 : 1, a1 = split == 2 && weights.y ? 1 : 0;
	const int b0 = split == 1 && weights.y ? 1 : weights.z ? 2 : 3;
	const int b1 = weights.w ? 3 : weights.z ? 2 : 1;
	const bool flip = a0 != a1 || (b0 == b1 && (a.Order != b.Order ? a.Order > b.Order : v[a0] > v[b0]));
	const int point = flip ? b0 : a0;
	int first = flip ? a0 : b0, last = flip ? a1 : b1;
	if (v[first] > v[last]) std::swap(first, last);
	const uvec4 ids(v[point], v[first], v[last], v[last]);
	const vec4 coeff(std::abs(weights[point]), -std::abs(weights[first]), first == last ? 0.f : -std::abs(weights[last]), 0.f);
	auto& rows = flip ? back : forward;
	auto* other = flip ? &a : &b;
	const vec3 normal = flip ? -n : n;
	// A single leaf pair can nominate the same boundary feature through
	// several stencils. Drop exact repeats while these rows are still hot
	// and private to the worker. The global merge still checks other jobs
	// and near-equal witnesses. Leave secondary projection order intact.
	if constexpr (!secondary)
	{
		const size_t begin = rows.size() > 6 ? rows.size() - 6 : 0;
		for (size_t i = rows.size(); i > begin; --i)
		{
			const auto& prior = rows[i - 1];
			if (prior.V == ids && prior.Other == other && prior.Split == 1 &&
				prior.Coefficients == coeff && prior.Normal == normal && prior.Gap == gap) return;
		}
	}
	rows.push_back({other, ids, coeff, normal, gap, friction, 1});
}

inline size_t ContactHash(const Contact& c)
{
	uint64_t key = c.Other->ContactToken ^ (uint64_t(c.V.x) << 32) ^ c.V.y;
	key = (key ^ (key >> 30)) * 0xbf58476d1ce4e5b9ULL;
	key ^= (uint64_t(c.V.z) << 32) | c.V.w;
	key = (key ^ (key >> 27)) * 0x94d049bb133111ebULL;
	return static_cast<size_t>(key ^ (key >> 31));
}

inline void ContactNodes(State& a, const Contact& contact, Node* (&p)[4])
{
	const auto& v = contact.V;
	auto& b = contact.Other->Nodes;
	p[0] = &a.Nodes[v.x];
	p[1] = contact.Split == 2 ? &a.Nodes[v.y] : &b[v.y];
	p[2] = &b[v.z];
	p[3] = &b[v.w];
}

inline float ContactDepth(const Contact& c, Node* const (&p)[4])
{
	const auto& w = c.Coefficients;
	const vec3 d = (p[1]->X - p[0]->X) * w.y + (p[2]->X - p[0]->X) * w.z + (p[3]->X - p[0]->X) * w.w;
	return c.Gap - glm::dot(d, c.Normal);
}

inline float ContactInverseMass(const vec4& weights, Node* const (&p)[4])
{
	float mass = 0.f, maxGradient = 0.f;
	for (int k = 0; k < 4; ++k)
	{
		const float gradient = p[k]->InvMass * std::abs(weights[k]);
		mass += gradient * std::abs(weights[k]);
		maxGradient = std::max(maxGradient, gradient);
	}
	// Limit a sliver's displacement when only a tiny barycentric
	// weight is mobile, retaining equal and opposite impulses.
	return mass < 1e-12f ? 0.f : std::max(mass, maxGradient);
}

void State::PrepareContacts()
{
	// All narrow phase jobs have joined. Mark both participants before the
	// first projection so an island has the same response in either order.
	auto touch = [](State& s, uint32_t vertex)
	{
		if (s.Impact.empty()) return;
		const auto id = s.LooseIsland[vertex];
		if (id != Invalid) s.Impact[id] = 1;
	};
	if (!Impact.empty())
		for (const auto& contact : RigidContacts) touch(*this,contact.V.x);
	RigidImpulses.assign(RigidContacts.size(), {});
	ContactImpulses.clear();
	RepairRows.clear();
	ContactImpulses.reserve(Contacts.size());
	size_t capacity = 0;
	if (!Contacts.empty())
	{
		capacity = 8;
		while (capacity < Contacts.size() * 2) capacity *= 2;
	}
	CurrentSlots.assign(capacity, Invalid);
	uint32_t kept = 0;
	for (const auto& candidate : Contacts)
	{
		const size_t key = ContactHash(candidate);
		size_t slot = key & (capacity - 1);
		while (CurrentSlots[slot] != Invalid)
		{
			const auto& c = Contacts[CurrentSlots[slot]];
			if (candidate.Other == c.Other && candidate.Split == c.Split && candidate.V == c.V
				&& glm::dot(candidate.Normal, c.Normal) > 0.99999f
				&& glm::all(glm::lessThanEqual(glm::abs(candidate.Coefficients - c.Coefficients), vec4(1e-6f))))
				break;
			slot = (slot + 1) & (capacity - 1);
		}
		if (CurrentSlots[slot] != Invalid) continue;
		CurrentSlots[slot] = kept;
		auto& c = Contacts[kept++];
		c = candidate;
		touch(*this,c.V.x);
		touch(*c.Other,c.V.w);
		auto& lambda = ContactImpulses.emplace_back();
		// A cloth contact that starts compressed has two different jobs. The
		// dynamic solve must prevent any further approach. Restoring the lost
		// thickness is a split position correction, not an impact or a load.
		// Use distance here: a later CCD hit can have a start point behind
		// its tangent plane even though its features started well separated.
		Node* p[4];
		ContactNodes(*this, c, p);
		const auto& w = c.Coefficients;
		const vec3 start = (p[1]->Start - p[0]->Start) * w.y + (p[2]->Start - p[0]->Start) * w.z
			+ (p[3]->Start - p[0]->Start) * w.w;
		const float separation2 = Square(start);
		if (separation2 < c.Gap * c.Gap)
		{
			lambda.Overlap = c.Gap - std::sqrt(separation2);
			RepairRows.push_back(kept - 1);
			for (uint32_t k = 0; k < 4; ++k)
				if (w[k] && p[k]->InvMass > 0.f)
					++(k < c.Split ? *this : *c.Other).RepairDegree[c.V[k]];
		}
		// Bound friction by the approach that loaded this contact. Two
		// opposing rows must not manufacture more static friction on each
		// iteration just by pushing their shared particle back and forth.
		lambda.Compression = std::max(0.f, ContactDepth(c, p) - lambda.Overlap);
		if (lambda.Compression == 0.f || HistorySlots.empty()) continue;
		const size_t mask = HistorySlots.size() - 1;
		for (size_t i = key & mask; HistorySlots[i] != Invalid; i = (i + 1) & mask)
		{
			const auto& old = History[HistorySlots[i]];
			if (old.OtherToken != c.Other->ContactToken || old.Split != c.Split || old.V != c.V
				|| old.Pressure <= 0.0f || std::abs(old.Gap - c.Gap) > 1e-5f || glm::dot(old.Normal, c.Normal) < 0.98f
				|| glm::any(glm::greaterThan(glm::abs(old.Coefficients - c.Coefficients), vec4(0.05f)))) continue;
			// Always require a fresh swept hit. Reuse pressure only while
			// compressed and cap it by this substep's admissible correction.
			// In particular there is no persistent tangential attachment.
			lambda.EffectiveInverseMass = ContactInverseMass(c.Coefficients,p);
			if (lambda.EffectiveInverseMass == 0.f) break;
			lambda.Normal = std::min(0.5f * old.Pressure, lambda.Compression / lambda.EffectiveInverseMass);
			for (int k = 0; k < 4; ++k)
				p[k]->X += c.Normal * (lambda.Normal * p[k]->InvMass * c.Coefficients[k]);
			break;
		}
	}
	Contacts.resize(kept);
}

// Run once after all coupled velocity constraints. Scaling the entire row
// by the busiest participating particle keeps the correction bounded in a
// sandwich and preserves the mass-weighted centre of both free sheets.
void State::RepairOverlaps()
{
	for (uint32_t i : RepairRows)
	{
		const auto& c = Contacts[i];
		const auto& lambda = ContactImpulses[i];
		Node* p[4];
		ContactNodes(*this, c, p);
		const float depth = std::min(lambda.Overlap, ContactDepth(c, p));
		if (depth <= 0.f) continue;
		const float inverse = lambda.EffectiveInverseMass < 0.f ? ContactInverseMass(c.Coefficients, p) : lambda.EffectiveInverseMass;
		if (inverse == 0.f) continue;
		uint32_t degree = 1;
		for (uint32_t k = 0; k < 4; ++k)
			if (c.Coefficients[k] && p[k]->InvMass > 0.f)
				degree = std::max(degree, (k < c.Split ? *this : *c.Other).RepairDegree[c.V[k]]);
		const vec3 delta = c.Normal * (depth / (inverse * degree));
		for (uint32_t k = 0; k < 4; ++k)
		{
			const vec3 shift = delta * (c.Coefficients[k] * p[k]->InvMass);
			p[k]->X += shift;
			p[k]->Start += shift;
		}
	}
}

void State::SaveContacts()
{
	HistorySlots.swap(CurrentSlots);
	History.resize(Contacts.size());
	for (size_t i = 0; i < Contacts.size(); ++i)
	{
		const auto& c = Contacts[i];
		const float pressure = ContactImpulses[i].Normal;
		History[i] = {c.Other->ContactToken, c.V, c.Coefficients, c.Normal, c.Split, pressure, c.Gap};
		if (c.Other != this && pressure > 0.0f)
		{
			++Mesh.LayerContacts;
			++c.Other->Mesh.LayerContacts;
		}
	}
}
