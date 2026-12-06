#include "wldpch.h"
#include "World/Script/Runtime/ScriptFileWatch.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace World
{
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
