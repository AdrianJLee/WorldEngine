#include "wldpch.h"

#include "World/Renderer/MaterialLibrary.h"
#include "World/Core/AssetId.h"

#include "World/Core/Application.h"
#include "World/Core/EngineHostMode.h"
#include "World/Core/Log.h"
#include "World/Profiling/ProfilingMacros.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/MaterialSurfaceRuntime.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/Renderer.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <unordered_set>

namespace World
{
	namespace
	{
		template<class Visitor>
		void VisitMaterialTextures(const Material& material, Visitor&& visit)
		{
			const auto& d = material.GetDesc();
			for (const auto* path : {&d.AlbedoTexture, &d.NormalTexture, &d.MetallicRoughnessTexture,
				&d.OcclusionTexture, &d.EmissiveTexture, &d.HeightTexture, &d.WrinkleNormalTexture})
				if (!path->empty()) visit(*path);
			for (const auto& decl : material.Params())
				if (IsTextureParamType(decl.Type))
				{
					const auto path = material.ResolvedParamValue(decl.Name);
					if (!path.empty()) visit(path);
				}
		}

		std::filesystem::path ResolveMaterialDiskPath(const std::string& path)
		{
			std::error_code ec;
			std::string norm = path;
			for (char& ch : norm)
			{
				if (ch == '\\')
					ch = '/';
			}
			std::string engineSubpath;
			if (norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0)
				engineSubpath = norm.substr(15);
			else if (norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0)
				engineSubpath = norm.substr(7);

			if (!engineSubpath.empty())
			{
				const std::filesystem::path engCand = World::Paths::EngineContentRoot() / engineSubpath;
				if (std::filesystem::exists(engCand, ec))
					return engCand;
				return {};
			}

			const std::filesystem::path candidate = World::Paths::AssetRoot() / path;
			if (std::filesystem::exists(candidate, ec))
				return candidate;
			if (!World::Paths::EngineContentRoot().empty())
			{
				const std::filesystem::path engFallback = World::Paths::EngineContentRoot() / norm;
				if (std::filesystem::exists(engFallback, ec))
					return engFallback;
			}
			return {};
		}

		std::vector<std::filesystem::path> ShaderIncludeRoots(const std::string& shaderLogicalPath)
		{
			std::vector<std::filesystem::path> roots;
			const auto add = [&roots](const std::filesystem::path& candidate)
			{
				if (candidate.empty())
					return;
				std::error_code ec;
				if (!std::filesystem::is_directory(candidate, ec))
					return;
				const std::filesystem::path absolute = std::filesystem::absolute(candidate, ec);
				if (ec || absolute.empty())
					return;
				const std::filesystem::path normalized = absolute.lexically_normal();
				if (std::find(roots.begin(), roots.end(), normalized) == roots.end())
					roots.push_back(normalized);
			};
			const std::filesystem::path shaderFile(shaderLogicalPath);
			add((shaderFile.is_absolute() ? shaderFile : World::Paths::AssetRoot() / shaderFile).parent_path());
			add(World::Paths::AssetRoot() / "shaders");
			return roots;
		}

		bool ReadShaderReloadSource(const std::string& shaderPath, std::string& out)
		{
			std::vector<uint8_t> bytes;
			if (ReadAssetBytes(shaderPath, bytes))
			{
				out.assign(bytes.begin(), bytes.end());
				return true;
			}
			std::ifstream stream(std::filesystem::path(shaderPath), std::ios::binary);
			if (!stream)
				return false;
			out.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
			return true;
		}

		std::filesystem::file_time_type FileWriteTime(const std::string& path)
		{
			std::error_code ec;
			const std::filesystem::path target = ResolveMaterialDiskPath(path);
			if (target.empty())
				return std::filesystem::file_time_type::min();
			const auto time = std::filesystem::last_write_time(target, ec);
			return ec ? std::filesystem::file_time_type::min() : time;
		}

		bool AssetHotReloadEnabled()
		{
			const char* value = std::getenv("WLD_ASSET_HOTRELOAD");
			return !(value && *value && std::string(value) == "0");
		}

		bool AssetHotReloadTraceEnabled()
		{
			const char* value = std::getenv("WLD_ASSET_HOTRELOAD_TRACE");
			return value && *value && std::string(value) != "0";
		}

		void PrintHotReloadTrace(const char* format, const std::string& path)
		{
			if (AssetHotReloadTraceEnabled())
				WLD_CORE_INFO("[asset-hot-reload] {0} {1}", format, path);
		}

		struct ShaderParamTable
		{
			std::vector<MaterialParamDecl> Decls;
			std::string Warning;
		};

		ShaderParamTable LoadShaderParamTable(const std::string& shaderPath)
		{
			ShaderParamTable result;
			if (shaderPath.empty())
				return result;
			std::vector<std::string> warnings;
			std::string source;
			if (!MaterialIO::ReadFileText(shaderPath, source))
			{
				warnings.push_back("shader '" + shaderPath
					+ "' could not be read: parameter defaults unavailable (overrides in the .wmat are kept)");
			}
			else
			{
				std::string parseError;
				if (!ParseMaterialParams(source, &result.Decls, &parseError))
				{
					result.Decls.clear();
					warnings.push_back("shader '" + shaderPath + "' annotation parameter table parse failed: " + parseError);
				}
			}
			for (size_t index = 0; index < warnings.size(); ++index)
			{
				if (index)
					result.Warning += "; ";
				result.Warning += warnings[index];
			}
			return result;
		}

		//
		bool ReadLogicalBytes(const std::string& logical, std::vector<uint8_t>* out)
		{
			if (!out)
				return false;
			std::string bytes;
			if (!MaterialIO::ReadFileText(logical, bytes) || bytes.empty())
				return false;
			out->assign(bytes.begin(), bytes.end());
			return true;
		}

		const char* CookedSurfaceBackendName()
		{
			return Renderer::GetAPI() == RendererAPI::API::Vulkan ? "vulkan-spirv" : "opengl-spirv";
		}
	}

	MaterialLibrary& MaterialLibrary::Get()
	{
		static MaterialLibrary* instance = new MaterialLibrary();
		return *instance;
	}

	MaterialLibrary::~MaterialLibrary()
	{
		if (m_AsyncPollFuture.valid())
			m_AsyncPollFuture.wait();
	}

	void MaterialLibrary::Shutdown()
	{
		MaterialLibrary& library = Get();
		if (library.m_AsyncPollFuture.valid())
			library.m_AsyncPollFuture.wait();
		library.m_AsyncPollRunning = false;
		library.m_AsyncPollAccum = 0.0;
		library.m_AsyncMaterialWatch.Clear();
		library.m_AsyncTextureWatch.Clear();
		library.m_AsyncShaderWatch.Clear();
		library.m_Cache.clear();
		library.m_Warnings.clear();
		library.m_ResolvingStack.clear();
		library.m_MaterialWatch.Clear();
		library.m_TextureWatch.Clear();
		library.m_ShaderWatch.Clear();
		library.m_ShaderDepCache.clear();
		library.m_CachedShaderMaterialDir.clear();
		library.m_CachedShaderDependencyRoot.clear();
		library.m_CachedWantedMaterials.clear();
		library.m_CachedWantedTextures.clear();
		library.m_CachedWantedShaders.clear();
		library.m_LastWatchSignature = 0;
		library.m_HasWatchState = false;
		library.m_LastSyncWatchSignature = 0;
		library.m_HasSyncWatchState = false;
		library.m_LastAsyncWatchSignature = 0;
		library.m_HasAsyncWatchState = false;
	}

	std::string MaterialLibrary::NormalizePath(const std::string& path)
	{
		return MaterialIO::NormalizePath(path);
	}

