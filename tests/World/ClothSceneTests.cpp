#include "Document/EditorDocument.h"
#include "World/Asset/AssetCatalog.h"
#include "World/Asset/ClothAsset.h"
#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/WorldContext.h"
#include "World/Core/Input.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Physics/ClothSystem.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Physics/Physics3D.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/ClothDeformer.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World;
	namespace IO = Asset::ClothAssetIO;
	namespace fs = std::filesystem;
	using Fabric = Asset::ClothAsset;
	constexpr uint64_t ShowcaseBase = 986150000000000000ull;
	constexpr float Dt = 1.0f / 60.0f;
	const auto Root = fs::absolute("templates/project-example/assets");

	void Require(bool ok, const std::string& test, int line)
	{
		if (!ok) throw std::runtime_error("line " + std::to_string(line) + ": " + test);
	}
#define CHECK(expr) Require(static_cast<bool>(expr), #expr, __LINE__)

	struct Project
	{
		fs::path Directory = fs::temp_directory_path() / ("worldengine-cloth-" + FormatAssetId(GenerateAssetId()));
		Project()
		{
			// Materialize real template data so the engine exercises its ordinary logical-path resolver.
			const auto destination = Directory / "projects/default/assets";
			fs::create_directories(destination);
			for (const auto& dir : {"cloth", "levels/ClothShowcase", "materials/cloth", "textures/cloth", "models/cloth"})
			{
				fs::create_directories((destination / dir).parent_path());
				fs::copy(Root / dir, destination / dir, fs::copy_options::recursive);
			}
			fs::create_directories(destination / "scenes");
			fs::create_directories(destination / "scripts/levels");
			fs::copy_file(Root / "scripts/levels/ClothShowcase.luau",destination / "scripts/levels/ClothShowcase.luau");
			fs::copy_file(Root / "scenes/ClothShowcase.wlevel", destination / "scenes/ClothShowcase.wlevel");
			Paths::SetProjectDirOverride(destination.parent_path());
			Paths::SetAssetRootOverride(destination);
			Paths::SetEngineContentRootOverride(fs::absolute("Engine/content"));
		}
		~Project()
		{
			Paths::SetProjectDirOverride({});
			Paths::SetAssetRootOverride({});
			Paths::SetEngineContentRootOverride({});
			std::error_code ignored;
			fs::remove_all(Directory, ignored);
		}
	};

	Fabric Read(const std::string& path)
	{
		Fabric a;
		std::string error;
		if (!IO::ReadFile(path,a,&error)) throw std::runtime_error(path + ": " + error);
		return a;
	}

	Entity Actor(Scene& scene, uint64_t number)
	{
		auto entity = scene.GetEntityByUUID(ShowcaseBase + number);
		CHECK(entity.IsValid());
		return entity;
	}

	const ClothFrame& Frame(const Scene& scene, Entity e)
	{
		const auto* frame = ClothSystem::GetFrame(scene,e);
		CHECK(frame);
		Require(frame->Error.empty(), frame->Error, __LINE__);
		CHECK(!frame->Positions.empty() && frame->Normals.size() == frame->Positions.size());
		CHECK(frame->Tangents.size() == frame->Positions.size() && frame->Contact.size() == frame->Positions.size());
		return *frame;
	}

	void CheckSameAsset(const Fabric& a, const Fabric& b)
	{
		CHECK(a.Id == b.Id && a.Version == b.Version && a.Shape == b.Shape && a.Preset == b.Preset);
		CHECK(a.Model == b.Model && a.Material == b.Material && a.AnchorBone == b.AnchorBone);
		CHECK(a.TargetSubmesh == b.TargetSubmesh && a.SourceMeshIndex == b.SourceMeshIndex && a.Indices == b.Indices);
		CHECK(a.Vertices.size() == b.Vertices.size() && a.Colliders.size() == b.Colliders.size());
		static_assert(sizeof(ClothMaterial) == 10 * sizeof(float) && sizeof(ClothWeights) == 5 * sizeof(float));
		CHECK(!std::memcmp(&a.Fabric, &b.Fabric, sizeof(ClothMaterial)));
		for (size_t i=0; i<a.Vertices.size(); ++i)
		{
			const auto& x = a.Vertices[i];
			const auto& y = b.Vertices[i];
			CHECK(x.Position == y.Position && x.UV == y.UV && x.ModelVertex == y.ModelVertex);
			CHECK(!std::memcmp(&x.Weights, &y.Weights, sizeof(ClothWeights)));
		}
		for (size_t i=0; i<a.Colliders.size(); ++i)
		{
			const auto& x = a.Colliders[i];
			const auto& y = b.Colliders[i];
			CHECK(x.StartBone == y.StartBone && x.EndBone == y.EndBone && x.Radius == y.Radius);
		}
	}

	void CookedAssets(const Project& project)
	{
		const auto root = project.Directory / "cook-input";
		const auto content = root / "assets";
		const auto output = project.Directory / "cook-output";
		fs::create_directories(content);
		for (const auto* dir : {"cloth","levels/ClothShowcase","materials/cloth","textures/cloth","models/cloth"})
		{
			fs::create_directories((content/dir).parent_path());
			fs::copy(Root/dir,content/dir,fs::copy_options::recursive);
		}
		fs::create_directories(content / "scripts/levels");
		fs::copy_file(Root/"scripts/levels/ClothShowcase.luau",content/"scripts/levels/ClothShowcase.luau");
		Asset::ProjectManifest manifest;
		manifest.Id = "com.worldengine.cloth";
		manifest.ContentRoot = "assets";
		manifest.StartScene = "scenes/ClothShowcase.wlevel";
		const auto manifestPath = root / "project.we.yaml";
		fs::create_directories(content / "scenes");
		fs::copy_file(Root / manifest.StartScene, content / manifest.StartScene);
		std::string error;
		CHECK(Asset::ProjectManifest::Save(manifestPath,manifest,&error));
		Asset::CookPipeline pipeline(Asset::DefaultImporters());
		Asset::CookSummary summary;
		pipeline.Cook(manifest,manifestPath,output,false,&summary);
		CHECK(summary.Failed == 0 && summary.Changed >= 8);
		pipeline.Cook(manifest,manifestPath,output,false,&summary);
		CHECK(summary.Failed == 0 && summary.Skipped == summary.Total);
		std::error_code ec;
		const auto pak = output / "wardrobe.wpak";
		CHECK(Vfs::PackageProvider::BuildFromDirectory(output / "cooked",pak,ec));
		for (int reload = 0; reload < 2; ++reload)
		{
			auto provider = Vfs::PackageProvider::Open(pak,ec);
			CHECK(provider && !ec);
			for (const auto* dependency : {"scenes/ClothShowcase.wlevel","materials/cloth/garnet_twill.wmat",
				"levels/ClothShowcase/entities/986150000000000007.entity","models/cloth/copper_load.wmodel",
				"textures/cloth/garnet_border.wtex","textures/cloth/linen_border.wtex"})
			{
				std::vector<uint8_t> payload;
				CHECK(provider->Open(dependency,payload,ec) && !payload.empty());
			}
			for (const auto* name : {"curtain","cape","skirt","flag","net","tablecloth","scarf"})
			{
				const auto path = std::string("cloth/") + name + ".wcloth";
				std::vector<uint8_t> bytes;
				CHECK(provider->Open(path,bytes,ec));
				Fabric asset;
				CHECK(IO::ReadBytes(bytes,asset,&error));
				CheckSameAsset(Read(path),asset);
			}
		}
		// Ensure a broken source cannot silently pass through the catch-all importer.
		const auto broken = content / "cloth/cape.wcloth";
		fs::resize_file(broken, fs::file_size(broken) / 2);
		const auto results = pipeline.Cook(manifest,manifestPath,output,false,&summary);
		CHECK(summary.Failed == 1);
		CHECK(std::count_if(results.begin(),results.end(),[](const auto& item) {
			return item.Failed && !item.Error.empty();
		}) == 1);
		std::cout << "Cloth package round trips, incremental cooking and invalid input rejection passed.\n";
	}

	void Assets()
	{
		AssetCatalog catalog;
		const auto root = Paths::AssetRoot();
		catalog.Scan(root.string());
		std::string error;
		for (const auto* name : { "curtain", "cape", "skirt", "flag", "net", "tablecloth", "scarf" })
		{
			const auto logical = std::string("cloth/") + name + ".wcloth";
			const auto original = Read(logical);
			CHECK(original.Version == 1 && original.Id);
			const PathId id = StringPool::Get().InternPath(logical);
			CHECK(catalog.FindIdentity(id).Value == original.Id && catalog.FindPath(AssetId{original.Id}) == id);
			if (!original.Material.empty()) CHECK(fs::is_regular_file(root / original.Material));
			auto draft = original;
			draft.Id = GenerateAssetId().Value;
			draft.Vertices.back().Weights.Pin = 0.125f;
			draft.Vertices.back().Weights.MaxDistance = original.Fabric.Thickness * 2.25f;
			draft.Vertices.back().Weights.Stiffness = 0.83f;
			draft.Vertices.back().Weights.Strength = 1.25f;
			draft.Vertices.back().Weights.Thickness = 1.6f;
			draft.AnchorBone = "Chest";
			draft.Colliders = {{"Spine","Chest",0.094f},{"Neck","Neck",0.067f}};
			const auto copy = (root / ("cloth/edit-" + std::string(name) + ".wcloth")).u8string();
			CHECK(IO::WriteFile(copy, draft, &error));
			CheckSameAsset(draft, Read(copy));
			CheckSameAsset(draft, Read(copy));
			auto invalid = draft;
			invalid.Indices[0] = uint32_t(invalid.Vertices.size());
			CHECK(!IO::WriteFile(copy, invalid, &error));
			CheckSameAsset(draft,Read(copy));
			invalid = draft;
			invalid.Fabric.Density = std::numeric_limits<float>::quiet_NaN();
			CHECK(!IO::Validate(invalid));
			invalid = draft;
			invalid.Material = "../outside.wmat";
			CHECK(!IO::Validate(invalid));
			invalid = draft;
			invalid.Indices[0] = invalid.Indices[1];
			CHECK(!IO::Validate(invalid));
			std::ofstream(copy, std::ios::trunc) << "FormatVersion: 1\nAssetId: 0x1234\n";
			auto retained = draft;
			CHECK(!IO::ReadFile(copy, retained, &error) && !error.empty());
			CheckSameAsset(retained,draft);
		}

		Asset::WModelData plane;
		CHECK(Asset::WModelIO::ReadFile((Paths::EngineContentRoot() / "models/primitives/plane.wmodel").string(),plane,&error));
		Fabric custom;
		CHECK(IO::FromModel(plane,0,custom,&error));
		CHECK(custom.Shape == 6 && custom.TargetSubmesh == 0);
		for (const auto& v : custom.Vertices)
		{
			CHECK(v.ModelVertex < plane.Vertices.size());
			CHECK(v.Position == plane.Vertices[v.ModelVertex].Position);
		}
		CHECK(!IO::FromModel(plane,int32_t(plane.Submeshes.size()),custom,&error));
		std::cout << "Seven asset round trips, invalid-file recovery and source mesh binding passed.\n";
	}

	Ref<Scene> Load(WorldContext& context, const std::string& id = "ClothShowcase")
	{
		Level::LevelPackage package;
		std::string error;
		const auto path = Paths::AssetRoot() / "scenes" / (id + ".wlevel");
		if (!package.Load(path,&error)) throw std::runtime_error(path.string() + ": " + error);
		auto scene = package.Instantiate(context);
		CHECK(scene);
		return scene;
	}

	void SkirtSeam()
	{
		const auto a = Read("cloth/skirt.wcloth");
		ClothSolver solver;
		std::vector<ClothParticle> particles(a.Vertices.size());
		for (size_t i=0;i<particles.size();++i)
		{
			auto& p = particles[i];
			const auto& source = a.Vertices[i];
			p.Position = p.Rest = p.Target = p.PreviousTarget = source.Position;
			p.UV = source.UV;
			p.Weights = source.Weights;
		}
		CHECK(solver.Initialize(std::move(particles),a.Indices,a.Fabric,true));
		const auto& mesh = solver.Particles;
		size_t columns = 1;
		while (columns < mesh.size() && mesh[columns].UV.y == mesh.front().UV.y) ++columns;
		CHECK(columns > 3 && columns * 3 < mesh.size() && mesh.size()%columns == 0);
		const auto verify = [&] {
			ClothFrame frame;
			frame.Shape = a.Shape;
			frame.Indices = solver.Indices;
			for (const auto& p : mesh)
			{
				frame.Positions.push_back(p.Position);
				frame.TexCoords.push_back(p.UV);
			}
			ClothDeformer::Topology topology;
			for (uint32_t detail=1; detail<=MaxClothDetail; ++detail)
			{
				CHECK(ClothDeformer::Build(frame,detail,topology));
				CHECK(topology.Indices.size()==solver.Indices.size()*detail*detail);
				std::vector<float> u;
				bool hasSeam = false;
				for (const auto& s : topology.Samples)
				{
					CHECK(s.x<mesh.size() && s.y<mesh.size() && s.z<mesh.size());
					const float x = mesh[s.x].UV.x;
					float db = mesh[s.y].UV.x-x, dc = mesh[s.z].UV.x-x;
					if (s.w & ClothDeformer::PeriodicU) { db -= std::round(db); dc -= std::round(dc); }
					float value = x + (db*float(s.w&255u) + dc*float((s.w>>8u)&255u))/float(detail);
					if (s.w & ClothDeformer::PeriodicU) value -= std::floor(value);
					if (s.w & ClothDeformer::HighSide) { value += 1.f; hasSeam = true; }
					u.push_back(value);
				}
				CHECK(hasSeam);
				for (size_t k=0; k<topology.Indices.size(); k+=3)
					for (size_t i=0; i<3; ++i)
					{
						const auto start = topology.Indices[k+i], end = topology.Indices[k+(i+1)%3];
						CHECK(start < u.size() && end < u.size());
						CHECK(std::abs(u[start]-u[end]) <= 1.f/float(columns)+1.e-5f);
					}
			}
		};
		verify();
		const size_t oldCount = mesh.size();
		const size_t v = (mesh.size()/columns/2)*columns;
		const auto midpoint = [&](size_t k) { return (mesh[k].Position+mesh[k+columns].Position)*.5f; };
		const auto start = midpoint(v+columns-2), end = midpoint(v+1);
		CHECK(solver.Cut(start,end,glm::distance(start,end)*.25f)>0);
		CHECK(mesh.size()>oldCount);
		for (size_t i=oldCount; i<mesh.size(); ++i)
			CHECK(std::min(mesh[i].UV.x,1.f-mesh[i].UV.x)<3.f/float(columns));
		verify();
		std::cout << "Welded skirt, periodic cutting and all six display subdivision levels passed.\n";
	}

	void CustomSourceAndTopology(WorldContext& context)
	{
		Asset::WModelData model;
		std::string error;
		const std::string plane = "engine/models/primitives/plane.wmodel";
		CHECK(Asset::WModelIO::ReadFile((Paths::EngineContentRoot()/"models/primitives/plane.wmodel").string(),model,&error));
		CHECK(model.Indices.size() >= 6 && !model.Submeshes.empty());
		// Split the actual plane into two disjoint index ranges sharing a vertex
		// buffer. The selected MeshRange must be the only geometry replaced.
		auto multi = model;
		auto first = model.Submeshes.front(), second = first;
		first.IndexOffset = 0;
		first.IndexCount = 3;
		second.IndexOffset = first.IndexCount;
		second.IndexCount = uint32_t(model.Indices.size())-second.IndexOffset;
		multi.Submeshes = {first,second};
		multi.Meshes = {{0,1,-1},{1,1,-1}};
		Fabric panel;
		CHECK(IO::FromModel(multi,-1,panel,&error,1));
		CHECK(panel.SourceMeshIndex==1 && panel.Indices.size()==second.IndexCount);
		CHECK(IO::MatchesModel(panel,multi,1,&error));
		CHECK(!IO::MatchesModel(panel,multi,0,&error));
		CHECK(!IO::FromModel(multi,0,panel,&error,1));
		CHECK(!IO::FromModel(multi,-1,panel,&error,2));
		CHECK(panel.SourceMeshIndex==1);
		auto unexpected = panel;
		unexpected.Vertices.front().ModelVertex = uint32_t(model.Vertices.size());
		CHECK(!IO::MatchesModel(unexpected,multi,1,&error));
		unexpected = panel;
		unexpected.SourceMeshIndex = -1;
		CHECK(!IO::MatchesModel(unexpected,multi,1,&error));
		multi.Meta.Identity = GenerateAssetId();
		panel.Model = "cloth/two-panels.wmodel";
		const auto root = Paths::AssetRoot();
		CHECK(Asset::WModelIO::WriteFile((root/panel.Model).u8string(),multi,&error));
		CHECK(IO::WriteFile((root/"cloth/panel.wcloth").u8string(),panel,&error));
		CheckSameAsset(panel,Read("cloth/panel.wcloth"));
		auto scene = Load(context);
		scene->SetActiveDataLayers(1u|4u);
		auto owner = Actor(*scene,7);
		auto& cloth = owner.GetComponent<ClothComponent>();
		auto& mr = owner.AddComponent<MeshRendererComponent>();
		mr.Mesh = AssetRef::FromPath(panel.Model);
		mr.MeshIndex = 1;
		cloth.Fabric = AssetRef::FromPath("cloth/panel.wcloth");
		cloth.Shape = 6;
		cloth.TargetSubmesh = -1;
		ClothSystem::PrepareFrame(*scene,0);
		const auto& initial = Frame(*scene,owner);
		CHECK(initial.Indices.size()==second.IndexCount && initial.ReplacesSource);
		const auto revision = initial.TopologyRevision;
		auto invalid = [&] {
			ClothSystem::PrepareFrame(*scene,0);
			const auto* f = ClothSystem::GetFrame(*scene,owner);
			CHECK(f && !f->Error.empty() && f->Positions.empty() && f->Indices.empty());
			CHECK(!ClothSystem::Grab(*scene,owner,0,glm::vec3(0.f)));
		};
		mr.MeshIndex = 0;
		invalid();
		mr.Mesh = AssetRef::FromPath(plane);
		invalid();
		mr.Mesh = AssetRef::FromPath(panel.Model);
		mr.MeshIndex = 1;
		ClothSystem::PrepareFrame(*scene,0);
		CHECK(Frame(*scene,owner).TopologyRevision!=revision);
		ClothSystem::SetWeightPreview(*scene,owner,true);
		CHECK(Frame(*scene,owner).WeightPreview && !cloth.DebugView);
		ClothSystem::SetWeightPreview(*scene,owner,false);
		CHECK(!Frame(*scene,owner).WeightPreview);
		// Grow from the small source to the complete pleated curtain between
		// display frames. A fixed-tick caller may immediately raycast the new mesh.
		owner.RemoveComponent<MeshRendererComponent>();
		cloth.Shape = 0;
		cloth.Fabric = AssetRef::FromPath("cloth/curtain.wcloth");
		ClothSystem::FixedUpdate(*scene,Dt);
		const auto& f = Frame(*scene,owner);
		CHECK(!f.ReplacesSource && f.Positions.size()==Read("cloth/curtain.wcloth").Vertices.size());
		CHECK(*std::max_element(f.Indices.begin(),f.Indices.end())<f.Positions.size());
		const auto corner = f.Indices.size()/6*3;
		const auto center = (f.Positions[f.Indices[corner]]+f.Positions[f.Indices[corner+1]]+
			f.Positions[f.Indices[corner+2]])/3.f;
		ClothHit hit;
		CHECK(ClothSystem::Raycast(*scene,owner,center+glm::vec3(0,0,cloth.Length),{0,0,-1},hit));
		CHECK(hit.Vertex < f.Positions.size() && glm::distance(hit.Point,center)<1.e-4f);
		std::cout << "Source ranges, source changes, weight display isolation and fixed-step topology passed.\n";
	}

	void SkinnedSource(WorldContext& context)
	{
		// Bind a small patch using its own skin order. Joint zero on the garment
		// deliberately refers to a different, genuinely animated character joint.
		std::string error;
		const auto models = Paths::EngineContentRoot() / "models";
		Asset::WModelData actor, patch;
		CHECK(Asset::WModelIO::ReadFile((models/"characters/mannequin.wmodel").string(),actor,&error));
		CHECK(Asset::WModelIO::ReadFile((models/"primitives/plane.wmodel").string(),patch,&error));
		CHECK(!actor.Animations.empty() && !actor.Meshes.empty() && !patch.Meshes.empty());
		const auto& clip = actor.Animations.front();
		const auto skinIndex = actor.Meshes.front().SkinIndex;
		CHECK(skinIndex>=0 && size_t(skinIndex)<actor.Skins.size());
		const auto& skin = actor.Skins[skinIndex];
		const auto palette = AnimationSystem::ComputePalette(actor,skinIndex,clip,clip.Duration*.5f);
		CHECK(palette.size() == skin.JointNames.size() && palette.size() > 1);
		const glm::vec4 witness(patch.Vertices.front().Position,1);
		auto movement = [&](size_t i) { return glm::distance(palette[i]*witness,palette.front()*witness); };
		size_t moving = 1;
		for (size_t i=2;i<palette.size();++i) if (movement(i)>movement(moving)) moving = i;
		CHECK(movement(moving)>.01f && !skin.JointNames[moving].empty());
		patch.VertexLayoutId = Asset::WModelIO::kVertexLayoutSkinned;
		patch.Meta.Identity = GenerateAssetId();
		patch.SkinVertices.resize(patch.Vertices.size());
		for (auto& v : patch.SkinVertices) v.Weights.x=1.f;
		patch.Meshes[0].SkinIndex=0;
		Asset::WModelSkin subset;
		subset.Name = skin.Name;
		subset.JointNames = {skin.JointNames[moving]};
		subset.JointNodes = {uint32_t(patch.Nodes.size())};
		subset.JointParents = {-1};
		subset.InverseBindMatrices = {skin.InverseBindMatrices[moving]};
		subset.BindTranslations = {skin.BindTranslations[moving]};
		subset.BindRotations = {skin.BindRotations[moving]};
		subset.BindScales = {skin.BindScales[moving]};
		auto joint = actor.Nodes[skin.JointNodes[moving]];
		joint.Parent = -1;
		joint.MeshIndex = -1;
		patch.Nodes.push_back(joint);
		patch.Skins = {subset};
		Fabric panel;
		CHECK(IO::FromModel(patch,-1,panel,&error));
		const auto root = Paths::AssetRoot();
		panel.Model = "cloth/bound.wmodel";
		CHECK(Asset::WModelIO::WriteFile((root/panel.Model).u8string(),patch,&error));
		CHECK(IO::WriteFile((root/"cloth/bound.wcloth").u8string(),panel,&error));
		auto scene = Load(context);
		auto character = Actor(*scene,4), cape = Actor(*scene,5);
		Actor(*scene,6).GetComponent<ClothComponent>().Enabled = 0;
		scene->SetActiveDataLayers(1u|2u);
		auto& c = cape.GetComponent<ClothComponent>();
		c.Fabric = AssetRef::FromPath("cloth/bound.wcloth");
		c.Shape = 6;
		AnimationSystem::SetPalette(character,palette);
		ClothSystem::PrepareFrame(*scene,0);
		const auto& f = Frame(*scene,cape);
		CHECK(!f.ReplacesSource && f.Positions.size()==panel.Vertices.size());
		const auto world = character.GetComponent<TransformComponent>().GetLocalMatrix() *
			cape.GetComponent<TransformComponent>().GetLocalMatrix();
		for (size_t i=0;i<panel.Vertices.size();++i)
		{
			const auto p = glm::vec3(world * palette[moving] * glm::vec4(panel.Vertices[i].Position,1.f));
			CHECK(glm::distance(p,f.Positions[i])<1.e-4f);
		}
		patch.Skins[0].JointNames[0] += "_not_bound";
		CHECK(Asset::WModelIO::WriteFile((root/panel.Model).u8string(),patch,&error));
		ClothSystem::InvalidateAsset("cloth/bound.wcloth");
		ClothSystem::PrepareFrame(*scene,0);
		const auto* rejected = ClothSystem::GetFrame(*scene,cape);
		CHECK(rejected && !rejected->Error.empty() && rejected->Positions.empty());
		AnimationSystem::ClearCache();
		std::cout << "Independent garment source skin and joint-name remapping passed.\n";
	}

	void LevelRoundTrip(WorldContext& context)
	{
		auto source = Load(context);
		CHECK(source->IsEntityInActiveDataLayers(Actor(*source,5)));
		CHECK(source->IsEntityInActiveDataLayers(Actor(*source,7)));
		CHECK(!source->IsEntityInActiveDataLayers(Actor(*source,20)));
		CHECK(!source->IsEntityInActiveDataLayers(Actor(*source,32)));
		auto owner = Actor(*source,5);
		auto& cloth = owner.GetComponent<ClothComponent>();
		auto& physics = owner.GetComponent<ClothInteractionComponent>();
		auto& damage = owner.GetComponent<ClothDamageComponent>();
		CHECK(!physics.Tearing && physics.Cutting && !damage.LimitedTearing);
		// The shipped showcase predates fragment controls. Missing fields must
		// pick up the component defaults, including the four enabled policies.
		CHECK(damage.AutoPerformance == 1 && damage.FragmentSleep == 1 &&
			damage.SimplifyMesh == 1 && damage.RecycleDust == 1);
		CHECK(damage.WakeSensitivity == 1.f && damage.MinCutDetail == .002f &&
			damage.DustDelay == 5.f && damage.InteractionPriority == 1.f);
		CHECK(!Actor(*source,6).GetComponent<ClothInteractionComponent>().Tearing);
		CHECK(Actor(*source,6).GetComponent<ClothInteractionComponent>().Cutting);
		CHECK(Actor(*source,7).GetComponent<ClothInteractionComponent>().Tearing);
		CHECK(!Actor(*source,7).GetComponent<ClothDamageComponent>().LimitedTearing);
		damage.LimitedTearing = 1;
		damage.LocalTearLimit = .23f;
		damage.GrabResistance = 2.125f;
		damage.GrabRadius = .091f;
		damage.AutoPerformance = 0;
		damage.FragmentSleep = 0;
		damage.SimplifyMesh = 0;
		damage.RecycleDust = 0;
		damage.WakeSensitivity = 2.25f;
		damage.MinCutDetail = .0035f;
		damage.DustDelay = 13.5f;
		damage.InteractionPriority = .75f;
		CHECK(cloth.TargetEntityUuid == ShowcaseBase + 4);
		CHECK(StringPool::Get().PathOf(cloth.Fabric.Path) == "cloth/cape.wcloth");
		cloth.Detail = 3;
		cloth.WindScale = 1.375f;
		cloth.Material = AssetRef::FromPath("materials/cloth/garnet_twill.wmat");
		physics.OverrideMaterial = 1;
		physics.Friction = 0.625f;
		physics.Density = 0.355f;
		physics.Tearing = 1;
		physics.TwoWay = 1;
		physics.CollisionGroup = 17;
		Level::LevelPackage captured;
		captured.SetId("ClothEdited");
		captured.CaptureFromScene(*source,"ClothEdited",64);
		captured.GetDataLayers() = {{1u,"Studio",true},{2u,"Clothing",true},{4u,"Curtain",true},{8u,"Net",false},{16u,"Table",false}};
		std::string error;
		const auto file = Paths::AssetRoot() / "scenes/ClothEdited.wlevel";
		CHECK(captured.Save(file,&error) && fs::is_regular_file(file));
		CHECK(fs::is_regular_file(Paths::AssetRoot() / "levels/ClothEdited/entities" / (std::to_string(ShowcaseBase+5)+".entity")));
		for (unsigned i=0; i<2; ++i)
		{
			auto reloaded = Load(context,"ClothEdited");
			auto e = Actor(*reloaded,5);
			const auto& c = e.GetComponent<ClothComponent>();
			const auto& p = e.GetComponent<ClothInteractionComponent>();
			const auto& d = e.GetComponent<ClothDamageComponent>();
			CHECK(d.LimitedTearing == damage.LimitedTearing && d.LocalTearLimit == damage.LocalTearLimit &&
				d.GrabResistance == damage.GrabResistance && d.GrabRadius == damage.GrabRadius);
			CHECK(d.AutoPerformance == damage.AutoPerformance && d.FragmentSleep == damage.FragmentSleep &&
				d.SimplifyMesh == damage.SimplifyMesh && d.RecycleDust == damage.RecycleDust);
			CHECK(d.WakeSensitivity == damage.WakeSensitivity && d.MinCutDetail == damage.MinCutDetail &&
				d.DustDelay == damage.DustDelay && d.InteractionPriority == damage.InteractionPriority);
			CHECK(c.Fabric.Path == cloth.Fabric.Path && c.Material.Path == cloth.Material.Path);
			CHECK(c.TargetEntityUuid == cloth.TargetEntityUuid && c.Width == cloth.Width && c.Length == cloth.Length);
			CHECK(c.WindScale == cloth.WindScale && c.TargetSubmesh == cloth.TargetSubmesh);
			CHECK(c.Columns == cloth.Columns && c.Rows == cloth.Rows && c.Shape == cloth.Shape && c.Preset == cloth.Preset);
			CHECK(c.Enabled == cloth.Enabled && c.Detail == cloth.Detail && c.DebugView == cloth.DebugView && c.AutoLod == cloth.AutoLod);
			CHECK(!std::memcmp(&p,&physics,sizeof(p)));
			CHECK(!reloaded->IsEntityInActiveDataLayers(Actor(*reloaded,20)));
			CHECK(Actor(*reloaded,4).HasComponent<SkinnedMeshRendererComponent>());
		}
		std::cout << "Cloth, interaction and damage survived two independent level loads.\n";
	}


	void QualityRoundTrip(const Project& isolated, WorldContext& context)
	{
		using Manifest = Asset::ProjectManifest;
		const auto path = isolated.Directory/"projects/default/project.we.yaml";
		fs::copy_file(Root.parent_path()/"project.we.yaml",path);
		std::string error;
		Manifest saved;
		CHECK(Manifest::Load(path,&saved,&error));
		CHECK(saved.Physics.Cloth == ClothQualitySettings{});
		const auto defaults = PhysicsSettings::Get();
		const ClothQualitySettings full {9.25f,ClothQualityMode::Full};
		const ClothQualitySettings budget {4.75f,ClothQualityMode::Budget};
		for (const auto& quality : {full,budget,ClothQualitySettings{}})
		{
			saved.Physics.Cloth = quality;
			CHECK(Manifest::Save(path,saved,&error));
			Manifest read;
			CHECK(Manifest::Load(path,&read,&error));
			CHECK(read.Physics == saved.Physics);
			const auto fresh = isolated.Directory/(std::string(ClothQualityName(quality.Mode))+".we.yaml");
			CHECK(Manifest::Save(fresh,read,&error));
			Manifest written;
			CHECK(Manifest::Load(fresh,&written,&error));
			CHECK(written.Physics.Cloth == quality);
		}
		for (const auto bad : {-1.f, 0.f, .499f, 16.01f, std::numeric_limits<float>::quiet_NaN()})
		{
			saved.Physics.Cloth.BudgetMs = bad;
			CHECK(!Manifest::Save(path,saved,&error));
		}
		saved.Physics.Cloth = budget;
		PhysicsSettings::Apply(saved);
		auto level = Load(context), page = Load(context);
		ClothSystem::SetAssetPreview(*page);
		for (auto* scene : {level.get(),page.get()})
		{
			scene->SetActiveDataLayers(1u|4u);
			ClothSystem::SetPreviewQuality(*scene,&full);
			ClothSystem::PrepareFrame(*scene,Dt);
		}
		const auto& live = Frame(*level,Actor(*level,7));
		const auto& preview = Frame(*page,Actor(*page,7));
		CHECK(live.Quality==budget && preview.Quality==full && preview.PerformancePressure==0.f);
		CHECK(live.EffectiveSubsteps>0 && live.EffectiveIterations>0 && preview.EffectiveIterations>0);
		CHECK(preview.Quality.TargetMs()==0.f && live.Quality.TargetMs()==budget.BudgetMs);
		ClothSystem::SetPreviewQuality(*page,nullptr);
		ClothSystem::PrepareFrame(*page,0.f);
		CHECK(preview.Quality==budget && PhysicsSettings::Get().Cloth==budget);
		// A saved timeline frame owns no interactive solver. Even callers
		// outside the studio must not edit the hidden live cloth through it.
		auto owner = Actor(*page,7);
		const auto& config = owner.GetComponent<ClothComponent>();
		const auto savedPose = std::make_shared<ClothFrame>(preview);
		const auto mid = (config.Rows/2)*config.Columns + config.Columns/2;
		const auto p = preview.Positions.at(mid);
		const auto edge = preview.Positions.at(mid+1)-p;
		const auto side = preview.Positions.at(mid+config.Columns)-p;
		const auto direction = glm::normalize(glm::cross(edge,side));
		const auto eye = p+(edge+side)/4.f-direction*config.Length;
		ClothHit hit;
		CHECK(ClothSystem::Raycast(*page,owner,eye,direction,hit));
		CHECK(ClothSystem::SetPreviewFrame(*page,owner,savedPose));
		CHECK(!ClothSystem::Raycast(*page,owner,eye,direction,hit));
		CHECK(!ClothSystem::Grab(*page,owner,mid,p+edge));
		CHECK(!ClothSystem::Cut(*page,owner,p-3.f*edge,p+3.f*edge,glm::length(edge)));
		ClothSystem::SingleStep(*page,owner);
		ClothSystem::Reset(*page,owner);
		ClothSystem::PrepareFrame(*page,Dt);
		CHECK(!ClothSystem::IsPaused(*page,owner));
		CHECK(ClothSystem::SetPreviewFrame(*page,owner,{}));
		ClothSystem::PrepareFrame(*page,0.f);
		CHECK(savedPose->Positions==preview.Positions && savedPose->TopologyRevision==preview.TopologyRevision);
		CHECK(ClothSystem::Raycast(*page,owner,eye,direction,hit));
		CHECK(ClothSystem::Cut(*page,owner,p-3.f*edge,p+3.f*edge,glm::length(edge))>0);
		PhysicsSettings::Set(defaults);
		fs::remove(path);
		std::cout << "Cloth quality persisted, isolated preview override and project inheritance verified.\n";
	}

	void PreviewAndIsolation(WorldContext& context)
	{
		auto a = Load(context), b = Load(context);
		a->SetActiveDataLayers(1u|4u);
		b->SetActiveDataLayers(1u|4u);
		auto play = CreateRef<Scene>(context);
		Scene::CopyScene(a,play);
		CHECK(play->GetActiveDataLayers() == a->GetActiveDataLayers());
		CHECK(play->IsEntityInActiveDataLayers(Actor(*play,7)));
		CHECK(!play->IsEntityInActiveDataLayers(Actor(*play,5)));
		CHECK(!play->IsEntityInActiveDataLayers(Actor(*play,20)));
		play->OnRuntimeStart();
		play->OnFixedUpdate(Timestep(Dt));
		ClothSystem::PrepareFrame(*play,Dt);
		CHECK(Frame(*play,Actor(*play,7)).Positions.size() == Read("cloth/curtain.wcloth").Vertices.size());
		CHECK(!ClothSystem::GetFrame(*play,Actor(*play,5)));
		CHECK(!ClothSystem::GetFrame(*play,Actor(*play,20)));
		CHECK(!ClothSystem::GetFrame(*play,Actor(*play,32)));
		play->OnRuntimeStop();
		play->SetActiveDataLayers(1u|8u);
		CHECK(!a->IsEntityInActiveDataLayers(Actor(*a,20)));
		auto ea = Actor(*a,7), eb = Actor(*b,7);
		CHECK(static_cast<entt::entity>(ea) == static_cast<entt::entity>(eb));
		auto& tr = ea.GetComponent<TransformComponent>();
		tr.SetScale({1.21f,0.84f,0.76f});
		tr.SetRotation(glm::vec3(0.09f,-0.37f,0.12f));
		const glm::mat4 root = tr.GetLocalMatrix();
		ClothSystem::PrepareFrame(*a,0);
		ClothSystem::PrepareFrame(*b,0);
		CHECK(!ClothSystem::GetFrame(*a,Actor(*a,5)));
		const auto original = Read("cloth/curtain.wcloth");
		const auto expected = [&](size_t k) { return glm::vec3(root * glm::vec4(original.Vertices[k].Position,1)); };
		const auto& first = Frame(*a,ea);
		CHECK(first.Positions.size() == original.Vertices.size() && first.Indices == original.Indices);
		for (size_t k=0; k<original.Vertices.size(); ++k)
		{
			CHECK(glm::distance(expected(k),first.Positions[k])<1.e-5f);
			CHECK(std::abs(glm::length(first.Normals[k])-1.f)<1.e-4f);
			CHECK(std::abs(glm::dot(first.Normals[k],glm::vec3(first.Tangents[k])))<1.e-4f);
		}
		const auto stable = Frame(*b,eb).Positions;
		const auto before = first.Positions;
		ClothSystem::SetPaused(*a,ea,true);
		ClothSystem::PrepareFrame(*a,Dt*2.f);
		CHECK(Frame(*a,ea).Positions == before);
		ClothSystem::SingleStep(*a,ea);
		ClothSystem::PrepareFrame(*a,Dt);
		const auto stepped = Frame(*a,ea).Positions;
		CHECK(glm::distance(stepped.back(),before.back())>1.e-6f);
		for (size_t k=0; k<stepped.size(); ++k)
			if (original.Vertices[k].Weights.Pin == 1.f)
				CHECK(glm::distance(expected(k),stepped[k]) < 0.001f);
		ClothSystem::PrepareFrame(*a,Dt);
		CHECK(Frame(*a,ea).Positions == stepped);
		CHECK(Frame(*b,eb).Positions == stable && !ClothSystem::IsPaused(*b,eb));
		auto painted = original;
		painted.Vertices.back().Weights.Pin = 1.f;
		CHECK(ClothSystem::SetPreviewAsset(*a,ea,painted));
		ClothSystem::PrepareFrame(*a,0.f);
		CHECK(Frame(*a,ea).Weights.back().Pin == 1.f);
		CHECK(ClothSystem::PeekAsset(*b,eb)->Vertices.back().Weights.Pin == 0.f);
		auto& c = ea.GetComponent<ClothComponent>();
		c.Preset = 5;
		ClothSystem::PrepareFrame(*a,0.f);
		CHECK(ClothSystem::PeekAsset(*a,ea)->Vertices.back().Weights.Pin == 1.f);
		ClothSystem::ClearPreviewAsset(*a,ea);
		ClothSystem::PrepareFrame(*a,0.f);
		CHECK(Frame(*a,ea).Weights.back().Pin == 0.f);
		CHECK(Frame(*a,ea).Positions == stepped);
		const auto& grid = Frame(*a,ea).Positions;
		const auto mid = grid.size()/2;
		const auto span = glm::distance(grid[mid],grid[mid+1]);
		const auto from = grid[mid] - glm::normalize(grid[mid+1]-grid[mid])*span*3.6f;
		const auto to = grid[mid] + glm::normalize(grid[mid+1]-grid[mid])*span*3.6f;
		const auto cut = ClothSystem::Cut(*a,ea,from,to,span);
		CHECK(cut>0 && Frame(*a,ea).CutSegments == cut);
		CHECK(Frame(*a,ea).Positions.size() > before.size());
		const auto tornTopology = Frame(*a,ea).TopologyRevision;
		const auto cutPositions = Frame(*a,ea).Positions;
		const auto& sliced = Frame(*a,ea);
		CHECK(sliced.EdgeDamage.size() == sliced.Indices.size());
		const auto lips = std::count(sliced.EdgeDamage.begin(),sliced.EdgeDamage.end(),uint8_t(1));
		CHECK(lips >= cut * 2 && std::count(sliced.EdgeDamage.begin(),sliced.EdgeDamage.end(),uint8_t(2)) == 0);
		{
			// The distant profile retains every surface triangle and one
			// two-sided strip on both lips of the actual cut.
			ClothDeformer::Topology thin;
			ClothDeformer::Scratch scratch;
			scratch.ThinRims=true;
			CHECK(ClothDeformer::Build(sliced,1,thin,scratch));
			CHECK(thin.Indices.size()==sliced.Indices.size()+6*lips);
			CHECK(std::equal(sliced.Indices.begin(),sliced.Indices.end(),thin.Indices.begin()));
			CHECK(*std::max_element(thin.Indices.begin(),thin.Indices.end())<thin.Samples.size());
			for (size_t k=sliced.Positions.size(); k<thin.Samples.size(); ++k)
				CHECK((thin.Samples[k].w & ClothDeformer::RimMask)==ClothDeformer::RimTop);
		}
		for (const auto detail : {1u,3u,5u})
		{
			ClothDeformer::Topology rim;
			CHECK(ClothDeformer::Build(sliced,detail,rim));
			CHECK(rim.Indices.size() >= sliced.Indices.size()*detail*detail + lips * 18 * detail);
			CHECK(*std::max_element(rim.Indices.begin(),rim.Indices.end()) < rim.Samples.size());
			CHECK(std::any_of(rim.Samples.begin(),rim.Samples.end(),[](auto v) {
				return (v.w & ClothDeformer::RimMask) == ClothDeformer::RimBottom;
			}));
			CHECK(std::none_of(rim.Samples.begin(),rim.Samples.end(),[](auto v) { return v.w & ClothDeformer::Torn; }));
		}
		// A live paint operation on the original mesh must update the new
		// interpolated particles and both lips without discarding the cut.
		painted = original;
		for (auto& v : painted.Vertices) v.Weights.Strength = .625f;
		CHECK(ClothSystem::SetPreviewAsset(*a,ea,painted));
		ClothSystem::PrepareFrame(*a,0.f);
		CHECK(Frame(*a,ea).Positions == cutPositions && Frame(*a,ea).TopologyRevision == tornTopology);
		for (const auto& v : Frame(*a,ea).Weights) CHECK(std::abs(v.Strength-.625f)<1.e-5f);
		ClothSystem::ClearPreviewAsset(*a,ea);
		ClothSystem::PrepareFrame(*a,0.f);
		CHECK(Frame(*a,ea).Positions == cutPositions && Frame(*a,ea).TopologyRevision == tornTopology);
		CHECK(Frame(*a,ea).Weights.back().Strength > .99f);
		ea.GetComponent<ClothInteractionComponent>().Cutting = 0;
		CHECK(ClothSystem::Cut(*a,ea,from,to,span) == 0 && Frame(*a,ea).TopologyRevision == tornTopology);
		CHECK(Frame(*b,eb).Positions == stable && !Frame(*b,eb).CutSegments);
		ClothSystem::InvalidateAsset("cloth/cape.wcloth");
		ClothSystem::PrepareFrame(*a,0);
		CHECK(Frame(*a,ea).CutSegments == cut);
		ClothSystem::Reset(*a,ea);
		ClothSystem::PrepareFrame(*a,0.f);
		CHECK(Frame(*a,ea).Positions == before && !Frame(*a,ea).CutSegments);
		c.Enabled = 0;
		ClothSystem::PrepareFrame(*a,Dt);
		CHECK(!ClothSystem::GetFrame(*a,ea));
		c.Enabled = 1;
		c.TargetEntityUuid = ShowcaseBase+1000;
		ClothSystem::PrepareFrame(*a,0);
		const auto* unavailable = ClothSystem::GetFrame(*a,ea);
		CHECK(unavailable && unavailable->Positions.empty() && !unavailable->Error.empty());
		c.TargetEntityUuid = 0;
		ClothSystem::PrepareFrame(*a,0);
		CHECK(Frame(*a,ea).Positions == before);
		c.AutoLod = 1;
		auto& interaction = ea.GetComponent<ClothInteractionComponent>();
		interaction.TwoWay = interaction.Tearing = interaction.Cutting = 0;
		const auto eye = Actor(*a,3).GetComponent<TransformComponent>().Location;
		const auto at = tr.Location;
		tr.SetLocation(eye + glm::vec3(0,0,-60.f * c.Width));
		ClothSystem::PrepareFrame(*a,Dt);
		CHECK(Frame(*a,ea).Sleeping && Frame(*a,ea).Detail==1);
		tr.SetLocation(at);
		ClothSystem::PrepareFrame(*a,Dt);
		CHECK(!Frame(*a,ea).Sleeping && Frame(*a,ea).Detail==c.Detail);
		ClothSystem::Clear(*a);
		CHECK(!ClothSystem::GetFrame(*a,ea) && Frame(*b,eb).Positions == stable);
		std::cout << "Independent preview, nonuniform scaling, pins, painting, cut, reset, LOD and rebinding passed.\n";
	}

	// Signed sphere-to-mesh clearance on the actual simulated triangles, including
	// the interiors and edges between particles. Negative means penetration.
	float SphereGap(const ClothFrame& cloth, const glm::vec3& center, float radius)
	{
		float distanceSq = std::numeric_limits<float>::max();
		for (size_t k = 0; k < cloth.Indices.size(); k += 3)
		{
			const auto a = cloth.Positions[cloth.Indices[k]] - center;
			const auto b = cloth.Positions[cloth.Indices[k+1]] - center;
			const auto c = cloth.Positions[cloth.Indices[k+2]] - center;
			const auto normal = glm::cross(b-a,c-a);
			const float normSq = glm::dot(normal,normal);
			if (normSq > 0.f && glm::dot(glm::cross(a,b),normal) >= 0.f &&
				glm::dot(glm::cross(b,c),normal) >= 0.f && glm::dot(glm::cross(c,a),normal) >= 0.f)
			{
				const float d = glm::dot(a,normal);
				distanceSq = std::min(distanceSq,d*d/normSq);
				continue;
			}
			auto edge = [&](glm::vec3 start,glm::vec3 end) {
				const auto ab = end-start;
				const float t = std::clamp(-glm::dot(ab,start) / std::max(1.e-20f,glm::dot(ab,ab)),0.f,1.f);
				const auto q = start + ab*t;
				distanceSq = std::min(distanceSq,glm::dot(q,q));
			};
			edge(a,b);
			edge(b,c);
			edge(c,a);
		}
		return std::sqrt(distanceSq) - radius;
	}

	// The same suspended canvas and weight run twice. Only the reciprocal impulse changes.
	struct Suspension
	{
		float RestHeight = 0, Radius = 0, MinHeight = 0, FinalHeight = 0, Sag = 0, ImpulseDy = 0;
		float MaxPinError = 0;
		float MinGap = std::numeric_limits<float>::max(), FinalGap = 0.f, RestJitter = 0.f;
		float MaxHeight = 0.f, StartHeight = 0.f;
		uint32_t ContactSteps = 0;
	};
	Suspension Drop(WorldContext& context, bool twoWay)
	{
		auto scene = Load(context);
		scene->SetActiveDataLayers(1u|8u);
		auto net = Actor(*scene,20);
		auto weight = Actor(*scene,21);
		// The table shares this floor plan. Its inactive layer must not support the weight.
		CHECK(!scene->IsEntityInActiveDataLayers(Actor(*scene,30)));
		CHECK(!scene->IsEntityInActiveDataLayers(Actor(*scene,11)));
		auto& options = net.GetComponent<ClothInteractionComponent>();
		options.TwoWay = twoWay;
		const auto& xf = weight.GetComponent<TransformComponent>();
		Suspension result;
		result.Radius = weight.GetComponent<SphereCollider3DComponent>().Radius * xf.Scale.x;
		const auto surface = Read("cloth/net.wcloth");
		const auto root = net.GetComponent<TransformComponent>().GetLocalMatrix();
		const auto restPoint = [&](size_t i) { return glm::vec3(root*glm::vec4(surface.Vertices[i].Position,1.f)); };
		const auto center = surface.Vertices.size()/2;
		result.RestHeight = restPoint(center).y;
		result.MinHeight = xf.Location.y;
		result.StartHeight = xf.Location.y;
		CHECK(result.MinHeight - result.Radius > result.RestHeight);
		scene->OnRuntimeStart();
		CHECK(scene->IsPhysics3DRunning());
		const auto* dynamics = scene->GetPhysics3DWorld();
		std::vector<ClothCollider> shapes;
		const glm::vec3 margin(result.Radius+surface.Fabric.Thickness);
		dynamics->CollectClothColliders(xf.Location-margin,xf.Location+margin,net,Dt,shapes);
		const auto sphere = std::find_if(shapes.begin(),shapes.end(),[](const ClothCollider& c) {
			return c.Kind == ClothColliderKind::Sphere;
		});
		std::cout << "Jolt preflight sphere at " << xf.Location.x << "," << xf.Location.y << "," << xf.Location.z
				  << " radius=" << result.Radius << " nearbyShapes=" << shapes.size()
				  << " collideWorld=" << unsigned(options.CollideWorld) << " sensor=" << weight.GetComponent<RigidBody3DComponent>().IsSensor << std::endl;
		CHECK(sphere != shapes.end());
		CHECK(glm::distance(sphere->A,xf.Location) < 1.e-4f);
		CHECK(std::abs(sphere->Radius-result.Radius) < 1.e-4f && sphere->InverseMass>0);
		float lastY = result.MinHeight, lastDy = 0;
		constexpr int ticks = int(6.f / Dt + .5f);
		for (int tick=0; tick<ticks; ++tick)
		{
			scene->OnFixedUpdate(Timestep(Dt));
			ClothSystem::PrepareFrame(*scene,Dt);
			const auto& frame = Frame(*scene,net);
			glm::vec3 position;
			CHECK(dynamics->TryGetBodyTransform(weight,&position,nullptr));
			CHECK(std::isfinite(position.y));
			CHECK(glm::distance(position,xf.Location) < 1.e-4f);
			if (twoWay)
			{
				result.FinalGap = SphereGap(frame,position,result.Radius);
				if (result.FinalGap < surface.Fabric.Thickness)
				{
					CHECK(frame.EffectiveSubsteps >= options.Substeps);
					CHECK(frame.EffectiveIterations >= options.Iterations);
				}
				result.MinGap = std::min(result.MinGap,result.FinalGap);
				result.MaxHeight = std::max(result.MaxHeight,position.y);
				if (tick >= ticks - int(1.f/Dt+.5f))
					result.RestJitter = std::max(result.RestJitter,std::abs(position.y-lastY));
			}
			const auto dy = (position.y - lastY) / Dt;
			result.ImpulseDy = std::max(result.ImpulseDy,dy-lastDy);
			result.MinHeight = std::min(result.MinHeight,position.y);
			result.FinalHeight = position.y;
			result.Sag = std::max(result.Sag,result.RestHeight-frame.Positions[center].y);
			for (size_t i=0; i<surface.Vertices.size(); ++i)
				if (surface.Vertices[i].Weights.Pin == 1.f)
					result.MaxPinError = std::max(result.MaxPinError,glm::distance(restPoint(i),frame.Positions[i]));
			if (*std::max_element(frame.Contact.begin(),frame.Contact.end())>0.f) ++result.ContactSteps;
			lastY = position.y;
			lastDy = dy;
		}
		if (twoWay)
		{
			scene->SetActiveDataLayers(1u);
			scene->OnFixedUpdate(Timestep(Dt));
			ClothSystem::PrepareFrame(*scene,Dt);
			CHECK(!ClothSystem::GetFrame(*scene,net));
			const auto hasWeight = [&] {
				shapes.clear();
				dynamics->CollectClothColliders(xf.Location-margin,xf.Location+margin,net,Dt,shapes);
				return std::any_of(shapes.begin(),shapes.end(),[](const ClothCollider& c) {
					return c.Kind == ClothColliderKind::Sphere && c.InverseMass > 0.f;
				});
			};
			CHECK(!hasWeight());
			scene->SetActiveDataLayers(1u|8u);
			scene->OnFixedUpdate(Timestep(Dt));
			ClothSystem::PrepareFrame(*scene,Dt);
			CHECK(hasWeight() && Frame(*scene,net).Positions.size()==surface.Vertices.size());
		}
		scene->OnRuntimeStop();
		CHECK(!ClothSystem::GetFrame(*scene,net));
		std::cout << (twoWay ? "Loaded" : "One way") << " weight center min=" << result.MinHeight
			<< " final=" << result.FinalHeight << " sag=" << result.Sag << " dv=" << result.ImpulseDy
			<< " contacts=" << result.ContactSteps << " maxPinError=" << result.MaxPinError;
		if (twoWay) std::cout << " minGap=" << result.MinGap << " finalGap=" << result.FinalGap
			<< " restJitter=" << result.RestJitter << " peak=" << result.MaxHeight;
		std::cout << std::endl;
		return result;
	}

	void EditorShowcaseRoundTrip(WorldContext& context)
	{
		const auto entry = Paths::AssetRoot() / "scenes/ClothShowcase.wlevel";
		Level::LevelPackage original;
		CHECK(original.Load(entry));
		CHECK(original.GetId() != original.GetName());

		// The Levels panel adopts a package after asynchronous loading.
		EditorDocument document(context);
		CHECK(document.AdoptLoadedLevel(entry, original, original.Instantiate(context)));
		auto partition = document.GetPartitionSettings();
		partition.GridCellSize /= 2;
		partition.StreamingRadius = 3.f * partition.GridCellSize;
		partition.GridPlane = Level::PartitionGridPlane::Full3D;
		document.MutablePartitionSettings() = partition;
		Actor(*document.GetScene(), 7).GetComponent<ClothComponent>().WindScale = 1.375f;
		auto& damage = Actor(*document.GetScene(), 7).GetComponent<ClothDamageComponent>();
		damage.FragmentSleep = 0;
		damage.RecycleDust = 0;
		damage.WakeSensitivity = .1f;
		damage.MinCutDetail = 0.f;
		damage.DustDelay = 60.f;
		damage.InteractionPriority = 4.f;
		CHECK(document.SaveTo(entry));

		const auto copy = entry.parent_path() / "ClothCopy.wlevel";
		CHECK(document.SaveTo(copy));
		for (const auto& path : { entry, copy })
		{
			Level::LevelPackage saved;
			CHECK(saved.Load(path));
			CHECK(saved.GetId() == path.stem().string());
			CHECK(saved.GetName() == (path == entry ? original.GetName() : copy.stem().string()));
			CHECK(saved.GetEntityCount() == original.GetEntityCount());
			CHECK(saved.GetDataLayers().size() == original.GetDataLayers().size());
			EditorDocument reopened(context);
			CHECK(reopened.LoadFromFile(path));
			const auto& settings = reopened.GetPartitionSettings();
			CHECK(settings.GridCellSize == partition.GridCellSize && settings.GridPlane == partition.GridPlane);
			CHECK(settings.StreamingRadius == partition.StreamingRadius);
			auto& scene = *reopened.GetScene();
			CHECK(scene.GetWorldSettings().LevelScript == "scripts/levels/ClothShowcase.luau");
			CHECK(Actor(scene, 7).GetComponent<ClothComponent>().WindScale == 1.375f);
			const auto& savedDamage = Actor(scene, 7).GetComponent<ClothDamageComponent>();
			CHECK(savedDamage.AutoPerformance && !savedDamage.FragmentSleep &&
				savedDamage.SimplifyMesh && !savedDamage.RecycleDust);
			CHECK(savedDamage.WakeSensitivity == .1f && savedDamage.MinCutDetail == 0.f &&
				savedDamage.DustDelay == 60.f && savedDamage.InteractionPriority == 4.f);
			CHECK(scene.IsEntityInActiveDataLayers(Actor(scene, 5)));
			CHECK(scene.IsEntityInActiveDataLayers(Actor(scene, 7)));
			CHECK(!scene.IsEntityInActiveDataLayers(Actor(scene, 20)));
			CHECK(!scene.IsEntityInActiveDataLayers(Actor(scene, 32)));
		}
	}

	size_t ClothIslandCount(const ClothFrame& frame, std::vector<uint32_t>* labels = nullptr)
	{
		// Use shared particle indices, so even a single connecting corner
		// between two otherwise independent lips is detected.
		std::vector<uint32_t> parent(frame.Positions.size());
		for (uint32_t i=0; i<parent.size(); ++i) parent[i] = i;
		auto root = [&](uint32_t i) {
			while (parent[i]!=i) { parent[i]=parent[parent[i]]; i=parent[i]; }
			return i;
		};
		size_t islands = parent.size();
		for (size_t i=0; i<frame.Indices.size(); i+=3)
		{
			auto a = root(frame.Indices[i]);
			for (size_t k=1; k<3; ++k)
			{
				auto b = root(frame.Indices[i+k]);
				if (a!=b) { parent[b]=a; --islands; }
			}
		}
		if (labels)
		{
			for (uint32_t i=0; i<parent.size(); ++i) parent[i] = root(i);
			*labels = std::move(parent);
		}
		return islands;
	}

