// Private state of one material document. The shader code editor has its own filter and scroll.
		int m_FieldFilter = 0;
		float m_UnfilteredScrollY = 0.0f;
		float m_FieldChildExtent = 0.0f;
		Wui::WuiId m_FieldPopup = 0;
		bool m_FieldIssuesOpen = false;
		bool m_FieldNamePending = false;
		bool m_FieldNumberPending = false;
		bool m_DiscardFieldDrafts = false;
		uint32_t m_FieldLocale = 0;
		float m_FieldIssueScroll = 0.0f;
		std::string m_FieldJumpGroup;
		std::string m_FieldMenuKey, m_FieldMenuGroup, m_FieldMenuPanel;
		glm::vec2 m_FieldMenuPoint { 0.0f };
		uint32_t m_FieldMenuRevision = 0;
		std::weak_ptr<Material> m_FieldMenuTarget;
		bool HasPendingFieldInput() const { return m_FieldNamePending || m_FieldNumberPending; }
		void ClearPendingFieldInput()
		{
			m_FieldNamePending = m_FieldNumberPending = false;
			m_SyncNameBuffer = m_DiscardFieldDrafts = true;
		}

		void OpenFieldMenu(Wui::WuiContext& ctx, const std::string& key, const std::string& group,
			const glm::vec2& position);
		void DrawFieldMenu(Wui::WuiContext& ctx, PanelHost& host, const std::vector<RowPlan>& fields);
		void DrawFieldIssues(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		void DrawPublicParameter(Wui::WuiContext& ctx, PanelHost& host, const RowPlan& row,
			const Wui::WuiRect& area, bool stacked);
		std::vector<RowPlan> MaterialFields(PanelHost& host) const;
		void RevertParameterGroup(Wui::WuiContext& ctx, const std::string& group,
			const std::vector<RowPlan>& fields);
