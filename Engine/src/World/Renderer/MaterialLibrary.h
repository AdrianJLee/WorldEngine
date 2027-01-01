#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/AssetHotReload.h"
#include "World/Core/StringPool.h"

#include <cstddef>
#include <future>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
	struct WLD_API MaterialTemplateDesc
	{
		const char* Id = "";
		const char* LabelKey = "";
		const char* LabelEn = "";
		const char* DocKey = "";
		const char* DocEn = "";
		const char* Category = "";
	};

	//
	class WLD_API MaterialLibrary
	{
	public:
		static MaterialLibrary& Get();
		static void Shutdown();

		Ref<Material> Load(const std::string& path, std::string* error = nullptr);
		Ref<Material> Load(PathId path, std::string* error = nullptr);
		// Uses a fresh resolver for the entire parent chain, including the leaf.
		Ref<Material> LoadIndependent(const std::string& path, std::string* error = nullptr);
		// Rebind a private draft or its save baseline after a project file move.
		// Published instances keep their original cache keys. SaveChecked still
		// verifies the target identity, bytes and parent chain on commit.
		static Ref<Material> CloneAfterMove(const Material& source, const std::string& path);
		Ref<Material> CreateCopy(const Material& source, const std::string& name);
		Ref<Material> CreateVariant(const Material& source, const Ref<Material>& savedParent,
			const std::string& name, std::string* error = nullptr);
		// nullptr means create exclusively. An update requires the exact bytes
		// originally opened, the same asset identity and an unchanged parent chain.
		bool SaveChecked(const Ref<Material>& material, const std::string& path,
			const std::string* expectedBytes, std::string* error = nullptr);

		Ref<Material> CreateDefault(const std::string& name = "New Material");

		Ref<Material> CreateInstance(const std::string& parentPath,
			const std::string& name = std::string(), std::string* error = nullptr);

		static const std::vector<MaterialTemplateDesc>& BuiltinTemplates();
		static const MaterialTemplateDesc* FindTemplate(const std::string& templateId);
		static bool ApplyTemplate(MaterialDesc& desc, const std::string& templateId,
			const std::string& name = std::string(), bool preserveSeedAppearance = false);
		static bool ApplyTemplate(Material& material, const std::string& templateId,
			bool preserveSeedAppearance = true);

		bool Save(const Ref<Material>& material, const std::string& path, std::string* error = nullptr);

		bool Reload(const std::string& path, std::string* error = nullptr);

		void RefreshParams(Material& material);

		//
		//
		struct SurfaceInstallReport
		{
			std::string Key;
			std::string Backend;
			bool CookedArtifacts = false;
			bool AlreadyPublished = false;
			bool Installed = false;
			size_t Pipelines = 0;
			size_t VertexStages = 0;
			std::string Error;
		};
		SurfaceInstallReport EnsureCookedSurfacePipeline(const Material& material);
		static bool CookedSurfaceConsumptionEnabled();

		//    `shaders/glass.slang`;
		static std::string SurfaceArtifactBasePath(const std::string& shaderPath);
		static std::string SurfaceArtifactLogicalPath(const std::string& shaderPath,
			const std::string& entryPoint, bool glTarget);
		static std::string SurfaceReflectionLogicalPath(const std::string& shaderPath, bool glTarget);

		bool IsFileNewer(const Material& material) const;

		void PollAssetChanges(double deltaSeconds, AssetHotReloadReport& report);
		void PollAssetChangesAsync(double deltaSeconds, AssetHotReloadReport& report);

		std::size_t InvalidateTextureDependents(const std::string& texturePath);

		static std::string NormalizePath(const std::string& path);

		std::string GetLoadWarning(const std::string& path) const;

		std::vector<std::string> ScanMaterials() const;

	private:
		MaterialLibrary() = default;
		~MaterialLibrary();

		struct AsyncWatchPollResult
		{
			AssetFileWatch MaterialWatch;
			AssetFileWatch TextureWatch;
			AssetFileWatch ShaderWatch;
			std::vector<std::string> ChangedMaterials;
			std::vector<std::string> ChangedTextures;
			std::vector<std::string> ChangedShaders;
		};

		void EnsureWatchTargets(bool forceRebuild = false);
		void ApplyPollResults(const std::vector<std::string>& changedMaterials,
			const std::vector<std::string>& changedTextures,
			const std::vector<std::string>& changedShaders,
			AssetHotReloadReport& report);

		static constexpr std::size_t kMaxParentDepth = 8;

		struct Resolution
		{
			Ref<Material> Instance;
			std::string Error;
			std::string Warning;
			bool ChainError = false;
		};
		Resolution Resolve(const std::string& key);
		static void AdoptResolved(Material& target, const Material& source);
		void RefreshDescendants(const std::string& path);

		std::unordered_map<std::string, Ref<Material>> m_Cache;
		std::unordered_map<std::string, std::string> m_Warnings;
		std::vector<std::string> m_ResolvingStack;
		static constexpr double kMaterialDebounceSeconds = AssetFileWatch::kDefaultDebounceSeconds;
		static constexpr double kTextureDebounceSeconds = 0.5;
		AssetFileWatch m_MaterialWatch { kMaterialDebounceSeconds };
		AssetFileWatch m_TextureWatch { kTextureDebounceSeconds, true };
		AssetFileWatch m_ShaderWatch { kMaterialDebounceSeconds };
		std::unordered_set<std::string> m_CookedSurfaceAttempted;
		std::unordered_map<std::string, std::vector<std::string>> m_ShaderDepCache;
		std::unordered_map<std::string, std::string> m_CachedShaderMaterialDir;
		std::unordered_multimap<std::string, std::string> m_CachedShaderDependencyRoot;
		std::vector<std::string> m_CachedWantedMaterials;
		std::vector<std::string> m_CachedWantedTextures;
		std::vector<std::string> m_CachedWantedShaders;
		uint64_t m_LastWatchSignature = 0;
		bool m_HasWatchState = false;
		uint64_t m_LastSyncWatchSignature = 0;
		bool m_HasSyncWatchState = false;
		uint64_t m_LastAsyncWatchSignature = 0;
		bool m_HasAsyncWatchState = false;

		AssetFileWatch m_AsyncMaterialWatch { kMaterialDebounceSeconds };
		AssetFileWatch m_AsyncTextureWatch { kTextureDebounceSeconds, true };
		AssetFileWatch m_AsyncShaderWatch { kMaterialDebounceSeconds };
		std::future<AsyncWatchPollResult> m_AsyncPollFuture;
		bool m_AsyncPollRunning = false;
		double m_AsyncPollAccum = 0.0;
	};
}
