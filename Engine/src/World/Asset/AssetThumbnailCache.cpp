#include "World/Utils/Paths.h"
#include <fstream>
#include "wldpch.h"
#include "World/Asset/AssetThumbnailCache.h"
#include "World/WUI/WuiContext.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace World
{
	AssetThumbnailCache& AssetThumbnailCache::Get()
	{
		static AssetThumbnailCache s_Instance;
		return s_Instance;
	}

	AssetCategory AssetThumbnailCache::DetectCategory(std::string_view path)
	{
		// Rendering families only. Resolve compound document suffixes before
		// ordinary Luau, and use the atlas part of a sprite key for its icon.
		const auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
		constexpr std::string_view atlas = ".watlas";
		for (auto fragment = path.find('#'); fragment != std::string_view::npos; fragment = path.find('#', fragment + 1))
			if (fragment >= atlas.size() && std::equal(atlas.begin(), atlas.end(), path.begin() + (fragment - atlas.size()),
				[&](char a, char b) { return a == lower(b); }))
				return AssetCategory::Texture;
		const auto dot = path.rfind('.');
		if (dot == std::string_view::npos) return AssetCategory::Unknown;
		std::string ext(path.substr(dot));
		std::transform(ext.begin(), ext.end(), ext.begin(), lower);
		if (ext == ".wui" || ext == ".wuitheme" || ext == ".wuipackage" ||
			(ext == ".luau" && dot >= 3 && path[dot-3] == '.' &&
				lower(path[dot-2]) == 'u' && lower(path[dot-1]) == 'i'))
			return AssetCategory::UI;

		if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" ||
		    ext == ".bmp" || ext == ".dds" || ext == ".hdr" || ext == ".webp" || ext == ".wtex" ||
		    ext == ".watlas" || ext == ".wanim" || ext == ".wtilemap" || ext == ".wruletile")
		{
			return AssetCategory::Texture;
		}

		if (ext == ".wmat" || ext == ".mat" || ext == ".material" || ext == ".wphysmat" || ext == ".physmat")
		{
			return AssetCategory::Material;
		}

		if (ext == ".obj" || ext == ".fbx" || ext == ".gltf" || ext == ".glb" ||
		    ext == ".mesh" || ext == ".wmodel")
		{
			return AssetCategory::Mesh;
		}

		if (ext == ".prefab" || ext == ".wprefab")
		{
			return AssetCategory::Prefab;
		}

		if (ext == ".luau" || ext == ".lua")
		{
			return AssetCategory::Script;
		}

		if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac" ||
		    ext == ".waudio" || ext == ".wsound" || ext == ".washader" || ext == ".wsynth")
		{
			return AssetCategory::Audio;
		}

		if (ext == ".wscene" || ext == ".scene" || ext == ".wlevel" || ext == ".level")
		{
			return AssetCategory::Level;
		}

		if (ext == ".wcurve")
		{
			return AssetCategory::Curve;
		}

		if (ext == ".slang")
		{
			return AssetCategory::Shader;
		}

		if (ext == ".wseq")
		{
			return AssetCategory::Sequence;
		}
		if (ext == ".wcloth")
			return AssetCategory::Cloth;
		if (ext == ".wmm")
		{
			return AssetCategory::MotionMatching;
		}

		if (ext == ".wvfx" || ext == ".wparticle" || ext == ".wvfxmod")
		{
			return AssetCategory::VFX;
		}

		return AssetCategory::Unknown;
	}

	bool AssetThumbnailCache::IsLodAssetPath(std::string_view path)
	{
		const size_t slash = path.find_last_of("/\\");
		const std::string_view filename = (slash == std::string_view::npos) ? path : path.substr(slash + 1);
		if (filename.empty())
			return false;
		const size_t dot = filename.rfind('.');
		if (dot != std::string_view::npos)
		{
			const std::string_view ext = filename.substr(dot);
			if (ext.size() == 4 && ext[0] == '.'
				&& std::tolower(static_cast<unsigned char>(ext[1])) == 'l'
				&& std::tolower(static_cast<unsigned char>(ext[2])) == 'o'
				&& std::tolower(static_cast<unsigned char>(ext[3])) == 'd')
			{
				return true;
			}
		}
		const std::string_view stem = (dot == std::string_view::npos) ? filename : filename.substr(0, dot);
		size_t digitStart = stem.size();
		while (digitStart > 0 && stem[digitStart - 1] >= '0' && stem[digitStart - 1] <= '9')
			--digitStart;
		if (digitStart == stem.size() || digitStart < 3)
			return false;
		const bool isLodWord = std::tolower(static_cast<unsigned char>(stem[digitStart - 3])) == 'l'
			&& std::tolower(static_cast<unsigned char>(stem[digitStart - 2])) == 'o'
			&& std::tolower(static_cast<unsigned char>(stem[digitStart - 1])) == 'd';
		if (!isLodWord)
			return false;
		if (digitStart == 3)
			return true;
		const char sep = stem[digitStart - 4];
		return sep == '_' || sep == '-' || sep == '.';
	}

	void AssetThumbnailCache::RegisterThumbnail(const std::string& path, const ThumbnailInfo& info)
	{
		ThumbnailInfo stored = info;
		stored.Path = path;
		stored.Probed = false;
		if (stored.Category == AssetCategory::Unknown)
			stored.Category = DetectCategory(path);

		m_Thumbnails[path] = std::move(stored);
	}

	bool AssetThumbnailCache::HasThumbnail(const std::string& path) const
	{
		return m_Thumbnails.find(path) != m_Thumbnails.end();
	}

	const ThumbnailInfo* AssetThumbnailCache::GetThumbnail(const std::string& path) const
	{
		auto it = m_Thumbnails.find(path);
		if (it != m_Thumbnails.end())
			return &it->second;
		return nullptr;
	}

	ThumbnailInfo* AssetThumbnailCache::GetThumbnail(const std::string& path)
	{
		auto it = m_Thumbnails.find(path);
		if (it != m_Thumbnails.end())
			return &it->second;
		return nullptr;
	}

	uint64_t AssetThumbnailCache::GetOrCreateTextureId(const std::string& path)
	{
		if (path.empty())
			return 0;

		auto it = m_Thumbnails.find(path);
		if (it != m_Thumbnails.end())
		{
			if (it->second.TextureId != 0)
				return it->second.TextureId;
			if (it->second.Probed)
				return 0;
		}

		ThumbnailInfo& info = (it != m_Thumbnails.end()) ? it->second : GetOrCreateThumbnail(path);
		AssetCategory cat = info.Category != AssetCategory::Unknown ? info.Category : DetectCategory(path);

		std::string ext = std::filesystem::u8path(path).extension().generic_u8string();
		std::transform(ext.begin(), ext.end(), ext.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		const bool isNonRaster2D = (ext == ".watlas" || ext == ".wanim"
			|| ext == ".wtilemap" || ext == ".wruletile");

		if (cat == AssetCategory::Texture && !isNonRaster2D)
		{
			bool failed = false;
			const uint64_t id = Wui::ResolveTextureThumbnailWithHook(path, &failed);
			if (id != 0)
			{
				info.TextureId = id;
				info.IsReady = true;
				return id;
			}
			if (failed)
				info.Probed = true;
			return 0;
		}

		if (!info.SidecarPath.empty())
		{
			bool failed = false;
			const uint64_t id = Wui::ResolveTextureThumbnailWithHook(info.SidecarPath, &failed);
			if (id != 0)
			{
				info.TextureId = id;
				info.IsReady = true;
				return id;
			}
			if (failed)
				info.Probed = true;
			return 0;
		}

		const std::filesystem::path assetRoot = Paths::AssetRoot();
		const std::filesystem::path engineRoot = Paths::EngineContentRoot();
		std::string normPath = path;
		std::replace(normPath.begin(), normPath.end(), '\\', '/');
		std::string engineSubpath;
		if (normPath.rfind("Engine/content/", 0) == 0 || normPath.rfind("engine/content/", 0) == 0)
			engineSubpath = normPath.substr(15);
		else if (normPath.rfind("engine/", 0) == 0 || normPath.rfind("Engine/", 0) == 0)
			engineSubpath = normPath.substr(7);

		std::vector<std::string> candidates;
		if (!engineSubpath.empty())
		{
			candidates.push_back(engineSubpath + ".png");
			auto sFs = std::filesystem::u8path(engineSubpath);
			std::string sRep = sFs.replace_extension(".png").generic_u8string();
			if (sRep != engineSubpath)
				candidates.push_back(sRep);
		}
		else
		{
			candidates.push_back(path + ".png");
			auto fsPath = std::filesystem::u8path(path);
			std::string rep = fsPath.replace_extension(".png").generic_u8string();
			if (rep != path)
				candidates.push_back(rep);
		}

		for (const auto& cand : candidates)
		{
			std::error_code ec;
			if (!engineSubpath.empty())
			{
				std::filesystem::path fullCand = engineRoot / std::filesystem::u8path(cand);
				if (std::filesystem::exists(fullCand, ec))
				{
					info.SidecarPath = fullCand.generic_u8string();
					bool failed = false;
					const uint64_t id = Wui::ResolveTextureThumbnailWithHook(info.SidecarPath, &failed);
					if (id != 0)
					{
						info.TextureId = id;
						info.IsReady = true;
						return id;
					}
					if (failed)
						info.Probed = true;
					return 0;
				}
			}
			else
			{
				std::filesystem::path fullCand = assetRoot / std::filesystem::u8path(cand);
				if (std::filesystem::exists(fullCand, ec) || std::filesystem::exists(std::filesystem::u8path(cand), ec))
				{
					info.SidecarPath = cand;
					bool failed = false;
					const uint64_t id = Wui::ResolveTextureThumbnailWithHook(info.SidecarPath, &failed);
					if (id != 0)
					{
						info.TextureId = id;
						info.IsReady = true;
						return id;
					}
					if (failed)
						info.Probed = true;
					return 0;
				}
			}
		}
		info.Probed = true;
		return 0;
	}

	ThumbnailInfo& AssetThumbnailCache::GetOrCreateThumbnail(const std::string& path)
	{
		auto it = m_Thumbnails.find(path);
		if (it != m_Thumbnails.end())
			return it->second;

		ThumbnailInfo info;
		info.Path = path;
		info.Category = DetectCategory(path);
		info.TextureId = 0;
		info.Width = 64;
		info.Height = 64;
		info.IsReady = false;

		auto [insertedIt, success] = m_Thumbnails.emplace(path, std::move(info));
		return insertedIt->second;
	}

	void AssetThumbnailCache::Clear()
	{
		m_Thumbnails.clear();
	}

	size_t AssetThumbnailCache::Count() const
	{
		return m_Thumbnails.size();
	}
}
