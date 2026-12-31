#include "MaterialEditorPanel_Internal.h"
#include "World/Renderer/ShaderUtils.h"

namespace World
{

using namespace MaterialEditorPanelDetail;

namespace
{
	constexpr float kPreviewFov = 35.0f;
	// Shared with Renderer3D_Solid and the generated material surface shader.
	constexpr uint32_t kPreviewDisplayShift = 28u;
	constexpr uint32_t kPreviewPass = 1u << 30u;
}


void MaterialEditorPanel::ReleaseGpuResources(PreviewView& view, bool defer, bool keepId)
	{
		if (defer && view.Gpu.Device)
			Renderer::QueueRelease([retired = std::move(view.Gpu)]() {});
		view.Gpu = PreviewGpu {};
		if (!keepId && view.TextureId)
		{
			auto& registry = Wui::WuiTextureRegistry::Get();
			if (view.RegistryGeneration == registry.Generation())
				registry.Update(view.TextureId, nullptr);
			view.TextureId = 0;
		}
		view.RenderedMaterial.reset();
		view.Dirty = true;
		view.Orbiting = false;
	}

void MaterialEditorPanel::ReleaseAllPreviews(bool defer)
	{
		ReleaseGpuResources(m_CurrentView, defer);
		ReleaseGpuResources(m_BaseView, defer);
		// These are private snapshots. The renderer otherwise keeps a strong
		// mesh reference even after the document and its views are gone.
		Renderer3D::PurgeMeshGpu(m_PreviewModel.MeshAsset.get());
		for (const auto* mesh : { m_CheckLightMesh.get(), m_CheckDarkMesh.get(), m_WireMesh.get(), m_NormalMesh.get() })
			Renderer3D::PurgeMeshGpu(mesh);
		for (auto& entry : m_PreviewSurfaces)
			entry.second.Checked = false;
		m_Orbiting = false;
	}

bool MaterialEditorPanel::EnsurePreviewGradient(PreviewGpu& gpu)
{
	if (gpu.GradientPipeline)
		return true;
	const auto device = Renderer::GetDevice();
	if (!device || !gpu.Pass) return false;

	// The studio must be behind every sample before alpha/additive blending.
	// Preview_Line is a pass-through vertex-colour shader, independent of the
	// studio light rig. Only attachment 0 is written, with no depth writes.
	Rhi::ShaderStageSource vs, ps;
	std::string error;
	const char* path = "assets/shaders/Preview_Line.slang";
	if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, path, "VSMain", "vs_6_0", vs, &error)
		|| !ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, path, "PSMain", "ps_6_0", ps, &error))
	{
		WLD_CORE_WARN("[material-ui] preview gradient shader unavailable: {0}", error);
		return false;
	}
	Rhi::ShaderDesc shader;
	shader.DebugName = "Material.Preview.GradientShader";
	shader.Stages.push_back(std::move(vs));
	shader.Stages.push_back(std::move(ps));
	Rhi::PipelineDesc desc;
	desc.Shader = device->CreateShader(shader);
	if (!desc.Shader) return false;
	desc.RenderPass = gpu.Pass;
	desc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout() };
	desc.Samples = static_cast<Rhi::SampleCount>(gpu.Samples);
	desc.Cull = Rhi::CullMode::None;
	desc.DepthStencil.DepthTest = desc.DepthStencil.DepthWrite = false;
	desc.Blends.resize(4);
	for (size_t i = 1; i < desc.Blends.size(); ++i)
		desc.Blends[i].ColorWriteMask = 0;

	struct Vertex { glm::vec3 Position; glm::vec4 Color; };
	desc.VertexBindings = { { 0, sizeof(Vertex), false } };
	desc.VertexAttributes = {
		{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, offsetof(Vertex, Position) },
		{ 1, 0, Rhi::Format::R32G32B32A32_SFLOAT, offsetof(Vertex, Color) }
	};
	desc.DebugName = "Material.Preview.Gradient";
	auto pipeline = device->CreatePipeline(desc);
	if (!pipeline) return false;

	// Both offscreen backends are sampled with the upper edge at v = 1.
	const glm::vec3 studio { kStudioBackdrop.R, kStudioBackdrop.G, kStudioBackdrop.B };
	const glm::vec4 top(studio * 1.5f, 1.0f), bottom(studio * 0.5f, 1.0f);
	const Vertex vertices[] = {
		{ { -1, -1, 0 }, bottom }, { { 1, -1, 0 }, bottom }, { { 1, 1, 0 }, top },
		{ { -1, -1, 0 }, bottom }, { { 1, 1, 0 }, top }, { { -1, 1, 0 }, top }
	};
	Rhi::BufferDesc buffer;
	buffer.DebugName = "Material.Preview.GradientVertices";
	buffer.Size = sizeof(vertices);
	buffer.Usage = Rhi::BufferUsageVertex;
	buffer.InitialData = vertices;
	auto vertexBuffer = device->CreateBuffer(buffer);
	const glm::mat4 identity(1.0f);
	buffer.DebugName = "Material.Preview.GradientCamera";
	buffer.Size = sizeof(identity);
	buffer.Usage = Rhi::BufferUsageUniform;
	buffer.InitialData = &identity;
	auto camera = device->CreateBuffer(buffer);
	auto set = device->CreateDescriptorSet(Renderer::GetGlobalDescriptorSetLayout());
	if (!vertexBuffer || !camera || !set) return false;
	Rhi::DescriptorWrite write;
	write.Binding = 0;
	write.Type = Rhi::DescriptorType::UniformBuffer;
	write.Buffer = camera;
	set->Update({ write });
	gpu.GradientSet = std::move(set);
	gpu.GradientCamera = std::move(camera);
	gpu.GradientVertices = std::move(vertexBuffer);
	gpu.GradientPipeline = std::move(pipeline);
	return true;
}

