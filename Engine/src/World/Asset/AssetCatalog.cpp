#include "wldpch.h"

#include "World/Asset/AssetCatalog.h"

#include "World/Core/WorldContext.h"
#include "World/Utils/Paths.h"

#include "World/Asset/WModelIO.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <system_error>

namespace World
{
	namespace
	{
		std::string ReadHeadText(const std::filesystem::path& path, std::size_t maxBytes)
		{
			std::ifstream input(path, std::ios::binary);
			if (!input.is_open())
				return {};
			std::string buffer(maxBytes, '\0');
			input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			buffer.resize(static_cast<std::size_t>(input.gcount()));
			return buffer;
		}

	bool ReadIdentityFromFile(const std::filesystem::path& absolute, AssetId* out);

	std::string LowerExtension(const std::filesystem::path& path)
		{
			std::string extension = path.extension().generic_string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension;
		}

		bool IdentityFromHeadText(const std::string& text, AssetId* out)
		{
			std::istringstream stream(text);
			std::string line;
			while (std::getline(stream, line))
			{
				const std::size_t colon = line.find(':');
				if (colon == std::string::npos)
					continue;
				std::string key = line.substr(0, colon);
				std::transform(key.begin(), key.end(), key.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				const std::size_t firstNonSpace = key.find_first_not_of(" \t");
				if (firstNonSpace == std::string::npos || key[firstNonSpace] == '#')
					continue;
				if (key.compare(firstNonSpace, std::string::npos, "assetid") != 0)
					continue;
				std::string value = line.substr(colon + 1);
				const std::size_t begin = value.find_first_not_of(" \t\"");
				if (begin == std::string::npos)
					return false;
				const std::size_t end = value.find_last_not_of(" \t\r\n\"");
				return ParseAssetId(value.substr(begin, end - begin + 1), out);
			}
			return false;
		}
	bool ReadIdentityFromFile(const std::filesystem::path& absolute, AssetId* out)
	{
		const std::string extension = LowerExtension(absolute);
		if (extension == ".wmodel")
		{
			Asset::WModelData::MetaData meta;
			std::string metaError;
			if (!Asset::WModelIO::ReadMeta(absolute.string(), meta, &metaError))
				return false;
			if (!meta.Valid || !meta.Identity.IsValid())
				return false;
			*out = meta.Identity;
			return true;
		}
		if (extension != ".wmat" && extension != ".wtex" && extension != ".wpsd" && extension != ".wcloth")
			return false;
		return IdentityFromHeadText(ReadHeadText(absolute, 8192), out);
	}

	}

	bool AssetCatalog::IsIdentifiedAssetPath(const std::string& logicalPath)
	{
		const std::string extension = LowerExtension(std::filesystem::path(logicalPath));
		return extension == ".wmodel" || extension == ".wmat" || extension == ".wtex" || extension == ".wpsd" || extension == ".wcloth";
	}

	void AssetCatalog::Register(const std::string& logicalPath, AssetId identity)
	{
		if (logicalPath.empty() || !identity.IsValid())
			return;
		const PathId path = StringPool::Get().InternPath(logicalPath);

		if (const auto previous = m_ByPath.find(path); previous != m_ByPath.end())
			m_ByIdentity.erase(previous->second);
		if (const auto previous = m_ByIdentity.find(identity); previous != m_ByIdentity.end())
			m_ByPath.erase(previous->second);

		m_ByIdentity[identity] = path;
		m_ByPath[path] = identity;
	}

	void AssetCatalog::Unregister(const std::string& logicalPath)
	{
		const PathId path = StringPool::Get().InternPath(logicalPath);
		const auto found = m_ByPath.find(path);
		if (found == m_ByPath.end())
			return;
		m_ByIdentity.erase(found->second);
		m_ByPath.erase(found);
	}

	PathId AssetCatalog::FindPath(AssetId identity) const
	{
		const auto found = m_ByIdentity.find(identity);
		return found == m_ByIdentity.end() ? PathId() : found->second;
	}

