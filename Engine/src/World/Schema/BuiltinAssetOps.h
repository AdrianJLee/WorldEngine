#pragma once

//

#include "World/Core/Core.h"
#include "World/Core/AssetRef.h"
#include "World/Core/InlineString.h"
#include "World/Core/Log.h"
#include "World/Core/StringPool.h"
#include "World/Schema/Schema.h"

namespace World::Schema
{
	template <>
	struct AssetOps<World::AssetRef>
	{
		static std::string GetPath(const World::AssetRef& asset)
		{
			return std::string(World::StringPool::Get().PathOf(asset.Path));
		}

		static void SetPath(World::AssetRef& asset, const std::string& path)
		{
			const World::PathId next = path.empty()
				? World::PathId() : World::StringPool::Get().InternPath(path);
			if (next != asset.Path)
				asset.Identity = World::AssetId {};
			asset.Path = next;
		}

		static uint64_t GetIdentity(const World::AssetRef& asset) { return asset.Identity.Value; }
		static void SetIdentity(World::AssetRef& asset, uint64_t identity)
		{
			asset.Identity = World::AssetId { identity };
		}
	};

	template <std::size_t N>
	struct TextOps<World::InlineString<N>>
	{
		static std::string GetText(const World::InlineString<N>& text)
		{
			return std::string(text.View());
		}

		static void SetText(World::InlineString<N>& text, const std::string& value)
		{
			if (!text.Assign(value))
			{
				WLD_CORE_WARN("[schema] text field truncated to {0} chars (input was {1})",
					World::InlineString<N>::Capacity(), value.size());
			}
		}
	};

	template <>
	struct NameOps<World::NameId>
	{
		static std::string GetName(World::NameId id)
		{
			return std::string(World::StringPool::Get().NameOf(id));
		}

		static void SetName(World::NameId& id, const std::string& name)
		{
			id = name.empty() ? World::NameId() : World::StringPool::Get().InternName(name);
		}
	};

	template <>
	struct AssetOps<World::PathId>
	{
		static std::string GetPath(const World::PathId& id)
		{
			return std::string(World::StringPool::Get().PathOf(id));
		}

		static void SetPath(World::PathId& id, const std::string& path)
		{
			id = path.empty() ? World::PathId() : World::StringPool::Get().InternPath(path);
		}
	};
}
