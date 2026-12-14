#include "wldpch.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/Script/Runtime/ScriptEngine.h"

#include <atomic>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::ScriptingSettingsData& Store()
		{
			static Asset::ScriptingSettingsData settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}

		void SyncToRuntime(const Asset::ScriptingSettingsData& settings)
		{
			if (ScriptEngine::IsInitialized())
			{
				ScriptEngine::SetSandboxPolicy({ settings.SandboxInstructionLimit, settings.SandboxTimeLimitMs });
			}
		}
	}

	void ScriptingSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = manifest.Scripting;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	bool ScriptingSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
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
			WLD_CORE_WARN("ScriptingSettings: Failed to load project manifest, using defaults ({0}): {1}",
				manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	void ScriptingSettings::Set(const Asset::ScriptingSettingsData& settings)
	{
		Store() = settings;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	const Asset::ScriptingSettingsData& ScriptingSettings::Get()
	{
		return Store();
	}

	void ScriptingSettings::ResetToDefaults()
	{
		Store() = Asset::ScriptingSettingsData {};
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	uint64_t ScriptingSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}
}
