#pragma once

#include "World/Asset/ModelImportSettings.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace World
{
	namespace Editor
	{
		//
		//
		//
		class ModelImportWatch
		{
		public:
			ModelImportWatch() = default;
			~ModelImportWatch();

			ModelImportWatch(const ModelImportWatch&) = delete;
			ModelImportWatch& operator=(const ModelImportWatch&) = delete;

			using SkipProbe = std::function<bool(const std::string& modelLogicalPath)>;
			void SetSkipProbe(SkipProbe probe) { m_SkipProbe = std::move(probe); }

			void Poll(double deltaSeconds);
			void Pump();
			void Shutdown();

			static constexpr double kRescanSeconds = 2.0;
			static constexpr double kStableSeconds = 2.0;
			static constexpr double kFingerprintPollSeconds = 0.5;
			static constexpr double kDeferredRetrySeconds = 0.5;
			static constexpr std::size_t kMaxWatchedModels = 4096;

			std::size_t WatchedModelCount() const { return m_Models.size(); }
			std::size_t WatchedSourceCount() const { return m_Sources.size(); }
			std::size_t DeferredCount() const { return m_Deferred.size(); }

		private:
			struct Fingerprint
			{
				std::uintmax_t Size = 0;
				std::filesystem::file_time_type Mtime {};
				bool StampValid = false;
				bool HashKnown = false;
				std::string Hash;
				std::string PendingHash;
				std::uintmax_t PendingSize = 0;
				std::filesystem::file_time_type PendingMtime {};
				bool Pending = false;
				double PendingSeconds = 0.0;
			};

			struct WatchModel
			{
				std::string AssetLogical;
				std::string SourceLogical;
				std::filesystem::path SourceAbsolute;
			};

			struct ModelStamp
			{
				std::uintmax_t Size = 0;
				std::filesystem::file_time_type Mtime {};
				bool Valid = false;
				std::string SourceLogical;
				double RetryProbeAt = 0.0;
			};

			struct ReimportRequest
			{
				uint64_t Serial = 0;
				std::filesystem::path ContentRoot;
				std::string AssetLogical;
				std::string SourceLogical;
				std::string SourceAbsolute;
				Asset::ModelImportSettings Settings;
				std::string SettingsWarning;
				std::uintmax_t BaselineSize = 0;
				std::filesystem::file_time_type BaselineMtime {};
				bool BaselineValid = false;
			};

			struct StagedFile
			{
				std::filesystem::path Temporary;
				std::filesystem::path Target;
			};

			struct ReimportOutcome
			{
				uint64_t Serial = 0;
				std::filesystem::path ContentRoot;
				std::string AssetLogical;
				std::string SourceLogical;
				bool Success = false;
				std::string Error;
				std::vector<StagedFile> Staged;
				double ElapsedMs = 0.0;
				std::uintmax_t BaselineSize = 0;
				std::filesystem::file_time_type BaselineMtime {};
				bool BaselineValid = false;
			};

			void Rescan();
			void PollAsyncRescan();
			void ApplyRescanResult(std::vector<WatchModel>&& models,
				std::vector<std::filesystem::path>&& sources,
				std::unordered_map<std::string, ModelStamp>&& stamps);
			void UpdateFingerprint(const std::filesystem::path& sourceAbsolute, Fingerprint& state,
				double deltaSeconds, std::vector<std::filesystem::path>& outStableChanges);
			void EnqueueForSource(const std::filesystem::path& sourceAbsolute);
			bool EnqueueReimport(const std::string& assetLogical, bool announceDeferral = true);
			bool EnqueueReimport(const WatchModel& model, bool announceDeferral = true);
			void RetryDeferred();
			void DropStagedFiles(const std::vector<StagedFile>& staged);
			void WorkerLoop();

			SkipProbe m_SkipProbe;
			std::filesystem::path m_ContentRoot;
			double m_RescanTimer = 0.0;
			double m_FingerprintTimer = 0.0;
			double m_DeferredTimer = 0.0;
			std::vector<WatchModel> m_Models;
			std::vector<std::filesystem::path> m_Sources;
			std::unordered_map<std::string, ModelStamp> m_ModelStamps;
			std::size_t m_ReportedModelCount = ~std::size_t { 0 };
			std::size_t m_ReportedSourceCount = ~std::size_t { 0 };
			std::unordered_map<std::string, Fingerprint> m_Fingerprints;
			struct HashTaskResult
			{
				std::uintmax_t Size = 0;
				std::filesystem::file_time_type Mtime {};
				bool Ok = false;
				std::string Hash;
			};
			struct RescanSnapshot
			{
				std::filesystem::path ContentRoot;
				std::vector<WatchModel> Models;
				std::vector<std::filesystem::path> Sources;
				std::unordered_map<std::string, ModelStamp> Stamps;
			};
			std::unordered_map<std::string, std::future<HashTaskResult>> m_PendingHashes;
			std::future<RescanSnapshot> m_RescanFuture;
			bool m_RescanRunning = false;
			std::vector<std::string> m_Deferred;

			std::thread m_Worker;
			std::mutex m_Mutex;
			std::condition_variable m_Cv;
			std::unordered_map<std::string, ReimportRequest> m_Pending;
			std::deque<std::string> m_PendingOrder;
			std::unordered_map<std::string, ReimportOutcome> m_Ready;
			std::deque<std::string> m_ReadyOrder;
			uint64_t m_Serial = 0;
			bool m_Shutdown = false;
		};
	}
}
