#include "World/Renderer/MaterialSurfaceRuntime.h"

#include "World/Renderer/MaterialSurfaceRuntimeInternal.h"

#include "World/Core/Log.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Renderer.h"

#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace World
{
	namespace
	{
		struct SurfacePipelineEntry
		{
			size_t Version = 0;
			Rhi::Handle<Rhi::Pipeline> Pipelines[kSurfacePipelineVariantCount];
			Rhi::Handle<Rhi::Pipeline> PipelinesDoubleSided[kSurfacePipelineVariantCount];
			MaterialParamLayout Params;
		};

		std::mutex s_Mutex;
		std::unordered_map<std::string, SurfacePipelineEntry> s_Entries;
		size_t s_PublishCount = 0;
		SurfacePipelineEnvironment s_Environment;

		const char* EntryPointForVariant(SurfacePipelineVariant variant)
		{
			switch (variant)
			{
				case SurfacePipelineVariant::Solid: return "VSMain";
				case SurfacePipelineVariant::Transparent: return "VSMain";
				case SurfacePipelineVariant::Additive: return "VSMain";
				case SurfacePipelineVariant::Instanced: return "VSMainInstanced";
				case SurfacePipelineVariant::Skinned: return "VSMainSkinned";
				default: return nullptr;
			}
		}

		const char* VariantName(SurfacePipelineVariant variant)
		{
			switch (variant)
			{
				case SurfacePipelineVariant::Solid: return "solid";
				case SurfacePipelineVariant::Transparent: return "transparent";
				case SurfacePipelineVariant::Additive: return "additive";
				case SurfacePipelineVariant::Instanced: return "instanced";
				case SurfacePipelineVariant::Skinned: return "skinned";
				default: return "unknown";
			}
		}

		const MeshVertexLayout& LayoutForVariant(const SurfacePipelineEnvironment& environment,
			SurfacePipelineVariant variant)
		{
			switch (variant)
			{
				case SurfacePipelineVariant::Instanced: return environment.InstancedLayout;
				case SurfacePipelineVariant::Skinned: return environment.SkinnedLayout;
				default: return environment.SolidLayout;
			}
		}

		bool HasVertexEntry(const SurfaceArtifact& artifact, const std::string& entryPoint)
		{
			const SurfaceVertexStage* stage = artifact.FindVertexStage(entryPoint.c_str());
			return stage != nullptr && !stage->Bytecode.empty();
		}

		const char* ArtifactBackendForCurrentDevice()
		{
			return Renderer::GetAPI() == RendererAPI::API::Vulkan ? "vulkan-spirv" : "opengl-spirv";
		}

		bool SpirvLooksValid(const std::vector<uint8_t>& bytes)
		{
			if (bytes.size() < 20 || (bytes.size() % 4) != 0)
				return false;
			uint32_t magic = 0;
			std::memcpy(&magic, bytes.data(), sizeof(magic));
			return magic == 0x07230203u;
		}

		bool SpirvModuleFitsGlSpirv(const std::vector<uint8_t>& bytes, std::string* reason)
		{
			if (!SpirvLooksValid(bytes))
			{
				if (reason)
					*reason = "not a SPIR-V module (bad magic or not 32-bit aligned)";
				return false;
			}
			uint32_t version = 0;
			std::memcpy(&version, bytes.data() + 4, sizeof(version));
			if (version != 0x00010000u)
			{
				if (reason)
				{
					std::ostringstream text;
					text << "SPIR-V version word 0x" << std::hex << version
						<< " is not 1.0 (ARB_gl_spirv needs SPIR-V 1.0)";
					*reason = text.str();
				}
				return false;
			}
			const size_t words = bytes.size() / 4;
			for (size_t offset = 5; offset < words;)
			{
				uint32_t word = 0;
				std::memcpy(&word, bytes.data() + offset * 4, sizeof(word));
				const uint32_t wordCount = word >> 16;
				if (wordCount == 0)
					break;
				if ((word & 0xFFFFu) == 26u)
				{
					if (reason)
						*reason = "module declares OpTypeSampler (separate sampler); GL needs the combined "
							"`Sampler2D` form";
					return false;
				}
				offset += wordCount;
			}
			return true;
		}

		//
		bool ReflectArtifactLayout(const std::string& key, const SurfaceArtifact& artifact,
			MaterialParamLayout* out, std::string* error)
		{
			std::string reflectionJson;
			const std::string reflectionPath = MaterialSurfaceCompiler::ReflectionPath(artifact);
			if (!reflectionPath.empty())
			{
				std::ifstream stream(reflectionPath, std::ios::binary);
				if (stream)
				{
					std::ostringstream buffer;
					buffer << stream.rdbuf();
					reflectionJson = buffer.str();
				}
			}

			std::string cookedLogical;
			if (reflectionJson.empty() && !key.empty() && key.find('#') == std::string::npos)
			{
				cookedLogical = MaterialLibrary::SurfaceReflectionLogicalPath(key,
					artifact.Backend == "opengl-spirv");
				if (!MaterialIO::ReadFileText(cookedLogical, reflectionJson))
					reflectionJson.clear();
			}
			if (reflectionJson.empty())
			{
				if (error)
				{
					*error = "surface artifact has no Slang reflection JSON (-reflection-json); "
						"cannot reflect parameter layout (compiler cache: '"
						+ (reflectionPath.empty() ? std::string("<none>") : reflectionPath)
						+ "', cooked: '"
						+ (cookedLogical.empty() ? std::string("<none>") : cookedLogical) + "')";
				}
				return false;
			}
			return ReflectParamLayoutFromReflectionJson(reflectionJson, artifact.Bytecode, out, error);
		}

		Rhi::Handle<Rhi::Pipeline> CreateVariantPipeline(const SurfacePipelineEnvironment& environment,
			const SurfaceArtifact& artifact, SurfacePipelineVariant variant, bool doubleSided = false)
		{
			const char* entryPoint = EntryPointForVariant(variant);
			if (!entryPoint)
				return nullptr;
			const SurfaceVertexStage* vertexStage = artifact.FindVertexStage(entryPoint);
			if (!vertexStage || vertexStage->Bytecode.empty() || artifact.Bytecode.empty())
				return nullptr;

			Rhi::ShaderDesc shaderDesc;
			shaderDesc.DebugName = std::string("SurfaceMaterial-") + entryPoint;
			Rhi::ShaderStageSource vertex;
			vertex.Stage = Rhi::ShaderStage::Vertex;
			vertex.EntryPoint = vertexStage->EntryPoint;
			vertex.SpirV = vertexStage->Bytecode;
			Rhi::ShaderStageSource fragment;
			fragment.Stage = Rhi::ShaderStage::Fragment;
			fragment.EntryPoint = artifact.EntryPoint.empty() ? "PSMain" : artifact.EntryPoint;
			fragment.SpirV = artifact.Bytecode;
			shaderDesc.Stages = { std::move(vertex), std::move(fragment) };
			const Rhi::Handle<Rhi::Shader> shader = Renderer::GetDevice()->CreateShader(shaderDesc);
			if (!shader)
				return nullptr;

			const MeshVertexLayout& layout = LayoutForVariant(environment, variant);
			Rhi::PipelineDesc desc;
			desc.Shader = shader;
			desc.RenderPass = environment.RenderPass;
			desc.DescriptorSetLayouts = {
				environment.GlobalLayout,
				environment.ObjectLayout,
				environment.SurfaceMaterialLayout,
			};
			desc.VertexBindings = layout.Bindings;
			desc.VertexAttributes = layout.Attributes;
			desc.Topology = Rhi::PrimitiveTopology::TriangleList;
			desc.Cull = doubleSided ? Rhi::CullMode::None : Rhi::CullMode::Back;
			desc.Front = environment.Front;
			desc.Samples = environment.Samples;
			desc.DepthStencil.DepthTest = true;
			const bool isTranslucent = variant == SurfacePipelineVariant::Transparent
				|| variant == SurfacePipelineVariant::Additive;
			desc.DepthStencil.DepthWrite = !isTranslucent;
			desc.DepthStencil.DepthCompare = Rhi::CompareOp::LessOrEqual;
			if (isTranslucent)
			{
				Rhi::BlendAttachmentState blend;
				blend.BlendEnable = true;
				if (variant == SurfacePipelineVariant::Additive)
				{
					blend.SrcColor = Rhi::BlendFactor::SrcAlpha;
					blend.DstColor = Rhi::BlendFactor::One;
					blend.ColorOp = Rhi::BlendOp::Add;
					blend.SrcAlpha = Rhi::BlendFactor::Zero;
					blend.DstAlpha = Rhi::BlendFactor::One;
					blend.AlphaOp = Rhi::BlendOp::Add;
				}
				else
				{
					blend.SrcColor = Rhi::BlendFactor::SrcAlpha;
					blend.DstColor = Rhi::BlendFactor::OneMinusSrcAlpha;
					blend.ColorOp = Rhi::BlendOp::Add;
					blend.SrcAlpha = Rhi::BlendFactor::One;
					blend.DstAlpha = Rhi::BlendFactor::OneMinusSrcAlpha;
					blend.AlphaOp = Rhi::BlendOp::Add;
				}
				Rhi::BlendAttachmentState idBlend;
				idBlend.BlendEnable = false;
				Rhi::BlendAttachmentState gbufferBlend;
				gbufferBlend.BlendEnable = false;
				gbufferBlend.ColorWriteMask = 0;
				desc.Blends = { blend, idBlend, gbufferBlend, gbufferBlend };
			}
			desc.DebugName = std::string("SurfaceMaterial.") + VariantName(variant) + (doubleSided ? ".DoubleSided" : "");
			return Renderer::GetDevice()->CreatePipeline(desc);
		}
	}

	void RegisterSurfacePipelineEnvironment(const SurfacePipelineEnvironment& environment)
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		s_Environment = environment;
	}

	void ClearSurfacePipelineEnvironment()
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		s_Environment = SurfacePipelineEnvironment {};
	}

	size_t SurfacePublishedVersion(const std::string& key)
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		const auto found = s_Entries.find(key);
		return found == s_Entries.end() ? 0 : found->second.Version;
	}

	bool FetchSurfacePipeline(const std::string& key, SurfacePipelineVariant variant,
		Rhi::Handle<Rhi::Pipeline>* out, bool doubleSided)
	{
		if (!out)
			return false;
		const size_t index = static_cast<size_t>(variant);
		if (index >= kSurfacePipelineVariantCount)
			return false;
		std::lock_guard<std::mutex> lock(s_Mutex);
		const auto found = s_Entries.find(key);
		if (found == s_Entries.end())
			return false;
		*out = (doubleSided && found->second.PipelinesDoubleSided[index])
			? found->second.PipelinesDoubleSided[index]
			: found->second.Pipelines[index];
		return *out != nullptr;
	}

	bool FetchSurfaceParamLayout(const std::string& key, MaterialParamLayout* out)
	{
		if (!out)
			return false;
		std::lock_guard<std::mutex> lock(s_Mutex);
		const auto found = s_Entries.find(key);
		if (found == s_Entries.end())
			return false;
		*out = found->second.Params;
		return true;
	}

	MaterialSurfaceRuntime::InstallResult MaterialSurfaceRuntime::Install(const std::string& key,
		const SurfaceArtifact& artifact)
	{
		InstallResult result;
		if (key.empty())
		{
			result.Error = "surface key is empty";
			return result;
		}
		if (artifact.Bytecode.empty())
		{
			result.Error = "surface artifact has no pixel bytecode";
			return result;
		}
		const Rhi::Handle<Rhi::Device> device = Renderer::GetDevice();
		if (!device)
		{
			result.Error = "no RHI device";
			return result;
		}
		const std::string deviceBackend = Renderer::GetBackendName();
		const std::string expectedBackend = ArtifactBackendForCurrentDevice();
		if (artifact.Backend != expectedBackend)
		{
			result.Error = "surface artifact targets '" + artifact.Backend
				+ "' but the current device backend '" + deviceBackend + "' needs '" + expectedBackend
				+ "'; recompile the material shader for this backend (GL uses <stage>_5_0+spirv_1_0, "
				"Vulkan uses <stage>_6_0)";
			return result;
		}
		if (expectedBackend == "opengl-spirv")
		{
			if (!device->GetCapabilities().SpirVShaderModules)
			{
				result.Error = "GL_SPIRV capability missing (need GL 4.6 core + GL_ARB_gl_spirv and a "
					"live device): surface SPIR-V modules cannot be ingested; switch to the Vulkan "
					"backend or update the GL driver";
				return result;
			}
			std::string reason;
			if (!SpirvModuleFitsGlSpirv(artifact.Bytecode, &reason))
			{
				result.Error = "surface pixel stage cannot be ingested by GL: " + reason;
				return result;
			}
			for (const SurfaceVertexStage& stage : artifact.VertexStages)
			{
				if (stage.Bytecode.empty())
					continue;
				if (!SpirvModuleFitsGlSpirv(stage.Bytecode, &reason))
				{
					result.Error = "surface vertex stage '" + stage.EntryPoint
						+ "' cannot be ingested by GL: " + reason;
					return result;
				}
			}
		}

		SurfacePipelineEnvironment environment;
		{
			std::lock_guard<std::mutex> lock(s_Mutex);
			environment = s_Environment;
		}
		if (!environment.Valid || !environment.RenderPass || !environment.ObjectLayout
			|| !environment.SurfaceMaterialLayout || !environment.GlobalLayout)
		{
			result.Error = "surface pipeline environment is not registered "
				"(Renderer3D::Init must run before Install)";
			return result;
		}
		if (!HasVertexEntry(artifact, "VSMain"))
		{
			result.Error = "surface artifact has no VSMain vertex stage (solid pipeline is required)";
			return result;
		}

		MaterialParamLayout params;
		std::string reflectError;
		if (!ReflectArtifactLayout(key, artifact, &params, &reflectError))
		{
			result.Error = "cannot reflect material parameter layout: " + reflectError;
			return result;
		}

		SurfacePipelineEntry next;
		next.Params = params;
		try
		{
			for (size_t index = 0; index < kSurfacePipelineVariantCount; ++index)
			{
				const SurfacePipelineVariant variant = static_cast<SurfacePipelineVariant>(index);
				const Rhi::Handle<Rhi::Pipeline> pipeline = CreateVariantPipeline(environment, artifact,
					variant, /*doubleSided*/ false);
				if (pipeline)
				{
					next.Pipelines[index] = pipeline;
					next.PipelinesDoubleSided[index] = CreateVariantPipeline(environment, artifact,
						variant, /*doubleSided*/ true);
					++result.Pipelines;
				}
				else if (variant == SurfacePipelineVariant::Solid)
				{
					result.Success = false;
					result.Pipelines = 0;
					result.Error = "failed to create the solid surface pipeline for key '" + key + "'";
					return result;
				}
			}
		}
		catch (const std::exception& error)
		{
			result.Success = false;
			result.Pipelines = 0;
			result.Error = std::string("surface pipeline creation threw: ") + error.what();
			return result;
		}

		{
			std::lock_guard<std::mutex> lock(s_Mutex);
			const auto existing = s_Entries.find(key);
			next.Version = existing != s_Entries.end() ? existing->second.Version + 1 : 1;
			result.ReplacedExisting = existing != s_Entries.end();
			if (existing != s_Entries.end())
			{
				for (const Rhi::Handle<Rhi::Pipeline>& pipeline : existing->second.Pipelines)
				{
					if (!pipeline)
						continue;
					Renderer::QueueRelease([pipeline]() { /* Handle is released here. */ });
				}
				for (const Rhi::Handle<Rhi::Pipeline>& pipeline : existing->second.PipelinesDoubleSided)
				{
					if (!pipeline)
						continue;
					Renderer::QueueRelease([pipeline]() { /* Handle is released here. */ });
				}
			}
			s_Entries[key] = std::move(next);
			++s_PublishCount;
		}
		result.Success = true;
		return result;
	}

	bool MaterialSurfaceRuntime::Uninstall(const std::string& key)
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		const auto found = s_Entries.find(key);
		if (found == s_Entries.end())
			return false;
		const SurfacePipelineEntry removed = std::move(found->second);
		s_Entries.erase(found);
		for (const Rhi::Handle<Rhi::Pipeline>& pipeline : removed.Pipelines)
		{
			if (!pipeline)
				continue;
			Renderer::QueueRelease([pipeline]() { /* Handle is released here. */ });
		}
		for (const Rhi::Handle<Rhi::Pipeline>& pipeline : removed.PipelinesDoubleSided)
		{
			if (!pipeline)
				continue;
			Renderer::QueueRelease([pipeline]() { /* Handle is released here. */ });
		}
		return true;
	}

	bool MaterialSurfaceRuntime::HasPipeline(const std::string& key)
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		const auto found = s_Entries.find(key);
		if (found == s_Entries.end())
			return false;
		return found->second.Pipelines[static_cast<size_t>(SurfacePipelineVariant::Solid)] != nullptr;
	}

	size_t MaterialSurfaceRuntime::PublishedVersion(const std::string& key)
	{
		return SurfacePublishedVersion(key);
	}

	size_t MaterialSurfaceRuntime::InstalledKeyCount()
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		return s_Entries.size();
	}

	size_t MaterialSurfaceRuntime::PublishCount()
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		return s_PublishCount;
	}

	void MaterialSurfaceRuntime::Shutdown()
	{
		std::lock_guard<std::mutex> lock(s_Mutex);
		s_Entries.clear();
	}
}
