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
#include "WUI/Panels/UiDesignerPanel.h"

namespace World
{

using namespace ContentBrowserPanelDetail;

namespace
{
	std::string NewAssetMenuLabel(const AssetTypeDesc& desc)
	{
		if (desc.Id == "ui_theme") return Wui::Tr("panel.ui_designer.theme.asset", "Game theme (.wuitheme)");
		if (desc.Id == "ui" || desc.Id == "ui_luau" || desc.Id == "ui_menu" || desc.Id == "ui_luau_menu")
		{
			const bool menu = desc.Id == "ui_menu" || desc.Id == "ui_luau_menu";
			return (menu ? Wui::Tr("panel.ui_designer.new.menu", "Menu") : std::string("HUD"))
				+ " (" + desc.Extension + ")";
		}
		return Wui::Tr(("asset.type." + desc.Id).c_str(), desc.Label.c_str());
	}
}


void ContentBrowserPanel::RegisterDefaultAssetTypes(){
		if (m_AssetTypesRegistered)
			return;
		m_AssetTypesRegistered = true;

		AssetTypeRegistry& registry = AssetTypeRegistry::Get();
		auto add = [&registry](const char* id, const char* label, const char* extension, int order,
			bool isFolder, std::function<bool(const std::filesystem::path&, std::string*)> create)
		{
			AssetTypeDesc desc;
			desc.Id = id;
			desc.Label = label;
			desc.Extension = extension;
			desc.SortOrder = order;
			desc.IsFolder = isFolder;
			desc.Create = std::move(create);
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
					if (!UiDocumentSession::Create(target, UiDocumentSession::Starter(menu), error)) return false;
					NotifyAssetWritten(target);
					SelectCreated(target, "new-ui-document");
					return true;
				});
		};
		layout("ui", "HUD (.wui)", ".wui", 25, false);
		layout("ui_menu", "Menu (.wui)", ".wui", 26, true);
		layout("ui_luau", "HUD (.ui.luau)", ".ui.luau", 27, false);
		layout("ui_luau_menu", "Menu (.ui.luau)", ".ui.luau", 28, true);
		add("ui_theme", "Game theme", ".wuitheme", 29, false,
			[this](const std::filesystem::path& dir, std::string* error)
			{
				const auto target = MakeUniqueAssetPath(dir, "GameTheme", ".wuitheme");
				if (!UiDesignerPanel::CreateThemeAsset("Ember", target, error)) return false;
				NotifyAssetWritten(target);
				SelectCreated(target, "new-ui-theme");
				return true;
			});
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
		if (!m_AssetTypesRegistered)
			return;
		m_AssetTypesRegistered = false;
		AssetTypeRegistry& registry = AssetTypeRegistry::Get();
		for (const char* id : { "folder", "material", "shader", "scene", "ui", "ui_menu", "ui_luau", "ui_luau_menu", "ui_theme", "script", "sound_event", "behaviortree", "sprite_atlas", "sprite_animation", "tilemap", "vfx" })
			registry.Unregister(id);
	}


