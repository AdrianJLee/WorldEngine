// The two pointer rays sweep a plane. Intersect it once with the displayed
// mesh, then resolve visibility on that one-dimensional screen interval.
// A thin fold between input samples still contributes both of its edges.
namespace Blade
{
	using glm::dvec3;
	using glm::dvec4;
	constexpr double Tolerance = 1.e-9;

	// Each wave includes the caller. Leave small garments on the original
	// serial path and bound wakeups even for heavily fragmented sheets.
	constexpr uint32_t MaxBlocks = 4;
	constexpr size_t SweepGrain = 4096;
	uint32_t SweepBlocks(size_t items)
	{
		if (items < 2*SweepGrain || !JobSystem::IsRunning() || !JobSystem::ParallelAllowed()) return 1;
		return uint32_t(std::min<size_t>({items/SweepGrain, MaxBlocks, size_t(JobSystem::WorkerCount())+1}));
	}

	struct Section
	{
		// Barycentric coordinates and view depths at the two ends of a
		// triangle section. W is the sweep width at that depth.
		dvec3 A, B;
		double Begin, End, Za, Zb, Wa, Wb;
		double First = 2., Last = -1.;
		uint32_t Face;

		double Fraction(double t) const
		{
			const double a = (t-Begin)*Wa, b = (End-t)*Wb;
			return std::clamp(a/(a+b),0.,1.);
		}
		double Depth(double t) const { return glm::mix(Za,Zb,Fraction(t)); }
		vec3 Weights(double t, const Fracture& edit, const uvec3& v, float thickness) const
		{
			// Preserve exact edge zeros so both adjacent faces request the
			// same material point from Fracture::Endpoint.
			dvec3 w = glm::mix(A,B,Fraction(t));
			dvec3 snap(1.e-6);
			if (std::min({w.x,w.y,w.z})>1.e-6)
			{
				// An interior tip closer to an edge than the material skin
				// would create an almost massless sliver. Never apply the
				// face-dependent tolerance to a shared boundary crossing.
				const dvec3 a(edit.Surface(v.x)), u = dvec3(edit.Surface(v.y))-a, r = dvec3(edit.Surface(v.z))-a;
				const double area = glm::length(glm::cross(u,r));
				if (area>1.e-12)
					snap = glm::clamp((.75*thickness/area)*dvec3(glm::length(r-u),glm::length(r),glm::length(u)),
						snap,dvec3(.12));
			}
			for (int k=0; k<3; ++k) if (w[k]<=snap[k]) w[k]=0.;
			return vec3(w/(w.x+w.y+w.z));
		}
	};

	// These weights still refer to the pre-split face. For a nearly
	// tangential crossing the nearest old corner may be several millimetres
	// along the blade yet indistinguishable perpendicular to it. Both
	// visible owners must agree before moving the shared crossing.
	struct Hit
	{
		uvec3 V;
		vec3 Start, Finish;
		double Begin, End, TipDepth;
		uint32_t Face;
	};