#include "ClothStreamParity.inl"

	// Check the actual input to ClothDeform.slang. A cut duplicates particles
	// with identical UVs and (initially) identical positions. Neither is a
	// valid way to decide which lip owns a display sample.
	void CheckDisplayMapping(const ClothFrame& published, bool splitCurtain)
	{
		using namespace ClothDeformer;
		ClothFrame frame = published;
		std::vector<uint32_t> island;
		const auto pieces = ClothIslandCount(frame,&island);
		CHECK(!splitCurtain || pieces==2);
		CHECK(frame.EdgeDamage.size()==frame.Indices.size());
		CHECK(frame.Resting.size()==frame.Positions.size() && frame.PrevPositions.size()==frame.Positions.size());
		CHECK(frame.TexCoords.size()==island.size() && !island.empty());
		const auto hem = std::max_element(frame.TexCoords.begin(),frame.TexCoords.end(),
			[](const auto& a, const auto& b) { return a.y<b.y; });
		const auto lower = island[hem-frame.TexCoords.begin()];
		CHECK(std::none_of(frame.Resting.begin(),frame.Resting.end(),[](uint8_t s) { return s==2; }));
		std::vector<std::vector<size_t>> incident(island.size());
		for (size_t i=0; i<frame.Indices.size(); ++i) incident[frame.Indices[i]].push_back(i-i%3);
		const auto local = [&](const glm::uvec4& s) {
			bool y = s.y==s.x, z = s.z==s.x;
			for (size_t face : incident[s.x])
			{
				const auto* t = frame.Indices.data()+face;
				const bool hasY = t[0]==s.y || t[1]==s.y || t[2]==s.y;
				const bool hasZ = t[0]==s.z || t[1]==s.z || t[2]==s.z;
				if (hasY && hasZ) return true;
				y |= hasY;
				z |= hasZ;
			}
			// Only a control's incoming/outgoing hem neighbours can be
			// on different faces. Edge altitude needs one actual opposite.
			return !(s.w&65535u) && y && z;
		};
		Scratch scratch;
		Topology mesh;
		Partition partition;
		std::vector<Control> packed;
		const auto verifyPartition = [&] {
			PartitionResting(frame,mesh,partition,scratch);
			const auto& stream = partition.Stream;
			const auto& controls = partition.ControlSources;
			CHECK(controls.size()==frame.Resting.size()-std::count(frame.Resting.begin(),frame.Resting.end(),2));
			CHECK(partition.MovingControls==uint32_t(std::count(frame.Resting.begin(),frame.Resting.end(),0)));
			CHECK(stream.Detail==mesh.Detail && partition.MovingSamples<=stream.Samples.size());
			const auto unpack = [&](uint32_t id) {
				auto s = stream.Samples.at(id);
				s.x = controls.at(s.x);
				s.y = controls.at(s.y);
				s.z = controls.at(s.z);
				return s;
			};
			// A previously packed frame and a moving-prefix update must yield
			// exactly the same controls as the current, fully published pose.
			for (size_t i=0; i<partition.MovingControls; ++i)
				frame.Positions[controls[i]] = published.PrevPositions[controls[i]];
			Pack(frame,0,packed,&partition);
			frame.Positions = published.Positions;
			Pack(frame,0,packed,&partition,false);
			for (uint32_t i=0; i<controls.size(); ++i)
			{
				const uint32_t v = controls[i];
				CHECK(frame.Resting.at(v)==(i<partition.MovingControls ? 0 : 1));
				CHECK(glm::vec3(packed[i].PositionStress)==frame.Positions[v]);
				CHECK(glm::vec2(packed[i].UvPinThickness)==frame.TexCoords[v]);
				// HemTangentDelta indexes this prefix by *packed control* ID.
				if (mesh.Detail>1) CHECK(unpack(i)==mesh.Samples.at(v));
			}
			size_t out = 0;
			for (uint32_t id : mesh.Indices)
			{
				const auto& sample = mesh.Samples.at(id);
				if (frame.Resting[sample.x]==2) continue;
				const auto slot = stream.Indices.at(out++);
				if (unpack(slot)!=sample || (!frame.Resting[sample.x] && slot>=partition.MovingSamples))
					throw std::runtime_error("cloth remap changed a display corner or left it outside the moving prefix");
			}
			CHECK(out==stream.Indices.size());
		};

		// Reuse the same storage through close-up, distant and thin-rim LODs.
		for (uint32_t lod=0; lod<=MaxClothDetail; ++lod)
		{
			const uint32_t d = lod ? lod : 1;
			scratch.ThinRims = lod==0;
			frame.Resting = published.Resting;
			CHECK(Build(frame,d,mesh,scratch) && mesh.Detail==d);
			const size_t surface = frame.Indices.size()*d*d;
			CHECK(mesh.Indices.size()>surface && mesh.Indices.size()%3==0);
			bool seam = false;
			for (const auto& s : mesh.Samples)
			{
				// Even a zero-weight opposite control bounds the edge lift.
				// The other two lanes of a control carry its hem neighbours.
				if (island.at(s.x)!=island.at(s.y) || island.at(s.x)!=island.at(s.z) || !local(s))
					throw std::runtime_error("cloth interpolation or rim tangent crosses a cut");
				seam |= (s.w & HighSide)!=0;
			}
			CHECK(seam==(frame.Shape==3));
			for (size_t i=0; i<mesh.Indices.size(); i+=3)
			{
				const auto piece = island[mesh.Samples.at(mesh.Indices[i]).x];
				const size_t face = i/(3*d*d)*3;
				glm::ivec2 uv[3];
				for (size_t j=0; j<3; ++j)
				{
					const auto& s = mesh.Samples.at(mesh.Indices[i+j]);
					if (island[s.x]!=piece) throw std::runtime_error("cloth display triangle bridges islands");
					if (i>=surface) continue;
					// Use integer barycentrics, independent of physical strain.
					// Each subtriangle must tile one unit of its own source face.
					const int b = s.w&255u, c = (s.w>>8u)&255u;
					if (b+c>=int(d)) throw std::runtime_error("invalid cloth barycentric weights");
					uv[j] = glm::ivec2(0);
					const auto add = [&](uint32_t v, int weight) {
						if (!weight) return;
						if (v==frame.Indices[face+1]) uv[j].x += weight;
						else if (v==frame.Indices[face+2]) uv[j].y += weight;
						else if (v!=frame.Indices[face]) throw std::runtime_error("cloth sample outside parent face");
					};
					add(s.x,int(d)-b-c);
					add(s.y,b);
					add(s.z,c);
				}
				if (i<surface)
				{
					const auto u = uv[1]-uv[0], v = uv[2]-uv[0];
					if (u.x*v.y-u.y*v.x!=1) throw std::runtime_error("cloth subdivision lost area or reversed winding");
				}
			}
			// Exercise the renderer's state transitions on whole, actual
			// connected components. Only the local display snapshot is changed.
			constexpr uint8_t transitions[] = {1,0,1,2};
			UnitPatches patches;
			for (uint8_t state : transitions)
			{
				for (size_t i=0; i<island.size(); ++i)
					frame.Resting[i] = island[i]==lower ? state : 0;
				verifyPartition();
				if (splitCurtain && lod==1)
				{
					const bool cold = patches.Owner.empty() || state==2;
					CHECK(CheckEditedStream(frame,patches)==(cold ? 0 : frame.Indices.size()/3));
				}
			}
			// Also cover a topology rebuilt after retirement (e.g. a camera
			// change), when Build has already omitted the retired triangles.
			if (splitCurtain)
			{
				const auto visible = partition.Stream;
				CHECK(!visible.Indices.empty() && visible.Indices.size()<mesh.Indices.size());
				CHECK(Build(frame,d,mesh,scratch));
				verifyPartition();
				CHECK(partition.Stream.Indices==visible.Indices && partition.Stream.Samples==visible.Samples);
			}
		}
	}

	void SurfaceBlade(WorldContext& context)
	{
		auto scene = Load(context);
		scene->SetActiveDataLayers(1u|4u);
		auto curtain = Actor(*scene,7);
		const auto& config = curtain.GetComponent<ClothComponent>();
		const auto fabric = Read("cloth/curtain.wcloth");
		ClothSystem::PrepareFrame(*scene,0.f);
		ClothSystem::SetPaused(*scene,curtain,true);
		const auto& f = Frame(*scene,curtain);
		CHECK(ClothIslandCount(f)==1 && f.Positions.size()==fabric.Vertices.size());
		const size_t row = (config.Rows/2)*config.Columns;
		const float y = .5f*(f.Positions[row].y+f.Positions[row+config.Columns].y);
		glm::vec3 low = f.Positions[0], high = low;
		for (const auto& p : f.Positions) { low=glm::min(low,p); high=glm::max(high,p); }
		const float pitch = (high.x-low.x)/(config.Columns-1);
		const float left = low.x-pitch, right = high.x+pitch, center = .5f*(left+right);
		const float radius = 5.f*fabric.Fabric.Thickness;
		const auto ray = [&](float x) { return ClothBladeRay{{x,y,high.z+config.Length},{0,0,-1}}; };
		const auto cut = [&](const std::vector<ClothBladeRay>& path, bool resume=false) {
			return ClothSystem::CutSurfaceStroke(*scene,curtain,path,radius,resume);
		};
		const auto reset = [&](size_t islands=1) {
			ClothSystem::Reset(*scene,curtain);
			ClothSystem::PrepareFrame(*scene,0.f);
			CHECK(!f.CutSegments && ClothIslandCount(f)==islands);
		};
		auto a = ray(left), b = ray(right), mid = ray(center);
		const auto topology = f.TopologyRevision;
		CHECK(!cut({a,a}) && !cut({mid,mid}));
		a.Limit = b.Limit = config.Length-pitch;
		CHECK(!cut({a,b}) && f.TopologyRevision==topology);
		a = ray(left);
		b = ray(right);
		mid.Limit = 0.f;
		CHECK(cut({a,mid,b})>0 && ClothIslandCount(f)==1);
		bool before = false, after = false;
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
			if (f.EdgeDamage[i])
			{
				const float x = f.Positions[f.Indices[i]].x;
				CHECK(std::abs(x-center)>pitch);
				before |= x<center;
				after |= x>center;
			}
		CHECK(before && after);

		// Both endpoints miss. A perspective sweep must still follow every
		// corrugation, enter at one hem and emerge at the opposite hem.
		reset();
		const auto eye = Actor(*scene,3).GetComponent<TransformComponent>().Location;
		const auto fromEye = [&](float x) { return ClothBladeRay{eye,glm::vec3(x,y,.5f*(low.z+high.z))-eye}; };
		// Emulate the last completed draw. A successful synchronous cut
		// cannot consume this projection before a second pointer event.
		auto camera = Actor(*scene,3);
		const auto& lens = camera.GetComponent<CameraComponent>().Camera;
		f.ViewHeight=1440;
		f.ViewProjection=glm::perspective(glm::radians(lens.m_PerspectiveFOV),16.f/9.f,
			lens.m_PerspectiveNearClip,lens.m_PerspectiveFarClip)*
			glm::inverse(camera.GetComponent<TransformComponent>().GetLocalMatrix());
		CHECK(cut({fromEye(left),fromEye(right)})>0 && ClothIslandCount(f)==2);
		CHECK(f.ViewHeight==1440);
		ClothDeformer::UnitPatches patches;
		CHECK(CheckEditedStream(f,patches)==0);
		const auto cutRevision = f.TopologyRevision;
		const auto pose = f.Positions;
		const auto defaults = PhysicsSettings::Get();
		auto temporary = defaults;
		for (auto mode : {ClothQualityMode::Full, ClothQualityMode::Budget, ClothQualityMode::Adaptive})
		{
			temporary.Cloth = {3.5f,mode};
			PhysicsSettings::Set(temporary);
			ClothSystem::PrepareFrame(*scene,0.f);
			CHECK(f.ViewHeight==0);
			CHECK(f.Quality==temporary.Cloth && f.TopologyRevision==cutRevision);
			CHECK(f.Positions==pose && ClothIslandCount(f)==2 && ClothSystem::IsPaused(*scene,curtain));
		}
		PhysicsSettings::Set(defaults);
		for (int step=0; step<12; ++step)
		{
			ClothSystem::SingleStep(*scene,curtain);
			ClothSystem::PrepareFrame(*scene,Dt);
		}
		CHECK(f.TopologyRevision==cutRevision);
		// The two copies of a real cut point must now be spatially separate.
		// A displaced but still coincident pair would not expose a bad remap.
		float opening = 0.f;
		std::vector<uint32_t> lips;
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
		{
			if (f.EdgeDamage[i]!=1) continue;
			const auto v = f.Indices[i];
			for (auto u : lips)
				if (f.TexCoords[u]==f.TexCoords[v])
					opening = std::max(opening,glm::distance(f.Positions[u],f.Positions[v]));
			lips.push_back(v);
		}
		CHECK(opening>pitch);
		CHECK(CheckEditedStream(f,patches)==f.Indices.size()/3);
		CheckDisplayMapping(f,true);
		// A diagonal exits through the opposite side even when it crosses
		// both yarn families and individual triangle corners within a pleat.
		reset();
		auto diagonalA = ray(left), diagonalB = ray(right);
		diagonalA.Origin.y -= .2f*config.Length;
		diagonalB.Origin.y += .2f*config.Length;
		CHECK(cut({diagonalA,diagonalB})>0 && ClothIslandCount(f)==2);
		CheckDisplayMapping(f,true);
		const auto blade = diagonalB.Origin-diagonalA.Origin;
		const auto perpendicular = glm::normalize(glm::vec3(-blade.y,blade.x,0));
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
			if (f.EdgeDamage[i]==1)
				CHECK(std::abs(glm::dot(f.Positions[f.Indices[i]]-diagonalA.Origin,perpendicular))
					<= fabric.Fabric.Thickness+1.e-5f);

		// Move the material under the old pointer before continuing. The
		// next stroke must join the moving material tip without a bridge.
		reset();
		mid = ray(center+.31f*pitch);
		CHECK(cut({a,mid})>0 && ClothIslandCount(f)==1);
		const auto start = f.Positions;
		for (int i=0; i<2; ++i)
		{
			ClothSystem::SingleStep(*scene,curtain);
			ClothSystem::PrepareFrame(*scene,Dt);
		}
		CHECK(glm::distance(start[row],f.Positions[row])>1.e-5f);
		CHECK(cut({mid,b},true)>0 && ClothIslandCount(f)==2);

		// Release the rail, keep the pointer down, and let gravity carry
		// the actual cut tip well outside the blade. The next horizontal
		// sweep must not draw a diagonal back to that falling material point.
		auto loose = fabric;
		for (auto& v : loose.Vertices) v.Weights.Pin = 0.f;
		CHECK(ClothSystem::SetPreviewAsset(*scene,curtain,loose));
		reset();
		CHECK(cut({a,mid})>0 && ClothIslandCount(f)==1);
		uint32_t tip = UINT32_MAX;
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
			if (f.EdgeDamage[i]==1 && (tip==UINT32_MAX || f.Positions[f.Indices[i]].x>f.Positions[tip].x))
				tip = f.Indices[i];
		CHECK(tip!=UINT32_MAX && std::abs(f.Positions[tip].x-mid.Origin.x)<=fabric.Fabric.Thickness);
		const auto initialTip = f.Positions[tip];
		const auto looseTopology = f.TopologyRevision;
		for (unsigned step=0; step<30 && initialTip.y-f.Positions[tip].y<3.f*radius; ++step)
		{
			ClothSystem::SingleStep(*scene,curtain);
			ClothSystem::PrepareFrame(*scene,Dt);
		}
		CHECK(f.TopologyRevision==looseTopology && y-f.Positions[tip].y>2.f*radius);
		float oldRight = f.Positions[tip].x;
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
			if (f.EdgeDamage[i]==1) oldRight = std::max(oldRight,f.Positions[f.Indices[i]].x);
		CHECK(cut({mid,b},true)>0);
		float newLeft = right, newRight = left;
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
		{
			if (f.EdgeDamage[i]!=1) continue;
			const auto p = f.Positions[f.Indices[i]];
			if (p.x<=oldRight+fabric.Fabric.Thickness) continue;
			CHECK(std::abs(p.y-mid.Origin.y)<=fabric.Fabric.Thickness+1.e-5f);
			newLeft = std::min(newLeft,p.x);
			newRight = std::max(newRight,p.x);
		}
		CHECK(newLeft<mid.Origin.x+pitch && newRight>high.x-pitch);
		ClothSystem::ClearPreviewAsset(*scene,curtain);

		// Cross both parallel thresholds with complete copies of the real
		// pleated pattern. Only the front two plies are within knife reach.
		// Compare material ids as well as the visible result: sorting by
		// distance alone can move a continuing stroke to another piece.
		{
			reset();
			auto stack = fabric;
			size_t plies = 1;
			while (stack.Vertices.size()<8192 || stack.Indices.size()/3<8192)
			{
				const auto base = uint32_t(stack.Vertices.size());
				for (auto vertex : fabric.Vertices)
				{
					vertex.Position.z -= (float(plies)-.4f)*radius;
					stack.Vertices.push_back(vertex);
				}
				for (auto index : fabric.Indices) stack.Indices.push_back(base+index);
				++plies;
			}
			CHECK(!JobSystem::IsRunning());
			CHECK(ClothSystem::SetPreviewAsset(*scene,curtain,stack));
			reset(plies);
			const auto separated = cut({a,b});
			CHECK(separated>0 && ClothIslandCount(f)==plies+2);
			const auto serial = f;
			reset(plies);
			JobSystem::Init(3);
			try
			{
				CHECK(JobSystem::ParallelAllowed() && JobSystem::WorkerCount()>0);
				CHECK(cut({a,b})==separated);
				CHECK(f.Indices==serial.Indices && f.EdgeDamage==serial.EdgeDamage);
				CHECK(f.Positions==serial.Positions && f.TexCoords==serial.TexCoords);
				CHECK(f.Normals==serial.Normals && f.Tangents==serial.Tangents);
			}
			catch (...) { JobSystem::Shutdown(); throw; }
			JobSystem::Shutdown();
			ClothSystem::ClearPreviewAsset(*scene,curtain);
			std::cout << "Serial/parallel blade parity on " << plies << " material plies, "
				<< stack.Vertices.size() << " vertices and " << separated << " cut segments.\n";
		}

		// Stack complete copies of the authored pleated cloth in one mesh.
		// Only the first two plies fit under the blade. The third must keep
		// every original face, including those directly behind a cut.
		reset();
		auto layers = fabric;
		for (float depth : {.6f*radius,1.6f*radius})
		{
			const auto base = uint32_t(layers.Vertices.size());
			for (auto vertex : fabric.Vertices)
			{
				vertex.Position.z -= depth;
				layers.Vertices.push_back(vertex);
			}
			for (auto index : fabric.Indices) layers.Indices.push_back(base+index);
		}
		CHECK(ClothSystem::SetPreviewAsset(*scene,curtain,layers));
		ClothSystem::PrepareFrame(*scene,0.f);
		CHECK(ClothIslandCount(f)==3);
		const size_t lowerRow = (3*config.Rows/4)*config.Columns;
		auto lowerA = a, lowerB = b;
		lowerA.Origin.y = lowerB.Origin.y = .5f*(f.Positions.at(lowerRow).y+f.Positions.at(lowerRow+config.Columns).y);
		CHECK(cut({a,b})>0 && ClothIslandCount(f)==5);
		size_t farCorners = 0;
		for (size_t i=0; i<f.Indices.size(); ++i)
		{
			const auto v = f.Indices[i];
			if (v>=2*fabric.Vertices.size() && v<3*fabric.Vertices.size())
			{
				CHECK(v==2*fabric.Vertices.size()+fabric.Indices.at(farCorners));
				++farCorners;
			}
			if (f.EdgeDamage[i]) CHECK(std::abs(f.Positions[v].y-y)<=fabric.Fabric.Thickness+1.e-5f);
		}
		CHECK(farCorners==fabric.Indices.size());

		// The second stroke changes only the lower halves of the two front
		// plies. The upper lips and the untouched back ply must be reusable.
		ClothDeformer::UnitPatches layered;
		CHECK(CheckEditedStream(f,layered)==0);
		const auto firstIndices = f.Indices;
		const size_t firstCount = f.Positions.size();
		CHECK(cut({lowerA,lowerB})>0 && ClothIslandCount(f)==7);
		const auto reused = CheckEditedStream(f,layered);
		CHECK(reused>farCorners/3 && reused<f.Indices.size()/3);

		// Rebind the identical geometry with front and back material IDs
		// exchanged. Keep face traversal and the blade unchanged so even
		// the solver's adaptive refinements have the same input.
		const auto ply = static_cast<uint32_t>(fabric.Vertices.size());
		std::swap_ranges(layers.Vertices.begin(),layers.Vertices.begin()+ply,layers.Vertices.begin()+2*ply);
		for (auto& id : layers.Indices)
			if (id<ply) id += 2*ply;
			else if (id>=2*ply) id -= 2*ply;
		CHECK(ClothSystem::SetPreviewAsset(*scene,curtain,layers));
		ClothSystem::PrepareFrame(*scene,0.f);
		CHECK(ClothIslandCount(f)==3 && cut({a,b})>0 && ClothIslandCount(f)==5);
		CHECK(f.Positions.size()==firstCount && f.Indices.size()==firstIndices.size() && f.Indices!=firstIndices);
		CHECK(CheckEditedStream(f,layered)==0);
		CHECK(CheckEditedStream(f,layered,true)==0);
		CHECK(CheckEditedStream(f,layered,true)==f.Indices.size()/3);
		CHECK(CheckEditedStream(f,layered)==0);

		// The target has no skeleton. Put the real linen behind a bone of
		// the other active garment, with both pointer rays clear of the limb.
		ClothSystem::ClearPreviewAsset(*scene,curtain);
		scene->SetActiveDataLayers(1u|2u|4u);
		ClothSystem::PrepareFrame(*scene,0.f);
		const auto& body = Frame(*scene,Actor(*scene,5)).Capsules;
		CHECK(!body.empty());
		const auto bone = *std::max_element(body.begin(),body.end(),[](const auto& u, const auto& v) {
			return u.Radius<v.Radius;
		});
		const glm::vec3 pivot = .5f*(bone.PointA+bone.PointB);
		auto& transform = curtain.GetComponent<TransformComponent>();
		const auto offset = pivot-glm::vec3(center,y,high.z+.5f*config.Length);
		transform.SetLocation(transform.Location+offset);
		reset();
		a.Origin += offset;
		b.Origin += offset;
		CHECK(cut({a,b})>0 && ClothIslandCount(f)==1);
		before = after = false;
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
			if (f.EdgeDamage[i])
			{
				const float x = f.Positions[f.Indices[i]].x-pivot.x;
				CHECK(std::abs(x)>.5f*bone.Radius);
				before |= x<0.f;
				after |= x>0.f;
			}
		CHECK(before && after);

		// Isolate a single foreground sheet. Its silhouette lies strictly
		// between the two supplied rays. No skeleton or caller-supplied
		// intermediate depth sample can account for the untouched strip.
		auto cape = Actor(*scene,5), skirt = Actor(*scene,6);
		cape.GetComponent<ClothInteractionComponent>().CollideSkeleton = 0;
		skirt.GetComponent<ClothInteractionComponent>().CollideSkeleton = 0;
		skirt.GetComponent<ClothComponent>().Enabled = 0;
		const auto& front = Frame(*scene,cape);
		const auto& garment = cape.GetComponent<ClothComponent>();
		const size_t middle = (garment.Rows/2)*garment.Columns+garment.Columns/2;
		const auto target = (front.Positions.at(middle)+front.Positions.at(middle+1)+
			front.Positions.at(middle+garment.Columns))/3.f;
		const auto shift = target-pivot;
		transform.SetLocation(transform.Location+shift);
		a.Origin += shift;
		b.Origin += shift;
		reset();
		const auto originalIndices = front.Indices;
		const auto frontTopology = front.TopologyRevision;
		ClothHit cover, sheet;
		CHECK(!ClothSystem::Raycast(*scene,cape,a.Origin,a.Direction,cover));
		CHECK(!ClothSystem::Raycast(*scene,cape,b.Origin,b.Direction,cover));
		for (float x : {-pitch,0.f,pitch})
		{
			const glm::vec3 origin(target.x+x,target.y,a.Origin.z);
			CHECK(ClothSystem::Raycast(*scene,cape,origin,a.Direction,cover));
			CHECK(ClothSystem::Raycast(*scene,curtain,origin,a.Direction,sheet));
			CHECK(cover.Distance+radius<sheet.Distance);
		}
		CHECK(cut({a,b})>0 && ClothIslandCount(f)==1);
		CHECK(front.TopologyRevision==frontTopology && front.Indices==originalIndices && !front.CutSegments);
		before = after = false;
		for (size_t i=0; i<f.EdgeDamage.size(); ++i)
		{
			if (f.EdgeDamage[i]!=1) continue;
			const float x0 = f.Positions[f.Indices[i]].x-target.x;
			const float x1 = f.Positions[f.Indices[i%3==2 ? i-2 : i+1]].x-target.x;
			CHECK(std::max(x0,x1)<-pitch || std::min(x0,x1)>pitch);
			before |= x0<0.f;
			after |= x0>0.f;
		}
		CHECK(before && after);
		scene->SetActiveDataLayers(1u|4u);
		reset();
		CHECK(!ClothSystem::GetFrame(*scene,cape));
		CHECK(cut({a,b})>0 && ClothIslandCount(f)==2);
	}

	// Drive the actual level script using the same snapshot format as the
	// standalone host and a docked editor viewport. No scene-name dispatch or
	// direct calls to the grab/cut/reset implementations are involved.
	void ShowcaseInput(WorldContext& context)
	{
		auto scene = Load(context);
		CHECK(scene->GetWorldSettings().LevelScript == "scripts/levels/ClothShowcase.luau");
		auto curtain = Actor(*scene,7);
		auto camera = Actor(*scene,3);
		const auto& lens = camera.GetComponent<CameraComponent>().Camera;
		const auto view = glm::inverse(camera.GetComponent<TransformComponent>().GetLocalMatrix());
		const glm::vec2 extent(1600,900), origin(312,96);
		const auto projection = glm::perspective(glm::radians(lens.m_PerspectiveFOV),extent.x/extent.y,
			lens.m_PerspectiveNearClip,lens.m_PerspectiveFarClip);
		const auto screen = [&](const glm::vec3& world) {
			const auto q = projection * view * glm::vec4(world,1);
			CHECK(q.w > 0.f);
			return (glm::vec2(q.x,-q.y)/q.w + 1.f) * 0.5f * extent;
		};
		ScriptEngine::Init();
		struct Stop
		{
			Scene& Active;
			~Stop()
			{
				if (Active.IsActive()) Active.OnRuntimeStop();
				Gameplay::InputSystem::Forget(Active);
				Input::ClearSimulatedKeys();
				ScriptEngine::SetActiveScene(nullptr);
				ScriptEngine::Shutdown();
			}
		} stop {*scene};
		ScriptEngine::SetActiveScene(scene.get());
		scene->OnViewportResize(uint32_t(extent.x),uint32_t(extent.y));
		scene->OnRuntimeStart();
		const auto update = [&](glm::vec2 at, uint16_t buttons = 0, bool accepts = true) {
			Gameplay::InputSystem::SetViewport(*scene,origin,extent,accepts);
			Scene::InputSnapshot sample;
			sample.Valid = true;
			sample.MousePosition = at + origin;
			sample.MouseButtons = buttons;
			scene->SetInputSnapshot(std::move(sample));
			scene->OnFixedUpdate(Timestep(Dt));
			scene->OnUpdateRuntime(Timestep(Dt));
			ClothSystem::PrepareFrame(*scene,0.f);
			Input::UpdateFrameInputState();
		};
		const auto run = [&](const std::string& text) {
			std::string error;
			if (!ScriptEngine::GetState().RunString(text,"ClothShowcaseInput",&error))
				throw std::runtime_error(error);
		};
		const auto checkContactStats = [&](Entity owner) {
			const auto& f = Frame(*scene, owner);
			const auto count = std::count_if(f.Contact.begin(), f.Contact.end(), [](float c) { return c > 0.f; });
			const auto peak = std::distance(f.Contact.begin(), std::max_element(f.Contact.begin(), f.Contact.end()));
			// The level script samples multiple points in a stroke. Compare the
			// aggregate and individual vertex against the published simulation.
			run("local e = " + std::to_string(static_cast<uint32_t>(static_cast<entt::entity>(owner))) +
				" local a = Physics.ClothStats(e) local b = Physics.ClothStats(e," + std::to_string(peak) +
				") assert(a.Contacts == " + std::to_string(count) +
				" and b.Contacts == a.Contacts and (b.Contact > 0) == (a.Contacts > 0))" +
				" assert(b.Vertices == " + std::to_string(f.Positions.size()) +
				" and b.Revision == " + std::to_string(f.Revision) +
				" and b.TopologyRevision == " + std::to_string(f.TopologyRevision) + ")");
			return count;
		};
		const auto key = [&](int code, bool accepts=true) {
			Input::SetSimulatedKeyState(code,true);
			update(extent*.5f,0,accepts);
			Input::SetSimulatedKeyState(code,false);
			update(extent*.5f,0,accepts);
		};
		update(extent*.5f);
		run(R"lua(
			local p = Input.ViewportPointer()
			assert(p.active and p.width == 1600 and p.height == 900 and p.x == 800 and p.y == 450)
			local a, b = Camera.ScreenPointToRay(p.x,p.y), Camera.GetMouseRay3D()
			assert(math.abs(a.dirX-b.dirX)<1e-6 and math.abs(a.dirY-b.dirY)<1e-6)
			assert(math.abs(a.dirX)<1e-4 and a.dirZ < -0.99)
		)lua");
		update({-1,extent.y/2});
		run("assert(not Input.ViewportPointer().active)");
		key('2',false);
		CHECK(scene->IsEntityInActiveDataLayers(curtain));
		run("assert(not Input.ViewportPointer().active)");
		const auto& config = curtain.GetComponent<ClothComponent>();
		const auto center = (config.Rows/2)*config.Columns+config.Columns/2;
		const auto startPoint = Frame(*scene,curtain).Positions[center];
		const auto cursor = screen(startPoint);
		const auto span = screen(Frame(*scene,curtain).Positions[center+1]) - cursor;
		update(cursor,1);
		update(cursor+span,1);
		update(cursor+span,1);
		const auto drag = screen(Frame(*scene,curtain).Positions[center])-cursor;
		std::cout << "Grab travel " << glm::length(drag) << " px on a " << glm::length(span) << " px cell.\n";
		CHECK(glm::dot(span,drag) > .45f*glm::dot(span,span));
		update(cursor+span,0);
		key('R');
		const auto& before = Frame(*scene,curtain);
		const auto vertices = before.Positions.size();
		const auto cuts = before.CutSegments;
		const auto left = screen(before.Positions[center-4]), right = screen(before.Positions[center+4]);
		update(left,2);
		for (int i=1;i<=8;++i) update(glm::mix(left,right,i/8.f),2);
		update(right);
		const auto& cut = Frame(*scene,curtain);
		std::cout << "Right-drag separated " << cut.CutSegments << " segments in the real curtain.\n";
		CHECK(cut.CutSegments>cuts && cut.Positions.size()>vertices);
		checkContactStats(curtain);
		key('R');
		CHECK(!Frame(*scene,curtain).CutSegments && Frame(*scene,curtain).Positions.size()==vertices);
		checkContactStats(curtain);
		// A single fast pointer event must span multiple pleats. A captured
		// pointer must not start or bridge a stroke behind the editor UI.
		const auto& fresh = Frame(*scene,curtain);
		const int half = (config.Columns - 1) / 2 - 1;
		const auto sideA = screen(fresh.Positions[center-half]);
		const auto sideB = screen(fresh.Positions[center+half]);
		update(sideA,2,false);
		update(sideB,2,false);
		update(sideB,0);
		CHECK(Frame(*scene,curtain).CutSegments==0);
		update(sideA,2);
		update(sideB,2);
		update(sideB);
		const auto sweepCount = Frame(*scene,curtain).CutSegments;
		std::cout << "Fast single-event pointer stroke separated " << sweepCount << " segments.\n";
		CHECK(sweepCount>=uint32_t(half));
		key('R');
		CHECK(Frame(*scene,curtain).Positions.size()==vertices);

		// Project the entire pleated curtain, including side folds. Both
		// endpoints are in the viewport but outside its silhouette.
		const auto& intact = Frame(*scene,curtain);
		CHECK(ClothIslandCount(intact)==1);
		float minX = extent.x, maxX = 0.f;
		for (const auto& p : intact.Positions)
		{
			const float x = screen(p).x;
			minX = std::min(minX,x);
			maxX = std::max(maxX,x);
		}
		const float y = screen(.5f*(intact.Positions[center]+intact.Positions[center+config.Columns])).y;
		const glm::vec2 outsideRight(maxX+glm::length(span),y), outsideLeft(minX-glm::length(span),y);
		const glm::vec2 nearLeft(screen(intact.Positions[center-half+1]).x,y);
		CHECK(outsideLeft.x>0 && outsideRight.x<extent.x && y>0 && y<extent.y);
		const float leftU = intact.TexCoords.front().x, rightU = intact.TexCoords[config.Columns-1].x;
		const auto checkSevered = [&] {
			const auto& f = Frame(*scene,curtain);
			CHECK(ClothIslandCount(f)==2 && f.TornEdges==0);
			CHECK(f.EdgeDamage.size()==f.Indices.size());
			// A detached sliver does not qualify. The cut itself must reach
			// both original material borders, even after the sheet has moved.
			float lo = rightU, hi = leftU;
			for (size_t i=0; i<f.Indices.size(); ++i)
				if (f.EdgeDamage[i]==1)
					for (size_t k : {i, i%3==2 ? i-2 : i+1})
					{
						const float u = f.TexCoords[f.Indices[k]].x;
						lo = std::min(lo,u);
						hi = std::max(hi,u);
					}
			CHECK(std::abs(lo-leftU)<1.e-5f && std::abs(hi-rightU)<1.e-5f);
			CHECK(!Frame(*scene,Actor(*scene,5)).CutSegments && !Frame(*scene,Actor(*scene,6)).CutSegments);
		};
		update(cursor,2);
		update(cursor,2);
		update(cursor);
		update(cursor,2);
		update(outsideLeft,0,false); // UI capture cancels even a moving release.
		update(outsideLeft);
		CHECK(!Frame(*scene,curtain).CutSegments);
		update(outsideRight,2);
		update(outsideLeft,2);
		checkSevered();
		// Keep the button down into a different cuttable garment. Aim at an
		// actual face and verify the incoming ray reaches the skirt.
		const auto skirt = Actor(*scene,6);
		const auto& garment = Frame(*scene,skirt);
		const size_t face = (garment.Indices.size()/6)*3;
		const auto aim = (garment.Positions[garment.Indices[face]] + garment.Positions[garment.Indices[face+1]] +
			garment.Positions[garment.Indices[face+2]])/3.f;
		const auto eye = camera.GetComponent<TransformComponent>().Location;
		const auto skirtPoint = screen(aim);
		ClothHit garmentHit;
		CHECK(skirtPoint.x>0 && skirtPoint.x<outsideLeft.x && skirtPoint.y>0 && skirtPoint.y<extent.y);
		CHECK(ClothSystem::Raycast(*scene,skirt,eye,aim-eye,garmentHit));
		update(skirtPoint,2);
		update(skirtPoint);
		CHECK(!Frame(*scene,skirt).CutSegments && !Frame(*scene,Actor(*scene,5)).CutSegments);
		key('R');
		update(outsideRight,2);
		update(nearLeft,2);
		CHECK(Frame(*scene,curtain).CutSegments>0 && ClothIslandCount(Frame(*scene,curtain))==1);
		update(outsideLeft); // Only the release frame travels through the remaining hem.
		checkSevered();
		key('R');
		CHECK(ClothIslandCount(Frame(*scene,curtain))==1 && Frame(*scene,curtain).Positions.size()==vertices);
		key('2');
		auto net = Actor(*scene,20), weight = Actor(*scene,21);
		CHECK(scene->IsEntityInActiveDataLayers(net) && !scene->IsEntityInActiveDataLayers(curtain));
		const auto initial = weight.GetComponent<TransformComponent>().Location;
		CHECK(checkContactStats(net) == 0);
		bool touched = false;
		for (unsigned i=0;i<24;++i)
		{
			update(extent*.5f);
			touched |= checkContactStats(net) > 0;
		}
		const auto fallen = weight.GetComponent<TransformComponent>().Location;
		CHECK(initial.y-fallen.y>weight.GetComponent<TransformComponent>().Scale.y);
		// Continue through the first physical impact if not reached yet.
		for (unsigned i=0; !touched && i<static_cast<unsigned>(1.f/Dt); ++i)
		{
			update(extent*.5f);
			touched = checkContactStats(net) > 0;
		}
		CHECK(touched);
		key('R');
		CHECK(std::abs(weight.GetComponent<TransformComponent>().Location.y-initial.y)<0.01f);
		CHECK(checkContactStats(net) == 0);
		key('3');
		CHECK(!scene->IsEntityInActiveDataLayers(net) && scene->IsEntityInActiveDataLayers(Actor(*scene,32)));
		CHECK(!Frame(*scene,Actor(*scene,34)).Sleeping);
		key('1');
		CHECK(scene->IsEntityInActiveDataLayers(curtain) && !scene->IsEntityInActiveDataLayers(net));
		CHECK(!ClothSystem::GetFrame(*scene,Actor(*scene,32)));
		std::cout << "Pointer offset and capture, level script, grab, cut, reset, switching and drop restart passed.\n";
	}

