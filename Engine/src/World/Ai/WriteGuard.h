#pragma once

#include "World/Core/Export.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace World::Ai
{
	struct WLD_API WritePermission
	{
		std::string roleId;
		uint32_t stage = 0;
		std::vector<std::string> allowedGlobs;
		std::vector<std::string> deniedGlobs;
	};

	class WLD_API WriteGuard
	{
	public:
		static WriteGuard& Get();

		WriteGuard() = default;
		~WriteGuard() = default;

		bool CanWrite(const std::string& targetPath,
			const std::string& projectRoot,
			const WritePermission* perm,
			std::string& outReason) const;

		static WritePermission GetDefaultPermissionForRole(const std::string& roleId);

		bool RecordWrite(const std::string& targetPath,
			const std::string& projectRoot,
			const std::string& roleId,
			const std::string& sessionId);

		bool IsEngineSourceTree(const std::filesystem::path& path) const;

		static bool MatchGlob(const std::string& pattern, const std::string& text);
	};
}
