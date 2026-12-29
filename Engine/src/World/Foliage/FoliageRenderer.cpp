#include "wldpch.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Foliage/FoliageInteraction.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Utils/Paths.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Mesh.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/StringPool.h"
#include "World/Core/Log.h"

#include <glm/gtc/matrix_transform.hpp>
#include <unordered_map>

namespace World
{
	namespace
	{
		struct FoliageVertex
		{
			glm::vec3 Position;
			glm::vec3 Normal;
			glm::vec2 TexCoord;
		};

		struct CachedFoliageGpuMesh
		{
			Rhi::Handle<Rhi::Buffer> VB;
			Rhi::Handle<Rhi::Buffer> IB;
			uint32_t IndexCount = 0;
			bool Attempted = false;
		};

		struct FoliageRenderState
		{
			bool Initialized { false };
			Rhi::Handle<Rhi::RenderPass> MainRenderPass;
			Rhi::Handle<Rhi::Pipeline> Pipeline;
			Rhi::Handle<Rhi::DescriptorSetLayout> UniformLayout;
			Rhi::Handle<Rhi::DescriptorSetLayout> TextureLayout;
			Rhi::Handle<Rhi::DescriptorSet> UniformSets[Renderer::FramesInFlight];
			Rhi::Handle<Rhi::DescriptorSet> TextureSets[Renderer::FramesInFlight];
			Rhi::Handle<Rhi::Texture> BoundTextures[Renderer::FramesInFlight];
			Rhi::Handle<Rhi::Buffer> UniformBuffers[Renderer::FramesInFlight];
			Rhi::Handle<Rhi::Buffer> InstanceBuffers[Renderer::FramesInFlight];
			uint32_t InstanceCapacities[Renderer::FramesInFlight] = {};

			Rhi::Handle<Rhi::Texture> DefaultAlbedo;
			Rhi::Handle<Rhi::Texture> DefaultNormal;
			Rhi::Handle<Rhi::Sampler> Sampler;
			std::unordered_map<uint64_t, Rhi::Handle<Rhi::DescriptorSet>> TypeTextureSets[Renderer::FramesInFlight];

			Rhi::Handle<Rhi::Buffer> DefaultMeshVB;
			Rhi::Handle<Rhi::Buffer> DefaultMeshIB;
			uint32_t DefaultMeshIndexCount { 0 };

			Rhi::Handle<Rhi::Buffer> RockMeshVB;
			Rhi::Handle<Rhi::Buffer> RockMeshIB;
			uint32_t RockMeshIndexCount { 0 };

			Rhi::Handle<Rhi::Buffer> BushMeshVB;
			Rhi::Handle<Rhi::Buffer> BushMeshIB;
			uint32_t BushMeshIndexCount { 0 };

			Rhi::Handle<Rhi::CommandBuffer> CurrentCmdBuffer;
			Rhi::Handle<Rhi::DescriptorSet> CurrentGlobalSet;

			std::unordered_map<std::string, std::shared_ptr<FoliageData>> FoliageCache;
			std::unordered_map<std::string, CachedFoliageGpuMesh> MeshCache;
			std::vector<LocalWindGPU> LocalWinds;
		};

		static FoliageRenderState s_State;

		static Rhi::Handle<Rhi::RenderPass> CreateCompatibleMainRenderPass()
		{
			const Rhi::SampleCount sceneSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
			const bool multisampled = sceneSamples != Rhi::SampleCount::Count1;

			Rhi::RenderPassDesc passDesc;
			Rhi::RenderPassAttachment color;
			color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			color.Samples = sceneSamples;
			color.Load = Rhi::LoadOp::Load;
			color.Store = Rhi::StoreOp::Store;
			color.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			color.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

			Rhi::RenderPassAttachment entityId;
			entityId.Format = Rhi::Format::R32_SINT;
			entityId.Samples = sceneSamples;
			entityId.Load = Rhi::LoadOp::Load;
			entityId.Store = Rhi::StoreOp::Store;
			entityId.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			entityId.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

			Rhi::RenderPassAttachment gbuffer;
			gbuffer.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			gbuffer.Samples = sceneSamples;
			gbuffer.Load = Rhi::LoadOp::Load;
			gbuffer.Store = Rhi::StoreOp::Store;
			gbuffer.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			gbuffer.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

			Rhi::RenderPassAttachment depth;
			depth.Format = Rhi::Format::D24_UNORM_S8_UINT;
			depth.Samples = sceneSamples;
			depth.Load = Rhi::LoadOp::Load;
			depth.Store = Rhi::StoreOp::Store;
			depth.InitialLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
			depth.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;

			Rhi::RenderPassAttachment albedoAtt;
			albedoAtt.Format = Rhi::Format::R8G8B8A8_UNORM;
			albedoAtt.Samples = sceneSamples;
			albedoAtt.Load = Rhi::LoadOp::Load;
			albedoAtt.Store = Rhi::StoreOp::Store;
			albedoAtt.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			albedoAtt.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

			passDesc.Attachments = { color, entityId, gbuffer, albedoAtt, depth };
			Rhi::SubpassDesc subpass;
			subpass.ColorAttachments = {
				{ 0, Rhi::AttachmentLayout::ColorAttachment },
				{ 1, Rhi::AttachmentLayout::ColorAttachment },
				{ 2, Rhi::AttachmentLayout::ColorAttachment },
				{ 3, Rhi::AttachmentLayout::ColorAttachment }
			};
			subpass.DepthStencilAttachment = { 4, Rhi::AttachmentLayout::DepthStencilAttachment };
			if (multisampled)
			{
				Rhi::RenderPassAttachment colorResolve;
				colorResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
				colorResolve.Samples = Rhi::SampleCount::Count1;
				colorResolve.Load = Rhi::LoadOp::DontCare;
				colorResolve.Store = Rhi::StoreOp::Store;
				colorResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
				colorResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

				Rhi::RenderPassAttachment entityResolve;
				entityResolve.Format = Rhi::Format::R32_SINT;
				entityResolve.Samples = Rhi::SampleCount::Count1;
				entityResolve.Load = Rhi::LoadOp::DontCare;
				entityResolve.Store = Rhi::StoreOp::Store;
				entityResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
				entityResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

				Rhi::RenderPassAttachment gbufferResolve;
				gbufferResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
				gbufferResolve.Samples = Rhi::SampleCount::Count1;
				gbufferResolve.Load = Rhi::LoadOp::DontCare;
				gbufferResolve.Store = Rhi::StoreOp::Store;
				gbufferResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
				gbufferResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

				Rhi::RenderPassAttachment albedoResolve;
				albedoResolve.Format = Rhi::Format::R8G8B8A8_UNORM;
				albedoResolve.Samples = Rhi::SampleCount::Count1;
				albedoResolve.Load = Rhi::LoadOp::DontCare;
				albedoResolve.Store = Rhi::StoreOp::Store;
				albedoResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
				albedoResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;

				passDesc.Attachments.push_back(colorResolve);
				passDesc.Attachments.push_back(entityResolve);
				passDesc.Attachments.push_back(gbufferResolve);
				passDesc.Attachments.push_back(albedoResolve);
				subpass.ResolveAttachments = { 5, 6, 7, 8 };
			}
			passDesc.Subpasses = { subpass };
			passDesc.DebugName = "Foliage.CompatiblePass";
			return Renderer::GetDevice()->CreateRenderPass(passDesc);
		}
	}

