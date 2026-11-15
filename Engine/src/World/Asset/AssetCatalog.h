#pragma once

#include "World/Core/AssetId.h"
#include "World/Core/Export.h"
#include "World/Core/StringPool.h"

#include "World/Core/Export.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	class WorldContext;

	// ---------------------------------------------------------------------------
	//
	//
	//
	//
	// ---------------------------------------------------------------------------
	class WLD_API AssetCatalog
	{
	public:
		static bool IsIdentifiedAssetPath(const std::string& logicalPath);

		std::size_t Scan(const std::string& contentRootAbsolute);

		void Register(const std::string& logicalPath, AssetId identity);
		void RefreshPath(const std::filesystem::path& absolute, const std::string& contentRootAbsolute);
		void Unregister(const std::string& logicalPath);

		PathId FindPath(AssetId identity) const;
		AssetId FindIdentity(PathId path) const;

		void Clear();
		std::size_t Size() const { return m_ByIdentity.size(); }
		std::size_t Skipped() const { return m_Skipped; }
		std::vector<std::string> Describe() const;

	private:
		std::unordered_map<AssetId, PathId> m_ByIdentity;
		std::unordered_map<PathId, AssetId> m_ByPath;
		std::size_t m_Skipped = 0;
	};

	//
	//
	WLD_API AssetCatalog& EnsureAssetCatalog(WorldContext& context);
	WLD_API void RefreshAssetCatalog(WorldContext& context, const std::string& logicalPath);
}