#include "ClothPileStress.inl"

	void MovingCurtain(WorldContext& context)
	{
		auto scene = Load(context);
		scene->SetActiveDataLayers(1u | 4u);
		auto curtain = Actor(*scene,7);
		const auto& c = curtain.GetComponent<ClothComponent>();
		const auto& options = curtain.GetComponent<ClothInteractionComponent>();
		CHECK(options.Tearing && options.Cutting && options.SelfCollision && c.Rows > 8 && c.Columns > 8);
		scene->OnRuntimeStart();
		scene->SetPhysicsInterpolationEnabled(true);
		auto step = [&] {
			scene->OnFixedUpdate(Timestep(Dt));
			scene->OnUpdateRuntime(Timestep(Dt));
			scene->SetFixedStepAlpha(.15f);
			ClothSystem::PrepareFrame(*scene,0.f);
		};
		for (int i=0; i<90; ++i) step();
		const uint32_t grab = 3*(c.Rows-1)/4*c.Columns + c.Columns/2-1;
		const auto origin = Frame(*scene,curtain).Positions[grab];
		float rise = 0;
		for (int i=1; i<=80; ++i)
		{
			// Gradually gather the hem towards the rail. This shortens the
			// support chord, unlike the destructive pull in CheckDamageModes.
			const auto delta = glm::vec3(.07f*c.Width,.18f*c.Length,.075f*c.Length)*std::sin(glm::pi<float>()*i/80.f);
			CHECK(ClothSystem::Grab(*scene,curtain,grab,origin+delta));
			step();
			rise = std::max(rise,Frame(*scene,curtain).Positions[grab].y-origin.y);
		}
		CHECK(ClothSystem::Release(*scene,curtain));
		const auto& f = Frame(*scene,curtain);
		std::cout << "Gathered linen by " << rise << " m, tears=" << f.TornEdges << '\n';
		CHECK(rise > .065f*c.Length && f.TornEdges == 0);
		// Cut on the last *published* sheet while the physical mesh advances.
		// Count actual connected components; a positive segment count can hide
		// a thread bridging the two lips of an apparently complete stroke.
		const auto row = ((c.Rows-1)*3/5)*c.Columns;
		std::vector<glm::vec3> path;
		for (uint32_t x=0; x<c.Columns; ++x)
			path.push_back(.5f*(f.Positions[row+x]+f.Positions[row+c.Columns+x]));
		const float height = path[path.size()/2].y;
		scene->OnFixedUpdate(Timestep(Dt));
		CHECK(ClothSystem::CutStroke(*scene,curtain,path,.012f) > 0);
		// The immediate cut publication and the render update refer to
		// the same time. Newly split corners also interpolate at this alpha.
		const auto atCut = f.Positions;
		const auto revision = f.Revision;
		const auto texCoords = f.TexCoords;
		const auto tangents = f.Tangents;
		ClothSystem::PrepareFrame(*scene,0.f);
		CHECK(atCut == f.Positions && revision == f.Revision && tangents == f.Tangents);
		// With no new fixed tick the same cut can still be viewed at a
		// different interpolation time. The free hem must keep moving.
		scene->SetFixedStepAlpha(.85f);
		ClothSystem::PrepareFrame(*scene,0.f);
		CHECK(f.Revision>revision && f.Positions!=atCut && f.TexCoords==texCoords);
		scene->SetFixedStepAlpha(.15f);
		ClothSystem::PrepareFrame(*scene,0.f);
		CHECK(f.Positions==atCut && f.Tangents==tangents);
		std::vector<uint32_t> parent(f.Positions.size());
		for (uint32_t i=0; i<parent.size(); ++i) parent[i]=i;
		auto root = [&](uint32_t i) {
			while (i != parent[i]) { parent[i]=parent[parent[i]]; i=parent[i]; }
			return i;
		};
		for (size_t i=0; i<f.Indices.size(); i+=3)
			for (int k=1; k<3; ++k) parent[root(f.Indices[i+k])] = root(f.Indices[i]);
		const uint32_t bottom = (c.Rows-1)*c.Columns;
		CHECK(root(0) != root(bottom));
		for (uint32_t x=0; x<c.Columns; ++x)
			CHECK(root(x) == root(0) && root(bottom+x) == root(bottom));
		for (uint32_t i=0; i<parent.size(); ++i) CHECK(root(i) == root(0) || root(i) == root(bottom));
		for (int i=0; i<90; ++i) step();
		float maxY = -std::numeric_limits<float>::max();
		for (uint32_t i=0; i<parent.size(); ++i)
			if (root(i) == root(bottom)) maxY = std::max(maxY,f.Positions[i].y);
		std::cout << "Horizontal cut on moving linen: top of loose piece fell " << height-maxY
			<< " m, secondary tears=" << f.TornEdges << '\n';
		CHECK(height-maxY > .25f*c.Length && f.TornEdges == 0);
		scene->OnRuntimeStop();
	}

	// Repeatedly pull in the same direction. Alternating sides or reloading
	// the level between pulls would conceal a one-way fold at the hip.
	void GarmentRecovery(WorldContext& context)
	{
		auto scene = Load(context);
		scene->SetActiveDataLayers(1u | 2u);
		auto cape = Actor(*scene,5), skirt = Actor(*scene,6);
		scene->OnRuntimeStart();
		auto tick = [&] {
			scene->OnFixedUpdate(Timestep(Dt));
			scene->OnUpdateRuntime(Timestep(Dt));
			ClothSystem::PrepareFrame(*scene, 0.f);
		};
		for (int i=0; i<60; ++i) tick();
		struct Hem
		{
			Entity Owner;
			uint32_t Point, Top;
			uint64_t Topology;
			float Length, Drop, WorstRise = 0.f, MaxTravel = 0.f;
			float CycleTravel = 0.f, MinTravel = std::numeric_limits<float>::max();
			uint32_t Slips = 0;
			glm::vec3 Start {};
		};
		const auto hem = [&](Entity e, uint32_t column) {
			const auto& c = e.GetComponent<ClothComponent>();
			const auto& f = Frame(*scene,e);
			const auto point = uint32_t((c.Rows-4) * c.Columns + column);
			CHECK(point < f.Positions.size() && f.Weights[point].Pin == 0.f && f.Weights[column].Pin > 0.f);
			CHECK(!f.Capsules.empty() && !e.GetComponent<ClothInteractionComponent>().Tearing);
			const float drop = f.Positions[column].y - f.Positions[point].y;
			CHECK(drop > c.Length * .5f);
			return Hem{e,point,column,f.TopologyRevision,c.Length,drop};
		};
		Hem hems[] = {hem(cape,2),hem(skirt,3*skirt.GetComponent<ClothComponent>().Columns/4)};
		uint32_t touching = 0;
		for (int cycle=0; cycle<20; ++cycle)
		{
			for (auto& h : hems)
			{
				h.Start = Frame(*scene,h.Owner).Positions[h.Point];
				h.CycleTravel = 0.f;
			}
			for (int i=1; i<=24; ++i)
			{
				for (auto& h : hems)
				{
					const glm::vec3 target = h.Start + glm::vec3(3.0f,1.25f,.3f) * (h.Length*i/24.f);
					if (!ClothSystem::Grab(*scene,h.Owner,h.Point,target)) CHECK(Frame(*scene,h.Owner).GripSlipped);
				}
				tick();
				const auto& a = Frame(*scene,cape);
				const auto& b = Frame(*scene,skirt);
				CHECK(a.LayerContacts == b.LayerContacts);
				touching += a.LayerContacts != 0;
				for (auto& h : hems)
				{
					const auto& f = Frame(*scene,h.Owner);
					h.CycleTravel = std::max(h.CycleTravel,f.Positions[h.Point].x - h.Start.x);
				}
			}
			for (auto& h : hems)
			{
				h.Slips += Frame(*scene,h.Owner).GripSlipped;
				h.MaxTravel = std::max(h.MaxTravel,h.CycleTravel);
				h.MinTravel = std::min(h.MinTravel,h.CycleTravel);
				CHECK(ClothSystem::Release(*scene,h.Owner));
			}
			for (int i=0; i<60; ++i) tick();
			for (auto& h : hems)
			{
				const auto& f = Frame(*scene,h.Owner);
				CHECK(!f.GripSlipped && f.TopologyRevision == h.Topology && f.TornEdges == 0 && f.CutSegments == 0);
				CHECK(std::isfinite(f.MaxSpeed) && std::isfinite(f.MaxPenetration));
				const float drop = f.Positions[h.Top].y - f.Positions[h.Point].y;
				h.WorstRise = std::max(h.WorstRise,h.Drop - drop);
			}
		}
		CHECK(touching > 0);
		for (const auto& h : hems)
		{
			std::cout << "Garment pulls: slips=" << h.Slips << " travel=" << h.MinTravel << ".." << h.MaxTravel
				<< " m, worst residual rise=" << h.WorstRise << " m, initial drop=" << h.Drop << " m\n";
			// The first pull alone must not make a progressively locked hem pass.
			CHECK(h.Slips == 20 && h.MinTravel > .10f * h.Length && h.WorstRise < .10f * h.Drop);
		}
		scene->OnRuntimeStop();
	}

	// Check the published surface independently of the solver's pressure
	// counters. A segment crossing an open triangle on either garment is a
	// real penetration. Merely touching at a vertex or edge is allowed.
	bool LayersCross(const ClothFrame& a, const ClothFrame& b)
	{
		struct Face
		{
			glm::vec3 P[3], Lo, Hi;
			Face(const ClothFrame& f, size_t off)
			{
				for (int i=0; i<3; ++i) P[i] = f.Positions[f.Indices[off+i]];
				Lo = glm::min(glm::min(P[0],P[1]),P[2]);
				Hi = glm::max(glm::max(P[0],P[1]),P[2]);
			}
			bool Pierces(const Face& other) const
			{
				using glm::dvec3;
				const dvec3 origin(other.P[0]), u = dvec3(other.P[1])-origin, v = dvec3(other.P[2])-origin;
				const auto n = glm::cross(u,v);
				const double n2 = glm::dot(n,n);
				if (n2 < 1e-28) return false;
				const double tolerance = 1e-6 * std::sqrt(n2);
				for (int i=0; i<3; ++i)
				{
					const auto p = dvec3(P[i])-origin, q = dvec3(P[(i+1)%3])-origin;
					const double s = glm::dot(p,n), t = glm::dot(q,n);
					if (std::min(s,t) >= -tolerance || std::max(s,t) <= tolerance) continue;
					const auto hit = p + (q-p)*(s/(s-t));
					const double x = glm::dot(glm::cross(hit,v),n), y = glm::dot(glm::cross(u,hit),n);
					if (x>0 && y>0 && x+y<n2) return true;
				}
				return false;
			}
		};
		std::vector<Face> faces;
		faces.reserve(b.Indices.size()/3);
		for (size_t i=0; i<b.Indices.size(); i+=3) faces.emplace_back(b,i);
		std::sort(faces.begin(),faces.end(),[](const Face& x, const Face& y) { return x.Lo.y < y.Lo.y; });
		for (size_t i=0; i<a.Indices.size(); i+=3)
		{
			const Face x(a,i);
			for (const auto& y : faces)
			{
				if (y.Lo.y > x.Hi.y) break;
				if (y.Hi.y < x.Lo.y || y.Lo.x > x.Hi.x || y.Hi.x < x.Lo.x || y.Lo.z > x.Hi.z || y.Hi.z < x.Lo.z) continue;
				if (x.Pierces(y) || y.Pierces(x)) return true;
			}
		}
		return false;
	}

	// Two damaged layers are an entirely different contact problem from two
	// intact hems. Keep the actual skirt seam, animation, wind and body shapes
	// alive throughout. Release the same hand before reaching for the next layer.
	void DamagedGarments(WorldContext& context, bool byHand)
	{
		auto scene = Load(context);
		scene->SetActiveDataLayers(3);
		auto cape = Actor(*scene,5), skirt = Actor(*scene,6);
		for (auto e : {cape,skirt})
		{
			auto& settings = e.GetComponent<ClothInteractionComponent>();
			CHECK(settings.SelfCollision && settings.InterCollision && settings.CollideSkeleton && settings.Cutting);
			if (byHand)
			{
				settings.Tearing = 1;
				e.GetComponent<ClothDamageComponent>().LimitedTearing = 1;
			}
		}
		scene->OnRuntimeStart();
		auto tick = [&] {
			scene->OnFixedUpdate(Timestep(Dt));
			scene->OnUpdateRuntime(Timestep(Dt));
			ClothSystem::PrepareFrame(*scene,0.f);
		};
		for (int i=0; i<60; ++i) tick();
		const auto area = [](const ClothFrame& f) {
			double a = 0;
			const auto& p = f.Positions;
			for (size_t k=0; k<f.Indices.size(); k+=3)
			{
				const auto* v = f.Indices.data()+k;
				a += .5*glm::length(glm::cross(p[v[1]]-p[v[0]],p[v[2]]-p[v[0]]));
			}
			return a;
		};
		const auto drop = [&](Entity e) {
			const auto& c = e.GetComponent<ClothComponent>();
			const auto& p = Frame(*scene,e).Positions;
			float result = 0;
			for (int i=0; i<c.Columns; ++i)
				result += p[i].y - p[(c.Rows-1)*c.Columns+i].y;
			return result / c.Columns;
		};
		const double reference[] = {area(Frame(*scene,cape)),area(Frame(*scene,skirt))};
		const float drape[] = {drop(cape),drop(skirt)};
		const auto damage = [&](Entity e, int first, int last, float y0, float y1) {
			const auto& c = e.GetComponent<ClothComponent>();
			const auto& f = Frame(*scene,e);
			CHECK(first>=0 && last<c.Columns && y0+1<c.Rows && y1+1<c.Rows);
			if (byHand)
			{
				// Pull a short, anchored load path past the material's yield point.
				const int id = 4*c.Columns + (first+last)/2;
				const auto start = f.Positions[id];
				for (int i=1; i<=24 && !f.TornEdges; ++i)
				{
					CHECK(ClothSystem::Grab(*scene,e,id,start+glm::vec3(.24f,-.52f,.27f)*(c.Length*i/24.f)));
					tick();
				}
				CHECK(ClothSystem::Release(*scene,e));
				CHECK(f.TornEdges && f.TornLength>0 && f.TornLength<=e.GetComponent<ClothDamageComponent>().LocalTearLimit);
				return;
			}
			std::vector<glm::vec3> path;
			for (int x=first; x<=last; ++x)
			{
				const float y = glm::mix(y0,y1,float(x-first)/(last-first));
				const int id = int(y)*c.Columns+x;
				path.push_back(glm::mix(f.Positions[id],f.Positions[id+c.Columns],y-int(y)));
			}
			CHECK(ClothSystem::CutStroke(*scene,e,path,.012f)>0 && f.CutSegments>0);
		};
		damage(cape,0,16,21.33f,15.64f);
		tick();
		damage(skirt,12,36,9.29f,15.6f);
		for (int i=0; i<12; ++i) tick();
		const auto& a = Frame(*scene,cape);
		const auto& b = Frame(*scene,skirt);
		ClothDeformer::UnitPatches patches;
		CHECK(CheckEditedStream(a,patches)==0);
		CHECK(CheckEditedStream(a,patches)==a.Indices.size()/3);
		CHECK(CheckEditedStream(b,patches)==0); // Welded UV seam requires the general path.
		CheckDisplayMapping(b,false);
		const auto cuts = a.CutSegments+b.CutSegments;
		uint32_t peak=0, loaded=0;
		float maxMotion=0;
		constexpr int repetitions = 20;
		for (int cycle=0; cycle<repetitions; ++cycle)
		{
			const bool outer = cycle%2 == 0;
			auto owner = outer ? cape : skirt;
			const int id = outer ? 22*cape.GetComponent<ClothComponent>().Columns+11 :
				16*skirt.GetComponent<ClothComponent>().Columns+19;
			const auto& f = outer ? a : b;
			const auto start = f.Positions[id];
			float travel=0;
			for (int i=1; i<=48; ++i)
			{
				const float t = float(i)/48, sign = outer ? 1.f : -1.f;
				const float lift = std::sin(t*3.14159265f);
				const glm::vec3 delta(sign*.59f*std::sin(t*6.2831853f), .40f*lift, -sign*.13f*lift);
				if (!ClothSystem::Grab(*scene,owner,id,start+delta)) CHECK(f.GripSlipped);
				tick();
				travel = std::max(travel,glm::length(f.Positions[id]-start));
				CHECK(a.LayerContacts == b.LayerContacts);
				loaded += a.LayerContacts>0;
				peak = std::max(peak,a.LayerContacts);
				maxMotion = std::max(maxMotion,std::max(a.MaxSpeed,b.MaxSpeed));
			}
			CHECK(travel > owner.GetComponent<ClothDamageComponent>().GrabRadius);
			CHECK(ClothSystem::Release(*scene,owner));
			for (int i=0; i<12; ++i) tick();
		}
		CHECK(loaded>0 && maxMotion>0);
		// Inspect the last full second. A single fortuitously quiet frame
		// cannot conceal contact growth or the loss of a hanging layer.
		double lateContacts=0, lateSpeed=0;
		for (int i=0; i<300; ++i)
		{
			tick();
			CHECK(!a.GripSlipped && !b.GripSlipped && a.CutSegments+b.CutSegments==cuts);
			if (i>=240)
			{
				if (i%12==11) CHECK(!LayersCross(a,b));
				lateContacts += a.LayerContacts/60.;
				lateSpeed += std::max(a.MaxSpeed,b.MaxSpeed)/60.;
			}
		}
		std::cout << "Double damage " << (byHand?"tear":"cut") << " pulls=" << repetitions
			<< " peak contacts=" << peak << " recovery contacts=" << lateContacts
			<< " speed=" << lateSpeed << " area=" << area(a)/reference[0] << "," << area(b)/reference[1]
			<< " drop=" << drop(cape)/drape[0] << "," << drop(skirt)/drape[1] << std::endl;
		CHECK(lateContacts < .5*peak && lateSpeed < .35*maxMotion);
		for (int i=0; i<2; ++i)
		{
			auto e = i==0 ? cape : skirt;
			const auto& f = Frame(*scene,e);
			CHECK((byHand ? f.TornEdges : f.CutSegments)>0);
			CHECK(std::abs(area(f)/reference[i]-1.)<.08 && drop(e)>.8f*drape[i]);
		}
		scene->OnRuntimeStop();
	}

	void LoadBearing(WorldContext& context)
	{
		const auto free = Drop(context,false);
		const auto supported = Drop(context,true);
		CHECK(free.FinalHeight < free.RestHeight - free.Radius);
		CHECK(supported.MaxPinError < 0.001f && supported.ContactSteps > 0);
		CHECK(supported.ImpulseDy > 0.f && supported.Sag > 0.f);
		CHECK(supported.MinHeight > free.MinHeight + free.Radius);
		CHECK(supported.FinalHeight > free.FinalHeight + 2.f*free.Radius);
		CHECK(supported.MaxHeight <= supported.StartHeight + 0.001f);
		CHECK(supported.RestJitter < 0.001f);
		CHECK(supported.MinGap > -0.002f);
		CHECK(supported.FinalGap < Read("cloth/net.wcloth").Fabric.Thickness + 0.002f);
		// Exercise the lowest exposed budget with a real moving, two-way
		// load. A changing time grid must not restart the settled oscillation.
		const auto previous = PhysicsSettings::Get();
		auto stressed = previous;
		stressed.Cloth = {.5f,ClothQualityMode::Budget};
		PhysicsSettings::Set(stressed);
		const auto loaded = Drop(context,true);
		PhysicsSettings::Set(previous);
		CHECK(loaded.ContactSteps > 0 && loaded.ImpulseDy > 0.f && loaded.Sag > 0.f);
		CHECK(loaded.RestJitter < .001f && loaded.MinGap > -.002f);
		CHECK(loaded.FinalHeight > free.FinalHeight + 2.f*loaded.Radius);
	}
}

