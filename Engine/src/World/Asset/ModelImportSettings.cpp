#include "wldpch.h"
#include "World/Asset/ModelImportSettings.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Asset/WModelIO.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace World::Asset
{
	namespace
	{
		constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
		constexpr uint64_t kFnvPrime = 1099511628211ULL;

		uint64_t HashBytes(uint64_t hash, const void* data, size_t size)
		{
			const auto* bytes = static_cast<const uint8_t*>(data);
			for (size_t index = 0; index < size; ++index)
			{
				hash ^= bytes[index];
				hash *= kFnvPrime;
			}
			return hash;
		}

		uint64_t HashF32(uint64_t hash, float value)
		{
			uint32_t bits = 0;
			static_assert(sizeof(bits) == sizeof(value), "float must be 32-bit");
			std::memcpy(&bits, &value, sizeof(bits));
			return HashBytes(hash, &bits, sizeof(bits));
		}

		std::string LowerExtensionOf(const std::filesystem::path& path)
		{
			std::string extension = path.extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension;
		}

	}

	namespace
	{
		ModelImportSettings& ProjectDefaultsStorage()
		{
			static ModelImportSettings defaults;
			return defaults;
		}
	}

	void ModelImportSettings::SetProjectDefaults(const ModelImportSettings& settings)
	{
		ProjectDefaultsStorage() = settings;
	}

	const ModelImportSettings& ModelImportSettings::ProjectDefaults()
	{
		return ProjectDefaultsStorage();
	}

	bool ModelImportSettings::LoadProjectDefaults(const std::string& manifestPath)
	{
		std::string error;
		ProjectManifest manifest;
		if (manifestPath.empty() || !ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			WLD_CORE_WARN("[import] Failed to read project import defaults: {0}; falling back to engine defaults",
				error.empty() ? std::string("manifest path is empty") : error);
			SetProjectDefaults(Default());
			return false;
		}
		SetProjectDefaults(manifest.ImportDefaults);
		return true;
	}

	ModelImportSettings ModelImportSettings::ResolveForImport(const std::string& existingModelPath,
		std::string* reason, bool* fromAsset)
	{
		if (reason)
			reason->clear();
		if (fromAsset)
			*fromAsset = false;
		if (!existingModelPath.empty())
		{
			WModelData::MetaData meta;
			std::string metaError;
			if (!WModelIO::ReadMeta(existingModelPath, meta, &metaError))
			{
				if (reason)
					*reason = "cannot read import settings from '" + existingModelPath + "'"
						+ (metaError.empty() ? std::string() : " (" + metaError + ")")
						+ "; using project defaults";
			}
			else if (meta.HasSettings)
			{
				if (fromAsset)
					*fromAsset = true;
				return meta.Settings;
			}
		}
		return ProjectDefaults();
	}

	std::string ModelImportSettings::FindProducedModel(const std::string& sourceDirectory,
		const std::string& sourceLogicalPath)
	{
		if (sourceDirectory.empty() || sourceLogicalPath.empty())
			return std::string();
		std::error_code ec;
		const std::filesystem::path directory(sourceDirectory);
		if (!std::filesystem::is_directory(directory, ec))
			return std::string();
		std::string normalizedSource = sourceLogicalPath;
		std::replace(normalizedSource.begin(), normalizedSource.end(), '\\', '/');
		for (const std::filesystem::directory_entry& entry :
			std::filesystem::directory_iterator(directory, std::filesystem::directory_options::skip_permission_denied, ec))
		{
			if (!entry.is_regular_file(ec) || LowerExtensionOf(entry.path()) != ".wmodel")
				continue;
			WModelData::MetaData meta;
			std::string metaError;
			if (!WModelIO::ReadMeta(entry.path().string(), meta, &metaError) || !meta.Valid)
				continue;
			std::string candidate = meta.SourcePath;
			std::replace(candidate.begin(), candidate.end(), '\\', '/');
			if (candidate == normalizedSource)
				return entry.path().string();
			if (candidate.size() > normalizedSource.size()
				&& candidate.compare(candidate.size() - normalizedSource.size(), normalizedSource.size(), normalizedSource) == 0
				&& candidate[candidate.size() - normalizedSource.size() - 1] == '/')
				return entry.path().string();
		}
		return std::string();
	}

	uint64_t ModelImportSettings::Hash(const ModelImportSettings& settings)
	{
		uint64_t hash = kFnvOffset;
		hash = HashF32(hash, settings.Scale);
		hash = HashBytes(hash, &settings.UpAxis, sizeof(settings.UpAxis));
		const uint8_t flags =
			(settings.ExportMaterials ? 1u : 0u)
			| (settings.ExportTextures ? 2u : 0u)
			| (settings.ImportAnimations ? 4u : 0u)
			| (settings.GenerateNormals ? 8u : 0u);
		hash = HashBytes(hash, &flags, sizeof(flags));
		const uint8_t skinFlags = settings.ImportSkins ? 1u : 0u;
		hash = HashBytes(hash, &skinFlags, sizeof(skinFlags));
		hash = HashF32(hash, settings.AnimationSampleRate);
		const uint8_t reuseFlags =
			(settings.ReuseMaterials ? 1u : 0u)
			| (settings.ReuseTextures ? 2u : 0u);
		hash = HashBytes(hash, &reuseFlags, sizeof(reuseFlags));
		hash = HashBytes(hash, settings.SharedMaterialFolder.data(), settings.SharedMaterialFolder.size());

		const uint8_t collisionFlags = settings.GenerateCollision ? 1u : 0u;
		hash = HashBytes(hash, &collisionFlags, sizeof(collisionFlags));
		hash = HashBytes(hash, &settings.DefaultCollisionType, sizeof(settings.DefaultCollisionType));
		const uint32_t hullCount = settings.ConvexHullCount;
		hash = HashBytes(hash, &hullCount, sizeof(hullCount));
		hash = HashF32(hash, settings.ConvexConcavityThreshold);

		return hash;
	}
}
