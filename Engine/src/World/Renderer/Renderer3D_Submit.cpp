#include "Renderer3D_Internal.h"

namespace World
{

using namespace Renderer3DDetail;

namespace Renderer3DDetail
{

State& GetState(){
			static State state;
			return state;
		}


Rhi::Handle<Rhi::Shader> CreateSolidShader(const char* path, const char* debugName, const char* vertexEntry, const char* pixelEntry){
			Rhi::ShaderDesc desc;
			desc.DebugName = debugName;
			desc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Vertex, path, vertexEntry, "vs_6_0"));
			desc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Fragment, path, pixelEntry, "ps_6_0"));
			return Renderer::GetDevice()->CreateShader(desc);
		}


Rhi::Handle<Rhi::Shader> TryCreateSolidShader(const char* path, const char* debugName, const char* vertexEntry, std::string* error, const char* pixelEntry){
			Rhi::ShaderDesc desc;
			desc.DebugName = debugName;
			Rhi::ShaderStageSource vertexStage;
			Rhi::ShaderStageSource pixelStage;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, path, vertexEntry, "vs_6_0",
				vertexStage, error))
				return nullptr;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, path, pixelEntry, "ps_6_0",
				pixelStage, error))
				return nullptr;
			desc.Stages.push_back(std::move(vertexStage));
			desc.Stages.push_back(std::move(pixelStage));
			Rhi::Handle<Rhi::Shader> shader = Renderer::GetDevice()->CreateShader(desc);
			if (!shader && error)
				*error = std::string("CreateShader failed for ") + path;
			return shader;
		}


MeshVertexLayout WithInstanceBinding(const MeshVertexLayout& layout){
			MeshVertexLayout result = layout;
			result.Bindings.push_back({ 1, sizeof(InstanceData), true });
			for (uint32_t index = 0; index < 6; ++index)
				result.Attributes.push_back({ 3 + index, 1, Rhi::Format::R32G32B32A32_SFLOAT, index * 16u });
			return result;
		}


