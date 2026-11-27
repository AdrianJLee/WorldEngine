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


Rhi::Handle<Rhi::Shader> CreateSolidShader(const char* path, const char* debugName, const char* vertexEntry ){
			Rhi::ShaderDesc desc;
			desc.DebugName = debugName;
			desc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Vertex, path, vertexEntry, "vs_6_0"));
			desc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Fragment, path, "PSMain", "ps_6_0"));
			return Renderer::GetDevice()->CreateShader(desc);
		}


Rhi::Handle<Rhi::Shader> TryCreateSolidShader(const char* path, const char* debugName, const char* vertexEntry, std::string* error){
			Rhi::ShaderDesc desc;
			desc.DebugName = debugName;
			Rhi::ShaderStageSource vertexStage;
			Rhi::ShaderStageSource pixelStage;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, path, vertexEntry, "vs_6_0",
				vertexStage, error))
				return nullptr;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, path, "PSMain", "ps_6_0",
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
				const char* vertexEntry) -> Rhi::Handle<Rhi::Shader>
			{
				if (!reload)
					return CreateSolidShader(path, debugName, vertexEntry);
				return TryCreateSolidShader(path, debugName, vertexEntry, error);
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
			Rhi::PipelineDesc instancedDsDesc = instancedDesc;
			instancedDsDesc.Cull = Rhi::CullMode::None;
			instancedDsDesc.DebugName = "Renderer3D.SolidPipeline.InstancedDoubleSided";
			Rhi::PipelineDesc transparentDsDesc = transparentDesc;
			transparentDsDesc.Cull = Rhi::CullMode::None;
			transparentDsDesc.DebugName = "Renderer3D.SolidPipeline.TransparentDoubleSided";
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
			Rhi::PipelineDesc skinnedShadowDsDesc = skinnedShadowDesc;
			skinnedShadowDsDesc.Cull = Rhi::CullMode::None;
			skinnedShadowDsDesc.DebugName = "Renderer3D.ShadowPipeline.SkinnedDoubleSided";

			out.Solid = Renderer::GetDevice()->CreatePipeline(pipelineDesc);
			out.SolidDoubleSided = Renderer::GetDevice()->CreatePipeline(solidDsDesc);
			out.Instanced = Renderer::GetDevice()->CreatePipeline(instancedDesc);
			out.InstancedDoubleSided = Renderer::GetDevice()->CreatePipeline(instancedDsDesc);
			out.Transparent = Renderer::GetDevice()->CreatePipeline(transparentDesc);
			out.TransparentDoubleSided = Renderer::GetDevice()->CreatePipeline(transparentDsDesc);
			out.Shadow = Renderer::GetDevice()->CreatePipeline(shadowPipelineDesc);
			out.ShadowDoubleSided = Renderer::GetDevice()->CreatePipeline(shadowDsDesc);
			out.InstancedShadow = Renderer::GetDevice()->CreatePipeline(instancedShadowDesc);
			out.InstancedShadowDoubleSided = Renderer::GetDevice()->CreatePipeline(instancedShadowDsDesc);
			out.Skinned = Renderer::GetDevice()->CreatePipeline(skinnedDesc);
			out.SkinnedDoubleSided = Renderer::GetDevice()->CreatePipeline(skinnedDsDesc);
			out.SkinnedTransparent = Renderer::GetDevice()->CreatePipeline(skinnedTransparentDesc);
			out.SkinnedTransparentDoubleSided = Renderer::GetDevice()->CreatePipeline(skinnedTransparentDsDesc);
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
					out.Velocity = Renderer::GetDevice()->CreatePipeline(velDesc);

				Rhi::PipelineDesc velSkinDesc = velDesc;
				velSkinDesc.Shader = createShader("assets/shaders/Renderer3D_Velocity.slang", "Renderer3D-Velocity-Skinned", "VSMainSkinned");
				velSkinDesc.VertexBindings = skinnedLayout.Bindings;
				velSkinDesc.VertexAttributes = skinnedLayout.Attributes;
				velSkinDesc.DebugName = "Renderer3D.VelocityPipeline.Skinned";
				if (velSkinDesc.Shader)
					out.VelocitySkinned = Renderer::GetDevice()->CreatePipeline(velSkinDesc);
			}
			if (!out.Solid || !out.SolidDoubleSided || !out.Instanced || !out.InstancedDoubleSided
				|| !out.Transparent || !out.TransparentDoubleSided || !out.Shadow || !out.ShadowDoubleSided
				|| !out.InstancedShadow || !out.InstancedShadowDoubleSided || !out.Skinned || !out.SkinnedDoubleSided
				|| !out.SkinnedTransparent || !out.SkinnedTransparentDoubleSided || !out.SkinnedShadow || !out.SkinnedShadowDoubleSided)
			{
				if (error && error->empty())
					*error = "pipeline creation failed (Renderer3D)";
				return false;
			}
			return true;
		}

}
}
