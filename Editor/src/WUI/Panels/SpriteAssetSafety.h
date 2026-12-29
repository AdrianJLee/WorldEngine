#pragma once

#include "World/Core/UUID.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiAccessibility.h"
#include "WUI/Common/AdaptiveToolbar.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#ifdef _WIN32
#include <Windows.h>
#endif

namespace World::SpriteFiles
{
	namespace fs = std::filesystem;

	inline std::string Text(const char* zh, const char* en)
	{
		return Wui::GetLanguage().rfind("zh", 0) == 0 ? zh : en;
	}

	inline void Readout(Wui::WuiContext& ctx, const std::string& key, const Wui::WuiRect& rect,
		const std::string& text, const Wui::WuiColor& color, float size)
	{
		Wui::LiteralLabel(ctx, rect, text, color, size);
		auto& tree = Wui::WuiAccessibility::Get();
		if (!tree.Enabled() || !ctx.ClipAllows(rect)) return;
		Wui::WuiAccessNode node;
		node.Id = Wui::HashId(key.c_str());
		node.Window = tree.CurrentWindow();
		node.Panel = tree.CurrentPanel();
		node.Kind = "text";
		node.Label = node.Value = text;
		node.Rect = rect;
		node.Interactive = false;
		tree.Register(node);
	}

	inline std::string Changed()
	{
		return Text("文件不可用或磁盘版本已变更，未覆盖原文件。", "File unavailable or changed on disk. Original not overwritten.");
	}

	inline std::string WriteFailure()
	{
		return Text("无法写入或验证资产。", "Cannot write or verify the asset.");
	}

	inline fs::path Resolve(std::string path)
	{
		std::replace(path.begin(), path.end(), '\\', '/');
		if (fs::u8path(path).is_absolute()) return fs::u8path(path);
		if (path.rfind("engine/", 0) == 0) return Paths::EngineContentRoot() / fs::u8path(path.substr(7));
		if (path.rfind("assets/", 0) == 0) path.erase(0, 7);
		return Paths::AssetRoot() / fs::u8path(path);
	}

	inline std::string ReadSource(const fs::path& file)
	{
		std::ifstream input(file, std::ios::binary);
		std::string bytes((std::istreambuf_iterator<char>(input)), {});
		if (!input.is_open() || input.bad() || bytes.empty()) throw std::runtime_error(Changed());
		return bytes;
	}

	inline bool Unchanged(const fs::path& path, const fs::path& original, fs::file_time_type stamp,
		const std::string& bytes)
	{
		std::error_code ec;
		return !original.empty() && fs::canonical(path, ec) == original && !ec
			&& fs::last_write_time(original, ec) == stamp && !ec && ReadSource(original) == bytes;
	}

	// Stage a complete, independently deserialized file on the target volume.
	// A private directory lets a failed replacement retain its recovery copy.
	struct Stage
	{
		fs::path Directory, File;
		explicit Stage(const fs::path& parent)
			: Directory(parent / (".sprite-" + std::to_string(static_cast<uint64_t>(UUID())))),
			  File(Directory / "asset.tmp")
		{
			if (!fs::create_directory(Directory)) throw std::runtime_error(WriteFailure());
		}

		~Stage()
		{
			std::error_code ec;
			fs::remove(File, ec);
			fs::remove(Directory, ec); // Non-empty recovery directories are retained.
		}

		template<class Asset>
		void Write(const std::string& bytes)
		{
			std::ofstream output(File, std::ios::binary);
			output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
			output.close();
			if (!output) throw std::runtime_error(WriteFailure());
			const auto written = ReadSource(File);
			Asset loaded;
			if (written != bytes || !loaded.DeserializeYaml(written) || loaded.SerializeYaml() != bytes)
				throw std::runtime_error(WriteFailure());
		}

		void PublishNew(const fs::path& target)
		{
#ifdef _WIN32
			if (!MoveFileExW(File.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
				throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
#else
			fs::create_hard_link(File, target);
#endif
		}

		void Replace(const fs::path& target, const std::string& previous, const std::string& next)
		{
			const auto backup = Directory / "original.bak";
			const auto recovery = Text("请检查资产及保留的原件", "Check the asset and its retained original") +
				" · " + backup.generic_u8string();
#ifdef _WIN32
			if (!ReplaceFileW(target.c_str(), File.c_str(), backup.c_str(), 0, nullptr, nullptr))
			{
				const std::error_code error(static_cast<int>(GetLastError()), std::system_category());
				if (fs::exists(backup)) throw std::runtime_error(recovery);
				throw std::system_error(error);
			}
#else
			fs::create_hard_link(target, backup);
			fs::rename(File, target);
#endif
			try
			{
				if (ReadSource(backup) != previous || ReadSource(target) != next)
					throw std::runtime_error(recovery);
			}
			catch (const std::exception&) { throw std::runtime_error(recovery); }
			std::error_code ignored;
			fs::remove(backup, ignored);
		}
	};


	inline bool WritableProjectAsset(const fs::path& file)
	{
		std::error_code ec;
		const auto relative = fs::relative(file, Paths::AssetRoot(), ec);
		return !ec && !relative.empty() && !relative.has_root_path() && *relative.begin() != "..";
	}

	template<class Asset>
	bool Save(const Asset& asset, const fs::path& target, const fs::path& original,
		std::string& baseline, std::string& status)
	{
		try
		{
			if (original.empty() || fs::canonical(target) != original || !WritableProjectAsset(original)
				|| baseline.empty() || ReadSource(original) != baseline)
				throw std::runtime_error(Changed());
			const auto bytes = asset.SerializeYaml();
			Stage stage(original.parent_path());
			stage.Write<Asset>(bytes);
			if (fs::canonical(target) != original || ReadSource(original) != baseline)
				throw std::runtime_error(Changed());
			stage.Replace(original, baseline, bytes);
			baseline = bytes;
			return true;
		}
		catch (const std::exception& error)
		{
			status = std::string(error.what()) + " · " + target.generic_u8string();
			return false;
		}
	}

	inline fs::path CopyPath(const fs::path& source)
	{
		for (unsigned i = 1; ; ++i)
		{
			const auto name = source.stem().u8string() + "_copy_" + std::to_string(i) + source.extension().u8string();
			const auto next = source.parent_path() / fs::u8path(name);
			if (!fs::exists(next)) return next;
		}
	}

	enum class Choice { None, Save, Disk, Cancel };

	inline Choice ChooseVersion(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme,
		const std::string& id, const std::string& label)
	{
		Readout(ctx, id + ".label", {rect.X + 8, rect.Y + 8, rect.W - 16, 24}, label, theme.Text, theme.FontSizeBody);
		Editor::AdaptiveToolbar bar(ctx, {rect.X + 8, rect.Y + 40, rect.W - 16, 0});
		const auto button = [&](const char* key, const std::string& name) {
			return Wui::Button(ctx, Wui::HashId((id + key).c_str()), bar.Button(name), name, theme);
		};
		if (button(".cancel", Text("取消", "Cancel"))) return Choice::Cancel;
		if (button(".saved", Text("使用已保存版本", "Use saved version"))) return Choice::Disk;
		if (button(".apply", Text("保存并应用", "Save and apply"))) return Choice::Save;
		return Choice::None;
	}
}
