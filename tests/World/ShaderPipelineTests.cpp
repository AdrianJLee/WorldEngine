#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/Core.h"
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Legacy/Gfx/RendererAPI.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/ShaderUtils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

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
			path = std::filesystem::temp_directory_path(ec) / ("we-shader-" + std::to_string(unique));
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

	void WriteText(const std::filesystem::path& path, const std::string& text)
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		if (!stream)
			throw std::runtime_error("failed to write " + path.string());
		stream << text;
	}

	bool HasSlangc()
	{
		return !World::ShaderCompiler::SlangcPath().empty();
	}

	//
	std::vector<uint8_t> ReadFileBytes(const std::filesystem::path& path)
	{
		std::ifstream stream(path, std::ios::binary | std::ios::ate);
		if (!stream)
			return {};
		const std::streamsize size = stream.tellg();
		if (size <= 0)
			return {};
		stream.seekg(0);
		std::vector<uint8_t> bytes(static_cast<size_t>(size));
		stream.read(reinterpret_cast<char*>(bytes.data()), size);
		return bytes;
	}

	bool SpirvLooksValid(const std::vector<uint8_t>& bytes, uint32_t* version)
	{
		if (bytes.size() < 20 || (bytes.size() % 4) != 0)
			return false;
		uint32_t magic = 0;
		std::memcpy(&magic, bytes.data(), sizeof(magic));
		if (magic != 0x07230203u)
			return false;
		if (version)
			std::memcpy(version, bytes.data() + 4, sizeof(*version));
		return true;
	}

	bool SpirvHasSeparateSamplerType(const std::vector<uint8_t>& bytes)
	{
		if (!SpirvLooksValid(bytes, nullptr))
			return false;
		const size_t words = bytes.size() / 4;
		for (size_t offset = 5; offset < words;)
		{
			uint32_t word = 0;
			std::memcpy(&word, bytes.data() + offset * 4, sizeof(word));
			const uint32_t wordCount = word >> 16;
			if (wordCount == 0)
				break;
			if ((word & 0xFFFFu) == 26u)   // OpTypeSampler
				return true;
			offset += wordCount;
		}
		return false;
	}

	// Use the same imported submeshes and material references as the model
	// and cook suites. Extraction is CPU-only; no RHI initialization is needed.
	void CheckSlotExtraction()
	{
		using namespace World;
		const auto previousRoot = Paths::AssetRoot();
		Paths::SetAssetRootOverride(WLD_TEST_ASSETPATH);
		const std::string modelPath = "models/tests/D5Fixture.wmodel";
		const auto model = Mesh::LoadWModel(modelPath);
		CHECK(model && model->GetSubmeshes().size() == 2);
		const auto& slots = model->GetMaterialSlots();
		CHECK(slots.size() == 2 && !slots[0].empty() && !slots[1].empty());
		const auto tex = MaterialLibrary::Get().Load(slots[0]);
		const auto solid = MaterialLibrary::Get().Load(slots[1]);
		CHECK(tex && solid && tex != solid);
		CHECK(!tex->GetDesc().AlbedoTexture.empty());
		auto& textures = TextureLibrary::Get();
		const auto before = textures.InvalidationVersion();
		textures.Invalidate(tex->GetDesc().AlbedoTexture);
		CHECK(textures.InvalidatedSince(tex->GetDesc().AlbedoTexture, before));
		CHECK(!textures.InvalidatedSince(solid->GetDesc().AlbedoTexture, before));
		CHECK(!textures.InvalidatedSince(tex->GetDesc().AlbedoTexture, textures.InvalidationVersion()));

		WorldContext context;
		Scene scene(context);
		SceneRenderer renderer, otherView;
		std::array<Entity, 4> copies;
		for (auto& entity : copies)
		{
			entity = Entity::CreateEntity(&scene, "Shared fixture");
			entity.AddOrReplaceComponent<TransformComponent>();
			entity.AddOrReplaceComponent<MeshRendererComponent>().Mesh = AssetRef::FromPath(modelPath);
		}
		const auto extract = [&]()
		{
			scene.RenderExtract().Clear();
			renderer.ExtractScene(scene, 0.0f);
		};
		const auto findDraw = [&](Entity entity, int32_t slot) -> const FrameMeshDraw&
		{
			const auto& draws = scene.RenderExtract().Draws;
			const auto match = std::find_if(draws.begin(), draws.end(), [&](const auto& draw)
			{
				return draw.Entity == static_cast<entt::entity>(entity) && draw.SourceMaterialSlot == slot;
			});
			CHECK(match != draws.end());
			return *match;
		};
		extract();
		CHECK(scene.RenderExtract().Draws.size() == 8);
		for (auto entity : copies)
		{
			CHECK(findDraw(entity, 0).MaterialAsset == tex);
			CHECK(findDraw(entity, 1).MaterialAsset == solid);
		}

		MaterialSlotOverride local;
		local.ModelPath = modelPath;
		BindMaterialSlot(local, 0, slots);
		local.Patch.Overridden.Set(MaterialField::BlendMode);
		local.Patch.Values.BlendMode = MaterialBlendMode::Masked;
		local.Patch.Overridden.Set(MaterialField::Roughness);
		local.Patch.Values.Roughness = solid->GetDesc().Roughness;
		CHECK(SetMaterialSlots(copies.front(), { local }));
		extract();
		const FrameMeshDraw& target = findDraw(copies.front(), 0);
		CHECK(target.MaterialAsset && target.MaterialAsset != tex);
		CHECK(target.AlphaMasked && !target.Transparent && target.SourceMeshIndex == 0 && !target.SourceSkinned);
		CHECK(target.MaterialAsset->GetDesc().Roughness == solid->GetDesc().Roughness);
		CHECK(target.MaterialAsset->GetDesc().AlbedoTexture == tex->GetDesc().AlbedoTexture);
		CHECK(findDraw(copies.front(), 1).MaterialAsset == solid);
		for (size_t i = 1; i < copies.size(); ++i)
		{
			const auto& shared = findDraw(copies[i], 0);
			CHECK(shared.MaterialAsset == tex && !shared.Transparent && !shared.AlphaMasked);
			CHECK(findDraw(copies[i], 1).MaterialAsset == solid);
			CHECK(shared.Entity != target.Entity);
		}
		const auto draft = CreateRef<Material>(*solid);
		draft->SetBlendMode(MaterialBlendMode::Transparent);
		{
			SlotPreviewScope scope(&renderer, copies.front(), false, 0, 0, draft);
			auto viewDraws = scene.RenderExtract().Draws;
			size_t changed = 0;
			for (auto& draw : viewDraws)
			{
				draw.ApplySlotPreview(&renderer, &scene);
				if (draw.MaterialAsset != draft) continue;
				CHECK(draw.Entity == target.Entity && draw.SourceMaterialSlot == 0);
				CHECK(draw.Transparent && !draw.AlphaMasked);
				++changed;
			}
			CHECK(changed == 1 && target.AlphaMasked && !target.Transparent);
			auto untouched = target;
			untouched.ApplySlotPreview(&otherView, &scene);
			CHECK(untouched.MaterialAsset == target.MaterialAsset);
			CHECK(!GetSlotPreview(&renderer, &scene, target.Entity, true, 0, 0));
			CHECK(!GetSlotPreview(&renderer, &scene, target.Entity, false, 1, 0));
		}
		CHECK(!IsSlotPreviewView(&renderer, &scene));
		const auto resolved = target.MaterialAsset;
		extract();
		CHECK(findDraw(copies.front(), 0).MaterialAsset == resolved);
		CHECK(SetMaterialSlots(copies.front(), {}));
		extract();
		CHECK(findDraw(copies.front(), 0).MaterialAsset == tex);

		// The real skin fixture has no material references. Its renderer
		// assignment remains the base of a no-slot local override.
		const std::string skinPath = "models/tests/D5SkinFixture.wmodel";
		const auto skin = Mesh::LoadWModel(skinPath);
		CHECK(skin && skin->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned);
		auto character = Entity::CreateEntity(&scene, "Skin fixture");
		character.AddOrReplaceComponent<TransformComponent>();
		auto& skinned = character.AddOrReplaceComponent<SkinnedMeshRendererComponent>();
		skinned.Mesh = AssetRef::FromPath(skinPath);
		skinned.Material = AssetRef::FromPath(slots[1]);
		local.Skinned = true;
		local.ModelPath = skinPath;
		const int32_t skinSlot = !skin->GetSubmeshes().empty() && !skin->GetMaterialSlots().empty()
			? skin->GetSubmeshes().front().MaterialSlot : -1;
		BindMaterialSlot(local, skinSlot, skin->GetMaterialSlots());
		local.Patch.Values.BlendMode = MaterialBlendMode::Additive;
		CHECK(SetMaterialSlots(character, { local }));
		extract();
		const auto& skinnedDraw = findDraw(character, skinSlot);
		CHECK(skinnedDraw.Skinned && skinnedDraw.SourceSkinned && skinnedDraw.Transparent && !skinnedDraw.AlphaMasked);
		CHECK(skinnedDraw.MaterialAsset && skinnedDraw.MaterialAsset->GetDesc().BaseColor == solid->GetDesc().BaseColor);
		CHECK(skinnedDraw.MaterialAsset->GetDesc().BlendMode == MaterialBlendMode::Additive);
		Paths::SetAssetRootOverride(previousRoot);
	}

	// Check the actual packaged SPIR-V consumed by the driver. Follow each
	// resource's variable -> pointer -> block -> array, so swapping two
	// bindings cannot pass by preserving the same unordered list of strides.
	enum class RendererStage
	{
		Deform, Velocity, VelocitySkinned, Surface,
		MaskedPixel, ShadowPixel, ShadowStatic, ShadowSkinned, CustomPixel, CustomStatic, CustomSkinned,
		CustomShadow, TexturedShadow
	};

	void CheckRendererModule(const std::vector<uint8_t>& bytes, bool gl, RendererStage stage)
	{
		uint32_t version = 0;
		CHECK(SpirvLooksValid(bytes, &version));
		if (gl) CHECK(version == 0x00010000u);
		CHECK(!SpirvHasSeparateSamplerType(bytes));
		using U32Map = std::map<uint32_t, uint32_t>;
		U32Map sets, bindings, variables, pointees, firstMembers, strides, elements, locations, storage;
		std::map<uint32_t, U32Map> offsets;
		std::vector<uint32_t> words(bytes.size() / 4);
		std::memcpy(words.data(), bytes.data(), bytes.size());
		bool workgroup = false, vertexId = false, vertexIndex = false, earlyDepth = false, discard = false;
		for (size_t at = 5; at < words.size();)
		{
			const auto* op = words.data() + at;
			const uint32_t count = op[0] >> 16;
			CHECK(count && count <= words.size() - at);
			switch (op[0] & 0xffffu)
			{
				case 252:  // OpKill
				case 4416: // OpTerminateInvocation
				case 5380: // OpDemoteToHelperInvocation
					discard = true;
					break;
				case 16: // OpExecutionMode LocalSize
					if (count == 6 && op[2] == 17)
						workgroup = op[3] == 64 && op[4] == 1 && op[5] == 1;
					if (count == 3 && op[2] == 9) earlyDepth = true; // EarlyFragmentTests
					break;
				case 29: if (count == 3) elements[op[1]] = op[2]; break;     // OpTypeRuntimeArray
				case 30: if (count >= 3) firstMembers[op[1]] = op[2]; break; // OpTypeStruct
				case 32: if (count == 4) pointees[op[1]] = op[3]; break;     // OpTypePointer
				case 59: // OpVariable
					if (count >= 4)
					{
						variables[op[2]] = op[1];
						storage[op[2]] = op[3];
					}
					break;
				case 71: // OpDecorate
					if (count == 4)
					{
						if (op[2] == 11 && op[3] == 5) vertexId = true;
						if (op[2] == 11 && op[3] == 42) vertexIndex = true;
						if (op[2] == 30) locations[op[1]] = op[3];
						if (op[2] == 33) bindings[op[1]] = op[3];
						if (op[2] == 34) sets[op[1]] = op[3];
						if (op[2] == 6) strides[op[1]] = op[3];
					}
					break;
				case 72: // OpMemberDecorate Offset
					if (count == 5 && op[3] == 35) offsets[op[1]][op[2]] = op[4];
					break;
			}
			at += count;
		}
		std::map<std::pair<uint32_t, uint32_t>, uint32_t> blocks;
		for (const auto& [id, binding] : bindings)
		{
			const auto key = std::make_pair(sets.at(id), binding);
			CHECK(blocks.emplace(key, pointees.at(variables.at(id))).second);
		}
		const auto checkFields = [&](uint32_t type, std::initializer_list<uint32_t> expected)
		{
			const auto& fields = offsets.at(type);
			CHECK(fields.size() == expected.size());
			uint32_t i = 0;
			for (uint32_t offset : expected) CHECK(fields.at(i++) == offset);
		};
		const auto checkArray = [&](uint32_t set, uint32_t binding, uint32_t stride)
		{
			const auto block = blocks.at({ set, binding });
			checkFields(block, { 0 });
			const auto array = firstMembers.at(block);
			CHECK(strides.at(array) == stride);
			if (stride == 80) checkFields(elements.at(array), { 0, 16, 32, 48, 64 });
			if (stride == 48) checkFields(elements.at(array), { 0, 16, 32 });
			if (stride == 176) checkFields(elements.at(array), { 0, 64, 80, 96, 112 });
		};
		if (stage == RendererStage::MaskedPixel || stage == RendererStage::CustomPixel ||
			stage == RendererStage::Surface)
		{
			// The preview selects a channel in LightCounts.z (byte 312). All
			// colour paths must retain the scene layout and write the main MRT,
			// including the generated ShowcaseMaterial and the cloth variant.
			checkFields(blocks.at({ 0, 2 }), { 0, 256, 272, 288, 304, 320, 832, 848, 896, 928 });
			uint32_t targets = 0;
			for (const auto& [id, location] : locations)
			{
				if (storage.at(id) != 3u) continue; // Output
				CHECK(location < 4u);
				targets |= 1u << location;
			}
			CHECK(targets == 15u);
			CHECK(blocks.count({ 2, 1 }) == 1); // engine albedo
			if (stage != RendererStage::CustomPixel)
				CHECK(blocks.count({ 2, 7 }) == 1); // built-in emissive map
		}
		if (stage == RendererStage::Deform)
		{
			CHECK(workgroup && blocks.size() == 6);
			checkFields(blocks.at({ 0, 0 }), { 0 });
			checkArray(0, 1, 80); // Control
			checkArray(0, 2, 16); // barycentric samples
			checkArray(0, 3, 16); // two float4s per previous vertex
			checkArray(0, 4, 16); // two float4s per current vertex
			checkArray(0, 5, 80); // GpuVertexExt
		}
		else if (stage == RendererStage::CustomShadow || stage == RendererStage::TexturedShadow)
		{
			CHECK(discard && !earlyDepth);
			// Only location zero exists in the directional and local shadow
			// subpasses. Never bind the four-target colour stage here.
			size_t outputs = 0;
			for (const auto& [id, location] : locations)
			{
				if (storage.at(id) != 3u) continue;
				CHECK(location == 0);
				++outputs;
			}
			CHECK(outputs == 1);
			checkFields(blocks.at({ 1, 1 }), { 0, 64, 80, 96, 112, 128, 144, 160, 176, 192, 256 });
			CHECK(blocks.count({ 1, 4 }) == 1); // annotated opacity or tint alpha
			if (stage == RendererStage::TexturedShadow)
				CHECK(blocks.count({ 2, World::ParamTextureBaseBinding() }) == 1);
			CHECK(blocks.count({ 0, 3 }) == 0 && blocks.count({ 0, 13 }) == 0);
		}
		else if (stage == RendererStage::ShadowPixel || stage == RendererStage::MaskedPixel ||
			stage == RendererStage::CustomPixel)
		{
			// An early depth commitment would make discarded holes opaque to
			// picking and shadow receivers even when the colour looks right.
			CHECK(discard && !earlyDepth);
			checkFields(blocks.at({ 1, 1 }), { 0, 64, 80, 96, 112, 128, 144, 160, 176, 192, 256 });
			if (stage == RendererStage::ShadowPixel)
				CHECK(blocks.count({ 2, 1 }) == 1);
			if (stage == RendererStage::CustomPixel)
				CHECK(blocks.count({ 1, 4 }) == 1);
		}
		else if (stage == RendererStage::ShadowStatic || stage == RendererStage::ShadowSkinned ||
			stage == RendererStage::CustomStatic || stage == RendererStage::CustomSkinned)
		{
			// One published surface VS must support both shadow atlas types.
			checkFields(blocks.at({ 0, 2 }), { 0, 256, 272, 288, 304, 320, 832, 848, 896, 928 });
			checkFields(blocks.at({ 0, 6 }), { 0, 1024 });
			checkFields(blocks.at({ 1, 1 }), { 0, 64, 80, 96, 112, 128, 144, 160, 176, 192, 256 });
			checkArray(1, 8, 80);
			if (stage == RendererStage::ShadowSkinned || stage == RendererStage::CustomSkinned)
				checkArray(1, 3, 176);
		}
		else if (stage == RendererStage::Surface)
		{
			CHECK(earlyDepth);
			checkFields(blocks.at({ 0, 6 }), { 0, 1024 });
			checkFields(blocks.at({ 1, 1 }), { 0, 64, 80, 96, 112, 128, 144, 160, 176, 192, 256 });
			checkArray(0, 7, 16);  // light clusters
			checkArray(0, 12, 80); // GpuLightEx
			for (uint32_t binding : { 3u, 13u }) CHECK(blocks.count({ 0, binding }) == 1);
			for (uint32_t binding : { 5u, 6u }) CHECK(blocks.count({ 2, binding }) == 1);
		}
		else
		{
			const bool skinned = stage == RendererStage::VelocitySkinned;
			CHECK(vertexId == gl && vertexIndex == !gl);
			CHECK(blocks.size() == (skinned ? 6u : 5u));
			checkFields(blocks.at({ 0, 0 }), { 0, 64, 128 });
			checkFields(blocks.at({ 1, 1 }), { 0, 64, 80, 96, 112, 128, 144, 160, 176, 192, 256 });
			if (skinned) checkArray(1, 3, 176);
			checkArray(1, 8, 80);
			checkArray(1, 9, 48);
			checkFields(blocks.at({ 1, 10 }), { 0, 16 });
		}
	}

	void CheckClothCook(const std::filesystem::path& root)
	{
		namespace fs = std::filesystem;
		using World::ShaderCompiler;
		const fs::path engine = fs::path(WLD_WORLD_DIR) / "assets" / "shaders";
		const auto source = root / "cloth-src", cooked = root / "cloth-cooked";
		fs::create_directories(source / "PostProcess");
		for (const char* file : { "ClothDeform.slang", "Renderer3D_Velocity.slang", "Renderer3D_Solid.slang", "Renderer3D_Shadow.slang",
			"PostProcess/LightingFroxelVolumetric.slang", "PostProcess/LightingBloom.slang" })
			fs::copy_file(engine / file, source / file);
		// A commented example must not turn a compute-only file into a graphics program.
		std::ofstream(source / "ClothDeform.slang", std::ios::app) << "\n// void VSMain() {}\n/* void PSMain() {} */\n";
		const auto vk = ShaderCompiler::BakeDirectory(source, cooked);
		if (vk.Failed) throw std::runtime_error("cloth Vulkan cook failed: " + vk.Error);
		CHECK(vk.Failed == 0 && vk.Shaders == 6 && vk.Artifacts == 19);
		const auto both = ShaderCompiler::BakeDistributionTargets(source, cooked);
		if (both.Failed) throw std::runtime_error("cloth distribution cook failed: " + both.Error);
		CHECK(both.Failed == 0 && both.Shaders == 6 && both.Artifacts == 38);
		std::error_code ec;
		const auto package = root / "cloth.wpak";
		CHECK(World::Vfs::PackageProvider::BuildFromDirectory(cooked, package, ec));
		auto provider = World::Vfs::PackageProvider::Open(package, ec);
		CHECK(provider != nullptr);
		for (const bool gl : { false, true })
		{
			const auto load = [&](const char* file, const char* entry)
			{
				std::vector<uint8_t> bytes;
				const auto path = ShaderCompiler::ArtifactLogicalPath(file, entry, !gl);
				CHECK(provider->Open(path, bytes, ec));
				CHECK(SpirvLooksValid(bytes, nullptr));
				return bytes;
			};
			CheckRendererModule(load("assets/shaders/ClothDeform.slang", "CSMain"), gl, RendererStage::Deform);
			CheckRendererModule(load("assets/shaders/Renderer3D_Solid.slang", "PSMain"), gl, RendererStage::MaskedPixel);
			CheckRendererModule(load("assets/shaders/Renderer3D_Shadow.slang", "PSMain"), gl, RendererStage::ShadowPixel);
			CheckRendererModule(load("assets/shaders/Renderer3D_Shadow.slang", "VSMain"), gl, RendererStage::ShadowStatic);
			CheckRendererModule(load("assets/shaders/Renderer3D_Shadow.slang", "VSMainSkinned"), gl, RendererStage::ShadowSkinned);
			CheckRendererModule(load("assets/shaders/Renderer3D_Solid.slang", "PSCloth"), gl, RendererStage::Surface);
			CheckRendererModule(load("assets/shaders/Renderer3D_Velocity.slang", "VSMain"), gl, RendererStage::Velocity);
			CheckRendererModule(load("assets/shaders/Renderer3D_Velocity.slang", "VSMainSkinned"), gl, RendererStage::VelocitySkinned);
			load("assets/shaders/PostProcess/LightingFroxelVolumetric.slang", "CSIntegrateSlices");
			load("assets/shaders/PostProcess/LightingBloom.slang", "PSUpsample");
		}
	}

	const char* kProbeShader = R"(
struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
};

VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 1.0f);
    return output;
}

float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    return float4(1.0f, 0.5f, 0.25f, 1.0f);
}
)";
}

int main()
{
	World::Log::Init();
	try
	{
		{
			CHECK(World::ShaderCompiler::ArtifactLogicalPath("assets/shaders/Foo.slang", "VSMain", true) ==
				"shaders/Foo.VSMain.spv");
			CHECK(World::ShaderCompiler::ArtifactLogicalPath("assets/shaders/Foo.slang", "VSMain", false) ==
				"shaders/Foo.VSMain.gl.spv");
			CHECK(World::MaterialLibrary::SurfaceArtifactBasePath("shaders/Glass.slang") ==
				"shaders/surface/shaders/Glass");
			CHECK(World::MaterialLibrary::SurfaceArtifactLogicalPath("shaders/Glass.slang", World::kSurfaceShadowEntryPoint, true) ==
				"shaders/surface/shaders/Glass.PSShadow.gl.spv");
			CHECK(World::MaterialLibrary::SurfaceArtifactLogicalPath("shaders/Glass.slang", World::kSurfaceShadowEntryPoint, false) ==
				"shaders/surface/shaders/Glass.PSShadow.spv");
			CHECK(World::MaterialLibrary::SurfaceArtifactLogicalPath("shaders/Glass.slang", "PSMain", false) ==
				"shaders/surface/shaders/Glass.PSMain.spv");
			CHECK(World::MaterialLibrary::SurfaceArtifactLogicalPath("shaders/Glass.slang", "VSMainSkinned", true) ==
				"shaders/surface/shaders/Glass.VSMainSkinned.gl.spv");
			CHECK(World::MaterialLibrary::SurfaceReflectionLogicalPath("shaders/Glass.slang", false) ==
				"shaders/surface/shaders/Glass.PSMain.reflection.json");
			CHECK(World::MaterialLibrary::SurfaceReflectionLogicalPath("fx/sub/Glass.slang", true) ==
				"shaders/surface/fx/sub/Glass.PSMain.gl.reflection.json");
			CHECK(World::MaterialLibrary::SurfaceArtifactBasePath("fx/v1.2/Glass.surface.slang") ==
				"shaders/surface/fx/v1.2/Glass.surface");
		}

		{
			const World::RendererAPI::API previousApi = World::Renderer::GetAPI();
			World::RendererAPI::SetAPI(World::RendererAPI::API::Vulkan);
			World::ShaderCompiler::ClearArtifactResolver();
			World::ShaderCompiler::ResetCounters();
			World::ShaderCompiler::SetArtifactResolver([](const std::string& logical, std::vector<uint8_t>& out)
			{
				if (logical.rfind("shaders/", 0) != 0)
					return false;
				out = { 0xDE, 0xAD, 0xBE, 0xEF };
				return true;
			});
			const std::vector<char> bytes =
				World::ShaderCompiler::CompileOrLoad("assets/shaders/Missing.slang", "VSMain", "vs_6_0");
			CHECK(bytes.size() == 4);
			CHECK(static_cast<unsigned char>(bytes[0]) == 0xDE);
			CHECK(World::ShaderCompiler::CookedHitCount() == 1);
			CHECK(World::ShaderCompiler::ToolInvocationCount() == 0);
			World::ShaderCompiler::ClearArtifactResolver();
			World::RendererAPI::SetAPI(previousApi);
		}

		if (!HasSlangc())
		{
			std::fprintf(stderr,
				"World.ShaderPipeline: FAILED: slangc.exe not found in WLD_SLANG_DIR. "
				"Run tools/agents/update-slang-tool.ps1 to restore the in-repo tool "
				"(vendor/tools/slang/bin), or configure with -DWLD_SLANG_DIR=<dir containing slangc.exe>.\n");
			return 1;
		}

		CheckSlotExtraction();
		TempDir temp;
		CheckClothCook(temp.path);
		const std::filesystem::path sourceDir = temp.path / "assets" / "shaders";
		const std::filesystem::path cookedDir = temp.path / "cooked";
		{
			using World::MaterialSurfaceCompiler;
			using World::SurfaceArtifact;
			using World::SurfaceShaderBackend;

			const std::string runTag = temp.path.filename().string();
			const std::string minimalSource = "Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.Roughness = saturate(0.5f + input.UV.x * 0.0f);\n"
				"    return surface;\n"
				"}\n"
				"// m4s1 minimal " + runTag + "\n";
			const std::string syntaxErrorSource = "Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.Roughness = ;\n"
				"    return surface;\n"
				"}\n"
				"// m4s1 syntax " + runTag + "\n";
			const std::string undeclaredSource = "Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.BaseColor = missingParameter;\n"
				"    return surface;\n"
				"}\n"
				"// m4s1 undeclared " + runTag + "\n";

			MaterialSurfaceCompiler::ResetCounters();
			const World::SurfaceCompileResult minimalFirst =
				MaterialSurfaceCompiler::CompileSurface(minimalSource, "m4s1-minimal");
			CHECK(minimalFirst.Success);
			CHECK(!minimalFirst.CacheHit);
			CHECK(!minimalFirst.Artifact.Bytecode.empty());
			CHECK(minimalFirst.Artifact.Bytecode.size() >= 4);
			CHECK(minimalFirst.Artifact.Bytecode[0] == 0x03);
			CHECK(minimalFirst.Artifact.Bytecode[1] == 0x02);
			CHECK(minimalFirst.Artifact.Bytecode[2] == 0x23);
			CHECK(minimalFirst.Artifact.Bytecode[3] == 0x07);
			CHECK(minimalFirst.Artifact.EntryPoint == "PSMain");
			CHECK(minimalFirst.Artifact.Backend == "vulkan-spirv");
			{
				uint32_t spirvVersion = 0;
				CHECK(minimalFirst.Artifact.Bytecode.size() >= 8);
				std::memcpy(&spirvVersion, minimalFirst.Artifact.Bytecode.data() + 4, sizeof(spirvVersion));
				CHECK(spirvVersion >= 0x00010000u);
			}

			const size_t toolRunsAfterMinimal = MaterialSurfaceCompiler::ToolInvocationCount();
			const size_t hitsAfterMinimal = MaterialSurfaceCompiler::CacheHitCount();
			const World::SurfaceCompileResult minimalSecond =
				MaterialSurfaceCompiler::CompileSurface(minimalSource, "m4s1-minimal");
			CHECK(minimalSecond.Success);
			CHECK(minimalSecond.CacheHit);
			CHECK(MaterialSurfaceCompiler::ToolInvocationCount() == toolRunsAfterMinimal);
			CHECK(MaterialSurfaceCompiler::CacheHitCount() == hitsAfterMinimal + 1);
			CHECK(minimalSecond.Artifact.Bytecode == minimalFirst.Artifact.Bytecode);
			CHECK(!minimalFirst.Artifact.ShadowBytecode.empty());
			CHECK(minimalFirst.Artifact.ShadowBytecode != minimalFirst.Artifact.Bytecode);
			CHECK(minimalSecond.Artifact.ShadowBytecode == minimalFirst.Artifact.ShadowBytecode);

			const std::filesystem::path cachedSpv =
				std::filesystem::path(WLD_INTERMEDIATE_DIR) / "SurfaceShaderCache" /
				minimalFirst.Artifact.CacheKey / "surface.spv";
			std::error_code removeEc;
			CHECK(std::filesystem::remove(cachedSpv, removeEc));
			const World::SurfaceCompileResult minimalRecompiled =
				MaterialSurfaceCompiler::CompileSurface(minimalSource, "m4s1-minimal");
			CHECK(minimalRecompiled.Success);
			CHECK(!minimalRecompiled.CacheHit);
			CHECK(minimalRecompiled.Artifact.Bytecode == minimalFirst.Artifact.Bytecode);
			CHECK(minimalRecompiled.Artifact.ShadowBytecode == minimalFirst.Artifact.ShadowBytecode);
			const auto cachedShadow = cachedSpv.parent_path() / "shadow.spv";
			CHECK(std::filesystem::remove(cachedShadow, removeEc));
			const auto missingShadow = MaterialSurfaceCompiler::CompileSurface(minimalSource, "m4s1-minimal");
			CHECK(missingShadow.Success && !missingShadow.CacheHit);
			CHECK(missingShadow.Artifact.ShadowBytecode == minimalFirst.Artifact.ShadowBytecode);
			// A valid SPIR-V module with the wrong fragment outputs is not a hit.
			std::filesystem::copy_file(cachedSpv, cachedShadow, std::filesystem::copy_options::overwrite_existing);
			const auto wrongShadow = MaterialSurfaceCompiler::CompileSurface(minimalSource, "m4s1-minimal");
			CHECK(wrongShadow.Success && !wrongShadow.CacheHit);
			CHECK(wrongShadow.Artifact.ShadowBytecode == minimalFirst.Artifact.ShadowBytecode);

			CHECK(minimalFirst.Artifact.VertexStages.size() == 3);
			const auto sameVertexStages = [](const std::vector<World::SurfaceVertexStage>& left,
				const std::vector<World::SurfaceVertexStage>& right)
			{
				if (left.size() != right.size())
					return false;
				for (size_t index = 0; index < left.size(); ++index)
				{
					if (left[index].EntryPoint != right[index].EntryPoint)
						return false;
					if (left[index].Bytecode != right[index].Bytecode)
						return false;
				}
				return true;
			};
			const World::SurfaceVertexStage* vsMain = minimalFirst.Artifact.FindVertexStage("VSMain");
			const World::SurfaceVertexStage* vsInstanced =
				minimalFirst.Artifact.FindVertexStage("VSMainInstanced");
			const World::SurfaceVertexStage* vsSkinned =
				minimalFirst.Artifact.FindVertexStage("VSMainSkinned");
			CHECK(vsMain != nullptr && vsInstanced != nullptr && vsSkinned != nullptr);
			CHECK(minimalFirst.Artifact.FindVertexStage("PSMain") == nullptr);
			CHECK(vsMain->Bytecode.size() >= 4 && vsMain->Bytecode[0] == 0x03 && vsMain->Bytecode[3] == 0x07);
			CHECK(sameVertexStages(minimalRecompiled.Artifact.VertexStages, minimalFirst.Artifact.VertexStages));
			{
				const std::string vsCachePermutation = "m4s3-vs-cache-" + runTag;
				std::string editedSource = minimalSource;
				const size_t roughnessAt = editedSource.find("0.5f");
				CHECK(roughnessAt != std::string::npos);
				editedSource.replace(roughnessAt, 4, "0.25f");
				const size_t toolsBeforeVsCache = MaterialSurfaceCompiler::ToolInvocationCount();
				const World::SurfaceCompileResult vsCacheFirst =
					MaterialSurfaceCompiler::CompileSurface(minimalSource, vsCachePermutation);
				CHECK(vsCacheFirst.Success);
				const size_t toolsAfterFirstVsCache = MaterialSurfaceCompiler::ToolInvocationCount();
				CHECK(toolsAfterFirstVsCache == toolsBeforeVsCache + 5);
				const World::SurfaceCompileResult vsCacheSecond =
					MaterialSurfaceCompiler::CompileSurface(editedSource, vsCachePermutation);
				CHECK(vsCacheSecond.Success);
				CHECK(MaterialSurfaceCompiler::ToolInvocationCount() == toolsAfterFirstVsCache + 2);
				CHECK(sameVertexStages(vsCacheSecond.Artifact.VertexStages, vsCacheFirst.Artifact.VertexStages));
				CHECK(vsCacheSecond.Artifact.Bytecode != vsCacheFirst.Artifact.Bytecode);
				std::printf("World.ShaderPipeline: M4-S3 vertex stages=%zu (compiler runs: first=%zu, edited=%zu)\n",
					vsCacheSecond.Artifact.VertexStages.size(),
					toolsAfterFirstVsCache - toolsBeforeVsCache,
					MaterialSurfaceCompiler::ToolInvocationCount() - toolsAfterFirstVsCache);
			}

			const World::SurfaceCompileResult syntaxFailure =
				MaterialSurfaceCompiler::CompileSurface(syntaxErrorSource, "m4s1-syntax");
			CHECK(!syntaxFailure.Success);
			bool syntaxMappedToUserLine4 = false;
			for (const World::SurfaceDiagnostic& diagnostic : syntaxFailure.Diagnostics)
			{
				if (diagnostic.Severity == "error" && diagnostic.InUserSource && diagnostic.UserLine == 4)
					syntaxMappedToUserLine4 = true;
			}
			CHECK(syntaxMappedToUserLine4);
			CHECK(syntaxFailure.RawToolOutput.find("error") != std::string::npos);

			const World::SurfaceCompileResult undeclaredFailure =
				MaterialSurfaceCompiler::CompileSurface(undeclaredSource, "m4s1-undeclared");
			CHECK(!undeclaredFailure.Success);
			CHECK(undeclaredFailure.RawToolOutput.find("missingParameter") != std::string::npos);
			bool undeclaredMappedToUserLine4 = false;
			for (const World::SurfaceDiagnostic& diagnostic : undeclaredFailure.Diagnostics)
			{
				if (diagnostic.Severity == "error" && diagnostic.InUserSource && diagnostic.UserLine == 4)
					undeclaredMappedToUserLine4 = true;
			}
			CHECK(undeclaredMappedToUserLine4);

			CHECK(MaterialSurfaceCompiler::DefaultSurfaceFunctionSource().find("MakeDefaultSurface")
				!= std::string::npos);
			const World::SurfaceCompileResult defaultSurfaceCached =
				MaterialSurfaceCompiler::CompileSurface("", "m4s1-default");
			CHECK(defaultSurfaceCached.Success);
			const std::filesystem::path defaultSpv =
				std::filesystem::path(WLD_INTERMEDIATE_DIR) / "SurfaceShaderCache" /
				defaultSurfaceCached.Artifact.CacheKey / "surface.spv";
			CHECK(std::filesystem::remove(defaultSpv, removeEc));
			const World::SurfaceCompileResult defaultSurface =
				MaterialSurfaceCompiler::CompileSurface("", "m4s1-default");
			CHECK(defaultSurface.Success);
			CHECK(!defaultSurface.CacheHit);
			CHECK(!defaultSurface.Artifact.Bytecode.empty());

			const World::SurfaceCompileResult keyBaseline =
				MaterialSurfaceCompiler::CompileSurface(minimalSource, "m4s1-key");
			CHECK(keyBaseline.Success);
			std::string changedSource = minimalSource;
			const size_t roughnessValue = changedSource.find("0.5f");
			CHECK(roughnessValue != std::string::npos);
			changedSource.replace(roughnessValue, 4, "0.6f");
			CHECK(changedSource != minimalSource);
			const size_t missesBeforeChangedSource = MaterialSurfaceCompiler::CacheMissCount();
			const World::SurfaceCompileResult changedKey =
				MaterialSurfaceCompiler::CompileSurface(changedSource, "m4s1-key");
			CHECK(changedKey.Success);
			CHECK(!changedKey.CacheHit);
			CHECK(changedKey.Artifact.CacheKey != keyBaseline.Artifact.CacheKey);
			CHECK(MaterialSurfaceCompiler::CacheMissCount() == missesBeforeChangedSource + 1);

			const std::string lastGoodPermutation = "m4s1-lastgood";
			const World::SurfaceCompileResult goodForFallback =
				MaterialSurfaceCompiler::CompileSurface(minimalSource, lastGoodPermutation);
			CHECK(goodForFallback.Success);
			const World::SurfaceCompileResult badForFallback =
				MaterialSurfaceCompiler::CompileSurface(syntaxErrorSource, lastGoodPermutation);
			CHECK(!badForFallback.Success);
			CHECK(badForFallback.LastGoodAvailable);
			SurfaceArtifact lastGood;
			CHECK(MaterialSurfaceCompiler::LastGood(lastGoodPermutation,
				SurfaceShaderBackend::VulkanSpirV, lastGood));
			CHECK(lastGood.Bytecode == goodForFallback.Artifact.Bytecode);

			{
				const size_t toolRunsBeforeOpenGL = MaterialSurfaceCompiler::ToolInvocationCount();
				const std::string openGlPermutation = "m4s1-opengl-" + runTag;
				const World::SurfaceCompileResult openGlTarget =
					MaterialSurfaceCompiler::CompileSurface(minimalSource, openGlPermutation,
						SurfaceShaderBackend::OpenGLSpirV);
				CHECK(openGlTarget.Success);
				CHECK(!openGlTarget.CacheHit);
				CHECK(openGlTarget.Artifact.Backend == "opengl-spirv");
				CHECK(openGlTarget.Artifact.EntryPoint == "PSMain");
				CHECK(openGlTarget.Artifact.Bytecode.size() >= 8);
				CHECK(openGlTarget.Artifact.Bytecode[0] == 0x03 && openGlTarget.Artifact.Bytecode[1] == 0x02
					&& openGlTarget.Artifact.Bytecode[2] == 0x23 && openGlTarget.Artifact.Bytecode[3] == 0x07);
				uint32_t glVersion = 0;
				std::memcpy(&glVersion, openGlTarget.Artifact.Bytecode.data() + 4, sizeof(glVersion));
				CHECK(glVersion == 0x00010000u);
				CHECK(openGlTarget.Artifact.VertexStages.size() == 3);
				CHECK(openGlTarget.Artifact.CacheKey != minimalFirst.Artifact.CacheKey);
				CHECK(openGlTarget.Artifact.Bytecode != minimalFirst.Artifact.Bytecode);
				CHECK(MaterialSurfaceCompiler::ToolInvocationCount() == toolRunsBeforeOpenGL + 5);
				const World::SurfaceCompileResult openGlCached =
					MaterialSurfaceCompiler::CompileSurface(minimalSource, openGlPermutation,
						SurfaceShaderBackend::OpenGLSpirV);
				CHECK(openGlCached.Success && openGlCached.CacheHit);
				CHECK(openGlCached.Artifact.Bytecode == openGlTarget.Artifact.Bytecode);
				CHECK(openGlCached.Artifact.ShadowBytecode == openGlTarget.Artifact.ShadowBytecode);
				CHECK(MaterialSurfaceCompiler::ToolInvocationCount() == toolRunsBeforeOpenGL + 5);
			}

			std::printf("World.ShaderPipeline: M4-S1 cache hits=%zu misses=%zu tool=%zu\n",
				MaterialSurfaceCompiler::CacheHitCount(),
				MaterialSurfaceCompiler::CacheMissCount(),
				MaterialSurfaceCompiler::ToolInvocationCount());
			std::printf("World.ShaderPipeline: M4-S1 keys first=%s changed=%s\n",
				minimalFirst.Artifact.CacheKey.c_str(), changedKey.Artifact.CacheKey.c_str());
			std::printf("World.ShaderPipeline: M4-S1 timing first=%.1fms hit=%.1fms recompile=%.1fms "
				"syntax=%.1fms undeclared=%.1fms default=%.1fms changed=%.1fms\n",
				minimalFirst.ElapsedMilliseconds, minimalSecond.ElapsedMilliseconds,
				minimalRecompiled.ElapsedMilliseconds, syntaxFailure.ElapsedMilliseconds,
				undeclaredFailure.ElapsedMilliseconds, defaultSurface.ElapsedMilliseconds,
				changedKey.ElapsedMilliseconds);
			uint32_t undeclaredUserLine = 0;
			uint32_t undeclaredUserColumn = 0;
			for (const World::SurfaceDiagnostic& diagnostic : undeclaredFailure.Diagnostics)
			{
				if (diagnostic.InUserSource)
				{
					undeclaredUserLine = diagnostic.UserLine;
					undeclaredUserColumn = diagnostic.UserColumn;
					break;
				}
			}
			std::printf("World.ShaderPipeline: M4-S1 syntax raw=%.320s\n",
				syntaxFailure.RawToolOutput.c_str());
			std::printf("World.ShaderPipeline: M4-S1 undeclared user line=%u col=%u\n",
				undeclaredUserLine, undeclaredUserColumn);
		}

		//
		WriteText(sourceDir / "Probe.slang",
			std::string(kProbeShader) + "\n// build " + temp.path.filename().string() + "\n");

		World::ShaderCompiler::ResetCounters();
		const World::ShaderCompiler::BakeResult baked =
			World::ShaderCompiler::BakeDistributionTargets(sourceDir, cookedDir);
		CHECK(baked.Shaders == 1);
		CHECK(baked.Artifacts == 4);
		CHECK(baked.Failed == 0);
		const size_t toolRuns = World::ShaderCompiler::ToolInvocationCount();
		CHECK(toolRuns >= 2);

		const std::filesystem::path shaderOut = cookedDir / "shaders";
		for (const char* name : { "Probe.VSMain.spv", "Probe.VSMain.gl.spv",
			"Probe.PSMain.spv", "Probe.PSMain.gl.spv" })
		{
			std::error_code sizeEc;
			CHECK(std::filesystem::is_regular_file(shaderOut / name, sizeEc));
			CHECK(std::filesystem::file_size(shaderOut / name, sizeEc) > 0);
		}
		{
			std::error_code globEc;
			size_t glslCount = 0;
			for (const std::filesystem::directory_entry& entry :
				std::filesystem::directory_iterator(shaderOut, globEc))
			{
				if (entry.is_regular_file(globEc) && entry.path().extension() == ".glsl")
					++glslCount;
			}
			CHECK(glslCount == 0);
		}

		const std::vector<uint8_t> glVertexFirst = ReadFileBytes(shaderOut / "Probe.VSMain.gl.spv");
		{
			const std::vector<uint8_t> glPixel = ReadFileBytes(shaderOut / "Probe.PSMain.gl.spv");
			const std::vector<uint8_t> vulkanVertex = ReadFileBytes(shaderOut / "Probe.VSMain.spv");
			uint32_t glVersion = 0;
			uint32_t vulkanVersion = 0;
			CHECK(SpirvLooksValid(glVertexFirst, &glVersion));
			CHECK(SpirvLooksValid(glPixel, &glVersion));
			CHECK(glVersion == 0x00010000u);
			CHECK(!SpirvHasSeparateSamplerType(glVertexFirst));
			CHECK(!SpirvHasSeparateSamplerType(glPixel));
			CHECK(SpirvLooksValid(vulkanVertex, &vulkanVersion));
			CHECK(vulkanVersion != 0x00010000u);
			CHECK(vulkanVertex != glVertexFirst);
		}

		const World::ShaderCompiler::BakeResult again =
			World::ShaderCompiler::BakeDistributionTargets(sourceDir, cookedDir);
		CHECK(again.Artifacts == 4 && again.Failed == 0);
		CHECK(World::ShaderCompiler::ToolInvocationCount() == toolRuns);
		CHECK(World::ShaderCompiler::CacheHitCount() >= 2);
		CHECK(ReadFileBytes(shaderOut / "Probe.VSMain.gl.spv") == glVertexFirst);

		{
			const std::filesystem::path legacySourceDir = temp.path / "hlsl-ext-src" / "shaders";
			const std::filesystem::path legacyCookedDir = temp.path / "hlsl-ext-cooked";
			WriteText(legacySourceDir / "Legacy.hlsl",
				std::string(kProbeShader) + "\n// .hlsl extension fixture " + temp.path.filename().string() + "\n");
			World::ShaderCompiler::ResetCounters();
			const World::ShaderCompiler::BakeResult legacyBaked =
				World::ShaderCompiler::BakeDistributionTargets(legacySourceDir, legacyCookedDir);
			CHECK(legacyBaked.Shaders == 0);
			CHECK(legacyBaked.Artifacts == 0);
			CHECK(legacyBaked.Failed == 0);
			CHECK(World::ShaderCompiler::ToolInvocationCount() == 0);
			CHECK(!std::filesystem::exists(legacyCookedDir / "shaders" / "Legacy.VSMain.spv"));
			std::printf("World.ShaderPipeline: Slang-B1sk .hlsl ignored by the .slang-only bake scan\n");
		}

		const std::filesystem::path pakPath = temp.path / "content.wpak";
		std::error_code pakEc;
		CHECK(World::Vfs::PackageProvider::BuildFromDirectory(cookedDir, pakPath, pakEc));
		std::shared_ptr<World::Vfs::PackageProvider> provider =
			World::Vfs::PackageProvider::Open(pakPath, pakEc);
		CHECK(provider != nullptr);

		std::vector<uint8_t> expected;
		CHECK(provider->Open("shaders/Probe.VSMain.spv", expected, pakEc));
		CHECK(!expected.empty());
		std::vector<uint8_t> expectedGl;
		CHECK(provider->Open("shaders/Probe.VSMain.gl.spv", expectedGl, pakEc));
		CHECK(!expectedGl.empty());

		const World::RendererAPI::API previousApi = World::Renderer::GetAPI();
		World::RendererAPI::SetAPI(World::RendererAPI::API::Vulkan);
		World::ShaderCompiler::ResetCounters();
		World::ShaderCompiler::SetArtifactResolver(
			[&provider](const std::string& logical, std::vector<uint8_t>& out)
			{
				std::error_code readEc;
				return provider->Open(logical, out, readEc) && !out.empty();
			});
		const std::vector<char> packaged =
			World::ShaderCompiler::CompileOrLoad("assets/shaders/Probe.slang", "VSMain", "vs_6_0");
		CHECK(packaged.size() == expected.size());
		CHECK(World::ShaderCompiler::CookedHitCount() == 1);
		CHECK(World::ShaderCompiler::ToolInvocationCount() == 0);
		World::ShaderCompiler::ClearArtifactResolver();
		World::RendererAPI::SetAPI(previousApi);

		{
			using World::MaterialParamDecl;
			using World::MaterialParamLayout;
			using World::MaterialParamOverride;
			using World::MaterialSurfaceCompiler;
			using World::ParamType;

			const std::string annotated =
				"//! param Float Roughness = 0.4 [0,1] group(\"Surface\") label(\"Roughness\")\n"
				"//! param Color Tint = 1, 0.5, 0.25, 1 group(\"Surface\")\n"
				"//! param Bool Glow = true\n"
				"//! param Texture2D Albedo = \"textures/Icon.png\"\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.Roughness = Roughness;\n"
				"    surface.BaseColor = Tint.rgb * Albedo.Sample(input.UV).rgb;\n"
				"    if (Glow) surface.Emissive = float3(0.05f, 0.05f, 0.05f);\n"
				"    return surface;\n"
				"}\n";

			std::vector<MaterialParamDecl> table;
			std::string error;
			CHECK(World::ParseMaterialParams(annotated, &table, &error));
			CHECK(table.size() == 4);

			const World::SurfaceCompileResult compiled =
				MaterialSurfaceCompiler::CompileSurface(annotated, "m4s2-annotated");
			CHECK(compiled.Success);
			CHECK(!compiled.Artifact.Bytecode.empty());
			CHECK(compiled.Artifact.EntryPoint == "PSMain");
			const std::string wrapper = MaterialSurfaceCompiler::WrapSurfaceSource(annotated,
				World::SurfaceShaderBackend::VulkanSpirV);
			CHECK(wrapper.find("[[vk::binding(4, 1)]] cbuffer MaterialParams") != std::string::npos);
			CHECK(wrapper.find("float Roughness;") != std::string::npos);
			CHECK(wrapper.find("float4 Tint;") != std::string::npos);
			CHECK(wrapper.find("bool Glow;") != std::string::npos);
			CHECK(wrapper.find("[[vk::binding(4, 2)]] Sampler2D Albedo;") != std::string::npos);
			CHECK(wrapper.find("Texture2D Albedo") == std::string::npos);
			CHECK(wrapper.find("SamplerState AlbedoSampler") == std::string::npos);

			MaterialParamLayout layout;
			CHECK(World::BuildParamLayout(annotated, table, &layout, &error));
			std::printf("World.ShaderPipeline: M4-S2 layout\n%s", World::FormatParamLayout(layout).c_str());
			CHECK(layout.CbufferSet == 1 && layout.CbufferBinding == 4);
			CHECK(layout.Fields.size() == 3);
			CHECK(layout.Fields[0].Name == "Roughness" && layout.Fields[0].Type == ParamType::Float);
			CHECK(layout.Fields[1].Name == "Tint" && layout.Fields[1].Type == ParamType::Color);
			CHECK(layout.Fields[2].Name == "Glow" && layout.Fields[2].Type == ParamType::Bool);
			CHECK(layout.Fields[0].Offset == 0);
			CHECK(layout.Fields[0].Size == 4);
			CHECK(layout.Fields[1].Offset >= layout.Fields[0].Offset + layout.Fields[0].Size);
			CHECK(layout.Fields[2].Offset >= layout.Fields[1].Offset + layout.Fields[1].Size);
			CHECK(layout.CbufferSize >= layout.Fields[2].Offset + layout.Fields[2].Size);
			CHECK(layout.CbufferSize % 16 == 0);
			CHECK(layout.Textures.size() == 1);
			CHECK(layout.Textures[0].Name == "Albedo");
			CHECK(layout.Textures[0].Set == 2 && layout.Textures[0].Binding == 4);
			CHECK(layout.UsedMembers.size() == 3);

			{
				const std::string reflectionPath =
					World::MaterialSurfaceCompiler::ReflectionPath(compiled.Artifact);
				CHECK(!reflectionPath.empty());
				CHECK(std::filesystem::is_regular_file(reflectionPath));
				std::ifstream reflectionStream(reflectionPath, std::ios::binary);
				CHECK(reflectionStream.good());
				std::ostringstream reflectionBuffer;
				reflectionBuffer << reflectionStream.rdbuf();
				const std::string reflectionText = reflectionBuffer.str();
				CHECK(!reflectionText.empty());

				World::MaterialParamLayout reflected;
				std::string reflectionError;
				CHECK(World::ReflectParamLayoutFromReflectionJson(reflectionText,
					compiled.Artifact.Bytecode, &reflected, &reflectionError));
				CHECK(reflected.CbufferSet == layout.CbufferSet);
				CHECK(reflected.CbufferBinding == layout.CbufferBinding);
				CHECK(reflected.CbufferSize == layout.CbufferSize);
				CHECK(reflected.Fields.size() == layout.Fields.size());
				for (size_t index = 0; index < reflected.Fields.size(); ++index)
				{
					CHECK(reflected.Fields[index].Name == layout.Fields[index].Name);
					CHECK(reflected.Fields[index].ReflectedType == layout.Fields[index].ReflectedType);
					CHECK(World::IsReflectedTypeCompatible(layout.Fields[index].Type,
						reflected.Fields[index].ReflectedType));
					CHECK(reflected.Fields[index].Offset == layout.Fields[index].Offset);
					CHECK(reflected.Fields[index].Size == layout.Fields[index].Size);
				}
				CHECK(reflected.Textures.size() == layout.Textures.size());
				for (size_t index = 0; index < reflected.Textures.size(); ++index)
				{
					CHECK(reflected.Textures[index].Name == layout.Textures[index].Name);
					CHECK(reflected.Textures[index].ReflectedType == layout.Textures[index].ReflectedType);
					CHECK(reflected.Textures[index].Set == layout.Textures[index].Set);
					CHECK(reflected.Textures[index].Binding == layout.Textures[index].Binding);
				}
				CHECK(reflected.UsedMembers == layout.UsedMembers);
			}

			std::vector<MaterialParamOverride> overrides;
			overrides.push_back(MaterialParamOverride { "Roughness", "0.75" });
			std::vector<uint8_t> bytes;
			CHECK(World::PackParamValues(layout, table, overrides, &bytes, &error));
			CHECK(bytes.size() == layout.CbufferSize);
			float packedRoughness = 0.0f;
			std::memcpy(&packedRoughness, bytes.data() + layout.Fields[0].Offset, sizeof(float));
			CHECK(packedRoughness == 0.75f);
			float packedTint[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			std::memcpy(packedTint, bytes.data() + layout.Fields[1].Offset, sizeof(packedTint));
			CHECK(packedTint[0] == 1.0f && packedTint[1] == 0.5f
				&& packedTint[2] == 0.25f && packedTint[3] == 1.0f);
			uint32_t packedGlow = 0u;
			std::memcpy(&packedGlow, bytes.data() + layout.Fields[2].Offset, sizeof(packedGlow));
			CHECK(packedGlow == 1u);

			std::vector<std::string> warnings;
			CHECK(World::ValidateParamsWithReflection(annotated, table, &warnings, &error));
			CHECK(warnings.empty());

			const std::string unusedSource = "//! param Float Unused = 0.25\n" + annotated;
			std::vector<MaterialParamDecl> unusedTable;
			CHECK(World::ParseMaterialParams(unusedSource, &unusedTable, &error));
			warnings.clear();
			CHECK(World::ValidateParamsWithReflection(unusedSource, unusedTable, &warnings, &error));
			CHECK(warnings.size() == 1);
			CHECK(warnings[0].find("Unused") != std::string::npos);
			CHECK(warnings[0].find("unused") != std::string::npos);
			std::printf("World.ShaderPipeline: M4-S2 unused warning: %s\n", warnings[0].c_str());

			const std::string handWritten =
				"cbuffer MaterialParams : register(b4, space1)\n"
				"{\n"
				"    float3 Speed;\n"
				"};\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.BaseColor *= Speed;\n"
				"    return surface;\n"
				"}\n";
			std::vector<MaterialParamDecl> noTable;
			warnings.clear();
			CHECK(!World::ValidateParamsWithReflection(handWritten, noTable, &warnings, &error));
			CHECK(error.find("Speed") != std::string::npos);
			CHECK(error.find("no annotation declaration") != std::string::npos);

			const std::string conflict = "//! param Float Speed = 1\n" + handWritten;
			std::vector<MaterialParamDecl> conflictTable;
			CHECK(World::ParseMaterialParams(conflict, &conflictTable, &error));
			warnings.clear();
			CHECK(!World::ValidateParamsWithReflection(conflict, conflictTable, &warnings, &error));
			CHECK(!error.empty());

			{
				std::string tooManyTextures;
				for (int index = 0; index < 9; ++index)
					tooManyTextures += "//! param Texture2D Map" + std::to_string(index) + " = \"\"\n";
				tooManyTextures +=
					"Surface Evaluate(MaterialInputs input)\n"
					"{\n"
					"    return MakeDefaultSurface();\n"
					"}\n";
				const size_t toolsBeforeCap = MaterialSurfaceCompiler::ToolInvocationCount();
				const World::SurfaceCompileResult capped =
					MaterialSurfaceCompiler::CompileSurface(tooManyTextures, "m4s3-texture-cap");
				CHECK(!capped.Success);
				CHECK(MaterialSurfaceCompiler::ToolInvocationCount() == toolsBeforeCap);
				bool foundCapDiagnostic = false;
				for (const World::SurfaceDiagnostic& diagnostic : capped.Diagnostics)
				{
					if (diagnostic.Severity == "error"
						&& diagnostic.Message.find("too many Texture2D params") != std::string::npos)
					{
						foundCapDiagnostic = true;
					}
				}
				CHECK(foundCapDiagnostic);
				std::printf("World.ShaderPipeline: M4-S3 texture cap diagnostic: %s\n",
					capped.Diagnostics.empty() ? "<none>" : capped.Diagnostics.front().Message.c_str());
			}

			const size_t toolsBefore = MaterialSurfaceCompiler::ToolInvocationCount();
			const World::SurfaceCompileResult badAnnotation = MaterialSurfaceCompiler::CompileSurface(
				"//! param Float3 Tint = 1\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    return MakeDefaultSurface();\n"
				"}\n",
				"m4s2-bad-annotation");
			CHECK(!badAnnotation.Success);
			CHECK(MaterialSurfaceCompiler::ToolInvocationCount() == toolsBefore);
			bool foundAnnotationDiagnostic = false;
			for (const World::SurfaceDiagnostic& diagnostic : badAnnotation.Diagnostics)
			{
				if (diagnostic.InUserSource && diagnostic.UserLine == 1 && diagnostic.UserColumn == 11
					&& diagnostic.Message.find("Unknown parameter type") != std::string::npos)
				{
					foundAnnotationDiagnostic = true;
				}
			}
			CHECK(foundAnnotationDiagnostic);
		}

		{
			using World::MaterialParamDecl;
			using World::MaterialParamLayout;
			using World::MaterialSurfaceCompiler;
			using World::SurfaceCompileResult;
			using World::SurfaceShaderBackend;

			const std::string runTag = temp.path.filename().string();
			const std::filesystem::path includeRoot = temp.path / "assets" / "shaders";
			const std::filesystem::path libraryPath = includeRoot / "lib" / "pattern_lib.slang";
			const std::filesystem::path nestedLibraryPath = includeRoot / "lib" / "sub" / "tint_lib.slang";
			const std::string nestedLibrarySource =
				"// 材质函数库(被 pattern_lib.slang 再 include —— 依赖扫描必须递归)\n"
				"// matfn1b nested " + runTag + "\n"
				"float3 MatFnTint(float3 color, float3 tint, float amount)\n"
				"{\n"
				"    return lerp(color, color * tint, saturate(amount));\n"
				"}\n";
			const std::string librarySource =
				"// 材质函数库:纯函数,资源/参数由材质传入(自己不占槽位)\n"
				"// matfn1b library " + runTag + "\n"
				"#include \"sub/tint_lib.slang\"\n"
				"float3 MatFnPattern(float3 color, float2 uv, float scale)\n"
				"{\n"
				"    float checker = step(0.5f, fmod(abs(floor(uv.x * scale) + floor(uv.y * scale)), 2.0f));\n"
				"    return MatFnTint(color, float3(0.9f, 0.6f, 0.3f), checker);\n"
				"}\n";
			WriteText(nestedLibraryPath, nestedLibrarySource);
			WriteText(libraryPath, librarySource);

			const std::string libraryUser = "// 材质侧:include 材质函数库后直接调用\n"
				"#include \"lib/pattern_lib.slang\"\n"
				"// matfn1b user " + runTag + "\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.BaseColor = MatFnPattern(surface.BaseColor, input.UV, 8.0f);\n"
				"    return surface;\n"
				"}\n";

			const SurfaceCompileResult withoutRoots = MaterialSurfaceCompiler::CompileSurface(
				libraryUser, "matfn1b-without-roots");
			CHECK(!withoutRoots.Success);
			CHECK(withoutRoots.RawToolOutput.find("pattern_lib.slang") != std::string::npos);

			const SurfaceCompileResult withRoots = MaterialSurfaceCompiler::CompileSurface(
				libraryUser, "matfn1b-with-roots", SurfaceShaderBackend::VulkanSpirV, { includeRoot });
			CHECK(withRoots.Success);
			CHECK(!withRoots.Artifact.Bytecode.empty());
			CHECK(withRoots.Artifact.VertexStages.size() == 3);
			CHECK(withRoots.Artifact.CacheKey.size() == 16);

			const std::filesystem::path importedLibraryPath = includeRoot / "lib" / "import_lib.slang";
			const std::string importedLibrarySource =
				"// 材质函数库(被 import 引用;模块文件导出的符号要 public)\n"
				"// matfn1b import " + runTag + "\n"
				"public float3 MatFnImportBlend(float3 color, float3 tint)\n"
				"{\n"
				"    return lerp(color, tint, 0.25f);\n"
				"}\n";
			WriteText(importedLibraryPath, importedLibrarySource);
			const std::string importUser = "// 材质侧:import 材质函数库(与 #include 同一套搜索规则)\n"
				"import lib.import_lib;\n"
				"// matfn1b import user " + runTag + "\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.BaseColor = MatFnImportBlend(surface.BaseColor, float3(0.2f, 0.4f, 0.6f));\n"
				"    return surface;\n"
				"}\n";
			const SurfaceCompileResult importFirst = MaterialSurfaceCompiler::CompileSurface(
				importUser, "matfn1b-import", SurfaceShaderBackend::VulkanSpirV, { includeRoot });
			CHECK(importFirst.Success);
			CHECK(importFirst.Artifact.VertexStages.size() == 3);
			WriteText(importedLibraryPath, importedLibrarySource + "// 改库:import 的模块内容也进键\n");
			const SurfaceCompileResult importSecond = MaterialSurfaceCompiler::CompileSurface(
				importUser, "matfn1b-import", SurfaceShaderBackend::VulkanSpirV, { includeRoot });
			CHECK(importSecond.Success);
			CHECK(!importSecond.CacheHit);
			CHECK(importSecond.Artifact.CacheKey != importFirst.Artifact.CacheKey);
			std::printf("World.ShaderPipeline: MAT-FN1b import keys before=%s after=%s\n",
				importFirst.Artifact.CacheKey.c_str(), importSecond.Artifact.CacheKey.c_str());

			std::string editedNested = nestedLibrarySource;
			const size_t amountTextAt = editedNested.find("saturate(amount)");
			CHECK(amountTextAt != std::string::npos);
			editedNested.replace(amountTextAt, std::string("saturate(amount)").size(),
				"saturate(amount * 1.25f)");
			CHECK(editedNested != nestedLibrarySource);
			WriteText(nestedLibraryPath, editedNested);
			const size_t missesBeforeLibraryEdit = MaterialSurfaceCompiler::CacheMissCount();
			const SurfaceCompileResult withEditedLibrary = MaterialSurfaceCompiler::CompileSurface(
				libraryUser, "matfn1b-with-roots", SurfaceShaderBackend::VulkanSpirV, { includeRoot });
			CHECK(withEditedLibrary.Success);
			CHECK(!withEditedLibrary.CacheHit);
			CHECK(withEditedLibrary.Artifact.CacheKey != withRoots.Artifact.CacheKey);
			CHECK(MaterialSurfaceCompiler::CacheMissCount() == missesBeforeLibraryEdit + 1);
			CHECK(withEditedLibrary.Artifact.Bytecode != withRoots.Artifact.Bytecode);
			std::printf("World.ShaderPipeline: MAT-FN1b library keys base=%s edited=%s\n",
				withRoots.Artifact.CacheKey.c_str(), withEditedLibrary.Artifact.CacheKey.c_str());

			std::error_code removeLibraryEc;
			CHECK(std::filesystem::remove(nestedLibraryPath, removeLibraryEc));
			const SurfaceCompileResult missingLibrary = MaterialSurfaceCompiler::CompileSurface(
				libraryUser, "matfn1b-missing-library", SurfaceShaderBackend::VulkanSpirV, { includeRoot });
			CHECK(!missingLibrary.Success);
			bool mentionsMissingFile = missingLibrary.RawToolOutput.find("tint_lib.slang") != std::string::npos;
			bool hasErrorDiagnostic = false;
			for (const World::SurfaceDiagnostic& diagnostic : missingLibrary.Diagnostics)
			{
				if (diagnostic.Severity == "error")
					hasErrorDiagnostic = true;
				if (diagnostic.Message.find("tint_lib.slang") != std::string::npos)
					mentionsMissingFile = true;
			}
			CHECK(mentionsMissingFile);
			CHECK(hasErrorDiagnostic);
			std::printf("World.ShaderPipeline: MAT-FN1b missing library raw=%.200s\n",
				missingLibrary.RawToolOutput.c_str());
			WriteText(nestedLibraryPath, editedNested);

			const std::string noIncludeSource = "Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.Roughness = saturate(0.25f + input.UV.x * 0.0f);\n"
				"    return surface;\n"
				"}\n"
				"// matfn1b no-include baseline " + runTag + "\n";
			const size_t missesBeforeNoInclude = MaterialSurfaceCompiler::CacheMissCount();
			const SurfaceCompileResult noIncludePlain = MaterialSurfaceCompiler::CompileSurface(
				noIncludeSource, "matfn1b-no-include");
			CHECK(noIncludePlain.Success);
			CHECK(MaterialSurfaceCompiler::CacheMissCount() == missesBeforeNoInclude + 1);
			const SurfaceCompileResult noIncludeWithRoots = MaterialSurfaceCompiler::CompileSurface(
				noIncludeSource, "matfn1b-no-include", SurfaceShaderBackend::VulkanSpirV,
				{ includeRoot, temp.path });
			CHECK(noIncludeWithRoots.Success);
			CHECK(noIncludeWithRoots.CacheHit);
			CHECK(noIncludeWithRoots.Artifact.CacheKey == noIncludePlain.Artifact.CacheKey);
			CHECK(noIncludeWithRoots.Artifact.Bytecode == noIncludePlain.Artifact.Bytecode);
			std::printf("World.ShaderPipeline: MAT-FN1b no-include key=%s (roots do not affect)\n",
				noIncludePlain.Artifact.CacheKey.c_str());

			const std::filesystem::path shadersRoot =
				std::filesystem::path(WLD_TEST_ASSETPATH) / "shaders";
			const std::filesystem::path showcasePath = shadersRoot / "examples"
				/ "ShowcaseMaterial.slang";
			CHECK(std::filesystem::is_regular_file(showcasePath));
			std::string showcaseSource;
			{
				std::ifstream stream(showcasePath, std::ios::binary);
				CHECK(stream.good());
				std::ostringstream buffer;
				buffer << stream.rdbuf();
				showcaseSource = buffer.str();
			}
			std::vector<MaterialParamDecl> showcaseTable;
			std::string showcaseError;
			CHECK(World::ParseMaterialParams(showcaseSource, &showcaseTable, &showcaseError));
			const SurfaceCompileResult showcaseVulkan = MaterialSurfaceCompiler::CompileSurfaceWithParams(
				showcaseSource, showcaseTable, "shaders/examples/ShowcaseMaterial.slang",
				SurfaceShaderBackend::VulkanSpirV, { shadersRoot });
			if (!showcaseVulkan.Success)
				std::printf("World.ShaderPipeline: showcase compile error: %s\n", showcaseVulkan.RawToolOutput.c_str());
			CHECK(showcaseVulkan.Success);
			CHECK(showcaseVulkan.Artifact.Backend == "vulkan-spirv");
			CHECK(showcaseVulkan.Artifact.VertexStages.size() == 3);
			const SurfaceCompileResult showcaseOpenGl = MaterialSurfaceCompiler::CompileSurfaceWithParams(
				showcaseSource, showcaseTable, "shaders/examples/ShowcaseMaterial.slang",
				SurfaceShaderBackend::OpenGLSpirV, { shadersRoot });
			CHECK(showcaseOpenGl.Success);
			CHECK(showcaseOpenGl.Artifact.Backend == "opengl-spirv");
			CHECK(showcaseOpenGl.Artifact.VertexStages.size() == 3);
			CHECK(showcaseOpenGl.Artifact.Bytecode != showcaseVulkan.Artifact.Bytecode);
			for (const bool gl : { false, true })
			{
				const auto& artifact = gl ? showcaseOpenGl.Artifact : showcaseVulkan.Artifact;
				CheckRendererModule(artifact.Bytecode, gl, RendererStage::CustomPixel);
				CheckRendererModule(artifact.ShadowBytecode, gl, RendererStage::CustomShadow);
				const auto* solid = artifact.FindVertexStage("VSMain");
				const auto* skin = artifact.FindVertexStage("VSMainSkinned");
				CHECK(solid && skin);
				CheckRendererModule(solid->Bytecode, gl, RendererStage::CustomStatic);
				CheckRendererModule(skin->Bytecode, gl, RendererStage::CustomSkinned);
			}
			uint32_t showcaseGlVersion = 0;
			std::memcpy(&showcaseGlVersion, showcaseOpenGl.Artifact.Bytecode.data() + 4,
				sizeof(showcaseGlVersion));
			CHECK(showcaseGlVersion == 0x00010000u);
			std::printf("World.ShaderPipeline: MAT-FN1b showcase keys vulkan=%s gl=%s\n",
				showcaseVulkan.Artifact.CacheKey.c_str(), showcaseOpenGl.Artifact.CacheKey.c_str());

			const std::string libraryUserWithParam = "//! param Float PatternScale = 8 [1, 64]\n"
				"// 材质侧:include 材质函数库后直接调用\n"
				"#include \"lib/pattern_lib.slang\"\n"
				"// matfn1b user param " + runTag + "\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.BaseColor = MatFnPattern(surface.BaseColor, input.UV, PatternScale);\n"
				"    return surface;\n"
				"}\n";
			std::vector<MaterialParamDecl> libraryUserTable;
			std::string libraryTableError;
			CHECK(World::ParseMaterialParams(libraryUserWithParam, &libraryUserTable, &libraryTableError));
			CHECK(libraryUserTable.size() == 1);
			MaterialParamLayout libraryLayout;
			std::string layoutError;
			CHECK(World::BuildParamLayout(libraryUserWithParam, libraryUserTable,
				&libraryLayout, &layoutError, { includeRoot }));
			CHECK(libraryLayout.Fields.size() == 1);
			CHECK(libraryLayout.Fields[0].Name == "PatternScale");
			CHECK(libraryLayout.CbufferSize >= 16);
			CHECK(!World::BuildParamLayout(libraryUserWithParam, libraryUserTable,
				&libraryLayout, &layoutError, std::vector<std::filesystem::path>()));
			CHECK(!layoutError.empty());
			std::printf("World.ShaderPipeline: MAT-FN1b BuildParamLayout with roots ok "
				"(fields=%zu size=%u)\n", libraryLayout.Fields.size(), libraryLayout.CbufferSize);

			const std::filesystem::path copiedShaders = temp.path / "shaders-snapshot";
			const std::filesystem::path realLibraryPath = shadersRoot / "lib" / "pattern.slang";
			CHECK(std::filesystem::is_regular_file(realLibraryPath));
			std::string copiedLibrarySource;
			{
				std::ifstream stream(realLibraryPath, std::ios::binary);
				CHECK(stream.good());
				std::ostringstream buffer;
				buffer << stream.rdbuf();
				copiedLibrarySource = buffer.str();
			}
			CHECK(!copiedLibrarySource.empty());
			const std::filesystem::path copiedLibrary = copiedShaders / "lib" / "pattern.slang";
			WriteText(copiedLibrary, copiedLibrarySource);
			CHECK(std::filesystem::is_regular_file(copiedLibrary));
			const SurfaceCompileResult realLibraryBefore = MaterialSurfaceCompiler::CompileSurfaceWithParams(
				showcaseSource, showcaseTable, "matfn1b-real-library",
				SurfaceShaderBackend::VulkanSpirV, { copiedShaders });
			CHECK(realLibraryBefore.Success);
			const size_t parityStepAt = copiedLibrarySource.find("step(0.5, parity)");
			CHECK(parityStepAt != std::string::npos);
			copiedLibrarySource.replace(parityStepAt, std::string("step(0.5, parity)").size(),
				"step(0.55, parity)");
			WriteText(copiedLibrary, copiedLibrarySource);
			const SurfaceCompileResult realLibraryAfter = MaterialSurfaceCompiler::CompileSurfaceWithParams(
				showcaseSource, showcaseTable, "matfn1b-real-library",
				SurfaceShaderBackend::VulkanSpirV, { copiedShaders });
			CHECK(realLibraryAfter.Success);
			CHECK(!realLibraryAfter.CacheHit);
			CHECK(realLibraryAfter.Artifact.CacheKey != realLibraryBefore.Artifact.CacheKey);
			CHECK(realLibraryAfter.Artifact.Bytecode != realLibraryBefore.Artifact.Bytecode);
			std::printf("World.ShaderPipeline: MAT-FN1b real lib rebake before=%s after=%s\n",
				realLibraryBefore.Artifact.CacheKey.c_str(), realLibraryAfter.Artifact.CacheKey.c_str());
		}

		if (HasSlangc())
		{
			const std::filesystem::path thickShaderPath =
				std::filesystem::path(WLD_WORLD_DIR) / "assets" / "shaders" / "Renderer2D_ThickLine.slang";
			CHECK(std::filesystem::is_regular_file(thickShaderPath));

			const World::RendererAPI::API previousApi = World::Renderer::GetAPI();
			World::RendererAPI::SetAPI(World::RendererAPI::API::Vulkan);
			World::Rhi::ShaderStageSource vsStage;
			World::Rhi::ShaderStageSource psStage;
			std::string stageErr;
			CHECK(World::ShaderCompiler::TryCompileStage(
				World::Rhi::ShaderStage::Vertex, "assets/shaders/Renderer2D_ThickLine.slang",
				"VSMain", "vs_6_0", vsStage, &stageErr));
			CHECK(World::ShaderCompiler::TryCompileStage(
				World::Rhi::ShaderStage::Fragment, "assets/shaders/Renderer2D_ThickLine.slang",
				"PSMain", "ps_6_0", psStage, &stageErr));
			CHECK(SpirvLooksValid(vsStage.SpirV, nullptr));
			CHECK(SpirvLooksValid(psStage.SpirV, nullptr));
			World::RendererAPI::SetAPI(previousApi);

			const std::filesystem::path thickSrcDir = temp.path / "thick-src" / "shaders";
			const std::filesystem::path thickCookedDir = temp.path / "thick-cooked";
			std::filesystem::create_directories(thickSrcDir);
			std::filesystem::copy_file(thickShaderPath, thickSrcDir / "Renderer2D_ThickLine.slang",
				std::filesystem::copy_options::overwrite_existing);
			const World::ShaderCompiler::BakeResult thickBaked =
				World::ShaderCompiler::BakeDistributionTargets(thickSrcDir, thickCookedDir);
			CHECK(thickBaked.Shaders == 1);
			CHECK(thickBaked.Artifacts == 4);
			CHECK(thickBaked.Failed == 0);
			const std::filesystem::path thickOut = thickCookedDir / "shaders";
			for (const char* name : {
				"Renderer2D_ThickLine.VSMain.spv", "Renderer2D_ThickLine.VSMain.gl.spv",
				"Renderer2D_ThickLine.PSMain.spv", "Renderer2D_ThickLine.PSMain.gl.spv" })
			{
				const std::vector<uint8_t> spv = ReadFileBytes(thickOut / name);
				uint32_t ver = 0;
				CHECK(SpirvLooksValid(spv, &ver));
				if (std::string(name).find(".gl.spv") != std::string::npos)
				{
					CHECK(ver == 0x00010000u);
					CHECK(!SpirvHasSeparateSamplerType(spv));
				}
			}
			std::printf("World.ShaderPipeline: Renderer2D_ThickLine.slang Vulkan+GL SPIR-V ok\n");
		}

		if (HasSlangc())
		{
			using namespace World;
			// Compile Renderer3D_Solid.slang (with Unlit shadingModel == 4u) for both Vulkan and OpenGL SPIR-V
			const std::filesystem::path solidShaderPath =
				std::filesystem::path(WLD_WORLD_DIR) / "assets" / "shaders" / "Renderer3D_Solid.slang";
			CHECK(std::filesystem::is_regular_file(solidShaderPath));
			const std::filesystem::path solidSrcDir = temp.path / "solid-src" / "shaders";
			const std::filesystem::path solidCookedDir = temp.path / "solid-cooked";
			std::filesystem::create_directories(solidSrcDir);
			std::filesystem::copy_file(solidShaderPath, solidSrcDir / "Renderer3D_Solid.slang",
				std::filesystem::copy_options::overwrite_existing);
			const World::ShaderCompiler::BakeResult solidBaked =
				World::ShaderCompiler::BakeDistributionTargets(solidSrcDir, solidCookedDir);
			CHECK(solidBaked.Shaders == 1);
			CHECK(solidBaked.Failed == 0);
			const std::filesystem::path solidOut = solidCookedDir / "shaders";
			for (const char* name : {
				"Renderer3D_Solid.VSMain.spv", "Renderer3D_Solid.VSMain.gl.spv",
				"Renderer3D_Solid.PSCloth.spv", "Renderer3D_Solid.PSCloth.gl.spv",
				"Renderer3D_Solid.PSMain.spv", "Renderer3D_Solid.PSMain.gl.spv" })
			{
				const std::vector<uint8_t> spv = ReadFileBytes(solidOut / name);
				uint32_t ver = 0;
				CHECK(SpirvLooksValid(spv, &ver));
				if (std::string(name).find(".gl.spv") != std::string::npos)
				{
					CHECK(ver == 0x00010000u);
					CHECK(!SpirvHasSeparateSamplerType(spv));
				}
			}

			// Verify shipped project-template material_shader.slang fixes UV1 switching and compiles cleanly
			for (const char* tplShaderPath : {
				"templates/project-empty/assets/shaders/material_shader.slang",
				"templates/project-example/assets/shaders/material_shader.slang" })
			{
				std::ifstream tStream(tplShaderPath, std::ios::binary);
				CHECK(tStream.is_open());
				const std::string tSource((std::istreambuf_iterator<char>(tStream)),
					std::istreambuf_iterator<char>());
				CHECK(tSource.find("input.UV1") != std::string::npos);
				std::vector<MaterialParamDecl> tParams;
				std::string parseErr;
				CHECK(World::ParseMaterialParams(tSource, &tParams, &parseErr));
				for (SurfaceShaderBackend backend : { SurfaceShaderBackend::VulkanSpirV, SurfaceShaderBackend::OpenGLSpirV })
				{
					const SurfaceCompileResult comp = MaterialSurfaceCompiler::CompileSurfaceWithParams(
						tSource, tParams, "tpl-project-shader", backend);
					CHECK(comp.Success);
					CHECK(!comp.Artifact.Bytecode.empty());
				}
			}

			// Compile all new starter surface shader patterns (PBR maps, Masked foliage, Unlit rim glow) on both backends
			const char* kSurfaceStarters[] = {
				R"(
//! param Color     baseColor      = 1, 1, 1, 1 group("Surface") label("Base Color")
//! param Float     metallic       = 0.0 [0,1] group("Surface") label("Metallic")
//! param Float     roughness      = 0.45 [0.04,1] group("Surface") label("Roughness")
//! param Color     emissiveColor  = 0, 0, 0, 1 group("Emissive") label("Emissive Color")
//! param Float     emissivePower  = 0.0 [0,10] unit("x") group("Emissive") label("Emissive Power")
//! param Texture2D albedo         = "" group("Maps") label("Albedo")
//! param Texture2D normalMap      = "" group("Maps") label("Normal Map")
//! param Bool      useNormalMap   = false group("Maps") label("Use Normal Map")
//! param Float     normalStrength = 1.0 [0,2] group("Maps") label("Normal Strength")
//! param Vec2      uvScale        = 1, 1 group("Maps") label("UV Scale")
//! param Int       uvChannel      = 0 [0,1] group("Maps") label("UV Channel")
Surface Evaluate(MaterialInputs input)
{
    Surface surface = MakeDefaultSurface();
    float2 uv = ((uvChannel == 1) ? input.UV1 : input.UV) * uvScale;
    float4 texel = albedo.Sample(uv);
    surface.BaseColor = baseColor.rgb * texel.rgb;
    surface.Opacity = baseColor.a * texel.a;
    surface.Metallic = metallic;
    surface.Roughness = roughness;
    if (useNormalMap)
    {
        float3 sampledN = normalMap.Sample(uv).xyz * 2.0f - 1.0f;
        float3 tangentN = lerp(float3(0.0f, 0.0f, 1.0f), sampledN, saturate(normalStrength));
        surface.Normal = normalize(tangentN);
    }
    surface.Emissive = emissiveColor.rgb * emissivePower;
    return surface;
}
)",
				R"(
//! param Color     baseColor  = 1, 1, 1, 1 group("Surface") label("Base Color")
//! param Float     roughness  = 0.65 [0.04,1] group("Surface") label("Roughness")
//! param Float     subsurface = 0.35 [0,1] group("Subsurface") label("Subsurface")
//! param Color     sssTint    = 0.55, 0.82, 0.30, 1 group("Subsurface") label("Subsurface Tint")
//! param Texture2D albedo     = "" group("Maps") label("Albedo / Alpha")
//! param Vec2      uvScale    = 1, 1 group("Maps") label("UV Scale")
Surface Evaluate(MaterialInputs input)
{
    Surface surface = MakeDefaultSurface();
    float2 uv = input.UV * uvScale;
    float4 texel = albedo.Sample(uv);
    surface.BaseColor = baseColor.rgb * texel.rgb * input.VertexColor.rgb;
    surface.Opacity = baseColor.a * texel.a * input.VertexColor.a;
    surface.Roughness = roughness;
    surface.Subsurface = subsurface;
    surface.SubsurfaceColor = sssTint.rgb;
    return surface;
}
)",
				R"(
//! param Color     baseColor     = 0.15, 0.65, 1.0, 1 group("Surface") label("Base Color")
//! param Color     rimColor      = 0.45, 0.90, 1.0, 1 group("Rim") label("Rim Color")
//! param Float     rimPower      = 3.0 [0.5,8] group("Rim") label("Rim Power")
//! param Float     emissivePower = 1.5 [0,10] unit("x") group("Rim") label("Emissive Power")
//! param Float     opacity       = 0.85 [0,1] group("Surface") label("Opacity")
//! param Texture2D albedo        = "" group("Maps") label("Albedo")
Surface Evaluate(MaterialInputs input)
{
    Surface surface = MakeDefaultSurface();
    float4 texel = albedo.Sample(input.UV);
    float3 viewVec = u_CameraPositionAO.xyz - input.WorldPosition;
    float3 viewDir = dot(viewVec, viewVec) > 1e-8f ? normalize(viewVec) : float3(0.0f, 0.0f, 1.0f);
    float3 worldN = dot(input.WorldNormal, input.WorldNormal) > 1e-8f ? normalize(input.WorldNormal) : float3(0.0f, 1.0f, 0.0f);
    float fresnel = pow(1.0f - saturate(abs(dot(worldN, viewDir))), rimPower);
    surface.BaseColor = baseColor.rgb * texel.rgb;
    surface.Emissive = rimColor.rgb * (fresnel * emissivePower);
    surface.Opacity = saturate(opacity * texel.a);
    return surface;
}
)"
			};
			int starterIdx = 0;
			for (const char* starterSrc : kSurfaceStarters)
			{
				std::vector<MaterialParamDecl> sParams;
				std::string sParseErr;
				CHECK(World::ParseMaterialParams(starterSrc, &sParams, &sParseErr));
				const std::string permKey = "starter-tpl-" + std::to_string(starterIdx++);
				for (SurfaceShaderBackend backend : { SurfaceShaderBackend::VulkanSpirV, SurfaceShaderBackend::OpenGLSpirV })
				{
					const SurfaceCompileResult comp = MaterialSurfaceCompiler::CompileSurfaceWithParams(
						starterSrc, sParams, permKey, backend);
					CHECK(comp.Success);
					CHECK(!comp.Artifact.Bytecode.empty());
					CheckRendererModule(comp.Artifact.ShadowBytecode, backend == SurfaceShaderBackend::OpenGLSpirV,
						RendererStage::TexturedShadow);
					if (backend == SurfaceShaderBackend::OpenGLSpirV)
						CHECK(!SpirvHasSeparateSamplerType(comp.Artifact.Bytecode));
				}
			}

			// Verify generated wrapper includes Unlit GBuffer sentinel (-1.0f)
			const std::string wrapped = MaterialSurfaceCompiler::WrapSurfaceSource(
				MaterialSurfaceCompiler::DefaultSurfaceFunctionSource(), SurfaceShaderBackend::VulkanSpirV);
			CHECK(wrapped.find("shadingModel == 4u") != std::string::npos);
			CHECK(wrapped.find("float4(0.0f, 0.0f, 0.0f, -1.0f)") != std::string::npos);
			std::printf("World.ShaderPipeline: Renderer3D_Solid + starter .slang templates Vulkan+GL ok\n");
		}

		std::printf("World.ShaderPipeline: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.ShaderPipeline: FAILED: %s\n", error.what());
		return 1;
	}
}
