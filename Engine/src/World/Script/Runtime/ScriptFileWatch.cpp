#include "wldpch.h"
#include "World/Script/Runtime/ScriptFileWatch.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

namespace World
{
	namespace
	{
		bool IsWatchableScriptEntry(const std::filesystem::directory_entry& entry)
		{
			std::error_code ec;
			if (!entry.is_regular_file(ec) || ec)
				return false;
			const std::string ext = entry.path().extension().string();
			return ext == ".luau" || ext == ".lua";
		}

		std::string NormalizeLogicalPrefix(const std::string& prefix)
		{
			std::string result = prefix;
			for (char& ch : result)
			{
				if (ch == '\\')
					ch = '/';
			}
			while (result.size() >= 2 && result[0] == '.' && result[1] == '/')
				result.erase(0, 2);
			while (!result.empty() && result.front() == '/')
				result.erase(0, 1);
			if (!result.empty() && result.back() != '/')
				result.push_back('/');
			return result;
		}
	}

	ScriptFileWatch::ScriptFileWatch(double debounceSeconds)
	{
		if (std::isfinite(debounceSeconds) && debounceSeconds > 0.0)
			m_DebounceSeconds = debounceSeconds;
	}

	void ScriptFileWatch::Watch(const std::string& logicalPath)
	{
		if (logicalPath.empty())
			return;
		Entry entry;
		entry.Stable = FingerprintScriptSource(logicalPath);
		entry.Pending = entry.Stable;
		std::filesystem::path diskPath;
		if (ResolveScriptDiskPath(logicalPath, diskPath))
		{
			std::error_code ec;
			const auto wt = std::filesystem::last_write_time(diskPath, ec);
			const uintmax_t sz = ec ? 0 : std::filesystem::file_size(diskPath, ec);
			if (!ec)
			{
				entry.DiskPath = std::move(diskPath);
				entry.LastDiskWrite = wt;
				entry.LastDiskSize = sz;
				entry.HasDiskStat = true;
			}
		}
		m_Entries[logicalPath] = std::move(entry);
	}

	void ScriptFileWatch::Unwatch(const std::string& logicalPath)
	{
		m_Entries.erase(logicalPath);
	}

	void ScriptFileWatch::Clear()
	{
		m_Entries.clear();
	}

	std::vector<std::string> ScriptFileWatch::SyncDirectory(const std::filesystem::path& rootDir,
		const std::string& logicalPrefix, bool recursive,
		std::vector<std::string>* outRemoved)
	{
		std::vector<std::string> newlyAdded;
		const std::string prefix = NormalizeLogicalPrefix(logicalPrefix);
		std::unordered_set<std::string> present;

		std::error_code ec;
		if (std::filesystem::is_directory(rootDir, ec) && !ec)
		{
			const auto handleEntry = [&](const std::filesystem::directory_entry& entry)
			{
				if (!IsWatchableScriptEntry(entry))
					return;
				std::error_code relEc;
				const std::filesystem::path rel = std::filesystem::relative(entry.path(), rootDir, relEc);
				if (relEc || rel.empty())
					return;
				const std::string logical = prefix + rel.generic_string();
				present.insert(logical);
				if (!IsWatched(logical))
				{
					Watch(logical);
					newlyAdded.push_back(logical);
				}
			};

			if (recursive)
			{
				std::filesystem::recursive_directory_iterator it(
					rootDir, std::filesystem::directory_options::skip_permission_denied, ec);
				std::filesystem::recursive_directory_iterator end;
				for (; !ec && it != end; it.increment(ec))
					handleEntry(*it);
			}
			else
			{
				std::filesystem::directory_iterator it(rootDir, ec);
				std::filesystem::directory_iterator end;
				for (; !ec && it != end; it.increment(ec))
					handleEntry(*it);
			}
		}

		if (!prefix.empty())
		{
			std::vector<std::string> removed;
			for (const auto& [path, entry] : m_Entries)
			{
				if (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
					present.find(path) == present.end())
				{
					removed.push_back(path);
				}
			}
			std::sort(removed.begin(), removed.end());
			for (const std::string& path : removed)
			{
				m_Entries.erase(path);
				if (outRemoved)
					outRemoved->push_back(path);
			}
		}

		std::sort(newlyAdded.begin(), newlyAdded.end());
		return newlyAdded;
	}

	std::vector<std::string> ScriptFileWatch::WatchedPaths() const
	{
		std::vector<std::string> paths;
		paths.reserve(m_Entries.size());
		for (const auto& [path, entry] : m_Entries)
			paths.push_back(path);
		std::sort(paths.begin(), paths.end());
		return paths;
	}

	bool ScriptFileWatch::IsWatched(const std::string& logicalPath) const
	{
		return m_Entries.find(logicalPath) != m_Entries.end();
	}

	std::vector<std::string> ScriptFileWatch::Poll(double deltaSeconds)
	{
		std::vector<std::string> changed;
		if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0)
			deltaSeconds = 0.0;

		for (auto& [path, entry] : m_Entries)
		{
			if (entry.HasDiskStat && !entry.HasPending)
			{
				std::error_code ec;
				const auto wt = std::filesystem::last_write_time(entry.DiskPath, ec);
				const uintmax_t sz = ec ? 0 : std::filesystem::file_size(entry.DiskPath, ec);
				if (!ec && wt == entry.LastDiskWrite && sz == entry.LastDiskSize)
					continue;
				if (!ec)
				{
					entry.LastDiskWrite = wt;
					entry.LastDiskSize = sz;
				}
				else
				{
					entry.HasDiskStat = false;
				}
			}
			else if (!entry.HasDiskStat && !entry.HasPending)
			{
				std::filesystem::path diskPath;
				if (ResolveScriptDiskPath(path, diskPath))
				{
					std::error_code ec;
					const auto wt = std::filesystem::last_write_time(diskPath, ec);
					const uintmax_t sz = ec ? 0 : std::filesystem::file_size(diskPath, ec);
					if (!ec)
					{
						entry.DiskPath = std::move(diskPath);
						entry.LastDiskWrite = wt;
						entry.LastDiskSize = sz;
						entry.HasDiskStat = true;
					}
				}
			}
			const ScriptSourceFingerprint current = FingerprintScriptSource(path);
			if (current == entry.Stable)
			{
				entry.HasPending = false;
				entry.Elapsed = 0.0;
				continue;
			}
			if (!entry.HasPending || current != entry.Pending)
			{
				entry.Pending = current;
				entry.HasPending = true;
				entry.Elapsed = 0.0;
				continue;
			}
			entry.Elapsed += deltaSeconds;
			if (entry.Elapsed >= m_DebounceSeconds)
			{
				entry.Stable = entry.Pending;
				entry.HasPending = false;
				entry.Elapsed = 0.0;
				changed.push_back(path);
			}
		}

		std::sort(changed.begin(), changed.end());
		return changed;
	}

	std::vector<std::string> ScriptFileWatch::PollNow()
	{
		const auto now = std::chrono::steady_clock::now();
		double delta = 0.0;
		if (m_HasLastPoll)
			delta = std::chrono::duration<double>(now - m_LastPoll).count();
		m_LastPoll = now;
		m_HasLastPoll = true;
		return Poll(delta);
	}
}