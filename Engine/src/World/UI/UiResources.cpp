#include "wldpch.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiLuauDocument.h"
#include "World/Core/Application.h"
#include "World/Core/Log.h"
#include "World/Core/EngineHostMode.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiTextureRegistry.h"
#include <fstream>
#include <algorithm>
#include <cctype>

namespace World::UI
{
	namespace fs = std::filesystem;
	namespace
	{
		std::string Logical(const fs::path& path)
		{
			auto p = path.lexically_normal();
			if (p.is_absolute())
				p = p.lexically_relative(Paths::AssetRoot());
			if (p.empty() || p.is_absolute() || *p.begin() == "..") return {};
			return p.generic_u8string();
		}

		fs::path Physical(const fs::path& path, const std::string& logical)
		{
			if (path.is_absolute()) return path;
			if (logical.empty()) return {};
			if (logical.rfind("engine/", 0) == 0)
				return Paths::EngineContentRoot() / fs::u8path(logical.substr(7));
			return Paths::AssetRoot() / fs::u8path(logical);
		}
	}

	bool IsUiLayoutModule(const fs::path& path)
	{
		auto name = path.filename().u8string();
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
		return name.size() >= 8 && name.compare(name.size()-8, 8, ".ui.luau") == 0;
	}

	bool CompileUiLayout(std::string_view source, std::string& cooked, std::string& error)
	{
		UiDocument doc, check;
		if (!UiLuauDocument::Parse(source, doc, &error)) return false;
		cooked = "# WLD-UI-COOKED-1\n" + UiDocumentIO::Serialize(doc);
		return UiDocumentIO::Parse(cooked, check, &error) && UiDocumentsEquivalent(doc, check);
	}

	bool UiPackageOnly()
	{
		if (EngineEnvironment::IsPackaged()) return true;
		if (!EngineEnvironment::IsHeadless()) return false;
		std::error_code ec;
		return fs::is_regular_file(Paths::ProjectFile("runtime.package"), ec) ||
			fs::is_regular_file(Paths::ProjectFile("network.role"), ec);
	}

	bool UiResourceExists(const fs::path& path)
	{
		const auto logical = Logical(path);
		std::error_code ec;
		Vfs::StatInfo info;
		if (!logical.empty() && Application::HasInstance() && Application::Get().GetContext().Vfs().Stat(logical, info, ec))
			return !info.isDirectory && (!UiPackageOnly() || info.source == Vfs::Source::Package);
		return !UiPackageOnly() && fs::is_regular_file(Physical(path, logical), ec);
	}

	bool ReadUiBytes(const fs::path& path, std::vector<uint8_t>& bytes)
	{
		bytes.clear();
		const auto logical = Logical(path);
		std::error_code ec;
		const bool packaged = UiPackageOnly();
		if (!logical.empty() && Application::HasInstance())
		{
			auto& vfs = Application::Get().GetContext().Vfs();
			Vfs::StatInfo info;
			if (packaged && (!vfs.Stat(logical, info, ec) || info.source != Vfs::Source::Package))
				return false;
			if (vfs.Read(logical, bytes, ec))
			{
				if (packaged) WLD_CORE_TRACE("[ui] resource={0} source={1} bytes={2}", logical, info.mountId, bytes.size());
				return !bytes.empty();
			}
		}
		if (packaged) return false;
		auto disk = Physical(path, logical);
		std::ifstream in(disk, std::ios::binary);
		if (!in && path.is_relative() && !logical.empty())
			in.open(path, std::ios::binary);
		if (!in) return false;
		bytes.assign(std::istreambuf_iterator<char>(in), {});
		return !in.bad() && !bytes.empty();
	}

	uint64_t ResolveUiTexture(const std::string& path)
	{
		if (path.empty()) return 0;
		if (auto id = Wui::ResolveTextureWithHook(path)) return id;
		if (!Application::HasInstance() || Logical(fs::u8path(path)).empty()) return 0;
		auto texture = TextureLibrary::Get().Get(path, true);
		return texture ? Wui::WuiTextureRegistry::Get().Register(texture) : 0;
	}

	void StageUiResources(const fs::path& cookedRoot, bool copyEngineAssets)
	{
		const auto ui = cookedRoot / "ui";
		if (fs::is_directory(ui))
		{
			std::vector<fs::path> pages;
			for (const auto& entry : fs::directory_iterator(ui))
				if (entry.is_regular_file() && ResolveUiEntry(entry.path().filename().generic_u8string(), {}).Mode == UiEntryMode::Document)
					pages.push_back(entry.path().filename());
			const auto index = ui / ".wui-default";
			if (!pages.empty())
			{
				std::ofstream file(index, std::ios::binary | std::ios::trunc);
				file << std::min_element(pages.begin(), pages.end())->generic_u8string();
				file.close();
				if (!file) throw std::runtime_error("Could not stage UI page index");
			}
			else fs::remove(index);
		}
		if (!copyEngineAssets) return;
		const auto source = Paths::EngineContentRoot() / "ui";
		if (!fs::is_directory(source)) throw std::runtime_error("Missing engine UI resources: " + source.u8string());
		for (const auto& entry : fs::recursive_directory_iterator(source))
		{
			if (!entry.is_regular_file() || entry.is_symlink()) continue;
			const auto ext = entry.path().extension();
			if (ext != ".ttf" && ext != ".wuitheme" && ext != ".watlas" && ext != ".png" &&
				ext != ".wtex" && ext != ".txt" && ext != ".md") continue;
			const auto destination = cookedRoot / "engine/ui" / entry.path().lexically_relative(source);
			fs::create_directories(destination.parent_path());
			fs::copy_file(entry.path(), destination, fs::copy_options::overwrite_existing);
		}
	}
}
