#pragma once

#include "World/Core/Export.h"
#include "World/Level/Core/ChunkHeader.h"
#include "World/Level/Core/ChunkTypes.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World::Level
{
	//
	struct ChunkIndexEntry
	{
		uint64_t ChunkID{ 0 };
		std::string File;
		ChunkBounds Bounds;
		uint32_t EntityCount{ 0 };
		uint32_t DataLayerMask{ 0 };
	};

	class WLD_API ChunkIndex
	{
	public:
		static constexpr const char* FileName = "index.yaml";

		const std::vector<ChunkIndexEntry>& Entries() const { return m_Entries; }
		std::vector<ChunkIndexEntry>& Entries() { return m_Entries; }
		bool IsEmpty() const { return m_Entries.empty(); }

		std::filesystem::path ResolveFile(const std::filesystem::path& indexDir,
			const ChunkIndexEntry& entry) const;

		static bool Parse(const std::string& yaml, ChunkIndex* out, std::string* error = nullptr);
		static bool LoadFromFile(const std::filesystem::path& path, ChunkIndex* out,
			std::string* error = nullptr);
		static bool Save(const std::filesystem::path& path, const ChunkIndex& index,
			std::string* error = nullptr);

	private:
		std::vector<ChunkIndexEntry> m_Entries;
	};
}