bool ContentBrowserPanel::CreateAssetFromRegistry(const std::string& typeId, std::string* error){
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
		if (!desc->Create(m_Model.Current, &localError))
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
		return Wui::MenuItem(ctx, rowId, row, label, true, theme);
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

	Wui::WuiRect ContentBrowserPanel::RenderNewAssetSubmenu(Wui::WuiContext& ctx, const char* idPrefix,
		const Wui::WuiRect& parentRow, const std::vector<std::string>& typeIds,
		const Wui::WuiRect& clampArea, const Wui::WuiTheme& theme)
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

		const float itemH = 22.0f;
		float subW = 230.0f;
		for (const auto* desc : items)
		{
			const std::string lbl = NewAssetMenuLabel(*desc);
			const float lw = ctx.MeasureTextWidth(lbl, 15.0f);
			const float ew = desc->Extension.empty() ? 0.0f : (ctx.MeasureTextWidth(desc->Extension, 12.0f) + 16.0f);
			subW = std::max(subW, lw + ew + 28.0f);
		}
		subW = std::min(subW, std::max(230.0f, clampArea.W - 12.0f));
		const float subH = itemH * static_cast<float>(items.size()) + 8.0f;

		Wui::WuiRect subPanel { parentRow.X + parentRow.W - 2.0f, parentRow.Y - 2.0f, subW, subH };

		if (subPanel.X + subPanel.W > clampArea.X + clampArea.W - 4.0f)
			subPanel.X = parentRow.X - subPanel.W + 2.0f;
		subPanel.X = std::max(clampArea.X + 4.0f, std::min(subPanel.X, clampArea.X + clampArea.W - subPanel.W - 4.0f));
		if (subPanel.Y + subPanel.H > clampArea.Y + clampArea.H - 4.0f)
			subPanel.Y = std::max(clampArea.Y + 4.0f, parentRow.Y + parentRow.H - subPanel.H + 2.0f);
		subPanel.Y = std::max(clampArea.Y + 4.0f, std::min(subPanel.Y, clampArea.Y + clampArea.H - subPanel.H - 4.0f));

		Wui::DrawPanelSurface(ctx, subPanel, theme);
		ctx.RegisterOverlayRect(subPanel);

		const Wui::WuiRect subClip { subPanel.X + 1.0f, subPanel.Y + 1.0f, subPanel.W - 2.0f, subPanel.H - 2.0f };
		Wui::ClipScope subClipScope(ctx, subClip);

		const std::string tooltip = Wui::Tr("panel.content_browser.new.tooltip", "Create in the current folder");

		for (size_t i = 0; i < items.size(); ++i)
		{
			const auto* desc = items[i];
			const Wui::WuiRect row { subPanel.X + 4.0f, subPanel.Y + 4.0f + itemH * static_cast<float>(i), subPanel.W - 8.0f, itemH };
			const std::string label = NewAssetMenuLabel(*desc);
			const Wui::WuiId itemId = Wui::HashId((std::string(idPrefix) + "sub." + desc->Id).c_str());

			const bool clicked = Wui::MenuItem(ctx, itemId, row, label, true, theme);

			{
				Wui::WuiAccessNode node;
				node.Id = itemId;
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "menu-item";
				node.Label = label;
				node.Value = desc->Extension.empty() ? "(folder)" : desc->Extension;
				node.Tooltip = tooltip;
				node.Rect = row;
				Wui::WuiAccessibility::Get().Register(node);
			}

			if (clicked)
			{
				std::string error;
				if (!CreateAssetFromRegistry(desc->Id, &error))
					NotifyAssetFailure(error);
				m_NewMenuOwner = 0;
				m_ActiveNewAssetCategory.clear();
				ctx.CloseAllPopups();
				break;
			}

			if (!desc->Extension.empty())
			{
				const float textWidth = ctx.MeasureTextWidth(desc->Extension, 12.0f);
				Wui::Label(ctx, { row.X + row.W - textWidth - 8.0f, row.Y + (row.H - 15.0f) * 0.5f },
					desc->Extension, theme.TextMuted, 12.0f);
			}
			Wui::Tooltip(ctx, row, tooltip);
		}

		return subPanel;
	}

	Wui::WuiRect ContentBrowserPanel::RenderNewAssetItems(Wui::WuiContext& ctx, const char* idPrefix,
		const Wui::WuiRect& parentMenu, const Wui::WuiRect& clampArea, const Wui::WuiTheme& theme)
	{
		const std::vector<AssetTypeDesc> allTypes = AssetTypeRegistry::Get().Sorted();
		if (allTypes.empty()) return {};

		const float itemH = 22.0f;

		std::vector<const AssetTypeDesc*> uncategorized;
		std::set<std::string> categorizedIds;
		for (const auto& cat : s_NewAssetCategories)
		{
			for (const auto& tid : cat.TypeIds)
				categorizedIds.insert(tid);
		}

		for (const auto& desc : allTypes)
		{
			if (desc.Id != "folder" && categorizedIds.find(desc.Id) == categorizedIds.end())
			{
				uncategorized.push_back(&desc);
			}
		}

		float menuW = 240.0f;
		menuW = std::max(menuW, ctx.MeasureTextWidth(Wui::Tr("asset.type.folder", "Folder"), 15.0f) + 28.0f);
		for (const auto& cat : s_NewAssetCategories)
		{
			const std::string catLabel = Wui::Tr(("panel.content_browser.new.cat." + cat.Id).c_str(), cat.Label.c_str()) + "  ▶";
			menuW = std::max(menuW, ctx.MeasureTextWidth(catLabel, 15.0f) + 28.0f);
		}
		for (const auto* desc : uncategorized)
		{
			const std::string label = NewAssetMenuLabel(*desc);
			menuW = std::max(menuW, ctx.MeasureTextWidth(label, 15.0f) + 28.0f);
		}
		menuW = std::min(menuW, std::max(240.0f, clampArea.W - 12.0f));

		const size_t catCount = s_NewAssetCategories.size();
		const size_t uncatCount = uncategorized.size();
		// Folder (22px) + Divider (6px) + Categories (N*22px) + Uncategorized Divider (6px if any) + Uncategorized (M*22px) + padding (8px)
		const float totalDesiredH = 22.0f + 6.0f + static_cast<float>(catCount + uncatCount) * itemH
			+ (uncatCount > 0 ? 6.0f : 0.0f) + 8.0f;

		const float maxAllowedH = std::min(totalDesiredH, std::max(120.0f, clampArea.H - 12.0f));

		Wui::WuiRect panel { parentMenu.X + parentMenu.W - 4.0f, parentMenu.Y + 4.0f, menuW, maxAllowedH };

		if (panel.X + panel.W > clampArea.X + clampArea.W - 4.0f)
			panel.X = parentMenu.X - panel.W + 4.0f;
		panel.X = std::max(clampArea.X + 4.0f, std::min(panel.X, clampArea.X + clampArea.W - panel.W - 4.0f));

		// Intelligently flip upwards if overflowing clampArea bottom
		if (panel.Y + panel.H > clampArea.Y + clampArea.H - 4.0f)
			panel.Y = std::max(clampArea.Y + 4.0f, parentMenu.Y + parentMenu.H - panel.H);
		panel.Y = std::max(clampArea.Y + 4.0f, std::min(panel.Y, clampArea.Y + clampArea.H - panel.H - 4.0f));

		Wui::DrawPanelSurface(ctx, panel, theme);
		ctx.RegisterOverlayRect(panel);

		const float maxScroll = std::max(0.0f, totalDesiredH - panel.H);
		if (panel.Contains(ctx.Input().MousePos) && std::abs(ctx.Input().Wheel) > 0.01f)
		{
			m_NewAssetScrollY = std::clamp(m_NewAssetScrollY - ctx.Input().Wheel * 24.0f, 0.0f, maxScroll);
		}

		float curY = panel.Y + 4.0f - m_NewAssetScrollY;

		std::optional<Wui::ClipScope> menuClipScope;
		if (panel.H < totalDesiredH)
		{
			const Wui::WuiRect menuClip { panel.X + 1.0f, panel.Y + 1.0f, panel.W - 2.0f, panel.H - 2.0f };
			menuClipScope.emplace(ctx, menuClip);
		}

		{
			const Wui::WuiRect row { panel.X + 4.0f, curY, panel.W - 8.0f, itemH };
			if (row.Y + row.H > panel.Y && row.Y < panel.Y + panel.H)
			{
				const std::string label = Wui::Tr("asset.type.folder", "Folder");
				const Wui::WuiId fId = Wui::HashId((std::string(idPrefix) + "folder").c_str());
				if (Wui::MenuItem(ctx, fId, row, label, true, theme))
				{
					std::string error;
					if (!CreateAssetFromRegistry("folder", &error))
						NotifyAssetFailure(error);
					m_NewMenuOwner = 0;
					m_ActiveNewAssetCategory.clear();
					ctx.CloseAllPopups();
return panel;
				}
				if (ctx.IsHovered(row))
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
		std::vector<std::string> activeSubmenuTypeIds;

		for (size_t cIdx = 0; cIdx < s_NewAssetCategories.size(); ++cIdx)
		{
			const auto& cat = s_NewAssetCategories[cIdx];
			const Wui::WuiRect row { panel.X + 4.0f, curY, panel.W - 8.0f, itemH };

			if (row.Y + row.H > panel.Y && row.Y < panel.Y + panel.H)
			{
				const Wui::WuiId catId = Wui::HashId((std::string(idPrefix) + "cat." + cat.Id).c_str());
				const bool isCurrentActive = (m_ActiveNewAssetCategory == cat.Id);

				const std::string catLabel = Wui::Tr(("panel.content_browser.new.cat." + cat.Id).c_str(), cat.Label.c_str()) + "  ▶";
				const bool clicked = Wui::MenuItem(ctx, catId, row, catLabel, true, theme);
				if (clicked || ctx.IsHovered(row))
				{
					m_ActiveNewAssetCategory = cat.Id;
				}

				if (m_ActiveNewAssetCategory == cat.Id)
				{
					activeSubmenuParentRow = row;
					activeSubmenuTypeIds = cat.TypeIds;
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
			const Wui::WuiRect row { panel.X + 4.0f, curY, panel.W - 8.0f, itemH };

			if (row.Y + row.H > panel.Y && row.Y < panel.Y + panel.H)
			{
				if (ctx.IsHovered(row))
				{
					m_ActiveNewAssetCategory.clear();
				}
				const std::string label = NewAssetMenuLabel(*desc);
				const Wui::WuiId itemId = Wui::HashId((std::string(idPrefix) + "uncat." + desc->Id).c_str());
				if (Wui::MenuItem(ctx, itemId, row, label, true, theme))
				{
					std::string error;
					if (!CreateAssetFromRegistry(desc->Id, &error))
						NotifyAssetFailure(error);
					m_NewMenuOwner = 0;
					m_ActiveNewAssetCategory.clear();
					ctx.CloseAllPopups();
return panel;
				}
			}
			curY += itemH;
		}

		menuClipScope.reset();

		Wui::WuiRect totalBounds = panel;
		if (!m_ActiveNewAssetCategory.empty() && !activeSubmenuTypeIds.empty())
		{
			const Wui::WuiRect subBounds = RenderNewAssetSubmenu(ctx, idPrefix, activeSubmenuParentRow, activeSubmenuTypeIds, clampArea, theme);
			if (subBounds.W > 0.0f && subBounds.H > 0.0f)
			{
				const float right = std::max(totalBounds.X + totalBounds.W, subBounds.X + subBounds.W);
				const float bottom = std::max(totalBounds.Y + totalBounds.H, subBounds.Y + subBounds.H);
				totalBounds.X = std::min(totalBounds.X, subBounds.X);
				totalBounds.Y = std::min(totalBounds.Y, subBounds.Y);
				totalBounds.W = right - totalBounds.X;
				totalBounds.H = bottom - totalBounds.Y;
			}
		}

		return totalBounds;
	}
void ContentBrowserPanel::NotifyAssetFailure(const std::string& error){
		const std::string text = Wui::Tr("panel.content_browser.new.failed", "Could not create asset: ") + error;
		WLD_CORE_ERROR("[content-browser] {0}", text);
		m_Host.Notify(text);
	}


bool ContentBrowserPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt){
		(void)alt;
		if (!ctrl || keyCode != KeyCodes::N)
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
		const std::filesystem::path newPath = target.parent_path() / newName;
		if (newPath != target)
		{
			std::error_code ignored;
			std::filesystem::rename(target, newPath, ignored);
			if (m_Ctx) m_Ctx->RecordOp("browser", "rename", target.filename().string(), "-> " + newPath.filename().string());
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
		m_Model.RenameTarget = path;
		m_Model.RenameExtension = path.extension().string();
		m_Model.RenameEdit = m_Model.RenameExtension.empty() ? path.filename().string() : path.stem().string();
		std::strncpy(m_Model.RenameBuffer, m_Model.RenameEdit.c_str(), sizeof(m_Model.RenameBuffer) - 1);
		m_Model.RenameActive = true;
		ctx.SetFocus(Wui::HashId("browser.rename"));
		ctx.SetTextInputActive(true);
	}


void ContentBrowserPanel::RenderRenameField(Wui::WuiContext& ctx, const std::filesystem::path& path, const Wui::WuiRect& rect, const Wui::WuiTheme& theme){
		const Wui::WuiId renameId = Wui::HashId("browser.rename");
		const bool cancelRequested = ctx.Focus() == renameId && ctx.IsKeyPressed(KeyCodes::Escape);
		const std::string error = RenameErrorFor(path, m_Model.RenameEdit);
		const bool submitted = Wui::TextFieldEx(ctx, renameId, rect, m_Model.RenameEdit, theme, error);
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