	MaterialLibrary::Resolution MaterialLibrary::Resolve(const std::string& rawKey)
	{
		Resolution result;
		const std::string key = NormalizePath(rawKey);
		if (key.empty())
		{
			result.Error = "Path is empty";
			return result;
		}
		const auto cached = m_Cache.find(key);
		if (cached != m_Cache.end())
		{
			result.Instance = cached->second;
			result.Warning = GetLoadWarning(key);
			return result;
		}

		const auto onStack = std::find(m_ResolvingStack.begin(), m_ResolvingStack.end(), key);
		if (onStack != m_ResolvingStack.end())
		{
			std::string chain;
			for (auto it = onStack; it != m_ResolvingStack.end(); ++it)
				chain.append(*it).append(" -> ");
			chain.append(key);
			result.Error = "Material parent cycle detected: " + chain;
			result.ChainError = true;
			return result;
		}
		if (m_ResolvingStack.size() > kMaxParentDepth)
		{
			std::string chain;
			for (const std::string& entry : m_ResolvingStack)
				chain.append(entry).append(" -> ");
			chain.append(key);
			result.Error = "Material parent chain exceeds " + std::to_string(kMaxParentDepth) + " levels: " + chain;
			result.ChainError = true;
			return result;
		}

		std::string text;
		if (!MaterialIO::ReadFileText(key, text))
		{
			result.Error = "Material file not found " + key;
			return result;
		}

		MaterialDocument document;
		std::string parseError;
		const MaterialLoadResult parsed = MaterialIO::ParseDocument(text, document, &parseError);
		if (!parsed.Success)
		{
			result.Error = parsed.Error;
			return result;
		}

		Ref<Material> parent;
		std::string parentError;
		{
			struct StackGuard
			{
				explicit StackGuard(std::vector<std::string>& stack) : Stack(stack) {}
				~StackGuard() { if (!Stack.empty()) Stack.pop_back(); }
				std::vector<std::string>& Stack;
			};
			m_ResolvingStack.push_back(key);
			const StackGuard guard(m_ResolvingStack);
			if (!document.ParentPath.empty())
			{
				Resolution parentResult = Resolve(document.ParentPath);
				if (parentResult.ChainError)
				{
					result.Error = parentResult.Error;
					result.ChainError = true;
					return result;
				}
				if (parentResult.Instance)
					parent = parentResult.Instance;
				else
					parentError = parentResult.Error;
			}
		}

		MaterialDesc desc = MaterialIO::MergeDocument(document, parent ? &parent->GetDesc() : nullptr);
		{
			const bool isEngineKey = key.rfind("engine/", 0) == 0 || key.rfind("Engine/", 0) == 0;
			std::error_code ec;
			const bool hasVfs = Application::HasInstance();
			const bool inEngineDisk = !World::Paths::EngineContentRoot().empty()
				&& std::filesystem::exists(World::Paths::EngineContentRoot() / key, ec);
			const bool inEngineVfs = hasVfs
				&& !Application::Get().GetContext().Vfs().Exists(key)
				&& Application::Get().GetContext().Vfs().Exists("engine/" + key);
			const bool resolvedFromEngine = isEngineKey
				|| (!std::filesystem::exists(World::Paths::AssetRoot() / key, ec)
					&& (inEngineDisk || inEngineVfs));
			if (resolvedFromEngine && (!World::Paths::EngineContentRoot().empty() || hasVfs))
			{
				const auto normalizeEngineTex = [&ec, hasVfs](std::string& texPath)
				{
					if (texPath.empty())
						return;
					std::replace(texPath.begin(), texPath.end(), '\\', '/');
					if (texPath.rfind("engine/", 0) == 0 || texPath.rfind("Engine/", 0) == 0)
						return;
					const bool onAssetDisk = std::filesystem::exists(World::Paths::AssetRoot() / texPath, ec);
					const bool onEngineDisk = !World::Paths::EngineContentRoot().empty()
						&& std::filesystem::exists(World::Paths::EngineContentRoot() / texPath, ec);
					const bool inEngineTexVfs = hasVfs
						&& !Application::Get().GetContext().Vfs().Exists(texPath)
						&& Application::Get().GetContext().Vfs().Exists("engine/" + texPath);
					if (!onAssetDisk && (onEngineDisk || inEngineTexVfs))
					{
						texPath = "engine/" + texPath;
					}
				};
				normalizeEngineTex(desc.AlbedoTexture);
				normalizeEngineTex(desc.NormalTexture);
				normalizeEngineTex(desc.MetallicRoughnessTexture);
				normalizeEngineTex(desc.OcclusionTexture);
				normalizeEngineTex(desc.EmissiveTexture);
				normalizeEngineTex(desc.HeightTexture);
			}
		}
		Ref<Material> material(new Material(desc, key));
		material->m_ParentPath = document.ParentPath;
		material->m_Overrides = document.Overridden;
		material->m_HasShaderOverride = document.HasShader;
		material->m_ParamOverrides = document.Params;
		material->m_ParamBindings = document.ParamBindings;
		material->m_Identity = document.Identity;
		material->m_FormatVersion = document.FormatVersion;
		material->m_SourceText = std::make_shared<const std::string>(std::move(text));
		material->m_Parent = parent;
		material->m_ParentWarning = parentError;
		material->m_FileTime = FileWriteTime(key);
		RefreshParams(*material);
		m_Cache.emplace(key, material);

		std::string warning = parsed.Error;
		if (!parentError.empty())
		{
			if (!warning.empty())
				warning.append("; ");
			warning.append("Parent '").append(document.ParentPath).append("' is unavailable: ")
				.append(parentError).append("; falling back to the engine default");
			WLD_CORE_WARN("[material] '{0}': parent '{1}' unavailable ({2}), falling back to engine default",
				key, document.ParentPath, parentError);
		}
		if (!material->m_ShaderWarning.empty())
		{
			if (!warning.empty())
				warning.append("; ");
			warning.append(material->m_ShaderWarning);
			WLD_CORE_WARN("[material] '{0}':{1}", key, material->m_ShaderWarning);
		}
		for (const std::string& paramWarning : material->m_ParamWarnings)
		{
			if (!warning.empty())
				warning.append("; ");
			warning.append(paramWarning);
			WLD_CORE_WARN("[material] '{0}':{1}", key, paramWarning);
		}
		if (warning.empty())
			m_Warnings.erase(key);
		else
			m_Warnings[key] = warning;

		result.Instance = material;
		result.Warning = warning;
		return result;
	}

	void MaterialLibrary::AdoptResolved(Material& target, const Material& source)
	{
		const bool valuesChanged = !(target.m_Desc == source.m_Desc)
			|| target.m_ParamOverrides != source.m_ParamOverrides || target.m_ParamBindings != source.m_ParamBindings
			|| target.m_Overrides != source.m_Overrides || target.m_HasShaderOverride != source.m_HasShaderOverride
			|| target.m_ParentPath != source.m_ParentPath || target.m_Parent != source.m_Parent
			|| target.m_Identity != source.m_Identity || target.m_FormatVersion != source.m_FormatVersion
			|| target.m_ShaderWarning != source.m_ShaderWarning;
		target.m_SourceText = source.m_SourceText;
		target.m_FormatVersion = source.m_FormatVersion;
		target.m_Desc = source.m_Desc;
		target.m_ParentPath = source.m_ParentPath;
		target.m_Overrides = source.m_Overrides;
		target.m_HasShaderOverride = source.m_HasShaderOverride;
		target.m_ParamOverrides = source.m_ParamOverrides;
		target.m_ParamBindings = source.m_ParamBindings;
		target.m_ParamDecls = source.m_ParamDecls;
		target.m_ParamWarnings = source.m_ParamWarnings;
		if (source.m_Identity.IsValid())
			target.m_Identity = source.m_Identity;
		target.m_ShaderWarning = source.m_ShaderWarning;
		target.m_Parent = source.m_Parent;
		target.m_ParentWarning = source.m_ParentWarning;
		target.m_FileTime = source.m_FileTime;
		target.m_Dirty = false;
		if (valuesChanged)
			target.BumpRevision();
	}

	void MaterialLibrary::RefreshParams(Material& material)
	{
		if (material.m_HasShaderOverride)
		{
			const ShaderParamTable table = LoadShaderParamTable(material.GetDesc().ShaderPath);
			material.m_ParamDecls = table.Decls;
			material.m_ShaderWarning = table.Warning;
		}
		else if (const Ref<Material>& parent = material.ResolvedParent())
		{
			material.m_ParamDecls = parent->Params();
			material.m_ShaderWarning = parent->ShaderWarning();
		}
		else
		{
			material.m_ParamDecls.clear();
			material.m_ShaderWarning.clear();
		}
		material.RecomputeParamWarnings();
		EnsureCookedSurfacePipeline(material);
	}

	bool MaterialLibrary::CookedSurfaceConsumptionEnabled()
	{
		const char* value = std::getenv("WLD_SURFACE_COOKED");
		return !(value && *value && std::string(value) == "0");
	}

	std::string MaterialLibrary::SurfaceArtifactBasePath(const std::string& shaderPath)
	{
		// `shaders/glass.slang` → `shaders/surface/shaders/glass`
		std::string normalized = NormalizePath(shaderPath);
		const size_t slash = normalized.find_last_of('/');
		const size_t dot = normalized.find_last_of('.');
		if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
			normalized.erase(dot);
		return "shaders/surface/" + normalized;
	}