void MaterialEditorPanel::EnsureGpuResources(PreviewView& view)
	{
		const auto device = Renderer::GetDevice();
		if (!device)
			return;
		auto& gpu = view.Gpu;
		const auto samples = static_cast<uint32_t>(RenderSettings::Msaa());
		if (gpu.Device == device.get() && gpu.Framebuffer && gpu.Samples == samples
			&& gpu.Width == view.TargetW && gpu.Height == view.TargetH)
			return;
		// The immutable gradient resources don't depend on the target extent.
		// A resize with the same samples keeps a compatible render pass.
		PreviewGpu retained;
		if (gpu.Device == device.get() && gpu.Samples == samples)
		{
			retained.GradientPipeline = gpu.GradientPipeline;
			retained.GradientSet = gpu.GradientSet;
			retained.GradientCamera = gpu.GradientCamera;
			retained.GradientVertices = gpu.GradientVertices;
		}
		ReleaseGpuResources(view, true, true);
		gpu = std::move(retained);
		gpu.Device = device.get();
		gpu.Width = view.TargetW;
		gpu.Height = view.TargetH;
		gpu.Samples = samples;
		const Rhi::SampleCount previewSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
		const bool multisampled = previewSamples != Rhi::SampleCount::Count1;

		Rhi::TextureDesc colorDesc;
		colorDesc.Type = Rhi::TextureType::Texture2D;
		colorDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		colorDesc.Extent = { view.TargetW, view.TargetH, 1 };
		colorDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled | Rhi::TextureUsageTransferSrc;
		colorDesc.DebugName = "Material.Preview.Color";
		gpu.Color = device->CreateTexture(colorDesc);

		Rhi::TextureDesc depthDesc = colorDesc;
		depthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
		depthDesc.DebugName = "Material.Preview.Depth";
		if (multisampled)
		{
			Rhi::TextureDesc msaaColorDesc = colorDesc;
			msaaColorDesc.Samples = previewSamples;
			msaaColorDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaColorDesc.DebugName = "Material.Preview.ColorMSAA";
			gpu.ColorMsaa = device->CreateTexture(msaaColorDesc);
			Rhi::TextureDesc msaaEntityDesc = msaaColorDesc;
			msaaEntityDesc.Format = Rhi::Format::R32_SINT;
			msaaEntityDesc.DebugName = "Material.Preview.EntityIdMSAA";
			gpu.EntityMsaa = device->CreateTexture(msaaEntityDesc);
			Rhi::TextureDesc msaaGbufferDesc = msaaColorDesc;
			msaaGbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			msaaGbufferDesc.DebugName = "Material.Preview.GBufferMSAA";
			gpu.GBufferMsaa = device->CreateTexture(msaaGbufferDesc);
			Rhi::TextureDesc msaaAlbedoDesc = msaaColorDesc;
			msaaAlbedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			msaaAlbedoDesc.DebugName = "Material.Preview.AlbedoMSAA";
			gpu.AlbedoMsaa = device->CreateTexture(msaaAlbedoDesc);
			Rhi::TextureDesc msaaDepthDesc = msaaColorDesc;
			msaaDepthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
			msaaDepthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
			msaaDepthDesc.DebugName = "Material.Preview.DepthMSAA";
			gpu.DepthMsaa = device->CreateTexture(msaaDepthDesc);
		}
		else
		{
			Rhi::TextureDesc entityDesc = colorDesc;
			entityDesc.Format = Rhi::Format::R32_SINT;
			entityDesc.Usage = Rhi::TextureUsageColorAttachment;
			entityDesc.DebugName = "Material.Preview.EntityId";
			gpu.EntityId = device->CreateTexture(entityDesc);

			Rhi::TextureDesc gbufferDesc = colorDesc;
			gbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			gbufferDesc.Usage = Rhi::TextureUsageColorAttachment;
			gbufferDesc.DebugName = "Material.Preview.GBuffer";
			gpu.GBuffer = device->CreateTexture(gbufferDesc);

			Rhi::TextureDesc albedoDesc = colorDesc;
			albedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			albedoDesc.Usage = Rhi::TextureUsageColorAttachment;
			albedoDesc.DebugName = "Material.Preview.Albedo";
			gpu.Albedo = device->CreateTexture(albedoDesc);

			gpu.Depth = device->CreateTexture(depthDesc);
		}

		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment color;
		color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		color.Samples = previewSamples;
		color.Load = Rhi::LoadOp::Clear;
		color.Store = Rhi::StoreOp::Store;
		color.InitialLayout = multisampled ? Rhi::AttachmentLayout::Undefined : Rhi::AttachmentLayout::ColorAttachment;
		color.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		color.Clear.Color = { 0.12f, 0.13f, 0.15f, 1.0f };
		Rhi::RenderPassAttachment entityId;
		entityId.Format = Rhi::Format::R32_SINT;
		entityId.Samples = previewSamples;
		entityId.Load = Rhi::LoadOp::Clear;
		entityId.Store = Rhi::StoreOp::Store;
		entityId.InitialLayout = Rhi::AttachmentLayout::Undefined;
		entityId.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		const int minusOne = -1;
		std::memcpy(&entityId.Clear.Color, &minusOne, sizeof(int));
		Rhi::RenderPassAttachment gbuffer;
		gbuffer.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		gbuffer.Samples = previewSamples;
		gbuffer.Load = Rhi::LoadOp::Clear;
		gbuffer.Store = Rhi::StoreOp::Store;
		gbuffer.InitialLayout = Rhi::AttachmentLayout::Undefined;
		gbuffer.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		gbuffer.Clear.Color = { 0.0f, 0.0f, 0.0f, -1.0f };
		Rhi::RenderPassAttachment albedo;
		albedo.Format = Rhi::Format::R8G8B8A8_UNORM;
		albedo.Samples = previewSamples;
		albedo.Load = Rhi::LoadOp::Clear;
		albedo.Store = Rhi::StoreOp::Store;
		albedo.InitialLayout = Rhi::AttachmentLayout::Undefined;
		albedo.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		albedo.Clear.Color = { 0.0f, 0.0f, 0.0f, 0.0f };
		Rhi::RenderPassAttachment depth;
		depth.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depth.Samples = previewSamples;
		depth.Load = Rhi::LoadOp::Clear;
		depth.Store = Rhi::StoreOp::Store;
		depth.InitialLayout = Rhi::AttachmentLayout::Undefined;
		depth.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
		depth.Clear.IsDepthStencil = true;
		depth.Clear.DepthStencil.Depth = 1.0f;
		passDesc.Attachments = { color, entityId, gbuffer, albedo, depth };
		Rhi::SubpassDesc subpass;
		subpass.ColorAttachments = { { 0, Rhi::AttachmentLayout::ColorAttachment },
			{ 1, Rhi::AttachmentLayout::ColorAttachment },
			{ 2, Rhi::AttachmentLayout::ColorAttachment },
			{ 3, Rhi::AttachmentLayout::ColorAttachment } };
		subpass.DepthStencilAttachment = { 4, Rhi::AttachmentLayout::DepthStencilAttachment };
		if (multisampled)
		{
			Rhi::RenderPassAttachment colorResolve;
			colorResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			colorResolve.Samples = Rhi::SampleCount::Count1;
			colorResolve.Load = Rhi::LoadOp::DontCare;
			colorResolve.Store = Rhi::StoreOp::Store;
			colorResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			colorResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			passDesc.Attachments.push_back(colorResolve);    // 5
			subpass.ResolveAttachments = { 5, UINT32_MAX, UINT32_MAX, UINT32_MAX };
		}
		passDesc.Subpasses = { subpass };
		passDesc.DebugName = "Material.PreviewPass";
		gpu.Pass = device->CreateRenderPass(passDesc);
		if (!gpu.Pass) return;

		Rhi::FramebufferDesc framebufferDesc;
		framebufferDesc.RenderPass = gpu.Pass;
		framebufferDesc.Extent = { view.TargetW, view.TargetH };
		if (multisampled)
			framebufferDesc.Attachments = { gpu.ColorMsaa, gpu.EntityMsaa, gpu.GBufferMsaa,
				gpu.AlbedoMsaa, gpu.DepthMsaa, gpu.Color };
		else
			framebufferDesc.Attachments = { gpu.Color, gpu.EntityId, gpu.GBuffer,
				gpu.Albedo, gpu.Depth };
		if (std::any_of(framebufferDesc.Attachments.begin(), framebufferDesc.Attachments.end(),
			[](const auto& texture) { return !texture; }))
			return;
		framebufferDesc.DebugName = "Material.PreviewFramebuffer";
		gpu.Framebuffer = device->CreateFramebuffer(framebufferDesc);
		if (!gpu.Framebuffer) return;


		Rhi::BufferDesc cameraDesc;
		cameraDesc.Size = sizeof(glm::mat4);
		cameraDesc.Usage = Rhi::BufferUsageUniform;
		cameraDesc.Memory = Rhi::MemoryHint::HostVisible;
		cameraDesc.DebugName = "Material.Preview.Camera";
		Rhi::BufferDesc lightDesc = cameraDesc;
		lightDesc.Size = sizeof(LightUniforms);
		lightDesc.DebugName = "Material.Preview.Light";
		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
		{
			auto& frame = gpu.Frames[slot];
			frame.Commands = device->CreateCommandBuffer("Material.Preview#" + std::to_string(slot));
			frame.Camera = device->CreateBuffer(cameraDesc);
			// A model can alternate between selected and original slots in
			// depth order. Never rewrite a previously bound buffer in-place.
			const auto makeSet = [&](auto& lights, auto& set)
			{
				lights = device->CreateBuffer(lightDesc);
				set = device->CreateDescriptorSet(Renderer::GetGlobalDescriptorSetLayout());
				if (!lights || !set) return false;
				auto writes = Renderer3D::MakeGlobalLightingWrites(lights);
				Rhi::DescriptorWrite camera;
				camera.Binding = 0;
				camera.Type = Rhi::DescriptorType::UniformBuffer;
				camera.Buffer = frame.Camera;
				writes.push_back(camera);
				set->Update(writes);
				return true;
			};
			if (!frame.Commands || !frame.Camera || !makeSet(frame.Lights, frame.Set)
				|| !makeSet(frame.LitLights, frame.LitSet))
			{
				ReleaseGpuResources(view, true);
				return;
			}
		}
	}


