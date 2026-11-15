#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace World
{
	// ---------------------------------------------------------------------------
	//
	//
	// ---------------------------------------------------------------------------
	class WLD_API ResourceTable
	{
	public:
		ResourceTable() = default;
		~ResourceTable() { Clear(); }
		ResourceTable(const ResourceTable&) = delete;
		ResourceTable& operator=(const ResourceTable&) = delete;

		template <typename T, typename... Args>
		T& Emplace(Args&&... args)
		{
			static_assert(!std::is_const_v<T> && !std::is_reference_v<T>,
				"ResourceTable stores concrete object types");
			Remove<T>();
			auto* object = new T(std::forward<Args>(args)...);
			m_Entries.emplace(Key<T>(), Entry { object, &Destroy<T> });
			return *object;
		}

		template <typename T>
		T* TryGet() { return static_cast<T*>(Raw(Key<T>())); }

		template <typename T>
		const T* TryGet() const { return static_cast<const T*>(Raw(Key<T>())); }

		template <typename T>
		T& Get()
		{
			T* found = TryGet<T>();
			if (!found)
				throw std::logic_error("ResourceTable: missing resource '" + Key<T>() + "'");
			return *found;
		}

		template <typename T>
		const T& Get() const
		{
			const T* found = TryGet<T>();
			if (!found)
				throw std::logic_error("ResourceTable: missing resource '" + Key<T>() + "'");
			return *found;
		}

		template <typename T>
		bool Has() const { return m_Entries.find(Key<T>()) != m_Entries.end(); }

		template <typename T>
		bool Remove()
		{
			const auto found = m_Entries.find(Key<T>());
			if (found == m_Entries.end())
				return false;
			found->second.Destroy(found->second.Object);
			m_Entries.erase(found);
			return true;
		}

		void Clear()
		{
			for (auto& [key, entry] : m_Entries)
				entry.Destroy(entry.Object);
			m_Entries.clear();
		}

		std::size_t Size() const { return m_Entries.size(); }

		std::vector<std::string> TypeNames() const
		{
			std::vector<std::string> names;
			names.reserve(m_Entries.size());
			for (const auto& [key, entry] : m_Entries)
				names.push_back(key);
			return names;
		}

	private:
		struct Entry
		{
			void* Object = nullptr;
			void (*Destroy)(void*) = nullptr;
		};

		template <typename T>
		static std::string Key() { return std::string(typeid(T).name()); }

		template <typename T>
		static void Destroy(void* object) { delete static_cast<T*>(object); }

		void* Raw(const std::string& key)
		{
			const auto found = m_Entries.find(key);
			return found == m_Entries.end() ? nullptr : found->second.Object;
		}

		const void* Raw(const std::string& key) const
		{
			const auto found = m_Entries.find(key);
			return found == m_Entries.end() ? nullptr : found->second.Object;
		}

		std::unordered_map<std::string, Entry> m_Entries;
	};
}