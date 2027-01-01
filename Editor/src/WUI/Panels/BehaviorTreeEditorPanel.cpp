#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/Utils/Paths.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Shell/EditorShell.h"
#include "World/Level/AI/EQS/EQSAsset.h"
#include "World/Gameplay/Framework/BehaviorTreeSystem.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Command/CommandHistory.h"
#include <yaml-cpp/yaml.h>
#include <chrono>
#include <unordered_set>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <utility>

namespace World
{
	namespace
	{
		std::string BTTr(const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.behaviortree.") + key, fallback);
		}

		std::string BTFmt(const char* key, const char* fallback,
			std::initializer_list<std::pair<std::string_view, std::string_view>> args = {})
		{
			return Wui::TrFormat(std::string("panel.behaviortree.") + key, fallback,
				std::vector<std::pair<std::string_view, std::string_view>>(args));
		}
		void RegisterStatus(Wui::WuiId id, const std::string& label, const std::string& value, const Wui::WuiRect& rect)
		{
			auto& a11y = Wui::WuiAccessibility::Get();
			Wui::WuiAccessNode access;
			access.Id = id;
			access.Window = a11y.CurrentWindow();
			access.Panel = a11y.CurrentPanel();
			access.Kind = "status";
			access.Label = label;
			access.Value = value;
			access.Rect = rect;
			a11y.Register(access);
		}

		bool EditDraftText(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
			std::string& value, const Wui::WuiTheme& theme)
		{
			// TextField returns submission, while edits (and Esc restores) happen immediately.
			const std::string before = value;
			Wui::TextField(ctx, id, rect, value, theme);
			return value != before;
		}

		class BindingCommand final : public IEditorCommand
		{
		public:
			BindingCommand(const Ref<Scene>& scene, Entity entity, const std::string& path, bool board, bool builtin)
				: m_Scene(scene), m_UUID(static_cast<uint64_t>(entity.GetComponent<UUIDComponent>().ID))
			{
				m_HadState = entity.HasComponent<BehaviorTreeComponent>();
				m_HadBinding = entity.HasComponent<BehaviorTreeBindingComponent>();
				if (m_HadState) m_Before = entity.GetComponent<BehaviorTreeComponent>();
				if (m_HadBinding) m_Old = entity.GetComponent<BehaviorTreeBindingComponent>();
				m_After = m_Before;
				m_New = m_Old;
				auto& ref = board ? m_New.Blackboard : m_New.Tree;
				ref = path.empty() ? AssetRef{} : AssetRef::FromPath(path);
				auto& id = board ? m_After.BlackboardAssetId : m_After.TreeAssetId;
				id = builtin ? 1u : path.empty() ? 0u : static_cast<uint32_t>(std::hash<std::string>{}(path));
				if (!board) m_After.Enabled = 1;
			}
			void Execute() override { Apply(true); }
			void Undo() override { Apply(false); }
			std::string_view GetName() const override { return "Bind AI asset"; }

		private:
			void Apply(bool forward)
			{
				auto scene = m_Scene.lock();
				if (!scene || scene->IsActive()) return;
				auto owner = scene->GetEntityByUUID(m_UUID);
				if (!owner.IsValid()) return;
				if (forward || m_HadState)
				{
					if (!owner.HasComponent<BehaviorTreeComponent>()) owner.AddComponent<BehaviorTreeComponent>();
					auto& state = owner.GetComponent<BehaviorTreeComponent>();
					const auto& next = forward ? m_After : m_Before;
					state.TreeAssetId = next.TreeAssetId;
					state.BlackboardAssetId = next.BlackboardAssetId;
					state.Enabled = next.Enabled;
				}
				else if (owner.HasComponent<BehaviorTreeComponent>()) owner.RemoveComponent<BehaviorTreeComponent>();
				if (forward || m_HadBinding)
				{
					if (!owner.HasComponent<BehaviorTreeBindingComponent>()) owner.AddComponent<BehaviorTreeBindingComponent>();
					owner.GetComponent<BehaviorTreeBindingComponent>() = forward ? m_New : m_Old;
				}
				else if (owner.HasComponent<BehaviorTreeBindingComponent>()) owner.RemoveComponent<BehaviorTreeBindingComponent>();
			}
			std::weak_ptr<Scene> m_Scene;
			uint64_t m_UUID;
			bool m_HadState, m_HadBinding;
			BehaviorTreeComponent m_Before{}, m_After{};
			BehaviorTreeBindingComponent m_Old{}, m_New{};
		};

		std::string LogicalAIPath(std::string path)
		{
			std::replace(path.begin(), path.end(), '\\', '/');
			if (path.rfind("assets/", 0) == 0) path.erase(0, 7);
			const auto relative = std::filesystem::u8path(path).lexically_normal();
			if (relative.empty() || relative.has_root_path() || *relative.begin() == "..") return {};
			return relative.generic_u8string();
		}

		bool EncodeKeys(const std::vector<BTBlackboardKeyDesc>& keys, Gameplay::BlackboardAsset& board, std::string& error)
		{
			try
			{
				YAML::Node root;
				root["Keys"] = YAML::Node(YAML::NodeType::Sequence);
				std::unordered_set<std::string> names;
				for (const auto& key : keys)
				{
					if (key.KeyName.empty() || !names.insert(key.KeyName).second)
						throw std::runtime_error(GameplayDraft::Text("Empty or duplicate key: ", "键名为空或重复：") + key.KeyName);
					YAML::Node row;
					row["Name"] = key.KeyName;
					row["Type"] = key.TypeName;
					if (key.TypeName == "String") row["Default"] = key.DefaultValue;
					else
					{
						const auto value = YAML::Load(key.DefaultValue);
						if (key.TypeName == "Bool") (void)value.as<bool>();
						else if (key.TypeName == "Int" || key.TypeName == "Int32") (void)value.as<int32_t>();
						else if (key.TypeName == "Entity") (void)value.as<uint32_t>();
						else if (key.TypeName == "Float" || key.TypeName == "Double") (void)value.as<double>();
						else if (!value.IsSequence() || (key.TypeName.rfind("Vector", 0) == 0 &&
							value.size() != static_cast<size_t>(key.TypeName.back() - '0')))
							throw std::runtime_error(GameplayDraft::Text("Invalid default for ", "默认值无效：") + key.KeyName);
						row["Default"] = value;
					}
					root["Keys"].push_back(row);
				}
				return board.FromYamlString(YAML::Dump(root), &error);
			}
			catch (const std::exception& ex) { error = ex.what(); return false; }
		}

	}
	void SetQueryPreview(EQSPreviewState& state, const EQS::EQSAsset& asset, const std::string& logical)
	{
		state = {};
		state.PipelineTests.clear();
		for (const auto& td : asset.Tests)
		{
			EQSTestItem item;
			item.Name = td.Name;
			item.Weight = td.Weight;
			item.IdealValue = td.IdealValue;
			item.FilterMin = td.FilterMin;
			item.FilterMax = td.FilterMax;
			item.GaussianSigma = td.GaussianSigma;
			item.Curve = static_cast<uint8_t>(td.Curve);
			item.Purpose = static_cast<uint8_t>(td.Purpose);
			item.Enabled = td.Enabled;
			if (td.TestType == "Distance") item.Type = 0;
			else if (td.TestType == "Trace" || td.TestType == "TraceLOS") item.Type = 1;
			else if (td.TestType == "Dot" || td.TestType == "DotAngle") item.Type = 2;
			else if (td.TestType == "WallProximity") item.Type = 3;
			else if (td.TestType == "Height") item.Type = 4;
			else if (td.TestType == "Overlap") item.Type = 5;
			else if (td.TestType == "FriendlyPenalty") item.Type = 6;
			else if (td.TestType == "CoverReservation") item.Type = 7;
			else if (td.TestType == "Scripted") item.Type = 8;
			else if (td.TestType == "Pathfinding") item.Type = 9;
			else if (td.TestType == "FieldOfView" || td.TestType == "FOV") item.Type = 10;
			else item.Type = 0;

			if (td.ContextType == "Querier") item.Context = 0;
			else if (td.ContextType == "Threat" || td.ContextType == "Target") item.Context = 1;
			else if (td.ContextType == "AllThreats") item.Context = 2;
			else if (td.ContextType == "AllAllies") item.Context = 3;
			else if (td.ContextType == "CustomLocation") item.Context = 4;
			else item.Context = 0;

			item.ScriptPath = td.ScriptPath;
			state.PipelineTests.push_back(item);
		}
		state.GeneratorMode = (asset.GeneratorDesc.Type == "Circle") ? 1
			: ((asset.GeneratorDesc.Type == "AroundObstacles") ? 2 : ((asset.GeneratorDesc.Type == "Cone") ? 3 : 0));
		state.QueryRadius = asset.GeneratorDesc.Radius;
		state.GridSpacing = asset.GeneratorDesc.Spacing;
		state.WallOffset = asset.GeneratorDesc.WallOffset;
		state.ConeAngle = asset.GeneratorDesc.ConeAngle;
		state.InnerRadius = asset.GeneratorDesc.InnerRadius;
		state.OuterRadius = asset.GeneratorDesc.OuterRadius;
		state.StepDistance = asset.GeneratorDesc.StepDistance;
		state.ProjectToTerrain = asset.GeneratorDesc.ProjectToTerrain;
		state.IncludeGrid = asset.GeneratorDesc.IncludeGrid;
		state.BoundAssetPath = logical;
	}

	void WriteQueryPreview(const EQSPreviewState& state, EQS::EQSAsset& asset)
	{
		asset.GeneratorDesc.Radius = state.QueryRadius;
		asset.GeneratorDesc.Spacing = state.GridSpacing;
		asset.GeneratorDesc.InnerRadius = state.InnerRadius;
		asset.GeneratorDesc.OuterRadius = state.OuterRadius;
		asset.GeneratorDesc.StepDistance = state.StepDistance;
		asset.GeneratorDesc.ProjectToTerrain = state.ProjectToTerrain;
		asset.GeneratorDesc.IncludeGrid = state.IncludeGrid;
		asset.GeneratorDesc.WallOffset = state.WallOffset;
		asset.GeneratorDesc.ConeAngle = state.ConeAngle;
		if (state.GeneratorMode == 1) asset.GeneratorDesc.Type = "Circle";
		else if (state.GeneratorMode == 2) asset.GeneratorDesc.Type = "AroundObstacles";
		else if (state.GeneratorMode == 3) asset.GeneratorDesc.Type = "Cone";
		else asset.GeneratorDesc.Type = "ProjectedGrid";

		asset.Tests.clear();
		for (const auto& t : state.PipelineTests)
		{
			EQS::EQSTestDesc td;
			td.Name = t.Name;
			td.Weight = t.Weight;
			td.IdealValue = t.IdealValue;
			td.FilterMin = t.FilterMin;
			td.FilterMax = t.FilterMax;
			td.GaussianSigma = t.GaussianSigma;
			td.Curve = static_cast<EQS::ScoringCurve>(t.Curve);
			td.Purpose = static_cast<EQS::TestPurpose>(t.Purpose);
			td.Enabled = t.Enabled;
			const char* typeStrs[] = {
				"Distance", "Trace", "Dot", "WallProximity", "Height",
				"Overlap", "FriendlyPenalty", "CoverReservation", "Scripted",
				"Pathfinding", "FieldOfView"
			};
			if (t.Type < 11) td.TestType = typeStrs[t.Type];
			else td.TestType = "Distance";

			if (t.Context == 0) td.ContextType = "Querier";
			else if (t.Context == 1) td.ContextType = "Threat";
			else if (t.Context == 2) td.ContextType = "AllThreats";
			else if (t.Context == 3) td.ContextType = "AllAllies";
			else if (t.Context == 4) td.ContextType = "CustomLocation";
			else td.ContextType = "Querier";

			td.ScriptPath = t.ScriptPath;
			asset.Tests.push_back(td);
		}
	}

	std::string BehaviorTreeEditorPanel::s_PendingOpenPath;

	void BehaviorTreeEditorPanel::UpdateTitle()
	{
		if (m_Mode == EditorMode::Blackboard)
			m_PanelTitle = BTTr("title_bb", "Blackboard Editor");
		else if (m_Mode == EditorMode::EQSQuery)
			m_PanelTitle = BTTr("title_eqs", "EQS Query Editor");
		else
			m_PanelTitle = BTTr("title_bt", "Behavior Tree");

		if (m_Dirty)
			m_PanelTitle += " *";
	}

	BehaviorTreeEditorPanel::BehaviorTreeEditorPanel()
	{
		SetDefaultTemplate();
		UpdateTitle();
	}

	void BehaviorTreeEditorPanel::RequestOpenPath(const std::string& logicalPath)
	{
		s_PendingOpenPath = logicalPath;
	}

	const char* BehaviorTreeEditorPanel::NodeKindToString(BTNodeKind kind)
	{
		switch (kind)
		{
		case BTNodeKind::Selector: return "Selector";
		case BTNodeKind::Sequence: return "Sequence";
		case BTNodeKind::Condition: return "Condition";
		case BTNodeKind::Action: return "Action";
		case BTNodeKind::Decorator: return "Decorator";
		case BTNodeKind::Parallel: return "Parallel";
		default: return "Unknown";
		}
	}

	const char* BehaviorTreeEditorPanel::NodeKindToBadge(BTNodeKind kind)
	{
		switch (kind)
		{
		case BTNodeKind::Selector: return "SEL";
		case BTNodeKind::Sequence: return "SEQ";
		case BTNodeKind::Condition: return "CND";
		case BTNodeKind::Action: return "ACT";
		case BTNodeKind::Decorator: return "DEC";
		case BTNodeKind::Parallel: return "PAR";
		default: return "???";
		}
	}

	Wui::WuiColor BehaviorTreeEditorPanel::NodeKindToColor(BTNodeKind kind)
	{
		switch (kind)
		{
		case BTNodeKind::Selector:
			return Wui::WuiColor { 0.15f, 0.30f, 0.65f, 0.95f };
		case BTNodeKind::Sequence:
			return Wui::WuiColor { 0.45f, 0.18f, 0.65f, 0.95f };
		case BTNodeKind::Condition:
			return Wui::WuiColor { 0.15f, 0.55f, 0.28f, 0.95f };
		case BTNodeKind::Action:
			return Wui::WuiColor { 0.70f, 0.42f, 0.10f, 0.95f };
		case BTNodeKind::Decorator:
			return Wui::WuiColor { 0.18f, 0.55f, 0.65f, 0.95f };
		case BTNodeKind::Parallel:
			return Wui::WuiColor { 0.65f, 0.20f, 0.45f, 0.95f };
		default:
			return Wui::WuiColor { 0.4f, 0.4f, 0.4f, 1.0f };
		}
	}

	void BehaviorTreeEditorPanel::SetDefaultTemplate()
	{
		m_EQSPreview = {};
		m_Nodes.clear();
		m_BlackboardKeys.clear();

		m_LogicalPath = "ai/new_behavior_tree.wbt";
		m_AssetName = "new_behavior_tree";
		m_Dirty = false;

		m_Nodes.push_back({ 1, 0, BTNodeKind::Selector, BTTr("template.root_selector", "根选择器 (Root Selector)"), BTTr("template.root_selector", "根选择器 (Root Selector)"), "", "", 0.0f, "" });

		m_NextNodeId = 2;
		m_SelectedNodeId = 1;
		m_StatusFeedback = BTTr("status.clean_bt", "Clean Behavior Tree initialized");
		UpdateTitle();
	}

	void BehaviorTreeEditorPanel::ReadBlackboardKeys()
	{
		m_BlackboardKeys.clear();
		const auto doc = YAML::Load(m_BlackboardAsset.ToYamlString());
		for (const auto& row : doc["Keys"])
		{
			const auto value = row["Default"];
			m_BlackboardKeys.push_back({ row["Name"].as<std::string>(), row["Type"].as<std::string>(),
				value.IsScalar() ? value.Scalar() : YAML::Dump(value) });
		}
	}

	std::filesystem::path BehaviorTreeEditorPanel::ResolvePhysicalPath(const std::string& logicalPath) const
	{
		auto logical = LogicalAIPath(logicalPath);
		if (logical.empty()) return {};
		if (logical.rfind("engine/", 0) == 0) return Paths::EngineContentRoot() / std::filesystem::u8path(logical.substr(7));
		return Paths::AssetRoot() / std::filesystem::u8path(logical);
	}

	void BehaviorTreeEditorPanel::EnsureScriptFileExists(const std::string& logicalPath, ScriptTemplateKind kind)
	{
		if (logicalPath.empty())
			return;

		std::filesystem::path fullPath = ResolvePhysicalPath(logicalPath);
		if (fullPath.empty())
		{
			const auto& projDir = Paths::ProjectDir();
			if (!projDir.empty())
				fullPath = projDir / logicalPath;
			else
				fullPath = logicalPath;
		}

		std::error_code ec;
		if (std::filesystem::exists(fullPath, ec))
			return;

		if (fullPath.has_parent_path())
		{
			std::filesystem::create_directories(fullPath.parent_path(), ec);
		}

		std::ofstream fout(fullPath);
		if (!fout.is_open())
			return;

		if (kind == ScriptTemplateKind::Action)
		{
			fout << "-- Custom AI Action Luau Script\n"
			     << "-- Behavior tree custom action template\n\n"
			     << "local Action = {}\n\n"
			     << "function Action.OnEnter(ctx)\n"
			     << "    -- Called when action starts\n"
			     << "end\n\n"
			     << "function Action.OnTick(ctx, dt)\n"
			     << "    -- Return true for Success, false for Running, nil for Failure\n"
			     << "    return true\n"
			     << "end\n\n"
			     << "function Action.OnExit(ctx)\n"
			     << "    -- Called when action finishes or interrupts\n"
			     << "end\n\n"
			     << "return Action\n";
		}
		else
		{
			fout << "-- Custom AI Condition Luau Script\n"
			     << "-- Behavior tree custom condition predicate template\n\n"
			     << "local Condition = {}\n\n"
			     << "function Condition.Evaluate(ctx)\n"
			     << "    -- Return true if condition passes, false otherwise\n"
			     << "    return true\n"
			     << "end\n\n"
			     << "return Condition\n";
		}
		fout.close();
	}

	void BehaviorTreeEditorPanel::ParkDraft()
	{
		if (m_Dirty) m_Parked[m_LogicalPath] = CaptureDraft();
	}

	void BehaviorTreeEditorPanel::ResetQueryPreview()
	{
		if (m_Mode != EditorMode::EQSQuery)
		{
			m_EQSPreview = {};
			return;
		}

		SetQueryPreview(m_EQSPreview, m_EQSAsset, m_LogicalPath);
		m_SelectedRuleIdx = 0;
		m_PresetModeIdx = 0;
		m_EqsScrollY = 0.0f;
		// The inspector can change its reference without changing any open file.
		g_EQSPreviewState = {};
		g_EQSPreviewState.BoundAssetPath = m_LogicalPath;
	}

	void BehaviorTreeEditorPanel::MarkDirty()
	{
		m_Dirty = true;
		++m_Revision;
		if (m_Mode != EditorMode::EQSQuery || (!m_EQSPreview.Evaluated && m_EQSPreview.Candidates.empty())) return;
		// Old scores no longer correspond to the current generator and test order.
		m_EQSPreview.Evaluated = false;
		m_EQSPreview.Candidates.clear();
		m_EQSPreview.SelectedCandidateIdx = -1;
		if (g_EQSPreviewState.BoundAssetPath == m_LogicalPath)
		{
			g_EQSPreviewState.Evaluated = false;
			g_EQSPreviewState.Candidates.clear();
		}
	}

	void BehaviorTreeEditorPanel::NewAsset()
	{
		ParkDraft();
		const std::string stem = m_Mode == EditorMode::Blackboard ? "new_blackboard" :
			m_Mode == EditorMode::EQSQuery ? "new_eqs_query" : "new_behavior_tree";
		const auto ext = m_Mode == EditorMode::Blackboard ? ".wbb" : m_Mode == EditorMode::EQSQuery ? ".weqs" : ".wbt";
		m_Base = {};
		m_BoundBlackboardPath.clear();
		m_Asset.Clear();
		m_BlackboardKeys.clear();
		m_Nodes.clear();
		m_SelectedNodeId = 0;
		m_NextNodeId = 1;
		for (uint32_t index = 0;; ++index)
		{
			m_AssetName = stem + (index ? "_" + std::to_string(index) : std::string());
			m_LogicalPath = "ai/" + m_AssetName + ext;
			if (!m_Parked.count(m_LogicalPath) && !std::filesystem::exists(ResolvePhysicalPath(m_LogicalPath))) break;
		}
		if (m_Mode == EditorMode::EQSQuery)
		{
			m_EQSAsset = {};
			m_EQSAsset.Name = m_AssetName;
		}
		ResetQueryPreview();
		if (m_Mode == EditorMode::EQSQuery) LoadEQSPreset(0, m_EQSPreview);
		if (m_Mode == EditorMode::BehaviorTree)
		{
			m_Nodes.push_back({ 1, 0, BTNodeKind::Selector, BTTr("template.root_selector", "Root selector") });
			m_NextNodeId = 2;
			m_SelectedNodeId = 1;
		}
		MarkDirty();
		m_StatusFeedback = m_LogicalPath;
		UpdateTitle();
	}

	BehaviorTreeEditorPanel::Draft BehaviorTreeEditorPanel::CaptureDraft() const
	{
		if (m_Mode == EditorMode::EQSQuery)
		{
			auto asset = m_EQSAsset;
			WriteQueryPreview(m_EQSPreview, asset);
			return { m_Base, asset.ToYamlString(), m_Revision };
		}
		// Store unparsed text in the draft so partially typed defaults survive a switch or crash.
		Gameplay::BehaviorTreeAsset asset;
		if (m_Mode == EditorMode::BehaviorTree)
		{
			asset.Nodes() = m_Nodes;
			asset.SetBlackboardAssetPath(m_BoundBlackboardPath);
		}
		asset.BlackboardKeys() = m_Mode == EditorMode::BehaviorTree && !m_BoundBlackboardPath.empty()
			? m_Asset.BlackboardKeys() : m_BlackboardKeys;
		return { m_Base, asset.ToYamlString(), m_Revision };
	}

