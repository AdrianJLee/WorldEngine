#include "Integrations/EngineShaderHotReload.h"

#include "World/Core/Log.h"
#include "World/Renderer/Renderer.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <vector>

namespace World::Editor
{
	namespace
	{
		std::filesystem::path DefaultRoot()
		{
#ifdef WLD_WORLD_DIR
			return std::filesystem::path(WLD_WORLD_DIR) / "assets" / "shaders";
#else
			return {};
#endif
		}

		uint64_t HashBytes(const void* data, std::size_t size)
		{
			constexpr uint64_t offsetBasis = 0xcbf29ce484222325ull;
			constexpr uint64_t prime = 0x100000001b3ull;
			uint64_t hash = offsetBasis;
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (std::size_t index = 0; index < size; ++index)
			{
				hash ^= bytes[index];
				hash *= prime;
			}
			return hash;
		}
	}

	bool EngineShaderHotReload::HashFile(const std::filesystem::path& path, uint64_t& out)
	{
		std::ifstream file(path, std::ios::binary | std::ios::ate);
		if (!file)
			return false;
		const std::streamsize size = file.tellg();
		if (size < 0)
			return false;
		std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
		file.seekg(0, std::ios::beg);
		if (size > 0 && !file.read(reinterpret_cast<char*>(bytes.data()), size))
			return false;
		out = bytes.empty() ? 0xcbf29ce484222325ull : HashBytes(bytes.data(), bytes.size());
		return true;
	}

	bool EngineShaderHotReload::Available() const
	{
		std::error_code error;
		return !m_Root.empty() && std::filesystem::is_directory(m_Root, error);
	}

	void EngineShaderHotReload::Shutdown()
	{
		if (m_ScanFuture.valid())
			m_ScanFuture.wait();
		m_ScanRunning = false;
		m_Stable.clear();
		m_Pending.clear();
		m_FileCache.clear();
		m_PendingElapsed = 0.0;
		m_ScanElapsed = kScanIntervalSeconds;
		m_HasBaseline = false;
		m_HasPending = false;
	}

	EngineShaderHotReload::~EngineShaderHotReload()
	{
		Shutdown();
	}

	EngineShaderHotReload::AsyncScanResult EngineShaderHotReload::ScanRoot(const std::filesystem::path& root,
		const std::unordered_map<std::string, FileStampCache>& priorCache)
	{
		AsyncScanResult result;
		std::error_code error;
		std::filesystem::recursive_directory_iterator iterator(
			root, std::filesystem::directory_options::skip_permission_denied, error);
		const std::filesystem::recursive_directory_iterator end;
		while (!error && iterator != end)
		{
			const std::filesystem::directory_entry& entry = *iterator;
			std::error_code entryError;
			if (entry.is_regular_file(entryError) && entry.path().extension() == ".slang")
			{
				const std::filesystem::path relative =
					std::filesystem::relative(entry.path(), root, entryError);
				const std::string key = entryError ? entry.path().filename().string()
					: relative.generic_string();

				std::error_code stampError;
				const std::uintmax_t size = entry.file_size(stampError);
				const std::filesystem::file_time_type mtime =
					stampError ? std::filesystem::file_time_type {} : entry.last_write_time(stampError);

				uint64_t hash = 0;
				bool haveHash = false;
				if (!stampError)
				{
					const auto cached = priorCache.find(key);
					if (cached != priorCache.end()
						&& cached->second.Size == size && cached->second.Mtime == mtime)
					{
						hash = cached->second.Hash;
						haveHash = true;
					}
				}
				if (!haveHash)
					haveHash = HashFile(entry.path(), hash);

				if (haveHash)
				{
					result.Map[key] = hash;
					if (!stampError)
						result.Cache.emplace(key, FileStampCache { size, mtime, hash });
				}
			}
			iterator.increment(error);
		}
		return result;
	}

