#include "World/Environment/PCGBiome.h"
#include "World/Gameplay/Framework/BehaviorTreeAsset.h"

#include "World/Math/Curve/CubicBezierCurve.h"
#include "World/Animation/AnimGraph.h"
#include "World/Animation/Sequencer.h"
#include "World/Animation/MotionMatching.h"
#include "World/Animation/PoseSpaceDeformer.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Physics/PhysicsMaterial.h"
#include "World/Renderer/ParticleAsset.h"
#include "World/Audio/SoundEvent.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Renderer/SpriteAnimation.h"
#include "World/Renderer/Tilemap.h"
#include "World/Math/Curve/CubicBezierCurve.h"
#include <fstream>
#include "ContentBrowserPanel_Internal.h"
#include "WUI/Panels/ClothAuthoring.h"

#include "WUI/UiDocumentSession.h"
#include "WUI/Common/ThemeAssetProtection.h"
#include "WUI/Common/UiCreationChoices.h"
#include "World/UI/UiThemePackages.h"
#include "World/Utils/Paths.h"
#include "WUI/Panels/UiDesignerPanel.h"

namespace World
{

using namespace ContentBrowserPanelDetail;

namespace
{
	namespace Creation = Editor::UiCreation;

	std::string NewAssetReadOnlyMessage()
	{
		return Wui::Tr("panel.theme.asset_read_only",
			"This theme asset is read-only. Copy it to a writable project folder to edit it.");
	}

	std::string CheckedRenameError(const std::filesystem::path& path, const std::string& name)
	{
		auto error = RenameErrorFor(path, name);
		if (error.empty() && Editor::IsProtectedThemeAsset(path.parent_path() /
			std::filesystem::u8path(RenameNameWithExtension(path, name))))
			return NewAssetReadOnlyMessage();
		return error;
	}

	std::string NewAssetMenuLabel(const AssetTypeDesc& desc)
	{
		return Wui::Tr(("asset.type." + desc.Id).c_str(), desc.Label.c_str());
	}
}


// The registry is shared with plugins and keeps copies of its descriptors.
// Each panel owns the closures that touch its model. A copied descriptor can
// never keep a panel alive or call its closures after it has been closed.
struct ContentBrowserPanel::AssetFactory
{
	using Owners = std::map<const ContentBrowserPanel*, std::weak_ptr<AssetCreators>>;
	std::string Type;
	std::shared_ptr<Owners> Browsers = std::make_shared<Owners>();

	bool Create(const ContentBrowserPanel* source, const std::filesystem::path& dir, std::string* error) const
	{
		const auto owner = Browsers->find(source);
		if (owner != Browsers->end())
			if (const auto actions = owner->second.lock())
				if (const auto action = actions->find(Type); action != actions->end())
					return action->second(dir, error);
		if (error) *error = "No live content browser for asset type " + Type;
		return false;
	}