	AssetId AssetCatalog::FindIdentity(PathId path) const
	{
		const auto found = m_ByPath.find(path);
		return found == m_ByPath.end() ? AssetId() : found->second;
	}

	void AssetCatalog::Clear()
	{
		m_ByIdentity.clear();
		m_ByPath.clear();
		m_Skipped = 0;
	}

	std::vector<std::string> AssetCatalog::Describe() const
	{
		std::vector<std::string> lines;
		lines.reserve(m_ByIdentity.size());
		for (const auto& [identity, path] : m_ByIdentity)
			lines.push_back(FormatAssetId(identity) + " -> " + std::string(StringPool::Get().PathOf(path)));
		std::sort(lines.begin(), lines.end());
		return lines;
	}

	std::size_t AssetCatalog::Scan(const std::string& contentRootAbsolute)
	{
		m_Skipped = 0;
		if (contentRootAbsolute.empty())
			return 0;

		std::error_code error;
		const std::filesystem::path root(contentRootAbsolute);
		if (!std::filesystem::is_directory(root, error))
			return 0;

		std::size_t registered = 0;
		for (std::filesystem::recursive_directory_iterator it(root, error), end; it != end; it.increment(error))
		{
			if (error)
			{
				error.clear();
				++m_Skipped;
				continue;
			}
			if (!it->is_regular_file(error))
				continue;
			const std::filesystem::path& absolute = it->path();
			const std::string extension = LowerExtension(absolute);
			if (extension != ".wmodel" && extension != ".wmat" && extension != ".wtex" && extension != ".wpsd" && extension != ".wcloth")
				continue;

			std::error_code relativeError;
			const std::string logical = std::filesystem::relative(absolute, root, relativeError).generic_string();
			if (relativeError || logical.empty())
				continue;

			AssetId identity;
			if (!ReadIdentityFromFile(absolute, &identity))
			{
				++m_Skipped;
				continue;
			}
			Register(logical, identity);
			++registered;
		}
		return registered;
	}
	void AssetCatalog::RefreshPath(const std::filesystem::path& absolute, const std::string& contentRootAbsolute)
	{
		if (contentRootAbsolute.empty())
			return;
		std::error_code relativeError;
		const std::string logical = std::filesystem::relative(
			absolute, std::filesystem::path(contentRootAbsolute), relativeError).generic_string();
		if (relativeError || logical.empty())
			return;

		std::error_code existsError;
		if (!std::filesystem::exists(absolute, existsError))
		{
			Unregister(logical);
			return;
		}

		AssetId identity;
		if (!ReadIdentityFromFile(absolute, &identity))
		{
			Unregister(logical);
			return;
		}
		Register(logical, identity);
	}

	AssetCatalog& EnsureAssetCatalog(WorldContext& context)
	{
		if (AssetCatalog* existing = context.Resources().TryGet<AssetCatalog>())
			return *existing;
		AssetCatalog& catalog = context.Resources().Emplace<AssetCatalog>();
		const std::string root = Paths::AssetRoot().string();
		const std::size_t identified = catalog.Scan(root);
		WLD_CORE_INFO("[asset] Asset catalog built: {0} items (skipped {1}) <- {2}", identified, catalog.Skipped(), root);
		const std::string engineRoot = Paths::EngineContentRoot().string();
		if (!engineRoot.empty() && engineRoot != root)
		{
			const std::size_t engineIdentified = catalog.Scan(engineRoot);
			WLD_CORE_INFO("[asset] Global engine asset catalog indexed: {0} items <- {1}", engineIdentified, engineRoot);
		}
		return catalog;
	}

	void RefreshAssetCatalog(WorldContext& context, const std::string& logicalPath)
	{
		if (logicalPath.empty())
			return;
		AssetCatalog& catalog = EnsureAssetCatalog(context);
		const std::filesystem::path root = Paths::AssetRoot();
		catalog.RefreshPath(root / std::filesystem::path(logicalPath), root.string());
	}
}
