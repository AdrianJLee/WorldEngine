#pragma once

#include <cstdint>
#include <filesystem>
#include <future>
#include <string>
#include <unordered_map>

namespace World::Editor
{
	//
	//
	class EngineShaderHotReload
	{
	public:
		static constexpr double kDebounceSeconds = 0.15;
		static constexpr double kScanIntervalSeconds = 0.5;

		EngineShaderHotReload() = default;
		~EngineShaderHotReload();

		bool Poll(double deltaSeconds);

		void SetRoot(const std::filesystem::path& root) { m_Root = root; }
		const std::filesystem::path& Root() const { return m_Root; }

		bool Available() const;

		void Shutdown();

	private:
		struct FileStampCache
		{
			std::uintmax_t Size = 0;
			std::filesystem::file_time_type Mtime {};
			uint64_t Hash = 0;
		};
		struct AsyncScanResult
		{
			std::unordered_map<std::string, uint64_t> Map;
			std::unordered_map<std::string, FileStampCache> Cache;
		};

		static AsyncScanResult ScanRoot(const std::filesystem::path& root,
			const std::unordered_map<std::string, FileStampCache>& priorCache);
		void Scan(std::unordered_map<std::string, uint64_t>& out) const;
		static bool HashFile(const std::filesystem::path& path, uint64_t& out);
		void ReportChanges(const std::unordered_map<std::string, uint64_t>& before,
			const std::unordered_map<std::string, uint64_t>& after) const;

		std::filesystem::path m_Root;
		std::unordered_map<std::string, uint64_t> m_Stable;
		std::unordered_map<std::string, uint64_t> m_Pending;
		mutable std::unordered_map<std::string, FileStampCache> m_FileCache;
		std::future<AsyncScanResult> m_ScanFuture;
		bool m_ScanRunning = false;
		double m_PendingElapsed = 0.0;
		double m_ScanElapsed = kScanIntervalSeconds;
		bool m_HasBaseline = false;
		bool m_HasPending = false;
	};
}