	void BehaviorTreeEditorPanel::RefreshBlackboard()
	{
		if (m_Mode != EditorMode::BehaviorTree || m_BoundBlackboardPath.empty()) return;
		std::string error;
		m_BlackboardKeys.clear();
		if (m_BlackboardAsset.LoadFromFile(ResolvePhysicalPath(m_BoundBlackboardPath).string(), &error))
			ReadBlackboardKeys();
		else m_StatusFeedback = error;
	}

	bool BehaviorTreeEditorPanel::ShowDraft(const std::string& path, const Draft& draft, bool dirty, std::string& error)
	{
		const auto ext = std::filesystem::u8path(path).extension().string();
		const bool board = ext == ".wbb" || ext == ".wblackboard";
		const bool query = ext == ".weqs" || ext == ".weqsquery";
		if (!board && !query && ext != ".wbt" && ext != ".wbehaviortree") return false;
		Gameplay::BehaviorTreeAsset tree;
		Gameplay::BlackboardAsset standalone;
		EQS::EQSAsset eqs;
		if (query)
		{
			if (!eqs.FromYamlString(draft.Edits, &error)) return false;
		}
		else if (board && !dirty)
		{
			if (!standalone.FromYamlString(draft.Edits, &error, path)) return false;
		}
		else if (!tree.FromYamlString(draft.Edits, &error, path)) return false;
		if (m_LogicalPath != path) ParkDraft();
		m_LogicalPath = path;
		m_AssetName = std::filesystem::u8path(path).stem().u8string();
		m_Base = draft.Base;
		m_Mode = board ? EditorMode::Blackboard : query ? EditorMode::EQSQuery : EditorMode::BehaviorTree;
		m_ActiveTab = board ? ViewTab::Blackboard : ViewTab::TreeOutline;
		m_Asset = std::move(tree);
		m_BlackboardAsset = std::move(standalone);
		m_EQSAsset = std::move(eqs);
		m_Nodes = m_Asset.Nodes();
		m_NextNodeId = 1;
		for (const auto& node : m_Nodes) m_NextNodeId = std::max(m_NextNodeId, node.Id + 1);
		m_SelectedNodeId = m_Nodes.empty() ? 0 : m_Nodes.front().Id;
		m_BoundBlackboardPath = m_Asset.GetBlackboardAssetPath();
		m_BlackboardKeys = m_Asset.BlackboardKeys();
		m_StatusFeedback = path;
		ResetQueryPreview();
		if (board && !dirty) ReadBlackboardKeys();
		else if (!query) RefreshBlackboard();
		m_Dirty = dirty;
		m_Revision = std::max(m_Revision, draft.Revision) + 1;
		m_Parked.erase(path);
		UpdateTitle();
		return true;
	}

	bool BehaviorTreeEditorPanel::LoadAsset(const std::string& logicalPath)
	{
		const auto path = LogicalAIPath(logicalPath);
		if (path.empty()) return false;
		if (path == m_LogicalPath && m_Dirty) return true;
		std::string error;
		if (const auto it = m_Parked.find(path); it != m_Parked.end())
		{
			const auto recovered = it->second;
			if (ShowDraft(path, recovered, true, error)) return true;
		}
		else
		{
			Draft disk;
			if (disk.Base.Capture(ResolvePhysicalPath(path)) && disk.Base.Exists)
			{
				disk.Edits = disk.Base.Bytes;
				if (ShowDraft(path, disk, false, error)) return true;
			}
		}
		m_StatusFeedback = GameplayDraft::Text("Cannot load ", "无法加载 ") + path + " " + error;
		return false;
	}

	bool BehaviorTreeEditorPanel::WriteDraft(const std::string& path, const Draft& draft, std::string& error)
	{
		const auto physical = ResolvePhysicalPath(path);
		if (physical.empty() || path.rfind("engine/", 0) == 0)
		{
			error = GameplayDraft::Text("Choose a project asset.", "请使用项目内资产。");
			return false;
		}
		if (!draft.Base.Matches(physical, error)) return false;
		const auto ext = physical.extension().string();
		const bool query = ext == ".weqs" || ext == ".weqsquery";
		const bool board = ext == ".wbb" || ext == ".wblackboard";
		std::string bytes = draft.Edits;
		if (!query)
		{
			Gameplay::BehaviorTreeAsset tree;
			Gameplay::BlackboardAsset typed;
			if (!tree.FromYamlString(bytes, &error) || !EncodeKeys(tree.BlackboardKeys(), typed, error)) return false;
			if (board) bytes = typed.ToYamlString();
			else if (!tree.InstantiateTree())
			{
				error = GameplayDraft::Text("Invalid tree. Check the root, child links and depth.", "行为树无效，请检查根节点、子节点关系和深度。");
				return false;
			}
		}
		std::error_code ec;
		std::filesystem::create_directories(physical.parent_path(), ec);
		if (ec) { error = ec.message(); return false; }
		auto temp = physical;
		temp += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
		std::ofstream out(temp, std::ios::binary | std::ios::trunc);
		out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		out.close();
		GameplayDraft::Baseline check;
		if (out && check.Capture(temp) && check.Bytes == bytes && draft.Base.Matches(physical, error))
		{
			const bool valid = query ? EQS::EQSAsset().FromYamlString(check.Bytes, &error) :
				board ? Gameplay::BlackboardAsset().FromYamlString(check.Bytes, &error) :
				Gameplay::BehaviorTreeAsset().FromYamlString(check.Bytes, &error);
			if (valid)
			{
				std::filesystem::rename(temp, physical, ec);
				if (!ec)
				{
					if (query) EQS::EQSAsset::ClearCache();
					if (board && LogicalAIPath(m_BoundBlackboardPath) == path) RefreshBlackboard();
					return true;
				}
				error = ec.message();
			}
		}
		std::filesystem::remove(temp, ec);
		if (error.empty()) error = GameplayDraft::Text("Could not verify ", "无法核对 ") + path;
		return false;
	}

	bool BehaviorTreeEditorPanel::SaveAsset()
	{
		if (!m_Dirty) return true;
		std::string error;
		if (!WriteDraft(m_LogicalPath, CaptureDraft(), error) || !m_Base.Capture(ResolvePhysicalPath(m_LogicalPath)))
		{
			m_StatusFeedback = error.empty() ? GameplayDraft::Text("Save verification failed", "保存核对失败") : error;
			return false;
		}
		if (m_Mode == EditorMode::BehaviorTree)
		{
			m_Asset.Nodes() = m_Nodes;
			m_Asset.SetBlackboardAssetPath(m_BoundBlackboardPath);
			if (m_BoundBlackboardPath.empty()) m_Asset.BlackboardKeys() = m_BlackboardKeys;
		}
		else if (m_Mode == EditorMode::EQSQuery) WriteQueryPreview(m_EQSPreview, m_EQSAsset);
		else if (!m_BlackboardAsset.FromYamlString(m_Base.Bytes, &m_StatusFeedback)) return false;
		m_Dirty = false;
		m_StatusFeedback = GameplayDraft::Text("Saved ", "已保存 ") + m_LogicalPath;
		UpdateTitle();
		return true;
	}

	void BehaviorTreeEditorPanel::DiscardDraft(const std::string& path)
	{
		m_Parked.erase(path);
		if (path != m_LogicalPath) return;
		m_Dirty = false;
		if (!LoadAsset(path)) { m_Mode = EditorMode::BehaviorTree; m_Base = {}; m_Asset.Clear(); m_BoundBlackboardPath.clear(); SetDefaultTemplate(); }
	}

