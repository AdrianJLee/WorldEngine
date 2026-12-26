// Derive the islands independently from the published triangle stream.
// A cold splice must not join two pieces, leave part of a component asleep
// or count an old member range a second time.
void CheckPileIslands(const ClothFrame& sheet)
{
	const auto n = sheet.Positions.size();
	CHECK(n && sheet.Resting.size() == n && sheet.Weights.size() == n);
	CHECK(!sheet.Indices.empty() && sheet.Indices.size()%3 == 0);
	CHECK(*std::max_element(sheet.Indices.begin(),sheet.Indices.end()) < n);
	std::vector<uint32_t> labels;
	const auto islands = ClothIslandCount(sheet,&labels);
	std::vector<uint8_t> pinned(n,0);
	size_t moving = 0, fixed = 0, asleep = 0;
	for (size_t v=0; v<n; ++v)
	{
		CHECK(sheet.Resting[v] <= 1 && sheet.Resting[v] == sheet.Resting[labels[v]]);
		moving += sheet.Resting[v] == 0;
		const auto& w = sheet.Weights[v];
		if (w.Pin >= 1.f || w.MaxDistance <= 0.f) pinned[labels[v]] = 1;
	}
	for (size_t v=0; v<n; ++v)
		if (labels[v] == v)
		{
			CHECK(!pinned[v] || !sheet.Resting[v]);
			fixed += pinned[v];
			asleep += sheet.Resting[v];
		}
	CHECK(moving == sheet.ActiveVertices && asleep == sheet.SleepingFragments);
	CHECK(islands == fixed + asleep + sheet.ActiveFragments && !sheet.RecycledFragments);
}

// Cutting interpolates UV and rest position on the same source triangle.
// Bound the length of any descendant edge independently of the solver's
// connectivity cache. A sub-skin edge may not become a full lattice cell.
struct PileEdgeAudit
{
	glm::vec2 Metric {0};
	float Peak = 0.f;
	uint64_t Revision = 0;
	std::vector<glm::uvec2> Short;

	PileEdgeAudit(const Fabric& cloth, const glm::vec3& scale)
	{
		for (size_t i=0; i<cloth.Indices.size(); i+=3)
		{
			const auto& a=cloth.Vertices.at(cloth.Indices[i]);
			const auto& b=cloth.Vertices.at(cloth.Indices[i+1]);
			const auto& c=cloth.Vertices.at(cloth.Indices[i+2]);
			const auto u=b.UV-a.UV, v=c.UV-a.UV;
			const auto ab=scale*(b.Position-a.Position), ac=scale*(c.Position-a.Position);
			const float det=std::abs(u.x*v.y-u.y*v.x);
			CHECK(det>1.e-10f);
			Metric.x=std::max(Metric.x,glm::length(ab*v.y-ac*u.y)/det);
			Metric.y=std::max(Metric.y,glm::length(ac*u.x-ab*v.x)/det);
		}
	}

	void Sample(const ClothFrame& sheet)
	{
		if (Revision!=sheet.TopologyRevision)
		{
			Revision=sheet.TopologyRevision;
			Short.clear();
			for (size_t i=0; i<sheet.Indices.size(); i+=3)
				for (int k=0; k<3; ++k)
				{
					const auto a=sheet.Indices[i+k], b=sheet.Indices[i+(k+1)%3];
					const auto uv=glm::abs(sheet.TexCoords.at(a)-sheet.TexCoords.at(b));
					if (glm::dot(uv,Metric)<=sheet.Thickness) Short.emplace_back(a,b);
				}
		}
		for (const auto& e : Short)
		{
			const float length=glm::distance(sheet.Positions.at(e.x),sheet.Positions.at(e.y));
			CHECK(std::isfinite(length));
			Peak=std::max(Peak,length);
		}
	}
};