bool CreateEnginePipelines(State& state, Rhi::FrontFace frontFace, Rhi::SampleCount sceneSamples, bool reload, EnginePipelineSet& out, std::string* error){
			const auto createShader = [reload, error](const char* path, const char* debugName,
				const char* vertexEntry, const char* pixelEntry = "PSMain") -> Rhi::Handle<Rhi::Shader>
			{
				if (!reload)
					return CreateSolidShader(path, debugName, vertexEntry, pixelEntry);
				return TryCreateSolidShader(path, debugName, vertexEntry, error, pixelEntry);
			};

			const MeshVertexLayout meshLayout = Mesh::MakeStandardLayout();
			Rhi::PipelineDesc pipelineDesc;
			pipelineDesc.Shader = createShader("assets/shaders/Renderer3D_Solid.slang", "Renderer3D-Solid", "VSMain");
			pipelineDesc.RenderPass = state.RenderPass;
			pipelineDesc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout(), state.ObjectLayout, state.MaterialLayout };
			pipelineDesc.VertexBindings = meshLayout.Bindings;
			pipelineDesc.VertexAttributes = meshLayout.Attributes;
			pipelineDesc.Topology = Rhi::PrimitiveTopology::TriangleList;
			pipelineDesc.Front = frontFace;
			pipelineDesc.Cull = Rhi::CullMode::Back;
			pipelineDesc.DepthStencil.DepthTest = true;
			pipelineDesc.DepthStencil.DepthWrite = true;
			pipelineDesc.DepthStencil.DepthCompare = Rhi::CompareOp::LessOrEqual;
			pipelineDesc.Samples = sceneSamples;
			// A transparent draw suppresses writes to the normal/roughness and
			// albedo targets. An empty blend list only resets attachment 0 on GL.
			// Restore every active MRT when returning to opaque, including cloth.
			pipelineDesc.Blends.resize(4); // HDR, entity, G-buffer, albedo

			Rhi::PipelineDesc instancedDesc = pipelineDesc;
			instancedDesc.Shader = createShader("assets/shaders/Renderer3D_Solid.slang",
				"Renderer3D-Solid-Instanced", "VSMainInstanced");
			const MeshVertexLayout instancedLayout = WithInstanceBinding(meshLayout);
			instancedDesc.VertexBindings = instancedLayout.Bindings;
			instancedDesc.VertexAttributes = instancedLayout.Attributes;
			instancedDesc.DebugName = "Renderer3D.SolidPipeline.Instanced";

			Rhi::PipelineDesc transparentDesc = pipelineDesc;
			transparentDesc.DepthStencil.DepthWrite = false;
			Rhi::BlendAttachmentState blend;
			blend.BlendEnable = true;
			blend.SrcColor = Rhi::BlendFactor::SrcAlpha;
			blend.DstColor = Rhi::BlendFactor::OneMinusSrcAlpha;
			blend.ColorOp = Rhi::BlendOp::Add;
			blend.SrcAlpha = Rhi::BlendFactor::One;
			blend.DstAlpha = Rhi::BlendFactor::OneMinusSrcAlpha;
			blend.AlphaOp = Rhi::BlendOp::Add;
			Rhi::BlendAttachmentState idBlend;
			idBlend.BlendEnable = false;
			Rhi::BlendAttachmentState gbufferBlend;
			gbufferBlend.BlendEnable = false;
			gbufferBlend.ColorWriteMask = 0;
			transparentDesc.Blends = { blend, idBlend, gbufferBlend, gbufferBlend };

			Rhi::PipelineDesc additiveDesc = transparentDesc;
			Rhi::BlendAttachmentState addBlend;
			addBlend.BlendEnable = true;
			addBlend.SrcColor = Rhi::BlendFactor::SrcAlpha;
			addBlend.DstColor = Rhi::BlendFactor::One;
			addBlend.ColorOp = Rhi::BlendOp::Add;
			addBlend.SrcAlpha = Rhi::BlendFactor::Zero;
			addBlend.DstAlpha = Rhi::BlendFactor::One;
			addBlend.AlphaOp = Rhi::BlendOp::Add;
			additiveDesc.Blends = { addBlend, idBlend, gbufferBlend, gbufferBlend };
			additiveDesc.DebugName = "Renderer3D.SolidPipeline.Additive";

			Rhi::PipelineDesc shadowPipelineDesc = pipelineDesc;
			shadowPipelineDesc.Shader = createShader("assets/shaders/Renderer3D_Shadow.slang",
				"Renderer3D-Shadow", "VSMain");
			shadowPipelineDesc.RenderPass = state.ShadowPass;
			shadowPipelineDesc.Samples = Rhi::SampleCount::Count1;
			shadowPipelineDesc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout(), state.ObjectLayout, state.MaterialLayout };
			shadowPipelineDesc.Blends = { Rhi::BlendAttachmentState {} };
			shadowPipelineDesc.Cull = Rhi::CullMode::Front;
			shadowPipelineDesc.DebugName = "Renderer3D.ShadowPipeline";

			Rhi::PipelineDesc instancedShadowDesc = shadowPipelineDesc;
			instancedShadowDesc.Shader = createShader("assets/shaders/Renderer3D_Shadow.slang",
				"Renderer3D-Shadow-Instanced", "VSMainInstanced");
			instancedShadowDesc.VertexBindings = instancedLayout.Bindings;
			instancedShadowDesc.VertexAttributes = instancedLayout.Attributes;
			instancedShadowDesc.DebugName = "Renderer3D.ShadowPipeline.Instanced";

			const MeshVertexLayout skinnedLayout = Mesh::MakeSkinnedLayout();
			Rhi::PipelineDesc skinnedDesc = pipelineDesc;
			skinnedDesc.Shader = createShader("assets/shaders/Renderer3D_Solid.slang",
				"Renderer3D-Solid-Skinned", "VSMainSkinned");
			skinnedDesc.VertexBindings = skinnedLayout.Bindings;
			skinnedDesc.VertexAttributes = skinnedLayout.Attributes;
			skinnedDesc.DebugName = "Renderer3D.SolidPipeline.Skinned";

			Rhi::PipelineDesc skinnedTransparentDesc = transparentDesc;
			skinnedTransparentDesc.Shader = skinnedDesc.Shader;
			skinnedTransparentDesc.VertexBindings = skinnedLayout.Bindings;
			skinnedTransparentDesc.VertexAttributes = skinnedLayout.Attributes;
			skinnedTransparentDesc.DebugName = "Renderer3D.SolidPipeline.SkinnedTransparent";

			Rhi::PipelineDesc skinnedAdditiveDesc = additiveDesc;
			skinnedAdditiveDesc.Shader = skinnedDesc.Shader;
			skinnedAdditiveDesc.VertexBindings = skinnedLayout.Bindings;
			skinnedAdditiveDesc.VertexAttributes = skinnedLayout.Attributes;
			skinnedAdditiveDesc.DebugName = "Renderer3D.SolidPipeline.SkinnedAdditive";

			Rhi::PipelineDesc skinnedShadowDesc = shadowPipelineDesc;
			skinnedShadowDesc.Shader = createShader("assets/shaders/Renderer3D_Shadow.slang",
				"Renderer3D-Shadow-Skinned", "VSMainSkinned");
			skinnedShadowDesc.VertexBindings = skinnedLayout.Bindings;
			skinnedShadowDesc.VertexAttributes = skinnedLayout.Attributes;
			skinnedShadowDesc.DebugName = "Renderer3D.ShadowPipeline.Skinned";

			if (!pipelineDesc.Shader || !instancedDesc.Shader || !shadowPipelineDesc.Shader
				|| !instancedShadowDesc.Shader || !skinnedDesc.Shader || !skinnedShadowDesc.Shader)
			{
				if (error && error->empty())
					*error = "engine shader unavailable (Renderer3D)";
				return false;
			}

			Rhi::PipelineDesc solidDsDesc = pipelineDesc;
			solidDsDesc.Cull = Rhi::CullMode::None;
			solidDsDesc.DebugName = "Renderer3D.SolidPipeline.DoubleSided";
			Rhi::PipelineDesc clothDesc = solidDsDesc;
			clothDesc.Shader = createShader("assets/shaders/Renderer3D_Solid.slang", "Renderer3D-Cloth", "VSMain", "PSCloth");
			clothDesc.DebugName = "Renderer3D.SolidPipeline.ClothOpaque";
			if (!clothDesc.Shader)
				return false;
			Rhi::PipelineDesc instancedDsDesc = instancedDesc;
			instancedDsDesc.Cull = Rhi::CullMode::None;
			instancedDsDesc.DebugName = "Renderer3D.SolidPipeline.InstancedDoubleSided";
			Rhi::PipelineDesc transparentDsDesc = transparentDesc;
			transparentDsDesc.Cull = Rhi::CullMode::None;
			transparentDsDesc.DebugName = "Renderer3D.SolidPipeline.TransparentDoubleSided";
			Rhi::PipelineDesc additiveDsDesc = additiveDesc;
			additiveDsDesc.Cull = Rhi::CullMode::None;
			additiveDsDesc.DebugName = "Renderer3D.SolidPipeline.AdditiveDoubleSided";
			Rhi::PipelineDesc shadowDsDesc = shadowPipelineDesc;
			shadowDsDesc.Cull = Rhi::CullMode::None;
			shadowDsDesc.DebugName = "Renderer3D.ShadowPipeline.DoubleSided";
			Rhi::PipelineDesc instancedShadowDsDesc = instancedShadowDesc;
			instancedShadowDsDesc.Cull = Rhi::CullMode::None;
			instancedShadowDsDesc.DebugName = "Renderer3D.ShadowPipeline.InstancedDoubleSided";
			Rhi::PipelineDesc skinnedDsDesc = skinnedDesc;
			skinnedDsDesc.Cull = Rhi::CullMode::None;
			skinnedDsDesc.DebugName = "Renderer3D.SolidPipeline.SkinnedDoubleSided";
			Rhi::PipelineDesc skinnedTransparentDsDesc = skinnedTransparentDesc;
			skinnedTransparentDsDesc.Cull = Rhi::CullMode::None;
			skinnedTransparentDsDesc.DebugName = "Renderer3D.SolidPipeline.SkinnedTransparentDoubleSided";
			Rhi::PipelineDesc skinnedAdditiveDsDesc = skinnedAdditiveDesc;
			skinnedAdditiveDsDesc.Cull = Rhi::CullMode::None;
			skinnedAdditiveDsDesc.DebugName = "Renderer3D.SolidPipeline.SkinnedAdditiveDoubleSided";
			Rhi::PipelineDesc skinnedShadowDsDesc = skinnedShadowDesc;
			skinnedShadowDsDesc.Cull = Rhi::CullMode::None;
			skinnedShadowDsDesc.DebugName = "Renderer3D.ShadowPipeline.SkinnedDoubleSided";

			out.Solid = Renderer::GetDevice()->CreatePipeline(pipelineDesc);
			out.SolidDoubleSided = Renderer::GetDevice()->CreatePipeline(solidDsDesc);
			out.ClothOpaque = Renderer::GetDevice()->CreatePipeline(clothDesc);
			out.Instanced = Renderer::GetDevice()->CreatePipeline(instancedDesc);
			out.InstancedDoubleSided = Renderer::GetDevice()->CreatePipeline(instancedDsDesc);
			out.Transparent = Renderer::GetDevice()->CreatePipeline(transparentDesc);
			out.TransparentDoubleSided = Renderer::GetDevice()->CreatePipeline(transparentDsDesc);
			out.Additive = Renderer::GetDevice()->CreatePipeline(additiveDesc);
			out.AdditiveDoubleSided = Renderer::GetDevice()->CreatePipeline(additiveDsDesc);
			out.Shadow = Renderer::GetDevice()->CreatePipeline(shadowPipelineDesc);
			out.ShadowDoubleSided = Renderer::GetDevice()->CreatePipeline(shadowDsDesc);
			out.InstancedShadow = Renderer::GetDevice()->CreatePipeline(instancedShadowDesc);
			out.InstancedShadowDoubleSided = Renderer::GetDevice()->CreatePipeline(instancedShadowDsDesc);
			out.Skinned = Renderer::GetDevice()->CreatePipeline(skinnedDesc);
			out.SkinnedDoubleSided = Renderer::GetDevice()->CreatePipeline(skinnedDsDesc);
			out.SkinnedTransparent = Renderer::GetDevice()->CreatePipeline(skinnedTransparentDesc);
			out.SkinnedTransparentDoubleSided = Renderer::GetDevice()->CreatePipeline(skinnedTransparentDsDesc);
			out.SkinnedAdditive = Renderer::GetDevice()->CreatePipeline(skinnedAdditiveDesc);
			out.SkinnedAdditiveDoubleSided = Renderer::GetDevice()->CreatePipeline(skinnedAdditiveDsDesc);
			out.SkinnedShadow = Renderer::GetDevice()->CreatePipeline(skinnedShadowDesc);
			out.SkinnedShadowDoubleSided = Renderer::GetDevice()->CreatePipeline(skinnedShadowDsDesc);
			if (state.VelocityPass && state.VelocityCameraLayout)
			{
				Rhi::PipelineDesc velDesc = pipelineDesc;
				velDesc.Shader = createShader("assets/shaders/Renderer3D_Velocity.slang", "Renderer3D-Velocity", "VSMain");
				velDesc.RenderPass = state.VelocityPass;
				velDesc.Samples = Rhi::SampleCount::Count1;
				velDesc.DescriptorSetLayouts = { state.VelocityCameraLayout, state.ObjectLayout };
				velDesc.Blends = { Rhi::BlendAttachmentState {} };
				velDesc.DepthStencil.DepthTest = true;
				velDesc.DepthStencil.DepthWrite = false;
				velDesc.DepthStencil.DepthCompare = Rhi::CompareOp::LessOrEqual;
				velDesc.DebugName = "Renderer3D.VelocityPipeline";
				if (velDesc.Shader)
				{
					out.Velocity = Renderer::GetDevice()->CreatePipeline(velDesc);
					Rhi::PipelineDesc clothDesc = velDesc;
					clothDesc.Cull = Rhi::CullMode::None;
					clothDesc.DebugName = "Renderer3D.VelocityPipeline.Cloth";
					out.VelocityCloth = Renderer::GetDevice()->CreatePipeline(clothDesc);
					if (!out.VelocityCloth)
						WLD_CORE_ERROR("[cloth] Double-sided motion pipeline creation failed");
				}

				Rhi::PipelineDesc velSkinDesc = velDesc;
				velSkinDesc.Shader = createShader("assets/shaders/Renderer3D_Velocity.slang", "Renderer3D-Velocity-Skinned", "VSMainSkinned");
				velSkinDesc.VertexBindings = skinnedLayout.Bindings;
				velSkinDesc.VertexAttributes = skinnedLayout.Attributes;
				velSkinDesc.DebugName = "Renderer3D.VelocityPipeline.Skinned";
				if (velSkinDesc.Shader)
					out.VelocitySkinned = Renderer::GetDevice()->CreatePipeline(velSkinDesc);
			}
			if (!out.Solid || !out.SolidDoubleSided || !out.ClothOpaque || !out.Instanced || !out.InstancedDoubleSided
				|| !out.Transparent || !out.TransparentDoubleSided || !out.Additive || !out.AdditiveDoubleSided
				|| !out.Shadow || !out.ShadowDoubleSided
				|| !out.InstancedShadow || !out.InstancedShadowDoubleSided || !out.Skinned || !out.SkinnedDoubleSided
				|| !out.SkinnedTransparent || !out.SkinnedTransparentDoubleSided
				|| !out.SkinnedAdditive || !out.SkinnedAdditiveDoubleSided
				|| !out.SkinnedShadow || !out.SkinnedShadowDoubleSided)
			{
				if (error && error->empty())
					*error = "pipeline creation failed (Renderer3D)";
				return false;
			}
			return true;
		}

}