	bool operator()(const std::filesystem::path& dir, std::string* error) const
	{
		// Legacy callers have no instance argument. Reject ambiguous writes.
		if (Browsers->size() == 1)
			return Create(Browsers->begin()->first, dir, error);
		if (error) *error = "Choose a content browser to create " + Type;
		return false;
	}
};

void ContentBrowserPanel::RegisterDefaultAssetTypes(){
		AssetTypeRegistry& registry = AssetTypeRegistry::Get();
		auto add = [this, &registry](const char* id, const char* label, const char* extension, int order,
			bool isFolder, std::function<bool(const std::filesystem::path&, std::string*)> create)
		{
			if (const auto* existing = registry.Find(id))
			{
				if (const auto* factory = existing->Create.target<AssetFactory>())
				{
					m_AssetCreators->emplace(id, std::move(create));
					factory->Browsers->emplace(this, m_AssetCreators);
				}
				return; // Never replace another provider's registration.
			}
			m_AssetCreators->emplace(id, std::move(create));
			AssetFactory factory { id };
			factory.Browsers->emplace(this, m_AssetCreators);
			AssetTypeDesc desc;
			desc.Id = id;
			desc.Label = label;
			desc.Extension = extension;
			desc.SortOrder = order;
			desc.IsFolder = isFolder;
			desc.Create = std::move(factory);
			registry.Register(std::move(desc));
		};

		add("folder", "Folder", "", 0, true,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				if (!m_Ctx)
				{
					if (error) *error = "content browser has no active UI context";
					return false;
				}
				if (CreateFolderIn(*m_Ctx, dir).empty())
				{
					if (error) *error = "could not create a folder under " + dir.string();
					return false;
				}
				return true;
			});
		add("vfx", "Particle VFX", ".wvfx", 27, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				ParticleAsset asset;
				asset.Name = "NewVFX";
				asset.Seed = 1337;
				ParticleEmitterLayer layer;
				layer.Name = "CoreEmitter";
				layer.MaxParticles = 500;
				layer.Lifetime = 2.0f;
				layer.EmissionRate = 60.0f;
				layer.Speed = 4.0f;
				layer.Material.BlendMode = ParticleBlendMode::Additive;
				layer.Collision.Mode = ParticleCollisionMode::Plane;
				layer.Collision.Restitution = 0.5f;
				asset.Emitters.push_back(layer);

				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_particle", ".wvfx");
				if (!ParticleAssetSerializer::Serialize(asset, target.string()))
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-vfx");
				return true;
			});
		add("cloth", "Cloth", ".wcloth", 28, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const auto target = MakeUniqueAssetPath(dir, "new_cloth", ".wcloth");
				if (!ClothAuthoring::CreateAsset(m_Host, target, error)) return false;
				SelectCreated(target, "new-cloth");
				return true;
			});
		add("physics_material", "Physics Material", ".wphysmat", 28, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				PhysicsMaterial mat;
				mat.Friction = 0.5f;
				mat.Restitution = 0.0f;
				mat.FrictionCombine = PhysMatCombineMode::Average;
				mat.RestitutionCombine = PhysMatCombineMode::Average;

				const std::filesystem::path target = MakeUniqueAssetPath(dir, "physics_material", ".wphysmat");
				if (!mat.SaveToFile(target.string()))
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-physics-material");
				return true;
			});
		add("pcggraph", "PCG Graph", ".wpcggraph", 35, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_pcg_rules", ".wpcggraph");
				PCGGraphAsset asset;
				asset.Name = target.stem().string();
				asset.RuleGraph = PCGRuleGraphDesc::CreateBlank();
				if (!asset.SaveToFile(target.string(), error))
				{
					if (error && error->empty()) *error = "could not write " + target.string();
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-pcggraph");
				std::error_code ec;
				std::string rel = std::filesystem::relative(target, Paths::ProjectDir(), ec).generic_string();
				m_Host.OpenPcgEditor(rel.empty() ? target.string() : rel);
				return true;
			});

		add("curve", "Curve", ".wcurve", 29, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "curve", ".wcurve");
				CubicBezierCurve curve = CubicBezierCurve::EaseInOut();
				if (!curve.SaveToFile(target.string()))
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-curve");
				return true;
			});
		add("animgraph", "Animation Graph", ".wanimgraph", 30, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "animation_graph", ".wanimgraph");

				AnimGraph graph;
				graph.SetGraphName(target.stem().string());
				graph.SetModelHint("engine/models/characters/mannequin.wmodel");
				graph.SetParameterDefinition(AnimGraph::AnimParameterDefinition {
					"Speed", AnimGraph::AnimParameterType::Float, 0.0f, 0.0f, 10.0f, "m/s" });
				graph.SetParameterDefinition(AnimGraph::AnimParameterDefinition {
					"Direction", AnimGraph::AnimParameterType::Float, 0.0f, -180.0f, 180.0f, "deg" });
				graph.SetParameterDefinition(AnimGraph::AnimParameterDefinition {
					"IsFalling", AnimGraph::AnimParameterType::Bool, 0.0f, 0.0f, 1.0f, "" });
				graph.SetParameterDefinition(AnimGraph::AnimParameterDefinition {
					"AimWeight", AnimGraph::AnimParameterType::Float, 0.0f, 0.0f, 1.0f, "" });

				AnimState idle;
				idle.Name = "Idle";
				idle.Kind = AnimStateKind::SingleClip;
				idle.ClipName = "Idle";
				idle.Loop = true;
				{
					AnimTransition toLocomotion;
					toLocomotion.TargetState = "Locomotion";
					toLocomotion.Duration = 0.20f;
					toLocomotion.ConditionExpression = "Speed > 0.10";
					idle.Transitions.push_back(toLocomotion);
				}
				graph.AddState(idle);

				AnimState locomotion;
				locomotion.Name = "Locomotion";
				locomotion.Kind = AnimStateKind::BlendSpace2D;
				locomotion.ParameterX = "Speed";
				locomotion.ParameterY = "Direction";
				locomotion.Blend2D.AddSample({ 0.0f, 0.0f }, "Idle");
				locomotion.Blend2D.AddSample({ 1.6f, 0.0f }, "Walk");
				locomotion.Blend2D.AddSample({ 4.5f, 0.0f }, "Run");
				locomotion.Blend2D.AddSample({ 1.6f, 90.0f }, "StrafeRight");
				locomotion.Blend2D.AddSample({ 1.6f, -90.0f }, "StrafeLeft");
				{
					AnimTransition toIdle;
					toIdle.TargetState = "Idle";
					toIdle.Duration = 0.18f;
					toIdle.ConditionExpression = "Speed < 0.10 && IsFalling < 0.50";
					locomotion.Transitions.push_back(toIdle);
				}
				graph.AddState(locomotion);
				graph.SetInitialState("Idle");

				std::string saveError;
				if (!graph.SaveToFile(target.string(), &saveError))
				{
					if (error)
						*error = "could not write " + target.string()
							+ (saveError.empty() ? std::string() : (": " + saveError));
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-animgraph");
				return true;
			});
		add("animation_clip", "Animation Clip", ".wclip", 31, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_clip", ".wclip");
				Asset::WAnimationClipData clip;
				clip.Name = target.stem().string();
				clip.Duration = 1.0f;
				clip.SkeletonPath = "engine/models/characters/mannequin.wskeleton";

				Asset::WSkeletonData skel;
				if (Asset::WSkeletonIO::ReadFile(clip.SkeletonPath, skel))
				{
					clip.Channels.reserve(skel.Bones.size());
					for (const auto& bone : skel.Bones)
					{
						Asset::AnimationChannel ch;
						ch.BoneName = bone.Name;
						ch.BoneNameStr = bone.NameStr;
						ch.PositionKeys.push_back({ 0.0f, bone.BindPoseLocal.Translation });
						ch.RotationKeys.push_back({ 0.0f, bone.BindPoseLocal.Rotation });
						ch.ScaleKeys.push_back({ 0.0f, bone.BindPoseLocal.Scale });
						clip.Channels.push_back(std::move(ch));
					}
				}

				std::string saveErr;
				if (!Asset::WAnimationClipIO::WriteFile(target.string(), clip, &saveErr))
				{
					if (error) *error = "could not write " + target.string() + ": " + saveErr;
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-clip");
				m_Host.OpenModelPreview(target.string());
				return true;
			});
		add("pose_space_deformer", "Pose Space Deformer", ".wpsd", 32, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_pose_deformer", ".wpsd");
				PoseSpaceDeformerData psd;
				psd.Identity = GenerateAssetId();
				psd.Name = target.stem().string();
				psd.SkeletonPath = "engine/models/characters/mannequin.wskeleton";
				psd.Kernel = RbfKernelKind::Gaussian;
				psd.SigmaDeg = 35.0f;
				psd.Regularization = 1e-4f;
				psd.DriverBones = { "UpperArm.L", "UpperArm.R" };
				psd.TargetMorphNames = { "Deltoid_Corrective_L", "Deltoid_Corrective_R" };
				psd.TargetMorphSlots = { 3, 4 };

				const glm::quat qIdentity(1.0f, 0.0f, 0.0f, 0.0f);
				const glm::quat qRaiseL = glm::angleAxis(glm::radians(80.0f), glm::vec3(0.0f, 0.0f, 1.0f));
				const glm::quat qRaiseR = glm::angleAxis(glm::radians(-80.0f), glm::vec3(0.0f, 0.0f, 1.0f));

				PsdPoseSample restSample;
				restSample.Name = "RestPose";
				restSample.DriverLocalRotations = { qIdentity, qIdentity };
				restSample.MorphWeights = { 0.0f, 0.0f };
				psd.Samples.push_back(std::move(restSample));

				PsdPoseSample leftRaise;
				leftRaise.Name = "UpperArmL_Raise80";
				leftRaise.DriverLocalRotations = { qRaiseL, qIdentity };
				leftRaise.MorphWeights = { 1.0f, 0.0f };
				psd.Samples.push_back(std::move(leftRaise));

				PsdPoseSample rightRaise;
				rightRaise.Name = "UpperArmR_Raise80";
				rightRaise.DriverLocalRotations = { qIdentity, qRaiseR };
				rightRaise.MorphWeights = { 0.0f, 1.0f };
				psd.Samples.push_back(std::move(rightRaise));

				std::string saveErr;
				if (!PoseSpaceDeformerIO::WriteFile(target.string(), psd, &saveErr))
				{
					if (error)
						*error = "could not write " + target.string() + (saveErr.empty() ? std::string() : (": " + saveErr));
					return false;
				}
				PoseSpaceDeformerData roundTrip;
				if (!PoseSpaceDeformerIO::ReadFile(target.string(), roundTrip, &saveErr) || !roundTrip.Identity.IsValid())
				{
					if (error)
						*error = "round-trip verification failed for " + target.string() + (saveErr.empty() ? std::string() : (": " + saveErr));
					return false;
				}
				Editor::AssetCatalog::InvalidateAll();
				NotifyAssetWritten(target);
				SelectCreated(target, "new-pose-space-deformer");
				return true;
			});
				add("sequence", "Level Sequence", ".wseq", 33, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_sequence", ".wseq");
				SequenceAssetData data;
				data.Identity = GenerateAssetId();
				data.Name = target.stem().string();
				data.Duration = 5.0f;
				data.FrameRate = 30.0f;
				data.Loop = true;

				std::string saveErr;
				if (!SequenceIO::WriteFile(target.string(), data, &saveErr))
				{
					if (error) *error = "could not write " + target.string() + ": " + saveErr;
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-sequence");
				return true;
			});
		add("motion_matching", "Motion Matching DB", ".wmm", 34, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "motion_matching_db", ".wmm");
				MotionMatchingAssetData data;
				data.Identity = GenerateAssetId();
				data.Name = target.stem().string();
				data.SkeletonPath = "engine/models/characters/mannequin.wskeleton";
				data.SampleRate = 30.0f;
				data.ClipPaths = {
					"engine/animation/mannequin_idle.wclip",
					"engine/animation/mannequin_walk.wclip",
					"engine/animation/mannequin_run.wclip",
					"engine/animation/mannequin_strafeleft.wclip",
					"engine/animation/mannequin_straferight.wclip"
				};
				std::string saveErr;
				if (!MotionMatchingIO::WriteFile(target.string(), data, &saveErr))
				{
					if (error) *error = "could not write " + target.string() + ": " + saveErr;
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-motion-matching");
				return true;
			});
		add("skeleton", "Skeleton", ".wskeleton", 32, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_skeleton", ".wskeleton");
				Asset::WSkeletonData skel;
				if (!Asset::WSkeletonIO::ReadFile("engine/models/characters/mannequin.wskeleton", skel))
				{
					Asset::SkeletonBone rootBone;
					rootBone.Name = StringPool::Get().InternName("Root");
					rootBone.NameStr = "Root";
					rootBone.ParentIndex = -1;
					rootBone.BindPoseLocal.Translation = glm::vec3(0.0f);
					rootBone.BindPoseLocal.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
					rootBone.BindPoseLocal.Scale = glm::vec3(1.0f);
					skel.Bones.push_back(rootBone);
				}

				std::string saveErr;
				if (!Asset::WSkeletonIO::WriteFile(target.string(), skel, &saveErr))
				{
					if (error) *error = "could not write " + target.string() + ": " + saveErr;
					return false;
				}
				NotifyAssetWritten(target);
				SelectCreated(target, "new-skeleton");
				m_Host.OpenModelPreview(target.string());
				return true;
			});
		add("material", "Material", ".wmat", 10, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				(void)error;
				m_NewMaterialPendingDir = dir;
				m_NewMaterialPendingOpen = true;
				m_NewMaterialPendingFromSelection = false;
				return true;
			});
		add("shader", "Material Shader", ".slang", 15, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				(void)error;
				m_NewShaderPendingDir = dir;
				m_NewShaderPendingOpen = true;
				return true;
			});
		auto layout = [this, &add](const char* id, const char* label, const char* extension, int order, bool menu)
		{
			add(id, label, extension, order, false,
				[this, extension, menu](const std::filesystem::path& dir, std::string* error)
				{
					const auto target = MakeUniqueAssetPath(dir, menu ? "menu" : "hud", extension);
					if (!UiDocumentSession::Create(target, UiDocumentSession::Starter(menu), error))
					{
						const auto draft = UiDocumentSession::Find(target);
						if (draft && draft->LastSaveState() == UiDocumentSession::SaveState::AwaitingVerification)
							m_Host.OpenAsset(target.generic_u8string());
						return false;
					}
					NotifyAssetWritten(target);
					SelectCreated(target, "new-ui-document");
					return true;
				});
		};
		for (const auto& choice : Creation::Layouts)
		{
			const auto label = std::string(choice.Menu ? "Menu (" : "HUD (") + choice.Extension() + ")";
			layout(choice.Type, label.c_str(), choice.Extension(), 25 + choice.Menu + 2 * choice.Luau, choice.Menu);
		}
		add("ui_theme", "Game theme", ".wuitheme", 29, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const auto target = MakeUniqueAssetPath(dir, "GameTheme", ".wuitheme");
				if (!UiDesignerPanel::CreateThemeAsset("ui/soft", target, error)) return false;
				NotifyAssetWritten(target);
				SelectCreated(target, "new-ui-theme");
				return true;
			});
		for (const auto& name : Creation::BuiltinPackages())
		{
			add(("ui_package_" + name).c_str(), name.c_str(), ".wuipackage", 29, false,
				[this, name](const std::filesystem::path&, std::string* error)
				{
					std::string logical, diagnostic;
					if (!UI::InstallUiThemePackage(Creation::Manifest(name), World::Paths::AssetRoot(), logical, diagnostic))
					{
						if (error) *error = diagnostic;
						return false;
					}
					NotifyAssetWritten(World::Paths::AssetRoot() / std::filesystem::u8path(logical));
					SelectAsset(logical, "add-ui-theme-package");
					return true;
				});
		}
		add("script", "Lua Script…", ".luau", 30, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				(void)dir;
				(void)error;
				m_PendingLuaWizard = true;
				return true;
			});
		add("sound_event", "Sound Event", ".wsound", 32, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				Audio::SoundEvent evt("New_SoundEvent", Audio::kBusSfx);
				std::string yaml = evt.SerializeYaml();
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "sound_event", ".wsound");
				std::ofstream out(target);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << yaml;
				NotifyAssetWritten(target);
				SelectCreated(target, "new-sound-event");
				return true;
			});

		add("behaviortree", "Behavior Tree", ".wbt", 35, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_behavior_tree", ".wbt");
				std::ofstream out(target, std::ios::binary | std::ios::trunc);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << "FormatVersion: 1\n";
				out << "Name: " << target.stem().string() << "\n";
				out << "Blackboard: []\n";
				out << "Nodes: []\n";
				out.close();

				NotifyAssetWritten(target);
				SelectCreated(target, "new-behaviortree");
				return true;
			});
		add("blackboard", "Blackboard", ".wbb", 36, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_blackboard", ".wbb");
				Gameplay::BlackboardAsset asset;
				asset.AddKey({ "TargetPos", Gameplay::BlackboardKeyType::Vector3, glm::vec3(0.0f) });
				asset.AddKey({ "CoverPos", Gameplay::BlackboardKeyType::Vector3, glm::vec3(0.0f) });
				asset.AddKey({ "HasThreat", Gameplay::BlackboardKeyType::Bool, false });
				asset.AddKey({ "Value", Gameplay::BlackboardKeyType::Float, 0.0f });
				asset.AddKey({ "Tag", Gameplay::BlackboardKeyType::Int32, int32_t(0) });
				if (!asset.SaveToFile(target.string(), error))
				{
					return false;
				}

				NotifyAssetWritten(target);
				SelectCreated(target, "new-blackboard");
				return true;
			});
		add("eqsquery", "EQS Query", ".weqs", 37, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_eqs_query", ".weqs");
				EQS::EQSAsset asset;
				asset.Name = target.stem().string();
				asset.GeneratorDesc.Type = "ProjectedGrid";
				asset.GeneratorDesc.Radius = 20.0f;
				asset.GeneratorDesc.Spacing = 2.0f;

				EQS::EQSTestDesc tOverlap;
				tOverlap.Name = "Overlap Filter";
				tOverlap.TestType = "Overlap";
				tOverlap.Purpose = EQS::TestPurpose::FilterOnly;
				asset.Tests.push_back(tOverlap);

				EQS::EQSTestDesc tTrace;
				tTrace.Name = "Trace LOS";
				tTrace.TestType = "Trace";
				tTrace.Purpose = EQS::TestPurpose::FilterAndScore;
				tTrace.Curve = EQS::ScoringCurve::Linear;
				tTrace.Weight = 1.8f;
				asset.Tests.push_back(tTrace);

				EQS::EQSTestDesc tWall;
				tWall.Name = "Wall Proximity";
				tWall.TestType = "WallProximity";
				tWall.Purpose = EQS::TestPurpose::ScoreOnly;
				tWall.Curve = EQS::ScoringCurve::ClampedGaussian;
				tWall.Weight = 1.2f;
				tWall.IdealValue = 0.85f;
				asset.Tests.push_back(tWall);

				EQS::EQSTestDesc tDist;
				tDist.Name = "Distance";
				tDist.TestType = "Distance";
				tDist.ContextType = "Querier";
				tDist.Purpose = EQS::TestPurpose::ScoreOnly;
				tDist.Curve = EQS::ScoringCurve::Inverse;
				tDist.Weight = 0.7f;
				asset.Tests.push_back(tDist);

				if (!asset.SaveToFile(target.string(), error))
				{
					return false;
				}

				NotifyAssetWritten(target);
				SelectCreated(target, "new-eqsquery");
				return true;
			});
		add("audio_shader", "Audio Shader", ".washader", 35, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_shader", ".washader");
				std::ofstream out(target);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << "// WorldEngine Audio Shader: " << target.stem().string() << "\n"
					<< "param float Frequency = 440.0 [20.0, 2000.0], \" (Hz)\";\n"
					<< "param float Decay = 2.5 [0.1, 10.0], \"\";\n"
					<< "param float Overdrive = 1.5 [1.0, 8.0], \"\";\n\n"
					<< "float osc = poly_saw(Frequency, t);\n"
					<< "float shaped = wavefold(osc * Overdrive, 0.85);\n"
					<< "float env = exp(-Decay * t);\n"
					<< "float sig = filter_lp(shaped * env, clamp(Frequency * 3.0, 100.0, 16000.0), 1.5);\n"
					<< "out = stereo(sig, sig);\n";
				NotifyAssetWritten(target);
				SelectCreated(target, "new-audio-shader");
				return true;
			});

		add("sound_synth", "Sound Synth Patch", ".wsynth", 34, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_synth", ".wsynth");
				std::ofstream out(target);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << "uuid: \"" << target.stem().string() << "\"\n"
					<< "version: 1\n"
					<< "name: \"" << target.stem().string() << "\"\n"
					<< "material: Stone\n"
					<< "excitation: ImpulseStrike\n"
					<< "durationSeconds: 1.5\n"
					<< "mass: 0.5\n"
					<< "hardness: 0.6\n"
					<< "roughness: 0.4\n"
					<< "damping: 0.5\n"
					<< "velocity: 0.7\n"
					<< "cavityResonance: 0.3\n"
					<< "pitchShiftSemi: 0.0\n"
					<< "formantScale: 1.0\n"
					<< "breathRoughness: 0.15\n"
					<< "rateScale: 1.0\n";
				NotifyAssetWritten(target);
				SelectCreated(target, "new-sound-synth");
				return true;
			});

		add("sprite_atlas", "2D Sprite Atlas", ".watlas", 38, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				TextureAtlas atlas("assets/textures/Icon.wtex", 256, 256);
				atlas.AddSubTexture(SubTexture2D("sprite_0", { 0.0f, 0.0f, 64.0f, 64.0f }, 256, 256, { 0.5f, 0.5f }));
				atlas.AddSubTexture(SubTexture2D("sprite_1", { 64.0f, 0.0f, 64.0f, 64.0f }, 256, 256, { 0.5f, 0.5f }));
				std::string yaml = atlas.SerializeYaml();
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_atlas", ".watlas");
				std::ofstream out(target);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << yaml;
				out.close();
				NotifyAssetWritten(target);
				SelectCreated(target, "new-sprite-atlas");
				std::error_code ec;
				const std::filesystem::path rel = std::filesystem::relative(target, m_Model.Root, ec);
				m_Host.OpenAtlasEditor(ec ? target.generic_string() : rel.generic_string());
				return true;
			});

		add("sprite_animation", "2D Sprite Animation", ".wanim", 40, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				SpriteAnimation anim("new_animation", 12.0f, AnimationLoopMode::Loop);
				anim.SetAtlasPath("assets/textures/characters/hero_atlas.watlas");
				anim.AddFrame(SpriteAnimationFrame("hero_idle", 0.0833f));
				anim.AddFrame(SpriteAnimationFrame("hero_walk", 0.0833f));
				std::string yaml = anim.SerializeYaml();
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_animation", ".wanim");
				std::ofstream out(target);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << yaml;
				out.close();
				NotifyAssetWritten(target);
				SelectCreated(target, "new-sprite-animation");
				std::error_code ec;
				const std::filesystem::path rel = std::filesystem::relative(target, m_Model.Root, ec);
				m_Host.OpenAnimationEditor(ec ? target.generic_string() : rel.generic_string());
				return true;
			});

		add("tilemap", "2D Tilemap", ".wtilemap", 42, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				Tilemap tm("new_tilemap", 12, 8, "assets/textures/characters/dungeon_atlas.watlas");
				tm.FillRect(0, 0, 11, 7, 1, false);
				tm.FillRect(0, 0, 11, 0, 2, true);
				tm.FillRect(0, 7, 11, 7, 2, true);
				tm.FillRect(0, 0, 0, 7, 2, true);
				tm.FillRect(11, 0, 11, 7, 2, true);
				std::string yaml = tm.SerializeYaml();
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_tilemap", ".wtilemap");
				std::ofstream out(target);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << yaml;
				out.close();
				NotifyAssetWritten(target);
				SelectCreated(target, "new-tilemap");
				std::error_code ec;
				const std::filesystem::path rel = std::filesystem::relative(target, m_Model.Root, ec);
				m_Host.OpenTilemapEditor(ec ? target.generic_string() : rel.generic_string());
				return true;
			});

		add("ruletile", "2D Rule Tile", ".wruletile", 43, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				RuleTile rt = RuleTile::CreateStandard47Template("new_ruletile", "assets/textures/characters/dungeon_atlas.watlas", 1);
				std::string yaml = rt.SerializeYaml();
				const std::filesystem::path target = MakeUniqueAssetPath(dir, "new_ruletile", ".wruletile");
				std::ofstream out(target);
				if (!out.is_open())
				{
					if (error) *error = "could not write " + target.string();
					return false;
				}
				out << yaml;
				out.close();
				NotifyAssetWritten(target);
				SelectCreated(target, "new-ruletile");
				std::error_code ec;
				const std::filesystem::path rel = std::filesystem::relative(target, m_Model.Root, ec);
				m_Host.OpenRuleTileEditor(ec ? target.generic_string() : rel.generic_string());
				return true;
			});

	}


