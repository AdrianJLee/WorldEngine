#include "wldpch.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/Utils/Paths.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Shell/EditorShell.h"
#include "WUI/Common/EQSPreviewState.h"
#include "World/Level/AI/EQS/EQSAsset.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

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
		Gameplay::BlackboardKeyType ParseKeyType(const std::string& typeStr)
		{
			if (typeStr == "Bool") return Gameplay::BlackboardKeyType::Bool;
			if (typeStr == "Int" || typeStr == "Int32") return Gameplay::BlackboardKeyType::Int32;
			if (typeStr == "Float") return Gameplay::BlackboardKeyType::Float;
			if (typeStr == "Double") return Gameplay::BlackboardKeyType::Double;
			if (typeStr == "Vector2" || typeStr == "Vec2") return Gameplay::BlackboardKeyType::Vector2;
			if (typeStr == "Vector3" || typeStr == "Vec3") return Gameplay::BlackboardKeyType::Vector3;
			if (typeStr == "Vector4" || typeStr == "Vec4" || typeStr == "Color" || typeStr == "Quat") return Gameplay::BlackboardKeyType::Vector4;
			if (typeStr == "Entity") return Gameplay::BlackboardKeyType::Entity;
			if (typeStr == "String") return Gameplay::BlackboardKeyType::String;
			if (typeStr.rfind("ArrayFloat", 0) == 0 || typeStr == "FloatArray" || typeStr == "Float[]") return Gameplay::BlackboardKeyType::ArrayFloat;
			if (typeStr.rfind("ArrayInt", 0) == 0 || typeStr == "IntArray" || typeStr == "Int[]") return Gameplay::BlackboardKeyType::ArrayInt32;
			if (typeStr.rfind("ArrayVector3", 0) == 0 || typeStr == "Vector3Array" || typeStr == "Vec3[]" || typeStr == "Waypoints") return Gameplay::BlackboardKeyType::ArrayVector3;
			if (typeStr.rfind("ArrayEntity", 0) == 0 || typeStr == "EntityArray" || typeStr == "Entity[]" || typeStr == "PerceivedThreats") return Gameplay::BlackboardKeyType::ArrayEntity;
			if (typeStr.rfind("ArrayString", 0) == 0 || typeStr == "StringArray" || typeStr == "String[]") return Gameplay::BlackboardKeyType::ArrayString;
			return Gameplay::BlackboardKeyType::Float;
		}

		Gameplay::BlackboardValue ParseKeyValue(Gameplay::BlackboardKeyType type, const std::string& valStr)
		{
			switch (type)
			{
			case Gameplay::BlackboardKeyType::Bool:
				return (valStr == "true" || valStr == "1");
			case Gameplay::BlackboardKeyType::Int32:
				try { return static_cast<int32_t>(std::stoi(valStr)); } catch (...) { return int32_t(0); }
			case Gameplay::BlackboardKeyType::Float:
				try { return std::stof(valStr); } catch (...) { return 0.0f; }
			case Gameplay::BlackboardKeyType::Double:
				try { return std::stod(valStr); } catch (...) { return 0.0; }
			case Gameplay::BlackboardKeyType::Vector2:
			{
				float x = 0.0f, y = 0.0f;
				if (std::sscanf(valStr.c_str(), "[%f, %f]", &x, &y) == 2 ||
				    std::sscanf(valStr.c_str(), "%f,%f", &x, &y) == 2)
					return glm::vec2(x, y);
				return glm::vec2(0.0f);
			}
			case Gameplay::BlackboardKeyType::Vector3:
			{
				float x = 0.0f, y = 0.0f, z = 0.0f;
				if (std::sscanf(valStr.c_str(), "[%f, %f, %f]", &x, &y, &z) == 3 ||
				    std::sscanf(valStr.c_str(), "%f,%f,%f", &x, &y, &z) == 3 ||
				    std::sscanf(valStr.c_str(), "%f %f %f", &x, &y, &z) == 3)
				{
					return glm::vec3(x, y, z);
				}
				return glm::vec3(0.0f);
			}
			case Gameplay::BlackboardKeyType::Vector4:
			{
				float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
				if (std::sscanf(valStr.c_str(), "[%f, %f, %f, %f]", &x, &y, &z, &w) == 4 ||
				    std::sscanf(valStr.c_str(), "%f,%f,%f,%f", &x, &y, &z, &w) == 4)
					return glm::vec4(x, y, z, w);
				return glm::vec4(0.0f);
			}
			case Gameplay::BlackboardKeyType::Entity:
				try { return static_cast<uint32_t>(std::stoul(valStr)); } catch (...) { return uint32_t(0); }
			case Gameplay::BlackboardKeyType::String:
				return valStr;
			case Gameplay::BlackboardKeyType::ArrayFloat:
			{
				std::vector<float> vec;
				std::stringstream ss(valStr);
				float f;
				while (ss >> f) { vec.push_back(f); if (ss.peek() == ',' || ss.peek() == ' ') ss.ignore(); }
				return vec;
			}
			case Gameplay::BlackboardKeyType::ArrayInt32:
			{
				std::vector<int32_t> vec;
				std::stringstream ss(valStr);
				int32_t i;
				while (ss >> i) { vec.push_back(i); if (ss.peek() == ',' || ss.peek() == ' ') ss.ignore(); }
				return vec;
			}
			case Gameplay::BlackboardKeyType::ArrayEntity:
			{
				std::vector<uint32_t> vec;
				std::stringstream ss(valStr);
				uint32_t e;
				while (ss >> e) { vec.push_back(e); if (ss.peek() == ',' || ss.peek() == ' ') ss.ignore(); }
				return vec;
			}
			case Gameplay::BlackboardKeyType::ArrayString:
			{
				std::vector<std::string> vec;
				std::stringstream ss(valStr);
				std::string s;
				while (std::getline(ss, s, ',')) { if (!s.empty()) vec.push_back(s); }
				return vec;
			}
			case Gameplay::BlackboardKeyType::ArrayVector3:
			{
				std::vector<glm::vec3> vec;
				const char* p = valStr.c_str();
				float x, y, z;
				while ((p = std::strchr(p, '[')) != nullptr)
				{
					if (std::sscanf(p, "[%f, %f, %f]", &x, &y, &z) == 3)
						vec.push_back(glm::vec3(x, y, z));
					p++;
				}
				return vec;
			}
			default:
				return 0.0f;
			}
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
		m_Nodes.clear();
		m_BlackboardKeys.clear();

		m_LogicalPath = "assets/ai/new_behavior_tree.wbt";
		m_AssetName = "new_behavior_tree";
		m_Dirty = false;

		m_Nodes.push_back({ 1, 0, BTNodeKind::Selector, "Root Selector", "Root Selector", "", "", 0.0f, "" });

		m_NextNodeId = 2;
		m_SelectedNodeId = 1;
		m_StatusFeedback = BTTr("status.clean_bt", "Clean Behavior Tree initialized");
		UpdateTitle();
	}

	std::filesystem::path BehaviorTreeEditorPanel::ResolvePhysicalPath(const std::string& logicalPath) const
	{
		std::string logical = logicalPath;
		std::replace(logical.begin(), logical.end(), '\\', '/');
		if (logical.rfind("engine/", 0) == 0 || logical.rfind("Engine/", 0) == 0)
		{
			std::error_code engEc;
			const auto& engineRoot = Paths::EngineContentRoot();
			if (!engineRoot.empty())
			{
				std::filesystem::path fromEngine = engineRoot / logical.substr(7);
				if (std::filesystem::exists(fromEngine, engEc) && std::filesystem::is_regular_file(fromEngine, engEc))
					return std::filesystem::absolute(fromEngine);
			}
		}
		if (logical.rfind("assets/", 0) == 0)
			logical = logical.substr(7);

		std::filesystem::path p(logical);
		std::error_code ec;
		if (std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec))
			return std::filesystem::absolute(p);

		const auto& assetRoot = Paths::AssetRoot();
		if (!assetRoot.empty())
		{
			std::filesystem::path fromAssetRoot = assetRoot / p;
			if (std::filesystem::exists(fromAssetRoot, ec) && std::filesystem::is_regular_file(fromAssetRoot, ec))
				return std::filesystem::absolute(fromAssetRoot);
		}

		const auto& projDir = Paths::ProjectDir();
		if (!projDir.empty())
		{
			std::filesystem::path fromProj = projDir / "assets" / p;
			if (std::filesystem::exists(fromProj, ec) && std::filesystem::is_regular_file(fromProj, ec))
				return std::filesystem::absolute(fromProj);
		}

		return std::filesystem::absolute(assetRoot / p);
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

	void BehaviorTreeEditorPanel::NewAsset()
	{
		if (m_Mode == EditorMode::Blackboard)
		{
			m_BlackboardAsset.Clear();
			m_BlackboardKeys = {
				{ "TargetPos", "Vector3", "[0.0, 0.0, 0.0]" },
				{ "TargetEntity", "Entity", "0" },
				{ "HasThreat", "Bool", "false" },
				{ "Value", "Float", "0.0" }
			};
			m_LogicalPath = "assets/ai/new_blackboard.wbb";
			m_AssetName = "new_blackboard";
			m_Dirty = true;
			m_StatusFeedback = BTTr("status.new_bb", "New Blackboard Asset created");
			UpdateTitle();
			return;
		}
		if (m_Mode == EditorMode::EQSQuery)
		{
			m_LogicalPath = "assets/ai/new_eqs_query.weqs";
			m_AssetName = "new_eqs_query";
			m_EQSAsset = EQS::EQSAsset();
			m_EQSAsset.Name = "new_eqs_query";
			m_Dirty = true;
			m_StatusFeedback = BTTr("status.new_eqs", "New EQS Asset created");
			UpdateTitle();
			return;
		}

		m_Nodes.clear();
		m_BlackboardKeys.clear();
		m_BoundBlackboardPath.clear();
		m_NextNodeId = 1;
		m_SelectedNodeId = 0;
		m_LogicalPath = "assets/ai/new_behavior_tree.wbt";
		m_AssetName = "new_behavior_tree";
		m_Dirty = true;
		m_StatusFeedback = BTTr("status.new_bt", "New empty Behavior Tree created");
		UpdateTitle();
	}

	bool BehaviorTreeEditorPanel::LoadAsset(const std::string& logicalPath)
	{
		std::string normalized = logicalPath;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		std::filesystem::path physical = ResolvePhysicalPath(normalized);

		const bool isWeqs = (normalized.rfind(".weqs") != std::string::npos || normalized.rfind(".weqsquery") != std::string::npos);
		if (isWeqs)
		{
			m_Mode = EditorMode::EQSQuery;
			m_LogicalPath = normalized;
			m_AssetName = physical.stem().string();

			std::string error;
			if (!m_EQSAsset.LoadFromFile(physical.string(), &error))
			{
				m_EQSAsset.Name = m_AssetName;
				m_EQSAsset.GeneratorDesc.Type = "ProjectedGrid";
				m_EQSAsset.GeneratorDesc.Radius = 20.0f;
				m_EQSAsset.GeneratorDesc.Spacing = 2.0f;
				m_Dirty = true;
				m_StatusFeedback = "New EQS Asset: " + normalized;
			}
			else
			{
				m_Dirty = false;
				m_StatusFeedback = "Loaded EQS Asset (.weqs): " + m_LogicalPath;
			}

			g_EQSPreviewState.PipelineTests.clear();
			for (const auto& td : m_EQSAsset.Tests)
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
				g_EQSPreviewState.PipelineTests.push_back(item);
			}
			g_EQSPreviewState.GeneratorMode = (m_EQSAsset.GeneratorDesc.Type == "Circle") ? 1
				: ((m_EQSAsset.GeneratorDesc.Type == "AroundObstacles") ? 2 : 0);
			g_EQSPreviewState.QueryRadius = m_EQSAsset.GeneratorDesc.Radius;
			g_EQSPreviewState.GridSpacing = m_EQSAsset.GeneratorDesc.Spacing;
			g_EQSPreviewState.BoundAssetPath = m_LogicalPath;
			UpdateTitle();
			return true;
		}

		const bool isWbb = (normalized.rfind(".wbb") != std::string::npos || normalized.rfind(".wblackboard") != std::string::npos);

		if (isWbb)
		{
			m_Mode = EditorMode::Blackboard;
			m_ActiveTab = ViewTab::Blackboard;
			m_LogicalPath = normalized;
			m_AssetName = physical.stem().string();

			std::string error;
			if (!m_BlackboardAsset.LoadFromFile(physical.string(), &error))
			{
				m_BlackboardAsset.Clear();
				m_BlackboardKeys = {
					{ "TargetPos", "Vector3", "[0.0, 0.0, 0.0]" },
					{ "TargetEntity", "Entity", "0" },
					{ "HasThreat", "Bool", "false" },
					{ "Value", "Float", "0.0" }
				};
				m_Dirty = true;
				m_StatusFeedback = "New Blackboard Asset: " + normalized;
				return true;
			}

			m_BlackboardKeys.clear();
			for (const auto& k : m_BlackboardAsset.GetKeys())
			{
				std::string valStr = "0.0";
				if (std::holds_alternative<bool>(k.DefaultValue)) valStr = std::get<bool>(k.DefaultValue) ? "true" : "false";
				else if (std::holds_alternative<int32_t>(k.DefaultValue)) valStr = std::to_string(std::get<int32_t>(k.DefaultValue));
				else if (std::holds_alternative<float>(k.DefaultValue)) valStr = std::to_string(std::get<float>(k.DefaultValue));
				else if (std::holds_alternative<glm::vec3>(k.DefaultValue))
				{
					const auto& v = std::get<glm::vec3>(k.DefaultValue);
					valStr = "[" + std::to_string(v.x) + ", " + std::to_string(v.y) + ", " + std::to_string(v.z) + "]";
				}
				else if (std::holds_alternative<uint32_t>(k.DefaultValue)) valStr = std::to_string(std::get<uint32_t>(k.DefaultValue));
				else if (std::holds_alternative<std::string>(k.DefaultValue)) valStr = std::get<std::string>(k.DefaultValue);

				std::string typeStr = "Float";
				switch (k.Type)
				{
				case Gameplay::BlackboardKeyType::Bool: typeStr = "Bool"; break;
				case Gameplay::BlackboardKeyType::Int32: typeStr = "Int"; break;
				case Gameplay::BlackboardKeyType::Float: typeStr = "Float"; break;
				case Gameplay::BlackboardKeyType::Vector3: typeStr = "Vector3"; break;
				case Gameplay::BlackboardKeyType::Entity: typeStr = "Entity"; break;
				case Gameplay::BlackboardKeyType::String: typeStr = "String"; break;
				}
				m_BlackboardKeys.push_back({ k.Name, typeStr, valStr });
			}

			m_Dirty = false;
			m_StatusFeedback = BTTr("status.loaded_bb", "Loaded Blackboard Asset (.wbb): ") + m_LogicalPath;
			UpdateTitle();
			return true;
		}

		m_Mode = EditorMode::BehaviorTree;
		m_ActiveTab = ViewTab::TreeOutline;

		std::string error;
		if (!m_Asset.LoadFromFile(physical.string(), &error))
		{
			SetDefaultTemplate();
			m_LogicalPath = normalized;
			m_AssetName = physical.stem().string();
			m_Dirty = true;
			m_StatusFeedback = "Asset not ready or unreadable: " + normalized + " (Switched to default template)";
			return true;
		}

		m_Nodes = m_Asset.Nodes();
		m_BoundBlackboardPath = m_Asset.GetBlackboardAssetPath();
		m_LogicalPath = normalized;
		m_AssetName = physical.stem().string();

		if (!m_BoundBlackboardPath.empty())
		{
			std::filesystem::path bbPhys = ResolvePhysicalPath(m_BoundBlackboardPath);
			std::string bbErr;
			if (m_BlackboardAsset.LoadFromFile(bbPhys.string(), &bbErr))
			{
				m_BlackboardKeys.clear();
				for (const auto& k : m_BlackboardAsset.GetKeys())
				{
					std::string valStr = "0.0";
					if (std::holds_alternative<bool>(k.DefaultValue)) valStr = std::get<bool>(k.DefaultValue) ? "true" : "false";
					else if (std::holds_alternative<int32_t>(k.DefaultValue)) valStr = std::to_string(std::get<int32_t>(k.DefaultValue));
					else if (std::holds_alternative<float>(k.DefaultValue)) valStr = std::to_string(std::get<float>(k.DefaultValue));
					else if (std::holds_alternative<glm::vec3>(k.DefaultValue))
					{
						const auto& v = std::get<glm::vec3>(k.DefaultValue);
						valStr = "[" + std::to_string(v.x) + ", " + std::to_string(v.y) + ", " + std::to_string(v.z) + "]";
					}
					else if (std::holds_alternative<uint32_t>(k.DefaultValue)) valStr = std::to_string(std::get<uint32_t>(k.DefaultValue));
					else if (std::holds_alternative<std::string>(k.DefaultValue)) valStr = std::get<std::string>(k.DefaultValue);

					std::string typeStr = "Float";
					switch (k.Type)
					{
					case Gameplay::BlackboardKeyType::Bool: typeStr = "Bool"; break;
					case Gameplay::BlackboardKeyType::Int32: typeStr = "Int"; break;
					case Gameplay::BlackboardKeyType::Float: typeStr = "Float"; break;
					case Gameplay::BlackboardKeyType::Vector3: typeStr = "Vector3"; break;
					case Gameplay::BlackboardKeyType::Entity: typeStr = "Entity"; break;
					case Gameplay::BlackboardKeyType::String: typeStr = "String"; break;
					}
					m_BlackboardKeys.push_back({ k.Name, typeStr, valStr });
				}
			}
			else
			{
				m_BlackboardKeys = m_Asset.BlackboardKeys();
			}
		}
		else
		{
			m_BlackboardKeys = m_Asset.BlackboardKeys();
		}

		m_Dirty = false;
		m_StatusFeedback = BTTr("status.loaded_bt", "Loaded Behavior Tree (.wbt): ") + m_LogicalPath;
		UpdateTitle();

		m_NextNodeId = 1;
		for (const auto& node : m_Nodes)
		{
			if (node.Id >= m_NextNodeId)
				m_NextNodeId = node.Id + 1;
		}
		m_SelectedNodeId = m_Nodes.empty() ? 1 : m_Nodes[0].Id;
		return true;
	}

	bool BehaviorTreeEditorPanel::SaveAsset()
	{
		std::filesystem::path physical = ResolvePhysicalPath(m_LogicalPath);
		std::error_code ec;
		if (physical.has_parent_path())
			std::filesystem::create_directories(physical.parent_path(), ec);

		if (m_Mode == EditorMode::Blackboard)
		{
			m_BlackboardAsset.Clear();
			for (const auto& k : m_BlackboardKeys)
			{
				Gameplay::BlackboardKeyDesc desc;
				desc.Name = k.KeyName;
				desc.Type = ParseKeyType(k.TypeName);
				desc.DefaultValue = ParseKeyValue(desc.Type, k.DefaultValue);
				m_BlackboardAsset.AddKey(desc);
			}

			std::string error;
			if (!m_BlackboardAsset.SaveToFile(physical.string(), &error))
			{
				m_StatusFeedback = "Failed to save blackboard asset: " + error;
				return false;
			}
			m_Dirty = false;
			m_StatusFeedback = BTTr("status.save_bb_success", "Blackboard asset saved successfully (.wbb): ") + m_LogicalPath;
			UpdateTitle();
			return true;
		}
		if (m_Mode == EditorMode::EQSQuery)
		{
			std::filesystem::path physical = ResolvePhysicalPath(m_LogicalPath);
			m_EQSAsset.Name = m_AssetName;
			m_EQSAsset.GeneratorDesc.Radius = g_EQSPreviewState.QueryRadius;
			m_EQSAsset.GeneratorDesc.Spacing = g_EQSPreviewState.GridSpacing;
			m_EQSAsset.GeneratorDesc.Type = (g_EQSPreviewState.GeneratorMode == 1) ? "Circle"
				: ((g_EQSPreviewState.GeneratorMode == 2) ? "AroundObstacles" : "ProjectedGrid");

			m_EQSAsset.Tests.clear();
			for (const auto& t : g_EQSPreviewState.PipelineTests)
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
				const char* typeStrs[] = { "Distance", "Trace", "Dot", "WallProximity", "Height", "Overlap", "FriendlyPenalty", "CoverReservation", "Scripted" };
				if (t.Type < 9) td.TestType = typeStrs[t.Type];
				td.ContextType = (t.Context == 0) ? "Querier" : ((t.Context == 1) ? "Target" : "AllThreats");
				m_EQSAsset.Tests.push_back(td);
			}

			std::string error;
			if (!m_EQSAsset.SaveToFile(physical.string(), &error))
			{
				m_StatusFeedback = "EQS :" + error;
				return false;
			}
			m_Dirty = false;
			m_StatusFeedback = BTTr("status.save_eqs_success", "EQS asset saved successfully (.weqs): ") + m_LogicalPath;
			UpdateTitle();
			return true;
		}

		m_Asset.Nodes() = m_Nodes;
		m_Asset.SetBlackboardAssetPath(m_BoundBlackboardPath);
		if (m_BoundBlackboardPath.empty())
		{
			m_Asset.BlackboardKeys() = m_BlackboardKeys;
		}

		std::string error;
		if (!m_Asset.SaveToFile(physical.string(), &error))
		{
			m_StatusFeedback = "Failed to save behavior tree: " + error;
			return false;
		}

		m_Dirty = false;
		m_StatusFeedback = BTTr("status.save_bt_success", "Behavior tree saved successfully (.wbt): ") + m_LogicalPath;
		UpdateTitle();
		return true;
	}

	bool BehaviorTreeEditorPanel::ReloadAsset()
	{
		return LoadAsset(m_LogicalPath);
	}

	bool BehaviorTreeEditorPanel::ApplyToSelected(PanelHost& host)
	{
		Entity entity = host.GetSelectedEntity();
		if (!entity.IsValid())
		{
			m_StatusFeedback = BTTr("status.apply_no_entity", "Apply failed: no entity selected in the viewport");
			return false;
		}

		if (!entity.HasComponent<BehaviorTreeComponent>())
		{
			entity.AddComponent<BehaviorTreeComponent>();
		}

		auto& bt = entity.GetComponent<BehaviorTreeComponent>();
		uint32_t assetHash = static_cast<uint32_t>(std::hash<std::string>{}(m_LogicalPath));
		bt.TreeAssetId = assetHash;
		bt.Enabled = 1;
		host.MarkDocumentDirty();

		m_StatusFeedback = BTTr("status.applied_to_entity", "Bound behavior tree to entity #") + std::to_string(static_cast<uint32_t>(static_cast<entt::entity>(entity)));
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
			child.Title = "Selector Node " + std::to_string(child.Id);
			break;
		case BTNodeKind::Sequence:
			child.Title = "Sequence Node " + std::to_string(child.Id);
			break;
		case BTNodeKind::Condition:
			child.Title = "Condition Node " + std::to_string(child.Id);
			child.ConditionType = "HasTarget";
			child.FloatParam = 0.0f;
			break;
		case BTNodeKind::Action:
			child.Title = "Action Node " + std::to_string(child.Id);
			child.ActionType = "Wait";
			child.FloatParam = 2.0f;
			break;
		}

		m_Nodes.push_back(child);
		m_SelectedNodeId = child.Id;
		m_Dirty = true;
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
		m_Dirty = true;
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
			m_Dirty = true;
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
			m_Dirty = true;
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
		if (!s_PendingOpenPath.empty())
		{
			std::string path = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadAsset(path);
		}

		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);

		const float toolbarH = 38.0f;
		const float debuggerH = (m_Mode == EditorMode::BehaviorTree) ? 150.0f : 0.0f;
		const float centerH = std::max(100.0f, rect.H - toolbarH - debuggerH);

		const Wui::WuiRect toolbarRect { rect.X, rect.Y, rect.W, toolbarH };
		const Wui::WuiRect centerRect { rect.X, rect.Y + toolbarH, rect.W, centerH };

		RenderToolbar(ctx, toolbarRect, host);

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
			RenderBlackboard(ctx, centerRect);
		}

		if (m_Mode == EditorMode::BehaviorTree)
		{
			const Wui::WuiRect debuggerRect { rect.X, rect.Y + toolbarH + centerH, rect.W, debuggerH };
			RenderLiveDebugger(ctx, debuggerRect, host);
		}
	}

	void BehaviorTreeEditorPanel::RenderToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.CardBg, 0.0f);
		Wui::HighlightOutline(ctx, rect, theme.Border, 0.0f, 1.0f);

		const float curY = rect.Y + 6.0f;
		const float btnH = 26.0f;
		float leftX = rect.X + 10.0f;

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

		// 2. Right-aligned action buttons
		float rightX = rect.X + rect.W - 10.0f;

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
			SaveAsset();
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
			const std::string applyLabel = BTTr("toolbar.apply", "Apply to Selected Entity");
			const float applyW = std::max(120.0f, ctx.MeasureTextWidth(applyLabel, theme.FontSizeSmall) + 20.0f);
			rightX -= applyW;
			if (Wui::Button(ctx, Wui::HashId("bt.tb.apply"), { rightX, curY, applyW, btnH }, applyLabel, applyTheme))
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

		for (uint32_t rootId : rootNodes)
		{
			RenderNodeCard(ctx, rootId, 0, listY, rect, host);
		}
	}

	void BehaviorTreeEditorPanel::RenderNodeCard(Wui::WuiContext& ctx, uint32_t nodeId, int depth, float& curY, const Wui::WuiRect& rect, PanelHost& host)
	{
		BTNodeDesc* node = FindNode(nodeId);
		if (!node) return;

		const Wui::WuiTheme& theme = host.Theme();
		const float indent = static_cast<float>(depth) * 22.0f;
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
			if (bt.Status == BehaviorStatus::Running && bt.CurrentNodeIndex == nodeId)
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

		const auto& inputState = ctx.Input();
		if (inputState.MousePos.x >= cardRect.X && inputState.MousePos.x <= cardRect.X + cardRect.W &&
			inputState.MousePos.y >= cardRect.Y && inputState.MousePos.y <= cardRect.Y + cardRect.H)
		{
			if (inputState.MouseClicked[0])
			{
				m_SelectedNodeId = nodeId;
			}
		}

		const Wui::WuiRect badgeRect { cardX + 4.0f, curY + 6.0f, 38.0f, 22.0f };
		Wui::WuiColor badgeBg = NodeKindToColor(node->Kind);
		Wui::PanelBackground(ctx, badgeRect, badgeBg, theme.Radius);
		Wui::Label(ctx, { cardX + 11.0f, curY + 9.0f }, NodeKindToBadge(node->Kind), Wui::WuiColor { 1.0f, 1.0f, 1.0f, 1.0f }, theme.FontSizeSmall);

		float titleX = cardX + 48.0f;
		std::string titleStr = node->Title;
		if (isNodeRunning) titleStr += BTTr("card.running_suffix", " [RUNNING]");
		Wui::WuiColor titleColor = isNodeRunning ? Wui::WuiColor { 1.0f, 0.85f, 0.20f, 1.0f } : (isSelected ? theme.Accent : theme.Text);
		Wui::Label(ctx, { titleX, curY + 5.0f }, titleStr.c_str(), titleColor, theme.FontSizeSmall);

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
		if (!subStr.empty())
		{
			Wui::Label(ctx, { titleX, curY + 18.0f }, subStr.c_str(), theme.TextMuted, theme.FontSizeSmall);
		}

		float opBtnW = 20.0f;
		float opBtnX = cardX + cardW - opBtnW * 4.0f - 8.0f;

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
		float labelW = 105.0f;
		float inputW = fieldW - labelW;

		std::string idText = BTFmt("details.id_format", "Node ID: #{id} | Parent ID: #{parentId}", {{"id", std::to_string(node->Id)}, {"parentId", std::to_string(node->ParentId)}});
		Wui::Label(ctx, { startX, curY }, idText.c_str(), theme.Accent, theme.FontSizeSmall);
		curY += 24.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, BTTr("details.label_title", "Title:"), theme.Text, theme.FontSizeSmall);
		if (Wui::TextField(ctx, Wui::HashId((std::string("bt.det.title.") + std::to_string(node->Id)).c_str()), { startX + labelW, curY, inputW, 24.0f }, node->Title, theme))
		{
			m_Dirty = true;
		}
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, BTTr("details.label_desc", "Description:"), theme.Text, theme.FontSizeSmall);
		if (Wui::TextField(ctx, Wui::HashId((std::string("bt.det.desc.") + std::to_string(node->Id)).c_str()), { startX + labelW, curY, inputW, 24.0f }, node->Description, theme))
		{
			m_Dirty = true;
		}
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, BTTr("details.label_kind", "Kind:"), theme.Text, theme.FontSizeSmall);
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
				m_Dirty = true;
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

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.label_type", "Type:"), theme.Text, theme.FontSizeSmall);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.cnd.combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "Condition Type", kConditionTypes, condIdx, theme))
			{
				if (condIdx >= 0 && condIdx < static_cast<int>(kConditionTypes.size()))
				{
					node->ConditionType = kConditionTypes[static_cast<size_t>(condIdx)];
					if (node->ConditionType == "ScriptCondition" && node->StringParam.empty())
					{
						node->StringParam = "assets/scripts/ai/conditions/SampleCustomCondition.luau";
					}
					m_Dirty = true;
				}
			}
			cardY += 28.0f;

			if (node->ConditionType == "ScriptCondition")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.label_script", "Script:"), theme.Text, theme.FontSizeSmall);
				const float btnW = 100.0f;
				const float scriptInputW = std::max(80.0f, inputW - 16.0f - btnW - 6.0f);

				std::vector<std::string> scriptOptions = Editor::AssetCatalog::PathsFor(EditorAssetKind::Script);
				if (scriptOptions.empty())
				{
					scriptOptions.push_back("assets/scripts/ai/conditions/SampleCustomCondition.luau");
				}
				int selectedScriptIdx = -1;
				for (size_t s = 0; s < scriptOptions.size(); ++s)
				{
					if (scriptOptions[s] == node->StringParam)
					{
						selectedScriptIdx = static_cast<int>(s);
						break;
					}
				}
				if (selectedScriptIdx < 0)
				{
					if (!node->StringParam.empty())
					{
						scriptOptions.insert(scriptOptions.begin(), node->StringParam);
						selectedScriptIdx = 0;
					}
					else
					{
						selectedScriptIdx = 0;
						node->StringParam = scriptOptions[0];
					}
				}

				int chosenScript = selectedScriptIdx;
				if (Wui::Combo(ctx, Wui::HashId((std::string("bt.cnd.script_combo.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, scriptInputW, 22.0f }, "Script Selection", scriptOptions, chosenScript, theme))
				{
					if (chosenScript >= 0 && chosenScript < static_cast<int>(scriptOptions.size()))
					{
						node->StringParam = scriptOptions[static_cast<size_t>(chosenScript)];
						m_Dirty = true;
					}
				}

				if (Wui::Button(ctx, Wui::HashId((std::string("bt.cnd.open_script.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW + scriptInputW + 6.0f, cardY, btnW, 22.0f }, "[</>] Open in Editor", theme))
				{
					EnsureScriptFileExists(node->StringParam, ScriptTemplateKind::Condition);
					host.OpenScriptEditor(node->StringParam);
					m_StatusFeedback = "Opened in the Script Editor: " + node->StringParam;
				}
				cardY += 26.0f;
				Wui::Label(ctx, { startX + labelW, cardY }, BTTr("condition.script_tip", "Tip: implement boolean predicate in Luau Evaluate(ctx)"), theme.TextMuted, theme.FontSizeSmall);
			}
			else if (node->ConditionType == "Custom")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.custom_name", "Custom Name:"), theme.Text, theme.FontSizeSmall);
				if (Wui::TextField(ctx, Wui::HashId((std::string("bt.cnd.custom_name.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->ConditionType, theme))
				{
					m_Dirty = true;
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.float_param", "Float Param:"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.cnd.param.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, 1.0f, -9999.0f, 9999.0f, theme))
				{
					m_Dirty = true;
				}
			}
			else if (node->ConditionType == "HasTarget")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.target_desc", "Target Check:"), theme.Text, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, BTTr("condition.target_hint", "Asserts TargetEntity is valid or TargetPos is reachable"), theme.TextMuted, theme.FontSizeSmall);
			}
			else
			{
				const char* paramLabel = "(Float):";
				const char* hintStr = "Passes when the value satisfies the comparison";
				float speed = 1.0f;
				float minVal = 0.0f;
				float maxVal = 9999.0f;

				std::string pStr, hStr;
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
					m_Dirty = true;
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
				m_Dirty = true;
			}
			const bool isEqsAction = (node->ActionType == "RunEQSQuery" ||
			                          node->ActionType == "MoveToEQSPosition" ||
			                          node->ActionType == "ExecuteEQSTacticalAction");
			const bool hasExtraRow = (node->ActionType == "SeekSmartObject" || node->ActionType == "Custom");
			const float cardH = isEqsAction
				? (g_EQSPreviewState.ConfigTab == 0 ? 385.0f : (365.0f + std::min(6, (int)g_EQSPreviewState.PipelineTests.size()) * 26.0f))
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

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.label_type", "Type:"), theme.Text, theme.FontSizeSmall);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.act.combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "Action Type", kActionTypes, actIdx, theme))
			{
				if (actIdx >= 0 && actIdx < static_cast<int>(kActionTypes.size()))
				{
					node->ActionType = kActionTypes[static_cast<size_t>(actIdx)];
					if (node->ActionType == "ScriptAction" && node->StringParam.empty())
					{
						node->StringParam = "assets/scripts/ai/actions/SampleCustomAction.luau";
					}
					m_Dirty = true;
				}
			}
			cardY += 26.0f;

			if (isEqsAction)
			{
				const char* actRoleHint = "";
				if (node->ActionType == "RunEQSQuery")
					actRoleHint = ": —— ,AI";

				else if (node->ActionType == "MoveToEQSPosition")
					actRoleHint = ": —— TargetPos";
				else if (node->ActionType == "ExecuteEQSTacticalAction")
					actRoleHint = "Locate: one-stop composite action (compute while moving) - solve the point asynchronously, then navigate to it";

				if (actRoleHint[0] != '\\0')
				{
					Wui::Label(ctx, { startX + labelW, cardY }, actRoleHint, theme.Warning, theme.FontSizeSmall);
					cardY += 22.0f;
				}

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, "Architecture:", theme.Accent, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, "EnvQueryManager", theme.TextMuted, theme.FontSizeSmall);
				cardY += 24.0f;

				const std::vector<std::string> eqsConfigTabs = {
					"(.weqs)", "(Tactical Rules)"
				};
				int tabIdx = std::clamp(static_cast<int>(g_EQSPreviewState.ConfigTab), 0, 1);
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, "Configuration mode:", theme.Accent, theme.FontSizeSmall);
				if (Wui::Segmented(ctx, Wui::HashId((std::string("bt.act.eqs_tabs.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, eqsConfigTabs, tabIdx, theme))
				{
					g_EQSPreviewState.ConfigTab = static_cast<uint8_t>(tabIdx);
				}
				cardY += 26.0f;

				if (g_EQSPreviewState.ConfigTab == 0)
				{
					std::vector<std::string> availableWeqs = Editor::AssetCatalog::PathsFor(EditorAssetKind::EQSQuery);
					availableWeqs.insert(availableWeqs.begin(), "(None)");
					int currentWeqsIdx = -1;
					for (size_t wi = 1; wi < availableWeqs.size(); ++wi)
					{
						if (availableWeqs[wi] == node->StringParam)
						{
							currentWeqsIdx = static_cast<int>(wi);
							break;
						}
					}
					if (currentWeqsIdx < 0)
					{
						if (!node->StringParam.empty() && node->StringParam.rfind(".weqs") != std::string::npos)
						{
							availableWeqs.insert(availableWeqs.begin() + 1, node->StringParam);
							currentWeqsIdx = 1;
						}
						else
						{
							currentWeqsIdx = 0;
						}
					}

					Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, "(.weqs):", theme.Accent, theme.FontSizeSmall);
					int chosenWeqs = currentWeqsIdx;
					const float pickComboW = inputW - 16.0f - 110.0f;
					if (Wui::Combo(ctx, Wui::HashId((std::string("bt.act.eqs_pick_combo.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW, cardY, pickComboW, 22.0f }, ".weqs", availableWeqs, chosenWeqs, theme))
					{
						if (chosenWeqs >= 0 && chosenWeqs < static_cast<int>(availableWeqs.size()))
						{
							node->StringParam = (chosenWeqs == 0) ? std::string() : availableWeqs[chosenWeqs];
							m_Dirty = true;
						}
					}
					std::string weqsPath = node->StringParam;

					if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.btn_open_weqs_edit.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW + pickComboW + 6.0f, cardY, 104.0f, 22.0f }, "[Open in Workspace]", theme))
					{
						if (!weqsPath.empty())
							LoadAsset(weqsPath);
						else
							m_StatusFeedback = "No EQS query asset (.weqs) selected.";
					}
					cardY += 28.0f;

					const float opBtnW = (inputW - 16.0f - 8.0f) * 0.5f;
					if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.eqs_btn_export.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW, cardY, opBtnW, 22.0f }, ".weqs", theme))
					{
						if (weqsPath.empty())
							weqsPath = "ai/" + m_AssetName + "_Query.weqs";
						node->StringParam = weqsPath;
						std::filesystem::path phys = ResolvePhysicalPath(weqsPath);
						EQS::EQSAsset exportAsset;
						exportAsset.Name = m_AssetName + "_Query";
						exportAsset.GeneratorDesc.Radius = (node->FloatParam > 0.0f) ? node->FloatParam : 20.0f;
						exportAsset.GeneratorDesc.Spacing = 2.0f;
						exportAsset.GeneratorDesc.Type = (g_EQSPreviewState.GeneratorMode == 1) ? "Circle"
							: ((g_EQSPreviewState.GeneratorMode == 2) ? "AroundObstacles" : "ProjectedGrid");

						if (g_EQSPreviewState.PipelineTests.empty())
						{
							LoadEQSPreset(0, g_EQSPreviewState);
						}
						for (const auto& t : g_EQSPreviewState.PipelineTests)
						{
							EQS::EQSTestDesc td;
							td.Name = t.Name;
							td.Weight = t.Weight;
							td.IdealValue = t.IdealValue;
							td.FilterMin = t.FilterMin;
							td.FilterMax = t.FilterMax;
							td.Curve = static_cast<EQS::ScoringCurve>(t.Curve);
							td.Purpose = static_cast<EQS::TestPurpose>(t.Purpose);
							td.Enabled = t.Enabled;
							const char* typeStrs[] = { "Distance", "Trace", "Dot", "WallProximity", "Height", "Overlap", "FriendlyPenalty", "CoverReservation", "Scripted" };
							if (t.Type < 9) td.TestType = typeStrs[t.Type];
							td.ContextType = (t.Context == 0) ? "Querier" : ((t.Context == 1) ? "Target" : "AllThreats");
							exportAsset.Tests.push_back(td);
						}
						exportAsset.SaveToFile(phys.string());
						m_Dirty = true;
						m_StatusFeedback = ".weqs :" + weqsPath;
					}

					const std::string impWeqsStr = BTTr("action.eqs_import_weqs", "Import .weqs");
					if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.eqs_btn_load.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW + opBtnW + 8.0f, cardY, opBtnW, 22.0f }, impWeqsStr, theme))
					{
						if (weqsPath.empty())
						{
							m_StatusFeedback = "No EQS query asset (.weqs) selected.";
						}
						else
						{
							node->StringParam = weqsPath;
							std::filesystem::path phys = ResolvePhysicalPath(weqsPath);
							EQS::EQSAsset importAsset;
							if (importAsset.LoadFromFile(phys.string()))
							{
								g_EQSPreviewState.PipelineTests.clear();
								for (const auto& td : importAsset.Tests)
								{
									EQSTestItem item;
									item.Name = td.Name;
									item.Weight = td.Weight;
									item.IdealValue = td.IdealValue;
									item.FilterMin = td.FilterMin;
									item.FilterMax = td.FilterMax;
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
									g_EQSPreviewState.PipelineTests.push_back(item);
								}
								g_EQSPreviewState.QueryRadius = importAsset.GeneratorDesc.Radius;
								node->FloatParam = importAsset.GeneratorDesc.Radius;
								m_StatusFeedback = ".weqs :" + weqsPath;
							}
						}
					}
					cardY += 28.0f;
					Wui::Label(ctx, { startX + labelW, cardY }, BTTr("action.eqs_asset_tip", "Tip: .weqs assets are read at runtime and can be shared across AI behavior trees"), theme.TextMuted, theme.FontSizeSmall);
					cardY += 24.0f;
				}
				else
				{
					if (g_EQSPreviewState.PipelineTests.empty())
					{
						LoadEQSPreset(0, g_EQSPreviewState);
					}

					Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_pipeline_tests", "Rule Pipeline:"), theme.Accent, theme.FontSizeSmall);
					Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, BTTr("action.eqs_pipeline_hint", "Hard filter tests run first, followed by weighted scoring"), theme.TextMuted, theme.FontSizeSmall);
					cardY += 24.0f;

					int toDeleteTest = -1;
					int toMoveUpTest = -1;
					for (size_t t = 0; t < g_EQSPreviewState.PipelineTests.size(); ++t)
					{
						auto& item = g_EQSPreviewState.PipelineTests[t];
						const float rowW = inputW - 16.0f;
						if (Wui::Checkbox(ctx, Wui::HashId((std::string("bt.eqs.test_en.") + std::to_string(t)).c_str()),
							{ startX + labelW, cardY, 18.0f, 20.0f }, "", item.Enabled, theme))
						{
							m_Dirty = true;
						}
						char itemLabel[96];
						std::snprintf(itemLabel, sizeof(itemLabel), "[%s] W:%.1f Ideal:%.1f",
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
						}
						if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.t_del.") + std::to_string(t)).c_str()),
							{ startX + labelW + rowW - 28.0f, cardY, 26.0f, 20.0f }, "x", theme))
						{
							toDeleteTest = static_cast<int>(t);
						}

						cardY += 24.0f;
					}

					if (toMoveUpTest > 0)
					{
						std::swap(g_EQSPreviewState.PipelineTests[toMoveUpTest], g_EQSPreviewState.PipelineTests[toMoveUpTest - 1]);
						m_Dirty = true;
					}
					if (toDeleteTest >= 0 && toDeleteTest < static_cast<int>(g_EQSPreviewState.PipelineTests.size()))
					{
						g_EQSPreviewState.PipelineTests.erase(g_EQSPreviewState.PipelineTests.begin() + toDeleteTest);
						m_Dirty = true;
					}

					static const std::vector<std::string> kAddTestTypes = {
						"+ Distance ",
						"+ Trace ",
						"+ Dot ",
						"+ WallProximity ",
						"+ Height ",
						"+ Overlap ",
						"+ FriendlyPenalty ",
						"+ CoverReservation ",
						"+ Scripted "
					};
					int addChoice = -1;
					if (Wui::Combo(ctx, Wui::HashId((std::string("bt.eqs.add_test_combo.") + std::to_string(node->Id)).c_str()),
						{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "+ Add Test to Pipeline", kAddTestTypes, addChoice, theme))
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
							g_EQSPreviewState.PipelineTests.push_back(newItem);
							m_Dirty = true;
						}
					}
					cardY += 26.0f;
				}

				if (g_EQSPreviewState.PipelineTests.empty())
				{
					LoadEQSPreset(0, g_EQSPreviewState);
				}
				std::string testsSummary;
				for (size_t t = 0; t < g_EQSPreviewState.PipelineTests.size(); ++t)
				{
					if (t > 0) testsSummary += " + ";
					testsSummary += g_EQSPreviewState.PipelineTests[t].Name;
				}
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_stack_label", "Pipeline Stack:"), theme.Accent, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, testsSummary.c_str(), theme.TextMuted, theme.FontSizeSmall);
				cardY += 24.0f;

				Entity selEnt = host.GetSelectedEntity();
				std::string threatDesc = "Unlocked";
				if (selEnt.IsValid() && selEnt.HasComponent<BehaviorTreeComponent>())
				{
					const auto& bt = selEnt.GetComponent<BehaviorTreeComponent>();
					if (bt.TargetEntity != 0)
					{
						threatDesc = "Threat: #" + std::to_string(bt.TargetEntity);
					}
					else
					{
						threatDesc = "Threat: nearest enemy";
					}
				}
				std::string bbBindDesc = BTFmt("action.eqs_bb_slot_desc", "Position: TargetPos | Score: BBValue | Tag: BBTag(88) [{threat}]", {{"threat", threatDesc}});
				const char* bbBindStr = bbBindDesc.c_str();
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.eqs_bb_slot_label", "Blackboard Output:"), theme.Accent, theme.FontSizeSmall);
				Wui::Label(ctx, { startX + labelW, cardY + 2.0f }, bbBindStr, theme.TextMuted, theme.FontSizeSmall);
				cardY += 26.0f;

				if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.eqs_sim.") + std::to_string(node->Id)).c_str()),
					{ startX + 8.0f, cardY, fieldW - 16.0f, 26.0f }, BTTr("action.eqs_simulate_btn", "Simulate Node EQS"), theme))
				{
					if (node->ActionType != "MoveToEQSPosition" && node->FloatParam > 0.0f)
					{
						g_EQSPreviewState.QueryRadius = node->FloatParam;
					}
					if (g_EQSPreviewState.PipelineTests.empty())
					{
						LoadEQSPreset(0, g_EQSPreviewState);
					}
					for (auto& t : g_EQSPreviewState.PipelineTests)
					{
						if (t.Type == 1) t.Weight = g_EQSPreviewState.OcclusionWeight;
						else if (t.Type == 3) t.Weight = g_EQSPreviewState.WallProximityWeight;
						else if (t.Type == 0) t.IdealValue = g_EQSPreviewState.OptimalDistance;
						else if (t.Type == 4) t.Weight = g_EQSPreviewState.ElevationWeight;
					}

					Scene* scenePtr = host.GetActiveScene().get();
					Entity simEnt = host.GetSelectedEntity();
					ExecuteEQSPipeline(scenePtr, simEnt, g_EQSPreviewState);

					if (simEnt.IsValid() && simEnt.HasComponent<BehaviorTreeComponent>())
					{
						auto& bt = simEnt.GetComponent<BehaviorTreeComponent>();
						bt.BlackboardTargetPos = g_EQSPreviewState.BestCoverPos;
						bt.BlackboardValue = g_EQSPreviewState.BestScore;
						bt.BlackboardTag = 88;
					}

					m_StatusFeedback = g_EQSPreviewState.LastStatus;
					host.MarkDocumentDirty();
				}
				cardY += 30.0f;

				const Wui::WuiRect resRect { startX + 8.0f, cardY, fieldW - 16.0f, 30.0f };
				Wui::PanelBackground(ctx, resRect, Wui::WuiColor{ 0.08f, 0.14f, 0.18f, 0.95f }, 3.0f);
				Wui::HighlightOutline(ctx, resRect, Wui::WuiColor{ 0.20f, 0.85f, 0.95f, 0.65f }, 3.0f, 1.0f);

				std::string resStr = g_EQSPreviewState.Evaluated
					? g_EQSPreviewState.LastStatus
					: BTTr("action.eqs_awaiting_sim", "Awaiting simulation (click button above to project 3D heatmap in viewport)");
				Wui::Label(ctx, { resRect.X + 6.0f, resRect.Y + 7.0f }, resStr.c_str(),
					g_EQSPreviewState.Evaluated ? theme.Success : theme.TextMuted, theme.FontSizeSmall);
				cardY += 36.0f;
			}
			else if (node->ActionType == "ScriptAction")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.label_script", "Script:"), theme.Text, theme.FontSizeSmall);
				const float btnW = 100.0f;
				const float scriptInputW = std::max(80.0f, inputW - 16.0f - btnW - 6.0f);

				std::vector<std::string> scriptOptions = Editor::AssetCatalog::PathsFor(EditorAssetKind::Script);
				if (scriptOptions.empty())
				{
					scriptOptions.push_back("assets/scripts/ai/actions/SampleCustomAction.luau");
				}
				int selectedScriptIdx = -1;
				for (size_t s = 0; s < scriptOptions.size(); ++s)
				{
					if (scriptOptions[s] == node->StringParam)
					{
						selectedScriptIdx = static_cast<int>(s);
						break;
					}
				}
				if (selectedScriptIdx < 0)
				{
					if (!node->StringParam.empty())
					{
						scriptOptions.insert(scriptOptions.begin(), node->StringParam);
						selectedScriptIdx = 0;
					}
					else
					{
						selectedScriptIdx = 0;
						node->StringParam = scriptOptions[0];
					}
				}

				int chosenScript = selectedScriptIdx;
				if (Wui::Combo(ctx, Wui::HashId((std::string("bt.act.script_combo.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, scriptInputW, 22.0f }, "Script Selection", scriptOptions, chosenScript, theme))
				{
					if (chosenScript >= 0 && chosenScript < static_cast<int>(scriptOptions.size()))
					{
						node->StringParam = scriptOptions[static_cast<size_t>(chosenScript)];
						m_Dirty = true;
					}
				}

				if (Wui::Button(ctx, Wui::HashId((std::string("bt.act.open_script.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW + scriptInputW + 6.0f, cardY, btnW, 22.0f }, "[</>] Write Script", theme))
				{
					EnsureScriptFileExists(node->StringParam, ScriptTemplateKind::Action);
					host.OpenScriptEditor(node->StringParam);
					m_StatusFeedback = "Opened in the Script Editor: " + node->StringParam;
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
					m_Dirty = true;
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.smart_tag", "Smart Object Tag:"), theme.Text, theme.FontSizeSmall);
				if (Wui::TextField(ctx, Wui::HashId((std::string("bt.act.str.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->StringParam, theme))
				{
					m_Dirty = true;
				}
				cardY += 26.0f;
				Wui::Label(ctx, { startX + labelW, cardY }, BTTr("action.smart_hint", "Finds nearest smart object with this tag and writes to blackboard target"), theme.TextMuted, theme.FontSizeSmall);
			}
			else if (node->ActionType == "Custom")
			{
				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.custom_name", "Action Name:"), theme.Text, theme.FontSizeSmall);
				if (Wui::TextField(ctx, Wui::HashId((std::string("bt.act.custom_name.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->ActionType, theme))
				{
					m_Dirty = true;
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("condition.float_param", "Float Param:"), theme.Text, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.act.float.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, 0.5f, 0.0f, 3600.0f, theme))
				{
					m_Dirty = true;
				}
				cardY += 28.0f;

				Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("action.custom_str", "String Param:"), theme.Text, theme.FontSizeSmall);
				if (Wui::TextField(ctx, Wui::HashId((std::string("bt.act.str.") + std::to_string(node->Id)).c_str()),
					{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->StringParam, theme))
				{
					m_Dirty = true;
				}
			}
			else
			{
				const char* floatLabel = "(Float):";
				const char* hintStr = "Action parameters";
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
					m_Dirty = true;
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
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "Blackboard Key", bbKeyOptions, chosenKeyIdx, theme))
			{
				if (chosenKeyIdx >= 0 && chosenKeyIdx < static_cast<int>(bbKeyOptions.size()))
				{
					node->StringParam = bbKeyOptions[chosenKeyIdx];
					m_Dirty = true;
				}
			}
			cardY += 28.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("decorator.label_op", "Comparator:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> opOptions = {
				"0: IsSet ",
				"1: IsNotSet ",
				"2: Equal ",
				"3: NotEqual ",
				"4: Greater ",
				"5: Less "
			};
			int chosenOp = std::clamp(static_cast<int>(node->CompOp), 0, 5);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.dec.op_combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "Comparator", opOptions, chosenOp, theme))
			{
				node->CompOp = static_cast<Gameplay::ConditionOperator>(chosenOp);
				m_Dirty = true;
			}
			cardY += 28.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("decorator.label_target", "Comparison Value:"), theme.Text, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.dec.val_drag.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, node->FloatParam, 1.0f, -99999.0f, 99999.0f, theme))
			{
				m_Dirty = true;
			}
			cardY += 28.0f;

			Wui::Label(ctx, { startX + 8.0f, cardY + 2.0f }, BTTr("decorator.label_abort", "Abort Policy:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> abortOptions = {
				"0: None ",
				"1: Self ",
				"2: LowerPriority ",
				"3: Both "
			};
			int chosenAbort = std::clamp(static_cast<int>(node->AbortMode), 0, 3);
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.dec.abort_combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "Abort Policy", abortOptions, chosenAbort, theme))
			{
				node->AbortMode = static_cast<Gameplay::FlowAbortMode>(chosenAbort);
				m_Dirty = true;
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
				"0: RequireOneSuccess ",
				"1: RequireAllSuccess "
			};
			int chosenPol = (node->FloatParam > 0.5f) ? 1 : 0;
			if (Wui::Combo(ctx, Wui::HashId((std::string("bt.par.pol_combo.") + std::to_string(node->Id)).c_str()),
				{ startX + labelW, cardY, inputW - 16.0f, 22.0f }, "Completion Policy", parPolicies, chosenPol, theme))
			{
				node->FloatParam = static_cast<float>(chosenPol);
				m_Dirty = true;
			}
			cardY += 26.0f;
			Wui::Label(ctx, { startX + labelW, cardY }, BTTr("parallel.tip", "Tip: parallel node ticks all children concurrently (e.g. move while observing, attack while playing audio)"), theme.TextMuted, theme.FontSizeSmall);

			curY += cardH + 12.0f;
		}

		Wui::Label(ctx, { startX, curY + 2.0f }, BTTr("details.topology_title", "Node Operations:"), theme.TextMuted, theme.FontSizeSmall);
		curY += 24.0f;

		float actBtnW = (fieldW - 12.0f) / 3.0f;
		if (Wui::Button(ctx, Wui::HashId((std::string("bt.det.add_child.") + std::to_string(node->Id)).c_str()), { startX, curY, actBtnW, 26.0f }, "+ Add Child", theme))
		{
			AddChildNode(node->Id, BTNodeKind::Action);
		}
		if (Wui::Button(ctx, Wui::HashId((std::string("bt.det.up.") + std::to_string(node->Id)).c_str()), { startX + actBtnW + 6.0f, curY, actBtnW, 26.0f }, "Move Priority Up (^)", theme))
		{
			MoveNodeUp(node->Id);
		}
		Wui::WuiTheme delTheme = theme;
		delTheme.ButtonBg = Wui::WuiColor { 0.45f, 0.15f, 0.15f, 0.95f };
		delTheme.Border = Wui::WuiColor { 0.85f, 0.25f, 0.25f, 1.0f };
		if (Wui::Button(ctx, Wui::HashId((std::string("bt.det.del.") + std::to_string(node->Id)).c_str()), { startX + (actBtnW + 6.0f) * 2.0f, curY, actBtnW, 26.0f }, "Delete Node (x)", delTheme))
		{
			DeleteNode(node->Id);
		}
		curY += 36.0f;
	}

void BehaviorTreeEditorPanel::RenderBlackboard(Wui::WuiContext& ctx, const Wui::WuiRect& rect)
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

			std::vector<std::string> bbAssets = Editor::AssetCatalog::PathsFor(EditorAssetKind::Blackboard);
			bbAssets.insert(bbAssets.begin(), BTTr("toolbar.embedded_bb", "(None / embedded fallback blackboard)"));

			int currentBbIdx = 0;
			std::string normBoundBb = m_BoundBlackboardPath;
			std::replace(normBoundBb.begin(), normBoundBb.end(), '\\', '/');
			if (normBoundBb.rfind("assets/", 0) == 0)
				normBoundBb = normBoundBb.substr(7);
			for (size_t b = 1; b < bbAssets.size(); ++b)
			{
				std::string normCand = bbAssets[b];
				std::replace(normCand.begin(), normCand.end(), '\\', '/');
				if (normCand.rfind("assets/", 0) == 0)
					normCand = normCand.substr(7);
				if (bbAssets[b] == m_BoundBlackboardPath || (!normBoundBb.empty() && normCand == normBoundBb))
				{
					currentBbIdx = static_cast<int>(b);
					break;
				}
			}

			const float comboW = 240.0f;
			if (Wui::Combo(ctx, Wui::HashId("bt.tb.bound_bb_combo"), { bx, curY + 4.0f, comboW, 24.0f }, "", bbAssets, currentBbIdx, theme))
			{
				if (currentBbIdx == 0)
				{
					m_BoundBlackboardPath.clear();
					m_Dirty = true;
				}
				else if (currentBbIdx < static_cast<int>(bbAssets.size()))
				{
					m_BoundBlackboardPath = bbAssets[currentBbIdx];
					m_Dirty = true;
					std::filesystem::path bbPhys = ResolvePhysicalPath(m_BoundBlackboardPath);
					m_BlackboardAsset.LoadFromFile(bbPhys.string());
				}
			}
			bx += comboW + 12.0f;

			if (!m_BoundBlackboardPath.empty())
			{
				const std::string openIndepText = BTTr("blackboard.open_standalone_btn", "Open In Blackboard Editor");
				const float openIndepW = std::max(160.0f, ctx.MeasureTextWidth(openIndepText, theme.FontSizeSmall) + 20.0f);
				if (Wui::Button(ctx, Wui::HashId("bt.bb.btn_open_indep"), { bx, curY + 4.0f, openIndepW, 24.0f }, openIndepText, theme))
				{
					LoadAsset(m_BoundBlackboardPath);
				}
			}
			else
			{
				const std::string exportWbbText = BTTr("blackboard.export_wbb_btn", "Export Standalone .wbb");
				const float exportWbbW = std::max(150.0f, ctx.MeasureTextWidth(exportWbbText, theme.FontSizeSmall) + 20.0f);
				if (Wui::Button(ctx, Wui::HashId("bt.bb.btn_export_wbb"), { bx, curY + 4.0f, exportWbbW, 24.0f }, exportWbbText, theme))
				{
					std::string newWbbPath = "assets/ai/" + m_AssetName + "_Blackboard.wbb";
					std::filesystem::path phys = ResolvePhysicalPath(newWbbPath);
					Gameplay::BlackboardAsset exportAsset;
					for (const auto& k : m_BlackboardKeys)
					{
						Gameplay::BlackboardKeyDesc desc;
						desc.Name = k.KeyName;
						desc.Type = ParseKeyType(k.TypeName);
						desc.DefaultValue = ParseKeyValue(desc.Type, k.DefaultValue);
						exportAsset.AddKey(desc);
					}
					exportAsset.SaveToFile(phys.string());
					m_BoundBlackboardPath = newWbbPath;
					m_Dirty = true;
					m_StatusFeedback = BTTr("status.save_bb_success", "Blackboard asset saved successfully (.wbb): ") + newWbbPath;
					UpdateTitle();
				}
			}

			curY += 40.0f;
		}

		float curX = rect.X + 16.0f;

		const std::string addKeyText = BTTr("blackboard.add_key_btn", "+ Add Blackboard Key");
		const float addKeyW = std::max(120.0f, ctx.MeasureTextWidth(addKeyText, theme.FontSizeSmall) + 20.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.bb.add"), { curX, curY, addKeyW, 24.0f }, addKeyText, theme))
		{
			m_BlackboardKeys.push_back({ "NewKey_" + std::to_string(m_BlackboardKeys.size()), "Float", "0.0" });
			m_Dirty = true;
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

		int toDeleteIdx = -1;
		const std::string delBtnText = BTTr("blackboard.btn_del", "Delete");
		for (int i = 0; i < static_cast<int>(m_BlackboardKeys.size()); ++i)
		{
			auto& bb = m_BlackboardKeys[i];
			const Wui::WuiRect rowRect { rect.X + 16.0f, curY, tableW, 26.0f };
			Wui::PanelBackground(ctx, rowRect, (i % 2 == 0) ? theme.PanelBg : theme.CardBg, 0.0f);

			if (Wui::TextField(ctx, Wui::HashId((std::string("bt.bb.k.") + std::to_string(i)).c_str()), { rowRect.X + 4.0f, curY + 2.0f, colKeyW - 8.0f, 22.0f }, bb.KeyName, theme))
			{
				m_Dirty = true;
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
				{ rowRect.X + colKeyW + 4.0f, curY + 2.0f, colTypeW - 8.0f, 22.0f }, "Type", kBlackboardTypes, typeIdx, theme))
			{
				if (typeIdx >= 0 && typeIdx < static_cast<int>(kBlackboardTypes.size()))
				{
					bb.TypeName = kBlackboardTypes[static_cast<size_t>(typeIdx)];
					m_Dirty = true;
				}
			}

			if (Wui::TextField(ctx, Wui::HashId((std::string("bt.bb.v.") + std::to_string(i)).c_str()), { rowRect.X + colKeyW + colTypeW + 4.0f, curY + 2.0f, colValW - 8.0f, 22.0f }, bb.DefaultValue, theme))
			{
				m_Dirty = true;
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
			m_Dirty = true;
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

		const char* statusStr = "[Inactive]";
		Wui::WuiColor stColor = theme.TextMuted;
		std::string statusStrHolder;
		switch (bt.Status)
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

		std::string nodeName = BTTr("debugger.active_node", "Active node: #") + std::to_string(bt.CurrentNodeIndex);
		BTNodeDesc* activeNode = FindNode(bt.CurrentNodeIndex);
		if (activeNode) nodeName += " (" + activeNode->Title + ")";
		Wui::Label(ctx, { startX + 220.0f + badgeW + 12.0f, curY + 2.0f }, nodeName.c_str(), theme.Text, theme.FontSizeSmall);

		char timerBuf[32];
		snprintf(timerBuf, sizeof(timerBuf), "%.2fs", bt.ExecutionTimer);
		std::string timerStr = BTTr("debugger.timer", "Timer: ") + timerBuf;
		Wui::Label(ctx, { startX + 530.0f, curY + 2.0f }, timerStr.c_str(), theme.Warning, theme.FontSizeSmall);

		std::string stateStr = BTTr("debugger.state_id", "State ID: #") + std::to_string(static_cast<unsigned int>(bt.StateMachineState));
		Wui::Label(ctx, { startX + 640.0f, curY + 2.0f }, stateStr.c_str(), theme.Accent, theme.FontSizeSmall);

		std::string stackStr = BTFmt("debugger.stack_depth", "Stack depth [{depth}]: ", {{"depth", std::to_string(bt.ActiveDepth)}});
		for (uint8_t d = 0; d < bt.ActiveDepth && d < 8; ++d) {
			stackStr += "-> #" + std::to_string(bt.ActivePath[d]);
		}
		Wui::Label(ctx, { startX + 750.0f, curY + 2.0f }, stackStr.c_str(), theme.TextMuted, theme.FontSizeSmall);

		curY += 26.0f;

		std::ostringstream ssBb;
		ssBb << "TargetPos: (" << bt.BlackboardTargetPos.x << ", " << bt.BlackboardTargetPos.y << ", " << bt.BlackboardTargetPos.z << ")  |  ";
		ssBb << "TargetEntity: #" << bt.TargetEntity << "  |  ";
		char valBuf[32];
		snprintf(valBuf, sizeof(valBuf), "BBValue: %.1f", bt.BlackboardValue);
		ssBb << valBuf << "  |  ";
		ssBb << "BBTag: " << bt.BlackboardTag;

		const Wui::WuiRect bbSnapRect { startX, curY, rect.W - 24.0f, 24.0f };
		Wui::PanelBackground(ctx, bbSnapRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, bbSnapRect, theme.Border, theme.Radius, 1.0f);
		Wui::Label(ctx, { bbSnapRect.X + 8.0f, bbSnapRect.Y + 4.0f }, ssBb.str().c_str(), theme.Text, theme.FontSizeSmall);

		curY += 28.0f;

		float twkX = startX;
		const std::string overrideText = BTTr("debugger.override_label", "Blackboard override:");
		Wui::Label(ctx, { twkX, curY + 4.0f }, overrideText.c_str(), theme.Accent, theme.FontSizeSmall);
		twkX += ctx.MeasureTextWidth(overrideText, theme.FontSizeSmall) + 10.0f;

		const std::string valText = BTTr("debugger.value_label", "Value:");
		Wui::Label(ctx, { twkX, curY + 4.0f }, valText.c_str(), theme.TextMuted, theme.FontSizeSmall);
		twkX += ctx.MeasureTextWidth(valText, theme.FontSizeSmall) + 6.0f;

		if (Wui::DragFloat(ctx, Wui::HashId("bt.dbg.twk_val"), { twkX, curY, 75.0f, 22.0f }, bt.BlackboardValue, 1.0f, -9999.0f, 9999.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		twkX += 83.0f;

		const std::string tagText = BTTr("debugger.tag_label", "Tag:");
		Wui::Label(ctx, { twkX, curY + 4.0f }, tagText.c_str(), theme.TextMuted, theme.FontSizeSmall);
		twkX += ctx.MeasureTextWidth(tagText, theme.FontSizeSmall) + 6.0f;

		int64_t tagVal = static_cast<int64_t>(bt.BlackboardTag);
		if (Wui::DragInt(ctx, Wui::HashId("bt.dbg.twk_tag"), { twkX, curY, 60.0f, 22.0f }, tagVal, 0, 99, theme))
		{
			bt.BlackboardTag = static_cast<uint32_t>(std::clamp<int64_t>(tagVal, 0, 99));
			host.MarkDocumentDirty();
		}
		twkX += 68.0f;

		const std::string clearTargetText = BTTr("debugger.btn_clear_target", "Clear Target Entity");
		const float clearTargetW = std::max(110.0f, ctx.MeasureTextWidth(clearTargetText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.clear_target"), { twkX, curY, clearTargetW, 22.0f }, clearTargetText, theme))
		{
			bt.TargetEntity = 0;
			host.MarkDocumentDirty();
			m_StatusFeedback = "(TargetEntity = 0)";
		}

		curY += 28.0f;

		float btnX = startX;
		const float btnH = 22.0f;

		const std::string stepText = BTTr("debugger.btn_step", "Step (+0.1s)");
		const float stepW = std::max(100.0f, ctx.MeasureTextWidth(stepText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.step"), { btnX, curY, stepW, btnH }, stepText, theme))
		{
			bt.ExecutionTimer += 0.1f;
			host.MarkDocumentDirty();
			m_StatusFeedback = BTTr("status.stepped", "Stepped simulation (+0.1s)");
		}
		btnX += stepW + 8.0f;

		const std::string resetTreeText = BTTr("debugger.btn_reset", "Reset Tree");
		const float resetTreeW = std::max(100.0f, ctx.MeasureTextWidth(resetTreeText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.reset"), { btnX, curY, resetTreeW, btnH }, resetTreeText, theme))
		{
			bt.Status = BehaviorStatus::Inactive;
			bt.ExecutionTimer = 0.0f;
			bt.CurrentNodeIndex = 0;
			host.MarkDocumentDirty();
			m_StatusFeedback = BTTr("status.reset_tree", "Reset tree state (Inactive, Timer=0)");
		}
		btnX += resetTreeW + 8.0f;

		const std::string haltText = BTTr("debugger.btn_halt", "Halt");
		const float haltW = std::max(80.0f, ctx.MeasureTextWidth(haltText, theme.FontSizeSmall) + 16.0f);
		if (Wui::Button(ctx, Wui::HashId("bt.dbg.halt"), { btnX, curY, haltW, btnH }, haltText, theme))
		{
			bt.Status = BehaviorStatus::Inactive;
			host.MarkDocumentDirty();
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
			bt.Status = BehaviorStatus::Running;
			host.MarkDocumentDirty();
			m_StatusFeedback = BTTr("status.evaluated", "Running continuous evaluation (Running)");
		}
	}

	void BehaviorTreeEditorPanel::RenderEQSQueryEditor(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = Wui::CurrentTheme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);
		Wui::HighlightOutline(ctx, rect, theme.Border, 0.0f, 1.0f);

		const bool isWide = rect.W >= 860.0f;
		const float leftW = isWide ? std::floor(rect.W * 0.56f) : (rect.W - 32.0f);
		const float rightW = isWide ? (rect.W - leftW - 36.0f) : (rect.W - 32.0f);
		const float leftStartX = rect.X + 16.0f;
		const float rightStartX = isWide ? (rect.X + leftW + 24.0f) : leftStartX;

		float curY = rect.Y + 12.0f;
		const float labelW = 140.0f;

		// =========================================================================
		// Generator Card
		// =========================================================================
		const Wui::WuiRect genCard { leftStartX, curY, leftW, 115.0f };
		Wui::PanelBackground(ctx, genCard, Wui::WuiColor { 0.12f, 0.18f, 0.24f, 0.85f }, theme.Radius);
		Wui::HighlightOutline(ctx, genCard, Wui::WuiColor { 0.20f, 0.65f, 0.85f, 0.95f }, theme.Radius, 1.0f);

		float gy = curY + 6.0f;
		Wui::Label(ctx, { leftStartX + 8.0f, gy }, BTTr("eqs.gen_title", "[1. Spatial Item Generator]"), theme.Accent, theme.FontSizeSmall);
		gy += 22.0f;

		const std::vector<std::string> genOptions = {
			"Projected Grid",
			"Concentric Circle",
			"Around Obstacles",
			"Directional Cone"
		};
		int genIdx = std::clamp(static_cast<int>(g_EQSPreviewState.GeneratorMode), 0, 3);
		Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f }, BTTr("eqs.gen_type_label", "Generator Type:"), theme.Text, theme.FontSizeSmall);
		if (Wui::Combo(ctx, Wui::HashId("bt.eqs.gen_mode_combo"), { leftStartX + labelW, gy, leftW - labelW - 12.0f, 22.0f }, "", genOptions, genIdx, theme))
		{
			g_EQSPreviewState.GeneratorMode = static_cast<uint8_t>(genIdx);
			m_Dirty = true;
		}
		gy += 26.0f;

		const float halfW = (leftW - labelW - 20.0f) * 0.5f;
		Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f }, BTTr("eqs.radius_spacing", "Radius / Spacing (m):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_radius"), { leftStartX + labelW, gy, halfW, 22.0f }, g_EQSPreviewState.QueryRadius, 0.5f, 1.0f, 100.0f, theme))
		{
			m_Dirty = true;
		}
		Wui::Tooltip(ctx, { leftStartX + labelW, gy, halfW, 22.0f }, BTTr("eqs.radius_tooltip", "Spatial query radius (m)"));

		if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_spacing"), { leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f }, g_EQSPreviewState.GridSpacing, 0.1f, 0.2f, 10.0f, theme))
		{
			m_Dirty = true;
		}
		Wui::Tooltip(ctx, { leftStartX + labelW + halfW + 8.0f, gy, halfW, 22.0f }, BTTr("eqs.spacing_tooltip", "Sample spacing (m)"));
		gy += 26.0f;

		if (genIdx == 3) // Cone
		{
			Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f }, BTTr("eqs.cone_angle", "View Cone Angle:"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_cone_ang"), { leftStartX + labelW, gy, halfW, 22.0f }, g_EQSPreviewState.ConeAngle, 1.0f, 10.0f, 180.0f, theme))
			{
				m_Dirty = true;
			}
			Wui::Tooltip(ctx, { leftStartX + labelW, gy, halfW, 22.0f }, BTTr("eqs.cone_tooltip", "View cone angle (degrees)"));
		}
		else if (genIdx == 2) // AroundObstacles
		{
			Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f }, BTTr("eqs.wall_distance", "Cover Wall Distance:"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.gen_wall_off"), { leftStartX + labelW, gy, halfW, 22.0f }, g_EQSPreviewState.WallOffset, 0.05f, 0.1f, 5.0f, theme))
			{
				m_Dirty = true;
			}
			Wui::Tooltip(ctx, { leftStartX + labelW, gy, halfW, 22.0f }, BTTr("eqs.wall_tooltip", "Cover surface offset distance (m)"));
		}
		else
		{
			Wui::Label(ctx, { leftStartX + 8.0f, gy + 2.0f }, BTTr("eqs.terrain_snap", "Terrain Snapping:"), theme.TextMuted, theme.FontSizeSmall);
			Wui::Label(ctx, { leftStartX + labelW, gy + 2.0f }, BTTr("eqs.terrain_snap_desc", "Auto-snaps sample points to physics colliders & terrain height"), theme.Success, theme.FontSizeSmall);
		}

		curY += 125.0f;

		if (g_EQSPreviewState.PipelineTests.empty())
		{
			LoadEQSPreset(0, g_EQSPreviewState);
		}

		const size_t numRules = g_EQSPreviewState.PipelineTests.size();
		const float stackCardH = 40.0f + std::min(7, (int)numRules) * 26.0f + 32.0f;
		const Wui::WuiRect stackCard { leftStartX, curY, leftW, stackCardH };
		Wui::PanelBackground(ctx, stackCard, Wui::WuiColor { 0.22f, 0.16f, 0.10f, 0.85f }, theme.Radius);
		Wui::HighlightOutline(ctx, stackCard, Wui::WuiColor { 0.85f, 0.55f, 0.15f, 1.0f }, theme.Radius, 1.0f);

		float sy = curY + 6.0f;
		std::string stackTitle = BTFmt("eqs.stack_title", "[2. Tactical Evaluation Pipeline Stack: {count} Rules]", {{"count", std::to_string(numRules)}});
		Wui::Label(ctx, { leftStartX + 8.0f, sy }, stackTitle.c_str(), theme.Warning, theme.FontSizeSmall);
		sy += 24.0f;

		int toMoveUp = -1;
		int toDelete = -1;
		for (size_t t = 0; t < g_EQSPreviewState.PipelineTests.size(); ++t)
		{
			auto& item = g_EQSPreviewState.PipelineTests[t];
			const bool isSelected = (m_SelectedRuleIdx == static_cast<int>(t));

			Wui::Checkbox(ctx, Wui::HashId((std::string("bt.eqs.st_en.") + std::to_string(t)).c_str()),
				{ leftStartX + 8.0f, sy + 1.0f, 18.0f, 20.0f }, "", item.Enabled, theme);

			const float selBtnW = 120.0f;
			Wui::WuiTheme itemBtnTheme = theme;
			if (isSelected)
			{
				itemBtnTheme.ButtonBg = Wui::WuiColor { 0.35f, 0.45f, 0.70f, 0.95f };
				itemBtnTheme.Border = Wui::WuiColor { 0.55f, 0.75f, 0.95f, 1.0f };
			}
			else
			{
				itemBtnTheme.ButtonBg = Wui::WuiColor { 0.18f, 0.22f, 0.26f, 0.85f };
			}
			std::string btnText = "#" + std::to_string(t + 1) + " " + item.Name;
			if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.st_sel.") + std::to_string(t)).c_str()),
				{ leftStartX + 28.0f, sy, selBtnW, 22.0f }, btnText.c_str(), itemBtnTheme))
			{
				m_SelectedRuleIdx = static_cast<int>(t);
			}

			std::string purpBadge = (item.Purpose == 1)
				? BTTr("eqs.purp_hard_filter", "[Hard Reject]")
				: ((item.Purpose == 2) ? BTTr("eqs.purp_filter_score", "[Reject + Score]") : BTTr("eqs.purp_score_only", "[Weight Only]"));
			Wui::Label(ctx, { leftStartX + 152.0f, sy + 2.0f }, purpBadge.c_str(),
				(item.Purpose == 1) ? theme.Danger : ((item.Purpose == 2) ? theme.Warning : theme.Success), theme.FontSizeSmall);

			Wui::Label(ctx, { leftStartX + 252.0f, sy + 2.0f }, BTTr("eqs.weight_label", "Wt:"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.eqs.st_wt.") + std::to_string(t)).c_str()),
				{ leftStartX + 280.0f, sy, 50.0f, 22.0f }, item.Weight, 0.05f, -10.0f, 10.0f, theme))
			{
				m_Dirty = true;
			}

			Wui::Label(ctx, { leftStartX + 338.0f, sy + 2.0f }, BTTr("eqs.ideal_label", "Ideal:"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId((std::string("bt.eqs.st_idl.") + std::to_string(t)).c_str()),
				{ leftStartX + 372.0f, sy, 50.0f, 22.0f }, item.IdealValue, 0.5f, 0.0f, 180.0f, theme))
			{
				m_Dirty = true;
			}

			if (t > 0)
			{
				if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.st_up.") + std::to_string(t)).c_str()),
					{ leftStartX + leftW - 56.0f, sy, 24.0f, 22.0f }, "^", theme))
				{
					toMoveUp = static_cast<int>(t);
				}
			}
			if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.st_del.") + std::to_string(t)).c_str()),
				{ leftStartX + leftW - 28.0f, sy, 24.0f, 22.0f }, "x", theme))
			{
				toDelete = static_cast<int>(t);
			}

			sy += 26.0f;
		}

		if (toMoveUp > 0)
		{
			std::swap(g_EQSPreviewState.PipelineTests[toMoveUp], g_EQSPreviewState.PipelineTests[toMoveUp - 1]);
			m_SelectedRuleIdx = toMoveUp - 1;
			m_Dirty = true;
		}
		if (toDelete >= 0 && toDelete < static_cast<int>(g_EQSPreviewState.PipelineTests.size()))
		{
			g_EQSPreviewState.PipelineTests.erase(g_EQSPreviewState.PipelineTests.begin() + toDelete);
			if (m_SelectedRuleIdx >= static_cast<int>(g_EQSPreviewState.PipelineTests.size()))
				m_SelectedRuleIdx = static_cast<int>(g_EQSPreviewState.PipelineTests.size()) - 1;
			m_Dirty = true;
		}

		static const std::vector<std::string> kAddRuleOptions = {
			"+ Line of Sight Occlusion (Trace LOS)",
			"+ Combat Distance (Distance)",
			"+ Flank Attack Angle (Dot Angle)",
			"+ Wall Proximity (Wall Proximity)",
			"+ Elevation Advantage (Height)",
			"+ Obstacle Overlap Guard (Overlap)",
			"+ Friendly Spread Avoidance (FriendlyPenalty)",
			"+ Cover Reservation Guard (CoverReservation)",
			"+ Pathfinding Reachability (Pathfinding)",
			"+ Field of View Guard (Field of View)",
			"+ Custom Scripted Rule (Custom Script)"
		};
		int addRuleIdx = -1;
		if (Wui::Combo(ctx, Wui::HashId("bt.eqs.add_rule_combo"), { leftStartX + 8.0f, sy, leftW - 16.0f, 22.0f }, BTTr("eqs.add_rule_placeholder", "+ Add Tactical Criterion Test..."), kAddRuleOptions, addRuleIdx, theme))
		{
			if (addRuleIdx >= 0 && addRuleIdx < static_cast<int>(kAddRuleOptions.size()))
			{
				EQSTestItem newItem;
				newItem.Enabled = true;
				const char* defaultNames[] = {
					"Trace LOS", "Distance", "Dot Angle", "Wall Proximity", "Height", "Overlap Guard", "Friendly Spread", "Cover Reservation", "Pathfinding", "Field of View", "Custom Script"
				};
				newItem.Name = defaultNames[addRuleIdx];
				if (addRuleIdx == 0) { newItem.Type = 1; newItem.Purpose = 2; newItem.Weight = 1.8f; newItem.IdealValue = 1.0f; newItem.Context = 1; }
				else if (addRuleIdx == 1) { newItem.Type = 0; newItem.Purpose = 0; newItem.Weight = 1.0f; newItem.IdealValue = 10.0f; newItem.Curve = 1; }
				else if (addRuleIdx == 2) { newItem.Type = 2; newItem.Purpose = 0; newItem.Weight = 2.0f; newItem.IdealValue = 90.0f; newItem.Curve = 2; newItem.Context = 1; }
				else if (addRuleIdx == 3) { newItem.Type = 3; newItem.Purpose = 0; newItem.Weight = 1.2f; newItem.IdealValue = 0.85f; newItem.Curve = 2; }
				else if (addRuleIdx == 4) { newItem.Type = 4; newItem.Purpose = 0; newItem.Weight = 0.8f; newItem.IdealValue = 5.0f; }
				else if (addRuleIdx == 5) { newItem.Type = 5; newItem.Purpose = 1; newItem.Weight = 0.0f; }
				else if (addRuleIdx == 6) { newItem.Type = 6; newItem.Purpose = 0; newItem.Weight = 1.2f; newItem.IdealValue = 3.0f; newItem.Context = 3; }
				else if (addRuleIdx == 7) { newItem.Type = 7; newItem.Purpose = 1; newItem.Weight = 0.0f; newItem.IdealValue = 1.5f; }
				else if (addRuleIdx == 8) { newItem.Type = 9; newItem.Purpose = 2; newItem.Weight = 1.0f; newItem.IdealValue = 20.0f; newItem.FilterMax = 50.0f; }
				else if (addRuleIdx == 9) { newItem.Type = 10; newItem.Purpose = 0; newItem.Weight = 1.5f; newItem.IdealValue = 90.0f; newItem.Context = 1; }
				else if (addRuleIdx == 10) { newItem.Type = 8; newItem.Purpose = 2; newItem.Weight = 1.0f; newItem.ScriptPath = "assets/scripts/ai/eqs/CustomRule.luau"; }

				g_EQSPreviewState.PipelineTests.push_back(newItem);
				m_SelectedRuleIdx = static_cast<int>(g_EQSPreviewState.PipelineTests.size()) - 1;
				m_Dirty = true;
			}
		}
		curY += stackCardH + 10.0f;

		if (m_SelectedRuleIdx >= 0 && m_SelectedRuleIdx < static_cast<int>(g_EQSPreviewState.PipelineTests.size()))
		{
			auto& curRule = g_EQSPreviewState.PipelineTests[m_SelectedRuleIdx];
			const float ruleCardH = 140.0f;
			const Wui::WuiRect ruleCard { leftStartX, curY, leftW, ruleCardH };
			Wui::PanelBackground(ctx, ruleCard, Wui::WuiColor { 0.16f, 0.22f, 0.28f, 0.85f }, theme.Radius);
			Wui::HighlightOutline(ctx, ruleCard, Wui::WuiColor { 0.40f, 0.70f, 0.95f, 1.0f }, theme.Radius, 1.0f);

			float ry = curY + 6.0f;
			std::string ruleHead = BTFmt("eqs.rule_details_title", "[3. Selected Rule Details: #{id} {name}]",
				{{"id", std::to_string(m_SelectedRuleIdx + 1)}, {"name", curRule.Name}});
			Wui::Label(ctx, { leftStartX + 8.0f, ry }, ruleHead.c_str(), theme.Accent, theme.FontSizeSmall);
			ry += 22.0f;

			const float colHalfW = (leftW - labelW * 2.0f - 20.0f) * 0.5f;
			Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f }, BTTr("eqs.rule_name_label", "Rule Name:"), theme.Text, theme.FontSizeSmall);
			if (Wui::TextField(ctx, Wui::HashId("bt.eqs.rule_name"), { leftStartX + labelW, ry, colHalfW, 22.0f }, curRule.Name, theme))
			{
				m_Dirty = true;
			}

			const float xCol2 = leftStartX + labelW + colHalfW + 12.0f;
			Wui::Label(ctx, { xCol2, ry + 2.0f }, BTTr("eqs.rule_ctx_label", "Context Target:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> contextOptions = {
				"Querier", "Threat", "AllThreats", "AllAllies"
			};
			int ctxIdx = std::clamp(static_cast<int>(curRule.Context), 0, 3);
			if (Wui::Combo(ctx, Wui::HashId("bt.eqs.rule_ctx_combo"), { xCol2 + labelW, ry, colHalfW, 22.0f }, "", contextOptions, ctxIdx, theme))
			{
				curRule.Context = static_cast<uint8_t>(ctxIdx);
				m_Dirty = true;
			}
			ry += 26.0f;

			Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f }, BTTr("eqs.rule_purpose_label", "Test Purpose:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> purposeOptions = {
				"Score", "Filter", "Both"
			};
			int purpIdx = std::clamp(static_cast<int>(curRule.Purpose), 0, 2);
			if (Wui::Segmented(ctx, Wui::HashId("bt.eqs.rule_purp_seg"), { leftStartX + labelW, ry, colHalfW, 22.0f }, purposeOptions, purpIdx, theme))
			{
				curRule.Purpose = static_cast<uint8_t>(purpIdx);
				m_Dirty = true;
			}

			Wui::Label(ctx, { xCol2, ry + 2.0f }, BTTr("eqs.rule_curve_label", "Scoring Curve:"), theme.Text, theme.FontSizeSmall);
			const std::vector<std::string> curveOptions = {
				"Linear", "Inverse", "Gaussian", "Step"
			};
			int curveIdx = std::clamp(static_cast<int>(curRule.Curve), 0, 3);
			if (Wui::Combo(ctx, Wui::HashId("bt.eqs.rule_curve_combo"), { xCol2 + labelW, ry, colHalfW, 22.0f }, "", curveOptions, curveIdx, theme))
			{
				curRule.Curve = static_cast<uint8_t>(curveIdx);
				m_Dirty = true;
			}
			ry += 26.0f;

			const float triW = (leftW - labelW - 28.0f) / 3.0f;
			Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f }, BTTr("eqs.rule_params_label", "Scoring Parameters:"), theme.Text, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_det_wt"), { leftStartX + labelW, ry, triW, 22.0f }, curRule.Weight, 0.05f, -10.0f, 10.0f, theme))
			{
				m_Dirty = true;
			}
			Wui::Tooltip(ctx, { leftStartX + labelW, ry, triW, 22.0f }, BTTr("eqs.weight_tooltip", "Weight multiplier"));

			if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_det_ideal"), { leftStartX + labelW + triW + 6.0f, ry, triW, 22.0f }, curRule.IdealValue, 0.5f, 0.0f, 180.0f, theme))
			{
				m_Dirty = true;
			}
			Wui::Tooltip(ctx, { leftStartX + labelW + triW + 6.0f, ry, triW, 22.0f }, BTTr("eqs.ideal_tooltip", "Ideal target value for max score"));

			if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_det_sigma"), { leftStartX + labelW + (triW + 6.0f) * 2.0f, ry, triW, 22.0f }, curRule.GaussianSigma, 0.1f, 0.1f, 50.0f, theme))
			{
				m_Dirty = true;
			}
			Wui::Tooltip(ctx, { leftStartX + labelW + (triW + 6.0f) * 2.0f, ry, triW, 22.0f }, BTTr("eqs.sigma_tooltip", "Gaussian bell curve width (sigma)"));
			ry += 26.0f;

			const float rangeHalfW = (leftW - labelW - 16.0f) * 0.5f;
			Wui::Label(ctx, { leftStartX + 8.0f, ry + 2.0f }, BTTr("eqs.range_label", "Filter Range [Min, Max]:"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_fmin"), { leftStartX + labelW, ry, rangeHalfW - 6.0f, 22.0f }, curRule.FilterMin, 0.1f, -1000.0f, 1000.0f, theme))
			{
				m_Dirty = true;
			}
			if (Wui::DragFloat(ctx, Wui::HashId("bt.eqs.rule_fmax"), { leftStartX + labelW + rangeHalfW, ry, rangeHalfW - 6.0f, 22.0f }, curRule.FilterMax, 0.1f, -1000.0f, 1000.0f, theme))
			{
				m_Dirty = true;
			}
			Wui::Tooltip(ctx, { leftStartX + labelW, ry, leftW - labelW, 22.0f }, "Range: [Min, Max]");
		}

		// =========================================================================
		// Right Column (Simulation & Candidates)
		// =========================================================================
		float rightY = isWide ? (rect.Y + 34.0f) : (curY + 16.0f);

		Wui::WuiTheme simTheme = theme;
		simTheme.ButtonBg = Wui::WuiColor { 0.16f, 0.45f, 0.35f, 0.95f };
		simTheme.Border = Wui::WuiColor { 0.25f, 0.85f, 0.55f, 1.0f };
		const std::string simBtnText = BTTr("eqs.run_sim_btn", "Run Spatial Reasoning Simulation");
		if (Wui::Button(ctx, Wui::HashId("bt.eqs.btn_sim_editor"),
			{ rightStartX, rightY, rightW, 30.0f }, simBtnText, simTheme))
		{
			Scene* scenePtr = host.GetActiveScene().get();
			Entity simEnt = host.GetSelectedEntity();
			ExecuteEQSPipeline(scenePtr, simEnt, g_EQSPreviewState);
			m_StatusFeedback = g_EQSPreviewState.LastStatus;
			host.MarkDocumentDirty();
		}
		rightY += 36.0f;

		const Wui::WuiRect metricsCard { rightStartX, rightY, rightW, 76.0f };
		Wui::PanelBackground(ctx, metricsCard, Wui::WuiColor { 0.08f, 0.14f, 0.18f, 0.95f }, 4.0f);
		Wui::HighlightOutline(ctx, metricsCard, Wui::WuiColor { 0.20f, 0.85f, 0.95f, 0.65f }, 4.0f, 1.0f);

		float my = rightY + 6.0f;
		Wui::Label(ctx, { rightStartX + 8.0f, my }, BTTr("eqs.diag_title", "[Spatial Reasoning Diagnostics]"), theme.Accent, theme.FontSizeSmall);
		my += 20.0f;

		char mLine1[200], mLine2[200];
		if (g_EQSPreviewState.Evaluated)
		{
			std::string l1 = BTFmt("eqs.diag_line1", "Total: {total} | Qualified: {qual} | Filtered: {filt} | Time: {time}ms",
				{{"total", std::to_string(g_EQSPreviewState.TotalSampleCount)},
				 {"qual", std::to_string(g_EQSPreviewState.QualifiedCount)},
				 {"filt", std::to_string(g_EQSPreviewState.HardFilteredCount)},
				 {"time", std::to_string(g_EQSPreviewState.ExecutionTimeMs)}});
			std::snprintf(mLine1, sizeof(mLine1), "%s", l1.c_str());

			char bestScoreBuf[32];
			std::snprintf(bestScoreBuf, sizeof(bestScoreBuf), "%.2f", g_EQSPreviewState.BestScore);
			char bxBuf[32], byBuf[32], bzBuf[32];
			std::snprintf(bxBuf, sizeof(bxBuf), "%.1f", g_EQSPreviewState.BestCoverPos.x);
			std::snprintf(byBuf, sizeof(byBuf), "%.1f", g_EQSPreviewState.BestCoverPos.y);
			std::snprintf(bzBuf, sizeof(bzBuf), "%.1f", g_EQSPreviewState.BestCoverPos.z);
			std::string l2 = BTFmt("eqs.diag_line2", "Best Score: {score} | Best Position: ({x}, {y}, {z})",
				{{"score", bestScoreBuf}, {"x", bxBuf}, {"y", byBuf}, {"z", bzBuf}});
			std::snprintf(mLine2, sizeof(mLine2), "%s", l2.c_str());
		}
		else
		{
			std::string l1 = BTTr("eqs.diag_awaiting1", "Status: Awaiting simulation (click button above to generate 3D heatmap)");
			std::string l2 = BTTr("eqs.diag_awaiting2", "Click any candidate point in viewport to inspect score breakdown");
			std::snprintf(mLine1, sizeof(mLine1), "%s", l1.c_str());
			std::snprintf(mLine2, sizeof(mLine2), "%s", l2.c_str());
		}
		Wui::Label(ctx, { rightStartX + 8.0f, my }, mLine1, g_EQSPreviewState.Evaluated ? theme.Text : theme.TextMuted, theme.FontSizeSmall);
		my += 20.0f;
		Wui::Label(ctx, { rightStartX + 8.0f, my }, mLine2, g_EQSPreviewState.Evaluated ? theme.Success : theme.TextMuted, theme.FontSizeSmall);
		rightY += 86.0f;

		const float tableH = 155.0f;
		const Wui::WuiRect tableCard { rightStartX, rightY, rightW, tableH };
		Wui::PanelBackground(ctx, tableCard, Wui::WuiColor { 0.10f, 0.14f, 0.18f, 0.85f }, theme.Radius);
		Wui::HighlightOutline(ctx, tableCard, Wui::WuiColor { 0.25f, 0.45f, 0.65f, 0.95f }, theme.Radius, 1.0f);

		float ty = rightY + 6.0f;
		Wui::Label(ctx, { rightStartX + 8.0f, ty }, BTTr("eqs.top_title", "[Top Ranked Candidates]"), theme.Accent, theme.FontSizeSmall);
		ty += 22.0f;

		if (g_EQSPreviewState.Candidates.empty())
		{
			Wui::Label(ctx, { rightStartX + 8.0f, ty + 10.0f }, BTTr("eqs.top_empty", "No candidate data. Run reasoning simulation first."), theme.TextMuted, theme.FontSizeSmall);
		}
		else
		{
			std::vector<std::pair<size_t, float>> validCandidates;
			for (size_t ci = 0; ci < g_EQSPreviewState.Candidates.size(); ++ci)
			{
				if (!g_EQSPreviewState.Candidates[ci].FilteredOut)
				{
					validCandidates.push_back({ ci, g_EQSPreviewState.Candidates[ci].TotalScore });
				}
			}
			std::sort(validCandidates.begin(), validCandidates.end(), [](const auto& a, const auto& b) {
				return a.second > b.second;
			});

			const size_t showCount = std::min((size_t)5, validCandidates.size());
			for (size_t vi = 0; vi < showCount; ++vi)
			{
				const size_t candIdx = validCandidates[vi].first;
				const auto& cand = g_EQSPreviewState.Candidates[candIdx];
				const bool isSelected = (g_EQSPreviewState.SelectedCandidateIdx == static_cast<int>(candIdx));

				Wui::WuiTheme rowTheme = theme;
				if (vi == 0)
				{
					rowTheme.ButtonBg = isSelected ? Wui::WuiColor { 0.60f, 0.45f, 0.15f, 0.95f } : Wui::WuiColor { 0.35f, 0.28f, 0.10f, 0.85f };
				}
				else
				{
					rowTheme.ButtonBg = isSelected ? Wui::WuiColor { 0.25f, 0.35f, 0.50f, 0.95f } : Wui::WuiColor { 0.14f, 0.18f, 0.22f, 0.75f };
				}

				char rowLabel[128];
				std::string badgeStr = (vi == 0 ? BTTr("eqs.best_badge", "[Best]") : BTTr("eqs.alt_badge", "[Alt]"));
				std::snprintf(rowLabel, sizeof(rowLabel), "#%zu %s (%.1f, %.1f, %.1f) - Score: %.2f",
					vi + 1, badgeStr.c_str(), cand.Position.x, cand.Position.y, cand.Position.z, cand.TotalScore);

				if (Wui::Button(ctx, Wui::HashId((std::string("bt.eqs.top_c_") + std::to_string(vi)).c_str()),
					{ rightStartX + 8.0f, ty, rightW - 16.0f, 22.0f }, rowLabel, rowTheme))
				{
					g_EQSPreviewState.SelectedCandidateIdx = static_cast<int>(candIdx);
				}
				ty += 24.0f;
			}
		}
		rightY += tableH + 10.0f;

		const float breakdownH = 145.0f;
		const Wui::WuiRect breakCard { rightStartX, rightY, rightW, breakdownH };
		Wui::PanelBackground(ctx, breakCard, Wui::WuiColor { 0.12f, 0.16f, 0.20f, 0.85f }, theme.Radius);
		Wui::HighlightOutline(ctx, breakCard, Wui::WuiColor { 0.35f, 0.65f, 0.45f, 0.95f }, theme.Radius, 1.0f);

		float by = rightY + 6.0f;
		Wui::Label(ctx, { rightStartX + 8.0f, by }, BTTr("eqs.breakdown_title", "[Score Breakdown Inspector]"), theme.Success, theme.FontSizeSmall);
		by += 22.0f;

		int activeInspectIdx = g_EQSPreviewState.SelectedCandidateIdx;
		if (activeInspectIdx < 0 && !g_EQSPreviewState.Candidates.empty())
		{
			for (size_t ci = 0; ci < g_EQSPreviewState.Candidates.size(); ++ci)
			{
				if (!g_EQSPreviewState.Candidates[ci].FilteredOut)
				{
					activeInspectIdx = static_cast<int>(ci);
					break;
				}
			}
		}

		if (activeInspectIdx >= 0 && activeInspectIdx < static_cast<int>(g_EQSPreviewState.Candidates.size()))
		{
			const auto& inspectCand = g_EQSPreviewState.Candidates[activeInspectIdx];
			char scoreBuf[32], pxBuf[32], pyBuf[32], pzBuf[32];
			std::snprintf(scoreBuf, sizeof(scoreBuf), "%.2f", inspectCand.TotalScore);
			std::snprintf(pxBuf, sizeof(pxBuf), "%.1f", inspectCand.Position.x);
			std::snprintf(pyBuf, sizeof(pyBuf), "%.1f", inspectCand.Position.y);
			std::snprintf(pzBuf, sizeof(pzBuf), "%.1f", inspectCand.Position.z);
			std::string ptTitle = BTFmt("eqs.breakdown_pos", "Position ({x}, {y}, {z}) - Total Score: {score}",
				{{"x", pxBuf}, {"y", pyBuf}, {"z", pzBuf}, {"score", scoreBuf}});
			Wui::Label(ctx, { rightStartX + 8.0f, by }, ptTitle.c_str(), theme.Accent, theme.FontSizeSmall);
			by += 20.0f;

			for (size_t ri = 0; ri < g_EQSPreviewState.PipelineTests.size(); ++ri)
			{
				const auto& rule = g_EQSPreviewState.PipelineTests[ri];
				float scoreVal = (ri < inspectCand.TestScores.size()) ? inspectCand.TestScores[ri] : 0.0f;
				float rawVal = (ri < inspectCand.TestRawValues.size()) ? inspectCand.TestRawValues[ri] : 0.0f;

				char ruleBreakdown[128];
				std::snprintf(ruleBreakdown, sizeof(ruleBreakdown), "- %s: +%.2f (reading: %.1f)",
					rule.Name.c_str(), scoreVal, rawVal);
				Wui::Label(ctx, { rightStartX + 12.0f, by }, ruleBreakdown, theme.Text, theme.FontSizeSmall);
				by += 18.0f;
			}
		}
		else
		{
			Wui::Label(ctx, { rightStartX + 8.0f, by + 10.0f }, BTTr("eqs.breakdown_empty", "Run spatial reasoning simulation first to inspect score breakdown."), theme.TextMuted, theme.FontSizeSmall);
		}
	}

}