const Ref<Mesh>& MaterialEditorPanel::PreviewMeshFor(PreviewMesh kind){
		static Ref<Mesh> s_SharedPreviewMeshes[3];
		const int index = std::clamp(static_cast<int>(kind), 0, 2);
		if (!s_SharedPreviewMeshes[index])
		{
			switch (static_cast<PreviewMesh>(index))
			{
				case PreviewMesh::Cube:
					s_SharedPreviewMeshes[index] = Mesh::CreateUnitCube(1.7f);
					break;
				case PreviewMesh::Plane:
					s_SharedPreviewMeshes[index] = Mesh::CreateUnitPlane(1.8f);
					break;
				case PreviewMesh::Sphere:
				default:
					s_SharedPreviewMeshes[index] = Mesh::CreateUnitSphere(2.0f, 48, 24);
					break;
			}
		}
		m_PreviewMeshes[index] = s_SharedPreviewMeshes[index];
		return m_PreviewMeshes[index];
	}


void MaterialEditorPanel::BuildDerivedMeshes(){
		const bool checker = m_ShowUvChecker && m_PreviewDisplay == PreviewDisplay::Lit;
		if (!checker && !m_ShowWireframe && !m_ShowNormals)
			return;
		const int index = std::clamp(static_cast<int>(m_PreviewMesh), 0, 2);
		if (m_DerivedMeshFor != index)
		{
			for (const auto* mesh : { m_CheckLightMesh.get(), m_CheckDarkMesh.get(), m_WireMesh.get(), m_NormalMesh.get() })
				Renderer3D::PurgeMeshGpu(mesh);
			m_CheckLightMesh = nullptr;
			m_CheckDarkMesh = nullptr;
			m_WireMesh = nullptr;
			m_NormalMesh = nullptr;
			m_DerivedMeshFor = index;
		}
		const Ref<Mesh>& source = PreviewMeshFor(m_PreviewMesh);
		if (!source)
			return;
		const float radius = std::max(0.2f, source->GetBounds().GetRadius());
		if (checker && (!m_CheckLightMesh || !m_CheckDarkMesh))
			BuildCheckerMeshes(*source, &m_CheckLightMesh, &m_CheckDarkMesh);
		if (m_ShowWireframe && !m_WireMesh)
			m_WireMesh = BuildWireMesh(*source, radius * 0.016f, radius * 0.0025f);
		if (m_ShowNormals && !m_NormalMesh)
			m_NormalMesh = BuildNormalMesh(*source, radius * 0.25f, radius * 0.012f, radius * 0.004f);
	}


