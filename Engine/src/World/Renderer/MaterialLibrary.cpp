#include "wldpch.h"

#include "World/Renderer/MaterialLibrary.h"
#include "World/Core/AssetId.h"

#include "World/Core/Application.h"
#include "World/Core/Log.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/MaterialSurfaceRuntime.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/Renderer.h"
#include "World/Utils/Paths.h"

#include <algorithm>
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

	void MaterialLibrary::Shutdown()
	{
		MaterialLibrary& library = Get();
		library.m_Cache.clear();
		library.m_Warnings.clear();
		library.m_ResolvingStack.clear();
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
		material->m_Identity = document.Identity;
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
			|| target.m_ParamOverrides != source.m_ParamOverrides;
		target.m_Desc = source.m_Desc;
		target.m_ParentPath = source.m_ParentPath;
		target.m_Overrides = source.m_Overrides;
		target.m_HasShaderOverride = source.m_HasShaderOverride;
		target.m_ParamOverrides = source.m_ParamOverrides;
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
		if (!ReadLogicalBytes(SurfaceArtifactLogicalPath(key, "PSMain", glTarget), &artifact.Bytecode))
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
			if (!ReadLogicalBytes(SurfaceArtifactLogicalPath(key, entryPoint, glTarget), &bytecode))
				continue;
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
		material->MarkDirty(true);
		if (error) *error = warning;
		return material;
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

		MaterialDocument document;
		document.ParentPath = material->m_ParentPath;
		document.Values = material->GetDesc();
		document.Overridden = material->m_Overrides;
		document.HasShader = material->m_HasShaderOverride;
		document.Params = material->m_ParamOverrides;
		if (!material->m_Identity.IsValid())
			material->m_Identity = GenerateAssetId();
		document.Identity = material->m_Identity;
		const std::string text = MaterialIO::SerializeDocument(document, &material->m_ParamDecls);
		if (!MaterialIO::WriteFileText(key, text, error))
			return false;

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

		const std::string previous = material->GetPath();
		if (!previous.empty() && previous != key)
		{
			const auto oldEntry = m_Cache.find(previous);
			if (oldEntry != m_Cache.end() && oldEntry->second == material)
				m_Cache.erase(oldEntry);
			m_Warnings.erase(previous);
		}
		material->SetPath(key);
		material->MarkDirty(false);
		material->InvalidateTextures();
		material->m_FileTime = FileWriteTime(key);
		m_Cache[key] = material;
		m_Warnings.erase(key);
		return true;
	}

	bool MaterialLibrary::Reload(const std::string& path, std::string* error)
	{
		const std::string key = NormalizePath(path);
		const auto cached = m_Cache.find(key);
		const Ref<Material> existing = cached != m_Cache.end() ? cached->second : nullptr;
		m_Cache.erase(key);
		Resolution resolution = Resolve(key);
		if (!resolution.Instance)
		{
			if (existing)
				m_Cache[key] = existing;
			if (error) *error = resolution.Error;
			return false;
		}

		if (existing)
		{
			AdoptResolved(*existing, *resolution.Instance);
			m_Cache[key] = existing;
		}
		if (error) *error = resolution.Warning;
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

	void MaterialLibrary::PollAssetChanges(double deltaSeconds, AssetHotReloadReport& report)
	{
		if (!AssetHotReloadEnabled())
		{
			m_MaterialWatch.Clear();
			m_TextureWatch.Clear();
			m_ShaderWatch.Clear();
			return;
		}

		std::vector<std::string> wantedMaterials;
		wantedMaterials.reserve(m_Cache.size());
		std::vector<std::string> wantedTextures;
		const auto addTexture = [&wantedTextures](const std::string& path)
		{
			if (path.empty())
				return;
			const std::string normalized = MaterialLibrary::NormalizePath(path);
			if (normalized.empty())
				return;
			if (std::find(wantedTextures.begin(), wantedTextures.end(), normalized) == wantedTextures.end())
				wantedTextures.push_back(normalized);
		};
		for (const auto& [key, material] : m_Cache)
		{
			wantedMaterials.push_back(key);
			if (!material)
				continue;
			addTexture(material->GetDesc().AlbedoTexture);
			addTexture(material->GetDesc().NormalTexture);
		}
		std::sort(wantedMaterials.begin(), wantedMaterials.end());
		std::sort(wantedTextures.begin(), wantedTextures.end());

		std::vector<std::string> wantedShaders;
		std::unordered_map<std::string, std::string> shaderMaterialDir;
		std::unordered_multimap<std::string, std::string> shaderDependencyRoot;
		std::unordered_set<std::string> wantedShaderSet;
		for (const auto& [key, material] : m_Cache)
		{
			if (!material)
				continue;
			const std::string shaderPath = MaterialLibrary::NormalizePath(material->ShaderPath());
			if (shaderPath.empty())
				continue;
			shaderMaterialDir.emplace(shaderPath, key);
			if (wantedShaderSet.insert(shaderPath).second)
				wantedShaders.push_back(shaderPath);
			std::string source;
			if (!ReadShaderReloadSource(shaderPath, source))
				continue;
			for (const std::filesystem::path& dependency :
				MaterialSurfaceCompiler::ResolveDependencies(source, ShaderIncludeRoots(shaderPath)))
			{
				const std::string dependencyPath =
					MaterialLibrary::NormalizePath(dependency.generic_string());
				if (dependencyPath.empty())
					continue;
				if (wantedShaderSet.insert(dependencyPath).second)
					wantedShaders.push_back(dependencyPath);
				shaderDependencyRoot.emplace(dependencyPath, shaderPath);
			}
		}
		std::sort(wantedShaders.begin(), wantedShaders.end());

		const std::vector<std::string> watchedMaterials = m_MaterialWatch.WatchedPaths();
		for (const std::string& path : wantedMaterials)
			if (std::find(watchedMaterials.begin(), watchedMaterials.end(), path) == watchedMaterials.end())
				m_MaterialWatch.Watch(path);
		for (const std::string& path : watchedMaterials)
			if (std::find(wantedMaterials.begin(), wantedMaterials.end(), path) == wantedMaterials.end())
				m_MaterialWatch.Unwatch(path);

		const std::vector<std::string> watchedTextures = m_TextureWatch.WatchedPaths();
		for (const std::string& path : wantedTextures)
			if (std::find(watchedTextures.begin(), watchedTextures.end(), path) == watchedTextures.end())
				m_TextureWatch.Watch(path);
		for (const std::string& path : watchedTextures)
			if (std::find(wantedTextures.begin(), wantedTextures.end(), path) == wantedTextures.end())
				m_TextureWatch.Unwatch(path);
		const std::vector<std::string> watchedShaders = m_ShaderWatch.WatchedPaths();
		for (const std::string& path : wantedShaders)
			if (std::find(watchedShaders.begin(), watchedShaders.end(), path) == watchedShaders.end())
				m_ShaderWatch.Watch(path);
		for (const std::string& path : watchedShaders)
			if (std::find(wantedShaders.begin(), wantedShaders.end(), path) == wantedShaders.end())
				m_ShaderWatch.Unwatch(path);
		if (AssetHotReloadTraceEnabled())
			WLD_CORE_INFO("[asset-hot-reload] watching {0} material(s), {1} texture(s), {2} shader(s)",
				wantedMaterials.size(), wantedTextures.size(), wantedShaders.size());

		std::vector<std::string> changedMaterials = m_MaterialWatch.Poll(deltaSeconds);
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

		const std::vector<std::string> changedTextures = m_TextureWatch.Poll(deltaSeconds);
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
				const MaterialDesc& desc = material->GetDesc();
				const bool albedoChanged = !desc.AlbedoTexture.empty()
					&& changed.count(MaterialLibrary::NormalizePath(desc.AlbedoTexture)) != 0;
				const bool normalChanged = !desc.NormalTexture.empty()
					&& changed.count(MaterialLibrary::NormalizePath(desc.NormalTexture)) != 0;
				if (albedoChanged || normalChanged)
					material->InvalidateTextures();
			}
			for (const std::string& normalized : changedTextures)
			{
				report.InvalidatedTextures.push_back(normalized);
				PrintHotReloadTrace("invalidated texture", normalized);
			}
		}

		const std::vector<std::string> changedShaders = m_ShaderWatch.Poll(deltaSeconds);
		if (!changedShaders.empty())
		{
			std::unordered_set<std::string> changedRoots;
			for (const std::string& reported : changedShaders)
			{
				if (shaderMaterialDir.count(reported) != 0)
				{
					changedRoots.insert(reported);
					continue;
				}
				const auto range = shaderDependencyRoot.equal_range(reported);
				for (auto it = range.first; it != range.second; ++it)
					changedRoots.insert(it->second);
			}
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
			const MaterialDesc& desc = material->GetDesc();
			const bool albedoChanged = !desc.AlbedoTexture.empty()
				&& NormalizePath(desc.AlbedoTexture) == normalized;
			const bool normalChanged = !desc.NormalTexture.empty()
				&& NormalizePath(desc.NormalTexture) == normalized;
			if (albedoChanged || normalChanged)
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
}
