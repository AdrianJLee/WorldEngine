#pragma once

#include "WUI/Common/EditorPanel.h"

#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/Widgets/WuiControls.h"

#include <map>
#include <memory>
#include <set>
#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	//
	//
	class WidgetGalleryPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "gallery"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::string m_PanelTitle { "控件库" };
		std::string m_Search;
		std::string m_SelectedId;
		std::string m_LastScrolledSelection;
		std::string m_ForceState = "default";
		std::string m_LastAction = "(none)";
		std::string m_Status;
		float m_TreeScroll = 0.0f;
		float m_PropScroll = 0.0f;
		float m_BodyScroll = 0.0f;
		bool m_LongText = false;
		bool m_TreeKeyboardFocus = false;
		bool m_PopupOpenNow = false;
		bool m_PopupOpenPrev = false;
		int m_DensityIndex = 0;               // 0 = comfortable / 1 = compact
		int m_UiScaleIndex = 1;               // 0 = 100% / 1 = 125% / 2 = 150%
		int m_LanguageIndex = 0;              // 0 = en / 1 = zh-CN
		bool m_ShowGrid = true;

		std::set<std::string> m_OverlayStageComponents;
		Wui::WuiRect m_PanelRect {};
		bool m_CanvasOverlayStage = false;
		size_t m_ShowcaseCommands = 0;

		Wui::WuiRect m_CanvasRect {};
		Wui::WuiRect m_CanvasInner {};
		Wui::WuiRect m_CanvasSlot {};
		bool m_CanvasValid = false;
		std::string m_AppliedState = "default";
		std::vector<std::pair<std::string, std::string>> m_AppliedProperties;

		std::vector<std::string> m_LanguageOptions;

		//
		struct PropRow
		{
			size_t PropIndex = 0;
			Wui::WuiId ControlId = 0;
			std::string GroupId;           // Content / Style / Layout / Behavior / General
			std::string Label;
			std::string Haystack;
			bool StateScoped = false;
			std::string ExplicitState;
			std::string Key;
			std::string KeyState;
			std::string Value;
			float Number = 0.0f;           // Float
			int64_t Integer = 0;           // Int
			bool Flag = false;             // Bool
			glm::vec4 Color { 1, 1, 1, 1 };  // Color
			float SizeW = 120.0f;
			float SizeH = 32.0f;
			float Ratio = 0.0f;
			bool RatioLock = false;
			std::string Text;              // Text
			int EnumIndex = 0;             // Enum
			std::vector<std::string> Options;
			Wui::WuiId ChildIds[3] = { 0, 0, 0 };
			bool SeedValid = false;
		};

		struct PropGroup
		{
			std::string Id;
			std::string Title;
			Wui::WuiId HeaderId = 0;
			std::vector<size_t> Rows;
			bool Open = true;
			bool StateSelector = false;
			int LastVisible = -1;
			std::string Trailing;
		};

		std::vector<PropRow> m_PropRows;
		std::vector<PropGroup> m_PropGroups;
		std::string m_PropCacheComponent;
		std::string m_PropCacheLanguage;
		std::string m_PropSearchPlaceholder;
		std::string m_PropGroupTip;
		std::vector<std::string> m_PropMetaLines;
		std::string m_PropMetaComponent;
		std::string m_PropMetaLanguage;
		float m_PropMetaDensity = -1.0f;
		float m_PropMetaScale = -1.0f;
		float m_PropMetaWidth = -1.0f;
		int m_PropStateHome = -1;
		std::string m_PropSearch;
		std::string m_PropSearchLower;
		std::string m_PropSearchSource;
		std::vector<std::string> m_PropStateIds;
		std::vector<std::string> m_PropStateChips;
		std::vector<float> m_PropStateChipWidths;
		std::vector<Wui::WuiId> m_PropStateChipIds;

		std::map<std::string, std::map<std::string, std::string>> m_PropertyValues;

		//
		//
		//
		bool m_PlayMode = false;
		std::string m_PlayState = "default";
		std::string m_PlayObservation;
		std::string m_PlayObservationPrev;
		std::string m_PlayFocusName;
		std::string m_PlayLastEvent;
		uint64_t m_PlayLastEventFrame = 0;
		int m_PlayPressCount = 0;
		int m_PlayClickCount = 0;
		int m_PlayReleaseCount = 0;
		int m_PlayKeyCount = 0;
		bool m_PlayHoverSeen = false;
		std::vector<std::pair<std::string, std::string>> m_PlayEvents;
		std::string m_PlayA11yJson;
		std::string m_PlayA11yPrevJson;
		std::string m_LastTargetId;
		Wui::WuiRect m_LastTargetRect {};

		struct PlayPhaseRecord
		{
			std::string Name;            // approach / press-hold / release / leave / …
			std::string Note;
			uint64_t FirstFrame = 0;
			uint64_t LastFrame = 0;
			uint64_t WallMs = 0;
			int Frames = 0;
			bool Hover = false;
			bool Pressed = false;
			bool FocusOnTarget = false;
		};

		struct PlayTimelineEntry
		{
			uint64_t Frame = 0;
			std::string Phase;
			std::string State;           // default/hover/pressed/focus
			float MouseX = 0.0f;
			float MouseY = 0.0f;
			bool Hover = false;
			bool Pressed = false;
			bool Clicked = false;
			bool Released = false;
			Wui::WuiId Focus = 0;
			bool FocusOnTarget = false;
		};

		struct InteractionRun
		{
			bool Active = false;
			std::string Id;
			std::string ComponentId;
			std::string WindowKey;
			size_t Index = 0;
			int Phase = 0;                // RunPhase
			bool PhaseEdgeSent = false;
			bool PressHeld = false;
			int TypeCharsInjected = 0;
			uint64_t PhaseStartMs = 0;
			uint64_t PhaseDeadlineMs = 0;
			uint64_t NextTabMs = 0;
			int TabsQueued = 0;
			bool FocusReached = false;
			std::string FocusMatch;       // id / canvas / none
			std::string Kind;
			std::string Target;
			Wui::WuiId TargetId = 0;
			Wui::WuiRect TargetRect {};
			std::string Expect;           // value-change / pixel-change / event / state-change
			std::string Steps;
			std::string Note;
			std::string Result;
			std::string GapReason;
			bool PressSeen = false;
			bool ReleaseSeen = false;
			bool ClickCompleted = false;
			bool KeyEnterSeen = false;
			bool KeySpaceSeen = false;
			uint64_t PressFrame = 0;
			uint64_t ReleaseFrame = 0;
			uint64_t StartFrame = 0;
			uint64_t EndFrame = 0;
			uint64_t StartedWallMs = 0;
			uint64_t FinishedWallMs = 0;
			std::string ValueBefore;
			std::string ValueAfter;
			std::string A11yBefore;
			std::vector<PlayPhaseRecord> Phases;
			std::vector<PlayTimelineEntry> Timeline;
			std::vector<std::pair<std::string, std::string>> Events;   // (event@frame, detail)
			std::vector<std::string> WrittenKinds;
		};
		InteractionRun m_Run;
		std::string m_RunStatus;

		struct WbLayout
		{
			Wui::WuiRect TopBar {};
			Wui::WuiRect InfoBar {};
			Wui::WuiRect Tree {};
			Wui::WuiRect Canvas {};
			Wui::WuiRect Props {};
			Wui::WuiRect Actions {};
			Wui::WuiRect Body {};
			bool Stacked = false;
		};

		WbLayout ComputeLayout(const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		void DrawTopBar(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme,
			float uiScale);
		void DrawInfoBar(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme,
			const Wui::WuiComponentDesc* desc, float uiScale);
		std::vector<const Wui::WuiComponentDesc*> FilteredComponents() const;
		const Wui::WuiComponentDesc* ResolveSelection(
			const std::vector<const Wui::WuiComponentDesc*>& visible) const;
		void SelectComponent(Wui::WuiContext& ctx, const Wui::WuiComponentDesc& desc,
			const char* how);
		const Wui::WuiComponentDesc* DrawTree(Wui::WuiContext& ctx, const WbLayout& layout,
			const Wui::WuiTheme& theme, float uiScale);
		void DrawCanvas(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme,
			const Wui::WuiComponentDesc* desc, float density, float uiScale, bool overlayStage);
		void DrawCanvasShowcase(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const Wui::WuiComponentDesc& desc, float density, float uiScale, bool overlayStage,
			const Wui::WuiRect& clipRect);
		void DrawProperties(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme,
			const Wui::WuiComponentDesc* desc, float density, float uiScale);
		void RebuildPropertyCache(const Wui::WuiComponentDesc& desc);
		void InvalidatePropertyCache();
		float DrawPropertyStateSelector(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const Wui::WuiRect& rect, const Wui::WuiComponentDesc& desc, float fontScale);
		float StateSelectorHeight(const Wui::WuiRect& rect) const;
		bool DrawPropertyRow(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const Wui::WuiComponentDesc& desc, PropRow& row, const Wui::WuiComponentProperty& prop,
			const Wui::WuiRect& rowRect, float fontScale);
		void SeedPropertyRow(PropRow& row, const Wui::WuiComponentProperty& prop);
		void SerializePropertyRow(PropRow& row, const Wui::WuiComponentProperty& prop);
		std::string PropertyValueForKey(const Wui::WuiComponentDesc& desc,
			const Wui::WuiComponentProperty& prop, const std::string& key) const;
		void DrawActions(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme,
			const Wui::WuiComponentDesc* desc, float uiScale);

		void SetPlayMode(Wui::WuiContext& ctx, bool play);
		std::string PlayObservationText() const;
		bool AdvanceInteractionRun(Wui::WuiContext& ctx, const Wui::WuiRect& slot,
			const Wui::WuiComponentDesc& desc);
		void ObservePlayInput(Wui::WuiContext& ctx, const Wui::WuiRect& slot,
			const Wui::WuiComponentDesc& desc);
		std::string CanvasA11yJson(const Wui::WuiContext& ctx) const;
		void StartInteractionRun(Wui::WuiContext& ctx, const Wui::WuiComponentDesc& desc);
		void BeginRunInteraction(Wui::WuiContext& ctx, const Wui::WuiComponentDesc& desc);
		void EnterRunPhase(int phase, uint64_t durationMs, const std::string& note);
		void FinishCurrentInteraction(Wui::WuiContext& ctx, const Wui::WuiComponentDesc& desc,
			const char* result, const std::string& gap);
		void WriteInteractionLive(const std::string& phaseName) const;
		void WriteInteractionEvidence() const;
		void WriteInteractionSummary() const;
		std::string InteractionEvidenceJson() const;

		std::string CaptureMetadataJson(const Wui::WuiComponentDesc& desc, float density,
			float uiScale) const;
		void WriteCaptureMetadata(const Wui::WuiComponentDesc& desc, float density, float uiScale) const;
		void WriteApproval(const Wui::WuiComponentDesc& desc, float density, float uiScale);

		std::string PropertyValue(const Wui::WuiComponentDesc& desc, const Wui::WuiComponentProperty& prop) const;
		void SetPropertyValue(const std::string& componentId, const std::string& name, const std::string& value);
		void ResetPropertyValues(const std::string& componentId);
		std::vector<std::pair<std::string, std::string>> AppliedProperties(
			const Wui::WuiComponentDesc& desc, float density, float uiScale) const;
	};
}
