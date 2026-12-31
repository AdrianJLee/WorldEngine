#pragma once


#include "World/RHI/Rhi.h"
#include "World/Renderer/MaterialParams.h"
#include "World/Renderer/Mesh.h"

#include <cstdint>
#include <string>

namespace World
{
	// Check stage, entry and attachment locations before admitting cached
	// or packaged modules to the driver. GL specializes the entry "main".
	bool MatchesSurfaceFragment(const std::vector<uint8_t>& bytes, bool gl, bool shadow);

	enum class SurfacePipelineVariant : uint8_t
	{
		Solid = 0,
		Transparent = 1,
		Instanced = 2,
		Skinned = 3,
		Additive = 4,
		SkinnedTransparent = 5,
		SkinnedAdditive = 6,
		Shadow = 7,
		SkinnedShadow = 8,
		Count = 9,
	};

	constexpr size_t kSurfacePipelineVariantCount = static_cast<size_t>(SurfacePipelineVariant::Count);

	struct SurfacePipelineEnvironment
	{
		bool Valid = false;
		Rhi::Handle<Rhi::RenderPass> RenderPass;
		Rhi::Handle<Rhi::RenderPass> ShadowPass;
		Rhi::Handle<Rhi::DescriptorSetLayout> GlobalLayout;
		Rhi::Handle<Rhi::DescriptorSetLayout> ObjectLayout;
		Rhi::Handle<Rhi::DescriptorSetLayout> SurfaceMaterialLayout;
		MeshVertexLayout SolidLayout;
		MeshVertexLayout InstancedLayout;
		MeshVertexLayout SkinnedLayout;
		Rhi::SampleCount Samples = Rhi::SampleCount::Count1;
		Rhi::FrontFace Front = Rhi::FrontFace::CounterClockwise;
	};

	void RegisterSurfacePipelineEnvironment(const SurfacePipelineEnvironment& environment);
	void ClearSurfacePipelineEnvironment();

	size_t SurfacePublishedVersion(const std::string& key);
	bool FetchSurfacePipeline(const std::string& key, SurfacePipelineVariant variant,
		Rhi::Handle<Rhi::Pipeline>* out, bool doubleSided = false);
	bool FetchSurfaceParamLayout(const std::string& key, MaterialParamLayout* out);
}