void ContentBrowserPanel::UnregisterDefaultAssetTypes(){
		AssetTypeRegistry& registry = AssetTypeRegistry::Get();
		for (const auto& entry : *m_AssetCreators)
		{
			const auto* desc = registry.Find(entry.first);
			const auto* factory = desc ? desc->Create.target<AssetFactory>() : nullptr;
			if (factory && factory->Browsers->erase(this) && factory->Browsers->empty())
				registry.Unregister(entry.first);
		}
		m_AssetCreators.reset();
	}


bool ContentBrowserPanel::CreateAssetFromRegistry(const std::string& typeId, std::string* error){
		// Shortcuts and deferred menu commands also enter here. Check the
		// live folder before dispatching any writer or launching a wizard.
		if (Editor::IsProtectedThemeAsset(m_Model.Current))
		{
			if (error) *error = NewAssetReadOnlyMessage();
			return false;
		}
		const AssetTypeDesc* desc = AssetTypeRegistry::Get().Find(typeId);
		if (!desc || !desc->Create)
		{
			if (error) *error = "asset type is not registered: " + typeId;
			return false;
		}
		std::error_code dirError;
		if (!std::filesystem::is_directory(m_Model.Current, dirError))
		{
			if (error) *error = "target folder does not exist: " + m_Model.Current.string();
			return false;
		}
		std::string localError;
		const auto* factory = desc->Create.target<AssetFactory>();
		const bool created = factory ? factory->Create(this, m_Model.Current, &localError)
			: desc->Create(m_Model.Current, &localError);
		if (!created)
		{
			if (error) *error = localError.empty() ? ("could not create " + typeId) : localError;
			return false;
		}
		return true;
	}


