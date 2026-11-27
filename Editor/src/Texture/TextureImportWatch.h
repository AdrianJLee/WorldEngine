#pragma once

#include "World/Renderer/Texture/TextureArtifact.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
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
		class TextureImportWatch
		{
		public:
			TextureImportWatch() = default;
			~TextureImportWatch();

			TextureImportWatch(const TextureImportWatch&) = delete;
			TextureImportWatch& operator=(const TextureImportWatch&) = delete;

			void Poll(double deltaSeconds);
			void Pump();
			void Shutdown();

			static constexpr double kRescanSeconds = 2.0;
			static constexpr double kStableSeconds = 2.0;
			static constexpr double kFingerprintPollSeconds = 0.5;
			static constexpr std::size_t kHeaderProbeBytes = 256 * 1024;
			static constexpr std::size_t kMaxWatchedAssets = 4096;

			std::size_t WatchedAssetCount() const { return m_Assets.size(); }
			std::size_t WatchedFileCount() const { return m_Files.size(); }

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

			struct WatchFile
			{
				std::string AssetLogical;
				std::filesystem::path Absolute;
			};

			struct BakeRequest
			{
				uint64_t Serial = 0;
				std::filesystem::path ContentRoot;
				std::string AssetLogical;
				std::string SourceLogical;
				std::string AbsoluteSource;
				std::vector<uint8_t> Bytes;
				TextureImportSettings Settings;
			};

			struct BakeOutcome
			{
				uint64_t Serial = 0;
				std::filesystem::path ContentRoot;
				std::string AssetLogical;
				std::string SourceLogical;
				bool Success = false;
				std::string Error;
				std::vector<uint8_t> Bytes;
				TextureArtifactHeader Header;
				double ElapsedMs = 0.0;
			};

			void Rescan();
			void PollAsyncRescan();
			void ApplyRescanResult(std::vector<WatchFile>&& files,
				std::vector<std::string>&& assets);
			void UpdateFingerprint(const WatchFile& file, Fingerprint& state, double deltaSeconds,
				std::vector<std::string>& outStableChanges);
			void EnqueueBake(const std::string& assetLogical);
			void WorkerLoop();

			std::filesystem::path m_ContentRoot;
			double m_RescanTimer = 0.0;
			double m_FingerprintTimer = 0.0;
			std::vector<WatchFile> m_Files;
			std::size_t m_ReportedAssetCount = ~std::size_t { 0 };
			std::size_t m_ReportedFileCount = ~std::size_t { 0 };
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
				std::vector<WatchFile> Files;
				std::vector<std::string> Assets;
			};
			std::unordered_map<std::string, std::future<HashTaskResult>> m_PendingHashes;
			std::future<RescanSnapshot> m_RescanFuture;
			bool m_RescanRunning = false;
			std::vector<std::string> m_Assets;

			std::thread m_Worker;
			std::mutex m_Mutex;
			std::condition_variable m_Cv;
			std::unordered_map<std::string, BakeRequest> m_Pending;
			std::deque<std::string> m_PendingOrder;
			std::unordered_map<std::string, BakeOutcome> m_Ready;
			std::deque<std::string> m_ReadyOrder;
			uint64_t m_Serial = 0;
			bool m_Shutdown = false;
		};
	}
}
