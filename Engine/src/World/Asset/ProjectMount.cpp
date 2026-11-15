#include "wldpch.h"
#include "World/Asset/ProjectMount.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Vfs/DirectoryProvider.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/ShaderUtils.h"

namespace World::Asset
{
	void MountProjectContent(World::WorldContext& context)
	{
		World::Vfs::Vfs& vfs = context.Vfs();

		std::filesystem::path manifestPath;
		if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			std::string error;
			World::Asset::ProjectManifest manifest;
			if (World::Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
			{
				const std::filesystem::path contentRoot = manifest.ResolveContentRoot(manifestPath);
				std::error_code dirEc;
				if (std::filesystem::is_directory(contentRoot, dirEc))
					vfs.Mount("dir:game-assets",
						std::make_shared<World::Vfs::DirectoryProvider>(contentRoot), 100);

				for (const std::string& package : manifest.Packages)
				{
					std::filesystem::path pakPath = manifestPath.parent_path() / package;
					std::error_code existsEc;
					if (!std::filesystem::is_regular_file(pakPath, existsEc))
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

		World::ShaderCompiler::SetArtifactResolver(
			[&vfs](const std::string& logical, std::vector<uint8_t>& out)
			{
				std::error_code readEc;
				return vfs.Read(logical, out, readEc) && !out.empty();
			});
	}
}