void MaterialEditorPanel::EnsureOverrideMaterials(){
		if (!m_OverrideLight)
		{
			m_OverrideLight = MaterialLibrary::Get().CreateDefault("Material Preview Cell");
			m_OverrideLight->SetBaseColor({ 0.87f, 0.87f, 0.87f, 1.0f });
			m_OverrideLight->SetRoughness(0.95f);
			m_OverrideLight->SetDoubleSided(true);
		}
		if (!m_OverrideDark)
		{
			m_OverrideDark = MaterialLibrary::Get().CreateDefault("Material Preview Cell Dark");
			m_OverrideDark->SetBaseColor({ 0.18f, 0.20f, 0.24f, 1.0f });
			m_OverrideDark->SetRoughness(0.95f);
			m_OverrideDark->SetDoubleSided(true);
		}
		if (!m_OverrideWire)
		{
			m_OverrideWire = MaterialLibrary::Get().CreateDefault("Material Preview Wire");
			m_OverrideWire->SetBaseColor({ 1.0f, 0.62f, 0.18f, 1.0f });
			m_OverrideWire->SetRoughness(1.0f);
			m_OverrideWire->SetDoubleSided(true);
		}
		if (!m_OverrideNormal)
		{
			m_OverrideNormal = MaterialLibrary::Get().CreateDefault("Material Preview Normals");
			m_OverrideNormal->SetBaseColor({ 0.25f, 0.82f, 1.0f, 1.0f });
			m_OverrideNormal->SetRoughness(1.0f);
			m_OverrideNormal->SetDoubleSided(true);
		}
	}