uint32_t Renderer3D::SubmitMeshletIndirect(const Ref<Mesh>& mesh, const Ref<Material>& material,
	const glm::vec4& baseColor, const glm::mat4& transform,
	const Rhi::Handle<Rhi::Buffer>& indirectArgsBuffer, uint32_t drawCount,
	int32_t entityId, bool multiDrawIndirect)
{
	State& state = GetState();
	if (!mesh || !state.CommandBuffer || !state.Pipeline || !indirectArgsBuffer || drawCount == 0u)
	{
		state.NextDraw = {};
		return UINT32_MAX;
	}
	if (state.ObjectIndex >= kObjectsPerFrame)
	{
		state.Stats.DroppedObjects++;
		state.NextDraw = {};
		return UINT32_MAX;
	}

	EnsureMeshBuffersFor(state, mesh);
	const auto cached = state.MeshCache.find(mesh.get());
	if (cached == state.MeshCache.end() || !cached->second.VertexBuffer || !cached->second.IndexBuffer)
	{
		state.NextDraw = {};
		return UINT32_MAX;
	}

	const MaterialDesc* desc = material ? &material->GetDesc() : nullptr;
	const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
	const uint32_t index = state.ObjectIndex++;

	SurfaceDrawState surface;
	if (desc)
	{
		const SurfacePipelineVariant surfVar = (desc->BlendMode == MaterialBlendMode::Additive)
			? SurfacePipelineVariant::Additive
			: (desc->BlendMode == MaterialBlendMode::Transparent
				? SurfacePipelineVariant::Transparent : SurfacePipelineVariant::Solid);
		surface = PrepareSurfaceDraw(state, material, surfVar, slot);
	}

	const Rhi::Handle<Rhi::Pipeline>* pipeline = &state.Pipeline;
	ObjectUniforms uniforms;
	uniforms.Model = transform;
	uniforms.PrevModel = (state.NextDraw.Active && state.NextDraw.HasPrevModel)
		? state.NextDraw.PrevModel : transform;
	uniforms.EntityId = { entityId, 0, 0, 0 };
	const uint8_t lodFade = state.NextDraw.Active ? state.NextDraw.LodFadeByte : 0u;
	FillMaterialObjectUniforms(uniforms, desc, &baseColor, cached->second, false, lodFade, false, 0.0f);
	if (!desc)
	{
		uniforms.MetallicRoughness.y = 0.25f;
		if (baseColor.a < 0.999f)
			pipeline = &state.TransparentPipeline;
	}
	state.NextDraw = {};
	WriteObjectUniformsEx(state, slot, index, uniforms,
		state.ObjectUniformBuffers[slot][index], state.ObjectSets[slot][index],
		state.DefaultPaletteBuffer, surface.ParamBuffer, &cached->second, nullptr);

	Rhi::Handle<Rhi::DescriptorSet> materialSet;
	if (desc)
	{
		if (surface.Active)
		{
			pipeline = &surface.Pipeline;
			materialSet = surface.SurfaceSet;
		}
		else
		{
			materialSet = MaterialSetFor(state, material, slot);
			if (desc->BlendMode == MaterialBlendMode::Additive)
				pipeline = (desc->DoubleSided && state.AdditivePipelineDoubleSided)
					? &state.AdditivePipelineDoubleSided : &state.AdditivePipeline;
			else if (desc->BlendMode == MaterialBlendMode::Transparent)
				pipeline = (desc->DoubleSided && state.TransparentPipelineDoubleSided)
					? &state.TransparentPipelineDoubleSided : &state.TransparentPipeline;
			else if (desc->DoubleSided && state.PipelineDoubleSided)
				pipeline = &state.PipelineDoubleSided;
		}
	}

	state.CommandBuffer->BindPipeline(*pipeline);
	state.CommandBuffer->BindDescriptorSet(state.ObjectSets[slot][index], 1);
	if (materialSet)
		state.CommandBuffer->BindDescriptorSet(materialSet, 2);
	else if (state.DefaultMaterialSets[slot % Renderer::FramesInFlight])
		state.CommandBuffer->BindDescriptorSet(state.DefaultMaterialSets[slot % Renderer::FramesInFlight], 2);
	state.CommandBuffer->BindVertexBuffer(0, cached->second.VertexBuffer);
	state.CommandBuffer->BindIndexBuffer(cached->second.IndexBuffer);
	if (multiDrawIndirect || drawCount == 1u)
	{
		state.CommandBuffer->DrawIndexedIndirect(indirectArgsBuffer, 0, drawCount, 20u);
		state.Stats.DrawCalls++;
	}
	else
	{
		for (uint32_t c = 0; c < drawCount; ++c)
		{
			state.CommandBuffer->DrawIndexedIndirect(
				indirectArgsBuffer, static_cast<uint64_t>(c) * 20ull, 1u, 20u);
			state.Stats.DrawCalls++;
		}
	}
	state.Stats.Triangles += cached->second.IndexCount / 3u;
	return index;
}
}
