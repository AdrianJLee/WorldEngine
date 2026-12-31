// Included in MaterialEditorPanel. A view owns its camera, render targets and
// per-flight descriptors. The two views share only the document and mesh data.
		struct PreviewLight
		{
			PreviewLighting Preset = PreviewLighting::ThreePoint;
			float Intensity = 1.0f, Azimuth = 35.0f, Elevation = 45.0f;
		};

		struct PreviewCamera
		{
			float Yaw = 0.6f, Pitch = 0.25f;
			float Distance = 0.0f, Minimum = 0.0f, Maximum = 0.0f, FocusDistance = 0.0f;
		};

		struct PreviewFrame
		{
			uint64_t Submitted = UINT64_MAX;
			Rhi::Handle<Rhi::CommandBuffer> Commands;
			Rhi::Handle<Rhi::Buffer> Camera, Lights, LitLights;
			Rhi::Handle<Rhi::DescriptorSet> Set, LitSet;
		};

		struct PreviewGpu
		{
			const void* Device = nullptr;
			uint32_t Width = 0, Height = 0, Samples = 0;
			Rhi::Handle<Rhi::RenderPass> Pass;
			Rhi::Handle<Rhi::Framebuffer> Framebuffer;
			Rhi::Handle<Rhi::Texture> Color, EntityId, GBuffer, Albedo, Depth;
			Rhi::Handle<Rhi::Texture> ColorMsaa, EntityMsaa, GBufferMsaa, AlbedoMsaa, DepthMsaa;
			Rhi::Handle<Rhi::Pipeline> GradientPipeline;
			Rhi::Handle<Rhi::Buffer> GradientVertices, GradientCamera;
			Rhi::Handle<Rhi::DescriptorSet> GradientSet;
			PreviewFrame Frames[Renderer::FramesInFlight];
		};

		struct PreviewView
		{
			PreviewCamera Camera;
			PreviewGpu Gpu;
			uint32_t TargetW = 256, TargetH = 256;
			uint64_t TextureId = 0;
			uint32_t RegistryGeneration = 0;
			bool Orbiting = false, Dirty = true, AwaitingTextures = false;
			bool SubmitFailed = false;
			glm::vec2 LastMouse { 0.0f };
			size_t LastPending = 0;
			PreviewCamera RenderedCamera;
			PreviewLight RenderedLight;
			Ref<Material> RenderedMaterial;
			uint32_t RenderedRevision = 0;
			uint64_t RenderedSurfaceVersion = 0, TextureVersion = 0;
			int RenderedMesh = -1;
			PreviewDisplay RenderedDisplay = PreviewDisplay::Lit;
			PreviewBackground RenderedBackground = PreviewBackground::Solid;
			bool RenderedWire = false, RenderedNormals = false, RenderedChecker = false;
		};

		struct PreviewPart
		{
			uint32_t Submesh = UINT32_MAX;
			int32_t Slot = -1, Skin = -1, Node = -1;
			glm::mat4 Transform { 1.0f };
		};

		struct PreviewModelLoad
		{
			uint64_t Request = 0;
			std::filesystem::path Root;
			Ref<Mesh> MeshAsset;
			std::string Error;
		};

		struct PreviewModel
		{
			std::string Path, Error, PreviousSlot;
			std::filesystem::path Root;
			bool Reloading = false;
			bool WasWhole = false;
			Ref<Mesh> MeshAsset;
			MeshBounds Bounds;
			std::vector<PreviewPart> Parts;
			std::vector<Ref<Material>> Materials;
			std::vector<uint32_t> Revisions;
			std::vector<uint64_t> Versions;
			std::vector<std::vector<glm::mat4>> Palettes;
			std::vector<glm::mat4> NodeTransforms;
			int Slot = -1, Clip = -1;
			double ClipStart = 0.0, NextCheck = 0.0;
			std::filesystem::file_time_type LastWrite {};
		};

		struct PreviewSurface
		{
			std::string Source, Error;
			std::filesystem::path Root;
			std::vector<std::filesystem::path> Dependencies;
			std::vector<std::filesystem::file_time_type> Timestamps;
			SurfaceShaderBackend Backend = SurfaceShaderBackend::VulkanSpirV;
			bool Checked = false;
			double CheckAfter = 0.0;
			std::future<SurfaceCompileResult> Job;
		};

		PreviewView m_CurrentView, m_BaseView;
		PreviewLight m_BaseLight;
		PreviewModel m_PreviewModel;
		uint64_t m_ModelRequest = 0;
		uint64_t m_ModelChoicesGeneration = UINT64_MAX;
		std::vector<std::string> m_ModelChoices;
		std::future<PreviewModelLoad> m_ModelLoad;
		std::map<std::string, PreviewSurface> m_PreviewSurfaces;
		// A link borrows the active view. Neither side's independent values are
		// overwritten until the user unlinks and edits that side again.
		struct Observation
		{
			PreviewCamera Camera;
			PreviewLight Light;
			bool Valid = false;
		};
		Observation m_IndependentBase, m_IndependentCurrent;
		PreviewDisplay m_PreviewDisplay = PreviewDisplay::Lit;
		int m_MaterialInspectorPage = 0, m_MaterialLayout = -1;
		bool m_PreviewInlineSettings = false, m_PreviewLightExpanded = true, m_PreviewCameraExpanded = true;
		bool m_PreviewSingleSide = false;
		Wui::WuiId m_ActivePreviewPopup = 0;
		unsigned m_PreviewToolMask = 0;
		bool m_StudioKeyNavigation = false;
		bool m_ResetReferenceInput = false, m_ResetLinkedInput = false, m_ResetSubjectInput = false;
		glm::vec2 m_StudioPointer {};
		int m_ShaderNarrowPage = 0, m_MaterialNarrowPage = 0;
		float m_ShaderPreviewWidth = 0.0f;
		// Per-document view preferences, in logical pixels. Zero follows the host default.
		float m_DockedParamsWidth = 0.0f, m_FloatingParamsWidth = 0.0f;
		float m_OptionsScroll = 0.0f;
		bool m_PreviewDirty = true, m_Orbiting = false;
		bool m_ComparePreview = false, m_LinkViews = true, m_BaseActive = false;
		std::string m_PendingPreviewCapture;
		int m_PreviewCaptureFrame = 0, m_PreviewCaptureWritten = 0;

		void InvalidatePreviewComparison(bool both = false);
		void TogglePreviewLink();
		void ClosePreviewTools(Wui::WuiContext&);
		void RetireMaterialControls(Wui::WuiContext&, bool cancelPointer);
		float DrawStudioTools(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&, bool scene, bool many,
			int& trialLight, int& trialDisplay, int& trialBackground);
		void DrawPreviewSettings(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&);
		void DrawMaterialBody(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&);
		bool EnsurePreviewGradient(PreviewGpu&);
		void EnsureGpuResources(PreviewView&);
		void ReleaseGpuResources(PreviewView&, bool defer, bool keepId = false);
		void ReleaseAllPreviews(bool defer);
		void CapturePreviewTextureSequence(const PreviewView&);
		void UpdatePreviewTargetSize(PreviewView&, const Wui::WuiRect&);
		void FramePreview(PreviewView&);
		void PumpPreviewSurfaces();
		void SetPreviewModel(const std::string& path, bool reloading = false);
		void UpdatePreviewModel();
		void BuildPreviewParts();
		void DrawPreviewSource(Wui::WuiContext&, const Wui::WuiRect&, const Wui::WuiTheme&);
		void DrawPreviewSlots(Wui::WuiContext&, const Wui::WuiRect&, const Wui::WuiTheme&);
		bool SubmitPreviewModel(const Ref<Material>& material, uint32_t slotBase, const glm::vec3& eye, const PreviewFrame& frame);
		uint64_t RenderPreview(PreviewView&, const Ref<Material>&, const PreviewLight&);
		void DrawPreviewImage(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&,
			PreviewView&, const Ref<Material>&, const PreviewLight&, const std::string& label);