	void FollowEdges(const Fracture& edit, const std::vector<dvec4>& projected, std::vector<Hit>& hits)
	{
		if (edit.Pressure<.5f || !edit.Detail || !edit.Mesh.ViewHeight || !(edit.BladeRadius>0.f)) return;
		struct Crossing { size_t HitId; int Corner; bool Start; };
		std::unordered_map<uint64_t,Crossing> pending;
		for (size_t i=0; i<hits.size(); ++i)
		{
			auto& hit = hits[i];
			const auto& v = hit.V;
			for (bool start : {true,false})
			{
				auto& w = start ? hit.Start : hit.Finish;
				int k = 0;
				while (k<3 && w[k]!=0.f) ++k;
				if (k==3) continue;
				int a = (k+1)%3, b = (k+2)%3;
				if (w[a]<w[b] || (w[a]==w[b] && v[a]>v[b])) std::swap(a,b);
				if (w[b]<=0.f || std::max(v[a],v[b])<edit.OriginalCount ||
					!edit.LooseSample(v[a]) || !edit.LooseSample(v[b])) continue;
				const auto& p = projected[v[a]];
				const auto& q = projected[v[b]];
				const float reach = std::min(edit.BladeRadius,edit.Resolution(v[a]));
				if (!(p.y>=0. && p.z>=0. && p.y+p.z>Tolerance) || std::abs(p.x)>reach ||
					std::abs(p.w-q.w)*w[b]>reach) continue;
				const float r2 = Square(edit.Particles[v[a]].Rest-edit.Particles[v[b]].Rest)*w[b]*w[b];
				const float d2 = Square(edit.Surface(v[a])-edit.Surface(v[b]))*w[b]*w[b];
				// Ordinary Endpoint already welds inside the blade radius.
				// Never skip over a distant corner of a folded or stretched face.
				if (std::max(r2,d2)<=reach*reach || std::max(r2,d2)>4.f*reach*reach) continue;
				const auto [it,fresh] = pending.emplace(Key(v[a],v[b]),Crossing{i,a,start});
				if (fresh) continue;
				const auto& prior = it->second;
				auto& other = hits[prior.HitId];
				if (prior.Start==start || prior.HitId==i || other.V[prior.Corner]!=v[a]) continue;
				auto& left = start ? other : hit;
				auto& right = start ? hit : other;
				const double t = p.y/(p.y+p.z);
				if (std::abs(left.End-right.Begin)>1.e-6 || t<left.Begin || t>right.End) continue;
				auto position = [&](const Hit& h, const vec3& weights)
				{
					return edit.Surface(h.V.x)*weights.x+edit.Surface(h.V.y)*weights.y+edit.Surface(h.V.z)*weights.z;
				};
				vec2 from, crossing, to, corner;
				if (!edit.ScreenPoint(position(left,left.Start),from) ||
					!edit.ScreenPoint(position(left,left.Finish),crossing) ||
					!edit.ScreenPoint(position(right,right.Finish),to) || !edit.ScreenPoint(edit.Surface(v[a]),corner)) continue;
				const float pixels2 = 4.f*edit.Pressure*edit.Pressure;
				// In both directions bound the distance to the corresponding
				// segment. This also protects a sharp, visible fold where the
				// two pointer rays alone would suggest a straight line.
				if (t<=left.End)
				{
					if (edit.SegmentDistance2(corner,from,crossing)>pixels2 ||
						edit.SegmentDistance2(crossing,corner,to)>pixels2) continue;
				}
				else if (edit.SegmentDistance2(corner,crossing,to)>pixels2 ||
					edit.SegmentDistance2(crossing,from,corner)>pixels2) continue;
				// No occlusion gap and no reversal. The next crossing can
				// slide only up to this one, preserving sweep order.
				left.End = right.Begin = t;
				auto& twin = prior.Start ? other.Start : other.Finish;
				w = twin = vec3(0.f);
				w[a] = twin[prior.Corner] = 1.f;
			}
		}
	}

	struct Plane
	{
		dvec3 Origin, Across, Normal, Forward;
		double Base[2], Slope[2];
		struct Stop { double Begin, Depth; };
		std::vector<Stop> Limits;

		bool Set(const ClothBladeRay* rays, size_t count, const vec3* tip)
		{
			const auto& first = rays[0];
			const auto& last = rays[count-1];
			Origin = dvec3(last.Origin);
			dvec3 a(first.Origin), b(first.Direction), d(last.Direction);
			const bool parallel = glm::length(b-d)<1.e-7;
			if (tip)
			{
				if (parallel) a = dvec3(*tip)-b*glm::dot(dvec3(*tip)-a,b);
				else b = glm::normalize(dvec3(*tip)-a);
			}
			// Near-plane origins are not necessarily equal. In a resumed
			// stroke the plane must contain the moving tip and the entire
			// final ray, even if the previous near point is now off-plane.
			const dvec3 edge = tip ? Origin-dvec3(*tip) : (parallel ? Origin-a : d-b);
			const dvec3 n = glm::cross(d,edge);
			if (!(glm::length(n)>1.e-10)) return false;
			Normal = glm::normalize(n);
			Forward = glm::normalize(b+d-Normal*glm::dot(Normal,b+d));
			Across = glm::cross(Normal,Forward);
			if (!(glm::dot(b,Forward)>1.e-6 && glm::dot(d,Forward)>1.e-6)) return false;
			Slope[0] = glm::dot(b,Across)/glm::dot(b,Forward);
			Slope[1] = glm::dot(d,Across)/glm::dot(d,Forward);
			Base[0] = glm::dot(a-Origin,Across)-Slope[0]*glm::dot(a-Origin,Forward);
			Base[1] = 0.;

			// Each sample owns the interval halfway to its neighbours. A
			// finite blocker next to open sky must not be lerped with 1e30.
			double previous = 0.;
			for (size_t i=0; i<count; ++i)
			{
				const auto& ray = rays[i];
				const dvec3 v(ray.Direction), p = dvec3(ray.Origin)-Origin;
				const double cosine = glm::dot(v,Forward);
				if (!(cosine>1.e-6)) return false;
				double t = double(i)/(count-1);
				if (!tip && i && i+1<count)
				{
					const double x = parallel ? glm::dot(p,Across)-Slope[0]*glm::dot(p,Forward) : glm::dot(v,Across)/cosine;
					const double lo = parallel ? Base[0] : Slope[0], hi = parallel ? Base[1] : Slope[1];
					if (hi-lo>1.e-10) t = std::clamp((x-lo)/(hi-lo),previous,1.);
				}
				const double limit = ray.Limit==0.f ? -1. : glm::dot(p,Forward)+ray.Limit*cosine;
				if (Limits.empty() || limit!=Limits.back().Depth) Limits.push_back({.5*(previous+t),limit});
				previous = t;
			}
			return true;
		}

