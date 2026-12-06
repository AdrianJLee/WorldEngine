#pragma once

#include "World/Core/Export.h"
#include "World/RHI/Rhi.h"
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class Scene;

	constexpr uint32_t kMaxMeshletVertices = 64;
	constexpr uint32_t kMaxMeshletTriangles = 126;

	struct Meshlet
	{
		uint32_t VertexOffset { 0 };
		uint32_t TriangleOffset { 0 };
		uint32_t VertexCount { 0 };
		uint32_t TriangleCount { 0 };

		glm::vec3 BoundingCenter { 0.0f };
		float BoundingRadius { 0.0f };
		glm::vec3 ConeAxis { 0.0f, 1.0f, 0.0f };
		float ConeCutoff { 1.0f }; // min cos(angle) between face normals and ConeAxis
	};

	// std430 GPU Meshlet cluster descriptor matching Engine/assets/shaders/MeshletCull.slang (48 bytes)
	struct GpuMeshlet
	{
		glm::vec4 BoundingSphere { 0.0f }; // xyz=local center, w=local radius
		glm::vec4 NormalCone { 0.0f, 1.0f, 0.0f, 1.0f }; // xyz=axis, w=sin(halfAngle) (>=1 disables backface cull)
		glm::uvec4 Ranges { 0u }; // x=indexOffset, y=indexCount, z=vertexOffset, w=vertexCount
	};
	static_assert(sizeof(GpuMeshlet) == 48, "GpuMeshlet must be 48 bytes (std430 SSBO parity)");
	static_assert(offsetof(GpuMeshlet, BoundingSphere) == 0, "GpuMeshlet.BoundingSphere at 0");
	static_assert(offsetof(GpuMeshlet, NormalCone) == 16, "GpuMeshlet.NormalCone at 16");
	static_assert(offsetof(GpuMeshlet, Ranges) == 32, "GpuMeshlet.Ranges at 32");

	struct MeshletCullStats
	{
		uint32_t TotalClusters = 0;
		uint32_t VisibleClusters = 0;
		uint32_t FrustumCulledClusters = 0;
		uint32_t ConeCulledClusters = 0;
		uint32_t HiZCulledClusters = 0;
	};

	struct DrawIndexedIndirectCommand
	{
		uint32_t IndexCount { 0u };
		uint32_t InstanceCount { 0u };
		uint32_t FirstIndex { 0u };
		int32_t  VertexOffset { 0 };
		uint32_t FirstInstance { 0u };
	};
	static_assert(sizeof(DrawIndexedIndirectCommand) == 20, "DrawIndexedIndirectCommand must be 20 bytes");
	static_assert(offsetof(DrawIndexedIndirectCommand, IndexCount) == 0, "DrawIndexedIndirectCommand.IndexCount at 0");
	static_assert(offsetof(DrawIndexedIndirectCommand, InstanceCount) == 4, "DrawIndexedIndirectCommand.InstanceCount at 4");
	static_assert(offsetof(DrawIndexedIndirectCommand, FirstIndex) == 8, "DrawIndexedIndirectCommand.FirstIndex at 8");
	static_assert(offsetof(DrawIndexedIndirectCommand, VertexOffset) == 12, "DrawIndexedIndirectCommand.VertexOffset at 12");
	static_assert(offsetof(DrawIndexedIndirectCommand, FirstInstance) == 16, "DrawIndexedIndirectCommand.FirstInstance at 16");

	class WLD_API MeshletBuilder
	{
	public:
		static void BuildMeshlets(
			const std::vector<glm::vec3>& inVertices,
			const std::vector<uint32_t>& inIndices,
			std::vector<Meshlet>& outMeshlets,
			std::vector<uint32_t>& outMeshletVertices,
			std::vector<uint8_t>& outMeshletTriangles,
			uint32_t maxVertices = kMaxMeshletVertices,
			uint32_t maxTriangles = kMaxMeshletTriangles);

		static void BuildGpuMeshlets(
			const std::vector<glm::vec3>& inVertices,
			const std::vector<uint32_t>& inIndices,
			std::vector<GpuMeshlet>& outGpuMeshlets,
			std::vector<uint32_t>& outClusteredIndices,
			uint32_t maxVertices = kMaxMeshletVertices,
			uint32_t maxTriangles = kMaxMeshletTriangles);

		static MeshletCullStats CullMeshletsCpu(
			const std::vector<GpuMeshlet>& meshlets,
			const glm::mat4& modelMatrix,
			const glm::vec4 frustumPlanes[6],
			const glm::vec3& cameraWorldPos,
			std::vector<uint32_t>& outVisibleIndices,
			bool enableFrustumCull = true,
			bool enableConeCull = true);

		static void BuildIndirectCommandsCpu(
			const std::vector<GpuMeshlet>& meshlets,
			const glm::mat4& modelMatrix,
			const glm::vec4 frustumPlanes[6],
			const glm::vec3& cameraWorldPos,
			std::vector<DrawIndexedIndirectCommand>& outCommands,
			MeshletCullStats* outStats = nullptr,
			bool enableFrustumCull = true,
			bool enableConeCull = true);

		static glm::vec4 GetMeshletDebugColor(uint32_t meshletIndex);

		struct CachedGpuMeshlets
		{
			std::vector<GpuMeshlet> Clusters;
			std::vector<uint32_t> ClusteredIndices;
			uint32_t VertexCount = 0;
			uint32_t TriangleCount = 0;
		};

		static std::shared_ptr<const CachedGpuMeshlets> GetOrBuildCachedGpuMeshlets(
			const std::string& cacheKey,
			const std::vector<glm::vec3>& inVertices,
			const std::vector<uint32_t>& inIndices,
			uint32_t maxVertices = kMaxMeshletVertices,
			uint32_t maxTriangles = kMaxMeshletTriangles);

		static std::shared_ptr<const CachedGpuMeshlets> FindCachedGpuMeshlets(
			const std::string& cacheKey,
			uint32_t maxVertices = kMaxMeshletVertices,
			uint32_t maxTriangles = kMaxMeshletTriangles);

		static void ClearCachedGpuMeshlets();

		static MeshletCullStats EvaluateSceneMeshlets(
			Scene& scene,
			const glm::vec4 frustumPlanes[6],
			const glm::vec3& cameraWorldPos);

		static MeshletCullStats EvaluateSceneMeshletsEx(
			Scene& scene,
			const glm::vec4 frustumPlanes[6],
			const glm::vec3& cameraWorldPos,
			bool skipGpuCulledEntities);
	};

	class WLD_API GpuMeshletCuller
	{
	public:
		static constexpr uint32_t kFrameSlots = 3u;
		static constexpr uint32_t kMaxDispatchesPerFrame = 64u;

		bool Init(const Rhi::Handle<Rhi::Device>& device);
		void Shutdown();
		bool IsReady() const { return m_Pipeline != nullptr; }
		void BeginFrame(uint32_t frameSlot) { m_FrameSlot = frameSlot % kFrameSlots; m_DispatchCursor = 0u; }

		bool Dispatch(
			const Rhi::Handle<Rhi::CommandBuffer>& cmd,
			const Rhi::Handle<Rhi::Buffer>& meshletSsbo,
			uint32_t meshletCount,
			const glm::mat4& modelMatrix,
			const glm::vec4 frustumPlanes[6],
			const glm::vec3& cameraWorldPos,
			const Rhi::Handle<Rhi::Buffer>& outVisibleIndicesSsbo,
			const Rhi::Handle<Rhi::Buffer>& outStatsSsbo,
			const Rhi::Handle<Rhi::Buffer>& outIndirectArgsSsbo,
			const glm::mat4& viewProj,
			const Rhi::Handle<Rhi::Texture>& hiZTexture,
			uint32_t hiZWidth,
			uint32_t hiZHeight,
			bool enableFrustumCull = true,
			bool enableConeCull = true,
			bool enableHiZCull = true,
			bool isOpenGLDepth = false);

	private:
		Rhi::Handle<Rhi::Device> m_Device;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_Layout;
		Rhi::Handle<Rhi::Pipeline> m_Pipeline;
		Rhi::Handle<Rhi::Sampler> m_HiZSampler;
		Rhi::Handle<Rhi::Texture> m_DummyHiZTexture;
		Rhi::Handle<Rhi::Buffer> m_DummyIndirectBuffer;
		Rhi::Handle<Rhi::Buffer> m_UniformBuffers[kFrameSlots][kMaxDispatchesPerFrame];
		Rhi::Handle<Rhi::DescriptorSet> m_DescriptorSets[kFrameSlots][kMaxDispatchesPerFrame];
		uint32_t m_FrameSlot = 0u;
		uint32_t m_DispatchCursor = 0u;
	};
}