void ContentBrowserPanel::SelectCreated(const std::filesystem::path& path, const char* op){
		m_Model.Selected.clear();
		m_Model.Selected.insert(path);
		m_Model.LastSelected = path;
		InvalidateContents();
		SaveState();
		if (m_Ctx && op)
			m_Ctx->RecordOp("browser", op, path.filename().string(), "");
	}


bool ContentBrowserPanel::SelectAsset(const std::string& logicalPath, const char* op){
		std::string normalized = logicalPath;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		if (normalized.empty())
			return false;

		std::error_code ec;
		std::filesystem::path targetAbsolute;
		BrowserRootScope targetScope = BrowserRootScope::Content;

		if (normalized.rfind("engine/", 0) == 0)
		{
			std::string stripped = normalized.substr(7);
			std::filesystem::path cand = EngineContentRoot() / std::filesystem::path(stripped);
			if (std::filesystem::exists(cand, ec))
			{
				targetAbsolute = cand;
				targetScope = BrowserRootScope::EngineContent;
			}
		}

		if (targetAbsolute.empty())
		{
			std::filesystem::path cand = World::Paths::AssetRoot() / std::filesystem::path(normalized);
			if (std::filesystem::exists(cand, ec))
			{
				targetAbsolute = cand;
				targetScope = BrowserRootScope::Content;
			}
		}

		if (targetAbsolute.empty() && EngineContentAvailable())
		{
			std::filesystem::path cand = EngineContentRoot() / std::filesystem::path(normalized);
			if (std::filesystem::exists(cand, ec))
			{
				targetAbsolute = cand;
				targetScope = BrowserRootScope::EngineContent;
			}
		}

		if (targetAbsolute.empty())
		{
			std::filesystem::path absPath(normalized);
			if (std::filesystem::exists(absPath, ec))
			{
				targetAbsolute = absPath;
				if (EngineContentAvailable() && targetAbsolute.generic_string().find(EngineContentRoot().generic_string()) != std::string::npos)
				{
					targetScope = BrowserRootScope::EngineContent;
				}
				else
				{
					targetScope = BrowserRootScope::Content;
				}
			}
		}

		if (targetAbsolute.empty())
			return false;

		if (m_Model.Scope != targetScope)
		{
			SwitchRoot(targetScope);
		}

		if (targetAbsolute.parent_path() != m_Model.Current)
		{
			Navigate(targetAbsolute.parent_path());
		}
		EnsureItemPassesFilters(targetAbsolute);
		SelectCreated(targetAbsolute, op);
		return true;
	}


bool ContentBrowserPanel::CreateMaterialAsset(const std::filesystem::path& dir, std::string* error, std::filesystem::path* outPath){
		const std::filesystem::path target = MakeUniqueAssetPath(dir, "material", ".wmat");
		MaterialDesc desc;
		desc.Name = target.stem().string();
		std::string localError;
		if (!MaterialIO::WriteFileText(target.generic_string(), MaterialIO::Serialize(desc, GenerateAssetId()), &localError))
		{
			WLD_CORE_ERROR("Could not create material: {0}", localError);
			if (error) *error = localError;
			return false;
		}
		NotifyAssetWritten(target);
		SelectCreated(target, "new-material");
		if (outPath) *outPath = target;
		return true;
	}


bool ContentBrowserPanel::ConsumePendingLuaWizardRequest(){
		if (!m_PendingLuaWizard)
			return false;
		m_PendingLuaWizard = false;
		return true;
	}