// A material sample chosen before cutting usually lands on a tiny scrap.
// Lift the largest sleeping component, then a large patch with other
// material piled on top of its centre. Select both from published geometry.
template<class Tick>
void LiftLayeredPile(Scene& scene, std::array<Entity,3> targets, float height, float pitch, Tick tick, bool buried)
{
	const auto& sheet = Frame(scene,targets[0]);
	std::vector<uint32_t> labels;
	const auto before = ClothIslandCount(sheet,&labels);
	const auto loose = sheet.SleepingFragments+sheet.ActiveFragments;
	std::vector<glm::vec3> centres(labels.size(),glm::vec3(0));
	std::vector<uint32_t> sizes(labels.size());
	uint32_t group=0, largest=0;
	for (uint32_t i=0; i<labels.size(); ++i)
	{
		if (sheet.Resting[i]!=1) continue;
		const auto id=labels[i];
		centres[id]+=sheet.Positions[i];
		if (++sizes[id]>largest) { largest=sizes[id]; group=id; }
	}
	CHECK(largest>3);
	std::vector<uint32_t> sample(labels.size());
	std::vector<float> nearest(labels.size(),std::numeric_limits<float>::max());
	for (uint32_t i=0; i<labels.size(); ++i)
	{
		const auto id=labels[i];
		if (!sizes[id]) continue;
		const float d=glm::distance(sheet.Positions[i],centres[id]/float(sizes[id]));
		if (d<nearest[id]) { nearest[id]=d; sample[id]=i; }
	}
	const float radius=targets[0].GetComponent<ClothDamageComponent>().GrabRadius;
	CHECK(radius>0.f);
	float cover=0.f;
	if (buried)
	{
		for (uint32_t id=0; id<sizes.size(); ++id)
		{
			if (sizes[id]<4 || sizes[id]*4<largest) continue;
			const auto centre=sheet.Positions[sample[id]];
			float score=0.f;
			for (uint32_t i=0; i<labels.size(); ++i)
			{
				if (labels[i]==id || sheet.Resting[i]!=1) continue;
				const auto delta=sheet.Positions[i]-centre;
				if (delta.y < -sheet.Thickness) continue;
				score+=std::max(0.f,1.f-glm::dot(delta,delta)/(radius*radius));
			}
			if (score>cover) { cover=score; group=id; }
		}
		CHECK(cover>0.f);
	}
	std::array<uint32_t,3> grip {sample[group],0,0};
	const auto& cape=targets[1].GetComponent<ClothComponent>();
	const auto& skirt=targets[2].GetComponent<ClothComponent>();
	CHECK(cape.Rows>4 && cape.Columns>2 && skirt.Rows>4 && skirt.Columns>1);
	grip[1]=(cape.Rows-4)*cape.Columns+2;
	grip[2]=(skirt.Rows-4)*skirt.Columns+uint32_t(.75f*skirt.Columns);
	const auto tears=sheet.TornEdges;
	std::array<glm::vec3,3> start;
	for (size_t k=0; k<targets.size(); ++k)
		start[k]=Frame(scene,targets[k]).Positions.at(grip[k]);
	const auto goal=(start[1]+start[2]+start[0])/3.f+glm::vec3(0,.22f,0);
	std::array<float,3> progress {};
	std::array<float,120> times {};
	uint32_t peakRows=0, peakActive=0, peakLayers=0;
	float depth=0.f, lift=0.f;
	for (int i=0; i<int(times.size()); ++i)
	{
		const float t=std::min(1.f,i*Dt/.72f);
		for (size_t k=0; k<targets.size(); ++k)
		{
			if (i<60) CHECK(ClothSystem::Grab(scene,targets[k],grip[k],start[k]+t*t*(3-2*t)*(goal-start[k])));
			else if (i==60) CHECK(ClothSystem::Release(scene,targets[k]));
		}
		tick();
		const auto& linen=Frame(scene,targets[0]);
		CHECK(!linen.RecycledFragments && linen.ActiveFragments+linen.SleepingFragments>=loose);
		CHECK(linen.Positions.at(grip[0]).y>=height-.01f*linen.Thickness);
		if (i<60)
		{
			CHECK(!linen.Resting.at(grip[0]));
			lift=std::max(lift,linen.Positions.at(grip[0]).y-start[0].y);
		}
		for (size_t k=0; k<targets.size(); ++k)
		{
			const auto& current=Frame(scene,targets[k]);
			const auto travel=current.Positions.at(grip[k])-start[k];
			CHECK(std::isfinite(glm::length(travel)));
			if (i<60) progress[k]=std::max(progress[k],glm::dot(travel,glm::normalize(goal-start[k])));
			depth=std::max(depth,current.MaxPenetration);
			peakLayers=std::max(peakLayers,current.LayerContacts);
		}
		peakRows=std::max(peakRows,linen.ContactConstraints);
		peakActive=std::max(peakActive,linen.ActiveFragments);
		times[i]=linen.SolverMs;
	}
	const auto& after=Frame(scene,targets[0]);
	std::sort(times.begin(),times.end());
	std::cout << "Layered pickup vertices=" << sizes[group] << " cover=" << cover << " lift=" << lift
		<< " m forward (linen/cape/skirt)="
		<< progress[0] << "/" << progress[1] << "/" << progress[2] << " m tears=" << after.TornEdges-tears
		<< " contacts=" << peakRows << " layer contacts=" << peakLayers << " depth=" << depth
		<< " m active peak/settled=" << peakActive << "/" << after.ActiveFragments
		<< " solver P99=" << times[size_t(std::ceil(.99*times.size()))-1] << " ms max=" << times.back() << " ms\n";
	CHECK(*std::min_element(progress.begin(),progress.end())>pitch && peakLayers && peakRows);
	// Sliding along the floor or moving only a few skins is not a pickup.
	CHECK(goal.y-start[0].y>radius && lift>radius && progress[0]>.5f*glm::distance(goal,start[0]));
	CHECK(after.ActiveFragments<peakActive && after.SleepingFragments>after.ActiveFragments);
	CHECK(ClothIslandCount(after)>=before && after.TornEdges>tears);
	for (auto target : targets) CheckPileIslands(Frame(scene,target));
}

