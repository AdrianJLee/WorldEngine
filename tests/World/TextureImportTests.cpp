
#include "World/Core/Core.h"
#include "World/Core/Sha256.h"
#include "World/Renderer/Texture/TextureArtifact.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Renderer/Texture/TextureData.h"
#include "World/Renderer/Texture/TextureExporter.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace World;

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct TempDir
	{
		std::filesystem::path path;

		TempDir()
		{
			std::error_code ec;
			const uint64_t unique =
				static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
			path = std::filesystem::temp_directory_path(ec) / ("we-teximport-" + std::to_string(unique));
			std::filesystem::create_directories(path, ec);
			if (ec)
				throw std::runtime_error("failed to create temp dir: " + ec.message());
		}
		~TempDir()
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	};

	std::vector<uint8_t> MakeTga(uint32_t width, uint32_t height,
		const std::vector<uint8_t>& rgba)
	{
		if (rgba.size() != static_cast<size_t>(width) * height * 4)
			throw std::runtime_error("MakeTga: pixel buffer size mismatch");
		std::vector<uint8_t> bytes(18 + rgba.size(), 0);
		bytes[2] = 2;                                   // uncompressed true-color
		bytes[12] = static_cast<uint8_t>(width & 0xFF);
		bytes[13] = static_cast<uint8_t>((width >> 8) & 0xFF);
		bytes[14] = static_cast<uint8_t>(height & 0xFF);
		bytes[15] = static_cast<uint8_t>((height >> 8) & 0xFF);
		bytes[16] = 32;                                 // bpp
		bytes[17] = 0x28;                               // top-left origin + 8 alpha bits
		for (size_t index = 0; index < rgba.size(); index += 4)
		{
			bytes[18 + index + 0] = rgba[index + 2];    // B
			bytes[18 + index + 1] = rgba[index + 1];    // G
			bytes[18 + index + 2] = rgba[index + 0];    // R
			bytes[18 + index + 3] = rgba[index + 3];    // A
		}
		return bytes;
	}

	std::vector<uint8_t> MakeGradient(uint32_t width, uint32_t height)
	{
		std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
		for (uint32_t y = 0; y < height; ++y)
		{
			for (uint32_t x = 0; x < width; ++x)
			{
				uint8_t* texel = pixels.data() + (static_cast<size_t>(y) * width + x) * 4;
				texel[0] = static_cast<uint8_t>(x * 255 / std::max(1u, width - 1));
				texel[1] = static_cast<uint8_t>(y * 255 / std::max(1u, height - 1));
				texel[2] = static_cast<uint8_t>((x + y) * 255 / std::max(1u, width + height - 2));
				texel[3] = 255;
			}
		}
		return pixels;
	}

	void WriteFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes)
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream output(path, std::ios::binary | std::ios::trunc);
		output.write(reinterpret_cast<const char*>(bytes.data()),
			static_cast<std::streamsize>(bytes.size()));
	}
}