void MaterialEditorPanel::UpdatePreviewTargetSize(PreviewView& state, const Wui::WuiRect& view){
		const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		const float pixelW = std::max(1.0f, view.W * uiScale);
		const float pixelH = std::max(1.0f, view.H * uiScale);
		const float longSide = std::max(pixelW, pixelH);
		float clampScale = 1.0f;
		if (longSide > kPreviewTargetMaxSide)
			clampScale = kPreviewTargetMaxSide / longSide;
		else if (longSide < kPreviewTargetMinSide)
			clampScale = kPreviewTargetMinSide / longSide;
		const uint32_t targetW = static_cast<uint32_t>(std::max(1.0f, std::round(pixelW * clampScale)));
		const uint32_t targetH = static_cast<uint32_t>(std::max(1.0f, std::round(pixelH * clampScale)));
		if (targetW == state.TargetW && targetH == state.TargetH)
			return;
		const float oldAspect = static_cast<float>(state.TargetW) / state.TargetH;
		state.TargetW = targetW;
		state.TargetH = targetH;
		if (std::abs(oldAspect - static_cast<float>(targetW) / targetH) > 0.001f)
		{
			const float zoom = state.Camera.FocusDistance > 0.0f
				? state.Camera.Distance / state.Camera.FocusDistance : 1.0f;
			FramePreview(state);
			state.Camera.Distance = std::clamp(state.Camera.FocusDistance * zoom, state.Camera.Minimum, state.Camera.Maximum);
		}
		WLD_CORE_INFO("[material-ui] preview target {0}x{1} (view {2:.0f}x{3:.0f} design, uiScale={4:.2f})",
			state.TargetW, state.TargetH, view.W, view.H, uiScale);
	}