	void FoliageRenderer::Initialize()
	{
		if (s_State.Initialized)
			return;

		auto device = Renderer::GetDevice();
		if (!device)
			return;

		{
			Rhi::DescriptorSetLayoutDesc uDesc;
			uDesc.Bindings.push_back({ 1, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			uDesc.DebugName = "Foliage.UniformLayout";
			s_State.UniformLayout = device->CreateDescriptorSetLayout(uDesc);

			for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
			{
				Rhi::BufferDesc ubDesc;
				ubDesc.Size = sizeof(FoliageShaderUniforms);
				ubDesc.Usage = Rhi::BufferUsageUniform;
				ubDesc.Memory = Rhi::MemoryHint::HostVisible;
				ubDesc.DebugName = "Foliage.UniformBuffer";
				s_State.UniformBuffers[slot] = device->CreateBuffer(ubDesc);

				if (s_State.UniformLayout && s_State.UniformBuffers[slot])
				{
					s_State.UniformSets[slot] = device->CreateDescriptorSet(s_State.UniformLayout);
					if (s_State.UniformSets[slot])
					{
						Rhi::DescriptorWrite w;
						w.Binding = 1;
						w.Type = Rhi::DescriptorType::UniformBuffer;
						w.Buffer = s_State.UniformBuffers[slot];
						w.BufferOffset = 0;
						w.BufferRange = sizeof(FoliageShaderUniforms);
						s_State.UniformSets[slot]->Update({ w });
					}
				}
			}
		}

		{
			Rhi::DescriptorSetLayoutDesc tDesc;
			tDesc.Bindings.push_back({ 4, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			tDesc.Bindings.push_back({ 5, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			tDesc.DebugName = "Foliage.TextureLayout";
			s_State.TextureLayout = device->CreateDescriptorSetLayout(tDesc);

			{
				const uint8_t flatNorm[4] = { 128u, 128u, 255u, 255u };
				Rhi::TextureDesc nDesc;
				nDesc.Type = Rhi::TextureType::Texture2D;
				nDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
				nDesc.Extent = { 1, 1, 1 };
				nDesc.Usage = Rhi::TextureUsageSampled;
				nDesc.DebugName = "Foliage.DefaultNormal";
				s_State.DefaultNormal = device->CreateTexture(nDesc);
				if (s_State.DefaultNormal)
					s_State.DefaultNormal->SetData(flatNorm, sizeof(flatNorm));
			}

			Rhi::SamplerDesc sDesc;
			sDesc.MinFilter = Rhi::Filter::Linear;
			sDesc.MagFilter = Rhi::Filter::Linear;
			sDesc.MipmapMode = Rhi::SamplerMipmapMode::Linear;
			sDesc.AddressU = Rhi::SamplerAddressMode::ClampToEdge;
			sDesc.AddressV = Rhi::SamplerAddressMode::ClampToEdge;
			sDesc.AddressW = Rhi::SamplerAddressMode::ClampToEdge;
			sDesc.MaxAnisotropy = 4.0f;
			sDesc.DebugName = "Foliage.Sampler";
			s_State.Sampler = device->CreateSampler(sDesc);

			Rhi::Handle<Rhi::Texture> tex = TextureLibrary::Get().Get("engine/textures/foliage/grass_tuft.wtex", /*srgb*/ true);
			if (tex)
			{
				s_State.DefaultAlbedo = tex;
			}
			else
			{
				constexpr uint32_t kFoliageTexDim = 512;
				std::vector<uint8_t> foliageBuffer(kFoliageTexDim * kFoliageTexDim * 4, 0);

				for (int b = 0; b < 32; ++b)
				{
					const float baseX = 256.0f + (b - 15.5f) * 12.0f;
					const float bend = (b - 15.5f) * 8.5f;
					for (uint32_t y = 10; y < kFoliageTexDim - 5; ++y)
					{
						const float t = 1.0f - static_cast<float>(y) / static_cast<float>(kFoliageTexDim);
						const float cx = baseX + bend * (t * t);
						const float halfW = std::max(1.5f, (1.0f - std::pow(t, 0.72f)) * 12.0f);

						for (int dx = -static_cast<int>(halfW); dx <= static_cast<int>(halfW); ++dx)
						{
							const int px = static_cast<int>(cx) + dx;
							if (px >= 0 && px < static_cast<int>(kFoliageTexDim))
							{
								const size_t idx = (y * kFoliageTexDim + px) * 4;
								const float u = static_cast<float>(dx) / halfW;
								const float edgeFade = std::min(1.0f, (halfW - std::abs(static_cast<float>(dx))) * 1.5f);
								const float sideLit = 0.9f + 0.18f * u;
								foliageBuffer[idx + 0] = static_cast<uint8_t>(std::clamp((30.0f + t * 110.0f) * sideLit, 0.0f, 255.0f));
								foliageBuffer[idx + 1] = static_cast<uint8_t>(std::clamp((65.0f + t * 135.0f) * sideLit, 0.0f, 255.0f));
								foliageBuffer[idx + 2] = static_cast<uint8_t>(std::clamp((22.0f + t * 35.0f) * sideLit, 0.0f, 255.0f));
								foliageBuffer[idx + 3] = static_cast<uint8_t>(255.0f * edgeFade);
							}
						}
					}
				}

				Rhi::TextureDesc texDesc;
				texDesc.Type = Rhi::TextureType::Texture2D;
				texDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
				texDesc.Extent = { kFoliageTexDim, kFoliageTexDim, 1 };
				texDesc.Usage = Rhi::TextureUsageSampled;
				texDesc.DebugName = "Foliage.DefaultAlbedo";
				s_State.DefaultAlbedo = device->CreateTexture(texDesc);
				if (s_State.DefaultAlbedo)
					s_State.DefaultAlbedo->SetData(foliageBuffer.data(), foliageBuffer.size());
			}

			if (s_State.TextureLayout && s_State.DefaultAlbedo && s_State.DefaultNormal)
			{
				for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
				{
					s_State.TextureSets[slot] = device->CreateDescriptorSet(s_State.TextureLayout);
					if (s_State.TextureSets[slot])
					{
						Rhi::DescriptorWrite wAlbedo;
						wAlbedo.Binding = 4;
						wAlbedo.Type = Rhi::DescriptorType::CombinedImageSampler;
						wAlbedo.Texture = s_State.DefaultAlbedo;
						wAlbedo.Sampler = s_State.Sampler;
						Rhi::DescriptorWrite wNorm;
						wNorm.Binding = 5;
						wNorm.Type = Rhi::DescriptorType::CombinedImageSampler;
						wNorm.Texture = s_State.DefaultNormal;
						wNorm.Sampler = s_State.Sampler;
						s_State.TextureSets[slot]->Update({ wAlbedo, wNorm });
					}
				}
			}
		}

		{
			constexpr float kPi = 3.1415926535f;
			FoliageVertex vertices[12];
			uint32_t indices[18];

			for (int q = 0; q < 3; ++q)
			{
				const float angle = static_cast<float>(q) * (kPi / 3.0f);
				const float cosA = std::cos(angle);
				const float sinA = std::sin(angle);
				const glm::vec3 dir(cosA * 0.5f, 0.0f, sinA * 0.5f);
				const glm::vec3 normal = glm::normalize(glm::vec3(-sinA * 0.4f, 0.85f, cosA * 0.4f));

				const int baseV = q * 4;
				vertices[baseV + 0] = { -dir, normal, { 0.0f, 1.0f } };
				vertices[baseV + 1] = {  dir, normal, { 1.0f, 1.0f } };
				vertices[baseV + 2] = {  dir + glm::vec3(0.0f, 1.4f, 0.0f), normal, { 1.0f, 0.0f } };
				vertices[baseV + 3] = { -dir + glm::vec3(0.0f, 1.4f, 0.0f), normal, { 0.0f, 0.0f } };

				const int baseI = q * 6;
				indices[baseI + 0] = baseV + 0;
				indices[baseI + 1] = baseV + 1;
				indices[baseI + 2] = baseV + 2;
				indices[baseI + 3] = baseV + 0;
				indices[baseI + 4] = baseV + 2;
				indices[baseI + 5] = baseV + 3;
			}

			Rhi::BufferDesc vbDesc;
			vbDesc.Size = sizeof(vertices);
			vbDesc.Usage = Rhi::BufferUsageVertex;
			vbDesc.Memory = Rhi::MemoryHint::DeviceLocal;
			vbDesc.InitialData = vertices;
			vbDesc.DebugName = "Foliage.DefaultMeshVB";
			s_State.DefaultMeshVB = device->CreateBuffer(vbDesc);

			Rhi::BufferDesc ibDesc;
			ibDesc.Size = sizeof(indices);
			ibDesc.Usage = Rhi::BufferUsageIndex;
			ibDesc.Memory = Rhi::MemoryHint::DeviceLocal;
			ibDesc.InitialData = indices;
			ibDesc.DebugName = "Foliage.DefaultMeshIB";
			s_State.DefaultMeshIB = device->CreateBuffer(ibDesc);
			s_State.DefaultMeshIndexCount = 18;
		}

		// 3b. Commercial Scatter Rocks 3D Boulder Cluster: 3 boulders, 64 triangles, 192 vertices
		{
			std::vector<FoliageVertex> rockVerts;
			std::vector<uint32_t> rockIndices;
			rockVerts.reserve(192);
			rockIndices.reserve(192);

			struct BoulderConfig {
				float cx, cz;
				float sx, sz;
				float h;
				int sides;
				float rot;
				float seed;
			};

			const BoulderConfig configs[3] = {
				{  0.06f, -0.04f, 0.48f, 0.42f, 0.55f, 6, 0.20f, 1.0f }, // Primary boulder
				{ -0.44f,  0.24f, 0.28f, 0.26f, 0.34f, 5, 1.40f, 2.3f }, // Secondary boulder
				{  0.38f,  0.28f, 0.18f, 0.16f, 0.18f, 5, 2.60f, 3.7f }, // Satellite pebble
			};

			constexpr float kPi = 3.1415926535f;

			for (const auto& cfg : configs)
			{
				std::vector<glm::vec3> base(cfg.sides);
				std::vector<glm::vec3> waist(cfg.sides);
				std::vector<glm::vec3> shoulder(cfg.sides);

				for (int i = 0; i < cfg.sides; ++i)
				{
					const float a = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(cfg.sides) + cfg.rot;
					const float rBase = 0.85f + 0.22f * std::sin(static_cast<float>(i) * 1.9f + cfg.seed);
					base[i] = glm::vec3(cfg.cx + cfg.sx * rBase * std::cos(a), 0.0f, cfg.cz + cfg.sz * rBase * std::sin(a));

					const float aW = a + 0.16f;
					const float rW = 0.95f + 0.18f * std::cos(static_cast<float>(i) * 2.1f + cfg.seed);
					waist[i] = glm::vec3(cfg.cx + cfg.sx * rW * std::cos(aW), cfg.h * 0.42f, cfg.cz + cfg.sz * rW * std::sin(aW));

					const float aS = a + 0.32f;
					const float rS = 0.52f + 0.15f * std::sin(static_cast<float>(i) * 2.6f + cfg.seed);
					shoulder[i] = glm::vec3(cfg.cx + cfg.sx * rS * std::cos(aS), cfg.h * 0.78f, cfg.cz + cfg.sz * rS * std::sin(aS));
				}

				const glm::vec3 top(cfg.cx + 0.04f * cfg.sx, cfg.h, cfg.cz - 0.04f * cfg.sz);

				auto addFacet = [&](glm::vec3 p0, glm::vec3 p1, glm::vec3 p2) {
					const uint32_t vStart = static_cast<uint32_t>(rockVerts.size());
					glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
					const float len = glm::length(n);
				n = (len > 1e-6f) ? (n / len) : glm::vec3(0.0f, 1.0f, 0.0f);

					// Ensure outward facet normal
					const glm::vec3 triCenter = (p0 + p1 + p2) * (1.0f / 3.0f);
					const glm::vec3 fromCenter = triCenter - glm::vec3(cfg.cx, 0.0f, cfg.cz);
					if (glm::dot(n, fromCenter) < 0.0f)
					{
						std::swap(p1, p2);
						n = -n;
					}

					// Planar UV projection
					const glm::vec2 uv0(p0.x * 0.8f + 0.5f, p0.z * 0.8f + 0.5f);
					const glm::vec2 uv1(p1.x * 0.8f + 0.5f, p1.z * 0.8f + 0.5f);
					const glm::vec2 uv2(p2.x * 0.8f + 0.5f, p2.z * 0.8f + 0.5f);

					rockVerts.push_back({ p0, n, uv0 });
					rockVerts.push_back({ p1, n, uv1 });
					rockVerts.push_back({ p2, n, uv2 });
				rockIndices.push_back(vStart + 0);
				rockIndices.push_back(vStart + 1);
				rockIndices.push_back(vStart + 2);
				};

				// Bottom to waist
				for (int i = 0; i < cfg.sides; ++i)
				{
					const int nextI = (i + 1) % cfg.sides;
					addFacet(base[i], base[nextI], waist[nextI]);
					addFacet(base[i], waist[nextI], waist[i]);
				}

				// Waist to shoulder
				for (int i = 0; i < cfg.sides; ++i)
				{
					const int nextI = (i + 1) % cfg.sides;
					addFacet(waist[i], waist[nextI], shoulder[nextI]);
					addFacet(waist[i], shoulder[nextI], shoulder[i]);
				}

				// Shoulder to top
				for (int i = 0; i < cfg.sides; ++i)
				{
					const int nextI = (i + 1) % cfg.sides;
					addFacet(shoulder[i], shoulder[nextI], top);
				}
			}

			Rhi::BufferDesc rVbDesc;
			rVbDesc.Size = static_cast<uint32_t>(rockVerts.size() * sizeof(FoliageVertex));
			rVbDesc.Usage = Rhi::BufferUsageVertex;
			rVbDesc.Memory = Rhi::MemoryHint::DeviceLocal;
			rVbDesc.InitialData = rockVerts.data();
			rVbDesc.DebugName = "Foliage.RockMeshVB";
			s_State.RockMeshVB = device->CreateBuffer(rVbDesc);

			Rhi::BufferDesc rIbDesc;
			rIbDesc.Size = static_cast<uint32_t>(rockIndices.size() * sizeof(uint32_t));
			rIbDesc.Usage = Rhi::BufferUsageIndex;
			rIbDesc.Memory = Rhi::MemoryHint::DeviceLocal;
			rIbDesc.InitialData = rockIndices.data();
			rIbDesc.DebugName = "Foliage.RockMeshIB";
			s_State.RockMeshIB = device->CreateBuffer(rIbDesc);
			s_State.RockMeshIndexCount = static_cast<uint32_t>(rockIndices.size());
		}

		// 3c. Commercial Shrub 3D Foliage Dome with Spherical Transferred Normals: 14 quads, 56 vertices, 84 indices
		{
			std::vector<FoliageVertex> bushVerts;
			std::vector<uint32_t> bushIndices;
			bushVerts.reserve(56);
			bushIndices.reserve(84);
			constexpr float kPi = 3.1415926535f;

			auto addQuad = [&](const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3,
				const glm::vec2& uv0, const glm::vec2& uv1, const glm::vec2& uv2, const glm::vec2& uv3) {
				const uint32_t bv = static_cast<uint32_t>(bushVerts.size());
				bushVerts.push_back({ p0, glm::vec3(0.0f, 1.0f, 0.0f), uv0 });
				bushVerts.push_back({ p1, glm::vec3(0.0f, 1.0f, 0.0f), uv1 });
				bushVerts.push_back({ p2, glm::vec3(0.0f, 1.0f, 0.0f), uv2 });
				bushVerts.push_back({ p3, glm::vec3(0.0f, 1.0f, 0.0f), uv3 });

				bushIndices.push_back(bv + 0);
				bushIndices.push_back(bv + 1);
				bushIndices.push_back(bv + 2);
				bushIndices.push_back(bv + 0);
				bushIndices.push_back(bv + 2);
				bushIndices.push_back(bv + 3);
			};

			// 1. 8 radial outer canopy quads
			for (int q = 0; q < 8; ++q)
			{
				const float a = static_cast<float>(q) * (kPi * 0.25f) + 0.15f;
				const float cosA = std::cos(a);
				const float sinA = std::sin(a);
				const glm::vec3 centerBottom(cosA * 0.28f, 0.05f, sinA * 0.28f);
				const glm::vec3 tangent(-sinA * 0.42f, 0.0f, cosA * 0.42f);
				const glm::vec3 upOut(cosA * 0.35f, 0.88f, sinA * 0.35f);

				const glm::vec3 p0 = centerBottom - tangent;
				const glm::vec3 p1 = centerBottom + tangent;
				const glm::vec3 p2 = centerBottom + tangent + upOut;
				const glm::vec3 p3 = centerBottom - tangent + upOut;

				addQuad(p0, p1, p2, p3, { 0.0f, 1.0f }, { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 0.0f, 0.0f });
			}

			// 2. 4 core cross quads
			for (int q = 0; q < 4; ++q)
			{
				const float a = static_cast<float>(q) * (kPi * 0.25f);
				const float cosA = std::cos(a);
				const float sinA = std::sin(a);
				const glm::vec3 dirVec(cosA * 0.55f, 0.0f, sinA * 0.55f);
				const glm::vec3 upVec(0.0f, 1.05f, 0.0f);

				const glm::vec3 p0 = -dirVec + glm::vec3(0.0f, 0.05f, 0.0f);
				const glm::vec3 p1 =  dirVec + glm::vec3(0.0f, 0.05f, 0.0f);
				const glm::vec3 p2 =  dirVec + glm::vec3(0.0f, 0.05f, 0.0f) + upVec;
				const glm::vec3 p3 = -dirVec + glm::vec3(0.0f, 0.05f, 0.0f) + upVec;

				addQuad(p0, p1, p2, p3, { 0.0f, 1.0f }, { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 0.0f, 0.0f });
			}

			// 3. 2 crown dome cap quads
			for (int q = 0; q < 2; ++q)
			{
				const float a = static_cast<float>(q) * (kPi * 0.5f) + (kPi * 0.25f);
				const float cosA = std::cos(a);
				const float sinA = std::sin(a);
				const glm::vec3 rightVec(-sinA * 0.45f, 0.0f, cosA * 0.45f);
				const glm::vec3 fwdVec(cosA * 0.45f, 0.0f, sinA * 0.45f);
				const float capY = 0.98f + static_cast<float>(q) * 0.04f;

				const glm::vec3 p0 = glm::vec3(0.0f, capY, 0.0f) - rightVec - fwdVec;
				const glm::vec3 p1 = glm::vec3(0.0f, capY, 0.0f) + rightVec - fwdVec;
				const glm::vec3 p2 = glm::vec3(0.0f, capY, 0.0f) + rightVec + fwdVec;
				const glm::vec3 p3 = glm::vec3(0.0f, capY, 0.0f) - rightVec + fwdVec;

				addQuad(p0, p1, p2, p3, { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f });
			}

			// 4. Spherical Transferred Normals
			const glm::vec3 sphereOrigin(0.0f, 0.20f, 0.0f);
			for (auto& v : bushVerts)
			{
				glm::vec3 n = v.Position - sphereOrigin;
				const float len = glm::length(n);
				n = (len > 1e-5f) ? (n / len) : glm::vec3(0.0f, 1.0f, 0.0f);
				n.y = std::max(n.y, 0.20f);
				v.Normal = glm::normalize(n);
			}

		Rhi::BufferDesc bVbDesc;
		bVbDesc.Size = static_cast<uint32_t>(bushVerts.size() * sizeof(FoliageVertex));
		bVbDesc.Usage = Rhi::BufferUsageVertex;
		bVbDesc.Memory = Rhi::MemoryHint::DeviceLocal;
		bVbDesc.InitialData = bushVerts.data();
		bVbDesc.DebugName = "Foliage.BushMeshVB";
		s_State.BushMeshVB = device->CreateBuffer(bVbDesc);

		Rhi::BufferDesc bIbDesc;
		bIbDesc.Size = static_cast<uint32_t>(bushIndices.size() * sizeof(uint32_t));
		bIbDesc.Usage = Rhi::BufferUsageIndex;
		bIbDesc.Memory = Rhi::MemoryHint::DeviceLocal;
		bIbDesc.InitialData = bushIndices.data();
		bIbDesc.DebugName = "Foliage.BushMeshIB";
		s_State.BushMeshIB = device->CreateBuffer(bIbDesc);
		s_State.BushMeshIndexCount = static_cast<uint32_t>(bushIndices.size());
		}

		s_State.MainRenderPass = CreateCompatibleMainRenderPass();
		if (s_State.MainRenderPass)
		{
			Rhi::ShaderDesc sDesc;
			sDesc.DebugName = "Foliage-Shader";
			sDesc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Vertex,
				"assets/shaders/Foliage.slang", "VSMain", "vs_6_0"));
			sDesc.Stages.push_back(ShaderCompiler::CompileStage(Rhi::ShaderStage::Fragment,
				"assets/shaders/Foliage.slang", "PSMain", "ps_6_0"));
			auto shader = device->CreateShader(sDesc);

			if (shader)
			{
				Rhi::PipelineDesc pDesc;
				pDesc.Shader = shader;
				pDesc.RenderPass = s_State.MainRenderPass;
				pDesc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout(),
					s_State.UniformLayout, s_State.TextureLayout };

				Rhi::VertexBinding b0;
				b0.Binding = 0;
				b0.Stride = sizeof(FoliageVertex);
				b0.PerInstance = false;

				Rhi::VertexBinding b1;
				b1.Binding = 1;
				b1.Stride = sizeof(FoliageInstanceData);
				b1.PerInstance = true;

				pDesc.VertexBindings = { b0, b1 };

				Rhi::VertexAttribute aPos { 0, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(FoliageVertex, Position)) };
				Rhi::VertexAttribute aNorm { 1, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(FoliageVertex, Normal)) };
				Rhi::VertexAttribute aUV { 2, 0, Rhi::Format::R32G32_SFLOAT, static_cast<uint32_t>(offsetof(FoliageVertex, TexCoord)) };

				Rhi::VertexAttribute aX0 { 4, 1, Rhi::Format::R32G32B32A32_SFLOAT, 0 };
				Rhi::VertexAttribute aX1 { 5, 1, Rhi::Format::R32G32B32A32_SFLOAT, 16 };
				Rhi::VertexAttribute aX2 { 6, 1, Rhi::Format::R32G32B32A32_SFLOAT, 32 };
				Rhi::VertexAttribute aX3 { 7, 1, Rhi::Format::R32G32B32A32_SFLOAT, 48 };
				Rhi::VertexAttribute aParams { 8, 1, Rhi::Format::R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(FoliageInstanceData, Params)) };

				pDesc.VertexAttributes = { aPos, aNorm, aUV, aX0, aX1, aX2, aX3, aParams };
				pDesc.Topology = Rhi::PrimitiveTopology::TriangleList;
				pDesc.Cull = Rhi::CullMode::None;
				pDesc.DepthStencil.DepthTest = true;
				pDesc.DepthStencil.DepthWrite = true;
				pDesc.DepthStencil.DepthCompare = Rhi::CompareOp::LessOrEqual;
				pDesc.AlphaToCoverage = true;
				pDesc.Samples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
				pDesc.DebugName = "Foliage.MainPipeline";
				s_State.Pipeline = device->CreatePipeline(pDesc);
			}
		}

		s_State.Initialized = true;
	}

