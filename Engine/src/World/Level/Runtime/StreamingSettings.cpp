#include "wldpch.h"
#include "World/Level/Runtime/StreamingSettings.h"

#include <atomic>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::StreamingSettings& Store()
		{
			static Asset::StreamingSettings settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}
	}

	void StreamingSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = manifest.Streaming;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	bool StreamingSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
	{
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(workingDirectory, &manifestPath))
		{
			ResetToDefaults();
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			WLD_CORE_WARN("StreamingSettings: Failed to load project manifest, using defaults ({0}): {1}",
				manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	void StreamingSettings::Set(const Asset::StreamingSettings& settings)
	{
		Store() = settings;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	const Asset::StreamingSettings& StreamingSettings::Get()
	{
		return Store();
	}

	void StreamingSettings::ResetToDefaults()
	{
		Store() = Asset::StreamingSettings {};
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	uint64_t StreamingSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}
}
