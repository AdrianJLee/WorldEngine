#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/WUI/WuiWidget.h"
#include "World/Gameplay/Prefab/Prefab.h"

#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace World
{
	class HierarchyPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "hierarchy"; }
		const char* Title() const override { return "Scene Hierarchy"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		bool DebugInvokeRowClick(size_t index);

	private:
		std::shared_ptr<Wui::WuiBox> m_Root;
		std::shared_ptr<Wui::WuiScrollArea> m_Scroll;
		std::vector<std::shared_ptr<Wui::WuiListRow>> m_Rows;
		std::vector<Entity> m_RowEntities;
		std::vector<uint8_t> m_RowPrefabRoles;
		std::vector<std::string> m_RowPrefabTips;
		std::unordered_set<uint32_t> m_Collapsed;
		uint64_t m_LastTreeSignature = 0;
		std::weak_ptr<Scene> m_LastTreeScene;
		std::string m_LastOrderKey;
		std::string m_Search;
		Entity m_Context;
		Entity m_DragOwner;
		std::string m_DragPayload;
		Entity m_PendingDropHandle;
		uint32_t m_PendingDropSource = static_cast<uint32_t>(static_cast<entt::entity>(entt::null));
		uint32_t m_PendingDropZone = 1;
		std::string m_PrefabDropTarget;
		uint64_t m_PrefabParentId = 0;
		uint64_t m_PrefabTargetFrame = 0;
		bool m_CreateOpen = false;
		uint32_t m_CreateOpenedFrame = 0;
		Entity m_CreateRoot;
		std::string m_CreateName;
		std::vector<std::string> m_CreateFolders;
		int m_CreateFolderIndex = 0;
		std::string m_CreateFailure;
		std::string m_CreateFailureFor;
		void OpenCreatePrefabModal(Wui::WuiContext& ctx, PanelHost& host, Entity root);
		void CloseCreatePrefabModal(Wui::WuiContext& ctx, PanelHost& host);
		void DrawCreatePrefabModal(Wui::WuiContext& ctx, PanelHost& host);
		std::string CreatePrefabBaseName() const;
		std::string CreatePrefabTarget() const;
		std::string CreatePrefabNameError() const;
		enum class PrefabConfirmAction { None = 0, Apply, Unpack };
		PrefabConfirmAction m_PrefabConfirm = PrefabConfirmAction::None;
		Entity m_PrefabConfirmRoot;
		std::string m_PrefabConfirmSource;
		Wui::WuiId m_PrefabConfirmModal = 0;
		void OpenPrefabConfirm(Wui::WuiContext& ctx, PanelHost& host, PrefabConfirmAction action,
			Entity root, const std::string& source);
		void ClosePrefabConfirm(Wui::WuiContext& ctx, PanelHost& host);
		void DrawPrefabConfirm(Wui::WuiContext& ctx, PanelHost& host);
		glm::vec2 m_MenuPos {};
		glm::vec2 m_BlankMenuPos {};
		std::string m_ActiveSubmenuKey;
		bool m_SubmenuPinned = false;
		Wui::WuiRect m_ActiveSubmenuParentRow {};
		Wui::WuiRect m_SubmenuPanel {};
	};
}