	void FoliageRenderer::Shutdown()
	{
		ClearCache();
		s_State.MeshCache.clear();
		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
		{
			s_State.InstanceBuffers[slot] = nullptr;
			s_State.InstanceCapacities[slot] = 0;
			s_State.UniformBuffers[slot] = nullptr;
			s_State.UniformSets[slot] = nullptr;
			s_State.TextureSets[slot] = nullptr;
			s_State.BoundTextures[slot] = nullptr;
			s_State.TypeTextureSets[slot].clear();
		}
		s_State = FoliageRenderState {};
	}

	void FoliageRenderer::AddLocalWind(const glm::vec3& position, float radius, float strength, float speed, float decay, LocalWindType type, const glm::vec3& direction)
	{
		LocalWindGPU wind;
		wind.PositionRadius = glm::vec4(position, radius);
		glm::vec3 normDir = (glm::length(direction) > 1e-4f) ? glm::normalize(direction) : glm::vec3(1.0f, 0.0f, 0.0f);
		wind.DirectionStrength = glm::vec4(normDir, strength);
		wind.Params = glm::vec4(speed, decay, static_cast<float>(type), 0.0f);

		if (s_State.LocalWinds.size() < kMaxLocalWinds)
		{
			s_State.LocalWinds.push_back(wind);
		}
		else
		{
			size_t minIdx = 0;
			float minStr = s_State.LocalWinds[0].DirectionStrength.w;
			for (size_t i = 1; i < s_State.LocalWinds.size(); ++i)
			{
				if (s_State.LocalWinds[i].DirectionStrength.w < minStr)
				{
					minStr = s_State.LocalWinds[i].DirectionStrength.w;
					minIdx = i;
				}
			}
			if (strength > minStr)
			{
				s_State.LocalWinds[minIdx] = wind;
			}
		}
	}