		double Height(const dvec3& p) const
		{
			const double h = glm::dot(p,Normal);
			return std::abs(h)<1.e-7 ? 0. : h;
		}

		dvec4 Project(const vec3& point) const
		{
			const dvec3 p = dvec3(point)-Origin;
			const double x = glm::dot(p,Across), z = glm::dot(p,Forward);
			return {Height(p),x-Base[0]-Slope[0]*z,Base[1]+Slope[1]*z-x,z};
		}

		// Clip a face first to the blade plane, then to the two extreme
		// pointer rays. Interpolate only barycentrics, never artist UVs.
		static bool Intersect(const dvec4* p, double begin, Section& out)
		{
			dvec3 w[3];
			int count = 0;
			for (int k=0; k<3; ++k)
			{
				const int j = (k+1)%3;
				if (p[k].x==0.)
				{
					w[count] = dvec3(0.);
					w[count++][k] = 1.;
				}
				else if (p[k].x*p[j].x<0.)
				{
					const double t = p[k].x/(p[k].x-p[j].x);
					w[count] = dvec3(0.);
					w[count][k] = 1.-t;
					w[count++][j] = t;
				}
			}
			if (count!=2) return false;
			auto at = [&](const dvec3& v) { return p[0]*v.x+p[1]*v.y+p[2]*v.z; };
			const dvec4 a = at(w[0]), b = at(w[1]);
			double lo = 0., hi = 1.;
			for (int k=1; k<4; ++k)
			{
				if (a[k]<0. && b[k]<0.) return false;
				if (a[k]<0.) lo = std::max(lo,a[k]/(a[k]-b[k]));
				if (b[k]<0.) hi = std::min(hi,a[k]/(a[k]-b[k]));
			}
			if (lo>=hi) return false;
			const dvec4 u = glm::mix(a,b,lo), v = glm::mix(a,b,hi);
			out.Wa = u.y+u.z;
			out.Wb = v.y+v.z;
			if (std::min(out.Wa,out.Wb)<1.e-10) return false;
			out.A = glm::mix(w[0],w[1],lo);
			out.B = glm::mix(w[0],w[1],hi);
			out.Za = u.w;
			out.Zb = v.w;
			out.Begin = std::clamp(u.y/out.Wa,0.,1.);
			out.End = std::clamp(v.y/out.Wb,0.,1.);
			if (out.End<out.Begin)
			{
				std::swap(out.Begin,out.End);
				std::swap(out.Wa,out.Wb);
				std::swap(out.Za,out.Zb);
				std::swap(out.A,out.B);
			}
			return out.End-std::max(begin,out.Begin)>Tolerance;
		}

		// Intersect the actual swept plane with each other garment once.
		// A thin strip can fit entirely between two visibility samples.
		// These intervals constrain depth only and have no editable face.
		void Occlusion(const std::vector<BladeOccluder>& meshes, std::vector<Section>& spans) const
		{
			std::vector<dvec4> points;
			for (const auto& mesh : meshes)
			{
				const dvec3 center = .5*(dvec3(mesh.Min)+dvec3(mesh.Max));
				const dvec3 extent = .5*(dvec3(mesh.Max)-dvec3(mesh.Min));
				if (std::abs(glm::dot(center-Origin,Normal))>glm::dot(extent,glm::abs(Normal))+1.e-7) continue;
				points.clear();
				points.reserve(mesh.Positions.size());
				for (const auto& v : mesh.Positions) points.push_back(Project(v));
				for (size_t i=0; i+2<mesh.Indices.size(); i+=3)
				{
					const auto* v = mesh.Indices.data()+i;
					const dvec4 p[] = {points[v[0]],points[v[1]],points[v[2]]};
					Section s;
					if (!Intersect(p,0.,s)) continue;
					s.Face = Invalid;
					spans.push_back(s);
				}
			}
		}

