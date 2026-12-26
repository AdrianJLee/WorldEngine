#include "wldpch.h"
#include "World/Physics/ClothSystem.h"
#include "World/Physics/ClothSceneInputs.h"
#include "World/Asset/AssetCatalog.h"
#include "World/Core/WorldContext.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/Thread/FrameScheduling.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Environment/WeatherSimulation.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/HostPresentation.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Renderer.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <glm/gtc/matrix_transform.hpp>


namespace World
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		bool ClothTimingEnabled()
		{
			static const bool enabled = [] {
				const char* value = std::getenv("WLD_CLOTH_CPU_TIMING");
				return value && *value && *value != '0';
			}();
			return enabled;
		}

		using Vertex = Asset::ClothVertex;
		using Fabric = Asset::ClothAsset;
		// Owned by the private preview registry, never by a global entity ID.
		struct AssetPreviewTag
		{
			std::shared_ptr<const ClothFrame> Display;
			ClothQualitySettings Quality;
			bool OverrideQuality = false;
			std::vector<uint8_t> Selection;
			uint64_t SelectionTopology = 0;
			entt::entity Owner = entt::null;
			uint32_t Hover = UINT32_MAX;
		};
		namespace IO = Asset::ClothAssetIO;

		// A content invalidation never transports a pointer or a simulation between scenes.
		std::atomic<uint64_t> s_ContentVersion {1};
		std::mutex s_RevisionMutex;
		std::unordered_map<PathId,uint64_t> s_PathRevisions;
		std::atomic<uint64_t> s_TopologyVersion {1};
		constexpr float Epsilon = 1.e-12f;
		float Squared(const glm::vec3& v) { return glm::dot(v,v); }
		struct Binding
		{
			int Anchor = -1;
			glm::mat4 BindInverse {1.f};
			std::vector<glm::mat4> BindPose, Bones, Palette;
			// Indexed by the garment's joints, resolved against the animation target once.
			std::vector<uint32_t> JointRemap;
			size_t TargetJointCount = 0;
			std::vector<std::pair<int,int>> ColliderBones;
			std::vector<float> ColliderRadii;
			Ref<Mesh> Skin;
			std::shared_ptr<const Asset::WModelData> StaticModel;
			const Asset::WModelData* Model() const { return Skin ? Skin->GetSkinSourceData() : StaticModel.get(); }
			const Asset::WModelData* Garment() const { return StaticModel ? StaticModel.get() : Model(); }
		};

		struct AirSource
		{
			LocalWindComponent Settings;
			glm::mat4 World {1.f}, Inverse {1.f};
			glm::vec3 Direction {1,0,0};
			bool operator==(const AirSource& other) const
			{
				const auto& a = Settings;
				const auto& b = other.Settings;
				return World == other.World && Direction == other.Direction && a.Radius == b.Radius &&
					a.Strength == b.Strength && a.Speed == b.Speed && a.Decay == b.Decay && a.Type == b.Type;
			}
		};

		struct Instance
		{
			std::unique_ptr<ClothSolver> Solver;
			ClothStep Step;
			ClothFrame Frame;
			std::shared_ptr<const Fabric> Source;
			std::shared_ptr<Fabric> Preview;
			Binding Rig;
			ClothComponent Config;
			entt::entity Target = entt::null;
			PathId TargetMesh, SourceMesh;
			int32_t TargetMeshIndex = -1, SourceMeshIndex = -1;
			bool TargetSkinned = false;
			glm::mat4 Root {1.f};
			glm::vec3 Scale {1.f};
			std::vector<glm::vec3> Targets;
			// A fracture appends particles. Existing particles keep their
			// original source ids and weights until a solver is replaced.
			size_t EmbeddedTargets = 0, SampledParticles = 0;
			glm::vec3 AppliedWind {0.f};
			float AppliedScale = 0.f;
			std::vector<AirSource> SampledWind;
			std::vector<ClothBodyCapsule> LastCapsules;
			std::vector<glm::vec3> DisplayTangents, DisplayBitangents;
			std::vector<uint8_t> CachedBasis;
			glm::vec3 DisplayMin {0.f}, DisplayMax {0.f};
			std::string Path, MeshPath;
			std::filesystem::file_time_type Timestamp {}, ModelTimestamp {}, RigTimestamp {};
			Clock::time_point NextPoll {};
			uint64_t ContentVersion = 0, SourceTopology = 0, Seen = 0;
			bool Paused = false, StepOnce = false, Sleeping = false, Ready = false, HasPrevious = false;
			bool ForceReset = false, Rebind = false, NeedsRefresh = true, TopologyDirty = true, PaintDirty = true;
			bool Held = false, BindPoseOnly = false;
			float CutCost = 0.f, PublishCost = 0.f;
			float PublishedCutAlpha = -1.f;
			bool SafetyFloor = false;
			const Fabric* Asset() const { return Preview ? Preview.get() : Source.get(); }
		};

		struct Simulation
		{
			std::unordered_map<entt::entity,std::unique_ptr<Instance>> Instances;
			std::vector<Instance*> Active;
			std::vector<ClothSolver*> Solvers;
			std::vector<ClothStep*> Steps;
			std::vector<AirSource> Wind;
			std::vector<std::pair<glm::mat4,WeatherVolumeComponent>> WeatherVolumes;
			std::vector<ClothCollider> PreviewShapes;
			const WeatherSystemComponent* Weather = nullptr;
			glm::vec3 GlobalWind {0.f}, Eye {0.f};
			double Accumulator = 0.0, Seconds = 0.0;
			uint64_t Epoch = 0;
			uint64_t Frame = 0;
			uint32_t FixedSteps = 0, BatchCount = 0, BatchSubsteps = 0;
			double FixedMs = 0.0, CutMs = 0.0, PendingEditMs = 0.0;
			double CutPresentMs = 0.0, CutOverlapMs = 0.0;
			float SolveMs = 0.f, CollisionMs = 0.f, TearMs = 0.f;
			ClothQualitySettings Quality;
			float Pressure = 0.f, Cost = 0.f;
			Clock::time_point LastDisplay {};
			bool HasCamera = false;
		};

		using State = std::shared_ptr<Simulation>;

		Instance* Find(const Scene& scene, entt::entity entity)
		{
			const auto& r = scene.GetRegistry();
			const auto* state = r.ctx().find<State>();
			if (!state || !*state || !r.valid(entity)) return nullptr;
			auto it = (*state)->Instances.find(entity);
			return it == (*state)->Instances.end() ? nullptr : it->second.get();
		}

		const entt::registry& Registry(const Scene& scene) { return scene.GetRegistry(); }

		bool ShowingRecording(const Scene& scene)
		{
			if (scene.IsActive()) return false;
			const auto* preview = Registry(scene).ctx().find<AssetPreviewTag>();
			return preview && preview->Display;
		}

		glm::vec3 SafeUnit(const glm::vec3& v, const glm::vec3& fallback)
		{
			const float n = glm::dot(v,v);
			return std::isfinite(n) && n > Epsilon ? v * glm::inversesqrt(n) : fallback;
		}

		glm::mat4 WorldMatrix(const entt::registry& r, entt::entity e)
		{
			glm::mat4 m(1.f);
			// At the end of Fixed, derived world matrices can still hold yesterday's parent pose.
			for (unsigned guard=0; e != entt::null && guard < 128 && r.valid(e); ++guard)
			{
				if (const auto* t = r.try_get<TransformComponent>(e)) m = t->GetLocalMatrix() * m;
				const auto* h = r.try_get<HierarchyComponent>(e);
				if (!h || !h->InheritTransform || h->Parent == e) break;
				e = h->Parent;
			}
			return m;
		}

		glm::vec3 AxisScale(const glm::mat4& m)
		{
			return {glm::length(glm::vec3(m[0])),glm::length(glm::vec3(m[1])),glm::length(glm::vec3(m[2]))};
		}

		std::filesystem::file_time_type TimestampOf(const std::string& path)
		{
			if (path.empty()) return {};
			auto physical = std::filesystem::u8path(path);
			if (!physical.is_absolute())
				physical = path.rfind("engine/",0)==0 ? Paths::EngineContentRoot()/std::filesystem::u8path(path.substr(7))
					: Paths::AssetRoot()/physical;
			std::error_code ec;
			return std::filesystem::last_write_time(physical,ec);
		}

		PathId MeshPath(const entt::registry& r, entt::entity e)
		{
			if (const auto* sk = r.try_get<SkinnedMeshRendererComponent>(e)) return sk->Mesh.Path;
			if (const auto* mr = r.try_get<MeshRendererComponent>(e)) return mr->Mesh.Path;
			return {};
		}

		int32_t MeshIndex(const entt::registry& r, entt::entity e)
		{
			if (const auto* sk = r.try_get<SkinnedMeshRendererComponent>(e)) return sk->MeshIndex;
			if (const auto* mr = r.try_get<MeshRendererComponent>(e)) return mr->MeshIndex;
			return -1;
		}

		std::string Path(PathId id) { return StringPool::Get().PathOf(id); }

		bool WasEdited(const std::string& path, uint64_t since)
		{
			if (path.empty()) return false;
			const PathId id = StringPool::Get().InternPath(path);
			std::lock_guard<std::mutex> lock(s_RevisionMutex);
			const auto it = s_PathRevisions.find(id);
			return it != s_PathRevisions.end() && it->second > since;
		}

		int Bone(const Asset::WModelData& model, const std::string& name)
		{
			if (name.empty()) return -1;
			for (size_t k=0; k<model.Nodes.size(); ++k)
				if (model.Nodes[k].Name == name) return int(k);
			return -1;
		}

		int FirstBone(const Asset::WModelData& model, std::initializer_list<const char*> names)
		{
			for (const char* name : names) { const int n = Bone(model,name); if (n >= 0) return n; }
			return -1;
		}

		const Asset::WModelSkin* SkinFor(const Asset::WModelData& model, int32_t mesh)
		{
			if (mesh < 0 || size_t(mesh) >= model.Meshes.size()) return nullptr;
			const auto skin = model.Meshes[mesh].SkinIndex;
			return skin >= 0 && size_t(skin) < model.Skins.size() ? &model.Skins[skin] : nullptr;
		}

		std::string JointName(const Asset::WModelData& model, const Asset::WModelSkin& skin, size_t joint)
		{
			if (joint < skin.JointNames.size() && !skin.JointNames[joint].empty()) return skin.JointNames[joint];
			const auto node = skin.JointNodes[joint];
			return node < model.Nodes.size() ? model.Nodes[node].Name : std::string();
		}

		bool BindGarment(Instance& inst)
		{
			auto& rig = inst.Rig;
			const auto& garment = *inst.Asset();
			rig.Palette.clear();
			rig.JointRemap.clear();
			rig.TargetJointCount = 0;
			if (garment.Shape != 6 || !rig.Skin || !garment.AnchorBone.empty()) return true;
			const auto& target = *rig.Model();
			const auto& source = *rig.Garment();
			const auto* from = SkinFor(source,std::max(garment.SourceMeshIndex,0));
			const auto* to = SkinFor(target,inst.TargetMeshIndex);
			auto fail = [&](std::string reason) { inst.Frame.Error = std::move(reason); return false; };
			if (!from || !to || from->JointNodes.empty() || to->JointNodes.empty())
				return fail("A custom garment needs skin weights or an explicit anchor bone.");
			rig.TargetJointCount = to->JointNodes.size();
			rig.JointRemap.assign(from->JointNodes.size(),UINT32_MAX);
			std::unordered_map<std::string,uint32_t> names;
			if (from != to)
			{
				for (uint32_t i=0; i<to->JointNodes.size(); ++i)
				{
					const auto name = JointName(target,*to,i);
					if (!name.empty() && !names.emplace(name,i).second) names[name] = UINT32_MAX;
				}
			}
			auto include = [&](const Asset::WModelSkinVertex& influences) {
				for (int lane=0; lane<4; ++lane)
				{
					const float weight = influences.Weights[lane];
					if (!std::isfinite(weight) || weight < 0.f) return fail("Invalid cloth skin weight.");
					if (weight == 0.f) continue;
					const float index = influences.Joints[lane];
					if (!(index >= 0.f && index < float(rig.JointRemap.size())) || std::floor(index)!=index)
						return fail("Invalid garment joint index.");
					const auto joint = uint32_t(index);
					auto& mapped = rig.JointRemap[joint];
					if (mapped != UINT32_MAX) continue;
					if (from == to) mapped = joint;
					else
					{
						const auto name = JointName(source,*from,joint);
						const auto found = names.find(name);
						if (found == names.end() || found->second == UINT32_MAX)
							return fail("Missing or ambiguous garment joint on the character: " + name);
						mapped = found->second;
					}
				}
				return true;
			};
			for (const auto& vertex : garment.Vertices)
			{
				const auto i = vertex.ModelVertex;
				if (i >= source.SkinVertices.size()) return fail("Garment vertex has no matching skin data.");
				if (!include(source.SkinVertices[i])) return false;
				if (i < source.SkinVertices1.size() && !include(source.SkinVertices1[i])) return false;
			}
			return true;
		}

		bool Bind(Instance& inst)
		{
			auto& rig = inst.Rig;
			const auto& a = *inst.Asset();
			rig.ColliderBones.clear();
			rig.ColliderRadii.clear();
			rig.Anchor = -1;
			if (!BindGarment(inst)) return false;
			const auto* model = rig.Model();
			if (!model || model->Nodes.empty())
			{
				if (!a.AnchorBone.empty() || !a.Colliders.empty())
				{
					inst.Frame.Error = "A skeletal target is required for the configured cloth bones.";
					return false;
				}
				return true;
			}
			rig.BindPose.resize(model->Nodes.size());
			for (size_t k = 0; k < model->Nodes.size(); ++k)
			{
				glm::mat4 bind(1.f);
				int node = int(k);
				for (size_t guard=0; node>=0 && size_t(node)<model->Nodes.size() && guard<model->Nodes.size(); ++guard)
				{
					const auto& n = model->Nodes[node];
					bind = glm::translate(glm::mat4(1.f),n.Translation) * glm::mat4_cast(n.Rotation)
						* glm::scale(glm::mat4(1.f),n.Scale) * bind;
					if (n.Parent == node) break;
					node = n.Parent;
				}
				rig.BindPose[k] = bind;
			}
			if (rig.Bones.size() != rig.BindPose.size()) rig.Bones = rig.BindPose;
			const int hips = FirstBone(*model,{"Hips","Pelvis","hips"});
			const int spine = FirstBone(*model,{"Spine","Spine1","Spine_Mid","spine"});
			const int chest = FirstBone(*model,{"Chest","Spine2","UpperChest","Spine_Mid","Spine1"});
			const int neck = FirstBone(*model,{"Neck","Head","head"});
			if (!a.AnchorBone.empty())
			{
				rig.Anchor = Bone(*model,a.AnchorBone);
				if (rig.Anchor < 0) { inst.Frame.Error = "Missing cloth anchor bone: " + a.AnchorBone; return false; }
			}
			else if (a.Shape == 2) rig.Anchor = chest;
			else if (a.Shape == 3) rig.Anchor = hips;
			else if (a.Shape == 7) rig.Anchor = neck;
			if (rig.Anchor >= 0)
			{
				const auto& bind = rig.BindPose[rig.Anchor];
				if (std::abs(glm::determinant(bind)) < 1.e-10f) { inst.Frame.Error = "Singular bind pose."; return false; }
				rig.BindInverse = glm::inverse(bind);
			}
			auto append = [&](int x, int y, float radius)
			{
				if (x<0 || y<0) return;
				rig.ColliderBones.emplace_back(x,y);
				rig.ColliderRadii.push_back(radius);
			};
			if (!a.Colliders.empty())
			{
				for (const auto& cap : a.Colliders)
				{
					const int first = Bone(*model,cap.StartBone), last = Bone(*model,cap.EndBone);
					if (first<0 || last<0) { inst.Frame.Error = "Unresolved cloth collider: " + cap.StartBone + " / " + cap.EndBone; return false; }
					append(first,last,cap.Radius);
				}
			}
			else
			{
				append(hips,spine>=0?spine:chest,1.38f);
				append(spine,chest,1.48f);
				append(chest,neck,1.18f);
				for (bool left : {true,false})
				{
					const int hip = left ? FirstBone(*model,{"Thigh.L","Thigh_L","LeftUpLeg"}) : FirstBone(*model,{"Thigh.R","Thigh_R","RightUpLeg"});
					const int knee = left ? FirstBone(*model,{"Shin.L","Shin_L","LeftLeg"}) : FirstBone(*model,{"Shin.R","Shin_R","RightLeg"});
					const int foot = left ? FirstBone(*model,{"Foot.L","Foot_L","LeftFoot"}) : FirstBone(*model,{"Foot.R","Foot_R","RightFoot"});
					const int arm = left ? FirstBone(*model,{"UpperArm.L","UpperArm_L","LeftArm"}) : FirstBone(*model,{"UpperArm.R","UpperArm_R","RightArm"});
					const int fore = left ? FirstBone(*model,{"ForeArm.L","LowerArm.L","LeftForeArm"}) : FirstBone(*model,{"ForeArm.R","LowerArm.R","RightForeArm"});
					const int hand = left ? FirstBone(*model,{"Hand.L","Hand_L","LeftHand"}) : FirstBone(*model,{"Hand.R","Hand_R","RightHand"});
					append(hip,knee,1.06f); append(knee,foot,0.83f); append(arm,fore,0.80f); append(fore,hand,0.66f);
				}
			}
			return true;
		}

		glm::vec3 TargetPosition(const Binding& rig, const Vertex& v, const glm::mat4& anchor, bool useSkin)
		{
			const glm::vec4 p(v.Position,1.f);
			const auto* model = rig.Garment();
			if (useSkin && model && v.ModelVertex < model->SkinVertices.size() && !rig.Palette.empty())
			{
				glm::vec3 result(0.f);
				float weight = 0;
				auto accumulate = [&](const Asset::WModelSkinVertex& skin) {
					for (int i=0;i<4;++i)
					{
						const float w = skin.Weights[i];
						if (w <= 0.f) continue;
						const int bone = int(skin.Joints[i]);
						if (w > 0 && bone >= 0 && size_t(bone)<rig.Palette.size())
						{
							result += glm::vec3(rig.Palette[bone]*p) * w;
							weight += w;
						}
					}
				};
				accumulate(model->SkinVertices[v.ModelVertex]);
				if (v.ModelVertex<model->SkinVertices1.size()) accumulate(model->SkinVertices1[v.ModelVertex]);
				if (weight>1.e-6f) return result/weight;
			}
			return glm::vec3(anchor * p);
		}

		void CapturePose(Instance& inst)
		{
			auto& rig = inst.Rig;
			if (!rig.Skin || inst.BindPoseOnly) return;
			if (const auto* bones = AnimationSystem::GetBoneModelMatrices(inst.Target);
				bones && bones->size() == rig.BindPose.size()) rig.Bones = *bones;
			if (rig.JointRemap.empty()) return;
			const auto* palette = AnimationSystem::GetPalette(inst.Target);
			if (!palette || palette->size() != rig.TargetJointCount)
			{
				rig.Palette.clear();
				return;
			}
			rig.Palette.resize(rig.JointRemap.size());
			for (size_t i=0; i<rig.JointRemap.size(); ++i)
				if (rig.JointRemap[i] < palette->size()) rig.Palette[i] = (*palette)[rig.JointRemap[i]];
		}

		bool SampleTargets(Instance& inst)
		{
			const auto& rig = inst.Rig;
			const auto& a = *inst.Asset();
			glm::mat4 anchor(1.f);
			if (rig.Anchor >= 0 && size_t(rig.Anchor)<rig.Bones.size())
			{
				anchor = rig.Bones[rig.Anchor];
				if (a.Shape == 6) anchor *= rig.BindInverse;
			}
			bool changed = inst.Targets.size()!=a.Vertices.size();
			inst.Targets.resize(a.Vertices.size());
			for (size_t i=0; i<a.Vertices.size(); ++i)
			{
				const auto& v = a.Vertices[i];
				const auto target = glm::vec3(inst.Root * glm::vec4(TargetPosition(rig,v,anchor,a.Shape==6 && a.AnchorBone.empty()),1.f));
				if (!changed && std::memcmp(&target,&inst.Targets[i],sizeof(target))) changed = true;
				inst.Targets[i] = target;
			}
			// Display also samples the pose between fixed ticks. Never lose
			// an invalidation when the next physics sample is identical.
			if (changed) inst.EmbeddedTargets = 0;
			return changed;
		}

		glm::vec3 Embedded(const std::vector<glm::vec3>& points, const ClothParticle& p)
		{
			const auto& s = p.Sources;
			const auto& w = p.SourceWeights;
			if (s.x >= points.size() || s.y >= points.size() || s.z >= points.size()) return p.Target;
			return points[s.x]*w.x + points[s.y]*w.y + points[s.z]*w.z;
		}

		bool SameGeometry(const ClothComponent& a, const ClothComponent& b)
		{
			return a.Width == b.Width && a.Length == b.Length && a.Shape == b.Shape && a.Columns == b.Columns &&
				a.Rows == b.Rows && a.TargetSubmesh == b.TargetSubmesh &&
				a.Fabric.Path == b.Fabric.Path && a.Fabric.Identity == b.Fabric.Identity && a.TargetEntityUuid == b.TargetEntityUuid;
		}

		bool SameRestMesh(const Fabric& a, const Fabric& b)
		{
			return a.Shape == b.Shape && a.Model == b.Model && a.SourceMeshIndex == b.SourceMeshIndex &&
				a.TargetSubmesh == b.TargetSubmesh && a.AnchorBone == b.AnchorBone &&
				a.Indices == b.Indices && a.Vertices.size() == b.Vertices.size() &&
				std::equal(a.Vertices.begin(),a.Vertices.end(),b.Vertices.begin(),[](const auto& x,const auto& y) {
					return x.Position == y.Position && x.UV == y.UV && x.ModelVertex == y.ModelVertex;
				});
		}

		// Paint is authored on the uncut mesh. Map it to every duplicate and
		// every interpolated sample, just as we do for animated targets.
		void RefreshPaint(Instance& inst, const Fabric& asset)
		{
			const float scale = glm::length(inst.Scale) * .577350269f;
			for (auto& p : inst.Solver->Particles)
			{
				ClothWeights weights {0,0,0,0,0};
				for (int i = 0; i < 3; ++i)
				{
					const float w = p.SourceWeights[i];
					if (w <= 0.f) continue;
					const auto& src = asset.Vertices[p.Sources[i]].Weights;
					weights.Pin += src.Pin * w;
					weights.MaxDistance += src.MaxDistance * w;
					weights.Stiffness += src.Stiffness * w;
					weights.Thickness += src.Thickness * w;
					weights.Strength += src.Strength * w;
				}
				p.Weights = weights;
				p.Weights.MaxDistance *= scale;
			}
			inst.Solver->WakePaintedSupports();
			inst.PaintDirty = true;
			inst.NeedsRefresh = true;
		}

		bool Load(Instance& inst, const ClothComponent& c)
		{
			inst.Frame.Error.clear();
			auto& error = inst.Frame.Error;
			inst.Rig = {};
			inst.Source.reset();
			auto asset = std::make_shared<Fabric>();
			if (!inst.Path.empty())
			{
				if (!IO::ReadFile(inst.Path,*asset,&error)) return false;
				if (c.Fabric.Identity.IsValid() && c.Fabric.Identity.Value != asset->Id)
				{
					error = "The cloth asset identity no longer matches its reference.";
					return false;
				}
			}
			else if (c.Fabric.Identity.IsValid()) { error = "Unresolved cloth asset identity."; return false; }
			else if (c.Shape != 6 && !IO::Generate(c,*asset,&error)) return false;

			if (inst.TargetSkinned && inst.TargetMesh.IsValid())
			{
				inst.Rig.Skin = Mesh::LoadWModel(inst.TargetMesh,&error);
				if (!inst.Rig.Skin || !inst.Rig.Skin->GetSkinSourceData())
				{
					if (error.empty()) error = "Cloth requires a valid skinned model.";
					return false;
				}
			}
			const bool custom = inst.Path.empty() ? c.Shape == 6 : asset->Shape == 6;
			if (custom)
			{
				// Only an owner's own mesh can be replaced. A separate animated
				// character supplies its pose, never its unrelated vertex numbering.
				const bool convert = inst.Path.empty();
				const auto id = convert ? (inst.SourceMesh.IsValid() ? inst.SourceMesh : inst.TargetMesh) :
					(asset->Model.empty() ? PathId{} : StringPool::Get().InternPath(asset->Model));
				if (!id.IsValid()) { error = "Select a source mesh before binding custom cloth."; return false; }
				if (inst.SourceMesh.IsValid() && inst.SourceMesh != id)
				{
					error = "The cloth was authored on another model. Use the matching mesh or a separate garment entity.";
					return false;
				}
				const int32_t sourceIndex = inst.SourceMesh.IsValid() ? inst.SourceMeshIndex :
					(convert ? inst.TargetMeshIndex : std::max(0,asset->SourceMeshIndex));
				inst.MeshPath = Path(id);
				inst.ModelTimestamp = TimestampOf(inst.MeshPath);
				const auto* model = id == inst.TargetMesh ? inst.Rig.Model() : nullptr;
				if (!model)
				{
					auto data = std::make_shared<Asset::WModelData>();
					if (!Asset::WModelIO::ReadFile(inst.MeshPath,*data,&error)) return false;
					inst.Rig.StaticModel = data;
					model = data.get();
				}
				if (convert)
				{
					if (!IO::FromModel(*model,c.TargetSubmesh,*asset,&error,sourceIndex)) return false;
					asset->Preset = c.Preset;
					asset->Fabric = IO::Preset(c.Preset);
					asset->Model = inst.MeshPath;
				}
				else if (!IO::MatchesModel(*asset,*model,sourceIndex,&error)) return false;
				if (inst.Preview && (inst.Preview->Model != asset->Model ||
					!IO::MatchesModel(*inst.Preview,*model,sourceIndex,&error)))
				{
					if (error.empty()) error = "The edited garment no longer matches its source.";
					return false;
				}
			}
			inst.Source = std::move(asset);
			if (!Bind(inst)) return false;
			CapturePose(inst);
			return true;
		}

		bool Initialize(Instance& inst)
		{
			const auto& a = *inst.Asset();
			SampleTargets(inst);
			std::vector<ClothParticle> particles(a.Vertices.size());
			for (uint32_t i=0; i<particles.size(); ++i)
			{
				auto& p = particles[i];
				const auto& src = a.Vertices[i];
				p.Rest = src.Position * inst.Scale;
				p.Position = p.Previous = p.Target = p.PreviousTarget = inst.Targets[i];
				p.UV = src.UV;
				p.Weights = src.Weights;
				p.Weights.MaxDistance *= glm::length(inst.Scale) * 0.577350269f;
				p.Sources = glm::uvec3(i);
			}
			auto solver = std::make_unique<ClothSolver>();
			if (!solver->Initialize(std::move(particles),a.Indices,inst.Step.Material,a.Shape==3,a.Shape==0))
			{
				inst.Frame.Error = "Unable to construct cloth constraints for the current mesh and scale.";
				return false;
			}
			inst.Solver = std::move(solver);
			inst.EmbeddedTargets = inst.SampledParticles = 0;
			// A fixed tick can run between a script query and extraction. Publish a
			// complete snapshot together, even when the new mesh has the same counts.
			inst.TopologyDirty = true;
			inst.Frame.Error.clear();
			inst.LastCapsules.clear();
			inst.HasPrevious = false;
			inst.ForceReset = false;
			inst.NeedsRefresh = true;
			return true;
		}

		void CollectEnvironment(Simulation& s, const Scene& scene)
		{
			const auto& r = scene.GetRegistry();
			s.Weather = nullptr;
			s.GlobalWind = {};
			s.WeatherVolumes.clear();
			s.Wind.clear();
			s.PreviewShapes.clear();
			s.HasCamera = false;
			for (const auto e : r.view<CameraComponent,TransformComponent>())
			{
				if (!scene.IsEntityInActiveDataLayers(e) || !r.get<CameraComponent>(e).Primary) continue;
				s.Eye = glm::vec3(WorldMatrix(r,e)[3]);
				s.HasCamera = true;
				break;
			}
			for (const auto e : r.view<WeatherSystemComponent>())
			{
				if (!scene.IsEntityInActiveDataLayers(e)) continue;
				s.Weather = &r.get<WeatherSystemComponent>(e);
				s.GlobalWind = WeatherSimulation::ComputeAtmosphereParams(*s.Weather,float(s.Seconds)).WindVelocity;
				break;
			}
			for (const auto e : r.view<TransformComponent,WeatherVolumeComponent>())
				if (scene.IsEntityInActiveDataLayers(e))
					s.WeatherVolumes.emplace_back(WorldMatrix(r,e),r.get<WeatherVolumeComponent>(e));
			for (const auto e : r.view<TransformComponent,LocalWindComponent>())
			{
				if (!scene.IsEntityInActiveDataLayers(e)) continue;
				AirSource a;
				a.Settings = r.get<LocalWindComponent>(e);
				if (a.Settings.Strength <= 0 || a.Settings.Radius<=0) continue;
				a.World = WorldMatrix(r,e);
				if (std::abs(glm::determinant(a.World)) < 1.e-10f) continue;
				a.Inverse = glm::inverse(a.World);
				a.Direction = SafeUnit(glm::mat3(a.World)*a.Settings.Direction,{1,0,0});
				s.Wind.push_back(a);
			}

			if (scene.IsPhysics3DRunning()) return;
			auto gather = [&](auto tag) {
				using T = decltype(tag);
				for (const auto e : r.view<TransformComponent,T>())
				{
					if (!scene.IsEntityInActiveDataLayers(e)) continue;
					const auto& col = r.get<T>(e);
					const auto* body = r.try_get<RigidBody3DComponent>(e);
					if (body && body->IsSensor) continue;
					const auto root = WorldMatrix(r,e);
					const auto scale = AxisScale(root);
					if (glm::any(glm::lessThan(scale,glm::vec3(0.00001f)))) continue;
					ClothCollider c;
					if (body) c.Friction = body->Friction;
					c.Body = uint32_t(e);
					// Like Jolt, scale the shape dimensions but rotate the local centre offset unscaled.
					c.A = glm::vec3(root[3]) + glm::mat3(root) * (col.Offset / scale);
					const float maxScale = std::max({scale.x,scale.y,scale.z});
					if constexpr (std::is_same_v<T,BoxCollider3DComponent>)
					{
						c.Kind = ClothColliderKind::Box;
						c.HalfExtents = glm::abs(col.HalfExtents) * scale;
						glm::mat3 axes(root);
						for (int k=0; k<3; ++k) axes[k] /= scale[k];
						if (glm::determinant(axes)<0) axes[0] *= -1.f;
						c.Rotation = c.OldRotation = glm::normalize(glm::quat_cast(axes));
					}
					else
					{
						c.Radius = col.Radius * maxScale;
						c.B = c.A;
						if constexpr (std::is_same_v<T,CapsuleCollider3DComponent>)
						{
							c.Kind = ClothColliderKind::Capsule;
							const glm::vec3 offset = glm::vec3(root[1])*(col.HalfHeight*maxScale/scale.y);
							c.A -= offset; c.B += offset;
						}
					}
					c.OldA = c.A;
					c.OldB = c.B;
					s.PreviewShapes.push_back(c);
				}
			};
			gather(BoxCollider3DComponent{});
			gather(SphereCollider3DComponent{});
			gather(CapsuleCollider3DComponent{});
		}

		glm::vec3 AirAt(const Simulation& s, const glm::vec3& position, const glm::vec3& weatherWind,
			float seconds, float* swing = nullptr)
		{
			glm::vec3 result = weatherWind;
			if (swing) *swing = 0.f;
			for (const auto& source : s.Wind)
			{
				const auto& w = source.Settings;
				const glm::vec3 local(source.Inverse*glm::vec4(position,1.f));
				const float d2 = glm::dot(local,local);
				if (d2 >= w.Radius*w.Radius) continue;
				const float r = std::sqrt(d2)/w.Radius;
				const float attenuation = std::pow(1.f-r,std::max(0.01f,w.Decay));
				const glm::vec3 offset = position - glm::vec3(source.World[3]);
				glm::vec3 direction = source.Direction;
				if (w.Type == LocalWindType::Radial) direction = SafeUnit(offset,direction);
				else if (w.Type == LocalWindType::Vortex)
					direction = SafeUnit(glm::cross(direction,offset),glm::vec3(0.f));
				constexpr float amplitude = .14f;
				const float oscillation = w.Speed > 0.f ? 1.f + amplitude*std::sin(seconds*w.Speed - 4.f*r) : 1.f;
				result += direction * (w.Strength*attenuation*oscillation);
				if (swing && w.Speed > 0.f)
					*swing += glm::length(direction)*(w.Strength*attenuation)*(amplitude+std::abs(oscillation-1.f));
			}
			return result;
		}

		void SkeletonContacts(Instance& inst, const ClothInteractionComponent& options)
		{
			const auto& rig = inst.Rig;
			auto& frame = inst.Frame;
			frame.Capsules.clear();
			const float radiusScale = std::max({inst.Scale.x,inst.Scale.y,inst.Scale.z});
			const float base = inst.Asset()->Colliders.empty() ? options.CapsuleRadius : 1.f;
			for (size_t i=0; i<rig.ColliderBones.size(); ++i)
			{
				const auto pair = rig.ColliderBones[i];
				if (size_t(pair.first)>=rig.Bones.size() || size_t(pair.second)>=rig.Bones.size()) continue;
				ClothCollider c;
				c.Kind = ClothColliderKind::Capsule;
				c.A = glm::vec3(inst.Root * rig.Bones[pair.first][3]);
				c.B = glm::vec3(inst.Root * rig.Bones[pair.second][3]);
				c.Radius = radiusScale * base * rig.ColliderRadii[i];
				c.OldA = i<inst.LastCapsules.size() ? inst.LastCapsules[i].PointA : c.A;
				c.OldB = i<inst.LastCapsules.size() ? inst.LastCapsules[i].PointB : c.B;
				frame.Capsules.push_back({c.A,c.B,c.Radius});
				if (options.Enabled && options.CollideSkeleton) inst.Step.Colliders.push_back(c);
			}
			inst.LastCapsules = frame.Capsules;
		}

		bool Setup(Instance& inst, Scene& scene, entt::entity owner, const ClothComponent& c,
			const ClothInteractionComponent& options, const Simulation& sim, bool capture)
		{
			const auto& r = Registry(scene);
			auto target = owner;
			if (c.TargetEntityUuid)
			{
				const auto* uuid = r.valid(inst.Target) ? r.try_get<UUIDComponent>(inst.Target) : nullptr;
				target = uuid && uint64_t(uuid->ID) == c.TargetEntityUuid ? inst.Target :
					static_cast<entt::entity>(scene.GetEntityByUUID(c.TargetEntityUuid));
				if (!r.valid(target) || !r.all_of<TransformComponent>(target))
				{
					inst.Frame.Error = "Cloth binding target is unavailable.";
					inst.Ready = false;
					inst.ContentVersion = 0;
					return false;
				}
			}

			const auto root = target == owner ? WorldMatrix(r,owner) :
				WorldMatrix(r,target) * r.get<TransformComponent>(owner).GetLocalMatrix();
			const float det = glm::determinant(root);
			if (!std::isfinite(det) || std::abs(det)<1.e-10f)
			{
				inst.Frame.Error = "Cloth requires a non-singular transform.";
				inst.Ready = false;
				inst.ContentVersion = 0;
				return false;
			}
			const auto scale = AxisScale(root);
			const auto mesh = MeshPath(r,target);
			const auto source = MeshPath(r,owner);
			const auto sourceIndex = MeshIndex(r,owner), targetIndex = MeshIndex(r,target);
			const bool skinned = r.all_of<SkinnedMeshRendererComponent>(target);
			const bool different = inst.Target != target || inst.TargetMesh != mesh || inst.SourceMesh != source ||
				inst.SourceMeshIndex != sourceIndex || inst.TargetMeshIndex != targetIndex || inst.TargetSkinned != skinned ||
				!SameGeometry(c,inst.Config);
			bool reload = different || !inst.ContentVersion;
			if (different)
			{
				// Changing an instance preset or its rig does not discard the artist's paint.
				if (c.Fabric.Path != inst.Config.Fabric.Path || c.Fabric.Identity != inst.Config.Fabric.Identity)
					inst.Preview.reset();
				inst.Path = c.Fabric.HasPath() ? Path(c.Fabric.Path) : std::string();
				inst.MeshPath = Path(c.Shape == 6 && source.IsValid() ? source : mesh);
			}
			const uint64_t version = s_ContentVersion.load(std::memory_order_acquire);
			const auto now = Clock::now();
			if (reload || inst.ContentVersion != version || now >= inst.NextPoll)
			{
				if (c.Fabric.Identity.IsValid())
				{
					const auto resolved = EnsureAssetCatalog(scene.GetContext()).FindPath(c.Fabric.Identity);
					if (resolved.IsValid() && inst.Path != Path(resolved))
					{
						inst.Path = Path(resolved);
						reload = true;
					}
				}
				const auto stamp = TimestampOf(inst.Path), modelStamp = TimestampOf(inst.MeshPath);
				const auto rigStamp = !mesh.IsValid() ? std::filesystem::file_time_type{} :
					(Path(mesh) == inst.MeshPath ? modelStamp : TimestampOf(Path(mesh)));
				if (modelStamp != inst.ModelTimestamp || rigStamp != inst.RigTimestamp ||
					(!inst.Preview && (stamp != inst.Timestamp ||
					(inst.ContentVersion != version && WasEdited(inst.Path,inst.ContentVersion))))) reload = true;
				inst.Timestamp = stamp; inst.ModelTimestamp = modelStamp;
				inst.RigTimestamp = rigStamp;
				inst.ContentVersion = version;
				inst.NextPoll = now + std::chrono::milliseconds(500);
			}
			inst.Target = target;
			inst.TargetMesh = mesh;
			inst.SourceMesh = source;
			inst.TargetMeshIndex = targetIndex;
			inst.SourceMeshIndex = sourceIndex;
			inst.TargetSkinned = skinned;
			if (!reload && c.Preset != inst.Config.Preset && inst.Path.empty() && inst.Source)
			{
				auto sourceAsset = std::make_shared<Fabric>(*inst.Source);
				sourceAsset->Preset = c.Preset;
				sourceAsset->Fabric = IO::Preset(c.Preset);
				inst.Source = std::move(sourceAsset);
				inst.NeedsRefresh = true;
			}
			inst.Config = c;
			if (reload)
			{
				const auto previous = inst.Preview ? std::shared_ptr<const Fabric>(inst.Preview) : inst.Source;
				inst.Ready = Load(inst,c);
				if (!different && inst.Ready && previous && inst.Solver && !inst.ForceReset &&
					inst.Asset() && SameRestMesh(*previous, *inst.Asset()))
					RefreshPaint(inst, *inst.Asset());
				else inst.ForceReset = true;
				if (!inst.Ready) inst.Rebind = false;
			}
			if (inst.Rebind)
			{
				inst.Frame.Error.clear();
				inst.Ready = inst.Asset() && Bind(inst);
				inst.Rebind = false;
			}
			if (!inst.Ready || !inst.Asset()) return false;
			if (capture) CapturePose(inst);
			auto& step = inst.Step;
			step.Material = options.OverrideMaterial ? IO::MaterialOf(options) : inst.Asset()->Fabric;
			float gravity = scene.GetWorldSettings().Gravity;
			if (!std::isfinite(gravity)) gravity = PhysicsSettings::Get().Gravity;
			if (!std::isfinite(gravity)) gravity = Physics3DWorld::kGravity;
			step.Gravity = {0.f,gravity * std::clamp(options.GravityScale,0.f,5.f),0.f};
			step.Substeps = std::clamp<unsigned>(options.Substeps,1,12);
			step.Iterations = std::clamp<unsigned>(options.Iterations,1,16);
			step.SelfCollision = options.Enabled && options.SelfCollision;
			step.InterCollision = options.Enabled && options.InterCollision;
			step.CollisionGroup = options.CollisionGroup;
			step.TwoWay = options.Enabled && options.TwoWay;
			step.Tearing = options.Enabled && options.Tearing;
			const auto* damage = r.try_get<ClothDamageComponent>(owner);
			const auto& grip = damage ? *damage : ClothDamageComponent{};
			auto bounded = [](float value, float fallback, float low, float high)
			{
				return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
			};
			step.GrabResistance = bounded(grip.GrabResistance, 1.f, .1f, 5.f);
			step.GrabRadius = bounded(grip.GrabRadius, .065f, .01f, .3f);
			step.LocalTearLimit = grip.LimitedTearing ? bounded(grip.LocalTearLimit, .16f, .01f, 5.f) : 0.f;
			if (!options.Enabled || !options.AllowGrab)
				if (inst.Solver) inst.Solver->ReleaseGrab();
			const glm::vec3 origin(root[3]);
			const float maxSpan = std::max({1.f,c.Length*scale.y,c.Width*scale.x});
			const bool teleport = Squared(origin-glm::vec3(inst.Root[3])) > 4.f*maxSpan*maxSpan;
			const bool resize = Squared(scale-inst.Scale)>1.e-9f;
			inst.Scale = scale;
			inst.Root = root;
			const bool full = sim.Quality.Mode == ClothQualityMode::Full;
			auto& frame = inst.Frame;
			frame.Quality = sim.Quality;
			frame.QualityReasons = inst.Held || inst.CutCost>0.f ? ClothQualityInteraction : 0u;
			const bool allowDistance = !full && !inst.Held && c.AutoLod;
			const float distance = sim.HasCamera && allowDistance ? glm::distance(origin,sim.Eye) / maxSpan : 0.f;
			const bool important = step.TwoWay || step.Tearing || (options.Enabled && options.Cutting);
			const auto* uro = r.try_get<AnimOptimizationComponent>(target);
			const bool sleep = allowDistance && !important &&
				((uro && uro->Enabled && !uro->SecondaryActive) || distance > (inst.Sleeping ? 41.f : 46.f));
			if (sleep != inst.Sleeping) { inst.Sleeping = sleep; inst.HasPrevious = false; }
			inst.Frame.Sleeping = sleep;
			inst.Frame.Detail = std::clamp<uint8_t>(c.Detail,1,MaxClothDetail);
			if (distance>9.f) inst.Frame.Detail = std::min<uint8_t>(2,inst.Frame.Detail);
			if (distance>19.f) inst.Frame.Detail = 1;
			if (!important && distance>14.f)
			{
				step.Substeps = std::max(1u,step.Substeps/2);
				step.Iterations = std::max(1u,step.Iterations/2);
			}
			if (sleep || distance>9.f) frame.QualityReasons |= ClothQualityDistance;
			if (sleep) frame.QualityReasons |= ClothQualitySleeping;
			if (inst.ForceReset || !inst.Solver || resize || teleport)
			{
				if (!Initialize(inst)) { inst.Ready = false; return false; }
				inst.Held = false;
			}
			auto& solver = *inst.Solver;
			auto& perf = solver.Performance;
			perf.AutoPerformance = full || grip.AutoPerformance;
			perf.FragmentSleep = grip.FragmentSleep;
			perf.SimplifyMesh = !full && grip.SimplifyMesh;
			perf.RecycleDust = !full && grip.RecycleDust;
			perf.WakeSensitivity = bounded(grip.WakeSensitivity,1.f,.1f,5.f);
			perf.MinCutDetail = bounded(grip.MinCutDetail,.002f,0.f,.02f);
			perf.DustDelay = bounded(grip.DustDelay,5.f,0.f,60.f);
			perf.InteractionPriority = bounded(grip.InteractionPriority,1.f,.25f,4.f);
			perf.Pressure = !full && perf.AutoPerformance ? std::clamp(sim.Pressure / perf.InteractionPriority,0.f,1.f) : 0.f;
			frame.PerformancePressure = perf.Pressure;
			if (perf.Pressure>0.f) frame.QualityReasons |= ClothQualityPressure;
			if (inst.Frame.ViewHeight)
			{
				solver.ViewProjection = inst.Frame.ViewProjection;
				solver.ViewHeight = inst.Frame.ViewHeight;
			}
			else if (capture) solver.ViewHeight = 0;
			if (perf.Pressure>.68f && !inst.Held)
			{
				// Coupled garments share a time grid. A two-way flag alone must
				// not force all neighbours back up to the original rate. Body
				// reactions and sweeps still cover the complete fixed tick.
				step.Substeps = 1;
				step.Iterations = std::min(step.Iterations,2u);
			}
			inst.Frame.MaterialPath = c.Material.HasPath() ? Path(c.Material.Path) : inst.Asset()->Material;
			return true;
		}

		void PrepareStep(Simulation& sim, Instance& inst, const ClothInteractionComponent& options,
			Scene& scene, entt::entity owner, float dt)
		{
			auto& step = inst.Step;
			step.Colliders.clear();
			inst.SafetyFloor = false;
			SampleTargets(inst);
			SkeletonContacts(inst,options);
			const bool resetVelocity = !inst.HasPrevious || inst.Sleeping;
			glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
			const auto globalWind = sim.Weather && !sim.WeatherVolumes.empty()
				? WeatherSimulation::EvaluateLocalWeather(*sim.Weather,glm::vec3(inst.Root[3]),sim.WeatherVolumes,float(sim.Seconds)).WindVelocity
				: sim.GlobalWind;
			auto& particles = inst.Solver->Particles;
			// Sample the real wind field even on resting pieces. A moving
			// volume may wake only the far end of a long, stationary fragment.
			// No ECS or physics queries run on the worker threads.
			const auto count = uint32_t(particles.size());
			const bool uniform = sim.Wind.empty();
			const float scale = inst.Config.WindScale, seconds = float(sim.Seconds);
			const auto baseWind = globalWind * scale;
			const bool sameField = globalWind == inst.AppliedWind && scale == inst.AppliedScale &&
				sim.Wind == inst.SampledWind;
			const size_t windPrefix = sameField && uniform ? inst.SampledParticles : 0;
			const bool queryWorld = !inst.Sleeping && options.Enabled && options.CollideWorld;
			const size_t stable = resetVelocity || !sameField ? 0 : std::min(inst.EmbeddedTargets,inst.SampledParticles);
			ClothDetail::SceneInputs::WindSampler sampleWind;
			if (!uniform && inst.Solver->SleepingFragments)
				sampleWind = [&sim,globalWind,seconds,scale](const glm::vec3& point) {
					return AirAt(sim,point,globalWind,seconds)*scale;
				};
			const auto inputs = ClothDetail::SceneInputs::Stage(*inst.Solver,step,stable,lo,hi,std::move(sampleWind));
			const size_t unchanged = queryWorld || !uniform ? 0 : stable;
			inst.HasPrevious = true;
			inst.NeedsRefresh = true;
			if (unchanged == count) return;
			constexpr uint32_t maxRanges = 16;
			uint32_t ranges = 1;
			const uint32_t pending = count-uint32_t(unchanged);
			if (pending>=4096 && JobSystem::IsRunning() && JobSystem::ParallelAllowed())
				ranges = std::min({maxRanges,JobSystem::WorkerCount()+1,(pending+2047)/2048});
			std::array<glm::vec3,maxRanges> lows, highs;
			auto sample = [&](uint32_t range)
			{
				glm::vec3 a = lo, b = hi;
				const auto first = uint32_t(unchanged+uint64_t(pending)*range/ranges);
				const auto end = uint32_t(unchanged+uint64_t(pending)*(range+1)/ranges);
				for (uint32_t i=first; i<end; ++i)
				{
					if (inputs.Frozen && i < stable && inputs.Frozen[i] && inst.Solver->Resting[i] == 1)
						continue;
					auto& p = particles[i];
					if (i >= inst.EmbeddedTargets) p.Target = Embedded(inst.Targets,p);
					if (resetVelocity)
					{
						p.PreviousTarget = p.Target;
						p.Position = p.Previous = p.Target;
						p.Velocity = {};
					}
					if (inst.Sleeping) continue;
					if (i >= windPrefix)
					{
						float* swing = inputs.WindSwing && inst.Solver->Resting[i] == 1 ? &inputs.WindSwing[i] : nullptr;
						p.Wind = uniform ? baseWind : AirAt(sim,p.Position,globalWind,seconds,swing)*scale;
						if (swing) *swing *= std::abs(scale);
					}
					if (!queryWorld) continue;
					const auto predicted = p.Position + p.Velocity*dt;
					a = glm::min(a,glm::min(p.Position,predicted));
					b = glm::max(b,glm::max(p.Position,predicted));
					if (p.Weights.Pin>0.f) { a = glm::min(a,p.Target); b = glm::max(b,p.Target); }
				}
				lows[range] = a;
				highs[range] = b;
			};
			if (ranges>1) JobSystem::ParallelFor(ranges,1u,sample);
			else sample(0);
			inst.EmbeddedTargets = count;
			inst.SampledParticles = inst.Sleeping ? 0 : count;
			inst.AppliedWind = globalWind;
			inst.AppliedScale = scale;
			if (!sameField) inst.SampledWind = sim.Wind;
			if (!queryWorld) return;
			for (uint32_t i=0; i<ranges; ++i)
			{
				lo = glm::min(lo,lows[i]);
				hi = glm::max(hi,highs[i]);
			}
			// The current broadphase is queried after Jolt stepped. Include the approach corridor
			// of fast bodies as well as the predicted cloth extent, not just the rest mesh.
			const float expansion = std::max(0.05f,dt*30.f) + step.Material.Thickness*4.f;
			if (auto* physics = scene.GetPhysics3DWorld(); physics && physics->IsStarted())
				physics->CollectClothColliders(lo-expansion,hi+expansion,owner,dt,step.Colliders);
			else for (const auto& shape : sim.PreviewShapes)
			{
				if (shape.Body == uint32_t(owner)) continue;
				const float radius = shape.Radius + glm::length(shape.HalfExtents) + glm::distance(shape.B,shape.A) + expansion;
				if (glm::any(glm::lessThan(shape.A+radius,lo)) || glm::any(glm::greaterThan(shape.A-radius,hi))) continue;
				step.Colliders.push_back(shape);
			}
			// Feeding a moving rigid body back into the next tick changes the
			// stability limit. Switching a loaded suspension between a single
			// sweep and its authored grid can pump energy into the body.
			// Static ground and kinematic skin alone do not need this floor.
			if (step.TwoWay && std::any_of(step.Colliders.begin(),step.Colliders.end(),
				[](const ClothCollider& shape) { return shape.Body!=UINT32_MAX && shape.InverseMass>0.f; }))
			{
				const auto substeps = std::clamp<unsigned>(options.Substeps,1,12);
				const auto iterations = std::clamp<unsigned>(options.Iterations,1,16);
				inst.SafetyFloor = step.Substeps<substeps || step.Iterations<iterations;
				step.Substeps = substeps;
				step.Iterations = iterations;
			}
		}

		void Publish(Instance& inst, float alpha)
		{
			const auto started = Clock::now();
			auto& frame = inst.Frame;
			auto& solver = *inst.Solver;
			const bool topologyChanged = inst.TopologyDirty || inst.SourceTopology != solver.TopologyRevision ||
				frame.Positions.size() != solver.Particles.size();
			// Fracture only appends material vertices. Rebinding invalidates all
			// source addresses, and a brush stroke can change any existing weight.
			const size_t uvPrefix = inst.TopologyDirty ? 0 : frame.TexCoords.size();
			const size_t weightPrefix = inst.TopologyDirty || inst.PaintDirty ? 0 : frame.Weights.size();
			if (topologyChanged)
			{
				inst.TopologyDirty = false;
				frame.Shape = inst.Asset()->Shape;
				frame.TargetSubmesh = inst.Asset()->TargetSubmesh;
				frame.ReplacesSource = frame.Shape == 6 && inst.SourceMesh.IsValid();
				frame.TopologyRevision = ++s_TopologyVersion;
				inst.SourceTopology = solver.TopologyRevision;
				frame.Indices = solver.Indices;
				frame.EdgeDamage = solver.EdgeDamage;
			}
			const size_t n = solver.Particles.size();
			frame.PrevPositions.swap(frame.Positions);
			frame.Positions.resize(n);
			frame.TexCoords.resize(n);
			frame.Weights.resize(n);
			frame.Normals.resize(n);
			frame.Tangents.resize(n);
			inst.DisplayTangents.resize(n);
			inst.DisplayBitangents.resize(n);
			inst.CachedBasis.resize(n);
			frame.Contact = solver.Contact;
			frame.Contact.resize(n,0.f);
			frame.Stress = solver.Stress;
			frame.Stress.resize(n,0.f);
			frame.MaxSpeed = 0.f;
			frame.MaxPenetration = solver.MaxPenetration;
			frame.CutSegments = solver.CutSegments;
			frame.Preset = inst.Asset()->Preset;
			frame.TornEdges = solver.TornEdges;
			frame.TornLength = solver.TornLength;
			frame.LayerContacts = solver.LayerContacts;
			frame.ActiveFragments = solver.ActiveFragments;
			frame.SleepingFragments = solver.SleepingFragments;
			frame.ActiveVertices = solver.ActiveVertices;
			frame.ContactConstraints = solver.ContactConstraints;
			frame.RecycledFragments = solver.RecycledFragments;
			frame.SolveMs = solver.SolveMs;
			frame.CollisionMs = solver.CollisionMs;
			frame.TopologyMs = solver.TopologyMs + inst.CutCost;
			frame.PerformancePressure = solver.Performance.Pressure;
			bool restChanged = topologyChanged;
			frame.Resting.resize(n);
			frame.GripSlipped = solver.GripSlipped();
			frame.Thickness = inst.Step.Material.Thickness;
			inst.DisplayMin = glm::vec3(std::numeric_limits<float>::max());
			inst.DisplayMax = -inst.DisplayMin;
			// The published vertex arrays are contiguous and already sized.
			// Split the independent gather, then reduce in material order.
			// Normal accumulation below still visits faces in source order.
			struct RangeBounds { glm::vec3 Low, High; float MaxSpeed; bool Changed; };
			std::array<RangeBounds,8> results;
			const uint32_t ranges = n>=8192 && JobSystem::IsRunning() && JobSystem::ParallelAllowed()
				? std::min({8u,JobSystem::WorkerCount()+1,uint32_t(n/4096)}) : 1;
			auto gather = [&](uint32_t range)
			{
				auto lo = inst.DisplayMin, hi = inst.DisplayMax;
				float speed = 0.f;
				bool changed = false;
				const size_t first = range*n/ranges, end = (range+1)*n/ranges;
				for (size_t i=first; i<end; ++i)
				{
					const auto& p = solver.Particles[i];
					const uint8_t resting = i<solver.Dust.size() && solver.Dust[i].w>0.f && solver.Dust[i].w<1.f
						? 0 : solver.Resting[i];
					// Stable material indices survive edits to neighbouring pieces.
					// The transition frame always evaluates the final posed basis.
					inst.CachedBasis[i]=resting && !inst.PaintDirty && frame.Resting[i]==resting &&
						i<frame.PrevPositions.size() && frame.PrevPositions[i]==p.Position;
					if (!inst.CachedBasis[i])
					{
						frame.Normals[i]=inst.DisplayTangents[i]=inst.DisplayBitangents[i]=glm::vec3(0.f);
					}
					changed |= frame.Resting[i]!=resting;
					frame.Resting[i] = resting;
					const auto displayed = solver.Resting[i] ? p.Position : glm::mix(p.Previous,p.Position,alpha);
					frame.Positions[i] = (p.Weights.Pin >= 1.f || p.Weights.MaxDistance <= 0.f)
						? Embedded(inst.Targets,p) : displayed;
					if (i<solver.Dust.size() && solver.Dust[i].w<1.f)
						frame.Positions[i] = glm::mix(glm::vec3(solver.Dust[i]),displayed,solver.Dust[i].w);
					lo = glm::min(lo,frame.Positions[i]);
					hi = glm::max(hi,frame.Positions[i]);
					if (i>=uvPrefix) frame.TexCoords[i] = p.UV;
					if (i>=weightPrefix) frame.Weights[i] = p.Weights;
					speed = std::max(speed,glm::length(p.Velocity));
				}
				results[range] = {lo,hi,speed,changed};
			};
			if (ranges>1) JobSystem::ParallelFor(ranges,1u,gather);
			else gather(0);
			for (uint32_t i=0; i<ranges; ++i)
			{
				inst.DisplayMin=glm::min(inst.DisplayMin,results[i].Low);
				inst.DisplayMax=glm::max(inst.DisplayMax,results[i].High);
				frame.MaxSpeed=std::max(frame.MaxSpeed,results[i].MaxSpeed);
				restChanged |= results[i].Changed;
			}
			if (restChanged) ++frame.RestRevision;
			if (topologyChanged || frame.PrevPositions.size()!=n) frame.PrevPositions = frame.Positions;
			for (size_t k=0; k+2 < frame.Indices.size(); k+=3)
			{
				const auto a = frame.Indices[k], b = frame.Indices[k+1], c = frame.Indices[k+2];
				if (inst.CachedBasis[a] && inst.CachedBasis[b] && inst.CachedBasis[c]) continue;
				const auto u = frame.Positions[b] - frame.Positions[a];
				const auto v = frame.Positions[c] - frame.Positions[a];
				const auto normal = glm::cross(u,v);
				if (!inst.CachedBasis[a]) frame.Normals[a] += normal;
				if (!inst.CachedBasis[b]) frame.Normals[b] += normal;
				if (!inst.CachedBasis[c]) frame.Normals[c] += normal;
				auto du = frame.TexCoords[b]-frame.TexCoords[a], dv = frame.TexCoords[c]-frame.TexCoords[a];
				if (frame.Shape == 3)
				{
					du.x -= std::round(du.x);
					dv.x -= std::round(dv.x);
				}
				const float det = du.x*dv.y - du.y*dv.x;
				if (std::abs(det) < Epsilon) continue;
				const float weight = glm::length(normal) / det;
				const auto t = (u*dv.y - v*du.y) * weight;
				const auto bt = (v*du.x - u*dv.x) * weight;
				inst.DisplayTangents[a] += t; inst.DisplayTangents[b] += t; inst.DisplayTangents[c] += t;
				inst.DisplayBitangents[a] += bt; inst.DisplayBitangents[b] += bt; inst.DisplayBitangents[c] += bt;
			}
			for (size_t i=0; i<n; ++i)
			{
				if (inst.CachedBasis[i]) continue;
				auto& normal = frame.Normals[i];
				normal = SafeUnit(normal,{0.f,0.f,1.f});
				auto t = inst.DisplayTangents[i];
				t -= glm::dot(t,normal)*normal;
				if (Squared(t)<Epsilon) t = glm::cross(normal,std::abs(normal.y)<.95f ? glm::vec3(0,1,0) : glm::vec3(1,0,0));
				const float handedness = glm::dot(glm::cross(normal,t),inst.DisplayBitangents[i]) < 0.f ? -1.f : 1.f;
				frame.Tangents[i] = glm::vec4(SafeUnit(t,{1,0,0}),handedness);
			}
			++frame.Revision;
			frame.PublishMs = std::chrono::duration<float,std::milli>(Clock::now()-started).count();
			inst.PublishCost += frame.PublishMs;
			inst.PaintDirty = false;
			inst.NeedsRefresh = false;
		}

		void Update(Simulation& sim, Scene& scene, float dt, bool advance, bool display)
		{
			const auto start = Clock::now();
			const double priorFixedMs = sim.FixedMs;
			auto& r = Registry(scene);
			const auto* preview = r.ctx().find<AssetPreviewTag>();
			const auto quality = !scene.IsActive() && preview && preview->OverrideQuality
				? preview->Quality : PhysicsSettings::Get().Cloth;
			if (quality != sim.Quality)
			{
				sim.Quality = quality;
				sim.PendingEditMs = 0.0;
				sim.Pressure = sim.Cost = 0.f;
			}
			CollectEnvironment(sim,scene);
			sim.Active.clear();
			sim.Solvers.clear();
			sim.Steps.clear();
			++sim.Epoch;
			const float alpha = display && scene.IsActive() && scene.IsPhysicsInterpolationEnabled()
				? std::clamp(scene.FixedStepAlpha(),0.f,1.f) : 1.f;
			const ClothInteractionComponent defaults;
			for (auto owner : r.view<ClothComponent,TransformComponent>())
			{
				const auto& c = r.get<ClothComponent>(owner);
				if (!c.Enabled || !scene.IsEntityInActiveDataLayers(owner)) continue;
				auto& ptr = sim.Instances[owner];
				if (!ptr) ptr = std::make_unique<Instance>();
				auto& inst = *ptr;
				inst.BindPoseOnly = ClothSystem::IsAssetPreview(scene);
				inst.Seen = sim.Epoch;
				const auto* physics = r.try_get<ClothInteractionComponent>(owner);
				const auto& options = physics ? *physics : defaults;
				if (!Setup(inst,scene,owner,c,options,sim,display))
				{
					inst.Frame.Positions.clear();
					inst.Frame.Indices.clear();
					continue;
				}
				const bool advanceThis = advance && (!inst.Paused || inst.StepOnce);
				if (advanceThis || !inst.HasPrevious)
				{
					PrepareStep(sim,inst,options,scene,owner,dt);
					if (!inst.Sleeping && advanceThis)
					{
						sim.Solvers.push_back(inst.Solver.get());
						sim.Steps.push_back(&inst.Step);
						inst.StepOnce = false;
					}
				}
				else if (display)
				{
					// A stroke publishes immediately so the next ray can hit the
					// new lips. Reuse it for this draw only if the pins, pose and
					// material are still identical, with no intervening fixed step.
					const bool fresh = inst.PublishedCutAlpha==alpha && !inst.NeedsRefresh &&
						!inst.TopologyDirty && !inst.PaintDirty && inst.Frame.Thickness==inst.Step.Material.Thickness &&
						inst.SourceTopology==inst.Solver->TopologyRevision && inst.Frame.GripSlipped==inst.Solver->GripSlipped();
					const bool changed = SampleTargets(inst);
					if (!inst.Paused && (!fresh || changed)) inst.NeedsRefresh = true;
				}
				inst.PublishedCutAlpha = -1.f;
				sim.Active.push_back(&inst);
			}
			for (auto it=sim.Instances.begin(); it!=sim.Instances.end();)
				if (it->second->Seen != sim.Epoch) it = sim.Instances.erase(it);
				else ++it;
			if (advance)
			{
				sim.Seconds += dt;
				if (!sim.Solvers.empty())
				{
					FrameScheduling::RequestInteractiveWork();
					ClothSolver::Advance(sim.Solvers.data(),sim.Steps.data(),sim.Solvers.size(),dt);
					for (const auto* solver : sim.Solvers)
					{
						if (solver->OwnsBatchTiming())
						{
							++sim.BatchCount;
							sim.BatchSubsteps += solver->EffectiveSubsteps();
							sim.SolveMs += solver->SolveMs;
							sim.CollisionMs += solver->CollisionMs;
						}
						sim.TearMs += solver->TopologyMs;
					}
					for (auto* inst : sim.Active)
					{
						if (inst->Sleeping) continue;
						inst->Frame.EffectiveSubsteps = inst->Solver->EffectiveSubsteps();
						inst->Frame.EffectiveIterations = inst->Solver->EffectiveIterations();
						inst->SafetyFloor |= inst->Frame.EffectiveSubsteps>inst->Step.Substeps ||
							inst->Frame.EffectiveIterations>inst->Step.Iterations;
					}
					if (auto* physics = scene.GetPhysics3DWorld())
						for (const auto* step : sim.Steps)
							if (step->TwoWay && !step->BodyCorrections.empty())
								physics->ApplyClothFeedback(step->BodyCorrections);
				}
				const float elapsed = std::chrono::duration<float,std::milli>(Clock::now()-start).count();
				// Respond to sustained load before the fixed-step accumulator
				// starts doing multiple expensive catch-up ticks per display.
				// Edits can arrive after the last fixed tick or on a frame
				// without one. Consume them once at the next tick, independent
				// of the display counters reset by PrepareFrame.
				const float budget = sim.Quality.TargetMs();
				const float cost = elapsed + float(sim.PendingEditMs);
				sim.PendingEditMs = 0.0;
				if (budget>0.f)
				{
					sim.Cost += (std::min(cost,2.f*budget)-sim.Cost)*(cost>sim.Cost ? .32f : .075f);
					const float target = std::clamp((sim.Cost/budget-.63f)/.37f,0.f,1.f);
					if (target>sim.Pressure) sim.Pressure = std::min(target,sim.Pressure+.22f);
					else if (target+.12f<sim.Pressure || target==0.f)
						sim.Pressure = std::max(target,sim.Pressure-.018f);
				}
				sim.FixedMs += elapsed;
				++sim.FixedSteps;
				for (auto* instance : sim.Active) instance->Frame.SolverMs = elapsed;
			}
			if (!display)
			{
				// Make the first fixed-step state available to scripts without paying
				// a normal/tangent rebuild on every subsequent physics substep.
				for (auto* instance : sim.Active)
					if (instance->TopologyDirty) Publish(*instance,1.f);
				return;
			}
			float publish = 0.f, topology = sim.TearMs;
			for (auto* instance : sim.Active)
			{
				if (instance->NeedsRefresh) Publish(*instance,instance->Paused ? 1.f : alpha);
				auto& frame = instance->Frame;
				// The next draw collects the closest view. Synchronous edits
				// between draws must all see the same last displayed projection.
				frame.ViewHeight = 0;
				frame.CutMs = instance->CutCost;
				if (instance->SafetyFloor) frame.QualityReasons |= ClothQualitySafety;
				if (frame.SleepingFragments) frame.QualityReasons |= ClothQualitySleeping;
				publish += instance->PublishCost;
				topology += instance->CutCost;
				instance->PublishCost = 0.f;
				instance->CutCost = 0.f;
			}
			if (ClothTimingEnabled())
			{
				const auto now = Clock::now();
				const double interval = sim.LastDisplay == Clock::time_point{} ? 0. :
					std::chrono::duration<double,std::milli>(now-sim.LastDisplay).count();
				sim.LastDisplay = now;
				const double elapsed = std::chrono::duration<double,std::milli>(now-start).count();
				const double cpuMs = sim.CutMs + priorFixedMs + elapsed;
				size_t vertices = 0, cuts = 0, tears = 0, layerContacts = 0, touching = 0;
				size_t awake = 0, asleep = 0, retired = 0, dynamicNodes = 0, constraints = 0;
				float depth = 0, velocity = 0;
				for (const auto* instance : sim.Active)
				{
					const auto& frame = instance->Frame;
					vertices += frame.Positions.size();
					cuts += frame.CutSegments;
					tears += frame.TornEdges;
					layerContacts += frame.LayerContacts;
					touching += frame.LayerContacts > 0;
					depth = std::max(depth,frame.MaxPenetration);
					velocity = std::max(velocity,frame.MaxSpeed);
					awake += frame.ActiveFragments;
					asleep += frame.SleepingFragments;
					retired += frame.RecycledFragments;
					dynamicNodes += frame.ActiveVertices;
					constraints += frame.ContactConstraints;
				}
				WLD_CORE_INFO("[cloth-cpu] frame={0} draws={1} vertices={2} steps={3} fixed_ms={4:.6f} cut_ms={5:.6f} "
					"cpu_ms={6:.6f} interval_ms={7:.6f} depth_mm={8:.6f} max_speed={9:.6f} cuts={10} tears={11} "
					"layer_contacts={12} touching_cloths={13} active={14} sleeping={15} recycled={16} "
					"active_vertices={17} constraints={18} solve_ms={19:.6f} collision_ms={20:.6f} "
					"topology_ms={21:.6f} publish_ms={22:.6f} pressure={23:.6f} timing_version=2 "
					"batch_count={24} fixed_substeps={25} quality={26} target_ms={27:.3f} "
					"host_frame={28} asset_preview={29} cut_present_ms={30:.6f} cut_overlap_ms={31:.6f} cut_span_ms={32:.6f}",
					++sim.Frame, sim.Active.size(), vertices, sim.FixedSteps, sim.FixedMs, sim.CutMs, cpuMs, interval,
					depth * 1000.f, velocity, cuts, tears, layerContacts / 2, touching,
					awake, asleep, retired, dynamicNodes, constraints, sim.SolveMs, sim.CollisionMs, topology, publish, sim.Pressure,
					sim.BatchCount, sim.BatchSubsteps, ClothQualityName(sim.Quality.Mode), sim.Quality.TargetMs(),
					Renderer::FrameNumber()+1, int(ClothSystem::IsAssetPreview(scene)),
					sim.CutPresentMs, sim.CutOverlapMs, sim.CutMs + sim.CutPresentMs - sim.CutOverlapMs);
			}
			sim.FixedMs = sim.CutMs = 0.0;
			sim.CutPresentMs = sim.CutOverlapMs = 0.0;
			sim.SolveMs = sim.CollisionMs = sim.TearMs = 0.f;
			sim.FixedSteps = sim.BatchCount = sim.BatchSubsteps = 0;
		}
	}

	void ClothSystem::SetAssetPreview(Scene& scene)
	{
		if (!scene.IsActive()) scene.m_Registry.ctx().emplace<AssetPreviewTag>();
	}

	bool ClothSystem::IsAssetPreview(const Scene& scene)
	{
		return !scene.IsActive() && scene.m_Registry.ctx().contains<AssetPreviewTag>();
	}

	void ClothSystem::SetPreviewQuality(Scene& scene, const ClothQualitySettings* settings)
	{
		auto* preview = scene.m_Registry.ctx().find<AssetPreviewTag>();
		if (!preview || scene.IsActive() || preview->Display) return;
		preview->OverrideQuality = settings != nullptr;
		if (settings) preview->Quality = settings->Sanitized();
	}

	bool ClothSystem::SetPreviewFrame(Scene& scene, entt::entity owner, std::shared_ptr<const ClothFrame> frame)
	{
		auto* preview = scene.m_Registry.ctx().find<AssetPreviewTag>();
		if (!preview || scene.IsActive() || (preview->Owner != entt::null && preview->Owner != owner)) return false;
		if (frame)
		{
			const auto* live = GetSimulationFrame(scene, owner);
			if (!live || frame.get() == live || !frame->Error.empty() || frame->Shape != live->Shape ||
				!frame->TopologyRevision || frame->Positions.empty() || frame->Indices.size() % 3 != 0 ||
				std::any_of(frame->Indices.begin(), frame->Indices.end(),
					[&](uint32_t i) { return i >= frame->Positions.size(); })) return false;
		}
		preview->Owner = owner;
		preview->Display = std::move(frame);
		preview->Selection.clear();
		preview->Hover = UINT32_MAX;
		return true;
	}

	void ClothSystem::SetPreviewSelection(Scene& scene, entt::entity owner, const std::vector<uint8_t>& mask, uint32_t hover)
	{
		auto* preview = scene.m_Registry.ctx().find<AssetPreviewTag>();
		if (!preview || scene.IsActive() || preview->Display ||
			(preview->Owner != entt::null && preview->Owner != owner)) return;
		const auto* frame = GetSimulationFrame(scene, owner);
		preview->Selection.clear();
		preview->Hover = UINT32_MAX;
		if (!frame || frame->CutSegments || frame->TornEdges) return;
		preview->Owner = owner;
		preview->SelectionTopology = frame->TopologyRevision;
		if (mask.size() == frame->Positions.size()) preview->Selection = mask;
		if (hover < frame->Positions.size()) preview->Hover = hover;
	}

	const std::vector<uint8_t>* ClothSystem::GetPreviewSelection(const Scene& scene, entt::entity owner, uint32_t& hover)
	{
		hover = UINT32_MAX;
		const auto* preview = scene.m_Registry.ctx().find<AssetPreviewTag>();
		if (!preview || scene.IsActive() || preview->Owner != owner || preview->Display ||
			(preview->Selection.empty() && preview->Hover == UINT32_MAX)) return nullptr;
		const auto* frame = GetSimulationFrame(scene, owner);
		if (!frame || frame->TopologyRevision != preview->SelectionTopology) return nullptr;
		hover = preview->Hover;
		return &preview->Selection;
	}

	void ClothSystem::FixedUpdate(Scene& scene, float dt)
	{
		if (!(dt>0.f) || !std::isfinite(dt)) return;
		auto& r = scene.m_Registry;
		if (r.view<ClothComponent>().empty()) { r.ctx().erase<State>(); return; }
		if (ShowingRecording(scene)) return;
		auto& state = r.ctx().emplace<State>();
		if (!state) state = std::make_shared<Simulation>();
		Update(*state,scene,dt,true,false);
	}

	void ClothSystem::PrepareFrame(Scene& scene, float dt)
	{
		auto& r = scene.m_Registry;
		if (r.view<ClothComponent>().empty()) { r.ctx().erase<State>(); return; }
		if (ShowingRecording(scene)) return;
		auto& state = r.ctx().emplace<State>();
		if (!state) state = std::make_shared<Simulation>();
		const double fixed = 1.0 / std::clamp(PhysicsSettings::Get().FixedStepHz,1u,240u);
		if (!scene.IsActive())
		{
			// Preview owns its accumulator. Multiple cameras share a single PrepareFrame call.
			auto& sim = *state;
			if (std::isfinite(dt)) sim.Accumulator = std::min(4.*fixed,sim.Accumulator+std::max(0.f,dt));
			while (sim.Accumulator+1.e-10 >= fixed)
			{
				sim.Accumulator -= fixed;
				const bool last = sim.Accumulator+1.e-10 < fixed;
				Update(sim,scene,float(fixed),true,last);
				if (last) return;
			}
		}
		Update(*state,scene,float(fixed),false,true);
	}

	const ClothFrame* ClothSystem::GetFrame(const Scene& scene, entt::entity entity)
	{
		if (!scene.IsActive())
			if (const auto* preview = scene.m_Registry.ctx().find<AssetPreviewTag>();
				preview && preview->Owner == entity && preview->Display && scene.m_Registry.valid(entity))
				return preview->Display.get();
		return GetSimulationFrame(scene, entity);
	}

	const ClothFrame* ClothSystem::GetSimulationFrame(const Scene& scene, entt::entity entity)
	{
		const auto* inst = Find(scene,entity);
		return inst ? &inst->Frame : nullptr;
	}

	const Asset::ClothAsset* ClothSystem::PeekAsset(const Scene& scene, entt::entity entity)
	{
		const auto* inst = Find(scene,entity);
		return inst ? inst->Asset() : nullptr;
	}

	bool ClothSystem::GetAsset(const Scene& scene, entt::entity entity, Asset::ClothAsset& out)
	{
		if (const auto* asset = PeekAsset(scene,entity)) { out = *asset; return true; }
		return false;
	}

	bool ClothSystem::SetPreviewAsset(Scene& scene, entt::entity entity, const Asset::ClothAsset& asset)
	{
		if (ShowingRecording(scene)) return false;
		auto* inst = Find(scene,entity);
		if (!inst || !IO::Validate(asset)) return false;
		const auto* old = inst->Asset();
		if (asset.Shape == 6 && (!old || old->Model != asset.Model || !inst->Rig.Garment() ||
			!IO::MatchesModel(asset,*inst->Rig.Garment(),
				inst->SourceMesh.IsValid() ? inst->SourceMeshIndex : std::max(0,old->SourceMeshIndex)))) return false;
		const bool same = old && inst->Solver && SameRestMesh(*old,asset);
		inst->Preview = std::make_shared<Fabric>(asset);
		inst->Rebind = true;
		inst->NeedsRefresh = true;
		if (same && !inst->ForceReset) RefreshPaint(*inst,asset);
		else inst->ForceReset = true;
		return true;
	}

	void ClothSystem::ClearPreviewAsset(Scene& scene, entt::entity entity)
	{
		if (ShowingRecording(scene)) return;
		if (auto* inst = Find(scene,entity))
		{
			if (inst->Preview && (!inst->Source || !SameRestMesh(*inst->Preview,*inst->Source))) inst->ForceReset = true;
			inst->Preview.reset();
			inst->ContentVersion = 0;
		}
	}

	void ClothSystem::InvalidateAsset(const std::string& path)
	{
		if (path.empty()) return;
		const PathId id = StringPool::Get().InternPath(path);
		std::lock_guard<std::mutex> lock(s_RevisionMutex);
		const auto revision = s_ContentVersion.load(std::memory_order_relaxed)+1;
		s_PathRevisions[id] = revision;
		s_ContentVersion.store(revision,std::memory_order_release);
	}

	bool ClothSystem::Raycast(const Scene& scene, entt::entity entity, const glm::vec3& origin, const glm::vec3& direction, ClothHit& hit)
	{
		if (ShowingRecording(scene)) return false;
		const auto& registry = Registry(scene);
		const auto* cloth = registry.valid(entity) ? registry.try_get<ClothComponent>(entity) : nullptr;
		if (!cloth || !cloth->Enabled || scene.IsPendingDestroy(entity) || !scene.IsEntityInActiveDataLayers(entity)) return false;
		const auto* inst = Find(scene,entity);
		if (!inst || !inst->Frame.Error.empty() || inst->Frame.Positions.empty() || !std::isfinite(Squared(origin))) return false;
		const auto* f = &inst->Frame;
		const glm::vec3 ray = SafeUnit(direction,glm::vec3(0.f));
		// A long stroke can query every other garment dozens of times. Use
		// the bounds of this exact published pose, including detached pieces.
		double nearT = 0., farT = std::numeric_limits<double>::max();
		for (int k=0; k<3; ++k)
		{
			const double lo = double(inst->DisplayMin[k])-origin[k]-1.e-5;
			const double hi = double(inst->DisplayMax[k])-origin[k]+1.e-5;
			if (ray[k]==0.f)
			{
				if (lo>0. || hi<0.) return false;
				continue;
			}
			const double a = lo/ray[k], b = hi/ray[k];
			nearT = std::max(nearT,std::min(a,b));
			farT = std::min(farT,std::max(a,b));
			if (nearT>farT) return false;
		}
		ClothHit closest;
		closest.Distance = std::numeric_limits<float>::max();
		for (size_t i=0; i+2 < f->Indices.size(); i+=3)
		{
			const auto ai = f->Indices[i], bi = f->Indices[i+1], ci = f->Indices[i+2];
			if (ai<f->Resting.size() && f->Resting[ai]==2) continue;
			if (ai >= f->Positions.size() || bi >= f->Positions.size() || ci >= f->Positions.size()) return false;
			const glm::vec3 a = f->Positions[ai], b = f->Positions[bi], c = f->Positions[ci];
			const auto edge = b - a, side = c - a;
			const auto h = glm::cross(ray,side);
			const float det = glm::dot(edge,h);
			if (std::abs(det)<1.e-10f) continue;
			const auto delta = origin-a;
			const float u = glm::dot(delta,h)/det;
			if (u < 0 || u > 1) continue;
			const auto q = glm::cross(delta,edge);
			const float v = glm::dot(ray,q)/det;
			if (v < 0 || u+v > 1) continue;
			const float distance = glm::dot(side,q)/det;
			if (!(distance>=0.f && distance<closest.Distance)) continue;
			closest.Distance = distance;
			closest.Triangle = uint32_t(i/3);
			closest.Point = origin + distance*ray;
			const float da = Squared(closest.Point-a), db = Squared(closest.Point-b), dc = Squared(closest.Point-c);
			closest.Vertex = da<=db && da<=dc ? ai : (db<=dc ? bi : ci);
		}
		if (closest.Vertex==UINT32_MAX) return false;
		hit = closest;
		return true;
	}

	bool ClothSystem::Grab(Scene& scene, entt::entity e, uint32_t vertex, const glm::vec3& target)
	{
		if (ShowingRecording(scene)) return false;
		auto* inst = Find(scene,e);
		if (!inst || !inst->Ready || !inst->Solver || vertex>=inst->Solver->Particles.size() || !std::isfinite(Squared(target))) return false;
		const auto* cloth = Registry(scene).try_get<ClothComponent>(e);
		if (!cloth || !cloth->Enabled || !scene.IsEntityInActiveDataLayers(e) || scene.IsPendingDestroy(e)) return false;
		const auto* options = Registry(scene).try_get<ClothInteractionComponent>(e);
		if (options && (!options->Enabled || !options->AllowGrab)) return false;
		const auto& weights = inst->Solver->Particles[vertex].Weights;
		if (weights.Pin >= 1.f || weights.MaxDistance <= 0.f) return false;
		if (inst->Solver->GripSlipped()) return false;
		if (vertex<inst->Solver->Resting.size() && inst->Solver->Resting[vertex]==2) return false;
		FrameScheduling::RequestInteractiveWork();
		inst->Held = true;
		inst->PublishedCutAlpha = -1.f; // SetGrab may immediately wake a sleeping island.
		inst->Solver->SetGrab(vertex,target);
		return true;
	}

	bool ClothSystem::Release(Scene& scene, entt::entity e)
	{
		if (ShowingRecording(scene)) return false;
		auto* inst = Find(scene,e);
		if (!inst || !inst->Solver) return false;
		inst->Solver->ReleaseGrab();
		inst->Held = false;
		return true;
	}

	// The host may already have a submitted Vulkan image waiting for
	// presentation. Only the CPU kernel can run off-thread: scene queries,
	// queue access and publication all stay on the caller. Join before the
	// script receives the result, even on a miss or a second cut this frame.
	struct CutSchedule
	{
		bool AfterPhysics = false;
		double PresentMs = 0.0, OverlapMs = 0.0;
		double WaitMs() const { return PresentMs - OverlapMs; }

		template<class F> uint32_t Run(F kernel)
		{
			// Before the first fixed tick, presenting here can stall all of
			// physics behind a very short cut. Leave the submitted image on
			// its normal path so GPU work overlaps the upcoming simulation.
			if (!AfterPhysics || !HostPresentation::CanDrain() || !JobSystem::IsRunning() ||
				!JobSystem::ParallelAllowed() || JobSystem::WorkerCount() < 2)
				return kernel();

			uint32_t segments = 0;
			Clock::time_point started, finished;
			std::exception_ptr error;
			auto work = [&] {
				started = Clock::now();
				try { segments = kernel(); }
				catch (...) { error = std::current_exception(); }
				finished = Clock::now();
			};
			JobDecl task;
			JobCounter counter;
			task.Emplace(&work);
			task.Entry = [](void* data) { (**static_cast<decltype(work)**>(data))(); };
			task.Counter = &counter;
			JobSystem::Kick(std::move(task), JobPriority::High);
			const auto begin = Clock::now();
			Clock::time_point end;
			{
				struct Join
				{
					JobCounter& Counter;
					~Join() { JobSystem::Wait(&Counter); }
				} join {counter};
				HostPresentation::Drain();
				end = Clock::now();
			}
			if (error) std::rethrow_exception(error);
			// Keep the entire host interval. Charge CPU work during present
			// exactly once and report the uncovered wait separately.
			PresentMs = std::chrono::duration<double,std::milli>(end - begin).count();
			const auto overlap = std::min(end,finished) - std::max(begin,started);
			OverlapMs = std::max(0.,std::chrono::duration<double,std::milli>(overlap).count());
			return segments;
		}
	};

	template<typename Edit>
	static uint32_t ApplyCut(Scene& scene, entt::entity e, float radius, Edit edit)
	{
		if (ShowingRecording(scene)) return 0;
		auto* inst = Find(scene,e);
		if (!inst || !inst->Ready || !inst->Solver || !scene.IsEntityInActiveDataLayers(e)) return 0;
		const auto* cloth = Registry(scene).try_get<ClothComponent>(e);
		if (!cloth || !cloth->Enabled || scene.IsPendingDestroy(e)) return 0;
		const auto* options = Registry(scene).try_get<ClothInteractionComponent>(e);
		if (!options || !options->Enabled || !options->Cutting || !(radius >= 0.f && radius <= 1.f)) return 0;
		const auto start = Clock::now();
		FrameScheduling::RequestInteractiveWork();
		if (inst->Frame.ViewHeight)
		{
			inst->Solver->ViewProjection = inst->Frame.ViewProjection;
			inst->Solver->ViewHeight = inst->Frame.ViewHeight;
		}
		// A ray hits the interpolated mesh. The simulation may already be one
		// fixed tick ahead. Intersect that exact surface, then use its material
		// coordinates for the cut in the current physical state.
		const auto* displayed = inst->SourceTopology == inst->Solver->TopologyRevision
			&& !inst->TopologyDirty ? &inst->Frame.Positions : nullptr;
		const auto* state = Registry(scene).ctx().find<State>();
		CutSchedule schedule {state && *state && (*state)->FixedSteps != 0};
		const uint32_t segments = edit(*inst->Solver,displayed,schedule);
		inst->CutCost += float(std::chrono::duration<double,std::milli>(Clock::now()-start).count() - schedule.WaitMs());
		inst->Frame.CutMs = inst->CutCost;
		inst->Frame.QualityReasons |= ClothQualityInteraction;
		if (segments)
		{
			// Topology changes have no duration. Publishing the end of the
			// physics step here and interpolating again on the next display
			// frame would make the whole garment jump forward and back.
			const float alpha = !inst->Paused && scene.IsActive() && scene.IsPhysicsInterpolationEnabled()
				? std::clamp(scene.FixedStepAlpha(),0.f,1.f) : 1.f;
			Publish(*inst,alpha);
			inst->PublishedCutAlpha = alpha;
			if (ClothTimingEnabled())
			{
				// A monotonic stamp pairs the synchronous edit with the actual
				// draw stream, including frames with no fixed step at all.
				using Micros = std::chrono::microseconds;
				const auto published = Clock::now();
				WLD_CORE_INFO("[cloth-blade] id={} revision={} cuts={} segments={} start_us={} published_us={}",
					static_cast<uint32_t>(e), inst->Frame.TopologyRevision, inst->Frame.CutSegments, segments,
					std::chrono::duration_cast<Micros>(start.time_since_epoch()).count(),
					std::chrono::duration_cast<Micros>(published.time_since_epoch()).count());
			}
		}
		if (state && *state)
		{
			const double span = std::chrono::duration<double,std::milli>(Clock::now()-start).count();
			const double cost = span - schedule.WaitMs();
			(*state)->CutMs += cost;
			(*state)->CutPresentMs += schedule.PresentMs;
			(*state)->CutOverlapMs += schedule.OverlapMs;
			(*state)->PendingEditMs += cost;
		}
		return segments;
	}

	uint32_t ClothSystem::Cut(Scene& scene, entt::entity e, const glm::vec3& from, const glm::vec3& to, float radius)
	{
		if (!std::isfinite(Squared(from)) || !std::isfinite(Squared(to))) return 0;
		const glm::vec3 samples[] = {from,to};
		return ApplyCut(scene,e,radius,[&](ClothSolver& solver, const auto* displayed, CutSchedule& schedule) {
			return schedule.Run([&] { return solver.CutSamples(samples,2,radius,displayed); });
		});
	}

	uint32_t ClothSystem::CutStroke(Scene& scene, entt::entity e, const std::vector<glm::vec3>& points, float radius)
	{
		if (points.size()<2 || points.size()>65) return 0;
		return ApplyCut(scene,e,radius,[&](ClothSolver& solver, const auto* displayed, CutSchedule& schedule) {
			return schedule.Run([&] { return solver.CutSamples(points.data(),points.size(),radius,displayed); });
		});
	}

	// Clip against the finite bone cylinder and both spherical caps. A camera
	// inside the volume must not cut through the far side of the wearer.
	static void BlockBlade(ClothBladeRay& ray, const ClothBodyCapsule& capsule)
	{
		using glm::dvec3;
		const dvec3 d(ray.Direction), a = dvec3(capsule.PointA) - dvec3(ray.Origin);
		const dvec3 ab = dvec3(capsule.PointB) - dvec3(capsule.PointA);
		const double r2 = double(capsule.Radius) * capsule.Radius, length2 = glm::dot(ab,ab);
		auto clip = [&](const dvec3& offset, const dvec3& direction, bool cylinder)
		{
			const double b = glm::dot(direction,offset), c = glm::dot(offset,offset)-r2;
			const double aa = glm::dot(direction,direction), det = b*b-aa*c;
			if (det<0. || (c>0. && (b<=0. || aa<1.e-20))) return;
			const double t = c<=0. ? 0. : c/(b+std::sqrt(det));
			if (cylinder)
			{
				const double y = glm::dot(t*d-a,ab);
				if (y<0. || y>length2) return;
			}
			ray.Limit = std::min(ray.Limit,float(t));
		};
		clip(a,d,false);
		if (length2<1.e-20) return;
		clip(a+ab,d,false);
		clip(a-ab*(glm::dot(a,ab)/length2),d-ab*(glm::dot(d,ab)/length2),true);
	}

	uint32_t ClothSystem::CutSurfaceStroke(Scene& scene, entt::entity e,
		const std::vector<ClothBladeRay>& rays, float radius, bool resume)
	{
		if (rays.size()<2 || rays.size()>65) return 0;
		return ApplyCut(scene,e,radius,[&](ClothSolver& solver, const auto* displayed, CutSchedule& schedule) -> uint32_t {
			std::array<ClothBladeRay,65> path;
			for (size_t i=0; i<rays.size(); ++i)
			{
				auto& ray = path[i];
				ray = rays[i];
				if (!std::isfinite(Squared(ray.Origin)) || !std::isfinite(ray.Limit) || ray.Limit<0.f) return 0;
				ray.Direction = SafeUnit(ray.Direction,glm::vec3(0.f));
				if (Squared(ray.Direction)<.5f) return 0;
			}
			const auto& registry = Registry(scene);
			const auto* state = registry.ctx().find<State>();
			std::vector<const ClothBodyCapsule*> capsules;
			std::vector<ClothDetail::BladeOccluder> occluders;
			const size_t steps = rays.size()-1;
			const float travel = glm::distance(path[0].Origin,path[steps].Origin);
			const float angle = glm::distance(path[0].Direction,path[steps].Direction);
			size_t subdivisions = 1;
			if (state && *state)
				for (const auto& [owner, instance] : (*state)->Instances)
				{
					if (!instance->Ready || !instance->Frame.Error.empty() || !registry.valid(owner)
						|| scene.IsPendingDestroy(owner) || !scene.IsEntityInActiveDataLayers(owner)) continue;
					const auto* cloth = registry.try_get<ClothComponent>(owner);
					if (!cloth || !cloth->Enabled) continue;
					// Even a non-interactive garment blocks a stroke behind it.
					if (owner!=e && !instance->Frame.Indices.empty())
						occluders.push_back({instance->Frame.Positions,instance->Frame.Indices,
							instance->DisplayMin,instance->DisplayMax});
					if (instance->Frame.Capsules.empty()) continue;
					const auto* options = registry.try_get<ClothInteractionComponent>(owner);
					if (options && (!options->Enabled || !options->CollideSkeleton)) continue;
					for (const auto& capsule : instance->Frame.Capsules)
					{
						if (!(capsule.Radius>0.f) || !std::isfinite(capsule.Radius)) continue;
						capsules.push_back(&capsule);
						// Sparse direct calls may have both rays outside a limb.
						// Bound spacing at its depth, preserving every input ray.
						const float distance = std::max(glm::distance(path[0].Origin,capsule.PointA),
							glm::distance(path[0].Origin,capsule.PointB));
						const float samples = 2.f*(travel+angle*distance)/(float(steps)*capsule.Radius);
						if (samples>subdivisions)
							subdivisions = size_t(std::min(float(64/steps),std::ceil(samples)));
					}
				}
			if (subdivisions>1)
				for (size_t i=steps; i>0; --i)
				{
					const auto a = path[i-1], b = path[i];
					path[i*subdivisions] = b;
					for (size_t j=1; j<subdivisions; ++j)
					{
						const float t = float(j)/float(subdivisions);
						auto& ray = path[(i-1)*subdivisions+j];
						ray.Origin = glm::mix(a.Origin,b.Origin,t);
						ray.Direction = SafeUnit(glm::mix(a.Direction,b.Direction,t),a.Direction);
						ray.Limit = t<.5f ? a.Limit : (t>.5f ? b.Limit : std::min(a.Limit,b.Limit));
					}
				}
			const auto count = steps*subdivisions+1;
			for (const auto* capsule : capsules)
				for (size_t i=0; i<count; ++i) BlockBlade(path[i],*capsule);
			return schedule.Run([&] {
				return solver.CutSurfaceSamples(path.data(),count,radius,resume,displayed,occluders);
			});
		});
	}

	void ClothSystem::Reset(Scene& scene, entt::entity e)
	{
		if (ShowingRecording(scene)) return;
		if (auto* inst = Find(scene,e)) inst->ForceReset = true;
	}

	void ClothSystem::SetPaused(Scene& scene, entt::entity e, bool paused)
	{
		if (ShowingRecording(scene)) return;
		if (auto* inst = Find(scene,e)) { inst->Paused = paused; inst->StepOnce = false; }
	}

	bool ClothSystem::IsPaused(const Scene& scene, entt::entity e)
	{
		const auto* inst = Find(scene,e);
		return inst && inst->Paused;
	}

	void ClothSystem::SetWeightPreview(Scene& scene, entt::entity e, bool enabled)
	{
		if (auto* inst = Find(scene,e))
			inst->Frame.WeightPreview = enabled && !scene.IsActive();
	}

	void ClothSystem::SetWeightChannel(Scene& scene, entt::entity e, uint8_t channel)
	{
		if (auto* inst = Find(scene,e))
		{
			if (channel <= 4 && channel != inst->Frame.WeightChannel)
			{
				inst->Frame.WeightChannel = channel;
				inst->NeedsRefresh = true;
			}
		}
	}

	void ClothSystem::SingleStep(Scene& scene, entt::entity e)
	{
		if (ShowingRecording(scene)) return;
		if (auto* inst = Find(scene,e)) { inst->Paused = true; inst->StepOnce = true; }
	}

	void ClothSystem::Clear(Scene& scene)
	{
		if (auto* preview = scene.m_Registry.ctx().find<AssetPreviewTag>()) *preview = {};
		scene.m_Registry.ctx().erase<State>();
	}
}
