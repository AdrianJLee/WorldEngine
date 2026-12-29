#include "MaterialEditorPanel_Internal.h"

namespace World
{

using namespace MaterialEditorPanelDetail;


bool MaterialEditorPanel::FieldForKey(const std::string& key, MaterialField* field){
		struct Entry { const char* Key; MaterialField Field; };
		static const Entry kEntries[] = {
			{ "base", MaterialField::BaseColor },
			{ "metallic", MaterialField::Metallic },
			{ "roughness", MaterialField::Roughness },
			{ "emissive", MaterialField::Emissive },
			{ "albedo", MaterialField::AlbedoTexture },
			{ "normal", MaterialField::NormalTexture },
			{ "mr_tex", MaterialField::MetallicRoughnessTexture },
			{ "occ_tex", MaterialField::OcclusionTexture },
			{ "emissive_tex", MaterialField::EmissiveTexture },
			{ "height_tex", MaterialField::HeightTexture },
			{ "occ_strength", MaterialField::OcclusionStrength },
			{ "alpha_cutoff", MaterialField::AlphaCutoff },
			{ "height_scale", MaterialField::HeightScale },
			{ "subsurface", MaterialField::Subsurface },
			{ "subsurface_color", MaterialField::SubsurfaceColor },
			{ "anisotropy", MaterialField::Anisotropy },
			{ "sheen", MaterialField::Sheen },
			{ "clearcoat", MaterialField::ClearCoat },
			{ "clearcoat_roughness", MaterialField::ClearCoatRoughness },
			{ "shading_model", MaterialField::ShadingModel },
			{ "blend", MaterialField::BlendMode },
			{ "doublesided", MaterialField::DoubleSided },
		};
		for (const Entry& entry : kEntries)
		{
			if (key == entry.Key)
			{
				if (field)
					*field = entry.Field;
				return true;
			}
		}
		return false;
	}


MaterialEditorPanel::FieldState MaterialEditorPanel::StateOfField(MaterialField field) const{
		if (!m_Material)
			return FieldState::EngineDefault;
		if (m_Material->HasOverride(field))
			return FieldState::Override;
		return m_Material->ResolvedParent() ? FieldState::Inherited : FieldState::EngineDefault;
	}


const char* MaterialEditorPanel::FieldStateName(FieldState state){
		switch (state)
		{
			case FieldState::Override: return "override";
			case FieldState::Inherited: return "inherited";
			default: return "engine-default";
		}
	}


std::string MaterialEditorPanel::FieldStateDoc(const RowPlan& row, FieldState state) const{
		if (!m_Material)
			return {};
		const std::string value = MaterialIO::FormatFieldValue(m_Material->GetDesc(), row.Field);
		if (state == FieldState::Override)
		{
			const std::string parent = m_Material->ResolvedParent()
				? m_Material->ParentPath()
				: Wui::Tr("panel.material.parent.engine", "Engine Default");
			return Wui::Tr("panel.material.field.override.doc", "Overridden here:") + " " + value
				+ "\n" + Wui::Tr("panel.material.field.override.revert",
					"Press the revert button to inherit from:") + " " + parent;
		}
		if (state == FieldState::Inherited)
			return Wui::Tr("panel.material.field.inherited.doc", "Inherited from:") + " "
				+ m_Material->ParentPath() + " = " + value;
		return Wui::Tr("panel.material.field.engine.doc", "Engine default:") + " " + value;
	}


int MaterialEditorPanel::GroupOverrideCount(const std::string& groupKey) const{
		int count = 0;
		for (int index = 0; index < kRowSpecCount; ++index)
		{
			const RowSpec& spec = kRowSpecs[index];
			if (groupKey != spec.Group || !spec.HasReset || spec.ReadOnly)
				continue;
			if (groupKey == std::string("preview"))
			{
				if (PreviewOptionModified(spec.Key))
					++count;
				continue;
			}
			if (FieldModified(spec.Key))
				++count;
		}
		return count;
	}


bool MaterialEditorPanel::PreviewOptionModified(const std::string& key) const{
		if (key == "preview.mesh")
			return m_PreviewMesh != PreviewMesh::Sphere;
		if (key == "preview.bg")
			return m_PreviewBackground != PreviewBackground::Solid;
		if (key == "preview.light")
			return m_PreviewLighting != PreviewLighting::ThreePoint;
		if (key == "preview.light.intensity")
			return m_LightIntensity != 1.0f;
		if (key == "preview.light.azimuth")
			return m_LightAzimuth != 35.0f;
		if (key == "preview.light.elevation")
			return m_LightElevation != 45.0f;
		if (key == "preview.wireframe")
			return m_ShowWireframe;
		if (key == "preview.normals")
			return m_ShowNormals;
		if (key == "preview.uvchecker")
			return m_ShowUvChecker;
		return false;
	}


void MaterialEditorPanel::SetFieldToDefault(const std::string& key){
		if (!m_Material)
			return;
		if (key == "preview.mesh")
			m_PreviewMesh = PreviewMesh::Sphere;
		else if (key == "preview.bg")
			m_PreviewBackground = PreviewBackground::Solid;
		else if (key == "preview.light")
			m_PreviewLighting = PreviewLighting::ThreePoint;
		else if (key == "preview.light.intensity")
			m_LightIntensity = 1.0f;
		else if (key == "preview.light.azimuth")
			m_LightAzimuth = 35.0f;
		else if (key == "preview.light.elevation")
			m_LightElevation = 45.0f;
		else if (key == "preview.wireframe")
			m_ShowWireframe = false;
		else if (key == "preview.normals")
			m_ShowNormals = false;
		else if (key == "preview.uvchecker")
			m_ShowUvChecker = false;
		else
		{
			MaterialField field;
			if (!FieldForKey(key, &field))
				return;
			m_Material->RevertField(field);
		}
	}


void MaterialEditorPanel::ResetAllMaterialFields(){
		if (!m_Material)
			return;
		for (uint8_t index = 0; index < static_cast<uint8_t>(MaterialField::Count); ++index)
			m_Material->RevertField(static_cast<MaterialField>(index));
		m_Status = m_Material->ParentPath().empty()
			? Wui::Tr("panel.material.status.revert_engine",
				"Reverted every parameter to the engine default (not saved yet; press Save to write the .wmat)")
			: Wui::Tr("panel.material.status.revert_parent",
				"Reverted every parameter to its parent (not saved yet; press Save to write the .wmat)");
		m_StatusIsError = false;
	}


void MaterialEditorPanel::RefreshValidation(double now){
		m_Validation.clear();
		if (!m_Material)
			return;
		const MaterialDesc& desc = m_Material->GetDesc();
		const auto checkTexture = [&](const std::string& logical, const char* field,
			const std::string& missingSource, const std::string& missingAsset,
			const std::string& assetWithoutSource)
		{
			if (logical.empty())
				return;
			const Editor::TextureRefFacts info = Editor::TextureRefFactsFor(logical);
			if (!info.InContentRoot)
			{
				m_Validation.push_back({ field, logical, "unreferenced" });
				return;
			}
			if (info.IsAsset)
			{
				if (!info.AssetExists)
				{
					m_Validation.push_back({ field, missingAsset + ": " + logical, "missing" });
					return;
				}
				if (!info.Embedded && (!info.Error.empty() || !info.SourceExists))
				{
					const std::string source = info.Source.empty()
						? Wui::Tr("panel.material.texture.ref.source_none", "(no source image)")
						: info.Source;
					std::string detail = assetWithoutSource + ": " + logical + " → " + source;
					if (info.Legacy)
						detail += " — " + Wui::Tr("panel.material.texture.warn.legacy_hint",
							"re-import the image in the editor to get a single-file asset");
					m_Validation.push_back({ field, detail, "missing-source" });
				}
				return;
			}
			if (!info.SourceExists)
				m_Validation.push_back({ field, missingSource + ": " + logical, "missing" });
		};
		checkTexture(desc.AlbedoTexture, "albedo",
			Wui::Tr("panel.material.validation.missing_albedo", "Albedo texture not found"),
			Wui::Tr("panel.material.validation.missing_albedo_asset",
				"Albedo texture asset not found"),
			Wui::Tr("panel.material.validation.missing_albedo_source",
				"Albedo texture asset has no source image"));
		checkTexture(desc.NormalTexture, "normal",
			Wui::Tr("panel.material.validation.missing_normal", "Normal texture not found"),
			Wui::Tr("panel.material.validation.missing_normal_asset",
				"Normal texture asset not found"),
			Wui::Tr("panel.material.validation.missing_normal_source",
				"Normal texture asset has no source image"));

		const auto checkRange = [&](const char* field, const char* label, float value, float minimum,
			float maximum)
		{
			if (value >= minimum && value <= maximum)
				return;
			char buffer[128] = {};
			std::snprintf(buffer, sizeof(buffer),
				Wui::Tr("panel.material.validation.range", "%s out of range [%g, %g]: %g").c_str(), label,
				static_cast<double>(minimum), static_cast<double>(maximum), static_cast<double>(value));
			m_Validation.push_back({ field, buffer, "range" });
		};
		checkRange("base", "BaseColor R", desc.BaseColor.r, 0.0f, 1.0f);
		checkRange("base", "BaseColor G", desc.BaseColor.g, 0.0f, 1.0f);
		checkRange("base", "BaseColor B", desc.BaseColor.b, 0.0f, 1.0f);
		checkRange("base", "BaseColor A", desc.BaseColor.a, 0.0f, 1.0f);
		checkRange("metallic", "Metallic", desc.Metallic, 0.0f, 1.0f);
		checkRange("roughness", "Roughness", desc.Roughness, 0.0f, 1.0f);
		checkRange("emissive", "Emissive R", desc.Emissive.r, 0.0f, 8.0f);
		checkRange("emissive", "Emissive G", desc.Emissive.g, 0.0f, 8.0f);
		checkRange("emissive", "Emissive B", desc.Emissive.b, 0.0f, 8.0f);
		m_ValidationRevision = m_Material->GetRevision();
		m_ValidationPath = m_Path;
		m_ValidationTime = now;
	}


void MaterialEditorPanel::ReleaseGpuResources(bool defer){
		if (defer)
		{
			std::array<Rhi::Handle<Rhi::CommandBuffer>, Renderer::FramesInFlight> commands {};
			for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
				commands[slot] = m_PreviewCommands[slot];
			Renderer::QueueRelease([pass = m_PreviewPass, framebuffer = m_PreviewFramebuffer,
				color = m_PreviewColor, entityId = m_PreviewEntityId, gbuffer = m_PreviewGBuffer,
				albedo = m_PreviewAlbedo, depth = m_PreviewDepth, colorMsaa = m_PreviewColorMsaa,
				entityMsaa = m_PreviewEntityMsaa, gbufferMsaa = m_PreviewGBufferMsaa,
				albedoMsaa = m_PreviewAlbedoMsaa, depthMsaa = m_PreviewDepthMsaa, commands, cameraBuffer = m_PreviewCameraBuffer,
				lightBuffer = m_PreviewLightBuffer, cameraSet = m_PreviewCameraSet]() {});
		}
		m_PreviewPass = nullptr;
		m_PreviewFramebuffer = nullptr;
		m_PreviewColor = nullptr;
		m_PreviewEntityId = nullptr;
		m_PreviewGBuffer = nullptr;
		m_PreviewAlbedo = nullptr;
		m_PreviewDepth = nullptr;
		m_PreviewColorMsaa = nullptr;
		m_PreviewEntityMsaa = nullptr;
		m_PreviewGBufferMsaa = nullptr;
		m_PreviewAlbedoMsaa = nullptr;
		m_PreviewDepthMsaa = nullptr;
		for (Rhi::Handle<Rhi::CommandBuffer>& command : m_PreviewCommands)
			command = nullptr;
		m_PreviewCameraBuffer = nullptr;
		m_PreviewLightBuffer = nullptr;
		m_PreviewCameraSet = nullptr;
		m_GpuDevice = nullptr;
		m_GpuTargetW = 0;
		m_GpuTargetH = 0;
		m_PreviewDirty = true;
		m_LightsCacheValid = false;
	}


void MaterialEditorPanel::EnsureGpuResources(){
		Rhi::Handle<Rhi::Device> device = Renderer::GetDevice();
		if (!device)
			return;
		if (m_GpuDevice == device.get() && m_PreviewFramebuffer
			&& m_GpuTargetW == m_PreviewTargetW && m_GpuTargetH == m_PreviewTargetH)
			return;
		const uint64_t registryId = m_PreviewTextureId;
		ReleaseGpuResources(/*defer*/ true);
		m_PreviewTextureId = registryId;
		m_GpuDevice = device.get();
		m_GpuTargetW = m_PreviewTargetW;
		m_GpuTargetH = m_PreviewTargetH;

		const Rhi::SampleCount previewSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
		const bool multisampled = previewSamples != Rhi::SampleCount::Count1;

		Rhi::TextureDesc colorDesc;
		colorDesc.Type = Rhi::TextureType::Texture2D;
		colorDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		colorDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH, 1 };
		colorDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		colorDesc.DebugName = "Material.Preview.Color";
		m_PreviewColor = device->CreateTexture(colorDesc);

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
			m_PreviewColorMsaa = device->CreateTexture(msaaColorDesc);
			Rhi::TextureDesc msaaEntityDesc = msaaColorDesc;
			msaaEntityDesc.Format = Rhi::Format::R32_SINT;
			msaaEntityDesc.DebugName = "Material.Preview.EntityIdMSAA";
			m_PreviewEntityMsaa = device->CreateTexture(msaaEntityDesc);
			Rhi::TextureDesc msaaGbufferDesc = msaaColorDesc;
			msaaGbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			msaaGbufferDesc.DebugName = "Material.Preview.GBufferMSAA";
			m_PreviewGBufferMsaa = device->CreateTexture(msaaGbufferDesc);
			Rhi::TextureDesc msaaAlbedoDesc = msaaColorDesc;
			msaaAlbedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			msaaAlbedoDesc.DebugName = "Material.Preview.AlbedoMSAA";
			m_PreviewAlbedoMsaa = device->CreateTexture(msaaAlbedoDesc);
			Rhi::TextureDesc msaaDepthDesc = msaaColorDesc;
			msaaDepthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
			msaaDepthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
			msaaDepthDesc.DebugName = "Material.Preview.DepthMSAA";
			m_PreviewDepthMsaa = device->CreateTexture(msaaDepthDesc);
		}
		else
		{
			Rhi::TextureDesc entityDesc = colorDesc;
			entityDesc.Format = Rhi::Format::R32_SINT;
			entityDesc.Usage = Rhi::TextureUsageColorAttachment;
			entityDesc.DebugName = "Material.Preview.EntityId";
			m_PreviewEntityId = device->CreateTexture(entityDesc);

			Rhi::TextureDesc gbufferDesc = colorDesc;
			gbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			gbufferDesc.Usage = Rhi::TextureUsageColorAttachment;
			gbufferDesc.DebugName = "Material.Preview.GBuffer";
			m_PreviewGBuffer = device->CreateTexture(gbufferDesc);

			Rhi::TextureDesc albedoDesc = colorDesc;
			albedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			albedoDesc.Usage = Rhi::TextureUsageColorAttachment;
			albedoDesc.DebugName = "Material.Preview.Albedo";
			m_PreviewAlbedo = device->CreateTexture(albedoDesc);

			m_PreviewDepth = device->CreateTexture(depthDesc);
		}

		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment color;
		color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		color.Samples = previewSamples;
		color.Load = Rhi::LoadOp::Clear;
		color.Store = Rhi::StoreOp::Store;
		color.InitialLayout = Rhi::AttachmentLayout::Undefined;
		color.FinalLayout = multisampled ? Rhi::AttachmentLayout::ColorAttachment
			: Rhi::AttachmentLayout::ShaderReadOnly;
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
			colorResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
			colorResolve.FinalLayout = Rhi::AttachmentLayout::ShaderReadOnly;
			passDesc.Attachments.push_back(colorResolve);    // 5
			subpass.ResolveAttachments = { 5, UINT32_MAX, UINT32_MAX, UINT32_MAX };
		}
		passDesc.Subpasses = { subpass };
		passDesc.DebugName = "Material.PreviewPass";
		m_PreviewPass = device->CreateRenderPass(passDesc);

		Rhi::FramebufferDesc framebufferDesc;
		framebufferDesc.RenderPass = m_PreviewPass;
		framebufferDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH };
		if (multisampled)
			framebufferDesc.Attachments = { m_PreviewColorMsaa, m_PreviewEntityMsaa, m_PreviewGBufferMsaa,
				m_PreviewAlbedoMsaa, m_PreviewDepthMsaa, m_PreviewColor };
		else
			framebufferDesc.Attachments = { m_PreviewColor, m_PreviewEntityId, m_PreviewGBuffer,
				m_PreviewAlbedo, m_PreviewDepth };
		framebufferDesc.DebugName = "Material.PreviewFramebuffer";
		m_PreviewFramebuffer = device->CreateFramebuffer(framebufferDesc);

		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
			m_PreviewCommands[slot] = device->CreateCommandBuffer("Material.Preview#" + std::to_string(slot));

		Rhi::BufferDesc cameraDesc;
		cameraDesc.Size = sizeof(glm::mat4);
		cameraDesc.Usage = Rhi::BufferUsageUniform;
		cameraDesc.Memory = Rhi::MemoryHint::HostVisible;
		cameraDesc.DebugName = "Material.Preview.Camera";
		m_PreviewCameraBuffer = device->CreateBuffer(cameraDesc);

		Rhi::BufferDesc lightDesc;
		lightDesc.Size = sizeof(LightUniforms);
		lightDesc.Usage = Rhi::BufferUsageUniform;
		lightDesc.Memory = Rhi::MemoryHint::HostVisible;
		lightDesc.DebugName = "Material.Preview.Light";
		m_PreviewLightBuffer = device->CreateBuffer(lightDesc);

		m_PreviewCameraSet = device->CreateDescriptorSet(Renderer::GetGlobalDescriptorSetLayout());
		if (m_PreviewCameraSet)
		{
			std::vector<Rhi::DescriptorWrite> writes;
			Rhi::DescriptorWrite camera;
			camera.Binding = 0;
			camera.Type = Rhi::DescriptorType::UniformBuffer;
			camera.Buffer = m_PreviewCameraBuffer;
			writes.push_back(camera);
			for (Rhi::DescriptorWrite& lighting : Renderer3D::MakeGlobalLightingWrites(m_PreviewLightBuffer))
				writes.push_back(std::move(lighting));
			m_PreviewCameraSet->Update(writes);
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
		if (!m_ShowUvChecker && !m_ShowWireframe && !m_ShowNormals)
			return;
		const int index = std::clamp(static_cast<int>(m_PreviewMesh), 0, 2);
		if (m_DerivedMeshFor != index)
		{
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
		if (m_ShowUvChecker && (!m_CheckLightMesh || !m_CheckDarkMesh))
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


void MaterialEditorPanel::UpdatePreviewTargetSize(const Wui::WuiRect& view){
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
		m_PreviewUiScale = uiScale;
		m_PreviewViewW = view.W;
		m_PreviewViewH = view.H;
		if (targetW == m_PreviewTargetW && targetH == m_PreviewTargetH)
			return;
		m_PreviewTargetW = targetW;
		m_PreviewTargetH = targetH;
		WLD_CORE_INFO("[material-ui] preview target {0}x{1} (view {2:.0f}x{3:.0f} design, uiScale={4:.2f})",
			m_PreviewTargetW, m_PreviewTargetH, view.W, view.H, uiScale);
	}


uint64_t MaterialEditorPanel::RenderPreview(){
		if (!m_Material)
			return 0;
		EnsureGpuResources();
		Rhi::Handle<Rhi::CommandBuffer>& command =
			m_PreviewCommands[Renderer::FrameSlot() % Renderer::FramesInFlight];
		const Ref<Mesh>& mesh = PreviewMeshFor(m_PreviewMesh);
		if (!m_PreviewFramebuffer || !m_PreviewCameraSet || !mesh || !command)
			return 0;

		const size_t pendingTex = TextureLibrary::Get().PendingCount();
		if (m_PreviewAwaitingTextures && pendingTex != m_LastPendingTextureCount)
		{
			m_PreviewDirty = true;
			if (pendingTex == 0)
				m_PreviewAwaitingTextures = false;
		}
		m_LastPendingTextureCount = pendingTex;

		static const bool hasCaptureEnv =
			std::getenv("WLD_PREVIEW_TEX_CAPTURE") != nullptr
			|| std::getenv("WLD_MATERIAL_SWITCH_TEXTURE") != nullptr;
		const bool forceCapture = !m_PendingPreviewCapture.empty() || hasCaptureEnv;
		const uint32_t matRev = m_Material->GetRevision();
		const void* curDevice = Renderer::GetDevice().get();
		const bool stateChanged = m_PreviewDirty
			|| m_PreviewTextureId == 0
			|| m_RenderedDevice != curDevice
			|| m_RenderedTargetW != m_PreviewTargetW
			|| m_RenderedTargetH != m_PreviewTargetH
			|| m_RenderedMaterialPtr != m_Material.get()
			|| m_RenderedMaterialRev != matRev
			|| m_RenderedShaderInstalledVersion != m_ShaderInstalledVersion
			|| m_RenderedYaw != m_OrbitYaw
			|| m_RenderedPitch != m_OrbitPitch
			|| m_RenderedDistance != m_CameraDistance
			|| m_RenderedMesh != static_cast<int>(m_PreviewMesh)
			|| m_RenderedBg != static_cast<int>(m_PreviewBackground)
			|| m_RenderedLighting != static_cast<int>(m_PreviewLighting)
			|| m_RenderedLightIntensity != m_LightIntensity
			|| m_RenderedLightAzimuth != m_LightAzimuth
			|| m_RenderedLightElevation != m_LightElevation
			|| m_RenderedWire != m_ShowWireframe
			|| m_RenderedNormals != m_ShowNormals
			|| m_RenderedUvChecker != m_ShowUvChecker;

		Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
		if (!stateChanged && !forceCapture)
		{
			if (registry.Generation() != m_UiTextureGeneration)
			{
				m_UiTextureGeneration = registry.Generation();
				registry.Update(m_PreviewTextureId, m_PreviewColor);
			}
			return m_PreviewTextureId;
		}

		if (m_ShowUvChecker || m_ShowWireframe || m_ShowNormals)
		{
			EnsureOverrideMaterials();
			BuildDerivedMeshes();
		}

		const float distance = m_CameraDistance;
		const glm::vec3 eye {
			distance * std::cos(m_OrbitPitch) * std::sin(m_OrbitYaw),
			distance * std::sin(m_OrbitPitch),
			distance * std::cos(m_OrbitPitch) * std::cos(m_OrbitYaw) };
		const glm::mat4 view = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const float aspect = m_PreviewTargetH > 0
			? static_cast<float>(m_PreviewTargetW) / static_cast<float>(m_PreviewTargetH)
			: 1.0f;
		const glm::mat4 projection = glm::perspective(glm::radians(35.0f), aspect,
			std::max(0.01f, distance * 0.01f), distance * 8.0f + 10.0f);
		const glm::mat4 viewProjection = AdaptViewProjectionForOffscreen(projection * view,
			Renderer::GetBackendName() == "vulkan");
		m_PreviewCameraBuffer->SetData(&viewProjection, sizeof(glm::mat4));

		const std::string& backendName = Renderer::GetBackendName();
		if (!m_LightsCacheValid
			|| m_CachedLightPreset != static_cast<int>(m_PreviewLighting)
			|| m_CachedLightIntensity != m_LightIntensity
			|| m_CachedLightAzimuth != m_LightAzimuth
			|| m_CachedLightElevation != m_LightElevation
			|| m_CachedLightBackend != backendName)
		{
			m_CachedLights = BuildPreviewLightUniforms(static_cast<int>(m_PreviewLighting),
				m_LightIntensity, m_LightAzimuth, m_LightElevation);
			if (m_PreviewLightBuffer)
				m_PreviewLightBuffer->SetData(&m_CachedLights, sizeof(m_CachedLights));
			m_CachedLightPreset = static_cast<int>(m_PreviewLighting);
			m_CachedLightIntensity = m_LightIntensity;
			m_CachedLightAzimuth = m_LightAzimuth;
			m_CachedLightElevation = m_LightElevation;
			m_CachedLightBackend = backendName;
			m_LightsCacheValid = true;
		}

		static std::vector<Rhi::ClearValue> clears(5);
		const bool gradientBackground = m_PreviewBackground == PreviewBackground::Gradient;
		if (gradientBackground)
			clears[0].Color = { 0.0f, 0.0f, 0.0f, 0.0f };
		else
			clears[0].Color = { 0.12f, 0.13f, 0.15f, 1.0f };
		const int minusOne = -1;
		std::memcpy(&clears[1].Color, &minusOne, sizeof(int));
		clears[2].Color = { 0.0f, 0.0f, 0.0f, -1.0f };
		clears[3].Color = { 0.0f, 0.0f, 0.0f, 0.0f };
		clears[4].IsDepthStencil = true;
		clears[4].DepthStencil.Depth = 1.0f;

		command->Begin();
		command->BeginRenderPass(m_PreviewPass, m_PreviewFramebuffer, clears);
		command->SetViewport({ 0, 0, static_cast<float>(m_PreviewTargetW),
			static_cast<float>(m_PreviewTargetH) });
		command->SetScissor({ 0, 0, m_PreviewTargetW, m_PreviewTargetH });
		command->BindDescriptorSet(m_PreviewCameraSet, 0);
		const bool nonBlockingPreview = m_PendingPreviewCapture.empty()
			&& std::getenv("WLD_HEADLESS") == nullptr
			&& std::getenv("WLD_CAPTURE_PREVIEW") == nullptr;
		Renderer3D::SetNonBlockingTextures(nonBlockingPreview);
		Renderer3D::BeginScene(viewProjection, command);
		const uint32_t slotBase = Renderer3D::ReserveSlotBase(
			static_cast<uint32_t>(Wui::HashId(m_PanelId.c_str()) ^ 0x9E37u), 5);
		const glm::mat4 identity { 1.0f };
		if (m_ShowUvChecker && m_CheckLightMesh)
			Renderer3D::SubmitAtSlot(slotBase + 1, m_CheckLightMesh, m_OverrideLight, identity, -1);
		if (m_ShowUvChecker && m_CheckDarkMesh)
			Renderer3D::SubmitAtSlot(slotBase + 2, m_CheckDarkMesh, m_OverrideDark, identity, -1);
		if (m_ShowWireframe && m_WireMesh)
			Renderer3D::SubmitAtSlot(slotBase + 3, m_WireMesh, m_OverrideWire, identity, -1);
		if (m_ShowNormals && m_NormalMesh)
			Renderer3D::SubmitAtSlot(slotBase + 4, m_NormalMesh, m_OverrideNormal, identity, -1);
		if (!m_ShowUvChecker)
			Renderer3D::SubmitAtSlot(slotBase, mesh, m_Material, identity, -1);
		if (const char* switchTo = std::getenv("WLD_MATERIAL_SWITCH_TEXTURE"))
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
		command->End();
		const bool checkGlErrors = std::getenv("WLD_GL_ERRORS") != nullptr;
		if (checkGlErrors)
			Renderer::DrainGLErrors("preview-before-submit");
		Renderer::SubmitScene(command, m_PreviewColor);
		if (checkGlErrors)
			Renderer::DrainGLErrors("preview-after-submit");
		if (!m_PendingPreviewCapture.empty())
		{
			if (Renderer::CaptureTexture(m_PendingPreviewCapture, m_PreviewColor,
				m_PreviewTargetW, m_PreviewTargetH))
				WLD_CORE_INFO("[ai] preview capture written: {0}", m_PendingPreviewCapture);
			m_PendingPreviewCapture.clear();
		}
		CapturePreviewTextureSequence();
		if (m_PreviewTextureId == 0)
		{
			m_UiTextureGeneration = registry.Generation();
			m_PreviewTextureId = registry.Register(m_PreviewColor);
		}
		else
		{
			m_UiTextureGeneration = registry.Generation();
			registry.Update(m_PreviewTextureId, m_PreviewColor);
		}
		m_PreviewDirty = false;
		m_RenderedDevice = curDevice;
		m_RenderedTargetW = m_PreviewTargetW;
		m_RenderedTargetH = m_PreviewTargetH;
		m_RenderedMaterialPtr = m_Material.get();
		m_RenderedMaterialRev = matRev;
		m_RenderedShaderInstalledVersion = m_ShaderInstalledVersion;
		m_RenderedYaw = m_OrbitYaw;
		m_RenderedPitch = m_OrbitPitch;
		m_RenderedDistance = m_CameraDistance;
		m_RenderedMesh = static_cast<int>(m_PreviewMesh);
		m_RenderedBg = static_cast<int>(m_PreviewBackground);
		m_RenderedLighting = static_cast<int>(m_PreviewLighting);
		m_RenderedLightIntensity = m_LightIntensity;
		m_RenderedLightAzimuth = m_LightAzimuth;
		m_RenderedLightElevation = m_LightElevation;
		m_RenderedWire = m_ShowWireframe;
		m_RenderedNormals = m_ShowNormals;
		m_RenderedUvChecker = m_ShowUvChecker;
		if (nonBlockingPreview && TextureLibrary::Get().PendingCount() > 0)
			m_PreviewAwaitingTextures = true;
		if (m_PreviewTextureId != 0 && !m_Path.empty()
			&& (m_LastThumbnailPath != m_Path || m_LastThumbnailRev != matRev))
		{
			ThumbnailInfo info;
			info.Path = m_Path;
			info.Category = AssetCategory::Material;
			info.TextureId = m_PreviewTextureId;
			info.Width = static_cast<uint32_t>(m_PreviewTargetW);
			info.Height = static_cast<uint32_t>(m_PreviewTargetH);
			info.IsReady = true;
			info.IsOffscreenRender = true;
			AssetThumbnailCache::Get().RegisterThumbnail(m_Path, info);
			m_LastThumbnailPath = m_Path;
			m_LastThumbnailRev = matRev;
		}
		return m_PreviewTextureId;
	}


void MaterialEditorPanel::CapturePreviewTextureSequence(){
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
		Renderer::CaptureTexture(path, m_PreviewColor, m_PreviewTargetW, m_PreviewTargetH);
		++m_PreviewCaptureWritten;
	}


void MaterialEditorPanel::SaveCurrent(PanelHost& host){
		RecordMaterialChange(false);
		if (!m_Material || host.IsReadOnlyMode())
			return;
		std::string path = m_Path.empty() ? m_NewPathBuffer : m_Path;
		if (m_Path.empty() && !path.empty())
		{
			const std::string pathError = NewMaterialPathError(path);
			if (!pathError.empty())
			{
				m_Status = Wui::Tr("panel.material.status.save_failed", "Save failed: ") + pathError;
				m_StatusIsError = true;
				return;
			}
		}
		if (path.empty())
		{
			m_NewPathAttempted = true;
			m_Status = Wui::Tr("panel.material.status.no_path",
				"Save failed: no path (create new materials as .wmat in the Content Browser)");
			m_StatusIsError = true;
			return;
		}
		std::string error;
		std::string disk;
		if (!m_Path.empty() && (!MaterialIO::ReadFileText(m_Path, disk) || disk != m_MaterialDiskText))
		{
			m_Status = Wui::Tr("panel.material.external_change", "The file changed on disk. Save a copy or reload.");
			m_StatusIsError = true;
			return;
		}
		const auto published = m_Material->CloneForEditing();
		if (!MaterialLibrary::Get().Save(published, path, &error))
		{
			m_Status = Wui::Tr("panel.material.status.save_failed", "Save failed: ") + error;
			m_StatusIsError = true;
			return;
		}
		m_Path = published->GetPath();
		m_Material = published->CloneForEditing();
		SetMaterialHistoryBaseline(false);
		MaterialIO::ReadFileText(m_Path, m_MaterialDiskText);
		SetMaterialPathForPanel(m_Path);
		host.RefreshAssetCatalog(m_Path);
		m_ValidationRevision = 0;
		m_Status = Wui::Tr("panel.material.status.saved", "Saved ") + m_Path;
		m_StatusIsError = false;
	}


void MaterialEditorPanel::FramePreview(){
		const Ref<Mesh>& mesh = PreviewMeshFor(m_PreviewMesh);
		const float radius = mesh ? std::max(0.2f, mesh->GetBounds().GetRadius()) : 1.0f;
		m_FocusDistance = radius * 3.0f;
		m_CameraMinDistance = radius * 0.6f;
		m_CameraMaxDistance = radius * 30.0f;
		m_CameraDistance = std::clamp(m_FocusDistance, m_CameraMinDistance, m_CameraMaxDistance);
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