	void FoliageRenderer::ClearLocalWinds()
	{
		s_State.LocalWinds.clear();
	}

	size_t FoliageRenderer::GetLocalWindCount()
	{
		return s_State.LocalWinds.size();
	}

	void FoliageRenderer::ClearCache()
	{
		s_State.FoliageCache.clear();
		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
			s_State.TypeTextureSets[slot].clear();
	}

	void FoliageRenderer::SetContext(const Rhi::Handle<Rhi::CommandBuffer>& cmdBuffer,
		const Rhi::Handle<Rhi::DescriptorSet>& globalSet)
	{
		s_State.CurrentCmdBuffer = cmdBuffer;
		s_State.CurrentGlobalSet = globalSet;
	}

	std::filesystem::path FoliageRenderer::ResolveAssetPath(const std::string& logical)
	{
		if (logical.empty()) return {};
		const auto path = std::filesystem::u8path(logical).lexically_normal();
		if (path.is_absolute()) return path;
		const auto relative = path.generic_u8string();
		if (relative.rfind("assets/", 0) == 0)
			return Paths::AssetRoot() / std::filesystem::u8path(relative.substr(7));
		if (relative.rfind("engine/", 0) == 0)
			return Paths::EngineContentRoot() / std::filesystem::u8path(relative.substr(7));
		return Paths::AssetRoot() / path;
	}

