#pragma once

//

#include "World/Core/Export.h"
#include "World/Script/Runtime/HotReload.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	class WLD_API ScriptFileWatch
	{
	public:
		static constexpr double kDefaultDebounceSeconds = 0.15;

		ScriptFileWatch() = default;
		explicit ScriptFileWatch(double debounceSeconds);

		void Watch(const std::string& logicalPath);
		void Unwatch(const std::string& logicalPath);
		void Clear();

		// Synchronizes watched .luau/.lua files under rootDir with logicalPrefix (e.g. "scripts/systems/").
		// Returns newly discovered logical paths in deterministic sorted order.
		// When outRemoved is non-null, appends removed logical paths in deterministic sorted order.
		std::vector<std::string> SyncDirectory(const std::filesystem::path& rootDir,
			const std::string& logicalPrefix, bool recursive = true,
			std::vector<std::string>* outRemoved = nullptr);
		std::vector<std::string> WatchedPaths() const;

		std::size_t Size() const { return m_Entries.size(); }
		bool IsWatched(const std::string& logicalPath) const;
		double DebounceSeconds() const { return m_DebounceSeconds; }

		std::vector<std::string> Poll(double deltaSeconds);
		std::vector<std::string> PollNow();

	private:
		struct Entry
		{
			ScriptSourceFingerprint Stable;
			ScriptSourceFingerprint Pending;
			double Elapsed = 0.0;
			bool HasPending = false;
			std::filesystem::path DiskPath;
			std::filesystem::file_time_type LastDiskWrite {};
			uintmax_t LastDiskSize = 0;
			bool HasDiskStat = false;
		};

		std::unordered_map<std::string, Entry> m_Entries;
		double m_DebounceSeconds = kDefaultDebounceSeconds;
		std::chrono::steady_clock::time_point m_LastPoll;
		bool m_HasLastPoll = false;
	};
}