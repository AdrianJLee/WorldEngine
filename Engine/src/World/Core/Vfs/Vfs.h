#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace World::Vfs
{
	using Path = std::string;

	WLD_API bool Normalize(std::string_view raw, Path& out, std::error_code& ec);

	enum class Source : uint8_t { None = 0, Directory, Package };

	struct StatInfo
	{
		Source source = Source::None;
		std::string mountId;
		uint64_t size = 0;
		bool isDirectory = false;
	};

	class WLD_API IVfsProvider
	{
	public:
		virtual ~IVfsProvider() = default;
		virtual Source SourceType() const = 0;
		virtual bool Open(const Path& path, std::vector<uint8_t>& out, std::error_code& ec) const = 0;
		virtual bool Stat(const Path& path, StatInfo& out, std::error_code& ec) const = 0;
	};

	using ProviderPtr = std::shared_ptr<IVfsProvider>;
	using MountId = uint64_t;

	class WLD_API Vfs
	{
	public:
		MountId Mount(std::string id, ProviderPtr provider, int priority);
		bool Unmount(MountId id);
		size_t MountCount() const;
		void Clear();
		bool Resolve(const Path& path, StatInfo& out, std::error_code& ec) const;
		bool Read(const Path& path, std::vector<uint8_t>& out, std::error_code& ec) const;
		bool Stat(const Path& path, StatInfo& out, std::error_code& ec) const { return Resolve(path, out, ec); }
		bool Exists(const Path& path) const;

	private:
		struct MountEntry
		{
			MountId id = 0;
			std::string name;
			ProviderPtr provider;
			int priority = 0;
			uint64_t sequence = 0;
		};

		const MountEntry* ResolveMount(const Path& normalized, StatInfo& out) const;
		bool ResolveUnlocked(const Path& path, StatInfo& out, std::error_code& ec) const;

		mutable std::shared_mutex m_Mutex;
		std::vector<MountEntry> m_Mounts;
		MountId m_NextId = 1;
		uint64_t m_Sequence = 0;
	};

}
