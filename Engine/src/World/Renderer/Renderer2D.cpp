#include "wldpch.h"
#include "World/Renderer/Renderer2D.h"

#include "World/Math/Math.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/Lighting2D.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace World
{
	Rhi::Handle<Rhi::CommandBuffer> Renderer2D::s_CurrentCommandBuffer = nullptr;

	namespace
	{
		constexpr uint32_t MaxQuads = 20000;
		constexpr uint32_t MaxCircles = 20000;
		constexpr uint32_t MaxLines = 10000;
		constexpr uint32_t MaxThickLines = 32768;
		constexpr uint32_t MaxTextureSlots = 32;

		struct QuadVertex
		{
			glm::vec3 Position;
			glm::vec4 Color;
			glm::vec2 TexCoord;
			float TexIndex = 0.0f;
			float TilingFactor = 1.0f;
			int EntityID = -1;
			float NormalTexIndex = 0.0f;
			float SortingLayer = 0.0f;
		};

		struct CircleVertex
		{
			glm::vec3 WorldPosition;
			glm::vec3 LocalPosition;
			glm::vec4 Color;
			float Thickness = 1.0f;
			float Fade = 0.005f;
			int EntityID = -1;
		};

		struct LineVertex
		{
			glm::vec3 Position;
			glm::vec4 Color;
			int EntityID = -1;
		};

		struct ThickLineVertex
		{
			glm::vec3 Pos0;
			glm::vec3 Pos1;
			glm::vec4 Color;
			glm::vec4 Params;
			glm::vec2 Viewport;
			int EntityID = -1;
		};

		Rhi::Handle<Rhi::RenderPass> s_RenderPass;

		Rhi::Handle<Rhi::Shader> CreateRendererShader(const char* hlsl, const char* debugName)
		{
			Rhi::ShaderDesc desc;
			desc.DebugName = debugName;
			desc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Vertex, hlsl, "VSMain", "vs_6_0"));
			desc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Fragment, hlsl, "PSMain", "ps_6_0"));
			return Renderer::GetDevice()->CreateShader(desc);
		}

		Rhi::Handle<Rhi::Shader> TryCreateRendererShader(const char* hlsl, const char* debugName,
			std::string* error)
		{
			Rhi::ShaderDesc desc;
			desc.DebugName = debugName;
			Rhi::ShaderStageSource vertexStage;
			Rhi::ShaderStageSource pixelStage;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, hlsl, "VSMain", "vs_6_0",
				vertexStage, error))
				return nullptr;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, hlsl, "PSMain", "ps_6_0",
				pixelStage, error))
				return nullptr;
			desc.Stages.push_back(std::move(vertexStage));
			desc.Stages.push_back(std::move(pixelStage));
			Rhi::Handle<Rhi::Shader> shader = Renderer::GetDevice()->CreateShader(desc);
			if (!shader && error)
				*error = std::string("CreateShader failed for ") + hlsl;
			return shader;
		}

		Rhi::PipelineDesc MakePipeline(const Rhi::Handle<Rhi::Shader>& shader,
			const std::vector<Rhi::VertexAttribute>& attributes, uint32_t stride,
			Rhi::PrimitiveTopology topology,
			const Rhi::Handle<Rhi::DescriptorSetLayout>& textureLayout,
			float lineWidth = 1.0f,
			bool additive = false,
			bool depthWrite = false)
		{
			Rhi::PipelineDesc desc;
			desc.Shader = shader;
			desc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout(), textureLayout };
			desc.RenderPass = s_RenderPass;
			desc.Topology = topology;
			desc.LineWidth = lineWidth;
			desc.Samples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
			desc.VertexBindings.push_back({ 0, stride, false });
			desc.VertexAttributes = attributes;
			desc.Cull = Rhi::CullMode::None;
			desc.DepthStencil.DepthTest = true;
			desc.DepthStencil.DepthWrite = depthWrite;
			if (additive)
			{
				desc.Blends.push_back({
					true,
					Rhi::BlendFactor::SrcAlpha, Rhi::BlendFactor::One, Rhi::BlendOp::Add,
					Rhi::BlendFactor::One, Rhi::BlendFactor::One, Rhi::BlendOp::Add,
					0xF });
			}
			else
			{
				desc.Blends.push_back({
					true,
					Rhi::BlendFactor::SrcAlpha, Rhi::BlendFactor::OneMinusSrcAlpha, Rhi::BlendOp::Add,
					Rhi::BlendFactor::SrcAlpha, Rhi::BlendFactor::OneMinusSrcAlpha, Rhi::BlendOp::Add,
					0xF });
			}
			desc.DebugName = shader->GetDesc().DebugName;
			return desc;
		}

		constexpr const char* kQuadShaderPath = "assets/shaders/Renderer2D_Quad.slang";
		constexpr const char* kCircleShaderPath = "assets/shaders/Renderer2D_Circle.slang";
		constexpr const char* kLineShaderPath = "assets/shaders/Renderer2D_Line.slang";
		constexpr const char* kThickLineShaderPath = "assets/shaders/Renderer2D_ThickLine.slang";

		Rhi::PipelineDesc MakeThickLinePipeline(const Rhi::Handle<Rhi::Shader>& shader,
			const std::vector<Rhi::VertexAttribute>& attributes, uint32_t stride,
			const Rhi::Handle<Rhi::DescriptorSetLayout>& textureLayout)
		{
			Rhi::PipelineDesc desc;
			desc.Shader = shader;
			desc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout(), textureLayout };
			desc.RenderPass = s_RenderPass;
			desc.Topology = Rhi::PrimitiveTopology::TriangleList;
			desc.Samples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
			desc.VertexBindings.push_back({ 0, stride, false });
			desc.VertexAttributes = attributes;
			desc.Cull = Rhi::CullMode::None;
			desc.DepthStencil.DepthTest = true;
			desc.DepthStencil.DepthWrite = false;
			desc.DepthStencil.DepthCompare = Rhi::CompareOp::LessOrEqual;
			desc.Blends.push_back({
				true,
				Rhi::BlendFactor::SrcAlpha, Rhi::BlendFactor::OneMinusSrcAlpha, Rhi::BlendOp::Add,
				Rhi::BlendFactor::SrcAlpha, Rhi::BlendFactor::OneMinusSrcAlpha, Rhi::BlendOp::Add,
				0xF });
			desc.Blends.push_back({
				false,
				Rhi::BlendFactor::One, Rhi::BlendFactor::Zero, Rhi::BlendOp::Add,
				Rhi::BlendFactor::One, Rhi::BlendFactor::Zero, Rhi::BlendOp::Add,
				0x0 });
			desc.DebugName = shader->GetDesc().DebugName;
			return desc;
		}

		struct BatchSpec
		{
			std::vector<Rhi::VertexAttribute> Attributes;
			Rhi::PrimitiveTopology Topology = Rhi::PrimitiveTopology::TriangleList;
			float LineWidth = 1.0f;
		};

		const BatchSpec& QuadBatchSpec()
		{
			static const BatchSpec spec {
				{
					{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, 0 },
					{ 1, 0, Rhi::Format::R32G32B32A32_SFLOAT, 12 },
					{ 2, 0, Rhi::Format::R32G32_SFLOAT, 28 },
					{ 3, 0, Rhi::Format::R32_SFLOAT, 36 },
					{ 4, 0, Rhi::Format::R32_SFLOAT, 40 },
					{ 5, 0, Rhi::Format::R32_SINT, 44 },
					{ 6, 0, Rhi::Format::R32_SFLOAT, 48 },
					{ 7, 0, Rhi::Format::R32_SFLOAT, 52 },
				}, Rhi::PrimitiveTopology::TriangleList, 1.0f };
			return spec;
		}

		const BatchSpec& CircleBatchSpec()
		{
			static const BatchSpec spec {
				{
					{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, 0 },
					{ 1, 0, Rhi::Format::R32G32B32_SFLOAT, 12 },
					{ 2, 0, Rhi::Format::R32G32B32A32_SFLOAT, 24 },
					{ 3, 0, Rhi::Format::R32_SFLOAT, 40 },
					{ 4, 0, Rhi::Format::R32_SFLOAT, 44 },
					{ 5, 0, Rhi::Format::R32_SINT, 48 },
				}, Rhi::PrimitiveTopology::TriangleList, 1.0f };
			return spec;
		}

		const BatchSpec& LineBatchSpec()
		{
			static const BatchSpec spec {
				{
					{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, 0 },
					{ 1, 0, Rhi::Format::R32G32B32A32_SFLOAT, 12 },
					{ 2, 0, Rhi::Format::R32_SINT, 28 },
				}, Rhi::PrimitiveTopology::LineList, 2.0f };
			return spec;
		}

		const BatchSpec& ThickLineBatchSpec()
		{
			static const BatchSpec spec {
				{
					{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(ThickLineVertex, Pos0)) },
					{ 1, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(ThickLineVertex, Pos1)) },
					{ 2, 0, Rhi::Format::R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(ThickLineVertex, Color)) },
					{ 3, 0, Rhi::Format::R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(ThickLineVertex, Params)) },
					{ 4, 0, Rhi::Format::R32G32_SFLOAT, static_cast<uint32_t>(offsetof(ThickLineVertex, Viewport)) },
					{ 5, 0, Rhi::Format::R32_SINT, static_cast<uint32_t>(offsetof(ThickLineVertex, EntityID)) },
				}, Rhi::PrimitiveTopology::TriangleList, 1.0f };
			return spec;
		}

		template <typename Vertex>
		struct Batch
		{
			Rhi::Handle<Rhi::Pipeline> Pipeline;
			Rhi::Handle<Rhi::Buffer> IndexBuffer;
			Vertex* Base = nullptr;
			Vertex* Ptr = nullptr;
			uint32_t IndexCount = 0;

			uint64_t VertexBytes() const
			{
				return Ptr == Base ? 0 : static_cast<uint64_t>(Ptr - Base) * sizeof(Vertex);
			}
		};

		// One snapshot per nonempty Flush, including NextBatch within the same view.
		// Vulkan descriptors do not retain the resources referenced by their writes.
		struct FlushUpload
		{
			Rhi::Handle<Rhi::Buffer> Vertices;
			Rhi::Handle<Rhi::Buffer> Lights;
			std::vector<Rhi::DescriptorWrite> Writes;
			Rhi::Handle<Rhi::DescriptorSet> Descriptors;
		};

		struct FrameUploads
		{
			uint64_t Serial = UINT64_MAX;
			size_t Used = 0;
			std::vector<FlushUpload> Batches;
		};

		struct Renderer2DData
		{
			Batch<QuadVertex> Quads;
			Batch<QuadVertex> QuadsAdditive;
			Batch<QuadVertex> NavMeshQuads;
			Batch<CircleVertex> Circles;
			Batch<LineVertex> Lines;
			Batch<ThickLineVertex> ThickLines;

			bool HasViewContext = false;
			glm::mat4 ViewProjection { 1.0f };
			glm::vec3 CameraPosition { 0.0f };
			bool IsOrthographic = false;
			glm::vec3 CameraForward { 0.0f, 0.0f, -1.0f };
			glm::vec2 ViewportSize { 1280.0f, 720.0f };

			Rhi::Handle<Rhi::Sampler> Sampler;
			Rhi::Handle<Rhi::DescriptorSetLayout> TextureLayout;
			std::array<Rhi::Handle<Rhi::Texture>, MaxTextureSlots> Textures;
			uint32_t TextureSlotIndex = 1;
			std::array<FrameUploads, Renderer::FramesInFlight> Uploads;
			Lighting2D::Light2DUniforms CurrentLight2D{};

			glm::vec4 VertexPositions[4] =
			{
				{ -0.5f, -0.5f, 0.0f, 1.0f },
				{ 0.5f, -0.5f, 0.0f, 1.0f },
				{ 0.5f, 0.5f, 0.0f, 1.0f },
				{ -0.5f, 0.5f, 0.0f, 1.0f }
			};

			Renderer2D::Statistics Stats;
		};

		Renderer2DData s_Data;

		void ResetBatchTextures()
		{
			while (s_Data.TextureSlotIndex > 1)
				s_Data.Textures[--s_Data.TextureSlotIndex].reset();
		}

		FrameUploads& CurrentFrameUploads()
		{
			auto& frame = s_Data.Uploads[Renderer::FrameSlot()];
			const uint64_t serial = Renderer::FrameNumber();
			if (frame.Serial != serial)
			{
				// BeginFrame has waited for this slot. Retire surplus batches from
				// a previous peak without reclaiming any draws from the current frame.
				frame.Batches.resize(frame.Used);
				frame.Used = 0;
				frame.Serial = serial;
			}
			return frame;
		}

		FlushUpload* AcquireUpload(FrameUploads& frame, uint64_t vertexBytes)
		{
			if (frame.Used == frame.Batches.size())
				frame.Batches.emplace_back();
			auto& upload = frame.Batches[frame.Used];
			const auto& device = Renderer::GetDevice();
			if (!upload.Vertices || upload.Vertices->GetDesc().Size < vertexBytes)
			{
				Rhi::BufferDesc desc;
				desc.Size = 4096;
				while (desc.Size < vertexBytes)
					desc.Size *= 2;
				desc.Usage = Rhi::BufferUsageVertex;
				desc.Memory = Rhi::MemoryHint::HostVisible;
				desc.DebugName = "Renderer2D.Vertices";
				upload.Vertices = device->CreateBuffer(desc);
			}
			if (!upload.Lights)
			{
				Rhi::BufferDesc desc;
				desc.Size = sizeof(Lighting2D::Light2DUniforms);
				desc.Usage = Rhi::BufferUsageUniform;
				desc.Memory = Rhi::MemoryHint::HostVisible;
				desc.DebugName = "Renderer2D.Light2DUBO";
				upload.Lights = device->CreateBuffer(desc);
			}
			if (!upload.Descriptors)
				upload.Descriptors = device->CreateDescriptorSet(s_Data.TextureLayout);
			if (!upload.Vertices || !upload.Lights || !upload.Descriptors)
			{
				WLD_CORE_ERROR("[Renderer2D] Failed to allocate batch resources for {0} vertex bytes", vertexBytes);
				return nullptr;
			}
			++frame.Used;
			return &upload;
		}

		template <typename Vertex, uint32_t MaxIndices>
		void CreateBatchPipeline(Batch<Vertex>& batch, const Rhi::Handle<Rhi::Shader>& shader,
			const BatchSpec& spec, const Rhi::Handle<Rhi::DescriptorSetLayout>& textureLayout, bool additive = false, bool depthWrite = false)
		{
			batch.Pipeline = Renderer::GetDevice()->CreatePipeline(
				MakePipeline(shader, spec.Attributes, sizeof(Vertex), spec.Topology, textureLayout, spec.LineWidth, additive, depthWrite));
		}

		template <typename Vertex, uint32_t MaxIndices>
		void CreateBatchBuffers(Batch<Vertex>& batch, const BatchSpec& spec, uint32_t maxVertices)
		{
			batch.Base = new Vertex[maxVertices];
			batch.Ptr = batch.Base;

			std::vector<uint32_t> indices(MaxIndices);
			uint32_t offset = 0;
			if (spec.Topology == Rhi::PrimitiveTopology::LineList)
			{
				for (uint32_t i = 0; i < MaxIndices; i += 2)
				{
					indices[i + 0] = offset + 0;
					indices[i + 1] = offset + 1;
					offset += 2;
				}
			}
			else
			{
				for (uint32_t i = 0; i < MaxIndices; i += 6)
				{
					indices[i + 0] = offset + 0;
					indices[i + 1] = offset + 1;
					indices[i + 2] = offset + 2;
					indices[i + 3] = offset + 2;
					indices[i + 4] = offset + 3;
					indices[i + 5] = offset + 0;
					offset += 4;
				}
			}
			Rhi::BufferDesc indexDesc;
			indexDesc.Size = MaxIndices * sizeof(uint32_t);
			indexDesc.Usage = Rhi::BufferUsageIndex;
			indexDesc.InitialData = indices.data();
			batch.IndexBuffer = Renderer::GetDevice()->CreateBuffer(indexDesc);
		}

		template <typename Vertex, uint32_t MaxIndices>
		void CreateBatch(Batch<Vertex>& batch, const Rhi::Handle<Rhi::Shader>& shader,
			const BatchSpec& spec, const Rhi::Handle<Rhi::DescriptorSetLayout>& textureLayout,
			uint32_t maxVertices, bool additive = false, bool depthWrite = false)
		{
			CreateBatchPipeline<Vertex, MaxIndices>(batch, shader, spec, textureLayout, additive, depthWrite);
			CreateBatchBuffers<Vertex, MaxIndices>(batch, spec, maxVertices);
		}

		template <typename Vertex>
		void ResetBatch(Batch<Vertex>& batch)
		{
			batch.IndexCount = 0;
			batch.Ptr = batch.Base;
		}
	}

	void Renderer2D::Init()
	{
		WLD_TRACE_FUNCTION();

		RenderSettings::LoadFromProject(std::filesystem::current_path());

		Rhi::DescriptorSetLayoutDesc textureLayout;
		textureLayout.Bindings.push_back({ 1, Rhi::DescriptorType::CombinedImageSampler,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), MaxTextureSlots });
		textureLayout.Bindings.push_back({ 4, Rhi::DescriptorType::UniformBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		s_Data.TextureLayout =
			Renderer::GetDevice()->CreateDescriptorSetLayout(textureLayout);
		s_Data.CurrentLight2D = Lighting2D::Light2DUniforms{};

		Rhi::SamplerDesc samplerDesc;
		samplerDesc.MinFilter = Rhi::Filter::Linear;
		samplerDesc.MagFilter = Rhi::Filter::Linear;
		samplerDesc.AddressU = Rhi::SamplerAddressMode::ClampToEdge;
		samplerDesc.AddressV = Rhi::SamplerAddressMode::ClampToEdge;
		samplerDesc.AddressW = Rhi::SamplerAddressMode::ClampToEdge;
		s_Data.Sampler = Renderer::GetDevice()->CreateSampler(samplerDesc);

		const Rhi::SampleCount sceneSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
		const bool multisampled = sceneSamples != Rhi::SampleCount::Count1;
		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment color;
		color.Format = Rhi::Format::R8G8B8A8_UNORM;
		color.Samples = sceneSamples;
		color.Load = Rhi::LoadOp::Clear;
		color.Store = Rhi::StoreOp::Store;
		color.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		color.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		Rhi::RenderPassAttachment entityId;
		entityId.Format = Rhi::Format::R32_SINT;
		entityId.Samples = sceneSamples;
		entityId.Load = Rhi::LoadOp::Clear;
		entityId.Store = Rhi::StoreOp::Store;
		entityId.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		entityId.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		Rhi::RenderPassAttachment depth;
		depth.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depth.Samples = sceneSamples;
		depth.Load = Rhi::LoadOp::Clear;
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
			colorResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			colorResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			Rhi::RenderPassAttachment entityResolve;
			entityResolve.Format = Rhi::Format::R32_SINT;
			entityResolve.Samples = Rhi::SampleCount::Count1;
			entityResolve.Load = Rhi::LoadOp::DontCare;
			entityResolve.Store = Rhi::StoreOp::Store;
			entityResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			entityResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			passDesc.Attachments.push_back(colorResolve);
			passDesc.Attachments.push_back(entityResolve);
			subpass.ResolveAttachments = { 3, 4 };
		}
		passDesc.Subpasses = { subpass };
		s_RenderPass = Renderer::GetDevice()->CreateRenderPass(passDesc);

		Rhi::TextureDesc whiteDesc;
		whiteDesc.Type = Rhi::TextureType::Texture2D;
		whiteDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
		whiteDesc.Extent = { 1, 1, 1 };
		whiteDesc.Usage = Rhi::TextureUsageSampled;
		s_Data.Textures[0] = Renderer::GetDevice()->CreateTexture(whiteDesc);
		const uint8_t white[4] = { 255, 255, 255, 255 };
		s_Data.Textures[0]->SetData(white, 4);

		const auto quadShader = CreateRendererShader(kQuadShaderPath, "Renderer2D-Quad");
		CreateBatch<QuadVertex, MaxQuads * 6>(s_Data.Quads, quadShader, QuadBatchSpec(),
			s_Data.TextureLayout, MaxQuads * 4, false, /*depthWrite=*/true);
		CreateBatch<QuadVertex, MaxQuads * 6>(s_Data.QuadsAdditive, quadShader, QuadBatchSpec(),
			s_Data.TextureLayout, MaxQuads * 4, true, /*depthWrite=*/false);
		CreateBatch<QuadVertex, MaxQuads * 6>(s_Data.NavMeshQuads, quadShader, QuadBatchSpec(),
			s_Data.TextureLayout, MaxQuads * 4, false, /*depthWrite=*/false);

		const auto circleShader = CreateRendererShader(kCircleShaderPath, "Renderer2D-Circle");
		CreateBatch<CircleVertex, MaxCircles * 6>(s_Data.Circles, circleShader, CircleBatchSpec(),
			s_Data.TextureLayout, MaxCircles * 4, false, /*depthWrite=*/false);

		const auto lineShader = CreateRendererShader(kLineShaderPath, "Renderer2D-Line");
		CreateBatch<LineVertex, MaxLines * 2>(s_Data.Lines, lineShader, LineBatchSpec(),
			s_Data.TextureLayout, MaxLines * 2, false, /*depthWrite=*/false);

		const auto thickLineShader = CreateRendererShader(kThickLineShaderPath, "Renderer2D-ThickLine");
		const BatchSpec& thickLineSpec = ThickLineBatchSpec();
		s_Data.ThickLines.Pipeline = Renderer::GetDevice()->CreatePipeline(
			MakeThickLinePipeline(thickLineShader, thickLineSpec.Attributes, sizeof(ThickLineVertex), s_Data.TextureLayout));
		CreateBatchBuffers<ThickLineVertex, MaxThickLines * 6>(s_Data.ThickLines, thickLineSpec, MaxThickLines * 4);
	}

	uint32_t Renderer2D::ReloadShaders(std::string* error)
	{
		WLD_TRACE_FUNCTION();
		if (!Renderer::GetDevice())
		{
			if (error) *error = "RHI device is not initialized";
			return 0;
		}

		std::string reason;
		const Rhi::Handle<Rhi::Shader> quadShader =
			TryCreateRendererShader(kQuadShaderPath, "Renderer2D-Quad", &reason);
		const Rhi::Handle<Rhi::Shader> circleShader = quadShader
			? TryCreateRendererShader(kCircleShaderPath, "Renderer2D-Circle", &reason) : nullptr;
		const Rhi::Handle<Rhi::Shader> lineShader = circleShader
			? TryCreateRendererShader(kLineShaderPath, "Renderer2D-Line", &reason) : nullptr;
		const Rhi::Handle<Rhi::Shader> thickLineShader = lineShader
			? TryCreateRendererShader(kThickLineShaderPath, "Renderer2D-ThickLine", &reason) : nullptr;
		if (!thickLineShader)
		{
			if (error) *error = reason.empty() ? std::string("shader compilation failed") : reason;
			return 0;
		}

		const BatchSpec& quadSpec = QuadBatchSpec();
		const BatchSpec& circleSpec = CircleBatchSpec();
		const BatchSpec& lineSpec = LineBatchSpec();
		const BatchSpec& thickLineSpec = ThickLineBatchSpec();
		const Rhi::Handle<Rhi::Pipeline> quadPipeline = Renderer::GetDevice()->CreatePipeline(
			MakePipeline(quadShader, quadSpec.Attributes, sizeof(QuadVertex),
				quadSpec.Topology, s_Data.TextureLayout, quadSpec.LineWidth, false, true));
		const Rhi::Handle<Rhi::Pipeline> quadAdditivePipeline = Renderer::GetDevice()->CreatePipeline(
			MakePipeline(quadShader, quadSpec.Attributes, sizeof(QuadVertex),
				quadSpec.Topology, s_Data.TextureLayout, quadSpec.LineWidth, true, false));
		const Rhi::Handle<Rhi::Pipeline> navmeshPipeline = Renderer::GetDevice()->CreatePipeline(
			MakePipeline(quadShader, quadSpec.Attributes, sizeof(QuadVertex),
				quadSpec.Topology, s_Data.TextureLayout, quadSpec.LineWidth, false, false));
		const Rhi::Handle<Rhi::Pipeline> circlePipeline = Renderer::GetDevice()->CreatePipeline(
			MakePipeline(circleShader, circleSpec.Attributes, sizeof(CircleVertex),
				circleSpec.Topology, s_Data.TextureLayout, circleSpec.LineWidth, false, false));
		const Rhi::Handle<Rhi::Pipeline> linePipeline = Renderer::GetDevice()->CreatePipeline(
			MakePipeline(lineShader, lineSpec.Attributes, sizeof(LineVertex),
				lineSpec.Topology, s_Data.TextureLayout, lineSpec.LineWidth, false, false));
		const Rhi::Handle<Rhi::Pipeline> thickLinePipeline = Renderer::GetDevice()->CreatePipeline(
			MakeThickLinePipeline(thickLineShader, thickLineSpec.Attributes, sizeof(ThickLineVertex), s_Data.TextureLayout));
		if (!quadPipeline || !quadAdditivePipeline || !navmeshPipeline || !circlePipeline || !linePipeline || !thickLinePipeline)
		{
			if (error) *error = "pipeline creation failed (Renderer2D)";
			return 0;
		}

		const Rhi::Handle<Rhi::Pipeline> oldQuad = s_Data.Quads.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldQuadAdd = s_Data.QuadsAdditive.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldNavmesh = s_Data.NavMeshQuads.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldCircle = s_Data.Circles.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldLine = s_Data.Lines.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldThickLine = s_Data.ThickLines.Pipeline;
		s_Data.Quads.Pipeline = quadPipeline;
		s_Data.QuadsAdditive.Pipeline = quadAdditivePipeline;
		s_Data.NavMeshQuads.Pipeline = navmeshPipeline;
		s_Data.Circles.Pipeline = circlePipeline;
		s_Data.Lines.Pipeline = linePipeline;
		s_Data.ThickLines.Pipeline = thickLinePipeline;
		Renderer::QueueRelease([oldQuad, oldQuadAdd, oldNavmesh, oldCircle, oldLine, oldThickLine]() {});
		return 4;
	}

	void Renderer2D::Shutdown()
	{
		WLD_TRACE_FUNCTION();
		s_CurrentCommandBuffer = nullptr;

		const auto release = [](auto& batch)
		{
			batch.Pipeline = nullptr;
			batch.IndexBuffer = nullptr;
			delete[] batch.Base;
			batch.Base = nullptr;
			batch.Ptr = nullptr;
			batch.IndexCount = 0;
		};
		release(s_Data.Quads);
		release(s_Data.QuadsAdditive);
		release(s_Data.NavMeshQuads);
		release(s_Data.Circles);
		release(s_Data.Lines);
		release(s_Data.ThickLines);
		s_Data.HasViewContext = false;

		s_Data.Uploads = {};
		s_Data.Sampler = nullptr;
		s_RenderPass = nullptr;
		s_Data.TextureLayout = nullptr;
		s_Data.Textures.fill(nullptr);
		s_Data.CurrentLight2D = Lighting2D::Light2DUniforms{};
		s_Data.TextureSlotIndex = 1;
		s_Data.Stats = {};
	}

	void Renderer2D::SetLight2DUniforms(const void* light2DUniforms, uint32_t byteSize)
	{
		if (light2DUniforms && byteSize == sizeof(Lighting2D::Light2DUniforms))
			std::memcpy(&s_Data.CurrentLight2D, light2DUniforms, sizeof(Lighting2D::Light2DUniforms));
		else
			s_Data.CurrentLight2D = Lighting2D::Light2DUniforms{};
	}

	void Renderer2D::BeginScene(const Camera&, const glm::mat4&, Rhi::Handle<Rhi::CommandBuffer> commandBuffer)
	{
		WLD_TRACE_FUNCTION();
		s_CurrentCommandBuffer = commandBuffer;
	}

	void Renderer2D::EndScene()
	{
		WLD_TRACE_FUNCTION();
		Flush();
		ResetBatchTextures();
		s_CurrentCommandBuffer = nullptr;
		s_Data.HasViewContext = false;
		s_Data.CurrentLight2D = Lighting2D::Light2DUniforms{};
	}

	void Renderer2D::StartBatch()
	{
		ResetBatchTextures();
		ResetBatch(s_Data.Quads);
		ResetBatch(s_Data.QuadsAdditive);
		ResetBatch(s_Data.NavMeshQuads);
		ResetBatch(s_Data.Circles);
		ResetBatch(s_Data.Lines);
		ResetBatch(s_Data.ThickLines);
	}

	void Renderer2D::NextBatch()
	{
		Flush();
		StartBatch();
	}

	void Renderer2D::Flush()
	{
		if (!s_CurrentCommandBuffer)
			return;

		auto& frame = CurrentFrameUploads();
		const auto forEachBatch = [](const auto& visit)
		{
			visit(s_Data.Lines);
			visit(s_Data.Quads);
			visit(s_Data.QuadsAdditive);
			visit(s_Data.NavMeshQuads);
			visit(s_Data.Circles);
			visit(s_Data.ThickLines);
		};
		uint64_t vertexBytes = 0;
		forEachBatch([&](const auto& batch) { vertexBytes += batch.VertexBytes(); });
		if (!vertexBytes)
			return;
		FlushUpload* upload = AcquireUpload(frame, vertexBytes);
		if (!upload)
			return;

		upload->Lights->SetData(&s_Data.CurrentLight2D, sizeof(s_Data.CurrentLight2D), 0);
		// The fixed-size Vulkan array must be fully populated on every reuse,
		// even when a view only draws lines. GL binds just the active units.
		const uint32_t textureCount = Renderer::GetBackendName() == "vulkan"
			? MaxTextureSlots : s_Data.TextureSlotIndex;
		auto& writes = upload->Writes;
		writes.clear();
		writes.reserve(textureCount + 1);
		for (uint32_t i = 0; i < textureCount; ++i)
		{
			auto& write = writes.emplace_back();
			write.Binding = 1;
			write.ArrayIndex = i;
			write.Type = Rhi::DescriptorType::CombinedImageSampler;
			write.Texture = i < s_Data.TextureSlotIndex ? s_Data.Textures[i] : s_Data.Textures[0];
			write.Sampler = s_Data.Sampler;
		}
		auto& lightWrite = writes.emplace_back();
		lightWrite.Binding = 4;
		lightWrite.Type = Rhi::DescriptorType::UniformBuffer;
		lightWrite.Buffer = upload->Lights;
		lightWrite.BufferRange = sizeof(s_Data.CurrentLight2D);
		upload->Descriptors->Update(writes);

		uint64_t offset = 0;
		forEachBatch([&](const auto& batch)
		{
			const uint64_t size = batch.VertexBytes();
			if (!size)
				return;
			upload->Vertices->SetData(batch.Base, size, offset);
			s_CurrentCommandBuffer->BindPipeline(batch.Pipeline);
			s_CurrentCommandBuffer->BindDescriptorSet(upload->Descriptors, 1);
			s_CurrentCommandBuffer->BindVertexBuffer(0, upload->Vertices, offset);
			s_CurrentCommandBuffer->BindIndexBuffer(batch.IndexBuffer);
			s_CurrentCommandBuffer->DrawIndexed(batch.IndexCount);
			offset += size;
			s_Data.Stats.DrawCalls++;
		});
	}

	void Renderer2D::DrawQuadCore(const glm::mat4& transform, const Rhi::Handle<Rhi::Texture>& texture,
		const glm::vec4& color, const glm::vec2* texCoords, float tilingFactor, int entityID,
		const Rhi::Handle<Rhi::Texture>& normalTexture, int32_t sortingLayer, bool additive)
	{
		WLD_TRACE_FUNCTION();
		glm::vec3 transformedPositions[4];
		ComputeQuadPositions(transform, transformedPositions);
		DrawQuadPositions(transformedPositions, texture, color, texCoords, tilingFactor, entityID, normalTexture, sortingLayer, additive);
	}

	//
	void Renderer2D::ComputeQuadPositions(const glm::mat4& transform, glm::vec3 outPositions[4])
	{
		Math::MultiplyMat4ByVec4_SIMD_x4(transform, s_Data.VertexPositions, outPositions);
	}

	void Renderer2D::ComputeCirclePositions(const glm::mat4& transform, glm::vec3 outPositions[4])
	{
		ComputeQuadPositions(transform, outPositions);
	}
	void Renderer2D::DrawQuadPositions(const glm::vec3 positions[4], const Rhi::Handle<Rhi::Texture>& texture,
		const glm::vec4& color, const glm::vec2* texCoords, float tilingFactor, int entityID,
		const Rhi::Handle<Rhi::Texture>& normalTexture, int32_t sortingLayer, bool additive)
	{
		WLD_TRACE_FUNCTION();
		auto& targetBatch = additive ? s_Data.QuadsAdditive : s_Data.Quads;
		if (targetBatch.IndexCount >= MaxQuads * 6)
			NextBatch();

		constexpr glm::vec2 defaultTexCoords[] = {
			{ 0.0f, 1.0f }, // 0: Bottom-Left (y = -0.5 -> image bottom v1)
			{ 1.0f, 1.0f }, // 1: Bottom-Right (y = -0.5 -> image bottom v1)
			{ 1.0f, 0.0f }, // 2: Top-Right (y = +0.5 -> image top v0)
			{ 0.0f, 0.0f }  // 3: Top-Left (y = +0.5 -> image top v0)
		};
		const glm::vec2* actualTexCoords = texCoords ? texCoords : defaultTexCoords;

		auto bindSlot = [](const Rhi::Handle<Rhi::Texture>& tex) -> float
		{
			if (!tex)
				return 0.0f;
			for (uint32_t i = 1; i < s_Data.TextureSlotIndex; i++)
			{
				if (s_Data.Textures[i].get() == tex.get())
					return static_cast<float>(i);
			}
			if (s_Data.TextureSlotIndex >= MaxTextureSlots)
				NextBatch();
			const float idx = static_cast<float>(s_Data.TextureSlotIndex);
			s_Data.Textures[s_Data.TextureSlotIndex] = tex;
			s_Data.TextureSlotIndex++;
			return idx;
		};

		if (texture && normalTexture && s_Data.TextureSlotIndex + 2 > MaxTextureSlots)
			NextBatch();

		const float textureIndex = bindSlot(texture);
		const float normalIndex = bindSlot(normalTexture);
		const float sortLayerFloat = static_cast<float>(sortingLayer);

		for (uint32_t i = 0; i < 4; i++)
		{
			targetBatch.Ptr->Position = positions[i];
			targetBatch.Ptr->Color = color;
			targetBatch.Ptr->TexCoord = actualTexCoords[i];
			targetBatch.Ptr->TexIndex = textureIndex;
			targetBatch.Ptr->TilingFactor = tilingFactor;
			targetBatch.Ptr->EntityID = entityID;
			targetBatch.Ptr->NormalTexIndex = normalIndex;
			targetBatch.Ptr->SortingLayer = sortLayerFloat;
			targetBatch.Ptr++;
		}
		targetBatch.IndexCount += 6;
		s_Data.Stats.QuadCount++;
	}

	void Renderer2D::DrawCircleCore(const glm::mat4& transform, const glm::vec4& color,
		float thickness, float fade, int entityID)
	{
		WLD_TRACE_FUNCTION();
		glm::vec3 positions[4];
		ComputeCirclePositions(transform, positions);
		DrawCirclePositions(positions, color, thickness, fade, entityID);
	}

	void Renderer2D::DrawNavMeshQuadPositions(const glm::vec3 positions[4], const glm::vec4& color)
	{
		WLD_TRACE_FUNCTION();
		if (s_Data.NavMeshQuads.IndexCount >= MaxQuads * 6)
			NextBatch();

		for (uint32_t i = 0; i < 4; i++)
		{
			s_Data.NavMeshQuads.Ptr->Position = positions[i];
			s_Data.NavMeshQuads.Ptr->Color = color;
			s_Data.NavMeshQuads.Ptr->TexCoord = { 0.0f, 0.0f };
			s_Data.NavMeshQuads.Ptr->TexIndex = 0.0f;
			s_Data.NavMeshQuads.Ptr->TilingFactor = 1.0f;
			s_Data.NavMeshQuads.Ptr->EntityID = -1;
			s_Data.NavMeshQuads.Ptr->NormalTexIndex = 0.0f;
			s_Data.NavMeshQuads.Ptr->SortingLayer = 0.0f;
			s_Data.NavMeshQuads.Ptr++;
		}

		s_Data.NavMeshQuads.IndexCount += 6;
		s_Data.Stats.QuadCount++;
	}

	void Renderer2D::DrawCirclePositions(const glm::vec3 positions[4], const glm::vec4& color,
		float thickness, float fade, int entityID)
	{
		WLD_TRACE_FUNCTION();
		if (s_Data.Circles.IndexCount >= MaxCircles * 6)
			NextBatch();
		for (uint32_t i = 0; i < 4; i++)
		{
			s_Data.Circles.Ptr->WorldPosition = positions[i];
			s_Data.Circles.Ptr->LocalPosition = s_Data.VertexPositions[i] * 2.0f;
			s_Data.Circles.Ptr->Color = color;
			s_Data.Circles.Ptr->Thickness = thickness;
			s_Data.Circles.Ptr->Fade = fade;
			s_Data.Circles.Ptr->EntityID = entityID;
			s_Data.Circles.Ptr++;
		}
		s_Data.Circles.IndexCount += 6;
		s_Data.Stats.CircleCount++;
	}

	void Renderer2D::SetViewProjectionAndViewport(const glm::mat4& viewProjection,
		const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
		uint32_t viewportWidth, uint32_t viewportHeight)
	{
		s_Data.HasViewContext = true;
		s_Data.ViewProjection = viewProjection;
		s_Data.CameraPosition = cameraPosition;
		s_Data.IsOrthographic = isOrthographic;
		s_Data.CameraForward = glm::length(cameraForward) > 1e-5f
			? glm::normalize(cameraForward)
			: glm::vec3(0.0f, 0.0f, -1.0f);
		s_Data.ViewportSize = glm::vec2(
			static_cast<float>(std::max(1u, viewportWidth)),
			static_cast<float>(std::max(1u, viewportHeight)));
	}

	void Renderer2D::DrawLineCore(const glm::vec3& p0, const glm::vec3& p1,
		const glm::vec4& color, int entityID)
	{
		WLD_TRACE_FUNCTION();
		if (s_Data.Lines.IndexCount >= MaxLines * 2)
			NextBatch();
		s_Data.Lines.Ptr->Position = p0;
		s_Data.Lines.Ptr->Color = color;
		s_Data.Lines.Ptr->EntityID = entityID;
		s_Data.Lines.Ptr++;
		s_Data.Lines.Ptr->Position = p1;
		s_Data.Lines.Ptr->Color = color;
		s_Data.Lines.Ptr->EntityID = entityID;
		s_Data.Lines.Ptr++;
		s_Data.Lines.IndexCount += 2;
		s_Data.Stats.LineCount++;
	}

	void Renderer2D::DrawThickLine3D(const glm::vec3& p0, const glm::vec3& p1,
		const glm::vec4& color, float thicknessPx, int entityID, float depthBiasMeters)
	{
		WLD_TRACE_FUNCTION();
		if (glm::distance(p0, p1) < 1e-5f || color.a <= 0.002f)
			return;

		glm::vec3 bp0 = p0;
		glm::vec3 bp1 = p1;
		if (s_Data.HasViewContext && depthBiasMeters > 0.0f)
		{
			if (s_Data.IsOrthographic)
			{
				const glm::vec3 pull = -s_Data.CameraForward * depthBiasMeters;
				bp0 += pull;
				bp1 += pull;
			}
			else
			{
				auto pullTowardCam = [depthBiasMeters](glm::vec3& pt, const glm::vec3& camPos)
				{
					const glm::vec3 toCam = camPos - pt;
					const float dist = glm::length(toCam);
					if (dist > 0.05f)
					{
						const float bias = std::min(dist * 0.15f,
							std::clamp(dist * 0.002f, depthBiasMeters * 0.5f, depthBiasMeters * 4.0f));
						pt += (toCam / dist) * bias;
					}
				};
				pullTowardCam(bp0, s_Data.CameraPosition);
				pullTowardCam(bp1, s_Data.CameraPosition);
			}
		}

		if (s_Data.HasViewContext)
		{
			constexpr float kMinW = 0.05f;
			const glm::vec4 c0 = s_Data.ViewProjection * glm::vec4(bp0, 1.0f);
			const glm::vec4 c1 = s_Data.ViewProjection * glm::vec4(bp1, 1.0f);
			if (c0.w < kMinW && c1.w < kMinW)
				return;
			if (c0.w >= kMinW && c1.w >= kMinW)
			{
				const glm::vec2 n0 { c0.x / c0.w, c0.y / c0.w };
				const glm::vec2 n1 { c1.x / c1.w, c1.y / c1.w };
				if ((n0.x < -1.25f && n1.x < -1.25f) || (n0.x > 1.25f && n1.x > 1.25f) ||
					(n0.y < -1.25f && n1.y < -1.25f) || (n0.y > 1.25f && n1.y > 1.25f))
				{
					return;
				}
			}
		}

		if (s_Data.ThickLines.IndexCount >= MaxThickLines * 6)
			NextBatch();

		const float halfW = std::max(0.45f, thicknessPx * 0.5f);
		const float capExt = halfW * 0.5f;
		const glm::vec2 vp = s_Data.ViewportSize;

		const float tVals[4] = { 0.0f, 1.0f, 1.0f, 0.0f };
		const float sideVals[4] = { -1.0f, -1.0f, 1.0f, 1.0f };
		for (int i = 0; i < 4; ++i)
		{
			s_Data.ThickLines.Ptr->Pos0 = bp0;
			s_Data.ThickLines.Ptr->Pos1 = bp1;
			s_Data.ThickLines.Ptr->Color = color;
			s_Data.ThickLines.Ptr->Params = glm::vec4(tVals[i], sideVals[i], halfW, capExt);
			s_Data.ThickLines.Ptr->Viewport = vp;
			s_Data.ThickLines.Ptr->EntityID = entityID;
			s_Data.ThickLines.Ptr++;
		}
		s_Data.ThickLines.IndexCount += 6;
		s_Data.Stats.ThickLineCount++;
	}

	void Renderer2D::DrawThickCircle3D(const glm::mat4& worldTransform, const glm::vec3& center, float radius,
		int axis, const glm::vec4& color, float thicknessPx, int segments, int entityID, float depthBiasMeters)
	{
		if (radius <= 0.0f)
			return;
		constexpr float kTwoPi = 6.28318530718f;
		const int numSegs = std::clamp(segments, 8, 96);
		glm::vec3 prevPt(0.0f);
		for (int i = 0; i <= numSegs; ++i)
		{
			const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(numSegs);
			glm::vec3 offset(0.0f);
			if (axis == 0)
				offset = { std::cos(angle) * radius, std::sin(angle) * radius, 0.0f };
			else if (axis == 1)
				offset = { std::cos(angle) * radius, 0.0f, std::sin(angle) * radius };
			else
				offset = { 0.0f, std::cos(angle) * radius, std::sin(angle) * radius };
			const glm::vec3 curPt = glm::vec3(worldTransform * glm::vec4(center + offset, 1.0f));
			if (i > 0)
				DrawThickLine3D(prevPt, curPt, color, thicknessPx, entityID, depthBiasMeters);
			prevPt = curPt;
		}
	}

	void Renderer2D::BuildWireframeBoxSegments(const glm::mat4& worldTransform,
		const glm::vec3& localMin, const glm::vec3& localMax, bool frontFacesOnly,
		const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
		float outwardPadWorld, std::vector<WireframeSegment3D>& outSegments)
	{
		glm::vec3 minP = glm::min(localMin, localMax);
		glm::vec3 maxP = glm::max(localMin, localMax);

		if (outwardPadWorld > 0.0f)
		{
			const float sx = glm::length(glm::vec3(worldTransform[0]));
			const float sy = glm::length(glm::vec3(worldTransform[1]));
			const float sz = glm::length(glm::vec3(worldTransform[2]));
			const glm::vec3 padLocal(
				(sx > 1e-4f) ? (outwardPadWorld / sx) : 0.0f,
				(sy > 1e-4f) ? (outwardPadWorld / sy) : 0.0f,
				(sz > 1e-4f) ? (outwardPadWorld / sz) : 0.0f);
			minP -= padLocal;
			maxP += padLocal;
		}

		glm::vec3 worldCorners[8];
		for (int i = 0; i < 8; ++i)
		{
			const glm::vec3 localCorner(
				(i & 1) ? maxP.x : minP.x,
				(i & 2) ? maxP.y : minP.y,
				(i & 4) ? maxP.z : minP.z);
			worldCorners[i] = glm::vec3(worldTransform * glm::vec4(localCorner, 1.0f));
		}

		bool faceVisible[6] = { true, true, true, true, true, true };
		if (frontFacesOnly)
		{
			const glm::mat3 world3(worldTransform);
			const float det = glm::determinant(world3);
			const glm::mat3 normalMatrix = (std::abs(det) > 1e-8f)
				? glm::transpose(glm::inverse(world3))
				: world3;
			const glm::vec3 mid = (minP + maxP) * 0.5f;
			const glm::vec3 faceNormals[6] = {
				{  1,  0,  0 }, { -1,  0,  0 },
				{  0,  1,  0 }, {  0, -1,  0 },
				{  0,  0,  1 }, {  0,  0, -1 }
			};
			const glm::vec3 faceCenters[6] = {
				{ maxP.x, mid.y, mid.z }, { minP.x, mid.y, mid.z },
				{ mid.x, maxP.y, mid.z }, { mid.x, minP.y, mid.z },
				{ mid.x, mid.y, maxP.z }, { mid.x, mid.y, minP.z }
			};
			const glm::vec3 camFwdNorm = glm::length(cameraForward) > 1e-5f
				? glm::normalize(cameraForward)
				: glm::vec3(0.0f, 0.0f, -1.0f);
			for (int f = 0; f < 6; ++f)
			{
				const glm::vec3 centerWorld = glm::vec3(worldTransform * glm::vec4(faceCenters[f], 1.0f));
				const glm::vec3 rawNormal = normalMatrix * faceNormals[f];
				const float nLen = glm::length(rawNormal);
				if (nLen > 1e-6f)
				{
					const glm::vec3 normalWorld = rawNormal / nLen;
					const glm::vec3 viewDir = isOrthographic ? (-camFwdNorm) : (cameraPosition - centerWorld);
					faceVisible[f] = glm::dot(normalWorld, viewDir) > 0.0f;
				}
				else
				{
					faceVisible[f] = true;
				}
			}
		}

		static constexpr int kCubeEdges[12][4] = {
			{ 0, 1, 3, 5 }, { 2, 3, 2, 5 }, { 4, 5, 3, 4 }, { 6, 7, 2, 4 },
			{ 0, 2, 1, 5 }, { 1, 3, 0, 5 }, { 4, 6, 1, 4 }, { 5, 7, 0, 4 },
			{ 0, 4, 1, 3 }, { 1, 5, 0, 3 }, { 2, 6, 1, 2 }, { 3, 7, 0, 2 },
		};
		for (const auto& edge : kCubeEdges)
		{
			if (!frontFacesOnly || faceVisible[edge[2]] || faceVisible[edge[3]])
			{
				outSegments.push_back({ worldCorners[edge[0]], worldCorners[edge[1]] });
			}
		}
	}

	void Renderer2D::DrawWireframeBox3D(const glm::mat4& worldTransform,
		const glm::vec3& localMin, const glm::vec3& localMax, const glm::vec4& color,
		float thicknessPx, bool frontFacesOnly, float outwardPadWorld, float depthBiasMeters, int entityID)
	{
		std::vector<WireframeSegment3D> segments;
		segments.reserve(12);
		BuildWireframeBoxSegments(worldTransform, localMin, localMax, frontFacesOnly,
			s_Data.CameraPosition, s_Data.IsOrthographic, s_Data.CameraForward, outwardPadWorld, segments);
		for (const WireframeSegment3D& seg : segments)
		{
			DrawThickLine3D(seg.A, seg.B, color, thicknessPx, entityID, depthBiasMeters);
		}
	}

	void Renderer2D::DrawWireframePlane3D(const glm::mat4& worldTransform,
		const glm::vec2& minXZ, const glm::vec2& maxXZ, const glm::vec4& color,
		float thicknessPx, float yOffset, float depthBiasMeters, int entityID)
	{
		const glm::vec3 corners[4] = {
			glm::vec3(worldTransform * glm::vec4(minXZ.x, yOffset, minXZ.y, 1.0f)),
			glm::vec3(worldTransform * glm::vec4(maxXZ.x, yOffset, minXZ.y, 1.0f)),
			glm::vec3(worldTransform * glm::vec4(maxXZ.x, yOffset, maxXZ.y, 1.0f)),
			glm::vec3(worldTransform * glm::vec4(minXZ.x, yOffset, maxXZ.y, 1.0f)),
		};
		for (int i = 0; i < 4; ++i)
		{
			DrawThickLine3D(corners[i], corners[(i + 1) % 4], color, thicknessPx, entityID, depthBiasMeters);
		}
	}

	void Renderer2D::BuildSphereSilhouetteSegments(const glm::mat4& worldTransform,
		const glm::vec3& localCenter, float localRadius,
		const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
		float outwardPadWorld, int segments, std::vector<WireframeSegment3D>& outSegments)
	{
		if (localRadius <= 1e-5f)
			return;
		const glm::mat3 world3(worldTransform);
		const float det = glm::determinant(world3);
		if (std::abs(det) < 1e-10f)
			return;

		const glm::mat4 invWorld = glm::inverse(worldTransform);
		const glm::mat3 normalMat = glm::transpose(glm::inverse(world3));
		glm::vec3 axis(0.0f, 0.0f, 1.0f);
		glm::vec3 ringCenter = localCenter;
		float ringRadius = localRadius;
		if (isOrthographic)
		{
			const glm::vec3 rawView = glm::vec3(invWorld * glm::vec4(-cameraForward, 0.0f));
			const float len = glm::length(rawView);
			if (len <= 1e-6f)
				return;
			axis = rawView / len;
		}
		else
		{
			const glm::vec3 camLocal = glm::vec3(invWorld * glm::vec4(cameraPosition, 1.0f));
			const glm::vec3 toCam = camLocal - localCenter;
			const float dist = glm::length(toCam);
			if (dist <= localRadius + 1e-4f)
				return;
			axis = toCam / dist;
			const float ratio = localRadius / dist;
			ringCenter = localCenter + axis * (localRadius * ratio);
			ringRadius = localRadius * std::sqrt(std::max(0.0f, 1.0f - ratio * ratio));
		}

		const glm::vec3 ref = (std::abs(axis.y) < 0.9f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
		const glm::vec3 u = glm::normalize(glm::cross(axis, ref));
		const glm::vec3 v = glm::cross(axis, u);

		constexpr float kTwoPi = 6.28318530718f;
		const int numSegs = std::clamp(segments, 12, 96);
		outSegments.reserve(outSegments.size() + static_cast<size_t>(numSegs));
		glm::vec3 prevPt(0.0f);
		for (int i = 0; i <= numSegs; ++i)
		{
			const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(numSegs);
			const glm::vec3 localPt = ringCenter + (u * std::cos(angle) + v * std::sin(angle)) * ringRadius;
			glm::vec3 worldPt = glm::vec3(worldTransform * glm::vec4(localPt, 1.0f));
			if (outwardPadWorld > 0.0f)
			{
				const glm::vec3 worldNormal = normalMat * (localPt - localCenter);
				const float nLen = glm::length(worldNormal);
				if (nLen > 1e-6f)
					worldPt += (worldNormal / nLen) * outwardPadWorld;
			}
			if (i > 0)
				outSegments.push_back({ prevPt, worldPt });
			prevPt = worldPt;
		}
	}

	void Renderer2D::DrawWireframeSphereSilhouette3D(const glm::mat4& worldTransform,
		const glm::vec3& localCenter, float localRadius, const glm::vec4& color,
		float thicknessPx, float outwardPadWorld, float depthBiasMeters, int entityID, int segments)
	{
		std::vector<WireframeSegment3D> segmentsList;
		BuildSphereSilhouetteSegments(worldTransform, localCenter, localRadius,
			s_Data.CameraPosition, s_Data.IsOrthographic, s_Data.CameraForward,
			outwardPadWorld, segments, segmentsList);
		for (const WireframeSegment3D& seg : segmentsList)
		{
			DrawThickLine3D(seg.A, seg.B, color, thicknessPx, entityID, depthBiasMeters);
		}
	}

	void Renderer2D::BuildCylinderSilhouetteSegments(const glm::mat4& worldTransform,
		float localRadius, float halfHeight,
		const glm::vec3& cameraPosition, bool isOrthographic, const glm::vec3& cameraForward,
		float outwardPadWorld, int segments, std::vector<WireframeSegment3D>& outSegments)
	{
		if (localRadius <= 1e-5f || halfHeight <= 1e-5f)
			return;
		const float det = glm::determinant(glm::mat3(worldTransform));
		if (std::abs(det) < 1e-10f)
			return;

		const float sx = glm::length(glm::vec3(worldTransform[0]));
		const float sy = glm::length(glm::vec3(worldTransform[1]));
		const float sz = glm::length(glm::vec3(worldTransform[2]));
		const float radScale = std::max(0.01f, 0.5f * (sx + sz));
		const float rPad = localRadius + ((outwardPadWorld > 0.0f) ? (outwardPadWorld / radScale) : 0.0f);
		const float hPad = halfHeight + ((outwardPadWorld > 0.0f) ? (outwardPadWorld / std::max(0.01f, sy)) : 0.0f);

		constexpr float kTwoPi = 6.28318530718f;
		const int numSegs = std::clamp(segments, 6, 96);
		outSegments.reserve(outSegments.size() + static_cast<size_t>(numSegs * 2 + 2));

		glm::vec3 prevTop(0.0f), prevBot(0.0f);
		for (int i = 0; i <= numSegs; ++i)
		{
			const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(numSegs);
			const float x = std::cos(angle) * rPad;
			const float z = std::sin(angle) * rPad;
			const glm::vec3 curTop = glm::vec3(worldTransform * glm::vec4(x,  hPad, z, 1.0f));
			const glm::vec3 curBot = glm::vec3(worldTransform * glm::vec4(x, -hPad, z, 1.0f));
			if (i > 0)
			{
				outSegments.push_back({ prevTop, curTop });
				outSegments.push_back({ prevBot, curBot });
			}
			prevTop = curTop;
			prevBot = curBot;
		}

		const glm::mat4 invWorld = glm::inverse(worldTransform);
		glm::vec2 tanPts[2] = {};
		bool hasSilhouetteEdges = false;
		if (isOrthographic)
		{
			const glm::vec3 rawView = glm::vec3(invWorld * glm::vec4(-cameraForward, 0.0f));
			const float lenXZ = std::hypot(rawView.x, rawView.z);
			if (lenXZ > 1e-4f)
			{
				const glm::vec2 perp(-rawView.z / lenXZ, rawView.x / lenXZ);
				tanPts[0] = perp * rPad;
				tanPts[1] = -perp * rPad;
				hasSilhouetteEdges = true;
			}
		}
		else
		{
			const glm::vec3 camLocal = glm::vec3(invWorld * glm::vec4(cameraPosition, 1.0f));
			const float lenXZ = std::hypot(camLocal.x, camLocal.z);
			if (lenXZ > rPad + 1e-4f)
			{
				const glm::vec2 dirXZ(camLocal.x / lenXZ, camLocal.z / lenXZ);
				const glm::vec2 perpXZ(-dirXZ.y, dirXZ.x);
				const float cosA = rPad / lenXZ;
				const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
				tanPts[0] = (dirXZ * cosA + perpXZ * sinA) * rPad;
				tanPts[1] = (dirXZ * cosA - perpXZ * sinA) * rPad;
				hasSilhouetteEdges = true;
			}
		}

		if (hasSilhouetteEdges)
		{
			for (const glm::vec2& pt : tanPts)
			{
				const glm::vec3 bot = glm::vec3(worldTransform * glm::vec4(pt.x, -hPad, pt.y, 1.0f));
				const glm::vec3 top = glm::vec3(worldTransform * glm::vec4(pt.x,  hPad, pt.y, 1.0f));
				outSegments.push_back({ bot, top });
			}
		}
	}

	void Renderer2D::DrawWireframeCylinder3D(const glm::mat4& worldTransform,
		float localRadius, float halfHeight, const glm::vec4& color,
		float thicknessPx, float outwardPadWorld, float depthBiasMeters, int entityID, int segments)
	{
		std::vector<WireframeSegment3D> segmentsList;
		BuildCylinderSilhouetteSegments(worldTransform, localRadius, halfHeight,
			s_Data.CameraPosition, s_Data.IsOrthographic, s_Data.CameraForward,
			outwardPadWorld, segments, segmentsList);
		for (const WireframeSegment3D& seg : segmentsList)
		{
			DrawThickLine3D(seg.A, seg.B, color, thicknessPx, entityID, depthBiasMeters);
		}
	}

	void Renderer2D::DrawRectCore(const glm::mat4& transform, const glm::vec4& color, int entityID)
	{
		WLD_TRACE_FUNCTION();
		glm::vec3 vertices[4];
		ComputeQuadPositions(transform, vertices);
		DrawLineCore(vertices[0], vertices[1], color, entityID);
		DrawLineCore(vertices[1], vertices[2], color, entityID);
		DrawLineCore(vertices[2], vertices[3], color, entityID);
		DrawLineCore(vertices[3], vertices[0], color, entityID);
	}

	void Renderer2D::DrawQuad(const glm::vec2& position, const glm::vec2& size, const glm::vec4& color)
	{
		DrawQuad(glm::vec3(position, 0.0f), size, color);
	}

	void Renderer2D::DrawQuad(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color)
	{
		DrawQuadCore(glm::translate(glm::mat4(1.0f), position) * glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f }),
			nullptr, color, nullptr, 1.0f, -1);
	}

	void Renderer2D::DrawQuad(const glm::vec2& position, const glm::vec2& size, const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor)
	{
		DrawQuad(glm::vec3(position, 0.0f), size, texture, tilingFactor);
	}

	void Renderer2D::DrawQuad(const glm::vec3& position, const glm::vec2& size, const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor)
	{
		DrawQuadCore(glm::translate(glm::mat4(1.0f), position) * glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f }),
			texture, glm::vec4(1.0f), nullptr, tilingFactor, -1);
	}
	void Renderer2D::DrawQuad(const glm::mat4& transform, const Rhi::Handle<Rhi::Texture>& texture,
		float tilingFactor, const glm::vec4& tintColor)
	{
		DrawQuadCore(transform, texture, tintColor, nullptr, tilingFactor, -1);
	}

	void Renderer2D::DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, float rotation, const glm::vec4& color)
	{
		DrawRotatedQuad(glm::vec3(position, 0.0f), size, rotation, color);
	}

	void Renderer2D::DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, float rotation, const glm::vec4& color)
	{
		WLD_TRACE_FUNCTION();
		glm::mat4 transform = glm::translate(glm::mat4(1.0f), position)
			* glm::rotate(glm::mat4(1.0f), rotation, { 0.0f, 0.0f, 1.0f })
			* glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });
		DrawQuadCore(transform, nullptr, color);
	}

	void Renderer2D::DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, float rotation,
		const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor, const glm::vec4& tintColor)
	{
		DrawRotatedQuad(glm::vec3(position, 0.0f), size, rotation, texture, tilingFactor, tintColor);
	}

	void Renderer2D::DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, float rotation,
		const Rhi::Handle<Rhi::Texture>& texture, float tilingFactor, const glm::vec4& tintColor)
	{
		WLD_TRACE_FUNCTION();
		glm::mat4 transform = glm::translate(glm::mat4(1.0f), position)
			* glm::rotate(glm::mat4(1.0f), rotation, { 0.0f, 0.0f, 1.0f })
			* glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });
		DrawQuadCore(transform, texture, tintColor, nullptr, tilingFactor, -1);
	}
	void Renderer2D::DrawRect(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color, float rotation)
	{
		WLD_TRACE_FUNCTION();
		glm::mat4 transform = glm::translate(glm::mat4(1.0f), position)
			* glm::rotate(glm::mat4(1.0f), rotation, { 0.0f, 0.0f, 1.0f })
			* glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });
		DrawRectCore(transform, color, -1);
	}

	Renderer2D::Statistics Renderer2D::GetStats()
	{
		return s_Data.Stats;
	}

	void Renderer2D::ResetStats()
	{
		memset(&s_Data.Stats, 0, sizeof(Statistics));
	}
}