	std::string MaterialLibrary::SurfaceArtifactLogicalPath(const std::string& shaderPath,
		const std::string& entryPoint, bool glTarget)
	{
		return SurfaceArtifactBasePath(shaderPath) + "." + entryPoint
			+ (glTarget ? ".gl.spv" : ".spv");
	}

	std::string MaterialLibrary::SurfaceReflectionLogicalPath(const std::string& shaderPath, bool glTarget)
	{
		return SurfaceArtifactBasePath(shaderPath) + ".PSMain"
			+ (glTarget ? ".gl" : "") + ".reflection.json";
	}

	MaterialLibrary::SurfaceInstallReport MaterialLibrary::EnsureCookedSurfacePipeline(const Material& material)
	{
		SurfaceInstallReport report;
		const std::string key = material.SurfaceKey();
		report.Key = key;
		if (key.empty() || key.find('#') != std::string::npos)
			return report;
		if (!CookedSurfaceConsumptionEnabled())
		{
			report.Error = "cooked surface consumption disabled (WLD_SURFACE_COOKED=0)";
			return report;
		}

		const bool glTarget = Renderer::GetAPI() != RendererAPI::API::Vulkan;
		report.Backend = CookedSurfaceBackendName();

		if (MaterialSurfaceRuntime::PublishedVersion(key) != 0)
		{
			report.AlreadyPublished = true;
			report.Installed = true;
			m_CookedSurfaceAttempted.insert(key);
			return report;
		}
		if (m_CookedSurfaceAttempted.count(key) != 0)
			return report;

		SurfaceArtifact artifact;
		artifact.Backend = report.Backend;
		artifact.EntryPoint = "PSMain";
		const auto readModule = [&](const char* entry, std::vector<uint8_t>& bytes)
		{
			const std::string logical = SurfaceArtifactLogicalPath(key, entry, glTarget);
			if (ReadLogicalBytes(logical, &bytes)) return true;
			report.Error = "missing cooked surface module '" + logical + "' for '" + key
				+ "' (" + report.Backend + "); re-run --cook to rebuild the package";
			// Source-only editor projects do not have a cooked PSMain. Once
			// present, every matching stage must come from the same package.
			if (EngineEnvironment::IsPackaged() || !artifact.Bytecode.empty())
			{
				WLD_CORE_ERROR("[surface] {0}", report.Error);
				m_CookedSurfaceAttempted.insert(key);
			}
			return false;
		};
		if (!readModule("PSMain", artifact.Bytecode) || !readModule(kSurfaceShadowEntryPoint, artifact.ShadowBytecode))
			return report;

		std::string reflectionJson;
		if (!MaterialIO::ReadFileText(SurfaceReflectionLogicalPath(key, glTarget), reflectionJson)
			|| reflectionJson.empty())
		{
			report.Error = "cooked surface artifacts for '" + key
				+ "' have no reflection JSON ('" + SurfaceReflectionLogicalPath(key, glTarget)
				+ "'); the package is incomplete (re-run --cook)";
			WLD_CORE_ERROR("[surface] {0}", report.Error);
			m_CookedSurfaceAttempted.insert(key);
			return report;
		}

		for (const char* entryPoint : { "VSMain", "VSMainInstanced", "VSMainSkinned" })
		{
			std::vector<uint8_t> bytecode;
			if (!readModule(entryPoint, bytecode))
				return report;
			artifact.VertexStages.push_back(SurfaceVertexStage { entryPoint, std::move(bytecode) });
		}

		report.CookedArtifacts = true;
		report.VertexStages = artifact.VertexStages.size();
		const MaterialSurfaceRuntime::InstallResult install =
			MaterialSurfaceRuntime::Install(key, artifact);
		if (!install.Success)
		{
			report.Error = install.Error;
			WLD_CORE_WARN("[surface] cooked pipeline install failed: key='{0}' backend={1}: {2}",
				key, report.Backend, install.Error);
			if (EngineEnvironment::IsPackaged() && Renderer::GetDevice())
				m_CookedSurfaceAttempted.insert(key);
			return report;
		}

		report.Installed = true;
		report.Pipelines = install.Pipelines;
		m_CookedSurfaceAttempted.insert(key);
		WLD_CORE_INFO("[surface] cooked install ok: key='{0}' backend={1} pipelines={2} vertexStages={3} "
			"materialSurfaceToolInvocations={4}",
			key, report.Backend, install.Pipelines, artifact.VertexStages.size(),
			MaterialSurfaceCompiler::ToolInvocationCount());
		return report;
	}

	Ref<Material> MaterialLibrary::Load(PathId path, std::string* error)
	{
		if (!path.IsValid())
		{
			if (error) *error = "path is empty";
			return nullptr;
		}
		return Load(StringPool::Get().PathOf(path), error);
	}
	Ref<Material> MaterialLibrary::Load(const std::string& path, std::string* error)
	{
		Resolution resolution = Resolve(path);
		if (!resolution.Instance)
		{
			if (error) *error = resolution.Error;
			return nullptr;
		}
		if (error) *error = resolution.Warning;
		return resolution.Instance;
	}

	Ref<Material> MaterialLibrary::CreateDefault(const std::string& name)
	{
		MaterialDesc desc;
		desc.Name = name;
		Ref<Material> material(new Material(desc, std::string()));
		material->m_Overrides.Set(MaterialField::Name);
		material->m_Identity = GenerateAssetId();
		material->MarkDirty(true);
		return material;
	}

	Ref<Material> MaterialLibrary::CreateInstance(const std::string& parentPath,
		const std::string& name, std::string* error)
	{
		const std::string key = NormalizePath(parentPath);
		Ref<Material> parent;
		std::string warning;
		if (!key.empty())
		{
			Resolution parentResult = Resolve(key);
			if (parentResult.ChainError)
			{
				if (error) *error = parentResult.Error;
				return nullptr;
			}
			parent = parentResult.Instance;
			if (parent)
			{
				warning = parentResult.Warning;
			}
			else
			{
				warning = "Parent '";
				warning.append(key).append("' is unavailable: ").append(parentResult.Error)
					.append("; falling back to the engine default");
				WLD_CORE_WARN("[material] Parent of new instance '{0}' unavailable ({1}), falling back to engine default",
					key, parentResult.Error);
			}
		}

		MaterialDesc desc = parent ? parent->GetDesc() : MaterialIO::DefaultMaterialDesc();
		MaterialFieldSet overrides;
		if (!name.empty())
		{
			desc.Name = name;
			overrides.Set(MaterialField::Name);
		}

		Ref<Material> material(new Material(desc, std::string()));
		material->m_ParentPath = key;
		material->m_Overrides = overrides;
		material->m_Parent = parent;
		material->m_ParentWarning = parent ? std::string() : warning;
		material->m_Identity = GenerateAssetId();
		RefreshParams(*material);
		material->MarkDirty(true);
		if (error) *error = warning;
		return material;
	}

	Ref<Material> MaterialLibrary::LoadIndependent(const std::string& path, std::string* error)
	{
		MaterialLibrary isolated;
		return isolated.Load(path, error);
	}

