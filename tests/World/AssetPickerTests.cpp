#include "World/Asset/AssetThumbnailCache.h"
#include "World/Core/Log.h"
#include "World/WUI/WuiContext.h"

#include <cassert>
#include <iostream>

using namespace World;

static void TestCategoryDetection()
{
	assert(AssetThumbnailCache::DetectCategory("assets/textures/hero.png") == AssetCategory::Texture);
	assert(AssetThumbnailCache::DetectCategory("assets/textures/sky.hdr") == AssetCategory::Texture);
	assert(AssetThumbnailCache::DetectCategory("assets/materials/brick.wmat") == AssetCategory::Material);
	assert(AssetThumbnailCache::DetectCategory("assets/models/character.glb") == AssetCategory::Mesh);
	assert(AssetThumbnailCache::DetectCategory("assets/models/tree.obj") == AssetCategory::Mesh);
	assert(AssetThumbnailCache::DetectCategory("assets/prefabs/coin.prefab") == AssetCategory::Prefab);
	assert(AssetThumbnailCache::DetectCategory("assets/scripts/player.luau") == AssetCategory::Script);
	assert(AssetThumbnailCache::DetectCategory("assets/audio/explosion.wav") == AssetCategory::Audio);
	assert(AssetThumbnailCache::DetectCategory("assets/scenes/level01.wscene") == AssetCategory::Level);
	assert(AssetThumbnailCache::DetectCategory("assets/misc/readme.txt") == AssetCategory::Unknown);
	assert(AssetThumbnailCache::DetectCategory("assets/vfx/flame_tornado.wvfx") == AssetCategory::VFX);
	assert(AssetThumbnailCache::DetectCategory("assets/vfx/sparks.wparticle") == AssetCategory::VFX);
	assert(AssetThumbnailCache::DetectCategory("assets/sequences/cinematic.wseq") == AssetCategory::Sequence);
	assert(AssetThumbnailCache::DetectCategory("engine/animation/mannequin_locomotion.wmm") == AssetCategory::MotionMatching);
	assert(AssetThumbnailCache::DetectCategory("engine/materials/foliage/bush_leaves.wmat") == AssetCategory::Material);
	assert(AssetThumbnailCache::DetectCategory("engine/models/characters/mannequin.wmodel") == AssetCategory::Mesh);
	assert(AssetThumbnailCache::DetectCategory("engine/vfx/campfire.wvfx") == AssetCategory::VFX);
	assert(AssetThumbnailCache::DetectCategory("engine/textures/foliage/bush_leaves.wtex") == AssetCategory::Texture);

	std::cout << "[PASS] TestCategoryDetection\n";
}

static void TestLodAssetDetection()
{
	assert(AssetThumbnailCache::IsLodAssetPath("engine/models/characters/mannequin_LOD1.wmodel"));
	assert(AssetThumbnailCache::IsLodAssetPath("engine/models/characters/mannequin_LOD5.wmodel"));
	assert(AssetThumbnailCache::IsLodAssetPath("engine/models/foliage/bush_cluster_LOD2.wmodel"));
	assert(AssetThumbnailCache::IsLodAssetPath("assets/models/rock_lod0.gltf"));
	assert(AssetThumbnailCache::IsLodAssetPath("assets/models/tree-LOD3.obj"));
	assert(AssetThumbnailCache::IsLodAssetPath("assets/models/mesh.lod1.wmodel"));
	assert(AssetThumbnailCache::IsLodAssetPath("assets/models/LOD2.wmodel"));
	assert(AssetThumbnailCache::IsLodAssetPath("assets/models/custom.lod"));

	assert(!AssetThumbnailCache::IsLodAssetPath("engine/models/characters/mannequin.wmodel"));
	assert(!AssetThumbnailCache::IsLodAssetPath("scenes/MeshLODShowcase.wlevel"));
	assert(!AssetThumbnailCache::IsLodAssetPath("scripts/systems/MeshLODShowcaseSystem.luau"));
	assert(!AssetThumbnailCache::IsLodAssetPath("textures/Cloud1.wtex"));
	assert(!AssetThumbnailCache::IsLodAssetPath("models/flood1.wmodel"));
	assert(!AssetThumbnailCache::IsLodAssetPath(""));
	std::cout << "[PASS] TestLodAssetDetection\n";
}

