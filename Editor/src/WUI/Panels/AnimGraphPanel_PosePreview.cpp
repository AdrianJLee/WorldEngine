#include "wldpch.h"

#include "WUI/Panels/AnimGraphPanel.h"
#include "WUI/Panels/ViewportPanel.h"

#if defined(__has_include)
#	if __has_include("World/Animation/AnimGraphSystem.h")
#		include "World/Animation/AnimGraphSystem.h"
#		define WE_HAS_ANIMGRAPH_SYSTEM 1
#	endif
#endif
#ifndef WE_HAS_ANIMGRAPH_SYSTEM
#	define WE_HAS_ANIMGRAPH_SYSTEM 0
#endif

#include "World/Core/KeyCodes.h"
#include "World/Core/StringPool.h"
#include "World/Scene/Components.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/ProjectionConventions.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Renderer/RenderSettings.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace World
{
	namespace
	{
		std::string AGPreviewTr(const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.animgraph.") + key, fallback);
		}
	}

	AnimGraphPanel::~AnimGraphPanel()
	{
		Renderer::UnregisterDeviceReleaseHook(this);
		ReleasePreviewGpuResources();
	}

	void AnimGraphPanel::EnsurePreviewMesh(const std::string& logicalPath)
	{
		if (logicalPath == m_PreviewMeshPath)
			return;
		m_PreviewMeshPath = logicalPath;
		m_PreviewMesh.reset();
		m_PreviewSlotMaterials.clear();

		if (logicalPath.empty())
			return;

		std::string loadPath = logicalPath;
		std::string error;
		m_PreviewMesh = Mesh::LoadWModel(loadPath, &error);
		if (!m_PreviewMesh && loadPath.rfind("engine/", 0) != 0)
			m_PreviewMesh = Mesh::LoadWModel("engine/" + loadPath, &error);
		if (m_PreviewMesh)
		{
			const auto& slots = m_PreviewMesh->GetMaterialSlots();
			m_PreviewSlotMaterials.resize(slots.size());
			for (size_t i = 0; i < slots.size(); ++i)
			{
				if (!slots[i].empty())
					m_PreviewSlotMaterials[i] = MaterialLibrary::Get().Load(slots[i]);
			}
			FramePreview3D();
		}
	}

	void AnimGraphPanel::FramePreview3D()
	{
		if (m_PreviewMesh)
		{
			const MeshBounds& bounds = m_PreviewMesh->GetBounds();
			if (glm::length(bounds.GetExtents()) > 1e-4f)
			{
				m_Focus = bounds.GetCenter();
				const float radius = std::max(0.35f, glm::length(bounds.GetExtents()));
				m_MinDistance = radius * 0.6f;
				m_MaxDistance = radius * 30.0f;
				m_CameraDistance = radius * 2.8f;
			}
		}
		else
		{
			m_Focus = { 0.0f, 0.9f, 0.0f };
			m_CameraDistance = 3.1f;
		}
		m_OrbitYaw = 0.42f;
		m_OrbitPitch = 0.22f;
	}

	void AnimGraphPanel::UpdatePreviewTargetSize(const Wui::WuiRect& viewRect)
	{
		const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		const uint32_t desiredW = std::clamp(static_cast<uint32_t>(std::round(viewRect.W * uiScale)), 160u, 2048u);
		const uint32_t desiredH = std::clamp(static_cast<uint32_t>(std::round(viewRect.H * uiScale)), 160u, 2048u);
		if (desiredW != m_PreviewTargetW || desiredH != m_PreviewTargetH)
		{
			m_PreviewTargetW = desiredW;
			m_PreviewTargetH = desiredH;
			ReleasePreviewGpuResources();
		}
	}

	void AnimGraphPanel::ReleasePreviewGpuResources()
	{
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
		for (Rhi::Handle<Rhi::CommandBuffer>& cmd : m_PreviewCommands)
			cmd = nullptr;
		m_PreviewCameraBuffer = nullptr;
		m_PreviewLightBuffer = nullptr;
		m_PreviewCameraSet = nullptr;
		m_GpuDevice = nullptr;
		m_PreviewTextureHandle = nullptr;
		++m_UiTextureGeneration;
	}

	void AnimGraphPanel::EnsurePreviewGpuResources()
	{
		if (m_PreviewTargetW == 0 || m_PreviewTargetH == 0)
		{
			m_PreviewTargetW = 320;
			m_PreviewTargetH = 240;
		}
		const Rhi::Handle<Rhi::Device>& device = Renderer::GetDevice();
		if (!device)
			return;
		if (m_GpuDevice == device.get() && m_PreviewFramebuffer)
			return;

		ReleasePreviewGpuResources();
		m_GpuDevice = device.get();

		if (!m_PreviewFloorMesh)
			m_PreviewFloorMesh = Mesh::CreateUnitPlane(3.2f);
		if (!m_PreviewFloorMaterial)
		{
			m_PreviewFloorMaterial = MaterialLibrary::Get().CreateDefault("AnimGraph.PreviewFloor");
			m_PreviewFloorMaterial->SetBaseColor({ 0.16f, 0.18f, 0.21f, 1.0f });
			m_PreviewFloorMaterial->SetRoughness(0.92f);
			m_PreviewFloorMaterial->SetMetallic(0.0f);
		}

		const Rhi::SampleCount previewSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
		const bool multisampled = previewSamples != Rhi::SampleCount::Count1;

		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment color;
		color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		color.Samples = previewSamples;
		color.Load = Rhi::LoadOp::Clear;
		color.Store = Rhi::StoreOp::Store;
		color.InitialLayout = Rhi::AttachmentLayout::Undefined;
		color.FinalLayout = multisampled ? Rhi::AttachmentLayout::ColorAttachment
			: Rhi::AttachmentLayout::ShaderReadOnly;
		color.Clear.Color = { 0.10f, 0.11f, 0.13f, 1.0f };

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
		subpass.ColorAttachments = {
			{ 0, Rhi::AttachmentLayout::ColorAttachment },
			{ 1, Rhi::AttachmentLayout::ColorAttachment },
			{ 2, Rhi::AttachmentLayout::ColorAttachment },
			{ 3, Rhi::AttachmentLayout::ColorAttachment },
		};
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
			Rhi::RenderPassAttachment entityResolve;
			entityResolve.Format = Rhi::Format::R32_SINT;
			entityResolve.Samples = Rhi::SampleCount::Count1;
			entityResolve.Load = Rhi::LoadOp::DontCare;
			entityResolve.Store = Rhi::StoreOp::Store;
			entityResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
			entityResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			Rhi::RenderPassAttachment gbufferResolve;
			gbufferResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			gbufferResolve.Samples = Rhi::SampleCount::Count1;
			gbufferResolve.Load = Rhi::LoadOp::DontCare;
			gbufferResolve.Store = Rhi::StoreOp::Store;
			gbufferResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
			gbufferResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			Rhi::RenderPassAttachment albedoResolve;
			albedoResolve.Format = Rhi::Format::R8G8B8A8_UNORM;
			albedoResolve.Samples = Rhi::SampleCount::Count1;
			albedoResolve.Load = Rhi::LoadOp::DontCare;
			albedoResolve.Store = Rhi::StoreOp::Store;
			albedoResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
			albedoResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			passDesc.Attachments.push_back(colorResolve);    // 5
			passDesc.Attachments.push_back(entityResolve);   // 6
			passDesc.Attachments.push_back(gbufferResolve);  // 7
			passDesc.Attachments.push_back(albedoResolve);   // 8
			subpass.ResolveAttachments = { 5, 6, 7, 8 };
		}
		passDesc.Subpasses = { subpass };
		passDesc.DebugName = "AnimGraph.PreviewPass";
		m_PreviewPass = device->CreateRenderPass(passDesc);

		Rhi::TextureDesc colorDesc;
		colorDesc.Type = Rhi::TextureType::Texture2D;
		colorDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		colorDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH, 1 };
		colorDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		colorDesc.DebugName = "AnimGraph.PreviewColor";
		m_PreviewColor = device->CreateTexture(colorDesc);

		Rhi::TextureDesc entityDesc;
		entityDesc.Type = Rhi::TextureType::Texture2D;
		entityDesc.Format = Rhi::Format::R32_SINT;
		entityDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH, 1 };
		entityDesc.Usage = Rhi::TextureUsageColorAttachment;
		entityDesc.DebugName = "AnimGraph.PreviewEntityId";
		m_PreviewEntityId = device->CreateTexture(entityDesc);

		Rhi::TextureDesc gbufferDesc;
		gbufferDesc.Type = Rhi::TextureType::Texture2D;
		gbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		gbufferDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH, 1 };
		gbufferDesc.Usage = Rhi::TextureUsageColorAttachment;
		gbufferDesc.DebugName = "AnimGraph.PreviewGBuffer";
		m_PreviewGBuffer = device->CreateTexture(gbufferDesc);

		Rhi::TextureDesc albedoDesc;
		albedoDesc.Type = Rhi::TextureType::Texture2D;
		albedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
		albedoDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH, 1 };
		albedoDesc.Usage = Rhi::TextureUsageColorAttachment;
		albedoDesc.DebugName = "AnimGraph.PreviewAlbedo";
		m_PreviewAlbedo = device->CreateTexture(albedoDesc);

		Rhi::TextureDesc depthDesc;
		depthDesc.Type = Rhi::TextureType::Texture2D;
		depthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depthDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH, 1 };
		depthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
		depthDesc.DebugName = "AnimGraph.PreviewDepth";
		if (multisampled)
		{
			Rhi::TextureDesc msaaColorDesc = colorDesc;
			msaaColorDesc.Samples = previewSamples;
			msaaColorDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaColorDesc.DebugName = "AnimGraph.PreviewColorMSAA";
			m_PreviewColorMsaa = device->CreateTexture(msaaColorDesc);
			Rhi::TextureDesc msaaEntityDesc = msaaColorDesc;
			msaaEntityDesc.Format = Rhi::Format::R32_SINT;
			msaaEntityDesc.DebugName = "AnimGraph.PreviewEntityIdMSAA";
			m_PreviewEntityMsaa = device->CreateTexture(msaaEntityDesc);
			Rhi::TextureDesc msaaGbufferDesc = msaaColorDesc;
			msaaGbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			msaaGbufferDesc.DebugName = "AnimGraph.PreviewGBufferMSAA";
			m_PreviewGBufferMsaa = device->CreateTexture(msaaGbufferDesc);
			Rhi::TextureDesc msaaAlbedoDesc = msaaColorDesc;
			msaaAlbedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			msaaAlbedoDesc.DebugName = "AnimGraph.PreviewAlbedoMSAA";
			m_PreviewAlbedoMsaa = device->CreateTexture(msaaAlbedoDesc);
			Rhi::TextureDesc msaaDepthDesc = msaaColorDesc;
			msaaDepthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
			msaaDepthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
			msaaDepthDesc.DebugName = "AnimGraph.PreviewDepthMSAA";
			m_PreviewDepthMsaa = device->CreateTexture(msaaDepthDesc);
		}
		else
		{
			m_PreviewDepth = device->CreateTexture(depthDesc);
		}

		Rhi::FramebufferDesc fbDesc;
		fbDesc.RenderPass = m_PreviewPass;
		fbDesc.Extent = { m_PreviewTargetW, m_PreviewTargetH };
		if (multisampled)
			fbDesc.Attachments = { m_PreviewColorMsaa, m_PreviewEntityMsaa, m_PreviewGBufferMsaa,
				m_PreviewAlbedoMsaa, m_PreviewDepthMsaa, m_PreviewColor, m_PreviewEntityId, m_PreviewGBuffer,
				m_PreviewAlbedo };
		else
			fbDesc.Attachments = { m_PreviewColor, m_PreviewEntityId, m_PreviewGBuffer,
				m_PreviewAlbedo, m_PreviewDepth };
		fbDesc.DebugName = "AnimGraph.PreviewFramebuffer";
		m_PreviewFramebuffer = device->CreateFramebuffer(fbDesc);

		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
			m_PreviewCommands[slot] = device->CreateCommandBuffer("AnimGraph.Preview#" + std::to_string(slot));

		Rhi::BufferDesc cameraDesc;
		cameraDesc.Size = sizeof(glm::mat4);
		cameraDesc.Usage = Rhi::BufferUsageUniform;
		cameraDesc.Memory = Rhi::MemoryHint::HostVisible;
		cameraDesc.DebugName = "AnimGraph.Preview.Camera";
		m_PreviewCameraBuffer = device->CreateBuffer(cameraDesc);

		Rhi::BufferDesc lightDesc;
		lightDesc.Size = sizeof(LightUniforms);
		lightDesc.Usage = Rhi::BufferUsageUniform;
		lightDesc.Memory = Rhi::MemoryHint::HostVisible;
		lightDesc.DebugName = "AnimGraph.Preview.Light";
		m_PreviewLightBuffer = device->CreateBuffer(lightDesc);

		m_PreviewCameraSet = device->CreateDescriptorSet(Renderer::GetGlobalDescriptorSetLayout());
		if (m_PreviewCameraSet)
		{
			std::vector<Rhi::DescriptorWrite> writes;
			Rhi::DescriptorWrite camWrite;
			camWrite.Binding = 0;
			camWrite.Type = Rhi::DescriptorType::UniformBuffer;
			camWrite.Buffer = m_PreviewCameraBuffer;
			writes.push_back(camWrite);
			for (Rhi::DescriptorWrite& lw : Renderer3D::MakeGlobalLightingWrites(m_PreviewLightBuffer))
				writes.push_back(std::move(lw));
			m_PreviewCameraSet->Update(writes);
		}
	}

	uint64_t AnimGraphPanel::RenderPreview3D(PanelHost& host)
	{
		const std::string targetPath = ModelLogicalPathForSelected(host);
		EnsurePreviewMesh(targetPath);
		EnsurePreviewGpuResources();

		Rhi::Handle<Rhi::CommandBuffer>& command =
			m_PreviewCommands[Renderer::FrameSlot() % Renderer::FramesInFlight];
		if (!m_PreviewFramebuffer || !m_PreviewCameraSet || !command)
			return 0;

		const float distance = m_CameraDistance;
		const glm::vec3 eye {
			m_Focus.x + distance * std::cos(m_OrbitPitch) * std::sin(m_OrbitYaw),
			m_Focus.y + distance * std::sin(m_OrbitPitch),
			m_Focus.z + distance * std::cos(m_OrbitPitch) * std::cos(m_OrbitYaw) };
		const glm::mat4 view = glm::lookAt(eye, m_Focus, glm::vec3(0.0f, 1.0f, 0.0f));
		const float nearPlane = std::max(0.01f, m_CameraDistance * 0.01f);
		const float aspect = static_cast<float>(m_PreviewTargetW) / static_cast<float>(std::max(1u, m_PreviewTargetH));
		const glm::mat4 projection = glm::perspective(glm::radians(35.0f), aspect, nearPlane, m_CameraDistance * 6.0f + 60.0f);
		const bool isVulkan = (Renderer::GetBackendName() == "vulkan");
		const glm::mat4 viewProjection = AdaptViewProjectionForOffscreen(projection * view, isVulkan);
		m_PreviewCameraBuffer->SetData(&viewProjection, sizeof(glm::mat4));

		if (m_PreviewLightBuffer)
		{
			const std::vector<DirectionalLightData> dirLights {
				{ glm::vec3(1.0f, 0.98f, 0.95f), 1.15f, glm::normalize(glm::vec3(-0.45f, -0.75f, -0.48f)), false }
			};
			const std::vector<PointLightData> ptLights {
				{ glm::vec3(0.75f, 0.85f, 1.0f), 0.45f, glm::vec3(-2.2f, 1.4f, 1.8f), 10.0f },
				{ glm::vec3(1.0f, 0.88f, 0.78f), 0.35f, glm::vec3(1.8f, 1.8f, -2.0f), 10.0f }
			};
			AmbientLightData ambient;
			ambient.Color = glm::vec3(0.85f, 0.90f, 1.0f);
			ambient.Intensity = 0.30f;
			const LightRig rig = Renderer3D::BuildLightRig(dirLights, ptLights, &ambient, !isVulkan);
			m_PreviewLightBuffer->SetData(&rig.Uniforms, sizeof(rig.Uniforms));
		}

		std::vector<Rhi::ClearValue> clears(5);
		clears[0].Color = { 0.10f, 0.11f, 0.13f, 1.0f };
		const int minusOne = -1;
		std::memcpy(&clears[1].Color, &minusOne, sizeof(int));
		clears[2].Color = { 0.0f, 0.0f, 0.0f, -1.0f };
		clears[3].Color = { 0.0f, 0.0f, 0.0f, 0.0f };
		clears[4].IsDepthStencil = true;
		clears[4].DepthStencil.Depth = 1.0f;

		command->Begin();
		command->BeginRenderPass(m_PreviewPass, m_PreviewFramebuffer, clears);
		command->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_PreviewTargetW), static_cast<float>(m_PreviewTargetH) });
		command->SetScissor({ 0, 0, m_PreviewTargetW, m_PreviewTargetH });
		command->BindDescriptorSet(m_PreviewCameraSet, 0);
		Renderer3D::BeginScene(viewProjection, command);
		Renderer3D::SetGlobalDescriptorSet(m_PreviewCameraSet);
		Renderer3D::BindPipelineForCurrentPass();

		const uint32_t submeshReserve = m_PreviewMesh
			? static_cast<uint32_t>(std::max<size_t>(1, m_PreviewMesh->GetSubmeshes().size()) + 1)
			: 2u;
		const uint32_t slotBase = Renderer3D::ReserveSlotBase(
			static_cast<uint32_t>(Wui::HashId(("animgraph.preview3d/" + m_LoadedPath + "/" + m_ViewId).c_str())
				^ 0x7A21u), submeshReserve);

		uint32_t drawIndex = 0;
		if (m_PreviewFloorMesh && m_PreviewFloorMaterial)
		{
			const glm::mat4 floorXf = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.004f, 0.0f));
			Renderer3D::SubmitAtSlot(slotBase + drawIndex, m_PreviewFloorMesh, m_PreviewFloorMaterial, floorXf, -1);
			++drawIndex;
		}

		if (m_PreviewMesh)
		{
			const auto& meshes = m_PreviewMesh->GetMeshes();
			const auto& submeshes = m_PreviewMesh->GetSubmeshes();
			const auto& nodes = m_PreviewMesh->GetNodes();
			const bool skinnedLayout = (m_PreviewMesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned);

			std::vector<std::vector<glm::mat4>> skinPalettes;
			if (skinnedLayout && m_ModelValid && !m_Model.Skins.empty())
			{
				EnsureSimulationGraph();
				skinPalettes.resize(meshes.size());

				const std::vector<glm::mat4>* liveSysPalette = nullptr;
#if WE_HAS_ANIMGRAPH_SYSTEM
				if (!m_Simulate && !m_Dirty && m_BoundScene && m_BoundScene->IsActive() && m_BoundEntity != entt::null)
				{
					const auto& registry = static_cast<const Scene&>(*m_BoundScene).GetRegistry();
					const auto* binding = registry.try_get<AnimGraphComponent>(m_BoundEntity);
					if (binding && StringPool::Get().PathOf(binding->AnimGraphAsset.Path) == m_LoadedPath)
						liveSysPalette = AnimGraphSystem::GetPalette(m_BoundEntity);
				}
#endif
				for (size_t meshIdx = 0; meshIdx < meshes.size() && meshIdx < m_Model.Meshes.size(); ++meshIdx)
				{
					const int32_t skinIdx = m_Model.Meshes[meshIdx].SkinIndex;
					if (skinIdx < 0 || static_cast<size_t>(skinIdx) >= m_Model.Skins.size())
						continue;
					if (liveSysPalette && !liveSysPalette->empty())
					{
						skinPalettes[meshIdx] = *liveSysPalette;
					}
					else
					{
						AnimPose pose;
						if (m_SimGraphReady && m_SimGraph.EvaluatePose(m_Model, pose))
							m_SimGraph.BuildPalette(m_Model, static_cast<uint32_t>(skinIdx), pose, skinPalettes[meshIdx]);
						if (skinPalettes[meshIdx].empty())
							skinPalettes[meshIdx].assign(m_Model.Skins[static_cast<size_t>(skinIdx)].JointNodes.size(), glm::mat4(1.0f));
					}
				}
			}

			auto submitSubmesh = [&](int32_t meshIdx, uint32_t submeshIdx, const glm::mat4& xform)
			{
				const int32_t slot = (submeshIdx < submeshes.size()) ? submeshes[submeshIdx].MaterialSlot : -1;
				const Ref<Material> mat = (slot >= 0 && static_cast<size_t>(slot) < m_PreviewSlotMaterials.size())
					? m_PreviewSlotMaterials[static_cast<size_t>(slot)] : nullptr;
				if (skinnedLayout)
				{
					static const std::vector<glm::mat4> s_Ident(128, glm::mat4(1.0f));
					const bool hasPal = (meshIdx >= 0 && static_cast<size_t>(meshIdx) < skinPalettes.size()
						&& !skinPalettes[static_cast<size_t>(meshIdx)].empty());
					const std::vector<glm::mat4>& pal = hasPal ? skinPalettes[static_cast<size_t>(meshIdx)] : s_Ident;
					if (mat && mat->GetDesc().BlendMode == MaterialBlendMode::Transparent)
					{
						++drawIndex;
						return;
					}
					Renderer3D::SubmitSkinnedAtSlot(slotBase + drawIndex, m_PreviewMesh, submeshIdx, mat, xform,
						pal.data(), static_cast<uint32_t>(pal.size()), -1);
				}
				else
				{
					Renderer3D::SubmitSubmeshAtSlot(slotBase + drawIndex, m_PreviewMesh, submeshIdx, mat, xform, -1);
				}
				++drawIndex;
			};

			if (nodes.empty())
			{
				const int32_t meshIdx = meshes.empty() ? -1 : 0;
				for (uint32_t s = 0; s < submeshes.size(); ++s)
					submitSubmesh(meshIdx, s, glm::mat4(1.0f));
			}
			else
			{
				std::vector<glm::mat4> world(nodes.size(), glm::mat4(1.0f));
				for (size_t i = 0; i < nodes.size(); ++i)
				{
					const MeshNode& n = nodes[i];
					const glm::mat4 local = glm::translate(glm::mat4(1.0f), n.Translation)
						* glm::mat4_cast(n.Rotation)
						* glm::scale(glm::mat4(1.0f), n.Scale);
					world[i] = (n.Parent >= 0 && static_cast<size_t>(n.Parent) < i)
						? world[static_cast<size_t>(n.Parent)] * local : local;
					const int32_t meshIdx = n.MeshIndex;
					if (meshIdx < 0 || static_cast<size_t>(meshIdx) >= meshes.size())
						continue;
					const MeshRange& range = meshes[static_cast<size_t>(meshIdx)];
					for (uint32_t sub = 0; sub < range.SubmeshCount; ++sub)
					{
						const uint32_t submeshIdx = range.FirstSubmesh + sub;
						if (submeshIdx >= submeshes.size())
							break;
						submitSubmesh(meshIdx, submeshIdx, world[i]);
					}
				}
			}
		}

		Renderer3D::EndScene();
		command->EndRenderPass();
		command->End();
		Renderer::SubmitScene(command, m_PreviewColor);

		Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
		if (m_PreviewTextureId == 0)
		{
			m_PreviewTextureId = registry.Register(m_PreviewColor);
			m_PreviewTextureHandle = m_PreviewColor.get();
			m_UiTextureGeneration = registry.Generation();
		}
		else if (m_PreviewTextureHandle != m_PreviewColor.get() || registry.Generation() != m_UiTextureGeneration)
		{
			registry.Update(m_PreviewTextureId, m_PreviewColor);
			m_PreviewTextureHandle = m_PreviewColor.get();
			m_UiTextureGeneration = registry.Generation();
		}
		return m_PreviewTextureId;
	}

	float AnimGraphPanel::DrawEmbeddedPreview3D(Wui::WuiContext& ctx, const Wui::WuiRect& area,
		PanelHost& host, const Wui::WuiTheme& theme)
	{
		if (!m_ShowPreview3D || area.W < 100.0f || area.H < 140.0f)
			return 0.0f;

		const float ctrlH = 22.0f;
		const float viewH = std::clamp(area.H * 0.28f, 96.0f, 188.0f);
		const float totalH = ctrlH + 4.0f + viewH;

		float bx = area.X;
		const float playW = 54.0f;
		const std::string playLbl = m_PreviewPlaying
			? AGPreviewTr("live.pause", "Pause")
			: AGPreviewTr("live.play", "Play");
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.preview.play"), { bx, area.Y, playW, ctrlH },
			playLbl, theme, true, AGPreviewTr("live.play.tooltip", "Play or pause live AnimGraph evaluation"), false))
		{
			m_PreviewPlaying = !m_PreviewPlaying;
		}
		bx += playW + 4.0f;

		const float resetW = 54.0f;
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.preview.reset"), { bx, area.Y, resetW, ctrlH },
			AGPreviewTr("live.reset", "Reset"), theme, true,
			AGPreviewTr("live.reset.tooltip", "Reset simulation state machine to the initial state"), false))
		{
			ResetSimulation();
			EnsureSimulationGraph();
		}
		bx += resetW + 4.0f;

		const float frameW = 54.0f;
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.preview.frame"), { bx, area.Y, frameW, ctrlH },
			AGPreviewTr("live.frame", "Frame"), theme, true,
			AGPreviewTr("live.frame.tooltip", "Frame the 3D character in the preview (or double-click / F)"), false))
		{
			FramePreview3D();
		}

		const Wui::WuiRect viewRect { area.X, area.Y + ctrlH + 4.0f, area.W, viewH };
		Wui::PanelBackground(ctx, viewRect, theme.WindowBg, theme.Radius);
		Wui::HighlightOutline(ctx, viewRect, theme.BorderStrong, theme.Radius, 1.0f);

		UpdatePreviewTargetSize(viewRect);
		const uint64_t texId = RenderPreview3D(host);
		const std::string targetPath = ModelLogicalPathForSelected(host);

		if (texId != 0)
		{
			Wui::Image(ctx, viewRect, texId, ViewChrome::kPreviewImageUv, theme);

			const bool hovered = ctx.IsHovered(viewRect);
			if (hovered && ctx.Input().Wheel != 0.0f)
			{
				const float step = std::max(0.05f, m_CameraDistance * 0.1f);
				m_CameraDistance = std::clamp(m_CameraDistance - ctx.Input().Wheel * step, m_MinDistance, m_MaxDistance);
			}
			if (hovered && ctx.Input().MouseClicked[0])
			{
				m_Orbiting = true;
				m_LastMouse = ctx.Input().MousePos;
			}
			if (m_Orbiting && ctx.Input().MouseDown[0] && !ctx.IsDoubleClicked(viewRect))
			{
				const glm::vec2 delta = ctx.Input().MousePos - m_LastMouse;
				m_LastMouse = ctx.Input().MousePos;
				ViewChrome::ApplyOrbitDrag(m_OrbitYaw, m_OrbitPitch, delta);
			}
			if (m_Orbiting && !ctx.Input().MouseDown[0])
				m_Orbiting = false;
			if (ctx.IsDoubleClicked(viewRect) || (hovered && !ctx.IsTextInputActive() && ctx.WasKeyPressed(KeyCodes::F)))
				FramePreview3D();
			if (hovered)
				ctx.SetCursor(m_Orbiting ? Wui::WuiCursor::Hand : Wui::WuiCursor::Arrow);

			glm::vec3 axisRight { 1.0f, 0.0f, 0.0f };
			glm::vec3 axisUp { 0.0f, 1.0f, 0.0f };
			ViewChrome::OrbitBasis(m_OrbitYaw, m_OrbitPitch, &axisRight, &axisUp, nullptr);
			ViewChrome::DrawAxisIndicator(ctx, viewRect, axisRight, axisUp, 36.0f);

			if (targetPath.empty() || !m_PreviewMesh)
			{
				const std::string msg = AGPreviewTr("live.no_model", "Pick a Target Model above to preview live 3D animation");
				const Wui::WuiRect pill { viewRect.X + 10.0f, viewRect.Y + viewRect.H * 0.5f - 14.0f, viewRect.W - 20.0f, 28.0f };
				Wui::PanelBackground(ctx, pill, theme.PanelBg, 4.0f);
				Wui::Label(ctx, { pill.X + 8.0f, pill.Y + 6.0f },
					Wui::EllipsizeMiddleToWidth(ctx, msg, pill.W - 16.0f, theme.FontSizeCaption),
					theme.TextMuted, theme.FontSizeCaption);
			}
		}
		else
		{
			Wui::Label(ctx, { viewRect.X + 8.0f, viewRect.Y + 8.0f },
				AGPreviewTr("live.preview_unavailable", "3D Preview unavailable"), theme.TextMuted, theme.FontSizeCaption);
		}

		Wui::WuiAccessNode node;
		node.Id = Wui::HashId("animgraph.preview3d");
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "image";
		node.Label = AGPreviewTr("live.preview_label", "3D Animation Graph Preview");
		node.Value = targetPath;
		node.Rect = viewRect;
		node.Enabled = true;
		node.Interactive = true;
		node.Visible = true;
		Wui::WuiAccessibility::Get().Register(node);

		return totalH;
	}
}