bool ContentBrowserPanel::RenderNewAssetRow(Wui::WuiContext& ctx, Wui::WuiId rowId, const Wui::WuiRect& row, const Wui::WuiTheme& theme){
		const std::string label = Wui::Tr("panel.content_browser.menu.new", "New") + "  ▶";
		const bool forward = ctx.Focus() == rowId && ctx.WasKeyPressed(KeyCodes::Right);
		const bool click = Wui::MenuCommand(ctx, rowId, row, label, theme, "add") || forward;
		if (m_WaitForMenuMotion && m_ClosedMenuAt != ctx.Input().MousePos) m_WaitForMenuMotion = false;
		const int owner = rowId == ControlId("browser.blank.new") ? 2 : 1;
		if (click)
		{
			SetNewMenuOwner(!forward && m_NewMenuOwner == owner && m_NewRootPinned ? 0 : owner);
			m_NewRootPinned = m_NewMenuOwner == owner;
			m_WaitForMenuMotion = !m_NewRootPinned;
			m_ClosedMenuAt = ctx.Input().MousePos;
		}
		else if (!CompactNewMenu(ctx) && !m_WaitForMenuMotion && m_NewMenuOwner != owner && ctx.IsHovered(row))
			SetNewMenuOwner(owner);
		return click;
	}


	struct NewAssetCategory
	{
		std::string Id;
		std::string Label;
		std::vector<std::string> TypeIds;
	};

	static const std::vector<NewAssetCategory> s_NewAssetCategories = {
		{ "material", "Material & Shader", { "material", "shader" } },
		{ "vfx", "Visual Effects", { "vfx" } },
		{ "2d", "2D Sprites & Tiles", { "sprite_atlas", "sprite_animation", "tilemap", "ruletile" } },
		{ "audio", "Audio System", { "sound_event", "audio_shader", "sound_synth" } },
		{ "physics", "Physics & Math", { "physics_material", "cloth", "curve" } },
		{ "animation", "3D Animation & Skeleton", { "animgraph", "animation_clip", "skeleton", "pose_space_deformer", "sequence", "motion_matching" } },
		{ "pcg", "PCG & Procedural", { "pcggraph" } },
		{ "ai", "AI & Behavior Tree", { "behaviortree", "blackboard", "eqsquery" } },
		{ "script", "Scripts & Logic", { "script" } },
		{ "ui", "User Interface", { "ui", "ui_menu", "ui_luau", "ui_luau_menu", "ui_theme" } }
	};

	void ContentBrowserPanel::QueueAssetCreation(Wui::WuiContext& ctx, std::string typeId)
	{
		const auto directory = m_Model.Current;
		const auto scope = m_Model.Scope;
		SetNewMenuOwner(0);
		ctx.CloseAllPopups();
		const auto ticket = ++m_NewInvocation;
		QueueCommand(ctx, [this, ticket, typeId = std::move(typeId), directory, scope] {
			// A single open popup permits one invocation, even if the input
			// queue contains another pair of edges at the now-dismissed row.
			if (ticket != m_NewInvocation) return;
			++m_NewInvocation;
			if (directory != m_Model.Current || scope != m_Model.Scope)
			{
				NotifyAssetFailure(Wui::Tr("panel.content_browser.new.moved", "The target folder changed. Open New again."));
				return;
			}
			std::string error;
			if (!CreateAssetFromRegistry(typeId, &error)) NotifyAssetFailure(error);
		});
	}

	void ContentBrowserPanel::SetNewMenuOwner(int owner)
	{
		m_NewMenuOwner = owner;
		m_NewRootPinned = m_NewCategoryPinned = m_WaitForMenuMotion = false;
		m_ActiveNewAssetCategory.clear();
		m_NewAssetScrollY = 0.0f;
		m_NewAssetScrolledCategory.clear();
		m_NewAssetSubmenuScrollY = 0.0f;
		m_NewAssetSubmenuRect = {};
		m_NewAssetSwitchAfter = {};
	}

	bool ContentBrowserPanel::CompactNewMenu(const Wui::WuiContext& ctx)
	{
		// Keep room for the wider toolbar root, two readable columns and the window insets.
		return ctx.ViewportSize().x < 236.0f + 192.0f + 256.0f + 8.0f;
	}

	void ContentBrowserPanel::RenderNewAssetMenu(Wui::WuiContext& ctx, Wui::WuiId popup, int owner,
		bool canCreate, const char* idPrefix, glm::vec2& origin, const Wui::WuiRect& parent, const Wui::WuiTheme& theme)
	{
		const bool compact = CompactNewMenu(ctx);
		bool overChild = false;
		// In a narrow window each page replaces its parent on the following frame.
		// Never pass the same release through to a newly opened page.
		if (m_NewMenuOwner == owner && canCreate && (!compact || parent.W == 0.0f))
		{
			const glm::vec2 size = ctx.ViewportSize();
			ctx.PushOverlay();
			overChild = RenderNewAssetItems(ctx, idPrefix, origin, parent, { 0, 0, size.x, size.y }, theme);
			ctx.PopOverlay();
		}

		// Empty space between the staggered columns is outside the menu.
		if (!overChild)
			ctx.ClosePopupsOnOutsideClick({ popup }, parent);
		const Wui::WuiId rootId = ControlId(owner == 1 ? "browser.toolbar.menu.0" : "browser.blank.new");
		if (ctx.WasKeyPressed(KeyCodes::Escape) ||
			(m_NewMenuOwner == owner && ctx.WasKeyPressed(KeyCodes::Left)))
		{
			if (m_NewMenuOwner == owner && !m_ActiveNewAssetCategory.empty())
			{
				ctx.SetFocus(ControlId(std::string(idPrefix) + "cat." + m_ActiveNewAssetCategory));
				m_ActiveNewAssetCategory.clear();
				m_NewAssetScrolledCategory.clear();
				m_NewAssetSubmenuRect = {};
				m_NewCategoryPinned = false;
				m_ClosedMenuAt = ctx.Input().MousePos;
				m_WaitForMenuMotion = true;
			}
			else if (m_NewMenuOwner == owner)
			{
				SetNewMenuOwner(0);
				ctx.SetFocus(rootId);
				m_ClosedMenuAt = ctx.Input().MousePos;
				m_WaitForMenuMotion = true;
			}
			else
				ctx.ClosePopup(popup);
		}
		else if (m_NewMenuOwner == owner && m_NewRootPinned && ctx.Focus() == rootId)
			ctx.SetFocus(ControlId(std::string(idPrefix) + "folder"));
		if (m_NewMenuOwner == owner && (!canCreate || !ctx.IsPopupOpen(popup)))
			SetNewMenuOwner(0);
	}

	static bool NewAssetBackRow(Wui::WuiContext& ctx, Wui::WuiId id,
		const Wui::WuiRect& panel, const Wui::WuiTheme& theme)
	{
		const Wui::WuiRect row { panel.X + 4.0f, panel.Y + 4.0f, panel.W - 8.0f, 22.0f };
		return Wui::MenuItem(ctx, id, row,
			"◀  " + Wui::Tr("panel.content_browser.menu.back", "Back"), true, theme);
	}

	Wui::WuiRect ContentBrowserPanel::RenderNewAssetSubmenu(Wui::WuiContext& ctx, const char* idPrefix,
		const Wui::WuiRect& parentRow, const std::vector<std::string>& typeIds,
		float subX, float subW, const Wui::WuiRect& clampArea, const Wui::WuiTheme& theme)
	{
		AssetTypeRegistry& registry = AssetTypeRegistry::Get();
		std::vector<const AssetTypeDesc*> items;
		for (const auto& tid : typeIds)
		{
			if (const auto* desc = registry.Find(tid))
			{
				items.push_back(desc);
			}
		}

		if (items.empty()) return {};

		const std::string prefix(idPrefix);
		std::vector<Wui::WuiId> ids;
		std::vector<Creation::Choice> choices;
		std::vector<float> offsets { 0 };
		const bool ui = m_ActiveNewAssetCategory == "ui";
		const bool writable = !m_Host.IsReadOnlyMode();
		const float hintWidth = std::max(1.0f, subW - 24);
		std::string example = ui ? Wui::Tr("panel.ui_designer.new.project_pack.tip",
			"Double-click a project .wuipackage in the Content Browser to inspect and install it.") : std::string();
		float hintHeight = Wui::MeasureWrappedTextHeight(example, hintWidth, theme.FontSizeSmall, 4);
		for (const auto* desc : items)
		{
			ids.push_back(ControlId(prefix + "sub." + desc->Id));
			choices.push_back(Creation::Describe(desc->Id, desc->Label));
			if (!writable && !choices.back().Title.empty())
				choices.back().Example = Wui::Tr("panel.ui_designer.new.read_only", "Stop Play or Simulate to create or install assets.");
			if (!choices.back().Example.empty())
				hintHeight = std::max(hintHeight,
					Wui::MeasureWrappedTextHeight(choices.back().Example, hintWidth, theme.FontSizeSmall, 4));
		}

		const float backH = CompactNewMenu(ctx) ? 24.0f : 0.0f;
		const float available = std::max(1.0f, clampArea.H - 16 - backH);
		const float footer = hintHeight > 0 && available >= hintHeight + 80 ? hintHeight + 12 : 0;
		float width = std::max(1.0f, subW - 8);
		const auto separator = [&](size_t i) {
			return ui && (items[i]->Id == "ui_theme" || (i && items[i - 1]->Id == "ui_theme")) ? 8.0f : 0.0f;
		};
		const auto measure = [&] {
			offsets.resize(1);
			for (size_t i = 0; i < choices.size(); ++i)
				offsets.push_back(offsets.back() + separator(i) + (choices[i].Title.empty() ? 24.0f :
					Creation::ChoiceHeight(ctx, choices[i], width, theme, true)));
		};
		measure();
		const bool scrollable = offsets.back() > available - footer;
		if (scrollable)
		{
			width = std::max(1.0f, width - 12);
			measure();
		}
		const float listHeight = std::min(available - footer, offsets.back());
		const float subH = backH + listHeight + footer + 8;
		Wui::WuiRect subPanel { subX, parentRow.Y - 4, subW, subH };
		const float bottom = clampArea.Y + clampArea.H - 4;
		if (subPanel.Y + subH > bottom)
			subPanel.Y = parentRow.Y + parentRow.H - subH + 4;
		subPanel.Y = std::max(clampArea.Y + 4, std::min(subPanel.Y, bottom - subH));

		Wui::MenuSurface(ctx, subPanel, theme);
		ctx.RegisterOverlayRect(subPanel);
		if (backH > 0.0f && NewAssetBackRow(ctx, ControlId(std::string(idPrefix) + "back"), subPanel, theme))
		{
			ctx.SetFocus(ControlId(prefix + "cat." + m_ActiveNewAssetCategory));
			m_ActiveNewAssetCategory.clear();
			m_NewAssetScrolledCategory.clear();
			m_NewCategoryPinned = false;
			return subPanel;
		}
		if (m_NewAssetScrolledCategory != m_ActiveNewAssetCategory)
		{
			m_NewAssetScrolledCategory = m_ActiveNewAssetCategory;
			m_NewAssetSubmenuScrollY = 0;
		}
		if (Creation::Navigate(ctx, ids))
		{
			const size_t index = std::find(ids.begin(), ids.end(), ctx.Focus()) - ids.begin();
			Creation::Reveal(offsets[index], offsets[index + 1] - offsets[index], listHeight, m_NewAssetSubmenuScrollY);
		}
		auto& hint = ctx.Persist<Creation::Hint>(ControlId(prefix + "sub.hint"), {});
		hint.Update(ctx);
		const Wui::WuiRect list { subPanel.X + 4, subPanel.Y + 4 + backH, subW - 8, listHeight };
		Wui::BeginScrollArea(ctx, list, offsets.back(), m_NewAssetSubmenuScrollY, theme);
		for (size_t i = 0; i < items.size(); ++i)
		{
			const auto* desc = items[i];
			const float gap = separator(i);
			const float top = list.Y + offsets[i] - m_NewAssetSubmenuScrollY;
			if (gap) Wui::ContextMenuSeparator(ctx, {list.X, top, width, gap}, theme);
			const Wui::WuiRect row { list.X, top + gap, width, offsets[i + 1] - offsets[i] - gap };
			if (!ctx.ClipAllows(row)) continue;
			bool clicked = false;
			if (!choices[i].Title.empty())
			{
				if (hint.Active(ctx, ids[i], row)) example = choices[i].Example;
				clicked = Creation::Draw(ctx, ids[i], row, choices[i], theme, true, writable);
			}
			else
			{
				const auto label = NewAssetMenuLabel(*desc);
				const auto suffix = label.find(desc->Extension) == std::string::npos ? desc->Extension : std::string();
				clicked = Wui::MenuCommand(ctx, ids[i], row, label, theme, "add", suffix);
				Wui::WuiAccessNode node;
				node.Id = ids[i];
				node.Kind = "menu-item";
				node.Label = label;
				node.Value = desc->Extension;
				node.Tooltip = Wui::Tr("panel.content_browser.new.tooltip", "Create in the current folder");
				node.Rect = row;
				node.Focused = ctx.Focus() == node.Id;
				Wui::WuiAccessibility::Get().Register(node);
			}
			if (clicked)
			{
				QueueAssetCreation(ctx, desc->Id);
				break;
			}
		}
		Wui::EndScrollArea(ctx);
		if (scrollable)
			Wui::ScrollBar(ctx, ControlId(prefix + "sub.scroll"),
				{list.X + list.W - 8, list.Y, 8, list.H}, offsets.back(), listHeight, m_NewAssetSubmenuScrollY, theme, false);
		if (footer > 0)
		{
			Wui::ContextMenuSeparator(ctx, {list.X, list.Y + list.H, list.W, 8}, theme);
			Wui::LabelWrapped(ctx, {subPanel.X + 12, list.Y + list.H + 8}, example, hintWidth, theme.TextMuted, theme.FontSizeSmall, theme, 4);
		}
		else if (!example.empty() && (hint.Keyboard || list.Contains(ctx.Input().MousePos))) ctx.SetTooltip(example);
		return subPanel;
	}

	bool ContentBrowserPanel::RenderNewAssetItems(Wui::WuiContext& ctx, const char* idPrefix, glm::vec2& origin,
		const Wui::WuiRect& parentMenu, const Wui::WuiRect& clampArea, const Wui::WuiTheme& theme)
	{
		const std::vector<AssetTypeDesc> allTypes = AssetTypeRegistry::Get().Sorted();
		if (allTypes.empty()) return false;

		const float itemH = 24.0f;

		std::vector<const AssetTypeDesc*> uncategorized;
		std::set<std::string> categorizedIds;
		auto categories = s_NewAssetCategories;
		for (auto& cat : categories)
		{
			if (cat.Id == "ui")
				for (const auto& desc : allTypes)
					if (desc.Id.rfind("ui_package_", 0) == 0 && desc.Extension == ".wuipackage")
						cat.TypeIds.push_back(desc.Id);
			for (const auto& tid : cat.TypeIds)
				categorizedIds.insert(tid);
		}

		float subW = 304.0f;
		for (const auto& desc : allTypes)
		{
			if (categorizedIds.count(desc.Id))
			{
				const auto choice = Creation::Describe(desc.Id, desc.Label);
				if (!choice.Title.empty())
				{
					const float required = std::max(ctx.MeasureTextWidth(choice.Title, theme.FontSizeBody) +
						ctx.MeasureTextWidth(choice.Extension, theme.FontSizeSmall) + 16,
						ctx.MeasureTextWidth(choice.Purpose, theme.FontSizeSmall));
					subW = std::max(subW, std::min(384.0f, required + 44));
					continue;
				}
				const std::string label = NewAssetMenuLabel(desc);
				const float labelW = ctx.MeasureTextWidth(label, 15.0f);
				const float extW = desc.Extension.empty() || label.find(desc.Extension) != std::string::npos
					? 0.0f : ctx.MeasureTextWidth(desc.Extension, 12.0f) + 16.0f;
				subW = std::max(subW, labelW + extW + 48.0f);
			}
			else if (desc.Id != "folder")
			{
				uncategorized.push_back(&desc);
			}
		}

		float menuW = 240.0f;
		menuW = std::max(menuW, ctx.MeasureTextWidth(Wui::Tr("asset.type.folder", "Folder"), 15.0f) + 28.0f);
		for (const auto& cat : categories)
		{
			const std::string catLabel = Wui::Tr(("panel.content_browser.new.cat." + cat.Id).c_str(), cat.Label.c_str()) + "  ▶";
			menuW = std::max(menuW, ctx.MeasureTextWidth(catLabel, 15.0f) + 48.0f);
		}
		for (const auto* desc : uncategorized)
		{
			const std::string label = NewAssetMenuLabel(*desc);
			menuW = std::max(menuW, ctx.MeasureTextWidth(label, 15.0f) + 28.0f);
		}
		// EndAutoPopup blocks hits inside the root. Reserve both columns on the same
		// side before opening a category, including the widest translated leaf.
		constexpr float inset = 4.0f;
		const float left = clampArea.X + inset;
		const float right = clampArea.X + clampArea.W - inset;
		const float leftSpace = parentMenu.X - left;
		const float rightSpace = right - (parentMenu.X + parentMenu.W);
		const bool compact = CompactNewMenu(ctx);
		const float maxColumns = std::max(0.0f, right - left - parentMenu.W);
		if (compact)
		{
			menuW = std::max(1.0f, std::min(std::max(menuW, subW), right - left));
			const float x = std::clamp(origin.x, left, std::max(left, right - menuW));
			for (const auto& cat : categories)
			{
				if (m_ActiveNewAssetCategory == cat.Id)
				{
					const Wui::WuiRect anchor { x, origin.y, menuW, itemH };
					return RenderNewAssetSubmenu(ctx, idPrefix, anchor, cat.TypeIds, x, menuW, clampArea, theme)
						.Contains(ctx.Input().MousePos);
				}
			}
		}
		else if (menuW + subW > maxColumns)
		{
			menuW = std::min(menuW, maxColumns * 0.5f);
			subW = maxColumns - menuW;
		}
		const float columns = menuW + subW;
		const bool openLeft = !compact && rightSpace < columns && leftSpace > rightSpace;
		if (!compact && (openLeft ? leftSpace : rightSpace) + 0.5f < columns)
		{
			// Neither side fits at the original anchor. Move the root just enough
			// on the next frame, before registering any child hit targets.
			origin.x = openLeft ? left + columns : right - columns - parentMenu.W;
			return false;
		}

		const size_t catCount = categories.size();
		const size_t uncatCount = uncategorized.size();
		const float backH = compact ? itemH : 0.0f;
		const float totalDesiredH = backH + itemH + 6.0f + static_cast<float>(catCount + uncatCount) * itemH
			+ (uncatCount > 0 ? 6.0f : 0.0f) + 8.0f;

		const float maxAllowedH = std::min(totalDesiredH, std::max(1.0f, clampArea.H - 8.0f));

		const float menuX = compact ? std::clamp(origin.x, left, std::max(left, right - menuW))
			: (openLeft ? parentMenu.X - menuW : parentMenu.X + parentMenu.W);
		const float subX = openLeft ? menuX - subW : menuX + menuW;
		Wui::WuiRect panel { menuX, parentMenu.Y + 4.0f, menuW, maxAllowedH };

		// Intelligently flip upwards if overflowing clampArea bottom
		if (compact)
			panel.Y = origin.y;
		else if (panel.Y + panel.H > clampArea.Y + clampArea.H - 4.0f)
			panel.Y = std::max(clampArea.Y + 4.0f, parentMenu.Y + parentMenu.H - panel.H);
		panel.Y = std::max(clampArea.Y + 4.0f, std::min(panel.Y, clampArea.Y + clampArea.H - panel.H - 4.0f));

		Wui::MenuSurface(ctx, panel, theme);
		ctx.RegisterOverlayRect(panel);
		if (compact && NewAssetBackRow(ctx, ControlId(std::string(idPrefix) + "back"), panel, theme))
		{
			ctx.SetFocus(ControlId(m_NewMenuOwner == 1 ? "browser.toolbar.menu.0" : "browser.blank.new"));
			SetNewMenuOwner(0);
			return true;
		}

		const float maxScroll = std::max(0.0f, totalDesiredH - panel.H);
		m_NewAssetScrollY = std::min(m_NewAssetScrollY, maxScroll);
		if (panel.Contains(ctx.Input().MousePos) && std::abs(ctx.Input().Wheel) > 0.01f)
		{
			m_NewAssetScrollY = std::clamp(m_NewAssetScrollY - ctx.Input().Wheel * 24.0f, 0.0f, maxScroll);
		}

		const std::string prefix(idPrefix);
		std::vector<Wui::WuiId> navIds { ControlId(prefix + "folder") };
		for (const auto& cat : categories) navIds.push_back(ControlId(prefix + "cat." + cat.Id));
		for (const auto* desc : uncategorized) navIds.push_back(ControlId(prefix + "uncat." + desc->Id));
		if (Creation::Navigate(ctx, navIds))
		{
			const size_t index = std::find(navIds.begin(), navIds.end(), ctx.Focus()) - navIds.begin();
			const float top = static_cast<float>(index) * itemH + (index ? 6.0f : 0.0f) + (index > catCount ? 6.0f : 0.0f);
			Creation::Reveal(top, itemH, panel.H - 8 - backH, m_NewAssetScrollY);
			m_ActiveNewAssetCategory.clear();
			m_NewCategoryPinned = false;
			m_WaitForMenuMotion = true;
			m_ClosedMenuAt = ctx.Input().MousePos;
		}
		float curY = panel.Y + 4.0f + backH - m_NewAssetScrollY;

		// Allow diagonal travel across sibling rows into the open submenu. A
		// deliberate click, a reversal or a stationary hover switches categories.
		const auto now = std::chrono::steady_clock::now();
		const glm::vec2 previous = m_NewAssetPointer;
		const glm::vec2 mouse = ctx.Input().MousePos;
		m_NewAssetPointer = mouse;
		const auto& target = m_NewAssetSubmenuRect;
		const float edge = openLeft ? target.X + target.W : target.X;
		const float dx = mouse.x - previous.x;
		if (ctx.Input().MouseClicked[0] || ctx.Input().Wheel != 0.0f || target.W <= 0.0f)
			m_NewAssetSwitchAfter = {};
		else if (mouse != previous)
		{
			// Project the motion onto the near edge of the current submenu. A
			// diagonal crossing towards a different category must not be delayed.
			const float distance = edge - previous.x;
			const float t = dx != 0.0f ? distance / dx : 0.0f;
			const float projectedY = previous.y + t * (mouse.y - previous.y);
			const bool aiming = t >= 1.0f && projectedY >= target.Y - itemH * 0.5f
				&& projectedY <= target.Y + target.H + itemH * 0.5f;
			m_NewAssetSwitchAfter = aiming ? now + std::chrono::milliseconds(250) : now;
		}
		if (m_WaitForMenuMotion && mouse != m_ClosedMenuAt) m_WaitForMenuMotion = false;
		const bool allowSwitch = !compact && !m_NewCategoryPinned && !m_WaitForMenuMotion && now >= m_NewAssetSwitchAfter;

		const float rowWidth = panel.W - 8 - (maxScroll > 0 ? 12.0f : 0.0f);
		const Wui::WuiRect menuClip { panel.X + 4, panel.Y + backH + 4, rowWidth, std::max(1.0f, panel.H - backH - 8) };
		std::optional<Wui::ClipScope> menuClipScope(std::in_place, ctx, menuClip);

		{
			const Wui::WuiRect row { menuClip.X, curY, rowWidth, itemH };
			if (ctx.ClipAllows(row))
			{
				const std::string label = Wui::Tr("asset.type.folder", "Folder");
				if (Wui::MenuCommand(ctx, navIds.front(), row, label, theme, "folder"))
				{
					QueueAssetCreation(ctx, "folder");
					return true;
				}
				if (allowSwitch && ctx.IsHovered(row))
				{
					m_ActiveNewAssetCategory.clear();
				}
			}
			curY += itemH;
		}

		{
			const float divY = curY + 2.0f;
			if (divY > panel.Y && divY < panel.Y + panel.H)
			{
				Wui::LineSegment(ctx, { panel.X + 8.0f, divY }, { panel.X + panel.W - 8.0f, divY }, theme.Border, 1.0f);
			}
			curY += 6.0f;
		}

		Wui::WuiRect activeSubmenuParentRow {};
		const NewAssetCategory* activeCategory = nullptr;

		Wui::WuiId focusLeaf = 0;
		for (size_t cIdx = 0; cIdx < categories.size(); ++cIdx)
		{
			const auto& cat = categories[cIdx];
			const Wui::WuiRect row { menuClip.X, curY, rowWidth, itemH };

			if (ctx.ClipAllows(row))
			{
				const Wui::WuiId catId = navIds[1 + cIdx];
				if (m_ActiveNewAssetCategory == cat.Id)
					Wui::PanelBackground(ctx, row, theme.ButtonHover, 2.0f);
				const std::string catLabel = Wui::Tr(("panel.content_browser.new.cat." + cat.Id).c_str(), cat.Label.c_str())
					+ (openLeft ? "  ◀" : "  ▶");
				const bool clicked = Wui::MenuCommand(ctx, catId, row, catLabel, theme, "folder")
					|| (ctx.Focus() == catId && ctx.WasKeyPressed(KeyCodes::Right));
				if (clicked || (allowSwitch && ctx.IsHovered(row)))
				{
					m_ActiveNewAssetCategory = cat.Id;
					if (clicked)
					{
						m_NewCategoryPinned = true;
						m_NewAssetSubmenuScrollY = 0;
						m_WaitForMenuMotion = false;
						m_NewAssetSwitchAfter = {};
						if (!cat.TypeIds.empty())
							focusLeaf = ControlId(prefix + "sub." + cat.TypeIds.front());
					}
				}

				if (m_ActiveNewAssetCategory == cat.Id)
				{
					activeSubmenuParentRow = row;
					activeCategory = &cat;
				}
			}
			curY += itemH;
		}

		if (uncatCount > 0)
		{
			const float divY = curY + 2.0f;
			if (divY > panel.Y && divY < panel.Y + panel.H)
			{
				Wui::LineSegment(ctx, { panel.X + 8.0f, divY }, { panel.X + panel.W - 8.0f, divY }, theme.Border, 1.0f);
			}
			curY += 6.0f;
		}

		for (size_t uIdx = 0; uIdx < uncategorized.size(); ++uIdx)
		{
			const auto* desc = uncategorized[uIdx];
			const Wui::WuiRect row { menuClip.X, curY, rowWidth, itemH };

			if (ctx.ClipAllows(row))
			{
				if (allowSwitch && ctx.IsHovered(row))
				{
					m_ActiveNewAssetCategory.clear();
				}
				const std::string label = NewAssetMenuLabel(*desc);
				const Wui::WuiId itemId = navIds[1 + catCount + uIdx];
				if (Wui::MenuCommand(ctx, itemId, row, label, theme, "add"))
				{
					QueueAssetCreation(ctx, desc->Id);
					return true;
				}
			}
			curY += itemH;
		}

		menuClipScope.reset();
		if (maxScroll > 0)
			Wui::ScrollBar(ctx, ControlId(prefix + "categories.scroll"),
				{panel.X + panel.W - 12, menuClip.Y, 8, menuClip.H}, totalDesiredH - 8 - backH,
				menuClip.H, m_NewAssetScrollY, theme, false);

		m_NewAssetSubmenuRect = {};
		bool overSubmenu = false;
		if (!compact && activeCategory && !m_ActiveNewAssetCategory.empty())
		{
			const Wui::WuiRect sub = RenderNewAssetSubmenu(ctx, idPrefix, activeSubmenuParentRow,
				activeCategory->TypeIds, subX, subW, clampArea, theme);
			if (!m_ActiveNewAssetCategory.empty())
				m_NewAssetSubmenuRect = sub;
			overSubmenu = sub.Contains(ctx.Input().MousePos);
		}

		// A key that opened the category must not also activate its first item.
		if (focusLeaf && !m_ActiveNewAssetCategory.empty())
		{
			ctx.SetFocus(focusLeaf);
			if (compact)
				ctx.Persist<Creation::Hint>(ControlId(prefix + "sub.hint"), {}).Update(ctx);
		}
		return overSubmenu || panel.Contains(ctx.Input().MousePos);
	}
