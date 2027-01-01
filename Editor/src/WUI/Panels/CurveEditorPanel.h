#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel_Drafts.h"
#include "World/Math/Curve/CubicBezierCurve.h"
#include <vector>
#include <string>

namespace World
{
	class CurveEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		CurveEditorPanel();
		~CurveEditorPanel() override = default;

		const char* Id() const override { return "curve_editor"; }
		const char* Title() const override { return m_Title.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool CanDocumentHistory(bool redo) const override
		{
			if (m_ReadOnly) return false;
			auto it = m_Documents.find(m_Key);
			return it != m_Documents.end() && !(redo ? it->second.Redo : it->second.Undo).empty();
		}
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		const CubicBezierCurve& GetCurve() const { return m_Curve; }
		CubicBezierCurve& GetCurveMut() { m_Changed = true; return m_Curve; }
		void SetCurve(const CubicBezierCurve& curve);

		void LoadAsset(const std::string& logicalPath);
		bool SaveAsset();
		void Revert();
		void FrameAll();

		bool IsDirty() const { return m_IsDirty; }
		const std::string& GetLoadedPath() const { return m_LoadedPath; }

		void SetSelectedTangentFlat();
		void SetSelectedTangentLinear();
		void SetSelectedTangentSmooth();
		void SetSelectedTangentStep();

	private:
		struct CurveDocument : WorkbenchDraft::Document
		{
			int Selected = 0;
			float Preview = 0.5f;
			float Left = -0.2f, Right = 1.2f, Bottom = -0.2f, Top = 1.2f;
			bool HasView = false;
		};
		std::map<std::string, CurveDocument> m_Documents;
		std::string m_Key = "@untitled.wcurve";
		bool m_Changed = false, m_ReadOnly = false;
		void Capture(bool dragging = false);
		void Activate(const std::string& key, CubicBezierCurve next);
		bool SaveDocument(std::string key, std::string& error);
		void UpdateTitle();
		float TimeToScreenX(float t, const Wui::WuiRect& r) const;
		float ValueToScreenY(float v, const Wui::WuiRect& r) const;
		float ScreenXToTime(float sx, const Wui::WuiRect& r) const;
		float ScreenYToValue(float sy, const Wui::WuiRect& r) const;

	private:
		CubicBezierCurve m_Curve;
		int m_SelectedKeyframeIndex = 0;
		float m_PreviewT = 0.5f;
		float m_EvaluatedValue = 0.5f;
		std::vector<std::string> m_TangentModeComboOptions;
		std::vector<std::string> m_ExtrapComboOptions;

		float m_ViewMinTime = -0.2f;
		float m_ViewMaxTime = 1.2f;
		float m_ViewMinValue = -0.2f;
		float m_ViewMaxValue = 1.2f;

		int m_HoveredKeyframeIndex = -1;
		bool m_HoveredInHandle = false;
		bool m_HoveredOutHandle = false;
		bool m_SnapToGrid = false;
		float m_SnapTimeStep = 0.05f;
		float m_SnapValStep = 0.05f;

		bool m_IsPlaying = false;
		float m_PlaySpeed = 1.0f;

		bool m_IsPanning = false;
		glm::vec2 m_PanStartMouse { 0.0f, 0.0f };
		float m_PanStartMinTime = 0.0f;
		float m_PanStartMaxTime = 0.0f;
		float m_PanStartMinValue = 0.0f;
		float m_PanStartMaxValue = 0.0f;

		bool m_IsDraggingKeyframe = false;
		bool m_IsDraggingInHandle = false;
		bool m_IsDraggingOutHandle = false;
		glm::vec2 m_DragStartMouse { 0.0f, 0.0f };
		float m_DragKeyframeStartTime = 0.0f;
		float m_DragKeyframeStartVal = 0.0f;

		glm::vec2 m_ContextMenuPos { 0.0f, 0.0f };
		float m_ContextMenuTime = 0.0f;
		float m_ContextMenuValue = 0.0f;
		bool m_ContextMenuOnKeyframe = false;

		std::string m_LoadedPath;
		std::string m_Title = "Curve Editor - [Untitled]";
		std::string m_StatusFeedback;
		bool m_IsDirty = false;
	};
}
