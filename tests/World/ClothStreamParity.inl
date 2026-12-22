	// Compare shader inputs in material space. Only the order of complete
	// triangles may differ. Never sort the three corners within a triangle.
	using DisplayTriangle = std::array<uint32_t,12>;
	std::vector<DisplayTriangle> DisplayTriangles(const ClothDeformer::Topology& mesh,
		const std::vector<uint32_t>* sources = nullptr)
	{
		CHECK(mesh.Detail==1 && !mesh.Indices.empty() && mesh.Indices.size()%3==0);
		std::vector<DisplayTriangle> result(mesh.Indices.size()/3);
		for (size_t i=0; i<mesh.Indices.size(); ++i)
		{
			const auto& s = mesh.Samples.at(mesh.Indices[i]);
			auto* corner = result[i/3].data()+4*(i%3);
			for (int k=0; k<3; ++k) corner[k] = sources ? sources->at(s[k]) : s[k];
			corner[3] = s.w; // barycentrics, seam, rim side, tear and fibre seed
		}
		std::sort(result.begin(),result.end());
		return result;
	}

	// Drive the solver through the same supported linen cut as the dust
	// visibility test. Reuse the actual output and snapshot across the fade.
	void CheckRetiredStream()
	{
		using namespace ClothDeformer;
		using glm::vec3;
		const auto data = Read("cloth/curtain.wcloth");
		const size_t base = 3*(data.Indices.size()/6);
		std::vector<ClothParticle> p(3);
		for (size_t k=0; k<3; ++k)
		{
			const auto& source = data.Vertices.at(data.Indices.at(base+k));
			p[k].Rest = source.Position;
			p[k].UV = source.UV;
			p[k].Weights = source.Weights;
			CHECK(p[k].Weights.Pin==0.f);
		}
		const auto centre = (p[0].Rest+p[1].Rest+p[2].Rest)/3.f;
		const auto normal = glm::normalize(glm::cross(p[1].Rest-p[0].Rest,p[2].Rest-p[0].Rest));
		const vec3 x = glm::normalize(p[1].Rest-p[0].Rest), z = glm::cross(x,normal);
		const float shell = data.Fabric.Thickness, span = glm::distance(p[2].Rest,p[1].Rest);
		ClothCollider table;
		table.Kind = ClothColliderKind::Box;
		table.OldA = table.A = {0,.775f,0};
		table.OldRotation = table.Rotation = glm::angleAxis(.235f,vec3(0,1,0));
		table.HalfExtents = {.59f,.045f,.59f};
		table.Friction = .65f;
		for (auto& v : p)
		{
			const vec3 d = v.Rest-centre;
			v.Position = {glm::dot(d,x),.835f,glm::dot(d,z)};
			v.Target = v.PreviousTarget = v.Position;
		}
		ClothStep step;
		step.Material = data.Fabric;
		step.Colliders.push_back(table);
		ClothSolver s;
		CHECK(s.Initialize(p,{0,1,2},data.Fabric));
		const vec3 tip = p[0].Position;
		const vec3 a = glm::normalize(p[1].Position-tip), b = glm::normalize(p[2].Position-tip);
		CHECK(s.Cut(tip+1.25f*shell*a,tip+1.25f*shell*b,shell)>0);
		const auto it = std::find(s.Indices.begin(),s.Indices.end(),0u);
		CHECK(it!=s.Indices.end());
		const size_t face = 3*(size_t(it-s.Indices.begin())/3);
		for (int k=0; k<3; ++k)
			s.Particles[s.Indices[face+k]].Velocity = -glm::normalize(a+b)*(span/(12.f*Dt));
		s.Performance.DustDelay = 6.f*Dt;
		ClothSolver* solvers[] = {&s};
		ClothStep* steps[] = {&step};
		const auto tick = [&] { ClothSolver::Advance(solvers,steps,1,Dt); };
		for (int i=0; i<180 && s.SleepingFragments<2; ++i) tick();
		CHECK(s.SleepingFragments==2 && s.Resting.at(0)==1 && s.Resting.at(1)==1);

		UnitPatches patches;
		Scratch scratch;
		Topology edited;
		bool refreshed = false;
		const auto compare = [&] {
			ClothFrame f;
			f.Indices = s.Indices;
			f.EdgeDamage = s.EdgeDamage;
			f.Resting = s.Resting;
			f.RecycledFragments = s.RecycledFragments;
			f.CutSegments = s.CutSegments;
			for (const auto& v : s.Particles) f.Positions.push_back(v.Position);
			Topology full;
			CHECK(Build(f,1,full) && BuildEdited(f,edited,scratch,patches));
			CHECK(DisplayTriangles(full)==DisplayTriangles(edited));
			if (f.RecycledFragments && !refreshed)
			{
				CHECK(RefreshEdited(f,edited,scratch,patches));
				CHECK(edited.Layout!=patches.Layout);
				refreshed = true;
			}
			for (uint32_t index : edited.Indices)
			{
				const auto& sample = edited.Samples.at(index);
				for (int k=0; k<3; ++k) CHECK(f.Resting.at(sample[k])!=2);
			}
			return edited.Indices.size();
		};
		const auto intact = compare();
		CHECK(!patches.ReusedFaces);
		// Orthographic top view, looking down at the support, with an
		// image two edge lengths wide per pixel. Both pieces are subpixel.
		s.ViewHeight = 1440;
		const float scale = 1.f/(span*float(s.ViewHeight));
		const float depth = 1.f/(8.f*span-shell);
		s.ViewProjection = glm::mat4({scale,0,0,0},{0,0,-depth,0},{0,-scale,0,0},
			{0,0,(table.A.y+4.f*span-shell)*depth,1});
		for (int i=0; i<17; ++i) tick();
		CHECK(!s.RecycledFragments && s.Dust.at(0).w>0.f && s.Dust.at(0).w<1.f);
		CHECK(compare()==intact && patches.ReusedFaces==s.Indices.size()/3);
		for (int i=0; i<48 && !s.RecycledFragments; ++i) tick();
		CHECK(s.RecycledFragments==1 && s.SleepingFragments==1 && s.Resting.at(0)==2 && s.Resting.at(1)==1);
		const auto visible = compare();
		CHECK(refreshed && visible<intact && patches.ReusedFaces>0 && patches.SurfaceCount==s.Indices.size()-3);
		CHECK(compare()==visible && patches.ReusedFaces*3==patches.SurfaceCount);
	}

	void CheckStreamRoots(const ClothDeformer::Topology& full, const ClothDeformer::Topology& edited,
		size_t prefix, size_t controls)
	{
		CHECK(prefix<=controls && controls<=edited.Samples.size() && full.Samples.size()==edited.Samples.size());
		CHECK(std::equal(full.Samples.begin(),full.Samples.begin()+prefix,edited.Samples.begin()));
		if (!edited.Layout) return;
		// New roots can occupy free display addresses after the captured
		// prefix. Verify every root, including unused/retired controls.
		std::vector<uint8_t> seen(controls,0);
		for (const auto& s : edited.Samples)
			if (!s.w)
			{
				CHECK(s.x<seen.size() && !seen[s.x] && s==full.Samples.at(s.x));
				seen[s.x]=1;
			}
		CHECK(std::find(seen.begin(),seen.end(),uint8_t(0))==seen.end());
	}

	// Compare each slot with an independent, unpaged pack of the published
	// curtain. Applying only the planned writes must restore all 80 bytes.
	void CheckControlSlots(const ClothFrame& cut, size_t prefix, const ClothDeformer::Topology& detailed)
	{
		using namespace ClothDeformer;
		constexpr size_t width = ControlPages::Width;
		ControlPages pages;
		ControlPages::GLRanges ranges;
		std::vector<Control> staged, expected;
		std::array<std::vector<Control>,3> slots;
		std::array<uint64_t,3> versions {};
		size_t writes = 0;
		const auto stage = [&](const ClothFrame& frame) {
			Pack(frame,0,expected);
			Pack(frame,0,staged,nullptr,true,&pages);
		};
		const auto upload = [&](size_t index) {
			auto& slot = slots[index];
			slot.resize(staged.size());
			writes = pages.PlanGLUploads(staged.size(),versions[index],ranges);
			CHECK(writes<=ranges.size());
			size_t sent = 0;
			for (size_t i=0; i<writes; ++i)
			{
				const auto span = ranges[i];
				CHECK(span.x<span.y && span.y<=slot.size() && (!i || ranges[i-1].y<span.x));
				std::copy_n(staged.data()+span.x,span.y-span.x,slot.data()+span.x);
				sent += span.y-span.x;
			}
			CHECK(slot.size()==expected.size() && !std::memcmp(slot.data(),expected.data(),slot.size()*sizeof(Control)));
			versions[index] = pages.Version;
			return sent;
		};

		const size_t count = cut.Positions.size();
		stage(cut);
		for (size_t i=0; i<slots.size(); ++i) CHECK(upload(i)==count && writes==1);
		stage(cut);
		CHECK(!upload(0) && !writes);
		auto edited = cut;
		edited.Weights.at(width).Thickness *= .5f;
		edited.Tangents.at(3*width).w *= -1.f;
		edited.Positions.back().y -= cut.Thickness;
		stage(edited);
		const size_t local = 3*width + 1 + (count-1)%width;
		// Leave a plan unsubmitted, use another slot, then pack the same
		// values again. A fresh page comparison alone would lose the edit.
		CHECK(pages.PlanGLUploads(count,versions[0],ranges)==2);
		CHECK(upload(1)==local && writes==2);
		stage(edited);
		CHECK(upload(0)==local && writes==2);
		stage(cut);
		CHECK(upload(2)==local && writes==2); // skipped both edits before undo
		CHECK(upload(1)==local && upload(0)==local);

		// Shrink to the first cut, then regrow through a partial last page.
		edited = cut;
		edited.Positions.resize(prefix);
		stage(edited);
		CHECK(!upload(1));
		stage(cut);
		CHECK(upload(1)==count-(prefix/width)*width);
		versions[0] = 0; // buffer replaced while the other slots stay live
		slots[0].clear();
		CHECK(upload(0)==count && writes==1);
		pages.Changed.clear(); // preview/paint bypassed the direct stream
		Pack(cut,6,staged);
		slots[2] = staged;
		versions[2] = 0;
		stage(cut);
		for (size_t i=0; i<slots.size(); ++i) CHECK(upload(i)==count && writes==1);

		// Expand actual display corners so the stream can exceed the GL
		// budget even with 16 KiB gaps. Move selected corners by one shell.
		ClothFrame corners;
		for (uint32_t id : detailed.Indices)
			corners.Positions.push_back(cut.Positions.at(detailed.Samples.at(id).x));
		stage(corners);
		upload(0);
		const auto scatter = [&](size_t stride) {
			for (size_t i=0; i<=ranges.size(); ++i)
				corners.Positions.at(i*stride*width).y -= cut.Thickness;
			stage(corners);
			return upload(0);
		};
		// Four clean pages per gap exceed the first pass's 4 KiB. The
		// coarser pass bridges them, without sending the whole garment.
		CHECK(scatter(5)==(ranges.size()*5+1)*width && writes==1);
		CHECK(scatter(14)==corners.Positions.size() && writes==1);
	}

	// Replay the two real strokes through the layered curtain. The snapshot
	// contains the first stroke's triangles and damage in component order.
	void CheckRootSlots(const ClothFrame& cut, const ClothDeformer::UnitPatches& snapshot)
	{
		using namespace ClothDeformer;
		const size_t prefix = snapshot.Owner.size();
		ClothFrame undo;
		undo.Positions.assign(cut.Positions.begin(),cut.Positions.begin()+prefix);
		for (const auto& face : snapshot.Faces)
			for (int k=0; k<3; ++k)
			{
				undo.Indices.push_back(face[k]);
				undo.EdgeDamage.push_back(uint8_t(face.w>>(8*k)));
			}
		// Reverse face visitation on just the affected plies. Keep each
		// triangle's winding and flags. Hem neighbour order must change.
		auto reordered = undo;
		for (size_t g=0; g<snapshot.Resident.size(); ++g)
		{
			size_t a = snapshot.Offsets[g].x, b = snapshot.Offsets[g+1].x;
			if (a==b || snapshot.Reuse[snapshot.Faces[a].x]) continue;
			while (a+1<b)
			{
				--b;
				for (int k=0; k<3; ++k)
				{
					std::swap(reordered.Indices[3*a+k],reordered.Indices[3*b+k]);
					std::swap(reordered.EdgeDamage[3*a+k],reordered.EdgeDamage[3*b+k]);
				}
				++a;
			}
		}

		Scratch scratch;
		Topology edited;
		UnitPatches patches;
		std::array<Topology,3> slots;
		CHECK(BuildEdited(undo,edited,scratch,patches) && !edited.Layout);
		const auto layout = patches.Layout;
		const auto check = [&](const ClothFrame& frame, size_t index) {
			Topology full;
			CHECK(Build(frame,1,full) && BuildEdited(frame,edited,scratch,patches));
			CHECK(layout && edited.Layout==layout && patches.Layout==layout);
			CheckStreamRoots(full,edited,prefix,frame.Positions.size());
			CHECK(DisplayTriangles(full)==DisplayTriangles(edited));
			auto& slot = slots[index];
			size_t last = 0, keptRoots = 0;
			for (auto span : patches.FixedSamples)
			{
				CHECK((!last || last<span.x) && span.x<span.y && span.y<=edited.Samples.size());
				last = span.y;
				for (size_t i=span.x; i<span.y && i<prefix; ++i)
				{
					CHECK(patches.Resident[patches.Owner[i]]);
					++keptRoots;
				}
				// The renderer may only skip words still present in this
				// particular slot, independently of the preceding frame.
				if (slot.Layout==layout)
				{
					CHECK(span.y<=slot.Samples.size());
					CHECK(std::equal(slot.Samples.begin()+span.x,slot.Samples.begin()+span.y,
						edited.Samples.begin()+span.x));
				}
			}
			CHECK(keptRoots>0);
			slot = edited;
		};
		check(undo,0);
		CHECK(patches.FixedSamples.size()==1 && patches.FixedSamples.front()==glm::uvec2(0,uint32_t(edited.Samples.size())));
		check(reordered,1);
		CHECK(!std::equal(edited.Samples.begin(),edited.Samples.begin()+prefix,slots[0].Samples.begin()));
		check(cut,2);
		const auto resident = patches.Resident;
		check(undo,0);
		CHECK(patches.Resident==resident);
		check(undo,1);
		check(undo,2);
		check(cut,0);
		auto invalid = undo;
		invalid.Indices.front() = uint32_t(invalid.Positions.size());
		CHECK(!BuildEdited(invalid,edited,scratch,patches));
		CHECK(edited.Layout==layout && edited.Samples==slots[0].Samples && edited.Indices==slots[0].Indices);
		edited.Samples.clear(); // Same layout tag, no surviving CPU samples.
		check(reordered,1);
		CHECK(Build(cut,2,edited,scratch) && !edited.Layout);
		CheckControlSlots(cut,prefix,edited);
		slots[2]=edited;
		check(undo,2);
		check(cut,0);
	}

	uint32_t CheckEditedStream(const ClothFrame& frame, ClothDeformer::UnitPatches& patches, bool thin = false)
	{
		static const bool checkedRetirement = (CheckRetiredStream(),true);
		(void)checkedRetirement;
		using namespace ClothDeformer;
		Scratch fullScratch, editedScratch;
		fullScratch.ThinRims = editedScratch.ThinRims = thin;
		Topology full, edited;
		CHECK(Build(frame,1,full,fullScratch) && BuildEdited(frame,edited,editedScratch,patches));
		CHECK(full.Samples.size()==edited.Samples.size() && full.Indices.size()==edited.Indices.size());
		CHECK(frame.Resting.size()==frame.Positions.size() && frame.EdgeDamage.size()==frame.Indices.size());
		const size_t prefix = edited.Layout ? patches.Owner.size() : frame.Positions.size();
		CheckStreamRoots(full,edited,prefix,frame.Positions.size());
		if (edited.Layout)
		{
			if (prefix<frame.Positions.size() && patches.ReusedFaces*3<patches.SurfaceCount)
				CheckRootSlots(frame,patches);
			CHECK(DisplayTriangles(full)==DisplayTriangles(edited));
			const auto last = edited;
			CHECK(BuildEdited(frame,edited,editedScratch,patches));
			CHECK(last.Layout==edited.Layout && last.Samples==edited.Samples && last.Indices==edited.Indices);
			auto refreshed = patches;
			auto next = edited;
			CHECK(RefreshEdited(frame,next,editedScratch,refreshed));
			CHECK(next.Layout==last.Layout && next.Samples==last.Samples && next.Indices==last.Indices);
			CHECK(refreshed.Layout!=next.Layout && refreshed.FixedSamples==patches.FixedSamples &&
				refreshed.FixedIndices==patches.FixedIndices && !RefreshEdited(frame,next,editedScratch,refreshed));
			CHECK(BuildEdited(frame,next,editedScratch,refreshed));
			CHECK(next.Layout==refreshed.Layout && refreshed.ReusedFaces*3==refreshed.SurfaceCount);
			CHECK(DisplayTriangles(full)==DisplayTriangles(next));
		}

		Partition partition;
		PartitionResting(frame,edited,partition,editedScratch);
		CHECK(DisplayTriangles(full)==DisplayTriangles(partition.Stream,&partition.ControlSources));
		std::vector<Control> original, packed;
		Pack(frame,6,original);
		Pack(frame,6,packed,&partition);
		ControlPages pages;
		std::vector<Control> staged, plain;
		Pack(frame,0,plain);
		Pack(frame,6,staged,nullptr,true,&pages);
		CHECK(staged.size()==original.size() && !std::memcmp(staged.data(),original.data(),original.size()*sizeof(Control)));
		const auto first = pages.Changed;
		Pack(frame,6,staged,nullptr,true,&pages);
		CHECK(!first.empty() && pages.Changed==first);
		// Alternate actual painted and normal render inputs. A lagging slot
		// must see all changes since its upload, including an intervening undo.
		for (uint8_t view : {uint8_t(0),uint8_t(6)})
		{
			const auto& expected = view ? original : plain;
			Pack(frame,view,staged,nullptr,true,&pages);
			CHECK(!std::memcmp(staged.data(),expected.data(),expected.size()*sizeof(Control)));
			for (size_t i=0; i<pages.Changed.size(); ++i)
			{
				const size_t start = i*ControlPages::Width;
				const size_t n = std::min(ControlPages::Width,expected.size()-start);
				const bool dirty = std::memcmp(original.data()+start,plain.data()+start,n*sizeof(Control))!=0;
				CHECK(pages.Changed[i]==(dirty ? pages.Version : first[i]));
			}
		}
		for (size_t i=0; i<packed.size(); ++i)
		{
			const uint32_t id = partition.ControlSources.at(i);
			const auto& w = frame.Weights.at(id);
			const glm::vec4 material(frame.TexCoords.at(id),w.MaxDistance<=0.f ? 1.f : w.Pin,w.Thickness);
			if (packed[i].UvPinThickness!=material || glm::vec3(packed[i].PositionStress)!=frame.Positions.at(id) ||
				std::memcmp(&packed[i],&original.at(id),sizeof(Control))!=0)
				throw std::runtime_error("edited cloth changed a material point, painted weight or shading input");
		}

		bool seam = false, top = false, bottom = false, fibre = false;
		for (const auto& s : edited.Samples)
		{
			seam |= (s.w & HighSide)!=0;
			top |= (s.w & RimMask)==RimTop;
			bottom |= (s.w & RimMask)==RimBottom;
			fibre |= (s.w & RimMask)==RimFibre && (s.w & Torn);
		}
		CHECK(seam==(frame.Shape==3) && top && bottom==!thin && fibre==(!thin && frame.TornEdges>0));

		// The first top-band triangle is (root, top, next root). Its ordered
		// tangent must follow the damaged half-edge, even on coincident lips.
		if (frame.Shape==0 && !frame.TornEdges && partition.ControlSources.size()==frame.Positions.size())
		{
			using Lip = std::array<uint32_t,2>;
			std::vector<Lip> cut, strip;
			for (size_t i=0; i<frame.Indices.size(); ++i)
				if (frame.EdgeDamage[i]==1)
					cut.push_back({frame.Indices[i],frame.Indices[i%3==2 ? i-2 : i+1]});
			for (size_t i=0; i<edited.Indices.size(); i+=3)
			{
				const auto& a = edited.Samples.at(edited.Indices[i]);
				const auto& b = edited.Samples.at(edited.Indices[i+1]);
				const auto& c = edited.Samples.at(edited.Indices[i+2]);
				if (a.w || c.w || (b.w & RimMask)!=RimTop) continue;
				CHECK(a.x==b.x && b.z==c.x);
				strip.push_back({a.x,c.x});
			}
			std::sort(cut.begin(),cut.end());
			std::sort(strip.begin(),strip.end());
			CHECK(!cut.empty() && strip==cut);
		}
		return patches.ReusedFaces;
	}
