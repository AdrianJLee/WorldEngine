#include "wldpch.h"
#include "World/Renderer/MeshletBuilder.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/StringPool.h"
#include "World/Level/WhiteboxBuilder.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include <unordered_map>
#include "World/Renderer/ShaderUtils.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace World
{
	void MeshletBuilder::BuildMeshlets(
		const std::vector<glm::vec3>& inVertices,
		const std::vector<uint32_t>& inIndices,
		std::vector<Meshlet>& outMeshlets,
		std::vector<uint32_t>& outMeshletVertices,
		std::vector<uint8_t>& outMeshletTriangles,
		uint32_t maxVertices,
		uint32_t maxTriangles)
	{
		outMeshlets.clear();
		outMeshletVertices.clear();
		outMeshletTriangles.clear();

		const size_t totalTriangles = inIndices.size() / 3;
		if (totalTriangles == 0 || inVertices.empty())
			return;

		const uint32_t maxV = std::clamp(maxVertices, 8u, kMaxMeshletVertices);
		const uint32_t maxT = std::clamp(maxTriangles, 4u, kMaxMeshletTriangles);

		// Precompute per-triangle centroid, unit face normal, and vertex->triangle CSR adjacency
		std::vector<glm::vec3> triCenters(totalTriangles, glm::vec3(0.0f));
		std::vector<glm::vec3> triNormals(totalTriangles, glm::vec3(0.0f, 1.0f, 0.0f));
		std::vector<uint32_t> vertTriCount(inVertices.size(), 0u);
		for (size_t t = 0; t < totalTriangles; ++t)
		{
			const uint32_t i0 = inIndices[t * 3 + 0];
			const uint32_t i1 = inIndices[t * 3 + 1];
			const uint32_t i2 = inIndices[t * 3 + 2];
			if (i0 >= inVertices.size() || i1 >= inVertices.size() || i2 >= inVertices.size())
				continue;
			const glm::vec3& p0 = inVertices[i0];
			const glm::vec3& p1 = inVertices[i1];
			const glm::vec3& p2 = inVertices[i2];
			triCenters[t] = (p0 + p1 + p2) * (1.0f / 3.0f);
			const glm::vec3 fn = glm::cross(p1 - p0, p2 - p0);
			const float fnLen = glm::length(fn);
			triNormals[t] = fnLen > 1e-6f ? (fn / fnLen) : glm::vec3(0.0f, 1.0f, 0.0f);
			++vertTriCount[i0];
			++vertTriCount[i1];
			++vertTriCount[i2];
		}

		std::vector<uint32_t> vertTriOffset(inVertices.size() + 1u, 0u);
		for (size_t v = 0; v < inVertices.size(); ++v)
			vertTriOffset[v + 1u] = vertTriOffset[v] + vertTriCount[v];
		std::vector<uint32_t> vertTris(vertTriOffset.back(), 0u);
		std::vector<uint32_t> writeCursor = vertTriOffset;
		for (size_t t = 0; t < totalTriangles; ++t)
		{
			const uint32_t i0 = inIndices[t * 3 + 0];
			const uint32_t i1 = inIndices[t * 3 + 1];
			const uint32_t i2 = inIndices[t * 3 + 2];
			if (i0 >= inVertices.size() || i1 >= inVertices.size() || i2 >= inVertices.size())
				continue;
			vertTris[writeCursor[i0]++] = static_cast<uint32_t>(t);
			vertTris[writeCursor[i1]++] = static_cast<uint32_t>(t);
			vertTris[writeCursor[i2]++] = static_cast<uint32_t>(t);
		}

		std::vector<uint8_t> emitted(totalTriangles, 0u);
		std::vector<int32_t> vertInCluster(inVertices.size(), -1);
		std::vector<uint32_t> currentVerts;
		std::vector<uint8_t> currentTris;
		std::vector<uint32_t> frontier;
		std::vector<uint8_t> inFrontier(totalTriangles, 0u);
		currentVerts.reserve(maxV);
		currentTris.reserve(maxT * 3u);

		Meshlet currentMeshlet;
		currentMeshlet.VertexOffset = 0;
		currentMeshlet.TriangleOffset = 0;

		auto FlushMeshlet = [&]()
		{
			if (currentTris.empty())
				return;

			currentMeshlet.VertexCount = static_cast<uint32_t>(currentVerts.size());
			currentMeshlet.TriangleCount = static_cast<uint32_t>(currentTris.size() / 3u);

			glm::vec3 center(0.0f);
			for (uint32_t vi : currentVerts)
				center += inVertices[vi];
			if (!currentVerts.empty())
				center /= static_cast<float>(currentVerts.size());

			float radius = 0.0f;
			for (uint32_t vi : currentVerts)
				radius = std::max(radius, glm::distance(inVertices[vi], center));
			currentMeshlet.BoundingCenter = center;
			currentMeshlet.BoundingRadius = radius;

			glm::vec3 avgNormal(0.0f);
			for (size_t t = 0; t < currentTris.size(); t += 3u)
			{
				const glm::vec3& v0 = inVertices[currentVerts[currentTris[t]]];
				const glm::vec3& v1 = inVertices[currentVerts[currentTris[t + 1u]]];
				const glm::vec3& v2 = inVertices[currentVerts[currentTris[t + 2u]]];
				const glm::vec3 fn = glm::cross(v1 - v0, v2 - v0);
				const float len = glm::length(fn);
				if (len > 1e-6f)
					avgNormal += fn / len;
			}
			const float avgLen = glm::length(avgNormal);
			currentMeshlet.ConeAxis = (avgLen > 1e-6f) ? (avgNormal / avgLen) : glm::vec3(0.0f, 1.0f, 0.0f);

			float minCos = 1.0f;
			for (size_t t = 0; t < currentTris.size(); t += 3u)
			{
				const glm::vec3& v0 = inVertices[currentVerts[currentTris[t]]];
				const glm::vec3& v1 = inVertices[currentVerts[currentTris[t + 1u]]];
				const glm::vec3& v2 = inVertices[currentVerts[currentTris[t + 2u]]];
				const glm::vec3 fn = glm::cross(v1 - v0, v2 - v0);
				const float len = glm::length(fn);
				if (len > 1e-6f)
					minCos = std::min(minCos, glm::dot(fn / len, currentMeshlet.ConeAxis));
			}
			currentMeshlet.ConeCutoff = std::clamp(minCos, -1.0f, 1.0f);

			outMeshlets.push_back(currentMeshlet);
			currentMeshlet.VertexOffset += static_cast<uint32_t>(currentVerts.size());
			currentMeshlet.TriangleOffset += static_cast<uint32_t>(currentTris.size());

			for (uint32_t vi : currentVerts)
				vertInCluster[vi] = -1;
			for (uint32_t ft : frontier)
				inFrontier[ft] = 0u;
			currentVerts.clear();
			currentTris.clear();
			frontier.clear();
		};

		size_t seedCursor = 0;
		size_t emittedCount = 0;
		while (emittedCount < totalTriangles)
		{
			while (seedCursor < totalTriangles && emitted[seedCursor])
				++seedCursor;
			if (seedCursor >= totalTriangles)
				break;

			glm::vec3 clusterCenterSum(0.0f);
			glm::vec3 clusterNormalSum(0.0f);
			uint32_t clusterTriCount = 0;

			auto addTriangle = [&](uint32_t triIdx)
			{
				emitted[triIdx] = 1u;
				++emittedCount;
				const uint32_t idx[3] = {
					inIndices[triIdx * 3u + 0u],
					inIndices[triIdx * 3u + 1u],
					inIndices[triIdx * 3u + 2u]
				};
				for (int k = 0; k < 3; ++k)
				{
					const uint32_t gv = idx[k];
					if (vertInCluster[gv] < 0)
					{
						const uint8_t lv = static_cast<uint8_t>(currentVerts.size());
						vertInCluster[gv] = static_cast<int32_t>(lv);
						currentVerts.push_back(gv);
						outMeshletVertices.push_back(gv);
						for (uint32_t a = vertTriOffset[gv]; a < vertTriOffset[gv + 1u]; ++a)
						{
							const uint32_t nb = vertTris[a];
							if (!emitted[nb] && !inFrontier[nb])
							{
								inFrontier[nb] = 1u;
								frontier.push_back(nb);
							}
						}
					}
					const uint8_t lv = static_cast<uint8_t>(vertInCluster[gv]);
					currentTris.push_back(lv);
					outMeshletTriangles.push_back(lv);
				}
				clusterCenterSum += triCenters[triIdx];
				clusterNormalSum += triNormals[triIdx];
				++clusterTriCount;
			};

			addTriangle(static_cast<uint32_t>(seedCursor));

			while (clusterTriCount < maxT && !frontier.empty())
			{
				const glm::vec3 curCenter = clusterCenterSum / static_cast<float>(clusterTriCount);
				const float nLen = glm::length(clusterNormalSum);
				const glm::vec3 curNormal = nLen > 1e-6f ? (clusterNormalSum / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);

				int32_t bestFrontierSlot = -1;
				float bestScore = -1e30f;
				const size_t frontierCount = frontier.size();
				const uint32_t* pFrontier = frontier.data();
				const uint32_t* pIndices = inIndices.data();
				const uint8_t* pEmitted = emitted.data();
				const int32_t* pVertInCluster = vertInCluster.data();
				const glm::vec3* pNormals = triNormals.data();
				const glm::vec3* pCenters = triCenters.data();
				const size_t curVertSize = currentVerts.size();

				for (size_t fi = 0; fi < frontierCount; ++fi)
				{
					const uint32_t cand = pFrontier[fi];
					if (pEmitted[cand]) continue;
					const size_t baseIdx = static_cast<size_t>(cand) * 3u;
					const uint32_t c0 = pIndices[baseIdx + 0u];
					const uint32_t c1 = pIndices[baseIdx + 1u];
					const uint32_t c2 = pIndices[baseIdx + 2u];
					uint32_t extraV = 0u;
					if (pVertInCluster[c0] < 0) ++extraV;
					if (pVertInCluster[c1] < 0) ++extraV;
					if (pVertInCluster[c2] < 0) ++extraV;
					if (curVertSize + extraV > maxV)
						continue;

					const glm::vec3& candN = pNormals[cand];
					const float normalDot = candN.x * curNormal.x + candN.y * curNormal.y + candN.z * curNormal.z;
					// Keep normal cone tight for hardware backface culling (~60 deg cone threshold once patch forms)
					if (clusterTriCount >= 4u && normalDot < 0.35f)
						continue;

					const uint32_t sharedV = 3u - extraV;
					const glm::vec3& candC = pCenters[cand];
					const float dx = candC.x - curCenter.x;
					const float dy = candC.y - curCenter.y;
					const float dz = candC.z - curCenter.z;
					const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
					const float score = static_cast<float>(sharedV) * 2.5f + normalDot * 3.0f - dist * 1.5f;
					if (score > bestScore)
					{
						bestScore = score;
						bestFrontierSlot = static_cast<int32_t>(fi);
					}
				}

				if (bestFrontierSlot < 0)
					break;

				const uint32_t chosen = frontier[static_cast<size_t>(bestFrontierSlot)];
				frontier[static_cast<size_t>(bestFrontierSlot)] = frontier.back();
				frontier.pop_back();
				inFrontier[chosen] = 0u;
				addTriangle(chosen);
			}

			FlushMeshlet();
		}
	}

	glm::vec4 MeshletBuilder::GetMeshletDebugColor(uint32_t meshletIndex)
	{
		constexpr float kGoldenRatioConjugate = 0.618033988749895f;
		float h = std::fmod(static_cast<float>(meshletIndex) * kGoldenRatioConjugate, 1.0f);
		if (h < 0.0f)
			h += 1.0f;

		float s = 0.85f + 0.10f * std::sin(static_cast<float>(meshletIndex) * 0.7f);
		s = std::clamp(s, 0.7f, 1.0f);
		float v = 0.90f + 0.08f * std::cos(static_cast<float>(meshletIndex) * 1.3f);
		v = std::clamp(v, 0.75f, 1.0f);

		float c = v * s;
		float hPrime = h * 6.0f;
		float x = c * (1.0f - std::abs(std::fmod(hPrime, 2.0f) - 1.0f));
		float m = v - c;

		float r = 0.0f, g = 0.0f, b = 0.0f;
		int sector = static_cast<int>(hPrime) % 6;
		switch (sector)
		{
		case 0: r = c; g = x; b = 0.0f; break;
		case 1: r = x; g = c; b = 0.0f; break;
		case 2: r = 0.0f; g = c; b = x; break;
		case 3: r = 0.0f; g = x; b = c; break;
		case 4: r = x; g = 0.0f; b = c; break;
		case 5: default: r = c; g = 0.0f; b = x; break;
		}

		return glm::vec4(
			std::clamp(r + m, 0.0f, 1.0f),
			std::clamp(g + m, 0.0f, 1.0f),
			std::clamp(b + m, 0.0f, 1.0f),
			1.0f);
	}

	void MeshletBuilder::BuildGpuMeshlets(
		const std::vector<glm::vec3>& inVertices,
		const std::vector<uint32_t>& inIndices,
		std::vector<GpuMeshlet>& outGpuMeshlets,
		std::vector<uint32_t>& outClusteredIndices,
		uint32_t maxVertices,
		uint32_t maxTriangles)
	{
		outGpuMeshlets.clear();
		outClusteredIndices.clear();
		std::vector<Meshlet> meshlets;
		std::vector<uint32_t> mVerts;
		std::vector<uint8_t> mTris;
		BuildMeshlets(inVertices, inIndices, meshlets, mVerts, mTris, maxVertices, maxTriangles);
		outGpuMeshlets.reserve(meshlets.size());
		outClusteredIndices.reserve(inIndices.size());

		for (const Meshlet& m : meshlets)
		{
			const uint32_t idxStart = static_cast<uint32_t>(outClusteredIndices.size());
			const uint32_t idxCount = m.TriangleCount * 3u;
			for (uint32_t i = 0; i < idxCount; ++i)
			{
				const uint8_t localV = mTris[m.TriangleOffset + i];
				outClusteredIndices.push_back(mVerts[m.VertexOffset + localV]);
			}
			// Exact backface cone sin(halfAngle): if minCos <= 0 (spans > 90 deg), disable backface culling (>= 1.0)
			float sinHalfAngle = 1.0f;
			if (m.ConeCutoff > 1e-4f)
			{
				const float c = std::clamp(m.ConeCutoff, 0.0f, 1.0f);
				sinHalfAngle = std::sqrt(std::max(0.0f, 1.0f - c * c));
			}
			GpuMeshlet gm;
			gm.BoundingSphere = glm::vec4(m.BoundingCenter, m.BoundingRadius);
			gm.NormalCone = glm::vec4(m.ConeAxis, sinHalfAngle);
			gm.Ranges = glm::uvec4(idxStart, idxCount, m.VertexOffset, m.VertexCount);
			outGpuMeshlets.push_back(gm);
		}
	}

	MeshletCullStats MeshletBuilder::CullMeshletsCpu(
		const std::vector<GpuMeshlet>& meshlets,
		const glm::mat4& modelMatrix,
		const glm::vec4 frustumPlanes[6],
		const glm::vec3& cameraWorldPos,
		std::vector<uint32_t>& outVisibleIndices,
		bool enableFrustumCull,
		bool enableConeCull)
	{
		outVisibleIndices.clear();
		outVisibleIndices.reserve(meshlets.size());
		MeshletCullStats stats;
		stats.TotalClusters = static_cast<uint32_t>(meshlets.size());

		const float sx = glm::length(glm::vec3(modelMatrix[0]));
		const float sy = glm::length(glm::vec3(modelMatrix[1]));
		const float sz = glm::length(glm::vec3(modelMatrix[2]));
		const float maxScale = std::max({ sx, sy, sz, 1e-4f });
		const glm::mat3 rotScale(modelMatrix);

		for (uint32_t idx = 0; idx < stats.TotalClusters; ++idx)
		{
			const GpuMeshlet& m = meshlets[idx];
			const glm::vec3 worldCenter = glm::vec3(modelMatrix * glm::vec4(glm::vec3(m.BoundingSphere), 1.0f));
			const float worldRadius = m.BoundingSphere.w * maxScale;

			if (enableFrustumCull && frustumPlanes)
			{
				bool outside = false;
				for (int p = 0; p < 6; ++p)
				{
					if (glm::dot(glm::vec3(frustumPlanes[p]), worldCenter) + frustumPlanes[p].w < -worldRadius)
					{
						outside = true;
						break;
					}
				}
				if (outside)
				{
					++stats.FrustumCulledClusters;
					continue;
				}
			}

			if (enableConeCull && m.NormalCone.w < 0.999f)
			{
				const glm::vec3 axisRaw = rotScale * glm::vec3(m.NormalCone);
				const float axisLen = glm::length(axisRaw);
				if (axisLen > 1e-6f)
				{
					const glm::vec3 worldAxis = axisRaw / axisLen;
					const glm::vec3 camToCenter = worldCenter - cameraWorldPos;
					const float dist = glm::length(camToCenter);
					if (glm::dot(camToCenter, worldAxis) >= m.NormalCone.w * dist + worldRadius)
					{
						++stats.ConeCulledClusters;
						continue;
					}
				}
			}

			++stats.VisibleClusters;
			outVisibleIndices.push_back(idx);
		}
		return stats;
	}

	void MeshletBuilder::BuildIndirectCommandsCpu(
		const std::vector<GpuMeshlet>& meshlets,
		const glm::mat4& modelMatrix,
		const glm::vec4 frustumPlanes[6],
		const glm::vec3& cameraWorldPos,
		std::vector<DrawIndexedIndirectCommand>& outCommands,
		MeshletCullStats* outStats,
		bool enableFrustumCull,
		bool enableConeCull)
	{
		outCommands.resize(meshlets.size());
		std::vector<uint32_t> visibleIndices;
		const MeshletCullStats stats = CullMeshletsCpu(
			meshlets, modelMatrix, frustumPlanes, cameraWorldPos,
			visibleIndices, enableFrustumCull, enableConeCull);
		if (outStats)
			*outStats = stats;

		std::vector<uint8_t> visibleMask(meshlets.size(), 0u);
		for (uint32_t visIdx : visibleIndices)
		{
			if (visIdx < visibleMask.size())
				visibleMask[visIdx] = 1u;
		}

		for (size_t i = 0; i < meshlets.size(); ++i)
		{
			const GpuMeshlet& m = meshlets[i];
			DrawIndexedIndirectCommand& cmd = outCommands[i];
			cmd.IndexCount = m.Ranges.y;
			cmd.InstanceCount = visibleMask[i] ? 1u : 0u;
			cmd.FirstIndex = m.Ranges.x;
			cmd.VertexOffset = 0;
			cmd.FirstInstance = 0u;
		}
	}

	namespace
	{
		struct MeshletCullUniforms
		{
			glm::mat4 Model { 1.0f };
			glm::vec4 FrustumPlanes[6] {};
			glm::vec4 CameraPosScale { 0.0f, 0.0f, 0.0f, 1.0f };
			glm::uvec4 CountsFlags { 0u, 1u, 1u, 0u };
			glm::mat4 ViewProj { 1.0f };
			glm::vec4 HiZParams { 0.0f, 0.0f, 0.0f, 0.0f };
		};
		static_assert(sizeof(MeshletCullUniforms) == 272, "MeshletCullUniforms must match MeshletCull.slang (272B)");
		static_assert(offsetof(MeshletCullUniforms, Model) == 0, "MeshletCullUniforms.Model at 0");
		static_assert(offsetof(MeshletCullUniforms, FrustumPlanes) == 64, "MeshletCullUniforms.FrustumPlanes at 64");
		static_assert(offsetof(MeshletCullUniforms, CameraPosScale) == 160, "MeshletCullUniforms.CameraPosScale at 160");
		static_assert(offsetof(MeshletCullUniforms, CountsFlags) == 176, "MeshletCullUniforms.CountsFlags at 176");
		static_assert(offsetof(MeshletCullUniforms, ViewProj) == 192, "MeshletCullUniforms.ViewProj at 192");
		static_assert(offsetof(MeshletCullUniforms, HiZParams) == 256, "MeshletCullUniforms.HiZParams at 256");
	}

	bool GpuMeshletCuller::Init(const Rhi::Handle<Rhi::Device>& device)
	{
		Shutdown();
		if (!device || !device->GetCapabilities().Compute)
			return false;
		m_Device = device;

		Rhi::DescriptorSetLayoutDesc dsl;
		dsl.Bindings = {
			{ 0, Rhi::DescriptorType::UniformBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 },
			{ 1, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 },
			{ 2, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 },
			{ 3, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 },
			{ 4, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 },
			{ 5, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 },
		};
		dsl.DebugName = "MeshletCull.Layout";
		m_Layout = m_Device->CreateDescriptorSetLayout(dsl);
		if (!m_Layout) return false;

		Rhi::SamplerDesc hiZSamplerDesc;
		hiZSamplerDesc.MinFilter = Rhi::Filter::Nearest;
		hiZSamplerDesc.MagFilter = Rhi::Filter::Nearest;
		hiZSamplerDesc.MipmapMode = Rhi::SamplerMipmapMode::Nearest;
		hiZSamplerDesc.AddressU = Rhi::SamplerAddressMode::ClampToEdge;
		hiZSamplerDesc.AddressV = Rhi::SamplerAddressMode::ClampToEdge;
		hiZSamplerDesc.AddressW = Rhi::SamplerAddressMode::ClampToEdge;
		hiZSamplerDesc.DebugName = "MeshletCull.HiZSampler";
		m_HiZSampler = m_Device->CreateSampler(hiZSamplerDesc);

		Rhi::TextureDesc dummyHiZDesc;
		dummyHiZDesc.Type = Rhi::TextureType::Texture2D;
		dummyHiZDesc.Format = Rhi::Format::R32G32_SFLOAT;
		dummyHiZDesc.Extent = { 1u, 1u, 1u };
		dummyHiZDesc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		dummyHiZDesc.DebugName = "MeshletCull.DummyHiZ";
		m_DummyHiZTexture = m_Device->CreateTexture(dummyHiZDesc);
		if (m_DummyHiZTexture)
		{
			const float ones[2] = { 1.0f, 1.0f };
			m_DummyHiZTexture->SetData(ones, sizeof(ones));
		}

		Rhi::BufferDesc dummyIndDesc;
		dummyIndDesc.Size = sizeof(DrawIndexedIndirectCommand);
		dummyIndDesc.Usage = Rhi::BufferUsageStorage | Rhi::BufferUsageIndirect;
		dummyIndDesc.Memory = Rhi::MemoryHint::HostVisible;
		dummyIndDesc.DebugName = "MeshletCull.DummyIndirect";
		m_DummyIndirectBuffer = m_Device->CreateBuffer(dummyIndDesc);
		if (!m_HiZSampler || !m_DummyHiZTexture || !m_DummyIndirectBuffer)
		{
			Shutdown();
			return false;
		}

		Rhi::ShaderStageSource csStage;
		std::string err;
		if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Compute,
			"assets/shaders/MeshletCull.slang", "CSMain", "cs_6_0", csStage, &err))
			return false;

		Rhi::ShaderDesc sd;
		sd.DebugName = "MeshletCull.CS";
		sd.Stages.push_back(std::move(csStage));
		Rhi::Handle<Rhi::Shader> shader = m_Device->CreateShader(sd);
		if (!shader) return false;

		Rhi::PipelineDesc cpd;
		cpd.Shader = shader;
		cpd.DescriptorSetLayouts = { m_Layout };
		cpd.DebugName = "MeshletCull.Pipeline";
		m_Pipeline = m_Device->CreatePipeline(cpd);
		if (!m_Pipeline) return false;

		Rhi::BufferDesc uboDesc;
		uboDesc.Size = sizeof(MeshletCullUniforms);
		uboDesc.Usage = Rhi::BufferUsageUniform;
		uboDesc.Memory = Rhi::MemoryHint::HostVisible;
		uboDesc.DebugName = "MeshletCull.UBO";
		for (uint32_t f = 0; f < kFrameSlots; ++f)
		{
			for (uint32_t d = 0; d < kMaxDispatchesPerFrame; ++d)
			{
				m_UniformBuffers[f][d] = m_Device->CreateBuffer(uboDesc);
				m_DescriptorSets[f][d] = m_Device->CreateDescriptorSet(m_Layout);
				if (!m_UniformBuffers[f][d] || !m_DescriptorSets[f][d])
				{
					Shutdown();
					return false;
				}
			}
		}
		m_FrameSlot = 0u;
		m_DispatchCursor = 0u;
		return true;
	}

	void GpuMeshletCuller::Shutdown()
	{
		for (uint32_t f = 0; f < kFrameSlots; ++f)
		{
			for (uint32_t d = 0; d < kMaxDispatchesPerFrame; ++d)
			{
				m_DescriptorSets[f][d] = nullptr;
				m_UniformBuffers[f][d] = nullptr;
			}
		}
		m_DummyIndirectBuffer = nullptr;
		m_DummyHiZTexture = nullptr;
		m_HiZSampler = nullptr;
		m_Pipeline = nullptr;
		m_Layout = nullptr;
		m_Device = nullptr;
		m_DispatchCursor = 0u;
	}

	bool GpuMeshletCuller::Dispatch(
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
		bool enableFrustumCull,
		bool enableConeCull,
		bool enableHiZCull,
		bool isOpenGLDepth)
	{
		if (!cmd || !m_Pipeline || !meshletSsbo || !outVisibleIndicesSsbo || !outStatsSsbo || meshletCount == 0u)
			return false;
		if (m_DispatchCursor >= kMaxDispatchesPerFrame)
			return false;

		const uint32_t slot = m_FrameSlot % kFrameSlots;
		const uint32_t idx = m_DispatchCursor++;
		auto& ubo = m_UniformBuffers[slot][idx];
		auto& dset = m_DescriptorSets[slot][idx];
		if (!ubo || !dset)
			return false;

		const bool useHiZ = enableHiZCull && (hiZTexture != nullptr) && hiZWidth > 1u && hiZHeight > 1u;
		MeshletCullUniforms u;
		u.Model = modelMatrix;
		if (frustumPlanes)
			for (int i = 0; i < 6; ++i) u.FrustumPlanes[i] = frustumPlanes[i];
		const float maxScale = std::max({
			glm::length(glm::vec3(modelMatrix[0])),
			glm::length(glm::vec3(modelMatrix[1])),
			glm::length(glm::vec3(modelMatrix[2])),
			1e-4f });
		u.CameraPosScale = glm::vec4(cameraWorldPos, maxScale);
		u.CountsFlags = glm::uvec4(meshletCount, enableFrustumCull ? 1u : 0u, enableConeCull ? 1u : 0u, 0u);
		u.ViewProj = viewProj;
		u.HiZParams = glm::vec4(
			static_cast<float>(hiZWidth),
			static_cast<float>(hiZHeight),
			useHiZ ? 1.0f : 0.0f,
			isOpenGLDepth ? 1.0f : 0.0f);
		ubo->SetData(&u, sizeof(u));

		const uint32_t zeroStats[4] = { 0u, 0u, 0u, 0u };
		outStatsSsbo->SetData(zeroStats, sizeof(zeroStats));

		const Rhi::Handle<Rhi::Texture> boundHiZ = useHiZ ? hiZTexture : m_DummyHiZTexture;
		const Rhi::Handle<Rhi::Buffer> boundIndirect = outIndirectArgsSsbo ? outIndirectArgsSsbo : m_DummyIndirectBuffer;
		dset->Update({
			{ 0, 0, Rhi::DescriptorType::UniformBuffer, ubo, 0, 0, nullptr, nullptr },
			{ 1, 0, Rhi::DescriptorType::StorageBuffer, meshletSsbo, 0, 0, nullptr, nullptr },
			{ 2, 0, Rhi::DescriptorType::StorageBuffer, outVisibleIndicesSsbo, 0, 0, nullptr, nullptr },
			{ 3, 0, Rhi::DescriptorType::StorageBuffer, outStatsSsbo, 0, 0, nullptr, nullptr },
			{ 4, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, boundHiZ, m_HiZSampler },
			{ 5, 0, Rhi::DescriptorType::StorageBuffer, boundIndirect, 0, 0, nullptr, nullptr },
		});

		cmd->BindPipeline(m_Pipeline);
		cmd->BindDescriptorSet(dset, 0);
		const uint32_t groups = (meshletCount + 63u) / 64u;
		cmd->Dispatch(groups, 1u, 1u);
		return true;
	}

	namespace
	{
		struct MeshletCacheKey
		{
			std::string SourceKey;
			uint32_t MaxV = 64u;
			uint32_t MaxT = 126u;
			bool operator==(const MeshletCacheKey& o) const
			{
				return MaxV == o.MaxV && MaxT == o.MaxT && SourceKey == o.SourceKey;
			}
		};

		struct MeshletCacheKeyHash
		{
			size_t operator()(const MeshletCacheKey& k) const noexcept
			{
				size_t h = std::hash<std::string>{}(k.SourceKey);
				h ^= std::hash<uint32_t>{}(k.MaxV) + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= std::hash<uint32_t>{}(k.MaxT) + 0x9e3779b9u + (h << 6) + (h >> 2);
				return h;
			}
		};

		std::unordered_map<MeshletCacheKey, std::shared_ptr<const MeshletBuilder::CachedGpuMeshlets>, MeshletCacheKeyHash>& GpuMeshletClusterCache()
		{
			static std::unordered_map<MeshletCacheKey, std::shared_ptr<const MeshletBuilder::CachedGpuMeshlets>, MeshletCacheKeyHash> s_Cache;
			return s_Cache;
		}

		std::unordered_map<std::string, std::pair<std::vector<glm::vec3>, std::vector<uint32_t>>>& WModelGeomCache()
		{
			static std::unordered_map<std::string, std::pair<std::vector<glm::vec3>, std::vector<uint32_t>>> s_Geom;
			return s_Geom;
		}

		std::unordered_map<std::string, bool>& WModelDoubleSidedCache()
		{
			static std::unordered_map<std::string, bool> s_Ds;
			return s_Ds;
		}

		std::mutex& MeshletCacheMutex()
		{
			static std::mutex s_Mutex;
			return s_Mutex;
		}
	}

	std::shared_ptr<const MeshletBuilder::CachedGpuMeshlets> MeshletBuilder::FindCachedGpuMeshlets(
		const std::string& cacheKey,
		uint32_t maxVertices,
		uint32_t maxTriangles)
	{
		if (cacheKey.empty())
			return nullptr;
		const uint32_t maxV = std::clamp<uint32_t>(maxVertices, 8u, kMaxMeshletVertices);
		const uint32_t maxT = std::clamp<uint32_t>(maxTriangles, 4u, kMaxMeshletTriangles);
		std::lock_guard<std::mutex> lock(MeshletCacheMutex());
		auto& cache = GpuMeshletClusterCache();
		const auto it = cache.find(MeshletCacheKey { cacheKey, maxV, maxT });
		return (it != cache.end()) ? it->second : nullptr;
	}

	std::shared_ptr<const MeshletBuilder::CachedGpuMeshlets> MeshletBuilder::GetOrBuildCachedGpuMeshlets(
		const std::string& cacheKey,
		const std::vector<glm::vec3>& inVertices,
		const std::vector<uint32_t>& inIndices,
		uint32_t maxVertices,
		uint32_t maxTriangles)
	{
		if (inVertices.empty() || inIndices.size() < 3u)
			return nullptr;

		const uint32_t maxV = std::clamp<uint32_t>(maxVertices, 8u, kMaxMeshletVertices);
		const uint32_t maxT = std::clamp<uint32_t>(maxTriangles, 4u, kMaxMeshletTriangles);

		if (!cacheKey.empty())
		{
			std::lock_guard<std::mutex> lock(MeshletCacheMutex());
			auto& cache = GpuMeshletClusterCache();
			const MeshletCacheKey key { cacheKey, maxV, maxT };
			if (const auto it = cache.find(key); it != cache.end())
			{
				if (it->second && it->second->VertexCount == static_cast<uint32_t>(inVertices.size())
					&& it->second->TriangleCount == static_cast<uint32_t>(inIndices.size() / 3u))
				{
					return it->second;
				}
				cache.erase(it);
			}
		}

		auto built = std::make_shared<CachedGpuMeshlets>();
		BuildGpuMeshlets(inVertices, inIndices, built->Clusters, built->ClusteredIndices, maxV, maxT);
		built->VertexCount = static_cast<uint32_t>(inVertices.size());
		built->TriangleCount = static_cast<uint32_t>(inIndices.size() / 3u);
		if (!cacheKey.empty())
		{
			std::lock_guard<std::mutex> lock(MeshletCacheMutex());
			auto& cache = GpuMeshletClusterCache();
			if (cache.size() >= 256u)
				cache.clear();
			cache.emplace(MeshletCacheKey { cacheKey, maxV, maxT }, built);
		}
		return built;
	}

	void MeshletBuilder::ClearCachedGpuMeshlets()
	{
		std::lock_guard<std::mutex> lock(MeshletCacheMutex());
		GpuMeshletClusterCache().clear();
		WModelGeomCache().clear();
		WModelDoubleSidedCache().clear();
	}

	MeshletCullStats MeshletBuilder::EvaluateSceneMeshlets(
		Scene& scene,
		const glm::vec4 frustumPlanes[6],
		const glm::vec3& cameraWorldPos)
	{
		return EvaluateSceneMeshletsEx(scene, frustumPlanes, cameraWorldPos, false);
	}

	MeshletCullStats MeshletBuilder::EvaluateSceneMeshletsEx(
		Scene& scene,
		const glm::vec4 frustumPlanes[6],
		const glm::vec3& cameraWorldPos,
		bool skipGpuCulledEntities)
	{
		MeshletCullStats total;
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		static thread_local std::vector<uint32_t> tlsVisible;

		for (const entt::entity entity : registry.view<TransformComponent, MeshletComponent>())
		{
			auto& mc = const_cast<MeshletComponent&>(registry.get<MeshletComponent>(entity));
			if (mc.Enabled == 0)
				continue;

			const bool isGpuManaged = skipGpuCulledEntities
				&& (mc.UseGpuCulling != 0)
				&& !registry.all_of<SkinnedMeshRendererComponent>(entity);
			if (isGpuManaged && mc.ClusterCount > 0u && mc.VertexCount > 0u && mc.TriangleCount > 0u)
			{
				total.TotalClusters += mc.ClusterCount;
				total.VisibleClusters += mc.VisibleClusterCount;
				continue;
			}

			glm::mat4 world(1.0f);
			if (const auto* wt = registry.try_get<WorldTransformComponent>(entity))
				world = wt->Matrix;
			else
				world = registry.get<TransformComponent>(entity).GetLocalMatrix();

			std::vector<glm::vec3> tempVertices;
			std::vector<uint32_t> tempIndices;
			std::string cacheKey;
			const uint32_t maxV = std::clamp<uint32_t>(mc.MaxVertices, 8u, 64u);
			const uint32_t maxT = std::clamp<uint32_t>(mc.MaxTriangles, 4u, 126u);

			bool isDoubleSided = false;
			std::string modelPath;
			int32_t meshIndex = 0;
			if (const auto* mr = registry.try_get<MeshRendererComponent>(entity))
			{
				meshIndex = mr->MeshIndex;
				if (mr->Mesh.HasPath())
					modelPath = StringPool::Get().PathOf(mr->Mesh.Path);
				if (mr->Material.HasPath())
				{
					if (Ref<Material> m = MaterialLibrary::Get().Load(std::string(StringPool::Get().PathOf(mr->Material.Path))))
						isDoubleSided = isDoubleSided || m->GetDesc().DoubleSided;
				}
			}
			else if (const auto* smr = registry.try_get<SkinnedMeshRendererComponent>(entity); smr && smr->Mesh.HasPath())
			{
				meshIndex = smr->MeshIndex;
				modelPath = StringPool::Get().PathOf(smr->Mesh.Path);
			}

			if (!modelPath.empty())
			{
				cacheKey = (meshIndex > 0) ? ("wmodel:" + modelPath + ":" + std::to_string(meshIndex)) : ("wmodel:" + modelPath);
				if (isGpuManaged)
				{
					if (const auto prebuilt = FindCachedGpuMeshlets(cacheKey, maxV, maxT))
					{
						mc.ClusterCount = static_cast<uint32_t>(prebuilt->Clusters.size());
						mc.VertexCount = prebuilt->VertexCount;
						mc.TriangleCount = prebuilt->TriangleCount;
						total.TotalClusters += mc.ClusterCount;
						total.VisibleClusters += mc.VisibleClusterCount;
					}
					continue;
				}
				std::shared_ptr<const CachedGpuMeshlets> cachedClusters = FindCachedGpuMeshlets(cacheKey, maxV, maxT);
				if (!cachedClusters)
				{
					std::lock_guard<std::mutex> lock(MeshletCacheMutex());
					auto& geomCache = WModelGeomCache();
					auto& dsCache = WModelDoubleSidedCache();
					auto it = geomCache.find(modelPath);
					if (it == geomCache.end())
					{
						Asset::WModelData data;
						std::string err;
						std::vector<glm::vec3> cachedV;
						std::vector<uint32_t> cachedI;
						bool modelDs = false;
						if (Asset::WModelIO::ReadFile(modelPath, data, &err) && !data.Vertices.empty())
						{
							cachedV.reserve(data.Vertices.size());
							for (const auto& v : data.Vertices) cachedV.push_back(v.Position);
							cachedI = std::move(data.Indices);
							for (const std::string& slotMat : data.MaterialSlots)
							{
								if (!slotMat.empty())
								{
									if (Ref<Material> sm = MaterialLibrary::Get().Load(slotMat))
										modelDs = modelDs || sm->GetDesc().DoubleSided;
								}
							}
						}
						it = geomCache.emplace(modelPath, std::make_pair(std::move(cachedV), std::move(cachedI))).first;
						dsCache[modelPath] = modelDs;
					}
					tempVertices = it->second.first;
					tempIndices = it->second.second;
					auto dsIt = dsCache.find(modelPath);
					if (dsIt != dsCache.end() && dsIt->second)
						isDoubleSided = true;
				}
			}
			else if (const auto* wb = registry.try_get<WhiteboxComponent>(entity))
			{
				cacheKey = "wb:" + std::to_string(wb->Shape) + ":" + std::to_string(wb->Subdivisions)
					+ ":" + std::to_string(wb->Steps) + ":" + std::to_string(wb->Dimensions.x)
					+ ":" + std::to_string(wb->Dimensions.y) + ":" + std::to_string(wb->Dimensions.z)
					+ ":" + std::to_string(wb->BevelSize);
				if (!FindCachedGpuMeshlets(cacheKey, maxV, maxT))
				{
					WhiteboxMesh wbMesh;
					WhiteboxBuilder::BuildMesh(*wb, wbMesh);
					tempVertices = std::move(wbMesh.Vertices);
					tempIndices = std::move(wbMesh.Indices);
				}
			}
			else if (const auto* mr = registry.try_get<MeshRendererComponent>(entity))
			{
				const uint8_t shape = (mr->Primitive == MeshRendererComponent::PrimitiveShape::Sphere)
					? static_cast<uint8_t>(WhiteboxComponent::ShapeType::Sphere)
					: static_cast<uint8_t>(WhiteboxComponent::ShapeType::Box);
				cacheKey = "prim:" + std::to_string(shape);
				if (!FindCachedGpuMeshlets(cacheKey, maxV, maxT))
				{
					WhiteboxComponent dummyWb;
					dummyWb.Dimensions = glm::vec3(1.0f);
					dummyWb.Subdivisions = 4;
					dummyWb.Shape = shape;
					WhiteboxMesh wbMesh;
					WhiteboxBuilder::BuildMesh(dummyWb, wbMesh);
					tempVertices = std::move(wbMesh.Vertices);
					tempIndices = std::move(wbMesh.Indices);
				}
			}

			std::shared_ptr<const CachedGpuMeshlets> cachedClusters = FindCachedGpuMeshlets(cacheKey, maxV, maxT);
			if (!cachedClusters)
			{
				if (tempVertices.empty() || tempIndices.size() < 3u)
					continue;
				cachedClusters = GetOrBuildCachedGpuMeshlets(cacheKey, tempVertices, tempIndices, maxV, maxT);
			}
			if (!cachedClusters || cachedClusters->Clusters.empty())
				continue;

			mc.ClusterCount = static_cast<uint32_t>(cachedClusters->Clusters.size());
			mc.VertexCount = cachedClusters->VertexCount;
			mc.TriangleCount = cachedClusters->TriangleCount;

			if (isGpuManaged)
			{
				total.TotalClusters += mc.ClusterCount;
				total.VisibleClusters += mc.VisibleClusterCount;
				continue;
			}

			const MeshletCullStats st = CullMeshletsCpu(
				cachedClusters->Clusters, world, frustumPlanes, cameraWorldPos, tlsVisible, true, !isDoubleSided);
			mc.VisibleClusterCount = st.VisibleClusters;
			mc.CulledClusterCount = st.FrustumCulledClusters + st.ConeCulledClusters;

			total.TotalClusters += st.TotalClusters;
			total.VisibleClusters += st.VisibleClusters;
			total.FrustumCulledClusters += st.FrustumCulledClusters;
			total.ConeCulledClusters += st.ConeCulledClusters;
		}
		return total;
	}
}
