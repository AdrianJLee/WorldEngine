		// Shared .wmat document only. The shader editor and local scene views
		// have their own command targets and never publish these snapshots.
	public:
		const Ref<Material>& PreviewMaterial() const
		{
			return m_ParentPreview ? m_ParentPreview : m_Material;
		}
		const Ref<Material>& SavedMaterial() const { return m_SavedAsset; }
	private:
		void SaveAssetDocument(PanelHost& host);
		void DiscardAssetDocument();
		void DrawReloadModal(Wui::WuiContext& ctx, PanelHost& host);
		bool m_ReloadOpen = false;
		void SyncAssetParents();
		void RegisterAssetDraft();
		void NotifyAssetDescendants();
		static std::string DraftAssetKey(const std::string& path);
		void UnregisterAssetDraft();
		bool HasRegisteredAsset(const std::string& path) const;
		void NotePendingFieldInput();
		bool CanUndoAssignment(PanelHost& host) const;
		bool m_AssetNavigationOpen = false;
		bool m_SaveAsCopy = false;
		bool m_PreviewParentDraft = false;
		bool m_HasParentDraft = false;
		std::string m_RegisteredAsset;
		std::string m_SaveAsSource;
		uint64_t m_SaveAsSerial = 0;
		uint64_t m_AssignSceneRevision = 0;
		Entity m_AssignPressedTarget;
		uint64_t m_AssignPressedRevision = 0;
		uint64_t m_ParentPreviewSerial = 0;
		uint32_t m_ParentRevision = 0;
		uint32_t m_PublishedRevision = 0;
		Ref<Material> m_SavedAsset;
		Ref<Material> m_ParentPreview;
		std::weak_ptr<Material> m_PublishedAsset;
		std::shared_ptr<std::function<void()>> m_ParentSaved;
		std::shared_ptr<int> m_ReferenceJob;
		float m_SaveAsScroll = 0.0f;
		float m_TemplateScroll = 0.0f;