uint64_t MaterialEditorPanel::RenderPreview(PreviewView& state, const Ref<Material>& material, const PreviewLight& light)
	{
		const bool primary = &state == &m_CurrentView;
		const bool projectModel = !m_PreviewModel.Path.empty();
		if (!material || !Renderer::GetDevice() || (projectModel && !m_PreviewModel.MeshAsset))
			return 0;
		EnsureGpuResources(state);
		auto& gpu = state.Gpu;
		auto& frame = gpu.Frames[Renderer::FrameSlot() % Renderer::FramesInFlight];
		const auto& command = frame.Commands;
		if (!gpu.Framebuffer || !frame.Set || !command)
			return 0;

		auto& registry = Wui::WuiTextureRegistry::Get();
		if (state.RegistryGeneration != registry.Generation())
		{
			state.TextureId = 0;
			state.RegistryGeneration = registry.Generation();
		}
		auto& textures = TextureLibrary::Get();
		const bool invalidated = state.TextureVersion != textures.InvalidationVersion();
		const bool capture = primary && (!m_PendingPreviewCapture.empty()
			|| std::getenv("WLD_PREVIEW_TEX_CAPTURE") || std::getenv("WLD_MATERIAL_SWITCH_TEXTURE"));
		const uint32_t revision = material->GetRevision();
		const uint64_t version = MaterialSurfaceRuntime::PublishedVersion(material->SurfaceKey());
		const auto& camera = state.Camera;
		const bool diagnostic = m_PreviewDisplay != PreviewDisplay::Lit;
		const bool checker = !projectModel && !diagnostic && m_ShowUvChecker;
		const bool wire = !projectModel && m_ShowWireframe;
		const bool normals = !projectModel && m_ShowNormals;
		const bool materialChanged = state.Dirty || !state.TextureId
			|| state.RenderedMaterial != material || state.RenderedRevision != revision
			|| state.RenderedSurfaceVersion != version || state.RenderedChecker != checker;
		const bool changed = materialChanged
			|| state.RenderedCamera.Yaw != camera.Yaw || state.RenderedCamera.Pitch != camera.Pitch
			|| state.RenderedCamera.Distance != camera.Distance
			|| state.RenderedMesh != static_cast<int>(m_PreviewMesh)
			|| state.RenderedBackground != m_PreviewBackground
			|| state.RenderedDisplay != m_PreviewDisplay
			|| state.RenderedLight.Preset != light.Preset || state.RenderedLight.Intensity != light.Intensity
			|| state.RenderedLight.Azimuth != light.Azimuth || state.RenderedLight.Elevation != light.Elevation
			|| state.RenderedWire != wire || state.RenderedNormals != normals;
		if (!changed && !capture && !invalidated && !state.AwaitingTextures)
			return state.TextureId;
		// Layout probes can request the same view twice before the frame fence.
		if (frame.Submitted == Renderer::FrameNumber())
			return state.TextureId;
		const bool nonBlockingPreview = m_PendingPreviewCapture.empty()
			&& std::getenv("WLD_HEADLESS") == nullptr
			&& std::getenv("WLD_CAPTURE_PREVIEW") == nullptr;
		// Watch this view's inputs, not the global number of outstanding
		// uploads. Another document can enqueue a new image on the same
		// frame that one of our white placeholders becomes ready.
		size_t pending = 0;
		bool touched = false;
		if (!checker && (materialChanged || invalidated || state.AwaitingTextures))
		{
			const auto inspect = [&](const std::string& path, bool srgb)
			{
				if (path.empty()) return;
				if (invalidated && textures.InvalidatedSince(path, state.TextureVersion))
					touched = true;
				if (!nonBlockingPreview) return;
				bool waiting = false;
				textures.GetOrRequestAsync(path, srgb, &waiting);
				if (waiting) ++pending;
			};
			const auto inspectMaterial = [&](const Ref<Material>& mat, uint64_t surfaceVersion)
			{
				if (!mat) return;
				const auto& desc = mat->GetDesc();
				inspect(desc.AlbedoTexture, true);
				inspect(desc.NormalTexture, false);
				// Mirror PrepareMaterialSet's built-in vs. reflected texture bindings.
				if (surfaceVersion)
				{
					for (const auto& parameter : mat->Params())
						if (IsTextureParamType(parameter.Type))
							inspect(mat->ResolvedParamValue(parameter.Name), true);
				}
				else
				{
					inspect(desc.MetallicRoughnessTexture, false);
					inspect(desc.OcclusionTexture, false);
					inspect(desc.EmissiveTexture, true);
					inspect(desc.HeightTexture, false);
					inspect(desc.WrinkleNormalTexture, false);
				}
			};
			if (!projectModel || m_PreviewModel.Slot != -2)
				inspectMaterial(material, version);
			if (projectModel && m_PreviewModel.Slot != -1)
				for (size_t i = 0; i < m_PreviewModel.Materials.size(); ++i)
					if (static_cast<int>(i) != m_PreviewModel.Slot)
						inspectMaterial(m_PreviewModel.Materials[i], m_PreviewModel.Versions[i]);
		}
		state.TextureVersion = textures.InvalidationVersion();
		if (!changed && !capture && !touched && pending == state.LastPending)
			return state.TextureId;
		if (checker || wire || normals)
		{
			EnsureOverrideMaterials();
			BuildDerivedMeshes();
		}

		const float distance = camera.Distance;
		const glm::vec3 eye {
			distance * std::cos(camera.Pitch) * std::sin(camera.Yaw),
			distance * std::sin(camera.Pitch),
			distance * std::cos(camera.Pitch) * std::cos(camera.Yaw) };
		const glm::mat4 view = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const float aspect = static_cast<float>(state.TargetW) / state.TargetH;
		const glm::mat4 projection = glm::perspective(glm::radians(kPreviewFov), aspect,
			distance * 0.01f, distance + camera.Maximum);
		const glm::mat4 viewProjection = AdaptViewProjectionForOffscreen(projection * view, ShaderBackendIsVulkan());
		frame.Camera->SetData(&viewProjection, sizeof(viewProjection));
		auto lights = BuildPreviewLightUniforms(static_cast<int>(light.Preset),
			light.Intensity, light.Azimuth, light.Elevation);
		lights.CameraPositionAO = glm::vec4(eye, lights.CameraPositionAO.w);
		// MakeGlobalLightingWrites binds the default SSBO at 12. These lights
		// are in this view's UBO at 2, so keep only the depth convention and
		// discard the scene's dynamic count [16..24] and cascade debug bit.
		lights.LightCounts.z = (lights.LightCounts.z & 1u) | kPreviewPass;
		if (diagnostic)
		{
			frame.LitLights->SetData(&lights, sizeof(lights));
			lights.LightCounts.z |= static_cast<uint32_t>(m_PreviewDisplay) << kPreviewDisplayShift;
		}
		frame.Lights->SetData(&lights, sizeof(lights));
		std::vector<Rhi::ClearValue> clears(5);
		const bool gradientBackground = m_PreviewBackground == PreviewBackground::Gradient;
		if (gradientBackground && !EnsurePreviewGradient(gpu))
			return 0;
		clears[0].Color = { kStudioBackdrop.R, kStudioBackdrop.G, kStudioBackdrop.B, kStudioBackdrop.A };
		const int minusOne = -1;
		std::memcpy(&clears[1].Color, &minusOne, sizeof(int));
		clears[2].Color = { 0.0f, 0.0f, 0.0f, -1.0f };
		clears[3].Color = { 0.0f, 0.0f, 0.0f, 0.0f };
		clears[4].IsDepthStencil = true;
		clears[4].DepthStencil.Depth = 1.0f;

		command->Begin();
		// WUI samples this same image between submissions. Make both directions
		// explicit for the single-sample target and for the MSAA resolve image.
		Rhi::ResourceBarrier output;
		output.Texture = gpu.Color;
		output.Before = state.RenderedMaterial ? Rhi::ResourceState::ShaderReadOnly : Rhi::ResourceState::Undefined;
		output.After = Rhi::ResourceState::ColorAttachment;
		command->PipelineBarrier({ output });
		command->BeginRenderPass(gpu.Pass, gpu.Framebuffer, clears);
		command->SetViewport({ 0, 0, static_cast<float>(state.TargetW),
			static_cast<float>(state.TargetH) });
		command->SetScissor({ 0, 0, state.TargetW, state.TargetH });
		if (gradientBackground)
		{
			command->BindPipeline(gpu.GradientPipeline);
			command->BindDescriptorSet(gpu.GradientSet, 0);
			command->BindVertexBuffer(0, gpu.GradientVertices);
			command->Draw(6);
		}
		Renderer3D::SetNonBlockingTextures(nonBlockingPreview);
		Renderer3D::BeginScene(viewProjection, command);
		const uint32_t span = projectModel ? static_cast<uint32_t>(m_PreviewModel.Parts.size()) : 5;
		const uint32_t slotBase = Renderer3D::ReserveSlotBase(
			static_cast<uint32_t>(Wui::HashId(m_PanelId.c_str()) ^ (primary ? 0x9E37u : 0x7F4Au)), span);
		state.SubmitFailed = false;
		if (projectModel)
			state.SubmitFailed = !SubmitPreviewModel(material, slotBase, eye, frame);
		else
		{
			const glm::mat4 identity { 1.0f };
			const auto draw = [&](uint32_t offset, const Ref<Mesh>& mesh, const Ref<Material>& mat)
			{
				if (Renderer3D::SubmitAtSlot(slotBase + offset, mesh, mat, identity, -1) == UINT32_MAX)
					state.SubmitFailed = true;
			};
			const bool litHelpers = diagnostic && (wire || normals);
			command->BindDescriptorSet(litHelpers ? frame.LitSet : frame.Set, 0);
			if (checker)
			{
				draw(1, m_CheckLightMesh, m_OverrideLight);
				draw(2, m_CheckDarkMesh, m_OverrideDark);
			}
			if (wire) draw(3, m_WireMesh, m_OverrideWire);
			if (normals) draw(4, m_NormalMesh, m_OverrideNormal);
			if (litHelpers) command->BindDescriptorSet(frame.Set, 0);
			if (!checker) draw(0, PreviewMeshFor(m_PreviewMesh), material);
		}
		if (const char* switchTo = std::getenv("WLD_MATERIAL_SWITCH_TEXTURE"); primary && switchTo)
		{
			const char* targetPanel = std::getenv("WLD_MATERIAL_SWITCH_PANEL");
			const bool matchesPanel = targetPanel == nullptr || *targetPanel == 0 || m_PanelId == targetPanel;
			if (matchesPanel)
			{
				static int switchCountdown = 30;
				if (switchCountdown > 0 && --switchCountdown == 0)
				{
					m_Material->SetAlbedoTexture(switchTo);
					WLD_CORE_INFO("[material-ui] diag switch albedo -> '{0}' panel='{1}' rev={2}",
						switchTo, m_PanelId, m_Material->GetRevision());
				}
			}
		}
		Renderer3D::EndScene();
		command->EndRenderPass();
		output.Before = Rhi::ResourceState::ColorAttachment;
		output.After = Rhi::ResourceState::ShaderReadOnly;
		command->PipelineBarrier({ output });
		command->End();
		const bool checkGlErrors = std::getenv("WLD_GL_ERRORS") != nullptr;
		if (checkGlErrors)
			Renderer::DrainGLErrors("preview-before-submit");
		Renderer::SubmitScene(command, gpu.Color);
		if (checkGlErrors)
			Renderer::DrainGLErrors("preview-after-submit");
		if (primary && !m_PendingPreviewCapture.empty())
		{
			if (Renderer::CaptureTexture(m_PendingPreviewCapture, gpu.Color,
				state.TargetW, state.TargetH))
				WLD_CORE_INFO("[ai] preview capture written: {0}", m_PendingPreviewCapture);
			m_PendingPreviewCapture.clear();
		}
		frame.Submitted = Renderer::FrameNumber();
		if (primary)
			CapturePreviewTextureSequence(state);
		if (state.TextureId == 0)
			state.TextureId = registry.Register(gpu.Color);
		else
			registry.Update(state.TextureId, gpu.Color);
		state.Dirty = state.SubmitFailed;
		state.RenderedMaterial = material;
		state.RenderedRevision = revision;
		state.RenderedSurfaceVersion = version;
		state.RenderedCamera = camera;
		state.RenderedLight = light;
		state.RenderedMesh = static_cast<int>(m_PreviewMesh);
		state.RenderedBackground = m_PreviewBackground;
		state.RenderedDisplay = m_PreviewDisplay;
		state.RenderedWire = wire;
		state.RenderedNormals = normals;
		state.RenderedChecker = checker;
		state.LastPending = pending;
		state.AwaitingTextures = pending != 0;
		// AssetThumbnailRenderer reads saved material data. Publishing this live
		// texture would let a draft, local override or parent preview leak into it.
		return state.TextureId;
	}

