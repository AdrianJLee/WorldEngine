#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Common/EQSPreviewState.h"
#include "WUI/Common/GameplayDraft.h"
#include <map>
#include "World/Gameplay/Framework/BehaviorTreeAsset.h"
#include "World/Level/AI/EQS/EQSAsset.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	using BTNodeKind = Gameplay::BehaviorTreeNodeKind;
	using BTNodeDesc = Gameplay::BehaviorTreeNodeDesc;
	using BTBlackboardKeyDesc = Gameplay::BehaviorBlackboardKeyDesc;

	class BehaviorTreeEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		enum class EditorMode
		{
			BehaviorTree,
			Blackboard,
			EQSQuery
		};

		BehaviorTreeEditorPanel();
		~BehaviorTreeEditorPanel() override = default;

		const char* Id() const override { return "behaviortree"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void UpdateTitle();

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		static void BindAsset(PanelHost& host, Entity entity, const std::string& path, bool board, bool builtin = false);
		static void RequestOpenPath(const std::string& logicalPath);

		void NewAsset();
		bool LoadAsset(const std::string& logicalPath);
		bool SaveAsset();
		bool ReloadAsset();
		bool ApplyToSelected(PanelHost& host);

		bool IsDirty() const noexcept { return m_Dirty; }
		const std::string& GetLogicalPath() const noexcept { return m_LogicalPath; }
		const Gameplay::BehaviorTreeAsset& GetAsset() const noexcept { return m_Asset; }

	private:
		enum class ViewTab
		{
			TreeOutline,
			Blackboard
		};

		enum class ScriptTemplateKind
		{
			Action,
			Condition
		};

		void SetDefaultTemplate();
		std::filesystem::path ResolvePhysicalPath(const std::string& logicalPath) const;
		void EnsureScriptFileExists(const std::string& logicalPath, ScriptTemplateKind kind);

		void AddChildNode(uint32_t parentId, BTNodeKind kind);
		void DeleteNode(uint32_t nodeId);
		void MoveNodeUp(uint32_t nodeId);
		void MoveNodeDown(uint32_t nodeId);
		std::vector<uint32_t> GetChildren(uint32_t parentId) const;
		BTNodeDesc* FindNode(uint32_t id);
		const BTNodeDesc* FindNode(uint32_t id) const;

		void RenderToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderTreeOutline(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderNodeCard(Wui::WuiContext& ctx, uint32_t nodeId, int depth, float& curY, const Wui::WuiRect& rect, PanelHost& host);
		void RenderNodeDetails(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderBlackboard(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void ReadBlackboardKeys();
		void RenderEQSQueryEditor(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderLiveDebugger(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);

		static std::string s_PendingOpenPath;
		std::string m_PendingLinkedAsset;

		std::string m_LogicalPath;
		std::string m_AssetName;
		bool m_Dirty = false;
		uint64_t m_Revision = 0;
		struct Draft
		{
			GameplayDraft::Baseline Base;
			std::string Edits;
			uint64_t Revision = 0;
		};
		GameplayDraft::Baseline m_Base;
		std::map<std::string, Draft> m_Parked;
		void MarkDirty();
		Draft CaptureDraft() const;
		bool ShowDraft(const std::string& path, const Draft& draft, bool dirty, std::string& error);
		bool WriteDraft(const std::string& path, const Draft& draft, std::string& error);
		void RefreshBlackboard();
		void ParkDraft();
		void DiscardDraft(const std::string& path);

		EditorMode m_Mode = EditorMode::BehaviorTree;
		Gameplay::BehaviorTreeAsset m_Asset;
		Gameplay::BlackboardAsset m_BlackboardAsset;
		EQS::EQSAsset m_EQSAsset;
		// The document owns the editable query. The viewport only receives snapshots.
		EQSPreviewState m_EQSPreview;
		void ResetQueryPreview();
		std::string m_BoundBlackboardPath;

		std::vector<BTNodeDesc> m_Nodes;
		std::vector<BTBlackboardKeyDesc> m_BlackboardKeys;
		uint32_t m_NextNodeId = 1;
		uint32_t m_SelectedNodeId = 1;
		int m_SelectedRuleIdx = 0;
		float m_EqsScrollY = 0.0f;
		int m_PresetModeIdx = 0;

		ViewTab m_ActiveTab = ViewTab::TreeOutline;
		std::string m_StatusFeedback;
		std::string m_PanelTitle = "Behavior Tree";

		static const char* NodeKindToString(BTNodeKind kind);
		static const char* NodeKindToBadge(BTNodeKind kind);
		static Wui::WuiColor NodeKindToColor(BTNodeKind kind);
	};
}