	std::shared_ptr<FoliageData> FoliageRenderer::GetOrCreateFoliageData(const AssetRef& asset)
	{
		const auto path = ResolveAssetPath(StringPool::Get().PathOf(asset.Path));
		if (path.empty())
		{
			static auto fallback = std::make_shared<FoliageData>();
			return fallback;
		}
		const auto key = path.lexically_normal().generic_u8string();
		if (const auto it = s_State.FoliageCache.find(key); it != s_State.FoliageCache.end())
			return it->second;

		std::error_code error;
		auto foliage = std::make_shared<FoliageData>();
		if (std::filesystem::exists(path, error) && !foliage->LoadFromFile(path.string()))
			return nullptr;
		if (error) return nullptr;
		s_State.FoliageCache[key] = foliage;
		return foliage;
	}

	void FoliageRenderer::RenderFoliage(const FoliageData& data, const FoliageComponent& comp,
		const glm::vec3& cameraPosition, const glm::mat4& viewProj, float time)
	{
		if (!s_State.Initialized)
			Initialize();

		if (!s_State.Pipeline || !s_State.DefaultMeshVB || s_State.DefaultMeshIndexCount == 0)
			return;

		auto device = Renderer::GetDevice();
		auto cmd = s_State.CurrentCmdBuffer;
		if (!device || !cmd)
			return;

		std::vector<FoliageInstanceData> visibleInstances;
		visibleInstances.reserve(1024);
		data.CollectVisibleInstances(cameraPosition, viewProj, comp.MaxCullDistance, comp.FadeRange, visibleInstances);

		if (visibleInstances.empty())
			return;

		const uint32_t slot = Renderer::FrameSlot();
		const uint32_t neededSize = static_cast<uint32_t>(visibleInstances.size() * sizeof(FoliageInstanceData));
		if (!s_State.InstanceBuffers[slot] || s_State.InstanceCapacities[slot] < neededSize)
		{
			if (s_State.InstanceBuffers[slot])
			{
				auto oldBuf = std::move(s_State.InstanceBuffers[slot]);
				Renderer::QueueRelease([oldBuf = std::move(oldBuf)]() mutable {});
			}
			Rhi::BufferDesc bDesc;
			bDesc.Size = std::max(neededSize, 65536u);
			bDesc.Usage = Rhi::BufferUsageVertex;
			bDesc.Memory = Rhi::MemoryHint::HostVisible;
			bDesc.DebugName = "Foliage.InstanceBuffer";
			s_State.InstanceBuffers[slot] = device->CreateBuffer(bDesc);
			s_State.InstanceCapacities[slot] = bDesc.Size;
		}

		if (s_State.InstanceBuffers[slot])
			s_State.InstanceBuffers[slot]->SetData(visibleInstances.data(), neededSize);

		FoliageShaderUniforms uniforms;
		uniforms.WindParams = glm::vec4(comp.WindFrequency, comp.WindStrength, time, 1.0f);
		uniforms.WindDirection = glm::vec4(1.0f, 0.0f, 0.3f, 0.0f);
		const size_t activeWindCount = std::min(s_State.LocalWinds.size(), kMaxLocalWinds);
		uniforms.CullParams = glm::vec4(comp.MaxCullDistance, comp.FadeRange, static_cast<float>(activeWindCount), 0.0f);
		for (size_t wi = 0; wi < activeWindCount; ++wi)
		{
			uniforms.LocalWinds[wi] = s_State.LocalWinds[wi];
		}
		if (s_State.UniformBuffers[slot])
			s_State.UniformBuffers[slot]->SetData(&uniforms, sizeof(uniforms));

		struct TypeBatch {
			uint32_t TypeIndex;
			std::vector<FoliageInstanceData> Instances;
		};
		std::vector<TypeBatch> batches;
		std::unordered_map<uint32_t, size_t> typeToBatch;
		for (const auto& inst : visibleInstances)
		{
			const uint32_t ti = static_cast<uint32_t>(inst.Params.w);
			auto it = typeToBatch.find(ti);
			if (it == typeToBatch.end())
			{
				typeToBatch[ti] = batches.size();
				batches.push_back({ ti, { inst } });
			}
			else
			{
				batches[it->second].Instances.push_back(inst);
			}
		}

		std::vector<FoliageInstanceData> sortedInstances;
		sortedInstances.reserve(visibleInstances.size());
		struct BatchDrawInfo {
			uint32_t TypeIndex;
			uint32_t StartInstance;
			uint32_t InstanceCount;
		};
		std::vector<BatchDrawInfo> drawInfos;
		for (auto& b : batches)
		{
			const FoliageType& curType = (b.TypeIndex < data.GetTypeCount()) ? data.GetType(b.TypeIndex) : data.GetType(0);
			const std::string mPath = curType.MeshAsset.Path.IsValid() ? std::string(StringPool::Get().PathOf(curType.MeshAsset.Path)) : "";
			const bool isRock = (b.TypeIndex == 3 || mPath.find("scatter_pebble") != std::string::npos || curType.Name.find("Gravel") != std::string::npos || curType.Name.find("Rock") != std::string::npos);
			if (isRock)
			{
				for (auto& inst : b.Instances)
				{
					inst.Params.w = 3.0f;
				}
			}
			else if (curType.EnablePhysicalInteraction)
			{
				for (auto& inst : b.Instances)
				{
					const glm::vec3 rootPos = glm::vec3(inst.Transform[3]);
					const glm::vec3 bendDisp = FoliageInteractionSystem::SampleFieldDisplacement(rootPos);
					if (glm::dot(bendDisp, bendDisp) > 1e-6f)
					{
						inst.Transform = FoliageInteractionSystem::ApplyPivotBendTransform(inst.Transform, bendDisp, curType.BendingStiffness);
					}
				}
			}

			BatchDrawInfo info;
			info.TypeIndex = b.TypeIndex;
			info.StartInstance = static_cast<uint32_t>(sortedInstances.size());
			info.InstanceCount = static_cast<uint32_t>(b.Instances.size());
			drawInfos.push_back(info);
			sortedInstances.insert(sortedInstances.end(), b.Instances.begin(), b.Instances.end());
		}

		if (s_State.InstanceBuffers[slot])
			s_State.InstanceBuffers[slot]->SetData(sortedInstances.data(), neededSize);

		cmd->BindPipeline(s_State.Pipeline);
		if (s_State.CurrentGlobalSet)
			cmd->BindDescriptorSet(s_State.CurrentGlobalSet, 0);
		if (s_State.UniformSets[slot])
			cmd->BindDescriptorSet(s_State.UniformSets[slot], 1);

		cmd->BindVertexBuffer(0, s_State.DefaultMeshVB, 0);
		cmd->BindVertexBuffer(1, s_State.InstanceBuffers[slot], 0);
		cmd->BindIndexBuffer(s_State.DefaultMeshIB, 0, Rhi::IndexType::UInt32);

		auto tryLoadCompanionNormal = [](const std::string& albedoLogical) -> Rhi::Handle<Rhi::Texture>
		{
			if (albedoLogical.size() < 5)
				return nullptr;
			std::vector<std::string> candidates;
			const auto addPair = [&](const std::string& base)
			{
				candidates.push_back(base + "_normal.wtex");
				candidates.push_back(base + "_normal.png");
			};
			if (albedoLogical.size() >= 12 && albedoLogical.compare(albedoLogical.size() - 12, 12, "_albedo.wtex") == 0)
				addPair(albedoLogical.substr(0, albedoLogical.size() - 12));
			else if (albedoLogical.size() >= 5 && albedoLogical.compare(albedoLogical.size() - 5, 5, ".wtex") == 0)
				addPair(albedoLogical.substr(0, albedoLogical.size() - 5));
			else if (albedoLogical.size() >= 11 && albedoLogical.compare(albedoLogical.size() - 11, 11, "_albedo.png") == 0)
				addPair(albedoLogical.substr(0, albedoLogical.size() - 11));
			else if (albedoLogical.compare(albedoLogical.size() - 4, 4, ".png") == 0)
				addPair(albedoLogical.substr(0, albedoLogical.size() - 4));
			for (const std::string& cand : candidates)
			{
				std::error_code ec;
				bool foundOnDisk = false;
				if (cand.rfind("engine/", 0) == 0 || cand.rfind("Engine/", 0) == 0)
					foundOnDisk = std::filesystem::exists(Paths::EngineContentRoot() / cand.substr(7), ec);
				if (!foundOnDisk)
					foundOnDisk = std::filesystem::exists(Paths::AssetRoot() / cand, ec)
						|| std::filesystem::exists(Paths::EngineContentRoot() / cand, ec);
				if (foundOnDisk)
					return TextureLibrary::Get().Get(cand, /*srgb*/ false);
			}
			return nullptr;
		};

		for (const auto& drawInfo : drawInfos)
		{
			const FoliageType& curType = (drawInfo.TypeIndex < data.GetTypeCount()) ? data.GetType(drawInfo.TypeIndex) : data.GetType(0);
			const std::string mPath = curType.MeshAsset.Path.IsValid() ? std::string(StringPool::Get().PathOf(curType.MeshAsset.Path)) : "";
			const bool isRock = (drawInfo.TypeIndex == 3 || mPath.find("scatter_pebble") != std::string::npos || curType.Name.find("Gravel") != std::string::npos || curType.Name.find("Rock") != std::string::npos);
			const bool isBush = (drawInfo.TypeIndex == 2 || mPath.find("bush_cluster") != std::string::npos || curType.Name.find("Shrub") != std::string::npos);

			Rhi::Handle<Rhi::Texture> currentTex = nullptr;
			Rhi::Handle<Rhi::Texture> currentNormalTex = nullptr;
			std::string resolvedAlbedoPath;
			if (drawInfo.TypeIndex < data.GetTypeCount() && data.GetType(drawInfo.TypeIndex).MaterialAsset.Path.IsValid())
			{
				const std::string matPath = std::string(StringPool::Get().PathOf(data.GetType(drawInfo.TypeIndex).MaterialAsset.Path));
				if (!matPath.empty())
				{
					if (matPath.size() >= 5 && matPath.compare(matPath.size() - 5, 5, ".wmat") == 0)
					{
						if (Ref<Material> mat = MaterialLibrary::Get().Load(matPath))
						{
							if (!mat->GetDesc().AlbedoTexture.empty())
							{
								resolvedAlbedoPath = mat->GetDesc().AlbedoTexture;
								currentTex = TextureLibrary::Get().Get(resolvedAlbedoPath, /*srgb*/ true);
							}
							if (!mat->GetDesc().NormalTexture.empty())
								currentNormalTex = TextureLibrary::Get().Get(mat->GetDesc().NormalTexture, /*srgb*/ false);
						}
					}
					else
					{
						resolvedAlbedoPath = matPath;
						currentTex = TextureLibrary::Get().Get(matPath, /*srgb*/ true);
					}
				}
			}
			if (!currentTex)
			{
				if (drawInfo.TypeIndex == 1)
					resolvedAlbedoPath = "engine/textures/foliage/wild_flower.wtex";
				else if (drawInfo.TypeIndex == 2 || isBush)
					resolvedAlbedoPath = "engine/textures/foliage/bush_leaves.wtex";
				else if (drawInfo.TypeIndex == 3 || isRock)
					resolvedAlbedoPath = "engine/textures/terrain/rock_albedo.wtex";
				else
					resolvedAlbedoPath = "engine/textures/foliage/grass_tuft.wtex";
				currentTex = TextureLibrary::Get().Get(resolvedAlbedoPath, true);
			}
			if (!currentNormalTex && !resolvedAlbedoPath.empty())
				currentNormalTex = tryLoadCompanionNormal(resolvedAlbedoPath);
			if (!currentTex)
				currentTex = s_State.DefaultAlbedo;
			if (!currentNormalTex)
				currentNormalTex = s_State.DefaultNormal;

			const uint64_t pairKey = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(currentTex.get())) * 1099511628211ULL)
				^ static_cast<uint64_t>(reinterpret_cast<uintptr_t>(currentNormalTex.get()));
			Rhi::Handle<Rhi::DescriptorSet> targetSet = nullptr;
			auto it = s_State.TypeTextureSets[slot].find(pairKey);
			if (it != s_State.TypeTextureSets[slot].end() && it->second)
			{
				targetSet = it->second;
			}
			else if (s_State.TextureLayout && currentTex && currentNormalTex)
			{
				targetSet = device->CreateDescriptorSet(s_State.TextureLayout);
				if (targetSet)
				{
					Rhi::DescriptorWrite wAlbedo;
					wAlbedo.Binding = 4;
					wAlbedo.Type = Rhi::DescriptorType::CombinedImageSampler;
					wAlbedo.Texture = currentTex;
					wAlbedo.Sampler = s_State.Sampler;
					Rhi::DescriptorWrite wNorm;
					wNorm.Binding = 5;
					wNorm.Type = Rhi::DescriptorType::CombinedImageSampler;
					wNorm.Texture = currentNormalTex;
					wNorm.Sampler = s_State.Sampler;
					targetSet->Update({ wAlbedo, wNorm });
					s_State.TypeTextureSets[slot][pairKey] = targetSet;
				}
			}
			if (!targetSet)
				targetSet = s_State.TextureSets[slot];