	void EngineShaderHotReload::Scan(std::unordered_map<std::string, uint64_t>& out) const
	{
		AsyncScanResult result = ScanRoot(m_Root, m_FileCache);
		out = std::move(result.Map);
		m_FileCache.swap(result.Cache);
	}

	void EngineShaderHotReload::ReportChanges(const std::unordered_map<std::string, uint64_t>& before,
		const std::unordered_map<std::string, uint64_t>& after) const
	{
		for (const auto& [name, hash] : after)
		{
			const auto found = before.find(name);
			if (found == before.end())
				WLD_CORE_INFO("[shader-hot-reload] engine shader added: {0}", name);
			else if (found->second != hash)
				WLD_CORE_INFO("[shader-hot-reload] engine shader changed: {0}", name);
		}
		for (const auto& [name, hash] : before)
		{
			if (after.find(name) == after.end())
				WLD_CORE_INFO("[shader-hot-reload] engine shader removed: {0}", name);
		}
	}

	bool EngineShaderHotReload::Poll(double deltaSeconds)
	{
		if (m_Root.empty())
			m_Root = DefaultRoot();
		if (!Available())
			return false;
		if (const char* switchValue = std::getenv("WLD_SHADER_HOTRELOAD"))
		{
			if (std::string(switchValue) == "0")
				return false;
		}

		const double clampedDelta = std::max(0.0, deltaSeconds);
		if (!m_HasBaseline)
		{
			std::unordered_map<std::string, uint64_t> current;
			Scan(current);
			m_Stable = std::move(current);
			m_Pending.clear();
			m_PendingElapsed = 0.0;
			m_HasBaseline = true;
			m_HasPending = false;
			WLD_CORE_INFO("[shader-hot-reload] engine shader watch baseline: {0} file(s) under {1}",
				m_Stable.size(), m_Root.string());
			return false;
		}

		bool haveCompletedScan = false;
		std::unordered_map<std::string, uint64_t> current;
		if (m_ScanRunning && m_ScanFuture.valid()
			&& m_ScanFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
		{
			AsyncScanResult res = m_ScanFuture.get();
			m_ScanRunning = false;
			current = std::move(res.Map);
			m_FileCache.swap(res.Cache);
			haveCompletedScan = true;
		}

		if (!haveCompletedScan)
		{
			m_ScanElapsed += clampedDelta;
			if (!m_ScanRunning && m_ScanElapsed >= kScanIntervalSeconds)
			{
				m_ScanElapsed = 0.0;
				const std::filesystem::path root = m_Root;
				auto cacheCopy = m_FileCache;
				m_ScanRunning = true;
				m_ScanFuture = std::async(std::launch::async,
					[root, cacheCopy = std::move(cacheCopy)]() {
						return ScanRoot(root, cacheCopy);
					});
			}
			if (m_HasPending)
				m_PendingElapsed += clampedDelta;
			return false;
		}

		if (current == m_Stable)
		{
			m_Pending.clear();
			m_PendingElapsed = 0.0;
			m_HasPending = false;
			return false;
		}

		if (!m_HasPending || current != m_Pending)
		{
			m_Pending = std::move(current);
			m_HasPending = true;
			m_PendingElapsed = 0.0;
			return false;
		}

		m_PendingElapsed += std::max(0.0, deltaSeconds);
		if (m_PendingElapsed < kDebounceSeconds)
			return false;

		ReportChanges(m_Stable, m_Pending);
		m_Stable = m_Pending;
		m_Pending.clear();
		m_PendingElapsed = 0.0;
		m_HasPending = false;

		const ShaderReloadResult result = Renderer::ReloadShaders();
		WLD_CORE_INFO("[shader-hot-reload] engine shader change triggered reload: owners={0} "
			"pipelines={1} failed={2}{3}", result.Owners, result.Pipelines, result.Failed,
			result.Error.empty() ? std::string() : (" (" + result.Error + ")"));
		return true;
	}
}