static void TestThumbnailRegistrationAndCaching()
{
	auto& cache = AssetThumbnailCache::Get();
	cache.Clear();
	assert(cache.Count() == 0);

	const std::string texPath = "assets/textures/ground.png";
	assert(!cache.HasThumbnail(texPath));

	// GetOrCreateThumbnail should instantiate an entry with detected category
	ThumbnailInfo& created = cache.GetOrCreateThumbnail(texPath);
	assert(created.Path == texPath);
	assert(created.Category == AssetCategory::Texture);
	assert(created.Width == 64);
	assert(created.Height == 64);
	assert(!created.IsReady);
	assert(cache.Count() == 1);
	assert(cache.HasThumbnail(texPath));

	// Modify entry in cache
	created.TextureId = 1001;
	created.IsReady = true;

	const ThumbnailInfo* fetched = cache.GetThumbnail(texPath);
	assert(fetched != nullptr);
	assert(fetched->TextureId == 1001);
	assert(fetched->IsReady);

	// Register another thumbnail manually
	ThumbnailInfo matThumb;
	matThumb.Path = "assets/materials/gold.wmat";
	matThumb.TextureId = 2002;
	matThumb.IsReady = true;
	cache.RegisterThumbnail(matThumb.Path, matThumb);

	assert(cache.Count() == 2);
	const ThumbnailInfo* fetchedMat = cache.GetThumbnail(matThumb.Path);
	assert(fetchedMat != nullptr);
	assert(fetchedMat->Category == AssetCategory::Material);
	assert(fetchedMat->TextureId == 2002);

	cache.Clear();
	assert(cache.Count() == 0);
	assert(!cache.HasThumbnail(texPath));

	std::cout << "[PASS] TestThumbnailRegistrationAndCaching\n";
}

static void TestNegativeProbeAndNonRaster2DCache()
{
	auto& cache = AssetThumbnailCache::Get();
	cache.Clear();

	assert(AssetThumbnailCache::DetectCategory("assets/sprites/hero.watlas") == AssetCategory::Texture);
	assert(AssetThumbnailCache::DetectCategory("assets/maps/world.wtilemap") == AssetCategory::Texture);
	assert(AssetThumbnailCache::DetectCategory("assets/anim/walk.wanim") == AssetCategory::Texture);
	assert(AssetThumbnailCache::DetectCategory("assets/tiles/ground.wruletile") == AssetCategory::Texture);

	int hookCalls = 0;
	bool simulateFailure = false;
	Wui::SetTextureThumbnailResolveHook(&hookCalls, [&](std::string_view, bool* outFailed) -> uint64_t
	{
		++hookCalls;
		if (outFailed) *outFailed = simulateFailure;
		return 0;
	});

	// Non-raster 2D assets should not trigger raster thumbnail decode and should cache negative sidecar miss
	assert(cache.GetOrCreateTextureId("assets/sprites/__missing_atlas__.watlas") == 0);
	assert(hookCalls == 0);
	assert(cache.GetThumbnail("assets/sprites/__missing_atlas__.watlas")->Probed);
	assert(cache.GetOrCreateTextureId("assets/sprites/__missing_atlas__.watlas") == 0);
	assert(hookCalls == 0);

	// Missing material sidecar caches negative probe
	assert(cache.GetOrCreateTextureId("assets/materials/__missing__.wmat") == 0);
	assert(cache.GetThumbnail("assets/materials/__missing__.wmat")->Probed);

	// Pending raster texture does not mark Probed until failure or texture arrival
	simulateFailure = false;
	assert(cache.GetOrCreateTextureId("assets/textures/__pending__.png") == 0);
	assert(hookCalls == 1);
	assert(!cache.GetThumbnail("assets/textures/__pending__.png")->Probed);
	assert(cache.GetOrCreateTextureId("assets/textures/__pending__.png") == 0);
	assert(hookCalls == 2);

	simulateFailure = true;
	assert(cache.GetOrCreateTextureId("assets/textures/__pending__.png") == 0);
	assert(hookCalls == 3);
	assert(cache.GetThumbnail("assets/textures/__pending__.png")->Probed);
	assert(cache.GetOrCreateTextureId("assets/textures/__pending__.png") == 0);
	assert(hookCalls == 3);

	Wui::ClearTextureThumbnailResolveHook(&hookCalls);
	cache.Clear();
	std::cout << "[PASS] TestNegativeProbeAndNonRaster2DCache\n";
}

int main()
{
	Log::Init();
	std::cout << "Running WorldAssetPickerTests...\n";

	TestCategoryDetection();
	TestLodAssetDetection();
	TestThumbnailRegistrationAndCaching();
	TestNegativeProbeAndNonRaster2DCache();

	std::cout << "All WorldAssetPickerTests passed successfully.\n";
	return 0;
}