	static bool IsProjectMaterialPath(const std::string& key)
	{
		if (key.size() <= 5 || key.find(':') != std::string::npos || key.find('\0') != std::string::npos)
			return false;
		const auto logical = std::filesystem::u8path(key);
		if (logical.has_root_path() || *logical.begin() == ".." || logical != logical.lexically_normal())
			return false;
		auto folded = key;
		std::transform(folded.begin(), folded.end(), folded.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return folded.rfind("engine/", 0) != 0 && folded.compare(folded.size() - 5, 5, ".wmat") == 0;
	}

	Ref<Material> MaterialLibrary::CloneAfterMove(const Material& source, const std::string& path)
	{
		const auto key = NormalizePath(path);
		if (source.GetPath().empty() || !IsProjectMaterialPath(key)) return {};
		auto copy = source.CloneForEditing();
		copy->SetPath(key);
		return copy;
	}

	Ref<Material> MaterialLibrary::CreateCopy(const Material& source, const std::string& name)
	{
		auto copy = CreateDefault(name);
		copy->m_Desc = source.GetDesc();
		if (!name.empty()) copy->m_Desc.Name = name;
		copy->m_Overrides = MaterialFieldSet::Everything();
		copy->m_HasShaderOverride = !source.ShaderPath().empty();
		copy->m_ParamOverrides = source.ParamOverrides();
		copy->m_ParamBindings = source.m_ParamBindings;
		// Flatten the effective custom parameters too, including inherited
		// textures and explicit empty values. Keep unknown local keys recoverable.
		RefreshParams(*copy);
		for (const auto& decl : source.Params())
		{
			const auto* owner = source.ParamOwner(decl.Name);
			if (owner && owner != &source)
				copy->SetParamOverride(decl.Name, source.ResolvedParamValue(decl.Name));
		}
		return copy;
	}

	Ref<Material> MaterialLibrary::CreateVariant(const Material& source, const Ref<Material>& savedParent,
		const std::string& name, std::string* error)
	{
		if (!savedParent || savedParent->GetPath().empty() || !savedParent->m_SourceText || savedParent->IsDirty())
		{
			if (error) *error = "Save the source material before creating a variant";
			return {};
		}
		auto child = CreateDefault(name);
		child->m_ParentPath = savedParent->GetPath();
		child->m_Parent = savedParent;
		child->m_Desc = savedParent->GetDesc();
		child->m_Overrides = {};
		MaterialDesc desired = source.GetDesc();
		if (!name.empty()) desired.Name = name;
		child->SetDesc(desired);
		if (!name.empty()) child->OverrideField(MaterialField::Name);
		// A newly pinned inherited value is intentional even if numerically
		// equal. The source's existing authored bits must not be cloned.
		for (size_t i = 0; i < kMaterialFieldCount; ++i)
		{
			const auto field = static_cast<MaterialField>(i);
			if (source.HasOverride(field) && !savedParent->HasOverride(field))
				child->OverrideField(field);
		}
		RefreshParams(*child);
		for (const auto& decl : source.Params())
		{
			const auto& key = decl.Name;
			const auto desiredValue = source.ResolvedParamValue(key);
			std::string desiredText, inheritedText;
			const bool equal = NormalizeParamValue(decl.Type, desiredValue, &desiredText, nullptr)
				&& NormalizeParamValue(decl.Type, child->ResolvedParamValue(key), &inheritedText, nullptr)
				&& desiredText == inheritedText;
			if (!equal || (source.HasParamOverride(key) && !savedParent->HasParamOverride(key)))
				child->SetParamOverride(key, desiredValue);
		}
		for (const auto& item : source.ParamOverrides())
		{
			if (source.ParamOwner(item.Name) == &source) continue;
			const auto* inherited = savedParent->FindParamOverride(item.Name);
			const auto original = source.m_ParamBindings.find(item.Name);
			const auto baseline = savedParent->m_ParamBindings.find(item.Name);
			if (!inherited || item.Value != *inherited || (original != source.m_ParamBindings.end()
				&& (baseline == savedParent->m_ParamBindings.end() || !(original->second == baseline->second))))
			{
				child->SetParamOverride(item.Name, item.Value);
				if (original != source.m_ParamBindings.end()) child->m_ParamBindings[item.Name] = original->second;
			}
		}
		child->RecomputeParamWarnings();
		return child;
	}

	bool MaterialLibrary::SaveChecked(const Ref<Material>& material, const std::string& path,
		const std::string* expectedBytes, std::string* error)
	{
		namespace fs = std::filesystem;
		const auto fail = [error](const std::string& reason) {
			if (error) *error = reason;
			return false;
		};
		if (error) error->clear();
		const std::string key = NormalizePath(path);
		if (!material || !IsProjectMaterialPath(key))
			return fail("A project-relative .wmat path is required");
		const auto logical = fs::u8path(key);
		if (expectedBytes && key != material->GetPath())
			return fail("The save target does not match the open document");
		if (!expectedBytes && !material->GetPath().empty())
			return fail("Create a new copy or variant before saving to a new path");
		std::error_code ec;
		const auto root = fs::weakly_canonical(Paths::AssetRoot(), ec);
		if (ec || root.empty()) return fail("Cannot resolve the project content root");
		const auto target = root / logical;
		const auto canonical = fs::weakly_canonical(target, ec);
		const auto relative = canonical.lexically_relative(root);
		if (ec || relative.empty() || *relative.begin() == ".." || canonical != target)
			return fail("Material target escapes the content root or uses an alias: " + key);

		const auto readBytes = [](const fs::path& file, std::string& value) {
			std::ifstream stream(file, std::ios::binary);
			if (!stream) return false;
			value.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
			return !stream.bad();
		};
		const auto checkVersions = [&]() {
			std::string disk;
			if (expectedBytes)
			{
				if (!readBytes(target, disk) || *expectedBytes != disk)
					return fail("Material changed on disk. Reload it or save a copy: " + key);
				MaterialDocument old;
				if (!MaterialIO::ParseDocument(disk, old, nullptr).Success || old.Identity != material->Identity())
					return fail("Material identity changed: " + key);
			}
			else if (fs::exists(target, ec) || ec)
				return fail("The destination exists or is inaccessible: " + key);
			size_t depth = 0;
			for (auto layer = material; layer; layer = layer->ResolvedParent())
			{
				if (layer->IsParentMissing() || depth++ > kMaxParentDepth)
					return fail("Missing parent or maximum material depth exceeded: " + layer->ParentPath());
				if (layer == material) continue;
				const auto& parentKey = layer->GetPath();
				if (parentKey == key || (expectedBytes && fs::equivalent(target, ResolveMaterialDiskPath(parentKey), ec)))
					return fail("Material would replace an ancestor: " + parentKey);
				if (!layer->m_SourceText || !MaterialIO::ReadFileText(parentKey, disk) || *layer->m_SourceText != disk)
					return fail("Parent changed on disk. Reload before saving: " + parentKey);
			}
			return true;
		};
		if (!checkVersions()) return false;
		MaterialDocument doc = material->ToDocument();
		if (!doc.Identity.IsValid()) doc.Identity = GenerateAssetId();
		const std::string encoded = MaterialIO::SerializeDocument(doc, &material->Params());
		const auto verify = [&](const std::string& candidate, std::string& reason) {
			auto loaded = LoadIndependent(candidate, &reason);
			const auto mismatch = [&](std::string field) {
				reason = "Material round-trip mismatch: " + field;
				return Ref<Material>{};
			};
			if (!loaded) return Ref<Material>{};
			if (!loaded->m_SourceText || *loaded->m_SourceText != encoded)
				return mismatch("source bytes");
			if (loaded->Identity() != doc.Identity || loaded->FormatVersion() != kMaterialFormatVersion
				|| loaded->ParentPath() != doc.ParentPath || loaded->Overrides() != doc.Overridden
				|| loaded->HasShaderOverride() != doc.HasShader)
				return mismatch("identity or inheritance");
			if (loaded->m_ParamBindings != doc.ParamBindings) return mismatch("parameter bindings");
			if (!MaterialIO::EquivalentForSave(loaded->GetDesc(), material->GetDesc()))
				return mismatch("surface properties");
			if (!ParamOverridesEquivalent(loaded->ParamOverrides(), doc.Params, material->Params()))
				return mismatch("parameter overrides");
			if (loaded->Params().size() != material->Params().size()) return mismatch("shader declarations");
			for (const auto& decl : material->Params())
			{
				const auto* actualDecl = FindParamDecl(loaded->Params(), decl.Name);
				if (!actualDecl || actualDecl->Type != decl.Type) return mismatch(decl.Name);
				// YAML sequences canonicalize components (e.g. 1.0 becomes 1).
				// Verify the actual typed value, including inherited parameters.
				const auto a = loaded->ResolvedParamValue(decl.Name);
				const auto b = material->ResolvedParamValue(decl.Name);
				if (a == b) continue;
				std::string left, right;
				if (!NormalizeParamValue(decl.Type, a, &left, nullptr)
					|| !NormalizeParamValue(decl.Type, b, &right, nullptr) || left != right)
					return mismatch(decl.Name);
			}
			auto expected = material->ResolvedParent();
			auto actual = loaded->ResolvedParent();
			while (expected && actual)
			{
				if (!actual->m_SourceText || !expected->m_SourceText || *actual->m_SourceText != *expected->m_SourceText)
					return mismatch("parent " + expected->GetPath());
				expected = expected->ResolvedParent();
				actual = actual->ResolvedParent();
			}
			return expected || actual ? mismatch("parent chain") : loaded;
		};
		fs::create_directories(target.parent_path(), ec);
		if (ec) return fail("Cannot create material folder: " + ec.message());
		const std::string stageKey = key + ".draft-" + FormatAssetId(GenerateAssetId());
		const auto stage = root / fs::u8path(stageKey);
		struct Cleanup
		{
			fs::path Stage;
			fs::path Backup;
			~Cleanup()
			{
				std::error_code ignored;
				if (!Stage.empty()) fs::remove(Stage, ignored);
				if (!Backup.empty()) fs::remove(Backup, ignored);
			}
		} cleanup { stage, {} };
		std::ofstream stream(stage, std::ios::binary | std::ios::trunc);
		stream.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
		stream.close();
		std::string reason;
		if (!stream || !verify(stageKey, reason))
			return fail("Staged material validation failed: " + key + " " + reason);
		if (expectedBytes)
		{
			// Keep the previous file until the independently read committed
			// document matches. Retain a reusable backup on format migration.
			auto backup = stage;
			backup += ".previous";
			fs::copy_file(target, backup, fs::copy_options::none, ec);
			if (ec) return fail("Cannot protect the previous material: " + ec.message());
			cleanup.Backup = backup;
			std::string original;
			if (!readBytes(backup, original) || original != *expectedBytes)
				return fail("Material changed during save: " + key);
		}
		if (!checkVersions()) return false;
		if (expectedBytes) fs::rename(stage, target, ec);
		else fs::create_hard_link(stage, target, ec); // fails atomically if a writer won the name
		if (ec) return fail("Cannot commit material " + key + ": " + ec.message());
		auto loaded = verify(key, reason);
		if (!loaded)
		{
			std::string actual;
			const bool owned = readBytes(target, actual) && actual == encoded;
			if (owned)
			{
				if (expectedBytes) fs::rename(cleanup.Backup, target, ec);
				else fs::remove(target, ec);
			}
			if (!owned || ec)
			{
				reason += " Check " + target.u8string();
				if (!cleanup.Backup.empty()) reason += " and " + cleanup.Backup.u8string();
				cleanup.Backup.clear();
			}
			return fail("Committed material validation failed: " + key + " " + reason);
		}
		if (expectedBytes && material->FormatVersion() < kMaterialFormatVersion)
		{
			if (error) *error = "Previous material retained at " + cleanup.Backup.u8string();
			cleanup.Backup.clear();
		}
		// The independent loader has its own ancestors. Reconnect to live
		// references only after proving the saved chain matches byte for byte.
		if (material->ResolvedParent())
		{
			auto liveParent = Load(material->ParentPath());
			if (liveParent && liveParent->m_SourceText && *liveParent->m_SourceText == *material->m_Parent->m_SourceText)
				loaded->m_Parent = liveParent;
		}
		const auto existing = m_Cache.find(key);
		if (existing != m_Cache.end() && existing->second)
			AdoptResolved(*existing->second, *loaded);
		else
			m_Cache[key] = loaded;
		material->SetPath(key);
		AdoptResolved(*material, *loaded);
		m_Warnings.erase(key);
		RefreshDescendants(key);
		return true;
	}

	void MaterialLibrary::RefreshDescendants(const std::string& path)
	{
		std::vector<std::string> pending { path };
		std::unordered_set<std::string> seen { path };
		for (size_t index = 0; index < pending.size(); ++index)
		{
			const auto current = m_Cache.find(pending[index]);
			if (current == m_Cache.end() || !current->second) continue;
			for (const auto& [key, child] : m_Cache)
			{
				if (!child || child->IsDirty() || child->ParentPath() != current->first
					|| !seen.insert(key).second) continue;
				if (child->Rebase(current->second)) pending.push_back(key);
			}
		}
	}

	bool MaterialLibrary::Save(const Ref<Material>& material, const std::string& path, std::string* error)
	{
		if (!material)
		{
			if (error) *error = "Material is empty";
			return false;
		}
		std::string key = NormalizePath(path.empty() ? material->GetPath() : path);
		if (key.empty())
		{
			if (error) *error = "Save path is empty (use Save As for a new material)";
			return false;
		}
		if (key.size() < 5 || key.substr(key.size() - 5) != ".wmat")
			key.append(".wmat");

		MaterialDocument document = material->ToDocument();
		if (!material->m_Identity.IsValid())
			material->m_Identity = GenerateAssetId();
		document.Identity = material->m_Identity;
		const std::string text = MaterialIO::SerializeDocument(document, &material->m_ParamDecls);
		MaterialDocument verifyDocument;
		std::string verifyError;
		const MaterialDesc* parentDesc = material->m_Parent ? &material->m_Parent->GetDesc() : nullptr;
		if (!MaterialIO::ParseDocument(text, verifyDocument, &verifyError).Success
			|| verifyDocument.ParentPath != document.ParentPath
			|| verifyDocument.Overridden != document.Overridden
			|| verifyDocument.HasShader != document.HasShader
			|| verifyDocument.Identity != document.Identity
			|| (document.HasShader && verifyDocument.Values.ShaderPath != document.Values.ShaderPath)
			|| !ParamOverridesEquivalent(verifyDocument.Params, document.Params, material->m_ParamDecls)
			|| !MaterialIO::EquivalentForSave(
				MaterialIO::MergeDocument(verifyDocument, parentDesc), material->GetDesc()))
		{
			if (error) *error = "Write validation failed: " + verifyError;
			return false;
		}

		if (!MaterialIO::WriteFileText(key, text, error))
			return false;
		std::string readback;
		if (!MaterialIO::ReadFileText(key, readback) || readback != text
			|| !MaterialIO::ParseDocument(readback, verifyDocument, &verifyError).Success)
		{
			if (error) *error = "Cannot verify saved material " + key + ": " + verifyError;
			return false;
		}

		const std::string previous = material->GetPath();
		if (!previous.empty() && previous != key)
		{
			const auto oldEntry = m_Cache.find(previous);
			if (oldEntry != m_Cache.end() && oldEntry->second == material)
				m_Cache.erase(oldEntry);
			m_Warnings.erase(previous);
		}
		material->SetPath(key);
		material->m_FormatVersion = kMaterialFormatVersion;
		material->m_SourceText = std::make_shared<const std::string>(text);
		material->MarkDirty(false);
		material->InvalidateTextures();
		material->m_FileTime = FileWriteTime(key);
		// Keep existing scene/child references live when an isolated editor
		// copy is published. Never make that copy the active editing object.
		const auto existing = m_Cache.find(key);
		if (existing != m_Cache.end() && existing->second && existing->second != material)
			AdoptResolved(*existing->second, *material);
		else
			m_Cache[key] = material;
		m_Warnings.erase(key);
		RefreshDescendants(key);
		return true;
	}

	bool MaterialLibrary::Reload(const std::string& path, std::string* error)
	{
		// Resolve first, with no access to published ancestors. A corrupt file
		// or a newly introduced cycle must not mutate the last good live tree.
		MaterialLibrary isolated;
		auto resolved = isolated.Load(path, error);
		if (!resolved) return false;
		std::vector<Ref<Material>> layers;
		for (auto layer = resolved; layer; layer = layer->ResolvedParent())
			layers.push_back(layer);
		Ref<Material> live;
		for (auto it = layers.rbegin(); it != layers.rend(); ++it)
		{
			auto& fresh = *it;
			const auto& key = fresh->GetPath();
			if (live && live != fresh->ResolvedParent()) fresh->Rebase(live);
			auto& old = m_Cache[key];
			if (old && old->IsDirty() && fresh != resolved)
			{
				live = old;
				continue;
			}
			const bool changed = !old || !old->m_SourceText || *old->m_SourceText != *fresh->m_SourceText
				|| old->m_Parent != fresh->m_Parent;
			if (old) AdoptResolved(*old, *fresh);
			else old = fresh;
			live = old;
			const auto warning = isolated.GetLoadWarning(key);
			if (warning.empty()) m_Warnings.erase(key);
			else m_Warnings[key] = warning;
			if (changed) RefreshDescendants(key);
		}
		return true;
	}

	bool MaterialLibrary::IsFileNewer(const Material& material) const
	{
		for (const Material* current = &material; current != nullptr; current = current->ResolvedParent().get())
		{
			if (current->GetPath().empty())
				continue;
			const auto time = FileWriteTime(current->GetPath());
			if (time == std::filesystem::file_time_type::min())
				continue;
			if (time > current->m_FileTime)
				return true;
		}
		return false;
	}

	void MaterialLibrary::EnsureWatchTargets(bool forceRebuild)
	{
		uint64_t watchSignature = static_cast<uint64_t>(m_Cache.size()) * 0x9e3779b97f4a7c15ull;
		for (const auto& [key, material] : m_Cache)
		{
			uint64_t item = std::hash<std::string>{}(key);
			if (material)
			{
				item ^= static_cast<uint64_t>(material->GetRevision()) * 0xbf58476d1ce4e5b9ull;
				item ^= static_cast<uint64_t>(material->ShaderPath().size()) << 32;
				item ^= static_cast<uint64_t>(material->GetDesc().AlbedoTexture.size()) << 16;
				item ^= static_cast<uint64_t>(material->GetDesc().NormalTexture.size());
			}
			watchSignature ^= item + 0x9e3779b97f4a7c15ull + (watchSignature << 6) + (watchSignature >> 2);
		}

		if (!forceRebuild && m_HasWatchState && watchSignature == m_LastWatchSignature)
			return;

		m_CachedWantedMaterials.clear();
		m_CachedWantedMaterials.reserve(m_Cache.size());
		m_CachedWantedTextures.clear();
		const auto addTexture = [this](const std::string& path)
		{
			if (path.empty())
				return;
			const std::string normalized = MaterialLibrary::NormalizePath(path);
			if (normalized.empty())
				return;
			if (std::find(m_CachedWantedTextures.begin(), m_CachedWantedTextures.end(), normalized) == m_CachedWantedTextures.end())
				m_CachedWantedTextures.push_back(normalized);
		};
		for (const auto& [key, material] : m_Cache)
		{
			m_CachedWantedMaterials.push_back(key);
			if (!material)
				continue;
			VisitMaterialTextures(*material, addTexture);
		}
		std::sort(m_CachedWantedMaterials.begin(), m_CachedWantedMaterials.end());
		std::sort(m_CachedWantedTextures.begin(), m_CachedWantedTextures.end());

		m_CachedWantedShaders.clear();
		m_CachedShaderMaterialDir.clear();
		m_CachedShaderDependencyRoot.clear();
		std::unordered_set<std::string> wantedShaderSet;
		for (const auto& [key, material] : m_Cache)
		{
			if (!material)
				continue;
			const std::string shaderPath = MaterialLibrary::NormalizePath(material->ShaderPath());
			if (shaderPath.empty())
				continue;
			m_CachedShaderMaterialDir.emplace(shaderPath, key);
			if (wantedShaderSet.insert(shaderPath).second)
				m_CachedWantedShaders.push_back(shaderPath);

			auto depIt = m_ShaderDepCache.find(shaderPath);
			if (depIt == m_ShaderDepCache.end())
			{
				std::vector<std::string> deps;
				std::string source;
				if (ReadShaderReloadSource(shaderPath, source))
				{
					for (const std::filesystem::path& dependency :
						MaterialSurfaceCompiler::ResolveDependencies(source, ShaderIncludeRoots(shaderPath)))
					{
						const std::string dependencyPath =
							MaterialLibrary::NormalizePath(dependency.generic_string());
						if (!dependencyPath.empty())
							deps.push_back(dependencyPath);
					}
				}
				depIt = m_ShaderDepCache.emplace(shaderPath, std::move(deps)).first;
			}
			for (const std::string& dependencyPath : depIt->second)
			{
				if (wantedShaderSet.insert(dependencyPath).second)
					m_CachedWantedShaders.push_back(dependencyPath);
				m_CachedShaderDependencyRoot.emplace(dependencyPath, shaderPath);
			}
		}
		std::sort(m_CachedWantedShaders.begin(), m_CachedWantedShaders.end());

		m_LastWatchSignature = watchSignature;
		m_HasWatchState = true;
	}

	void MaterialLibrary::ApplyPollResults(const std::vector<std::string>& changedMaterialsIn,
		const std::vector<std::string>& changedTextures,
		const std::vector<std::string>& changedShaders,
		AssetHotReloadReport& report)
	{
		std::vector<std::string> changedMaterials = changedMaterialsIn;
		if (changedMaterials.size() > 1)
		{
			const auto depthOf = [this](const std::string& path)
			{
				const auto entry = m_Cache.find(path);
				if (entry == m_Cache.end() || !entry->second)
					return 0;
				int depth = 0;
				for (Ref<Material> parent = entry->second->ResolvedParent();
					parent && depth <= static_cast<int>(kMaxParentDepth); parent = parent->ResolvedParent())
					++depth;
				return depth;
			};
			std::stable_sort(changedMaterials.begin(), changedMaterials.end(),
				[&depthOf](const std::string& a, const std::string& b) { return depthOf(a) < depthOf(b); });
		}
		for (const std::string& path : changedMaterials)
		{
			const auto entry = m_Cache.find(path);
			if (entry == m_Cache.end() || !entry->second)
				continue;
			if (entry->second->IsDirty())
			{
				report.SkippedDirtyMaterials.push_back(path);
				PrintHotReloadTrace("skip dirty material", path);
				continue;
			}
			std::string error;
			if (Reload(path, &error))
			{
				report.ReloadedMaterials.push_back(path);
				PrintHotReloadTrace("reloaded material", path);
			}
			else
			{
				report.FailedMaterials.push_back(AssetReloadFailure { path, error });
				PrintHotReloadTrace("failed material", path);
			}
		}

		if (!changedTextures.empty())
		{
			std::unordered_set<std::string> changed(changedTextures.begin(), changedTextures.end());
			for (const std::string& path : changedTextures)
			{
				const std::string normalized = MaterialLibrary::NormalizePath(path);
				TextureLibrary::Get().Invalidate(normalized);
			}

			for (const auto& [key, material] : m_Cache)
			{
				if (!material)
					continue;
				bool affected = false;
				VisitMaterialTextures(*material, [&](const auto& path)
					{ affected |= changed.count(MaterialLibrary::NormalizePath(path)) != 0; });
				if (affected)
					material->InvalidateTextures();
			}
			for (const std::string& normalized : changedTextures)
			{
				report.InvalidatedTextures.push_back(normalized);
				PrintHotReloadTrace("invalidated texture", normalized);
			}
		}

		if (!changedShaders.empty())
		{
			std::unordered_set<std::string> changedRoots;
			for (const std::string& reported : changedShaders)
			{
				if (m_CachedShaderMaterialDir.count(reported) != 0)
				{
					changedRoots.insert(reported);
					m_ShaderDepCache.erase(reported);
					continue;
				}
				const auto range = m_CachedShaderDependencyRoot.equal_range(reported);
				for (auto it = range.first; it != range.second; ++it)
				{
					changedRoots.insert(it->second);
					m_ShaderDepCache.erase(it->second);
				}
			}
			m_HasWatchState = false;
			for (const auto& [key, material] : m_Cache)
			{
				if (!material)
					continue;
				const std::string shaderPath = MaterialLibrary::NormalizePath(material->ShaderPath());
				if (shaderPath.empty() || changedRoots.count(shaderPath) == 0)
					continue;
				RefreshParams(*material);
				material->InvalidateShader();
			}
			std::vector<std::string> reportedRoots(changedRoots.begin(), changedRoots.end());
			std::sort(reportedRoots.begin(), reportedRoots.end());
			for (const std::string& normalized : reportedRoots)
			{
				report.ChangedShaders.push_back(normalized);
				PrintHotReloadTrace("changed shader", normalized);
			}
		}
	}

	void MaterialLibrary::PollAssetChanges(double deltaSeconds, AssetHotReloadReport& report)
	{
		WLD_TRACE_FUNCTION();
		if (!AssetHotReloadEnabled())
		{
			m_MaterialWatch.Clear();
			m_TextureWatch.Clear();
			m_ShaderWatch.Clear();
			m_ShaderDepCache.clear();
			m_CachedShaderMaterialDir.clear();
			m_CachedShaderDependencyRoot.clear();
			m_CachedWantedMaterials.clear();
			m_CachedWantedTextures.clear();
			m_CachedWantedShaders.clear();
			m_LastWatchSignature = 0;
			m_HasWatchState = false;
			m_LastSyncWatchSignature = 0;
			m_HasSyncWatchState = false;
			return;
		}

		EnsureWatchTargets(false);
		if (!m_HasSyncWatchState || m_LastSyncWatchSignature != m_LastWatchSignature)
		{
			const auto syncWatch = [](AssetFileWatch& watch, const std::vector<std::string>& wanted)
			{
				const std::vector<std::string> watched = watch.WatchedPaths();
				for (const std::string& path : wanted)
					if (std::find(watched.begin(), watched.end(), path) == watched.end())
						watch.Watch(path);
				for (const std::string& path : watched)
					if (std::find(wanted.begin(), wanted.end(), path) == wanted.end())
						watch.Unwatch(path);
			};
			syncWatch(m_MaterialWatch, m_CachedWantedMaterials);
			syncWatch(m_TextureWatch, m_CachedWantedTextures);
			syncWatch(m_ShaderWatch, m_CachedWantedShaders);
			m_LastSyncWatchSignature = m_LastWatchSignature;
			m_HasSyncWatchState = true;
			if (AssetHotReloadTraceEnabled())
				WLD_CORE_INFO("[asset-hot-reload] watching {0} material(s), {1} texture(s), {2} shader(s)",
					m_CachedWantedMaterials.size(), m_CachedWantedTextures.size(), m_CachedWantedShaders.size());
		}

		const std::vector<std::string> changedMaterials = m_MaterialWatch.Poll(deltaSeconds);
		const std::vector<std::string> changedTextures = m_TextureWatch.Poll(deltaSeconds);
		const std::vector<std::string> changedShaders = m_ShaderWatch.Poll(deltaSeconds);
		ApplyPollResults(changedMaterials, changedTextures, changedShaders, report);
	}

	void MaterialLibrary::PollAssetChangesAsync(double deltaSeconds, AssetHotReloadReport& report)
	{
		WLD_TRACE_FUNCTION();
		if (!AssetHotReloadEnabled())
		{
			if (m_AsyncPollFuture.valid())
				m_AsyncPollFuture.wait();
			m_AsyncPollRunning = false;
			m_AsyncPollAccum = 0.0;
			m_AsyncMaterialWatch.Clear();
			m_AsyncTextureWatch.Clear();
			m_AsyncShaderWatch.Clear();
			m_ShaderDepCache.clear();
			m_CachedShaderMaterialDir.clear();
			m_CachedShaderDependencyRoot.clear();
			m_CachedWantedMaterials.clear();
			m_CachedWantedTextures.clear();
			m_CachedWantedShaders.clear();
			m_LastWatchSignature = 0;
			m_HasWatchState = false;
			m_LastAsyncWatchSignature = 0;
			m_HasAsyncWatchState = false;
			return;
		}

		if (m_AsyncPollRunning && m_AsyncPollFuture.valid()
			&& m_AsyncPollFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
		{
			AsyncWatchPollResult res = m_AsyncPollFuture.get();
			m_AsyncMaterialWatch = std::move(res.MaterialWatch);
			m_AsyncTextureWatch = std::move(res.TextureWatch);
			m_AsyncShaderWatch = std::move(res.ShaderWatch);
			m_AsyncPollRunning = false;
			ApplyPollResults(res.ChangedMaterials, res.ChangedTextures, res.ChangedShaders, report);
		}

		m_AsyncPollAccum += std::max(0.0, deltaSeconds);
		if (m_AsyncPollRunning || m_AsyncPollAccum < 0.5)
			return;

		const double pollDelta = m_AsyncPollAccum;
		m_AsyncPollAccum = 0.0;

		EnsureWatchTargets(false);
		const bool targetsChanged = (!m_HasAsyncWatchState || m_LastAsyncWatchSignature != m_LastWatchSignature);
		m_LastAsyncWatchSignature = m_LastWatchSignature;
		m_HasAsyncWatchState = true;
		if (targetsChanged && AssetHotReloadTraceEnabled())
			WLD_CORE_INFO("[asset-hot-reload] watching {0} material(s), {1} texture(s), {2} shader(s)",
				m_CachedWantedMaterials.size(), m_CachedWantedTextures.size(), m_CachedWantedShaders.size());

		auto wantedMats = m_CachedWantedMaterials;
		auto wantedTexs = m_CachedWantedTextures;
		auto wantedShaders = m_CachedWantedShaders;
		auto matWatch = std::move(m_AsyncMaterialWatch);
		auto texWatch = std::move(m_AsyncTextureWatch);
		auto shdWatch = std::move(m_AsyncShaderWatch);

		m_AsyncPollRunning = true;
		m_AsyncPollFuture = std::async(std::launch::async,
			[pollDelta, targetsChanged,
			 wantedMats = std::move(wantedMats),
			 wantedTexs = std::move(wantedTexs),
			 wantedShaders = std::move(wantedShaders),
			 matWatch = std::move(matWatch),
			 texWatch = std::move(texWatch),
			 shdWatch = std::move(shdWatch)]() mutable -> AsyncWatchPollResult
			{
				if (targetsChanged)
				{
					const auto syncWatch = [](AssetFileWatch& watch, const std::vector<std::string>& wanted)
					{
						const std::vector<std::string> watched = watch.WatchedPaths();
						for (const std::string& path : wanted)
							if (std::find(watched.begin(), watched.end(), path) == watched.end())
								watch.Watch(path);
						for (const std::string& path : watched)
							if (std::find(wanted.begin(), wanted.end(), path) == wanted.end())
								watch.Unwatch(path);
					};
					syncWatch(matWatch, wantedMats);
					syncWatch(texWatch, wantedTexs);
					syncWatch(shdWatch, wantedShaders);
				}
				AsyncWatchPollResult out;
				out.ChangedMaterials = matWatch.Poll(pollDelta);
				out.ChangedTextures = texWatch.Poll(pollDelta);
				out.ChangedShaders = shdWatch.Poll(pollDelta);
				out.MaterialWatch = std::move(matWatch);
				out.TextureWatch = std::move(texWatch);
				out.ShaderWatch = std::move(shdWatch);
				return out;
			});
	}

	std::size_t MaterialLibrary::InvalidateTextureDependents(const std::string& texturePath)
	{
		const std::string normalized = NormalizePath(texturePath);
		if (normalized.empty())
			return 0;
		std::size_t invalidated = 0;
		for (const auto& [key, material] : m_Cache)
		{
			if (!material)
				continue;
			bool affected = false;
			VisitMaterialTextures(*material, [&](const auto& path) { affected |= NormalizePath(path) == normalized; });
			if (affected)
			{
				material->InvalidateTextures();
				++invalidated;
			}
		}
		if (invalidated > 0)
			WLD_CORE_INFO("[asset-hot-reload] texture rebaked -> invalidated {0} material(s) for '{1}'",
				invalidated, normalized);
		return invalidated;
	}

	std::string MaterialLibrary::GetLoadWarning(const std::string& path) const
	{
		const auto it = m_Warnings.find(NormalizePath(path));
		return it == m_Warnings.end() ? std::string() : it->second;
	}

	std::vector<std::string> MaterialLibrary::ScanMaterials() const
	{
		std::vector<std::string> paths;
		std::error_code ec;
		const std::filesystem::path root = World::Paths::AssetRoot();
		if (!std::filesystem::exists(root, ec))
			return paths;
		for (const std::filesystem::directory_entry& entry :
			std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec))
		{
			if (!entry.is_regular_file(ec) || entry.path().extension() != ".wmat")
				continue;
			const std::filesystem::path relative = std::filesystem::relative(entry.path(), root, ec);
			if (!ec)
				paths.push_back(NormalizePath(relative.generic_string()));
		}
		std::sort(paths.begin(), paths.end());
		return paths;
	}

	const std::vector<MaterialTemplateDesc>& MaterialLibrary::BuiltinTemplates()
	{
		static const std::vector<MaterialTemplateDesc> kTemplates = {
			{ "standard",
				"panel.content_browser.new_material.tpl.standard", "Standard PBR",
				"panel.content_browser.new_material.tpl.standard.doc",
				"Opaque, single-sided dielectric PBR (roughness 0.5). When inheriting a parent, adds no extra overrides.",
				"pbr" },
			{ "metallic",
				"panel.content_browser.new_material.tpl.metallic", "Metallic",
				"panel.content_browser.new_material.tpl.metallic.doc",
				"Conductor PBR surface (metallic 1.0, roughness 0.25) for steel, chrome, gold, and painted alloys.",
				"pbr" },
			{ "unlit",
				"panel.content_browser.new_material.tpl.unlit", "Unlit",
				"panel.content_browser.new_material.tpl.unlit.doc",
				"True Unlit shading model: bypasses scene lights, GI, IBL, and screen-space AO/SSR; outputs BaseColor + Emissive directly.",
				"stylized" },
			{ "emissive",
				"panel.content_browser.new_material.tpl.emissive", "Emissive",
				"panel.content_browser.new_material.tpl.emissive.doc",
				"Lit PBR surface with HDR emissive glow (2.5x) for neon signs, displays, lamps, and sci-fi trims.",
				"pbr" },
			{ "transparent",
				"panel.content_browser.new_material.tpl.transparent", "Transparent / Glass",
				"panel.content_browser.new_material.tpl.transparent.doc",
				"Alpha-blended translucent surface (alpha 0.35, roughness 0.08, clearcoat 0.6) for glass, visors, and water sheets.",
				"blend" },
			{ "masked",
				"panel.content_browser.new_material.tpl.masked", "Cutout / Foliage (Masked)",
				"panel.content_browser.new_material.tpl.masked.doc",
				"Double-sided alpha-tested cutout (AlphaCutoff 0.45) with subtle foliage SSS for leaves, grass, grates, and hair cards.",
				"blend" },
			{ "additive",
				"panel.content_browser.new_material.tpl.additive", "Additive Glow",
				"panel.content_browser.new_material.tpl.additive.doc",
				"True Additive blend (SrcAlpha + One, no depth write) with Unlit shading for energy beams, holograms, and VFX meshes.",
				"blend" },
			{ "clearcoat",
				"panel.content_browser.new_material.tpl.clearcoat", "Clear Coat / Car Paint",
				"panel.content_browser.new_material.tpl.clearcoat.doc",
				"Dual-layer dielectric lacquer (ClearCoat 1.0, coat roughness 0.06) for car paint, ceramic glaze, and wet surfaces.",
				"pbr" },
			{ "cloth",
				"panel.content_browser.new_material.tpl.cloth", "Cloth / Velvet",
				"panel.content_browser.new_material.tpl.cloth.doc",
				"Double-sided fabric with Charlie microfiber grazing sheen (0.75) and high roughness (0.82) for clothing and upholstery.",
				"pbr" },
			{ "subsurface",
				"panel.content_browser.new_material.tpl.subsurface", "Subsurface / Skin",
				"panel.content_browser.new_material.tpl.subsurface.doc",
				"SubsurfaceSkin shading model with Burley SSS (0.75) and warm scatter tint for skin, wax, marble, and jade.",
				"character" },
		};
		return kTemplates;
	}

	const MaterialTemplateDesc* MaterialLibrary::FindTemplate(const std::string& templateId)
	{
		for (const MaterialTemplateDesc& entry : BuiltinTemplates())
		{
			if (templateId == entry.Id)
				return &entry;
		}
		return nullptr;
	}

	bool MaterialLibrary::ApplyTemplate(MaterialDesc& desc, const std::string& templateId,
		const std::string& name, bool preserveSeedAppearance)
	{
		if (!FindTemplate(templateId))
			return false;

		const glm::vec4 prevColor = desc.BaseColor;
		const std::string prevShader = desc.ShaderPath;
		const std::string resolvedName = !name.empty() ? name : desc.Name;

		if (!preserveSeedAppearance)
		{
			desc = MaterialIO::DefaultMaterialDesc();
			desc.ShaderPath = prevShader;
		}
		else
		{
			const MaterialDesc& def = MaterialIO::DefaultMaterialDesc();
			desc.ShadingModel = def.ShadingModel;
			desc.BlendMode = def.BlendMode;
			desc.DoubleSided = def.DoubleSided;
			desc.Metallic = def.Metallic;
			desc.Roughness = def.Roughness;
			desc.Emissive = def.Emissive;
			desc.AlphaCutoff = def.AlphaCutoff;
			desc.Subsurface = def.Subsurface;
			desc.SubsurfaceColor = def.SubsurfaceColor;
			desc.Anisotropy = def.Anisotropy;
			desc.Sheen = def.Sheen;
			desc.ClearCoat = def.ClearCoat;
			desc.ClearCoatRoughness = def.ClearCoatRoughness;
			desc.SssScatterRadius = def.SssScatterRadius;
			if (desc.BaseColor.a < 0.99f)
				desc.BaseColor.a = 1.0f;
		}
		desc.Name = resolvedName;

		if (templateId == "standard")
		{
			return true;
		}
		if (templateId == "metallic")
		{
			desc.Metallic = 1.0f;
			desc.Roughness = 0.25f;
			if (!preserveSeedAppearance)
				desc.BaseColor = { 0.85f, 0.88f, 0.92f, 1.0f };
			return true;
		}
		if (templateId == "unlit")
		{
			desc.ShadingModel = MaterialShadingModel::Unlit;
			desc.BlendMode = MaterialBlendMode::Opaque;
			desc.Metallic = 0.0f;
			desc.Roughness = 1.0f;
			return true;
		}
		if (templateId == "emissive")
		{
			desc.Roughness = 0.35f;
			if (!preserveSeedAppearance)
				desc.BaseColor = { 0.92f, 0.96f, 1.0f, 1.0f };
			glm::vec3 glow(desc.BaseColor);
			if (std::max({ glow.r, glow.g, glow.b }) < 0.05f)
				glow = { 0.6f, 0.6f, 0.6f };
			desc.Emissive = glow * 2.5f;
			return true;
		}
		if (templateId == "transparent")
		{
			desc.BlendMode = MaterialBlendMode::Transparent;
			desc.DoubleSided = false;
			desc.Roughness = 0.08f;
			desc.ClearCoat = 0.60f;
			desc.ClearCoatRoughness = 0.05f;
			if (!preserveSeedAppearance)
				desc.BaseColor = { 0.88f, 0.95f, 1.0f, 0.35f };
			else
				desc.BaseColor.a = (prevColor.a < 0.99f) ? std::max(prevColor.a, 0.05f) : 0.35f;
			return true;
		}
		if (templateId == "masked")
		{
			desc.BlendMode = MaterialBlendMode::Masked;
			desc.DoubleSided = true;
			desc.AlphaCutoff = 0.45f;
			desc.Roughness = 0.65f;
			desc.Subsurface = 0.35f;
			desc.SubsurfaceColor = { 0.55f, 0.82f, 0.30f };
			return true;
		}
		if (templateId == "additive")
		{
			desc.ShadingModel = MaterialShadingModel::Unlit;
			desc.BlendMode = MaterialBlendMode::Additive;
			desc.DoubleSided = true;
			desc.Roughness = 1.0f;
			if (!preserveSeedAppearance)
				desc.BaseColor = { 0.90f, 0.95f, 1.0f, 0.85f };
			else
				desc.BaseColor.a = (prevColor.a < 0.99f) ? std::max(prevColor.a, 0.10f) : 0.85f;
			glm::vec3 addGlow(desc.BaseColor);
			if (std::max({ addGlow.r, addGlow.g, addGlow.b }) < 0.05f)
				addGlow = { 1.0f, 1.0f, 1.0f };
			desc.Emissive = addGlow * 1.5f;
			return true;
		}
		if (templateId == "clearcoat")
		{
			desc.Metallic = 0.15f;
			desc.Roughness = 0.35f;
			desc.ClearCoat = 1.0f;
			desc.ClearCoatRoughness = 0.06f;
			if (!preserveSeedAppearance)
				desc.BaseColor = { 0.16f, 0.28f, 0.52f, 1.0f };
			return true;
		}
		if (templateId == "cloth")
		{
			desc.DoubleSided = true;
			desc.Roughness = 0.82f;
			desc.Sheen = 0.75f;
			if (!preserveSeedAppearance)
				desc.BaseColor = { 0.32f, 0.40f, 0.56f, 1.0f };
			return true;
		}
		if (templateId == "subsurface")
		{
			desc.ShadingModel = MaterialShadingModel::SubsurfaceSkin;
			desc.Roughness = 0.45f;
			desc.Subsurface = 0.75f;
			desc.SubsurfaceColor = { 0.95f, 0.45f, 0.35f };
			desc.SssScatterRadius = 0.45f;
			if (!preserveSeedAppearance)
				desc.BaseColor = { 0.92f, 0.78f, 0.70f, 1.0f };
			return true;
		}
		return false;
	}

	bool MaterialLibrary::ApplyTemplate(Material& material, const std::string& templateId,
		bool preserveSeedAppearance)
	{
		MaterialDesc next = material.GetDesc();
		if (!ApplyTemplate(next, templateId, std::string(), preserveSeedAppearance))
			return false;
		const uint32_t before = material.GetRevision();
		material.SetDesc(next);
		if (material.GetRevision() != before)
			material.MarkDirty(true);
		return true;
	}
}
