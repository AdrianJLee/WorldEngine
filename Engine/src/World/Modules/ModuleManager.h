#pragma once

#include "World/Core/Export.h"

#include "World/Modules/WeModule.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "World/Utils/DynamicLibrary.h"

namespace World
{
	class WorldContext;
}

namespace World::Modules
{
	class WLD_API ModuleManager
	{
	public:
		ModuleManager() = default;
		~ModuleManager() = default;
		ModuleManager(const ModuleManager&) = delete;
		ModuleManager& operator=(const ModuleManager&) = delete;
		enum class Status : uint8_t
		{
			Ok,
			NotFound,
			LoadFailed,
			MissingEntry,
			AbiMismatch,
			RegistrationFailed,
			AlreadyLoaded,
			NotSafePoint,
		};

		static const char* StatusName(Status status);

		Status Load(const std::filesystem::path& path, WorldContext& context, std::string* error = nullptr);
		Status UnloadAt(size_t index, WorldContext& context, std::string* error = nullptr);
		Status Unload(const std::string& moduleId, WorldContext& context, std::string* error = nullptr);
		const WeModule* FindById(const std::string& moduleId) const;
		std::filesystem::path PathOf(const std::string& moduleId) const;
		void UnloadAll(WorldContext& context);
		size_t Count() const { return m_Entries.size(); }

	private:
		struct Entry
		{
			std::string Path;
			std::unique_ptr<World::DynamicLibrary> Library;
			const WeModule* Module = nullptr;
		};

		std::vector<Entry> m_Entries;
	};
}