void ContentBrowserPanel::NotifyAssetFailure(const std::string& error){
		const std::string text = Wui::Tr("panel.content_browser.new.failed", "Could not create asset: ") + error;
		WLD_CORE_ERROR("[content-browser] {0}", text);
		m_Host.Notify(text);
	}


bool ContentBrowserPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt){
		(void)alt;
		if (!ctrl || keyCode != KeyCodes::N || Wui::WuiTextFocus::Get().BlocksKey(keyCode))
			return false;
		m_PendingNewShortcut = shift ? 2 : 1;
		return true;
	}


void ContentBrowserPanel::ApplyRename(const std::filesystem::path& target, const std::string& newName){
		if (newName.empty())
		{
			m_Model.RenameTarget.clear();
			m_Model.RenameActive = false;
			m_TreeRenameTarget.clear();
			return;
		}
		const std::filesystem::path newPath = target.parent_path() / std::filesystem::u8path(newName);
		if (newPath != target)
		{
			std::string error;
			if (!UiAssetOperations::Move(target, newPath, &error))
			{
				m_Host.Notify(error);
				WLD_CORE_WARN("[browser] rename failed: {0}", error);
				if (m_Ctx) m_Ctx->SetFocus(ControlId("browser.rename"));
				return;
			}
			if (m_Model.Selected.erase(target)) m_Model.Selected.insert(newPath);
			if (m_Model.LastSelected == target) m_Model.LastSelected = newPath;
			if (m_Ctx) m_Ctx->RecordOp("browser", "rename", target.filename().u8string(), "-> " + newPath.filename().u8string());
		}
		m_Model.RenameTarget.clear();
		m_Model.RenameActive = false;
		m_TreeRenameTarget.clear();
		InvalidateContents();
		SaveState();
		if (m_Model.Search[0])
			UpdateSearch();
	}


