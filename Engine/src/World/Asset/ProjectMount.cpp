#include "wldpch.h"
#include "World/Asset/ProjectMount.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Vfs/DirectoryProvider.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Utils/Paths.h"

#include <cctype>
#include <string_view>

namespace World::Asset
{
	namespace
	{
		bool StartsWithCaseInsensitive(std::string_view text, std::string_view prefix)
		{
			if (text.size() < prefix.size())
				return false;
			for (size_t i = 0; i < prefix.size(); ++i)
			{
				if (std::tolower(static_cast<unsigned char>(text[i]))
					!= std::tolower(static_cast<unsigned char>(prefix[i])))
					return false;
			}
			return true;
		}

		bool ExtractEngineSubpath(const World::Vfs::Path& raw, World::Vfs::Path& outSubpath, std::error_code& ec)
		{
			World::Vfs::Path normalized;
			if (!World::Vfs::Normalize(raw, normalized, ec))
				return false;
			if (StartsWithCaseInsensitive(normalized, "engine/content/"))
			{
				outSubpath = normalized.substr(15);
				return !outSubpath.empty();
			}
			if (StartsWithCaseInsensitive(normalized, "engine/"))
			{
				outSubpath = normalized.substr(7);
				return !outSubpath.empty();
			}
			ec = std::make_error_code(std::errc::no_such_file_or_directory);
			return false;
		}

		class EngineContentProvider final : public World::Vfs::IVfsProvider
		{
		public:
			explicit EngineContentProvider(std::filesystem::path engineContentRoot)
				: m_Inner(std::move(engineContentRoot))
			{
			}

			World::Vfs::Source SourceType() const override { return World::Vfs::Source::Directory; }

			bool Open(const World::Vfs::Path& path, std::vector<uint8_t>& out, std::error_code& ec) const override
			{
				World::Vfs::Path subpath;
				if (!ExtractEngineSubpath(path, subpath, ec))
					return false;
				return m_Inner.Open(subpath, out, ec);
			}

			bool Stat(const World::Vfs::Path& path, World::Vfs::StatInfo& out, std::error_code& ec) const override
			{
				World::Vfs::Path subpath;
				if (!ExtractEngineSubpath(path, subpath, ec))
					return false;
				return m_Inner.Stat(subpath, out, ec);
			}

		private:
			World::Vfs::DirectoryProvider m_Inner;
		};
	}

	void MountProjectContent(World::WorldContext& context)
	{
		World::Vfs::Vfs& vfs = context.Vfs();
		bool published = false;

		std::filesystem::path manifestPath;
		if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			std::string error;
			World::Asset::ProjectManifest manifest;
			if (World::Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
			{
				const std::filesystem::path contentRoot = manifest.ResolveContentRoot(manifestPath);
				std::error_code dirEc;
				published = std::filesystem::is_regular_file(manifestPath.parent_path() / "runtime.package", dirEc);
				// LevelCatalog and the input map loader use the native filesystem.
				// Their small boot directory must never mask packaged resources.
				if (!published && std::filesystem::is_directory(contentRoot, dirEc))
					vfs.Mount("dir:game-assets",
						std::make_shared<World::Vfs::DirectoryProvider>(contentRoot), 100);

				for (const std::string& package : manifest.Packages)
				{
					std::filesystem::path pakPath = manifestPath.parent_path() / package;
					std::error_code existsEc;
					if (!published && !std::filesystem::is_regular_file(pakPath, existsEc))
						pakPath = std::filesystem::current_path() / package;
					if (!std::filesystem::is_regular_file(pakPath, existsEc))
					{
						WLD_CORE_INFO("Package '{0}' not present (development layout)", package);
						continue;
					}
					std::error_code openEc;
					std::shared_ptr<World::Vfs::PackageProvider> provider =
						World::Vfs::PackageProvider::Open(pakPath, openEc);
					if (!provider)
					{
						WLD_CORE_ERROR("Failed to mount package '{0}': {1}",
							pakPath.string(), openEc.message());
						continue;
					}
					vfs.Mount("pak:" + package, std::move(provider), 10);
					WLD_CORE_INFO("Mounted package '{0}'", pakPath.string());
				}
			}
			else
			{
				WLD_CORE_WARN("Failed to load manifest '{0}': {1}", manifestPath.string(), error);
			}
		}
		else
		{
			WLD_CORE_INFO("[mount] Running in standalone editor mode (no project loaded; use launcher wizard to create or open a project)");
		}

		// Mount built-in Engine/content strictly under explicit 'engine/' / 'Engine/content/' prefixes.
		// Priority 5 sits below project assets (100) and cooked packages (10) so packaged builds
		// resolve shipped assets from .wpak while dev builds still see Engine/content.
		const std::filesystem::path engineContentRoot = World::Paths::EngineContentRoot();
		std::error_code engineEc;
		if (!published && !engineContentRoot.empty() && std::filesystem::is_directory(engineContentRoot, engineEc))
		{
			vfs.Mount("dir:engine-content",
				std::make_shared<EngineContentProvider>(engineContentRoot), 5);
		}

		World::ShaderCompiler::SetArtifactResolver(
			[&vfs](const std::string& logical, std::vector<uint8_t>& out)
			{
				std::error_code readEc;
				return vfs.Read(logical, out, readEc) && !out.empty();
			});
	}
}