	void BehaviorTreeEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		const auto append = [&](const std::string& path, uint64_t revision)
		{
			out.push_back({ path, path, revision,
				[this, path](std::string& error)
				{
					if (path == m_LogicalPath) { if (SaveAsset()) return true; error = m_StatusFeedback; return false; }
					auto it = m_Parked.find(path);
					if (it == m_Parked.end()) return true;
					if (!WriteDraft(path, it->second, error)) return false;
					m_Parked.erase(it);
					return true;
				},
				[this, path] { DiscardDraft(path); },
				[this, path]
				{
					if (path == m_LogicalPath) { const auto draft = CaptureDraft(); return draft.Base.Pack(draft.Edits); }
					const auto it = m_Parked.find(path);
					return it == m_Parked.end() ? std::string() : it->second.Base.Pack(it->second.Edits);
				} });
		};
		if (m_Dirty) append(m_LogicalPath, m_Revision);
		for (const auto& [path, draft] : m_Parked) append(path, draft.Revision);
	}

	bool BehaviorTreeEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		const auto path = LogicalAIPath(key);
		if (path.empty() || (m_LogicalPath == path && m_Dirty) || m_Parked.count(path)) return false;
		Draft draft;
		return draft.Base.Unpack(bytes, draft.Edits, error) && ShowDraft(path, draft, true, error);
	}

	bool BehaviorTreeEditorPanel::ReloadAsset()
	{
		if (m_Dirty)
		{
			m_StatusFeedback = GameplayDraft::Text("Save or discard this draft before reloading.", "请先保存或放弃草稿再重新加载。");
			return false;
		}
		return LoadAsset(m_LogicalPath);
	}

	void BehaviorTreeEditorPanel::BindAsset(PanelHost& host, Entity entity, const std::string& path, bool board, bool builtin)
	{
		if (host.IsReadOnlyMode() || !entity.IsValid() || !entity.HasComponent<UUIDComponent>()) return;
		auto command = std::make_unique<BindingCommand>(host.GetActiveScene(), entity, path, board, builtin);
		command->Execute();
		host.PushCommand(std::move(command));
		host.MarkDocumentDirty();
	}

	bool BehaviorTreeEditorPanel::ApplyToSelected(PanelHost& host)
	{
		Entity entity = host.GetSelectedEntity();
		if (!entity.IsValid() || !entity.HasComponent<UUIDComponent>() || host.IsReadOnlyMode() ||
			m_Mode != EditorMode::BehaviorTree || m_Dirty || !m_Base.Exists)
		{
			m_StatusFeedback = GameplayDraft::Text("Stop playback, select an entity and save the tree before binding.",
				"请先停止运行、选中实体并保存行为树，再进行绑定。");
			return false;
		}
		BindAsset(host, entity, m_LogicalPath, false);
		m_StatusFeedback = GameplayDraft::Text("Bound. Save the level. ", "已绑定，关卡待保存。 ") + m_LogicalPath;
		return true;
	}

	std::vector<uint32_t> BehaviorTreeEditorPanel::GetChildren(uint32_t parentId) const
	{
		std::vector<uint32_t> children;
		for (const auto& node : m_Nodes)
		{
			if (node.ParentId == parentId)
				children.push_back(node.Id);
		}
		return children;
	}

	BTNodeDesc* BehaviorTreeEditorPanel::FindNode(uint32_t id)
	{
		for (auto& node : m_Nodes)
		{
			if (node.Id == id)
				return &node;
		}
		return nullptr;
	}

	const BTNodeDesc* BehaviorTreeEditorPanel::FindNode(uint32_t id) const
	{
		for (const auto& node : m_Nodes)
		{
			if (node.Id == id)
				return &node;
		}
		return nullptr;
	}

	void BehaviorTreeEditorPanel::AddChildNode(uint32_t parentId, BTNodeKind kind)
	{
		BTNodeDesc child;
		child.Id = m_NextNodeId++;
		child.ParentId = m_Nodes.empty() ? 0 : parentId;
		child.Kind = kind;

		switch (kind)
		{
		case BTNodeKind::Selector:
			child.Title = BTFmt("template.default_selector_title", "选择节点 #{id}", {{"id", std::to_string(child.Id)}});
			break;
		case BTNodeKind::Sequence:
			child.Title = BTFmt("template.default_sequence_title", "顺序节点 #{id}", {{"id", std::to_string(child.Id)}});
			break;
		case BTNodeKind::Condition:
			child.Title = BTFmt("template.default_condition_title", "条件节点 #{id}", {{"id", std::to_string(child.Id)}});
			child.ConditionType = "HasTarget";
			child.FloatParam = 0.0f;
			break;
		case BTNodeKind::Action:
			child.Title = BTFmt("template.default_action_title", "动作节点 #{id}", {{"id", std::to_string(child.Id)}});
			child.ActionType = "Wait";
			child.FloatParam = 2.0f;
			break;
		case BTNodeKind::Decorator:
			child.Title = BTFmt("template.default_decorator_title", "装饰节点 #{id}", {{"id", std::to_string(child.Id)}});
			child.StringParam = "HasThreat";
			break;
		case BTNodeKind::Parallel:
			child.Title = BTFmt("template.default_parallel_title", "并行节点 #{id}", {{"id", std::to_string(child.Id)}});
			break;
		}

		m_Nodes.push_back(child);
		m_SelectedNodeId = child.Id;
		MarkDirty();
		m_StatusFeedback = BTTr("status.added_child", "Added child node #") + std::to_string(child.Id);
	}

	void BehaviorTreeEditorPanel::DeleteNode(uint32_t nodeId)
	{
		if (nodeId == 1 && m_Nodes.size() > 1 && m_Nodes[0].Id == 1)
		{
			m_StatusFeedback = BTTr("status.root_protected", "Cannot delete root node (Protected)");
			return;
		}

		std::vector<uint32_t> toDelete;
		std::vector<uint32_t> queue = { nodeId };
		while (!queue.empty())
		{
			uint32_t current = queue.back();
			queue.pop_back();
			toDelete.push_back(current);

			for (const auto& n : m_Nodes)
			{
				if (n.ParentId == current)
					queue.push_back(n.Id);
			}
		}

		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&toDelete](const BTNodeDesc& n)
			{
				return std::find(toDelete.begin(), toDelete.end(), n.Id) != toDelete.end();
			}), m_Nodes.end());

		m_SelectedNodeId = m_Nodes.empty() ? 0 : m_Nodes[0].Id;
		MarkDirty();
		m_StatusFeedback = BTTr("status.deleted_node", "Deleted node and its subtree");
	}

	void BehaviorTreeEditorPanel::MoveNodeUp(uint32_t nodeId)
	{
		BTNodeDesc* cur = FindNode(nodeId);
		if (!cur || cur->ParentId == 0) return;

		int curIdx = -1;
		int prevSiblingIdx = -1;
		for (int i = 0; i < static_cast<int>(m_Nodes.size()); ++i)
		{
			if (m_Nodes[i].ParentId == cur->ParentId)
			{
				if (m_Nodes[i].Id == nodeId)
				{
					curIdx = i;
					break;
				}
				prevSiblingIdx = i;
			}
		}

		if (curIdx != -1 && prevSiblingIdx != -1)
		{
			std::swap(m_Nodes[curIdx], m_Nodes[prevSiblingIdx]);
			MarkDirty();
			m_StatusFeedback = BTTr("status.moved_up", "Moved node priority up");
		}
	}

	void BehaviorTreeEditorPanel::MoveNodeDown(uint32_t nodeId)
	{
		BTNodeDesc* cur = FindNode(nodeId);
		if (!cur || cur->ParentId == 0) return;

		int curIdx = -1;
		int nextSiblingIdx = -1;
		for (int i = 0; i < static_cast<int>(m_Nodes.size()); ++i)
		{
			if (m_Nodes[i].ParentId == cur->ParentId)
			{
				if (m_Nodes[i].Id == nodeId)
				{
					curIdx = i;
				}
				else if (curIdx != -1)
				{
					nextSiblingIdx = i;
					break;
				}
			}
		}

		if (curIdx != -1 && nextSiblingIdx != -1)
		{
			std::swap(m_Nodes[curIdx], m_Nodes[nextSiblingIdx]);
			MarkDirty();
			m_StatusFeedback = BTTr("status.moved_down", "Moved node priority down");
		}
	}

	bool BehaviorTreeEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		(void)shift;
		(void)alt;
		if (ctrl && (keyCode == 'S' || keyCode == 's'))
		{
			SaveAsset();
			return true;
		}
		return false;
	}

	void BehaviorTreeEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		UpdateTitle();
		if ((ctx.PanelId().empty() || ctx.PanelId() == Id()) && !s_PendingOpenPath.empty())
		{
			std::string path = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadAsset(path);
		}

		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);

		const bool compact = m_Mode == EditorMode::BehaviorTree && rect.W < 680.0f;
		const float controlsH = compact ? 64.0f : 36.0f;
		const float toolbarH = controlsH + (m_Parked.empty() ? 0.0f : 32.0f);
		const float debuggerH = (m_Mode == EditorMode::BehaviorTree) ? 150.0f : 0.0f;
		const float centerH = std::max(100.0f, rect.H - toolbarH - debuggerH);

		const Wui::WuiRect toolbarRect { rect.X, rect.Y, rect.W, controlsH };
		const Wui::WuiRect centerRect { rect.X, rect.Y + toolbarH, rect.W, centerH };

		RenderToolbar(ctx, toolbarRect, host);
		if (!m_Parked.empty())
		{
			std::vector<std::string> choices{ m_LogicalPath + (m_Dirty ? " *" : "") };
			for (const auto& [path, draft] : m_Parked) choices.push_back(path + " *");
			int index = 0;
			if (Wui::Combo(ctx, Wui::HashId("bt.drafts"), { rect.X + theme.Pad, rect.Y + controlsH + theme.PadSmall,
				Wui::SelectorWidth(Wui::SelectorUse::Reference, rect.W - 2.0f * theme.Pad), 24.0f },
				GameplayDraft::Text("Open drafts", "已打开的草稿"), choices, index, theme) &&
				index > 0 && static_cast<size_t>(index) < choices.size())
				RequestOpenPath(choices[index].substr(0, choices[index].size() - 2));
		}

		if (m_Mode == EditorMode::EQSQuery)
		{
			RenderEQSQueryEditor(ctx, centerRect, host);
		}
		else if (m_ActiveTab == ViewTab::TreeOutline)
		{
			const float leftW = std::floor(centerRect.W * 0.44f);
			const float rightW = centerRect.W - leftW;
			const Wui::WuiRect leftRect { centerRect.X, centerRect.Y, leftW, centerRect.H };
			const Wui::WuiRect rightRect { centerRect.X + leftW, centerRect.Y, rightW, centerRect.H };

			RenderTreeOutline(ctx, leftRect, host);
			RenderNodeDetails(ctx, rightRect, host);
		}
		else
		{
			RenderBlackboard(ctx, centerRect, host);
		}

		if (m_Mode == EditorMode::BehaviorTree)
		{
			const Wui::WuiRect debuggerRect { rect.X, rect.Y + toolbarH + centerH, rect.W, debuggerH };
			RenderLiveDebugger(ctx, debuggerRect, host);
		}
		// Routing may replace this tree. Finish using its node and board references first.
		if (!m_PendingLinkedAsset.empty())
		{
			const auto path = std::exchange(m_PendingLinkedAsset, {});
			host.OpenBehaviorTreeEditor(path);
		}
	}

	void BehaviorTreeEditorPanel::RenderToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.CardBg, 0.0f);
		Wui::HighlightOutline(ctx, rect, theme.Border, 0.0f, 1.0f);

		float curY = rect.Y + theme.PadSmall;
		const float btnH = 24.0f;
		float leftX = rect.X + theme.Pad;

		if (m_Mode == EditorMode::BehaviorTree)
		{
			// 1. View mode tabs: [节点结构大纲] [黑板变量表]
			const std::string tab1Text = BTTr("toolbar.tab_tree", "Node Outline");
			const float tab1W = std::max(76.0f, ctx.MeasureTextWidth(tab1Text, theme.FontSizeSmall) + 16.0f);
			Wui::WuiTheme tab1Theme = theme;
			if (m_ActiveTab == ViewTab::TreeOutline)
			{
				tab1Theme.ButtonBg = theme.Accent;
				tab1Theme.Border = theme.Accent;
			}
			if (Wui::Button(ctx, Wui::HashId("bt.tb.tab_tree"), { leftX, curY, tab1W, btnH }, tab1Text, tab1Theme))
			{
				m_ActiveTab = ViewTab::TreeOutline;
			}
			leftX += tab1W + 4.0f;

			const std::string tab2Text = BTTr("toolbar.tab_bb", "Blackboard Variables");
			const float tab2W = std::max(76.0f, ctx.MeasureTextWidth(tab2Text, theme.FontSizeSmall) + 16.0f);
			Wui::WuiTheme tab2Theme = theme;
			if (m_ActiveTab == ViewTab::Blackboard)
			{
				tab2Theme.ButtonBg = theme.Accent;
				tab2Theme.Border = theme.Accent;
			}
			if (Wui::Button(ctx, Wui::HashId("bt.tb.tab_bb"), { leftX, curY, tab2W, btnH }, tab2Text, tab2Theme))
			{
				m_ActiveTab = ViewTab::Blackboard;
			}
			leftX += tab2W + 16.0f;
		}

		if (rect.H > 40.0f)
		{
			curY += btnH + theme.PadSmall;
			leftX = rect.X + theme.Pad;
		}
		float rightX = rect.X + rect.W - theme.Pad;

		// Save button
		Wui::WuiTheme saveTheme = theme;
		if (m_Dirty)
		{
			saveTheme.ButtonBg = Wui::WuiColor { 0.15f, 0.45f, 0.25f, 0.95f };
			saveTheme.Border = Wui::WuiColor { 0.25f, 0.85f, 0.45f, 1.0f };
		}
		const std::string saveLabel = BTTr("toolbar.save", "Save");
		const float saveW = std::max(56.0f, ctx.MeasureTextWidth(saveLabel, theme.FontSizeSmall) + 16.0f);
		rightX -= saveW;
		if (Wui::Button(ctx, Wui::HashId("bt.tb.save"), { rightX, curY, saveW, btnH }, saveLabel, saveTheme))
		{
			if (!SaveAsset()) host.Notify(m_StatusFeedback);
		}
		rightX -= 6.0f;

		// Reload button
		const std::string reloadLabel = BTTr("toolbar.reload", "Reload");
		const float reloadW = std::max(56.0f, ctx.MeasureTextWidth(reloadLabel, theme.FontSizeSmall) + 16.0f);
		rightX -= reloadW;
		if (Wui::Button(ctx, Wui::HashId("bt.tb.reload"), { rightX, curY, reloadW, btnH }, reloadLabel, theme))
		{
			ReloadAsset();
		}
		rightX -= 6.0f;

		// In BehaviorTree mode ONLY: Apply button
		if (m_Mode == EditorMode::BehaviorTree)
		{
			Wui::WuiTheme applyTheme = theme;
			applyTheme.ButtonBg = Wui::WuiColor { 0.20f, 0.35f, 0.60f, 0.95f };
			applyTheme.Border = Wui::WuiColor { 0.35f, 0.60f, 0.95f, 1.0f };
			const std::string applyLabel = rect.W < 420.0f ? GameplayDraft::Text("Bind", "绑定") :
				BTTr("toolbar.apply", "Apply to Selected Entity");
			const float applyW = std::min(std::max(0.0f, rightX - leftX), std::max(56.0f, ctx.MeasureTextWidth(applyLabel, theme.FontSizeSmall) + 20.0f));
			rightX -= applyW;
			if (Wui::ButtonEx(ctx, Wui::HashId("bt.tb.apply"), { rightX, curY, applyW, btnH }, applyLabel, applyTheme,
				!host.IsReadOnlyMode() && !m_Dirty && m_Base.Exists && host.GetSelectedEntity().IsValid(), false,
				GameplayDraft::Text("Bind this saved tree to the selection in edit mode.", "在编辑模式将已保存的行为树绑定给当前选中实体。")))
			{
				ApplyToSelected(host);
			}
			rightX -= 12.0f;
		}

		// 3. Middle: Asset logical path or status feedback (strictly bounded within [leftX, rightX])
		const float maxMidW = rightX - leftX - 16.0f;
		if (maxMidW > 50.0f)
		{
			if (!m_StatusFeedback.empty())
			{
				std::string displayMsg = Wui::EllipsizeMiddleToWidth(ctx, m_StatusFeedback, maxMidW, theme.FontSizeSmall);
				Wui::Label(ctx, { leftX, curY + 5.0f }, displayMsg.c_str(), theme.Accent, theme.FontSizeSmall);
				Wui::Tooltip(ctx, { leftX, curY, maxMidW, btnH }, m_StatusFeedback);
			}
			else
			{
				std::string pathText = m_LogicalPath;
				if (m_Dirty) pathText += " *";
				std::string displayPath = Wui::EllipsizeMiddleToWidth(ctx, pathText, maxMidW, theme.FontSizeSmall);
				Wui::WuiColor pathColor = m_Dirty ? theme.Warning : theme.TextMuted;
				Wui::Label(ctx, { leftX, curY + 5.0f }, displayPath.c_str(), pathColor, theme.FontSizeSmall);
				Wui::Tooltip(ctx, { leftX, curY, maxMidW, btnH }, pathText);
			}
		}
	}

	void BehaviorTreeEditorPanel::RenderTreeOutline(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);
		Wui::HighlightOutline(ctx, rect, theme.Border, 0.0f, 1.0f);

		const Wui::WuiRect headRect { rect.X, rect.Y, rect.W, 28.0f };
		Wui::PanelBackground(ctx, headRect, theme.CardBg, 0.0f);
		Wui::HighlightOutline(ctx, headRect, theme.Border, 0.0f, 1.0f);
		Wui::Label(ctx, { rect.X + 8.0f, rect.Y + 6.0f }, BTTr("outline.title", "Tree Hierarchy"), theme.Accent, theme.FontSizeSmall);

		std::string countStr = BTFmt("outline.node_count", "{count} Nodes", {{"count", std::to_string(m_Nodes.size())}});
		const float countW = ctx.MeasureTextWidth(countStr, theme.FontSizeSmall);
		Wui::Label(ctx, { rect.X + rect.W - countW - 12.0f, rect.Y + 6.0f }, countStr.c_str(), theme.TextMuted, theme.FontSizeSmall);

		const float toolBtnW = (rect.W - 22.0f) / 3.0f;
		float toolY = rect.Y + 30.0f;
		float toolX = rect.X + 8.0f;

		const std::string addSelStr = BTTr("outline.add_sel", "+ Selector");
		Wui::WuiTheme selTheme = theme;
		selTheme.ButtonBg = NodeKindToColor(BTNodeKind::Selector);
		if (Wui::Button(ctx, Wui::HashId("bt.add_quick.sel"), { toolX, toolY, toolBtnW, 22.0f }, addSelStr, selTheme))
		{
			AddChildNode(m_SelectedNodeId != 0 ? m_SelectedNodeId : 1, BTNodeKind::Selector);
		}
		Wui::Tooltip(ctx, { toolX, toolY, toolBtnW, 22.0f }, BTTr("outline.tip_sel", "Add child Selector node (first child succeeds -> success)"));
		toolX += toolBtnW + 3.0f;

		const std::string addSeqStr = BTTr("outline.add_seq", "+ Sequence");
		Wui::WuiTheme seqTheme = theme;
		seqTheme.ButtonBg = NodeKindToColor(BTNodeKind::Sequence);
		if (Wui::Button(ctx, Wui::HashId("bt.add_quick.seq"), { toolX, toolY, toolBtnW, 22.0f }, addSeqStr, seqTheme))
		{
			AddChildNode(m_SelectedNodeId != 0 ? m_SelectedNodeId : 1, BTNodeKind::Sequence);
		}
		Wui::Tooltip(ctx, { toolX, toolY, toolBtnW, 22.0f }, BTTr("outline.tip_seq", "Add child Sequence node (first child fails -> failure)"));
		toolX += toolBtnW + 3.0f;

		const std::string addParStr = BTTr("outline.add_par", "+ Parallel");
		Wui::WuiTheme parTheme = theme;
		parTheme.ButtonBg = NodeKindToColor(BTNodeKind::Parallel);
		if (Wui::Button(ctx, Wui::HashId("bt.add_quick.par"), { toolX, toolY, toolBtnW, 22.0f }, addParStr, parTheme))
		{
			AddChildNode(m_SelectedNodeId != 0 ? m_SelectedNodeId : 1, BTNodeKind::Parallel);
		}
		Wui::Tooltip(ctx, { toolX, toolY, toolBtnW, 22.0f }, BTTr("outline.tip_par", "Add child Parallel node (runs children concurrently)"));

		toolY += 26.0f;
		toolX = rect.X + 8.0f;

		const std::string addDecStr = BTTr("outline.add_dec", "+ Decorator");
		Wui::WuiTheme decTheme = theme;
		decTheme.ButtonBg = NodeKindToColor(BTNodeKind::Decorator);
		if (Wui::Button(ctx, Wui::HashId("bt.add_quick.dec"), { toolX, toolY, toolBtnW, 22.0f }, addDecStr, decTheme))
		{
			AddChildNode(m_SelectedNodeId != 0 ? m_SelectedNodeId : 1, BTNodeKind::Decorator);
		}
		Wui::Tooltip(ctx, { toolX, toolY, toolBtnW, 22.0f }, BTTr("outline.tip_dec", "Add child Decorator node (observes blackboard & controls flow)"));
		toolX += toolBtnW + 3.0f;

		const std::string addCndStr = BTTr("outline.add_cnd", "+ Condition");
		Wui::WuiTheme cndTheme = theme;
		cndTheme.ButtonBg = NodeKindToColor(BTNodeKind::Condition);
		if (Wui::Button(ctx, Wui::HashId("bt.add_quick.cnd"), { toolX, toolY, toolBtnW, 22.0f }, addCndStr, cndTheme))
		{
			AddChildNode(m_SelectedNodeId != 0 ? m_SelectedNodeId : 1, BTNodeKind::Condition);
		}
		Wui::Tooltip(ctx, { toolX, toolY, toolBtnW, 22.0f }, BTTr("outline.tip_cnd", "Add child Condition node (evaluates boolean predicate)"));
		toolX += toolBtnW + 3.0f;

		const std::string addActStr = BTTr("outline.add_act", "+ Action");
		Wui::WuiTheme actTheme = theme;
		actTheme.ButtonBg = NodeKindToColor(BTNodeKind::Action);
		if (Wui::Button(ctx, Wui::HashId("bt.add_quick.act"), { toolX, toolY, toolBtnW, 22.0f }, addActStr, actTheme))
		{
			AddChildNode(m_SelectedNodeId != 0 ? m_SelectedNodeId : 1, BTNodeKind::Action);
		}
		Wui::Tooltip(ctx, { toolX, toolY, toolBtnW, 22.0f }, BTTr("outline.tip_act", "Add child Action node (executes behavior task)"));

		float listY = rect.Y + 84.0f;

		if (m_Nodes.empty())
		{
			float emptyY = rect.Y + 70.0f;
			Wui::Label(ctx, { rect.X + 16.0f, emptyY }, BTTr("outline.empty", "Tree has no nodes"), theme.TextMuted, theme.FontSizeSmall);
			emptyY += 26.0f;
			Wui::WuiTheme addRootTheme = theme;
			addRootTheme.ButtonBg = NodeKindToColor(BTNodeKind::Selector);
			if (Wui::Button(ctx, Wui::HashId("bt.add_root_sel"), { rect.X + 16.0f, emptyY, rect.W - 32.0f, 26.0f }, BTTr("outline.add_root_sel", "+ Create Root (Selector)"), addRootTheme))
			{
				AddChildNode(0, BTNodeKind::Selector);
			}
			emptyY += 32.0f;
			Wui::WuiTheme addRootSeqTheme = theme;
			addRootSeqTheme.ButtonBg = NodeKindToColor(BTNodeKind::Sequence);
			if (Wui::Button(ctx, Wui::HashId("bt.add_root_seq"), { rect.X + 16.0f, emptyY, rect.W - 32.0f, 26.0f }, BTTr("outline.add_root_seq", "+ Create Root (Sequence)"), addRootSeqTheme))
			{
				AddChildNode(0, BTNodeKind::Sequence);
			}
			return;
		}

		std::vector<uint32_t> rootNodes = GetChildren(0);
		if (rootNodes.empty() && !m_Nodes.empty())
		{
			rootNodes.push_back(m_Nodes[0].Id);
		}

		const float listH = std::max(0.0f, rect.Y + rect.H - listY);
		if (listH <= 0) return;
		const float contentH = static_cast<float>(m_Nodes.size()) * 38.0f;
		const float rail = contentH > listH ? 12.0f : 0.0f;
		const Wui::WuiRect list { rect.X, listY, std::max(0.0f, rect.W - rail), listH };
		auto& offset = ctx.Persist<float>(Wui::HashId(("bt.outline.offset." + m_LogicalPath).c_str()), 0);
		if (rail > 0)
			Wui::ScrollBar(ctx, Wui::HashId("bt.outline.bar"), { list.X + list.W, list.Y, rail, listH },
				contentH, listH, offset, theme, false);
		Wui::BeginScrollArea(ctx, list, contentH, offset, theme, Wui::HashId("bt.outline.scroll"));
		listY -= offset;
		const Wui::WuiRect content { list.X, listY, list.W, contentH };
		for (uint32_t rootId : rootNodes)
			RenderNodeCard(ctx, rootId, 0, listY, content, host);
		Wui::EndScrollArea(ctx);
	}

	void BehaviorTreeEditorPanel::RenderNodeCard(Wui::WuiContext& ctx, uint32_t nodeId, int depth, float& curY, const Wui::WuiRect& rect, PanelHost& host)
	{
		BTNodeDesc* node = FindNode(nodeId);
		if (!node) return;

		const Wui::WuiTheme& theme = host.Theme();
		const float indent = std::min(static_cast<float>(depth) * 20.0f, std::max(0.0f, rect.W - 212));
		const float cardX = rect.X + 8.0f + indent;
		const float cardW = rect.W - 16.0f - indent;
		const float cardH = 34.0f;

		if (curY + cardH > rect.Y + rect.H)
			return;

		const Wui::WuiRect cardRect { cardX, curY, cardW, cardH };

		bool isNodeRunning = false;
		Entity selectedEnt = host.GetSelectedEntity();
		if (selectedEnt.IsValid() && selectedEnt.HasComponent<BehaviorTreeComponent>())
		{
			auto& bt = selectedEnt.GetComponent<BehaviorTreeComponent>();
			const auto run = Gameplay::BehaviorTreeSystem::Inspect(*selectedEnt.GetScene(), static_cast<entt::entity>(selectedEnt));
			if (bt.Enabled && !m_Dirty && run.TreePath == m_LogicalPath && run.RunningNode == nodeId && run.Status == BehaviorStatus::Running)
			{
				isNodeRunning = true;
			}
		}

		bool isSelected = (m_SelectedNodeId == nodeId);

		Wui::WuiColor bg = isSelected ? Wui::WuiColor { 0.22f, 0.28f, 0.38f, 0.95f } : theme.CardBg;
		Wui::PanelBackground(ctx, cardRect, bg, theme.Radius);

		if (isNodeRunning)
		{
			Wui::HighlightOutline(ctx, cardRect, Wui::WuiColor { 1.0f, 0.85f, 0.20f, 1.0f }, theme.Radius, 2.0f);
		}
		else if (isSelected)
		{
			Wui::HighlightOutline(ctx, cardRect, theme.Accent, theme.Radius, 1.5f);
		}
		else
		{
			Wui::HighlightOutline(ctx, cardRect, theme.Border, theme.Radius, 1.0f);
		}

		const float opBtnW = std::clamp((cardW - 52) / 4, 0.0f, 20.0f);
		float opBtnX = cardX + cardW - opBtnW * 4 - 8;
		const Wui::WuiRect selectRect { cardX, curY, std::max(0.0f, opBtnX - cardX - 4), cardH };
		if (PanelTargets::Action(ctx, "behavior.node." + std::to_string(nodeId), selectRect,
			node->Title, theme, true, PanelTargets::Id(m_LogicalPath + "/" + node->Title), "tree-item").Activated)
			m_SelectedNodeId = nodeId;

		const bool showBadge = selectRect.W >= 96;
		if (showBadge)
		{
			const Wui::WuiRect badgeRect { cardX + 4.0f, curY + 6.0f, 38.0f, 22.0f };
			Wui::PanelBackground(ctx, badgeRect, NodeKindToColor(node->Kind), theme.Radius);
			Wui::Label(ctx, { cardX + 11.0f, curY + 9.0f }, NodeKindToBadge(node->Kind), Wui::WuiColor { 1.0f, 1.0f, 1.0f, 1.0f }, theme.FontSizeSmall);
		}
		const float titleX = cardX + (showBadge ? 48 : 4);
		const float titleW = std::max(0.0f, opBtnX - titleX - 4);
		std::string titleStr = node->Title;
		if (isNodeRunning) titleStr += BTTr("card.running_suffix", " [RUNNING]");
		Wui::WuiColor titleColor = isNodeRunning ? Wui::WuiColor { 1.0f, 0.85f, 0.20f, 1.0f } : (isSelected ? theme.Accent : theme.Text);

		std::string subStr;
		if (node->Kind == BTNodeKind::Condition && !node->ConditionType.empty())
		{
			subStr = BTTr("card.pred_prefix", "Pred: ") + node->ConditionType + " (" + std::to_string(static_cast<int>(node->FloatParam)) + ")";
		}
		else if (node->Kind == BTNodeKind::Action && !node->ActionType.empty())
		{
			subStr = BTTr("card.act_prefix", "Act: ") + node->ActionType;
			if (!node->StringParam.empty()) subStr += " [\"" + node->StringParam + "\"]";
		}
		Wui::LiteralLabel(ctx, { titleX, curY + 1, titleW, subStr.empty() ? 32.0f : 16.0f },
			titleStr, titleColor, theme.FontSizeSmall);
		if (!subStr.empty())
			Wui::LiteralLabel(ctx, { titleX, curY + 17, titleW, 16 }, subStr, theme.TextMuted, theme.FontSizeSmall);

		Wui::WuiTheme opTheme = theme;
		opTheme.FontSizeSmall = 10;

		if (Wui::Button(ctx, Wui::HashId((std::string("bt.node.add.") + std::to_string(nodeId)).c_str()), { opBtnX, curY + 7.0f, opBtnW, 20.0f }, "+", opTheme))
		{
			AddChildNode(nodeId, BTNodeKind::Action);
		}
		Wui::Tooltip(ctx, { opBtnX, curY + 7.0f, opBtnW, 20.0f }, BTTr("card.tip_add_child", "Add Child Action"));
		opBtnX += opBtnW + 2.0f;

		if (Wui::Button(ctx, Wui::HashId((std::string("bt.node.up.") + std::to_string(nodeId)).c_str()), { opBtnX, curY + 7.0f, opBtnW, 20.0f }, "^", opTheme))
		{
			MoveNodeUp(nodeId);
		}
		Wui::Tooltip(ctx, { opBtnX, curY + 7.0f, opBtnW, 20.0f }, BTTr("card.tip_move_up", "Move Priority Up"));
		opBtnX += opBtnW + 2.0f;

		if (Wui::Button(ctx, Wui::HashId((std::string("bt.node.dn.") + std::to_string(nodeId)).c_str()), { opBtnX, curY + 7.0f, opBtnW, 20.0f }, "v", opTheme))
		{
			MoveNodeDown(nodeId);
		}
		Wui::Tooltip(ctx, { opBtnX, curY + 7.0f, opBtnW, 20.0f }, BTTr("card.tip_move_down", "Move Priority Down"));
		opBtnX += opBtnW + 2.0f;

		if (Wui::Button(ctx, Wui::HashId((std::string("bt.node.del.") + std::to_string(nodeId)).c_str()), { opBtnX, curY + 7.0f, opBtnW, 20.0f }, "x", opTheme))
		{
			DeleteNode(nodeId);
			return;
		}
		Wui::Tooltip(ctx, { opBtnX, curY + 7.0f, opBtnW, 20.0f }, BTTr("card.tip_delete", "Delete Node"));

		curY += cardH + 4.0f;

		std::vector<uint32_t> children = GetChildren(nodeId);
		for (uint32_t childId : children)
		{
			RenderNodeCard(ctx, childId, depth + 1, curY, rect, host);
		}
	}

	void BehaviorTreeEditorPanel::RenderNodeDetails(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.CardBg, 0.0f);
		Wui::HighlightOutline(ctx, rect, theme.Border, 0.0f, 1.0f);

		const Wui::WuiRect headRect { rect.X, rect.Y, rect.W, 28.0f };
		Wui::PanelBackground(ctx, headRect, theme.PanelBg, 0.0f);
		Wui::HighlightOutline(ctx, headRect, theme.Border, 0.0f, 1.0f);
		Wui::Label(ctx, { rect.X + 8.0f, rect.Y + 6.0f }, BTTr("details.title", "Node Details"), theme.Accent, theme.FontSizeSmall);

		if (m_Nodes.empty())
		{
			Wui::Label(ctx, { rect.X + 16.0f, rect.Y + 48.0f }, BTTr("details.empty_tree", "The behavior tree has no nodes. Click [+ Create Root] on the left or use the quick actions above."), theme.TextMuted, theme.FontSizeSmall);
			return;
		}

		BTNodeDesc* node = FindNode(m_SelectedNodeId);
		if (!node)
		{
			Wui::Label(ctx, { rect.X + 16.0f, rect.Y + 48.0f }, BTTr("details.select_hint", "Select a node in the outline on the left to edit its properties"), theme.TextMuted, theme.FontSizeSmall);
			return;
		}

		float startX = rect.X + 16.0f;
		float curY = rect.Y + 38.0f;
		float fieldW = rect.W - 32.0f;
		float labelW = std::clamp(fieldW * 0.35f, 105.0f, 140.0f);
		float inputW = fieldW - labelW;

		std::string idText = BTFmt("details.id_format", "Node ID: #{id} | Parent ID: #{parentId}", {{"id", std::to_string(node->Id)}, {"parentId", std::to_string(node->ParentId)}});
		Wui::Label(ctx, { startX, curY }, idText.c_str(), theme.Accent, theme.FontSizeSmall);
		curY += 24.0f;

		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, BTTr("details.label_title", "Title:"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 6.0f);
		if (EditDraftText(ctx, Wui::HashId((std::string("bt.det.title.") + std::to_string(node->Id)).c_str()), { startX + labelW, curY, inputW, 24.0f }, node->Title, theme))
		{
			MarkDirty();
		}
		curY += 28.0f;

		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, BTTr("details.label_desc", "Description:"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 6.0f);
		if (EditDraftText(ctx, Wui::HashId((std::string("bt.det.desc.") + std::to_string(node->Id)).c_str()), { startX + labelW, curY, inputW, 24.0f }, node->Description, theme))
		{
			MarkDirty();
		}
		curY += 32.0f;

		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, BTTr("details.label_kind", "Kind:"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 6.0f);
		float kindBtnW = (inputW - 12.0f) / 4.0f;
		float kindX = startX + labelW;

		auto renderKindBtn = [&](BTNodeKind k, const char* name, Wui::WuiId btnId)
		{
			Wui::WuiTheme kTheme = theme;
			if (node->Kind == k)
			{
				kTheme.ButtonBg = NodeKindToColor(k);
				kTheme.Border = Wui::WuiColor { 1.0f, 1.0f, 1.0f, 1.0f };
			}
			if (Wui::Button(ctx, btnId, { kindX, curY, kindBtnW, 24.0f }, name, kTheme))
			{
				node->Kind = k;
				if (k == BTNodeKind::Condition && node->ConditionType.empty())
				{
					node->ConditionType = "HasTarget";
				}
				else if (k == BTNodeKind::Action && node->ActionType.empty())
				{
					node->ActionType = "Wait";
					node->FloatParam = 2.0f;
				}
				MarkDirty();
			}
			kindX += kindBtnW + 4.0f;
		};

		std::string kSelStr = BTTr("kind.selector", "Selector");
		std::string kSeqStr = BTTr("kind.sequence", "Sequence");
		std::string kCndStr = BTTr("kind.condition", "Condition");
		std::string kActStr = BTTr("kind.action", "Action");
		renderKindBtn(BTNodeKind::Selector, kSelStr.c_str(), Wui::HashId((std::string("bt.det.k_sel.") + std::to_string(node->Id)).c_str()));
		renderKindBtn(BTNodeKind::Sequence, kSeqStr.c_str(), Wui::HashId((std::string("bt.det.k_seq.") + std::to_string(node->Id)).c_str()));
		renderKindBtn(BTNodeKind::Condition, kCndStr.c_str(), Wui::HashId((std::string("bt.det.k_cnd.") + std::to_string(node->Id)).c_str()));
		renderKindBtn(BTNodeKind::Action, kActStr.c_str(), Wui::HashId((std::string("bt.det.k_act.") + std::to_string(node->Id)).c_str()));
		curY += 34.0f;

		if (node->Kind == BTNodeKind::Condition)
		{
			static const std::vector<std::string> kConditionTypes = {
				"HasTarget",
				"TargetInRange",
				"HealthBelow",
				"HealthAbove",
				"TimerElapsed",
				"BlackboardTagEquals",
				"BlackboardValueGreater",
				"BlackboardValueLess",
				"ScriptCondition",
				"Custom"
			};

			const bool isCustom = (node->ConditionType == "Custom");
			const float cardH = isCustom ? 145.0f : 125.0f;
			const Wui::WuiRect condCard { startX, curY, fieldW, cardH };
			Wui::PanelBackground(ctx, condCard, Wui::WuiColor { 0.12f, 0.25f, 0.18f, 0.85f }, theme.Radius);
			Wui::HighlightOutline(ctx, condCard, Wui::WuiColor { 0.25f, 0.70f, 0.35f, 1.0f }, theme.Radius, 1.0f);

			float cardY = curY + 8.0f;
			Wui::Label(ctx, { startX + 8.0f, cardY }, BTTr("condition.card_title", "Condition Predicate"), theme.Success, theme.FontSizeSmall);
			cardY += 24.0f;

			int condIdx = -1;
			for (size_t i = 0; i < kConditionTypes.size(); ++i)
			{
				if (kConditionTypes[i] == node->ConditionType)
				{
					condIdx = static_cast<int>(i);
					break;
				}
			}
			if (condIdx < 0)
			{
				condIdx = static_cast<int>(kConditionTypes.size() - 1); // Custom
			}

			const std::vector<std::string> conditionLabels = {
				BTTr("cnd.type.has_target", "存在感知目标 (HasTarget)"),
				BTTr("cnd.type.target_in_range", "目标在攻击距离内 (TargetInRange)"),
				BTTr("cnd.type.health_below", "生命值低于阈值 (HealthBelow)"),
				BTTr("cnd.type.health_above", "生命值高于阈值 (HealthAbove)"),
				BTTr("cnd.type.timer_elapsed", "定时器计时结束 (TimerElapsed)"),
				BTTr("cnd.type.tag_equals", "黑板整型标签等于 (BlackboardTagEquals)"),
				BTTr("cnd.type.val_greater", "黑板数值大于 (BlackboardValueGreater)"),
				BTTr("cnd.type.val_less", "黑板数值小于 (BlackboardValueLess)"),
				BTTr("cnd.type.script", "自定义脚本条件 (ScriptCondition)"),
				BTTr("cnd.type.custom", "自定义扩展条件 (Custom)")
			};

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.label_type", "条件类型:"), theme.Text, theme.FontSizeSmall);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.cnd.combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "", conditionLabels, condIdx, theme))
			{
				if (condIdx >= 0 && condIdx < static_cast<int>(kConditionTypes.size()))
				{
					node->ConditionType = kConditionTypes[static_cast<size_t>(condIdx)];
					if (node->ConditionType == "ScriptCondition" && node->StringParam.empty())
					{
						node->StringParam = "assets/scripts/ai/conditions/SampleCustomCondition.luau";
					}
					MarkDirty();
				}
			}
			cardY += 28.0f;

			if (node->ConditionType == "ScriptCondition")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.label_script", "Script:"), theme.Text, theme.FontSizeSmall);
				const float btnW = 100.0f;
				const float scriptInputW = std::max(80.0f, inputW - 16.0f - btnW - 6.0f);

				Editor::AssetFieldOptions script;
				script.Extensions = ".lua|.luau";
				script.Enabled = !host.IsReadOnlyMode();
				script.Owner = m_LogicalPath + "/cnd/" + std::to_string(node->Id);
				script.Tooltip = BTTr("condition.script_tip", "Implement a boolean predicate in Evaluate(ctx).");
				if (Editor::AssetReferenceField(ctx, Wui::HashId(("bt.cnd.script_combo." + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, scriptInputW, 22.0f }, BTTr("action.script_selection", "Select a script"),
					node->StringParam, script, host))
					MarkDirty();

				if (Wui::ActionButton(ctx, Wui::HashId((std::string("bt.cnd.open_script.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW + scriptInputW + 6.0f, cardY, btnW, 22.0f }, BTTr("condition.btn_open_script", "[</>] 编辑脚本"), theme, script.Enabled))
				{
					if (node->StringParam.empty())
					{
						node->StringParam = "assets/scripts/ai/conditions/SampleCustomCondition.luau";
						MarkDirty();
					}
					EnsureScriptFileExists(node->StringParam, ScriptTemplateKind::Condition);
					host.OpenScriptEditor(node->StringParam);
					m_StatusFeedback = BTTr("action.opened_script", "已在脚本编辑器中打开：") + node->StringParam;
				}
				cardY += 26.0f;
				Wui::Label(ctx, { startX + labelW, cardY }, BTTr("condition.script_tip", "Tip: implement boolean predicate in Luau Evaluate(ctx)"), theme.TextMuted, theme.FontSizeSmall);
			}
			else if (node->ConditionType == "Custom")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.custom_name", "Custom Name:"), theme.Text, theme.FontSizeSmall);
				if (EditDraftText(ctx, Wui::HashId((std::string("bt.cnd.custom_name.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->ConditionType, theme))
				{
					MarkDirty();
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.float_param", "Float Param:"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.cnd.param.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, 1.0f, -9999.0f, 9999.0f, theme))
				{
					MarkDirty();
				}
			}
			else if (node->ConditionType == "HasTarget")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.target_desc", "Target Check:"), theme.Text, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, BTTr("condition.target_hint", "Asserts TargetEntity is valid or TargetPos is reachable"), theme.TextMuted, theme.FontSizeSmall);
			}
			else
			{
				float speed = 1.0f;
				float minVal = 0.0f;
				float maxVal = 9999.0f;

				std::string pStr = BTTr("condition.param_float", "浮点参数 (Float):");
				std::string hStr = BTTr("condition.param_hint", "当数值满足比较条件时通过");
				const char* paramLabel = pStr.c_str();
				const char* hintStr = hStr.c_str();
				if (node->ConditionType == "HealthBelow")
				{
					pStr = BTTr("condition.hp_below", "Health Below (<):");
					hStr = BTTr("condition.hp_below_hint", "Passes when health or blackboard value is below threshold");
					paramLabel = pStr.c_str(); hintStr = hStr.c_str();
				}
				else if (node->ConditionType == "HealthAbove")
				{
					pStr = BTTr("condition.hp_above", "Health Above (>):");
					hStr = BTTr("condition.hp_above_hint", "Passes when health or blackboard value is above threshold");
					paramLabel = pStr.c_str(); hintStr = hStr.c_str();
				}
				else if (node->ConditionType == "TargetInRange")
				{
					pStr = BTTr("condition.target_in_range", "Target Distance (m):");
					hStr = BTTr("condition.target_in_range_hint", "Passes when actual distance to target is below threshold");
					paramLabel = pStr.c_str(); hintStr = hStr.c_str();
					speed = 0.5f;
				}
				else if (node->ConditionType == "TimerElapsed")
				{
					pStr = BTTr("condition.timer_timeout", "Timer Timeout (s):");
					hStr = BTTr("condition.timer_hint", "Passes when execution timer reaches this duration");
					paramLabel = pStr.c_str(); hintStr = hStr.c_str();
					speed = 0.1f;
					maxVal = 3600.0f;
				}
				else if (node->ConditionType == "BlackboardTagEquals")
				{
					pStr = BTTr("condition.tag_equals", "Tag ID (==):");
					hStr = BTTr("condition.tag_equals_hint", "Passes when blackboard integer tag equals this value");
					paramLabel = pStr.c_str(); hintStr = hStr.c_str();
				}
				else if (node->ConditionType == "BlackboardValueGreater")
				{
					pStr = BTTr("condition.val_greater", "Blackboard Value (>):");
					hStr = BTTr("condition.val_greater_hint", "Passes when blackboard float value is greater than threshold");
					paramLabel = pStr.c_str(); hintStr = hStr.c_str();
					minVal = -9999.0f;
				}
				else if (node->ConditionType == "BlackboardValueLess")
				{
					pStr = BTTr("condition.val_less", "Blackboard Value (<):");
					hStr = BTTr("condition.val_less_hint", "Passes when blackboard float value is less than threshold");
					paramLabel = pStr.c_str(); hintStr = hStr.c_str();
					minVal = -9999.0f;
				}

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, paramLabel, theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.cnd.param.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, speed, minVal, maxVal, theme))
				{
					MarkDirty();
				}
				cardY += 26.0f;
				Wui::Label(ctx, { startX + labelW, cardY }, hintStr, theme.TextMuted, theme.FontSizeSmall);
			}

			curY += cardH + 12.0f;
		}
		else if (node->Kind == BTNodeKind::Action)
		{
			static const std::vector<std::string> kActionTypes = {
				"Wait",
				"Patrol",
				"MoveToTarget",
				"SeekSmartObject",
				"UseSmartObject",
				"RunEQSQuery",
				"MoveToEQSPosition",
				"ExecuteEQSTacticalAction",
				"SetBlackboardValue",
				"IncrementBlackboardValue",
				"SetBlackboardTag",
				"ResetTimer",
				"ScriptAction",
				"Custom"
			};

			if (node->ActionType == "FindTacticalCover")
			{
				node->ActionType = "RunEQSQuery";
				MarkDirty();
			}
			const bool isEqsAction = (node->ActionType == "RunEQSQuery" ||
			                          node->ActionType == "MoveToEQSPosition" ||
			                          node->ActionType == "ExecuteEQSTacticalAction");
			const bool hasExtraRow = (node->ActionType == "SeekSmartObject" || node->ActionType == "Custom");
			const float cardH = isEqsAction
				? (m_EQSPreview.ConfigTab == 0 ? 385.0f : (365.0f + std::min(6, (int)m_EQSPreview.PipelineTests.size()) * 26.0f))
				: (hasExtraRow ? 175.0f : 125.0f);
			const Wui::WuiRect actCard { startX, curY, fieldW, cardH };
			Wui::PanelBackground(ctx, actCard, Wui::WuiColor { 0.28f, 0.18f, 0.10f, 0.85f }, theme.Radius);
			Wui::HighlightOutline(ctx, actCard, Wui::WuiColor { 0.85f, 0.50f, 0.15f, 1.0f }, theme.Radius, 1.0f);

			float cardY = curY + 8.0f;
			if (isEqsAction)
			{
				Wui::Label(ctx, { startX + 8.0f, cardY }, BTTr("action.eqs_card_title", "EQS Spatial Decision"), theme.Warning, theme.FontSizeSmall);
			}
			else
			{
				Wui::Label(ctx, { startX + 8.0f, cardY }, BTTr("action.card_title", "Action Execution"), theme.Warning, theme.FontSizeSmall);
			}
			cardY += 24.0f;

			int actIdx = -1;
			for (size_t i = 0; i < kActionTypes.size(); ++i)
			{
				if (kActionTypes[i] == node->ActionType)
				{
					actIdx = static_cast<int>(i);
					break;
				}
			}
			if (actIdx < 0)
			{
				actIdx = static_cast<int>(kActionTypes.size() - 1); // Custom
			}

			const std::vector<std::string> actionLabels = {
				BTTr("act.type.wait", "原地等待 (Wait)"),
				BTTr("act.type.patrol", "沿路点巡逻 (Patrol)"),
				BTTr("act.type.move_to_target", "向目标寻路移动 (MoveToTarget)"),
				BTTr("act.type.seek_smart_object", "搜寻智能对象 (SeekSmartObject)"),
				BTTr("act.type.use_smart_object", "使用智能对象交互 (UseSmartObject)"),
				BTTr("act.type.run_eqs", "执行 EQS 空间决策查询 (RunEQSQuery)"),
				BTTr("act.type.move_to_eqs", "寻路导航至 EQS 目标点 (MoveToEQSPosition)"),
				BTTr("act.type.execute_eqs", "EQS 战术机动与导航动作 (ExecuteEQSTacticalAction)"),
				BTTr("act.type.set_bb_val", "写入黑板数值 (SetBlackboardValue)"),
				BTTr("act.type.inc_bb_val", "累加黑板数值 (IncrementBlackboardValue)"),
				BTTr("act.type.set_bb_tag", "写入黑板标签 (SetBlackboardTag)"),
				BTTr("act.type.reset_timer", "重置状态定时器 (ResetTimer)"),
				BTTr("act.type.script", "自定义脚本动作 (ScriptAction)"),
				BTTr("act.type.custom", "自定义扩展动作 (Custom)")
			};

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.label_type", "动作类型:"), theme.Text, theme.FontSizeSmall);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.act.combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "", actionLabels, actIdx, theme))
			{
				if (actIdx >= 0 && actIdx < static_cast<int>(kActionTypes.size()))
				{
					node->ActionType = kActionTypes[static_cast<size_t>(actIdx)];
					if (node->ActionType == "ScriptAction" && node->StringParam.empty())
					{
						node->StringParam = "assets/scripts/ai/actions/SampleCustomAction.luau";
					}
					MarkDirty();
				}
			}
			cardY += 26.0f;

			if (isEqsAction)
			{
				std::string hintHolder;
				const char* actRoleHint = "";
				if (node->ActionType == "RunEQSQuery")
				{
					hintHolder = BTTr("action.eqs_hint_query", "纯查询模式: 仅解算最佳掩体点并写回黑板，不执行寻路，供后续决策节点使用");
					actRoleHint = hintHolder.c_str();
				}
				else if (node->ActionType == "MoveToEQSPosition")
				{
					hintHolder = BTTr("action.eqs_hint_move", "寻路追随模式: 周期性向黑板中的 TargetPos 执行寻路导航");
					actRoleHint = hintHolder.c_str();
				}
				else if (node->ActionType == "ExecuteEQSTacticalAction")
				{
					hintHolder = BTTr("action.eqs_hint_tactical", "战术综合机动: 边移动边解算，异步求解最佳掩体点并自动导航");
					actRoleHint = hintHolder.c_str();
				}

				if (actRoleHint[0] != '\\0')
				{
					Wui::Label(ctx, { startX + labelW, cardY }, actRoleHint, theme.Warning, theme.FontSizeSmall);
					cardY += 22.0f;
				}

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_arch_label", "系统架构:"), theme.Accent, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, BTTr("action.eqs_arch_desc", "EnvQueryManager 异步多准则空间加权评分管线"), theme.TextMuted, theme.FontSizeSmall);
				cardY += 24.0f;

				const std::vector<std::string> eqsConfigTabs = {
					BTTr("action.eqs_tab_asset", "资产引用 (.weqs)"),
					BTTr("action.eqs_tab_rules", "战术规则堆栈")
				};
				int tabIdx = std::clamp(static_cast<int>(m_EQSPreview.ConfigTab), 0, 1);
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_cfg_mode", "配置模式:"), theme.Accent, theme.FontSizeSmall);
				if (Wui::Segmented(ctx, Wui::HashId((std::string("bt.act.eqs_tabs.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, eqsConfigTabs, tabIdx, theme))
				{
					m_EQSPreview.ConfigTab = static_cast<uint8_t>(tabIdx);
				}
				cardY += 26.0f;

				if (m_EQSPreview.ConfigTab == 0)
				{
					const auto eqsLabel = BTTr("action.eqs_weqs_label", "EQS asset (.weqs):");
					Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, eqsLabel, theme.Accent, theme.FontSizeSmall);
					const float pickComboW = inputW - 16.0f - 110.0f;
					Editor::AssetFieldOptions eqs;
					eqs.Extensions = ".weqs|.weqsquery";
					eqs.AllowEngine = false; // EQSAsset::GetOrLoad only resolves project paths.
					eqs.Enabled = !host.IsReadOnlyMode();
					eqs.Owner = m_LogicalPath + "/" + node->ActionType + "/" + std::to_string(node->Id);
					eqs.EmptyLabel = BTTr("action.eqs_weqs_none", "(None)");
					eqs.Tooltip = BTTr("action.eqs_asset_tip", "Share an EQS query between behavior trees.");
					eqs.ValidateCommit = [&](const std::string& path) {
						EQS::EQSAsset loaded;
						return path.empty() || loaded.LoadFromFile(ResolvePhysicalPath(path).string());
					};
					if (Editor::AssetReferenceField(ctx, Wui::HashId(("bt.act.eqs_pick_combo." + std::to_string(node->Id)).c_str()),
						{ startX + labelW, cardY, pickComboW, 22.0f }, eqsLabel, node->StringParam, eqs, host))
					{
						m_EQSPreview.Evaluated = false;
						MarkDirty();
					}
					std::string weqsPath = node->StringParam;

					if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.btn_open_weqs_edit.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW + pickComboW + 6.0f, cardY, 104.0f, 22.0f }, BTTr("action.eqs_open_weqs", "[打开资产]"), theme))
					{
						if (!weqsPath.empty())
							m_PendingLinkedAsset = weqsPath;
						else
							m_StatusFeedback = BTTr("action.eqs_no_asset", "未选择 EQS 查询资产 (.weqs)。");
					}
					cardY += 28.0f;

					const float opBtnW = (inputW - 16.0f - 8.0f) * 0.5f;
					if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.eqs_btn_export.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW, cardY, opBtnW, 22.0f }, BTTr("action.eqs_export_weqs", "导出为独立 .weqs"), theme))
					{
						if (weqsPath.empty())
							weqsPath = "ai/" + m_AssetName + "_Query.weqs";
						const auto phys = ResolvePhysicalPath(weqsPath);
						EQS::EQSAsset exportAsset;
						exportAsset.Name = m_AssetName + "_Query";
						WriteQueryPreview(m_EQSPreview, exportAsset);
						std::string error;
						std::error_code ec;
						if (std::filesystem::exists(phys, ec) || ec || !exportAsset.SaveToFile(phys.string(), &error))
						{
							m_StatusFeedback = GameplayDraft::Text("Export needs a new writable path. ", "导出需要新的可写路径。 ") + weqsPath + " " + error;
							return;
						}
						node->StringParam = weqsPath;
						MarkDirty();
						m_StatusFeedback = BTTr("action.eqs_export_success", "已成功导出 EQS 资产：") + weqsPath;
					}

					const std::string impWeqsStr = BTTr("action.eqs_import_weqs", "从 .weqs 导入配置");
					if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.eqs_btn_load.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW + opBtnW + 8.0f, cardY, opBtnW, 22.0f }, impWeqsStr, theme))
					{
						if (weqsPath.empty())
						{
							m_StatusFeedback = BTTr("action.eqs_no_asset", "未选择 EQS 查询资产 (.weqs)。");
						}
						else
						{
							node->StringParam = weqsPath;
							std::filesystem::path phys = ResolvePhysicalPath(weqsPath);
							EQS::EQSAsset importAsset;
							if (importAsset.LoadFromFile(phys.string()))
							{
								SetQueryPreview(m_EQSPreview, importAsset, weqsPath);
								g_EQSPreviewState = m_EQSPreview;
								node->FloatParam = importAsset.GeneratorDesc.Radius;
								MarkDirty();
								m_StatusFeedback = BTTr("action.eqs_import_success", "已成功从 .weqs 导入配置：") + weqsPath;
							}
						}
					}
					cardY += 28.0f;
					Wui::Label(ctx, { startX + labelW, cardY }, BTTr("action.eqs_asset_tip", "Tip: .weqs assets are read at runtime and can be shared across AI behavior trees"), theme.TextMuted, theme.FontSizeSmall);
					cardY += 24.0f;
				}
				else
				{
					if (m_EQSPreview.PipelineTests.empty())
					{
						LoadEQSPreset(0, m_EQSPreview);
					}

					Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_pipeline_tests", "Rule Pipeline:"), theme.Accent, theme.FontSizeSmall);
					Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, BTTr("action.eqs_pipeline_hint", "Hard filter tests run first, followed by weighted scoring"), theme.TextMuted, theme.FontSizeSmall);
					cardY += 24.0f;

					int toDeleteTest = -1;
					int toMoveUpTest = -1;
					for (size_t t = 0; t < m_EQSPreview.PipelineTests.size(); ++t)
					{
						auto& item = m_EQSPreview.PipelineTests[t];
						const float rowW = inputW - 16.0f;
						if (Wui::Checkbox(ctx, Wui::HashId((std::string("bt.eqs.test_en.") + std::to_string(t)).c_str()),
							{ startX + labelW, cardY, 18.0f, 20.0f }, "", item.Enabled, theme))
						{
							MarkDirty();
						}
						char itemLabel[96];
						std::snprintf(itemLabel, sizeof(itemLabel), "[%s] 权重:%.1f 目标:%.1f",
							item.Name.c_str(), item.Weight, item.IdealValue);
						Wui::Label(ctx, { startX + labelW + 24.0f, cardY + 2.0f }, itemLabel,
							item.Enabled ? theme.Text : theme.TextMuted, theme.FontSizeSmall);

						if (t > 0)
						{
							if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.t_up.") + std::to_string(t)).c_str()),
								{ startX + labelW + rowW - 60.0f, cardY, 26.0f, 20.0f }, "^", theme))
							{
								toMoveUpTest = static_cast<int>(t);
							}
							Wui::Tooltip(ctx, { startX + labelW + rowW - 60.0f, cardY, 26.0f, 20.0f },
								BTTr("eqs.btn_move_up_tip", "上移规则优先级"));
						}
						if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.t_del.") + std::to_string(t)).c_str()),
							{ startX + labelW + rowW - 28.0f, cardY, 26.0f, 20.0f }, "x", theme))
						{
							toDeleteTest = static_cast<int>(t);
						}
						Wui::Tooltip(ctx, { startX + labelW + rowW - 28.0f, cardY, 26.0f, 20.0f },
							BTTr("eqs.btn_delete_rule_tip", "删除此条战术规则"));

						cardY += 24.0f;
					}

					if (toMoveUpTest > 0)
					{
						std::swap(m_EQSPreview.PipelineTests[toMoveUpTest], m_EQSPreview.PipelineTests[toMoveUpTest - 1]);
						MarkDirty();
					}
					if (toDeleteTest >= 0 && toDeleteTest < static_cast<int>(m_EQSPreview.PipelineTests.size()))
					{
						m_EQSPreview.PipelineTests.erase(m_EQSPreview.PipelineTests.begin() + toDeleteTest);
						MarkDirty();
					}

					const std::vector<std::string> kAddTestTypes = {
						BTTr("eqs.add_distance", "+ 作战距离测试 (Distance)"),
						BTTr("eqs.add_trace", "+ 视线遮挡测试 (Trace LOS)"),
						BTTr("eqs.add_dot", "+ 侧翼朝向夹角 (Dot Angle)"),
						BTTr("eqs.add_wall", "+ 掩体贴墙距离 (Wall Proximity)"),
						BTTr("eqs.add_height", "+ 高地地势优势 (Height)"),
						BTTr("eqs.add_overlap", "+ 障碍物重叠剔除 (Overlap)"),
						BTTr("eqs.add_friendly", "+ 友军间隔惩罚 (Friendly Penalty)"),
						BTTr("eqs.add_cover_res", "+ 掩体锁定占位防挤 (Cover Reservation)"),
						BTTr("eqs.add_script", "+ 自定义 Luau 脚本准则 (Custom Script)")
					};
					int addChoice = -1;
					if (Wui::Combo(ctx, Wui::HashId((std::string("bt.eqs.add_test_combo.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW, cardY, inputW - 16.0f, 22.0f },
						BTTr("action.eqs_add_test_hint", "+ 向战术管线添加测试准则..."), kAddTestTypes, addChoice, theme))
					{
						if (addChoice >= 0 && addChoice < static_cast<int>(kAddTestTypes.size()))
						{
							EQSTestItem newItem;
							newItem.Type = static_cast<uint8_t>(addChoice);
							newItem.Enabled = true;
							const char* defaultNames[] = {
								"Distance", "Trace LOS", "Dot Angle", "Wall Proximity", "Height", "Overlap", "FriendlyPenalty", "CoverReservation", "Scripted"
							};
							newItem.Name = defaultNames[addChoice];
							if (addChoice == 5) { newItem.Purpose = 1; newItem.Weight = 0.0f; } // Overlap: FilterOnly
							else if (addChoice == 7) { newItem.Purpose = 1; newItem.IdealValue = 1.5f; } // Reservation: FilterOnly
							else if (addChoice == 6) { newItem.Weight = 1.2f; newItem.IdealValue = 3.0f; } // Friendly: Avoidance
							else { newItem.Purpose = 2; newItem.Weight = 1.0f; }
							m_EQSPreview.PipelineTests.push_back(newItem);
							MarkDirty();
						}
					}
					cardY += 26.0f;
				}

				if (m_EQSPreview.PipelineTests.empty())
				{
					LoadEQSPreset(0, m_EQSPreview);
				}
				std::string testsSummary;
				for (size_t t = 0; t < m_EQSPreview.PipelineTests.size(); ++t)
				{
					if (t > 0) testsSummary += " + ";
					testsSummary += m_EQSPreview.PipelineTests[t].Name;
				}
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_stack_label", "Pipeline Stack:"), theme.Accent, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, testsSummary.c_str(), theme.TextMuted, theme.FontSizeSmall);
				cardY += 24.0f;

				Entity selEnt = host.GetSelectedEntity();
				std::string threatDesc = BTTr("action.eqs_unlocked", "未锁定目标");
				if (selEnt.IsValid() && selEnt.HasComponent<BehaviorTreeComponent>())
				{
					const auto& bt = selEnt.GetComponent<BehaviorTreeComponent>();
					if (bt.TargetEntity != 0)
					{
						threatDesc = BTFmt("action.eqs_threat_id", "威胁实体: #{id}", {{"id", std::to_string(bt.TargetEntity)}});
					}
					else
					{
						threatDesc = BTTr("action.eqs_nearest_enemy", "最近敌对目标");
					}
				}
				std::string bbBindDesc = BTFmt("action.eqs_bb_slot_desc", "坐标: TargetPos | 评分: BBValue | 状态: BBTag(88) [{threat}]", {{"threat", threatDesc}});
				const char* bbBindStr = bbBindDesc.c_str();
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_bb_slot_label", "Blackboard Output:"), theme.Accent, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, bbBindStr, theme.TextMuted, theme.FontSizeSmall);
				cardY += 26.0f;

				if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.eqs_sim.") + std::to_string(node->Id)).c_str()),
					{ startX + 8.0f, cardY, fieldW - 16.0f, 26.0f }, BTTr("action.eqs_simulate_btn", "Simulate Node EQS"), theme))
				{
					if (node->StringParam.find(".weqs") != std::string::npos)
					{
						EQS::EQSAsset selected;
						std::string error;
						const auto pending = m_Parked.find(LogicalAIPath(node->StringParam));
						const bool valid = pending == m_Parked.end()
							? selected.LoadFromFile(ResolvePhysicalPath(node->StringParam).string(), &error)
							: selected.FromYamlString(pending->second.Edits, &error);
						if (!valid)
						{
							m_StatusFeedback = error;
							return;
						}
						SetQueryPreview(m_EQSPreview, selected, node->StringParam);
					}
					else
					{
						if (m_EQSPreview.PipelineTests.empty()) LoadEQSPreset(0, m_EQSPreview);
						if (node->FloatParam > 0.0f) m_EQSPreview.QueryRadius = node->FloatParam;
					}
					ExecuteEQSPipeline(host.GetActiveScene().get(), host.GetSelectedEntity(), m_EQSPreview);
					g_EQSPreviewState = m_EQSPreview;
					m_StatusFeedback = m_EQSPreview.LastStatus;
				}
				cardY += 30.0f;

				const Wui::WuiRect resRect { startX + 8.0f, cardY, fieldW - 16.0f, 30.0f };
				Wui::PanelBackground(ctx, resRect, Wui::WuiColor{ 0.08f, 0.14f, 0.18f, 0.95f }, 3.0f);
				Wui::HighlightOutline(ctx, resRect, Wui::WuiColor{ 0.20f, 0.85f, 0.95f, 0.65f }, 3.0f, 1.0f);

				std::string resStr = m_EQSPreview.Evaluated
					? m_EQSPreview.LastStatus
					: BTTr("action.eqs_awaiting_sim", "Awaiting simulation (click button above to project 3D heatmap in viewport)");
				Wui::Label(ctx, { resRect.X + 6.0f, resRect.Y + 7.0f }, resStr.c_str(),
					m_EQSPreview.Evaluated ? theme.Success : theme.TextMuted, theme.FontSizeSmall);
				cardY += 36.0f;
			}
			else if (node->ActionType == "ScriptAction")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.label_script", "Script:"), theme.Text, theme.FontSizeSmall);
				const float btnW = 100.0f;
				const float scriptInputW = std::max(80.0f, inputW - 16.0f - btnW - 6.0f);

				Editor::AssetFieldOptions script;
				script.Extensions = ".lua|.luau";
				script.Enabled = !host.IsReadOnlyMode();
				script.Owner = m_LogicalPath + "/act/" + std::to_string(node->Id);
				script.Tooltip = BTTr("action.script_tip", "Implement OnEnter, OnTick and OnExit in Luau.");
				if (Editor::AssetReferenceField(ctx, Wui::HashId(("bt.act.script_combo." + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, scriptInputW, 22.0f }, BTTr("action.script_selection", "Select a script"),
					node->StringParam, script, host))
					MarkDirty();

				if (Wui::ActionButton(ctx, Wui::HashId((std::string("bt.act.open_script.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW + scriptInputW + 6.0f, cardY, btnW, 22.0f }, BTTr("action.btn_edit_script", "[</>] 编写脚本"), theme, script.Enabled))
				{
					if (node->StringParam.empty())
					{
						node->StringParam = "assets/scripts/ai/actions/SampleCustomAction.luau";
						MarkDirty();
					}
					EnsureScriptFileExists(node->StringParam, ScriptTemplateKind::Action);
					host.OpenScriptEditor(node->StringParam);
					m_StatusFeedback = BTTr("action.opened_script", "已在脚本编辑器中打开：") + node->StringParam;
				}
				cardY += 26.0f;
				Wui::Label(ctx, { startX + labelW, cardY }, BTTr("action.script_tip", "Tip: implement behavior in Luau OnEnter(ctx) / OnTick(ctx, dt) / OnExit(ctx)"), theme.TextMuted, theme.FontSizeSmall);
			}
			else if (node->ActionType == "SeekSmartObject")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.smart_radius", "Search Radius (m):"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.act.float.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, 1.0f, 1.0f, 500.0f, theme))
				{
					MarkDirty();
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.smart_tag", "Smart Object Tag:"), theme.Text, theme.FontSizeSmall);
				if (EditDraftText(ctx, Wui::HashId((std::string("bt.act.str.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->StringParam, theme))
				{
					MarkDirty();
				}
				cardY += 26.0f;
				Wui::Label(ctx, { startX + labelW, cardY }, BTTr("action.smart_hint", "Finds nearest smart object with this tag and writes to blackboard target"), theme.TextMuted, theme.FontSizeSmall);
			}
			else if (node->ActionType == "Custom")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.custom_name", "Action Name:"), theme.Text, theme.FontSizeSmall);
				if (EditDraftText(ctx, Wui::HashId((std::string("bt.act.custom_name.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->ActionType, theme))
				{
					MarkDirty();
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.float_param", "Float Param:"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.act.float.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, 0.5f, 0.0f, 3600.0f, theme))
				{
					MarkDirty();
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.custom_str", "String Param:"), theme.Text, theme.FontSizeSmall);
				if (EditDraftText(ctx, Wui::HashId((std::string("bt.act.str.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->StringParam, theme))
				{
					MarkDirty();
				}
			}
			else
			{
				std::string floatLabelHolder = BTTr("action.param_float", "浮点参数 (Float):");
				std::string hintStrHolder = BTTr("action.param_hint", "动作节点执行参数");
				const char* floatLabel = floatLabelHolder.c_str();
				const char* hintStr = hintStrHolder.c_str();
				float speed = 0.5f;
				float minVal = 0.0f;
				float maxVal = 3600.0f;

				std::string flStr, hStr;
				if (node->ActionType == "Wait")
				{
					flStr = BTTr("action.wait_duration", "Wait Duration (s):");
					hStr = BTTr("action.wait_hint", "Pauses for specified duration, then returns Success");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
				}
				else if (node->ActionType == "Patrol")
				{
					flStr = BTTr("action.patrol_speed", "Patrol Speed (m/s):");
					hStr = BTTr("action.patrol_hint", "Movement speed while patrolling navigation waypoints");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
					minVal = 0.1f;
					maxVal = 100.0f;
				}
				else if (node->ActionType == "MoveToTarget")
				{
					flStr = BTTr("action.move_speed", "Move Speed (m/s):");
					hStr = BTTr("action.move_hint", "Navigates toward TargetPos or TargetEntity on NavMesh");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
					minVal = 0.1f;
					maxVal = 100.0f;
				}
				else if (node->ActionType == "UseSmartObject")
				{
					flStr = BTTr("action.interact_duration", "Interact Duration (s):");
					hStr = BTTr("action.interact_hint", "Duration of interaction with locked smart object");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
				}
				else if (node->ActionType == "SetBlackboardValue")
				{
					flStr = BTTr("action.set_bb_val", "Set Value:");
					hStr = BTTr("action.set_bb_val_hint", "Writes this float value into blackboard BlackboardValue");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
					speed = 1.0f;
					minVal = -9999.0f;
					maxVal = 9999.0f;
				}
				else if (node->ActionType == "IncrementBlackboardValue")
				{
					flStr = BTTr("action.inc_bb_val", "Increment Delta:");
					hStr = BTTr("action.inc_bb_val_hint", "Adds this delta to blackboard BlackboardValue");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
					speed = 1.0f;
					minVal = -9999.0f;
					maxVal = 9999.0f;
				}
				else if (node->ActionType == "SetBlackboardTag")
				{
					flStr = BTTr("action.set_bb_tag", "Set Tag ID:");
					hStr = BTTr("action.set_bb_tag_hint", "Sets blackboard integer tag to this value");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
					speed = 1.0f;
					minVal = 0.0f;
					maxVal = 999.0f;
				}
				else if (node->ActionType == "ResetTimer")
				{
					flStr = BTTr("action.reset_delay", "Reset Delay (s):");
					hStr = BTTr("action.reset_timer_hint", "Resets execution timer to this initial value");
					floatLabel = flStr.c_str(); hintStr = hStr.c_str();
					speed = 0.1f;
				}

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, floatLabel, theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.act.float.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, speed, minVal, maxVal, theme))
				{
					MarkDirty();
				}
				cardY += 26.0f;
				Wui::Label(ctx, { startX + labelW, cardY }, hintStr, theme.TextMuted, theme.FontSizeSmall);
			}

			curY += cardH + 12.0f;
		}
		else if (node->Kind == BTNodeKind::Decorator)
		{
			const float cardH = 220.0f;
			const Wui::WuiRect decCard { startX, curY, fieldW, cardH };
			Wui::PanelBackground(ctx, decCard, Wui::WuiColor { 0.10f, 0.24f, 0.28f, 0.85f }, theme.Radius);
			Wui::HighlightOutline(ctx, decCard, Wui::WuiColor { 0.25f, 0.65f, 0.85f, 1.0f }, theme.Radius, 1.0f);

			float cardY = curY + 8.0f;
			Wui::Label(ctx, { startX + 8.0f, cardY }, BTTr("decorator.card_title", "Blackboard Observer & Flow Aborts"), theme.Accent, theme.FontSizeSmall);
			cardY += 24.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("decorator.label_key", "Observed Key:"), theme.Text, theme.FontSizeSmall);
			std::vector<std::string> bbKeyOptions;
			for (const auto& k : m_BlackboardKeys)
				bbKeyOptions.push_back(k.KeyName);
			if (bbKeyOptions.empty())
				bbKeyOptions = { "HasThreat", "TargetPos", "TargetEntity", "Value", "Tag" };

			int chosenKeyIdx = -1;
			for (size_t k = 0; k < bbKeyOptions.size(); ++k)
			{
				if (bbKeyOptions[k] == node->StringParam) { chosenKeyIdx = static_cast<int>(k); break; }
			}
			if (chosenKeyIdx < 0)
			{
				if (!node->StringParam.empty())
				{
					bbKeyOptions.insert(bbKeyOptions.begin(), node->StringParam);
					chosenKeyIdx = 0;
				}
				else
				{
					chosenKeyIdx = 0;
					node->StringParam = bbKeyOptions[0];
				}
			}

			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.dec.key_combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, BTTr("decorator.key_placeholder", "选择黑板键"), bbKeyOptions, chosenKeyIdx, theme))
			{
				if (chosenKeyIdx >= 0 && chosenKeyIdx < static_cast<int>(bbKeyOptions.size()))
				{
					node->StringParam = bbKeyOptions[chosenKeyIdx];
					MarkDirty();
				}
			}
			cardY += 28.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("decorator.label_op", "Comparator:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> opOptions = {
				BTTr("decorator.op_is_set", "0: 已设置 (IsSet)"),
				BTTr("decorator.op_is_not_set", "1: 未设置 (IsNotSet)"),
				BTTr("decorator.op_equal", "2: 等于 (Equal)"),
				BTTr("decorator.op_not_equal", "3: 不等于 (NotEqual)"),
				BTTr("decorator.op_greater", "4: 大于 (Greater)"),
				BTTr("decorator.op_less", "5: 小于 (Less)")
			};
			int chosenOp = std::clamp(static_cast<int>(node->CompOp), 0, 5);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.dec.op_combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "", opOptions, chosenOp, theme))
			{
				node->CompOp = static_cast<Gameplay::ConditionOperator>(chosenOp);
				MarkDirty();
			}
			cardY += 28.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("decorator.label_target", "Comparison Value:"), theme.Text, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.dec.val_drag.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, 1.0f, -99999.0f, 99999.0f, theme))
			{
				MarkDirty();
			}
			cardY += 28.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("decorator.label_abort", "Abort Policy:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> abortOptions = {
				BTTr("decorator.abort_none", "0: 不中断 (None)"),
				BTTr("decorator.abort_self", "1: 中断自身分支 (Self)"),
				BTTr("decorator.abort_lower", "2: 中断低优先级分支 (LowerPriority)"),
				BTTr("decorator.abort_both", "3: 双向中断 (Both)")
			};
			int chosenAbort = std::clamp(static_cast<int>(node->AbortMode), 0, 3);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.dec.abort_combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, BTTr("decorator.abort_placeholder", "选择中断策略"), abortOptions, chosenAbort, theme))
			{
				node->AbortMode = static_cast<Gameplay::FlowAbortMode>(chosenAbort);
				MarkDirty();
			}
			cardY += 26.0f;
			Wui::Label(ctx, { startX + labelW, cardY }, BTTr("decorator.abort_tip", "Tip: LowerPriority aborts lower-priority branches (e.g. patrol) when condition becomes true"), theme.Warning, theme.FontSizeSmall);

			curY += cardH + 12.0f;
		}
		else if (node->Kind == BTNodeKind::Parallel)
		{
			const float cardH = 95.0f;
			const Wui::WuiRect parCard { startX, curY, fieldW, cardH };
			Wui::PanelBackground(ctx, parCard, Wui::WuiColor { 0.24f, 0.12f, 0.22f, 0.85f }, theme.Radius);
			Wui::HighlightOutline(ctx, parCard, Wui::WuiColor { 0.75f, 0.25f, 0.65f, 1.0f }, theme.Radius, 1.0f);

			float cardY = curY + 8.0f;
			Wui::Label(ctx, { startX + 8.0f, cardY }, BTTr("parallel.card_title", "Parallel Completion Policy"), theme.Accent, theme.FontSizeSmall);
			cardY += 26.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("parallel.label_policy", "Completion Policy:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> parPolicies = {
				BTTr("parallel.pol_one", "0: 任一子节点成功即成功 (RequireOneSuccess)"),
				BTTr("parallel.pol_all", "1: 全部子节点成功才成功 (RequireAllSuccess)")
			};
			int chosenPol = (node->FloatParam > 0.5f) ? 1 : 0;
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.par.pol_combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, BTTr("parallel.policy_placeholder", "选择完成策略"), parPolicies, chosenPol, theme))
			{
				node->FloatParam = static_cast<float>(chosenPol);
				MarkDirty();
			}
			cardY += 26.0f;
			Wui::Label(ctx, { startX + labelW, cardY }, BTTr("parallel.tip", "Tip: parallel node ticks all children concurrently (e.g. move while observing, attack while playing audio)"), theme.TextMuted, theme.FontSizeSmall);

			curY += cardH + 12.0f;
		}

		Wui::Label(ctx, { startX, curY + 2.0f }, BTTr("details.topology_title", "Node Operations:"), theme.TextMuted, theme.FontSizeSmall);
		curY += 24.0f;

		float actBtnW = (fieldW - 12.0f) / 3.0f;
		if (Wui::Button(ctx, Wui::HashId((std::string("bt.det.add_child.") + std::to_string(node->Id)).c_str()),
			{ startX, curY, actBtnW, 26.0f }, BTTr("details.btn_add_child", "+ 添加子动作节点"), theme))
		{
			AddChildNode(node->Id, BTNodeKind::Action);
		}
		if (Wui::Button(ctx, Wui::HashId((std::string("bt.det.up.") + std::to_string(node->Id)).c_str()),
			{ startX + actBtnW + 6.0f, curY, actBtnW, 26.0f }, BTTr("details.btn_move_up", "上移优先级 (^)"), theme))
		{
			MoveNodeUp(node->Id);
		}
		Wui::WuiTheme delTheme = theme;
		delTheme.ButtonBg = Wui::WuiColor { 0.45f, 0.15f, 0.15f, 0.95f };
		delTheme.Border = Wui::WuiColor { 0.85f, 0.25f, 0.25f, 1.0f };
		if (Wui::Button(ctx, Wui::HashId((std::string("bt.det.del.") + std::to_string(node->Id)).c_str()),
			{ startX + (actBtnW + 6.0f) * 2.0f, curY, actBtnW, 26.0f }, BTTr("details.btn_delete", "删除节点 (x)"), delTheme))
		{
			DeleteNode(node->Id);
		}
		curY += 36.0f;
	}

	void BehaviorTreeEditorPanel::RenderBlackboard(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = Wui::CurrentTheme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);
		Wui::HighlightOutline(ctx, rect, theme.Border, 0.0f, 1.0f);

		float curY = rect.Y + 8.0f;

		if (m_Mode == EditorMode::BehaviorTree)
		{
			// Contextual header for Behavior Tree: which blackboard is bound to this tree
			const Wui::WuiRect headRect { rect.X + 8.0f, curY, rect.W - 16.0f, 32.0f };
			Wui::PanelBackground(ctx, headRect, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, headRect, theme.Border, theme.Radius, 1.0f);

			const std::string boundBbLabel = BTTr("toolbar.bound_bb", "Associated Blackboard (.wbb):");
			Wui::Label(ctx, { headRect.X + 10.0f, curY + 7.0f }, boundBbLabel.c_str(), theme.Text, theme.FontSizeSmall);
			float bx = headRect.X + 10.0f + ctx.MeasureTextWidth(boundBbLabel, theme.FontSizeSmall) + 10.0f;

			const float comboW = std::min(240.0f, std::max(0.0f, headRect.X + headRect.W - bx - 12.0f));
			Editor::AssetFieldOptions blackboard;
			blackboard.Extensions = ".wbb|.wblackboard";
			blackboard.AllowEngine = false; // InstantiateBlackboard resolves against the project asset root.
			blackboard.Enabled = !host.IsReadOnlyMode();
			blackboard.Owner = m_LogicalPath;
			blackboard.EmptyLabel = BTTr("toolbar.embedded_bb", "(None / embedded fallback blackboard)");
			Gameplay::BlackboardAsset loaded;
			blackboard.ValidateCommit = [&](const std::string& path) {
				return path.empty() || loaded.LoadFromFile(ResolvePhysicalPath(path).string());
			};
			const bool wasEmbedded = m_BoundBlackboardPath.empty();
			if (Editor::AssetReferenceField(ctx, Wui::HashId("bt.tb.bound_bb_combo"),
				{ bx, curY + 4.0f, comboW, 24.0f }, boundBbLabel, m_BoundBlackboardPath, blackboard, host))
			{
				// Keep unsaved embedded keys available when detaching the external blackboard.
				if (wasEmbedded) m_Asset.BlackboardKeys() = m_BlackboardKeys;
				m_BlackboardAsset.GetKeys().swap(loaded.GetKeys());
				if (m_BoundBlackboardPath.empty()) m_BlackboardKeys = m_Asset.BlackboardKeys();
				else ReadBlackboardKeys();
				m_Asset.SetBlackboardAssetPath(m_BoundBlackboardPath);
				MarkDirty();
			}
			bx += comboW + 12.0f;
			if (headRect.X + headRect.W - bx < 208.0f)
			{
				bx = headRect.X + 8.0f;
				curY += 32.0f;
			}

			if (!m_BoundBlackboardPath.empty())
			{
				const std::string openIndepText = BTTr("blackboard.open_standalone_btn", "Open In Blackboard Editor");
				const float openIndepW = std::max(160.0f, ctx.MeasureTextWidth(openIndepText, theme.FontSizeSmall) + 20.0f);
				if (Wui::Button(ctx, Wui::HashId("bt.bb.btn_open_indep"), { bx, curY + 4.0f, openIndepW, 24.0f }, openIndepText, theme))
				{
					m_PendingLinkedAsset = m_BoundBlackboardPath;
				}
			}
			else
			{
				const std::string exportWbbText = BTTr("blackboard.export_wbb_btn", "Export Standalone .wbb");
				const float exportWbbW = std::max(150.0f, ctx.MeasureTextWidth(exportWbbText, theme.FontSizeSmall) + 20.0f);
				if (Wui::Button(ctx, Wui::HashId("bt.bb.btn_export_wbb"), { bx, curY + 4.0f, exportWbbW, 24.0f }, exportWbbText, theme))
				{
					const std::string newWbbPath = "ai/" + m_AssetName + "_Blackboard.wbb";
					auto exported = CaptureDraft();
					exported.Base = {};
					if (m_Parked.count(newWbbPath) || !WriteDraft(newWbbPath, exported, m_StatusFeedback))
					{
						host.Notify(m_StatusFeedback);
						return;
					}
					m_Asset.BlackboardKeys() = m_BlackboardKeys;
					m_BoundBlackboardPath = newWbbPath;
					RefreshBlackboard();
					host.RefreshAssetCatalog(newWbbPath);
					MarkDirty();
					m_StatusFeedback = BTTr("status.save_bb_success", "Blackboard asset saved successfully (.wbb): ") + newWbbPath;
					UpdateTitle();
				}
			}

			curY += 40.0f;
		}

		if (m_Mode == EditorMode::BehaviorTree && !m_BoundBlackboardPath.empty())
		{
			const auto label = GameplayDraft::Text("External defaults · read only · ", "外部默认值 · 只读 · ") + m_BoundBlackboardPath;
			Wui::LiteralLabel(ctx, { rect.X + 16.0f, curY, rect.W - 32.0f, 24.0f }, label, theme.TextMuted, theme.FontSizeSmall);
			curY += 28.0f;
			const Wui::WuiRect list { rect.X + 16.0f, curY, std::max(0.0f, rect.W - 32.0f),
				std::max(0.0f, rect.Y + rect.H - curY - 8.0f) };
			float& scroll = ctx.Persist<float>(Wui::HashId("bt.bb.external.scroll"), 0.0f);
			Wui::BeginScrollArea(ctx, list, static_cast<float>(m_BlackboardKeys.size()) * 24.0f, scroll, theme, Wui::HashId("bt.bb.external"));
			for (const auto& key : m_BlackboardKeys)
			{
				const auto text = key.KeyName + "   ·   " + key.TypeName + "   =   " + key.DefaultValue;
				const Wui::WuiRect row { list.X, curY - scroll, list.W, 24.0f };
				RegisterStatus(Wui::HashId(("bt.bb.external." + key.KeyName).c_str()), key.KeyName, key.DefaultValue, row);
				Wui::LiteralLabel(ctx, row, text, theme.Text, theme.FontSizeSmall);
				Wui::Tooltip(ctx, row, text);
				curY += 24.0f;
			}
			Wui::EndScrollArea(ctx);
			return;
		}

		float curX = rect.X + 16.0f;

		const std::string addKeyText = BTTr("blackboard.add_key_btn", "+ Add Blackboard Key");
		const float addKeyW = std::max(120.0f, ctx.MeasureTextWidth(addKeyText, theme.FontSizeSmall) + 20.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.bb.add"), { curX, curY, addKeyW, 24.0f }, addKeyText, theme))
		{
			m_BlackboardKeys.push_back({ "NewKey_" + std::to_string(m_BlackboardKeys.size()), "Float", "0.0" });
			MarkDirty();
		}
		curY += 32.0f;

		float tableW = rect.W - 32.0f;
		const float colDelW = 60.0f;
		const float remW = std::max(100.0f, tableW - colDelW);
		float colKeyW = remW * 0.38f;
		float colTypeW = remW * 0.28f;
		float colValW = remW * 0.34f;

		const Wui::WuiRect thRect { rect.X + 16.0f, curY, tableW, 24.0f };
		Wui::PanelBackground(ctx, thRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, thRect, theme.Border, theme.Radius, 1.0f);

		Wui::Label(ctx, { thRect.X + 8.0f, curY + 4.0f }, BTTr("blackboard.th_key", "Key Name"), theme.Accent, theme.FontSizeSmall);
		Wui::Label(ctx, { thRect.X + colKeyW + 8.0f, curY + 4.0f }, BTTr("blackboard.th_type", "Type"), theme.Accent, theme.FontSizeSmall);
		Wui::Label(ctx, { thRect.X + colKeyW + colTypeW + 8.0f, curY + 4.0f }, BTTr("blackboard.th_default", "Default Value"), theme.Accent, theme.FontSizeSmall);
		Wui::Label(ctx, { thRect.X + colKeyW + colTypeW + colValW + 8.0f, curY + 4.0f }, BTTr("blackboard.th_ops", "Action"), theme.Accent, theme.FontSizeSmall);

		curY += 28.0f;

		static const std::vector<std::string> kBlackboardTypes = {
			"Float",
			"Int",
			"Bool",
			"String",
			"Vector3",
			"Vector2",
			"Vector4",
			"Entity",
			"Double",
			"ArrayVector3",
			"ArrayEntity",
			"ArrayFloat",
			"ArrayInt",
			"ArrayString"
		};

		static const std::vector<std::string> kBlackboardTypeLabels = {
			"Float (浮点数)",
			"Int (整型)",
			"Bool (布尔)",
			"String (字符串)",
			"Vector3 (三维向量)",
			"Vector2 (二维向量)",
			"Vector4 (四维向量)",
			"Entity (实体引用)",
			"Double (双精度)",
			"ArrayVector3 (三维向量数组)",
			"ArrayEntity (实体数组)",
			"ArrayFloat (浮点数组)",
			"ArrayInt (整型数组)",
			"ArrayString (字符串数组)"
		};

		int toDeleteIdx = -1;
		const std::string delBtnText = BTTr("blackboard.btn_del", "Delete");
		for (int i = 0; i < static_cast<int>(m_BlackboardKeys.size()); ++i)
		{
			auto& bb = m_BlackboardKeys[i];
			const Wui::WuiRect rowRect { rect.X + 16.0f, curY, tableW, 26.0f };
			Wui::PanelBackground(ctx, rowRect, (i % 2 == 0) ? theme.PanelBg : theme.CardBg, 0.0f);

			if (EditDraftText(ctx, Wui::HashId((std::string("bt.bb.k.") + std::to_string(i)).c_str()), { rowRect.X + 4.0f, curY + 2.0f, colKeyW - 8.0f, 22.0f }, bb.KeyName, theme))
			{
				MarkDirty();
			}

			int typeIdx = -1;
			for (size_t t = 0; t < kBlackboardTypes.size(); ++t)
			{
				if (kBlackboardTypes[t] == bb.TypeName)
				{
					typeIdx = static_cast<int>(t);
					break;
				}
			}
			if (typeIdx < 0) typeIdx = 0;

			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.bb.t.") + std::to_string(i)).c_str()),
				{ rowRect.X + colKeyW + 4.0f, curY + 2.0f, colTypeW - 8.0f, 22.0f },
				BTTr("blackboard.type_placeholder", "Select type"),
				Wui::GetLanguage().rfind("zh", 0) == 0 ? kBlackboardTypeLabels : kBlackboardTypes, typeIdx, theme))
			{
				if (typeIdx >= 0 && typeIdx < static_cast<int>(kBlackboardTypes.size()))
				{
					bb.TypeName = kBlackboardTypes[static_cast<size_t>(typeIdx)];
					Gameplay::BlackboardAsset converted;
					std::string error;
					if (!EncodeKeys({ bb }, converted, error))
					{
						if (bb.TypeName == "Bool") bb.DefaultValue = "false";
						else if (bb.TypeName == "Vector2") bb.DefaultValue = "[0, 0]";
						else if (bb.TypeName == "Vector3") bb.DefaultValue = "[0, 0, 0]";
						else if (bb.TypeName == "Vector4") bb.DefaultValue = "[0, 0, 0, 0]";
						else if (bb.TypeName.rfind("Array", 0) == 0) bb.DefaultValue = "[]";
						else bb.DefaultValue = "0";
					}
					MarkDirty();
				}
			}

			if (EditDraftText(ctx, Wui::HashId((std::string("bt.bb.v.") + std::to_string(i)).c_str()), { rowRect.X + colKeyW + colTypeW + 4.0f, curY + 2.0f, colValW - 8.0f, 22.0f }, bb.DefaultValue, theme))
			{
				MarkDirty();
			}

			Wui::WuiTheme delTheme = theme;
			delTheme.ButtonBg = Wui::WuiColor { 0.45f, 0.15f, 0.15f, 0.95f };
			if (Wui::Button(ctx, Wui::HashId((std::string("bt.bb.d.") + std::to_string(i)).c_str()), { rowRect.X + colKeyW + colTypeW + colValW + 4.0f, curY + 2.0f, colDelW - 8.0f, 22.0f }, delBtnText, delTheme))
			{
				toDeleteIdx = i;
			}

			curY += 28.0f;
		}

		if (toDeleteIdx >= 0 && toDeleteIdx < static_cast<int>(m_BlackboardKeys.size()))
		{
			m_BlackboardKeys.erase(m_BlackboardKeys.begin() + toDeleteIdx);
			MarkDirty();
		}
	}

void BehaviorTreeEditorPanel::RenderLiveDebugger(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, Wui::WuiColor { 0.10f, 0.12f, 0.16f, 1.0f }, 0.0f);
		Wui::HighlightOutline(ctx, rect, theme.Border, 0.0f, 1.0f);

		const Wui::WuiRect headRect { rect.X, rect.Y, rect.W, 26.0f };
		Wui::PanelBackground(ctx, headRect, Wui::WuiColor { 0.14f, 0.18f, 0.24f, 1.0f }, 0.0f);
		Wui::HighlightOutline(ctx, headRect, theme.Border, 0.0f, 1.0f);

		Wui::Label(ctx, { rect.X + 8.0f, rect.Y + 5.0f }, BTTr("debugger.title", "AI Live Debugger & Blackboard Monitor"), theme.Warning, theme.FontSizeSmall);

		Entity entity = host.GetSelectedEntity();
		bool hasBt = entity.IsValid() && entity.HasComponent<BehaviorTreeComponent>();

		float curY = rect.Y + 32.0f;
		float startX = rect.X + 12.0f;

		if (!hasBt)
		{
			Wui::Label(ctx, { startX, curY + 8.0f }, BTTr("debugger.no_component", "Select an entity with a BehaviorTreeComponent in the viewport to monitor live execution"), theme.TextMuted, theme.FontSizeSmall);

			if (entity.IsValid())
			{
				const std::string attachLabel = BTTr("debugger.attach_btn", "Attach a behavior tree to this entity");
				const float attachW = std::max(160.0f, ctx.MeasureTextWidth(attachLabel, theme.FontSizeSmall) + 20.0f);
				if (Wui::Button(ctx, Wui::HashId("bt.dbg.mount"), { rect.X + rect.W - attachW - 16.0f, curY + 4.0f, attachW, 24.0f }, attachLabel, theme))
				{
					ApplyToSelected(host);
				}
			}
			return;
		}

		auto& bt = entity.GetComponent<BehaviorTreeComponent>();

		std::string entInfo = BTTr("debugger.bound_entity", "Bound entity: #") + std::to_string(static_cast<uint32_t>(static_cast<entt::entity>(entity)));
		if (entity.HasComponent<TagComponent>())
		{
			entInfo += " (" + StringPool::Get().NameOf(entity.GetComponent<TagComponent>().Tag) + ")";
		}
		Wui::Label(ctx, { startX, curY + 2.0f }, entInfo.c_str(), theme.Accent, theme.FontSizeSmall);

		const auto run = Gameplay::BehaviorTreeSystem::Inspect(*entity.GetScene(), static_cast<entt::entity>(entity));
		const char* statusStr = "[Inactive]";
		Wui::WuiColor stColor = theme.TextMuted;
		std::string statusStrHolder;
		switch (run.Status)
		{
		case BehaviorStatus::Running:
			statusStrHolder = BTTr("debugger.status_running", "[Running]");
			statusStr = statusStrHolder.c_str(); stColor = theme.Warning; break;
		case BehaviorStatus::Success:
			statusStrHolder = BTTr("debugger.status_success", "[Success]");
			statusStr = statusStrHolder.c_str(); stColor = theme.Success; break;
		case BehaviorStatus::Failure:
			statusStrHolder = BTTr("debugger.status_failure", "[Failure]");
			statusStr = statusStrHolder.c_str(); stColor = theme.Danger; break;
		default:
			statusStrHolder = BTTr("debugger.status_inactive", "[Inactive]");
			statusStr = statusStrHolder.c_str(); break;
		}

		const float badgeW = std::max(80.0f, ctx.MeasureTextWidth(statusStr, theme.FontSizeSmall) + 16.0f);
		const Wui::WuiRect stBadge { startX + 220.0f, curY, badgeW, 20.0f };
		Wui::PanelBackground(ctx, stBadge, Wui::WuiColor { stColor.R * 0.25f, stColor.G * 0.25f, stColor.B * 0.25f, 0.9f }, theme.Radius);
		Wui::HighlightOutline(ctx, stBadge, stColor, theme.Radius, 1.0f);
		Wui::Label(ctx, { stBadge.X + 8.0f, stBadge.Y + 3.0f }, statusStr, stColor, theme.FontSizeSmall);

		std::string bound = "#" + std::to_string(bt.TreeAssetId);
		if (entity.HasComponent<BehaviorTreeBindingComponent>())
		{
			const auto& ref = entity.GetComponent<BehaviorTreeBindingComponent>().Tree;
			if (ref.HasPath()) bound = StringPool::Get().PathOf(ref.Path);
		}
		std::string phase = !bt.Enabled ? GameplayDraft::Text("Disabled", "已停用") :
			!run.Error.empty() ? GameplayDraft::Text("Failed to load", "加载失败") :
			!run.Loaded ? GameplayDraft::Text("Bound, awaiting Play", "已绑定，等待播放") :
			run.Status == BehaviorStatus::Running ? GameplayDraft::Text("Running", "执行中") : GameplayDraft::Text("Loaded", "已加载");
		if (bound == "#0") phase = GameplayDraft::Text("Unbound", "未绑定");
		else phase += " · " + bound;
		if (!run.Error.empty() && bound != "#0") phase += " · " + run.Error;
		if (bt.Enabled && run.Status == BehaviorStatus::Running && run.RunningNode)
		{
			phase += " · #" + std::to_string(run.RunningNode);
			if (run.TreePath == m_LogicalPath && !m_Dirty)
				if (auto* node = FindNode(run.RunningNode)) phase += " " + node->Title;
		}
		const float phaseX = stBadge.X + badgeW + 12.0f;
		const Wui::WuiRect phaseRect { phaseX, curY, std::max(0.0f, rect.X + rect.W - phaseX - 8.0f), 20.0f };
		Wui::LiteralLabel(ctx, phaseRect, phase, run.Error.empty() ? theme.Text : theme.Danger, theme.FontSizeSmall);
		Wui::Tooltip(ctx, phaseRect, phase);
		RegisterStatus(Wui::HashId("bt.execution"), "Behavior Tree", phase, phaseRect);
		curY += 26.0f;

		std::ostringstream ssBb;
		ssBb << BTTr("debugger.lbl_target_pos", "目标位置: (") << bt.BlackboardTargetPos.x << ", " << bt.BlackboardTargetPos.y << ", " << bt.BlackboardTargetPos.z << ")  |  ";
		ssBb << BTTr("debugger.lbl_target_ent", "目标实体: #") << bt.TargetEntity << "  |  ";
		char valBuf[32];
		snprintf(valBuf, sizeof(valBuf), "%.1f", bt.BlackboardValue);
		ssBb << BTTr("debugger.lbl_bb_val", "黑板数值: ") << valBuf << "  |  ";
		ssBb << BTTr("debugger.lbl_bb_tag", "黑板标签: ") << bt.BlackboardTag;

		const Wui::WuiRect bbSnapRect { startX, curY, rect.W - 24.0f, 24.0f };
		Wui::PanelBackground(ctx, bbSnapRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, bbSnapRect, theme.Border, theme.Radius, 1.0f);
		Wui::Label(ctx, { bbSnapRect.X + 8.0f, bbSnapRect.Y + 4.0f }, ssBb.str().c_str(), theme.Text, theme.FontSizeSmall);

		curY += 28.0f;

		const auto liveBoard = run.Loaded ? Gameplay::BlackboardRegistry::Get().GetBlackboard(*entity.GetScene(), static_cast<uint32_t>(entity)) : nullptr;
		float twkX = startX;
		const std::string overrideText = BTTr("debugger.override_label", "Blackboard override:");
		Wui::Label(ctx, { twkX, curY + 4.0f }, overrideText.c_str(), theme.Accent, theme.FontSizeSmall);
		twkX += ctx.MeasureTextWidth(overrideText, theme.FontSizeSmall) + 10.0f;

		const std::string valText = BTTr("debugger.value_label", "Value:");
		Wui::Label(ctx, { twkX, curY + 4.0f }, valText.c_str(), theme.TextMuted, theme.FontSizeSmall);
		twkX += ctx.MeasureTextWidth(valText, theme.FontSizeSmall) + 6.0f;

		if (Wui::DragFloat(ctx, Wui::HashId("bt.dbg.twk_val"), { twkX, curY, 75.0f, 22.0f }, bt.BlackboardValue, 1.0f, -9999.0f, 9999.0f, theme))
		{
			if (liveBoard) liveBoard->Set("Value", bt.BlackboardValue);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		twkX += 83.0f;

		const std::string tagText = BTTr("debugger.tag_label", "Tag:");
		Wui::Label(ctx, { twkX, curY + 4.0f }, tagText.c_str(), theme.TextMuted, theme.FontSizeSmall);
		twkX += ctx.MeasureTextWidth(tagText, theme.FontSizeSmall) + 6.0f;

		int64_t tagVal = static_cast<int64_t>(bt.BlackboardTag);
		if (Wui::DragInt(ctx, Wui::HashId("bt.dbg.twk_tag"), { twkX, curY, 60.0f, 22.0f }, tagVal, 0, 99, theme))
		{
			bt.BlackboardTag = static_cast<uint32_t>(std::clamp<int64_t>(tagVal, 0, 99));
			if (liveBoard) liveBoard->Set("Tag", static_cast<int32_t>(bt.BlackboardTag));
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		twkX += 68.0f;

		const std::string clearTargetText = BTTr("debugger.btn_clear_target", "Clear Target Entity");
		const float clearTargetW = std::max(110.0f, ctx.MeasureTextWidth(clearTargetText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.clear_target"), { twkX, curY, clearTargetW, 22.0f }, clearTargetText, theme))
		{
			bt.TargetEntity = 0;
			if (liveBoard) liveBoard->Set("TargetEntity", uint32_t(0));
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			m_StatusFeedback = BTTr("debugger.target_entity_zero", "目标实体为空 (TargetEntity = 0)");
		}

		curY += 28.0f;

		float btnX = startX;
		const float btnH = 22.0f;

		const auto* app = Gameplay::GameApp::TryGet();
		const std::string stepText = GameplayDraft::Text("Step all AI (+0.1 s)", "全部 AI 单步 (+0.1 秒)");
		const float stepW = std::max(100.0f, ctx.MeasureTextWidth(stepText, theme.FontSizeSmall) + 16.0f);
		if (Wui::ButtonEx(ctx, Wui::HashId("bt.dbg.step"), { btnX, curY, stepW, btnH }, stepText, theme,
			app && app->IsPaused() && host.IsReadOnlyMode(), false,
			GameplayDraft::Text("While paused, tick each active tree once.", "暂停时推进场景内所有已启用的行为树。")))
		{
			Gameplay::BehaviorTreeSystem::Update(*entity.GetScene(), 0.1f);
			m_StatusFeedback = GameplayDraft::Text("Evaluated active trees (+0.1 s)", "已推进所有已启用行为树（+0.1 秒）");
		}
		btnX += stepW + 8.0f;

		const std::string resetTreeText = BTTr("debugger.btn_reset", "Reset Tree");
		const float resetTreeW = std::max(100.0f, ctx.MeasureTextWidth(resetTreeText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.reset"), { btnX, curY, resetTreeW, btnH }, resetTreeText, theme))
		{
			bt.Status = BehaviorStatus::Inactive;
			bt.ExecutionTimer = 0.0f;
			bt.CurrentNodeIndex = 0;
			bt.ClearPath();
			if (host.IsReadOnlyMode()) bt.AbortRequested = 1;
			else host.MarkDocumentDirty();
			m_StatusFeedback = BTTr("status.reset_tree", "Reset tree state (Inactive, Timer=0)");
		}
		btnX += resetTreeW + 8.0f;

		const std::string haltText = BTTr("debugger.btn_halt", "Halt");
		const float haltW = std::max(80.0f, ctx.MeasureTextWidth(haltText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.halt"), { btnX, curY, haltW, btnH }, haltText, theme))
		{
			bt.Enabled = 0;
			bt.Status = BehaviorStatus::Inactive;
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			m_StatusFeedback = BTTr("status.halted", "Halted execution (Inactive)");
		}
		btnX += haltW + 8.0f;

		Wui::WuiTheme evalTheme = theme;
		evalTheme.ButtonBg = Wui::WuiColor { 0.15f, 0.40f, 0.25f, 0.95f };
		evalTheme.Border = Wui::WuiColor { 0.30f, 0.80f, 0.45f, 1.0f };
		const std::string evalText = BTTr("debugger.btn_evaluate", "Run / Evaluate");
		const float evalW = std::max(110.0f, ctx.MeasureTextWidth(evalText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.eval"), { btnX, curY, evalW, btnH }, evalText, evalTheme))
		{
			bt.Enabled = 1;
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			m_StatusFeedback = GameplayDraft::Text("Enabled. The next Play tick will evaluate the tree.", "已启用，等待下一次播放帧求值。");
		}
	}

	void BehaviorTreeEditorPanel::RenderEQSQueryEditor(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = Wui::CurrentTheme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);

		const bool isWide = rect.W >= 820.0f;
		const float pad = 12.0f;
		const float availW = rect.W - pad * 2.0f;
		const float availH = rect.H;
		const float leftW = isWide ? std::floor(availW * 0.54f) : availW;
		const float rightW = isWide ? (availW - leftW - pad) : availW;

		const size_t numRules = m_EQSPreview.PipelineTests.size();

		const float presetCardH = 40.0f;
		const float genCardH = 126.0f;
		const float stackCardH = 46.0f + static_cast<float>(numRules) * 28.0f + 38.0f;
		const bool scripted = m_SelectedRuleIdx >= 0 && size_t(m_SelectedRuleIdx) < numRules &&
			m_EQSPreview.PipelineTests[m_SelectedRuleIdx].Type == 8;
		const float ruleCardH = 196.0f + (scripted ? theme.ControlHeight + theme.PadSmall : 0.f);
		const float leftContentH = presetCardH + 10.0f + genCardH + 10.0f + stackCardH + 10.0f + ruleCardH;

		const float simBtnH = 32.0f;
		const float metricsCardH = 96.0f;
		const float tableCardH = 180.0f;
		const float breakCardH = 160.0f;
		const float rightContentH = simBtnH + 10.0f + metricsCardH + 10.0f + tableCardH + 10.0f + breakCardH;

		const float totalContentH = isWide
			? (std::max(leftContentH, rightContentH) + pad * 2.0f)
			: (leftContentH + rightContentH + pad * 3.0f);

		Wui::BeginScrollArea(ctx, rect, totalContentH, m_EqsScrollY, theme, Wui::HashId("bt.eqs.scroll"));

		const float leftStartX = rect.X + pad;
		const float rightStartX = isWide ? (leftStartX + leftW + pad) : leftStartX;

		float curY = rect.Y + pad - m_EqsScrollY;
		const float labelW = 125.0f;

		// 1. Tactical Preset Bar
		{
			const Wui::WuiRect presetCard { leftStartX, curY, leftW, presetCardH };
			Wui::PanelBackground(ctx, presetCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, presetCard, theme.Border, theme.Radius, 1.0f);

			const float py = curY + (presetCardH - 22.0f) * 0.5f;
			Wui::Label(ctx, { leftStartX + 8.0f, py + 2.0f },
				BTTr("eqs.preset_label", "战术预设模板:"), theme.Accent, theme.FontSizeSmall);

			const std::vector<std::string> presetNames = {
				BTTr("eqs.preset_cover", "战术掩体 (Tactical Cover)"),
				BTTr("eqs.preset_flank", "侧翼包抄 (Flank Attack)"),
				BTTr("eqs.preset_retreat", "战术拉扯撤退 (Tactical Retreat)"),
				BTTr("eqs.preset_sniper", "狙击制高点 (Sniper Vantage)")
			};

			const float applyBtnW = 86.0f;
			const float presetComboW = std::max(120.0f, leftW - labelW - applyBtnW - 24.0f);
			int chosenPreset = m_PresetModeIdx;
			if (Wui::Combo(ctx, Wui::HashId("bt.eqs.preset_combo"),
				{ leftStartX + labelW, py, presetComboW, 22.0f }, "", presetNames, chosenPreset, theme))
			{
				m_PresetModeIdx = chosenPreset;
				LoadEQSPreset(static_cast<uint8_t>(m_PresetModeIdx), m_EQSPreview);
				m_SelectedRuleIdx = 0;
				MarkDirty();
				m_StatusFeedback = BTTr("eqs.status.preset_applied", "已成功应用战术预设模板。");
			}

			if (Wui::Button(ctx, Wui::HashId("bt.eqs.btn_apply_preset"),
				{ leftStartX + labelW + presetComboW + 8.0f, py, applyBtnW, 22.0f },
				BTTr("eqs.preset_btn", "应用预设"), theme))
			{
				LoadEQSPreset(static_cast<uint8_t>(m_PresetModeIdx), m_EQSPreview);
				m_SelectedRuleIdx = 0;
				MarkDirty();
				m_StatusFeedback = BTTr("eqs.status.preset_applied", "已成功应用战术预设模板。");
			}
			Wui::Tooltip(ctx, { leftStartX + labelW + presetComboW + 8.0f, py, applyBtnW, 22.0f },
				BTTr("eqs.preset_tip", "一键加载经典战术决策规则管线模板"));

			curY += presetCardH + 10.0f;
		}
		// 2. Spatial Item Generator
		{
			const Wui::WuiRect genCard { leftStartX, curY, leftW, genCardH };
			Wui::PanelBackground(ctx, genCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, genCard, theme.Border, theme.Radius, 1.0f);

			float gy = curY + 8.0f;
			Wui::Label(ctx, { leftStartX + 8.0f, gy },
				BTTr("eqs.gen_title", "[1. 空间候选采样点生成器 (Spatial Item Generator)]"), theme.Accent, theme.FontSizeSmall);
			gy += 22.0f;

			const std::vector<std::string> genOptions = {
				BTTr("eqs.gen_grid", "水平投影网格 (Projected Grid)"),
				BTTr("eqs.gen_circle", "同心圆环采样 (Concentric Circles)"),
				BTTr("eqs.gen_obstacles", "掩体边缘环绕 (Around Obstacles)"),
				BTTr("eqs.gen_cone", "定向视锥扇形 (Directional Cone)")
			};
			int genIdx = std::clamp(static_cast<int>(m_EQSPreview.GeneratorMode), 0, 3);
			Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f },
				BTTr("eqs.gen_type_label", "生成器类型 (Type):"), theme.Text, theme.FontSizeSmall);
			if (Wui::Combo(ctx, Wui::HashId("bt.eqs.gen_mode_combo"),
				{ leftStartX + labelW, gy, leftW - labelW - 12.0f, 22.0f }, "", genOptions, genIdx, theme))
			{
				m_EQSPreview.GeneratorMode = static_cast<uint8_t>(genIdx);
				MarkDirty();
			}
			gy += 26.0f;

			const float halfW = (leftW - labelW - 20.0f) * 0.5f;

			if (genIdx == 0)
			{
				Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f },
					BTTr("eqs.radius_spacing", "搜索半径 / 间距 (m):"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_radius"),
					{ leftStartX + labelW, gy, halfW, 22.0f }, m_EQSPreview.QueryRadius, 0.5f, 1.0f, 100.0f, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW, gy, halfW, 22.0f },
					BTTr("eqs.radius_tooltip", "空间查询半径 (m)"));

				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_spacing"),
					{ leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f }, m_EQSPreview.GridSpacing, 0.1f, 0.2f, 10.0f, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f },
					BTTr("eqs.spacing_tooltip", "采样网格点间距 (m)"));
			}
			else if (genIdx == 1)
			{
				Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f },
					BTTr("eqs.gen_inner_outer", "内径 / 外径 (m):"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_inner_r"),
					{ leftStartX + labelW, gy, halfW, 22.0f }, m_EQSPreview.InnerRadius, 0.25f, 0.0f, m_EQSPreview.OuterRadius, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW, gy, halfW, 22.0f },
					GameplayDraft::Text("Inner radius (m), default 5", "内半径（米），默认 5"));
				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_outer_r"),
					{ leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f }, m_EQSPreview.OuterRadius, 0.25f, std::max(0.25f, m_EQSPreview.InnerRadius), 100.0f, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f },
					GameplayDraft::Text("Outer radius (m), default 25", "外半径（米），默认 25"));
			}
			else if (genIdx == 2)
			{
				Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f },
					BTTr("eqs.gen_wall_offset", "掩体法线偏移 (m):"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_wall_off"),
					{ leftStartX + labelW, gy, halfW, 22.0f }, m_EQSPreview.WallOffset, 0.05f, 0.1f, 5.0f, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW, gy, halfW, 22.0f },
					BTTr("eqs.wall_tooltip", "掩体表面法线偏移距离 (m)"));

				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_wall_sp"),
					{ leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f }, m_EQSPreview.GridSpacing, 0.1f, 0.2f, 10.0f, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f },
					BTTr("eqs.spacing_tooltip", "采样网格点间距 (m)"));
			}
			else
			{
				Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f },
					BTTr("eqs.gen_cone_angle", "视锥张角 (°):"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_cone_ang"),
					{ leftStartX + labelW, gy, halfW, 22.0f }, m_EQSPreview.ConeAngle, 1.0f, 10.0f, 180.0f, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW, gy, halfW, 22.0f },
					BTTr("eqs.cone_tooltip", "定向锥体搜索张角 (度)"));

				if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_cone_r"),
					{ leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f }, m_EQSPreview.QueryRadius, 0.5f, 1.0f, 100.0f, theme))
				{
					MarkDirty();
				}
				Wui::Tooltip(ctx, { leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f },
					BTTr("eqs.radius_tooltip", "空间查询半径 (m)"));
			}
			gy += 26.0f;

			Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f },
				BTTr("eqs.terrain_snap", "地形贴地对齐:"), theme.TextMuted, theme.FontSizeSmall);
			Wui::Label(ctx, { leftStartX + labelW, gy + 2.0f },
				Wui::EllipsizeMiddleToWidth(ctx, BTTr("eqs.terrain_snap_desc", "自动将空间采样点投影贴合至关卡物理碰撞体与地形表面"), leftW - labelW - 12.0f, theme.FontSizeSmall), theme.Success, theme.FontSizeSmall);

			curY += genCardH + 10.0f;
		}
		// 3. Tactical Criteria Pipeline Stack
		{
			const Wui::WuiRect stackCard { leftStartX, curY, leftW, stackCardH };
			Wui::PanelBackground(ctx, stackCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, stackCard, theme.Border, theme.Radius, 1.0f);

			float sy = curY + 6.0f;
			std::string stackTitle = BTFmt("eqs.stack_title", "[2. 战术准则测试管线堆栈: {count} 条规则]",
				{{"count", std::to_string(numRules)}});
			Wui::Label(ctx, { leftStartX + 8.0f, sy }, stackTitle.c_str(), theme.Warning, theme.FontSizeSmall);
			sy += 20.0f;

			Wui::Label(ctx, { leftStartX + 8.0f, sy },
				Wui::EllipsizeMiddleToWidth(ctx, BTTr("eqs.stack_hint", "有序测试管线：先执行硬条件过滤 (Filter)，再执行加权综合打分 (Score)"), leftW - 16.0f, theme.FontSizeSmall),
				theme.TextMuted, theme.FontSizeSmall);
			sy += 20.0f;

			int toMoveUp = -1;
			int toMoveDown = -1;
			int toDelete = -1;

			for (size_t t = 0; t < m_EQSPreview.PipelineTests.size(); ++t)
			{
				auto& item = m_EQSPreview.PipelineTests[t];
				const bool isSelected = (m_SelectedRuleIdx == static_cast<int>(t));

				// Checkbox on the left
				const float checkX = leftStartX + 8.0f;
				Wui::Checkbox(ctx, Wui::HashId((std::string("bt.eqs.st_en.") + std::to_string(t)).c_str()),
					{ checkX, sy + 2.0f, 18.0f, 20.0f }, "", item.Enabled, theme);

				// Right side actions: [^] [v] [x]
				const float opBtnW = 22.0f;
				const float opDeleteX = leftStartX + leftW - 8.0f - opBtnW;
				const float opDownX = opDeleteX - 4.0f - opBtnW;
				const float opUpX = opDownX - 4.0f - opBtnW;

				// Weight section
				const float wtFieldW = 46.0f;
				const float wtLabelW = 28.0f;
				const float wtFieldX = opUpX - 8.0f - wtFieldW;
				const float wtLabelX = wtFieldX - 4.0f - wtLabelW;

				// Purpose Badge
				const float badgeW = 68.0f;
				const float badgeX = (item.Purpose != 1 ? wtLabelX : opUpX) - 8.0f - badgeW;

				// Rule Button in middle
				const float btnX = checkX + 18.0f + 6.0f;
				const float btnW = std::max(30.0f, badgeX - btnX - 6.0f);

				Wui::WuiTheme itemBtnTheme = theme;
				if (isSelected)
				{
					itemBtnTheme.ButtonBg = theme.Accent;
					itemBtnTheme.Border = theme.Accent;
				}
				else
				{
					itemBtnTheme.ButtonBg = theme.PanelBg;
				}

				std::string fullBtnText = "#" + std::to_string(t + 1) + " " + item.Name;
				std::string clippedBtnText = Wui::EllipsizeMiddleToWidth(ctx, fullBtnText, btnW - 10.0f, theme.FontSizeSmall);
				if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.st_sel.") + std::to_string(t)).c_str()),
					{ btnX, sy, btnW, 22.0f }, clippedBtnText.c_str(), itemBtnTheme))
				{
					m_SelectedRuleIdx = static_cast<int>(t);
				}
				Wui::Tooltip(ctx, { btnX, sy, btnW, 22.0f }, fullBtnText);

				std::string purpBadge = (item.Purpose == 1)
					? BTTr("eqs.purp_hard_filter", "[硬过滤]")
					: ((item.Purpose == 2) ? BTTr("eqs.purp_filter_score", "[过滤+打分]") : BTTr("eqs.purp_score_only", "[仅加权打分]"));
				const Wui::WuiColor badgeColor = (item.Purpose == 1) ? theme.Danger : ((item.Purpose == 2) ? theme.Warning : theme.Success);
				Wui::Label(ctx, { badgeX, sy + 2.0f }, purpBadge.c_str(), badgeColor, theme.FontSizeSmall);

				if (item.Purpose != 1)
				{
					Wui::Label(ctx, { wtLabelX, sy + 2.0f }, BTTr("eqs.weight_label", "权重:"), theme.TextMuted, theme.FontSizeSmall);
					if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.eqs.st_wt.") + std::to_string(t)).c_str()),
						{ wtFieldX, sy, wtFieldW, 22.0f }, item.Weight, 0.05f, -10.0f, 10.0f, theme))
					{
						MarkDirty();
					}
				}

				// Up
				if (t > 0)
				{
					if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.st_up.") + std::to_string(t)).c_str()),
						{ opUpX, sy, opBtnW, 22.0f }, "^", theme))
					{
						toMoveUp = static_cast<int>(t);
					}
					Wui::Tooltip(ctx, { opUpX, sy, opBtnW, 22.0f }, BTTr("eqs.btn_move_up_tip", "上移规则优先级"));
				}

				// Down
				if (t + 1 < m_EQSPreview.PipelineTests.size())
				{
					if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.st_dn.") + std::to_string(t)).c_str()),
						{ opDownX, sy, opBtnW, 22.0f }, "v", theme))
					{
						toMoveDown = static_cast<int>(t);
					}
					Wui::Tooltip(ctx, { opDownX, sy, opBtnW, 22.0f }, BTTr("eqs.btn_move_down_tip", "下移规则优先级"));
				}

				// Delete
				if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.st_del.") + std::to_string(t)).c_str()),
					{ opDeleteX, sy, opBtnW, 22.0f }, "x", theme))
				{
					toDelete = static_cast<int>(t);
				}
				Wui::Tooltip(ctx, { opDeleteX, sy, opBtnW, 22.0f }, BTTr("eqs.btn_delete_rule_tip", "删除此项战术评估规则"));

				sy += 28.0f;
			}

			if (toMoveUp > 0 && toMoveUp < static_cast<int>(m_EQSPreview.PipelineTests.size()))
			{
				std::swap(m_EQSPreview.PipelineTests[toMoveUp], m_EQSPreview.PipelineTests[toMoveUp - 1]);
				m_SelectedRuleIdx = toMoveUp - 1;
				MarkDirty();
			}
			if (toMoveDown >= 0 && toMoveDown + 1 < static_cast<int>(m_EQSPreview.PipelineTests.size()))
			{
				std::swap(m_EQSPreview.PipelineTests[toMoveDown], m_EQSPreview.PipelineTests[toMoveDown + 1]);
				m_SelectedRuleIdx = toMoveDown + 1;
				MarkDirty();
			}
			if (toDelete >= 0 && toDelete < static_cast<int>(m_EQSPreview.PipelineTests.size()))
			{
				m_EQSPreview.PipelineTests.erase(m_EQSPreview.PipelineTests.begin() + toDelete);
				if (m_SelectedRuleIdx >= static_cast<int>(m_EQSPreview.PipelineTests.size()))
					m_SelectedRuleIdx = static_cast<int>(m_EQSPreview.PipelineTests.size()) - 1;
				MarkDirty();
			}

			// Add Rule Combo
			const std::vector<std::string> kAddRuleOptions = {
				BTTr("eqs.add_trace", "+ 视线遮挡测试 (Trace LOS)"),
				BTTr("eqs.add_distance", "+ 作战距离测试 (Distance)"),
				BTTr("eqs.add_dot", "+ 侧翼朝向夹角 (Dot Angle)"),
				BTTr("eqs.add_wall", "+ 掩体贴墙距离 (Wall Proximity)"),
				BTTr("eqs.add_height", "+ 高地地势优势 (Height)"),
				BTTr("eqs.add_overlap", "+ 障碍物重叠剔除 (Overlap)"),
				BTTr("eqs.add_friendly", "+ 友军间隔惩罚 (Friendly Penalty)"),
				BTTr("eqs.add_cover_res", "+ 掩体锁定占位防挤 (Cover Reservation)"),
				BTTr("eqs.add_pathfinding", "+ 寻路路径可达性 (Pathfinding)"),
				BTTr("eqs.add_fov", "+ 视场角范围判定 (Field of View)"),
				BTTr("eqs.add_script", "+ 自定义 Luau 脚本准则 (Custom Script)")
			};
			int addRuleIdx = -1;
			if (Wui::Combo(ctx, Wui::HashId("bt.eqs.add_rule_combo"),
				{ leftStartX + 8.0f, sy + 2.0f, leftW - 16.0f, 24.0f },
				BTTr("eqs.add_rule_placeholder", "+ 添加战术评价准则测试..."), kAddRuleOptions, addRuleIdx, theme))
			{
				if (addRuleIdx >= 0 && addRuleIdx < static_cast<int>(kAddRuleOptions.size()))
				{
					EQSTestItem newItem;
					newItem.Enabled = true;
					const char* defaultNames[] = {
						"Trace LOS", "Distance", "Dot Angle", "Wall Proximity", "Height",
						"Overlap Guard", "Friendly Spread", "Cover Reservation", "Pathfinding",
						"Field of View", "Custom Script"
					};
					newItem.Name = defaultNames[addRuleIdx];
					if (addRuleIdx == 0) { newItem.Type = 1; newItem.Purpose = 2; newItem.Weight = 1.8f; newItem.IdealValue = 1.0f; newItem.Context = 1; }
					else if (addRuleIdx == 1) { newItem.Type = 0; newItem.Purpose = 0; newItem.Weight = 1.0f; newItem.IdealValue = 10.0f; newItem.Curve = 1; newItem.Context = 1; }
					else if (addRuleIdx == 2) { newItem.Type = 2; newItem.Purpose = 0; newItem.Weight = 2.0f; newItem.IdealValue = 90.0f; newItem.Curve = 2; newItem.Context = 1; }
					else if (addRuleIdx == 3) { newItem.Type = 3; newItem.Purpose = 0; newItem.Weight = 1.2f; newItem.IdealValue = 0.85f; newItem.Curve = 2; newItem.Context = 0; }
					else if (addRuleIdx == 4) { newItem.Type = 4; newItem.Purpose = 0; newItem.Weight = 0.8f; newItem.IdealValue = 5.0f; newItem.Context = 1; }
					else if (addRuleIdx == 5) { newItem.Type = 5; newItem.Purpose = 1; newItem.Weight = 0.0f; newItem.Context = 0; }
					else if (addRuleIdx == 6) { newItem.Type = 6; newItem.Purpose = 0; newItem.Weight = 1.2f; newItem.IdealValue = 3.0f; newItem.Context = 3; }
					else if (addRuleIdx == 7) { newItem.Type = 7; newItem.Purpose = 1; newItem.Weight = 0.0f; newItem.IdealValue = 1.5f; newItem.Context = 0; }
					else if (addRuleIdx == 8) { newItem.Type = 9; newItem.Purpose = 2; newItem.Weight = 1.0f; newItem.IdealValue = 20.0f; newItem.FilterMax = 50.0f; newItem.Context = 1; }
					else if (addRuleIdx == 9) { newItem.Type = 10; newItem.Purpose = 0; newItem.Weight = 1.5f; newItem.IdealValue = 90.0f; newItem.Context = 1; }
					else if (addRuleIdx == 10) { newItem.Type = 8; newItem.Purpose = 2; newItem.Weight = 1.0f; newItem.Context = 1; }

					m_EQSPreview.PipelineTests.push_back(newItem);
					m_SelectedRuleIdx = static_cast<int>(m_EQSPreview.PipelineTests.size()) - 1;
					MarkDirty();
				}
			}

			curY += stackCardH + 10.0f;
		}
		// 4. Selected Rule Details Card
		{
			const Wui::WuiRect ruleCard { leftStartX, curY, leftW, ruleCardH };
			Wui::PanelBackground(ctx, ruleCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, ruleCard, theme.Border, theme.Radius, 1.0f);

			float ry = curY + 8.0f;

			if (m_SelectedRuleIdx >= 0 && m_SelectedRuleIdx < static_cast<int>(m_EQSPreview.PipelineTests.size()))
			{
				auto& curRule = m_EQSPreview.PipelineTests[m_SelectedRuleIdx];
				std::string ruleHead = BTFmt("eqs.rule_details_title", "[3. 选中规则详细参数: #{id} {name}]",
					{{"id", std::to_string(m_SelectedRuleIdx + 1)}, {"name", curRule.Name}});
				Wui::Label(ctx, { leftStartX + 8.0f, ry }, ruleHead.c_str(), theme.Accent, theme.FontSizeSmall);
				ry += 22.0f;

				const float fieldW = std::max(120.0f, leftW - labelW - 16.0f);

				// Row 1: Rule Name
				Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
					BTTr("eqs.rule_name_label", "规则名称:"), theme.Text, theme.FontSizeSmall);
				if (EditDraftText(ctx, Wui::HashId("bt.eqs.rule_name"),
					{ leftStartX + labelW, ry, fieldW, 22.0f }, curRule.Name, theme))
				{
					MarkDirty();
				}
				ry += 26.0f;

				if (curRule.Type == 8)
				{
					const auto label = BTTr("eqs.rule_script", "Rule script");
					Wui::Label(ctx, { leftStartX + 8.f, ry + theme.PadSmall }, label, theme.Text, theme.FontSizeSmall);
					Editor::AssetFieldOptions script;
					script.Extensions = ".lua|.luau";
					script.Enabled = !host.IsReadOnlyMode();
					script.Owner = m_LogicalPath + "/eqs/" + std::to_string(m_SelectedRuleIdx) + "/" + curRule.Name;
					script.Tooltip = BTTr("eqs.rule_script_tip", "Save the script reference with this query. Evaluation requires a registered evaluator.");
					if (Editor::AssetReferenceField(ctx, Wui::HashId("bt.eqs.rule_script"),
						{ leftStartX + labelW, ry, fieldW, theme.ControlHeight }, label, curRule.ScriptPath, script, host))
						MarkDirty();
					ry += theme.ControlHeight + theme.PadSmall;
				}

				// Row 2: Context Target
				Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
					BTTr("eqs.rule_ctx_label", "计算上下文 (Context):"), theme.Text, theme.FontSizeSmall);
				const std::vector<std::string> contextOptions = {
					BTTr("eqs.ctx_querier", "查询者自身 (Querier)"),
					BTTr("eqs.ctx_threat", "目标/威胁实体 (Threat)"),
					BTTr("eqs.ctx_all_threats", "所有感知到的敌对实体 (All Threats)"),
					BTTr("eqs.ctx_all_allies", "所有友军实体 (All Allies)")
				};
				int ctxIdx = std::clamp(static_cast<int>(curRule.Context), 0, 3);
				if (Wui::Combo(ctx, Wui::HashId("bt.eqs.rule_ctx_combo"),
					{ leftStartX + labelW, ry, fieldW, 22.0f }, "", contextOptions, ctxIdx, theme))
				{
					curRule.Context = static_cast<uint8_t>(ctxIdx);
					MarkDirty();
				}
				ry += 26.0f;

				// Row 3: Test Purpose
				Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
					BTTr("eqs.rule_purpose_label", "测试用途 (Purpose):"), theme.Text, theme.FontSizeSmall);
				const std::vector<std::string> purposeOptions = {
					BTTr("eqs.purp_score", "仅打分加权"),
					BTTr("eqs.purp_filter", "仅硬过滤"),
					BTTr("eqs.purp_both", "过滤并综合打分")
				};
				int purpIdx = std::clamp(static_cast<int>(curRule.Purpose), 0, 2);
				if (Wui::Segmented(ctx, Wui::HashId("bt.eqs.rule_purp_seg"),
					{ leftStartX + labelW, ry, fieldW, 22.0f }, purposeOptions, purpIdx, theme))
				{
					curRule.Purpose = static_cast<uint8_t>(purpIdx);
					MarkDirty();
				}
				ry += 26.0f;

				// Row 4: Scoring Curve
				Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
					BTTr("eqs.rule_curve_label", "评分曲线 (Curve):"), theme.Text, theme.FontSizeSmall);
				const std::vector<std::string> curveOptions = {
					BTTr("eqs.curve_linear", "线性递增 (Linear)"),
					BTTr("eqs.curve_inverse", "逆向递减 (Inverse)"),
					BTTr("eqs.curve_gaussian", "高斯钟形分布 (Gaussian)"),
					BTTr("eqs.curve_step", "阶梯阈值 (Step Threshold)")
				};
				int curveIdx = std::clamp(static_cast<int>(curRule.Curve), 0, 3);
				if (curRule.Purpose != 1)
				{
					if (Wui::Combo(ctx, Wui::HashId("bt.eqs.rule_curve_combo"),
						{ leftStartX + labelW, ry, fieldW, 22.0f }, "", curveOptions, curveIdx, theme))
					{
						curRule.Curve = static_cast<uint8_t>(curveIdx);
						MarkDirty();
					}
				}
				else
				{
					Wui::Label(ctx, { leftStartX + labelW, ry + 2.0f },
						BTTr("eqs.rule_filter_note", "硬过滤模式: 凡超出下方区间的候选点将被直接剔除"), theme.Warning, theme.FontSizeSmall);
				}
				ry += 26.0f;

				// Row 5: Scoring Parameters (Weight / Ideal / Sigma)
				if (curRule.Purpose != 1)
				{
					const float triW = (fieldW - 12.0f) / 3.0f;
					Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
						BTTr("eqs.rule_params_label", "数值与权重参数:"), theme.Text, theme.FontSizeSmall);
					if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_det_wt"),
						{ leftStartX + labelW, ry, triW, 22.0f }, curRule.Weight, 0.05f, -10.0f, 10.0f, theme))
					{
						MarkDirty();
					}
					Wui::Tooltip(ctx, { leftStartX + labelW, ry, triW, 22.0f },
						BTTr("eqs.weight_tooltip", "评分加权乘数 (Weight)"));

					if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_det_ideal"),
						{ leftStartX + labelW + triW + 6.0f, ry, triW, 22.0f }, curRule.IdealValue, 0.5f, 0.0f, 180.0f, theme))
					{
						MarkDirty();
					}
					Wui::Tooltip(ctx, { leftStartX + labelW + triW + 6.0f, ry, triW, 22.0f },
						BTTr("eqs.ideal_tooltip", "理想最佳目标值 (Ideal Value)"));

					if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_det_sigma"),
						{ leftStartX + labelW + (triW + 6.0f) * 2.0f, ry, triW, 22.0f }, curRule.GaussianSigma, 0.1f, 0.1f, 50.0f, theme))
					{
						MarkDirty();
					}
					Wui::Tooltip(ctx, { leftStartX + labelW + (triW + 6.0f) * 2.0f, ry, triW, 22.0f },
						BTTr("eqs.sigma_tooltip", "高斯钟形曲线宽度 (Gaussian Sigma)"));
				}
				else
				{
					Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
						BTTr("eqs.rule_params_label", "数值与权重参数:"), theme.TextMuted, theme.FontSizeSmall);
					Wui::Label(ctx, { leftStartX + labelW, ry + 2.0f }, "-", theme.TextMuted, theme.FontSizeSmall);
				}
				ry += 26.0f;

				// Row 6: Filter Range [Min, Max]
				if (curRule.Purpose != 0)
				{
					const float rangeHalfW = (fieldW - 6.0f) * 0.5f;
					Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
						BTTr("eqs.range_label", "硬过滤区间 [Min, Max]:"), theme.TextMuted, theme.FontSizeSmall);
					if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_fmin"),
						{ leftStartX + labelW, ry, rangeHalfW, 22.0f }, curRule.FilterMin, 0.1f, -1000.0f, 1000.0f, theme))
					{
						MarkDirty();
					}
					if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_fmax"),
						{ leftStartX + labelW + rangeHalfW + 6.0f, ry, rangeHalfW, 22.0f }, curRule.FilterMax, 0.1f, -1000.0f, 1000.0f, theme))
					{
						MarkDirty();
					}
				}
				else
				{
					Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f },
						BTTr("eqs.range_label", "硬过滤区间 [Min, Max]:"), theme.TextMuted, theme.FontSizeSmall);
					Wui::Label(ctx, { leftStartX + labelW, ry + 2.0f },
						BTTr("eqs.rule_score_note", "纯评分模式: 保留全部候选点，依据曲线给分"), theme.TextMuted, theme.FontSizeSmall);
				}
			}
			else
			{
				Wui::Label(ctx, { leftStartX + 8.0f, ry },
					BTTr("eqs.rule_none_selected", "请在上方规则管线列表中点击选择一条规则进行详细检视与配置"),
					theme.TextMuted, theme.FontSizeSmall);
			}

			curY += ruleCardH + 10.0f;
		}
		// =========================================================================
		// Right Column: Spatial Reasoning & Diagnostics
		// =========================================================================
		float rightY = isWide ? (rect.Y + pad - m_EqsScrollY) : curY;

		// 1. Run Reasoning Simulation Button
		{
			Wui::WuiTheme simTheme = theme;
			simTheme.ButtonBg = Wui::WuiColor { 0.16f, 0.45f, 0.35f, 0.95f };
			simTheme.Border = Wui::WuiColor { 0.25f, 0.85f, 0.55f, 1.0f };
			const std::string simBtnText = BTTr("eqs.run_sim_btn", "运行空间决策推理模拟");
			if (Wui::Button(ctx, Wui::HashId("bt.eqs.btn_sim_editor"),
				{ rightStartX, rightY, rightW, simBtnH }, simBtnText, simTheme))
			{
				Scene* scenePtr = host.GetActiveScene().get();
				Entity simEnt = host.GetSelectedEntity();
				ExecuteEQSPipeline(scenePtr, simEnt, m_EQSPreview);
				g_EQSPreviewState = m_EQSPreview;
				m_StatusFeedback = m_EQSPreview.LastStatus;
			}
			Wui::Tooltip(ctx, { rightStartX, rightY, rightW, simBtnH },
				BTTr("eqs.run_sim_tip", "执行当前 EQS 管线解算，并在 3D 视口中实时绘制候选点热力图与最佳掩体位置"));

			rightY += simBtnH + 10.0f;
		}

		// 2. Diagnostics Telemetry Card
		{
			const Wui::WuiRect metricsCard { rightStartX, rightY, rightW, metricsCardH };
			Wui::PanelBackground(ctx, metricsCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, metricsCard, theme.Border, theme.Radius, 1.0f);

			float my = rightY + 6.0f;
			Wui::Label(ctx, { rightStartX + 8.0f, my },
				BTTr("eqs.diag_title", "[空间决策推理诊断报告]"), theme.Accent, theme.FontSizeSmall);
			my += 20.0f;

			if (m_EQSPreview.Evaluated)
			{
				std::string l1 = BTFmt("eqs.diag_line1", "总采样点: {total} | 命中合格: {qual} | 硬过滤剔除: {filt} | 耗时: {time}ms",
					{{"total", std::to_string(m_EQSPreview.TotalSampleCount)},
					 {"qual", std::to_string(m_EQSPreview.QualifiedCount)},
					 {"filt", std::to_string(m_EQSPreview.HardFilteredCount)},
					 {"time", std::to_string(m_EQSPreview.ExecutionTimeMs)}});
				Wui::Label(ctx, { rightStartX + 8.0f, my },
					Wui::EllipsizeMiddleToWidth(ctx, l1, rightW - 16.0f, theme.FontSizeSmall), theme.Text, theme.FontSizeSmall);
				my += 20.0f;

				char bestScoreBuf[32];
				std::snprintf(bestScoreBuf, sizeof(bestScoreBuf), "%.2f", m_EQSPreview.BestScore);
				char bxBuf[32], byBuf[32], bzBuf[32];
				std::snprintf(bxBuf, sizeof(bxBuf), "%.1f", m_EQSPreview.BestCoverPos.x);
				std::snprintf(byBuf, sizeof(byBuf), "%.1f", m_EQSPreview.BestCoverPos.y);
				std::snprintf(bzBuf, sizeof(bzBuf), "%.1f", m_EQSPreview.BestCoverPos.z);
				std::string l2 = BTFmt("eqs.diag_line2", "最高战术得分: {score} | 最优掩体位置: ({x}, {y}, {z})",
					{{"score", bestScoreBuf}, {"x", bxBuf}, {"y", byBuf}, {"z", bzBuf}});
				Wui::Label(ctx, { rightStartX + 8.0f, my },
					Wui::EllipsizeMiddleToWidth(ctx, l2, rightW - 16.0f, theme.FontSizeSmall), theme.Success, theme.FontSizeSmall);
				my += 20.0f;
				const Wui::WuiRect distances { rightStartX + 8.0f, my, std::max(0.0f, rightW - 16.0f), 20.0f };
				char range[80];
				std::snprintf(range, sizeof(range), "%.3f – %.3f m", m_EQSPreview.MinSampleDistance,
					m_EQSPreview.MaxSampleDistance);
				const auto label = GameplayDraft::Text("Sample distances (XZ)", "采样点水平距离 (XZ)");
				RegisterStatus(Wui::HashId("bt.eqs.sample_range"), label, range, distances);
				Wui::LiteralLabel(ctx, distances, std::string(label) + "  " + range, theme.Text, theme.FontSizeSmall);
			}
			else
			{
				std::string l1 = BTTr("eqs.diag_awaiting1", "状态: 等待推理计算 (点击上方按钮在视口投射 3D 热力图)");
				std::string l2 = BTTr("eqs.diag_awaiting2", "在视口中点击任意候选采样点可检视其逐条规则得分明细");
				Wui::Label(ctx, { rightStartX + 8.0f, my },
					Wui::EllipsizeMiddleToWidth(ctx, l1, rightW - 16.0f, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
				my += 20.0f;
				Wui::Label(ctx, { rightStartX + 8.0f, my },
					Wui::EllipsizeMiddleToWidth(ctx, l2, rightW - 16.0f, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
			}

			rightY += metricsCardH + 10.0f;
		}

		// 3. Ranked Candidates Table Card
		{
			const Wui::WuiRect tableCard { rightStartX, rightY, rightW, tableCardH };
			Wui::PanelBackground(ctx, tableCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, tableCard, theme.Border, theme.Radius, 1.0f);

			float ty = rightY + 6.0f;
			Wui::Label(ctx, { rightStartX + 8.0f, ty },
				BTTr("eqs.top_title", "[最优候选位置排序 (Top Ranked)]"), theme.Accent, theme.FontSizeSmall);
			ty += 20.0f;

			Wui::Label(ctx, { rightStartX + 8.0f, ty },
				Wui::EllipsizeMiddleToWidth(ctx, BTTr("eqs.table_header", "#      坐标 (X, Y, Z)             综合得分    状态"), rightW - 16.0f, theme.FontSizeSmall),
				theme.TextMuted, theme.FontSizeSmall);
			ty += 18.0f;

			if (m_EQSPreview.Candidates.empty())
			{
				Wui::Label(ctx, { rightStartX + 8.0f, ty + 10.0f },
					BTTr("eqs.top_empty", "暂无候选点数据。请先执行空间决策推理模拟。"), theme.TextMuted, theme.FontSizeSmall);
			}
			else
			{
				std::vector<std::pair<size_t, float>> validCandidates;
				for (size_t ci = 0; ci < m_EQSPreview.Candidates.size(); ++ci)
				{
					if (!m_EQSPreview.Candidates[ci].FilteredOut)
					{
						validCandidates.push_back({ ci, m_EQSPreview.Candidates[ci].TotalScore });
					}
				}
				std::sort(validCandidates.begin(), validCandidates.end(), [](const auto& a, const auto& b) {
					return a.second > b.second;
				});

				const size_t showCount = std::min((size_t)5, validCandidates.size());
				for (size_t vi = 0; vi < showCount; ++vi)
				{
					const size_t candIdx = validCandidates[vi].first;
					const auto& cand = m_EQSPreview.Candidates[candIdx];
					const bool isSelected = (m_EQSPreview.SelectedCandidateIdx == static_cast<int>(candIdx));

					Wui::WuiTheme rowTheme = theme;
					if (isSelected)
					{
						rowTheme.ButtonBg = theme.Accent;
					}
					else if (vi == 0)
					{
						rowTheme.ButtonBg = Wui::WuiColor { 0.35f, 0.28f, 0.10f, 0.85f };
					}
					else
					{
						rowTheme.ButtonBg = theme.PanelBg;
					}

					char rowLabel[128];
					const std::string rankBadge = (vi == 0)
						? BTTr("eqs.best_badge", "[最优]")
						: BTTr("eqs.alt_badge", "[备选]");
					std::snprintf(rowLabel, sizeof(rowLabel), "#%zu %s (%.1f, %.1f, %.1f)   %.2f",
						vi + 1, rankBadge.c_str(), cand.Position.x, cand.Position.y, cand.Position.z, cand.TotalScore);

					std::string clippedRow = Wui::EllipsizeMiddleToWidth(ctx, rowLabel, rightW - 20.0f, theme.FontSizeSmall);
					if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.cand_row.") + std::to_string(candIdx)).c_str()),
						{ rightStartX + 8.0f, ty, rightW - 16.0f, 22.0f }, clippedRow.c_str(), rowTheme))
					{
						m_EQSPreview.SelectedCandidateIdx = static_cast<int>(candIdx);
						g_EQSPreviewState = m_EQSPreview;
						g_EQSPreviewState.BestCoverPos = cand.Position;
					}
					Wui::Tooltip(ctx, { rightStartX + 8.0f, ty, rightW - 16.0f, 22.0f }, rowLabel);

					ty += 24.0f;
				}
			}

			rightY += tableCardH + 10.0f;
		}

		// 4. Score Breakdown Inspector Card
		{
			const Wui::WuiRect breakCard { rightStartX, rightY, rightW, breakCardH };
			Wui::PanelBackground(ctx, breakCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, breakCard, theme.Border, theme.Radius, 1.0f);

			float by = rightY + 6.0f;
			Wui::Label(ctx, { rightStartX + 8.0f, by },
				BTTr("eqs.breakdown_title", "[候选点得分明细检视器]"), theme.Success, theme.FontSizeSmall);
			by += 22.0f;

			int activeInspectIdx = m_EQSPreview.SelectedCandidateIdx;
			if (activeInspectIdx < 0 && !m_EQSPreview.Candidates.empty())
			{
				for (size_t ci = 0; ci < m_EQSPreview.Candidates.size(); ++ci)
				{
					if (!m_EQSPreview.Candidates[ci].FilteredOut)
					{
						activeInspectIdx = static_cast<int>(ci);
						break;
					}
				}
			}

			if (activeInspectIdx >= 0 && activeInspectIdx < static_cast<int>(m_EQSPreview.Candidates.size()))
			{
				const auto& inspectCand = m_EQSPreview.Candidates[activeInspectIdx];
				char scoreBuf[32], pxBuf[32], pyBuf[32], pzBuf[32];
				std::snprintf(scoreBuf, sizeof(scoreBuf), "%.2f", inspectCand.TotalScore);
				std::snprintf(pxBuf, sizeof(pxBuf), "%.1f", inspectCand.Position.x);
				std::snprintf(pyBuf, sizeof(pyBuf), "%.1f", inspectCand.Position.y);
				std::snprintf(pzBuf, sizeof(pzBuf), "%.1f", inspectCand.Position.z);
				std::string ptTitle = BTFmt("eqs.breakdown_pos", "位置 ({x}, {y}, {z}) - 综合总分: {score}",
					{{"x", pxBuf}, {"y", pyBuf}, {"z", pzBuf}, {"score", scoreBuf}});
				Wui::Label(ctx, { rightStartX + 8.0f, by },
					Wui::EllipsizeMiddleToWidth(ctx, ptTitle, rightW - 16.0f, theme.FontSizeSmall), theme.Accent, theme.FontSizeSmall);
				by += 20.0f;

				for (size_t ri = 0; ri < m_EQSPreview.PipelineTests.size(); ++ri)
				{
					const auto& rule = m_EQSPreview.PipelineTests[ri];
					float scoreVal = (ri < inspectCand.TestScores.size()) ? inspectCand.TestScores[ri] : 0.0f;
					float rawVal = (ri < inspectCand.TestRawValues.size()) ? inspectCand.TestRawValues[ri] : 0.0f;

					char rawBuf[32], scoreBuf[32];
					std::snprintf(rawBuf, sizeof(rawBuf), "%.1f", rawVal);
					std::snprintf(scoreBuf, sizeof(scoreBuf), "%.2f", scoreVal);
					std::string ruleBreakdown = BTFmt("eqs.breakdown_row", "- {name}: 读数 {raw} | 得分 +{score}",
						{{"name", rule.Name}, {"raw", rawBuf}, {"score", scoreBuf}});
					Wui::Label(ctx, { rightStartX + 12.0f, by },
						Wui::EllipsizeMiddleToWidth(ctx, ruleBreakdown, rightW - 24.0f, theme.FontSizeSmall), theme.Text, theme.FontSizeSmall);
					by += 18.0f;
				}
			}
			else
			{
				Wui::Label(ctx, { rightStartX + 8.0f, by + 10.0f },
					BTTr("eqs.breakdown_empty", "请先在视口中选择或运行空间推理以检视逐条规则得分明细"), theme.TextMuted, theme.FontSizeSmall);
			}

			rightY += breakCardH + 10.0f;
		}

		Wui::EndScrollArea(ctx);

		if (totalContentH > availH + 1.0f)
		{
			const Wui::WuiRect sbRect { rect.X + rect.W - 8.0f, rect.Y, 8.0f, availH };
			Wui::ScrollBar(ctx, Wui::HashId("bt.eqs.scrollbar"), sbRect, totalContentH, availH, m_EqsScrollY, theme, false);
		}
	}

}

namespace World
{
	void BehaviorTreeEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_SelectedNodeId, m_SelectedRuleIdx, m_EqsScrollY, m_PresetModeIdx, m_ActiveTab);
		view.Copy(m_EQSPreview.ConfigTab, m_EQSPreview.SelectedCandidateIdx);
	}
}
