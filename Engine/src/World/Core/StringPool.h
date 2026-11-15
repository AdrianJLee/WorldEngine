#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace World
{
	// ---------------------------------------------------------------------------
	//
	//
	//
	//
	// ---------------------------------------------------------------------------

	struct PathId
	{
		uint32_t Value = 0;
		constexpr bool IsValid() const { return Value != 0; }
		constexpr bool operator==(const PathId& other) const { return Value == other.Value; }
		constexpr bool operator!=(const PathId& other) const { return Value != other.Value; }
	};

	struct NameId
	{
		uint32_t Value = 0;
		constexpr bool IsValid() const { return Value != 0; }
		constexpr bool operator==(const NameId& other) const { return Value == other.Value; }
		constexpr bool operator!=(const NameId& other) const { return Value != other.Value; }
	};

	//
	class WLD_API StringPool
	{
	public:
		static StringPool& Get();

		static std::string NormalizePath(std::string_view path);

		PathId InternPath(std::string_view logicalPath);
		NameId InternName(std::string_view name);

		const std::string& PathOf(PathId id) const;
		const std::string& NameOf(NameId id) const;

		std::size_t Count() const;
		std::size_t BytesInUse() const;

	private:
		StringPool() = default;
		StringPool(const StringPool&) = delete;
		StringPool& operator=(const StringPool&) = delete;

		struct Table
		{
			std::deque<std::string> Storage;
			std::unordered_map<std::string_view, uint32_t> Index;
			std::size_t Bytes = 0;
		};

		uint32_t Intern(Table& table, const std::string& value);
		static const std::string& Lookup(const Table& table, uint32_t id);

		mutable std::shared_mutex m_Mutex;
		Table m_Paths;
		Table m_Names;
	};
}

namespace std
{
	template <> struct hash<World::PathId>
	{
		std::size_t operator()(const World::PathId& id) const noexcept { return hash<uint32_t>()(id.Value); }
	};
	template <> struct hash<World::NameId>
	{
		std::size_t operator()(const World::NameId& id) const noexcept { return hash<uint32_t>()(id.Value); }
	};
}