void MaterialEditorPanel::CapturePreviewTextureSequence(const PreviewView& state){
		const char* dir = std::getenv("WLD_PREVIEW_TEX_CAPTURE");
		if (!dir || !*dir)
			return;
		static const int every = std::getenv("WLD_SCREEN_CAPTURE_EVERY")
			? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_EVERY")) : 1;
		static const int start = std::getenv("WLD_SCREEN_CAPTURE_START")
			? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_START")) : 0;
		static const int count = std::getenv("WLD_SCREEN_CAPTURE_COUNT")
			? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_COUNT")) : 60;
		const int step = every > 0 ? every : 1;
		++m_PreviewCaptureFrame;
		if (m_PreviewCaptureFrame < start || m_PreviewCaptureWritten >= count
			|| (m_PreviewCaptureFrame - start) % step != 0)
			return;
		std::string stem;
		for (char c : m_PanelId)
			stem += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
		const std::string path = std::string(dir) + "/preview-" + stem + "-"
			+ std::to_string(m_PreviewCaptureWritten) + ".ppm";
		Renderer::CaptureTexture(path, state.Gpu.Color, state.TargetW, state.TargetH);
		++m_PreviewCaptureWritten;
	}


void MaterialEditorPanel::SaveCurrent(PanelHost& host)
	{
		SaveAssetDocument(host);
	}

