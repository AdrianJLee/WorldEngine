#include "World/Scene/Systems/WeatherSystem.h"
#include "wldpch.h"
#include "World/Profiling/ProfilingMacros.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Physics/Physics3D.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Renderer/Lighting2D.h"

#include "World/RHI/RhiFramebufferBridge.h"
#include "World/Renderer/PostProcess/PostProcessPasses.h"
#include "World/Renderer/ParticleSystem.h"
#include "World/Renderer/ParticleAsset.h"
#include "World/Script/Bindings/BindParticle.h"

#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer2D.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/CharacterCloth.h"
#include "World/Animation/MotionMatching.h"
#include "World/Asset/WModelIO.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Renderer/Tilemap.h"
#include "World/Asset/AssetCatalog.h"
#include "World/Asset/AsyncLoader.h"
#include "World/Utils/Paths.h"
#include "World/Renderer/AssetRegistry.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/ProjectionConventions.h"
#include "World/Renderer/FrustumCull.h"
#include "World/Math/Simd/FrustumCullSimd.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Environment/WaterSimulation.h"
#include "World/Environment/WeatherSimulation.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Level/WhiteboxBuilder.h"
#include "World/Level/Spline3D.h"
#include "World/Renderer/MeshLOD.h"
#include "World/Scene/SceneOctree.h"
#include "World/Renderer/TransformInterpolation.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Foliage/FoliageInteraction.h"
#include "World/Renderer/Decal.h"
#include "World/Renderer/CSM.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Systems/TransformSystem.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/Memory/FrameArena.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <limits>
#include <map>
#include <tuple>

namespace World
{
	namespace
	{
		struct WhiteboxRenderVertex
		{
			glm::vec3 Position;
			glm::vec3 Normal;
			glm::vec2 TexCoord;
		};

		Ref<Mesh> CreateMeshFromWhitebox(const WhiteboxMesh& wbMesh, const std::string& name)
		{
			if (wbMesh.Vertices.empty() || wbMesh.Indices.empty())
				return nullptr;

			MeshDesc desc;
			desc.DebugName = name;
			desc.Layout = Mesh::MakeStandardLayout();
			desc.VertexLayoutId = Mesh::kVertexLayoutStandard;
			desc.Indices = wbMesh.Indices;
			desc.VertexData.resize(wbMesh.Vertices.size() * sizeof(WhiteboxRenderVertex));
			auto* verts = reinterpret_cast<WhiteboxRenderVertex*>(desc.VertexData.data());
			for (size_t i = 0; i < wbMesh.Vertices.size(); ++i)
			{
				verts[i].Position = wbMesh.Vertices[i];
				verts[i].Normal = wbMesh.Normals[i];
				verts[i].TexCoord = wbMesh.UVs[i];
			}
			return Mesh::Create(desc);
		}
	}
	namespace Detail
	{
		template <typename T, typename = void>
		struct IsCompleteType : std::false_type {};

		template <typename T>
		struct IsCompleteType<T, std::void_t<decltype(sizeof(T))>> : std::true_type {};
	}
	namespace
	{
		constexpr size_t kParallelCullThreshold = 256;
		constexpr size_t kParallelBoundsThreshold = 512;
		constexpr size_t kCullTile = 16;
	}

	uint32_t SceneRenderer::FrameSlot() const
	{
		return static_cast<uint32_t>(Renderer::FrameSlot());
	}

// ----------------------------------------------------------------------------

	void SceneRenderer::InitGpuTiming()
	{
		const char* gpuTimingEnv = std::getenv("WLD_GPU_TIMING");
		m_GpuTiming = RenderSettings::Get().GpuTiming || (gpuTimingEnv && gpuTimingEnv[0] != '\0' && gpuTimingEnv[0] != '0');
		if (!m_GpuTiming)
			return;
		const Rhi::Handle<Rhi::Device>& device = Renderer::GetDevice();
		if (!device)
		{
WLD_CORE_WARN("rendering.gpu_timing enabled but render device unavailable; GPU duration remains 0");
			m_GpuTiming = false;
			return;
		}
		if (!device->GetCapabilities().TimestampQueries)
		{
WLD_CORE_WARN("rendering.gpu_timing enabled but device does not support timestamp queries; GPU duration remains 0");
			m_GpuTiming = false;
			return;
		}
		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			m_TimestampPools[slot] = device->CreateQueryPool(Rhi::QueryType::Timestamp, 2);
			Rhi::BufferDesc bufferDesc;
			bufferDesc.Size = sizeof(uint64_t) * 2;
			bufferDesc.Usage = Rhi::BufferUsageTransferDst;
			bufferDesc.Memory = Rhi::MemoryHint::HostVisible;
			const uint64_t zeroStamps[2] = { 0, 0 };
			bufferDesc.InitialData = zeroStamps;
			bufferDesc.DebugName = "SceneRenderer.GpuTimestamps";
			m_TimestampBuffers[slot] = device->CreateBuffer(bufferDesc);
			m_TimestampPending[slot] = false;
		}
	}

	void SceneRenderer::BeginGpuTiming(uint32_t slot)
	{
		if (!m_GpuTiming || !m_TimestampPools[slot])
			return;
		m_CommandBuffers[slot]->ResetQueryPool(m_TimestampPools[slot], 0, 2);
		m_CommandBuffers[slot]->WriteTimestamp(m_TimestampPools[slot], 0);
	}

	void SceneRenderer::EndGpuTiming(uint32_t slot)
	{
		if (!m_GpuTiming || !m_TimestampPools[slot])
			return;
		m_CommandBuffers[slot]->WriteTimestamp(m_TimestampPools[slot], 1);
		m_TimestampPending[slot] = true;
		for (uint32_t pending = 0; pending < kFramesInFlight; ++pending)
			if (m_TimestampPending[pending] && m_TimestampPools[pending] && m_TimestampBuffers[pending])
				m_CommandBuffers[slot]->CopyQueryResults(m_TimestampPools[pending],
					m_TimestampBuffers[pending], 0, 2);
	}

	double SceneRenderer::ReadGpuTiming(uint32_t slot)
	{
		if (!m_GpuTiming || !m_TimestampPending[slot] || !m_TimestampBuffers[slot])
			return m_LastGpuMilliseconds;
		uint64_t stamps[2] = {};
		if (void* mapped = m_TimestampBuffers[slot]->Map(0, sizeof(stamps)))
		{
			std::memcpy(stamps, mapped, sizeof(stamps));
			m_TimestampBuffers[slot]->Unmap();
		}
		m_TimestampPending[slot] = false;
		if (stamps[1] <= stamps[0])
			return m_LastGpuMilliseconds;
		const double periodNs = Renderer::GetDevice() ? Renderer::GetDevice()->GetTimestampPeriodNanoseconds() : 1.0;
		m_LastGpuMilliseconds = static_cast<double>(stamps[1] - stamps[0]) * periodNs / 1.0e6;
		return m_LastGpuMilliseconds;
	}

	namespace
	{
		class RhiFramebufferAdapter final : public Framebuffer
		{
		public:
			SceneRenderer* Owner = nullptr;
			Rhi::Handle<Rhi::Framebuffer> Target;
			uint32_t Width = 0;
			uint32_t Height = 0;

			void Resize(uint32_t width, uint32_t height) override
			{
				if (Owner)
					Owner->OnResize(width, height);
			}

			const FramebufferSpecification& GetSpecification() const override
			{
				static FramebufferSpecification spec;
				return spec;
			}

			uint32_t GetColorAttachmentRendererID(size_t index = 0) const override
			{
				return Rhi::FramebufferAttachmentId(Target, index);
			}

			void Bind() override {}
			void Unbind() override {}

			int ReadPixel(uint32_t attachmentIndex, int x, int y) override
			{
				return Rhi::FramebufferReadPixel(Target, attachmentIndex, x, y);
			}

			void ClearAttachment(uint32_t, int) override {}
		};
	}

	namespace
	{
		MeshletCullStats s_LastMeshletStats {};
		bool s_GpuMeshletCullingActive = false;
	}

	MeshletCullStats SceneRenderer::GetLastMeshletStats()
	{
		return s_LastMeshletStats;
	}

	bool SceneRenderer::IsGpuMeshletCullingActive()
	{
		return s_GpuMeshletCullingActive;
	}

	void SceneRenderer::Init()
	{
		WLD_TRACE_FUNCTION();
		if (m_Device)
			Shutdown();
		m_Device = Renderer::GetDevice();
		InitGpuTiming();
		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			m_CommandBuffers[slot] = m_Device->CreateCommandBuffer("SceneRenderer");
		}

		m_Samples = RenderSettings::Msaa();
		const Rhi::SampleCount sceneSamples = static_cast<Rhi::SampleCount>(m_Samples);
		const bool multisampled = m_Samples > 1;

		const int minusOne = -1;

		// Pass 1: Linear HDR 3D Scene Pass (HdrColor RGBA16F, EntityId R32I, GBuffer RGBA16F, Depth D24S8)
		{
			Rhi::RenderPassDesc hdrPassDesc;
			Rhi::RenderPassAttachment hdrColor;
			hdrColor.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			hdrColor.Samples = sceneSamples;
			hdrColor.Load = Rhi::LoadOp::Clear;
			hdrColor.Store = Rhi::StoreOp::Store;
			hdrColor.InitialLayout = Rhi::AttachmentLayout::Undefined;
			hdrColor.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			hdrColor.Clear.Color = { 0.01f, 0.01f, 0.01f, 1.0f };

			Rhi::RenderPassAttachment hdrEntityId;
			hdrEntityId.Format = Rhi::Format::R32_SINT;
			hdrEntityId.Samples = sceneSamples;
			hdrEntityId.Load = Rhi::LoadOp::Clear;
			hdrEntityId.Store = Rhi::StoreOp::Store;
			hdrEntityId.InitialLayout = Rhi::AttachmentLayout::Undefined;
			hdrEntityId.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			std::memcpy(&hdrEntityId.Clear.Color, &minusOne, sizeof(int));

			Rhi::RenderPassAttachment gbuffer;
			gbuffer.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			gbuffer.Samples = sceneSamples;
			gbuffer.Load = Rhi::LoadOp::Clear;
			gbuffer.Store = Rhi::StoreOp::Store;
			gbuffer.InitialLayout = Rhi::AttachmentLayout::Undefined;
			gbuffer.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			gbuffer.Clear.Color = { 0.0f, 0.0f, 0.0f, -1.0f };

			Rhi::RenderPassAttachment hdrDepth;
			hdrDepth.Format = Rhi::Format::D24_UNORM_S8_UINT;
			hdrDepth.Samples = sceneSamples;
			hdrDepth.Load = Rhi::LoadOp::Clear;
			hdrDepth.Store = Rhi::StoreOp::Store;
			hdrDepth.InitialLayout = Rhi::AttachmentLayout::Undefined;
			hdrDepth.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
			hdrDepth.Clear.IsDepthStencil = true;
			hdrDepth.Clear.DepthStencil.Depth = 1.0f;

			Rhi::RenderPassAttachment albedoAtt;
			albedoAtt.Format = Rhi::Format::R8G8B8A8_UNORM;
			albedoAtt.Samples = sceneSamples;
			albedoAtt.Load = Rhi::LoadOp::Clear;
			albedoAtt.Store = Rhi::StoreOp::Store;
			albedoAtt.InitialLayout = Rhi::AttachmentLayout::Undefined;
			albedoAtt.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			albedoAtt.Clear.Color = { 0.0f, 0.0f, 0.0f, 0.0f };

			hdrPassDesc.Attachments = { hdrColor, hdrEntityId, gbuffer, albedoAtt, hdrDepth };
			Rhi::SubpassDesc hdrSubpass;
			hdrSubpass.ColorAttachments = {
				{ 0, Rhi::AttachmentLayout::ColorAttachment },
				{ 1, Rhi::AttachmentLayout::ColorAttachment },
				{ 2, Rhi::AttachmentLayout::ColorAttachment },
				{ 3, Rhi::AttachmentLayout::ColorAttachment },
			};
			hdrSubpass.DepthStencilAttachment = { 4, Rhi::AttachmentLayout::DepthStencilAttachment };
			if (multisampled)
			{
				Rhi::RenderPassAttachment colorResolve;
				colorResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
				colorResolve.Samples = Rhi::SampleCount::Count1;
				colorResolve.Load = Rhi::LoadOp::DontCare;
				colorResolve.Store = Rhi::StoreOp::Store;
				colorResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
				colorResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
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
				hdrPassDesc.Attachments.push_back(colorResolve);    // 5
				hdrPassDesc.Attachments.push_back(entityResolve);   // 6
				hdrPassDesc.Attachments.push_back(gbufferResolve);  // 7
				hdrPassDesc.Attachments.push_back(albedoResolve);   // 8
				hdrSubpass.ResolveAttachments = { 5, 6, 7, 8 };
			}
			hdrPassDesc.Subpasses = { hdrSubpass };
			hdrPassDesc.DebugName = "SceneRenderer.HdrScenePass";
			m_HdrRenderPass = m_Device->CreateRenderPass(hdrPassDesc);
		}

		// Pass 5: LDR Overlay & 2D Pass (loads tonemapped LDR color, entity ID, and 3D depth)
		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment color;
		color.Format = Rhi::Format::R8G8B8A8_UNORM;
		color.Samples = sceneSamples;
		color.Load = Rhi::LoadOp::Load;
		color.Store = Rhi::StoreOp::Store;
		color.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		color.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

		Rhi::RenderPassAttachment entityId;
		entityId.Format = Rhi::Format::R32_SINT;
		entityId.Samples = sceneSamples;
		entityId.Load = Rhi::LoadOp::Load;
		entityId.Store = Rhi::StoreOp::Store;
		entityId.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		entityId.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

		Rhi::RenderPassAttachment depth;
		depth.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depth.Samples = sceneSamples;
		depth.Load = Rhi::LoadOp::Load;
		depth.Store = Rhi::StoreOp::Store;
		depth.InitialLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
		depth.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;

		passDesc.Attachments = { color, entityId, depth };
		Rhi::SubpassDesc subpass;
		subpass.ColorAttachments = {
			{ 0, Rhi::AttachmentLayout::ColorAttachment },
			{ 1, Rhi::AttachmentLayout::ColorAttachment },
		};
		subpass.DepthStencilAttachment = { 2, Rhi::AttachmentLayout::DepthStencilAttachment };
		if (multisampled)
		{
			Rhi::RenderPassAttachment colorResolve;
			colorResolve.Format = Rhi::Format::R8G8B8A8_UNORM;
			colorResolve.Samples = Rhi::SampleCount::Count1;
			colorResolve.Load = Rhi::LoadOp::DontCare;
			colorResolve.Store = Rhi::StoreOp::Store;
			colorResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
			colorResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			Rhi::RenderPassAttachment entityResolve;
			entityResolve.Format = Rhi::Format::R32_SINT;
			entityResolve.Samples = Rhi::SampleCount::Count1;
			entityResolve.Load = Rhi::LoadOp::DontCare;
			entityResolve.Store = Rhi::StoreOp::Store;
			entityResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
			entityResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			passDesc.Attachments.push_back(colorResolve);    // 3
			passDesc.Attachments.push_back(entityResolve);   // 4
			subpass.ResolveAttachments = { 3, 4 };
			passDesc.DebugName = "SceneRenderer.OverlayPass";
WLD_CORE_INFO("[msaa] Scene render pass: HDR + overlay {0}x MSAA, resolving to single-sample targets",
				m_Samples);
		}
		passDesc.Subpasses = { subpass };
		m_RenderPass = m_Device->CreateRenderPass(passDesc);
		m_LightingPostProcess.Init(m_Device);

		Rhi::BufferDesc cameraDesc;
		cameraDesc.Size = sizeof(glm::mat4);
		cameraDesc.Usage = Rhi::BufferUsageUniform;
		cameraDesc.Memory = Rhi::MemoryHint::HostVisible;
		Rhi::BufferDesc lightDesc;
		lightDesc.Size = sizeof(LightUniforms);
		lightDesc.Usage = Rhi::BufferUsageUniform;
		lightDesc.Memory = Rhi::MemoryHint::HostVisible;
		lightDesc.DebugName = "SceneRenderer.LightUBO";

		Rhi::BufferDesc dynamicLightDesc;
		dynamicLightDesc.Size = sizeof(GpuLightEx) * Renderer3D::MaxDynamicLights;
		dynamicLightDesc.Usage = Rhi::BufferUsageStorage;
		dynamicLightDesc.Memory = Rhi::MemoryHint::HostVisible;
		dynamicLightDesc.DebugName = "SceneRenderer.DynamicLightsSSBO";

		Rhi::BufferDesc localShadowDesc;
		localShadowDesc.Size = sizeof(LocalShadowUniforms);
		localShadowDesc.Usage = Rhi::BufferUsageUniform;
		localShadowDesc.Memory = Rhi::MemoryHint::HostVisible;
		localShadowDesc.DebugName = "SceneRenderer.LocalShadowUBO";

		Rhi::BufferDesc giVolDesc;
		giVolDesc.Size = sizeof(GpuGIProbeVolume) * GIProbeSolver::MaxProbeVolumes;
		giVolDesc.Usage = Rhi::BufferUsageStorage;
		giVolDesc.Memory = Rhi::MemoryHint::HostVisible;
		giVolDesc.DebugName = "SceneRenderer.GIProbeVolumesSSBO";

		Rhi::BufferDesc giGridDesc;
		giGridDesc.Size = sizeof(GpuGIProbeIrradiance) * GIProbeSolver::MaxTotalProbes;
		giGridDesc.Usage = Rhi::BufferUsageStorage;
		giGridDesc.Memory = Rhi::MemoryHint::HostVisible;
		giGridDesc.DebugName = "SceneRenderer.GIProbeGridSSBO";

		std::vector<GpuGIProbeVolume> zeroGiVols(GIProbeSolver::MaxProbeVolumes);
		std::vector<glm::uvec4> zeroClusterGrid(Renderer3D::ClusterGridTotalUvec4, glm::uvec4(0u));

		Rhi::BufferDesc clusterGridDesc;
		clusterGridDesc.Size = Renderer3D::ClusterGridTotalBytes;
		clusterGridDesc.Usage = Rhi::BufferUsageStorage;
		clusterGridDesc.Memory = Rhi::MemoryHint::HostVisible;
		clusterGridDesc.DebugName = "SceneRenderer.ClusterLightGridSSBO";

		Rhi::BufferDesc clusterUboDesc;
		clusterUboDesc.Size = sizeof(ClusterCullUniforms);
		clusterUboDesc.Usage = Rhi::BufferUsageUniform;
		clusterUboDesc.Memory = Rhi::MemoryHint::HostVisible;
		clusterUboDesc.DebugName = "SceneRenderer.ClusterCullUBO";

		{
			Rhi::DescriptorSetLayoutDesc clDsl;
			clDsl.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			clDsl.Bindings.push_back({ 1, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			clDsl.Bindings.push_back({ 2, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			clDsl.DebugName = "SceneRenderer.ClusterCullLayout";
			m_ClusterCullLayout = m_Device->CreateDescriptorSetLayout(clDsl);

			Rhi::ShaderStageSource cs;
			std::string csErr;
			if (m_ClusterCullLayout && ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Compute,
				"assets/shaders/PostProcess/LightingClusterCull.slang", "CSMain", "cs_6_0", cs, &csErr))
			{
				Rhi::ShaderDesc sd;
				sd.DebugName = "SceneRenderer.ClusterCullShader";
				sd.Stages = { std::move(cs) };
				if (auto shader = m_Device->CreateShader(sd))
				{
					Rhi::PipelineDesc pd;
					pd.DebugName = "SceneRenderer.ClusterCullPipeline";
					pd.Shader = shader;
					pd.DescriptorSetLayouts = { m_ClusterCullLayout };
					m_ClusterCullPipeline = m_Device->CreatePipeline(pd);
				}
			}
			else if (!csErr.empty())
			{
				WLD_CORE_WARN("[SceneRenderer] ClusterCull compute shader unavailable (falling back to linear SSBO loop): {0}", csErr);
			}
		}
		m_GpuMeshletCuller.Init(m_Device);

		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			m_CameraBuffers[slot] = m_Device->CreateBuffer(cameraDesc);
			m_UnjitteredCameraBuffers[slot] = m_Device->CreateBuffer(cameraDesc);
			m_LightBuffers[slot] = m_Device->CreateBuffer(lightDesc);
			m_DynamicLightBuffers[slot] = m_Device->CreateBuffer(dynamicLightDesc);
			m_LocalShadowBuffers[slot] = m_Device->CreateBuffer(localShadowDesc);
			m_GIProbeVolumesBuffers[slot] = m_Device->CreateBuffer(giVolDesc);
			m_GIProbeGridBuffers[slot] = m_Device->CreateBuffer(giGridDesc);
			m_ClusterGridBuffers[slot] = m_Device->CreateBuffer(clusterGridDesc);
			if (m_GIProbeVolumesBuffers[slot])
				m_GIProbeVolumesBuffers[slot]->SetData(zeroGiVols.data(), zeroGiVols.size() * sizeof(GpuGIProbeVolume));
			if (m_ClusterGridBuffers[slot])
				m_ClusterGridBuffers[slot]->SetData(zeroClusterGrid.data(), zeroClusterGrid.size() * sizeof(glm::uvec4));
			m_GIBakeUploaded[slot] = false;

			if (m_ClusterCullLayout)
			{
				m_ClusterCullUbos[slot] = m_Device->CreateBuffer(clusterUboDesc);
				m_ClusterCullSets[slot] = m_Device->CreateDescriptorSet(m_ClusterCullLayout);
				std::vector<Rhi::DescriptorWrite> cWrites(3);
				cWrites[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_ClusterCullUbos[slot], 0, 0, nullptr, nullptr };
				cWrites[1] = { 1, 0, Rhi::DescriptorType::StorageBuffer, m_DynamicLightBuffers[slot], 0, 0, nullptr, nullptr };
				cWrites[2] = { 2, 0, Rhi::DescriptorType::StorageBuffer, m_ClusterGridBuffers[slot], 0, 0, nullptr, nullptr };
				m_ClusterCullSets[slot]->Update(cWrites);
			}

			m_GlobalDescriptorSets[slot] = m_Device->CreateDescriptorSet(
				Renderer::GetGlobalDescriptorSetLayout());
			std::vector<Rhi::DescriptorWrite> writes;
			Rhi::DescriptorWrite cameraWrite;
			cameraWrite.Binding = 0;
			cameraWrite.Type = Rhi::DescriptorType::UniformBuffer;
			cameraWrite.Buffer = m_CameraBuffers[slot];
			writes.push_back(cameraWrite);
			for (const Rhi::DescriptorWrite& extra : Renderer3D::MakeGlobalLightingWrites(
				m_LightBuffers[slot], m_DynamicLightBuffers[slot], m_LocalShadowBuffers[slot],
				m_GIProbeVolumesBuffers[slot], m_GIProbeGridBuffers[slot], m_ClusterGridBuffers[slot]))
				writes.push_back(extra);
			m_GlobalDescriptorSets[slot]->Update(writes);

			m_UnjitteredGlobalDescriptorSets[slot] = m_Device->CreateDescriptorSet(
				Renderer::GetGlobalDescriptorSetLayout());
			if (m_UnjitteredGlobalDescriptorSets[slot])
			{
				std::vector<Rhi::DescriptorWrite> unjitteredWrites = writes;
				unjitteredWrites[0].Buffer = m_UnjitteredCameraBuffers[slot];
				m_UnjitteredGlobalDescriptorSets[slot]->Update(unjitteredWrites);
			}
		}

		m_FramebufferView = CreateRef<RhiFramebufferAdapter>();
		static_cast<RhiFramebufferAdapter*>(m_FramebufferView.get())->Owner = this;
		ApplyRenderScale();
	}

	void SceneRenderer::Shutdown()
	{
		WLD_TRACE_FUNCTION();
		if (m_ExtractSinkScene)
		{
			m_ExtractSinkScene->SetRenderExtractSink(nullptr);
			m_ExtractSinkScene = nullptr;
		}
		m_WhiteboxMeshCache.clear();
		m_SplineMeshCache.clear();
		for (auto& [e, m] : m_WaterMeshCache)
		{
			if (m)
				Renderer3D::PurgeMeshGpu(m.get());
		}
		m_WaterMeshCache.clear();
		m_WaterModelMatrices.clear();
		m_SkyDomePipeline = nullptr;
		m_SkyLutSampler = nullptr;
		m_ClusterCullPipeline = nullptr;
		m_ClusterCullLayout = nullptr;
		m_GpuMeshletCuller.Shutdown();
		for (auto& [id, entry] : m_MeshletGpuCache)
		{
			entry.ClusteredMesh = nullptr;
			entry.ClusterSsbo = nullptr;
		}
		m_MeshletGpuCache.clear();
		for (auto& [key, shared] : m_SharedClusteredMeshes)
		{
			if (shared.ClusteredMesh)
				Renderer3D::PurgeMeshGpu(shared.ClusteredMesh.get());
			shared.ClusteredMesh = nullptr;
			shared.ClusterSsbo = nullptr;
		}
		m_SharedClusteredMeshes.clear();
		m_SkyVertexBuffer = nullptr;
		m_SkyIndexBuffer = nullptr;
		m_SkyDescriptorSetLayout = nullptr;
		for (uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			m_SkyDescriptorSets[i] = nullptr;
			m_SkyUniformBuffers[i] = nullptr;
		}
		if (m_AsyncGIBakeRunning && m_AsyncGIBakeFuture.valid())
		{
			(void)m_AsyncGIBakeFuture.get();
			m_AsyncGIBakeRunning = false;
			GIProbeSolver::SetBakingState(false, 1.0f);
		}
		DestroyProbeCaptureResources();
		m_LightingPostProcess.Shutdown();
		m_HasPrevCameraState = false;
		m_LastTemporalScene = nullptr;
		m_ActiveScene = nullptr;
		m_VelocityFramebuffer = nullptr;
		m_VelocityTexture = nullptr;
		m_PrevEntityModels.clear();
		m_PrevEntityPalettes.clear();
		for (auto& [id, m] : m_SoftBodyMeshCache) if (m) Renderer3D::PurgeMeshGpu(m.get());
		m_SoftBodyMeshCache.clear();
		for (auto& [id, ring] : m_ClothMeshCache)
		{
			for (Ref<Mesh>& m : ring.Slots)
				if (m) Renderer3D::PurgeMeshGpu(m.get());
		}
		m_ClothMeshCache.clear();
		m_EntityLodCache.clear();
		m_DefaultClothMaterial = nullptr;
		m_HdrFramebuffer = nullptr;
		m_HdrColorTexture = nullptr;
		m_GBufferTexture = nullptr;
		m_AlbedoTexture = nullptr;
		m_HdrColorMsaaTexture = nullptr;
		m_GBufferMsaaTexture = nullptr;
		m_AlbedoMsaaTexture = nullptr;
		m_HdrRenderPass = nullptr;
		m_Framebuffer = nullptr;
		m_FramebufferView = nullptr;
		m_ColorTexture = nullptr;
		m_EntityTexture = nullptr;
		m_DepthTexture = nullptr;
		m_ColorMsaaTexture = nullptr;
		m_EntityMsaaTexture = nullptr;
		m_DepthMsaaTexture = nullptr;
		m_RenderPass = nullptr;
		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			m_CommandBuffers[slot] = nullptr;
			m_CameraBuffers[slot] = nullptr;
			m_UnjitteredCameraBuffers[slot] = nullptr;
			m_LightBuffers[slot] = nullptr;
			m_DynamicLightBuffers[slot] = nullptr;
			m_LocalShadowBuffers[slot] = nullptr;
			m_GIProbeVolumesBuffers[slot] = nullptr;
			m_GIProbeGridBuffers[slot] = nullptr;
			m_ClusterGridBuffers[slot] = nullptr;
			m_ClusterCullUbos[slot] = nullptr;
			m_ClusterCullSets[slot] = nullptr;
			m_GIBakeUploaded[slot] = false;
			m_GlobalDescriptorSets[slot] = nullptr;
			m_UnjitteredGlobalDescriptorSets[slot] = nullptr;
			m_TimestampPools[slot] = nullptr;
			m_TimestampBuffers[slot] = nullptr;
			m_TimestampPending[slot] = false;
		}
		m_GpuTiming = false;
		m_LastGpuMilliseconds = 0.0;
		m_FramebufferView = nullptr;
		m_Device = nullptr;
	}

	namespace
	{
		uint32_t ScaleRenderExtent(uint32_t extent, float scale)
		{
			const long scaled = std::lround(static_cast<double>(extent) * static_cast<double>(scale));
			return static_cast<uint32_t>(std::max(1L, scaled));
		}
	}

	void SceneRenderer::ApplyRenderScale()
	{
		if (!m_Device)
			return;
		const float scale = std::clamp(RenderSettings::RenderScale(),
			Asset::RenderingSettings::MinRenderScale, Asset::RenderingSettings::MaxRenderScale);
		const uint32_t width = ScaleRenderExtent(m_RequestedWidth, scale);
		const uint32_t height = ScaleRenderExtent(m_RequestedHeight, scale);
		if (m_Framebuffer && m_AppliedRenderScale == scale && width == m_Width && height == m_Height)
			return;
		m_AppliedRenderScale = scale;
		RecreateTargets(width, height);
	}

	void SceneRenderer::RecreateTargets(uint32_t width, uint32_t height)
	{
		m_Width = std::max(1u, width);
		m_Height = std::max(1u, height);
		if (m_HdrFramebuffer || m_HdrColorTexture || m_GBufferTexture || m_AlbedoTexture ||
			m_HdrColorMsaaTexture || m_GBufferMsaaTexture || m_AlbedoMsaaTexture ||
			m_Framebuffer || m_ColorTexture || m_EntityTexture || m_DepthTexture ||
			m_ColorMsaaTexture || m_EntityMsaaTexture || m_DepthMsaaTexture)
		{
			auto oldVelFb = m_VelocityFramebuffer;
			auto oldVelTex = m_VelocityTexture;
			auto oldHdrFb = m_HdrFramebuffer;
			auto oldHdrColor = m_HdrColorTexture;
			auto oldGBuffer = m_GBufferTexture;
			auto oldAlbedo = m_AlbedoTexture;
			auto oldHdrColorMsaa = m_HdrColorMsaaTexture;
			auto oldGBufferMsaa = m_GBufferMsaaTexture;
			auto oldAlbedoMsaa = m_AlbedoMsaaTexture;
			auto oldFramebuffer = m_Framebuffer;
			auto oldColor = m_ColorTexture;
			auto oldEntity = m_EntityTexture;
			auto oldDepth = m_DepthTexture;
			auto oldColorMsaa = m_ColorMsaaTexture;
			auto oldEntityMsaa = m_EntityMsaaTexture;
			auto oldDepthMsaa = m_DepthMsaaTexture;
			Renderer::QueueRelease([oldVelFb, oldVelTex, oldHdrFb, oldHdrColor, oldGBuffer, oldAlbedo,
				oldHdrColorMsaa, oldGBufferMsaa, oldAlbedoMsaa,
				oldFramebuffer, oldColor, oldEntity, oldDepth,
				oldColorMsaa, oldEntityMsaa, oldDepthMsaa]() {});
		}

		Rhi::TextureDesc hdrColorDesc;
		hdrColorDesc.Type = Rhi::TextureType::Texture2D;
		hdrColorDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		hdrColorDesc.Extent = { m_Width, m_Height, 1 };
		hdrColorDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		hdrColorDesc.DebugName = "SceneRenderer.HdrColor";
		m_HdrColorTexture = m_Device->CreateTexture(hdrColorDesc);

		Rhi::TextureDesc gbufferDesc = hdrColorDesc;
		gbufferDesc.DebugName = "SceneRenderer.GBuffer";
		m_GBufferTexture = m_Device->CreateTexture(gbufferDesc);

		Rhi::TextureDesc albedoDesc;
		albedoDesc.Type = Rhi::TextureType::Texture2D;
		albedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
		albedoDesc.Extent = { m_Width, m_Height, 1 };
		albedoDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		albedoDesc.DebugName = "SceneRenderer.Albedo";
		m_AlbedoTexture = m_Device->CreateTexture(albedoDesc);

		Rhi::TextureDesc colorDesc;
		colorDesc.Type = Rhi::TextureType::Texture2D;
		colorDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
		colorDesc.Extent = { m_Width, m_Height, 1 };
		colorDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		colorDesc.DebugName = "SceneRenderer.LdrColor";
		m_ColorTexture = m_Device->CreateTexture(colorDesc);

		Rhi::TextureDesc entityDesc;
		entityDesc.Type = Rhi::TextureType::Texture2D;
		entityDesc.Format = Rhi::Format::R32_SINT;
		entityDesc.Extent = { m_Width, m_Height, 1 };
		entityDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageTransferSrc;
		entityDesc.DebugName = "SceneRenderer.EntityId";
		m_EntityTexture = m_Device->CreateTexture(entityDesc);

		Rhi::TextureDesc depthDesc;
		depthDesc.Type = Rhi::TextureType::Texture2D;
		depthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depthDesc.Extent = { m_Width, m_Height, 1 };
		depthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment | Rhi::TextureUsageSampled;
		depthDesc.DebugName = "SceneRenderer.Depth";
		m_DepthTexture = m_Device->CreateTexture(depthDesc);

		Rhi::FramebufferDesc hdrFbDesc;
		hdrFbDesc.RenderPass = m_HdrRenderPass;
		hdrFbDesc.Extent = { m_Width, m_Height };
		hdrFbDesc.DebugName = "SceneRenderer.HdrFramebuffer";

		Rhi::FramebufferDesc framebufferDesc;
		framebufferDesc.RenderPass = m_RenderPass;
		framebufferDesc.Extent = { m_Width, m_Height };
		framebufferDesc.DebugName = "SceneRenderer.OverlayFramebuffer";

		if (m_Samples > 1)
		{
			const Rhi::SampleCount sceneSamples = static_cast<Rhi::SampleCount>(m_Samples);
			Rhi::TextureDesc msaaHdrDesc = hdrColorDesc;
			msaaHdrDesc.Samples = sceneSamples;
			msaaHdrDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaHdrDesc.DebugName = "SceneRenderer.HdrColorMSAA";
			m_HdrColorMsaaTexture = m_Device->CreateTexture(msaaHdrDesc);

			Rhi::TextureDesc msaaGbufDesc = gbufferDesc;
			msaaGbufDesc.Samples = sceneSamples;
			msaaGbufDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaGbufDesc.DebugName = "SceneRenderer.GBufferMSAA";
			m_GBufferMsaaTexture = m_Device->CreateTexture(msaaGbufDesc);

			Rhi::TextureDesc msaaColorDesc = colorDesc;
			msaaColorDesc.Samples = sceneSamples;
			msaaColorDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaColorDesc.DebugName = "SceneRenderer.ColorMSAA";
			m_ColorMsaaTexture = m_Device->CreateTexture(msaaColorDesc);

			Rhi::TextureDesc msaaEntityDesc = entityDesc;
			msaaEntityDesc.Samples = sceneSamples;
			msaaEntityDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaEntityDesc.DebugName = "SceneRenderer.EntityIdMSAA";
			m_EntityMsaaTexture = m_Device->CreateTexture(msaaEntityDesc);

			Rhi::TextureDesc msaaDepthDesc = depthDesc;
			msaaDepthDesc.Samples = sceneSamples;
			msaaDepthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment | Rhi::TextureUsageSampled;
			msaaDepthDesc.DebugName = "SceneRenderer.DepthMSAA";
			m_DepthMsaaTexture = m_Device->CreateTexture(msaaDepthDesc);

			Rhi::TextureDesc msaaAlbedoDesc = albedoDesc;
			msaaAlbedoDesc.Samples = sceneSamples;
			msaaAlbedoDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaAlbedoDesc.DebugName = "SceneRenderer.AlbedoMSAA";
			m_AlbedoMsaaTexture = m_Device->CreateTexture(msaaAlbedoDesc);

			hdrFbDesc.Attachments = { m_HdrColorMsaaTexture, m_EntityMsaaTexture, m_GBufferMsaaTexture, m_AlbedoMsaaTexture,
				m_DepthMsaaTexture, m_HdrColorTexture, m_EntityTexture, m_GBufferTexture, m_AlbedoTexture };
			framebufferDesc.Attachments = { m_ColorMsaaTexture, m_EntityMsaaTexture, m_DepthMsaaTexture,
				m_ColorTexture, m_EntityTexture };
		}
		else
		{
			hdrFbDesc.Attachments = { m_HdrColorTexture, m_EntityTexture, m_GBufferTexture, m_AlbedoTexture, m_DepthTexture };
			framebufferDesc.Attachments = { m_ColorTexture, m_EntityTexture, m_DepthTexture };
		}
		m_HdrFramebuffer = m_Device->CreateFramebuffer(hdrFbDesc);
		m_Framebuffer = m_Device->CreateFramebuffer(framebufferDesc);
		m_VelocityTexture = nullptr;
		m_VelocityFramebuffer = nullptr;
		if (m_Samples == 1 && Renderer3D::GetVelocityRenderPass() && m_DepthTexture)
		{
			Rhi::TextureDesc velDesc;
			velDesc.Type = Rhi::TextureType::Texture2D;
			velDesc.Format = Rhi::Format::R16G16_SFLOAT;
			velDesc.Extent = { m_Width, m_Height, 1 };
			velDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
			velDesc.DebugName = "SceneRenderer.VelocityRG16F";
			m_VelocityTexture = m_Device->CreateTexture(velDesc);
			if (m_VelocityTexture)
			{
				Rhi::FramebufferDesc velFbDesc;
				velFbDesc.RenderPass = Renderer3D::GetVelocityRenderPass();
				velFbDesc.Extent = { m_Width, m_Height };
				velFbDesc.Attachments = { m_VelocityTexture, m_DepthTexture };
				velFbDesc.DebugName = "SceneRenderer.VelocityFramebuffer";
				m_VelocityFramebuffer = m_Device->CreateFramebuffer(velFbDesc);
			}
		}
		m_LightingPostProcess.Resize(m_Width, m_Height, m_ColorTexture);

		if (m_FramebufferView)
		{
			auto* adapter = static_cast<RhiFramebufferAdapter*>(m_FramebufferView.get());
			adapter->Target = m_Framebuffer;
			adapter->Width = m_Width;
			adapter->Height = m_Height;
		}
	}

	void SceneRenderer::BeginScene(Scene* scene, const SceneRendererOptions& options)
	{
		ApplyRenderScale();
		m_ActiveScene = scene;
		m_Options = options;
		m_AssetRegistry = nullptr;
		if (m_ActiveScene)
		{
			WorldContext& context = m_ActiveScene->GetContext();
			if (!context.Resources().Has<AssetRegistry>())
				context.Resources().Emplace<AssetRegistry>();
			m_AssetRegistry = &context.Resources().Get<AssetRegistry>();
			m_AssetRegistry->BindContext(&context);
			if (AsyncLoader* loader = context.Resources().TryGet<AsyncLoader>())
			{
				std::vector<PathId> adopted;
				loader->PumpCompletions(&adopted, 4u);
				for (size_t i = 0; i < adopted.size() && i < 2u; ++i)
				{
					if (Ref<Mesh> m = Mesh::FindCachedWModel(adopted[i]))
						Renderer3D::WarmupMeshBuffers(m);
				}
			}
			TextureLibrary::Get().PumpCompletions();
			AssetCatalog& catalog = EnsureAssetCatalog(context);
			(void)catalog;
			const uint64_t frame = m_AssetRegistry->BeginFrame();
			if (frame % (AssetRegistry::kResidentIdleFrames / 2) == 1)
				m_AssetRegistry->CollectGarbage();
		}
		if (m_ExtractSinkScene && m_ExtractSinkScene != scene)
			m_ExtractSinkScene->SetRenderExtractSink(nullptr);
		if (m_ActiveScene)
		{
			m_ActiveScene->SetRenderExtractSink(this);
			m_ExtractSinkScene = m_ActiveScene;
		}
	}

	void SceneRenderer::EndScene()
	{
		m_ActiveScene = nullptr;
	}

	void SceneRenderer::OnExtractSceneDestroyed(Scene& scene)
	{
		if (m_ExtractSinkScene == &scene)
			m_ExtractSinkScene = nullptr;
	}

	void SceneRenderer::SubmitScene(const Camera& camera, const glm::mat4& cameraTransform)
	{
		RecordSubmit(camera, cameraTransform, Entity());
	}

	void SceneRenderer::SubmitScene(const Camera& camera, const glm::mat4& cameraTransform, Entity entity)
	{
		RecordSubmit(camera, cameraTransform, entity);
	}

// ----------------------------------------------------------------------------
	void SceneRenderer::ExtractScene(Scene& scene, float deltaSeconds)
	{
		(void)deltaSeconds;
		FrameExtract& extract = scene.RenderExtract();
		const bool interpolatePhysics = scene.IsPhysicsInterpolationEnabled();
		const float interpolationAlpha = scene.FixedStepAlpha();
		if (interpolatePhysics)
			scene.EnsureInterpolatedWorldTransforms(interpolationAlpha);
		const auto resolveRenderMatrix = [&](entt::entity entity, const glm::mat4* authoritative) -> const glm::mat4*
		{
			if (!interpolatePhysics) return authoritative;
			const auto found = extract.InterpolatedIndex.find(entity);
			if (found == extract.InterpolatedIndex.end()) return authoritative;
			return &extract.InterpolatedModels[found->second];
		};
// ----------------------------------------------------------------------------
		{
			auto meshView = scene.m_Registry.view<TransformComponent, MeshRendererComponent>();
			for (auto entity : meshView)
			{
				if (scene.m_Registry.all_of<SkinnedMeshRendererComponent>(entity) ||
					scene.m_Registry.all_of<WhiteboxComponent>(entity) ||
					scene.m_Registry.all_of<SplineComponent>(entity))
					continue;
				if (!scene.IsEntityInActiveDataLayers(entity))
					continue;
				const auto& [transform, meshComponent] =
					meshView.get<TransformComponent, MeshRendererComponent>(entity);
				Ref<Mesh> mesh;
				if (meshComponent.Mesh.HasPath() || meshComponent.Mesh.Identity.IsValid())
				{
					std::string meshError;
					mesh = ResolveMeshAsset(meshComponent.Mesh, &meshError);
					if (!mesh)
					{
						const std::string& meshPath = StringPool::Get().PathOf(meshComponent.Mesh.Path);
						WarnOnce(meshPath, "Mesh load failed '" + meshPath + "': " + meshError + "(falling back to Primitive)");
					}
				}
				if (!mesh)
				{
					const bool plane = meshComponent.Primitive == MeshRendererComponent::PrimitiveShape::Plane;
					const bool sphere = meshComponent.Primitive == MeshRendererComponent::PrimitiveShape::Sphere;
					Ref<Mesh>& primitive = plane ? m_DebugPlane : (sphere ? m_DebugSphere : m_DebugCube);
					if (!primitive)
						primitive = plane ? Mesh::CreateUnitPlane(1.0f)
							: (sphere ? Mesh::CreateUnitSphere(1.0f, 32, 16) : Mesh::CreateUnitCube(1.0f));
					mesh = primitive;
				}
				if (!mesh)
					continue;

				Ref<Material> overrideMaterial;
				if (meshComponent.Material.HasPath() || meshComponent.Material.Identity.IsValid())
				{
					std::string error;
					overrideMaterial = ResolveMaterialAsset(meshComponent.Material, &error);
					if (!overrideMaterial)
					{
						const std::string& materialPath = StringPool::Get().PathOf(meshComponent.Material.Path);
						WarnOnce(materialPath, "Material load failed '" + materialPath + "': " + error + "(falling back to Color/material slot)");
					}
				}
				const glm::mat4* modelMatrix = nullptr;
				if (scene.m_Registry.all_of<WorldTransformComponent>(entity))
					modelMatrix = &scene.m_Registry.get<WorldTransformComponent>(entity).Matrix;
				else
					modelMatrix = &scene.m_Registry.get_or_emplace<WorldTransformComponent>(entity, transform.GetLocalMatrix()).Matrix;

				const glm::mat4* renderMatrix = resolveRenderMatrix(entity, modelMatrix);

				const auto makeDraw = [&](uint32_t submeshIndex, const Ref<Material>& material)
				{
					FrameMeshDraw draw;
					draw.Entity = entity;
					draw.Model = renderMatrix;
					draw.MeshAsset = mesh;
					draw.SubmeshIndex = submeshIndex;
					draw.MaterialAsset = material;
					draw.Color = meshComponent.Color;
					draw.Transparent = material
						&& material->GetDesc().BlendMode == MaterialBlendMode::Transparent;
					draw.AlphaMasked = material
						&& material->GetDesc().BlendMode == MaterialBlendMode::Masked;
					draw.MorphWeights = AnimationSystem::GetMorphWeights(entity);
					if (const auto* mc = scene.m_Registry.try_get<MorphTargetComponent>(entity))
						draw.ApplyMorphToShadow = (mc->ApplyToShadow != 0);
					const MeshBounds& localBounds = (submeshIndex != UINT32_MAX
						&& submeshIndex < mesh->GetSubmeshes().size())
						? mesh->GetSubmeshes()[submeshIndex].Bounds
						: mesh->GetBounds();
					TransformAabb(*modelMatrix, localBounds.Min, localBounds.Max,
						draw.WorldMin, draw.WorldMax);
					extract.Draws.push_back(std::move(draw));
				};

				int32_t simulatedStaticClothSubmesh = -1;
				if (const auto* clothComp = scene.m_Registry.try_get<CharacterClothComponent>(entity);
					clothComp && clothComp->Enabled != 0)
				{
					if (const CharacterClothMeshState* clothState = CharacterClothSystem::GetClothState(entity);
						clothState && clothState->SimulatedSubmesh >= 0 &&
						!clothState->Positions.empty() && clothState->Indices.size() >= 3u)
					{
						simulatedStaticClothSubmesh = clothState->SimulatedSubmesh;
					}
				}

				if (mesh->HasSubmeshes() && !mesh->GetMeshes().empty())
				{
					uint32_t meshIndex = 0;
					if (meshComponent.MeshIndex > 0
						&& static_cast<size_t>(meshComponent.MeshIndex) < mesh->GetMeshes().size())
						meshIndex = static_cast<uint32_t>(meshComponent.MeshIndex);
					const MeshRange& range = mesh->GetMeshes()[meshIndex];
					const std::vector<std::string>& slots = mesh->GetMaterialSlots();
					for (uint32_t offset = 0; offset < range.SubmeshCount; ++offset)
					{
						const uint32_t submeshIndex = range.FirstSubmesh + offset;
						if (submeshIndex >= mesh->GetSubmeshes().size())
							break;
						if (simulatedStaticClothSubmesh >= 0 && submeshIndex == static_cast<uint32_t>(simulatedStaticClothSubmesh))
							continue;
						Ref<Material> material = overrideMaterial;
						if (!material)
						{
							const int32_t slot = mesh->GetSubmeshes()[submeshIndex].MaterialSlot;
							if (slot >= 0 && static_cast<size_t>(slot) < slots.size() && !slots[slot].empty())
							{
								std::string slotError;
								const AssetRef slotAsset { StringPool::Get().InternPath(slots[slot]), AssetId() };
								material = ResolveMaterialAsset(slotAsset, &slotError);
								if (!material)
									WarnOnce(slots[slot], "Material slot load failed '" + slots[slot] + "': " + slotError);
							}
						}
						makeDraw(submeshIndex, material);
					}
				}
				else if (simulatedStaticClothSubmesh != 0)
				{
					makeDraw(UINT32_MAX, overrideMaterial);
				}
			}
		}

// ----------------------------------------------------------------------------
		{
			auto skinnedView = scene.m_Registry.view<TransformComponent, SkinnedMeshRendererComponent>();
			for (auto entity : skinnedView)
			{
				if (!scene.IsEntityInActiveDataLayers(entity))
					continue;
				const auto& [transform, skinned] =
					skinnedView.get<TransformComponent, SkinnedMeshRendererComponent>(entity);
				if (!skinned.Mesh.HasPath() && !skinned.Mesh.Identity.IsValid())
				{
					WarnOnce("skinned-path:" + std::to_string(static_cast<uint32_t>(entity)),
						"Mesh(" + std::to_string(static_cast<uint32_t>(entity))
							+ "): skipping draw for this entity");
					continue;
				}
				std::string meshError;
				Ref<Mesh> mesh = ResolveMeshAsset(skinned.Mesh, &meshError);
				if (!mesh)
				{
					const std::string& meshPath = StringPool::Get().PathOf(skinned.Mesh.Path);
					WarnOnce(meshPath, "Mesh load failed '" + meshPath + "': " + meshError);
					continue;
				}
				Ref<Material> overrideMaterial;
				if (skinned.Material.HasPath() || skinned.Material.Identity.IsValid())
				{
					std::string error;
					overrideMaterial = ResolveMaterialAsset(skinned.Material, &error);
					if (!overrideMaterial)
					{
						const std::string& materialPath = StringPool::Get().PathOf(skinned.Material.Path);
						WarnOnce(materialPath, "Material load failed '" + materialPath + "': " + error + "(falling back to Color/material slot)");
					}
				}
				const glm::mat4* modelMatrix = nullptr;
				if (scene.m_Registry.all_of<WorldTransformComponent>(entity))
					modelMatrix = &scene.m_Registry.get<WorldTransformComponent>(entity).Matrix;
				else
					modelMatrix = &scene.m_Registry.get_or_emplace<WorldTransformComponent>(entity, transform.GetLocalMatrix()).Matrix;
				const std::vector<glm::mat4>* palette = nullptr;
				if (AnimationSystem::HasEditorPoseOverride(entity))
				{
					palette = AnimationSystem::GetPalette(entity);
					if (!palette || palette->empty())
						palette = nullptr;
				}
				if (!palette)
				{
					if (const auto* mmPalette = MotionMatchingSystem::GetPalette(entity))
						palette = mmPalette;
					else if (const auto* graphPalette = AnimGraphSystem::GetPalette(entity))
						palette = graphPalette;
					else
						palette = AnimationSystem::GetPalette(entity);
				}

				const glm::mat4* renderMatrix = resolveRenderMatrix(entity, modelMatrix);

				const auto makeSkinnedDraw = [&](uint32_t submeshIndex, const Ref<Material>& material)
				{
					FrameMeshDraw draw;
					draw.Entity = entity;
					draw.Model = renderMatrix;
					draw.MeshAsset = mesh;
					draw.SubmeshIndex = submeshIndex;
					draw.MaterialAsset = material;
					draw.Color = glm::vec4(1.0f);
					draw.Transparent = material
						&& material->GetDesc().BlendMode == MaterialBlendMode::Transparent;
					draw.AlphaMasked = material
						&& material->GetDesc().BlendMode == MaterialBlendMode::Masked;
					draw.Skinned = true;
					draw.SkinningMode = skinned.SkinningMode;
					draw.Palette = palette;
					draw.MorphWeights = AnimationSystem::GetMorphWeights(entity);
					if (const auto* mc = scene.m_Registry.try_get<MorphTargetComponent>(entity))
						draw.ApplyMorphToShadow = (mc->ApplyToShadow != 0);
					const MeshBounds& localBounds = (submeshIndex != UINT32_MAX
						&& submeshIndex < mesh->GetSubmeshes().size())
						? mesh->GetSubmeshes()[submeshIndex].Bounds
						: mesh->GetBounds();
					TransformAabb(*modelMatrix, localBounds.Min, localBounds.Max,
						draw.WorldMin, draw.WorldMax);
					extract.Draws.push_back(std::move(draw));
				};

				if (mesh->HasSubmeshes() && !mesh->GetMeshes().empty())
				{
					uint32_t meshIndex = 0;
					if (skinned.MeshIndex > 0
						&& static_cast<size_t>(skinned.MeshIndex) < mesh->GetMeshes().size())
						meshIndex = static_cast<uint32_t>(skinned.MeshIndex);
					int32_t simulatedSkinnedClothSubmesh = -1;
					if (const auto* clothComp = scene.m_Registry.try_get<CharacterClothComponent>(entity);
						clothComp && clothComp->Enabled != 0)
					{
						if (const CharacterClothMeshState* clothState = CharacterClothSystem::GetClothState(entity);
							clothState && clothState->SimulatedSubmesh >= 0 &&
							!clothState->Positions.empty() && clothState->Indices.size() >= 3u)
						{
							simulatedSkinnedClothSubmesh = clothState->SimulatedSubmesh;
						}
					}
					const MeshRange& range = mesh->GetMeshes()[meshIndex];
					const std::vector<std::string>& slots = mesh->GetMaterialSlots();
					for (uint32_t offset = 0; offset < range.SubmeshCount; ++offset)
					{
						const uint32_t submeshIndex = range.FirstSubmesh + offset;
						if (submeshIndex >= mesh->GetSubmeshes().size())
							break;
						if (simulatedSkinnedClothSubmesh >= 0 && submeshIndex == static_cast<uint32_t>(simulatedSkinnedClothSubmesh))
							continue;
						Ref<Material> material = overrideMaterial;
						if (!material)
						{
							const int32_t slot = mesh->GetSubmeshes()[submeshIndex].MaterialSlot;
							if (slot >= 0 && static_cast<size_t>(slot) < slots.size() && !slots[slot].empty())
							{
								std::string slotError;
								const AssetRef slotAsset { StringPool::Get().InternPath(slots[slot]), AssetId() };
								material = ResolveMaterialAsset(slotAsset, &slotError);
								if (!material)
									WarnOnce(slots[slot], "Material slot load failed '" + slots[slot] + "': " + slotError);
							}
						}
						makeSkinnedDraw(submeshIndex, material);
					}
				}
				else
				{
					makeSkinnedDraw(UINT32_MAX, overrideMaterial);
				}
			}
		}
		// Real-time XPBD SoftBody deformed 3D PBR mesh extraction (replaces wireframe-only preview during Play/Simulate)
		if (scene.IsPhysics3DRunning() && scene.GetPhysics3DWorld())
		{
			auto sbView = scene.m_Registry.view<TransformComponent, SoftBodyComponent>();
			for (auto entity : sbView)
			{
				if (!scene.IsEntityInActiveDataLayers(entity))
					continue;
				std::vector<Asset::WModelVertex> sbVerts;
				std::vector<uint32_t> sbIndices;
				if (!scene.GetPhysics3DWorld()->GetSoftBodyRenderMeshData(entity, sbVerts, sbIndices))
					continue;
				MeshDesc desc;
				desc.DebugName = "SoftBodyDynamic_" + std::to_string(static_cast<uint32_t>(entity));
				desc.Layout = Mesh::MakeStandardLayout();
				desc.VertexLayoutId = Mesh::kVertexLayoutStandard;
				desc.VertexData.resize(sbVerts.size() * sizeof(Asset::WModelVertex));
				std::memcpy(desc.VertexData.data(), sbVerts.data(), desc.VertexData.size());
				desc.Indices = std::move(sbIndices);
				Ref<Mesh> dynMesh = Mesh::Create(desc);
				if (!dynMesh) continue;

				const uint32_t eid = static_cast<uint32_t>(entity);
				if (auto prevIt = m_SoftBodyMeshCache.find(eid); prevIt != m_SoftBodyMeshCache.end() && prevIt->second)
					Renderer3D::PurgeMeshGpu(prevIt->second.get());
				m_SoftBodyMeshCache[eid] = dynMesh;

				static const glm::mat4 kIdentityModel(1.0f);
				FrameMeshDraw draw;
				draw.Entity = entity;
				draw.Model = &kIdentityModel;
				draw.MeshAsset = dynMesh;
				draw.SubmeshIndex = UINT32_MAX;
				draw.Color = glm::vec4(0.86f, 0.34f, 0.32f, 1.0f);
				if (const auto* mr = scene.m_Registry.try_get<MeshRendererComponent>(entity))
				{
					draw.Color = mr->Color;
					if (mr->Material.HasPath() || mr->Material.Identity.IsValid())
					{
						std::string mErr;
						draw.MaterialAsset = ResolveMaterialAsset(mr->Material, &mErr);
					}
				}
				draw.WorldMin = dynMesh->GetBounds().Min;
				draw.WorldMax = dynMesh->GetBounds().Max;
				extract.Draws.push_back(std::move(draw));
			}
		}

		// Real-time anisotropic XPBD CharacterCloth deformed PBR mesh extraction (Edit & Play)
		{
			const uint32_t clothSlot = FrameSlot();
			const auto purgeClothEntry = [&](uint32_t clothEid)
			{
				if (auto prevIt = m_ClothMeshCache.find(clothEid); prevIt != m_ClothMeshCache.end())
				{
					for (Ref<Mesh>& m : prevIt->second.Slots)
						if (m) Renderer3D::PurgeMeshGpu(m.get());
					m_ClothMeshCache.erase(prevIt);
				}
			};
			auto clothView = scene.m_Registry.view<TransformComponent, CharacterClothComponent>();
			if (!m_ClothMeshCache.empty())
			{
				std::unordered_set<uint32_t> viewClothEntities;
				for (auto clothEntity : clothView)
					viewClothEntities.insert(static_cast<uint32_t>(clothEntity));
				for (auto cacheIt = m_ClothMeshCache.begin(); cacheIt != m_ClothMeshCache.end(); )
				{
					if (viewClothEntities.find(cacheIt->first) == viewClothEntities.end())
					{
						for (Ref<Mesh>& m : cacheIt->second.Slots)
							if (m) Renderer3D::PurgeMeshGpu(m.get());
						cacheIt = m_ClothMeshCache.erase(cacheIt);
					}
					else
					{
						++cacheIt;
					}
				}
			}
			for (auto entity : clothView)
			{
				const uint32_t eid = static_cast<uint32_t>(entity);
				if (!scene.IsEntityInActiveDataLayers(entity))
				{
					purgeClothEntry(eid);
					continue;
				}
				const auto& [transform, clothComp] =
					clothView.get<TransformComponent, CharacterClothComponent>(entity);
				if (clothComp.Enabled == 0)
				{
					purgeClothEntry(eid);
					continue;
				}

				const CharacterClothMeshState* clothState = CharacterClothSystem::GetClothState(entity);
				if (!clothState || clothState->Positions.empty() || clothState->Indices.size() < 3u)
				{
					purgeClothEntry(eid);
					continue;
				}

				const size_t vCount = clothState->Positions.size();
				const bool hasNormals = (clothState->Normals.size() == vCount);
				const bool hasTexCoords = (clothState->TexCoords.size() == vCount);
				const bool hasTangents = (clothState->Tangents.size() == vCount);

				glm::vec3 minB(std::numeric_limits<float>::max());
				glm::vec3 maxB(std::numeric_limits<float>::lowest());
				for (size_t vi = 0; vi < vCount; ++vi)
				{
					const glm::vec3& pos = clothState->Positions[vi];
					if (std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z))
					{
						minB = glm::min(minB, pos);
						maxB = glm::max(maxB, pos);
					}
				}
				if (minB.x > maxB.x)
				{
					minB = glm::vec3(0.0f);
					maxB = glm::vec3(0.0f);
				}

				ClothMeshRing& ring = m_ClothMeshCache[eid];
				Ref<Mesh> dynClothMesh = ring.Slots[clothSlot];
				bool updatedInPlace = false;
				if (dynClothMesh && dynClothMesh->GetVertexCount() == static_cast<uint32_t>(vCount)
					&& dynClothMesh->GetIndexCount() == static_cast<uint32_t>(clothState->Indices.size()))
				{
					if (clothState->Revision != 0 && ring.SlotRevisions[clothSlot] == clothState->Revision)
					{
						updatedInPlace = true;
					}
					else
					{
						std::vector<uint8_t> packedVerts(vCount * sizeof(Asset::WModelVertex));
						auto* dstVerts = reinterpret_cast<Asset::WModelVertex*>(packedVerts.data());
						std::vector<GpuVertexExt> packedExt(vCount);
						for (size_t vi = 0; vi < vCount; ++vi)
						{
							const glm::vec2 uv = hasTexCoords ? clothState->TexCoords[vi] : glm::vec2(0.0f);
							dstVerts[vi].Position = clothState->Positions[vi];
							dstVerts[vi].Normal = hasNormals ? clothState->Normals[vi] : glm::vec3(0.0f, 0.0f, -1.0f);
							dstVerts[vi].TexCoord = uv;
							packedExt[vi].Tangent = hasTangents ? clothState->Tangents[vi] : glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
							packedExt[vi].Color = glm::vec4(1.0f);
							packedExt[vi].TexCoord1AndPad = glm::vec4(uv.x, uv.y, 0.0f, 0.0f);
						}
						const MeshBounds newBounds { minB, maxB };
						if (dynClothMesh->UpdateMutableGeometry(std::move(packedVerts), newBounds, std::move(packedExt)))
						{
							Renderer3D::UpdateMeshDynamicBuffers(dynClothMesh);
							ring.SlotRevisions[clothSlot] = clothState->Revision;
							updatedInPlace = true;
						}
					}
				}

				if (!updatedInPlace)
				{
					Asset::WModelData clothModelData;
					clothModelData.VertexLayoutId = Asset::WModelIO::kVertexLayoutStandard;
					clothModelData.Vertices.resize(vCount);
					for (size_t vi = 0; vi < vCount; ++vi)
					{
						clothModelData.Vertices[vi].Position = clothState->Positions[vi];
						clothModelData.Vertices[vi].Normal = hasNormals ? clothState->Normals[vi] : glm::vec3(0.0f, 0.0f, -1.0f);
						clothModelData.Vertices[vi].TexCoord = hasTexCoords ? clothState->TexCoords[vi] : glm::vec2(0.0f);
					}
					clothModelData.Bounds.Min = minB;
					clothModelData.Bounds.Max = maxB;
					clothModelData.Indices = clothState->Indices;
					if (hasTangents)
						clothModelData.Tangents = clothState->Tangents;

					std::string buildErr;
					dynClothMesh = Mesh::BuildFromWModel(
						std::move(clothModelData),
						"CharacterClothDynamic_" + std::to_string(eid) + "_" + std::to_string(clothSlot),
						&buildErr);
					if (!dynClothMesh)
					{
						purgeClothEntry(eid);
						continue;
					}
					if (ring.Slots[clothSlot])
						Renderer3D::PurgeMeshGpu(ring.Slots[clothSlot].get());
					ring.Slots[clothSlot] = dynClothMesh;
					ring.SlotRevisions[clothSlot] = clothState->Revision;
				}

				if (!m_DefaultClothMaterial)
				{
					m_DefaultClothMaterial = MaterialLibrary::Get().CreateDefault("CharacterCloth_DefaultFabric");
					if (m_DefaultClothMaterial)
					{
						m_DefaultClothMaterial->SetBaseColor(glm::vec4(0.56f, 0.14f, 0.14f, 1.0f));
						m_DefaultClothMaterial->SetMetallic(0.04f);
						m_DefaultClothMaterial->SetRoughness(0.76f);
						m_DefaultClothMaterial->SetSheen(0.65f);
						m_DefaultClothMaterial->SetSubsurface(0.18f);
						m_DefaultClothMaterial->SetSubsurfaceColor(glm::vec3(0.75f, 0.22f, 0.18f));
						m_DefaultClothMaterial->SetDoubleSided(true);
					}
				}

				Ref<Material> clothMaterial = m_DefaultClothMaterial;
				glm::vec4 clothColor = m_DefaultClothMaterial
					? m_DefaultClothMaterial->GetDesc().BaseColor
					: glm::vec4(0.56f, 0.14f, 0.14f, 1.0f);
				if (clothState->SimulatedSubmesh >= 0)
				{
					if (const auto* sk = scene.m_Registry.try_get<SkinnedMeshRendererComponent>(entity))
					{
						if (sk->Material.HasPath() || sk->Material.Identity.IsValid())
						{
							std::string mErr;
							if (Ref<Material> mat = ResolveMaterialAsset(sk->Material, &mErr))
								clothMaterial = mat;
						}
						else if (sk->Mesh.HasPath() || sk->Mesh.Identity.IsValid())
						{
							std::string skErr;
							if (Ref<Mesh> skMesh = ResolveMeshAsset(sk->Mesh, &skErr))
							{
								const auto& submeshes = skMesh->GetSubmeshes();
								const auto& slots = skMesh->GetMaterialSlots();
								const size_t smIdx = static_cast<size_t>(clothState->SimulatedSubmesh);
								if (smIdx < submeshes.size())
								{
									const int32_t mSlot = submeshes[smIdx].MaterialSlot;
									if (mSlot >= 0 && static_cast<size_t>(mSlot) < slots.size() && !slots[mSlot].empty())
									{
										std::string sErr;
										const AssetRef slotAsset { StringPool::Get().InternPath(slots[mSlot]), AssetId() };
										if (Ref<Material> mat = ResolveMaterialAsset(slotAsset, &sErr))
											clothMaterial = mat;
									}
								}
							}
						}
					}
				}
				else if (!scene.m_Registry.all_of<SkinnedMeshRendererComponent>(entity))
				{
					if (const auto* mr = scene.m_Registry.try_get<MeshRendererComponent>(entity))
					{
						clothColor = mr->Color;
						if (mr->Material.HasPath() || mr->Material.Identity.IsValid())
						{
							std::string mErr;
							if (Ref<Material> mat = ResolveMaterialAsset(mr->Material, &mErr))
								clothMaterial = mat;
						}
					}
				}

				const glm::mat4* modelMatrix = nullptr;
				if (scene.m_Registry.all_of<WorldTransformComponent>(entity))
					modelMatrix = &scene.m_Registry.get<WorldTransformComponent>(entity).Matrix;
				else
					modelMatrix = &scene.m_Registry.get_or_emplace<WorldTransformComponent>(entity, transform.GetLocalMatrix()).Matrix;
				const glm::mat4* renderMatrix = resolveRenderMatrix(entity, modelMatrix);

				FrameMeshDraw draw;
				draw.Entity = entity;
				draw.Model = renderMatrix;
				draw.MeshAsset = dynClothMesh;
				draw.SubmeshIndex = UINT32_MAX;
				draw.MaterialAsset = clothMaterial;
				draw.Color = clothColor;
				draw.Transparent = clothMaterial && clothMaterial->GetDesc().BlendMode == MaterialBlendMode::Transparent;
				draw.AlphaMasked = clothMaterial && clothMaterial->GetDesc().BlendMode == MaterialBlendMode::Masked;
				const MeshBounds& localBounds = dynClothMesh->GetBounds();
				TransformAabb(*modelMatrix, localBounds.Min, localBounds.Max, draw.WorldMin, draw.WorldMax);
				extract.Draws.push_back(std::move(draw));
			}
		}

// ----------------------------------------------------------------------------
		{
			auto whiteboxView = scene.m_Registry.view<TransformComponent, WhiteboxComponent>();
			for (auto entity : whiteboxView)
			{
				if (!scene.IsEntityInActiveDataLayers(entity))
					continue;
				if (scene.m_Registry.all_of<MeshRendererComponent>(entity))
				{
					const auto& mr = scene.m_Registry.get<MeshRendererComponent>(entity);
					if (mr.Mesh.HasPath() || mr.Mesh.Identity.IsValid())
						continue;
				}

				const auto& [transform, wb] =
					whiteboxView.get<TransformComponent, WhiteboxComponent>(entity);

				Ref<Mesh> mesh = GetOrCreateWhiteboxMesh(wb);
				if (!mesh)
					continue;

				Ref<Material> material;
				glm::vec4 color(0.40f, 0.42f, 0.45f, 1.0f);
				if (scene.m_Registry.all_of<MeshRendererComponent>(entity))
				{
					const auto& mr = scene.m_Registry.get<MeshRendererComponent>(entity);
					color = mr.Color;
					if (mr.Material.HasPath() || mr.Material.Identity.IsValid())
					{
						std::string error;
						material = ResolveMaterialAsset(mr.Material, &error);
					}
				}

				const glm::mat4* modelMatrix = nullptr;
				if (scene.m_Registry.all_of<WorldTransformComponent>(entity))
					modelMatrix = &scene.m_Registry.get<WorldTransformComponent>(entity).Matrix;
				else
					modelMatrix = &scene.m_Registry.get_or_emplace<WorldTransformComponent>(entity, transform.GetLocalMatrix()).Matrix;

				const glm::mat4* renderMatrix = resolveRenderMatrix(entity, modelMatrix);

				FrameMeshDraw draw;
				draw.Entity = entity;
				draw.Model = renderMatrix;
				draw.MeshAsset = mesh;
				draw.SubmeshIndex = UINT32_MAX;
				draw.MaterialAsset = material;
				draw.Color = color;
				draw.Transparent = material
					&& material->GetDesc().BlendMode == MaterialBlendMode::Transparent;
				const MeshBounds& localBounds = mesh->GetBounds();
				TransformAabb(*modelMatrix, localBounds.Min, localBounds.Max, draw.WorldMin, draw.WorldMax);
				extract.Draws.push_back(std::move(draw));
			}
		}

// ----------------------------------------------------------------------------
		{
			auto splineView = scene.m_Registry.view<TransformComponent, SplineComponent>();
			for (auto entity : splineView)
			{
				if (!scene.IsEntityInActiveDataLayers(entity))
					continue;
				const auto& [transform, splineComp] =
					splineView.get<TransformComponent, SplineComponent>(entity);

				if (!splineComp.ExtrudeRoad)
					continue;

				Ref<Mesh> mesh = GetOrCreateSplineMesh(scene, entity, splineComp);
				if (!mesh)
					continue;

				Ref<Material> material;
				glm::vec4 color(0.28f, 0.29f, 0.32f, 1.0f);
				if (splineComp.SplineMeshAsset.HasPath() || splineComp.SplineMeshAsset.Identity.IsValid())
				{
					std::string error;
					material = ResolveMaterialAsset(splineComp.SplineMeshAsset, &error);
				}
				if (!material && scene.m_Registry.all_of<MeshRendererComponent>(entity))
				{
					const auto& mr = scene.m_Registry.get<MeshRendererComponent>(entity);
					color = mr.Color;
					if (mr.Material.HasPath() || mr.Material.Identity.IsValid())
					{
						std::string error;
						material = ResolveMaterialAsset(mr.Material, &error);
					}
				}

				const glm::mat4* modelMatrix = nullptr;
				if (scene.m_Registry.all_of<WorldTransformComponent>(entity))
					modelMatrix = &scene.m_Registry.get<WorldTransformComponent>(entity).Matrix;
				else
					modelMatrix = &scene.m_Registry.get_or_emplace<WorldTransformComponent>(entity, transform.GetLocalMatrix()).Matrix;

				const glm::mat4* renderMatrix = resolveRenderMatrix(entity, modelMatrix);

				FrameMeshDraw draw;
				draw.Entity = entity;
				draw.Model = renderMatrix;
				draw.MeshAsset = mesh;
				draw.SubmeshIndex = UINT32_MAX;
				draw.MaterialAsset = material;
				draw.Color = color;
				draw.Transparent = material
					&& material->GetDesc().BlendMode == MaterialBlendMode::Transparent;
				const MeshBounds& localBounds = mesh->GetBounds();
				TransformAabb(*modelMatrix, localBounds.Min, localBounds.Max, draw.WorldMin, draw.WorldMax);
				extract.Draws.push_back(std::move(draw));
			}
		}

// ----------------------------------------------------------------------------
		{
			auto waterView = scene.m_Registry.view<TransformComponent, WaterBodyComponent>();
			for (auto entity : waterView)
			{
				if (!scene.IsEntityInActiveDataLayers(entity))
					continue;
				const auto& [transform, waterComp] =
					waterView.get<TransformComponent, WaterBodyComponent>(entity);

				glm::vec2 extents(
					transform.Scale.x > 1.01f ? transform.Scale.x : 100.0f,
					transform.Scale.z > 1.01f ? transform.Scale.z : 100.0f);

				float sceneTime = static_cast<float>(scene.GetTime().ElapsedSeconds);
				if (sceneTime <= 0.0001f)
				{
					m_WaterAccumulatedTime += (deltaSeconds > 0.0f && deltaSeconds < 1.0f) ? deltaSeconds : 0.016f;
					sceneTime = m_WaterAccumulatedTime;
				}

				std::vector<WaterMeshVertex> vertices;
				std::vector<uint32_t> indices;
				const uint32_t subs = std::clamp(static_cast<uint32_t>(waterComp.GridResolution), 8u, 64u);

				glm::mat4 waterModel(1.0f);
				if (waterComp.Type == WaterBodyComponent::WaterType::Ocean)
				{
					glm::vec3 camPos(0.0f);
					for (auto camEnt : scene.m_Registry.view<CameraComponent, TransformComponent>())
					{
						const auto& c = scene.m_Registry.get<CameraComponent>(camEnt);
						if (c.Primary)
						{
							camPos = scene.m_Registry.get<TransformComponent>(camEnt).Location;
							break;
						}
					}
					WaterSimulation::GenerateOceanCameraCenteredMesh(
						waterComp, camPos, 2.0f, 150.0f, 3500.0f, 48, 24, 64, sceneTime, vertices, indices);
					waterModel = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, transform.Location.y, 0.0f));
				}
				else
				{
					WaterSimulation::GenerateWaterSurfaceMesh(waterComp, extents, subs, sceneTime, vertices, indices);
					waterModel = glm::translate(glm::mat4(1.0f), transform.Location);
					waterModel = glm::rotate(waterModel, transform.Rotation.z, glm::vec3(0, 0, 1));
					waterModel = glm::rotate(waterModel, transform.Rotation.y, glm::vec3(0, 1, 0));
					waterModel = glm::rotate(waterModel, transform.Rotation.x, glm::vec3(1, 0, 0));
				}

				MeshDesc desc;
				desc.DebugName = "WaterSurfaceMesh";
				desc.Layout = Mesh::MakeStandardLayout();
				desc.VertexLayoutId = Mesh::kVertexLayoutStandard;
				desc.Indices = std::move(indices);
				desc.VertexData.resize(vertices.size() * sizeof(WaterMeshVertex));
				std::memcpy(desc.VertexData.data(), vertices.data(), desc.VertexData.size());

				Ref<Mesh> mesh = Mesh::Create(desc);
				if (!mesh)
					continue;

				const uint32_t entityId = static_cast<uint32_t>(entity);
				auto it = m_WaterMeshCache.find(entityId);
				if (it != m_WaterMeshCache.end() && it->second)
				{
					Renderer3D::PurgeMeshGpu(it->second.get());
				}
				m_WaterMeshCache[entityId] = mesh;
				m_WaterModelMatrices[entityId] = waterModel;

				FrameMeshDraw draw;
				draw.Entity = entity;
				draw.Model = &m_WaterModelMatrices[entityId];
				draw.MeshAsset = mesh;
				draw.SubmeshIndex = UINT32_MAX;
				draw.MaterialAsset = nullptr;
				const float alpha = std::clamp(1.0f - waterComp.WaterClarity * 0.02f, 0.6f, 0.95f);
				draw.Color = glm::vec4(waterComp.WaterColor, alpha);
				draw.Transparent = true;

				const MeshBounds& localBounds = mesh->GetBounds();
				TransformAabb(waterModel, localBounds.Min, localBounds.Max, draw.WorldMin, draw.WorldMax);
				extract.Draws.push_back(std::move(draw));
			}
		}

// ----------------------------------------------------------------------------
		Renderer3D::ExtractSceneLighting(scene, extract.Lights);
	}

	void Renderer3D::ExtractSceneLighting(const Scene& scene, LightRig& outLights, std::vector<GIProbeVolumeData>* outProbeVolumes)
	{
		const auto& reg = scene.GetRegistry();
		std::vector<DirectionalLightData> directionalLights;
		for (auto entity : reg.view<DirectionalLightComponent>())
		{
			if (!scene.IsEntityInActiveDataLayers(entity))
				continue;
			const auto& light = reg.get<DirectionalLightComponent>(entity);
			directionalLights.push_back({ light.Color, light.Intensity, light.Direction, light.CastShadow });
		}
		std::vector<PointLightData> pointLights;
		for (auto entity : reg.view<PointLightComponent>())
		{
			if (!scene.IsEntityInActiveDataLayers(entity))
				continue;
			const auto& light = reg.get<PointLightComponent>(entity);
			glm::vec3 position { 0.0f };
			if (const auto* world = reg.try_get<WorldTransformComponent>(entity))
				position = glm::vec3(world->Matrix[3]);
			else if (const auto* transform = reg.try_get<TransformComponent>(entity))
				position = transform->Location;
			pointLights.push_back({ light.Color, light.Intensity, position, light.Range, light.CastShadow });
		}
		std::vector<SpotLightData> spotLights;
		for (auto entity : reg.view<SpotLight3DComponent>())
		{
			if (!scene.IsEntityInActiveDataLayers(entity))
				continue;
			const auto& light = reg.get<SpotLight3DComponent>(entity);
			glm::mat4 worldMat(1.0f);
			if (const auto* world = reg.try_get<WorldTransformComponent>(entity))
				worldMat = world->Matrix;
			else if (const auto* transform = reg.try_get<TransformComponent>(entity))
				worldMat = transform->GetTransform();
			const glm::vec3 position = glm::vec3(worldMat[3]);
			glm::vec3 forward = -glm::vec3(worldMat[2]);
			if (glm::length(forward) > 1e-5f)
				forward = glm::normalize(forward);
			else
				forward = glm::vec3(0.0f, -1.0f, 0.0f);
			spotLights.push_back({
				light.Color,
				light.Intensity,
				position,
				light.Range,
				forward,
				light.InnerConeAngle,
				light.OuterConeAngle,
				light.CastShadow != 0
			});
		}
		AmbientLightData ambientLight;
		bool hasAmbient = false;
		for (auto entity : reg.view<AmbientLightComponent>())
		{
			const auto& light = reg.get<AmbientLightComponent>(entity);
			ambientLight = { light.Color, light.Intensity };
			hasAmbient = true;
			break;
		}
		bool hasWeather = false;
		WeatherAtmosphereParams weatherParams;
		if (!reg.view<WeatherSystemComponent>().empty())
		{
			weatherParams = WeatherSystem::GetAtmosphere(scene);
			hasWeather = true;
		}

		if (hasWeather)
		{
			const float dayWeight = glm::smoothstep(-1.0f, 1.0f, weatherParams.SunElevation);
			const glm::vec3 activeLightDir = (dayWeight > 0.5f) ? weatherParams.SunDirection : weatherParams.MoonDirection;
			const glm::vec3 activeLightColor = glm::mix(weatherParams.MoonLightColor, weatherParams.SunLightColor, dayWeight);
			float activeLightIntensity = glm::mix(weatherParams.MoonLightIntensity, weatherParams.SunLightIntensity, dayWeight);

			glm::vec3 camPos(0.0f);
			for (auto camEnt : reg.view<CameraComponent, TransformComponent>())
			{
				const auto& c = reg.get<CameraComponent>(camEnt);
				if (c.Primary)
				{
					camPos = reg.get<TransformComponent>(camEnt).Location;
					break;
				}
			}
			const float cloudShadow = WeatherSimulation::SampleCloudShadow(camPos, weatherParams, static_cast<float>(scene.GetTime().ElapsedSeconds));
			activeLightIntensity *= cloudShadow;

			if (directionalLights.empty())
			{
				directionalLights.push_back({ activeLightColor, activeLightIntensity, activeLightDir, false });
			}
			else
			{
				for (auto& dirLight : directionalLights)
				{
					dirLight.Color = activeLightColor;
					dirLight.Intensity = activeLightIntensity;
					dirLight.Direction = activeLightDir;
				}
			}

			if (!hasAmbient)
			{
				ambientLight = { weatherParams.AmbientColor, 1.0f };
				hasAmbient = true;
			}
			else
			{
				ambientLight.Color = weatherParams.AmbientColor;
			}
		}

		std::vector<AreaLightData> areaLights;
		for (auto entity : reg.view<AreaLightComponent>())
		{
			if (!scene.IsEntityInActiveDataLayers(entity))
				continue;
			const auto& area = reg.get<AreaLightComponent>(entity);
			if (!area.IsEnabled() || area.Intensity <= 0.0f)
				continue;
			glm::mat4 worldMat(1.0f);
			if (const auto* world = reg.try_get<WorldTransformComponent>(entity))
				worldMat = world->Matrix;
			else if (const auto* transform = reg.try_get<TransformComponent>(entity))
				worldMat = transform->GetTransform();
			const float sx = std::max(glm::length(glm::vec3(worldMat[0])), 1e-4f);
			const float sy = std::max(glm::length(glm::vec3(worldMat[1])), 1e-4f);
			const glm::vec3 right = glm::vec3(worldMat[0]) / sx;
			glm::vec3 forward = -glm::vec3(worldMat[2]);
			forward = glm::length(forward) > 1e-5f ? glm::normalize(forward) : glm::vec3(0.0f, -1.0f, 0.0f);
			areaLights.push_back({
				area.Color,
				area.Intensity,
				glm::vec3(worldMat[3]),
				forward,
				right,
				area.Width * sx,
				area.Height * sy,
				area.Range,
				area.SpecularScale,
				area.Softness,
				area.Shape,
				area.IsTwoSided(),
				area.CastsShadow()
			});
		}

		const bool glDepthConvention = Renderer::GetBackendName() != "vulkan";
		outLights = Renderer3D::BuildLightRig(directionalLights, pointLights, spotLights, areaLights,
			hasAmbient ? &ambientLight : nullptr, glDepthConvention);

		std::vector<GIProbeVolumeData> probeVolumes;
		for (auto entity : reg.view<GIProbeVolumeComponent>())
		{
			if (!scene.IsEntityInActiveDataLayers(entity))
				continue;
			const auto& vol = reg.get<GIProbeVolumeComponent>(entity);
			glm::mat4 worldMat(1.0f);
			if (const auto* world = reg.try_get<WorldTransformComponent>(entity))
				worldMat = world->Matrix;
			else if (const auto* transform = reg.try_get<TransformComponent>(entity))
				worldMat = transform->GetTransform();

			const glm::vec3 col0 = glm::vec3(worldMat[0]);
			const glm::vec3 col1 = glm::vec3(worldMat[1]);
			const glm::vec3 col2 = glm::vec3(worldMat[2]);
			const float sx = glm::length(col0);
			const float sy = glm::length(col1);
			const float sz = glm::length(col2);
			const glm::vec3 worldScale(
				sx > 1e-5f ? sx : 1.0f,
				sy > 1e-5f ? sy : 1.0f,
				sz > 1e-5f ? sz : 1.0f);

			GIProbeVolumeData data;
			data.Center = glm::vec3(worldMat[3]);
			data.WorldHalfExtents = glm::max(glm::abs(vol.Extents) * worldScale, glm::vec3(0.05f));
			data.Rotation = glm::mat3(
				sx > 1e-5f ? (col0 / sx) : glm::vec3(1.0f, 0.0f, 0.0f),
				sy > 1e-5f ? (col1 / sy) : glm::vec3(0.0f, 1.0f, 0.0f),
				sz > 1e-5f ? (col2 / sz) : glm::vec3(0.0f, 0.0f, 1.0f));
			data.BlendDistance = std::max(0.05f, vol.BlendDistance);
			data.SkyBounceTint = vol.SkyBounceTint;
			data.BounceIntensity = std::max(0.0f, vol.BounceIntensity);
			data.GroundBounceColor = vol.GroundBounceColor;
			data.GridCountX = std::clamp<uint8_t>(vol.GridCountX, 1, 16);
			data.GridCountY = std::clamp<uint8_t>(vol.GridCountY, 1, 16);
			data.GridCountZ = std::clamp<uint8_t>(vol.GridCountZ, 1, 16);
			data.Enabled = vol.IsEnabled();
			data.AutoSyncWeather = vol.AutoSyncWeather();
			probeVolumes.push_back(data);
		}

		if (outProbeVolumes)
			*outProbeVolumes = probeVolumes;

		glm::vec3 extractCamPos(0.0f, 5.0f, 10.0f);
		for (auto camEnt : reg.view<CameraComponent, TransformComponent>())
		{
			const auto& c = reg.get<CameraComponent>(camEnt);
			if (c.Primary)
			{
				extractCamPos = reg.get<TransformComponent>(camEnt).Location;
				break;
			}
		}
		const glm::vec3 skyZenith = hasWeather
			? glm::vec3(weatherParams.SkyZenithColor)
			: (hasAmbient ? ambientLight.Color * 0.9f : glm::vec3(0.24f, 0.36f, 0.62f));
		const glm::vec3 skyHorizon = hasWeather
			? glm::vec3(weatherParams.SkyHorizonColor)
			: (hasAmbient ? ambientLight.Color * 1.05f : glm::vec3(0.45f, 0.52f, 0.65f));
		const glm::vec3 skyGround = hasWeather
			? glm::vec3(weatherParams.SkyGroundColor)
			: (hasAmbient ? ambientLight.Color * 0.55f : glm::vec3(0.18f, 0.16f, 0.14f));

		Renderer3D::ConfigureGlobalIllumination(
			outLights,
			extractCamPos,
			0.55f,
			skyZenith,
			skyHorizon,
			skyGround,
			probeVolumes,
			1.0f,
			1.0f);
	}

	void SceneRenderer::RecordSubmit(const Camera& camera, const glm::mat4& cameraTransform, Entity selectedEntity)
	{
		if (!m_ActiveScene)
			return;

		WLD_TRACE_SCOPE("Scene.Submit");
		WLD_MEM_TAG("Renderer");
		const auto sceneStart = std::chrono::steady_clock::now();
		static const bool s_StageTimingEnabled = []() {
			const char* env = std::getenv("WLD_FRAME_TIMING");
			return env && env[0] != '\0' && env[0] != '0';
		}();
		const auto stageNow = []() {
			return std::chrono::steady_clock::now();
		};
		auto stageT0 = s_StageTimingEnabled ? stageNow() : std::chrono::steady_clock::time_point{};
		double stAnim = 0.0, stExtract = 0.0, stLod = 0.0, stShadow = 0.0, stLocalShadow = 0.0;
		double stProbe = 0.0, stMeshlet = 0.0, stMain = 0.0, stVel = 0.0, stPp = 0.0, stOverlay = 0.0;
		const bool isVulkanBackend = (Renderer::GetBackendName() == "vulkan");
		const LightingSettingsComponent lightingSettings = LightingPostProcessMath::ResolveActiveSettings(m_ActiveScene);
		const glm::mat4 viewMat = glm::inverse(cameraTransform);
		const glm::mat4 unjitteredAdaptedProj = AdaptViewProjectionForOffscreen(camera.GetProjectionMatrix(), isVulkanBackend);
		const glm::mat4 unjitteredVP = unjitteredAdaptedProj * viewMat;

		const glm::vec3 currCamPos = glm::vec3(cameraTransform[3]);
		const glm::vec3 currCamFwd = glm::length(glm::vec3(cameraTransform[2])) > 1e-5f
			? -glm::normalize(glm::vec3(cameraTransform[2]))
			: glm::vec3(0.0f, 0.0f, -1.0f);
		const bool cameraStationary = m_HasPrevCameraState &&
			(m_LastTemporalScene == m_ActiveScene) &&
			(glm::distance(currCamPos, m_PrevCameraPos) < 1e-4f) &&
			(glm::dot(currCamFwd, m_PrevCameraForward) > 0.999995f);
		if (cameraStationary)
		{
			if (m_StationaryFrameCount < 1000u)
				++m_StationaryFrameCount;
		}
		else
		{
			m_StationaryFrameCount = 0u;
		}

		const bool applyTaaJitter = lightingSettings.IsEnabled() && lightingSettings.IsTaaEnabled() && (m_Samples == 1);
		const float jitterConvergenceScale = 1.0f - glm::smoothstep(8.0f, 20.0f, static_cast<float>(m_StationaryFrameCount));
		const glm::vec2 currJitterNdc = (applyTaaJitter && jitterConvergenceScale > 1e-4f)
			? (LightingPostProcessMath::ComputeHaltonJitter(m_FrameCounter, m_Width, m_Height) * jitterConvergenceScale)
			: glm::vec2(0.0f);

		glm::mat4 jitteredRawProj = camera.GetProjectionMatrix();
		if (applyTaaJitter)
		{
			jitteredRawProj[2][0] += currJitterNdc.x;
			jitteredRawProj[2][1] += currJitterNdc.y;
		}
		const Camera sceneCamera3D(jitteredRawProj);
		const glm::mat4 jitteredAdaptedProj = AdaptViewProjectionForOffscreen(jitteredRawProj, isVulkanBackend);
		glm::mat4 viewProjection = jitteredAdaptedProj * viewMat;

		const glm::mat4 unadaptedViewProj = camera.GetProjectionMatrix() * viewMat;
		AnimGraphSystem::SetCameraContext(currCamPos, &unadaptedViewProj);
		m_ActiveScene->EnsureWorldTransforms();
		m_ActiveScene->EnsureAnimationAdvanced(Timestep(m_DeltaSeconds));
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stAnim = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}
		const uint32_t slot = FrameSlot();
		const double gpuMilliseconds = ReadGpuTiming(slot);
		m_CameraBuffers[slot]->SetData(&viewProjection, sizeof(glm::mat4));
		if (m_UnjitteredCameraBuffers[slot])
			m_UnjitteredCameraBuffers[slot]->SetData(&unjitteredVP, sizeof(glm::mat4));

		m_ActiveScene->EnsureRenderExtract(m_DeltaSeconds);
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stExtract = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}
		FrameExtract& extract = m_ActiveScene->RenderExtract();
		std::vector<FrameMeshDraw>& draws = extract.Draws;

		MeshLODManager::Get().ResetStats();
		const glm::vec3 cameraPos = glm::vec3(cameraTransform[3]);

		const auto& reg = static_cast<const Scene&>(*m_ActiveScene).GetRegistry();
		std::unordered_set<uint32_t> culledEntities;

		auto lodView = reg.view<MeshLODComponent>();
		for (auto entity : lodView)
		{
			if (!m_ActiveScene->IsEntityInActiveDataLayers(entity))
				continue;
			glm::vec3 entityPos(0.0f);
			if (const auto* wt = reg.try_get<WorldTransformComponent>(entity))
				entityPos = glm::vec3(wt->Matrix[3]);
			else if (const auto* tc = reg.try_get<TransformComponent>(entity))
				entityPos = tc->Location;

			const float dist = glm::distance(cameraPos, entityPos);
			auto& mutReg = const_cast<entt::registry&>(reg);
			auto& comp = mutReg.get<MeshLODComponent>(entity);
			const uint8_t targetLOD = MeshLODManager::Get().EvaluateLOD(dist, comp, comp.CurrentLOD);
			comp.CurrentLOD = targetLOD;
			MeshLODManager::Get().RecordLODResult(targetLOD);

			if (targetLOD == MeshLODEvaluator::kCulled)
			{
				culledEntities.insert(static_cast<uint32_t>(entity));
			}
		}

		if (m_LastTemporalScene != m_ActiveScene)
			m_EntityLodCache.clear();
		const auto getEntityLodLevels = [&](entt::entity ent, const Ref<Mesh>& fallbackMesh) -> const EntityLodRefCache*
		{
			PathId basePathId;
			if (const auto* mr = reg.try_get<MeshRendererComponent>(ent); mr && mr->Mesh.HasPath())
				basePathId = mr->Mesh.Path;
			else if (const auto* sm = reg.try_get<SkinnedMeshRendererComponent>(ent); sm && sm->Mesh.HasPath())
				basePathId = sm->Mesh.Path;
			else if (fallbackMesh)
			{
				const std::string& debugName = fallbackMesh->GetDesc().DebugName;
				if (debugName.size() >= 7 && debugName.compare(debugName.size() - 7, 7, ".wmodel") == 0)
					basePathId = StringPool::Get().InternPath(debugName);
			}
			if (!basePathId.IsValid())
				return nullptr;

			const uint32_t eid = static_cast<uint32_t>(ent);
			EntityLodRefCache& entry = m_EntityLodCache[eid];
			if (entry.BasePath != basePathId)
			{
				entry.BasePath = basePathId;
				for (AssetRef& lvl : entry.Levels)
					lvl = AssetRef {};
				const std::string& basePath = StringPool::Get().PathOf(basePathId);
				std::filesystem::path p(basePath);
				std::string ext = p.extension().string();
				for (char& c : ext)
					if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
				if (ext == ".wmodel")
				{
					const std::filesystem::path parentDir = p.parent_path();
					std::string stem = p.stem().string();
					const size_t lodPos = stem.rfind("_LOD");
					if (lodPos != std::string::npos && lodPos + 4 < stem.size())
					{
						bool allDigits = true;
						for (size_t i = lodPos + 4; i < stem.size(); ++i)
						{
							if (stem[i] < '0' || stem[i] > '9') { allDigits = false; break; }
						}
						if (allDigits)
							stem = stem.substr(0, lodPos);
					}
					for (uint32_t level = 1u; level <= 7u; ++level)
					{
						const std::string lodFilename = stem + "_LOD" + std::to_string(level) + ".wmodel";
						const std::filesystem::path lodPath = parentDir.empty()
							? std::filesystem::path(lodFilename) : (parentDir / lodFilename);
						entry.Levels[level] = AssetRef::FromPath(lodPath.generic_string());
					}
				}
			}
			return &entry;
		};

		std::vector<FrameMeshDraw> crossFadeDraws;
		for (auto& draw : draws)
		{
			if (draw.Entity == entt::null || !reg.valid(draw.Entity))
				continue;
			if (const auto* lodComp = reg.try_get<MeshLODComponent>(draw.Entity))
			{
				const uint8_t currentLOD = lodComp->CurrentLOD;
				const Ref<Mesh> baseLod0Mesh = draw.MeshAsset;
				const EntityLodRefCache* lodRefs = lodComp->CustomMeshOverride.HasPath()
					? nullptr : getEntityLodLevels(draw.Entity, baseLod0Mesh);
				if (currentLOD >= 1 && currentLOD != MeshLODEvaluator::kCulled)
				{
					Ref<Mesh> lodMesh;
					std::string err;

					if (lodComp->CustomMeshOverride.HasPath())
					{
						lodMesh = ResolveMeshNonBlocking(lodComp->CustomMeshOverride, &err);
					}
					else if (lodRefs)
					{
						const uint32_t clamped = std::min<uint32_t>(currentLOD, 7u);
						if (lodRefs->Levels[clamped].HasPath())
							lodMesh = ResolveMeshNonBlocking(lodRefs->Levels[clamped], &err);
						if (!lodMesh)
						{
							for (uint32_t fallback = clamped - 1u; fallback >= 1u; --fallback)
							{
								if (!lodRefs->Levels[fallback].HasPath())
									continue;
								if (Ref<Mesh> cachedFallback = Mesh::FindCachedWModel(lodRefs->Levels[fallback].Path))
								{
									lodMesh = cachedFallback;
									break;
								}
							}
						}
					}

					if (lodMesh)
					{
						draw.MeshAsset = lodMesh;
						if (draw.SubmeshIndex != UINT32_MAX && (!lodMesh->HasSubmeshes() || draw.SubmeshIndex >= lodMesh->GetSubmeshes().size()))
							draw.SubmeshIndex = UINT32_MAX;
					}
				}

				if (lodComp->EnableCrossFade != 0 && currentLOD != MeshLODEvaluator::kCulled && currentLOD < lodComp->MaxLODLevel && lodRefs)
				{
					const float dists[7] = {
						lodComp->LOD1Distance, lodComp->LOD2Distance, lodComp->LOD3Distance,
						lodComp->LOD4Distance, lodComp->LOD5Distance, lodComp->LOD6Distance, lodComp->LOD7Distance
					};
					const float nextDist = (currentLOD < 7u) ? dists[currentLOD] : 0.0f;
					const float band = std::max(0.5f, lodComp->Hysteresis);
					const uint32_t nextLevel = static_cast<uint32_t>(currentLOD) + 1u;
					if (nextDist > 0.0f && nextLevel <= 7u && lodRefs->Levels[nextLevel].HasPath()
						&& lodComp->CurrentDistance > nextDist - band && lodComp->CurrentDistance < nextDist + band)
					{
						const float t = std::clamp((lodComp->CurrentDistance - (nextDist - band)) / (2.0f * band), 0.02f, 0.98f);
						std::string nextErr;
						if (Ref<Mesh> nextMesh = ResolveMeshNonBlocking(lodRefs->Levels[nextLevel], &nextErr);
							nextMesh && nextMesh != draw.MeshAsset)
						{
							draw.LodFadeByte = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::round((1.0f - t) * 126.0f)) + 1, 1, 127));
							FrameMeshDraw fadeDraw = draw;
							fadeDraw.MeshAsset = nextMesh;
							if (fadeDraw.SubmeshIndex != UINT32_MAX && (!nextMesh->HasSubmeshes() || fadeDraw.SubmeshIndex >= nextMesh->GetSubmeshes().size()))
								fadeDraw.SubmeshIndex = UINT32_MAX;
							fadeDraw.LodFadeByte = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::round(t * 127.0f)) + 128, 128, 255));
							crossFadeDraws.push_back(std::move(fadeDraw));
						}
					}
				}
				(void)baseLod0Mesh;

				if (MeshLODManager::Get().IsLODColorationEnabled())
				{
					draw.Color = MeshLODManager::Get().GetLODColor(currentLOD);
				}
			}
		}
		for (FrameMeshDraw& cfd : crossFadeDraws)
			draws.push_back(std::move(cfd));

		const auto resolveShadowMesh = [&](const FrameMeshDraw& draw, uint32_t targetLod) -> Ref<Mesh>
		{
			if (!draw.MeshAsset || draw.MeshAsset->GetIndexCount() < 45000u || draw.Entity == entt::null)
				return draw.MeshAsset;
			const EntityLodRefCache* lodRefs = getEntityLodLevels(draw.Entity, draw.MeshAsset);
			if (!lodRefs)
				return draw.MeshAsset;
			const uint32_t clamped = std::min<uint32_t>(targetLod, 7u);
			for (uint32_t lvl = clamped; lvl >= 1u; --lvl)
			{
				const AssetRef& candidate = lodRefs->Levels[lvl];
				if (!candidate.HasPath())
					continue;
				Ref<Mesh> lodMesh = Mesh::FindCachedWModel(candidate.Path);
				if (!lodMesh && !Mesh::IsWModelMissing(candidate.Path))
				{
					std::string err;
					lodMesh = ResolveMeshNonBlocking(candidate, &err);
				}
				if (lodMesh
					&& lodMesh->GetIndexCount() < draw.MeshAsset->GetIndexCount()
					&& lodMesh->GetVertexLayoutId() == draw.MeshAsset->GetVertexLayoutId()
					&& lodMesh->HasSkin8() == draw.MeshAsset->HasSkin8()
					&& (draw.SubmeshIndex == UINT32_MAX || lodMesh->GetSubmeshes().size() == draw.MeshAsset->GetSubmeshes().size()))
				{
					return lodMesh;
				}
			}
			return draw.MeshAsset;
		};
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stLod = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}

// ----------------------------------------------------------------------------
		const bool cullingEnabled = RenderSettings::CullingEnabled();
		std::vector<uint32_t> visibleDraws;
		visibleDraws.reserve(draws.size());
		double cullMilliseconds = 0.0;
		{
			const auto cullStart = std::chrono::steady_clock::now();
			const size_t drawCount = draws.size();
			const FrustumPlanes cameraFrustum = ExtractFrustumPlanes(viewProjection);
			auto* visibleMask = static_cast<std::uint8_t*>(FrameArena::Get().Allocate(drawCount, alignof(std::uint8_t)));
			if (!cullingEnabled)
			{
				for (uint32_t index = 0; index < drawCount; ++index)
				{
					if (culledEntities.find(static_cast<uint32_t>(draws[index].Entity)) == culledEntities.end())
						visibleDraws.push_back(index);
				}
			}
			else
			{
				if (m_ActiveScene->GetOctree().GetTotalElementCount() > 0)
				{
					std::vector<uint32_t> octreeVisibleEntities;
					m_ActiveScene->GetOctree().QueryFrustum(cameraFrustum, octreeVisibleEntities);
					std::unordered_set<uint32_t> octreeVisibleSet(octreeVisibleEntities.begin(), octreeVisibleEntities.end());

					for (size_t index = 0; index < drawCount; ++index)
					{
						const uint32_t entId = static_cast<uint32_t>(draws[index].Entity);
						if (culledEntities.find(entId) != culledEntities.end())
						{
							visibleMask[index] = 0;
						}
						else if (octreeVisibleSet.find(entId) != octreeVisibleSet.end())
						{
							visibleMask[index] = 1;
						}
						else if (!m_ActiveScene->m_Registry.valid(draws[index].Entity)
							|| m_ActiveScene->m_Registry.all_of<WaterBodyComponent>(draws[index].Entity)
							|| m_ActiveScene->m_Registry.all_of<WhiteboxComponent>(draws[index].Entity)
							|| m_ActiveScene->m_Registry.all_of<SplineComponent>(draws[index].Entity))
						{
							visibleMask[index] = AabbInFrustum(cameraFrustum, draws[index].WorldMin, draws[index].WorldMax) ? 1 : 0;
						}
						else
						{
							visibleMask[index] = 0;
						}
					}
				}
				else
				{
					const auto getAabb = [&draws](std::size_t i, glm::vec3& outMin, glm::vec3& outMax)
					{
						outMin = draws[i].WorldMin;
						outMax = draws[i].WorldMax;
					};
					const std::size_t tileCount = Math::Simd::AabbCullTileCount(drawCount);
					const auto cullTile = [&](std::size_t tile)
					{
						Math::Simd::AabbInFrustumTile(cameraFrustum.Planes, drawCount, tile, getAabb, visibleMask);
					};

					if (drawCount >= kParallelCullThreshold && JobSystem::IsRunning() && JobSystem::ParallelAllowed())
					{
						JobSystem::ParallelFor(static_cast<uint32_t>(tileCount), 4, cullTile);
					}
					else
					{
						for (std::size_t tile = 0; tile < tileCount; ++tile)
							cullTile(tile);
					}

					for (size_t index = 0; index < drawCount; ++index)
					{
						if (culledEntities.find(static_cast<uint32_t>(draws[index].Entity)) != culledEntities.end())
							visibleMask[index] = 0;
					}
				}

				for (uint32_t index = 0; index < drawCount; ++index)
					if (visibleMask[index] != 0u)
						visibleDraws.push_back(index);
			}
			cullMilliseconds = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - cullStart).count();
			WLD_TRACE_COUNTER("Scene.CullUs", static_cast<int64_t>(cullMilliseconds * 1000.0));
		}
		uint32_t shadowCasters = 0;

		LightRig lightRig = extract.Lights;

		const bool csmDebugActive = Renderer3D::IsCascadeDebugVisualization() || (std::getenv("WLD_CSM_DEBUG") != nullptr && std::strcmp(std::getenv("WLD_CSM_DEBUG"), "0") != 0);
		if (!RenderSettings::ShadowsEnabled() && !csmDebugActive && lightRig.ShadowCaster)
		{
			lightRig.ShadowCaster = false;
			lightRig.Uniforms.ShadowParams.x = 0.0f;
		}

		glm::mat4 cascadeVP[4] = { glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };
		if (lightRig.ShadowCaster && !draws.empty())
		{
			const glm::mat4& proj = camera.GetProjectionMatrix();
			float fovY = glm::radians(60.0f);
			float aspect = 16.0f / 9.0f;
			float nearClip = 0.1f;
			if (proj[1][1] > 0.001f && proj[0][0] > 0.001f)
			{
				fovY = 2.0f * std::atan(1.0f / proj[1][1]);
				aspect = proj[1][1] / proj[0][0];
			}
			if (std::abs(proj[2][2] - 1.0f) > 0.001f && std::abs(proj[3][2]) > 0.001f)
			{
				nearClip = std::abs(proj[3][2] / (proj[2][2] - 1.0f));
				nearClip = std::max(0.05f, std::min(nearClip, 2.0f));
			}

			CSMConfig config;
			config.CascadeCount = 4;
			config.MaxShadowDistance = 200.0f;
			config.SplitLambda = 0.85f;
			config.ShadowResolution = Renderer3D::GetShadowMapSize() / 2;

			const glm::vec3 lightDir = glm::normalize(glm::vec3(lightRig.Uniforms.Lights[0].DirectionRange));
			std::array<CSMCascade, kMaxShadowCascades> cascades;
			CSM::BuildCascades(fovY, aspect, nearClip, cameraTransform, lightDir, config, cascades);

			const bool isVulkan = (Renderer::GetBackendName() == "vulkan");
			glm::vec4 splits(cascades[0].SplitDistance, cascades[1].SplitDistance,
							 cascades[2].SplitDistance, cascades[3].SplitDistance);
			for (int i = 0; i < 4; ++i)
			{
				cascadeVP[i] = AdaptViewProjectionForOffscreen(cascades[i].ViewProjection, isVulkan);
			}
			Renderer3D::ApplyShadowCascades(lightRig, cascadeVP, splits);
		}

		lightRig.Uniforms.CameraPositionAO.x = cameraPos.x;
		lightRig.Uniforms.CameraPositionAO.y = cameraPos.y;
		lightRig.Uniforms.CameraPositionAO.z = cameraPos.z;
		// Signal 3D shaders to emit unbounded Linear HDR radiance into RGBA16F (tonemapping happens in LightingPostProcess).
		lightRig.Uniforms.SkyIrradianceSH[2].w = 2.0f;
		m_LightBuffers[slot]->SetData(&lightRig.Uniforms, sizeof(lightRig.Uniforms));
		if (m_DynamicLightBuffers[slot] && !lightRig.DynamicLights.empty())
		{
			m_DynamicLightBuffers[slot]->SetData(lightRig.DynamicLights.data(),
				lightRig.DynamicLights.size() * sizeof(GpuLightEx));
		}
		if (m_LocalShadowBuffers[slot])
		{
			m_LocalShadowBuffers[slot]->SetData(&lightRig.LocalShadows, sizeof(LocalShadowUniforms));
		}

		// M4: Real-Time / Auto-Cached 2-Bounce World-Space Raytraced GI Probe Grid
		if (m_ActiveScene && m_GIProbeVolumesBuffers[slot] && m_GIProbeGridBuffers[slot])
		{
			std::vector<GIProbeVolumeData> activeGiVols;
			const auto& sceneReg = static_cast<const Scene&>(*m_ActiveScene).GetRegistry();
			for (auto giEnt : sceneReg.view<GIProbeVolumeComponent>())
			{
				if (!m_ActiveScene->IsEntityInActiveDataLayers(giEnt))
					continue;
				const auto& gv = sceneReg.get<GIProbeVolumeComponent>(giEnt);
				if (!gv.IsEnabled() || gv.BounceIntensity <= 0.0f)
					continue;
				glm::mat4 wm(1.0f);
				if (const auto* w = sceneReg.try_get<WorldTransformComponent>(giEnt))
					wm = w->Matrix;
				else if (const auto* tr = sceneReg.try_get<TransformComponent>(giEnt))
					wm = tr->GetTransform();
				const float sx = std::max(glm::length(glm::vec3(wm[0])), 1e-4f);
				const float sy = std::max(glm::length(glm::vec3(wm[1])), 1e-4f);
				const float sz = std::max(glm::length(glm::vec3(wm[2])), 1e-4f);
				GIProbeVolumeData vd;
				vd.Center = glm::vec3(wm[3]);
				vd.WorldHalfExtents = glm::max(glm::abs(gv.Extents) * glm::vec3(sx, sy, sz), glm::vec3(0.1f));
				vd.Rotation = glm::mat3(glm::vec3(wm[0]) / sx, glm::vec3(wm[1]) / sy, glm::vec3(wm[2]) / sz);
				vd.BlendDistance = std::max(0.05f, gv.BlendDistance);
				vd.SkyBounceTint = gv.SkyBounceTint;
				vd.BounceIntensity = gv.BounceIntensity;
				vd.GroundBounceColor = gv.GroundBounceColor;
				vd.GridCountX = gv.GridCountX;
				vd.GridCountY = gv.GridCountY;
				vd.GridCountZ = gv.GridCountZ;
				vd.Enabled = true;
				vd.AutoSyncWeather = gv.AutoSyncWeather();
				activeGiVols.push_back(vd);
			}

			// Poll completion of background async GI probe bake without blocking the render thread
			if (m_AsyncGIBakeRunning && m_AsyncGIBakeFuture.valid())
			{
				if (m_AsyncGIBakeFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
				{
					m_LastGIBake = m_AsyncGIBakeFuture.get();
					m_LastGISceneHash = m_AsyncGITargetHash;
					m_AsyncGIBakeRunning = false;
					for (uint32_t s = 0; s < kFramesInFlight; ++s)
						m_GIBakeUploaded[s] = false;
					GIProbeSolver::PublishLiveBakeResult(m_LastGIBake);
					GIProbeSolver::ReportBakeCompleted(
						m_LastGIBake.TotalProbeCount,
						m_LastGIBake.RaysPerProbe,
						m_LastGIBake.AverageSkyVisibility,
						m_LastGIBake.BakeDurationMs,
						m_AsyncGIBakeManual);
					WLD_CORE_INFO("[gi-bake] Async GI probe bake finished ({0}): {1} probes, {2} rays/probe, skyVis={3:.1f}%, {4:.1f} ms",
						m_AsyncGIBakeManual ? "manual" : "auto",
						m_LastGIBake.TotalProbeCount,
						m_LastGIBake.RaysPerProbe,
						m_LastGIBake.AverageSkyVisibility * 100.0f,
						m_LastGIBake.BakeDurationMs);
				}
				else if (m_AsyncGIProgress)
				{
					GIProbeSolver::SetBakingState(true, m_AsyncGIProgress->load(std::memory_order_relaxed), m_AsyncGIRays);
				}
			}

			const bool forceBake = GIProbeSolver::ConsumeForceRebuild();
			if (!activeGiVols.empty())
			{
				if (!m_AsyncGIBakeRunning)
				{
					const auto proxies = GIProbeSolver::ExtractSceneProxies(*m_ActiveScene);
					const uint64_t sceneHash = GIProbeSolver::ComputeSceneHash(proxies, activeGiVols, lightRig);
					if (forceBake || sceneHash != m_LastGISceneHash || m_LastGIBake.Volumes.empty())
					{
						const uint32_t rays = forceBake ? 128u : 64u;
						m_AsyncGIProgress = std::make_shared<std::atomic<float>>(0.01f);
						m_AsyncGIBakeRunning = true;
						m_AsyncGIBakeManual = forceBake;
						m_AsyncGIRays = rays;
						m_AsyncGITargetHash = sceneHash;
						GIProbeSolver::SetBakingState(true, 0.01f, rays);

						auto progressPtr = m_AsyncGIProgress;
						LightRig rigCopy = lightRig;
						m_AsyncGIBakeFuture = std::async(std::launch::async,
							[proxies, activeGiVols, rigCopy, rays, progressPtr]()
							{
								return GIProbeSolver::BakeProbes(proxies, activeGiVols, rigCopy, rays, true, progressPtr.get());
							});
					}
				}
				else if (forceBake)
				{
					m_AsyncGIBakeManual = true;
				}
			}
			else if (!m_LastGIBake.Volumes.empty() || forceBake)
			{
				m_LastGIBake = GIBakeResult {};
				m_LastGISceneHash = 0;
				GIProbeSolver::PublishLiveBakeResult(m_LastGIBake);
				GIProbeSolver::ReportBakeCompleted(0u, 64u, 1.0f, 0.0f, forceBake);
				for (uint32_t s = 0; s < kFramesInFlight; ++s)
					m_GIBakeUploaded[s] = false;
			}

			if (!m_GIBakeUploaded[slot])
			{
				std::vector<GpuGIProbeVolume> uploadVols(GIProbeSolver::MaxProbeVolumes);
				for (size_t i = 0; i < std::min(m_LastGIBake.Volumes.size(), uploadVols.size()); ++i)
					uploadVols[i] = m_LastGIBake.Volumes[i];
				m_GIProbeVolumesBuffers[slot]->SetData(uploadVols.data(), uploadVols.size() * sizeof(GpuGIProbeVolume));
				if (!m_LastGIBake.Probes.empty())
				{
					const size_t probeCount = std::min<size_t>(m_LastGIBake.Probes.size(), GIProbeSolver::MaxTotalProbes);
					m_GIProbeGridBuffers[slot]->SetData(m_LastGIBake.Probes.data(), probeCount * sizeof(GpuGIProbeIrradiance));
				}
				m_GIBakeUploaded[slot] = true;
			}
		}

		const Renderer3D::Statistics statsBeforeScene = Renderer3D::GetStats();
		m_CommandBuffers[slot]->Begin();
		BeginGpuTiming(slot);

		double shadowPassMilliseconds = 0.0;
		if (lightRig.Uniforms.ShadowParams.x > 0.5f)
		{
			const auto shadowStart = std::chrono::steady_clock::now();
			std::vector<Rhi::ClearValue> shadowClears(2);
			shadowClears[1].IsDepthStencil = true;
			shadowClears[1].DepthStencil.Depth = 1.0f;
			m_CommandBuffers[slot]->BeginRenderPass(Renderer3D::GetShadowRenderPass(),
				Renderer3D::GetShadowFramebuffer(), shadowClears);
			m_CommandBuffers[slot]->BindDescriptorSet(m_GlobalDescriptorSets[slot], 0);

			Renderer3D::BeginShadowPass(m_CommandBuffers[slot]);

			const float fullSize = static_cast<float>(Renderer3D::GetShadowMapSize());
			const float halfSize = fullSize * 0.5f;

			for (uint32_t c = 0; c < 4; ++c)
			{
				const float quadX = static_cast<float>(c % 2) * halfSize;
				const float quadY = static_cast<float>(c / 2) * halfSize;
				m_CommandBuffers[slot]->SetViewport({ quadX, quadY, halfSize, halfSize, 0.0f, 1.0f });
				m_CommandBuffers[slot]->SetScissor({ static_cast<int32_t>(quadX), static_cast<int32_t>(quadY),
													 static_cast<uint32_t>(halfSize), static_cast<uint32_t>(halfSize) });
				Renderer3D::SetShadowCascade(c);

				std::vector<uint32_t> shadowDraws;
				if (cullingEnabled)
				{
					const FrustumPlanes cascadeFrustum = ExtractFrustumPlanes(cascadeVP[c]);
					shadowDraws.reserve(draws.size());
					for (uint32_t index = 0; index < draws.size(); ++index)
					{
						const FrameMeshDraw& draw = draws[index];
						if (culledEntities.find(static_cast<uint32_t>(draw.Entity)) != culledEntities.end())
							continue;
						if (AabbInFrustum(cascadeFrustum, draw.WorldMin, draw.WorldMax))
							shadowDraws.push_back(index);
					}
				}
				else
				{
					shadowDraws.reserve(draws.size());
					for (uint32_t index = 0; index < draws.size(); ++index)
					{
						if (culledEntities.find(static_cast<uint32_t>(draws[index].Entity)) != culledEntities.end())
							continue;
						shadowDraws.push_back(index);
					}
				}
				shadowCasters += static_cast<uint32_t>(shadowDraws.size());

				const uint32_t cascadeTargetLod = (c == 0u) ? 0u : ((c == 1u) ? 3u : 4u);
				std::vector<Ref<Mesh>> shadowMeshes;
				shadowMeshes.reserve(shadowDraws.size());
				for (const uint32_t drawIndex : shadowDraws)
				{
					const FrameMeshDraw& draw = draws[drawIndex];
					shadowMeshes.push_back(cascadeTargetLod == 0u ? draw.MeshAsset : resolveShadowMesh(draw, cascadeTargetLod));
				}

				std::map<std::pair<const Mesh*, uint32_t>, std::vector<uint32_t>> shadowBuckets;
				if (RenderSettings::Get().Instancing)
				{
					for (size_t si = 0; si < shadowDraws.size(); ++si)
					{
						const uint32_t drawIndex = shadowDraws[si];
						const FrameMeshDraw& draw = draws[drawIndex];
						const bool dsShadow = draw.MaterialAsset && draw.MaterialAsset->GetDesc().DoubleSided;
						if (draw.Skinned || draw.AlphaMasked || dsShadow || (draw.MorphWeights && !draw.MorphWeights->empty()))
							continue;
						shadowBuckets[{ shadowMeshes[si].get(), draw.SubmeshIndex }].push_back(drawIndex);
					}
				}
				for (size_t si = 0; si < shadowDraws.size(); ++si)
				{
					const uint32_t drawIndex = shadowDraws[si];
					const FrameMeshDraw& draw = draws[drawIndex];
					const Ref<Mesh>& shadowMesh = shadowMeshes[si];
					const bool isSkinnedMeshShadow = shadowMesh && (shadowMesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned);
					const float* shMorphPtr = (draw.ApplyMorphToShadow && draw.MorphWeights && !draw.MorphWeights->empty())
						? draw.MorphWeights->data() : nullptr;
					const uint32_t shMorphCount = shMorphPtr ? static_cast<uint32_t>(draw.MorphWeights->size()) : 0u;
					if (draw.Skinned || isSkinnedMeshShadow)
					{
						static const std::vector<glm::mat4> s_IdentityPalette(Renderer3D::MaxBonePalette, glm::mat4(1.0f));
						const glm::mat4* palData = (draw.Palette && !draw.Palette->empty()) ? draw.Palette->data() : s_IdentityPalette.data();
						const uint32_t palCount = (draw.Palette && !draw.Palette->empty()) ? static_cast<uint32_t>(draw.Palette->size()) : static_cast<uint32_t>(s_IdentityPalette.size());
						Renderer3D::SetNextDrawOptions(draw.SkinningMode, shMorphPtr, shMorphCount);
						Renderer3D::SubmitShadowSkinned(shadowMesh, draw.SubmeshIndex, draw.MaterialAsset, *draw.Model, palData, palCount);
						continue;
					}
					const bool dsShadow = draw.MaterialAsset && draw.MaterialAsset->GetDesc().DoubleSided;
					const auto found = shadowBuckets.find({ shadowMesh.get(), draw.SubmeshIndex });
					if (!draw.AlphaMasked && !dsShadow && !shMorphPtr && found != shadowBuckets.end() && found->second.size() >= 4)
						continue;
					if (shMorphPtr)
						Renderer3D::SetNextDrawOptions(0, shMorphPtr, shMorphCount);
					if (draw.SubmeshIndex == UINT32_MAX)
						Renderer3D::SubmitShadow(shadowMesh, draw.MaterialAsset, *draw.Model);
					else
						Renderer3D::SubmitShadowSubmesh(shadowMesh, draw.SubmeshIndex, draw.MaterialAsset, *draw.Model);
				}
				std::vector<glm::mat4> shadowTransforms;
				for (auto& [key, indices] : shadowBuckets)
				{
					if (indices.size() < 4)
						continue;
					shadowTransforms.clear();
					shadowTransforms.reserve(indices.size());
					for (const uint32_t drawIndex : indices)
						shadowTransforms.push_back(*draws[drawIndex].Model);
					const Ref<Mesh> shadowMesh = cascadeTargetLod == 0u
						? draws[indices.front()].MeshAsset
						: resolveShadowMesh(draws[indices.front()], cascadeTargetLod);
					if (Renderer3D::SubmitShadowInstanced(shadowMesh, key.second, shadowTransforms.data(),
						static_cast<uint32_t>(indices.size())) != 0)
						continue;
					for (const uint32_t drawIndex : indices)
					{
						const FrameMeshDraw& draw = draws[drawIndex];
						if (draw.SubmeshIndex == UINT32_MAX)
							Renderer3D::SubmitShadow(shadowMesh, *draw.Model);
						else
							Renderer3D::SubmitShadowSubmesh(shadowMesh, draw.SubmeshIndex, *draw.Model);
					}
				}
				if constexpr (Detail::IsCompleteType<TerrainComponent>::value)
				{
					if (m_ActiveScene)
					{
						TerrainRenderer::SetContext(m_CommandBuffers[slot], m_GlobalDescriptorSets[slot]);
						auto terrainView = m_ActiveScene->m_Registry.view<TransformComponent, TerrainComponent>();
						for (auto entity : terrainView)
						{
							if (!m_ActiveScene->IsEntityInActiveDataLayers(entity))
								continue;
							const auto& [transform, comp] = terrainView.get<TransformComponent, TerrainComponent>(entity);
							if (comp.CastShadow == 0)
								continue;
							auto data = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
							if (data)
							{
								TerrainRenderSettings settings;
								settings.Transform = transform.GetLocalMatrix();
								settings.ChunkResolution = comp.ChunkResolution;
								settings.LodDistanceRatio = comp.LodDistanceRatio;
								settings.CastShadow = true;
								settings.HoleCutoutEnabled = (comp.HoleCutoutEnabled != 0);
								settings.EntityId = static_cast<int32_t>(entity);
								TerrainRenderer::RenderTerrainShadow(*data, settings, c);
							}
						}
					}
				}
			}
			Renderer3D::EndShadowPass();
			m_CommandBuffers[slot]->EndRenderPass();
			shadowPassMilliseconds = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - shadowStart).count();
		}
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stShadow = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}
		// P2.3: Unified 4x4 (16-Tile) Real-Time Local Shadow Atlas Pass (SpotLights + 6-Face Omnidirectional PointLights)
		if (RenderSettings::ShadowsEnabled() && lightRig.TotalLocalShadowTiles > 0u && !draws.empty() && Renderer3D::GetLocalShadowFramebuffer())
		{
			std::vector<Rhi::ClearValue> localClears(2);
			localClears[1].IsDepthStencil = true;
			localClears[1].DepthStencil.Depth = 1.0f;
			m_CommandBuffers[slot]->BeginRenderPass(Renderer3D::GetShadowRenderPass(),
				Renderer3D::GetLocalShadowFramebuffer(), localClears);
			m_CommandBuffers[slot]->BindDescriptorSet(m_GlobalDescriptorSets[slot], 0);
			if (lightRig.ShadowCaster)
				Renderer3D::BeginShadowSubPass(m_CommandBuffers[slot]);
			else
				Renderer3D::BeginShadowPass(m_CommandBuffers[slot]);

			const float atlasFull = static_cast<float>(Renderer3D::GetLocalShadowMapSize());
			const float tileSz = atlasFull * 0.25f;
			const uint32_t tileCount = std::min(lightRig.TotalLocalShadowTiles, Renderer3D::MaxLocalShadowCasters);
			for (uint32_t s = 0; s < tileCount; ++s)
			{
				const float qx = static_cast<float>(s % 4u) * tileSz;
				const float qy = static_cast<float>(s / 4u) * tileSz;
				m_CommandBuffers[slot]->SetViewport({ qx, qy, tileSz, tileSz, 0.0f, 1.0f });
				m_CommandBuffers[slot]->SetScissor({ static_cast<int32_t>(qx), static_cast<int32_t>(qy),
					static_cast<uint32_t>(tileSz), static_cast<uint32_t>(tileSz) });
				Renderer3D::SetShadowCascade(4u + s);

				const FrustumPlanes spotFrustum = ExtractFrustumPlanes(lightRig.LocalShadows.LocalShadowViewProjections[s]);
				for (uint32_t index = 0; index < draws.size(); ++index)
				{
					const FrameMeshDraw& draw = draws[index];
					if (draw.Transparent)
						continue;
					if (culledEntities.find(static_cast<uint32_t>(draw.Entity)) != culledEntities.end())
						continue;
					if (cullingEnabled && !AabbInFrustum(spotFrustum, draw.WorldMin, draw.WorldMax))
						continue;
					const float* locMorphPtr = (draw.ApplyMorphToShadow && draw.MorphWeights && !draw.MorphWeights->empty())
						? draw.MorphWeights->data() : nullptr;
					const uint32_t locMorphCount = locMorphPtr ? static_cast<uint32_t>(draw.MorphWeights->size()) : 0u;
					const Ref<Mesh> localShadowMesh = resolveShadowMesh(draw, 3u);
					if (draw.Skinned)
					{
						static const std::vector<glm::mat4> s_IdentityPalette(Renderer3D::MaxBonePalette, glm::mat4(1.0f));
						const glm::mat4* palData = (draw.Palette && !draw.Palette->empty()) ? draw.Palette->data() : s_IdentityPalette.data();
						const uint32_t palCount = (draw.Palette && !draw.Palette->empty()) ? static_cast<uint32_t>(draw.Palette->size()) : static_cast<uint32_t>(s_IdentityPalette.size());
						Renderer3D::SetNextDrawOptions(draw.SkinningMode, locMorphPtr, locMorphCount);
						Renderer3D::SubmitShadowSkinned(localShadowMesh, draw.SubmeshIndex, draw.MaterialAsset, *draw.Model, palData, palCount);
					}
					else
					{
						if (locMorphPtr)
							Renderer3D::SetNextDrawOptions(0, locMorphPtr, locMorphCount);
						if (draw.SubmeshIndex == UINT32_MAX)
							Renderer3D::SubmitShadow(localShadowMesh, draw.MaterialAsset, *draw.Model);
						else
							Renderer3D::SubmitShadowSubmesh(localShadowMesh, draw.SubmeshIndex, draw.MaterialAsset, *draw.Model);
					}
				}
			}
			Renderer3D::EndShadowPass();
			m_CommandBuffers[slot]->EndRenderPass();
		}
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stLocalShadow = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}
		WLD_TRACE_COUNTER("Scene.ShadowCasters", static_cast<int64_t>(shadowCasters));
		Renderer3D::ReportLighting(lightRig, shadowPassMilliseconds);

		glm::vec4 clearColor(0.1f, 0.1f, 0.1f, 1.0f);
		if (m_ActiveScene)
		{
			for (auto entity : m_ActiveScene->m_Registry.view<WeatherSystemComponent>())
			{
				const auto& wc = m_ActiveScene->m_Registry.get<WeatherSystemComponent>(entity);
				const auto params = WeatherSimulation::ComputeAtmosphereParams(wc);
				clearColor = params.SkyClearColor;
				break;
			}
		}

		const glm::vec3 linearClear(
			std::pow(std::clamp(clearColor.r, 0.0f, 1.0f), 2.2f),
			std::pow(std::clamp(clearColor.g, 0.0f, 1.0f), 2.2f),
			std::pow(std::clamp(clearColor.b, 0.0f, 1.0f), 2.2f));
		std::vector<Rhi::ClearValue> hdrClears(5);
		hdrClears[0].Color = { linearClear.r, linearClear.g, linearClear.b, clearColor.a };
		const int minusOne = -1;
		std::memcpy(&hdrClears[1].Color, &minusOne, sizeof(int));
		hdrClears[2].Color = { 0.0f, 0.0f, 0.0f, -1.0f }; // GBuffer sky/background sentinel (w < 0)
		hdrClears[3].Color = { 0.0f, 0.0f, 0.0f, 0.0f };  // Albedo buffer (alpha=0 for sky)
		hdrClears[4].IsDepthStencil = true;
		hdrClears[4].DepthStencil.Depth = 1.0f;

		// P2.4: Update Hillaire (2020) Physically-Based Multi-Scattering Sky Atmosphere LUTs
		{
			glm::vec3 physSunDir(0.3f, 0.7f, 0.5f);
			glm::vec3 physSunCol(1.0f, 0.96f, 0.90f);
			float physSunInt = 1.8f;
			if (lightRig.Uniforms.LightCounts.x > 0u)
			{
				const glm::vec3 d(lightRig.Uniforms.Lights[0].DirectionRange);
				if (glm::length(d) > 1e-5f)
					physSunDir = -glm::normalize(d);
				physSunCol = glm::vec3(lightRig.Uniforms.Lights[0].ColorIntensity);
				physSunInt = std::max(0.15f, lightRig.Uniforms.Lights[0].ColorIntensity.a);
			}
			m_LightingPostProcess.UpdatePhysicalSkyAtmosphere(
				m_CommandBuffers[slot], slot, physSunDir, physSunCol, physSunInt,
				std::max(0.05f, cameraPos.y * 0.001f + 0.08f));
		}

		// P2.2: True 6-Face Linear HDR Reflection Probe Capture + GPU GGX PMREM Prefiltering
		ResolvedReflectionProbe resolvedProbe;
		const bool hasExplicitProbe = LightingPostProcessMath::ResolveDominantReflectionProbeEx(m_ActiveScene, cameraPos, resolvedProbe);
		if (!hasExplicitProbe)
		{
			resolvedProbe.Center = cameraPos + glm::vec3(0.0f, 1.5f, 0.0f);
			resolvedProbe.HalfExtents = glm::vec3(500.0f);
			resolvedProbe.Rotation = glm::mat3(1.0f);
			resolvedProbe.Tint = glm::vec3(1.0f);
			resolvedProbe.SkyTint = glm::vec3(0.85f, 0.92f, 1.0f);
			resolvedProbe.Intensity = 1.0f;
			resolvedProbe.BoxProjectionWeight = 0.0f;
			resolvedProbe.BlendWeight = 1.0f;
			resolvedProbe.NearClip = 0.15f;
			resolvedProbe.FarClip = 250.0f;
			resolvedProbe.Resolution = static_cast<uint16_t>(kProbeCaptureRes);
			resolvedProbe.RealtimeUpdate = false;
			resolvedProbe.HasExplicitProbe = false;
		}

		bool capturedProbeThisFrame = false;
		if (m_Samples == 1 && m_HdrRenderPass && lightingSettings.IsEnabled())
		{
			uint64_t probeHash = 14695981039346656037ull;
			auto mixHash = [&](uint64_t v) { probeHash ^= v; probeHash *= 1099511628211ull; };
			mixHash(static_cast<uint64_t>(draws.size()));
			mixHash(static_cast<uint64_t>(lightRig.DynamicLights.size()));
			mixHash(static_cast<uint64_t>(m_LastGISceneHash));
			mixHash(static_cast<uint64_t>(std::llround(resolvedProbe.Center.x * 10.0f)));
			mixHash(static_cast<uint64_t>(std::llround(resolvedProbe.Center.y * 10.0f)));
			mixHash(static_cast<uint64_t>(std::llround(resolvedProbe.Center.z * 10.0f)));
			if (lightRig.Uniforms.LightCounts.x > 0u)
			{
				mixHash(static_cast<uint64_t>(std::llround(lightRig.Uniforms.Lights[0].DirectionRange.x * 100.0f)));
				mixHash(static_cast<uint64_t>(std::llround(lightRig.Uniforms.Lights[0].DirectionRange.y * 100.0f)));
				mixHash(static_cast<uint64_t>(std::llround(lightRig.Uniforms.Lights[0].DirectionRange.z * 100.0f)));
				mixHash(static_cast<uint64_t>(std::llround(lightRig.Uniforms.Lights[0].ColorIntensity.a * 100.0f)));
			}

			const bool manualRecapture = LightingPostProcessMath::ConsumeReflectionProbeRecaptureRequest();
			const bool needFullCapture = !m_ProbeFacesReady || (m_LastProbeScene != m_ActiveScene) ||
				(probeHash != m_LastProbeCaptureHash) || manualRecapture || !m_LightingPostProcess.HasPrefilteredEnv();
			const bool needRealtimeFace = !needFullCapture && resolvedProbe.RealtimeUpdate;

			if (needFullCapture || needRealtimeFace)
			{
				EnsureProbeCaptureResources();
				if (m_ProbeCaptureFbs[0] && m_ProbeLightBuffers[slot])
				{
					// Probe capture uses SkyIrradianceSH[2].w = 2.0f so captured metallic surfaces keep first-bounce specular
					LightUniforms probeLight = lightRig.Uniforms;
					probeLight.CameraPositionAO.x = resolvedProbe.Center.x;
					probeLight.CameraPositionAO.y = resolvedProbe.Center.y;
					probeLight.CameraPositionAO.z = resolvedProbe.Center.z;
					probeLight.SkyIrradianceSH[2].w = 2.0f;
					m_ProbeLightBuffers[slot]->SetData(&probeLight, sizeof(LightUniforms));

					// Gather up to 96 closest opaque draws to keep 6-face capture fast and within per-frame UBO budget
					std::vector<uint32_t> probeDrawIndices;
					probeDrawIndices.reserve(std::min<size_t>(draws.size(), 96u));
					struct ProbeDrawCandidate { uint32_t Index; float DistSq; };
					std::vector<ProbeDrawCandidate> candidates;
					candidates.reserve(draws.size());
					for (uint32_t di = 0; di < static_cast<uint32_t>(draws.size()); ++di)
					{
						const FrameMeshDraw& d = draws[di];
						if (!d.MeshAsset || !d.Model || d.Transparent || d.Color.a < 0.99f)
							continue;
						const glm::vec3 pos = glm::vec3((*d.Model)[3]);
						const glm::vec3 diff = pos - resolvedProbe.Center;
						const float distSq = glm::dot(diff, diff);
						// Skip tiny objects placed right on top of the probe eye
						if (distSq < 0.04f)
							continue;
						candidates.push_back({ di, distSq });
					}
					if (candidates.size() > 96u)
					{
						std::nth_element(candidates.begin(), candidates.begin() + 96, candidates.end(),
							[](const ProbeDrawCandidate& a, const ProbeDrawCandidate& b) { return a.DistSq < b.DistSq; });
						candidates.resize(96u);
					}
					for (const auto& c : candidates)
						probeDrawIndices.push_back(c.Index);

					WeatherAtmosphereParams probeWeather {};
					bool hasWeatherSky = false;
					if (m_ActiveScene)
					{
						for (auto wEnt : m_ActiveScene->m_Registry.view<WeatherSystemComponent>())
						{
							(void)wEnt;
							probeWeather = WeatherSystem::GetAtmosphereAt(*m_ActiveScene, resolvedProbe.Center);
							hasWeatherSky = true;
							break;
						}
					}

					const glm::mat4 faceProj = glm::perspective(glm::radians(90.0f), 1.0f,
						std::clamp(resolvedProbe.NearClip, 0.05f, 2.0f),
						std::clamp(resolvedProbe.FarClip, 10.0f, 1000.0f));
					const uint32_t faceStart = needFullCapture ? 0u : (m_ProbeRealtimeFaceCursor % 6u);
					const uint32_t faceCount = needFullCapture ? 6u : 1u;

					std::vector<Ref<Mesh>> probeMeshes;
					probeMeshes.reserve(probeDrawIndices.size());
					for (uint32_t di : probeDrawIndices)
						probeMeshes.push_back(resolveShadowMesh(draws[di], 4u));

					bool beganRenderer3D = false;
					for (uint32_t fi = 0; fi < faceCount; ++fi)
					{
						const uint32_t face = (faceStart + fi) % 6u;
						glm::vec3 fwd, up, right;
						LightingPostProcessMath::GetReflectionProbeFaceBasis(face, fwd, up, right);
						const glm::mat4 faceView = glm::lookAt(resolvedProbe.Center, resolvedProbe.Center + fwd, up);
						const glm::mat4 faceVP = AdaptViewProjectionForOffscreen(faceProj * faceView, isVulkanBackend);

						m_ProbeCameraBuffers[slot][face]->SetData(&faceVP, sizeof(glm::mat4));
						m_CommandBuffers[slot]->BeginRenderPass(m_HdrRenderPass, m_ProbeCaptureFbs[face], hdrClears);
						m_CommandBuffers[slot]->SetViewport({ 0.0f, 0.0f, static_cast<float>(kProbeCaptureRes), static_cast<float>(kProbeCaptureRes), 0.0f, 1.0f });
						m_CommandBuffers[slot]->SetScissor({ 0, 0, kProbeCaptureRes, kProbeCaptureRes });
						m_CommandBuffers[slot]->BindDescriptorSet(m_ProbeGlobalDescriptorSets[slot][face], 0);

						if (hasWeatherSky)
						{
							RenderSkyDomeCustom(slot, faceVP, resolvedProbe.Center, probeWeather,
								m_ProbeGlobalDescriptorSets[slot][face],
								m_ProbeSkyUniformBuffers[slot][face],
								m_ProbeSkyDescriptorSets[slot][face]);
						}

						if (!probeDrawIndices.empty())
						{
							Renderer3D::SetNonBlockingTextures(true);
							if (!beganRenderer3D)
							{
								Renderer3D::BeginScene(faceVP, m_CommandBuffers[slot]);
								beganRenderer3D = true;
							}
							else
							{
								Renderer3D::BeginSubPass(m_CommandBuffers[slot]);
							}
							for (size_t pi = 0; pi < probeDrawIndices.size(); ++pi)
							{
								const FrameMeshDraw& draw = draws[probeDrawIndices[pi]];
								const Ref<Mesh>& probeMesh = probeMeshes[pi];
								const bool isSkinnedProbe = probeMesh && (draw.Skinned || probeMesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned);
								if (isSkinnedProbe)
								{
									static const std::vector<glm::mat4> s_IdentityProbePal(Renderer3D::MaxBonePalette, glm::mat4(1.0f));
									const glm::mat4* palData = (draw.Palette && !draw.Palette->empty()) ? draw.Palette->data() : s_IdentityProbePal.data();
									const uint32_t palCount = (draw.Palette && !draw.Palette->empty()) ? static_cast<uint32_t>(draw.Palette->size()) : static_cast<uint32_t>(s_IdentityProbePal.size());
									const float* morphPtr = (draw.MorphWeights && !draw.MorphWeights->empty()) ? draw.MorphWeights->data() : nullptr;
									const uint32_t morphCount = morphPtr ? static_cast<uint32_t>(draw.MorphWeights->size()) : 0u;
									Renderer3D::SetNextDrawOptions(draw.SkinningMode, morphPtr, morphCount);
									Renderer3D::SubmitSkinned(probeMesh, draw.SubmeshIndex, draw.MaterialAsset, *draw.Model, palData, palCount, -1);
									continue;
								}
								if (draw.SubmeshIndex == UINT32_MAX)
								{
									if (draw.MaterialAsset)
										Renderer3D::Submit(probeMesh, draw.MaterialAsset, *draw.Model, -1);
									else
										Renderer3D::Submit(probeMesh, *draw.Model, draw.Color, -1);
								}
								else if (draw.MaterialAsset)
									Renderer3D::SubmitSubmesh(probeMesh, draw.SubmeshIndex, draw.MaterialAsset, *draw.Model, -1);
								else
									Renderer3D::SubmitSubmesh(probeMesh, draw.SubmeshIndex, draw.Color, *draw.Model, -1);
							}
							Renderer3D::EndScene();
							Renderer3D::SetNonBlockingTextures(false);
						}

						m_CommandBuffers[slot]->EndRenderPass();

						Rhi::ResourceBarrier faceBarrier;
						faceBarrier.Texture = m_ProbeFaceHdr[face];
						faceBarrier.Before = Rhi::ResourceState::ColorAttachment;
						faceBarrier.After = Rhi::ResourceState::ShaderReadOnly;
						m_CommandBuffers[slot]->PipelineBarrier({ faceBarrier });
					}

					if (m_LightingPostProcess.PrefilterEnvironmentFaces(m_CommandBuffers[slot], slot, m_ProbeFaceHdr, kProbeCaptureRes))
					{
						m_ProbeFacesReady = true;
						m_LastProbeCaptureHash = probeHash;
						m_LastProbeScene = m_ActiveScene;
						if (needRealtimeFace)
							m_ProbeRealtimeFaceCursor = (m_ProbeRealtimeFaceCursor + 1u) % 6u;
						LightingPostProcessMath::ReportReflectionProbeCaptured(kProbeCaptureRes);
					}
					capturedProbeThisFrame = beganRenderer3D;
				}
			}

			// Signal 3D scene shaders to defer specular IBL to PostProcess PMREM + SSR (zero double-counting!)
			if (m_LightingPostProcess.HasPrefilteredEnv())
			{
				lightRig.Uniforms.SkyIrradianceSH[2].w = 3.0f;
				m_LightBuffers[slot]->SetData(&lightRig.Uniforms, sizeof(lightRig.Uniforms));
			}
		}
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stProbe = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}

		// P2.3: GPU Compute Clustered Forward+ 16x9x16 3D Frustum Light Culling
		if (m_ClusterCullPipeline && m_ClusterCullSets[slot] && m_ClusterCullUbos[slot] && m_ClusterGridBuffers[slot] && !lightRig.DynamicLights.empty())
		{
			const glm::vec3 camFwdCluster = glm::length(glm::vec3(cameraTransform[2])) > 1e-5f
				? -glm::normalize(glm::vec3(cameraTransform[2]))
				: glm::vec3(0.0f, 0.0f, -1.0f);
			ClusterCullUniforms cUbo;
			cUbo.InvProjection = glm::inverse(unjitteredAdaptedProj);
			cUbo.View = viewMat;
			const float cNear = 0.1f;
			const float cFar = 250.0f;
			cUbo.DepthParams = glm::vec4(cNear, cFar, 1.0f / std::log(cFar / cNear), static_cast<float>(lightRig.DynamicLights.size()));
			cUbo.ScreenParams = glm::vec4(
				static_cast<float>(std::max(1u, m_Width)), static_cast<float>(std::max(1u, m_Height)),
				1.0f / static_cast<float>(std::max(1u, m_Width)), 1.0f / static_cast<float>(std::max(1u, m_Height)));
			cUbo.GridParams = glm::uvec4(Renderer3D::ClusterGridX, Renderer3D::ClusterGridY, Renderer3D::ClusterGridZ, 1u);
			cUbo.CamForward = glm::vec4(camFwdCluster, 0.0f);
			m_ClusterCullUbos[slot]->SetData(&cUbo, sizeof(ClusterCullUniforms));

			m_CommandBuffers[slot]->BindPipeline(m_ClusterCullPipeline);
			m_CommandBuffers[slot]->BindDescriptorSet(m_ClusterCullSets[slot], 0);
			m_CommandBuffers[slot]->Dispatch(Renderer3D::ClusterGridX / 4u, Renderer3D::ClusterGridY / 3u, Renderer3D::ClusterGridZ / 4u);

			Rhi::ResourceBarrier clBarrier;
			clBarrier.Buffer = m_ClusterGridBuffers[slot];
			clBarrier.Before = Rhi::ResourceState::General;
			clBarrier.After = Rhi::ResourceState::ShaderReadOnly;
			m_CommandBuffers[slot]->PipelineBarrier({ clBarrier });
		}

		// GPU-Driven Meshlet Frustum + Normal-Cone + Hi-Z Occlusion Culling (MeshletCull.slang) & Indirect Args
		const auto queueReleaseMeshletEntry = [](MeshletGpuCacheEntry& entry)
		{
			entry.ClusteredMesh = nullptr;
			entry.MaterialAsset = nullptr;
			entry.ClusterSsbo = nullptr;
			std::array<Rhi::Handle<Rhi::Buffer>, kFramesInFlight> oldVisible;
			std::array<Rhi::Handle<Rhi::Buffer>, kFramesInFlight> oldStats;
			std::array<Rhi::Handle<Rhi::Buffer>, kFramesInFlight> oldIndirect;
			bool anyBuffer = false;
			for (uint32_t frameIdx = 0; frameIdx < kFramesInFlight; ++frameIdx)
			{
				oldVisible[frameIdx] = std::move(entry.VisibleSsbo[frameIdx]);
				oldStats[frameIdx] = std::move(entry.StatsSsbo[frameIdx]);
				oldIndirect[frameIdx] = std::move(entry.IndirectArgsBuffer[frameIdx]);
				entry.StatsPending[frameIdx] = false;
				if (oldVisible[frameIdx] || oldStats[frameIdx] || oldIndirect[frameIdx])
					anyBuffer = true;
			}
			if (anyBuffer)
			{
				Renderer::QueueRelease([oldVisible, oldStats, oldIndirect]() mutable
				{
					for (uint32_t frameIdx = 0; frameIdx < kFramesInFlight; ++frameIdx)
					{
						oldVisible[frameIdx] = nullptr;
						oldStats[frameIdx] = nullptr;
						oldIndirect[frameIdx] = nullptr;
					}
				});
			}
		};
		std::unordered_set<uint32_t> activeMeshletEntities;
		std::unordered_set<uint32_t> meshletIndirectEntities;
		std::vector<uint32_t> meshletIndirectOrder;
		if (m_ActiveScene)
		{
			if (m_LastTemporalScene != m_ActiveScene && !m_MeshletGpuCache.empty())
			{
				for (auto& [oldEid, oldEntry] : m_MeshletGpuCache)
					queueReleaseMeshletEntry(oldEntry);
				m_MeshletGpuCache.clear();
			}
			const glm::vec3 camWorldPos = glm::vec3(cameraTransform[3]);
			const FrustumPlanes meshletFrustum = ExtractFrustumPlanes(viewProjection);
			glm::vec4 planesArr[6];
			for (int p = 0; p < 6; ++p) planesArr[p] = meshletFrustum.Planes[p];

			m_GpuMeshletCuller.BeginFrame(slot);
			const bool gpuCullerReady = m_GpuMeshletCuller.IsReady() && (m_Device != nullptr);
			MeshletCullStats frameMeshletStats = MeshletBuilder::EvaluateSceneMeshletsEx(
				*m_ActiveScene, planesArr, camWorldPos, gpuCullerReady);
			bool dispatchedGpu = false;
			if (m_GpuMeshletCuller.IsReady() && m_Device)
			{
				Rhi::Handle<Rhi::Texture> hiZTex = m_LightingPostProcess.GetHiZTexture(2u);
				Rhi::Extent2D hiZExt = m_LightingPostProcess.GetHiZExtent(2u);
				if (!hiZTex || hiZExt.Width <= 1u || hiZExt.Height <= 1u)
				{
					hiZTex = m_LightingPostProcess.GetHiZTexture(0u);
					hiZExt = m_LightingPostProcess.GetHiZExtent(0u);
				}
				const bool cameraStableForHiZ = m_HasPrevCameraState &&
					(m_LastTemporalScene == m_ActiveScene) &&
					(glm::distance(camWorldPos, m_PrevCameraPos) < 5.0f) &&
					(glm::dot(currCamFwd, m_PrevCameraForward) > 0.70f);
				const bool hasValidHiZ = cameraStableForHiZ && (hiZTex != nullptr) && (hiZExt.Width > 1u) && (hiZExt.Height > 1u);
				const glm::mat4 hiZViewProj = cameraStableForHiZ ? m_PrevUnjitteredViewProj : unjitteredVP;
				const bool isOpenGLDepth = !isVulkanBackend;

				std::vector<Rhi::ResourceBarrier> meshletIndirectBarriers;
				const entt::registry& reg = m_ActiveScene->m_Registry;
				for (const entt::entity e : reg.view<TransformComponent, MeshletComponent>())
				{
					if (!m_ActiveScene->IsEntityInActiveDataLayers(e))
						continue;
					const uint32_t eid = static_cast<uint32_t>(e);
					if (reg.all_of<SkinnedMeshRendererComponent>(e))
						continue;

					const auto& mc = reg.get<MeshletComponent>(e);
					if (mc.Enabled == 0 || mc.UseGpuCulling == 0)
						continue;

					const auto clothIt = m_ClothMeshCache.find(eid);
					const bool hasCachedClothMesh = (clothIt != m_ClothMeshCache.end() && clothIt->second.HasAny());
					if (const auto* cloth = reg.try_get<CharacterClothComponent>(e); cloth && cloth->Enabled != 0)
					{
						if (hasCachedClothMesh || (CharacterClothSystem::GetClothState(e) != nullptr) ||
							(!reg.all_of<MeshRendererComponent>(e) && !reg.all_of<WhiteboxComponent>(e)))
							continue;
					}

					if (culledEntities.find(eid) != culledEntities.end())
					{
						activeMeshletEntities.insert(eid);
						continue;
					}

					Ref<Mesh> srcMesh;
					Ref<Material> singleMaterial;
					glm::vec4 entityColor(1.0f);
					bool hasTransparent = false;
					bool hasHeterogeneousMaterials = false;
					bool hasDrawMatch = false;
					bool entityDoubleSided = false;
					const glm::mat4* drawModelPtr = nullptr;

					for (const FrameMeshDraw& d : draws)
					{
						if (d.Entity != e)
							continue;
						if (d.Transparent)
						{
							hasTransparent = true;
							break;
						}
						if (!hasDrawMatch)
						{
							hasDrawMatch = true;
							srcMesh = d.MeshAsset;
							singleMaterial = d.MaterialAsset;
							entityColor = d.Color;
							drawModelPtr = d.Model;
							if (d.MaterialAsset && d.MaterialAsset->GetDesc().DoubleSided)
								entityDoubleSided = true;
						}
						else if (d.MeshAsset != srcMesh || d.MaterialAsset.get() != singleMaterial.get())
						{
							hasHeterogeneousMaterials = true;
							break;
						}
					}

					if (!hasDrawMatch)
					{
						if (const auto* mr = reg.try_get<MeshRendererComponent>(e))
						{
							entityColor = mr->Color;
							if (mr->Mesh.HasPath() || mr->Mesh.Identity.IsValid())
							{
								std::string mErr;
								srcMesh = ResolveMeshAsset(mr->Mesh, &mErr);
							}
							if (!srcMesh)
							{
								const bool plane = mr->Primitive == MeshRendererComponent::PrimitiveShape::Plane;
								const bool sphere = mr->Primitive == MeshRendererComponent::PrimitiveShape::Sphere;
								srcMesh = plane ? m_DebugPlane : (sphere ? m_DebugSphere : m_DebugCube);
							}
							if (mr->Material.HasPath() || mr->Material.Identity.IsValid())
							{
								std::string matErr;
								singleMaterial = ResolveMaterialAsset(mr->Material, &matErr);
								if (singleMaterial && singleMaterial->GetDesc().DoubleSided)
									entityDoubleSided = true;
								if (singleMaterial && singleMaterial->GetDesc().BlendMode == MaterialBlendMode::Transparent)
									hasTransparent = true;
							}
						}
						else if (const auto* wb = reg.try_get<WhiteboxComponent>(e))
						{
							srcMesh = GetOrCreateWhiteboxMesh(*wb);
						}
					}

					if (hasTransparent || hasHeterogeneousMaterials || !srcMesh)
						continue;
					if (hasCachedClothMesh && clothIt->second.Contains(srcMesh.get()))
						continue;
					const bool hasActiveDeformerComp = reg.any_of<SkinnedMeshRendererComponent, MorphTargetComponent, PoseSpaceDeformerComponent>(e);
					bool hasActiveDrawMorph = false;
					if (srcMesh->HasMorphTargets())
					{
						for (const FrameMeshDraw& drawItem : draws)
						{
							if (drawItem.Entity == e && drawItem.MorphWeights && !drawItem.MorphWeights->empty())
							{
								hasActiveDrawMorph = true;
								break;
							}
						}
					}
					if ((srcMesh->HasMorphTargets() && (hasActiveDeformerComp || hasActiveDrawMorph)) ||
						srcMesh->GetVertexCount() == 0u || srcMesh->GetDesc().Indices.size() < 3u)
						continue;

					const uint32_t maxV = std::clamp<uint32_t>(mc.MaxVertices, 8u, 64u);
					const uint32_t maxT = std::clamp<uint32_t>(mc.MaxTriangles, 4u, 126u);
					const auto* mrPtr = reg.try_get<MeshRendererComponent>(e);
					const uint32_t meshIndexVal = (mrPtr && mrPtr->MeshIndex > 0) ? static_cast<uint32_t>(mrPtr->MeshIndex) : 0u;
					std::string clusterCacheKey;
					if (mrPtr && mrPtr->Mesh.HasPath())
					{
						const std::string& mp = StringPool::Get().PathOf(mrPtr->Mesh.Path);
						clusterCacheKey = (meshIndexVal > 0u)
							? ("wmodel:" + mp + ":" + std::to_string(meshIndexVal))
							: ("wmodel:" + mp);
					}
					std::string sourceSig = (!clusterCacheKey.empty() ? clusterCacheKey : srcMesh->GetDesc().DebugName) + "#" +
						std::to_string(reinterpret_cast<uintptr_t>(srcMesh.get())) + ":" +
						std::to_string(srcMesh->GetVertexCount()) + ":" +
						std::to_string(srcMesh->GetIndexCount()) + ":" +
						std::to_string(meshIndexVal);

					auto& entry = m_MeshletGpuCache[eid];
					const bool needRebuild = entry.Clusters.empty() || !entry.ClusterSsbo || !entry.ClusteredMesh ||
						entry.MaxV != maxV || entry.MaxT != maxT || entry.SourceSignature != sourceSig;
					if (needRebuild)
					{
						queueReleaseMeshletEntry(entry);
						entry.Clusters.clear();
						entry.SourceSignature = sourceSig;
						entry.MaxV = maxV;
						entry.MaxT = maxT;

						const std::string sharedKey = sourceSig + ":" + std::to_string(maxV) + ":" + std::to_string(maxT);
						const auto sharedIt = m_SharedClusteredMeshes.find(sharedKey);
						if (sharedIt != m_SharedClusteredMeshes.end()
							&& sharedIt->second.ClusteredMesh && sharedIt->second.ClusterSsbo && !sharedIt->second.Clusters.empty())
						{
							entry.Clusters = sharedIt->second.Clusters;
							entry.ClusteredMesh = sharedIt->second.ClusteredMesh;
							entry.ClusterSsbo = sharedIt->second.ClusterSsbo;
							entry.VertexCount = sharedIt->second.VertexCount;
							entry.TriangleCount = sharedIt->second.TriangleCount;
						}
						else
						{
							WarmupMeshletCache(srcMesh, clusterCacheKey.empty() ? sourceSig : clusterCacheKey, meshIndexVal, maxV, maxT);
							const auto warmedIt = m_SharedClusteredMeshes.find(sharedKey);
							if (warmedIt != m_SharedClusteredMeshes.end()
								&& warmedIt->second.ClusteredMesh && warmedIt->second.ClusterSsbo && !warmedIt->second.Clusters.empty())
							{
								entry.Clusters = warmedIt->second.Clusters;
								entry.ClusteredMesh = warmedIt->second.ClusteredMesh;
								entry.ClusterSsbo = warmedIt->second.ClusterSsbo;
								entry.VertexCount = warmedIt->second.VertexCount;
								entry.TriangleCount = warmedIt->second.TriangleCount;
							}
						}

						if (!entry.Clusters.empty() && entry.ClusteredMesh && entry.ClusterSsbo)
						{
							const size_t clusterCount = std::max<size_t>(entry.Clusters.size(), 1u);
							const uint32_t zeroStats[4] = { 0u, 0u, 0u, 0u };
							const std::vector<DrawIndexedIndirectCommand> zeroIndirect(clusterCount);
							for (uint32_t f = 0; f < kFramesInFlight; ++f)
							{
								Rhi::BufferDesc visDesc;
								visDesc.Size = clusterCount * sizeof(uint32_t);
								visDesc.Usage = Rhi::BufferUsageStorage;
								visDesc.Memory = Rhi::MemoryHint::HostVisible;
								visDesc.DebugName = "Meshlet.Visible";
								entry.VisibleSsbo[f] = m_Device->CreateBuffer(visDesc);

								Rhi::BufferDesc statDesc;
								statDesc.Size = 16u;
								statDesc.Usage = Rhi::BufferUsageStorage;
								statDesc.Memory = Rhi::MemoryHint::HostVisible;
								statDesc.DebugName = "Meshlet.Stats";
								entry.StatsSsbo[f] = m_Device->CreateBuffer(statDesc);
								if (entry.StatsSsbo[f])
									entry.StatsSsbo[f]->SetData(zeroStats, sizeof(zeroStats));

								Rhi::BufferDesc indDesc;
								indDesc.Size = clusterCount * sizeof(DrawIndexedIndirectCommand);
								indDesc.Usage = Rhi::BufferUsageStorage | Rhi::BufferUsageIndirect;
								indDesc.Memory = Rhi::MemoryHint::HostVisible;
								indDesc.DebugName = "Meshlet.IndirectArgs";
								entry.IndirectArgsBuffer[f] = m_Device->CreateBuffer(indDesc);
								if (entry.IndirectArgsBuffer[f])
									entry.IndirectArgsBuffer[f]->SetData(zeroIndirect.data(), indDesc.Size);
								entry.StatsPending[f] = false;
							}
							auto& mutMc = const_cast<MeshletComponent&>(mc);
							const uint32_t prevTotal = mutMc.ClusterCount;
							mutMc.ClusterCount = static_cast<uint32_t>(entry.Clusters.size());
							mutMc.VertexCount = entry.VertexCount;
							mutMc.TriangleCount = entry.TriangleCount;
							frameMeshletStats.TotalClusters = (frameMeshletStats.TotalClusters >= prevTotal)
								? (frameMeshletStats.TotalClusters - prevTotal + mutMc.ClusterCount)
								: mutMc.ClusterCount;
						}
					}

					glm::mat4 world(1.0f);
					if (drawModelPtr)
						world = *drawModelPtr;
					else if (reg.all_of<WorldTransformComponent>(e))
						world = reg.get<WorldTransformComponent>(e).Matrix;
					else
						world = reg.get<TransformComponent>(e).GetLocalMatrix();
					entry.ModelMatrix = world;
					entry.Color = entityColor;
					entry.MaterialAsset = singleMaterial;
					entry.DoubleSided = entityDoubleSided;

					const bool shouldReadStats = !entry.HasGpuStats || ((m_FrameCounter & 3u) == 0u);
					if (shouldReadStats && entry.StatsPending[slot] && entry.StatsSsbo[slot])
					{
						uint32_t gpuStats[4] = {};
						if (void* mapped = entry.StatsSsbo[slot]->Map(0, sizeof(gpuStats)))
						{
							std::memcpy(gpuStats, mapped, sizeof(gpuStats));
							entry.StatsSsbo[slot]->Unmap();
							const uint32_t totalStats = gpuStats[0] + gpuStats[1] + gpuStats[2] + gpuStats[3];
							if (totalStats > 0u && totalStats <= static_cast<uint32_t>(entry.Clusters.size()))
							{
								for (int si = 0; si < 4; ++si)
									entry.LastGpuStats[si] = gpuStats[si];
								entry.HasGpuStats = true;
							}
						}
						entry.StatsPending[slot] = false;
					}
					if (entry.HasGpuStats)
					{
						auto& mutMc = const_cast<MeshletComponent&>(mc);
						const uint32_t prevTotal = mutMc.ClusterCount;
						const uint32_t prevVis = mutMc.VisibleClusterCount;
						mutMc.ClusterCount = static_cast<uint32_t>(entry.Clusters.size());
						mutMc.VertexCount = entry.VertexCount;
						mutMc.TriangleCount = entry.TriangleCount;
						mutMc.VisibleClusterCount = entry.LastGpuStats[0];
						mutMc.CulledClusterCount = entry.LastGpuStats[1] + entry.LastGpuStats[2] + entry.LastGpuStats[3];
						frameMeshletStats.TotalClusters = (frameMeshletStats.TotalClusters >= prevTotal)
							? (frameMeshletStats.TotalClusters - prevTotal + mutMc.ClusterCount)
							: mutMc.ClusterCount;
						frameMeshletStats.VisibleClusters = (frameMeshletStats.VisibleClusters >= prevVis)
							? (frameMeshletStats.VisibleClusters - prevVis + entry.LastGpuStats[0])
							: entry.LastGpuStats[0];
						frameMeshletStats.FrustumCulledClusters += entry.LastGpuStats[1];
						frameMeshletStats.ConeCulledClusters += entry.LastGpuStats[2];
						frameMeshletStats.HiZCulledClusters += entry.LastGpuStats[3];
					}

					if (entry.ClusterSsbo && entry.VisibleSsbo[slot] && entry.StatsSsbo[slot] &&
						entry.IndirectArgsBuffer[slot] && entry.ClusteredMesh && !entry.Clusters.empty())
					{
						activeMeshletEntities.insert(eid);
						const auto prevMIt = m_PrevEntityModels.find(eid);
						bool entityMoved = false;
						if (prevMIt != m_PrevEntityModels.end())
						{
							for (int col = 0; col < 4 && !entityMoved; ++col)
								for (int row = 0; row < 4; ++row)
									if (std::fabs(world[col][row] - prevMIt->second[col][row]) > 1e-4f)
									{
										entityMoved = true;
										break;
									}
						}
						const bool useEntityHiZ = cullingEnabled && hasValidHiZ && (mc.UseHiZOcclusion != 0) && !entityMoved;

						if (m_GpuMeshletCuller.Dispatch(
							m_CommandBuffers[slot],
							entry.ClusterSsbo,
							static_cast<uint32_t>(entry.Clusters.size()),
							world,
							planesArr,
							camWorldPos,
							entry.VisibleSsbo[slot],
							entry.StatsSsbo[slot],
							entry.IndirectArgsBuffer[slot],
							hiZViewProj,
							useEntityHiZ ? hiZTex : nullptr,
							useEntityHiZ ? hiZExt.Width : 0u,
							useEntityHiZ ? hiZExt.Height : 0u,
							cullingEnabled,
							!entry.DoubleSided,
							useEntityHiZ,
							isOpenGLDepth))
						{
							entry.StatsPending[slot] = true;
							dispatchedGpu = true;
							meshletIndirectEntities.insert(eid);
							meshletIndirectOrder.push_back(eid);

							Rhi::ResourceBarrier indBarrier;
							indBarrier.Buffer = entry.IndirectArgsBuffer[slot];
							indBarrier.Before = Rhi::ResourceState::General;
							indBarrier.After = Rhi::ResourceState::ShaderReadOnly;
							meshletIndirectBarriers.push_back(indBarrier);
						}
					}
				}

				if (!meshletIndirectBarriers.empty())
					m_CommandBuffers[slot]->PipelineBarrier(meshletIndirectBarriers);
			}
			s_LastMeshletStats = frameMeshletStats;
			s_GpuMeshletCullingActive = m_GpuMeshletCuller.IsReady() && dispatchedGpu;
		}
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stMeshlet = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}

		m_CommandBuffers[slot]->BeginRenderPass(m_HdrRenderPass, m_HdrFramebuffer, hdrClears);
		m_CommandBuffers[slot]->SetViewport({ 0, 0, static_cast<float>(m_Width), static_cast<float>(m_Height) });
		m_CommandBuffers[slot]->SetScissor({ 0, 0, m_Width, m_Height });
		m_CommandBuffers[slot]->BindDescriptorSet(m_GlobalDescriptorSets[slot], 0);

		if (m_ActiveScene)
		{
			for (auto entity : m_ActiveScene->m_Registry.view<WeatherSystemComponent>())
			{
				const glm::vec3 cameraPos = glm::vec3(cameraTransform[3]);
				const auto weatherParams = WeatherSystem::GetAtmosphereAt(*m_ActiveScene, cameraPos);
				RenderSkyDome(slot, viewProjection, cameraPos, weatherParams);
				break;
			}
		}


		if (std::getenv("WLD_DEBUG_CUBE"))
		{
			if (!m_DebugCube)
				m_DebugCube = Mesh::CreateUnitCube(1.0f);
			if (m_DebugCube)
			{
				if (capturedProbeThisFrame) Renderer3D::BeginSubPass(m_CommandBuffers[slot]); else Renderer3D::BeginScene(viewProjection, m_CommandBuffers[slot]);
				const glm::mat4 model = glm::translate(glm::mat4(1.0f), glm::vec3(0.78f, 0.62f, 0.0f))
					* glm::rotate(glm::mat4(1.0f), glm::radians(35.0f), glm::vec3(0.0f, 1.0f, 0.0f))
					* glm::rotate(glm::mat4(1.0f), glm::radians(22.0f), glm::vec3(1.0f, 0.0f, 0.0f))
					* glm::scale(glm::mat4(1.0f), glm::vec3(0.42f));
				Renderer3D::Submit(m_DebugCube, model, { 1.0f, 0.55f, 0.12f, 1.0f });
				Renderer3D::EndScene();
			}
		}

		{
			if (!draws.empty() || !meshletIndirectOrder.empty())
			{

				if (capturedProbeThisFrame) Renderer3D::BeginSubPass(m_CommandBuffers[slot]); else Renderer3D::BeginScene(viewProjection, m_CommandBuffers[slot]);
				if (!meshletIndirectOrder.empty())
				{
					const bool multiDrawIndirect = !m_Device || m_Device->GetCapabilities().MultiDrawIndirect;
					for (const uint32_t eid : meshletIndirectOrder)
					{
						const auto cacheIt = m_MeshletGpuCache.find(eid);
						if (cacheIt == m_MeshletGpuCache.end())
							continue;
						const MeshletGpuCacheEntry& entry = cacheIt->second;
						if (!entry.ClusteredMesh || !entry.IndirectArgsBuffer[slot] || entry.Clusters.empty())
							continue;
						Renderer3D::SubmitMeshletIndirect(
							entry.ClusteredMesh,
							entry.MaterialAsset,
							entry.Color,
							entry.ModelMatrix,
							entry.IndirectArgsBuffer[slot],
							static_cast<uint32_t>(entry.Clusters.size()),
							static_cast<int32_t>(eid),
							multiDrawIndirect);
					}
				}
				struct BatchKey
				{
					const Mesh* MeshPtr = nullptr;
					uint32_t Submesh = 0;
					const Material* MaterialPtr = nullptr;
					glm::vec4 Color { 1.0f };
					bool operator<(const BatchKey& other) const
					{
						return std::tie(MeshPtr, Submesh, MaterialPtr, Color.x, Color.y, Color.z, Color.w)
							< std::tie(other.MeshPtr, other.Submesh, other.MaterialPtr,
								other.Color.x, other.Color.y, other.Color.z, other.Color.w);
					}
				};
				constexpr size_t kMinBatchInstances = 4;
				std::map<BatchKey, std::vector<uint32_t>> buckets;
				if (RenderSettings::Get().Instancing)
				{
					for (const uint32_t drawIndex : visibleDraws)
					{
						const FrameMeshDraw& draw = draws[drawIndex];
						if (meshletIndirectEntities.find(static_cast<uint32_t>(draw.Entity)) != meshletIndirectEntities.end())
							continue;
						if (draw.Transparent || draw.Skinned || draw.LodFadeByte != 0 || (draw.MorphWeights && !draw.MorphWeights->empty()))
							continue;
						buckets[{ draw.MeshAsset.get(), draw.SubmeshIndex, draw.MaterialAsset.get(),
							draw.Color }].push_back(drawIndex);
					}
				}
				const auto batchEligible = [&buckets, kMinBatchInstances](const FrameMeshDraw& draw)
				{
					const auto found = buckets.find({ draw.MeshAsset.get(), draw.SubmeshIndex,
						draw.MaterialAsset.get(), draw.Color });
					return found != buckets.end() && found->second.size() >= kMinBatchInstances;
				};
				std::vector<uint32_t> transparentOrder;
				{
					const glm::vec3 cameraPosition = glm::vec3(cameraTransform[3]);
					std::vector<std::pair<float, uint32_t>> sorted;
					for (const uint32_t drawIndex : visibleDraws)
					{
						const FrameMeshDraw& draw = draws[drawIndex];
						if (!draw.Transparent)
							continue;
						const glm::vec3 center = (draw.WorldMin + draw.WorldMax) * 0.5f;
						const glm::vec3 delta = center - cameraPosition;
						sorted.emplace_back(glm::dot(delta, delta), drawIndex);
					}
					std::stable_sort(sorted.begin(), sorted.end(),
						[](const std::pair<float, uint32_t>& left, const std::pair<float, uint32_t>& right)
						{
							return left.first > right.first;
						});
					transparentOrder.reserve(sorted.size());
					for (const auto& [distance, drawIndex] : sorted)
						transparentOrder.push_back(drawIndex);
				}
				for (const bool transparentPass : { false, true })
				{
					for (const uint32_t drawIndex : (transparentPass ? transparentOrder : visibleDraws))
					{
						const FrameMeshDraw& draw = draws[drawIndex];
						if (meshletIndirectEntities.find(static_cast<uint32_t>(draw.Entity)) != meshletIndirectEntities.end())
							continue;
						if (!draw.Transparent && batchEligible(draw))
							continue;
						if (draw.Transparent != transparentPass)
							continue;
						const int32_t entityId = static_cast<int32_t>(static_cast<uint32_t>(draw.Entity));
						if (draw.LodFadeByte != 0)
							Renderer3D::SetNextDrawLodFade(draw.LodFadeByte);
						const bool isSkinnedMeshMain = draw.MeshAsset && (draw.MeshAsset->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned);
						const float* mainMorphPtr = (draw.MorphWeights && !draw.MorphWeights->empty())
							? draw.MorphWeights->data() : nullptr;
						const uint32_t mainMorphCount = mainMorphPtr ? static_cast<uint32_t>(draw.MorphWeights->size()) : 0u;
						if (draw.Skinned || isSkinnedMeshMain)
						{
							uint32_t submitted = UINT32_MAX;
							static const std::vector<glm::mat4> s_IdentityPalette(Renderer3D::MaxBonePalette, glm::mat4(1.0f));
							const glm::mat4* palData = (draw.Palette && !draw.Palette->empty()) ? draw.Palette->data() : s_IdentityPalette.data();
							const uint32_t palCount = (draw.Palette && !draw.Palette->empty()) ? static_cast<uint32_t>(draw.Palette->size()) : static_cast<uint32_t>(s_IdentityPalette.size());
							Renderer3D::SetNextDrawOptions(draw.SkinningMode, mainMorphPtr, mainMorphCount);

							if (draw.MaterialAsset)
							{
								submitted = Renderer3D::SubmitSkinned(draw.MeshAsset, draw.SubmeshIndex,
									draw.MaterialAsset, *draw.Model, palData, palCount, entityId);
							}
							else
							{
								submitted = Renderer3D::SubmitSkinned(draw.MeshAsset, draw.SubmeshIndex,
									draw.Color, *draw.Model, palData, palCount, entityId);
							}
							if (submitted != UINT32_MAX)
								continue;

							if (isSkinnedMeshMain)
							{
								const std::string meshName = draw.MeshAsset->GetDesc().DebugName;
								WarnOnce("skinned-draw:" + meshName,
									"Skinning submission rejected (palette/object slot/per-frame quota; skipping '" + meshName + "')");
								continue;
							}
						}
						if (mainMorphPtr)
							Renderer3D::SetNextDrawOptions(0, mainMorphPtr, mainMorphCount);
						if (draw.SubmeshIndex == UINT32_MAX)
						{
							if (draw.MaterialAsset)
								Renderer3D::Submit(draw.MeshAsset, draw.MaterialAsset, *draw.Model, entityId);
							else
								Renderer3D::Submit(draw.MeshAsset, *draw.Model, draw.Color, entityId);
						}
						else if (draw.MaterialAsset)
							Renderer3D::SubmitSubmesh(draw.MeshAsset, draw.SubmeshIndex, draw.MaterialAsset,
								*draw.Model, entityId);
						else
							Renderer3D::SubmitSubmesh(draw.MeshAsset, draw.SubmeshIndex, draw.Color,
								*draw.Model, entityId);
					}
				}
				std::vector<glm::mat4> batchTransforms;
				std::vector<glm::vec4> batchColors;
				std::vector<int32_t> batchEntityIds;
				for (auto& [key, indices] : buckets)
				{
					if (indices.size() < kMinBatchInstances)
						continue;
					batchTransforms.clear();
					batchColors.clear();
					batchEntityIds.clear();
					batchTransforms.reserve(indices.size());
					batchColors.reserve(indices.size());
					batchEntityIds.reserve(indices.size());
					for (const uint32_t drawIndex : indices)
					{
						const FrameMeshDraw& draw = draws[drawIndex];
						batchTransforms.push_back(*draw.Model);
						batchColors.push_back(draw.Color);
						batchEntityIds.push_back(static_cast<int32_t>(static_cast<uint32_t>(draw.Entity)));
					}
					const Ref<Mesh>& batchMesh = draws[indices.front()].MeshAsset;
					const Ref<Material>& batchMaterial = draws[indices.front()].MaterialAsset;
					const uint32_t submitted = Renderer3D::SubmitInstanced(batchMesh, key.Submesh, batchMaterial,
						batchTransforms.data(), batchColors.data(), batchEntityIds.data(),
						static_cast<uint32_t>(indices.size()));
					if (submitted != 0)
						continue;
					for (const uint32_t drawIndex : indices)
					{
						const FrameMeshDraw& draw = draws[drawIndex];
						const int32_t entityId = static_cast<int32_t>(static_cast<uint32_t>(draw.Entity));
						if (draw.SubmeshIndex == UINT32_MAX)
						{
							if (draw.MaterialAsset)
								Renderer3D::Submit(draw.MeshAsset, draw.MaterialAsset, *draw.Model, entityId);
							else
								Renderer3D::Submit(draw.MeshAsset, *draw.Model, draw.Color, entityId);
						}
						else if (draw.MaterialAsset)
							Renderer3D::SubmitSubmesh(draw.MeshAsset, draw.SubmeshIndex, draw.MaterialAsset,
								*draw.Model, entityId);
						else
							Renderer3D::SubmitSubmesh(draw.MeshAsset, draw.SubmeshIndex, draw.Color,
								*draw.Model, entityId);
					}
				}
				Renderer3D::EndScene();
			}
		}

		// 3D Terrain and Foliage render inside the Linear HDR + GBuffer Scene Pass
		RenderTerrain(sceneCamera3D, cameraTransform);
		RenderFoliage(sceneCamera3D, cameraTransform);
		m_CommandBuffers[slot]->EndRenderPass();
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stMain = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}

		// Execute Dynamic & Skinned Motion Vector (Velocity Buffer) Pass + Post-Lighting HDR Render Graph
		{
			const bool isVulkan = isVulkanBackend;
			const glm::vec3 camForward = glm::length(glm::vec3(cameraTransform[2])) > 1e-5f
				? -glm::normalize(glm::vec3(cameraTransform[2]))
				: glm::vec3(0.0f, 0.0f, -1.0f);
			const bool cameraTeleported = !m_HasPrevCameraState ||
				(m_LastTemporalScene != m_ActiveScene) ||
				(glm::distance(cameraPos, m_PrevCameraPos) > 5.0f) ||
				(glm::dot(camForward, m_PrevCameraForward) < 0.70f);
			const glm::mat4 prevVP = cameraTeleported ? unjitteredVP : m_PrevUnjitteredViewProj;

			if (cameraTeleported)
			{
				m_PrevEntityModels.clear();
				m_PrevEntityPalettes.clear();
			}

			Rhi::Handle<Rhi::Texture> activeVelocityTex;
			if (!cameraTeleported && m_Samples == 1 && m_VelocityFramebuffer && m_VelocityTexture && Renderer3D::GetVelocityRenderPass())
			{
				const auto matrixChanged = [](const glm::mat4& a, const glm::mat4& b) -> bool
				{
					for (int c = 0; c < 4; ++c)
						for (int r = 0; r < 4; ++r)
							if (std::fabs(a[c][r] - b[c][r]) > 1e-5f) return true;
					return false;
				};
				std::vector<uint32_t> dynamicVelocityDraws;
				for (const uint32_t drawIndex : visibleDraws)
				{
					const FrameMeshDraw& draw = draws[drawIndex];
					if (draw.Transparent || !draw.MeshAsset || !draw.Model)
						continue;
					const uint32_t eid = static_cast<uint32_t>(draw.Entity);
					if (meshletIndirectEntities.find(eid) != meshletIndirectEntities.end())
						continue;
					const auto prevIt = m_PrevEntityModels.find(eid);
					const bool moved = (prevIt != m_PrevEntityModels.end()) && matrixChanged(*draw.Model, prevIt->second);
					if (draw.Skinned || moved || (draw.MorphWeights && !draw.MorphWeights->empty()))
						dynamicVelocityDraws.push_back(drawIndex);
				}
				std::vector<uint32_t> movedMeshletEntities;
				for (const uint32_t eid : meshletIndirectOrder)
				{
					const auto cacheIt = m_MeshletGpuCache.find(eid);
					if (cacheIt == m_MeshletGpuCache.end() || !cacheIt->second.ClusteredMesh)
						continue;
					const auto prevIt = m_PrevEntityModels.find(eid);
					if (prevIt != m_PrevEntityModels.end() && matrixChanged(cacheIt->second.ModelMatrix, prevIt->second))
						movedMeshletEntities.push_back(eid);
				}
				if (!dynamicVelocityDraws.empty() || !movedMeshletEntities.empty())
				{
					Renderer3D::BeginVelocityPass(viewProjection, unjitteredVP, prevVP,
						m_VelocityFramebuffer, m_CommandBuffers[slot], m_Width, m_Height);
					static const std::vector<glm::mat4> s_VelIdentity(Renderer3D::MaxBonePalette, glm::mat4(1.0f));
					for (const uint32_t drawIndex : dynamicVelocityDraws)
					{
						const FrameMeshDraw& draw = draws[drawIndex];
						const uint32_t eid = static_cast<uint32_t>(draw.Entity);
						const auto prevMIt = m_PrevEntityModels.find(eid);
						const glm::mat4& prevM = (prevMIt != m_PrevEntityModels.end()) ? prevMIt->second : *draw.Model;
						const float* mp = (draw.MorphWeights && !draw.MorphWeights->empty()) ? draw.MorphWeights->data() : nullptr;
						const uint32_t mc = mp ? static_cast<uint32_t>(draw.MorphWeights->size()) : 0u;
						if (draw.Skinned || draw.MeshAsset->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned)
						{
							const glm::mat4* currP = (draw.Palette && !draw.Palette->empty()) ? draw.Palette->data() : s_VelIdentity.data();
							const uint32_t currPC = (draw.Palette && !draw.Palette->empty()) ? static_cast<uint32_t>(draw.Palette->size()) : static_cast<uint32_t>(s_VelIdentity.size());
							const auto prevPIt = m_PrevEntityPalettes.find(eid);
							const glm::mat4* prevP = (prevPIt != m_PrevEntityPalettes.end() && !prevPIt->second.empty()) ? prevPIt->second.data() : currP;
							const uint32_t prevPC = (prevPIt != m_PrevEntityPalettes.end() && !prevPIt->second.empty()) ? static_cast<uint32_t>(prevPIt->second.size()) : currPC;
							Renderer3D::SubmitVelocitySkinned(draw.MeshAsset, draw.SubmeshIndex, *draw.Model, prevM,
								currP, currPC, prevP, prevPC, mp, mc);
						}
						else
						{
							Renderer3D::SubmitVelocity(draw.MeshAsset, draw.SubmeshIndex, *draw.Model, prevM, mp, mc);
						}
					}
					for (const uint32_t eid : movedMeshletEntities)
					{
						const auto cacheIt = m_MeshletGpuCache.find(eid);
						if (cacheIt == m_MeshletGpuCache.end() || !cacheIt->second.ClusteredMesh)
							continue;
						const auto prevMIt = m_PrevEntityModels.find(eid);
						const glm::mat4& prevM = (prevMIt != m_PrevEntityModels.end()) ? prevMIt->second : cacheIt->second.ModelMatrix;
						Renderer3D::SubmitVelocity(cacheIt->second.ClusteredMesh, UINT32_MAX,
							cacheIt->second.ModelMatrix, prevM, nullptr, 0u);
					}
					Renderer3D::EndVelocityPass();
					activeVelocityTex = m_VelocityTexture;
				}
			}
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stVel = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}

			// Snapshot current visible entity models and bone palettes for next frame motion vectors
			{
				std::unordered_map<uint32_t, glm::mat4> nextModels;
				std::unordered_map<uint32_t, std::vector<glm::mat4>> nextPalettes;
				nextModels.reserve(visibleDraws.size() + meshletIndirectOrder.size());
				for (const uint32_t drawIndex : visibleDraws)
				{
					const FrameMeshDraw& draw = draws[drawIndex];
					if (!draw.Model || draw.Entity == entt::null) continue;
					const uint32_t eid = static_cast<uint32_t>(draw.Entity);
					nextModels[eid] = *draw.Model;
					if (draw.Skinned && draw.Palette && !draw.Palette->empty() && nextPalettes.find(eid) == nextPalettes.end())
						nextPalettes[eid] = *draw.Palette;
				}
				for (const uint32_t eid : meshletIndirectOrder)
				{
					if (const auto cacheIt = m_MeshletGpuCache.find(eid); cacheIt != m_MeshletGpuCache.end())
						nextModels[eid] = cacheIt->second.ModelMatrix;
				}
				m_PrevEntityModels.swap(nextModels);
				m_PrevEntityPalettes.swap(nextPalettes);
			}

			for (auto meshletIt = m_MeshletGpuCache.begin(); meshletIt != m_MeshletGpuCache.end(); )
			{
				if (activeMeshletEntities.find(meshletIt->first) == activeMeshletEntities.end())
				{
					queueReleaseMeshletEntry(meshletIt->second);
					meshletIt = m_MeshletGpuCache.erase(meshletIt);
				}
				else
				{
					++meshletIt;
				}
			}
			if (m_ActiveScene && !m_ClothMeshCache.empty())
			{
				const auto& clothReg = static_cast<const Scene&>(*m_ActiveScene).GetRegistry();
				std::unordered_set<uint32_t> activeClothEntities;
				for (const entt::entity clothEntity : clothReg.view<TransformComponent, CharacterClothComponent>())
				{
					if (!m_ActiveScene->IsEntityInActiveDataLayers(clothEntity))
						continue;
					if (clothReg.get<CharacterClothComponent>(clothEntity).Enabled == 0)
						continue;
					const CharacterClothMeshState* clothState = CharacterClothSystem::GetClothState(clothEntity);
					if (!clothState || clothState->Positions.empty() || clothState->Indices.size() < 3u)
						continue;
					activeClothEntities.insert(static_cast<uint32_t>(clothEntity));
				}
				for (auto clothIt = m_ClothMeshCache.begin(); clothIt != m_ClothMeshCache.end(); )
				{
					if (activeClothEntities.find(clothIt->first) == activeClothEntities.end())
					{
						for (Ref<Mesh>& m : clothIt->second.Slots)
							if (m) Renderer3D::PurgeMeshGpu(m.get());
						clothIt = m_ClothMeshCache.erase(clothIt);
					}
					else
					{
						++clothIt;
					}
				}
			}

			PostLightingUniforms postUbo;
			postUbo.Projection = unjitteredAdaptedProj;
			postUbo.InvProjection = glm::inverse(unjitteredAdaptedProj);
			postUbo.View = viewMat;
			postUbo.InvView = cameraTransform;
			postUbo.PrevViewProj = prevVP;
			postUbo.UnjitteredViewProj = unjitteredVP;
			postUbo.TemporalParams = glm::vec4(currJitterNdc.x, currJitterNdc.y, m_PrevJitterNdc.x, m_PrevJitterNdc.y);
			postUbo.ExposureTemporalCtrl = glm::vec4(
				lightingSettings.AutoExposureSpeed,
				std::clamp(m_DeltaSeconds > 0.0f ? m_DeltaSeconds : 0.016f, 0.001f, 0.25f),
				0.10f,
				cameraTeleported ? 0.0f : 1.0f);
			postUbo.ScreenParams = glm::vec4(
				static_cast<float>(m_Width), static_cast<float>(m_Height),
				1.0f / static_cast<float>(std::max(1u, m_Width)),
				1.0f / static_cast<float>(std::max(1u, m_Height)));
			postUbo.AoParams = glm::vec4(
				lightingSettings.AoIntensity,
				lightingSettings.AoRadius,
				lightingSettings.ContactShadowLength,
				lightingSettings.ContactShadowIntensity);
			postUbo.BloomParams = glm::vec4(
				lightingSettings.BloomIntensity,
				lightingSettings.BloomThreshold,
				lightingSettings.BloomKnee,
				1.0f);
			postUbo.GradingParams = glm::vec4(
				lightingSettings.ExposureEV,
				lightingSettings.Saturation,
				lightingSettings.Contrast,
				lightingSettings.Temperature);

			PostProcessUniforms legacyPp {};
			if (m_ActiveScene)
				legacyPp = PostProcessPipeline::GetActiveUniforms(*m_ActiveScene);
			postUbo.LensParams = glm::vec4(
				lightingSettings.Tint,
				legacyPp.Enabled ? legacyPp.VignetteIntensity : 0.0f,
				legacyPp.Enabled ? legacyPp.ChromaticAberration : 0.0f,
				legacyPp.Enabled ? legacyPp.FlashWhiteIntensity : 0.0f);

			if (lightRig.Uniforms.LightCounts.x > 0u)
			{
				const glm::vec3 worldLightDir(lightRig.Uniforms.Lights[0].DirectionRange);
				const float len = glm::length(worldLightDir);
				const glm::vec3 toSunWorld = len > 1e-5f ? (-worldLightDir / len) : glm::vec3(0.0f, 1.0f, 0.0f);
				const glm::vec3 toSunView = glm::normalize(glm::mat3(viewMat) * toSunWorld);
				postUbo.SunDirView = glm::vec4(toSunView, 1.0f);
			}
			else
			{
				postUbo.SunDirView = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
			}

			const uint32_t activeTemporalFrame = (m_StationaryFrameCount < 20u) ? (m_FrameCounter++) : m_FrameCounter;
			postUbo.IndirectParams = glm::vec4(
				lightingSettings.SsgiIntensity,
				lightingSettings.SsrIntensity,
				static_cast<float>(activeTemporalFrame & 0xFFFFu),
				isVulkan ? 0.0f : 1.0f);
			postUbo.ModeFlags = glm::uvec4(
				static_cast<uint32_t>(lightingSettings.TonemapMode),
				static_cast<uint32_t>(lightingSettings.QualityPreset),
				static_cast<uint32_t>(lightingSettings.Flags),
				static_cast<uint32_t>(lightingSettings.DebugView));

			postUbo.ProbeTintIntensity = glm::vec4(resolvedProbe.Tint, resolvedProbe.Intensity);
			postUbo.ProbeSkyParams = glm::vec4(resolvedProbe.SkyTint, resolvedProbe.BoxProjectionWeight);
			postUbo.ProbePosAndFlags = glm::vec4(resolvedProbe.Center, m_LightingPostProcess.HasPrefilteredEnv() ? 1.0f : 0.0f);
			postUbo.ProbeBoxExtents = glm::vec4(resolvedProbe.HalfExtents, resolvedProbe.BoxProjectionWeight);
			postUbo.ProbeBoxAxisX = glm::vec4(resolvedProbe.Rotation[0], resolvedProbe.BlendWeight);
			postUbo.ProbeBoxAxisY = glm::vec4(resolvedProbe.Rotation[1], lightRig.Uniforms.SkyIrradianceSH[0].w);
			postUbo.ProbeBoxAxisZ = glm::vec4(resolvedProbe.Rotation[2], 0.0f);

			LightingPostProcessInputs ppInputs;
			ppInputs.HdrColor = m_HdrColorTexture;
			ppInputs.GBuffer = m_GBufferTexture;
			ppInputs.Albedo = m_AlbedoTexture;
			ppInputs.Depth = m_DepthTexture;
			ppInputs.VelocityTexture = activeVelocityTex;
			ppInputs.OutputLdrColor = m_ColorTexture;
			ppInputs.CsmShadowMap = Renderer3D::GetShadowMapTexture();
			ppInputs.LocalShadowAtlas = Renderer3D::GetLocalShadowAtlasTexture();
			ppInputs.DynamicLightsBuffer = m_DynamicLightBuffers[slot];
			ppInputs.GIProbeVolumesBuffer = m_GIProbeVolumesBuffers[slot];
			ppInputs.GIProbeGridBuffer = m_GIProbeGridBuffers[slot];
			ppInputs.AerialPerspectiveColor = glm::vec4(0.42f, 0.60f, 0.88f, 0.20f);
			if (lightRig.Uniforms.LightCounts.x > 0u)
			{
				const glm::vec3 d(lightRig.Uniforms.Lights[0].DirectionRange);
				const glm::vec3 toSun = glm::length(d) > 1e-5f ? -glm::normalize(d) : glm::vec3(0.0f, 1.0f, 0.0f);
				const glm::vec3 horizSky = LightingPostProcessMath::EvaluatePhysicalSkyAtmosphere(
					glm::normalize(glm::vec3(camForward.x, 0.08f, camForward.z)), toSun,
					glm::vec3(lightRig.Uniforms.Lights[0].ColorIntensity),
					std::max(0.2f, lightRig.Uniforms.Lights[0].ColorIntensity.a * 0.35f), 0.1f);
				ppInputs.AerialPerspectiveColor = glm::vec4(glm::clamp(horizSky, glm::vec3(0.05f), glm::vec3(2.5f)), 0.18f);
			}
			VolumetricFogComponent activeFog;
			if (LightingPostProcessMath::ResolveActiveVolumetricFog(m_ActiveScene, activeFog))
			{
				ppInputs.VolumetricEnabled = true;
				FroxelVolumetricUniforms& fu = ppInputs.FroxelUniforms;
				fu.InvProjection = postUbo.InvProjection;
				fu.InvView = cameraTransform;
				fu.PrevViewProj = prevVP;
				for (int c = 0; c < 4; ++c)
					fu.ShadowVPs[c] = lightRig.Uniforms.ShadowViewProjections[c];
				for (int ls = 0; ls < 16; ++ls)
				{
					fu.LocalShadowVPs[ls] = lightRig.LocalShadows.LocalShadowViewProjections[ls];
					fu.LocalShadowParams[ls] = lightRig.LocalShadows.LocalShadowParams[ls];
				}
				if (lightRig.Uniforms.LightCounts.x > 0u)
				{
					const glm::vec3 d(lightRig.Uniforms.Lights[0].DirectionRange);
					const glm::vec3 toSun = glm::length(d) > 1e-5f ? -glm::normalize(d) : glm::vec3(0.0f, 1.0f, 0.0f);
					fu.SunDirIntensity = glm::vec4(toSun, lightRig.Uniforms.Lights[0].ColorIntensity.a);
					fu.SunColorShaft = glm::vec4(glm::vec3(lightRig.Uniforms.Lights[0].ColorIntensity), activeFog.SunShaftIntensity);
				}
				fu.FogScatterDensity = glm::vec4(activeFog.ScatteringColor, activeFog.Density);
				fu.FogAmbientFalloff = glm::vec4(activeFog.EmissiveAmbient, activeFog.HeightFalloff);
				fu.FogRangeParams = glm::vec4(activeFog.BaseHeight, activeFog.Anisotropy, activeFog.StartDistance, activeFog.MaxDistance);
				fu.FogQualityParams = glm::vec4(activeFog.ExtinctionScale, activeFog.LocalLightScattering,
					static_cast<float>(lightRig.DynamicLights.size()), static_cast<float>(activeFog.Flags));
				fu.CameraPosFrame = glm::vec4(cameraPos, isVulkan ? 0.0f : 1.0f);
				fu.TemporalParams = glm::vec4(postUbo.IndirectParams.z, cameraTeleported ? 0.0f : 1.0f, activeFog.StartDistance, activeFog.MaxDistance);

				VolumetricFogUniforms& vu = ppInputs.VolumetricUniforms;
				vu.InvProjection = postUbo.InvProjection;
				vu.InvView = cameraTransform;
				for (int c = 0; c < 4; ++c)
				{
					vu.ShadowVPs[c] = lightRig.Uniforms.ShadowViewProjections[c];
					vu.LocalShadowVPs[c] = lightRig.LocalShadows.LocalShadowViewProjections[c];
					vu.LocalShadowParams[c] = lightRig.LocalShadows.LocalShadowParams[c];
				}
				if (lightRig.Uniforms.LightCounts.x > 0u)
				{
					const glm::vec3 d(lightRig.Uniforms.Lights[0].DirectionRange);
					const glm::vec3 toSun = glm::length(d) > 1e-5f ? -glm::normalize(d) : glm::vec3(0.0f, 1.0f, 0.0f);
					vu.SunDirIntensity = glm::vec4(toSun, lightRig.Uniforms.Lights[0].ColorIntensity.a);
					vu.SunColorShaft = glm::vec4(glm::vec3(lightRig.Uniforms.Lights[0].ColorIntensity), activeFog.SunShaftIntensity);
				}
				vu.FogScatterDensity = glm::vec4(activeFog.ScatteringColor, activeFog.Density);
				vu.FogAmbientFalloff = glm::vec4(activeFog.EmissiveAmbient, activeFog.HeightFalloff);
				vu.FogRangeParams = glm::vec4(activeFog.BaseHeight, activeFog.Anisotropy, activeFog.StartDistance, activeFog.MaxDistance);
				vu.FogQualityParams = glm::vec4(activeFog.ExtinctionScale, activeFog.LocalLightScattering,
					static_cast<float>(std::clamp<uint8_t>(activeFog.RaySteps, 12u, 64u)),
					static_cast<float>(activeFog.Flags));
				vu.CameraPosFrame = glm::vec4(cameraPos, isVulkan ? 0.0f : 1.0f);
				int spotPacked = 0;
				for (const GpuLightEx& dl : lightRig.DynamicLights)
				{
					if (dl.PositionType.w > 1.5f && dl.PositionType.w < 2.5f && spotPacked < 2)
					{
						vu.SpotPosRange[spotPacked] = glm::vec4(glm::vec3(dl.PositionType), dl.DirectionRange.w);
						vu.SpotDirOuter[spotPacked] = glm::vec4(glm::vec3(dl.DirectionRange), dl.Extra0.y);
						vu.SpotColorInner[spotPacked] = glm::vec4(glm::vec3(dl.ColorIntensity) * dl.ColorIntensity.a, dl.Extra0.x);
						++spotPacked;
					}
				}
			}
			ppInputs.Width = m_Width;
			ppInputs.Height = m_Height;
			ppInputs.FrameSlot = slot;
			bool depthSampleable = (m_Samples == 1);
			if (m_Samples > 1 && m_DepthMsaaTexture && m_DepthTexture)
			{
				depthSampleable = m_LightingPostProcess.ResolveMsaaDepth(
					m_CommandBuffers[slot], m_DepthMsaaTexture, m_DepthTexture, m_Width, m_Height, slot);
			}
			ppInputs.DepthSampleable = depthSampleable;
			ppInputs.ResetTemporalHistory = cameraTeleported;
			m_LightingPostProcess.Execute(m_CommandBuffers[slot], ppInputs, postUbo);
			m_PrevUnjitteredViewProj = unjitteredVP;
			m_PrevCameraPos = cameraPos;
			m_PrevCameraForward = camForward;
			m_PrevJitterNdc = currJitterNdc;
			m_HasPrevCameraState = true;
			m_LastTemporalScene = m_ActiveScene;
		}
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stPp = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			stageT0 = t1;
		}

		// Pass 5: LDR Overlay & 2D Pass (loads tonemapped LDR color, entity IDs, and 3D depth)
		// Bind unjittered camera buffer so post-TAA overlays (Ground Grid, Axes, Gizmos, Decals, Particles, NavMesh) never jitter!
		m_CommandBuffers[slot]->BeginRenderPass(m_RenderPass, m_Framebuffer, {});
		m_CommandBuffers[slot]->SetViewport({ 0, 0, static_cast<float>(m_Width), static_cast<float>(m_Height) });
		m_CommandBuffers[slot]->SetScissor({ 0, 0, m_Width, m_Height });
		m_CommandBuffers[slot]->BindDescriptorSet(
			m_UnjitteredGlobalDescriptorSets[slot] ? m_UnjitteredGlobalDescriptorSets[slot] : m_GlobalDescriptorSets[slot], 0);

		const Lighting2D::Light2DUniforms light2D = Lighting2D::BuildSceneLight2DUniforms(m_ActiveScene);
		Renderer2D::SetLight2DUniforms(&light2D, sizeof(light2D));
		Renderer2D::StartBatch();
		Renderer2D::BeginScene(camera, cameraTransform, m_CommandBuffers[slot]);

		if (m_Options.ShowSelectionOutline && selectedEntity)
		{
			if (selectedEntity.HasComponent<SpriteComponent>() &&
				!selectedEntity.HasComponent<MeshRendererComponent>())
			{
				auto& transform = selectedEntity.GetComponent<TransformComponent>();
				const auto& sprite = selectedEntity.GetComponent<SpriteComponent>();
				glm::mat4 rectTr = transform.GetLocalMatrix();
				if (sprite.Pivot.x != 0.5f || sprite.Pivot.y != 0.5f)
				{
					rectTr = glm::translate(rectTr, glm::vec3(0.5f - sprite.Pivot.x, 0.5f - sprite.Pivot.y, 0.0f));
				}
				Renderer2D::DrawRectCore(rectTr, { 1.0f, 0.5f, 0.0f, 1.0f }, selectedEntity);
				const float crossSz = 0.08f * std::max(transform.Scale.x, 1.0f);
				Renderer2D::DrawLineCore(transform.Location - glm::vec3(crossSz, 0.0f, 0.0f),
					transform.Location + glm::vec3(crossSz, 0.0f, 0.0f), { 0.2f, 0.95f, 0.95f, 1.0f }, selectedEntity);
				Renderer2D::DrawLineCore(transform.Location - glm::vec3(0.0f, crossSz, 0.0f),
					transform.Location + glm::vec3(0.0f, crossSz, 0.0f), { 0.2f, 0.95f, 0.95f, 1.0f }, selectedEntity);
			}
			if (selectedEntity.HasComponent<TilemapComponent>() &&
				!selectedEntity.HasComponent<MeshRendererComponent>())
			{
				auto& transform = selectedEntity.GetComponent<TransformComponent>();
				const auto& tilemapComp = selectedEntity.GetComponent<TilemapComponent>();
				std::shared_ptr<Tilemap> tm = nullptr;
				if (tilemapComp.Tilemap.HasPath())
				{
					const std::string& tmPath = StringPool::Get().PathOf(tilemapComp.Tilemap.Path);
					if (!tmPath.empty())
						tm = Tilemap::GetOrLoad(tmPath);
				}
				const uint32_t tmW = tm ? tm->GetWidth() : 16u;
				const uint32_t tmH = tm ? tm->GetHeight() : 16u;
				const float cellW = tilemapComp.CellSize.x > 0.0f ? tilemapComp.CellSize.x : (tm ? tm->GetCellSize().x : 1.0f);
				const float cellH = tilemapComp.CellSize.y > 0.0f ? tilemapComp.CellSize.y : (tm ? tm->GetCellSize().y : 1.0f);
				const float mapW = static_cast<float>(tmW) * cellW;
				const float mapH = static_cast<float>(tmH) * cellH;
				const glm::mat4 baseTr = transform.GetLocalMatrix();
				const glm::mat4 rectTr = baseTr * glm::scale(glm::mat4(1.0f), glm::vec3(mapW, mapH, 1.0f));
				Renderer2D::DrawRectCore(rectTr, { 1.0f, 0.5f, 0.0f, 1.0f }, selectedEntity);
				if (!tilemapComp.ShowGrid)
				{
					for (uint32_t gx = 1; gx < tmW; ++gx)
					{
						const float lx = -mapW * 0.5f + static_cast<float>(gx) * cellW;
						const glm::vec3 p0 = glm::vec3(baseTr * glm::vec4(lx, -mapH * 0.5f, 0.0f, 1.0f));
						const glm::vec3 p1 = glm::vec3(baseTr * glm::vec4(lx,  mapH * 0.5f, 0.0f, 1.0f));
						Renderer2D::DrawLineCore(p0, p1, { 1.0f, 0.65f, 0.15f, 0.28f }, selectedEntity);
					}
					for (uint32_t gy = 1; gy < tmH; ++gy)
					{
						const float ly = -mapH * 0.5f + static_cast<float>(gy) * cellH;
						const glm::vec3 p0 = glm::vec3(baseTr * glm::vec4(-mapW * 0.5f, ly, 0.0f, 1.0f));
						const glm::vec3 p1 = glm::vec3(baseTr * glm::vec4( mapW * 0.5f, ly, 0.0f, 1.0f));
						Renderer2D::DrawLineCore(p0, p1, { 1.0f, 0.65f, 0.15f, 0.28f }, selectedEntity);
					}
				}
			}
		}

		if (m_Options.ShowDebugColliders || m_Options.ShowDebugLights)
		{
			RenderDebug(camera, cameraTransform);
		}
		RenderGroundGrid(camera, cameraTransform);
		Render2DLighting(camera, cameraTransform);
		RenderGeometry(camera, cameraTransform);
		RenderDecals(camera, cameraTransform);
		RenderParticles(camera, cameraTransform);

		if (m_ActiveScene && !m_ActiveScene->m_Registry.view<WeatherSystemComponent>().empty())
		{
			const glm::vec3 camPos = glm::vec3(cameraTransform[3]);
			const auto localWeather = WeatherSystem::GetAtmosphereAt(*m_ActiveScene, camPos);
			float sceneTime = static_cast<float>(m_ActiveScene->GetTime().ElapsedSeconds);
			if (sceneTime <= 0.0001f)
				sceneTime = m_WaterAccumulatedTime;
			RenderPrecipitation(camera, cameraTransform, localWeather, sceneTime);
		}

		// FlashWhite, Vignette, ChromaticAberration, Bloom, GTAO & Tonemapping are executed in LightingPostProcessGraph.

		RenderNavMesh(camera, cameraTransform);

		Renderer2D::EndScene();
		m_CommandBuffers[slot]->EndRenderPass();
		EndGpuTiming(slot);
		{
			Rhi::ResourceBarrier barrier;
			barrier.Texture = m_ColorTexture;
			barrier.Before = Rhi::ResourceState::ColorAttachment;
			barrier.After = Rhi::ResourceState::ShaderReadOnly;
			m_CommandBuffers[slot]->PipelineBarrier({ barrier });
		}
		m_CommandBuffers[slot]->End();
		Renderer::SubmitScene(m_CommandBuffers[slot], m_ColorTexture);
		if (s_StageTimingEnabled)
		{
			const auto t1 = stageNow();
			stOverlay = std::chrono::duration<double, std::milli>(t1 - stageT0).count();
			static struct {
				double Anim = 0, Extract = 0, Lod = 0, Shadow = 0, LocalShadow = 0;
				double Probe = 0, Meshlet = 0, Main = 0, Vel = 0, Pp = 0, Overlay = 0;
				uint32_t N = 0;
			} s_SceneAccum;
			s_SceneAccum.Anim += stAnim;
			s_SceneAccum.Extract += stExtract;
			s_SceneAccum.Lod += stLod;
			s_SceneAccum.Shadow += stShadow;
			s_SceneAccum.LocalShadow += stLocalShadow;
			s_SceneAccum.Probe += stProbe;
			s_SceneAccum.Meshlet += stMeshlet;
			s_SceneAccum.Main += stMain;
			s_SceneAccum.Vel += stVel;
			s_SceneAccum.Pp += stPp;
			s_SceneAccum.Overlay += stOverlay;
			if (++s_SceneAccum.N >= 120)
			{
				const double f = static_cast<double>(s_SceneAccum.N);
				WLD_CORE_INFO("[scene-timing] anim={0:.2f} extract={1:.2f} lod={2:.2f} shadow={3:.2f} localSh={4:.2f} probe={5:.2f} meshlet={6:.2f} main={7:.2f} vel={8:.2f} pp={9:.2f} overlay={10:.2f} (ms/frame, n={11})",
					s_SceneAccum.Anim / f, s_SceneAccum.Extract / f, s_SceneAccum.Lod / f,
					s_SceneAccum.Shadow / f, s_SceneAccum.LocalShadow / f, s_SceneAccum.Probe / f,
					s_SceneAccum.Meshlet / f, s_SceneAccum.Main / f, s_SceneAccum.Vel / f,
					s_SceneAccum.Pp / f, s_SceneAccum.Overlay / f, s_SceneAccum.N);
				s_SceneAccum = {};
			}
		}

		{
			Renderer3D::SceneStatistics stats;
			stats.Objects = static_cast<uint32_t>(draws.size());
			stats.Submitted = static_cast<uint32_t>(visibleDraws.size());
			stats.Culled = stats.Objects - stats.Submitted;
			stats.ShadowCasters = shadowCasters;
			const Renderer3D::Statistics statsNow = Renderer3D::GetStats();
			stats.DrawCalls = statsNow.DrawCalls - statsBeforeScene.DrawCalls;
			stats.Triangles = statsNow.Triangles - statsBeforeScene.Triangles;
			stats.DroppedObjects = statsNow.DroppedObjects - statsBeforeScene.DroppedObjects;
			stats.InstancedBatches = statsNow.InstancedBatches - statsBeforeScene.InstancedBatches;
			stats.InstancedObjects = statsNow.InstancedObjects - statsBeforeScene.InstancedObjects;
			stats.CullingEnabled = cullingEnabled;
			stats.InstancingEnabled = RenderSettings::Get().Instancing;
			stats.GpuMilliseconds = gpuMilliseconds;
			stats.CullMilliseconds = cullMilliseconds;
			stats.SceneMilliseconds = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - sceneStart).count();
			Renderer3D::ReportSceneStatistics(stats);

			WLD_TRACE_COUNTER("Renderer.DrawCalls", static_cast<int64_t>(stats.DrawCalls));
			WLD_TRACE_COUNTER("Renderer.Triangles", static_cast<int64_t>(stats.Triangles));
			WLD_TRACE_COUNTER("Renderer.Submitted", static_cast<int64_t>(stats.Submitted));
			WLD_TRACE_COUNTER("Renderer.Objects", static_cast<int64_t>(stats.Objects));
			WLD_TRACE_COUNTER("Renderer.Culled", static_cast<int64_t>(stats.Culled));
			WLD_TRACE_COUNTER("Renderer.DroppedObjects", static_cast<int64_t>(stats.DroppedObjects));
			WLD_TRACE_COUNTER("Renderer.InstancedBatches", static_cast<int64_t>(stats.InstancedBatches));
			WLD_TRACE_COUNTER("Renderer.Lights", static_cast<int64_t>(statsNow.Lights));
			WLD_TRACE_COUNTER("Renderer.ShadowMs", static_cast<int64_t>(statsNow.ShadowPassMilliseconds * 1000.0));
			WLD_TRACE_COUNTER("Renderer.GpuUs", static_cast<int64_t>(stats.GpuMilliseconds * 1000.0));
			WLD_TRACE_COUNTER("Renderer.SceneUs", static_cast<int64_t>(stats.SceneMilliseconds * 1000.0));
		}
	}

	const glm::mat4* SceneRenderer::ResolveSpriteRenderMatrix(const Scene& scene, entt::entity entity,
		const glm::mat4& localMatrix)
	{
		if (scene.IsPhysicsInterpolationEnabled())
		{
			const FrameExtract& extract = scene.RenderExtract();
			const auto found = extract.InterpolatedIndex.find(entity);
			if (found != extract.InterpolatedIndex.end())
				return &extract.InterpolatedModels[found->second];
		}
		if (const auto* world = scene.GetRegistry().try_get<WorldTransformComponent>(entity))
			return &world->Matrix;
		return &localMatrix;
	}
	Ref<Mesh> SceneRenderer::ResolveMeshAsset(const AssetRef& asset, std::string* error)
	{
		if (m_AssetRegistry)
			return m_AssetRegistry->ResolveMesh(asset, error);
		return Mesh::LoadWModel(asset.Path, error);
	}

	Ref<Mesh> SceneRenderer::ResolveMeshNonBlocking(const AssetRef& asset, std::string* error)
	{
		if (asset.Path.IsValid())
		{
			if (Ref<Mesh> cached = Mesh::FindCachedWModel(asset.Path))
			{
				if (m_AssetRegistry)
					return m_AssetRegistry->ResolveMesh(asset, error);
				if (error) error->clear();
				return cached;
			}
			if (Mesh::IsWModelMissing(asset.Path))
				return nullptr;
			if (m_ActiveScene)
			{
				WorldContext& context = m_ActiveScene->GetContext();
				if (!context.Resources().Has<AsyncLoader>())
					context.Resources().Emplace<AsyncLoader>();
				AsyncLoader& loader = context.Resources().Get<AsyncLoader>();
				const AsyncLoader::Status st = loader.Query(asset.Path);
				if (st.State == AsyncLoader::Phase::Failed)
					return nullptr;
				if (st.State == AsyncLoader::Phase::None)
				{
					loader.RequestMesh(asset.Path);
					if (Ref<Mesh> adoptedNow = Mesh::FindCachedWModel(asset.Path))
						return adoptedNow;
				}
				return nullptr;
			}
		}
		if (asset.Identity.IsValid())
			return ResolveMeshAsset(asset, error);
		return nullptr;
	}

	Ref<Material> SceneRenderer::ResolveMaterialAsset(const AssetRef& asset, std::string* error)
	{
		if (m_AssetRegistry)
			return m_AssetRegistry->ResolveMaterial(asset, error);
		return MaterialLibrary::Get().Load(asset.Path, error);
	}

	Rhi::Handle<Rhi::Texture> SceneRenderer::ResolveTextureAsset(const AssetRef& asset)
	{
		if (m_AssetRegistry)
			return m_AssetRegistry->ResolveTexture(asset);
		return TextureLibrary::Get().Get(asset.Path, /*srgb*/ true);
	}

	void SceneRenderer::Render2DLighting(const Camera&, const glm::mat4&)
	{
		if (!m_ActiveScene)
			return;

		const auto freeformLights = Lighting2D::CollectFreeformLights2D(m_ActiveScene);
		for (const auto& light : freeformLights)
		{
			const size_t n = light.WorldPolygon.size();
			if (n < 3)
				continue;

			const uint32_t entityId = light.Entity != entt::null ? static_cast<uint32_t>(light.Entity) : 0u;
			const glm::vec3 col(light.Color.r, light.Color.g, light.Color.b);
			const float intensityNorm = std::clamp(light.Intensity, 0.0f, 1.0f);

			// 1. Semi-transparent luminous polygon face
			const glm::vec4 faceColor(col.r, col.g, col.b, 0.25f * intensityNorm);
			glm::vec2 centroid(0.0f);
			for (const auto& p : light.WorldPolygon)
				centroid += p;
			centroid /= static_cast<float>(n);

			for (size_t i = 0; i < n; ++i)
			{
				const size_t next = (i + 1) % n;
				const glm::vec3 pos[4] = {
					glm::vec3(centroid.x, centroid.y, 0.0f),
					glm::vec3(light.WorldPolygon[i].x, light.WorldPolygon[i].y, 0.0f),
					glm::vec3(light.WorldPolygon[next].x, light.WorldPolygon[next].y, 0.0f),
					glm::vec3(light.WorldPolygon[next].x, light.WorldPolygon[next].y, 0.0f)
				};
				Renderer2D::DrawQuadPositions(pos, nullptr, faceColor, nullptr, 1.0f, entityId);
			}

			// 2. Outer boundary wireframe line
			const glm::vec4 wireColor(col.r, col.g, col.b, 0.90f * intensityNorm);
			for (size_t i = 0; i < n; ++i)
			{
				const size_t next = (i + 1) % n;
				const glm::vec3 p0(light.WorldPolygon[i].x, light.WorldPolygon[i].y, 0.0f);
				const glm::vec3 p1(light.WorldPolygon[next].x, light.WorldPolygon[next].y, 0.0f);
				Renderer2D::DrawLineCore(p0, p1, wireColor, entityId);
			}

			// 3. Inner feathered falloff edge
			if (light.FalloffDistance > 0.01f)
			{
				const glm::vec4 featherColor(col.r, col.g, col.b, 0.45f * intensityNorm);
				std::vector<glm::vec2> innerPts(n);
				for (size_t i = 0; i < n; ++i)
				{
					const glm::vec2& pPrev = light.WorldPolygon[(i + n - 1) % n];
					const glm::vec2& pCur = light.WorldPolygon[i];
					const glm::vec2& pNext = light.WorldPolygon[(i + 1) % n];

					glm::vec2 d1 = pCur - pPrev;
					glm::vec2 d2 = pNext - pCur;
					const float len1 = glm::length(d1);
					const float len2 = glm::length(d2);
					if (len1 > 1e-5f) d1 /= len1;
					if (len2 > 1e-5f) d2 /= len2;

					const glm::vec2 n1(-d1.y, d1.x);
					const glm::vec2 n2(-d2.y, d2.x);
					glm::vec2 avgN = n1 + n2;
					const float avgLen = glm::length(avgN);
					if (avgLen > 1e-5f)
						avgN /= avgLen;
					else
						avgN = n1;

					innerPts[i] = pCur + avgN * std::min(light.FalloffDistance, 0.8f);
				}

				for (size_t i = 0; i < n; ++i)
				{
					const size_t next = (i + 1) % n;
					Renderer2D::DrawLineCore(
						glm::vec3(innerPts[i].x, innerPts[i].y, 0.0f),
						glm::vec3(innerPts[next].x, innerPts[next].y, 0.0f),
						featherColor, entityId);

					const glm::vec3 stripQuad[4] = {
						glm::vec3(light.WorldPolygon[i].x, light.WorldPolygon[i].y, 0.0f),
						glm::vec3(light.WorldPolygon[next].x, light.WorldPolygon[next].y, 0.0f),
						glm::vec3(innerPts[next].x, innerPts[next].y, 0.0f),
						glm::vec3(innerPts[i].x, innerPts[i].y, 0.0f)
					};
					const glm::vec4 stripColor(col.r, col.g, col.b, 0.15f * intensityNorm);
					Renderer2D::DrawQuadPositions(stripQuad, nullptr, stripColor, nullptr, 1.0f, entityId);
				}
			}
		}
	}

	void SceneRenderer::RenderGeometry(const Camera& camera, const glm::mat4& cameraTransform)
	{
		constexpr size_t kParallelPrepThreshold = 64;
		//
		const auto spriteMatrixOf = [this](entt::entity entity,
			const TransformComponent& transform) -> glm::mat4
		{
			const glm::mat4 local = transform.GetLocalMatrix();
			return *ResolveSpriteRenderMatrix(*m_ActiveScene, entity, local);
		};
		const auto spriteTextureOf = [this](const SpriteComponent& sprite) -> Rhi::Handle<Rhi::Texture>
		{
			if (sprite.Texture.HasPath())
			{
				const std::string& path = StringPool::Get().PathOf(sprite.Texture.Path);
				if (path.length() >= 7 && path.compare(path.length() - 7, 7, ".watlas") == 0)
				{
					auto atlas = TextureAtlas::GetOrLoad(path);
					if (atlas && !atlas->GetTexturePath().empty())
					{
						PathId atlasTexPath = StringPool::Get().InternPath(atlas->GetTexturePath());
						return TextureLibrary::Get().Get(atlasTexPath, true);
					}
					return nullptr;
				}
			}
			return ResolveTextureAsset(sprite.Texture);
		};
		{
			auto group = m_ActiveScene->m_Registry.group<TransformComponent>(entt::get<SpriteComponent>);
			struct SpriteSortItem
			{
				entt::entity entity;
				int32_t sortingLayer;
				int32_t orderInLayer;
				float depthKey;
				uint32_t entityId;
			};
			std::vector<SpriteSortItem> items;
			items.reserve(group.size());
			for (auto entity : group)
			{
				const auto& [transform, sprite] = group.get<TransformComponent, SpriteComponent>(entity);
				float depthKey = 0.0f;
				if (sprite.EnableYSort)
				{
					// Y-Sort: lower world Y (foot closer to screen bottom) renders later to occlude upper entities
					depthKey = -(transform.Location.y + (0.5f - sprite.Pivot.y) * transform.Scale.y);
				}
				else
				{
					depthKey = -transform.Location.z;
				}
				items.push_back({ entity, sprite.SortingLayer, sprite.OrderInLayer, depthKey, static_cast<uint32_t>(entity) });
			}

			std::stable_sort(items.begin(), items.end(), [](const SpriteSortItem& a, const SpriteSortItem& b)
			{
				if (a.sortingLayer != b.sortingLayer)
					return a.sortingLayer < b.sortingLayer;
				if (a.orderInLayer != b.orderInLayer)
					return a.orderInLayer < b.orderInLayer;
				if (std::abs(a.depthKey - b.depthKey) > 1e-4f)
					return a.depthKey < b.depthKey;
				return a.entityId < b.entityId;
			});

			for (const auto& item : items)
			{
				auto [transform, sprite] = group.get<TransformComponent, SpriteComponent>(item.entity);
				Rhi::Handle<Rhi::Texture> texture = nullptr;
				const glm::vec2* texCoords = nullptr;
				glm::vec2 resolvedCoords[4];

				// If sprite.Texture is a .watlas asset, resolve the atlas sub-texture without feeding .watlas to image codecs
				std::shared_ptr<TextureAtlas> atlas = nullptr;
				const SubTexture2D* sub = nullptr;
				bool isAtlas = false;
				if (sprite.Texture.HasPath())
				{
					const std::string& path = StringPool::Get().PathOf(sprite.Texture.Path);
					if (path.length() >= 7 && path.compare(path.length() - 7, 7, ".watlas") == 0)
					{
						isAtlas = true;
						atlas = TextureAtlas::GetOrLoad(path);
						if (atlas)
						{
							if (!atlas->GetTexturePath().empty())
							{
								PathId atlasTexPath = StringPool::Get().InternPath(atlas->GetTexturePath());
								texture = TextureLibrary::Get().Get(atlasTexPath, true);
							}
							if (sprite.SubTextureName.IsValid())
								sub = atlas->FindSubTexture(sprite.SubTextureName);
							else if (atlas->GetSubTextureCount() > 0)
								sub = atlas->GetSubTexture(0);

							if (sub)
							{
								std::memcpy(resolvedCoords, sub->TexCoords, sizeof(resolvedCoords));
								texCoords = resolvedCoords;
							}
						}
					}
				}
				if (!isAtlas)
					texture = ResolveTextureAsset(sprite.Texture);

				// Support direct spritesheet UV grid slicing via SubTextureName = "__grid:cols:rows:frame"
				if (!texCoords && sprite.SubTextureName.IsValid())
				{
					const std::string& subName = StringPool::Get().NameOf(sprite.SubTextureName);
					if (subName.rfind("__grid:", 0) == 0)
					{
						int cols = 1, rows = 1, frame = 0;
						if (std::sscanf(subName.c_str() + 7, "%d:%d:%d", &cols, &rows, &frame) == 3 && cols > 0 && rows > 0)
						{
							const int total = cols * rows;
							const int clampedFrame = ((frame % total) + total) % total;
							const int col = clampedFrame % cols;
							const int row = clampedFrame / cols;
							const float u0 = static_cast<float>(col) / static_cast<float>(cols);
							const float u1 = static_cast<float>(col + 1) / static_cast<float>(cols);
							const float v0 = static_cast<float>(row) / static_cast<float>(rows);
							const float v1 = static_cast<float>(row + 1) / static_cast<float>(rows);
							resolvedCoords[0] = { u0, v1 };
							resolvedCoords[1] = { u1, v1 };
							resolvedCoords[2] = { u1, v0 };
							resolvedCoords[3] = { u0, v0 };
							texCoords = resolvedCoords;
						}
					}
				}

				// Handle FlipX and FlipY
				if (sprite.FlipX || sprite.FlipY)
				{
					if (!texCoords)
					{
						constexpr glm::vec2 defCoords[4] = {
							{ 0.0f, 1.0f }, // 0: Bottom-Left
							{ 1.0f, 1.0f }, // 1: Bottom-Right
							{ 1.0f, 0.0f }, // 2: Top-Right
							{ 0.0f, 0.0f }  // 3: Top-Left
						};
						std::memcpy(resolvedCoords, defCoords, sizeof(resolvedCoords));
						texCoords = resolvedCoords;
					}
					if (sprite.FlipX)
					{
						std::swap(resolvedCoords[0].x, resolvedCoords[1].x);
						std::swap(resolvedCoords[3].x, resolvedCoords[2].x);
					}
					if (sprite.FlipY)
					{
						std::swap(resolvedCoords[0].y, resolvedCoords[3].y);
						std::swap(resolvedCoords[1].y, resolvedCoords[2].y);
					}
				}

				// Handle Pivot offset in local quad coordinates
				glm::mat4 spriteMatrix = spriteMatrixOf(item.entity, transform);

				if (const auto* parallax = m_ActiveScene->m_Registry.try_get<ParallaxLayerComponent>(item.entity))
				{
					const glm::vec3 camPos = glm::vec3(cameraTransform[3]);
					const glm::vec3 pOffset(
						(camPos.x * (1.0f - parallax->ScrollFactor.x)) + parallax->Offset.x,
						(camPos.y * (1.0f - parallax->ScrollFactor.y)) + parallax->Offset.y,
						0.0f);
					spriteMatrix = glm::translate(glm::mat4(1.0f), pOffset) * spriteMatrix;
				}

				if (sprite.Pivot.x != 0.5f || sprite.Pivot.y != 0.5f)
				{
					spriteMatrix = glm::translate(spriteMatrix, glm::vec3(0.5f - sprite.Pivot.x, 0.5f - sprite.Pivot.y, 0.0f));
				}

				// 9-Slice sliced sprite rendering
				if (sprite.DrawMode == 1 && sub && (sub->Border.x > 0.0f || sub->Border.y > 0.0f || sub->Border.z > 0.0f || sub->Border.w > 0.0f) && atlas)
				{
					const float w = sub->PixelRect.z > 0.0f ? sub->PixelRect.z : 1.0f;
					const float h = sub->PixelRect.w > 0.0f ? sub->PixelRect.w : 1.0f;
					const float bL = sub->Border.x;
					const float bR = sub->Border.y;
					const float bT = sub->Border.z;
					const float bB = sub->Border.w;
					const float normL = std::min(bL / w, 0.49f);
					const float normR = std::min(bR / w, 0.49f);
					const float normT = std::min(bT / h, 0.49f);
					const float normB = std::min(bB / h, 0.49f);

					const float X[4] = { -0.5f, -0.5f + normL, 0.5f - normR, 0.5f };
					const float Y[4] = { -0.5f, -0.5f + normB, 0.5f - normT, 0.5f };

					const float rx = sub->PixelRect.x;
					const float ry = sub->PixelRect.y;
					const float aW = static_cast<float>(atlas->GetWidth());
					const float aH = static_cast<float>(atlas->GetHeight());
					float U[4] = { rx / aW, (rx + bL) / aW, (rx + w - bR) / aW, (rx + w) / aW };
					float V[4] = { (ry + h) / aH, (ry + h - bB) / aH, (ry + bT) / aH, ry / aH };

					if (sprite.FlipX) { std::swap(U[0], U[3]); std::swap(U[1], U[2]); }
					if (sprite.FlipY) { std::swap(V[0], V[3]); std::swap(V[1], V[2]); }

					for (int cx = 0; cx < 3; ++cx)
					{
						for (int cy = 0; cy < 3; ++cy)
						{
							const glm::vec3 cellCenter(0.5f * (X[cx] + X[cx + 1]), 0.5f * (Y[cy] + Y[cy + 1]), 0.0f);
							const glm::vec3 cellSize(X[cx + 1] - X[cx], Y[cy + 1] - Y[cy], 1.0f);
							const glm::mat4 cellMat = spriteMatrix * glm::translate(glm::mat4(1.0f), cellCenter) * glm::scale(glm::mat4(1.0f), cellSize);

							const glm::vec2 cellUV[4] = {
								{ U[cx], V[cy] },
								{ U[cx + 1], V[cy] },
								{ U[cx + 1], V[cy + 1] },
								{ U[cx], V[cy + 1] }
							};
							Rhi::Handle<Rhi::Texture> normalTexture = nullptr;
							if (sprite.NormalMap.IsValid())
							{
								const std::string& normName = StringPool::Get().NameOf(sprite.NormalMap);
								if (!normName.empty())
								{
									PathId normPath = StringPool::Get().InternPath(normName);
									normalTexture = TextureLibrary::Get().Get(normPath, false);
								}
							}
							Renderer2D::DrawQuadCore(cellMat, texture, sprite.Color, cellUV, 1.0f, static_cast<uint32_t>(item.entity),
								normalTexture, sprite.SortingLayer);
						}
					}
				}
				else
				{
					Rhi::Handle<Rhi::Texture> normalTexture = nullptr;
					if (sprite.NormalMap.IsValid())
					{
						const std::string& normName = StringPool::Get().NameOf(sprite.NormalMap);
						if (!normName.empty())
						{
							PathId normPath = StringPool::Get().InternPath(normName);
							normalTexture = TextureLibrary::Get().Get(normPath, false);
						}
					}
					Renderer2D::DrawQuadCore(spriteMatrix, texture, sprite.Color, texCoords,
						sprite.TilingFactor, static_cast<uint32_t>(item.entity), normalTexture, sprite.SortingLayer);
				}
		}
		}
		{
			auto tilemapView = m_ActiveScene->m_Registry.view<TransformComponent, TilemapComponent>();
			struct TilemapSortItem
			{
				entt::entity entity;
				int32_t sortingLayer;
				int32_t orderInLayer;
				float depthKey;
				uint32_t entityId;
			};
			std::vector<TilemapSortItem> tmItems;
			for (auto entity : tilemapView)
			{
				if (!m_ActiveScene->IsEntityInActiveDataLayers(entity))
					continue;
				const auto& [transform, tilemapComp] = tilemapView.get<TransformComponent, TilemapComponent>(entity);
				tmItems.push_back({
					entity,
					tilemapComp.SortingLayer,
					tilemapComp.OrderInLayer,
					-transform.Location.z,
					static_cast<uint32_t>(entity)
				});
			}

			std::stable_sort(tmItems.begin(), tmItems.end(), [](const TilemapSortItem& a, const TilemapSortItem& b)
			{
				if (a.sortingLayer != b.sortingLayer)
					return a.sortingLayer < b.sortingLayer;
				if (a.orderInLayer != b.orderInLayer)
					return a.orderInLayer < b.orderInLayer;
				if (std::abs(a.depthKey - b.depthKey) > 1e-4f)
					return a.depthKey < b.depthKey;
				return a.entityId < b.entityId;
			});

			for (const auto& tmItem : tmItems)
			{
				const auto& [transform, tilemapComp] = tilemapView.get<TransformComponent, TilemapComponent>(tmItem.entity);
				const glm::mat4 baseMatrix = spriteMatrixOf(tmItem.entity, transform);

				std::shared_ptr<Tilemap> tm = nullptr;
				if (tilemapComp.Tilemap.HasPath())
				{
					const std::string& path = StringPool::Get().PathOf(tilemapComp.Tilemap.Path);
					if (!path.empty())
						tm = Tilemap::GetOrLoad(path);
				}

				const uint32_t width = tm ? tm->GetWidth() : 16u;
				const uint32_t height = tm ? tm->GetHeight() : 16u;
				const float cellW = tilemapComp.CellSize.x > 0.0f ? tilemapComp.CellSize.x : (tm ? tm->GetCellSize().x : 1.0f);
				const float cellH = tilemapComp.CellSize.y > 0.0f ? tilemapComp.CellSize.y : (tm ? tm->GetCellSize().y : 1.0f);
				const float mapW = static_cast<float>(width) * cellW;
				const float mapH = static_cast<float>(height) * cellH;
				const float originX = -mapW * 0.5f;
				const float originY = -mapH * 0.5f;

				if (tm)
				{
					std::shared_ptr<TextureAtlas> atlas = nullptr;
					Rhi::Handle<Rhi::Texture> texture{};
					if (!tm->GetAtlasPath().empty())
					{
						atlas = TextureAtlas::GetOrLoad(tm->GetAtlasPath());
						if (atlas && !atlas->GetTexturePath().empty())
						{
							PathId atlasTexPid = StringPool::Get().InternPath(atlas->GetTexturePath());
							texture = TextureLibrary::Get().Get(atlasTexPid, true);
						}
						else
						{
							PathId directTexPid = StringPool::Get().InternPath(tm->GetAtlasPath());
							texture = TextureLibrary::Get().Get(directTexPid, true);
						}
					}

					for (uint32_t y = 0; y < height; ++y)
					{
						for (uint32_t x = 0; x < width; ++x)
						{
							const uint16_t tileId = tm->GetTile(x, y);
							if (tileId == 0)
								continue;

							const glm::vec2* texCoords = nullptr;
							const size_t subIndex = static_cast<size_t>(tileId - 1);
							if (atlas && subIndex < atlas->GetSubTextureCount())
							{
								if (const SubTexture2D* sub = atlas->GetSubTexture(subIndex))
									texCoords = sub->TexCoords;
							}

							const TilemapGridType activeGridType = tilemapComp.GridType != 0
								? static_cast<TilemapGridType>(tilemapComp.GridType)
								: (tm ? tm->GetGridType() : TilemapGridType::Orthogonal);
							const glm::vec2 localCenter = TilemapGridUtils::GridToLocal(
								static_cast<int>(x), static_cast<int>(y), activeGridType, { cellW, cellH }, width, height);
							const glm::vec3 cellOffset(localCenter.x, localCenter.y, 0.0f);
							glm::mat4 cellWorldMatrix;
							glm::vec4 tileColor = tilemapComp.TintColor;

							if (!texture)
							{
								const bool isSolid = tm->IsSolid(x, y);
								if (isSolid)
								{
									tileColor = glm::vec4(0.24f, 0.30f, 0.42f, 1.0f) * tilemapComp.TintColor;
									cellWorldMatrix = baseMatrix
										* glm::translate(glm::mat4(1.0f), cellOffset)
										* glm::scale(glm::mat4(1.0f), glm::vec3(cellW, cellH, 1.0f));
								}
								else
								{
									tileColor = ((x + y) % 2 == 0)
										? glm::vec4(0.11f, 0.14f, 0.20f, 1.0f)
										: glm::vec4(0.13f, 0.17f, 0.23f, 1.0f);
									tileColor *= tilemapComp.TintColor;
									cellWorldMatrix = baseMatrix
										* glm::translate(glm::mat4(1.0f), cellOffset)
										* glm::scale(glm::mat4(1.0f), glm::vec3(cellW * 0.95f, cellH * 0.95f, 1.0f));
								}
							}
							else
							{
								cellWorldMatrix = baseMatrix
									* glm::translate(glm::mat4(1.0f), cellOffset)
									* glm::scale(glm::mat4(1.0f), glm::vec3(cellW, cellH, 1.0f));
							}

							Renderer2D::DrawQuadCore(
								cellWorldMatrix,
								texture,
								tileColor,
								texCoords,
								1.0f,
								static_cast<uint32_t>(tmItem.entity),
								nullptr,
								tilemapComp.SortingLayer);
						}
					}
				}

				if (tilemapComp.ShowGrid)
				{
					const TilemapGridType activeGridType = tilemapComp.GridType != 0
						? static_cast<TilemapGridType>(tilemapComp.GridType)
						: (tm ? tm->GetGridType() : TilemapGridType::Orthogonal);

					if (activeGridType == TilemapGridType::Orthogonal)
					{
						const glm::mat4 borderTr = baseMatrix * glm::scale(glm::mat4(1.0f), glm::vec3(mapW, mapH, 1.0f));
						Renderer2D::DrawRectCore(borderTr, { 0.35f, 0.75f, 0.95f, 0.65f }, static_cast<uint32_t>(tmItem.entity));
						for (uint32_t gx = 1; gx < width; ++gx)
						{
							const float lx = originX + static_cast<float>(gx) * cellW;
							const glm::vec3 p0 = glm::vec3(baseMatrix * glm::vec4(lx, originY, 0.0f, 1.0f));
							const glm::vec3 p1 = glm::vec3(baseMatrix * glm::vec4(lx, originY + mapH, 0.0f, 1.0f));
							Renderer2D::DrawLineCore(p0, p1, { 0.35f, 0.75f, 0.95f, 0.28f }, static_cast<uint32_t>(tmItem.entity));
						}
						for (uint32_t gy = 1; gy < height; ++gy)
						{
							const float ly = originY + static_cast<float>(gy) * cellH;
							const glm::vec3 p0 = glm::vec3(baseMatrix * glm::vec4(originX, ly, 0.0f, 1.0f));
							const glm::vec3 p1 = glm::vec3(baseMatrix * glm::vec4(originX + mapW, ly, 0.0f, 1.0f));
							Renderer2D::DrawLineCore(p0, p1, { 0.35f, 0.75f, 0.95f, 0.28f }, static_cast<uint32_t>(tmItem.entity));
						}
					}
					else
					{
						for (uint32_t gy = 0; gy < height; ++gy)
						{
							for (uint32_t gx = 0; gx < width; ++gx)
							{
								const auto poly = TilemapGridUtils::GetCellPolygon(
									static_cast<int>(gx), static_cast<int>(gy), activeGridType, { cellW, cellH }, width, height);
								for (size_t k = 0; k < poly.size(); ++k)
								{
									const size_t next = (k + 1) % poly.size();
									const glm::vec3 p0 = glm::vec3(baseMatrix * glm::vec4(poly[k].x, poly[k].y, 0.0f, 1.0f));
									const glm::vec3 p1 = glm::vec3(baseMatrix * glm::vec4(poly[next].x, poly[next].y, 0.0f, 1.0f));
									Renderer2D::DrawLineCore(p0, p1, { 0.35f, 0.75f, 0.95f, 0.35f }, static_cast<uint32_t>(tmItem.entity));
								}
							}
						}
					}
				}
			}
		}
		{
			auto view = m_ActiveScene->m_Registry.view<TransformComponent, CircleRendererComponent>();
			std::vector<entt::entity> entities;
			for (auto entity : view)
				entities.push_back(entity);
			const size_t count = entities.size();
			if (count >= kParallelPrepThreshold && JobSystem::IsRunning() && JobSystem::ParallelAllowed())
			{
				std::vector<glm::mat4> transforms(count);
				std::vector<std::array<glm::vec3, 4>> positions(count);
				for (size_t i = 0; i < count; i++)
					transforms[i] = spriteMatrixOf(entities[i], view.get<TransformComponent>(entities[i]));
				JobSystem::ParallelFor(static_cast<uint32_t>(count), 32, [&](uint32_t i)
				{
					Renderer2D::ComputeCirclePositions(transforms[i], positions[i].data());
				});
				for (size_t i = 0; i < count; i++)
				{
					const auto& circle = view.get<CircleRendererComponent>(entities[i]);
					Renderer2D::DrawCirclePositions(positions[i].data(), circle.Color, circle.Thickness,
						circle.Fade, static_cast<uint32_t>(entities[i]));
				}
			}
			else
			{
				for (auto entity : entities)
				{
					auto& transform = view.get<TransformComponent>(entity);
					const auto& circle = view.get<CircleRendererComponent>(entity);
					Renderer2D::DrawCircleCore(spriteMatrixOf(entity, transform), circle.Color, circle.Thickness,
						circle.Fade, static_cast<uint32_t>(entity));
				}
			}
		}
	}

	void SceneRenderer::RenderDebug(const Camera& camera, const glm::mat4& cameraTransform)
	{
		auto view = m_ActiveScene->m_Registry.view<CircleCollider2DComponent>();
		for (auto entity : view)
		{
			auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			auto& circleCollider = view.get<CircleCollider2DComponent>(entity);
			if (!circleCollider.ShowCollider)
				continue;
			glm::mat4 colliderTransform = glm::translate(glm::mat4(1.0f), transform.Location)
				* glm::mat4_cast(transform.Rotation)
				* glm::translate(glm::mat4(1.0f), glm::vec3(circleCollider.Offset.x, circleCollider.Offset.y, 0.0f))
				* glm::scale(glm::mat4(1.0f), glm::vec3(transform.Scale.x * circleCollider.Radius * 2.0f,
					transform.Scale.y * circleCollider.Radius * 2.0f, 1.0f));
			Renderer2D::DrawCircleCore(colliderTransform, { 0.1f, 0.9f, 0.1f, 1.0f },
				0.025f, 0.005f, static_cast<uint32_t>(entity));
		}
		for (auto entity : m_ActiveScene->m_Registry.view<CapsuleCollider2DComponent>())
		{
			auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			auto& cap = m_ActiveScene->m_Registry.get<CapsuleCollider2DComponent>(entity);
			if (!cap.ShowCollider) continue;
			const float halfLen = cap.Length * 0.5f;
			const glm::mat4 baseTr = glm::translate(glm::mat4(1.0f), transform.Location)
				* glm::mat4_cast(transform.Rotation)
				* glm::translate(glm::mat4(1.0f), glm::vec3(cap.Offset.x, cap.Offset.y, 0.0f));

			if (cap.Direction == 0) // Vertical
			{
				glm::vec3 c1 = glm::vec3(baseTr * glm::vec4(0.0f, -halfLen * transform.Scale.y, 0.0f, 1.0f));
				glm::vec3 c2 = glm::vec3(baseTr * glm::vec4(0.0f, halfLen * transform.Scale.y, 0.0f, 1.0f));
				float rad = cap.Radius * transform.Scale.x;
				glm::mat4 c1Tr = glm::translate(glm::mat4(1.0f), c1) * glm::scale(glm::mat4(1.0f), glm::vec3(rad * 2.0f, rad * 2.0f, 1.0f));
				glm::mat4 c2Tr = glm::translate(glm::mat4(1.0f), c2) * glm::scale(glm::mat4(1.0f), glm::vec3(rad * 2.0f, rad * 2.0f, 1.0f));
				Renderer2D::DrawCircleCore(c1Tr, { 0.1f, 0.9f, 0.1f, 1.0f }, 0.025f, 0.005f, static_cast<uint32_t>(entity));
				Renderer2D::DrawCircleCore(c2Tr, { 0.1f, 0.9f, 0.1f, 1.0f }, 0.025f, 0.005f, static_cast<uint32_t>(entity));
				glm::vec3 left1 = glm::vec3(baseTr * glm::vec4(-rad, -halfLen * transform.Scale.y, 0.0f, 1.0f));
				glm::vec3 left2 = glm::vec3(baseTr * glm::vec4(-rad, halfLen * transform.Scale.y, 0.0f, 1.0f));
				glm::vec3 right1 = glm::vec3(baseTr * glm::vec4(rad, -halfLen * transform.Scale.y, 0.0f, 1.0f));
				glm::vec3 right2 = glm::vec3(baseTr * glm::vec4(rad, halfLen * transform.Scale.y, 0.0f, 1.0f));
				Renderer2D::DrawLineCore(left1, left2, { 0.1f, 0.9f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
				Renderer2D::DrawLineCore(right1, right2, { 0.1f, 0.9f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
			}
			else // Horizontal
			{
				glm::vec3 c1 = glm::vec3(baseTr * glm::vec4(-halfLen * transform.Scale.x, 0.0f, 0.0f, 1.0f));
				glm::vec3 c2 = glm::vec3(baseTr * glm::vec4(halfLen * transform.Scale.x, 0.0f, 0.0f, 1.0f));
				float rad = cap.Radius * transform.Scale.y;
				glm::mat4 c1Tr = glm::translate(glm::mat4(1.0f), c1) * glm::scale(glm::mat4(1.0f), glm::vec3(rad * 2.0f, rad * 2.0f, 1.0f));
				glm::mat4 c2Tr = glm::translate(glm::mat4(1.0f), c2) * glm::scale(glm::mat4(1.0f), glm::vec3(rad * 2.0f, rad * 2.0f, 1.0f));
				Renderer2D::DrawCircleCore(c1Tr, { 0.1f, 0.9f, 0.1f, 1.0f }, 0.025f, 0.005f, static_cast<uint32_t>(entity));
				Renderer2D::DrawCircleCore(c2Tr, { 0.1f, 0.9f, 0.1f, 1.0f }, 0.025f, 0.005f, static_cast<uint32_t>(entity));
				glm::vec3 top1 = glm::vec3(baseTr * glm::vec4(-halfLen * transform.Scale.x, rad, 0.0f, 1.0f));
				glm::vec3 top2 = glm::vec3(baseTr * glm::vec4(halfLen * transform.Scale.x, rad, 0.0f, 1.0f));
				glm::vec3 bot1 = glm::vec3(baseTr * glm::vec4(-halfLen * transform.Scale.x, -rad, 0.0f, 1.0f));
				glm::vec3 bot2 = glm::vec3(baseTr * glm::vec4(halfLen * transform.Scale.x, -rad, 0.0f, 1.0f));
				Renderer2D::DrawLineCore(top1, top2, { 0.1f, 0.9f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
				Renderer2D::DrawLineCore(bot1, bot2, { 0.1f, 0.9f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
			}
		}
		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, PolygonCollider2DComponent>())
		{
			const auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& poly = m_ActiveScene->m_Registry.get<PolygonCollider2DComponent>(entity);
			if (!poly.ShowCollider) continue;
			const auto pts = poly.GetPoints();
			if (pts.size() < 3) continue;

			const glm::mat4 baseTr = glm::translate(glm::mat4(1.0f), transform.Location)
				* glm::mat4_cast(transform.Rotation)
				* glm::translate(glm::mat4(1.0f), glm::vec3(poly.Offset.x, poly.Offset.y, 0.0f));

			for (size_t i = 0; i < pts.size(); ++i)
			{
				size_t next = (i + 1) % pts.size();
				glm::vec3 p1 = glm::vec3(baseTr * glm::vec4(pts[i].x * transform.Scale.x, pts[i].y * transform.Scale.y, 0.0f, 1.0f));
				glm::vec3 p2 = glm::vec3(baseTr * glm::vec4(pts[next].x * transform.Scale.x, pts[next].y * transform.Scale.y, 0.0f, 1.0f));
				Renderer2D::DrawLineCore(p1, p2, { 0.1f, 0.9f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
			}
		}
		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, ChainCollider2DComponent>())
		{
			const auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& chain = m_ActiveScene->m_Registry.get<ChainCollider2DComponent>(entity);
			if (!chain.ShowCollider) continue;
			const auto pts = chain.GetPoints();
			if (pts.size() < 2) continue;

			const glm::mat4 baseTr = glm::translate(glm::mat4(1.0f), transform.Location)
				* glm::mat4_cast(transform.Rotation)
				* glm::translate(glm::mat4(1.0f), glm::vec3(chain.Offset.x, chain.Offset.y, 0.0f));

			const size_t segmentCount = chain.Loop ? pts.size() : (pts.size() - 1);
			for (size_t i = 0; i < segmentCount; ++i)
			{
				size_t next = (i + 1) % pts.size();
				glm::vec3 p1 = glm::vec3(baseTr * glm::vec4(pts[i].x * transform.Scale.x, pts[i].y * transform.Scale.y, 0.0f, 1.0f));
				glm::vec3 p2 = glm::vec3(baseTr * glm::vec4(pts[next].x * transform.Scale.x, pts[next].y * transform.Scale.y, 0.0f, 1.0f));
				Renderer2D::DrawLineCore(p1, p2, { 0.2f, 0.9f, 0.8f, 1.0f }, static_cast<uint32_t>(entity));
			}
		}
		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, PlatformEffector2DComponent>())
		{
			const auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& effector = m_ActiveScene->m_Registry.get<PlatformEffector2DComponent>(entity);
			if (!effector.OneWay) continue;

			const float rotZ = transform.GetEulerAngles().z + glm::radians(effector.RotationalOffset);
			const glm::vec3 center = transform.Location;
			const glm::vec3 upDir = { -std::sin(rotZ), std::cos(rotZ), 0.0f };
			const glm::vec3 rightDir = { std::cos(rotZ), std::sin(rotZ), 0.0f };

			const glm::vec3 arrowTip = center + upDir * 0.7f;
			Renderer2D::DrawLineCore(center, arrowTip, { 1.0f, 0.65f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));

			const glm::vec3 wing1 = arrowTip - upDir * 0.18f + rightDir * 0.12f;
			const glm::vec3 wing2 = arrowTip - upDir * 0.18f - rightDir * 0.12f;
			Renderer2D::DrawLineCore(arrowTip, wing1, { 1.0f, 0.65f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
			Renderer2D::DrawLineCore(arrowTip, wing2, { 1.0f, 0.65f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
		}
		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, TilemapComponent>())
		{
			const auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& tilemapComp = m_ActiveScene->m_Registry.get<TilemapComponent>(entity);
			if (!tilemapComp.GenerateCollision || !tilemapComp.Tilemap.HasPath())
				continue;

			const std::string& tmPath = StringPool::Get().PathOf(tilemapComp.Tilemap.Path);
			if (tmPath.empty())
				continue;
			auto tm = Tilemap::GetOrLoad(tmPath);
			if (!tm)
				continue;

			const float cellW = (tilemapComp.CellSize.x > 0.0f ? tilemapComp.CellSize.x : tm->GetCellSize().x) * transform.Scale.x;
			const float cellH = (tilemapComp.CellSize.y > 0.0f ? tilemapComp.CellSize.y : tm->GetCellSize().y) * transform.Scale.y;
			const float mapW = static_cast<float>(tm->GetWidth()) * cellW;
			const float mapH = static_cast<float>(tm->GetHeight()) * cellH;
			const glm::mat4 baseTr = glm::translate(glm::mat4(1.0f), transform.Location)
				* glm::mat4_cast(transform.Rotation);

			if (tilemapComp.ColliderType == 1) // CompositeChain
			{
				const auto contours = tm->ComputeCompositeChainContours();
				for (const auto& contour : contours)
				{
					if (contour.size() < 2) continue;
					for (size_t i = 0; i < contour.size(); ++i)
					{
						const size_t next = (i + 1) % contour.size();
						const float p0x = -mapW * 0.5f + (contour[i].x / tm->GetCellSize().x) * cellW;
						const float p0y = +mapH * 0.5f - (contour[i].y / tm->GetCellSize().y) * cellH;
						const float p1x = -mapW * 0.5f + (contour[next].x / tm->GetCellSize().x) * cellW;
						const float p1y = +mapH * 0.5f - (contour[next].y / tm->GetCellSize().y) * cellH;
						const glm::vec3 v0 = glm::vec3(baseTr * glm::vec4(p0x, p0y, 0.0f, 1.0f));
						const glm::vec3 v1 = glm::vec3(baseTr * glm::vec4(p1x, p1y, 0.0f, 1.0f));
						Renderer2D::DrawLineCore(v0, v1, { 0.1f, 0.9f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
					}
				}
			}
			else if (tilemapComp.ColliderType == 0) // MergedBoxes
			{
				const auto rects = tm->ComputeMergedColliderRects();
				for (const auto& r : rects)
				{
					const float cx = -mapW * 0.5f + (r.X + r.Width * 0.5f) * cellW;
					const float cy = +mapH * 0.5f - (r.Y + r.Height * 0.5f) * cellH;
					const float rw = r.Width * cellW;
					const float rh = r.Height * cellH;
					const glm::mat4 rectTr = baseTr
						* glm::translate(glm::mat4(1.0f), glm::vec3(cx, cy, 0.0f))
						* glm::scale(glm::mat4(1.0f), glm::vec3(rw, rh, 1.0f));
					Renderer2D::DrawRectCore(rectTr, { 0.1f, 0.9f, 0.1f, 1.0f }, static_cast<uint32_t>(entity));
				}
			}
		}
		// Phase 9: PointLight2D, GlobalLight2D & ShadowCaster2D debug wireframes
		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, PointLight2DComponent>())
		{
			const auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& pl = m_ActiveScene->m_Registry.get<PointLight2DComponent>(entity);
			if (!pl.Enabled) continue;

			const glm::vec3 center = transform.Location;
			const glm::vec4 outerCol(pl.Color.r, pl.Color.g, pl.Color.b, 0.75f);
			const glm::vec4 innerCol(1.0f, 0.95f, 0.55f, 0.45f);
			constexpr int kSegs = 32;
			const float outerR = std::max(0.05f, pl.OuterRadius);
			const float innerR = std::clamp(pl.InnerRadius, 0.0f, outerR);

			if (pl.OuterAngle >= 359.9f)
			{
				for (int i = 0; i < kSegs; ++i)
				{
					const float a0 = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(kSegs);
					const float a1 = glm::two_pi<float>() * static_cast<float>(i + 1) / static_cast<float>(kSegs);
					const glm::vec3 d0(std::cos(a0), std::sin(a0), 0.0f);
					const glm::vec3 d1(std::cos(a1), std::sin(a1), 0.0f);
					Renderer2D::DrawLineCore(center + d0 * outerR, center + d1 * outerR, outerCol, static_cast<uint32_t>(entity));
					if (innerR > 0.05f)
						Renderer2D::DrawLineCore(center + d0 * innerR, center + d1 * innerR, innerCol, static_cast<uint32_t>(entity));
				}
			}
			else
			{
				const float rotZ = transform.GetEulerAngles().z + glm::half_pi<float>();
				const float halfOuter = glm::radians(glm::clamp(pl.OuterAngle, 1.0f, 360.0f) * 0.5f);
				const glm::vec3 rayL(std::cos(rotZ + halfOuter), std::sin(rotZ + halfOuter), 0.0f);
				const glm::vec3 rayR(std::cos(rotZ - halfOuter), std::sin(rotZ - halfOuter), 0.0f);
				Renderer2D::DrawLineCore(center, center + rayL * outerR, outerCol, static_cast<uint32_t>(entity));
				Renderer2D::DrawLineCore(center, center + rayR * outerR, outerCol, static_cast<uint32_t>(entity));
				for (int i = 0; i < 16; ++i)
				{
					const float t0 = static_cast<float>(i) / 16.0f;
					const float t1 = static_cast<float>(i + 1) / 16.0f;
					const float a0 = (rotZ - halfOuter) + (2.0f * halfOuter) * t0;
					const float a1 = (rotZ - halfOuter) + (2.0f * halfOuter) * t1;
					Renderer2D::DrawLineCore(
						center + glm::vec3(std::cos(a0), std::sin(a0), 0.0f) * outerR,
						center + glm::vec3(std::cos(a1), std::sin(a1), 0.0f) * outerR,
						outerCol, static_cast<uint32_t>(entity));
				}
			}
		}
		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, ShadowCaster2DComponent>())
		{
			const auto& transform = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& caster = m_ActiveScene->m_Registry.get<ShadowCaster2DComponent>(entity);
			if (!caster.ShowGizmo || !caster.CastShadows) continue;

			const auto poly = Lighting2D::ExtractWorldPolygon(transform, caster);
			const size_t n = poly.size();
			for (size_t i = 0; i < n; ++i)
			{
				const glm::vec2& p0 = poly[i];
				const glm::vec2& p1 = poly[(i + 1) % n];
				Renderer2D::DrawLineCore({ p0.x, p0.y, 0.0f }, { p1.x, p1.y, 0.0f },
					{ 0.78f, 0.35f, 0.95f, 0.95f }, static_cast<uint32_t>(entity));
			}

			for (auto lightEntity : m_ActiveScene->m_Registry.view<TransformComponent, PointLight2DComponent>())
			{
				const auto& lTr = m_ActiveScene->m_Registry.get<TransformComponent>(lightEntity);
				const auto& pl = m_ActiveScene->m_Registry.get<PointLight2DComponent>(lightEntity);
				if (!pl.Enabled || !pl.CastShadows) continue;

				std::vector<Lighting2D::ShadowQuad2D> shadowQuads;
				Lighting2D::ExtrudeShadowPolygon(
					{ lTr.Location.x, lTr.Location.y }, pl.OuterRadius, poly,
					std::min(caster.ExtrusionLength, 6.0f), caster.ShadowIntensity, shadowQuads);
				for (const auto& sq : shadowQuads)
				{
					Renderer2D::DrawLineCore({ sq.A.x, sq.A.y, 0.0f }, { sq.AExtruded.x, sq.AExtruded.y, 0.0f },
						{ 0.55f, 0.25f, 0.85f, 0.42f }, static_cast<uint32_t>(entity));
					Renderer2D::DrawLineCore({ sq.B.x, sq.B.y, 0.0f }, { sq.BExtruded.x, sq.BExtruded.y, 0.0f },
						{ 0.55f, 0.25f, 0.85f, 0.42f }, static_cast<uint32_t>(entity));
					Renderer2D::DrawLineCore({ sq.AExtruded.x, sq.AExtruded.y, 0.0f }, { sq.BExtruded.x, sq.BExtruded.y, 0.0f },
						{ 0.55f, 0.25f, 0.85f, 0.30f }, static_cast<uint32_t>(entity));
				}
			}
		}

		// Phase 10: 2D Physics Joints debug wireframes
		auto resolveWorldAnchor = [&](entt::entity ent, const glm::vec2& localAnchor) -> glm::vec3
		{
			if (!m_ActiveScene->m_Registry.valid(ent)) return { 0.0f, 0.0f, 0.0f };
			const auto* tr = m_ActiveScene->m_Registry.try_get<TransformComponent>(ent);
			if (!tr) return { 0.0f, 0.0f, 0.0f };
			const glm::mat4 m = glm::translate(glm::mat4(1.0f), tr->Location) * glm::mat4_cast(tr->Rotation);
			return glm::vec3(m * glm::vec4(localAnchor.x * tr->Scale.x, localAnchor.y * tr->Scale.y, 0.0f, 1.0f));
		};

		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, DistanceJoint2DComponent>())
		{
			const auto& joint = m_ActiveScene->m_Registry.get<DistanceJoint2DComponent>(entity);
			entt::entity other = joint.ConnectedEntity;
			if (!m_ActiveScene->m_Registry.valid(other)) continue;
			const glm::vec3 pA = resolveWorldAnchor(entity, joint.AnchorSelf);
			const glm::vec3 pB = resolveWorldAnchor(other, joint.AnchorOther);
			Renderer2D::DrawLineCore(pA, pB, { 0.25f, 0.85f, 0.95f, 0.90f }, static_cast<uint32_t>(entity));
			Renderer2D::DrawCircleCore(glm::translate(glm::mat4(1.0f), pA) * glm::scale(glm::mat4(1.0f), glm::vec3(0.12f)), { 0.25f, 0.95f, 0.95f, 1.0f }, 0.25f, 0.005f, static_cast<uint32_t>(entity));
			Renderer2D::DrawCircleCore(glm::translate(glm::mat4(1.0f), pB) * glm::scale(glm::mat4(1.0f), glm::vec3(0.12f)), { 0.25f, 0.95f, 0.95f, 1.0f }, 0.25f, 0.005f, static_cast<uint32_t>(entity));
		}

		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, RevoluteJoint2DComponent>())
		{
			const auto& joint = m_ActiveScene->m_Registry.get<RevoluteJoint2DComponent>(entity);
			const glm::vec3 pA = resolveWorldAnchor(entity, joint.AnchorSelf);
			Renderer2D::DrawCircleCore(glm::translate(glm::mat4(1.0f), pA) * glm::scale(glm::mat4(1.0f), glm::vec3(0.20f)), { 0.95f, 0.85f, 0.25f, 1.0f }, 0.25f, 0.005f, static_cast<uint32_t>(entity));
			entt::entity other = joint.ConnectedEntity;
			if (m_ActiveScene->m_Registry.valid(other))
			{
				const glm::vec3 pB = resolveWorldAnchor(other, joint.AnchorOther);
				Renderer2D::DrawLineCore(pA, pB, { 0.95f, 0.85f, 0.25f, 0.70f }, static_cast<uint32_t>(entity));
			}
		}

		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, PrismaticJoint2DComponent>())
		{
			const auto& joint = m_ActiveScene->m_Registry.get<PrismaticJoint2DComponent>(entity);
			const glm::vec3 pA = resolveWorldAnchor(entity, joint.AnchorSelf);
			const auto& tr = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const glm::vec2 localAxis = glm::length(joint.Axis) > 1e-5f ? glm::normalize(joint.Axis) : glm::vec2(1.0f, 0.0f);
			const float rotZ = tr.GetEulerAngles().z;
			const glm::vec2 worldAxis(
				localAxis.x * std::cos(rotZ) - localAxis.y * std::sin(rotZ),
				localAxis.x * std::sin(rotZ) + localAxis.y * std::cos(rotZ)
			);
			const float low = joint.EnableLimit ? joint.LowerTranslation : -2.0f;
			const float high = joint.EnableLimit ? joint.UpperTranslation : 2.0f;
			const glm::vec3 r0 = pA + glm::vec3(worldAxis * low, 0.0f);
			const glm::vec3 r1 = pA + glm::vec3(worldAxis * high, 0.0f);
			Renderer2D::DrawLineCore(r0, r1, { 0.95f, 0.45f, 0.25f, 0.90f }, static_cast<uint32_t>(entity));
		}

		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, WheelJoint2DComponent>())
		{
			const auto& joint = m_ActiveScene->m_Registry.get<WheelJoint2DComponent>(entity);
			const glm::vec3 pA = resolveWorldAnchor(entity, joint.AnchorSelf);
			entt::entity other = joint.ConnectedEntity;
			const glm::vec3 pB = m_ActiveScene->m_Registry.valid(other) ? resolveWorldAnchor(other, joint.AnchorOther) : pA;
			Renderer2D::DrawLineCore(pA, pB, { 0.85f, 0.35f, 0.85f, 0.90f }, static_cast<uint32_t>(entity));
			Renderer2D::DrawCircleCore(glm::translate(glm::mat4(1.0f), pB) * glm::scale(glm::mat4(1.0f), glm::vec3(0.35f)), { 0.85f, 0.35f, 0.85f, 0.90f }, 0.15f, 0.005f, static_cast<uint32_t>(entity));
		}

		// Phase 11: 2D Effectors debug wireframes
		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, AreaEffector2DComponent>())
		{
			const auto& tr = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& area = m_ActiveScene->m_Registry.get<AreaEffector2DComponent>(entity);
			if (!area.Enabled) continue;

			const glm::vec3 center = tr.Location;
			if (area.ForceMode == 0) // Directional wind arrow
			{
				glm::vec2 dir = area.ForceDirection;
				if (!area.UseGlobalCoordinates)
				{
					const float rz = tr.GetEulerAngles().z;
					dir = { dir.x * std::cos(rz) - dir.y * std::sin(rz), dir.x * std::sin(rz) + dir.y * std::cos(rz) };
				}
				if (glm::length(dir) > 1e-4f) dir = glm::normalize(dir);
				const glm::vec3 tip = center + glm::vec3(dir * 0.9f, 0.0f);
				Renderer2D::DrawLineCore(center, tip, { 0.25f, 0.95f, 0.45f, 0.95f }, static_cast<uint32_t>(entity));
				const glm::vec3 wing1 = tip - glm::vec3(dir * 0.22f, 0.0f) + glm::vec3(-dir.y * 0.12f, dir.x * 0.12f, 0.0f);
				const glm::vec3 wing2 = tip - glm::vec3(dir * 0.22f, 0.0f) - glm::vec3(-dir.y * 0.12f, dir.x * 0.12f, 0.0f);
				Renderer2D::DrawLineCore(tip, wing1, { 0.25f, 0.95f, 0.45f, 0.95f }, static_cast<uint32_t>(entity));
				Renderer2D::DrawLineCore(tip, wing2, { 0.25f, 0.95f, 0.45f, 0.95f }, static_cast<uint32_t>(entity));
			}
			else // Center ring for point attractor/repulsor
			{
				Renderer2D::DrawCircleCore(glm::translate(glm::mat4(1.0f), center) * glm::scale(glm::mat4(1.0f), glm::vec3(0.4f)),
					{ 0.25f, 0.95f, 0.55f, 0.85f }, 0.2f, 0.005f, static_cast<uint32_t>(entity));
			}
		}

		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, BuoyancyEffector2DComponent>())
		{
			const auto& tr = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& buoy = m_ActiveScene->m_Registry.get<BuoyancyEffector2DComponent>(entity);
			if (!buoy.Enabled) continue;

			const float waterY = tr.Location.y + buoy.SurfaceLevel;
			const float halfW = 0.5f * std::max(tr.Scale.x, 1.0f);
			const glm::vec3 p0(tr.Location.x - halfW, waterY, 0.0f);
			const glm::vec3 p1(tr.Location.x + halfW, waterY, 0.0f);
			Renderer2D::DrawLineCore(p0, p1, { 0.2f, 0.65f, 0.95f, 0.95f }, static_cast<uint32_t>(entity));
		}

		for (auto entity : m_ActiveScene->m_Registry.view<TransformComponent, SurfaceEffector2DComponent>())
		{
			const auto& tr = m_ActiveScene->m_Registry.get<TransformComponent>(entity);
			const auto& surf = m_ActiveScene->m_Registry.get<SurfaceEffector2DComponent>(entity);
			if (!surf.Enabled) continue;

			const float halfW = 0.5f * std::max(tr.Scale.x, 1.0f);
			const float sign = surf.Speed >= 0.0f ? 1.0f : -1.0f;
			const glm::vec3 center = tr.Location;
			Renderer2D::DrawLineCore(center - glm::vec3(halfW * 0.4f * sign, 0.0f, 0.0f),
				center + glm::vec3(halfW * 0.4f * sign, 0.0f, 0.0f), { 0.95f, 0.85f, 0.2f, 0.9f }, static_cast<uint32_t>(entity));
		}
	}

	void SceneRenderer::RenderParticles(const Camera& camera, const glm::mat4& cameraTransform)
	{
		WLD_TRACE_FUNCTION();
		if (!m_ActiveScene) return;

		auto& partSys = GetGlobalParticleSystem();

		const glm::vec3 camRight = glm::normalize(glm::vec3(cameraTransform[0]));
		const glm::vec3 camUp = glm::normalize(glm::vec3(cameraTransform[1]));
		const glm::vec3 camForward = -glm::normalize(glm::vec3(cameraTransform[2]));

		glm::mat4 billboardRot(1.0f);
		billboardRot[0] = glm::vec4(camRight, 0.0f);
		billboardRot[1] = glm::vec4(camUp, 0.0f);
		billboardRot[2] = glm::vec4(-camForward, 0.0f);

		for (auto entity : m_ActiveScene->m_Registry.view<VfxComponent>())
		{
			const auto& vfx = m_ActiveScene->m_Registry.get<VfxComponent>(entity);
			if (vfx.PlaybackState == VfxPlaybackState::Stopped) continue;
			if (!vfx.Effect.HasPath()) continue;

			const std::string path = StringPool::Get().PathOf(vfx.Effect.Path);
			const auto* asset = ParticleAssetRegistry::Get().GetAssetByPath(path);
			if (!asset) continue;

			uint32_t entId = static_cast<uint32_t>(entity);
			for (size_t i = 0; i < asset->Emitters.size(); ++i)
			{
				const auto& em = asset->Emitters[i];
				if (!em.Enabled) continue;
				uint32_t poolId = (entId << 8) | static_cast<uint32_t>(i);
				if (!partSys.HasPoolForEntity(poolId)) continue;
				auto& pool = partSys.GetPoolForEntity(poolId, em.MaxParticles);
				const auto& matSettings = pool.GetMaterialSettings();
				Rhi::Handle<Rhi::Texture> particleTex = matSettings.TextureHandle;
				if (!particleTex && !matSettings.TexturePath.empty())
				{
					const AssetRef texRef { StringPool::Get().InternPath(matSettings.TexturePath), AssetId() };
					particleTex = ResolveTextureAsset(texRef);
				}
				const bool useSubUV = (matSettings.SubUVTilesX * matSettings.SubUVTilesY) > 1u;
				const ParticleBlendMode blendMode = matSettings.BlendMode;
				const bool isAdditive = (blendMode == ParticleBlendMode::Additive);

				for (const auto& p : pool.GetParticles())
				{
					if (!p.Active) continue;
					glm::vec4 drawColor = p.Color * vfx.TintColor;
					if (blendMode == ParticleBlendMode::Opaque)
					{
						drawColor.a = 1.0f;
					}

					glm::mat4 quadTransform;
					if (em.FacingMode == ParticleRenderMode::HorizontalQuad)
					{
						glm::vec3 pos = p.Position;
						if (pos.y <= 0.001f) pos.y += 0.02f;
						quadTransform = glm::translate(glm::mat4(1.0f), pos)
							* glm::rotate(glm::mat4(1.0f), glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f))
							* glm::rotate(glm::mat4(1.0f), p.Rotation, glm::vec3(0.0f, 0.0f, 1.0f))
							* glm::scale(glm::mat4(1.0f), glm::vec3(p.Size.x, p.Size.y, 1.0f));
					}
					else if (em.FacingMode == ParticleRenderMode::StretchedVelocity)
					{
						glm::vec3 vel = p.Velocity;
						float speed = glm::length(vel);
						glm::vec3 velDir = (speed > 1e-4f) ? (vel / speed) : camForward;

						glm::vec3 camPos = glm::vec3(cameraTransform[3]);
						glm::vec3 toCam = camPos - p.Position;
						float toCamLen = glm::length(toCam);
						toCam = (toCamLen > 1e-4f) ? (toCam / toCamLen) : -camForward;

						glm::vec3 side = glm::cross(velDir, toCam);
						float sideLen = glm::length(side);
						if (sideLen > 1e-4f)
							side /= sideLen;
						else
							side = camRight;

						glm::vec3 facing = glm::cross(side, velDir);

						float stretchLen = std::max(p.Size.y, p.Size.x * 2.5f);
						if (speed > 0.5f)
							stretchLen = std::max(stretchLen, speed * 0.12f);

						quadTransform = glm::mat4(1.0f);
						quadTransform[0] = glm::vec4(side * p.Size.x, 0.0f);
						quadTransform[1] = glm::vec4(velDir * stretchLen, 0.0f);
						quadTransform[2] = glm::vec4(facing, 0.0f);
						quadTransform[3] = glm::vec4(p.Position, 1.0f);
						quadTransform = quadTransform * glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
					}
					else if (em.FacingMode == ParticleRenderMode::Quad2D)
					{
						quadTransform = glm::translate(glm::mat4(1.0f), p.Position)
							* glm::rotate(glm::mat4(1.0f), p.Rotation, glm::vec3(0.0f, 0.0f, 1.0f))
							* glm::scale(glm::mat4(1.0f), glm::vec3(p.Size.x, p.Size.y, 1.0f));
					}
					else
					{
						// Default: Billboard facing 3D camera
						quadTransform = glm::translate(glm::mat4(1.0f), p.Position)
							* billboardRot
							* glm::rotate(glm::mat4(1.0f), p.Rotation, glm::vec3(0.0f, 0.0f, 1.0f))
							* glm::scale(glm::mat4(1.0f), glm::vec3(p.Size.x, p.Size.y, 1.0f));
					}

					if (particleTex || useSubUV)
					{
						const glm::vec4 uvRect = World::ComputeSubUVRect(
							p.SubUVFrameIndex, matSettings.SubUVTilesX, matSettings.SubUVTilesY);
						const glm::vec2 uvCoords[4] = {
							{ uvRect.x, uvRect.y },
							{ uvRect.z, uvRect.y },
							{ uvRect.z, uvRect.w },
							{ uvRect.x, uvRect.w }
						};
						Renderer2D::DrawQuadCore(quadTransform, particleTex, drawColor, uvCoords, 1.0f, static_cast<int>(entId), nullptr, -60000, isAdditive);
					}
					else
					{
						Renderer2D::DrawQuadCore(quadTransform, nullptr, drawColor, nullptr, 1.0f, static_cast<int>(entId), nullptr, -60000, isAdditive);
					}
				}
			}
		}
	}


	void SceneRenderer::RenderPrecipitation(
		const Camera& camera,
		const glm::mat4& cameraTransform,
		const WeatherAtmosphereParams& weather,
		float sceneTime)
	{
		if (weather.PrecipitationIntensity <= 0.01f || weather.PrecipitationType == 0)
			return;

		WLD_TRACE_FUNCTION();
		const glm::vec3 camPos = glm::vec3(cameraTransform[3]);

		const float boxExtentXZ = 24.0f;
		const float boxExtentY = 16.0f;

		const int baseCount = (weather.PrecipitationType == 2) ? 400 : 700;
		const int count = std::clamp(static_cast<int>(baseCount * weather.PrecipitationIntensity), 10, 1500);

		auto hash = [](uint32_t x) -> float {
			x = ((x >> 16) ^ x) * 0x45d9f3b;
			x = ((x >> 16) ^ x) * 0x45d9f3b;
			x = (x >> 16) ^ x;
			return static_cast<float>(x & 0x00FFFFFF) / 16777216.0f;
		};

		if (weather.PrecipitationType == 1 || weather.PrecipitationType == 3) // Rain / Storm
		{
			const float fallSpeed = (weather.PrecipitationType == 3) ? 28.0f : 22.0f;
			const glm::vec3 windDrift = weather.WindVelocity * 0.45f;
			const glm::vec3 fallVelocity = glm::vec3(windDrift.x, -fallSpeed, windDrift.z);
			const glm::vec3 fallDir = glm::normalize(fallVelocity);
			const float streakLen = (weather.PrecipitationType == 3 ? 0.65f : 0.45f);

			const float alpha = std::clamp(weather.PrecipitationIntensity * 0.45f, 0.08f, 0.85f);
			const glm::vec4 rainColor(0.72f, 0.82f, 0.95f, alpha);

			for (int i = 0; i < count; ++i)
			{
				const float hx = hash(static_cast<uint32_t>(i * 3 + 1));
				const float hy = hash(static_cast<uint32_t>(i * 3 + 2));
				const float hz = hash(static_cast<uint32_t>(i * 3 + 3));

				const float t = sceneTime + hx * 50.0f;
				float rx = std::fmod(hx * boxExtentXZ + fallVelocity.x * t, boxExtentXZ);
			if (rx < 0.0f) rx += boxExtentXZ;
			rx -= boxExtentXZ * 0.5f;

				float ry = std::fmod(hy * boxExtentY + fallVelocity.y * t, boxExtentY);
			if (ry < 0.0f) ry += boxExtentY;
			ry -= boxExtentY * 0.5f;

				float rz = std::fmod(hz * boxExtentXZ + fallVelocity.z * t, boxExtentXZ);
			if (rz < 0.0f) rz += boxExtentXZ;
			rz -= boxExtentXZ * 0.5f;

				const glm::vec3 p0 = camPos + glm::vec3(rx, ry, rz);
				const glm::vec3 p1 = p0 - fallDir * (streakLen * (0.8f + 0.4f * hz));

				Renderer2D::DrawLineCore(p0, p1, rainColor);
			}
		}
		else if (weather.PrecipitationType == 2) // Snow
		{
			const float alpha = std::clamp(weather.PrecipitationIntensity * 0.80f, 0.15f, 0.95f);
			const glm::vec4 snowColor(0.95f, 0.97f, 1.0f, alpha);

			for (int i = 0; i < count; ++i)
			{
				const float hx = hash(static_cast<uint32_t>(i * 3 + 1));
				const float hy = hash(static_cast<uint32_t>(i * 3 + 2));
				const float hz = hash(static_cast<uint32_t>(i * 3 + 3));

				const float t = sceneTime * 1.5f + hx * 20.0f;
				const float flutterX = std::sin(t * 2.2f + hy * 6.28f) * 0.5f;
				const float flutterZ = std::cos(t * 1.8f + hz * 6.28f) * 0.5f;

				const glm::vec3 fallVelocity = glm::vec3(
					weather.WindVelocity.x * 0.15f + flutterX,
					-2.4f,
					weather.WindVelocity.z * 0.15f + flutterZ);

				float rx = std::fmod(hx * boxExtentXZ + fallVelocity.x * t, boxExtentXZ);
			if (rx < 0.0f) rx += boxExtentXZ;
			rx -= boxExtentXZ * 0.5f;

				float ry = std::fmod(hy * boxExtentY + fallVelocity.y * t, boxExtentY);
			if (ry < 0.0f) ry += boxExtentY;
			ry -= boxExtentY * 0.5f;

				float rz = std::fmod(hz * boxExtentXZ + fallVelocity.z * t, boxExtentXZ);
			if (rz < 0.0f) rz += boxExtentXZ;
			rz -= boxExtentXZ * 0.5f;

				const glm::vec3 flakePos = camPos + glm::vec3(rx, ry, rz);
				const float sz = 0.045f + 0.035f * hy;

				Renderer2D::DrawLineCore(flakePos - glm::vec3(sz, 0, 0), flakePos + glm::vec3(sz, 0, 0), snowColor);
				Renderer2D::DrawLineCore(flakePos - glm::vec3(0, sz, 0), flakePos + glm::vec3(0, sz, 0), snowColor);
				Renderer2D::DrawLineCore(flakePos - glm::vec3(0, 0, sz), flakePos + glm::vec3(0, 0, sz), snowColor);
			}
		}
	}

	void SceneRenderer::OnResize(uint32_t width, uint32_t height)
	{
		m_RequestedWidth = std::max(1u, width);
		m_RequestedHeight = std::max(1u, height);
		ApplyRenderScale();
	}

	void SceneRenderer::WarmupSceneResources()
	{
		if (!m_Device)
			return;
		EnsureProbeCaptureResources();
		m_LightingPostProcess.WarmupPipelines();
	}

	void SceneRenderer::WarmupMeshletCache(const Ref<Mesh>& srcMesh, const std::string& clusterCacheKey,
		uint32_t meshIndex, uint32_t maxV, uint32_t maxT)
	{
		if (!m_Device || !srcMesh || srcMesh->GetVertexCount() == 0u || srcMesh->GetDesc().Indices.size() < 3u)
			return;
		const uint32_t clampedV = std::clamp<uint32_t>(maxV, 8u, 64u);
		const uint32_t clampedT = std::clamp<uint32_t>(maxT, 4u, 126u);
		const std::string keyBase = !clusterCacheKey.empty() ? clusterCacheKey : srcMesh->GetDesc().DebugName;
		const std::string sourceSig = keyBase + "#" +
			std::to_string(reinterpret_cast<uintptr_t>(srcMesh.get())) + ":" +
			std::to_string(srcMesh->GetVertexCount()) + ":" +
			std::to_string(srcMesh->GetIndexCount()) + ":" +
			std::to_string(meshIndex);
		const std::string sharedKey = sourceSig + ":" + std::to_string(clampedV) + ":" + std::to_string(clampedT);
		if (const auto it = m_SharedClusteredMeshes.find(sharedKey);
			it != m_SharedClusteredMeshes.end() && it->second.ClusteredMesh && it->second.ClusterSsbo && !it->second.Clusters.empty())
		{
			return;
		}

		const MeshDesc& srcDesc = srcMesh->GetDesc();
		const uint32_t stride = srcDesc.Layout.GetStride(0);
		const uint32_t vCount = srcMesh->GetVertexCount();
		if (stride < sizeof(Asset::WModelVertex) || srcDesc.VertexData.size() < static_cast<size_t>(vCount) * stride)
			return;

		std::vector<glm::vec3> verts;
		verts.reserve(vCount);
		std::vector<Asset::WModelVertex> stdVerts(vCount);
		glm::vec3 bMin(std::numeric_limits<float>::max());
		glm::vec3 bMax(std::numeric_limits<float>::lowest());
		for (uint32_t vi = 0; vi < vCount; ++vi)
		{
			std::memcpy(&stdVerts[vi], srcDesc.VertexData.data() + static_cast<size_t>(vi) * stride, sizeof(Asset::WModelVertex));
			verts.push_back(stdVerts[vi].Position);
			bMin = glm::min(bMin, stdVerts[vi].Position);
			bMax = glm::max(bMax, stdVerts[vi].Position);
		}
		if (bMin.x > bMax.x)
		{
			bMin = glm::vec3(0.0f);
			bMax = glm::vec3(0.0f);
		}

		std::vector<uint32_t> idxs;
		if (srcMesh->HasSubmeshes() && !srcMesh->GetMeshes().empty())
		{
			const uint32_t mIdx = (meshIndex > 0u && static_cast<size_t>(meshIndex) < srcMesh->GetMeshes().size())
				? meshIndex : 0u;
			const MeshRange& range = srcMesh->GetMeshes()[mIdx];
			for (uint32_t off = 0; off < range.SubmeshCount; ++off)
			{
				const uint32_t smIdx = range.FirstSubmesh + off;
				if (smIdx >= srcMesh->GetSubmeshes().size())
					break;
				const MeshSubmesh& sm = srcMesh->GetSubmeshes()[smIdx];
				for (uint32_t k = 0; k < sm.IndexCount && (sm.IndexOffset + k) < srcDesc.Indices.size(); ++k)
					idxs.push_back(srcDesc.Indices[sm.IndexOffset + k]);
			}
		}
		if (idxs.empty())
			idxs = srcDesc.Indices;
		if (verts.empty() || idxs.size() < 3u)
			return;

		SharedClusteredMeshEntry shared;
		std::vector<uint32_t> clusteredIdx;
		if (const auto cachedSet = MeshletBuilder::GetOrBuildCachedGpuMeshlets(keyBase, verts, idxs, clampedV, clampedT))
		{
			shared.Clusters = cachedSet->Clusters;
			clusteredIdx = cachedSet->ClusteredIndices;
		}
		else
		{
			MeshletBuilder::BuildGpuMeshlets(verts, idxs, shared.Clusters, clusteredIdx, clampedV, clampedT);
		}
		shared.VertexCount = vCount;
		shared.TriangleCount = static_cast<uint32_t>(idxs.size() / 3u);
		if (shared.Clusters.empty())
			return;

		Asset::WModelData clusteredData;
		clusteredData.VertexLayoutId = Asset::WModelIO::kVertexLayoutStandard;
		clusteredData.Vertices = std::move(stdVerts);
		clusteredData.Indices = std::move(clusteredIdx);
		clusteredData.Bounds.Min = bMin;
		clusteredData.Bounds.Max = bMax;
		if (srcMesh->HasVertexExt() && srcMesh->GetVertexExt().size() == vCount)
		{
			const auto& ext = srcMesh->GetVertexExt();
			clusteredData.Tangents.resize(vCount);
			clusteredData.Colors.resize(vCount);
			clusteredData.TexCoords1.resize(vCount);
			for (uint32_t vi = 0; vi < vCount; ++vi)
			{
				clusteredData.Tangents[vi] = ext[vi].Tangent;
				clusteredData.Colors[vi] = ext[vi].Color;
				clusteredData.TexCoords1[vi] = glm::vec2(ext[vi].TexCoord1AndPad.x, ext[vi].TexCoord1AndPad.y);
			}
		}
		std::string cmErr;
		shared.ClusteredMesh = Mesh::BuildFromWModel(
			std::move(clusteredData),
			srcDesc.DebugName + "_Meshlets",
			&cmErr);
		if (!shared.ClusteredMesh)
			return;

		Renderer3D::WarmupMeshBuffers(shared.ClusteredMesh);
		Rhi::BufferDesc ssboDesc;
		ssboDesc.Size = shared.Clusters.size() * sizeof(GpuMeshlet);
		ssboDesc.Usage = Rhi::BufferUsageStorage;
		ssboDesc.Memory = Rhi::MemoryHint::HostVisible;
		ssboDesc.DebugName = "Meshlet.Clusters";
		shared.ClusterSsbo = m_Device->CreateBuffer(ssboDesc);
		if (!shared.ClusterSsbo)
		{
			Renderer3D::PurgeMeshGpu(shared.ClusteredMesh.get());
			return;
		}
		shared.ClusterSsbo->SetData(shared.Clusters.data(), ssboDesc.Size);
		if (m_SharedClusteredMeshes.size() >= 64u)
		{
			for (auto& [k, old] : m_SharedClusteredMeshes)
			{
				if (old.ClusteredMesh)
					Renderer3D::PurgeMeshGpu(old.ClusteredMesh.get());
			}
			m_SharedClusteredMeshes.clear();
		}
		m_SharedClusteredMeshes.emplace(sharedKey, std::move(shared));
	}

	void SceneRenderer::CaptureFrame(const std::filesystem::path& path) const
	{
		Renderer::CaptureTexture(path, m_ColorTexture, m_Width, m_Height);
		if (const char* entityPath = std::getenv("WLD_CAPTURE_ENTITY"))
			Renderer::CaptureTexture(entityPath, m_EntityTexture, m_Width, m_Height);
	}

	bool SceneRenderer::ReadEntityIdBuffer(std::vector<int32_t>& outIds)
	{
		if (!m_Device || !m_EntityTexture || m_Width == 0 || m_Height == 0)
			return false;

		Rhi::BufferDesc readbackDesc;
		readbackDesc.Size = static_cast<uint64_t>(m_Width) * m_Height * 4;
		readbackDesc.Usage = Rhi::BufferUsageTransferDst;
		readbackDesc.Memory = Rhi::MemoryHint::HostVisible;
		readbackDesc.DebugName = "PickReadback";
		Rhi::Handle<Rhi::Buffer> readback = m_Device->CreateBuffer(readbackDesc);
		if (!readback)
		{
			WLD_CORE_ERROR("[pick] failed to create readback buffer");
			return false;
		}
		static Rhi::Handle<Rhi::CommandQueue> s_PickQueue;
		if (!s_PickQueue)
			s_PickQueue = m_Device->CreateQueue("Pick");
		if (!s_PickQueue)
			return false;
		m_Device->WaitIdle();

		s_PickQueue->ExecuteImmediate([&](Rhi::CommandBuffer& cmd)
		{
			Rhi::ResourceBarrier toCopy;
			toCopy.Texture = m_EntityTexture;
			toCopy.Before = Rhi::ResourceState::ColorAttachment;
			toCopy.After = Rhi::ResourceState::CopySrc;
			cmd.PipelineBarrier({ toCopy });
			cmd.CopyTextureToBuffer(m_EntityTexture, readback, 0);
			Rhi::ResourceBarrier back;
			back.Texture = m_EntityTexture;
			back.Before = Rhi::ResourceState::CopySrc;
			back.After = Rhi::ResourceState::ColorAttachment;
			cmd.PipelineBarrier({ back });
		});

		const int32_t* pixels = static_cast<const int32_t*>(readback->Map());
		if (!pixels)
		{
			WLD_CORE_ERROR("[pick] readback buffer is not mappable on this backend");
			return false;
		}
		outIds.resize(static_cast<size_t>(m_Width) * m_Height);
		for (uint32_t row = 0; row < m_Height; ++row)
		{
			const size_t sourceRow = m_Height - 1 - row;
			std::memcpy(outIds.data() + static_cast<size_t>(row) * m_Width,
				pixels + sourceRow * m_Width, static_cast<size_t>(m_Width) * sizeof(int32_t));
		}
		readback->Unmap();
		return true;
	}

	int32_t SceneRenderer::ReadEntityIdAt(int32_t x, int32_t y)
	{
		if (x < 0 || y < 0 || x >= static_cast<int32_t>(m_Width) || y >= static_cast<int32_t>(m_Height))
			return -1;
		std::vector<int32_t> ids;
		if (!ReadEntityIdBuffer(ids))
			return -1;
		const int32_t id = ids[static_cast<size_t>(y) * m_Width + static_cast<uint32_t>(x)];
		if (std::getenv("WLD_TRACE_UI"))
			WLD_CORE_INFO("[pick] readback {0}x{1} at({2},{3}) id={4}", m_Width, m_Height, x, y, id);
		return id;
	}

	void SceneRenderer::WarnOnce(const std::string& key, const std::string& message)
	{
		if (m_WarnedPaths.insert(key).second)
			WLD_CORE_WARN("{0}", message);
	}

	void SceneRenderer::RenderGroundGrid(const Camera& camera, const glm::mat4& cameraTransform)
	{
		if (!m_Options.ShowGrid)
			return;

		const glm::vec3 camPos = glm::vec3(cameraTransform[3]);
		const glm::vec3 camForward = -glm::normalize(glm::vec3(cameraTransform[2]));

		const bool isOrtho = (std::abs(camera.GetProjectionMatrix()[3][3] - 1.0f) < 1e-4f);
		const float orthoHeight = isOrtho
			? (2.0f / std::max(1e-5f, std::abs(camera.GetProjectionMatrix()[1][1])))
			: 0.0f;

		if (isOrtho && (std::abs(camForward.z) > 0.85f || std::abs(camForward.x) > 0.85f))
		{
			const bool isXY = std::abs(camForward.z) > 0.85f;
			const float aspect = (m_Height > 0) ? (static_cast<float>(m_Width) / static_cast<float>(m_Height)) : 1.0f;
			const float viewSpanH = std::clamp(orthoHeight * std::max(1.0f, aspect) * 0.75f, 5.0f, 1500.0f);
			const float viewSpanV = std::clamp(orthoHeight * 0.75f, 5.0f, 1500.0f);
			const float worldPerPixel = orthoHeight / std::max(1.0f, static_cast<float>(m_Height));
			const float targetStep = worldPerPixel * 75.0f;
			const float exponent = std::floor(std::log10(std::max(1e-4f, targetStep)));
			const float baseStep = std::pow(10.0f, exponent);
			const float fracStep = targetStep / baseStep;
			const float cellSize = (fracStep >= 5.0f) ? (baseStep * 5.0f) : ((fracStep >= 2.0f) ? (baseStep * 2.0f) : baseStep);
			const float majorSize = cellSize * 5.0f;

			const float centerH = isXY ? camPos.x : camPos.z;
			const float centerV = camPos.y;
			const float startH = std::floor((centerH - viewSpanH - cellSize) / cellSize) * cellSize;
			const float endH = std::ceil((centerH + viewSpanH + cellSize) / cellSize) * cellSize;
			const float startV = std::floor((centerV - viewSpanV - cellSize) / cellSize) * cellSize;
			const float endV = std::ceil((centerV + viewSpanV + cellSize) / cellSize) * cellSize;

			const auto pt = [isXY](float h, float v) -> glm::vec3 {
				return isXY ? glm::vec3(h, v, 0.0f) : glm::vec3(0.0f, v, h);
			};

			const glm::vec4 minorCol { 0.45f, 0.55f, 0.65f, 0.22f };
			const glm::vec4 majorCol { 0.48f, 0.58f, 0.68f, 0.40f };
			const float eps = cellSize * 0.25f;
			for (float h = startH; h <= endH + eps; h += cellSize)
			{
				if (std::abs(h) < eps) continue;
				const bool isMajor = std::fmod(std::abs(h) + eps * 0.1f, majorSize) < eps;
				Renderer2D::DrawLineCore(pt(h, startV), pt(h, endV), isMajor ? majorCol : minorCol);
			}
			for (float v = startV; v <= endV + eps; v += cellSize)
			{
				if (std::abs(v) < eps) continue;
				const bool isMajor = std::fmod(std::abs(v) + eps * 0.1f, majorSize) < eps;
				Renderer2D::DrawLineCore(pt(startH, v), pt(endH, v), isMajor ? majorCol : minorCol);
			}

			const glm::vec4 hAxisCol = isXY ? glm::vec4(0.78f, 0.32f, 0.32f, 0.70f) : glm::vec4(0.32f, 0.52f, 0.85f, 0.70f);
			Renderer2D::DrawLineCore(pt(startH, 0.0f), pt(endH, 0.0f), hAxisCol);
			Renderer2D::DrawLineCore(pt(0.0f, startV), pt(0.0f, endV), { 0.32f, 0.78f, 0.38f, 0.70f });
			return;
		}

		const float camHeight = std::abs(camPos.y);
		const float groundDist = std::max(camHeight, std::sqrt(camPos.x * camPos.x + camPos.z * camPos.z));
		const float dynamicRadius = std::clamp(800.0f + groundDist * 5.0f, 1000.0f, 4000.0f);

		const glm::vec2 horizForward = glm::length(glm::vec2(camForward.x, camForward.z)) > 1e-4f
			? glm::normalize(glm::vec2(camForward.x, camForward.z))
			: glm::vec2(0.0f, -1.0f);
		const float forwardBias = dynamicRadius * 0.40f;
		const glm::vec2 gridCenter = glm::vec2(camPos.x, camPos.z) + horizForward * forwardBias;

		const float camDistToGround = std::max(camHeight, groundDist);
		const float minorLodWeight = std::clamp(1.0f - (camDistToGround - 15.0f) / 35.0f, 0.0f, 1.0f);

		const float majorLodWeight = (camDistToGround > 600.0f)
			? std::clamp(1.0f - (camDistToGround - 600.0f) / 400.0f, 0.0f, 1.0f)
			: 1.0f;

		bool hasTerrain = false;
		glm::vec2 terrainMin(0.0f), terrainMax(0.0f);
		if (m_ActiveScene)
		{
			for (auto [handle, trans, comp] : m_ActiveScene->m_Registry.view<TransformComponent, TerrainComponent>().each())
			{
				if (m_ActiveScene->IsEntityInActiveDataLayers(handle))
				{
					hasTerrain = true;
					const auto data = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
					const float w = data ? data->GetWorldWidth() : 512.0f;
					const float h = data ? data->GetWorldHeight() : 512.0f;
					terrainMin = glm::vec2(trans.Location.x, trans.Location.z);
					terrainMax = terrainMin + glm::vec2(w, h);
					break;
				}
			}
		}

		constexpr float gridY = -0.05f;
		const auto drawGridLineX = [&](float x, float z0, float z1, const glm::vec4& col) {
			if (hasTerrain && x >= terrainMin.x && x <= terrainMax.x)
			{
				if (z0 < terrainMin.y)
					Renderer2D::DrawLineCore(glm::vec3(x, gridY, z0), glm::vec3(x, gridY, std::min(z1, terrainMin.y)), col);
				if (z1 > terrainMax.y)
					Renderer2D::DrawLineCore(glm::vec3(x, gridY, std::max(z0, terrainMax.y)), glm::vec3(x, gridY, z1), col);
			}
			else
			{
				Renderer2D::DrawLineCore(glm::vec3(x, gridY, z0), glm::vec3(x, gridY, z1), col);
			}
		};

		const auto drawGridLineZ = [&](float z, float x0, float x1, const glm::vec4& col) {
			if (hasTerrain && z >= terrainMin.y && z <= terrainMax.y)
			{
				if (x0 < terrainMin.x)
					Renderer2D::DrawLineCore(glm::vec3(x0, gridY, z), glm::vec3(std::min(x1, terrainMin.x), gridY, z), col);
				if (x1 > terrainMax.x)
					Renderer2D::DrawLineCore(glm::vec3(std::max(x0, terrainMax.x), gridY, z), glm::vec3(x1, gridY, z), col);
			}
			else
			{
				Renderer2D::DrawLineCore(glm::vec3(x0, gridY, z), glm::vec3(x1, gridY, z), col);
			}
		};

		const float macroStep = (dynamicRadius > 1200.0f) ? 100.0f : 50.0f;
		constexpr float kMajorStep = 10.0f;
		constexpr float kMinorStep = 1.0f;

// ----------------------------------------------------------------------------
		{
			const float startX = std::floor((gridCenter.x - dynamicRadius) / macroStep) * macroStep;
			const float endX = std::ceil((gridCenter.x + dynamicRadius) / macroStep) * macroStep;
			const float startZ = std::floor((gridCenter.y - dynamicRadius) / macroStep) * macroStep;
			const float endZ = std::ceil((gridCenter.y + dynamicRadius) / macroStep) * macroStep;

			for (float x = startX; x <= endX + 0.01f; x += macroStep)
			{
				const float dist = std::abs(x - gridCenter.x);
				const float normDist = dist / dynamicRadius;
				const float alpha = std::clamp(1.0f - normDist * normDist, 0.0f, 1.0f) * 0.28f;
				if (alpha <= 0.01f) continue;
				const bool isZAxis = (std::abs(x) < 0.01f);
				const glm::vec4 color = isZAxis
					? glm::vec4(0.38f, 0.48f, 0.70f, 0.65f)
					: glm::vec4(0.50f, 0.58f, 0.68f, alpha);
				drawGridLineX(x, startZ, endZ, color);
			}
			for (float z = startZ; z <= endZ + 0.01f; z += macroStep)
			{
				const float dist = std::abs(z - gridCenter.y);
				const float normDist = dist / dynamicRadius;
				const float alpha = std::clamp(1.0f - normDist * normDist, 0.0f, 1.0f) * 0.28f;
				if (alpha <= 0.01f) continue;
				const bool isXAxis = (std::abs(z) < 0.01f);
				const glm::vec4 color = isXAxis
					? glm::vec4(0.68f, 0.38f, 0.38f, 0.65f)
					: glm::vec4(0.50f, 0.58f, 0.68f, alpha);
				drawGridLineZ(z, startX, endX, color);
			}
		}

// ----------------------------------------------------------------------------
		if (majorLodWeight > 0.01f)
		{
			const float midRadius = std::min(dynamicRadius * 0.85f, 900.0f);
			const float startX = std::floor((gridCenter.x - midRadius) / kMajorStep) * kMajorStep;
			const float endX = std::ceil((gridCenter.x + midRadius) / kMajorStep) * kMajorStep;
			const float startZ = std::floor((gridCenter.y - midRadius) / kMajorStep) * kMajorStep;
			const float endZ = std::ceil((gridCenter.y + midRadius) / kMajorStep) * kMajorStep;

			for (float x = startX; x <= endX + 0.01f; x += kMajorStep)
			{
				if (std::fmod(std::abs(x), macroStep) < 0.01f) continue;
				const float dist = std::abs(x - gridCenter.x);
				const float normDist = dist / midRadius;
				const float alpha = std::clamp(1.0f - normDist * normDist, 0.0f, 1.0f) * 0.26f * majorLodWeight;
				if (alpha <= 0.01f) continue;
				const bool isZAxis = (std::abs(x) < 0.01f);
				const glm::vec4 color = isZAxis
					? glm::vec4(0.38f, 0.48f, 0.70f, 0.60f)
					: glm::vec4(0.50f, 0.58f, 0.68f, alpha);
				drawGridLineX(x, startZ, endZ, color);
			}
			for (float z = startZ; z <= endZ + 0.01f; z += kMajorStep)
			{
				if (std::fmod(std::abs(z), macroStep) < 0.01f) continue;
				const float dist = std::abs(z - gridCenter.y);
				const float normDist = dist / midRadius;
				const float alpha = std::clamp(1.0f - normDist * normDist, 0.0f, 1.0f) * 0.26f * majorLodWeight;
				if (alpha <= 0.01f) continue;
				const bool isXAxis = (std::abs(z) < 0.01f);
				const glm::vec4 color = isXAxis
					? glm::vec4(0.68f, 0.38f, 0.38f, 0.60f)
					: glm::vec4(0.50f, 0.58f, 0.68f, alpha);
				drawGridLineZ(z, startX, endX, color);
			}
		}

// ----------------------------------------------------------------------------
		if (minorLodWeight > 0.01f)
		{
			constexpr float kMinorRadius = 60.0f;
			const float startX = std::floor((camPos.x - kMinorRadius) / kMinorStep) * kMinorStep;
			const float endX = std::ceil((camPos.x + kMinorRadius) / kMinorStep) * kMinorStep;
			const float startZ = std::floor((camPos.z - kMinorRadius) / kMinorStep) * kMinorStep;
			const float endZ = std::ceil((camPos.z + kMinorRadius) / kMinorStep) * kMinorStep;

			for (float x = startX; x <= endX + 0.01f; x += kMinorStep)
			{
				if (std::fmod(std::abs(x), kMajorStep) < 0.01f) continue;
				const float dist = std::abs(x - camPos.x);
				const float normDist = dist / kMinorRadius;
				const float alpha = std::clamp(1.0f - normDist * normDist, 0.0f, 1.0f) * 0.18f * minorLodWeight;
				if (alpha <= 0.01f) continue;
				drawGridLineX(x, startZ, endZ, glm::vec4(0.42f, 0.50f, 0.60f, alpha));
			}
			for (float z = startZ; z <= endZ + 0.01f; z += kMinorStep)
			{
				if (std::fmod(std::abs(z), kMajorStep) < 0.01f) continue;
				const float dist = std::abs(z - camPos.z);
				const float normDist = dist / kMinorRadius;
				const float alpha = std::clamp(1.0f - normDist * normDist, 0.0f, 1.0f) * 0.18f * minorLodWeight;
				if (alpha <= 0.01f) continue;
				drawGridLineZ(z, startX, endZ, glm::vec4(0.42f, 0.50f, 0.60f, alpha));
			}
		}
	}



	void SceneRenderer::RenderTerrain(const Camera& camera, const glm::mat4& cameraTransform)
	{
		if (!m_ActiveScene)
			return;

		const uint32_t slot = FrameSlot();
		TerrainRenderer::SetContext(m_CommandBuffers[slot], m_GlobalDescriptorSets[slot]);

		if constexpr (Detail::IsCompleteType<TerrainComponent>::value)
		{
			auto terrainView = m_ActiveScene->m_Registry.view<TransformComponent, TerrainComponent>();
			for (auto entity : terrainView)
			{
				if (!m_ActiveScene->IsEntityInActiveDataLayers(entity))
					continue;

				const auto& [transform, comp] = terrainView.get<TransformComponent, TerrainComponent>(entity);
				auto data = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
				if (data)
				{
					TerrainRenderSettings settings;
					settings.Transform = transform.GetLocalMatrix();
					settings.ChunkResolution = comp.ChunkResolution;
					settings.LodDistanceRatio = comp.LodDistanceRatio;
					settings.CastShadow = (comp.CastShadow != 0);
					settings.ReceiveShadow = (comp.ReceiveShadow != 0);
					settings.HoleCutoutEnabled = (comp.HoleCutoutEnabled != 0);
					settings.EntityId = static_cast<int32_t>(entity);

					TerrainRenderer::RenderTerrain(*data, settings, camera, cameraTransform);
				}
			}
		}
	}


	void SceneRenderer::RenderFoliage(const Camera& camera, const glm::mat4& cameraTransform)
	{
		if (!m_ActiveScene)
			return;

		const uint32_t slot = FrameSlot();
		FoliageRenderer::SetContext(m_CommandBuffers[slot], m_GlobalDescriptorSets[slot]);

		// Collect active local wind sources from scene entities
		FoliageRenderer::ClearLocalWinds();
		auto windView = m_ActiveScene->m_Registry.view<TransformComponent, LocalWindComponent>();
		for (auto entity : windView)
		{
			const auto& [xform, wind] = windView.get<TransformComponent, LocalWindComponent>(entity);
			glm::mat4 modelMat = xform.GetLocalMatrix();
			if (const auto* world = m_ActiveScene->m_Registry.try_get<WorldTransformComponent>(entity))
				modelMat = world->Matrix;
			const glm::vec3 worldPos = glm::vec3(modelMat[3]);
			const glm::vec3 worldDir = glm::normalize(glm::mat3(modelMat) * wind.Direction);
			FoliageRenderer::AddLocalWind(worldPos, wind.Radius, wind.Strength, wind.Speed, wind.Decay, wind.Type, worldDir);
		}

		auto interactView = m_ActiveScene->m_Registry.view<TransformComponent, FoliageInteractionComponent>();
		FoliageInteractionSystem::BeginFrame(0.016f);
		for (auto entity : interactView)
		{
			const auto& [xform, interact] = interactView.get<TransformComponent, FoliageInteractionComponent>(entity);
			glm::mat4 modelMat = xform.GetLocalMatrix();
			if (const auto* world = m_ActiveScene->m_Registry.try_get<WorldTransformComponent>(entity))
				modelMat = world->Matrix;
			const glm::vec3 worldPos = glm::vec3(modelMat[3]);
			const float scaleXZ = std::max(glm::length(glm::vec3(modelMat[0])), glm::length(glm::vec3(modelMat[2])));

			FoliageInteractorSource src;
			src.SourceId = static_cast<uint64_t>(static_cast<uint32_t>(entity));
			src.Position = worldPos;
			src.PushRadius = interact.PushRadius * std::max(1.0f, scaleXZ);
			src.PushStrength = interact.PushStrength;
			src.RecoverySpeed = interact.RecoverySpeed;
			src.LeaveTracks = (interact.LeaveTracks != 0);
			FoliageInteractionSystem::SubmitInteractor(src);
		}
		FoliageInteractionSystem::StepSimulation(0.016f);

		auto foliageView = m_ActiveScene->m_Registry.view<TransformComponent, FoliageComponent>();
		static float s_FoliageTime = 0.0f;
		s_FoliageTime += 0.016f;

		const glm::vec3 cameraPos = glm::vec3(cameraTransform[3]);
		const glm::mat4 viewProj = camera.GetProjectionMatrix() * glm::inverse(cameraTransform);

		for (auto entity : foliageView)
		{
			if (!m_ActiveScene->IsEntityInActiveDataLayers(entity))
				continue;

			const auto& [transform, comp] = foliageView.get<TransformComponent, FoliageComponent>(entity);
			auto data = FoliageRenderer::GetOrCreateFoliageData(comp.FoliageAsset);
			if (data)
			{
				FoliageRenderer::RenderFoliage(*data, comp, cameraPos, viewProj, s_FoliageTime);
			}
		}
	}



	void SceneRenderer::RenderDecals(const Camera&, const glm::mat4&)
	{
		WLD_TRACE_FUNCTION();
		if (!m_ActiveScene)
			return;

		auto decalView = m_ActiveScene->m_Registry.view<TransformComponent, DecalComponent>();
		for (auto entity : decalView)
		{
			if (!m_ActiveScene->IsEntityInActiveDataLayers(entity))
				continue;

			const auto& [transform, decal] = decalView.get<TransformComponent, DecalComponent>(entity);
			if (decal.FadeFactor <= 0.001f)
				continue;

			const glm::mat4 localMat = transform.GetLocalMatrix();
			const glm::mat4* worldMatPtr = ResolveSpriteRenderMatrix(*m_ActiveScene, entity, localMat);
			const glm::mat4 worldMat = worldMatPtr ? *worldMatPtr : localMat;

			const glm::mat4 decalModel = glm::scale(worldMat, glm::max(glm::vec3(0.01f), decal.Extents));
			const glm::mat4 invDecalModel = glm::inverse(decalModel);

			const glm::vec3 decalDir = glm::normalize(glm::vec3(decalModel * glm::vec4(0.0f, -1.0f, 0.0f, 0.0f)));

			Rhi::Handle<Rhi::Texture> texture;
			if (decal.DecalMaterial.HasPath())
			{
				const std::string& decalPath = StringPool::Get().PathOf(decal.DecalMaterial.Path);
				if (decalPath.length() >= 5 && decalPath.compare(decalPath.length() - 5, 5, ".wmat") == 0)
				{
					std::string matErr;
					if (Ref<Material> mat = ResolveMaterialAsset(decal.DecalMaterial, &matErr))
					{
						if (!mat->GetDesc().AlbedoTexture.empty())
						{
							const AssetRef albedoRef { StringPool::Get().InternPath(mat->GetDesc().AlbedoTexture), AssetId() };
							texture = ResolveTextureAsset(albedoRef);
						}
					}
				}
				else
				{
					texture = ResolveTextureAsset(decal.DecalMaterial);
				}
			}
			if (!texture)
				texture = DecalRenderer::GetDefaultDecalTexture();
			if (!texture)
				continue;

			if (decal.AffectTerrain)
			{
				glm::vec3 groundPoint(decalModel[3].x, 0.0f, decalModel[3].z);
				glm::vec3 groundNormal(0.0f, 1.0f, 0.0f);

				if constexpr (Detail::IsCompleteType<TerrainComponent>::value)
				{
				auto terrainView = m_ActiveScene->m_Registry.view<TransformComponent, TerrainComponent>();
				for (auto tEntity : terrainView)
				{
					const auto& [tXform, tComp] = terrainView.get<TransformComponent, TerrainComponent>(tEntity);
					auto tData = TerrainRenderer::GetOrCreateTerrainData(tComp.TerrainAsset, tComp.CellSize, tComp.HeightScale);
					if (tData)
					{
						groundPoint.y = tXform.Location.y;
					}
					break;
				}
				}

				glm::vec3 quadPositions[4];
				glm::vec2 quadUVs[4];
				float fade = 1.0f;

				if (DecalProjector::ProjectToPlane(
						decalModel, invDecalModel,
						groundPoint, groundNormal, decalDir,
						decal.NormalAngleCutoff,
						quadPositions, quadUVs, fade))
				{
					const float totalAlpha = std::clamp(fade * decal.FadeFactor, 0.0f, 1.0f);
					if (totalAlpha > 0.01f)
					{
						const glm::vec4 tintColor(1.0f, 1.0f, 1.0f, totalAlpha);
						Renderer2D::DrawQuadPositions(
							quadPositions, texture, tintColor, quadUVs, 1.0f,
							static_cast<int>(entity));
					}
				}
			}

			if (decal.AffectMeshes)
			{
				auto meshView = m_ActiveScene->m_Registry.view<TransformComponent, MeshRendererComponent>();
				for (auto mEntity : meshView)
				{
					if (mEntity == entity)
						continue;

					const auto& [mTransform, mMesh] = meshView.get<TransformComponent, MeshRendererComponent>(mEntity);
					const glm::vec3 meshPos = mTransform.Location;

					const glm::vec4 localMeshPos4 = invDecalModel * glm::vec4(meshPos, 1.0f);
					const glm::vec3 localMeshPos = glm::vec3(localMeshPos4);
					if (std::abs(localMeshPos.x) > 1.2f || std::abs(localMeshPos.y) > 1.2f || std::abs(localMeshPos.z) > 1.2f)
						continue;

					const glm::vec3 surfaceNormal = -decalDir;
					glm::vec3 quadPositions[4];
					glm::vec2 quadUVs[4];
					float fade = 1.0f;

					if (DecalProjector::ProjectToPlane(
							decalModel, invDecalModel,
							meshPos, surfaceNormal, decalDir,
							decal.NormalAngleCutoff,
							quadPositions, quadUVs, fade))
					{
						const float totalAlpha = std::clamp(fade * decal.FadeFactor, 0.0f, 1.0f);
						if (totalAlpha > 0.01f)
						{
							const glm::vec4 tintColor(1.0f, 1.0f, 1.0f, totalAlpha);
							Renderer2D::DrawQuadPositions(
								quadPositions, texture, tintColor, quadUVs, 1.0f,
								static_cast<int>(entity));
						}
					}
				}
			}
		}
	}


	Ref<Mesh> SceneRenderer::GetOrCreateWhiteboxMesh(const WhiteboxComponent& comp)
	{
		WhiteboxCacheKey key;
		key.Shape = static_cast<uint8_t>(comp.Shape);
		key.Subdivisions = comp.Subdivisions;
		key.Steps = comp.Steps;
		key.Dimensions[0] = comp.Dimensions.x;
		key.Dimensions[1] = comp.Dimensions.y;
		key.Dimensions[2] = comp.Dimensions.z;
		key.BevelSize = comp.BevelSize;

		auto it = m_WhiteboxMeshCache.find(key);
		if (it != m_WhiteboxMeshCache.end() && it->second)
			return it->second;

		WhiteboxMesh wbMesh;
		switch (static_cast<WhiteboxComponent::ShapeType>(comp.Shape))
		{
		case WhiteboxComponent::ShapeType::Box:
			WhiteboxBuilder::BuildBox(comp.Dimensions, comp.BevelSize, wbMesh);
			break;
		case WhiteboxComponent::ShapeType::Cylinder:
			WhiteboxBuilder::BuildCylinder(comp.Dimensions.x * 0.5f, comp.Dimensions.y, std::max(6u, static_cast<uint32_t>(comp.Subdivisions * 8)), wbMesh);
			break;
		case WhiteboxComponent::ShapeType::Sphere:
			WhiteboxBuilder::BuildSphere(comp.Dimensions.x * 0.5f, std::max(6u, static_cast<uint32_t>(comp.Subdivisions * 8)), std::max(4u, static_cast<uint32_t>(comp.Subdivisions * 4)), wbMesh);
			break;
		case WhiteboxComponent::ShapeType::Stairs:
			WhiteboxBuilder::BuildStairs(comp.Dimensions, comp.Steps, wbMesh);
			break;
		case WhiteboxComponent::ShapeType::Wedge:
			WhiteboxBuilder::BuildWedge(comp.Dimensions, wbMesh);
			break;
		case WhiteboxComponent::ShapeType::Arch:
			WhiteboxBuilder::BuildArch(comp.Dimensions, comp.Dimensions.x * 0.25f, wbMesh);
			break;
		}

		Ref<Mesh> mesh = CreateMeshFromWhitebox(wbMesh, "WhiteboxMesh");
		if (mesh)
			m_WhiteboxMeshCache[key] = mesh;
		return mesh;
	}

	Ref<Mesh> SceneRenderer::GetOrCreateSplineMesh(Scene& scene, entt::entity entity, const SplineComponent& comp)
	{
		std::vector<glm::vec3> knots;
		const auto& children = Hierarchy::ChildrenOf(scene.m_Registry, entity);
		for (const auto h : children)
		{
			if (scene.m_Registry.all_of<TransformComponent>(h))
				knots.push_back(scene.m_Registry.get<TransformComponent>(h).Location);
		}
		if (knots.size() < 2)
		{
			knots.push_back({ -15.0f, 0.05f, -6.0f });
			knots.push_back({  -5.0f, 0.25f,  4.0f });
			knots.push_back({   5.0f, 0.35f, -3.0f });
			knots.push_back({  15.0f, 0.10f,  6.0f });
		}

		Spline3D spline;
		spline.SetMode(comp.Mode == 1 ? SplineMode::Bezier : SplineMode::CatmullRom);
		spline.SetClosedLoop(comp.ClosedLoop == 1);
		for (const auto& pt : knots)
			spline.AddPoint(pt);

		WhiteboxMesh wbMesh;
		const float step = (comp.MeshSpacing > 0.05f) ? comp.MeshSpacing : 1.0f;
		const float width = (comp.RoadWidth > 0.1f) ? comp.RoadWidth : 3.0f;
		spline.GenerateRoadMesh(width, step, wbMesh.Vertices, wbMesh.Normals, wbMesh.UVs, wbMesh.Indices);
		return CreateMeshFromWhitebox(wbMesh, "SplineRoadMesh");
	}
	void SceneRenderer::EnsureSkyDomeResources()
	{
		if (m_SkyDomePipeline && m_SkyDescriptorSetLayout && m_SkyVertexBuffer && m_SkyIndexBuffer)
			return;

		if (!m_SkyVertexBuffer || !m_SkyIndexBuffer)
		{
			struct QuadVertex
			{
				glm::vec3 Position;
				glm::vec3 Normal;
				glm::vec2 TexCoord;
			};
			const QuadVertex vertices[4] = {
				{ { -1.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
				{ {  1.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
				{ {  1.0f,  1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
				{ { -1.0f,  1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } }
			};
			const uint32_t indices[6] = { 0, 1, 2, 2, 3, 0 };

			Rhi::BufferDesc vbDesc;
			vbDesc.Size = sizeof(vertices);
			vbDesc.Usage = Rhi::BufferUsageVertex;
			vbDesc.InitialData = vertices;
			vbDesc.DebugName = "SkyDome.VB";
			m_SkyVertexBuffer = m_Device->CreateBuffer(vbDesc);

			Rhi::BufferDesc ibDesc;
			ibDesc.Size = sizeof(indices);
			ibDesc.Usage = Rhi::BufferUsageIndex;
			ibDesc.InitialData = indices;
			ibDesc.DebugName = "SkyDome.IB";
			m_SkyIndexBuffer = m_Device->CreateBuffer(ibDesc);
		}

		if (!m_SkyDescriptorSetLayout)
		{
			Rhi::DescriptorSetLayoutDesc skyLayoutDesc;
			skyLayoutDesc.Bindings.push_back({ 5, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			skyLayoutDesc.Bindings.push_back({ 6, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			skyLayoutDesc.DebugName = "SceneRenderer.SkyDomeLayout";
			m_SkyDescriptorSetLayout = m_Device->CreateDescriptorSetLayout(skyLayoutDesc);

			Rhi::BufferDesc uboDesc;
			uboDesc.Size = sizeof(SkyDomeUniforms);
			uboDesc.Usage = Rhi::BufferUsageUniform;
			uboDesc.Memory = Rhi::MemoryHint::HostVisible;
			uboDesc.DebugName = "SceneRenderer.SkyUBO";

			for (uint32_t s = 0; s < kFramesInFlight; ++s)
			{
				m_SkyUniformBuffers[s] = m_Device->CreateBuffer(uboDesc);
				m_SkyDescriptorSets[s] = m_Device->CreateDescriptorSet(m_SkyDescriptorSetLayout);

				Rhi::DescriptorWrite write;
				write.Binding = 5;
				write.Type = Rhi::DescriptorType::UniformBuffer;
				write.Buffer = m_SkyUniformBuffers[s];
				if (!m_SkyLutSampler) { Rhi::SamplerDesc sd; sd.MinFilter = Rhi::Filter::Linear; sd.MagFilter = Rhi::Filter::Linear; sd.MipmapMode = Rhi::SamplerMipmapMode::Nearest; sd.AddressU = Rhi::SamplerAddressMode::ClampToEdge; sd.AddressV = Rhi::SamplerAddressMode::ClampToEdge; sd.AddressW = Rhi::SamplerAddressMode::ClampToEdge; sd.DebugName = "SceneRenderer.SkyLutSampler"; m_SkyLutSampler = m_Device->CreateSampler(sd); }
				Rhi::DescriptorWrite lutWrite; lutWrite.Binding = 6; lutWrite.Type = Rhi::DescriptorType::CombinedImageSampler; lutWrite.Texture = m_LightingPostProcess.GetSkyViewLutTexture(); lutWrite.Sampler = m_SkyLutSampler;
				m_SkyDescriptorSets[s]->Update({ write, lutWrite });
			}
		}

		if (!m_SkyDomePipeline)
		{
			const MeshVertexLayout meshLayout = Mesh::MakeStandardLayout();
			Rhi::PipelineDesc pipeDesc;
			pipeDesc.DebugName = "SceneRenderer.SkyDomePipeline";
			pipeDesc.RenderPass = m_HdrRenderPass;
			pipeDesc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout(), m_SkyDescriptorSetLayout };
			pipeDesc.VertexBindings = meshLayout.Bindings;
			pipeDesc.VertexAttributes = meshLayout.Attributes;
			pipeDesc.Topology = Rhi::PrimitiveTopology::TriangleList;
			pipeDesc.Cull = Rhi::CullMode::None;
			pipeDesc.DepthStencil.DepthTest = true;
			pipeDesc.DepthStencil.DepthWrite = false;
			pipeDesc.DepthStencil.DepthCompare = Rhi::CompareOp::LessOrEqual;
			pipeDesc.Samples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());

			Rhi::ShaderDesc shaderDesc;
			shaderDesc.DebugName = "SkyDome-Shader";
			shaderDesc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Vertex, "assets/shaders/SkyDome.slang", "VSMain", "vs_6_0"));
			shaderDesc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Fragment, "assets/shaders/SkyDome.slang", "PSMain", "ps_6_0"));
			pipeDesc.Shader = m_Device->CreateShader(shaderDesc);

			Rhi::BlendAttachmentState colorBlend;
			colorBlend.BlendEnable = false;
			Rhi::BlendAttachmentState idBlend;
			idBlend.BlendEnable = false;
			Rhi::BlendAttachmentState gbufferBlend;
			gbufferBlend.BlendEnable = false;
			pipeDesc.Blends = { colorBlend, idBlend, gbufferBlend, gbufferBlend };

			m_SkyDomePipeline = m_Device->CreatePipeline(pipeDesc);
		}
	}

	void SceneRenderer::RenderSkyDome(uint32_t slot, const glm::mat4& viewProjection, const glm::vec3& cameraPos, const WeatherAtmosphereParams& weather)
	{
		EnsureSkyDomeResources();
		if (!m_SkyDomePipeline || !m_SkyVertexBuffer || !m_SkyIndexBuffer)
			return;

		SkyDomeUniforms uniforms;
		uniforms.InvViewProjection = glm::inverse(viewProjection);
		uniforms.SkyZenithColor = weather.SkyZenithColor;
		uniforms.SkyHorizonColor = weather.SkyHorizonColor;
		uniforms.SkyGroundColor = weather.SkyGroundColor;
		uniforms.SunDirectionIntensity = glm::vec4(weather.SunDirection, weather.SunLightIntensity);
		uniforms.SunColorDisc = glm::vec4(weather.SunLightColor, weather.SunDiscSize);
		uniforms.MoonDirectionIntensity = glm::vec4(weather.MoonDirection, weather.MoonLightIntensity);
		uniforms.MoonColorDisc = glm::vec4(weather.MoonLightColor, weather.MoonDiscSize);
		uniforms.CloudParams = glm::vec4(weather.CloudCoverage, weather.CloudDensity, weather.CloudScale, weather.CloudSoftness);
		uniforms.CloudColor = weather.CloudColor;
		uniforms.WindDriftTime = glm::vec4(weather.CloudDriftOffset, m_WaterAccumulatedTime, weather.StarVisibility);
		uniforms.CameraPosition = glm::vec4(cameraPos, 2.0f);
		uniforms.PhysicalSkyParams = glm::vec4(m_LightingPostProcess.HasSkyViewLut() ? 0.82f : 0.0f, 1.0f, 0.0f, 0.0f);
		if (m_SkyLutSampler && m_SkyDescriptorSets[slot]) { Rhi::DescriptorWrite uw; uw.Binding = 5; uw.Type = Rhi::DescriptorType::UniformBuffer; uw.Buffer = m_SkyUniformBuffers[slot]; Rhi::DescriptorWrite lw; lw.Binding = 6; lw.Type = Rhi::DescriptorType::CombinedImageSampler; lw.Texture = m_LightingPostProcess.GetSkyViewLutTexture(); lw.Sampler = m_SkyLutSampler; m_SkyDescriptorSets[slot]->Update({ uw, lw }); }
		m_SkyUniformBuffers[slot]->SetData(&uniforms, sizeof(SkyDomeUniforms));

		m_CommandBuffers[slot]->BindPipeline(m_SkyDomePipeline);
		m_CommandBuffers[slot]->BindDescriptorSet(m_GlobalDescriptorSets[slot], 0);
		m_CommandBuffers[slot]->BindDescriptorSet(m_SkyDescriptorSets[slot], 1);
		m_CommandBuffers[slot]->BindVertexBuffer(0, m_SkyVertexBuffer);
		m_CommandBuffers[slot]->BindIndexBuffer(m_SkyIndexBuffer);
				m_CommandBuffers[slot]->DrawIndexed(6, 1, 0);
	}

	void SceneRenderer::RenderSkyDomeCustom(uint32_t slot, const glm::mat4& viewProjection, const glm::vec3& cameraPos,
		const WeatherAtmosphereParams& weather,
		const Rhi::Handle<Rhi::DescriptorSet>& globalSet,
		const Rhi::Handle<Rhi::Buffer>& skyUbo,
		const Rhi::Handle<Rhi::DescriptorSet>& skySet)
	{
		EnsureSkyDomeResources();
		if (!m_SkyDomePipeline || !m_SkyVertexBuffer || !m_SkyIndexBuffer || !globalSet || !skyUbo || !skySet)
			return;

		SkyDomeUniforms uniforms;
		uniforms.InvViewProjection = glm::inverse(viewProjection);
		uniforms.SkyZenithColor = weather.SkyZenithColor;
		uniforms.SkyHorizonColor = weather.SkyHorizonColor;
		uniforms.SkyGroundColor = weather.SkyGroundColor;
		uniforms.SunDirectionIntensity = glm::vec4(weather.SunDirection, weather.SunLightIntensity);
		uniforms.SunColorDisc = glm::vec4(weather.SunLightColor, weather.SunDiscSize);
		uniforms.MoonDirectionIntensity = glm::vec4(weather.MoonDirection, weather.MoonLightIntensity);
		uniforms.MoonColorDisc = glm::vec4(weather.MoonLightColor, weather.MoonDiscSize);
		uniforms.CloudParams = glm::vec4(weather.CloudCoverage, weather.CloudDensity, weather.CloudScale, weather.CloudSoftness);
		uniforms.CloudColor = weather.CloudColor;
		uniforms.WindDriftTime = glm::vec4(weather.CloudDriftOffset, m_WaterAccumulatedTime, weather.StarVisibility);
		uniforms.CameraPosition = glm::vec4(cameraPos, 2.0f);
		uniforms.PhysicalSkyParams = glm::vec4(m_LightingPostProcess.HasSkyViewLut() ? 0.82f : 0.0f, 1.0f, 0.0f, 0.0f);
		if (m_SkyLutSampler) { Rhi::DescriptorWrite uw; uw.Binding = 5; uw.Type = Rhi::DescriptorType::UniformBuffer; uw.Buffer = skyUbo; Rhi::DescriptorWrite lw; lw.Binding = 6; lw.Type = Rhi::DescriptorType::CombinedImageSampler; lw.Texture = m_LightingPostProcess.GetSkyViewLutTexture(); lw.Sampler = m_SkyLutSampler; skySet->Update({ uw, lw }); }
		skyUbo->SetData(&uniforms, sizeof(SkyDomeUniforms));

		m_CommandBuffers[slot]->BindPipeline(m_SkyDomePipeline);
		m_CommandBuffers[slot]->BindDescriptorSet(globalSet, 0);
		m_CommandBuffers[slot]->BindDescriptorSet(skySet, 1);
		m_CommandBuffers[slot]->BindVertexBuffer(0, m_SkyVertexBuffer);
		m_CommandBuffers[slot]->BindIndexBuffer(m_SkyIndexBuffer);
		m_CommandBuffers[slot]->DrawIndexed(6, 1, 0);
	}

	void SceneRenderer::EnsureProbeCaptureResources()
	{
		if (m_ProbeCaptureFbs[0] || !m_Device || !m_HdrRenderPass)
			return;

		EnsureSkyDomeResources();

		Rhi::TextureDesc faceDesc;
		faceDesc.Type = Rhi::TextureType::Texture2D;
		faceDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		faceDesc.Extent = { kProbeCaptureRes, kProbeCaptureRes, 1 };
		faceDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;

		Rhi::TextureDesc entDesc;
		entDesc.Type = Rhi::TextureType::Texture2D;
		entDesc.Format = Rhi::Format::R32_SINT;
		entDesc.Extent = { kProbeCaptureRes, kProbeCaptureRes, 1 };
		entDesc.Usage = Rhi::TextureUsageColorAttachment;
		entDesc.DebugName = "SceneRenderer.ProbeEntity";
		m_ProbeCaptureEntity = m_Device->CreateTexture(entDesc);

		Rhi::TextureDesc gbufDesc = faceDesc;
		gbufDesc.Usage = Rhi::TextureUsageColorAttachment;
		gbufDesc.DebugName = "SceneRenderer.ProbeGBuffer";
		m_ProbeCaptureGBuffer = m_Device->CreateTexture(gbufDesc);

		Rhi::TextureDesc albDesc;
		albDesc.Type = Rhi::TextureType::Texture2D;
		albDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
		albDesc.Extent = { kProbeCaptureRes, kProbeCaptureRes, 1 };
		albDesc.Usage = Rhi::TextureUsageColorAttachment;
		albDesc.DebugName = "SceneRenderer.ProbeAlbedo";
		m_ProbeCaptureAlbedo = m_Device->CreateTexture(albDesc);

		Rhi::TextureDesc depthDesc;
		depthDesc.Type = Rhi::TextureType::Texture2D;
		depthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depthDesc.Extent = { kProbeCaptureRes, kProbeCaptureRes, 1 };
		depthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
		depthDesc.DebugName = "SceneRenderer.ProbeDepth";
		m_ProbeCaptureDepth = m_Device->CreateTexture(depthDesc);

		for (uint32_t f = 0; f < 6; ++f)
		{
			faceDesc.DebugName = "SceneRenderer.ProbeFaceHdr" + std::to_string(f);
			m_ProbeFaceHdr[f] = m_Device->CreateTexture(faceDesc);

			Rhi::FramebufferDesc fbDesc;
			fbDesc.RenderPass = m_HdrRenderPass;
			fbDesc.Extent = { kProbeCaptureRes, kProbeCaptureRes };
			fbDesc.Attachments = { m_ProbeFaceHdr[f], m_ProbeCaptureEntity, m_ProbeCaptureGBuffer, m_ProbeCaptureAlbedo, m_ProbeCaptureDepth };
			fbDesc.DebugName = "SceneRenderer.ProbeCaptureFB" + std::to_string(f);
			m_ProbeCaptureFbs[f] = m_Device->CreateFramebuffer(fbDesc);
		}

		Rhi::BufferDesc camDesc;
		camDesc.Size = sizeof(glm::mat4);
		camDesc.Usage = Rhi::BufferUsageUniform;
		camDesc.Memory = Rhi::MemoryHint::HostVisible;
		camDesc.DebugName = "SceneRenderer.ProbeCameraUBO";

		Rhi::BufferDesc lightDesc;
		lightDesc.Size = sizeof(LightUniforms);
		lightDesc.Usage = Rhi::BufferUsageUniform;
		lightDesc.Memory = Rhi::MemoryHint::HostVisible;
		lightDesc.DebugName = "SceneRenderer.ProbeLightUBO";

		Rhi::BufferDesc skyUboDesc;
		skyUboDesc.Size = sizeof(SkyDomeUniforms);
		skyUboDesc.Usage = Rhi::BufferUsageUniform;
		skyUboDesc.Memory = Rhi::MemoryHint::HostVisible;
		skyUboDesc.DebugName = "SceneRenderer.ProbeSkyUBO";

		for (uint32_t s = 0; s < kFramesInFlight; ++s)
		{
			m_ProbeLightBuffers[s] = m_Device->CreateBuffer(lightDesc);
			for (uint32_t f = 0; f < 6; ++f)
			{
				m_ProbeCameraBuffers[s][f] = m_Device->CreateBuffer(camDesc);
				m_ProbeGlobalDescriptorSets[s][f] = m_Device->CreateDescriptorSet(Renderer::GetGlobalDescriptorSetLayout());
				std::vector<Rhi::DescriptorWrite> writes;
				Rhi::DescriptorWrite camWrite;
				camWrite.Binding = 0;
				camWrite.Type = Rhi::DescriptorType::UniformBuffer;
				camWrite.Buffer = m_ProbeCameraBuffers[s][f];
				writes.push_back(camWrite);
				for (const Rhi::DescriptorWrite& extra : Renderer3D::MakeGlobalLightingWrites(
					m_ProbeLightBuffers[s], m_DynamicLightBuffers[s], m_LocalShadowBuffers[s],
					m_GIProbeVolumesBuffers[s], m_GIProbeGridBuffers[s]))
				{
					writes.push_back(extra);
				}
				m_ProbeGlobalDescriptorSets[s][f]->Update(writes);

				if (m_SkyDescriptorSetLayout)
				{
					m_ProbeSkyUniformBuffers[s][f] = m_Device->CreateBuffer(skyUboDesc);
					m_ProbeSkyDescriptorSets[s][f] = m_Device->CreateDescriptorSet(m_SkyDescriptorSetLayout);
					Rhi::DescriptorWrite sw;
					sw.Binding = 5;
					sw.Type = Rhi::DescriptorType::UniformBuffer;
					sw.Buffer = m_ProbeSkyUniformBuffers[s][f];
					Rhi::DescriptorWrite lutWrite; lutWrite.Binding = 6; lutWrite.Type = Rhi::DescriptorType::CombinedImageSampler; lutWrite.Texture = m_LightingPostProcess.GetSkyViewLutTexture(); lutWrite.Sampler = m_SkyLutSampler;
					m_ProbeSkyDescriptorSets[s][f]->Update({ sw, lutWrite });
				}
			}
		}
	}

	void SceneRenderer::DestroyProbeCaptureResources()
	{
		for (uint32_t f = 0; f < 6; ++f)
		{
			m_ProbeCaptureFbs[f] = nullptr;
			m_ProbeFaceHdr[f] = nullptr;
		}
		m_ProbeCaptureEntity = nullptr;
		m_ProbeCaptureGBuffer = nullptr;
		m_ProbeCaptureAlbedo = nullptr;
		m_ProbeCaptureDepth = nullptr;
		for (uint32_t s = 0; s < kFramesInFlight; ++s)
		{
			m_ProbeLightBuffers[s] = nullptr;
			for (uint32_t f = 0; f < 6; ++f)
			{
				m_ProbeCameraBuffers[s][f] = nullptr;
				m_ProbeGlobalDescriptorSets[s][f] = nullptr;
				m_ProbeSkyUniformBuffers[s][f] = nullptr;
				m_ProbeSkyDescriptorSets[s][f] = nullptr;
			}
		}
		m_ProbeFacesReady = false;
		m_LastProbeCaptureHash = 0;
		m_LastProbeScene = nullptr;
	}


	void SceneRenderer::RenderNavMesh(const Camera& camera, const glm::mat4& cameraTransform)
	{
		if (!m_Options.ShowNavMesh || !m_ActiveScene)
			return;

		const std::shared_ptr<NavMesh>& navMesh = m_ActiveScene->GetNavMesh();
		if (!navMesh || navMesh->GetPolygonCount() == 0)
			return;

		const uint32_t polyCount = static_cast<uint32_t>(navMesh->GetPolygonCount());

		if (m_Options.ShowNavPolygons)
		{
			for (uint32_t p = 0; p < polyCount; ++p)
			{
				const auto& poly = navMesh->GetPolygon(p);
				if (poly.Blocked && !m_Options.ShowNavObstacles)
					continue;
				const size_t vertCount = poly.VertexIndices.size();
				if (vertCount < 3)
					continue;

				const bool isCovered = (poly.Clearance > 0.0f && poly.Clearance <= 2.6f);
				glm::vec4 polyColor = poly.Blocked
					? glm::vec4(0.95f, 0.25f, 0.25f, 0.95f)
					: (isCovered
						? glm::vec4(0.20f, 0.75f, 1.00f, 0.95f)
						: glm::vec4(0.18f, 0.90f, 0.48f, 0.85f));

				glm::vec4 fillColor = poly.Blocked
					? glm::vec4(0.95f, 0.20f, 0.20f, 0.35f)
					: (isCovered
						? glm::vec4(0.15f, 0.55f, 0.90f, 0.32f)
						: glm::vec4(0.12f, 0.82f, 0.42f, 0.26f));

				if (m_Options.ShowNavAreaCosts && !poly.Blocked)
				{
					if (poly.AreaType == 1)      { polyColor = { 0.35f, 0.95f, 0.35f, 0.90f }; fillColor = { 0.30f, 0.95f, 0.30f, 0.35f }; }
					else if (poly.AreaType == 2) { polyColor = { 0.65f, 0.35f, 0.95f, 0.90f }; fillColor = { 0.65f, 0.35f, 0.95f, 0.35f }; }
					else if (poly.AreaType == 3) { polyColor = { 0.95f, 0.40f, 0.15f, 0.90f }; fillColor = { 0.95f, 0.40f, 0.15f, 0.40f }; }
					else if (poly.AreaType == 5) { polyColor = { 0.15f, 0.85f, 0.95f, 0.90f }; fillColor = { 0.15f, 0.85f, 0.95f, 0.40f }; }
				}

				constexpr float kHeightOffset = 0.06f;
				std::vector<glm::vec3> verts(vertCount);
				for (size_t i = 0; i < vertCount; ++i)
				{
					verts[i] = navMesh->GetVertex(poly.VertexIndices[i]) + glm::vec3(0.0f, kHeightOffset, 0.0f);
				}

				if (m_Options.FillNavPolygons)
				{
					if (vertCount == 3)
					{
						const glm::vec3 quad[4] = { verts[0], verts[1], verts[2], verts[2] };
						Renderer2D::DrawNavMeshQuadPositions(quad, fillColor);
					}
					else if (vertCount == 4)
					{
						const glm::vec3 quad[4] = { verts[0], verts[1], verts[2], verts[3] };
						Renderer2D::DrawNavMeshQuadPositions(quad, fillColor);
					}
					else
					{
						for (size_t s = 1; s + 1 < vertCount; ++s)
						{
							const glm::vec3 quad[4] = { verts[0], verts[s], verts[s + 1], verts[s + 1] };
							Renderer2D::DrawNavMeshQuadPositions(quad, fillColor);
						}
					}
				}

				for (size_t i = 0; i < vertCount; ++i)
				{
					const int32_t nbr = (i < poly.Neighbors.size()) ? poly.Neighbors[i] : -1;
					const bool isBoundary = (nbr == -1 || (nbr >= 0 && static_cast<uint32_t>(nbr) < polyCount && navMesh->GetPolygon(static_cast<uint32_t>(nbr)).Blocked != poly.Blocked));

					if (isBoundary)
					{
						Renderer2D::DrawLineCore(verts[i], verts[(i + 1) % vertCount], polyColor);
					}
					else if (static_cast<int32_t>(p) < nbr)
					{
						const glm::vec4 innerColor(polyColor.r, polyColor.g, polyColor.b, 0.22f);
						Renderer2D::DrawLineCore(verts[i], verts[(i + 1) % vertCount], innerColor);
					}
				}
			}
		}

		if (m_Options.ShowNavObstacles)
		{
			const glm::vec4 obsColor(1.0f, 0.55f, 0.15f, 0.85f);
			for (auto [handle, obs] : m_ActiveScene->m_Registry.view<NavMeshObstacleComponent>().each())
			{
				glm::mat4 world(1.0f);
				if (const auto* wt = m_ActiveScene->m_Registry.try_get<WorldTransformComponent>(handle))
					world = wt->Matrix;
				else if (const auto* xform = m_ActiveScene->m_Registry.try_get<TransformComponent>(handle))
					world = xform->GetLocalMatrix();

				const glm::vec3 localCorners[8] = {
					glm::vec3(-obs.Extents.x, -obs.Extents.y, -obs.Extents.z),
					glm::vec3( obs.Extents.x, -obs.Extents.y, -obs.Extents.z),
					glm::vec3( obs.Extents.x, -obs.Extents.y,  obs.Extents.z),
					glm::vec3(-obs.Extents.x, -obs.Extents.y,  obs.Extents.z),
					glm::vec3(-obs.Extents.x,  obs.Extents.y, -obs.Extents.z),
					glm::vec3( obs.Extents.x,  obs.Extents.y, -obs.Extents.z),
					glm::vec3( obs.Extents.x,  obs.Extents.y,  obs.Extents.z),
					glm::vec3(-obs.Extents.x,  obs.Extents.y, -obs.Extents.z)
				};
				glm::vec3 worldCorners[8];
				for (int i = 0; i < 8; ++i)
					worldCorners[i] = glm::vec3(world * glm::vec4(localCorners[i], 1.0f));

				constexpr int edges[12][2] = {
					{0,1}, {1,2}, {2,3}, {3,0},
					{4,5}, {5,6}, {6,7}, {7,4},
					{0,4}, {1,5}, {2,6}, {3,7}
				};
				for (int e = 0; e < 12; ++e)
				{
					Renderer2D::DrawLineCore(worldCorners[edges[e][0]], worldCorners[edges[e][1]], obsColor);
				}
			}
		}

		if (m_Options.ShowNavPaths)
		{
			for (auto [handle, agent] : m_ActiveScene->m_Registry.view<NavMeshAgentComponent>().each())
			{
				glm::vec3 center(0.0f);
				if (const auto* xform = m_ActiveScene->m_Registry.try_get<TransformComponent>(handle))
					center = xform->Location;

				const float r = std::max(0.1f, agent.AgentRadius);
				const float h = std::max(0.2f, agent.GetEffectiveHeight());
				const glm::vec4 agentColor = agent.Crouching
					? glm::vec4(0.35f, 0.75f, 0.95f, 0.95f)
					: glm::vec4(0.15f, 0.90f, 0.85f, 0.95f);

				constexpr int kSegs = 16;
				constexpr float kTwoPi = 6.28318530718f;
				glm::vec3 prevBot = center + glm::vec3(r, 0.0f, 0.0f);
				glm::vec3 prevTop = center + glm::vec3(r, h, 0.0f);
				for (int i = 1; i <= kSegs; ++i)
				{
					const float a = kTwoPi * static_cast<float>(i) / static_cast<float>(kSegs);
					const glm::vec3 currBot = center + glm::vec3(std::cos(a) * r, 0.0f, std::sin(a) * r);
					const glm::vec3 currTop = center + glm::vec3(std::cos(a) * r, h, std::sin(a) * r);
					Renderer2D::DrawLineCore(prevBot, currBot, agentColor);
					Renderer2D::DrawLineCore(prevTop, currTop, agentColor);
					if (i % 4 == 0)
						Renderer2D::DrawLineCore(currBot, currTop, agentColor);
					prevBot = currBot;
					prevTop = currTop;
				}

				const glm::vec4 destColor(1.0f, 0.85f, 0.2f, 0.90f);
				Renderer2D::DrawLineCore(agent.Destination, agent.Destination + glm::vec3(0.0f, 1.2f, 0.0f), destColor);
				Renderer2D::DrawLineCore(agent.Destination + glm::vec3(0.0f, 1.2f, 0.0f), agent.Destination + glm::vec3(0.35f, 1.0f, 0.0f), destColor);
				Renderer2D::DrawLineCore(agent.Destination + glm::vec3(0.35f, 1.0f, 0.0f), agent.Destination + glm::vec3(0.0f, 0.8f, 0.0f), destColor);

				std::vector<glm::vec3> path;
				NavQueryFilter filter;
				filter.AgentHeight = agent.GetEffectiveHeight();
				filter.AgentRadius = agent.AgentRadius;
				filter.AreaMask = agent.AreaMask;
				if (navMesh->FindPath(center, agent.Destination, path, filter) && path.size() >= 2)
				{
					const glm::vec4 pathColor(1.0f, 0.85f, 0.2f, 0.90f);
					for (size_t i = 0; i < path.size() - 1; ++i)
					{
						Renderer2D::DrawLineCore(path[i] + glm::vec3(0.0f, 0.1f, 0.0f),
							path[i + 1] + glm::vec3(0.0f, 0.1f, 0.0f), pathColor);
					}
				}
			}
		}

		if (m_Options.ShowNavAreaCosts)
		{
			for (auto [handle, areaComp] : m_ActiveScene->m_Registry.view<NavMeshAreaModifierComponent>().each())
			{
				glm::mat4 world(1.0f);
				if (const auto* wt = m_ActiveScene->m_Registry.try_get<WorldTransformComponent>(handle))
					world = wt->Matrix;
				else if (const auto* xform = m_ActiveScene->m_Registry.try_get<TransformComponent>(handle))
					world = xform->GetLocalMatrix();

				glm::vec4 areaColor(0.35f, 0.95f, 0.35f, 0.70f);
				if (areaComp.AreaType == 2) areaColor = glm::vec4(0.70f, 0.35f, 0.95f, 0.70f);
				else if (areaComp.AreaType == 3) areaColor = glm::vec4(0.95f, 0.45f, 0.20f, 0.70f);
				else if (areaComp.AreaType == 5) areaColor = glm::vec4(0.20f, 0.85f, 0.95f, 0.70f);

				const glm::vec3 localCorners[8] = {
					glm::vec3(-areaComp.Extents.x, -areaComp.Extents.y, -areaComp.Extents.z),
					glm::vec3( areaComp.Extents.x, -areaComp.Extents.y, -areaComp.Extents.z),
					glm::vec3( areaComp.Extents.x, -areaComp.Extents.y,  areaComp.Extents.z),
					glm::vec3(-areaComp.Extents.x, -areaComp.Extents.y,  areaComp.Extents.z),
					glm::vec3(-areaComp.Extents.x,  areaComp.Extents.y, -areaComp.Extents.z),
					glm::vec3( areaComp.Extents.x,  areaComp.Extents.y, -areaComp.Extents.z),
					glm::vec3( areaComp.Extents.x,  areaComp.Extents.y,  areaComp.Extents.z),
					glm::vec3(-areaComp.Extents.x,  areaComp.Extents.y,  areaComp.Extents.z)
				};
				glm::vec3 worldCorners[8];
				for (int i = 0; i < 8; ++i)
					worldCorners[i] = glm::vec3(world * glm::vec4(localCorners[i], 1.0f));

				constexpr int edges[12][2] = {
					{0,1}, {1,2}, {2,3}, {3,0},
					{4,5}, {5,6}, {6,7}, {7,4},
					{0,4}, {1,5}, {2,6}, {3,7}
				};
				for (int e = 0; e < 12; ++e)
				{
					Renderer2D::DrawLineCore(worldCorners[edges[e][0]], worldCorners[edges[e][1]], areaColor);
				}
			}
		}

		if (m_Options.ShowNavOffMeshLinks)
		{
			const glm::vec4 linkColor(0.25f, 0.90f, 0.95f, 0.85f);
			for (auto [handle, linkComp] : m_ActiveScene->m_Registry.view<NavMeshOffMeshLinkComponent>().each())
			{
				glm::vec3 startPos(0.0f);
				if (const auto* xform = m_ActiveScene->m_Registry.try_get<TransformComponent>(handle))
					startPos = xform->Location;
				const glm::vec3 endPos = linkComp.TargetLocation;
				const float dist = glm::distance(startPos, endPos);
				const float arcH = std::clamp(dist * 0.20f, 0.6f, 2.2f);
				constexpr int kArcSegs = 24;
				glm::vec3 prevPt = startPos;
				for (int s = 1; s <= kArcSegs; ++s)
				{
					const float t = static_cast<float>(s) / static_cast<float>(kArcSegs);
					const glm::vec3 horiz = glm::mix(startPos, endPos, t);
					const float parabola = 4.0f * arcH * t * (1.0f - t);
					const glm::vec3 currPt = horiz + glm::vec3(0.0f, parabola, 0.0f);
					Renderer2D::DrawLineCore(prevPt, currPt, linkColor);
					prevPt = currPt;
				}
			}
		}
	}

}