int main()
{
	try
	{
		{
			TextureImportSettings color;
			color.Usage = TextureUsage::Color;
			CHECK(color.EffectiveSrgb());
			CHECK(color.EffectiveMipmaps());
			CHECK(color.EffectiveCompression() == TextureCompression::BC7);

			TextureImportSettings normal;
			normal.Usage = TextureUsage::Normal;
			CHECK(!normal.EffectiveSrgb());
			CHECK(normal.EffectiveCompression() == TextureCompression::BC5);

			TextureImportSettings data;
			data.Usage = TextureUsage::Data;
			CHECK(!data.EffectiveSrgb());
			CHECK(data.EffectiveCompression() == TextureCompression::BC4);

			TextureImportSettings ui;
			ui.Usage = TextureUsage::Ui;
			CHECK(ui.EffectiveSrgb());
			CHECK(!ui.EffectiveMipmaps());
			CHECK(ui.EffectiveCompression() == TextureCompression::None);

			TextureImportSettings hdr;
			hdr.Usage = TextureUsage::Hdr;
			CHECK(!hdr.EffectiveSrgb());
			CHECK(hdr.EffectiveCompression() == TextureCompression::None);
		}

		{
			TextureImportSettings settings;
			std::string error;
			const std::string text =
				"usage: normal\n"
				"compression: bc7\n"
				"srgb: false\n"
				"mipmaps: false\n"
				"max_size: 512\n"
				"wrap: clamp\n"
				"filter: point\n"
				"anisotropy: 8\n";
			CHECK(TextureImportSettings::Parse(text, settings, error));
			CHECK(settings.Usage == TextureUsage::Normal);
			CHECK(settings.Compression == TextureCompression::BC7);
			CHECK(settings.SrgbExplicit && !settings.Srgb);
			CHECK(settings.MipmapsExplicit && !settings.Mipmaps);
			CHECK(settings.MaxSize == 512);
			CHECK(settings.Wrap == TextureWrap::Clamp);
			CHECK(settings.Filter == TextureFilter::Point);
			CHECK(settings.Anisotropy == 8);

			const std::string serialized = settings.Serialize();
			TextureImportSettings reparsed;
			CHECK(TextureImportSettings::Parse(serialized, reparsed, error));
			CHECK(reparsed.Hash() == settings.Hash());

			TextureImportSettings unknown;
			CHECK(!TextureImportSettings::Parse("compresion: bc7\n", unknown, error));
			CHECK(error.find("unknown field") != std::string::npos);

			TextureImportSettings outOfRange;
			CHECK(!TextureImportSettings::Parse("anisotropy: 64\n", outOfRange, error));
			CHECK(error.find("out of range") != std::string::npos);

			TextureImportSettings badValue;
			CHECK(!TextureImportSettings::Parse("compression: bz7\n", badValue, error));
			CHECK(error.find("unknown value") != std::string::npos);
		}

		{
			TextureImportSettings a;
			TextureImportSettings b;
			b.SrgbExplicit = true;
			b.Srgb = true;
			CHECK(a.Hash() == b.Hash());
			b.Compression = TextureCompression::None;
			CHECK(a.Hash() != b.Hash());
		}

		{
			TempDir temp;
			const std::filesystem::path asset = temp.path / "textures" / "Icon.wtex";
			TextureImportSettings original;
			original.Usage = TextureUsage::Normal;
			original.MaxSize = 1024;
			std::string error;
			CHECK(SaveTextureImportSettings(asset, original, error));
			CHECK(World::TextureAssetPathForSource("textures/Icon.png") == "textures/Icon.wtex");
			CHECK(World::TextureAssetPathForSource("textures/icons/Icon.jpg") == "textures/icons/Icon.wtex");
			CHECK(World::IsTextureAssetPath("textures/Icon.wtex"));
			CHECK(!World::IsTextureAssetPath("textures/Icon.png"));

			TextureImportSettings loaded;
			CHECK(LoadTextureImportSettings(asset, loaded, error));
			CHECK(loaded.Usage == TextureUsage::Normal);
			CHECK(loaded.MaxSize == 1024);
			CHECK(loaded.Hash() == original.Hash());

			TextureImportSettings missing;
			CHECK(LoadTextureImportSettings(temp.path / "nope.wtex", missing, error));
			CHECK(missing.Usage == TextureUsage::Color);

			TextureImportSettings withSource;
			CHECK(TextureImportSettings::Parse("source: \"textures/Other.png\"\nusage: data\n",
				withSource, error));
			CHECK(withSource.Source == "textures/Other.png");
			CHECK(withSource.Usage == TextureUsage::Data);
			CHECK(TextureImportSettings::Parse("source: \"\"\n", withSource, error) == false);
		}

		{
			const std::vector<uint8_t> abc = { 'a', 'b', 'c' };
			CHECK(World::Crypto::Sha256Hex(abc)
				== "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
			CHECK(World::Crypto::Sha256Hex(std::vector<uint8_t> {})
				== "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
		}

		{
			const std::vector<uint8_t> source = MakeTga(8, 8, MakeGradient(8, 8));
			TextureImportSettings color;
			std::vector<uint8_t> first;
			std::vector<uint8_t> second;
			TextureArtifactHeader firstHeader;
			TextureArtifactHeader secondHeader;
			std::string error;
			CHECK(TextureCompiler::BakeBytes(source, color, first, firstHeader, error));
			CHECK(TextureCompiler::BakeBytes(source, color, second, secondHeader, error));
			CHECK(first == second);
			CHECK(firstHeader.Format == TextureBlockFormat::Bc7);
			CHECK(firstHeader.Srgb);
			CHECK(firstHeader.MipCount == 4);
			CHECK(firstHeader.MipDataSize(0) == 4 * 16);
			CHECK(firstHeader.MipDataSize(1) == 1 * 16);
			CHECK(firstHeader.MipDataSize(2) == 1 * 16);
			CHECK(firstHeader.MipDataSize(3) == 1 * 16);
			CHECK(firstHeader.DataSize == 4 * 16 + 16 + 16 + 16);

			TextureImportSettings normal;
			normal.Usage = TextureUsage::Normal;
			std::vector<uint8_t> normalArtifact;
			TextureArtifactHeader normalHeader;
			CHECK(TextureCompiler::BakeBytes(source, normal, normalArtifact, normalHeader, error));
			CHECK(normalHeader.Format == TextureBlockFormat::Bc5);
			CHECK(!normalHeader.Srgb);
			CHECK(normalHeader.MipDataSize(0) == 4 * 16);

			TextureImportSettings ui;
			ui.Usage = TextureUsage::Ui;
			std::vector<uint8_t> uiArtifact;
			TextureArtifactHeader uiHeader;
			CHECK(TextureCompiler::BakeBytes(source, ui, uiArtifact, uiHeader, error));
			CHECK(uiHeader.Format == TextureBlockFormat::Rgba8);
			CHECK(uiHeader.MipCount == 1);
			CHECK(uiHeader.DataSize == 8 * 8 * 4);
			CHECK(uiHeader.Srgb);
		}

		{
			const std::vector<uint8_t> source = MakeTga(8, 4, MakeGradient(8, 4));
			TextureImportSettings settings;
			settings.Usage = TextureUsage::Data;
			settings.MaxSize = 4;
			std::vector<uint8_t> artifact;
			TextureArtifactHeader header;
			std::string error;
			CHECK(TextureCompiler::BakeBytes(source, settings, artifact, header, error));
			CHECK(header.Width == 4 && header.Height == 2);
			CHECK(header.Format == TextureBlockFormat::Bc4);
			CHECK(header.MipDataSize(0) == 1 * 8);
			CHECK(header.MipCount == 3);              // 4x2 → 2x1 → 1x1

			const std::vector<uint8_t> odd = MakeTga(5, 3, MakeGradient(5, 3));
			TextureImportSettings oddSettings;
			oddSettings.Usage = TextureUsage::Data;
			std::vector<uint8_t> oddArtifact;
			TextureArtifactHeader oddHeader;
			CHECK(TextureCompiler::BakeBytes(odd, oddSettings, oddArtifact, oddHeader, error));
			CHECK(oddHeader.Width == 5 && oddHeader.Height == 3);
			CHECK(oddHeader.MipDataSize(0) == 2 * 1 * 8);
		}

		{
			const std::vector<uint8_t> source = MakeTga(4, 4, MakeGradient(4, 4));
			TextureImportSettings settings;
			std::vector<uint8_t> artifact;
			TextureArtifactHeader baked;
			std::string error;
			CHECK(TextureCompiler::BakeBytes(source, settings, artifact, baked, error));

			TextureArtifactHeader parsed;
			CHECK(ParseTextureArtifact(artifact, parsed, error));
			CHECK(parsed.Format == baked.Format);
			CHECK(parsed.Srgb == baked.Srgb);
			CHECK(parsed.Width == baked.Width && parsed.Height == baked.Height);
			CHECK(parsed.MipCount == baked.MipCount);
			CHECK(parsed.SettingsHash == baked.SettingsHash);
			CHECK(std::memcmp(parsed.SourceSha256, baked.SourceSha256, 32) == 0);

			std::vector<uint8_t> truncated(artifact.begin(), artifact.begin() + 40);
			TextureArtifactHeader rejected;
			CHECK(!ParseTextureArtifact(truncated, rejected, error));

			std::vector<uint8_t> corrupt = artifact;
			corrupt[0] = 'X';
			CHECK(!ParseTextureArtifact(corrupt, rejected, error));
			CHECK(!error.empty());
		}

		{
			TempDir temp;
			const std::filesystem::path sourceRoot = temp.path / "assets";
			const std::filesystem::path outputRoot = temp.path / "cooked";
			const std::filesystem::path cacheDir = temp.path / "cache";
			WriteFile(sourceRoot / "textures" / "icons" / "A.tga", MakeTga(8, 8, MakeGradient(8, 8)));
			WriteFile(sourceRoot / "textures" / "B.tga", MakeTga(8, 8, MakeGradient(8, 8)));
			WriteFile(sourceRoot / "textures" / "C.tga", MakeTga(8, 8, MakeGradient(8, 8)));
			WriteFile(sourceRoot / "textures" / "D.tga", MakeTga(8, 8, MakeGradient(8, 8)));
			WriteFile(sourceRoot / "textures" / "E.png", MakeTga(8, 8, MakeGradient(8, 8)));
			WriteFile(sourceRoot / "textures" / "E.jpg", MakeTga(8, 8, MakeGradient(8, 8)));
			{
				std::ofstream asset(sourceRoot / "textures" / "B.wtex", std::ios::trunc);
				asset << "usage: normal\n";
			}
			{
				std::ofstream asset(sourceRoot / "textures" / "C-alias.wtex", std::ios::trunc);
				asset << "source: \"textures/C.tga\"\nusage: data\ncompression: bc7\n";
			}
			{
				std::ofstream asset(sourceRoot / "textures" / "D.wtex", std::ios::trunc);
				asset << "source: \"../outside.png\"\n";
			}

			TextureBakeOptions options;
			TextureBakeStats first = TextureCompiler::BakeDirectory(sourceRoot, outputRoot, cacheDir, options);
			CHECK(first.Baked == 3 && first.UpToDate == 1);
			CHECK(first.Failed == 2);
			CHECK(!first.Errors.empty());
			CHECK(std::filesystem::exists(outputRoot / "textures" / "icons" / "A.wtexc"));
			CHECK(std::filesystem::exists(outputRoot / "textures" / "B.wtexc"));
			CHECK(std::filesystem::exists(outputRoot / "textures" / "C.wtexc"));
			CHECK(!std::filesystem::exists(outputRoot / "textures" / "D.wtexc"));
			CHECK(std::filesystem::exists(outputRoot / "textures" / "E.wtexc"));

			auto readArtifact = [&](const std::filesystem::path& path,
				TextureArtifactHeader& out) -> bool
			{
				std::vector<uint8_t> bytes;
				std::ifstream input(path, std::ios::binary | std::ios::ate);
				if (!input)
					return false;
				bytes.resize(static_cast<size_t>(input.tellg()));
				input.seekg(0);
				input.read(reinterpret_cast<char*>(bytes.data()),
					static_cast<std::streamsize>(bytes.size()));
				std::string error;
				return ParseTextureArtifact(bytes, out, error);
			};

			TextureArtifactHeader aHeader;
			CHECK(readArtifact(outputRoot / "textures" / "icons" / "A.wtexc", aHeader));
			CHECK(aHeader.Format == TextureBlockFormat::Bc7 && aHeader.Srgb);
			TextureArtifactHeader cHeader;
			CHECK(readArtifact(outputRoot / "textures" / "C.wtexc", cHeader));
			CHECK(cHeader.Format == TextureBlockFormat::Bc7 && !cHeader.Srgb);

			TextureArtifactHeader bHeader;
			CHECK(readArtifact(outputRoot / "textures" / "B.wtexc", bHeader));
			CHECK(bHeader.Format == TextureBlockFormat::Bc5);

			TextureBakeStats second = TextureCompiler::BakeDirectory(sourceRoot, outputRoot, cacheDir, options);
			CHECK(second.Baked == 0 && second.UpToDate == 4);
			CHECK(second.Failed == 2);

			{
				std::ofstream asset(sourceRoot / "textures" / "B.wtex", std::ios::trunc);
				asset << "usage: data\n";
			}
			TextureBakeStats third = TextureCompiler::BakeDirectory(sourceRoot, outputRoot, cacheDir, options);
			CHECK(third.Baked == 1 && third.UpToDate == 3);
			std::printf("World.TextureImport: dir bake baked=%zu uptodate=%zu\n",
				third.Baked, third.UpToDate);
		}

		{
			TempDir temp;
			const std::filesystem::path sourceRoot = temp.path / "assets";
			const std::filesystem::path outputRoot = temp.path / "cooked";
			const std::filesystem::path cacheDir = temp.path / "cache";
			const std::filesystem::path asset = sourceRoot / "textures" / "Embedded.wtex";
			const std::vector<uint8_t> payload = MakeTga(8, 8, MakeGradient(8, 8));
			TextureAssetFile container;
			container.Settings.Usage = TextureUsage::Normal;   // → BC5
			container.Payload = payload;
			std::string error;
			CHECK(SaveTextureAssetFile(asset, container, error));

			TextureAssetFile reloaded;
			CHECK(LoadTextureAssetFile(asset, reloaded, error));
			CHECK(reloaded.Settings.Usage == TextureUsage::Normal);
			CHECK(reloaded.Payload == payload);
			CHECK(reloaded.LegacySource.empty());

			TextureBakeStats stats = TextureCompiler::BakeDirectory(sourceRoot, outputRoot, cacheDir,
				TextureBakeOptions {});
			CHECK(stats.Baked == 1 && stats.Failed == 0);
			const std::filesystem::path artifact = outputRoot / "textures" / "Embedded.wtexc";
			CHECK(std::filesystem::exists(artifact));
			TextureArtifactHeader header;
			{
				std::vector<uint8_t> bytes;
				std::ifstream input(artifact, std::ios::binary | std::ios::ate);
				bytes.resize(static_cast<size_t>(input.tellg()));
				input.seekg(0);
				input.read(reinterpret_cast<char*>(bytes.data()),
					static_cast<std::streamsize>(bytes.size()));
				CHECK(ParseTextureArtifact(bytes, header, error));
			}
			CHECK(header.Format == TextureBlockFormat::Bc5);
			const World::Crypto::Sha256Digest digest = World::Crypto::Sha256(payload);
			CHECK(std::memcmp(header.SourceSha256, digest.Bytes, 32) == 0);

			std::vector<uint8_t> serializedBytes;
			AssetId roundTripId;
			CHECK(SerializeTextureAssetBytes(reloaded.Settings, payload, serializedBytes, error, &roundTripId));
			CHECK(roundTripId == reloaded.Settings.Identity);
			TextureAssetFile parsedMem;
			CHECK(ParseTextureAssetBytes(serializedBytes, parsedMem, error));
			CHECK(parsedMem.Settings.Usage == TextureUsage::Normal);
			CHECK(parsedMem.Payload == payload);
		}

		{
			const std::filesystem::path engineContent = std::filesystem::path(WLD_REPO_ROOT) / "Engine" / "content";
			std::error_code ec;
			if (std::filesystem::is_directory(engineContent, ec))
			{
				for (const auto& entry : std::filesystem::recursive_directory_iterator(
					engineContent, std::filesystem::directory_options::skip_permission_denied, ec))
				{
					if (!entry.is_regular_file(ec))
						continue;
					std::string ext = entry.path().extension().string();
					for (char& ch : ext)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					CHECK(ext != ".png");
					CHECK(ext != ".gltf");
					CHECK(ext != ".glb");
					if (ext == ".wtex")
					{
						TextureAssetFile parsedEngineTex;
						std::string parseErr;
						CHECK(LoadTextureAssetFile(entry.path(), parsedEngineTex, parseErr));
						CHECK(parsedEngineTex.Settings.Identity.IsValid());
						CHECK(!parsedEngineTex.Payload.empty());
						CHECK(parsedEngineTex.LegacySource.empty());
					}
				}
				const std::filesystem::path sampleNorm = engineContent / "models" / "characters" / "textures" / "mannequin_0.wtex";
				const std::filesystem::path sampleOrm = engineContent / "models" / "characters" / "textures" / "mannequin_1.wtex";
				if (std::filesystem::exists(sampleNorm, ec) && std::filesystem::exists(sampleOrm, ec))
				{
					TextureAssetFile normFile, ormFile;
					std::string err;
					CHECK(LoadTextureAssetFile(sampleNorm, normFile, err));
					CHECK(normFile.Settings.Usage == TextureUsage::Normal);
					CHECK(normFile.Settings.EffectiveCompression() == TextureCompression::BC5);
					CHECK(!normFile.Settings.EffectiveSrgb());
					CHECK(LoadTextureAssetFile(sampleOrm, ormFile, err));
					CHECK(ormFile.Settings.Usage == TextureUsage::Data);
					CHECK(ormFile.Settings.EffectiveCompression() == TextureCompression::BC7);
					CHECK(!ormFile.Settings.EffectiveSrgb());
				}
			}
		}

		{
			TempDir exportTemp;
			TextureData sample;
			sample.Width = 2;
			sample.Height = 2;
			sample.Channels = 4;
			sample.Valid = true;
			sample.Pixels = {
				255, 0, 0, 255,   0, 255, 0, 200,
				0, 0, 255, 128,   240, 200, 10, 255,
			};

			std::vector<uint8_t> embeddedPng;
			std::string encErr;
			CHECK(EncodeTextureDataToMemory(sample, TextureExportFormat::Png, 92, embeddedPng, &encErr));
			CHECK(!embeddedPng.empty());

			TextureAssetFile container;
			container.Settings.Usage = TextureUsage::Color;
			container.Payload = embeddedPng;
			const std::filesystem::path wtexPath = exportTemp.path / "sample.wtex";
			std::string saveErr;
			CHECK(SaveTextureAssetFile(wtexPath, container, saveErr));

			TextureExportResult pngRes;
			std::string expErr;
			const std::filesystem::path outPng = exportTemp.path / "out" / "sample.png";
			CHECK(ExportTextureFile(wtexPath.string(), outPng, {}, &pngRes, &expErr));
			CHECK(pngRes.PreservedOriginalBytes);
			CHECK(!pngRes.FromArtifactFallback);
			CHECK(pngRes.Width == 2 && pngRes.Height == 2);
			{
				std::ifstream ifs(outPng, std::ios::binary);
				std::vector<uint8_t> diskBytes((std::istreambuf_iterator<char>(ifs)), {});
				CHECK(diskBytes == embeddedPng);
			}

			const std::filesystem::path outTga = exportTemp.path / "out" / "sample.tga";
			TextureExportResult tgaRes;
			CHECK(ExportTextureFile(wtexPath.string(), outTga, {}, &tgaRes, &expErr));
			CHECK(!tgaRes.PreservedOriginalBytes);
			CHECK(tgaRes.Width == 2 && tgaRes.Height == 2);
			const TextureData reloadedTga = LoadTextureData(outTga.string(), false);
			CHECK(reloadedTga.Valid && reloadedTga.Width == 2 && reloadedTga.Height == 2);
			CHECK(reloadedTga.Pixels == sample.Pixels);

			const std::filesystem::path outBmp = exportTemp.path / "out" / "sample.bmp";
			CHECK(ExportTextureFile(wtexPath.string(), outBmp, {}, nullptr, &expErr));
			const TextureData reloadedBmp = LoadTextureData(outBmp.string(), false);
			CHECK(reloadedBmp.Valid && reloadedBmp.Width == 2 && reloadedBmp.Height == 2);

			const std::filesystem::path outJpg = exportTemp.path / "out" / "sample.jpg";
			TextureExportResult jpgRes;
			CHECK(ExportTextureFile(wtexPath.string(), outJpg, {}, &jpgRes, &expErr));
			CHECK(jpgRes.Width == 2 && jpgRes.Height == 2);
			const TextureData reloadedJpg = LoadTextureData(outJpg.string(), false);
			CHECK(reloadedJpg.Valid && reloadedJpg.Width == 2 && reloadedJpg.Height == 2);

			TextureData grad;
			grad.Width = 4;
			grad.Height = 4;
			grad.Channels = 4;
			grad.Valid = true;
			grad.Pixels.assign(4u * 4u * 4u, 180u);
			std::vector<uint8_t> gradPng;
			CHECK(EncodeTextureDataToMemory(grad, TextureExportFormat::Png, 92, gradPng, &encErr));

			TextureImportSettings bc5Settings;
			bc5Settings.Usage = TextureUsage::Normal;
			bc5Settings.Compression = TextureCompression::BC5;
			std::vector<uint8_t> bc5Artifact;
			TextureArtifactHeader bc5Header {};
			CHECK(TextureCompiler::BakeBytes(gradPng, bc5Settings, bc5Artifact, bc5Header, expErr));
			const std::filesystem::path bc5OnlyPath = exportTemp.path / "bc5_only.wtexc";
			{
				std::ofstream ofs(bc5OnlyPath, std::ios::binary | std::ios::trunc);
				ofs.write(reinterpret_cast<const char*>(bc5Artifact.data()),
					static_cast<std::streamsize>(bc5Artifact.size()));
			}
			TextureExportResult bc5Res;
			const std::filesystem::path outBc5 = exportTemp.path / "out" / "bc5.png";
			CHECK(ExportTextureFile(bc5OnlyPath.string(), outBc5, {}, &bc5Res, &expErr));
			CHECK(bc5Res.FromArtifactFallback);
			CHECK(bc5Res.Width == 4 && bc5Res.Height == 4);

			TextureImportSettings bc7Settings;
			bc7Settings.Usage = TextureUsage::Color;
			bc7Settings.Compression = TextureCompression::BC7;
			std::vector<uint8_t> bc7Artifact;
			TextureArtifactHeader bc7Header {};
			CHECK(TextureCompiler::BakeBytes(gradPng, bc7Settings, bc7Artifact, bc7Header, expErr));
			const std::filesystem::path bc7OnlyPath = exportTemp.path / "bc7_only.wtexc";
			{
				std::ofstream ofs(bc7OnlyPath, std::ios::binary | std::ios::trunc);
				ofs.write(reinterpret_cast<const char*>(bc7Artifact.data()),
					static_cast<std::streamsize>(bc7Artifact.size()));
			}
			const std::filesystem::path outBc7Fail = exportTemp.path / "out" / "bc7_fail.png";
			CHECK(!ExportTextureFile(bc7OnlyPath.string(), outBc7Fail, {}, nullptr, &expErr));
			CHECK(!expErr.empty());
			CHECK(!std::filesystem::exists(outBc7Fail));

			const std::filesystem::path engineSample = std::filesystem::path(WLD_REPO_ROOT)
				/ "Engine" / "content" / "models" / "characters" / "textures" / "mannequin_0.wtex";
			if (std::filesystem::exists(engineSample))
			{
				const std::filesystem::path outEnginePng = exportTemp.path / "out" / "mannequin_0.png";
				TextureExportResult engRes;
				CHECK(ExportTextureFile(engineSample.string(), outEnginePng, {}, &engRes, &expErr));
				CHECK(engRes.Width > 0 && engRes.Height > 0);
				const TextureData loadedEng = LoadTextureData(outEnginePng.string(), false);
				CHECK(loadedEng.Valid && loadedEng.Width == engRes.Width && loadedEng.Height == engRes.Height);
			}
		}

		std::printf("World.TextureImport: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.TextureImport: FAILED: %s\n", error.what());
		return 1;
	}
}
