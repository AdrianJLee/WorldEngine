#include "wldpch.h"

#include "World/Core/StringPool.h"

#include <filesystem>
#include <mutex>
#include <utility>

namespace World
{
	namespace
	{
		const std::string kEmpty;
	}

	StringPool& StringPool::Get()
	{
		static StringPool instance;
		return instance;
	}

	std::string StringPool::NormalizePath(std::string_view path)
	{
		if (path.empty())
			return std::string();

		std::string unified(path);
		for (char& c : unified)
		{
			if (c == '\\')
				c = '/';
		}

		std::string normalized = std::filesystem::path(unified).lexically_normal().generic_string();

		while (normalized.size() > 1 && normalized.back() == '/')
			normalized.pop_back();

		if (normalized == ".")
			normalized.clear();

		return normalized;
	}

	uint32_t StringPool::Intern(Table& table, const std::string& value)
	{
		if (value.empty())
			return 0;

		const auto found = table.Index.find(std::string_view(value));
		if (found != table.Index.end())
			return found->second;

		table.Storage.push_back(value);
		const uint32_t id = static_cast<uint32_t>(table.Storage.size());
		const std::string& stored = table.Storage.back();
		table.Index.emplace(std::string_view(stored), id);
		table.Bytes += stored.capacity() + 1 + sizeof(void*) * 2;
		return id;
	}

	const std::string& StringPool::Lookup(const Table& table, uint32_t id)
	{
		if (id == 0 || id > table.Storage.size())
			return kEmpty;
		return table.Storage[static_cast<std::size_t>(id) - 1];
	}

	PathId StringPool::InternPath(std::string_view logicalPath)
	{
		if (logicalPath.empty())
			return {};
		// Stored keys are already canonical. Repeated texture and material
		// lookups usually supply this exact spelling, including case.
		{
			std::shared_lock<std::shared_mutex> lock(m_Mutex);
			const auto found = m_Paths.Index.find(logicalPath);
			if (found != m_Paths.Index.end())
				return PathId { found->second };
		}
		// Intern rechecks under the write lock after normalizing aliases.
		const std::string normalized = NormalizePath(logicalPath);
		if (normalized.empty())
			return PathId {};

		std::unique_lock<std::shared_mutex> lock(m_Mutex);
		return PathId { Intern(m_Paths, normalized) };
	}

	NameId StringPool::InternName(std::string_view name)
	{
		if (name.empty())
			return NameId {};

		std::unique_lock<std::shared_mutex> lock(m_Mutex);
		return NameId { Intern(m_Names, std::string(name)) };
	}

	const std::string& StringPool::PathOf(PathId id) const
	{
		std::shared_lock<std::shared_mutex> lock(m_Mutex);
		return Lookup(m_Paths, id.Value);
	}

	const std::string& StringPool::NameOf(NameId id) const
	{
		std::shared_lock<std::shared_mutex> lock(m_Mutex);
		return Lookup(m_Names, id.Value);
	}

	std::size_t StringPool::Count() const
	{
		std::shared_lock<std::shared_mutex> lock(m_Mutex);
		return m_Paths.Storage.size() + m_Names.Storage.size();
	}

	std::size_t StringPool::BytesInUse() const
	{
		std::shared_lock<std::shared_mutex> lock(m_Mutex);
		return m_Paths.Bytes + m_Names.Bytes;
	}
}