			if (targetSet)
				cmd->BindDescriptorSet(targetSet, 2);

			CachedFoliageGpuMesh* cachedMesh = nullptr;
			if (!mPath.empty())
			{
				CachedFoliageGpuMesh& entry = s_State.MeshCache[mPath];
				if (!entry.Attempted)
				{
					entry.Attempted = true;
					std::string loadErr;
					if (Ref<Mesh> loaded = Mesh::LoadWModel(mPath, &loadErr))
					{
						const MeshDesc& desc = loaded->GetDesc();
						if (loaded->GetVertexLayoutId() == Mesh::kVertexLayoutStandard
							&& desc.VertexData.size() >= sizeof(FoliageVertex)
							&& !desc.Indices.empty())
						{
							Rhi::BufferDesc vbDesc;
							vbDesc.Size = static_cast<uint32_t>(desc.VertexData.size());
							vbDesc.Usage = Rhi::BufferUsageVertex;
							vbDesc.Memory = Rhi::MemoryHint::DeviceLocal;
							vbDesc.InitialData = desc.VertexData.data();
							vbDesc.DebugName = "Foliage.ModelVB";
							entry.VB = device->CreateBuffer(vbDesc);

							Rhi::BufferDesc ibDesc;
							ibDesc.Size = static_cast<uint32_t>(desc.Indices.size() * sizeof(uint32_t));
							ibDesc.Usage = Rhi::BufferUsageIndex;
							ibDesc.Memory = Rhi::MemoryHint::DeviceLocal;
							ibDesc.InitialData = desc.Indices.data();
							ibDesc.DebugName = "Foliage.ModelIB";
							entry.IB = device->CreateBuffer(ibDesc);
							entry.IndexCount = static_cast<uint32_t>(desc.Indices.size());
						}
					}
				}
				if (entry.VB && entry.IB && entry.IndexCount > 0)
					cachedMesh = &entry;
			}