		double Visible(std::vector<Section>& sections, double begin, float radius) const
		{
			std::vector<double> knots {begin,1.};
			for (const auto& s : sections)
			{
				if (s.Begin>begin) knots.push_back(s.Begin);
				knots.push_back(s.End);
			}
			for (const auto& cap : Limits) if (cap.Begin>begin) knots.push_back(cap.Begin);
			std::sort(knots.begin(),knots.end());
			std::sort(sections.begin(),sections.end(),[](const auto& a, const auto& b) { return a.Begin<b.Begin; });
			size_t next = 0, cap = 0;
			std::vector<Section*> active;
			for (size_t i=1; i<knots.size(); ++i)
			{
				const double a = knots[i-1], b = knots[i], mid = .5*(a+b);
				if (b-a<=Tolerance) continue;
				while (cap+1<Limits.size() && Limits[cap+1].Begin<=mid) ++cap;
				while (next<sections.size() && sections[next].Begin<=mid) active.push_back(&sections[next++]);
				active.erase(std::remove_if(active.begin(),active.end(),[&](auto* s) { return s->End<=mid; }),active.end());
				if (active.empty() || Limits[cap].Depth<=0.) continue;
				auto ceiling = [&](double t)
				{
					double z = std::numeric_limits<double>::max();
					double blocker = Limits[cap].Depth;
					for (const auto* s : active)
					{
						double& depth = s->Face==Invalid ? blocker : z;
						depth = std::min(depth,s->Depth(t));
					}
					const double slope = glm::mix(Slope[0],Slope[1],t);
					return std::min(blocker-1.e-7,z+radius/std::sqrt(1.+slope*slope)+1.e-7);
				};
				const double za = ceiling(a), zb = ceiling(b), zm = ceiling(mid);
				for (auto* s : active)
				{
					if (s->Face==Invalid) continue;
					// Locate band crossings inside a face, including a fold
					// passing from behind the blade into the cutting radius.
					auto interval = [&](double lo, double hi, bool left, bool right)
					{
						if (!left && !right) return true;
						if (left!=right)
						{
							double x=lo, y=hi;
							for (int k=0; k<24; ++k)
							{
								const double t = .5*(x+y);
								if ((s->Depth(t)<=ceiling(t))==left) x=t; else y=t;
							}
							if (left) hi=x; else lo=y;
						}
						if (hi-lo<=Tolerance) return true;
						// Fracture embeds one interval per face per pass. A
						// second visible island needs the new child triangles,
						// never a seam across the occluded part of the face.
						if (s->Last>=0. && lo-s->Last>Tolerance) return false;
						s->First = std::min(s->First,lo);
						s->Last = hi;
						return true;
					};
					const bool center = s->Depth(mid)<=zm;
					if (!interval(a,mid,s->Depth(a)<=za,center)) return a;
					if (!interval(mid,b,center,s->Depth(b)<=zb)) return mid;
				}
			}
			return 1.;
		}
	};
}