void ContentBrowserPanel::StartRename(Wui::WuiContext& ctx, const std::filesystem::path& path){
		if (Editor::ContainsProtectedThemeAssets(path))
		{
			if (m_TreeRenameTarget == path) m_TreeRenameTarget.clear();
			m_Host.Notify(NewAssetReadOnlyMessage());
			return;
		}
		m_Model.RenameTarget = path;
		m_Model.RenameExtension = UiAssetOperations::Extension(path).u8string();
		m_Model.RenameEdit = UiAssetOperations::Stem(path).u8string();
		std::strncpy(m_Model.RenameBuffer, m_Model.RenameEdit.c_str(), sizeof(m_Model.RenameBuffer) - 1);
		m_Model.RenameActive = true;
		// A queued New Folder command runs after the owner panel left its
		// input scope. Give the edit to that panel when the row is painted.
		m_Model.RenameNeedsFocus = ctx.PanelId() != m_InstanceId;
		if (m_Model.RenameNeedsFocus) return;
		ctx.SetFocus(ControlId("browser.rename"));
		ctx.SetTextInputActive(true);
	}


void ContentBrowserPanel::RenderRenameField(Wui::WuiContext& ctx, const std::filesystem::path& path, const Wui::WuiRect& rect, const Wui::WuiTheme& theme){
		const Wui::WuiId renameId = ControlId("browser.rename");
		if (m_Model.RenameNeedsFocus)
		{
			m_Model.RenameNeedsFocus = false;
			ctx.SetFocus(renameId);
			if (ctx.Focus() == renameId) ctx.SetTextInputActive(true);
		}
		const bool cancelRequested = ctx.Focus() == renameId && ctx.IsKeyPressed(KeyCodes::Escape);
		std::string error = CheckedRenameError(path, m_Model.RenameEdit);
		const bool submitted = Wui::TextFieldEx(ctx, renameId, rect, m_Model.RenameEdit, theme, error);
		if (submitted || ctx.Focus() != renameId) error = CheckedRenameError(path, m_Model.RenameEdit);
		if (cancelRequested)
		{
			m_Model.RenameTarget.clear();
			m_Model.RenameEdit.clear();
			m_Model.RenameActive = false;
			m_TreeRenameTarget.clear();
		}
		else if (submitted)
		{
			if (error.empty())
				ApplyRename(path, RenameNameWithExtension(path, m_Model.RenameEdit));
			else
			{
				WLD_CORE_WARN("[browser] rename rejected: {0}", error);
				ctx.SetFocus(renameId);
				ctx.SetTextInputActive(true);
			}
		}
		else if (m_Model.RenameActive && ctx.Focus() != renameId)
		{
			if (error.empty())
				ApplyRename(path, RenameNameWithExtension(path, m_Model.RenameEdit));
			else
			{
				WLD_CORE_WARN("[browser] rename rejected on blur: {0}", error);
				m_Model.RenameTarget.clear();
				m_Model.RenameEdit.clear();
				m_Model.RenameActive = false;
				m_TreeRenameTarget.clear();
			}
		}
	}


