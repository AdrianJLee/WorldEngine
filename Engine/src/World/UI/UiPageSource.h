#pragma once

#include "World/UI/UiDocument.h"

#include <array>
#include <memory>

namespace World::UI::Detail
{
	// Only an explicit game-page open may reuse parsed theme defaults. Editing,
	// hot reload and independent screen builds still parse their own inputs.
	class PageOpenScope
	{
	public:
		explicit PageOpenScope(const std::filesystem::path* root) : m_Previous(s_Root) { s_Root = root; }
		~PageOpenScope() { s_Root = m_Previous; }
		PageOpenScope(const PageOpenScope&) = delete;
		PageOpenScope& operator=(const PageOpenScope&) = delete;
		static const std::filesystem::path* Root() { return s_Root; }
	private:
		inline static thread_local const std::filesystem::path* s_Root = nullptr;
		const std::filesystem::path* m_Previous;
	};

	// Retain only immutable, decoded values. Every lookup follows a successful
	// VFS read and compares the whole source, including equal-size replacements.
	template<class Value, size_t Slots, size_t EntryBytes>
	class PageSourceCache
	{
	public:
		std::shared_ptr<const Value> Find(const std::filesystem::path& root, const std::filesystem::path& path,
			const std::vector<uint8_t>& source)
		{
			if (m_Root != root)
			{
				m_Entries = {};
				m_Root = root;
				m_Next = 0;
			}
			for (const auto& entry : m_Entries)
				if (entry.Parsed && entry.Path == path && entry.Source == source)
					return entry.Parsed;
			return {};
		}

		void Remember(const std::filesystem::path& path, std::vector<uint8_t>&& source,
			std::shared_ptr<const Value> value, size_t decodedBytes)
		{
			if (source.capacity() + path.native().size() * sizeof(std::filesystem::path::value_type)
				+ decodedBytes > EntryBytes) return;
			m_Entries[m_Next] = { path, std::move(source), std::move(value) };
			m_Next = (m_Next + 1) % Slots;
		}
	private:
		struct Entry
		{
			std::filesystem::path Path;
			std::vector<uint8_t> Source;
			std::shared_ptr<const Value> Parsed;
		};
		std::filesystem::path m_Root;
		std::array<Entry, Slots> m_Entries;
		size_t m_Next = 0;
	};

	// YAML aliases can expand into many strings even in a small source file.
	inline size_t PropertyBytes(const std::vector<UiProp>& props)
	{
		size_t bytes = props.capacity() * sizeof(UiProp);
		for (const auto& prop : props) bytes += prop.Name.capacity() + prop.Value.capacity() + 2;
		return bytes;
	}

	inline size_t StyleBytes(const std::vector<UiStyleDef>& styles)
	{
		size_t bytes = styles.capacity() * sizeof(UiStyleDef);
		for (const auto& style : styles) bytes += style.Id.capacity() + 1 + PropertyBytes(style.Props);
		return bytes;
	}
}
