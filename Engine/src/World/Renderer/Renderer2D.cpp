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

namespace World
{
	Rhi::Handle<Rhi::CommandBuffer> Renderer2D::s_CurrentCommandBuffer = nullptr;

	namespace
	{
		constexpr uint32_t MaxQuads = 20000;
		constexpr uint32_t MaxCircles = 20000;
		constexpr uint32_t MaxLines = 10000;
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

		template <typename Vertex>
		struct Batch
		{
			Rhi::Handle<Rhi::Pipeline> Pipeline;
			Rhi::Handle<Rhi::Buffer> VertexBuffer;
			Rhi::Handle<Rhi::Buffer> IndexBuffer;
			Vertex* Base = nullptr;
			Vertex* Ptr = nullptr;
			uint32_t IndexCount = 0;
		};

		struct Renderer2DData
		{
			Batch<QuadVertex> Quads;
			Batch<QuadVertex> QuadsAdditive;
			Batch<QuadVertex> NavMeshQuads;
			Batch<CircleVertex> Circles;
			Batch<LineVertex> Lines;

			Rhi::Handle<Rhi::Sampler> Sampler;
			Rhi::Handle<Rhi::DescriptorSet> TextureDescriptorSet;
			Rhi::Handle<Rhi::DescriptorSetLayout> TextureLayout;
			std::array<Rhi::Handle<Rhi::Texture>, MaxTextureSlots> Textures;
			std::array<Rhi::Handle<Rhi::Texture>, MaxTextureSlots> SourceTextures;
			uint32_t TextureSlotIndex = 1;
			std::array<Rhi::Handle<Rhi::Buffer>, Renderer::FramesInFlight> Light2DBuffers;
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
			Rhi::BufferDesc vertexDesc;
			vertexDesc.Size = static_cast<uint64_t>(maxVertices) * sizeof(Vertex);
			vertexDesc.Usage = Rhi::BufferUsageVertex;
			vertexDesc.Memory = Rhi::MemoryHint::HostVisible;
			batch.VertexBuffer = Renderer::GetDevice()->CreateBuffer(vertexDesc);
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
		s_Data.TextureDescriptorSet =
			Renderer::GetDevice()->CreateDescriptorSet(
				s_Data.TextureLayout);

		Rhi::BufferDesc light2DDesc;
		light2DDesc.Size = sizeof(Lighting2D::Light2DUniforms);
		light2DDesc.Usage = Rhi::BufferUsageUniform;
		light2DDesc.Memory = Rhi::MemoryHint::HostVisible;
		light2DDesc.DebugName = "Renderer2D.Light2DUBO";
		s_Data.CurrentLight2D = Lighting2D::Light2DUniforms{};
		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
		{
			s_Data.Light2DBuffers[slot] = Renderer::GetDevice()->CreateBuffer(light2DDesc);
			if (s_Data.Light2DBuffers[slot])
				s_Data.Light2DBuffers[slot]->SetData(&s_Data.CurrentLight2D, sizeof(Lighting2D::Light2DUniforms), 0);
		}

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
		s_Data.SourceTextures[0] = nullptr;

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
		if (!lineShader)
		{
			if (error) *error = reason.empty() ? std::string("shader compilation failed") : reason;
			return 0;
		}

		const BatchSpec& quadSpec = QuadBatchSpec();
		const BatchSpec& circleSpec = CircleBatchSpec();
		const BatchSpec& lineSpec = LineBatchSpec();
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
		if (!quadPipeline || !quadAdditivePipeline || !navmeshPipeline || !circlePipeline || !linePipeline)
		{
			if (error) *error = "pipeline creation failed (Renderer2D)";
			return 0;
		}

		const Rhi::Handle<Rhi::Pipeline> oldQuad = s_Data.Quads.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldQuadAdd = s_Data.QuadsAdditive.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldNavmesh = s_Data.NavMeshQuads.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldCircle = s_Data.Circles.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldLine = s_Data.Lines.Pipeline;
		s_Data.Quads.Pipeline = quadPipeline;
		s_Data.QuadsAdditive.Pipeline = quadAdditivePipeline;
		s_Data.NavMeshQuads.Pipeline = navmeshPipeline;
		s_Data.Circles.Pipeline = circlePipeline;
		s_Data.Lines.Pipeline = linePipeline;
		Renderer::QueueRelease([oldQuad, oldQuadAdd, oldNavmesh, oldCircle, oldLine]() {});
		return 3;
	}

