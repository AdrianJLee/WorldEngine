#include "World/Renderer/Material.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/Texture/TextureData.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	using World::AssetId;
	using World::FormatAssetId;

	const AssetId kWmatId { 0x000000000000A11ull };
	std::string WmatHeader() { return "FormatVersion: 4\nAssetId: " + FormatAssetId(kWmatId) + "\n"; }

	const char* kSample = R"(FormatVersion: 4
AssetId: 0x0000000000000A11
Name: "Steel"
BaseColor: [0.8, 0.7, 0.6, 1.0]
Metallic: 1.0
Roughness: 0.25
Emissive: [0.1, 0.2, 0.3]
AlbedoTexture: "textures/quadrants.png"
NormalTexture: ""
BlendMode: Transparent
DoubleSided: true
)";
}

int main()
{
	try
	{
		using namespace World;

		World::Paths::SetAssetRootOverride(WLD_TEST_ASSETPATH);

		{
			MaterialDesc desc;
			std::string error;
			CHECK(MaterialIO::Parse(kSample, desc, &error).Success);
			CHECK(desc.Name == "Steel");
			CHECK(desc.BaseColor == glm::vec4(0.8f, 0.7f, 0.6f, 1.0f));
			CHECK(desc.Metallic == 1.0f);
			CHECK(desc.Roughness == 0.25f);
			CHECK(desc.Emissive == glm::vec3(0.1f, 0.2f, 0.3f));
			CHECK(desc.AlbedoTexture == "textures/quadrants.png");
			CHECK(desc.NormalTexture.empty());
			CHECK(desc.BlendMode == MaterialBlendMode::Transparent);
			CHECK(desc.DoubleSided);
			CHECK(error.empty());
		}

		{
			MaterialDesc desc;
			std::string error;
			const auto result = MaterialIO::Parse("FormatVersion: 99\nName: \"x\"\n", desc, &error);
			CHECK(!result.Success);
			CHECK(!result.Error.empty());
		}

		{
			MaterialDesc desc;
			std::string error;
			CHECK(!MaterialIO::Parse("FormatVersion: 1\nName: \"x\"\n", desc, &error).Success);
			CHECK(!MaterialIO::Parse("FormatVersion: 2\nName: \"x\"\n", desc, &error).Success);
			CHECK(!MaterialIO::Parse("FormatVersion: 3\nName: \"x\"\n", desc, &error).Success);
			CHECK(!MaterialIO::Parse("FormatVersion: 4\nName: \"x\"\n", desc, &error).Success);
			CHECK(error.find("AssetId") != std::string::npos);
			std::string v0Err;
			CHECK(!MaterialIO::Parse("FormatVersion: 0\nAssetId: " + FormatAssetId(kWmatId) + "\nName: \"x\"\n", desc, &v0Err).Success);
			CHECK(!v0Err.empty());
		}

		{
			MaterialDesc desc;
			CHECK(MaterialIO::Parse(WmatHeader() + "", desc, nullptr).Success);
			CHECK(desc.BaseColor == glm::vec4(1.0f));
			CHECK(desc.Roughness == 0.5f);
			CHECK(desc.BlendMode == MaterialBlendMode::Opaque);
			CHECK(!desc.DoubleSided);
		}

		{
			MaterialDesc desc;
			std::string error;
			const auto result = MaterialIO::Parse(
				WmatHeader() + "Metallic: 5.0\nRoughness: 0.0\nBlendMode: Weird\n", desc, &error);
			CHECK(result.Success);
			CHECK(desc.Metallic == 1.0f);
			CHECK(desc.Roughness > 0.0f);
			CHECK(desc.BlendMode == MaterialBlendMode::Opaque);
			CHECK(!error.empty());
		}

		{
			MaterialDesc first;
			CHECK(MaterialIO::Parse(kSample, first, nullptr).Success);
			const std::string text = MaterialIO::Serialize(first, kWmatId);
			MaterialDesc second;
			CHECK(MaterialIO::Parse(text, second, nullptr).Success);
			CHECK(first == second);
		}

		{
			MaterialDesc desc;
			desc.Name = "Quote \"Test\"";
			desc.AlbedoTexture = "textures/a b.png";
			MaterialDesc roundTrip;
			CHECK(MaterialIO::Parse(MaterialIO::Serialize(desc, kWmatId), roundTrip, nullptr).Success);
			CHECK(roundTrip.Name == desc.Name);
			CHECK(roundTrip.AlbedoTexture == desc.AlbedoTexture);
		}

		{
			CHECK(std::filesystem::exists(std::filesystem::current_path() / "CMakeLists.txt"));
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_tests_tmp";
			std::error_code ec;
			std::filesystem::create_directories(directory, ec);
			const std::string relative = "material_tests_tmp/library_case.wmat";
			const std::filesystem::path relativeFull = std::filesystem::path(WLD_TEST_ASSETPATH) / relative;
			{
				std::ofstream file(relativeFull, std::ios::binary | std::ios::trunc);
				file << kSample;
			}

			MaterialLibrary& library = MaterialLibrary::Get();
			std::string error;
			Ref<Material> loaded = library.Load(relative, &error);
			CHECK(loaded != nullptr);
			CHECK(loaded->GetDesc().Name == "Steel");
			CHECK(library.Load(relative, nullptr) == loaded);

			const uint32_t before = loaded->GetRevision();
			loaded->SetRoughness(0.9f);
			CHECK(loaded->GetRevision() > before);
			CHECK(loaded->IsDirty() == false);

			loaded->MarkDirty(true);
			CHECK(library.Save(loaded, relative, &error));
			CHECK(!loaded->IsDirty());
			CHECK(loaded->GetPath() == relative);

			MaterialDesc reloaded;
			std::string diskText;
			{
				std::ifstream file(relativeFull, std::ios::binary);
				diskText.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
			}
			CHECK(!diskText.empty());
			CHECK(MaterialIO::Parse(diskText, reloaded, nullptr).Success);
			CHECK(reloaded.Roughness > 0.89f && reloaded.Roughness < 0.91f);

			{
				std::ofstream file(relativeFull, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize([] {
					MaterialDesc desc;
					desc.Name = "Steel2";
					return desc;
				}(), kWmatId);
			}
			CHECK(library.Reload(relative, &error));
			CHECK(loaded->GetDesc().Name == "Steel2");

			const std::string copyPath = "material_tests_tmp/library_copy.wmat";
			CHECK(library.Save(loaded, copyPath, &error));
			CHECK(loaded->GetPath() == copyPath);
			CHECK(library.Load(copyPath, nullptr) == loaded);
			std::filesystem::remove(relativeFull, ec);

			std::filesystem::remove(directory / "library_copy.wmat", ec);
			std::filesystem::remove(directory / "library_copy.wmat.tmp", ec);
			std::filesystem::remove(directory, ec);
		}

		{
			CHECK(std::filesystem::exists(std::filesystem::current_path() / "CMakeLists.txt"));
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_hotreload_tmp";
			std::filesystem::create_directories(directory, ec);
			const std::string relative = "material_hotreload_tmp/watch_probe.txt";
			const std::filesystem::path full = std::filesystem::path(WLD_TEST_ASSETPATH) / relative;
			const auto writeText = [&full](const std::string& text)
			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << text;
				file.flush();
			};

			writeText("version A");
			const AssetFingerprint baseline = FingerprintAsset(relative);
			CHECK(baseline.Exists);
			CHECK(baseline.FromContent);

			AssetFileWatch watch(AssetFileWatch::kDefaultDebounceSeconds);
			watch.Watch(relative);
			watch.Watch(relative);
			CHECK(watch.Size() == 1);
			CHECK(watch.IsWatched(relative));
			CHECK(watch.Poll(1.0).empty());

			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			writeText("version A");
			const AssetFingerprint rewritten = FingerprintAsset(relative);
			CHECK(rewritten.Exists && rewritten.FromContent);
			CHECK(rewritten.Value == baseline.Value);
			CHECK(watch.Poll(1.0).empty());

			writeText("version B");
			CHECK(watch.Poll(0.05).empty());
			CHECK(watch.Poll(0.05).empty());
			CHECK(watch.Poll(0.05).empty());
			const std::vector<std::string> reported = watch.Poll(0.05);
			CHECK(reported.size() == 1);
			CHECK(reported[0] == relative);
			CHECK(watch.Poll(1.0).empty());

			writeText("version C");
			watch.Watch(relative);
			CHECK(watch.Poll(1.0).empty());
			writeText("version D");
			CHECK(watch.Poll(0.05).empty());
			writeText("version C");
			CHECK(watch.Poll(1.0).empty());

			writeText("version E");
			watch.Watch("material_hotreload_tmp/watch_probe_extra.txt");
			const std::vector<std::string> watched = watch.WatchedPaths();
			CHECK(watched.size() == 2);
			CHECK(std::is_sorted(watched.begin(), watched.end()));
			CHECK(watched[0] == "material_hotreload_tmp/watch_probe.txt");

			watch.Watch(std::string());
			CHECK(watch.Size() == 2);

			writeText("version F");
			CHECK(watch.Poll(0.05).empty());
			const std::vector<std::string> changedAgain = watch.Poll(0.5);
			CHECK(changedAgain.size() == 1);
			CHECK(changedAgain[0] == "material_hotreload_tmp/watch_probe.txt");

			watch.Clear();
			CHECK(watch.Size() == 0);
			CHECK(!watch.IsWatched(relative));

			std::filesystem::remove_all(directory, ec);
		}

		{
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_hotreload_fastpath_tmp";
			std::filesystem::create_directories(directory, ec);
			const std::string relative = "material_hotreload_fastpath_tmp/fast_probe.bin";
			const std::filesystem::path full = std::filesystem::path(WLD_TEST_ASSETPATH) / relative;
			const auto writePayload = [&full](const std::string& text)
			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << text;
				file.flush();
			};

			writePayload("fastpath-v1");
			AssetFileWatch fastWatch(AssetFileWatch::kDefaultDebounceSeconds, true);
			CHECK(fastWatch.MetadataFastPath());
			fastWatch.Watch(relative);
			CHECK(fastWatch.Poll(0.5).empty());

			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			writePayload("fastpath-v2-modified");
			CHECK(fastWatch.Poll(0.05).empty());
			const std::vector<std::string> fastChanged = fastWatch.Poll(0.2);
			CHECK(fastChanged.size() == 1);
			CHECK(fastChanged[0] == relative);
			CHECK(fastWatch.Poll(0.5).empty());

			fastWatch.Clear();
			std::filesystem::remove_all(directory, ec);
		}

		{
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_hotreload_tmp";
			std::filesystem::create_directories(directory, ec);
			const std::string relative = "material_hotreload_tmp/hot_clean.wmat";
			const std::filesystem::path full = std::filesystem::path(WLD_TEST_ASSETPATH) / relative;
			MaterialDesc desc;
			desc.Name = "HotClean";
			desc.Roughness = 0.1f;
			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(desc, kWmatId);
			}

			MaterialLibrary& library = MaterialLibrary::Get();
			Ref<Material> material = library.Load(relative, nullptr);
			CHECK(material != nullptr);
			CHECK(material->GetDesc().Name == "HotClean");
			const Ref<Material> sameInstance = material;
			const uint32_t revisionBefore = material->GetRevision();

			library.PollAssetChanges(0.0, AssetHotReloadReport {});

			desc.Name = "HotCleanV2";
			desc.Roughness = 0.75f;
			const auto originalTime = std::filesystem::last_write_time(full);
			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(desc, kWmatId);
			}
			std::filesystem::last_write_time(full, originalTime, ec);
			CHECK(!ec);

			AssetHotReloadReport report;
			library.PollAssetChanges(0.0, report);
			CHECK(report.ReloadedMaterials.empty());
			CHECK(material->GetDesc().Name == "HotClean");
			report = AssetHotReloadReport {};
			library.PollAssetChanges(0.05, report);
			CHECK(report.ReloadedMaterials.empty());
			report = AssetHotReloadReport {};
			library.PollAssetChanges(0.2, report);
			CHECK(report.ReloadedMaterials.size() == 1);
			CHECK(report.ReloadedMaterials[0] == relative);
			CHECK(report.SkippedDirtyMaterials.empty());
			CHECK(report.FailedMaterials.empty());
			CHECK(material == sameInstance);
			CHECK(material->GetDesc().Name == "HotCleanV2");
			CHECK(material->GetDesc().Roughness > 0.74f);
			CHECK(material->GetRevision() > revisionBefore);

			report = AssetHotReloadReport {};
			library.PollAssetChanges(1.0, report);
			CHECK(!report.Any());

			std::filesystem::remove_all(directory, ec);
			library.Shutdown();
		}

		{
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_hotreload_tmp";
			std::filesystem::create_directories(directory, ec);
			const std::string dirtyPath = "material_hotreload_tmp/hot_dirty.wmat";
			const std::string brokenPath = "material_hotreload_tmp/hot_broken.wmat";
			const std::filesystem::path dirtyFull = std::filesystem::path(WLD_TEST_ASSETPATH) / dirtyPath;
			const std::filesystem::path brokenFull = std::filesystem::path(WLD_TEST_ASSETPATH) / brokenPath;

			MaterialDesc dirtyDesc;
			dirtyDesc.Name = "DirtyBase";
			{
				std::ofstream file(dirtyFull, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(dirtyDesc, kWmatId);
			}
			MaterialDesc brokenDesc;
			brokenDesc.Name = "BrokenBase";
			{
				std::ofstream file(brokenFull, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(brokenDesc, kWmatId);
			}

			MaterialLibrary& library = MaterialLibrary::Get();
			Ref<Material> dirty = library.Load(dirtyPath, nullptr);
			Ref<Material> broken = library.Load(brokenPath, nullptr);
			CHECK(dirty != nullptr && broken != nullptr);

			library.PollAssetChanges(0.0, AssetHotReloadReport {});

			dirtyDesc.Name = "DiskDirty";
			brokenDesc.Name = "DiskBroken";
			{
				std::ofstream file(dirtyFull, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(dirtyDesc, kWmatId);
			}
			{
				std::ofstream file(brokenFull, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(brokenDesc, kWmatId);
			}
			dirty->SetRoughness(0.33f);
			dirty->MarkDirty(true);
			const std::string dirtyInMemoryName = dirty->GetDesc().Name;

			library.PollAssetChanges(0.05, AssetHotReloadReport {});
			AssetHotReloadReport report;
			library.PollAssetChanges(0.5, report);
			CHECK(report.SkippedDirtyMaterials.size() == 1);
			CHECK(report.SkippedDirtyMaterials[0] == dirtyPath);
			CHECK(std::find(report.ReloadedMaterials.begin(), report.ReloadedMaterials.end(), dirtyPath)
				== report.ReloadedMaterials.end());
			CHECK(report.ReloadedMaterials.size() == 1);
			CHECK(report.ReloadedMaterials[0] == brokenPath);
			CHECK(report.FailedMaterials.empty());
			CHECK(dirty->GetDesc().Name == dirtyInMemoryName);
			CHECK(dirty->IsDirty());

			{
				std::ofstream file(brokenFull, std::ios::binary | std::ios::trunc);
				file << "this is not a valid material\n";
			}
			const std::string brokenName = broken->GetDesc().Name;
			library.PollAssetChanges(0.05, AssetHotReloadReport {});
			report = AssetHotReloadReport {};
			library.PollAssetChanges(0.5, report);
			CHECK(report.FailedMaterials.size() == 1);
			CHECK(report.FailedMaterials[0].Path == brokenPath);
			CHECK(!report.FailedMaterials[0].Error.empty());
			CHECK(broken->GetDesc().Name == brokenName);

			std::filesystem::remove_all(directory, ec);
			library.Shutdown();
		}

		{
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_hotreload_tmp";
			std::filesystem::create_directories(directory, ec);
			const std::string relative = "material_hotreload_tmp/mtime_probe.wmat";
			const std::filesystem::path full = std::filesystem::path(WLD_TEST_ASSETPATH) / relative;
			MaterialDesc desc;
			desc.Name = "MtimeProbe";
			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(desc, kWmatId);
			}

			MaterialLibrary& library = MaterialLibrary::Get();
			Ref<Material> material = library.Load(relative, nullptr);
			CHECK(material != nullptr);
			CHECK(!library.IsFileNewer(*material));

			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			desc.Roughness = 0.42f;
			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(desc, kWmatId);
			}
			CHECK(library.IsFileNewer(*material));

			std::filesystem::remove_all(directory, ec);
		}

		{
			const TextureData data = LoadTextureData("textures/Icon.wtex", /*flipVertically*/ false);
			CHECK(data.Valid);
			CHECK(data.Width == 640);
			CHECK(data.Height == 640);
			CHECK(data.Pixels.size() == static_cast<size_t>(640) * 640 * 4);

			const TextureData missing = LoadTextureData("textures/__no_such_texture__.png", false);
			CHECK(!missing.Valid);
			CHECK(missing.Width == 1 && missing.Height == 1);
			CHECK(missing.Pixels.size() == 4);
		}

		{
			TextureLibrary& cache = TextureLibrary::Get();
			cache.Invalidate(std::string());
			cache.Invalidate("textures/Icon.png");
			cache.Invalidate("material_hotreload_tmp/none.png");
			cache.Clear();
			CHECK(true);
		}

		{
			CHECK(std::filesystem::exists(std::filesystem::current_path() / "CMakeLists.txt"));
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_save_precision_tmp";
			std::filesystem::create_directories(directory, ec);
			const std::string relative = "material_save_precision_tmp/long_tail.wmat";
			const std::filesystem::path full = std::filesystem::path(WLD_TEST_ASSETPATH) / relative;

			MaterialLibrary& library = MaterialLibrary::Get();
			Ref<Material> material = library.CreateDefault("LongTail");
			CHECK(material != nullptr);
			MaterialDesc desc = material->GetDesc();
			desc.Roughness = 0.4997164f;
			desc.Metallic = 0.1234567f;
			desc.BaseColor = glm::vec4(1.0f / 3.0f, 0.4997164f, 0.7f, 1.0f);
			desc.Emissive = glm::vec3(0.0617284f, 0.05f, 0.0f);
			CHECK(std::strtof("0.499716", nullptr) != desc.Roughness);
			CHECK(std::strtof("0.123457", nullptr) != desc.Metallic);
			CHECK(std::strtof("0.333333", nullptr) != desc.BaseColor.x);
			material->SetDesc(desc);
			material->MarkDirty(true);

			std::string error;
			CHECK(library.Save(material, relative, &error));
			CHECK(error.empty());
			CHECK(!material->IsDirty());
			CHECK(material->GetPath() == relative);

			std::string diskText;
			{
				std::ifstream file(full, std::ios::binary);
				diskText.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
			}
			CHECK(!diskText.empty());
			MaterialDesc reloaded;
			CHECK(MaterialIO::Parse(diskText, reloaded, nullptr).Success);
			CHECK(reloaded.Roughness == desc.Roughness);
			CHECK(reloaded.Metallic == desc.Metallic);
			CHECK(reloaded.BaseColor == desc.BaseColor);
			CHECK(reloaded.Emissive == desc.Emissive);
			CHECK(diskText.find("0.4997164") != std::string::npos);
			CHECK(diskText.find("Roughness: 0.499716\n") == std::string::npos);

			std::filesystem::remove_all(directory, ec);
			library.Shutdown();
		}

		{
			MaterialDesc base;
			base.Name = "Tolerance";
			base.Roughness = 0.4997164f;
			base.Metallic = 0.5f;
			base.BaseColor = glm::vec4(1.0f / 3.0f, 0.25f, 0.5f, 1.0f);
			base.Emissive = glm::vec3(0.1f, 0.2f, 0.3f);
			base.AlbedoTexture = "textures/Icon.png";
			base.BlendMode = MaterialBlendMode::Transparent;
			base.DoubleSided = true;

			MaterialDesc truncated;
			CHECK(MaterialIO::Parse(
				WmatHeader() + "Name: \"Tolerance\"\nBaseColor: [0.333333, 0.25, 0.5, 1.0]\n"
				"Metallic: 0.5\nRoughness: 0.499716\nEmissive: [0.1, 0.2, 0.3]\n"
				"AlbedoTexture: \"textures/Icon.png\"\nNormalTexture: \"\"\n"
				"BlendMode: Transparent\nDoubleSided: true\n",
				truncated, nullptr).Success);
			CHECK(truncated != base);
			CHECK(MaterialIO::EquivalentForSave(truncated, base));

			MaterialDesc beyond = base;
			beyond.Roughness = base.Roughness + 1e-3f;
			CHECK(!MaterialIO::EquivalentForSave(beyond, base));
			MaterialDesc beyondColor = base;
			beyondColor.BaseColor.x = base.BaseColor.x + 1e-3f;
			CHECK(!MaterialIO::EquivalentForSave(beyondColor, base));
			MaterialDesc nanValue = base;
			nanValue.Roughness = std::numeric_limits<float>::quiet_NaN();
			CHECK(!MaterialIO::EquivalentForSave(nanValue, base));

			MaterialDesc textureDiff = base;
			textureDiff.AlbedoTexture = "textures/quadrants.png";
			CHECK(!MaterialIO::EquivalentForSave(textureDiff, base));
			MaterialDesc normalDiff = base;
			normalDiff.NormalTexture = "textures/n.png";
			CHECK(!MaterialIO::EquivalentForSave(normalDiff, base));
			MaterialDesc blendDiff = base;
			blendDiff.BlendMode = MaterialBlendMode::Opaque;
			CHECK(!MaterialIO::EquivalentForSave(blendDiff, base));
			MaterialDesc sideDiff = base;
			sideDiff.DoubleSided = false;
			CHECK(!MaterialIO::EquivalentForSave(sideDiff, base));
			MaterialDesc nameDiff = base;
			nameDiff.Name = "Other";
			CHECK(!MaterialIO::EquivalentForSave(nameDiff, base));
		}

		{
			CHECK(std::filesystem::exists(std::filesystem::current_path() / "CMakeLists.txt"));
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_save_precision_tmp";
			std::filesystem::create_directories(directory, ec);
			const std::string relative = "material_save_precision_tmp/broken.wmat";
			const std::filesystem::path full = std::filesystem::path(WLD_TEST_ASSETPATH) / relative;

			MaterialDesc good;
			good.Name = "GoodBase";
			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << MaterialIO::Serialize(good, kWmatId);
			}
			MaterialLibrary& library = MaterialLibrary::Get();
			Ref<Material> material = library.Load(relative, nullptr);
			CHECK(material != nullptr);
			CHECK(material->GetDesc().Name == "GoodBase");

			MaterialDesc parsed;
			CHECK(!MaterialIO::Parse("this is not a valid material\n", parsed, nullptr).Success);
			CHECK(!MaterialIO::Parse(WmatHeader() + "Metallic: \"high\"\n", parsed, nullptr).Success);
			CHECK(!MaterialIO::Parse("FormatVersion: 99\nName: \"x\"\n", parsed, nullptr).Success);

			{
				std::ofstream file(full, std::ios::binary | std::ios::trunc);
				file << WmatHeader() + "Metallic: \"high\"\n";
			}
			std::string error;
			CHECK(!library.Reload(relative, &error));
			CHECK(!error.empty());
			CHECK(material->GetDesc().Name == "GoodBase");

			const std::string brokenNew = "material_save_precision_tmp/broken_new.wmat";
			{
				std::ofstream file(directory / "broken_new.wmat", std::ios::binary | std::ios::trunc);
				file << "not a material at all\n";
			}
			CHECK(library.Load(brokenNew, nullptr) == nullptr);

			std::filesystem::remove_all(directory, ec);
			library.Shutdown();
		}

		//
		{
			CHECK(std::filesystem::exists(std::filesystem::current_path() / "CMakeLists.txt"));
			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
				/ "material_m3_tmp";
			std::filesystem::remove_all(directory, ec);
			std::filesystem::create_directories(directory, ec);
			const auto fullPath = [&directory](const std::string& fileName)
			{
				return directory / fileName;
			};
			const auto writeText = [&fullPath](const std::string& fileName, const std::string& text)
			{
				std::ofstream file(fullPath(fileName), std::ios::binary | std::ios::trunc);
				file << text;
				file.flush();
			};
			const auto readText = [&fullPath](const std::string& fileName)
			{
				std::ifstream file(fullPath(fileName), std::ios::binary);
				return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
			};
			const auto relative = [](const std::string& fileName)
			{
				return "material_m3_tmp/" + fileName;
			};
			MaterialLibrary& library = MaterialLibrary::Get();
			std::string error;

			{
				writeText("m3_grandparent.wmat",
					WmatHeader() + "Name: \"Grand\"\nBaseColor: [0.25, 0.5, 0.75, 1]\nRoughness: 0.75\n");
				writeText("m3_parent.wmat",
					WmatHeader() + "Parent: material_m3_tmp/m3_grandparent.wmat\n"
					"Name: \"Parent\"\nMetallic: 0.2\n");
				writeText("m3_child.wmat",
					WmatHeader() + "Parent: material_m3_tmp/m3_parent.wmat\n"
					"Name: \"Child\"\nMetallic: 0.9\nAlbedoTexture: \"textures/Icon.png\"\n");

				Ref<Material> child = library.Load(relative("m3_child.wmat"), &error);
				CHECK(child != nullptr);
				CHECK(error.empty());
				CHECK(child->GetDesc().Name == "Child");
				CHECK(child->GetDesc().Metallic == 0.9f);
				CHECK(child->GetDesc().AlbedoTexture == "textures/Icon.png");
				CHECK(child->GetDesc().Roughness == 0.75f);
				CHECK(child->GetDesc().BaseColor == glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
				CHECK(child->GetDesc().NormalTexture.empty());
				CHECK(child->GetDesc().BlendMode == MaterialBlendMode::Opaque);
				CHECK(!child->GetDesc().DoubleSided);
				CHECK(child->ParentPath() == relative("m3_parent.wmat"));
				CHECK(child->ResolvedParent() != nullptr);
				CHECK(child->ResolvedParent()->GetPath() == relative("m3_parent.wmat"));
				CHECK(library.Load(relative("m3_parent.wmat"), nullptr) == child->ResolvedParent());
				CHECK(child->ResolvedParent()->ParentPath() == relative("m3_grandparent.wmat"));
				CHECK(child->ResolvedParent()->ResolvedParent() != nullptr);
				CHECK(child->ResolvedParent()->GetDesc().Metallic == 0.2f);
				CHECK(child->ResolvedParent()->GetDesc().BaseColor == glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
				CHECK(!child->IsParentMissing());
				CHECK(child->ParentWarning().empty());
				CHECK(child->HasOverride(MaterialField::Name));
				CHECK(child->HasOverride(MaterialField::Metallic));
				CHECK(child->HasOverride(MaterialField::AlbedoTexture));
				CHECK(!child->HasOverride(MaterialField::Roughness));
				CHECK(!child->HasOverride(MaterialField::BaseColor));
				CHECK(child->OverrideCount() == 3);
				CHECK(child->Identity() == kWmatId);

				writeText("m3_rootless.wmat", WmatHeader() + "Metallic: 0.4\n");
				Ref<Material> rootless = library.Load(relative("m3_rootless.wmat"), nullptr);
				CHECK(rootless != nullptr);
				CHECK(rootless->ParentPath().empty());
				CHECK(rootless->ResolvedParent() == nullptr);
				CHECK(!rootless->IsParentMissing());
				CHECK(rootless->GetDesc().Metallic == 0.4f);
				CHECK(rootless->GetDesc().Roughness == MaterialIO::DefaultMaterialDesc().Roughness);
				CHECK(rootless->GetDesc().BaseColor == MaterialIO::DefaultMaterialDesc().BaseColor);
				CHECK(rootless->GetDesc().Name == MaterialIO::DefaultMaterialDesc().Name);
				CHECK(rootless->OverrideCount() == 1);
				library.Shutdown();
			}

			{
				writeText("m3_writeparent.wmat", WmatHeader() + "Name: \"WriteParent\"\nRoughness: 0.6\n");

				Ref<Material> instance = library.CreateInstance(relative("m3_writeparent.wmat"),
					"WriteChild", &error);
				CHECK(instance != nullptr);
				CHECK(error.empty());
				CHECK(instance->IsDirty());
				CHECK(instance->GetDesc().Roughness == 0.6f);
				CHECK(instance->GetDesc().Name == "WriteChild");
				instance->SetMetallic(0.9f);
				CHECK(instance->HasOverride(MaterialField::Metallic));
				CHECK(!instance->HasOverride(MaterialField::Roughness));
				CHECK(library.Save(instance, relative("m3_writechild.wmat"), &error));
				CHECK(error.empty());
				CHECK(!instance->IsDirty());

				const std::string text = readText("m3_writechild.wmat");
				CHECK(text.rfind("# WorldEngine material asset", 0) == 0);   // v4 also keeps the header comment
				CHECK(text.find("FormatVersion: 4\n") != std::string::npos);
				CHECK(text.find("\nParent: material_m3_tmp/m3_writeparent.wmat\n") != std::string::npos);
				CHECK(text.find("\nName: \"WriteChild\"\n") != std::string::npos);
				CHECK(text.find("\nMetallic: 0.9\n") != std::string::npos);
				CHECK(text.find("\nAssetId: 0x") != std::string::npos);
				CHECK(text.find("Roughness") == std::string::npos);
				CHECK(text.find("BaseColor") == std::string::npos);
				CHECK(text.find("BlendMode") == std::string::npos);

				library.Shutdown();
				Ref<Material> reopened = library.Load(relative("m3_writechild.wmat"), &error);
				CHECK(reopened != nullptr);
				CHECK(reopened->GetDesc().Roughness == 0.6f);
				CHECK(reopened->GetDesc().Metallic == 0.9f);
				CHECK(reopened->GetDesc().Name == "WriteChild");

				Ref<Material> variant = library.CreateInstance(relative("m3_writechild.wmat"),
					"WriteVariant", &error);
				CHECK(variant != nullptr);
				CHECK(variant->GetDesc().Metallic == 0.9f);
				CHECK(variant->GetDesc().Roughness == 0.6f);
				CHECK(library.Save(variant, relative("m3_writevariant.wmat"), &error));
				const std::string variantText = readText("m3_writevariant.wmat");
				CHECK(variantText.find("FormatVersion: 4\n") != std::string::npos);
				CHECK(variantText.find("\nParent: material_m3_tmp/m3_writechild.wmat\n") != std::string::npos);
				CHECK(variantText.find("\nName: \"WriteVariant\"\n") != std::string::npos);
				CHECK(variantText.find("\nAssetId: 0x") != std::string::npos);
				library.Shutdown();
			}

			{
				MaterialDesc legacy;
				legacy.Name = "Legacy";
				legacy.BaseColor = glm::vec4(0.2f, 0.4f, 0.6f, 1.0f);
				legacy.Metallic = 0.35f;
				legacy.Roughness = 0.42f;
				legacy.Emissive = glm::vec3(0.1f, 0.0f, 0.05f);
				legacy.AlbedoTexture = "textures/Icon.png";
				legacy.NormalTexture = "textures/quadrants.png";
				legacy.BlendMode = MaterialBlendMode::Transparent;
				legacy.DoubleSided = true;
				const std::string legacyText = MaterialIO::Serialize(legacy, kWmatId);
				CHECK(legacyText.rfind("# WorldEngine material asset", 0) == 0);
				CHECK(legacyText.find(WmatHeader() + "") != std::string::npos);
				CHECK(legacyText.find("Parent:") == std::string::npos);
				CHECK(legacyText.find("BaseColor: [0.2, 0.4, 0.6, 1]\n") != std::string::npos);

				MaterialDocument document;
				CHECK(MaterialIO::ParseDocument(legacyText, document, nullptr).Success);
				CHECK(document.Overridden.All());
				CHECK(document.Overridden.Count() == static_cast<int>(kMaterialFieldCount));
				CHECK(document.ParentPath.empty());
				CHECK(document.Identity == kWmatId);
				CHECK(MaterialIO::SerializeDocument(document) == legacyText);
				CHECK(MaterialIO::MergeDocument(document, nullptr) == legacy);

				writeText("m3_legacy.wmat", legacyText);
				Ref<Material> loaded = library.Load(relative("m3_legacy.wmat"), &error);
				CHECK(loaded != nullptr);
				CHECK(error.empty());
				CHECK(loaded->GetDesc() == legacy);
				CHECK(loaded->Identity() == kWmatId);
				CHECK(loaded->OverrideCount() == static_cast<int>(kMaterialFieldCount));
				CHECK(loaded->ParentPath().empty());
				CHECK(loaded->ResolvedParent() == nullptr);
				CHECK(library.Save(loaded, relative("m3_legacy.wmat"), &error));
				CHECK(error.empty());
				const std::string resaved = readText("m3_legacy.wmat");
				CHECK(resaved.rfind("# WorldEngine material asset", 0) == 0);
				CHECK(resaved.find("FormatVersion: 4\n") != std::string::npos);
				CHECK(resaved.find("AssetId: " + FormatAssetId(kWmatId) + "\n") != std::string::npos);
				CHECK(resaved == legacyText);
				CHECK(resaved.find("BaseColor: [0.2, 0.4, 0.6, 1]\n") != std::string::npos);
				CHECK(resaved.find("Parent:") == std::string::npos);
				library.Shutdown();
			}

			{
				writeText("m3_orphan.wmat",
					WmatHeader() + "Parent: material_m3_tmp/__missing_parent__.wmat\n"
					"Name: \"Orphan\"\nMetallic: 0.4\n");
				Ref<Material> orphan = library.Load(relative("m3_orphan.wmat"), &error);
				CHECK(orphan != nullptr);
				CHECK(!error.empty());
				CHECK(orphan->IsParentMissing());
				CHECK(!orphan->ParentWarning().empty());
				CHECK(orphan->ResolvedParent() == nullptr);
				CHECK(orphan->GetDesc().Name == "Orphan");
				CHECK(orphan->GetDesc().Metallic == 0.4f);
				CHECK(orphan->GetDesc().Roughness == MaterialIO::DefaultMaterialDesc().Roughness);
				CHECK(orphan->GetDesc().BaseColor == MaterialIO::DefaultMaterialDesc().BaseColor);
				CHECK(library.GetLoadWarning(relative("m3_orphan.wmat")).find("Parent") != std::string::npos);

				writeText("m3_broken_parent.wmat", "this is not a material\n");
				writeText("m3_broken_child.wmat",
					WmatHeader() + "Parent: material_m3_tmp/m3_broken_parent.wmat\nMetallic: 0.3\n");
				Ref<Material> brokenChild = library.Load(relative("m3_broken_child.wmat"), &error);
				CHECK(brokenChild != nullptr);
				CHECK(!error.empty());
				CHECK(brokenChild->IsParentMissing());
				CHECK(brokenChild->GetDesc().Metallic == 0.3f);
				CHECK(brokenChild->GetDesc().Roughness == MaterialIO::DefaultMaterialDesc().Roughness);
				library.Shutdown();
			}

			{
				writeText("m3_cycle_a.wmat", WmatHeader() + "Parent: material_m3_tmp/m3_cycle_b.wmat\n");
				writeText("m3_cycle_b.wmat", WmatHeader() + "Parent: material_m3_tmp/m3_cycle_a.wmat\n");
				CHECK(library.Load(relative("m3_cycle_a.wmat"), &error) == nullptr);
				CHECK(error.find("cycle") != std::string::npos);
				CHECK(error.find("m3_cycle_a.wmat") != std::string::npos);
				CHECK(error.find("m3_cycle_b.wmat") != std::string::npos);
				writeText("m3_selfcycle.wmat", WmatHeader() + "Parent: material_m3_tmp/m3_selfcycle.wmat\n");
				CHECK(library.Load(relative("m3_selfcycle.wmat"), &error) == nullptr);
				CHECK(error.find("cycle") != std::string::npos);
				CHECK(error.find("m3_selfcycle.wmat") != std::string::npos);

				const auto writeChain = [&writeText](int level)
				{
					std::string text = WmatHeader() + "";
					if (level > 0)
						text += "Parent: material_m3_tmp/m3_depth_" + std::to_string(level - 1) + ".wmat\n";
					text += "Metallic: 0.5\n";
					writeText("m3_depth_" + std::to_string(level) + ".wmat", text);
				};
				for (int level = 0; level <= 9; ++level)
					writeChain(level);
				library.Shutdown();
				Ref<Material> deepOk = library.Load(relative("m3_depth_8.wmat"), &error);
				CHECK(deepOk != nullptr);
				CHECK(deepOk->GetDesc().Metallic == 0.5f);
				library.Shutdown();
				CHECK(library.Load(relative("m3_depth_9.wmat"), &error) == nullptr);
				CHECK(error.find("exceeds") != std::string::npos);
				CHECK(error.find("m3_depth_9.wmat") != std::string::npos);
				library.Shutdown();
			}

			{
				writeText("m3_revert_parent.wmat",
					WmatHeader() + "Name: \"RevertParent\"\nMetallic: 0.2\nRoughness: 0.8\n");
				Ref<Material> child = library.CreateInstance(relative("m3_revert_parent.wmat"),
					"RevertChild", &error);
				CHECK(child != nullptr);
				child->SetMetallic(0.7f);
				CHECK(library.Save(child, relative("m3_revert_child.wmat"), &error));
				CHECK(readText("m3_revert_child.wmat").find("Metallic: 0.7\n") != std::string::npos);

				const uint32_t revisionBefore = child->GetRevision();
				CHECK(child->HasOverride(MaterialField::Metallic));
				CHECK(!child->HasOverride(MaterialField::Roughness));
				child->RevertField(MaterialField::Roughness);
				CHECK(child->GetRevision() == revisionBefore);
				CHECK(!child->IsDirty());
				child->RevertField(MaterialField::Metallic);
				CHECK(!child->HasOverride(MaterialField::Metallic));
				CHECK(child->GetDesc().Metallic == 0.2f);
				CHECK(child->GetRevision() > revisionBefore);
				CHECK(child->IsDirty());
				CHECK(library.Save(child, relative("m3_revert_child.wmat"), &error));
				CHECK(!child->IsDirty());
				{
					const std::string reverted = readText("m3_revert_child.wmat");
					CHECK(reverted.find("FormatVersion: 4\n") != std::string::npos);
					CHECK(reverted.find("\nAssetId: 0x") != std::string::npos);
					CHECK(reverted.find("\nParent: material_m3_tmp/m3_revert_parent.wmat\n") != std::string::npos);
					CHECK(reverted.find("\nName: \"RevertChild\"\n") != std::string::npos);
				}
				library.Shutdown();
				Ref<Material> reopened = library.Load(relative("m3_revert_child.wmat"), &error);
				CHECK(reopened != nullptr);
				CHECK(reopened->GetDesc().Metallic == 0.2f);
				CHECK(!reopened->HasOverride(MaterialField::Metallic));
				library.Shutdown();
			}

			{
				const std::string parentOriginal =
					WmatHeader() + "Name: \"FpParent\"\nMetallic: 0.1\nRoughness: 0.5\n";
				writeText("m3_fp_parent.wmat", parentOriginal);
				writeText("m3_fp_child.wmat",
					WmatHeader() + "Parent: material_m3_tmp/m3_fp_parent.wmat\nName: \"FpChild\"\n");

				const AssetFingerprint childBefore = FingerprintAsset(relative("m3_fp_child.wmat"), &error);
				CHECK(childBefore.Exists);
				CHECK(childBefore.FromContent);
				CHECK(childBefore.Value != 0);
				CHECK(FingerprintAsset(relative("m3_fp_child.wmat"), nullptr).Value == childBefore.Value);
				const AssetFingerprint parentBefore = FingerprintAsset(relative("m3_fp_parent.wmat"), nullptr);

				writeText("m3_fp_parent.wmat",
					WmatHeader() + "Name: \"FpParent\"\nMetallic: 0.65\nRoughness: 0.5\n");
				const AssetFingerprint childAfter = FingerprintAsset(relative("m3_fp_child.wmat"), &error);
				CHECK(childAfter.Exists);
				CHECK(childAfter.Value != childBefore.Value);
				CHECK(FingerprintAsset(relative("m3_fp_parent.wmat"), nullptr).Value != parentBefore.Value);

				std::filesystem::remove(fullPath("m3_fp_parent.wmat"), ec);
				const AssetFingerprint childOrphan = FingerprintAsset(relative("m3_fp_child.wmat"), nullptr);
				CHECK(childOrphan.Exists);
				CHECK(childOrphan.Value != childAfter.Value);
				writeText("m3_fp_parent.wmat", parentOriginal);
				CHECK(FingerprintAsset(relative("m3_fp_child.wmat"), nullptr).Value == childBefore.Value);
			}

			{
				// Use the showcase fabric as an inherited source. Editors can replace
				// a file atomically while preserving both length and modification time.
				const auto fabric = std::filesystem::current_path() /
					"templates/project-example/assets/materials/cloth/garnet_twill.wmat";
				std::filesystem::copy_file(fabric, fullPath("fabric_a.wmat"));
				const std::string original = readText("fabric_a.wmat");
				MaterialDocument parsed;
				CHECK(MaterialIO::ParseDocument(original, parsed, &error).Success);
				writeText("fabric_b.wmat", original);
				const std::string instance = relative("fabric_instance.wmat");
				const auto inherit = [&](const std::string& parent) {
					writeText("fabric_instance.wmat", WmatHeader() + "Parent: " + relative(parent) + "\n");
				};
				inherit("fabric_a.wmat");
				const auto stamp = std::filesystem::last_write_time(fullPath("fabric_instance.wmat"));
				const auto before = FingerprintAsset(instance);
				CHECK(before.Exists && before.FromContent);
				AssetFileWatch watch;
				watch.Watch(instance);
				CHECK(watch.Poll(1.0).empty());
				inherit("fabric_b.wmat");
				std::filesystem::last_write_time(fullPath("fabric_instance.wmat"), stamp);
				const auto after = FingerprintAsset(instance);
				CHECK(after.Value != before.Value);
				CHECK(watch.Poll(1.0).empty());
				CHECK(watch.Poll(1.0) == std::vector<std::string>{instance});
				std::filesystem::remove(fullPath("fabric_a.wmat"));
				CHECK(FingerprintAsset(instance).Value == after.Value);
				const auto parentStamp = std::filesystem::last_write_time(fullPath("fabric_b.wmat"));
				std::string edited = original;
				const auto name = edited.find("Garnet");
				CHECK(name != std::string::npos);
				edited.replace(name, 6, "Cobalt");
				writeText("fabric_b.wmat", edited);
				std::filesystem::last_write_time(fullPath("fabric_b.wmat"), parentStamp);
				CHECK(FingerprintAsset(instance).Value != after.Value);
				CHECK(watch.Poll(1.0).empty());
				CHECK(watch.Poll(1.0) == std::vector<std::string>{instance});
				writeText("fabric_b.wmat", original);
				CHECK(FingerprintAsset(instance).Value == after.Value);
			}

			{
				writeText("m3_hot_parent.wmat", WmatHeader() + "Name: \"HotParent\"\nRoughness: 0.5\n");
				writeText("m3_hot_child.wmat",
					WmatHeader() + "Parent: material_m3_tmp/m3_hot_parent.wmat\nName: \"HotChild\"\n");
				library.Shutdown();
				library.PollAssetChanges(0.0, AssetHotReloadReport {});
				Ref<Material> child = library.Load(relative("m3_hot_child.wmat"), nullptr);
				Ref<Material> parent = library.Load(relative("m3_hot_parent.wmat"), nullptr);
				CHECK(child != nullptr && parent != nullptr);
				CHECK(child->GetDesc().Roughness == 0.5f);
				const Ref<Material> sameChild = child;
				const uint32_t childRevision = child->GetRevision();
				library.PollAssetChanges(0.0, AssetHotReloadReport {});

				writeText("m3_hot_parent.wmat", WmatHeader() + "Name: \"HotParent\"\nRoughness: 0.9\n");
				AssetHotReloadReport report;
				library.PollAssetChanges(0.05, report);
				CHECK(report.ReloadedMaterials.empty());                  // 0.05s < debounce
				report = AssetHotReloadReport {};
				library.PollAssetChanges(0.5, report);
				CHECK(report.ReloadedMaterials.size() >= 1);
				CHECK(report.FailedMaterials.empty());
				CHECK(child == sameChild);
				CHECK(child->GetDesc().Roughness > 0.89f && child->GetDesc().Roughness < 0.91f);
				CHECK(child->GetRevision() > childRevision);
				CHECK(parent->GetDesc().Roughness > 0.89f && parent->GetDesc().Roughness < 0.91f);

				child->SetMetallic(0.33f);
				child->MarkDirty(true);
				const std::string inMemoryName = child->GetDesc().Name;
				library.PollAssetChanges(0.0, AssetHotReloadReport {});
				writeText("m3_hot_parent.wmat", WmatHeader() + "Name: \"HotParent\"\nRoughness: 0.15\n");
				library.PollAssetChanges(0.05, AssetHotReloadReport {});
				report = AssetHotReloadReport {};
				library.PollAssetChanges(0.5, report);
				CHECK(std::find(report.SkippedDirtyMaterials.begin(), report.SkippedDirtyMaterials.end(),
					relative("m3_hot_child.wmat")) != report.SkippedDirtyMaterials.end());
				CHECK(child->GetDesc().Roughness > 0.89f && child->GetDesc().Roughness < 0.91f);
				CHECK(child->GetDesc().Name == inMemoryName);
				CHECK(child->IsDirty());
				library.Shutdown();
			}

			std::filesystem::remove_all(directory, ec);
			library.Shutdown();
		}

		//
		{
			using World::MaterialParamDecl;
			using World::MaterialParamSource;
			using World::ParamType;

			{
				const std::string source =
					"//! param Float Roughness = 0.4 [0,1] group(\"Surface\") label(\"Roughness\")\n"
					"//! param Vec2 Tiling = 1, 2 unit(\"tiles\") group(\"UV\")\n"
					"//! param Vec3 Tint = 1, 0.5, 0.25\n"
					"//! param Vec4 Weights = 1, 1, 1, 0.5f\n"
					"//! param Color Base = 0.8,0.2,0.1\n"
					"//! param Int Steps = 3 [0,8] unit(\"steps\")\n"
					"//! param Bool Glow = true group(\"Emissive\")\n"
					"//! param Texture2D Albedo = \"textures/icon.png\" label(\"Albedo\") doc(\"Albedo map (RGBA); empty = white\")\n"
					"//! param Texture2D NoMap = \"\"\n"
					"Surface Evaluate(MaterialInputs input)\n"
					"{\n"
					"    return MakeDefaultSurface();\n"
					"}\n";
				std::vector<MaterialParamDecl> table;
				std::string error = "sentinel";
				if (!ParseMaterialParams(source, &table, &error))
					std::printf("MaterialTests: M4-S2 annotation parse failed: %s\n", error.c_str());
				CHECK(ParseMaterialParams(source, &table, &error));
				CHECK(error.empty());
				CHECK(table.size() == 9);
				CHECK(table[0].Name == "Roughness" && table[0].Type == ParamType::Float);
				CHECK(table[0].Default == "0.4");
				CHECK(table[0].Min == 0.0f && table[0].Max == 1.0f);
				CHECK(table[0].Group == "Surface" && table[0].Label == "Roughness");
				CHECK(table[0].Unit.empty());
				CHECK(table[0].Doc.empty());
				CHECK(table[1].Type == ParamType::Vec2 && table[1].Default == "1, 2");
				CHECK(table[1].Unit == "tiles" && table[1].Group == "UV");
				CHECK(table[2].Type == ParamType::Vec3 && table[2].Default == "1, 0.5, 0.25");
				CHECK(table[3].Type == ParamType::Vec4 && table[3].Default == "1, 1, 1, 0.5");
				CHECK(table[4].Type == ParamType::Color && table[4].Default == "0.8, 0.2, 0.1, 1");
				CHECK(table[5].Type == ParamType::Int && table[5].Default == "3");
				CHECK(table[5].Min == 0.0f && table[5].Max == 8.0f && table[5].Unit == "steps");
				CHECK(table[6].Type == ParamType::Bool && table[6].Default == "true");
				CHECK(table[7].Type == ParamType::Texture2D && table[7].Default == "textures/icon.png");
				CHECK(table[7].Doc == "Albedo map (RGBA); empty = white");
				CHECK(table[8].Type == ParamType::Texture2D && table[8].Default.empty());

				for (const MaterialParamDecl& decl : table)
				{
					const std::string line = "//! " + FormatMaterialParamAnnotation(decl) + "\n";
					std::vector<MaterialParamDecl> reparsed;
					CHECK(ParseMaterialParams(line, &reparsed, &error));
					CHECK(reparsed.size() == 1);
					CHECK(reparsed[0].Name == decl.Name && reparsed[0].Type == decl.Type);
					CHECK(reparsed[0].Default == decl.Default);
					CHECK(reparsed[0].Min == decl.Min && reparsed[0].Max == decl.Max);
					CHECK(reparsed[0].Unit == decl.Unit && reparsed[0].Group == decl.Group
						&& reparsed[0].Label == decl.Label && reparsed[0].Doc == decl.Doc);
				}

				std::vector<MaterialParamDecl> empty;
				CHECK(ParseMaterialParams("Surface Evaluate(MaterialInputs input) { return MakeDefaultSurface(); }\n",
					&empty, &error));
				CHECK(empty.empty());
			}

			{
				const auto expectError = [](const std::string& source, const std::string& reasonHint,
					const std::string& linePrefix)
				{
					std::vector<MaterialParamDecl> table;
					std::string error;
					const bool parsed = ParseMaterialParams(source, &table, &error);
					if (parsed || !table.empty() || error.rfind(linePrefix, 0) != 0
						|| error.find(reasonHint) == std::string::npos)
					{
						std::printf("MaterialTests: M4-S2 want '%s' @ '%s', got: %s\n",
							reasonHint.c_str(), linePrefix.c_str(), error.c_str());
					}
					CHECK(!parsed);
					CHECK(table.empty());
					CHECK(error.rfind(linePrefix, 0) == 0);
					CHECK(error.find(reasonHint) != std::string::npos);
					return error;
				};

				const std::string unknownType = expectError("//! param Float3 Tint = 1\n",
					"Unknown parameter type", "1:11:");
				CHECK(unknownType.find("Float3") != std::string::npos);
				expectError("//! param floats Tint = 1\n", "Unknown parameter type", "1:11:");
				expectError("//! colour Float Tint = 1\n", "Unknown annotation directive", "1:5:");
				expectError("//! = 1\n", "Missing annotation directive", "1:5:");
				expectError("//! param Float Tint\n", "Missing default value", "1:");
				expectError("//! param Float Tint = [0,1]\n", "Missing default value", "1:22:");
				expectError("//! param Float Tint = 1\n//! param Vec3 Tint = 1, 1, 1\n",
					"duplicate parameter name", "2:16:");
				expectError("//! param Float Tint = 1 colour(\"x\")\n", "Unrecognized annotation content", "1:");
				expectError("//! param Float Tint = 1 [0,1] [0,2]\n", "Duplicate", "1:");
				expectError("//! param Float Tint = 1 unit(px)\n", "requires a quoted string", "1:");
				expectError("//! param Vec3 Tint = 1, 1, 1 [0,1]\n", "only valid for Float/Int", "1:");
				expectError("//! param Float Tint = 1 [1,0]\n", "exceeds upper bound", "1:");
				expectError("//! param Float Tint = 2 [0,1]\n", "out of range", "1:");
				expectError("//! param Float 2Tint = 1\n", "Missing parameter name", "1:17:");
				expectError("//! param Float u_Speed = 1\n", "reserved", "1:17:");
				expectError("//! param Float input = 1\n", "reserved", "1:17:");
				expectError("//! param Vec3 Tint = 1, 1\n", "invalid", "1:");
				expectError("//! param Bool Glow = yes\n", "invalid", "1:");
			}

			{
				std::string normalized;
				std::string error;
				CHECK(NormalizeParamValue(ParamType::Float, "0.500f", &normalized, &error)
					&& normalized == "0.5");
				CHECK(NormalizeParamValue(ParamType::Int, "3.0", &normalized, &error)
					&& normalized == "3");
				CHECK(NormalizeParamValue(ParamType::Bool, "TRUE", &normalized, &error)
					&& normalized == "true");
				CHECK(NormalizeParamValue(ParamType::Vec2, "1,2", &normalized, &error)
					&& normalized == "1, 2");
				CHECK(NormalizeParamValue(ParamType::Color, "1,0.5,0.25", &normalized, &error)
					&& normalized == "1, 0.5, 0.25, 1");
				CHECK(NormalizeParamValue(ParamType::Texture2D, "\"textures/x.png\"", &normalized, &error)
					&& normalized == "textures/x.png");
				CHECK(NormalizeParamValue(ParamType::Texture2D, "", &normalized, &error) && normalized.empty());
				CHECK(!NormalizeParamValue(ParamType::Float, "abc", &normalized, &error));
				CHECK(!NormalizeParamValue(ParamType::Vec3, "1, 2", &normalized, &error));
				CHECK(!NormalizeParamValue(ParamType::Int, "1.5", &normalized, &error));
				CHECK(!NormalizeParamValue(ParamType::Bool, "yes", &normalized, &error));
				CHECK(FormatParamFloatText(0.4997164f) == "0.4997164");
				CHECK(FormatParamFloatText(0.5f) == "0.5");
				CHECK(IsReflectedTypeCompatible(ParamType::Float, "float"));
				CHECK(!IsReflectedTypeCompatible(ParamType::Float, "v2float"));
				CHECK(IsReflectedTypeCompatible(ParamType::Vec2, "v2float"));
				CHECK(IsReflectedTypeCompatible(ParamType::Vec3, "v3float"));
				CHECK(IsReflectedTypeCompatible(ParamType::Vec4, "v4float"));
				CHECK(IsReflectedTypeCompatible(ParamType::Color, "v4float"));
				CHECK(IsReflectedTypeCompatible(ParamType::Int, "int"));
				CHECK(!IsReflectedTypeCompatible(ParamType::Int, "uint"));
				CHECK(IsReflectedTypeCompatible(ParamType::Bool, "uint"));
				CHECK(!IsReflectedTypeCompatible(ParamType::Bool, "int"));
			}

			{
				const std::string source =
					"//! param Float Roughness = 0.4 [0,1] unit(\"m\") group(\"Surface\") "
						"label(\"Roughness\") doc(\"Surface roughness: 0 = mirror.\")\n"
					"//! param Vec2 Tiling = 1, 2 doc(\"UV Density\") unit(\"tiles\")\n"          // fields may appear in any order
					"//! param Bool Glow = true // trailing comment: descriptions do not have to be inside doc()\n"
					"//! param Texture2D Albedo = \"textures//icon.png\" doc(\"the // in the path is preserved verbatim\")\n"
					"//! param Int Steps = 3 [0,8] doc(\"the ) in clamp(x, 0, 1) does not need escaping\")\n"
					"//! param Float Escaped = 0.5 doc(\"Text with a quote \\\" and a backslash \\\\\")\n";
				std::vector<MaterialParamDecl> table;
				std::string error = "sentinel";
				if (!ParseMaterialParams(source, &table, &error))
					std::printf("MaterialTests: MAT-UI7a doc parse failed: %s\n", error.c_str());
				CHECK(ParseMaterialParams(source, &table, &error));
				CHECK(error.empty());
				CHECK(table.size() == 6);
				CHECK(table[0].Doc == "Surface roughness: 0 = mirror.");
				CHECK(table[0].Unit == "m" && table[0].Group == "Surface"
					&& table[0].Label == "Roughness");
				CHECK(table[1].Type == ParamType::Vec2 && table[1].Default == "1, 2");
				CHECK(table[1].Doc == "UV Density" && table[1].Unit == "tiles");
				CHECK(table[2].Default == "true" && table[2].Doc.empty());
				CHECK(table[3].Default == "textures//icon.png");
				CHECK(table[3].Doc == "the // in the path is preserved verbatim");
				CHECK(table[4].Doc == "the ) in clamp(x, 0, 1) does not need escaping");
				CHECK(table[5].Doc == "Text with a quote \" and a backslash \\");

				const std::string canonical =
					"//! param Float Roughness = 0.4 [0.02,1] unit(\"m\") group(\"Surface\") "
						"label(\"Roughness\") doc(\"Surface roughness: 0 = mirror.\")\n";
				std::vector<MaterialParamDecl> canonicalTable;
				CHECK(ParseMaterialParams(canonical, &canonicalTable, &error));
				CHECK(canonicalTable.size() == 1);
				const std::string written =
					"//! " + FormatMaterialParamAnnotation(canonicalTable[0]) + "\n";
				CHECK(written == canonical);

				for (const MaterialParamDecl& decl : table)
				{
					const std::string first = FormatMaterialParamAnnotation(decl);
					std::vector<MaterialParamDecl> reparsed;
					CHECK(ParseMaterialParams("//! " + first + "\n", &reparsed, &error));
					CHECK(reparsed.size() == 1);
					CHECK(reparsed[0].Name == decl.Name && reparsed[0].Type == decl.Type);
					CHECK(reparsed[0].Default == decl.Default);
					CHECK(reparsed[0].Unit == decl.Unit && reparsed[0].Group == decl.Group
						&& reparsed[0].Label == decl.Label && reparsed[0].Doc == decl.Doc);
					CHECK(FormatMaterialParamAnnotation(reparsed[0]) == first);
				}

				std::vector<MaterialParamDecl> legacy;
				CHECK(ParseMaterialParams("//! param Float Old = 0.25 [0,1] unit(\"x\") group(\"G\") label(\"L\")\n",
					&legacy, &error));
				CHECK(legacy.size() == 1 && legacy[0].Doc.empty());
				CHECK(FormatMaterialParamAnnotation(legacy[0])
					== "param Float Old = 0.25 unit(\"x\") group(\"G\") label(\"L\")");

				const std::string longAscii(400, 'a');
				std::vector<MaterialParamDecl> longTable;
				CHECK(ParseMaterialParams("//! param Float Long = 0 doc(\"" + longAscii + "\")\n",
					&longTable, &error));
				CHECK(longTable.size() == 1);
				CHECK(longTable[0].Doc.size() == kMaxMaterialParamDocBytes);
				CHECK(longTable[0].Doc == longAscii.substr(0, kMaxMaterialParamDocBytes));

				const auto isValidUtf8 = [](const std::string& text)
				{
					size_t index = 0;
					while (index < text.size())
					{
						const unsigned char lead = static_cast<unsigned char>(text[index]);
						size_t extra = 0;
						if (lead < 0x80u) extra = 0;
						else if ((lead & 0xE0u) == 0xC0u) extra = 1;
						else if ((lead & 0xF0u) == 0xE0u) extra = 2;
						else if ((lead & 0xF8u) == 0xF0u) extra = 3;
						else return false;
						if (index + extra >= text.size())
							return false;
						for (size_t step = 1; step <= extra; ++step)
							if ((static_cast<unsigned char>(text[index + step]) & 0xC0u) != 0x80u)
								return false;
						index += extra + 1;
					}
					return true;
				};
				std::string cjk;
				for (int index = 0; index < 100; ++index)
					cjk += "中";
				std::vector<MaterialParamDecl> cjkTable;
				CHECK(ParseMaterialParams("//! param Float Wide = 0 doc(\"" + cjk + "\")\n",
					&cjkTable, &error));
				CHECK(cjkTable.size() == 1);
				CHECK(cjkTable[0].Doc.size() <= kMaxMaterialParamDocBytes);
				CHECK(cjkTable[0].Doc == cjk.substr(0, cjkTable[0].Doc.size()));
				CHECK(isValidUtf8(cjkTable[0].Doc));
				MaterialParamDecl manual;
				manual.Name = "Manual";
				manual.Type = ParamType::Float;
				manual.Default = "1";
				manual.Doc = std::string(400, 'b');
				std::vector<MaterialParamDecl> manualBack;
				CHECK(ParseMaterialParams("//! " + FormatMaterialParamAnnotation(manual) + "\n",
					&manualBack, &error));
				CHECK(manualBack.size() == 1
					&& manualBack[0].Doc.size() == kMaxMaterialParamDocBytes);

				const auto expectDocError = [](const std::string& text, const std::string& reasonHint)
				{
					std::vector<MaterialParamDecl> bad;
					std::string badError;
					const bool parsed = ParseMaterialParams(text, &bad, &badError);
					if (parsed || !bad.empty() || badError.find(reasonHint) == std::string::npos)
						std::printf("MaterialTests: MAT-UI7a want '%s', got: %s\n",
							reasonHint.c_str(), badError.c_str());
					CHECK(!parsed);
					CHECK(bad.empty());
					CHECK(badError.find(reasonHint) != std::string::npos);
				};
				expectDocError("//! param Float X = 1 doc(Tint)\n", "requires a quoted string");
				expectDocError("//! param Float X = 1 doc(\"unterminated\n", "unclosed quote");
				expectDocError("//! param Float X = 1 doc(\"x\"\n", "missing closing");
				expectDocError("//! param Float X = 1 doc(\"a\") doc(\"b\")\n", "Field doc(...) is duplicated");
				expectDocError("//! param Float X = 1 docs(\"x\")\n", "Unrecognized annotation content");
				expectDocError("//! // only a comment\n", "Missing annotation directive");
			}

			{
				const std::string reflectionJson = R"JSON({
  "version": 1,
  "parameters": [
    { "name": "u_ShadowMap", "binding": { "kind": "descriptorTableSlot", "index": 3 },
      "type": { "kind": "resource", "baseShape": "texture2D" } },
    { "name": "MaterialParams", "binding": { "kind": "descriptorTableSlot", "space": 1, "index": 4 },
      "type": { "kind": "constantBuffer", "elementType": { "kind": "struct", "fields": [
        { "name": "Roughness", "type": { "kind": "scalar", "scalarType": "float32" },
          "binding": { "kind": "uniform", "offset": 0, "size": 4 } },
        { "name": "Tint", "type": { "kind": "vector", "elementCount": 4,
          "elementType": { "kind": "scalar", "scalarType": "float32" } },
          "binding": { "kind": "uniform", "offset": 16, "size": 16 } },
        { "name": "Glow", "type": { "kind": "scalar", "scalarType": "bool" },
          "binding": { "kind": "uniform", "offset": 32, "size": 4 } }
      ], "sizes": [ { "kind": "uniform", "value": 48, "alignment": 16 } ] } } },
    { "name": "Albedo", "binding": { "kind": "descriptorTableSlot", "space": 2, "index": 4 },
      "type": { "kind": "resource", "baseShape": "texture2D" } }
  ],
  "entryPoints": [ { "name": "PSMain", "stage": "fragment" } ]
})JSON";

				const auto emit = [](std::vector<uint32_t>& words, uint32_t opcode,
					std::vector<uint32_t> operands)
				{
					words.push_back(((static_cast<uint32_t>(operands.size()) + 1u) << 16) | opcode);
					for (const uint32_t operand : operands)
						words.push_back(operand);
				};
				std::vector<uint32_t> spirvWords = { 0x07230203u, 0x00010000u, 0u, 100u, 0u };
				emit(spirvWords, 71, { 1u, 33u, 4u });        // OpDecorate %1 Binding 4
				emit(spirvWords, 71, { 1u, 34u, 1u });        // OpDecorate %1 DescriptorSet 1
				emit(spirvWords, 71, { 5u, 33u, 4u });        // OpDecorate %5 Binding 4
				emit(spirvWords, 71, { 5u, 34u, 2u });        // OpDecorate %5 DescriptorSet 2
				emit(spirvWords, 59, { 2u, 1u, 2u });         // %1 = OpVariable %2 Uniform
				emit(spirvWords, 59, { 3u, 5u, 0u });         // %5 = OpVariable %3 UniformConstant
				emit(spirvWords, 43, { 4u, 20u, 0u });        // %20 = OpConstant %4 0
				emit(spirvWords, 43, { 4u, 21u, 2u });        // %21 = OpConstant %4 2
				emit(spirvWords, 65, { 6u, 30u, 1u, 20u });   // %30 = OpAccessChain %6 %1 %20
				emit(spirvWords, 65, { 7u, 31u, 1u, 21u });   // %31 = OpAccessChain %7 %1 %21
				std::vector<uint8_t> spirvFixture(spirvWords.size() * sizeof(uint32_t));
				std::memcpy(spirvFixture.data(), spirvWords.data(), spirvFixture.size());

				MaterialParamLayout layout;
				std::string error;
				CHECK(ReflectParamLayoutFromReflectionJson(reflectionJson, spirvFixture, &layout, &error));
				std::printf("MaterialTests: Slang reflection-json layout\n%s",
					FormatParamLayout(layout).c_str());
				CHECK(layout.CbufferSet == 1 && layout.CbufferBinding == 4);
				CHECK(layout.Fields.size() == 3);
				CHECK(layout.Fields[0].Name == "Roughness" && layout.Fields[0].ReflectedType == "float");
				CHECK(layout.Fields[0].Offset == 0 && layout.Fields[0].Size == 4);
				CHECK(layout.Fields[1].Name == "Tint" && layout.Fields[1].ReflectedType == "v4float");
				CHECK(layout.Fields[1].Offset == 16 && layout.Fields[1].Size == 16);
				CHECK(layout.Fields[2].Name == "Glow" && layout.Fields[2].ReflectedType == "uint");
				CHECK(layout.Fields[2].Type == ParamType::Bool);
				CHECK(layout.CbufferSize == 48);
				CHECK(layout.UsedMembers.size() == 2);
				CHECK(layout.UsedMembers[0] == "Glow" && layout.UsedMembers[1] == "Roughness");
				CHECK(layout.Textures.size() == 1);
				CHECK(layout.Textures[0].Name == "Albedo" && layout.Textures[0].Set == 2
					&& layout.Textures[0].Binding == 4);
				CHECK(layout.Textures[0].ReflectedType == "type.2d.image");

				std::vector<MaterialParamDecl> table;
				table.push_back(MaterialParamDecl { "Roughness", ParamType::Float, "0.25" });
				table.push_back(MaterialParamDecl { "Tint", ParamType::Color, "1, 1, 1, 1" });
				table.push_back(MaterialParamDecl { "Glow", ParamType::Bool, "true" });
				std::vector<MaterialParamOverride> overrides;
				overrides.push_back(MaterialParamOverride { "Roughness", "0.75" });
				overrides.push_back(MaterialParamOverride { "Glow", "false" });
				std::vector<uint8_t> bytes;
				CHECK(PackParamValues(layout, table, overrides, &bytes, &error));
				CHECK(bytes.size() == 48);
				float roughness = 0.0f;
				std::memcpy(&roughness, bytes.data(), sizeof(roughness));
				CHECK(roughness == 0.75f);
				float tint[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				std::memcpy(tint, bytes.data() + 16, sizeof(tint));
				CHECK(tint[0] == 1.0f && tint[1] == 1.0f && tint[2] == 1.0f && tint[3] == 1.0f);
        uint32_t glow = 1u;
        std::memcpy(&glow, bytes.data() + 32, sizeof(glow));
        CHECK(glow == 0u);
        std::printf("MaterialTests: M4-S2 packed %zu bytes -> Roughness=%.3f Tint=(%.2f,%.2f,%.2f,%.2f) Glow=%u\n",
          bytes.size(), static_cast<double>(roughness), static_cast<double>(tint[0]),
          static_cast<double>(tint[1]), static_cast<double>(tint[2]), static_cast<double>(tint[3]),
          glow);
      }

			{
				CHECK(std::filesystem::exists(std::filesystem::current_path() / "CMakeLists.txt"));
				std::error_code ec;
				const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH)
					/ "material_m4s2_tmp";
				std::filesystem::remove_all(directory, ec);
				std::filesystem::create_directories(directory, ec);
				const auto fullPath = [&directory](const std::string& fileName)
				{
					return directory / fileName;
				};
				const auto writeText = [&fullPath](const std::string& fileName, const std::string& text)
				{
					std::ofstream file(fullPath(fileName), std::ios::binary | std::ios::trunc);
					file << text;
					file.flush();
				};
				const auto readText = [&fullPath](const std::string& fileName)
				{
					std::ifstream file(fullPath(fileName), std::ios::binary);
					return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
				};
				const auto relative = [](const std::string& fileName)
				{
					return "material_m4s2_tmp/" + fileName;
				};
				MaterialLibrary& library = MaterialLibrary::Get();
				std::string error;

				writeText("glass.slang",
					"//! param Float Roughness = 0.4 [0,1] group(\"Surface\") label(\"Roughness\")\n"
					"//! param Color Tint = 1, 1, 1, 1 group(\"Surface\")\n"
					"//! param Int Steps = 2 [0,8]\n"
					"//! param Bool Glow = true\n"
					"//! param Texture2D Albedo = \"\"\n"
					"Surface Evaluate(MaterialInputs input)\n"
					"{\n"
					"    Surface surface = MakeDefaultSurface();\n"
					"    surface.Roughness = Roughness;\n"
					"    surface.BaseColor = Tint.rgb;\n"
					"    if (Glow) surface.Emissive = float3(Steps, 0.0f, 0.0f);\n"
					"    surface.BaseColor *= Albedo.Sample(input.UV).rgb;\n"
					"    return surface;\n"
					"}\n");
				writeText("mat_base.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/glass.slang\n"
					"Name: \"Glass\"\n"
					"Params:\n"
					"  Roughness: 0.75\n"
					"  Albedo: \"textures/Icon.png\"\n");

				Ref<Material> material = library.Load(relative("mat_base.wmat"), &error);
				CHECK(material != nullptr);
				CHECK(error.empty());
				CHECK(material->HasShaderOverride());
				CHECK(material->ShaderPath() == relative("glass.slang"));
				CHECK(material->ShaderWarning().empty());
				CHECK(material->Params().size() == 5);
				CHECK(material->ParamOverrides().size() == 2);
				CHECK(material->HasParamOverride("Roughness"));
				CHECK(!material->HasParamOverride("Tint"));
				CHECK(material->ParamSource("Roughness") == MaterialParamSource::Local);
				CHECK(material->ParamSource("Tint") == MaterialParamSource::ShaderDefault);
				CHECK(material->ParamDefaultValue("Tint") == "1, 1, 1, 1");
				CHECK(material->ResolvedParamValue("Tint") == "1, 1, 1, 1");
				CHECK(material->ResolvedParamValue("Roughness") == "0.75");
				CHECK(material->ResolvedParamValue("Albedo") == "textures/Icon.png");
				CHECK(material->ResolvedParamValue("Steps") == "2");
				CHECK(!material->ParamMatchesDefault("Roughness"));
				CHECK(material->ParamWarnings().empty());
				CHECK(library.GetLoadWarning(relative("mat_base.wmat")).empty());

				material->SetParamOverride("Steps", "2");
				CHECK(material->ParamMatchesDefault("Steps"));
				material->SetParamOverride("Tint", "0.5,0.5,0.5");
				CHECK(material->HasParamOverride("Tint"));
				CHECK(material->ResolvedParamValue("Tint") == "0.5, 0.5, 0.5, 1");
				CHECK(!material->ParamMatchesDefault("Tint"));

				writeText("mat_undeclared.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/glass.slang\n"
					"Params:\n"
					"  Nope: 1\n");
				std::string undeclaredWarning;
				Ref<Material> undeclared = library.Load(relative("mat_undeclared.wmat"), &undeclaredWarning);
				CHECK(undeclared != nullptr);
				CHECK(undeclaredWarning.find("not declared") != std::string::npos);
				CHECK(undeclaredWarning.find("Nope") != std::string::npos);
				CHECK(undeclared->ParamWarnings().size() == 1);
				CHECK(library.GetLoadWarning(relative("mat_undeclared.wmat")).find("Nope")
					!= std::string::npos);
				CHECK(library.Save(undeclared, relative("mat_undeclared.wmat"), &error));
				CHECK(readText("mat_undeclared.wmat").find("Nope: 1") != std::string::npos);

				writeText("mat_badvalue.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/glass.slang\n"
					"Params:\n"
					"  Roughness: 0.5, 0.5\n");
				std::string badValueWarning;
				Ref<Material> badValue = library.Load(relative("mat_badvalue.wmat"), &badValueWarning);
				CHECK(badValue != nullptr);
				CHECK(badValueWarning.find("does not match") != std::string::npos);
				CHECK(badValue->FindParamOverride("Roughness") && *badValue->FindParamOverride("Roughness") == "0.5, 0.5");
				CHECK(badValue->ResolvedParamValue("Roughness") == badValue->ParamDefaultValue("Roughness"));
				CHECK(library.Save(badValue, relative("mat_badvalue.wmat"), &error));
				CHECK(readText("mat_badvalue.wmat").find("Roughness: \"0.5, 0.5\"") != std::string::npos);

				writeText("mat_missing_shader.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/__missing__.slang\n"
					"Params:\n"
					"  Roughness: 0.3\n");
				std::string missingWarning;
				Ref<Material> missing = library.Load(relative("mat_missing_shader.wmat"), &missingWarning);
				CHECK(missing != nullptr);
				CHECK(missingWarning.find("could not be read") != std::string::npos);
				CHECK(missing->Params().empty());
				CHECK(missing->FindParamOverride("Roughness") && *missing->FindParamOverride("Roughness") == "0.3");
				CHECK(missing->ResolvedParamValue("Roughness").empty());

				writeText("broken.slang", "//! param Float3 X = 1\n");
				writeText("mat_broken_shader.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/broken.slang\n");
				std::string brokenWarning;
				Ref<Material> broken = library.Load(relative("mat_broken_shader.wmat"), &brokenWarning);
				CHECK(broken != nullptr);
				CHECK(brokenWarning.find("annotation parameter table parse failed") != std::string::npos);
				CHECK(brokenWarning.find("1:11:") != std::string::npos);

				writeText("mat_hlslext_shader.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/hlslext_glass.hlsl\n"
					"Params:\n"
					"  Roughness: 0.1\n");
				std::string hslExtWarning;
				Ref<Material> hslExt = library.Load(relative("mat_hlslext_shader.wmat"), &hslExtWarning);
				CHECK(hslExt != nullptr);
				CHECK(hslExt->HasShaderOverride());
				CHECK(hslExt->ShaderPath() == relative("hlslext_glass.hlsl"));
				CHECK(hslExt->Params().empty());
				CHECK(hslExt->ShaderWarning().find("could not be read") != std::string::npos);
				CHECK(hslExt->ShaderWarning().find(".hlsl") != std::string::npos);
				CHECK(hslExt->ShaderWarning().find("legacy") == std::string::npos);
				CHECK(hslExt->ShaderWarning().find("migrate") == std::string::npos);
				CHECK(hslExtWarning.find(hslExt->ShaderWarning()) != std::string::npos);
				CHECK(library.GetLoadWarning(relative("mat_hlslext_shader.wmat"))
					.find(hslExt->ShaderWarning()) != std::string::npos);
				std::printf("[Slang-B1sk] .hlsl material reference (no migration hint): %s\n",
					hslExt->ShaderWarning().c_str());

				writeText("mat_parent.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/glass.slang\n"
					"Name: \"Parent\"\n"
					"Params:\n"
					"  Roughness: 0.5\n");
				writeText("mat_child.wmat",
					WmatHeader() + ""
					"Parent: material_m4s2_tmp/mat_parent.wmat\n"
					"Name: \"Child\"\n"
					"Params:\n"
					"  Tint: 0.25, 0.25, 0.25, 1\n");
				Ref<Material> child = library.Load(relative("mat_child.wmat"), &error);
				CHECK(child != nullptr);
				CHECK(error.empty());
				CHECK(!child->HasShaderOverride());
				CHECK(child->ShaderPath() == relative("glass.slang"));
				CHECK(child->Params().size() == 5);
				CHECK(!child->HasParamOverride("Roughness"));
				CHECK(child->ParamSource("Roughness") == MaterialParamSource::Parent);
				CHECK(child->ResolvedParamValue("Roughness") == "0.5");
				CHECK(child->ParamSource("Tint") == MaterialParamSource::Local);
				CHECK(child->ResolvedParamValue("Tint") == "0.25, 0.25, 0.25, 1");
				CHECK(child->ParamSource("Steps") == MaterialParamSource::ShaderDefault);

				CHECK(library.Save(child, relative("mat_child_saved.wmat"), &error));
				const std::string saved = readText("mat_child_saved.wmat");
				CHECK(saved.find("FormatVersion: 4\n") != std::string::npos);
				CHECK(saved.find("\nAssetId: 0x") != std::string::npos);
				CHECK(saved.find("\nParent: material_m4s2_tmp/mat_parent.wmat\n") != std::string::npos);
				CHECK(saved.find("\nName: \"Child\"\n") != std::string::npos);
				CHECK(saved.find("\nParams:\n") != std::string::npos);
				CHECK(saved.find("\n  Tint: [0.25, 0.25, 0.25, 1]\n") != std::string::npos);
				CHECK(saved.find("Shader:") == std::string::npos);
				CHECK(saved.find("Roughness") == std::string::npos);
				CHECK(saved.find("Metallic") == std::string::npos);

				material->SetParamOverride("Steps", "5");
				CHECK(library.Save(material, relative("mat_base_saved.wmat"), &error));
				const std::string savedBase = readText("mat_base_saved.wmat");
				CHECK(savedBase.find("FormatVersion: 4\n") != std::string::npos);
				CHECK(savedBase.find("Shader: material_m4s2_tmp/glass.slang\n") != std::string::npos);
				CHECK(savedBase.find("  Roughness: 0.75\n") != std::string::npos);
				CHECK(savedBase.find("  Albedo: \"textures/Icon.png\"\n") != std::string::npos);
				CHECK(savedBase.find("  Tint: [0.5, 0.5, 0.5, 1]\n") != std::string::npos);
				CHECK(savedBase.find("  Steps: 5\n") != std::string::npos);
				CHECK(savedBase.find("Glow") == std::string::npos);
				Ref<Material> reopened = library.Load(relative("mat_base_saved.wmat"), &error);
				CHECK(reopened != nullptr);
				CHECK(reopened->ParamOverrides().size() == 4);
				CHECK(reopened->ResolvedParamValue("Steps") == "5");
				CHECK(reopened->ResolvedParamValue("Glow") == "true");

				reopened->RevertParam("Steps");
				reopened->RevertParam("Roughness");
				CHECK(library.Save(reopened, relative("mat_base_saved.wmat"), &error));
				const std::string reverted = readText("mat_base_saved.wmat");
				CHECK(reverted.find("  Steps:") == std::string::npos);
				CHECK(reverted.find("  Roughness:") == std::string::npos);
				CHECK(reopened->ResolvedParamValue("Roughness") == "0.4");

				material->RevertShader();
				CHECK(!material->HasShaderOverride());
				CHECK(material->ShaderPath().empty());
				CHECK(material->Params().empty());

				{
					writeText("m4s3_probe.slang",
						"//! param Float Roughness = 0.4 [0,1]\n"
						"//! param Int Steps = 2 [0,8]\n"
						"Surface Evaluate(MaterialInputs input)\n"
						"{\n"
						"    Surface surface = MakeDefaultSurface();\n"
						"    surface.Roughness = Roughness;\n"
						"    surface.Emissive = float3(Steps, 0.0f, 0.0f);\n"
						"    return surface;\n"
						"}\n");
					writeText("m4s3_probe.wmat",
						WmatHeader() + ""
						"Shader: material_m4s2_tmp/m4s3_probe.slang\n"
						"Name: \"Probe\"\n"
						"Params:\n"
						"  Roughness: 0.6\n");

					Ref<Material> probe = library.Load(relative("m4s3_probe.wmat"), &error);
					CHECK(probe != nullptr);
					CHECK(probe->Params().size() == 2);
					CHECK(probe->SurfaceKey() == relative("m4s3_probe.slang"));
					probe->SetSurfaceKeyOverride(relative("m4s3_probe.slang") + "#preview");
					CHECK(probe->SurfaceKey() == relative("m4s3_probe.slang") + "#preview");
					probe->SetSurfaceKeyOverride(std::string());
					CHECK(probe->SurfaceKey() == relative("m4s3_probe.slang"));
					CHECK(probe->SurfaceKeyOverride().empty());

					const AssetFingerprint shaderBefore = FingerprintAsset(relative("m4s3_probe.slang"));
					const AssetFingerprint materialBefore = FingerprintAsset(relative("m4s3_probe.wmat"));
					CHECK(shaderBefore.Exists && shaderBefore.FromContent);
					CHECK(materialBefore.Exists && materialBefore.FromContent);

					AssetHotReloadReport baseline;
					library.PollAssetChanges(0.0, baseline);
					CHECK(!baseline.Any());

				const uint32_t revisionBefore = probe->GetRevision();
				const size_t paramsBefore = probe->Params().size();
				writeText("m4s3_probe.slang",
						"//! param Float Roughness = 0.4 [0,1]\n"
						"Surface Evaluate(MaterialInputs input)\n"
						"{\n"
						"    Surface surface = MakeDefaultSurface();\n"
						"    surface.Roughness = Roughness * 0.5f;\n"
						"    return surface;\n"
						"}\n");

					const AssetFingerprint shaderAfter = FingerprintAsset(relative("m4s3_probe.slang"));
					const AssetFingerprint materialAfter = FingerprintAsset(relative("m4s3_probe.wmat"));
					CHECK(shaderAfter.Value != shaderBefore.Value);
					CHECK(materialAfter.Value != materialBefore.Value);

					const char* hotReloadSwitch = std::getenv("WLD_ASSET_HOTRELOAD");
					const bool hotReloadEnabled = !(hotReloadSwitch && *hotReloadSwitch
						&& std::string(hotReloadSwitch) == "0");
					if (hotReloadEnabled)
					{
						AssetHotReloadReport observed;
						library.PollAssetChanges(0.0, observed);
						CHECK(observed.ChangedShaders.empty());
						library.PollAssetChanges(0.2, observed);
						CHECK(observed.ChangedShaders.size() == 1);
						CHECK(observed.ChangedShaders[0] == relative("m4s3_probe.slang"));
					CHECK(probe->Params().size() == 1);
					CHECK(probe->GetRevision() > revisionBefore);
					std::printf("MaterialTests: M4-S3 shader fingerprint %016llx -> %016llx, "
						"material fingerprint %016llx -> %016llx, revision %u -> %u (params %zu -> %zu)\n",
						static_cast<unsigned long long>(shaderBefore.Value),
						static_cast<unsigned long long>(shaderAfter.Value),
						static_cast<unsigned long long>(materialBefore.Value),
						static_cast<unsigned long long>(materialAfter.Value),
						revisionBefore, probe->GetRevision(), paramsBefore, probe->Params().size());
				}
			}

			{
				std::error_code libEc;
				const std::filesystem::path libDirectory =
					std::filesystem::path(WLD_TEST_ASSETPATH) / "shaders" / "lib";
				std::filesystem::create_directories(libDirectory, libEc);
				const std::filesystem::path libFull = libDirectory / "hotr_t2_lib.slang";
				const std::filesystem::path rootFull =
					std::filesystem::path(WLD_TEST_ASSETPATH) / "material_m4s2_tmp" / "m4s3_lib_probe.slang";
				const std::string libLogical = "shaders/lib/hotr_t2_lib.slang";
				const std::string rootLogical = "material_m4s2_tmp/m4s3_lib_probe.slang";
				const auto writeLib = [&libFull](const std::string& text)
				{
					std::ofstream file(libFull, std::ios::binary | std::ios::trunc);
					file << text;
				};
				const auto writeRoot = [&rootFull](const std::string& text)
				{
					std::ofstream file(rootFull, std::ios::binary | std::ios::trunc);
					file << text;
				};

				writeLib(
					"float HotrT2Scale()\n"
					"{\n"
					"    return 1.0f;\n"
					"}\n");
				writeRoot(
					"#include \"lib/hotr_t2_lib.slang\"\n"
					"//! param Float Roughness = 0.4 [0,1]\n"
					"Surface Evaluate(MaterialInputs input)\n"
					"{\n"
					"    Surface surface = MakeDefaultSurface();\n"
					"    surface.Roughness = Roughness * HotrT2Scale();\n"
					"    return surface;\n"
					"}\n");
				writeText("m4s3_lib_probe.wmat",
					WmatHeader() + ""
					"Shader: material_m4s2_tmp/m4s3_lib_probe.slang\n"
					"Name: \"LibProbe\"\n");

				Ref<Material> libProbe = library.Load(relative("m4s3_lib_probe.wmat"), &error);
				CHECK(libProbe != nullptr);
				CHECK(libProbe->ShaderPath() == rootLogical);
				CHECK(libProbe->Params().size() == 1);

				std::vector<std::filesystem::path> rootsForResolve;
				rootsForResolve.push_back(std::filesystem::path(WLD_TEST_ASSETPATH) / "material_m4s2_tmp");
				rootsForResolve.push_back(std::filesystem::path(WLD_TEST_ASSETPATH) / "shaders");
				std::string rootSource;
				CHECK(MaterialIO::ReadFileText(rootLogical, rootSource));
				const std::vector<std::filesystem::path> dependencies =
					MaterialSurfaceCompiler::ResolveDependencies(rootSource, rootsForResolve);
				CHECK(dependencies.size() == 1);
				CHECK(dependencies[0].is_absolute());
				CHECK(MaterialLibrary::NormalizePath(dependencies[0].generic_string())
					== MaterialLibrary::NormalizePath(libFull.string()));

				AssetHotReloadReport libBaseline;
				library.PollAssetChanges(0.0, libBaseline);
				CHECK(!libBaseline.Any());
				const uint32_t libRevisionBefore = libProbe->GetRevision();

				writeLib(
					"float HotrT2Scale()\n"
					"{\n"
					"    return 0.5f;\n"
					"}\n");
				AssetHotReloadReport libReport;
				library.PollAssetChanges(0.0, libReport);
				CHECK(libReport.ChangedShaders.empty());
				library.PollAssetChanges(0.2, libReport);
				CHECK(libReport.ChangedShaders.size() == 1);
				CHECK(libReport.ChangedShaders[0] == rootLogical);
				CHECK(libProbe->GetRevision() > libRevisionBefore);

				const uint32_t rootRevisionBefore = libProbe->GetRevision();
				writeRoot(
					"#include \"lib/hotr_t2_lib.slang\"\n"
					"//! param Float Roughness = 0.4 [0,1]\n"
					"Surface Evaluate(MaterialInputs input)\n"
					"{\n"
					"    Surface surface = MakeDefaultSurface();\n"
					"    surface.Roughness = Roughness * HotrT2Scale() * 0.75f;\n"
					"    return surface;\n"
					"}\n");
				AssetHotReloadReport rootReport;
				library.PollAssetChanges(0.0, rootReport);
				CHECK(rootReport.ChangedShaders.empty());
				library.PollAssetChanges(0.2, rootReport);
				CHECK(rootReport.ChangedShaders.size() == 1);
				CHECK(rootReport.ChangedShaders[0] == rootLogical);
				CHECK(libProbe->GetRevision() > rootRevisionBefore);

				std::error_code cleanupEc;
				std::filesystem::remove(libFull, cleanupEc);
			}

			library.Shutdown();
			std::filesystem::remove_all(directory, ec);
			}
		}

		{
			const char* kBotanicalMats[] = {
				"Engine/content/materials/foliage/bush_leaves.wmat",
				"Engine/content/materials/foliage/fern_fronds.wmat",
				"Engine/content/materials/foliage/grass_tuft.wmat",
				"Engine/content/materials/foliage/wild_flower.wmat",
			};
			auto checkEngineTexExists = [](const std::string& logical) {
				CHECK(!logical.empty());
				const std::string rel = (logical.rfind("engine/", 0) == 0) ? logical.substr(7) : logical;
				const std::filesystem::path diskPath = std::filesystem::path("Engine/content") / rel;
				std::error_code ec;
				CHECK(std::filesystem::exists(diskPath, ec));
				CHECK(std::filesystem::file_size(diskPath, ec) > 1024u);
			};
			for (const char* matFile : kBotanicalMats)
			{
				std::ifstream stream(matFile, std::ios::binary);
				CHECK(stream.is_open());
				const std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
				World::MaterialDesc desc;
				std::string parseErr;
				CHECK(World::MaterialIO::Parse(content, desc, &parseErr).Success);
				CHECK(desc.DoubleSided);
				CHECK(desc.BlendMode == World::MaterialBlendMode::Masked);
				CHECK(desc.Subsurface > 0.2f);
				checkEngineTexExists(desc.AlbedoTexture);
				checkEngineTexExists(desc.NormalTexture);
				checkEngineTexExists(desc.MetallicRoughnessTexture);
				checkEngineTexExists(desc.OcclusionTexture);
			}
		}


		{
			const MaterialDesc& defaults = MaterialIO::DefaultMaterialDesc();

			const std::string v1Text =
				"# WorldEngine material asset v1.\n"
				"FormatVersion: 1\n"
				"AssetId: " + FormatAssetId(kWmatId) + "\n"
				"Name: \"LegacyV1Steel\"\n"
				"BaseColor: [0.6, 0.65, 0.7, 1.0]\n"
				"Metallic: 0.85\n"
				"Roughness: 0.28\n"
				"Emissive: [0.0, 0.0, 0.0]\n"
				"AlbedoTexture: \"textures/quadrants.png\"\n"
				"NormalTexture: \"textures/Icon.png\"\n"
				"BlendMode: Opaque\n"
				"DoubleSided: false\n";

			MaterialDocument v1Doc;
			std::string v1Err;
			CHECK(MaterialIO::ParseDocument(v1Text, v1Doc, &v1Err).Success);
			CHECK(v1Err.empty());
			CHECK(v1Doc.FormatVersion == 1u);
			CHECK(v1Doc.Identity == kWmatId);

			MaterialDesc v1Parsed;
			CHECK(MaterialIO::Parse(v1Text, v1Parsed, &v1Err).Success);
			CHECK(v1Err.empty());
			CHECK(v1Parsed.Name == "LegacyV1Steel");
			CHECK(std::fabs(v1Parsed.Metallic - 0.85f) < 1e-5f);
			CHECK(std::fabs(v1Parsed.Roughness - 0.28f) < 1e-5f);
			CHECK(v1Parsed.BlendMode == MaterialBlendMode::Opaque);
			CHECK(!v1Parsed.DoubleSided);
			CHECK(v1Parsed.ShadingModel == defaults.ShadingModel);
			CHECK(v1Parsed.Subsurface == defaults.Subsurface);
			CHECK(v1Parsed.SubsurfaceColor == defaults.SubsurfaceColor);
			CHECK(v1Parsed.Anisotropy == defaults.Anisotropy);
			CHECK(v1Parsed.Sheen == defaults.Sheen);
			CHECK(v1Parsed.ClearCoat == defaults.ClearCoat);
			CHECK(v1Parsed.ClearCoatRoughness == defaults.ClearCoatRoughness);
			CHECK(v1Parsed.OcclusionStrength == defaults.OcclusionStrength);
			CHECK(v1Parsed.AlphaCutoff == defaults.AlphaCutoff);
			CHECK(v1Parsed.HeightScale == defaults.HeightScale);
			CHECK(v1Parsed.SssScatterRadius == defaults.SssScatterRadius);
			CHECK(v1Parsed.IrisRefractionDepth == defaults.IrisRefractionDepth);
			CHECK(v1Parsed.IrisLimbusDarkening == defaults.IrisLimbusDarkening);
			CHECK(v1Parsed.WrinkleNormalTexture == defaults.WrinkleNormalTexture);
			CHECK(v1Parsed.WrinkleStrength == defaults.WrinkleStrength);

			MaterialDocument v1NoId;
			CHECK(!MaterialIO::ParseDocument("FormatVersion: 1\nName: \"MissingId\"\n", v1NoId, &v1Err).Success);

			const AssetId v2Id { 0xA1B2C3D4E5F60708ull };
			const std::string v2CustomShaderText =
				"# WorldEngine material asset v2.\n"
				"FormatVersion: 2\n"
				"AssetId: " + FormatAssetId(v2Id) + "\n"
				"Shader: \"shaders/custom_pbr.slang\"\n"
				"Params:\n"
				"  uTint: [0.9, 0.8, 0.7, 1.0]\n"
				"Name: \"LegacyV2Bronze\"\n"
				"BaseColor: [0.82, 0.54, 0.31, 0.9]\n"
				"Metallic: 0.72\n"
				"Roughness: 0.36\n"
				"Emissive: [0.05, 0.02, 0.0]\n"
				"MetallicRoughnessTexture: \"textures/mr.png\"\n"
				"OcclusionTexture: \"textures/ao.png\"\n"
				"OcclusionStrength: 0.75\n"
				"BlendMode: Transparent\n"
				"DoubleSided: true\n";

			const std::string v2Text =
				"# WorldEngine material asset v2.\n"
				"FormatVersion: 2\n"
				"AssetId: " + FormatAssetId(v2Id) + "\n"
				"Name: \"LegacyV2Bronze\"\n"
				"BaseColor: [0.82, 0.54, 0.31, 0.9]\n"
				"Metallic: 0.72\n"
				"Roughness: 0.36\n"
				"Emissive: [0.05, 0.02, 0.0]\n"
				"MetallicRoughnessTexture: \"textures/mr.png\"\n"
				"OcclusionTexture: \"textures/ao.png\"\n"
				"OcclusionStrength: 0.75\n"
				"BlendMode: Transparent\n"
				"DoubleSided: true\n";

			MaterialDocument v2Doc;
			std::string v2Err;
			CHECK(MaterialIO::ParseDocument(v2CustomShaderText, v2Doc, &v2Err).Success);
			CHECK(v2Err.empty());
			CHECK(v2Doc.FormatVersion == 2u);
			CHECK(v2Doc.Identity == v2Id);
			CHECK(v2Doc.HasShader);
			CHECK(v2Doc.Values.ShaderPath == "shaders/custom_pbr.slang");
			CHECK(v2Doc.Params.size() == 1u);

			MaterialDesc v2Parsed;
			CHECK(MaterialIO::Parse(v2CustomShaderText, v2Parsed, &v2Err).Success);
			CHECK(v2Err.empty());
			CHECK(v2Parsed.Name == "LegacyV2Bronze");
			CHECK(std::fabs(v2Parsed.Metallic - 0.72f) < 1e-5f);
			CHECK(std::fabs(v2Parsed.Roughness - 0.36f) < 1e-5f);
			CHECK(std::fabs(v2Parsed.OcclusionStrength - 0.75f) < 1e-5f);
			CHECK(v2Parsed.BlendMode == MaterialBlendMode::Transparent);
			CHECK(v2Parsed.DoubleSided);
			CHECK(v2Parsed.ShadingModel == defaults.ShadingModel);
			CHECK(v2Parsed.Subsurface == defaults.Subsurface);
			CHECK(v2Parsed.SubsurfaceColor == defaults.SubsurfaceColor);
			CHECK(v2Parsed.Anisotropy == defaults.Anisotropy);
			CHECK(v2Parsed.Sheen == defaults.Sheen);
			CHECK(v2Parsed.ClearCoat == defaults.ClearCoat);
			CHECK(v2Parsed.ClearCoatRoughness == defaults.ClearCoatRoughness);
			CHECK(v2Parsed.SssScatterRadius == defaults.SssScatterRadius);
			CHECK(v2Parsed.IrisRefractionDepth == defaults.IrisRefractionDepth);
			CHECK(v2Parsed.IrisLimbusDarkening == defaults.IrisLimbusDarkening);
			CHECK(v2Parsed.WrinkleNormalTexture == defaults.WrinkleNormalTexture);
			CHECK(v2Parsed.WrinkleStrength == defaults.WrinkleStrength);

			std::error_code ec;
			const std::filesystem::path dir = std::filesystem::path(WLD_TEST_ASSETPATH) / "material_v1v2_tmp";
			std::filesystem::remove_all(dir, ec);
			std::filesystem::create_directories(dir, ec);
			{
				std::ofstream f1(dir / "legacy_v1.wmat", std::ios::binary | std::ios::trunc);
				f1 << v1Text;
				std::ofstream f2(dir / "legacy_v2.wmat", std::ios::binary | std::ios::trunc);
				f2 << v2Text;
			}
			MaterialLibrary& library = MaterialLibrary::Get();
			library.Shutdown();
			std::string loadErr;
			Ref<Material> libV1 = library.Load("material_v1v2_tmp/legacy_v1.wmat", &loadErr);
			CHECK(libV1 != nullptr);
			CHECK(loadErr.empty());
			CHECK(libV1->Identity() == kWmatId);
			CHECK(libV1->GetDesc().SssScatterRadius == defaults.SssScatterRadius);
			CHECK(libV1->GetDesc().WrinkleStrength == defaults.WrinkleStrength);

			Ref<Material> libV2 = library.Load("material_v1v2_tmp/legacy_v2.wmat", &loadErr);
			CHECK(libV2 != nullptr);
			CHECK(loadErr.empty());
			CHECK(libV2->Identity() == v2Id);
			CHECK(libV2->GetDesc().SssScatterRadius == defaults.SssScatterRadius);
			CHECK(libV2->GetDesc().IrisRefractionDepth == defaults.IrisRefractionDepth);
			CHECK(libV2->GetDesc().WrinkleNormalTexture.empty());

			CHECK(library.Save(libV2, "material_v1v2_tmp/legacy_v2.wmat", &loadErr));
			library.Shutdown();
			Ref<Material> upgradedV2 = library.Load("material_v1v2_tmp/legacy_v2.wmat", &loadErr);
			CHECK(upgradedV2 != nullptr);
			CHECK(upgradedV2->Identity() == v2Id);
			CHECK(upgradedV2->GetDesc().SssScatterRadius == defaults.SssScatterRadius);
			CHECK(upgradedV2->GetDesc().WrinkleStrength == defaults.WrinkleStrength);

			library.Shutdown();
			std::filesystem::remove_all(dir, ec);
		}

		{
			const std::string v3Text =
				"# WorldEngine material asset. Colors are in sRGB space.\n"
				"FormatVersion: 3\n"
				"AssetId: " + FormatAssetId(kWmatId) + "\n"
				"Name: \"LegacyV3Skin\"\n"
				"BaseColor: [0.9, 0.72, 0.64, 1.0]\n"
				"Metallic: 0.05\n"
				"Roughness: 0.44\n"
				"Emissive: [0.02, 0.01, 0.0]\n"
				"AlbedoTexture: \"textures/quadrants.png\"\n"
				"NormalTexture: \"textures/Icon.png\"\n"
				"OcclusionStrength: 0.88\n"
				"AlphaCutoff: 0.42\n"
				"HeightScale: 0.03\n"
				"Subsurface: 0.78\n"
				"SubsurfaceColor: [0.95, 0.4, 0.3]\n"
				"Anisotropy: 0.25\n"
				"Sheen: 0.35\n"
				"ClearCoat: 0.6\n"
				"ClearCoatRoughness: 0.12\n"
				"ShadingModel: SubsurfaceSkin\n"
				"BlendMode: Masked\n"
				"DoubleSided: true\n";

			MaterialDocument v3Doc;
			std::string v3Err;
			CHECK(MaterialIO::ParseDocument(v3Text, v3Doc, &v3Err).Success);
			CHECK(v3Err.empty());
			CHECK(v3Doc.FormatVersion == 3u);

			MaterialDesc v3Parsed;
			CHECK(MaterialIO::Parse(v3Text, v3Parsed, &v3Err).Success);
			CHECK(v3Err.empty());
			CHECK(v3Parsed.Name == "LegacyV3Skin");
			CHECK(std::fabs(v3Parsed.Metallic - 0.05f) < 1e-5f);
			CHECK(std::fabs(v3Parsed.Roughness - 0.44f) < 1e-5f);
			CHECK(std::fabs(v3Parsed.Subsurface - 0.78f) < 1e-5f);
			CHECK(v3Parsed.ShadingModel == MaterialShadingModel::SubsurfaceSkin);
			CHECK(v3Parsed.BlendMode == MaterialBlendMode::Masked);
			CHECK(v3Parsed.DoubleSided);
			const MaterialDesc& defaults = MaterialIO::DefaultMaterialDesc();
			CHECK(v3Parsed.SssScatterRadius == defaults.SssScatterRadius);
			CHECK(v3Parsed.IrisRefractionDepth == defaults.IrisRefractionDepth);
			CHECK(v3Parsed.IrisLimbusDarkening == defaults.IrisLimbusDarkening);
			CHECK(v3Parsed.WrinkleNormalTexture == defaults.WrinkleNormalTexture);
			CHECK(v3Parsed.WrinkleStrength == defaults.WrinkleStrength);

			MaterialDesc v4Full;
			v4Full.Name = "CharacterV4";
			v4Full.ShadingModel = MaterialShadingModel::Eye;
			v4Full.SssScatterRadius = 0.62f;
			v4Full.IrisRefractionDepth = 0.24f;
			v4Full.IrisLimbusDarkening = 0.78f;
			v4Full.WrinkleNormalTexture = "textures/wrinkle_nrm.png";
			v4Full.WrinkleStrength = 1.15f;
			const std::string v4Serialized = MaterialIO::Serialize(v4Full, kWmatId);
			CHECK(v4Serialized.find("FormatVersion: 4\n") != std::string::npos);
			MaterialDesc v4Reloaded;
			CHECK(MaterialIO::Parse(v4Serialized, v4Reloaded, &v3Err).Success);
			CHECK(v3Err.empty());
			CHECK(v4Reloaded == v4Full);
			CHECK(MaterialIO::EquivalentForSave(v4Reloaded, v4Full));

			MaterialDesc clamped;
			std::string clampWarn;
			CHECK(MaterialIO::Parse(
				WmatHeader() +
				"SssScatterRadius: 5.0\n"
				"IrisRefractionDepth: 2.0\n"
				"IrisLimbusDarkening: -0.5\n"
				"WrinkleStrength: 4.0\n",
				clamped, &clampWarn).Success);
			CHECK(!clampWarn.empty());
			CHECK(clamped.SssScatterRadius == 1.0f);
			CHECK(clamped.IrisRefractionDepth == 0.5f);
			CHECK(clamped.IrisLimbusDarkening == 0.0f);
			CHECK(clamped.WrinkleStrength == 2.0f);

			std::error_code ec;
			const std::filesystem::path directory = std::filesystem::path(WLD_TEST_ASSETPATH) / "material_v4_tmp";
			std::filesystem::remove_all(directory, ec);
			std::filesystem::create_directories(directory, ec);
			const auto writeFile = [&directory](const std::string& name, const std::string& content)
			{
				std::ofstream file(directory / name, std::ios::binary | std::ios::trunc);
				file << content;
				file.flush();
			};
			const auto readFile = [&directory](const std::string& name)
			{
				std::ifstream file(directory / name, std::ios::binary);
				return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
			};
			const auto rel = [](const std::string& name) { return "material_v4_tmp/" + name; };

			MaterialLibrary& library = MaterialLibrary::Get();
			library.Shutdown();
			std::string err;

			writeFile("v3_compat.wmat", v3Text);
			Ref<Material> loadedV3 = library.Load(rel("v3_compat.wmat"), &err);
			CHECK(loadedV3 != nullptr);
			CHECK(err.empty());
			CHECK(loadedV3->GetDesc() == v3Parsed);
			CHECK(library.Save(loadedV3, rel("v3_compat_upgraded.wmat"), &err));
			CHECK(readFile("v3_compat_upgraded.wmat").find("FormatVersion: 4\n") != std::string::npos);
			library.Shutdown();
			Ref<Material> reopenedUpgraded = library.Load(rel("v3_compat_upgraded.wmat"), &err);
			CHECK(reopenedUpgraded != nullptr);
			CHECK(reopenedUpgraded->GetDesc() == v3Parsed);
			library.Shutdown();

			writeFile("v4_parent.wmat",
				WmatHeader() +
				"Name: \"V4Parent\"\n"
				"ShadingModel: SubsurfaceSkin\n"
				"SssScatterRadius: 0.48\n"
				"IrisRefractionDepth: 0.18\n"
				"IrisLimbusDarkening: 0.65\n"
				"WrinkleNormalTexture: \"textures/parent_wrinkle.png\"\n"
				"WrinkleStrength: 0.55\n");

			Ref<Material> child = library.CreateInstance(rel("v4_parent.wmat"), "V4Child", &err);
			CHECK(child != nullptr);
			CHECK(err.empty());
			CHECK(!child->HasOverride(MaterialField::SssScatterRadius));
			CHECK(!child->HasOverride(MaterialField::IrisRefractionDepth));
			CHECK(!child->HasOverride(MaterialField::IrisLimbusDarkening));
			CHECK(!child->HasOverride(MaterialField::WrinkleNormalTexture));
			CHECK(!child->HasOverride(MaterialField::WrinkleStrength));
			CHECK(std::fabs(child->GetDesc().SssScatterRadius - 0.48f) < 1e-5f);
			CHECK(std::fabs(child->GetDesc().IrisRefractionDepth - 0.18f) < 1e-5f);
			CHECK(std::fabs(child->GetDesc().IrisLimbusDarkening - 0.65f) < 1e-5f);
			CHECK(child->GetDesc().WrinkleNormalTexture == "textures/parent_wrinkle.png");
			CHECK(std::fabs(child->GetDesc().WrinkleStrength - 0.55f) < 1e-5f);

			child->SetSssScatterRadius(0.85f);
			child->SetIrisRefractionDepth(0.32f);
			child->SetIrisLimbusDarkening(0.90f);
			child->SetWrinkleNormalTexture("textures/child_wrinkle.png");
			child->SetWrinkleStrength(1.40f);
			CHECK(child->HasOverride(MaterialField::SssScatterRadius));
			CHECK(child->HasOverride(MaterialField::IrisRefractionDepth));
			CHECK(child->HasOverride(MaterialField::IrisLimbusDarkening));
			CHECK(child->HasOverride(MaterialField::WrinkleNormalTexture));
			CHECK(child->HasOverride(MaterialField::WrinkleStrength));
			CHECK(library.Save(child, rel("v4_child.wmat"), &err));
			CHECK(err.empty());
			const std::string savedChild = readFile("v4_child.wmat");
			CHECK(savedChild.find("FormatVersion: 4\n") != std::string::npos);
			CHECK(savedChild.find("SssScatterRadius: 0.85\n") != std::string::npos);
			CHECK(savedChild.find("IrisRefractionDepth: 0.32\n") != std::string::npos);
			CHECK(savedChild.find("IrisLimbusDarkening: 0.9\n") != std::string::npos);
			CHECK(savedChild.find("WrinkleNormalTexture: \"textures/child_wrinkle.png\"\n") != std::string::npos);
			CHECK(savedChild.find("WrinkleStrength: 1.4\n") != std::string::npos);

			library.Shutdown();
			Ref<Material> reopened = library.Load(rel("v4_child.wmat"), &err);
			CHECK(reopened != nullptr);
			CHECK(err.empty());
			CHECK(reopened->HasOverride(MaterialField::SssScatterRadius));
			CHECK(reopened->HasOverride(MaterialField::IrisRefractionDepth));
			CHECK(reopened->HasOverride(MaterialField::IrisLimbusDarkening));
			CHECK(reopened->HasOverride(MaterialField::WrinkleNormalTexture));
			CHECK(reopened->HasOverride(MaterialField::WrinkleStrength));
			CHECK(std::fabs(reopened->GetDesc().SssScatterRadius - 0.85f) < 1e-5f);
			CHECK(std::fabs(reopened->GetDesc().IrisRefractionDepth - 0.32f) < 1e-5f);
			CHECK(std::fabs(reopened->GetDesc().IrisLimbusDarkening - 0.90f) < 1e-5f);
			CHECK(reopened->GetDesc().WrinkleNormalTexture == "textures/child_wrinkle.png");
			CHECK(std::fabs(reopened->GetDesc().WrinkleStrength - 1.40f) < 1e-5f);

			reopened->RevertField(MaterialField::SssScatterRadius);
			reopened->RevertField(MaterialField::IrisRefractionDepth);
			reopened->RevertField(MaterialField::IrisLimbusDarkening);
			reopened->RevertField(MaterialField::WrinkleNormalTexture);
			reopened->RevertField(MaterialField::WrinkleStrength);
			CHECK(!reopened->HasOverride(MaterialField::SssScatterRadius));
			CHECK(!reopened->HasOverride(MaterialField::IrisRefractionDepth));
			CHECK(!reopened->HasOverride(MaterialField::IrisLimbusDarkening));
			CHECK(!reopened->HasOverride(MaterialField::WrinkleNormalTexture));
			CHECK(!reopened->HasOverride(MaterialField::WrinkleStrength));
			CHECK(std::fabs(reopened->GetDesc().SssScatterRadius - 0.48f) < 1e-5f);
			CHECK(std::fabs(reopened->GetDesc().IrisRefractionDepth - 0.18f) < 1e-5f);
			CHECK(std::fabs(reopened->GetDesc().IrisLimbusDarkening - 0.65f) < 1e-5f);
			CHECK(reopened->GetDesc().WrinkleNormalTexture == "textures/parent_wrinkle.png");
			CHECK(std::fabs(reopened->GetDesc().WrinkleStrength - 0.55f) < 1e-5f);

			CHECK(library.Save(reopened, rel("v4_child.wmat"), &err));
			const std::string revertedChild = readFile("v4_child.wmat");
			CHECK(revertedChild.find("SssScatterRadius") == std::string::npos);
			CHECK(revertedChild.find("IrisRefractionDepth") == std::string::npos);
			CHECK(revertedChild.find("IrisLimbusDarkening") == std::string::npos);
			CHECK(revertedChild.find("WrinkleNormalTexture") == std::string::npos);
			CHECK(revertedChild.find("WrinkleStrength") == std::string::npos);

			library.Shutdown();
			Ref<Material> postRevert = library.Load(rel("v4_child.wmat"), &err);
			CHECK(postRevert != nullptr);
			CHECK(!postRevert->HasOverride(MaterialField::SssScatterRadius));
			CHECK(std::fabs(postRevert->GetDesc().SssScatterRadius - 0.48f) < 1e-5f);
			CHECK(std::fabs(postRevert->GetDesc().IrisRefractionDepth - 0.18f) < 1e-5f);
			CHECK(std::fabs(postRevert->GetDesc().IrisLimbusDarkening - 0.65f) < 1e-5f);
			CHECK(postRevert->GetDesc().WrinkleNormalTexture == "textures/parent_wrinkle.png");
			CHECK(std::fabs(postRevert->GetDesc().WrinkleStrength - 0.55f) < 1e-5f);

			library.Shutdown();
			std::filesystem::remove_all(directory, ec);
		}

		// Default templates catalog, Unlit/Additive enums, particle_additive.wmat zero-warning load, and round-trip persistence
		{
			const std::string unlitAddText =
				"# WorldEngine material asset.\n"
				"FormatVersion: 4\n"
				"AssetId: " + FormatAssetId(kWmatId) + "\n"
				"Name: \"BeamUnlitAdd\"\n"
				"BaseColor: [0.3, 0.8, 1.0, 0.85]\n"
				"Emissive: [0.45, 1.2, 1.5]\n"
				"ShadingModel: Unlit\n"
				"BlendMode: Additive\n"
				"DoubleSided: true\n";
			MaterialDesc parsedUa;
			std::string uaErr;
			CHECK(MaterialIO::Parse(unlitAddText, parsedUa, &uaErr).Success);
			CHECK(uaErr.empty());
			CHECK(parsedUa.ShadingModel == MaterialShadingModel::Unlit);
			CHECK(parsedUa.BlendMode == MaterialBlendMode::Additive);
			CHECK(parsedUa.DoubleSided);
			CHECK(IsTranslucentBlendMode(parsedUa.BlendMode));
			CHECK(!IsTranslucentBlendMode(MaterialBlendMode::Opaque));
			CHECK(!IsTranslucentBlendMode(MaterialBlendMode::Masked));
			MaterialDesc uaRoundTrip;
			CHECK(MaterialIO::Parse(MaterialIO::Serialize(parsedUa, kWmatId), uaRoundTrip, &uaErr).Success);
			CHECK(uaErr.empty());
			CHECK(uaRoundTrip == parsedUa);

			// Built-in Engine particle_additive.wmat must load with BlendMode::Additive and zero enum warnings
			{
				std::ifstream particleStream("Engine/content/materials/particles/particle_additive.wmat", std::ios::binary);
				CHECK(particleStream.is_open());
				const std::string particleText((std::istreambuf_iterator<char>(particleStream)),
					std::istreambuf_iterator<char>());
				MaterialDesc particleDesc;
				std::string particleErr;
				CHECK(MaterialIO::Parse(particleText, particleDesc, &particleErr).Success);
				CHECK(particleErr.empty());
				CHECK(particleDesc.BlendMode == MaterialBlendMode::Additive);
				CHECK(particleDesc.DoubleSided);
			}

			const auto& templates = MaterialLibrary::BuiltinTemplates();
			CHECK(templates.size() == 10u);
			CHECK(MaterialLibrary::FindTemplate("standard") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("metallic") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("unlit") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("emissive") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("transparent") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("masked") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("additive") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("clearcoat") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("cloth") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("subsurface") != nullptr);
			CHECK(MaterialLibrary::FindTemplate("does_not_exist") == nullptr);

			std::error_code ec;
			const std::filesystem::path tplDir = std::filesystem::path(WLD_TEST_ASSETPATH) / "material_tpl_tmp";
			std::filesystem::remove_all(tplDir, ec);
			std::filesystem::create_directories(tplDir, ec);

			MaterialLibrary& library = MaterialLibrary::Get();
			library.Shutdown();

			// Write a parent material for child inheritance template verification
			const std::string parentRel = "material_tpl_tmp/parent_base.wmat";
			MaterialDesc parentSeed;
			parentSeed.Name = "ParentBase";
			parentSeed.BaseColor = { 0.4f, 0.6f, 0.8f, 1.0f };
			parentSeed.AlbedoTexture = "textures/quadrants.png";
			CHECK(MaterialIO::WriteFileText(
				(std::filesystem::path(WLD_TEST_ASSETPATH) / parentRel).generic_string(),
				MaterialIO::Serialize(parentSeed, GenerateAssetId()), nullptr));

			for (const MaterialTemplateDesc& entry : templates)
			{
				CHECK(entry.Id && *entry.Id);
				CHECK(entry.LabelKey && *entry.LabelKey);
				CHECK(entry.LabelEn && *entry.LabelEn);
				CHECK(entry.DocKey && *entry.DocKey);
				CHECK(entry.DocEn && *entry.DocEn);

				MaterialDesc desc;
				CHECK(MaterialLibrary::ApplyTemplate(desc, entry.Id, std::string("tpl_") + entry.Id, false));
				const std::string rel = std::string("material_tpl_tmp/") + entry.Id + ".wmat";
				const std::filesystem::path abs = std::filesystem::path(WLD_TEST_ASSETPATH) / rel;
				std::string writeErr;
				CHECK(MaterialIO::WriteFileText(abs.generic_string(),
					MaterialIO::Serialize(desc, GenerateAssetId()), &writeErr));
				CHECK(writeErr.empty());

				library.Shutdown();
				std::string loadErr;
				Ref<Material> reloaded = library.Load(rel, &loadErr);
				CHECK(reloaded != nullptr);
				CHECK(loadErr.empty());
				CHECK(MaterialIO::EquivalentForSave(reloaded->GetDesc(), desc));

				const std::string id(entry.Id);
				if (id == "standard")
				{
					CHECK(reloaded->GetDesc().ShadingModel == MaterialShadingModel::DefaultLit);
					CHECK(reloaded->GetDesc().BlendMode == MaterialBlendMode::Opaque);
					CHECK(!reloaded->GetDesc().DoubleSided);
				}
				else if (id == "metallic")
				{
					CHECK(reloaded->GetDesc().Metallic >= 0.99f);
					CHECK(reloaded->GetDesc().Roughness <= 0.30f);
				}
				else if (id == "unlit")
				{
					CHECK(reloaded->GetDesc().ShadingModel == MaterialShadingModel::Unlit);
					CHECK(reloaded->GetDesc().BlendMode == MaterialBlendMode::Opaque);
					CHECK(reloaded->GetDesc().Emissive == glm::vec3(0.0f));
				}
				else if (id == "emissive")
				{
					CHECK(reloaded->GetDesc().ShadingModel == MaterialShadingModel::DefaultLit);
					CHECK(reloaded->GetDesc().Emissive.x > 1.0f);
				}
				else if (id == "transparent")
				{
					CHECK(reloaded->GetDesc().BlendMode == MaterialBlendMode::Transparent);
					CHECK(reloaded->GetDesc().BaseColor.a < 0.50f);
					CHECK(reloaded->GetDesc().Roughness < 0.15f);
				}
				else if (id == "masked")
				{
					CHECK(reloaded->GetDesc().BlendMode == MaterialBlendMode::Masked);
					CHECK(reloaded->GetDesc().DoubleSided);
					CHECK(reloaded->GetDesc().AlphaCutoff > 0.2f && reloaded->GetDesc().AlphaCutoff < 0.8f);
				}
				else if (id == "additive")
				{
					CHECK(reloaded->GetDesc().BlendMode == MaterialBlendMode::Additive);
					CHECK(reloaded->GetDesc().ShadingModel == MaterialShadingModel::Unlit);
					CHECK(reloaded->GetDesc().DoubleSided);
				}
				else if (id == "clearcoat")
				{
					CHECK(reloaded->GetDesc().ClearCoat >= 0.99f);
					CHECK(reloaded->GetDesc().ClearCoatRoughness <= 0.10f);
				}
				else if (id == "cloth")
				{
					CHECK(reloaded->GetDesc().Sheen >= 0.70f);
					CHECK(reloaded->GetDesc().DoubleSided);
				}
				else if (id == "subsurface")
				{
					CHECK(reloaded->GetDesc().ShadingModel == MaterialShadingModel::SubsurfaceSkin);
					CHECK(reloaded->GetDesc().Subsurface >= 0.70f);
				}

				// Child inheritance + preserveSeedAppearance round-trip
				std::string instErr;
				Ref<Material> child = library.CreateInstance(parentRel, std::string("child_") + entry.Id, &instErr);
				CHECK(child != nullptr);
				if (id != "standard")
					CHECK(MaterialLibrary::ApplyTemplate(*child, entry.Id, true));
				CHECK(child->GetDesc().AlbedoTexture == "textures/quadrants.png");
				CHECK(std::fabs(child->GetDesc().BaseColor.r - 0.4f) < 1e-5f);
				const std::string childRel = std::string("material_tpl_tmp/child_") + entry.Id + ".wmat";
				CHECK(library.Save(child, childRel, &instErr));
				const MaterialDesc expectedChild = child->GetDesc();
				library.Shutdown();
				Ref<Material> childReloaded = library.Load(childRel, &loadErr);
				CHECK(childReloaded != nullptr);
				CHECK(loadErr.empty());
				CHECK(MaterialIO::EquivalentForSave(childReloaded->GetDesc(), expectedChild));
			}

			// Switching Transparent (alpha=0.35) -> Masked must restore alpha=1.0 so mesh is not fully discarded
			Ref<Material> switchMat = library.CreateDefault("SwitchAlphaTest");
			switchMat->SetAlbedoTexture("textures/quadrants.png");
			CHECK(MaterialLibrary::ApplyTemplate(*switchMat, "transparent", true));
			CHECK(switchMat->GetDesc().BaseColor.a < 0.50f);
			CHECK(MaterialLibrary::ApplyTemplate(*switchMat, "masked", true));
			CHECK(switchMat->GetDesc().BlendMode == MaterialBlendMode::Masked);
			CHECK(switchMat->GetDesc().BaseColor.a >= 0.99f);
			CHECK(switchMat->GetDesc().AlbedoTexture == "textures/quadrants.png");

			library.Shutdown();
			std::filesystem::remove_all(tplDir, ec);
		}

		{
			// Real template material and shader, copied before any write. Exercise
			// the same cold reader and exclusive commit path used by the editor.
			namespace fs = std::filesystem;
			auto& library = MaterialLibrary::Get();
			library.Shutdown();
			const auto fixture = fs::current_path() / "templates/project-example/assets";
			const auto directory = "material_document_" + FormatAssetId(GenerateAssetId());
			const auto output = fs::path(WLD_TEST_ASSETPATH) / directory;
			const std::string folder = directory + "/";
			CHECK(fs::create_directories(output));
			const auto sourcePath = folder + "quadrants.wmat";
			const auto shaderPath = folder + "material_shader.slang";
			const auto secondShader = folder + "ShowcaseMaterial.slang";
			CHECK(fs::copy_file(fixture / "materials/quadrants.wmat", output / "quadrants.wmat"));
			CHECK(fs::copy_file(fixture / "shaders/material_shader.slang", output / "material_shader.slang"));
			CHECK(fs::copy_file(fixture / "shaders/examples/ShowcaseMaterial.slang", output / "ShowcaseMaterial.slang"));
			std::string error;
			auto root = library.Load(sourcePath, &error);
			CHECK(root && root->FormatVersion() == 3u && root->SourceText());
			const auto original = *root->SourceText();
			const auto texture = root->GetDesc().AlbedoTexture;
			CHECK(texture == "textures/quadrants.wtex");
			{
				const auto movedPath = folder + "renamed.wmat";
				fs::rename(output / "quadrants.wmat", output / "renamed.wmat");
				auto beforeMove = root->CloneForEditing();
				beforeMove->SetRoughness(0.374f);
				auto moved = MaterialLibrary::CloneAfterMove(*beforeMove, movedPath);
				CHECK(moved && moved != beforeMove && moved->GetPath() == movedPath);
				CHECK(moved->Identity() == root->Identity() && moved->SourceText() == root->SourceText());
				CHECK(moved->GetDesc().Roughness == beforeMove->GetDesc().Roughness);
				CHECK(root->GetPath() == sourcePath && beforeMove->GetPath() == sourcePath);
				CHECK(!MaterialLibrary::CloneAfterMove(*beforeMove, "../other.wmat"));
				CHECK(!MaterialLibrary::CloneAfterMove(*beforeMove, "engine/example.wmat"));
				CHECK(!MaterialLibrary::CloneAfterMove(*beforeMove, shaderPath));
				CHECK(!library.SaveChecked(moved, sourcePath, &original, &error));
				CHECK(!fs::exists(output / "quadrants.wmat"));
				CHECK(library.SaveChecked(moved, movedPath, &original, &error));
				const auto reopened = library.LoadIndependent(movedPath, &error);
				CHECK(reopened && reopened->Identity() == moved->Identity());
				CHECK(std::abs(reopened->GetDesc().Roughness - 0.374f) < 0.00001f);
				CHECK(fs::copy_file(fixture / "materials/quadrants.wmat", output / "quadrants.wmat"));
			}
			auto rootDraft = root->CloneForEditing();
			rootDraft->SetShaderPath(shaderPath);
			rootDraft->SetParamOverride("roughness", "1");
			rootDraft->SetParamOverride("albedo", texture);
			CHECK(library.SaveChecked(rootDraft, sourcePath, &original, &error));
			CHECK(root->FormatVersion() == kMaterialFormatVersion && root->Identity() == rootDraft->Identity());
			CHECK(!error.empty() && root->SourceText() && *root->SourceText() != original);
			const auto baseBytes = *root->SourceText();
			CHECK(!library.SaveChecked(rootDraft, sourcePath, &original, &error));
			CHECK(*library.LoadIndependent(sourcePath)->SourceText() == baseBytes);
			const std::string variantPath = folder + "child.wmat";
			auto child = library.CreateVariant(*rootDraft, root, "Child", &error);
			CHECK(child && child->Overrides().Count() == 1 && child->HasOverride(MaterialField::Name));
			CHECK(!child->HasShaderOverride() && child->ParamOverrides().empty());
			CHECK(library.SaveChecked(child, variantPath, nullptr, &error));
			auto liveChild = library.Load(variantPath);
			CHECK(liveChild && liveChild != child && liveChild->ResolvedParent() == root);
			CHECK(child->Identity() != root->Identity() && liveChild->Identity() == child->Identity());
			const std::string grandPath = folder + "grandchild.wmat";
			auto grand = library.CreateVariant(*liveChild, liveChild, "Grandchild", &error);
			CHECK(grand && library.SaveChecked(grand, grandPath, nullptr, &error));
			auto liveGrand = library.Load(grandPath);
			CHECK(liveGrand && liveGrand->FieldOwner(MaterialField::Roughness) == root.get());
			CHECK(liveGrand->ParamOwner("roughness") == root.get());
			CHECK(liveGrand->ParamSource("roughness") == MaterialParamSource::Parent);
			const auto grandBytes = *liveGrand->SourceText();
			auto coldGrand = library.LoadIndependent(grandPath, &error);
			CHECK(coldGrand && coldGrand != liveGrand && coldGrand->ResolvedParent() != liveChild);
			CHECK(coldGrand->ResolvedParent()->ResolvedParent() != root);
			CHECK(coldGrand->ResolvedParamValue("albedo") == texture);

			auto edit = liveChild->CloneForEditing();
			edit->SetAlbedoTexture("");
			edit->SetParamOverride("albedo", "");
			edit->OverrideField(MaterialField::Roughness); // intentional same-value pin
			const auto pinnedValue = edit->GetDesc().Roughness;
			const auto beforeEdit = *liveChild->SourceText();
			CHECK(library.SaveChecked(edit, variantPath, &beforeEdit, &error));
			auto pinned = library.LoadIndependent(variantPath);
			CHECK(pinned && pinned->HasOverride(MaterialField::Roughness));
			CHECK(pinned->HasOverride(MaterialField::AlbedoTexture) && pinned->GetDesc().AlbedoTexture.empty());
			CHECK(pinned->HasParamOverride("albedo") && pinned->ResolvedParamValue("albedo").empty());
			CHECK(liveGrand->GetDesc().AlbedoTexture.empty() && liveGrand->ResolvedParamValue("albedo").empty());
			auto changed = root->CloneForEditing();
			changed->SetRoughness(root->GetDesc().Roughness * 0.5f);
			changed->SetMetallic(0.5f);
			const auto trial = liveChild->CloneForEditing();
			CHECK(trial->Rebase(changed));
			CHECK(trial->GetDesc().Metallic == changed->GetDesc().Metallic);
			CHECK(liveChild->GetDesc().Metallic != changed->GetDesc().Metallic && !liveChild->IsDirty());
			CHECK(*library.LoadIndependent(sourcePath)->SourceText() == baseBytes);
			CHECK(library.SaveChecked(changed, sourcePath, &baseBytes, &error));
			CHECK(liveGrand->GetDesc().Metallic == changed->GetDesc().Metallic);
			CHECK(liveGrand->GetDesc().Roughness == pinnedValue && liveChild->GetDesc().Roughness == pinnedValue);
			CHECK(*library.LoadIndependent(grandPath)->SourceText() == grandBytes);
			CHECK(!library.SaveChecked(coldGrand, grandPath, &grandBytes, &error)); // stale ancestor
			CHECK(*library.LoadIndependent(grandPath)->SourceText() == grandBytes);

			const auto copyPath = folder + "independent.wmat";
			auto copy = library.CreateCopy(*liveGrand, "Independent");
			CHECK(copy && library.SaveChecked(copy, copyPath, nullptr, &error));
			auto reloaded = library.LoadIndependent(copyPath, &error);
			CHECK(reloaded && reloaded->Identity() == copy->Identity() && reloaded->Identity() != liveGrand->Identity());
			CHECK(reloaded->ParentPath().empty() && !reloaded->ResolvedParent());
			CHECK(reloaded->GetDesc() == copy->GetDesc() && reloaded->ShaderPath() == shaderPath);
			CHECK(reloaded->ResolvedParamValue("roughness") == liveGrand->ResolvedParamValue("roughness"));
			CHECK(reloaded->HasParamOverride("albedo") && reloaded->ResolvedParamValue("albedo").empty());
			CHECK(reloaded->ToDocument().ParamBindings == copy->ToDocument().ParamBindings);
			CHECK(!library.SaveChecked(library.CreateCopy(*copy, "Collision"), copyPath, nullptr, &error));
			CHECK(!library.SaveChecked(library.CreateCopy(*copy, "Alias"), folder + "../" + sourcePath, nullptr, &error));
			CHECK(*library.LoadIndependent(copyPath)->SourceText() == *reloaded->SourceText());

			const auto originalShader = reloaded->ShaderPath();
			reloaded->SetShaderPath(secondShader); // both declare Float roughness
			CHECK(!reloaded->ParamOwner("roughness") && reloaded->HasParamOverride("roughness"));
			CHECK(reloaded->ResolvedParamValue("roughness") == reloaded->ParamDefaultValue("roughness"));
			reloaded->SetShaderPath(originalShader);
			CHECK(reloaded->ParamOwner("roughness") == reloaded.get());
			auto wrongType = reloaded->ToDocument();
			wrongType.ParamBindings.at("roughness").Type = ParamType::Int; // value 1 parses as either type
			CHECK(reloaded->RestoreDocument(wrongType, &error));
			CHECK(!reloaded->ParamOwner("roughness") && reloaded->FindParamOverride("roughness"));
			CHECK(library.SaveChecked(reloaded, copyPath, copy->SourceText(), &error));
			const auto typed = library.LoadIndependent(copyPath);
			CHECK(typed && !typed->ParamOwner("roughness") && typed->FindParamOverride("roughness"));
			CHECK(typed->ToDocument().ParamBindings.at("roughness").Type == ParamType::Int);
			CHECK(typed->ResolvedParamValue("roughness") == typed->ParamDefaultValue("roughness"));
			MaterialDocument patch;
			CHECK(MaterialIO::ParsePatch("Roughness: 0.25\nAlbedoTexture: \"\"\n", patch, &error).Success);
			CHECK(!patch.Identity.IsValid() && patch.Overridden.Count() == 2 && patch.Values.AlbedoTexture.empty());
			CHECK(!MaterialIO::ParsePatch(baseBytes, patch, &error).Success);
			CHECK(!MaterialIO::ParsePatch("Parent: " + sourcePath, patch, &error).Success);
			CHECK(!MaterialIO::ParsePatch("Shader: " + shaderPath, patch, &error).Success);
			// The showcase mixes comma-separated values and decimal spellings.
			// Saving one scalar must not reject equivalent YAML vector values.
			std::string showcase;
			CHECK(MaterialIO::ReadFileText((fixture / "materials/examples/ShowcaseMaterial.wmat").generic_u8string(), showcase));
			const std::string reference = "shaders/examples/ShowcaseMaterial.slang";
			const auto offset = showcase.find(reference);
			CHECK(offset != std::string::npos);
			showcase.replace(offset, reference.size(), secondShader);
			const auto showcasePath = folder + "ShowcaseMaterial.wmat";
			CHECK(MaterialIO::WriteFileText(showcasePath, showcase, &error));
			auto editable = library.LoadIndependent(showcasePath, &error);
			CHECK(editable && editable->ParamOwner("emissiveTint"));
			editable->SetParamOverride("patternAmount", "0.168");
			CHECK(library.SaveChecked(editable, showcasePath, &showcase, &error));
			const auto checked = library.LoadIndependent(showcasePath, &error);
			CHECK(checked && checked->Identity() == editable->Identity());
			CHECK(checked->ResolvedParamValue("patternAmount") == "0.168");
			const std::vector<MaterialParamOverride> before {{"orphan", "kept"}, {"patternAmount", "0.168"}};
			const std::vector<MaterialParamOverride> after {{"orphan", "kept"}, {"patternAmount", "0.5"}};
			CHECK(!ParamOverridesEquivalent(before, after, checked->Params()));
			library.Shutdown();
			std::error_code ec;
			fs::remove_all(output, ec);
			CHECK(!ec);
		}

		std::printf("MaterialTests: all checks passed\n");
		return 0;
	}
	catch (const std::exception& exception)
	{
		std::fprintf(stderr, "MaterialTests failed: %s\n", exception.what());
		return 1;
	}
}
