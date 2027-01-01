#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Scene/Components.h"
#include "World/Script/Runtime/ComponentPropertyModel.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiWidgets.h"

#include <deque>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	namespace PropertiesPanelDetail
	{
		// Hierarchy and Properties have different binding scopes, even when docked together.
		inline Entity& DeformationRevealForWindow(Wui::WuiContext& ctx)
		{
			const auto scope = ctx.BindingScope();
			ctx.SetBindingScope(0);
			auto& request = ctx.Persist<Entity>(Wui::HashId("properties.deform.reveal"), {});
			ctx.SetBindingScope(scope);
			return request;
		}
	}

	class NetworkPlaySession;
	class PropertiesPanel final : public EditorPanel
	{
	public:
		explicit PropertiesPanel(PanelHost& host, const NetworkPlaySession* network = nullptr);
		const char* Id() const override { return "properties"; }
		const char* Title() const override { return "Properties"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		// Entity includes the generation of both the scene and the registry handle.
		// The UUID is an additional check, never a fallback for a destroyed pin.
		Entity m_PinnedEntity;
		uint64_t m_PinnedUuid = 0;
		std::string m_PinnedName;
		Entity m_Target;
		uint64_t m_TargetUuid = 0;
		Entity m_LastReadOnlyTrace;
		void ResetTargetState(Wui::WuiContext& ctx);
		bool IsEditingTargetCollider() const;
		void ToggleTargetCollider(bool editing);
		float DrawMaterialSlots(Wui::WuiContext&, const Wui::WuiRect&, Entity, bool skinned);
		float DrawUnboundMaterials(Wui::WuiContext&, const Wui::WuiRect&, Entity);
		Entity m_SlotSelection;
		Ref<class Material> m_SlotBase[2];
		int m_SlotIndex[2] {};
		uint64_t m_SlotGesture[2] {};
		struct SectionEntry
		{
			std::string Title;
			bool Open = false;
			float ContentHeight = 0;
		};

		struct ScrollState
		{
			uint32_t Handle = ~0u;
			float Offset = 0;
		};

		//
		struct ScriptCollectionRows
		{
			PropertyNode* Container = nullptr;
			PropertyCollection Kind = PropertyCollection::None;
			std::string IdText;
			bool Writable = false;
			bool PlainRows = false;
			const Schema::SchemaRegistry* ElementSchemas = nullptr;
			void* WriteInstance = nullptr;
			const Schema::FieldSchema* WriteField = nullptr;
		};
		// Captured only on a pinned field or asset commit, before setters run.
		// The enclosing component inspector finishes the edit after dependent fields.
		Schema::Value m_AssetBefore;
		float DrawSchemaFields(Wui::WuiContext& ctx, Wui::WuiId base, const Wui::WuiRect& rect, void* instance,
			const std::string& typeName, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr, bool scriptPropertyRow = false,
			ScriptCollectionRows* collectionRows = nullptr, int depth = 0,
			const Schema::TypeSchema* componentSchema = nullptr, const std::string& parentPath = {});
		float DrawComponentInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect);
		float DrawNetworkIdentityInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity,
			NetworkIdentityComponent& identity, const Wui::WuiRect& visibleRect, std::vector<std::string>& changedFields);
		void RecordNetworkChange(Entity entity, const NetworkIdentityComponent* before,
			const NetworkIdentityComponent* after, bool dragging = false);
		std::weak_ptr<NetworkIdentityComponent> m_NetworkDrag;
		const IEditorCommand* m_NetworkCommand = nullptr;
		Entity m_NetworkDragEntity;
		float DrawTransformInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, TransformComponent& transform,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawLevelEntityInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
				float DrawVfxInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawEditorOnlyInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawPhysicsMaterialInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawAudioSourceInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawCameraInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawSpriteInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawCapsuleCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawPolygonCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawChainCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawCompositeCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity,
			void* instance, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawCompositeCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
			void* instance, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr)
		{
			return DrawCompositeCollider2DInspector(ctx, rect, Entity{}, instance, schema, visibleRect, changedFields);
		}
		float DrawPlatformEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawAreaEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawBuoyancyEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawSurfaceEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawDistanceJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawRevoluteJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawPrismaticJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawWheelJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawBoxCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawCircleCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawPixelPerfectCameraInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawParallaxLayerInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawPointLight2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawGlobalLight2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawShadowCaster2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawFreeformLight2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawTilemapInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawSpriteAnimatorInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawScriptComponentInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity,
			void* instance, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawBehaviorTreeInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);
		float DrawSmartObjectInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance,
			const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
			std::vector<std::string>* changedFields = nullptr);

		//
		//
		Entity m_ScriptInspectingEntity;
		uint32_t m_ScriptInspectingComponentId = 0;
		bool m_ScriptInspectingLuau = false;
		bool m_ScriptInspectingScriptRows = false;
		std::string m_ScriptInspectingComponentName;
		std::vector<std::string> m_ScriptRowPath;
		//
		//
		bool m_PlainContainerRows = false;
		const Schema::SchemaRegistry* m_ContainerElementSchemas = nullptr;
		std::vector<ComponentPropertyModel::Declaration> m_ScriptDeclarations;
		bool m_ScriptDeclarationsValid = false;
		PropertyNode* m_PendingCollectionReset = nullptr;
		bool m_PendingCollectionResetLuau = false;
		std::vector<std::string> m_PendingCollectionResetPath;
		void ApplyScriptCollectionReset(Wui::WuiContext& ctx, PropertyNode& container, bool luau,
			const std::vector<std::string>& path);

		struct InstanceBarInfo
		{
			bool InInstance = false;
			std::string Source;
			size_t Overrides = 0;
			bool SourceMissing = false;
			bool CanRevert = false;
			bool CanApply = false;
			Entity Root;
		};
		InstanceBarInfo ResolveInstanceBar(PanelHost& host, Entity entity);
		struct InstanceBarLayout
		{
			float Height = 0.0f;
			Wui::WuiRect Buttons[3] {};
			Wui::WuiRect Hint {};
			bool HasHint = false;
		};
		InstanceBarLayout LayoutInstanceBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
			const InstanceBarInfo& info) const;
		void DrawInstanceBar(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiRect& rect,
			const InstanceBarInfo& info, const InstanceBarLayout& layout);
		enum class PrefabAction { None = 0, Apply, Unpack };
		PrefabAction m_PrefabActionPending = PrefabAction::None;
		Entity m_PrefabActionRoot;
		std::string m_PrefabActionSource;
		void OpenPrefabActionConfirm(Wui::WuiContext& ctx, PrefabAction action, Entity root,
			const std::string& source);
		void ClosePrefabActionConfirm(Wui::WuiContext& ctx);
		void DrawPrefabActionConfirm(Wui::WuiContext& ctx);
		void RegisterPrefabOverrides(Entity entity, const std::vector<std::string>& fields);

		void OpenAddComponentPicker(Wui::WuiContext& ctx);
		void DrawAddComponentPicker(Wui::WuiContext& ctx, Entity entity,
			Scene* scene, Schema::SchemaRegistry& schemas);
		void CloseAddComponentPicker(Wui::WuiContext& ctx);
		void DrawRemoveComponentConfirm(Wui::WuiContext& ctx, Entity entity);
		void OpenRemoveComponentConfirm(Wui::WuiContext& ctx, uint32_t componentId, const std::string& displayName);
		void CloseRemoveComponentConfirm(Wui::WuiContext& ctx);
		uint32_t m_RemovePendingId = 0;
		std::string m_RemovePendingName;
		void TouchRecent(const std::string& shortName);
		void LoadState();
		void SaveState() const;

		PanelHost& m_Host;
		const NetworkPlaySession* m_Network;
		bool m_ReadOnly = false;
		bool m_AddOpen = false;
		bool m_AddCategoryAll = true;
		std::string m_AddCategoryFilter;
		float m_AddCategoryScroll = 0.0f;
		bool m_AddCategoryThumbDragging = false;
		float m_AddCategoryThumbGrabOffset = 0.0f;
		std::vector<SectionEntry> m_Sections;
		std::vector<std::string> m_LastSchemaNames;
		bool m_ScrollThumbDragging = false;
		float m_ScrollThumbGrabOffset = 0;
		std::string m_LuaReloadMessage;
		uint32_t m_LuaReloadHandle = ~0u;
		bool m_LuaReloadOk = true;
		std::string m_StatePath;                     // <local>/wui-properties.json
		std::vector<std::string> m_RecentComponents;
		std::string m_AddSearch;
		std::string m_AddSearchLast;
		int m_AddHighlight = -1;
		bool m_AddListFocus = false;
		float m_AddScroll = 0.0f;
		bool m_AddThumbDragging = false;
		float m_AddThumbGrabOffset = 0.0f;
		std::string m_RevealSection;
		int m_RevealFrames = 0;
		uint64_t m_AddOpenedFrame = 0;
	};
}
