#include "WUI/Common/AssetOpenService.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"

namespace World::Editor::AssetOpenService
{
	namespace fs = std::filesystem;

	bool Resolve(const std::string& input, AssetOpenTarget& out, std::string& error)
	{
		out = {};
		error.clear();
		const auto reject = [&] {
			error = Wui::Tr("asset.open.missing", "Asset not found or outside the content roots") + " · " + input;
			return false;
		};
		if (input.empty() || input.find('\0') != std::string::npos) return reject();
		try
		{
			AssetOpenTarget target;
			auto logical = input;
			std::replace(logical.begin(), logical.end(), '\\', '/');
			const auto marker = AssetSearch::Lower(logical).find(".watlas#");
			if (marker != std::string::npos)
			{
				target.Sprite = logical.substr(marker + 8);
				if (target.Sprite.empty()) return reject();
				logical.resize(marker + 7);
			}
			const auto path = fs::u8path(logical);
			if (path.is_absolute())
			{
				logical.clear();
				for (const auto* root : { &Paths::AssetRoot(), &Paths::EngineContentRoot() })
				{
					if (root->empty()) continue;
					std::error_code ec;
					const auto relative = fs::relative(path, *root, ec);
					if (ec || relative.empty() || relative.has_root_path() || *relative.begin() == "..") continue;
					logical = (root == &Paths::EngineContentRoot() ? "engine/" : "") + relative.generic_u8string();
					break;
				}
			}
			// Resolve a logical path in its declared mount only, even if an
			// unrelated file of the same name exists in the process directory.
			if (!AssetSearch::Normalize(logical, true)) return reject();
			target.Logical = logical;
			target.File = AssetSearch::DiskPath(logical);
			// Legacy aliases such as assets/ may also be literal project folders.
			// Never dispatch a different file than the one the browser selected.
			std::error_code identityError;
			if (path.is_absolute() && !fs::equivalent(path, target.File, identityError)) return reject();
			target.Type = DescribeAssetType(target.File, false);
			out = std::move(target);
			return true;
		}
		catch (const std::exception& ex)
		{
			error = Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + input + " · " + ex.what();
			return false;
		}
	}
}