uint32_t State::CutSurfaceStroke(const ClothBladeRay* rays, size_t count, float radius,
	bool resume, const std::vector<vec3>* displayed, const std::vector<BladeOccluder>& occluders)
{
	const auto previous = BladeTip<Mesh.Resting.size() && Mesh.Resting[BladeTip]==2 ? Invalid : BladeTip;
	BladeTip = Invalid;
	const auto& first = rays[0];
	if (std::none_of(rays,rays+count,[](const auto& r) { return r.Limit>0.f; })) return 0;
	const auto& lastRay = rays[count-1];
	if (Square(first.Direction-lastRay.Direction)<1.e-14f &&
		Square(glm::cross(first.Origin-lastRay.Origin,lastRay.Direction))<1.e-14f)
	{
		if (resume && first.Limit>0.f && lastRay.Limit>0.f) BladeTip = previous;
		return 0;
	}
	const vec3* tip = nullptr;
	if (resume && BladeTopology==Mesh.TopologyRevision && previous<Mesh.Particles.size())
	{
		const vec3& p = displayed ? (*displayed)[previous] : Mesh.Particles[previous].Position;
		const vec3 delta = p-first.Origin;
		const float depth = glm::dot(delta,first.Direction);
		// A stationary pointer can outlive the contact. Never redirect a
		// short stroke to a tip that has fallen outside the blade footprint.
		const float reach = std::max({1.e-5f,Thickness,radius});
		if (depth>0.f && depth<first.Limit && Square(delta-first.Direction*depth)<=reach*reach) tip=&p;
	}
	Blade::Plane plane;
	if (!plane.Set(rays,count,tip)) return 0;
	// Do not copy particle, damage and constraint data for a miss.
	std::unique_ptr<Fracture> staged;
	auto& projected = BladeProjection;
	const size_t vertices = Mesh.Particles.size();
	const auto point = [&](size_t i) -> const vec3& {
		return displayed ? (*displayed)[i] : Mesh.Particles[i].Position;
	};
	auto& sides = BladeSides;
	sides.clear();
	if (vertices < Blade::SweepGrain)
	{
		projected.clear();
		if (projected.capacity()<vertices) projected.reserve(vertices+vertices/2);
		for (size_t i=0; i<vertices; ++i) projected.push_back(plane.Project(point(i)));
	}
	else
	{
		// A long cut history adds many distant vertices. Keep just the two
		// strict half-space bits until a face can actually cross the plane.
		// An exactly snapped point has neither bit and never excludes a face.
		sides.resize(vertices);
		const uint32_t batches = Blade::SweepBlocks(vertices);
		const auto classify = [&](uint32_t block) {
			const size_t end = vertices*(block+1)/batches;
			for (size_t i=vertices*block/batches; i<end; ++i)
			{
				const double h = plane.Height(glm::dvec3(point(i))-plane.Origin);
				sides[i] = uint8_t((h>0.) | ((h<0.)<<1));
			}
		};
		if (batches==1) classify(0);
		else RunBlocks(batches,classify);
	}
	std::vector<Blade::Section> sections, blockers;
	std::vector<Blade::Hit> hits;
	plane.Occlusion(occluders,blockers);
	std::vector<CutFace> cuts;
	std::vector<uint32_t> output;
	double nearest = std::numeric_limits<double>::max();
	uint32_t nextTip = Invalid;
	for (double begin=0.; begin<1.; )
	{
		const auto& source = staged ? staged->Triangles : Mesh.Indices;
		sections.clear();
		const size_t faceCount = source.size()/3;
		const auto collect = [&](size_t firstFace, size_t endFace, std::vector<Blade::Section>& out)
		{
			if (!sides.empty())
			{
				for (size_t face=firstFace; face<endFace; ++face)
				{
					const auto* v = source.data()+3*face;
					if (sides[v[0]] & sides[v[1]] & sides[v[2]]) continue;
					if (v[0]<Mesh.Resting.size() && Mesh.Resting[v[0]]==2) continue;
					const glm::dvec4 p[] = {
						plane.Project(point(v[0])),plane.Project(point(v[1])),plane.Project(point(v[2]))};
					Blade::Section s;
					if (!plane.Intersect(p,begin,s)) continue;
					s.Face = uint32_t(face);
					out.push_back(s);
				}
				return;
			}
			for (size_t face=firstFace; face<endFace; ++face)
			{
				if (staged && !staged->Editable[staged->Parents[face]]) continue;
				const auto* v = source.data()+3*face;
				if (!staged && v[0]<Mesh.Resting.size() && Mesh.Resting[v[0]]==2) continue;
				const auto& a = projected[v[0]];
				const auto& b = projected[v[1]];
				const auto& c = projected[v[2]];
				if ((a.x>0. && b.x>0. && c.x>0.) || (a.x<0. && b.x<0. && c.x<0.)) continue;
				const glm::dvec4 p[] = {a,b,c};
				Blade::Section s;
				if (!plane.Intersect(p,begin,s)) continue;
				s.Face = uint32_t(face);
				out.push_back(s);
			}
		};
		const uint32_t blocks = staged ? 1 : Blade::SweepBlocks(faceCount);
		if (blocks == 1) collect(0,faceCount,sections);
		else
		{
			// Threads own contiguous source ranges. Equal-depth sections
			// must reach Visible in the exact serial order, including ties.
			struct alignas(64) Batch { std::vector<Blade::Section> Spans; };
			std::array<Batch,Blade::MaxBlocks-1> tail;
			RunBlocks(blocks,[&](uint32_t i) {
				collect(faceCount*i/blocks,faceCount*(i+1)/blocks,i ? tail[i-1].Spans : sections);
			});
			// A short stroke often intersects just one range.
			for (uint32_t i=1; sections.empty() && i<blocks; ++i) sections.swap(tail[i-1].Spans);
			size_t total = sections.size();
			for (uint32_t i=1; i<blocks; ++i) total += tail[i-1].Spans.size();
			sections.reserve(total);
			for (uint32_t i=1; i<blocks; ++i)
			{
				const auto& spans = tail[i-1].Spans;
				sections.insert(sections.end(),spans.begin(),spans.end());
			}
		}
		if (sections.empty()) break;
		for (const auto& blocker : blockers)
			if (blocker.End>begin) sections.push_back(blocker);
		const double end = plane.Visible(sections,begin,radius);
		if (!(end>begin)) return 0;
		if (std::none_of(sections.begin(),sections.end(),[](const auto& s) { return s.Last>s.First; })) break;
		if (!staged)
		{
			// Include every possible later visibility interval, even ones
			// hidden behind a nearer fold during this pass. Remap the first
			// sweep's face ids to the ordered local patch just once.
			std::vector<uint8_t> editable(source.size()/3,0);
			for (const auto& s : sections) if (s.Face!=Invalid) editable[s.Face] = 1;
			staged = std::make_unique<Fracture>(*this,std::move(editable),radius,displayed);
			if (!sides.empty())
			{
				// Only the local patch and its full boundary fan can appear in
				// FollowEdges or later visibility passes. Refresh each original
				// corner once, before appending projections of new material IDs.
				if (projected.capacity()<vertices) projected.reserve(vertices+vertices/2);
				projected.resize(vertices,glm::dvec4(0.));
				for (uint32_t v : staged->Triangles)
					if (sides[v]!=4)
					{
						projected[v] = plane.Project(point(v));
						sides[v] = 4;
					}
				sides.clear();
			}
			const auto& faces = staged->OriginalFaces;
			for (auto& s : sections) if (s.Face!=Invalid)
				s.Face = uint32_t(std::lower_bound(faces.begin(),faces.end(),s.Face)-faces.begin());
		}
		auto& edit = *staged;
		cuts.assign(edit.Triangles.size()/3,{});
		edit.Samples.clear();
		hits.clear();
		// Visibility and perspective use the original interval. Keep the
		// true end depth separately when choosing the resumed stroke tip.
		for (const auto& s : sections)
		{
			const double last = std::min(s.Last,end);
			if (last-s.First<=Blade::Tolerance) continue;
			const auto* f = edit.Triangles.data()+3*s.Face;
			const uvec3 v(f[0],f[1],f[2]);
			const double depth = last>=1.-Blade::Tolerance ? s.Zb : std::numeric_limits<double>::max();
			hits.push_back({v,s.Weights(s.First,edit,v,Thickness),s.Weights(last,edit,v,Thickness),s.First,last,depth,s.Face});
		}
		Blade::FollowEdges(edit,projected,hits);
		bool hit = false;
		for (const auto& h : hits)
		{
			auto& cut = cuts[h.Face];
			if (edit.Embed(cut,h.V,h.Start,h.Finish,Thickness)) hit = true;
			if (cut.B.Id!=Invalid && h.TipDepth<nearest)
			{
				nextTip = cut.B.Id;
				nearest = h.TipDepth;
			}
		}
		if (hit)
		{
			edit.SplitSeams();
			if (!edit.Valid || !edit.Subdivide(edit.Triangles,cuts,output)) return 0;
			edit.Triangles.swap(output);
			if (end<1.)
				for (size_t k=projected.size(); k<edit.Particles.size(); ++k)
					projected.push_back(plane.Project(edit.Surface(uint32_t(k))));
		}
		begin = end;
	}
	if (!staged || !staged->KeepInteriorSeams() || staged->Seams.empty())
	{
		if (tip && nextTip==previous) BladeTip = previous;
		return 0;
	}
	const auto separated = uint32_t(staged->Seams.size());
	if (!staged->Commit(*this)) return 0;
	Rebuild(Density,true);
	BladeTip = nextTip;
	BladeTopology = Mesh.TopologyRevision;
	return separated;
}
