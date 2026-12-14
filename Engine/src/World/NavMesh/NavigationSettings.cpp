#include "wldpch.h"
#include "World/NavMesh/NavigationSettings.h"

#include <atomic>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::NavigationSettingsData& Store()
		{
			static Asset::NavigationSettingsData settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}
	}

	void NavigationSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = manifest.Navigation;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	bool NavigationSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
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
			WLD_CORE_WARN("NavigationSettings: Failed to load project manifest, using defaults ({0}): {1}",
				manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	void NavigationSettings::Set(const Asset::NavigationSettingsData& settings)
	{
		Store() = settings;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	const Asset::NavigationSettingsData& NavigationSettings::Get()
	{
		return Store();
	}

	void NavigationSettings::ResetToDefaults()
	{
		Store() = Asset::NavigationSettingsData {};
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	uint64_t NavigationSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}

	NavMeshBakeSettings NavigationSettings::ToBakeSettings()
	{
		const Asset::NavigationSettingsData& settings = Store();
		NavMeshBakeSettings bake;
		bake.AgentRadius = settings.DefaultAgentRadius;
		bake.AgentHeight = settings.DefaultAgentHeight;
		bake.MaxClimbSlopeDeg = settings.MaxClimbSlopeDeg;
		bake.StepHeight = settings.StepHeight;
		bake.VoxelSize = settings.VoxelSize;
		return bake;
	}
}