void ContentBrowserPanel::OpenInExplorer(const std::filesystem::path& path){
		const std::wstring parameters = L"/select,\"" + std::filesystem::absolute(path).wstring() + L"\"";
		const HINSTANCE result = ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(), nullptr, SW_SHOWNORMAL);
		if (reinterpret_cast<intptr_t>(result) <= 32)
			WLD_CORE_WARN("Could not open Explorer for '{0}' (error {1})", path.string(), reinterpret_cast<intptr_t>(result));
	}


void ContentBrowserPanel::OpenFolderInExplorer(const std::filesystem::path& path){
		const std::string cmd = "start \"\" explorer.exe \"" + std::filesystem::absolute(path).string() + "\"";
		system(cmd.c_str());
	}


void ContentBrowserPanel::Cut(){
		m_Model.Clipboard.assign(m_Model.Selected.begin(), m_Model.Selected.end());
		m_Model.ClipboardCut = true;
	}


void ContentBrowserPanel::Copy(){
		m_Model.Clipboard.assign(m_Model.Selected.begin(), m_Model.Selected.end());
		m_Model.ClipboardCut = false;
	}


void ContentBrowserPanel::SelectAll(const std::vector<std::filesystem::path>& paths){
		m_Model.Selected.clear();
		m_Model.Selected.insert(paths.begin(), paths.end());
		if (!paths.empty())
			m_Model.LastSelected = paths.back();
	}


void ContentBrowserPanel::RefreshContents(){
		InvalidateContents();
		if (m_Model.Search[0])
			UpdateSearch();
	}


void ContentBrowserPanel::OnAsyncModelImportCompleted(const std::filesystem::path& outputRoot,
		const std::string& logicalModel){
		RefreshContents();
		if (logicalModel.empty())
			return;
		std::string relative = logicalModel;
		if (relative.rfind("engine/", 0) == 0 || relative.rfind("Engine/", 0) == 0)
			relative = relative.substr(7);
		const std::filesystem::path targetAbs = (outputRoot / std::filesystem::path(relative)).lexically_normal();
		if (m_Model.Current.lexically_normal() == targetAbs.parent_path())
			SelectCreated(targetAbs, "import-model");
	}

}


