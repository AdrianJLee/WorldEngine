#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include "World/Core/Export.h"

namespace World
{
	//
	//
	struct AssetTypeDesc
	{
		std::string Id;
		std::string Label;
		std::string Term;
		std::string Extension;
		uint64_t Icon = 0;
		int SortOrder = 100;
		bool IsFolder = false;
		std::function<bool(const std::filesystem::path& dir, std::string* error)> Create;
	};

	class WLD_API AssetTypeRegistry
	{
	public:
		static AssetTypeRegistry& Get();

		void Register(AssetTypeDesc desc);
		bool Unregister(const std::string& id);
		void Clear();
		size_t Size() const { return m_Types.size(); }
		const std::vector<AssetTypeDesc>& All() const { return m_Types; }
		std::vector<AssetTypeDesc> Sorted() const;
		const AssetTypeDesc* Find(const std::string& id) const;

	private:
		std::vector<AssetTypeDesc> m_Types;
	};
}