			if (cachedMesh)
			{
				cmd->BindVertexBuffer(0, cachedMesh->VB, 0);
				cmd->BindIndexBuffer(cachedMesh->IB, 0, Rhi::IndexType::UInt32);
				cmd->DrawIndexed(cachedMesh->IndexCount, drawInfo.InstanceCount, 0, 0, drawInfo.StartInstance);
			}
			else if (isRock && s_State.RockMeshVB && s_State.RockMeshIB)
			{
				cmd->BindVertexBuffer(0, s_State.RockMeshVB, 0);
				cmd->BindIndexBuffer(s_State.RockMeshIB, 0, Rhi::IndexType::UInt32);
				cmd->DrawIndexed(s_State.RockMeshIndexCount, drawInfo.InstanceCount, 0, 0, drawInfo.StartInstance);
			}
			else if (isBush && s_State.BushMeshVB && s_State.BushMeshIB)
			{
				cmd->BindVertexBuffer(0, s_State.BushMeshVB, 0);
				cmd->BindIndexBuffer(s_State.BushMeshIB, 0, Rhi::IndexType::UInt32);
				cmd->DrawIndexed(s_State.BushMeshIndexCount, drawInfo.InstanceCount, 0, 0, drawInfo.StartInstance);
			}
			else
			{
				cmd->BindVertexBuffer(0, s_State.DefaultMeshVB, 0);
				cmd->BindIndexBuffer(s_State.DefaultMeshIB, 0, Rhi::IndexType::UInt32);
				cmd->DrawIndexed(s_State.DefaultMeshIndexCount, drawInfo.InstanceCount, 0, 0, drawInfo.StartInstance);
			}
		}
	}
}