	void Renderer2D::Shutdown()
	{
		WLD_TRACE_FUNCTION();
		s_CurrentCommandBuffer = nullptr;

		const auto release = [](auto& batch)
		{
			batch.Pipeline = nullptr;
			batch.VertexBuffer = nullptr;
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

		s_Data.Sampler = nullptr;
		s_RenderPass = nullptr;
		s_Data.TextureDescriptorSet = nullptr;
		s_Data.TextureLayout = nullptr;
		s_Data.Textures.fill(nullptr);
		s_Data.SourceTextures.fill(nullptr);
		s_Data.Light2DBuffers.fill(nullptr);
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

		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		if (s_Data.Light2DBuffers[slot])
			s_Data.Light2DBuffers[slot]->SetData(&s_Data.CurrentLight2D, sizeof(Lighting2D::Light2DUniforms), 0);
	}

	void Renderer2D::BeginScene(const Camera&, const glm::mat4&, Rhi::Handle<Rhi::CommandBuffer> commandBuffer)
	{
		WLD_TRACE_FUNCTION();
		s_CurrentCommandBuffer = commandBuffer;
		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		if (s_Data.Light2DBuffers[slot])
			s_Data.Light2DBuffers[slot]->SetData(&s_Data.CurrentLight2D, sizeof(Lighting2D::Light2DUniforms), 0);
	}

	void Renderer2D::EndScene()
	{
		WLD_TRACE_FUNCTION();
		Flush();
		s_CurrentCommandBuffer = nullptr;
		s_Data.CurrentLight2D = Lighting2D::Light2DUniforms{};
	}

	void Renderer2D::StartBatch()
	{
		s_Data.TextureSlotIndex = 1;
		ResetBatch(s_Data.Quads);
		ResetBatch(s_Data.QuadsAdditive);
		ResetBatch(s_Data.NavMeshQuads);
		ResetBatch(s_Data.Circles);
		ResetBatch(s_Data.Lines);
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

		std::vector<Rhi::DescriptorWrite> writes;
		writes.reserve(s_Data.TextureSlotIndex + 1);
		for (uint32_t i = 0; i < s_Data.TextureSlotIndex; ++i)
		{
			Rhi::DescriptorWrite write;
			write.Binding = 1;
			write.ArrayIndex = i;
			write.Type = Rhi::DescriptorType::CombinedImageSampler;
			write.Texture = s_Data.Textures[i];
			write.Sampler = s_Data.Sampler;
			writes.push_back(write);
		}
		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		if (s_Data.Light2DBuffers[slot])
		{
			Rhi::DescriptorWrite lightWrite;
			lightWrite.Binding = 4;
			lightWrite.ArrayIndex = 0;
			lightWrite.Type = Rhi::DescriptorType::UniformBuffer;
			lightWrite.Buffer = s_Data.Light2DBuffers[slot];
			lightWrite.BufferOffset = 0;
			lightWrite.BufferRange = sizeof(Lighting2D::Light2DUniforms);
			writes.push_back(lightWrite);
		}
		s_Data.TextureDescriptorSet->Update(writes);

		auto flushBatch = [&](auto& batch)
		{
			if (batch.Ptr == batch.Base)
				return;
			const uint64_t size = static_cast<uint64_t>(
				reinterpret_cast<uint8_t*>(batch.Ptr) - reinterpret_cast<uint8_t*>(batch.Base));
			batch.VertexBuffer->SetData(batch.Base, size, 0);
			s_CurrentCommandBuffer->BindPipeline(batch.Pipeline);
			s_CurrentCommandBuffer->BindDescriptorSet(s_Data.TextureDescriptorSet, 1);
			s_CurrentCommandBuffer->BindVertexBuffer(0, batch.VertexBuffer);
			s_CurrentCommandBuffer->BindIndexBuffer(batch.IndexBuffer);
			s_CurrentCommandBuffer->DrawIndexed(batch.IndexCount);
			s_Data.Stats.DrawCalls++;
		};

		flushBatch(s_Data.Lines);
		flushBatch(s_Data.Quads);
		flushBatch(s_Data.QuadsAdditive);
		flushBatch(s_Data.NavMeshQuads);
		flushBatch(s_Data.Circles);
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
				if (s_Data.SourceTextures[i].get() == tex.get())
					return static_cast<float>(i);
			}
			if (s_Data.TextureSlotIndex >= MaxTextureSlots)
				NextBatch();
			const float idx = static_cast<float>(s_Data.TextureSlotIndex);
			s_Data.Textures[s_Data.TextureSlotIndex] = tex;
			s_Data.SourceTextures[s_Data.TextureSlotIndex] = tex;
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

	void Renderer2D::DrawRectCore(const glm::mat4& transform, const glm::vec4& color, int entityID)
	{
		WLD_TRACE_FUNCTION();
		glm::vec3 vertices[4];
		ComputeQuadPositions(transform, vertices);
		for (uint32_t i = 0; i < 4; i++)
			vertices[i].z = 0.0f;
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
