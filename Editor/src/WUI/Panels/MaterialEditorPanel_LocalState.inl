public:
		void BindLocalMaterial(PanelHost& host, const Editor::SlotTarget& target);
		bool IsLocalMaterial() const { return m_LocalHost != nullptr; }
		const Ref<Material>& LocalBaseMaterial() const { return m_LocalBase; }
		std::unique_ptr<SlotPreviewScope> BeginMainPreview(PanelHost& host, SceneRenderer* view);
		bool FinishScenePreviewFrame(PanelHost& host, bool viewportVisible);
		void EndScenePreview();
	private:
		// Only the source of a slot belongs to its binding. Editing a patch on
		// that source must neither stop the trial nor consume scene history.
		struct MaterialBinding
		{
			Entity Object;
			AssetRef Model, Base;
			PathId SlotPath;
			uint64_t ObjectId = 0;
			int32_t MeshIndex = 0, Slot = -1;
			bool Skinned = false, ExplicitSlot = false;
			bool operator==(const MaterialBinding& other) const;
		};
		static MaterialBinding RendererBinding(Entity object, bool skinned);
		static MaterialBinding SlotBinding(const Editor::SlotTarget& target);
		bool CheckAssignmentBinding(Entity selected, bool verify);
		bool SyncLocalBinding(PanelHost& host);
		bool LevelBindingValid(PanelHost& host) const;
		void CloseLevelMenu(Wui::WuiContext& ctx);
		void DrawLocalMaterial(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&);
		void DrawExtraction(Wui::WuiContext&, PanelHost&);
		bool LocalHistory(bool redo, bool apply) const;
		bool SyncLocalLayer(PanelHost& host);
		void DrawScenePreviewToggle(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&);
		bool DrawLevelPreview(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&);
		void ReleaseLevelPreview();
		void FocusLevelTarget();
		PanelHost* m_LocalHost = nullptr;
		Editor::SlotTarget m_LocalTarget, m_LevelTarget;
		MaterialBinding m_LocalBinding, m_LevelBinding, m_AssignmentBinding;
		std::vector<MaterialBinding> m_LevelOptions;
		uint64_t m_LevelMenuRevision = 0;
		Wui::WuiId m_LevelMenu = 0;
		Ref<Material> m_LocalBase;
		uint32_t m_LocalParentRevision = 0;
		std::string m_LocalSnapshot;
		uint64_t m_LocalGesture = 0;
		bool m_ExtractOpen = false;
		std::string m_ExtractName, m_ExtractError, m_ExtractSnapshot, m_ExtractParentBytes;
		Ref<Material> m_ExtractSource, m_ExtractParent;
		uint64_t m_ExtractRevision = 0;
		uint32_t m_ExtractParentRevision = 0;
		bool m_LevelPreview = false, m_LevelFloating = false;
		bool m_LevelStarting = false, m_LevelResultDrawn = false;
		Ref<SceneRenderer> m_LevelView;
		EditorCamera3D m_LevelCamera;
		glm::vec2 m_LevelMouse {};
		uint64_t m_LevelTexture = 0, m_LevelTextureGeneration = 0;
		uint32_t m_LevelWidth = 0, m_LevelHeight = 0;
		double m_LevelResizeAt = 0;
