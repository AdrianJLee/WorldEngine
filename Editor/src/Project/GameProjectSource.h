#pragma once

#include <filesystem>
#include <string>

namespace World::Editor
{
	//
	//
	//     void AttachProjectSystems(Scene& scene) { scene.RegisterSystem<MySystem>(); }
	//     void DetachProjectSystems(Scene& scene) { scene.UnregisterSystem<MySystem>(); }
	//
	//
	struct GameProjectSystemRegistration
	{
		bool Ok = false;
		bool FileCreated = false;
		bool IncludeAdded = false;
		bool AttachAdded = false;
		bool DetachAdded = false;
		bool AlreadyRegistered = false;
		std::string Error;
		std::string Path;
	};

	GameProjectSystemRegistration RegisterProjectSystem(const std::filesystem::path& projectRoot,
		const std::string& systemName);

	std::string GameProjectSystemHeaderSource(const std::string& systemName);

	std::string GameProjectSkeletonSource();

	bool IsValidSystemIdentifier(const std::string& name);
}