int main(int argc,char** argv)
{
	try
	{
		Project isolated;
		World::WorldContext context;
		const std::string mode = argc==2 ? argv[1] : "";
		if (mode=="--pile-physics" || mode=="--pile-wardrobe" || mode=="--pile-layers")
		{
			if (mode=="--pile-layers") JobSystem::Init();
			else JobSystem::Init(6);
			try
			{
				if (mode=="--pile-layers")
				{
					for (int burst : {2,5}) PilePhysics(context,true,burst);
				}
				else PilePhysics(context,mode=="--pile-wardrobe");
			}
			catch (...) { JobSystem::Shutdown(); throw; }
			JobSystem::Shutdown();
			return 0;
		}
		if (argc>1 && std::string(argv[1])=="--showcase")
		{
			ShowcaseInput(context);
			EditorShowcaseRoundTrip(context);
			return 0;
		}
		CookedAssets(isolated);
		Assets();
		SkirtSeam();
		CustomSourceAndTopology(context);
		SkinnedSource(context);
		LevelRoundTrip(context);
		QualityRoundTrip(isolated,context);
		PreviewAndIsolation(context);
		SurfaceBlade(context);
		LoadBearing(context);
		MovingCurtain(context);
		GarmentRecovery(context);
		DamagedGarments(context,false);
		DamagedGarments(context,true);
		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << "ClothScene: " << e.what() << std::endl;
		return 1;
	}
}