// A repeatable CPU-only complement to pile.py. The fixed sequence isolates
// pile physics from presentation jitter. Its timings are not host frame times.
void PilePhysics(WorldContext& context, bool wardrobe, int burst=0)
{
	auto scene = Load(context);
	scene->SetActiveDataLayers(1u | 4u | (wardrobe ? 2u : 0u));
	auto floor = Actor(*scene,1);
	const auto& xf = floor.GetComponent<TransformComponent>();
	const auto& box = floor.GetComponent<BoxCollider3DComponent>();
	const glm::vec3 up(0,1,0), forward(0,0,1);
	CHECK(glm::length(xf.Rotation * up - up)<1.e-5f);
	const float height = xf.Location.y + box.Offset.y + std::abs(xf.Scale.y)*box.HalfExtents.y;
	auto curtain = Actor(*scene,7);
	std::array<Entity,3> targets {curtain,curtain,curtain};
	if (wardrobe)
	{
		targets[1]=Actor(*scene,5);
		targets[2]=Actor(*scene,6);
	}
	const auto& config = curtain.GetComponent<ClothComponent>();
	const auto& interaction = curtain.GetComponent<ClothInteractionComponent>();
	CHECK(interaction.SelfCollision && interaction.CollideWorld && interaction.Cutting && interaction.Tearing);
	const int cols=config.Columns, rows=config.Rows;
	CHECK(cols>4 && rows>4);
	const float pitch=std::min(config.Width/(cols-1),config.Length/(rows-1));
	struct Restore
	{
		Scene& Level;
		decltype(PhysicsSettings::Get().Cloth) Quality;
		~Restore()
		{
			if (Level.IsActive()) Level.OnRuntimeStop();
			auto settings=PhysicsSettings::Get();
			settings.Cloth=Quality;
			PhysicsSettings::Set(settings);
		}
	} restore {*scene,PhysicsSettings::Get().Cloth};
	auto settings=PhysicsSettings::Get();
	// Exercise the lower end of the supported budget and the corresponding
	// dormant graph. The rendering benchmarks use the project defaults.
	settings.Cloth={.5f,ClothQualityMode::Budget};
	PhysicsSettings::Set(settings);
	scene->OnRuntimeStart();
	auto tick=[&] {
		scene->OnFixedUpdate(Timestep(Dt));
		scene->OnUpdateRuntime(Timestep(Dt));
		ClothSystem::PrepareFrame(*scene,0.f);
	};
	auto pose=[&]() -> const ClothFrame& { return Frame(*scene,curtain); };
	for (int i=0; i<105; ++i) tick();
	const auto initial = pose().TopologyRevision;
	const auto fraction=[](double x) { return x-std::floor(x); };
	std::vector<ClothBladeRay> rays(9);
	uint32_t effective=0;
	std::array<uint32_t,3> strokes {}, segments {};
	const int inputs=burst ? 1500 : 1000;
	for (int j=1; j<=inputs; ++j)
	{
		const int slot=(j-1)%10;
		const int owner=wardrobe && (slot==1 || slot==2) ? slot : 0;
		auto target=targets[owner];
		const auto& panel=target.GetComponent<ClothComponent>();
		const int width=panel.Columns, length=panel.Rows;
		CHECK(width>1 && length>1);
		const float spacing=std::min(panel.Width/(width-1),panel.Length/(length-1));
		// Same authored material coordinates and repeated knife zone as
		// the presentation test. Approach scraps from above the real floor.
		const bool same=j==1 || slot==7 || slot==8;
		const double u=same ? .5 : fraction(j*.754877666);
		const double v=same ? .56 : fraction(j*.569840296);
		const auto id=int((.12+.86*v)*(length-1))*width+int(u*(width-1));
		const auto& f=Frame(*scene,target);
		const auto p=f.Positions.at(id);
		auto normal=f.Normals.at(id);
		if (owner==0 && p.y<height+3*spacing) normal=up;
		else if (j==1 || glm::length(normal)<.5f) normal=forward;
		else normal=glm::normalize(normal);
		const auto side=glm::normalize(glm::cross(std::abs(normal.y)<.9f ? up : forward,normal));
		const auto along=glm::cross(normal,side);
		const float angle=same ? 0.f : float(fraction(j*.381966011)*3.14159265);
		const auto centre=p+normal*(6*spacing)+along*(spacing*float(same ? .19 : .12+.22*u));
		const auto delta=(side*std::cos(angle)+along*std::sin(angle))*
			(j==1 ? panel.Width*.65f : spacing*float(2.5+v*2.5));
		for (int r=-4; r<=4; ++r)
		{
			const auto start=centre+delta*(float(r)*.25f);
			rays[r+4]={start,-normal,normal.y>.1f ? std::max(.001f,(start.y-height)/normal.y) : 1.e30f};
		}
		const auto before=f.CutSegments;
		const auto count=ClothSystem::CutSurfaceStroke(*scene,target,rays,.012f,false);
		CHECK(Frame(*scene,target).CutSegments==before+count);
		segments[owner]+=count;
		strokes[owner]+=count>0;
		effective+=count>0;
		if (count && j%11==0) CheckPileIslands(Frame(*scene,target));
		// Include pairs of strokes without an intervening fixed tick.
		if (j%(burst ? burst : 3)) tick();
		if (j==100 || j==500 || j==1000 || j==inputs)
			std::cout << "Pile inputs=" << j << " effective=" << effective << " cuts=" << segments[0]+segments[1]+segments[2]
				<< " active=" << pose().ActiveFragments << " sleeping=" << pose().SleepingFragments
				<< " vertices=" << pose().Positions.size() << '\n';
	}
	for (int i=0; i<105; ++i) tick();
	for (int i=0; i<(wardrobe ? 3 : 1); ++i)
	{
		const auto& sheet=Frame(*scene,targets[i]);
		CheckPileIslands(sheet);
		CHECK(strokes[i] && segments[i]>=strokes[i] && sheet.CutSegments==segments[i]);
		std::cout << "Panel " << i << " effective=" << strokes[i] << " cut segments=" << segments[i]
			<< " active vertices=" << sheet.ActiveVertices << '\n';
	}
	const auto& settled=pose();
	CHECK(effective>uint32_t(inputs/2) && settled.TopologyRevision!=initial && settled.SleepingFragments>settled.ActiveFragments);
	CHECK(settled.ActiveVertices<settled.Positions.size()/2 && !settled.RecycledFragments);
	if (burst)
	{
		LiftLayeredPile(*scene,targets,height,pitch,tick,false);
		LiftLayeredPile(*scene,targets,height,pitch,tick,true);
		return;
	}
	const auto pieces=settled.SleepingFragments+settled.ActiveFragments;
	const auto tears=settled.TornEdges;
	PileEdgeAudit edgeAudit(Read("cloth/curtain.wcloth"),curtain.GetComponent<TransformComponent>().Scale);
	uint32_t grabbed=0, moved=0, peakRows=0, peakActive=0;
	float deepest=0.f, lowest=std::numeric_limits<float>::max();
	std::vector<float> times;
	for (int round=0; round<41; ++round)
	{
		const auto id=int(rows*(.22+.67*((round*13)%31)/30.))*cols+2+(round*7)%(cols-4);
		if (pose().Resting.at(id)!=1) continue;
		const auto start=pose().Positions[id];
		const glm::vec3 delta(.22f,round%3==1 ? .48f : -.25f,.51f);
		CHECK(ClothSystem::Grab(*scene,curtain,id,start));
		++grabbed;
		float travel=0.f;
		for (int i=0; i<45; ++i)
		{
			if (i<20)
			{
				const float t=std::min(1.f,float(i)*Dt/.16f);
				CHECK(ClothSystem::Grab(*scene,curtain,id,start+(t*t*(3-2*t))*delta));
			}
			else if (i==20) CHECK(ClothSystem::Release(*scene,curtain));
			tick();
			const auto& f=pose();
			edgeAudit.Sample(f);
			const auto p=f.Positions.at(id);
			CHECK(std::isfinite(glm::length(p)) && p.y>=height-.01f*f.Thickness);
			CHECK(!f.RecycledFragments && f.ActiveFragments+f.SleepingFragments>=pieces);
			if (i<20)
			{
				CHECK(!f.Resting.at(id));
				travel=std::max(travel,glm::dot(p-start,glm::normalize(delta)));
			}
			peakRows=std::max(peakRows,f.ContactConstraints);
			peakActive=std::max(peakActive,f.ActiveFragments);
			deepest=std::max(deepest,f.MaxPenetration);
			lowest=std::min(lowest,p.y-height);
			times.push_back(f.SolverMs);
		}
		if (!(travel>pose().Thickness))
			std::cerr << "Resting grip round=" << round << " vertex=" << id << " travel=" << travel
				<< " thickness=" << pose().Thickness << " start height=" << start.y-height
				<< " mesh pitch=" << pitch << " m\n";
		CHECK(travel>pose().Thickness);
		moved+=travel>pitch;
	}
	std::sort(times.begin(),times.end());
	CHECK(grabbed>=20 && moved*10>=9*grabbed && pose().TornEdges>tears && peakRows>0);
	for (int i=0; i<105; ++i) tick();
	CHECK(pose().ActiveFragments<peakActive && pose().SleepingFragments>pose().ActiveFragments);
	CHECK(pose().ActiveFragments+pose().SleepingFragments>=pieces && !pose().RecycledFragments);
	CheckPileIslands(pose());
	std::cout << "Sub-thickness edges=" << edgeAudit.Short.size() << " max length=" << edgeAudit.Peak
		<< " m, original pitch=" << pitch << " m\n";
	CHECK(!edgeAudit.Short.empty() && edgeAudit.Peak < pitch);
	std::cout << "Resting grabs=" << grabbed << " moved beyond pitch=" << moved
		<< " new tears=" << pose().TornEdges-tears << " peak contacts=" << peakRows
		<< " active peak/settled=" << peakActive << "/" << pose().ActiveFragments
		<< " min grip height=" << lowest << " m peak depth=" << deepest << " m"
		<< " solver P99=" << times[size_t(std::ceil(.99*times.size()))-1] << " ms peak=" << times.back() << " ms\n";

	// A brush acts on the source mesh while the preview is stopped. Choose
	// a genuinely fallen source vertex, then verify the whole incident fan
	// against the new geometry without advancing a single simulation tick.
	Fabric painted;
	CHECK(ClothSystem::GetAsset(*scene,curtain,painted));
	const auto restToWorld=curtain.GetComponent<TransformComponent>().GetLocalMatrix();
	const auto restingPose=pose().Positions;
	const auto restingNormals=pose().Normals;
	const auto topology=pose().TopologyRevision;
	const auto restVersion=pose().RestRevision;
	uint32_t selected=UINT32_MAX;
	float fall=pitch;
	for (uint32_t i=0; i<painted.Vertices.size(); ++i)
	{
		if (pose().Resting[i]!=1 || painted.Vertices[i].Weights.Pin>0.f) continue;
		const auto target=glm::vec3(restToWorld*glm::vec4(painted.Vertices[i].Position,1));
		if (target.y-restingPose[i].y>fall) { selected=i; fall=target.y-restingPose[i].y; }
	}
	CHECK(selected!=UINT32_MAX);
	ClothSystem::SetPaused(*scene,curtain,true);
	painted.Vertices[selected].Weights.Pin=1.f;
	CHECK(ClothSystem::SetPreviewAsset(*scene,curtain,painted));
	ClothSystem::PrepareFrame(*scene,0.f);
	CHECK(pose().TopologyRevision==topology && pose().RestRevision!=restVersion);
	const auto anchor=glm::vec3(restToWorld*glm::vec4(painted.Vertices[selected].Position,1));
	CHECK(glm::distance(pose().Positions[selected],anchor)<1.e-5f);
	CHECK(!pose().Resting[selected] && pose().Weights[selected].Pin==1.f);
	CheckPileIslands(pose());
	std::vector<glm::vec3> normals(pose().Positions.size(),glm::vec3(0));
	for (size_t i=0; i<pose().Indices.size(); i+=3)
	{
		const auto* v=pose().Indices.data()+i;
		const auto ab=pose().Positions[v[1]]-pose().Positions[v[0]];
		const auto ac=pose().Positions[v[2]]-pose().Positions[v[0]];
		const auto n=glm::cross(ab,ac);
		for (int j=0; j<3; ++j) normals[v[j]]+=n;
	}
	size_t changed=0;
	for (size_t i=0; i<normals.size(); ++i)
	{
		if (pose().Resting[i] || glm::length(normals[i])<1.e-5f) continue;
		const auto& n=pose().Normals[i];
		CHECK(glm::dot(n,glm::normalize(normals[i]))>.9999f);
		CHECK(std::abs(glm::dot(n,glm::vec3(pose().Tangents[i])))<1.e-4f);
		if (glm::distance(n,restingNormals[i])>.01f) ++changed;
	}
	CHECK(changed>0);
	ClothSystem::ClearPreviewAsset(*scene,curtain);
	ClothSystem::PrepareFrame(*scene,0.f);
	CHECK(pose().TopologyRevision==topology && !pose().Weights[selected].Pin);
	CHECK(glm::distance(pose().Positions[selected],restingPose[selected])<1.e-5f);
	CheckPileIslands(pose());
	std::cout << "Paused brush updated " << changed << " normals on live, disconnected material.\n";

	// Move the showcase's real wind volume over a settled patch. Its
	// strength and phase do not change on entry. A cache keyed only on
	// strength (or on whether a local source exists) misses this wake.
	ClothSystem::SetPaused(*scene,curtain,false);
	auto breeze=Actor(*scene,11);
	auto& air=breeze.GetComponent<LocalWindComponent>();
	auto& origin=breeze.GetComponent<TransformComponent>().Location;
	float gravity=scene->GetWorldSettings().Gravity;
	if (!std::isfinite(gravity)) gravity=PhysicsSettings::Get().Gravity;
	if (!std::isfinite(gravity)) gravity=Physics3DWorld::kGravity;
	const float g=std::abs(gravity*interaction.GravityScale);
	CHECK(g>0.f && painted.Fabric.Density>0.f && painted.Fabric.AirDrag>0.f && config.WindScale>0.f);
	air.Type=LocalWindType::Directional;
	air.Direction=up;
	air.Radius=std::max(.5f,12.f*pitch);
	air.Strength=std::min(20.f,std::sqrt(32.f*g*painted.Fabric.Density/(1.225f*painted.Fabric.AirDrag))/config.WindScale);
	origin=restingPose[selected]+up*(2.f*air.Radius+config.Length);
	for (int i=0; i<90; ++i) tick();
	const auto beforeWind=pose().Positions;
	const auto still=pose().Resting;
	uint32_t witness=UINT32_MAX;
	float projected=0.f;
	for (size_t i=0; i<pose().Indices.size(); i+=3)
	{
		const auto* v=pose().Indices.data()+i;
		if (still[v[0]]!=1 || still[v[1]]!=1 || still[v[2]]!=1) continue;
		const auto& point=beforeWind[v[0]];
		const auto normal=glm::cross(beforeWind[v[1]]-point,beforeWind[v[2]]-point);
		if (std::abs(normal.y)>projected)
		{
			projected=std::abs(normal.y);
			witness=v[0];
		}
	}
	CHECK(witness!=UINT32_MAX && projected>0.f);
	origin=beforeWind[witness];
	float rise=0.f;
	for (int i=0; i<12; ++i)
	{
		tick();
		if (!i) CHECK(!pose().Resting.at(witness));
		for (size_t v=0; v<still.size(); ++v)
			if (still[v]==1 && glm::distance(beforeWind[v],origin)<.25f*air.Radius)
				rise=std::max(rise,pose().Positions.at(v).y-beforeWind[v].y);
	}
	CHECK(rise>pose().Thickness && pose().ActiveFragments+pose().SleepingFragments>=pieces);
	CheckPileIslands(pose());
	std::cout << "Moving local wind lifted previously resting linen by " << rise << " m.\n";
}
