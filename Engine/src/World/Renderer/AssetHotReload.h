#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	//
	struct WLD_API AssetFingerprint
	{
		uint64_t Value = 0;
		bool Exists = false;
		bool FromContent = false;
	};

	WLD_API bool ReadAssetBytes(const std::string& logicalPath, std::vector<uint8_t>& out,
		std::string* error = nullptr);
	WLD_API AssetFingerprint FingerprintAsset(const std::string& logicalPath,
		std::string* error = nullptr);

	class WLD_API AssetFileWatch
	{
	public:
		static constexpr double kDefaultDebounceSeconds = 0.15;

		AssetFileWatch() = default;
		explicit AssetFileWatch(double debounceSeconds, bool metadataFastPath = false);

		void SetMetadataFastPath(bool enabled) { m_MetadataFastPath = enabled; }
		bool MetadataFastPath() const { return m_MetadataFastPath; }

		void Watch(const std::string& logicalPath);
		void Unwatch(const std::string& logicalPath);
		void Clear();

		std::size_t Size() const { return m_Entries.size(); }
		bool IsWatched(const std::string& logicalPath) const;
		double DebounceSeconds() const { return m_DebounceSeconds; }
		std::vector<std::string> WatchedPaths() const;

		std::vector<std::string> Poll(double deltaSeconds);

	private:
		struct Entry
		{
			AssetFingerprint Stable;
			AssetFingerprint Pending;
			double Elapsed = 0.0;
			bool HasPending = false;
			std::uintmax_t DiskSize = 0;
			std::filesystem::file_time_type DiskMtime {};
			bool HasDiskStamp = false;
		};

		std::unordered_map<std::string, Entry> m_Entries;
		double m_DebounceSeconds = kDefaultDebounceSeconds;
		bool m_MetadataFastPath = false;
	};

	struct WLD_API AssetReloadFailure
	{
		std::string Path;
		std::string Error;
	};

	struct WLD_API AssetHotReloadReport
	{
		std::vector<std::string> ReloadedMaterials;
		std::vector<std::string> SkippedDirtyMaterials;
		std::vector<AssetReloadFailure> FailedMaterials;
		std::vector<std::string> InvalidatedTextures;
		std::vector<std::string> ChangedShaders;

		bool Any() const
		{
			return !ReloadedMaterials.empty() || !SkippedDirtyMaterials.empty()
				|| !FailedMaterials.empty() || !InvalidatedTextures.empty()
				|| !ChangedShaders.empty();
		}
	};
}