void MaterialEditorPanel::FramePreview()
	{
		FramePreview(m_CurrentView);
		FramePreview(m_BaseView);
	}

void MaterialEditorPanel::FramePreview(PreviewView& view)
	{
		const bool model = m_PreviewModel.MeshAsset != nullptr;
		const auto& bounds = model ? m_PreviewModel.Bounds : PreviewMeshFor(m_PreviewMesh)->GetBounds();
		const auto half = bounds.GetExtents();
		// MeshBounds::GetRadius is the AABB half diagonal. For the sphere use
		// its true radius, and fit the tangent ray with room around the silhouette.
		const float radius = std::max(1.0e-5f, (!model && m_PreviewMesh == PreviewMesh::Sphere)
			? std::max({ half.x, half.y, half.z }) : glm::length(half));
		const float aspect = static_cast<float>(view.TargetW) / view.TargetH;
		const float limit = std::atan(std::tan(glm::radians(kPreviewFov) * 0.5f) * std::min(aspect, 1.0f) * 0.84f);
		auto& camera = view.Camera;
		camera.FocusDistance = radius / std::sin(limit);
		camera.Minimum = radius * 0.6f;
		camera.Maximum = std::max(radius * 30.0f, camera.FocusDistance * 2.0f);
		camera.Distance = camera.FocusDistance;
	}

void MaterialEditorPanel::RevealMaterialOnDisk(){
		if (m_Path.empty())
		{
			m_Status = Wui::Tr("panel.material.status.reveal_failed",
				"Reveal failed: this material has never been saved to disk");
			m_StatusIsError = true;
			return;
		}
		const std::filesystem::path diskPath = ContentRootPath() / m_Path;
		std::error_code ec;
		const bool exists = std::filesystem::exists(diskPath, ec);
		if (!exists)
		{
			m_Status = Wui::Tr("panel.material.status.reveal_missing",
				"Reveal failed: the .wmat is not on disk yet (save it first)");
			m_StatusIsError = true;
			return;
		}
#ifdef _WIN32
		const std::wstring parameters = L"/select,\"" + std::filesystem::absolute(diskPath).wstring() + L"\"";
		const HINSTANCE result = ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(),
			nullptr, SW_SHOWNORMAL);
		if (reinterpret_cast<intptr_t>(result) <= 32)
		{
			m_Status = Wui::Tr("panel.material.status.reveal_failed", "Reveal failed");
			m_StatusIsError = true;
			return;
		}
		m_Status = Wui::Tr("panel.material.status.revealed", "Revealed in Explorer: ") + m_Path;
		m_StatusIsError = false;
#else
		m_Status = Wui::Tr("panel.material.status.reveal_unsupported",
			"Reveal is only implemented on Windows");
		m_StatusIsError = true;
#endif
	}

}
