#include "wldpch.h"
#include "World/Renderer/LocalVolumeSurface.h"

#include "World/Physics/Deformation/LocalVolume.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Renderer/FrustumCull.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Skinning.h"
#include "World/Scene/Components.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace World
{
	namespace
	{
		// Both layouts start with WModelVertex. Use byte copies so that reading
		// the common prefix never aliases a skinned vertex as a different type.
		using Vertex = Asset::WModelVertex;
		using Skin = Asset::WModelSkinVertex;
		static_assert(sizeof(Vertex) == 32 && sizeof(Vertex) + sizeof(Skin) == 64);

		bool FinitePoint(const glm::vec3& p)
		{
			return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
		}

		void Include(MeshBounds& bounds, const glm::vec3& p)
		{
			bounds.Min = glm::min(bounds.Min, p);
			bounds.Max = glm::max(bounds.Max, p);
		}

		MeshBounds IndexedBounds(const std::vector<glm::vec3>& points,
			const std::vector<uint32_t>& indices, const MeshSubmesh& submesh)
		{
			MeshBounds result { glm::vec3(FLT_MAX), glm::vec3(-FLT_MAX) };
			const size_t end = size_t(submesh.IndexOffset) + submesh.IndexCount;
			for (size_t i = submesh.IndexOffset; i < end; ++i)
				Include(result, points[indices[i]]);
			return result;
		}

		glm::vec3 AreaNormal(const std::vector<glm::vec3>& p, const uint32_t* triangle)
		{
			return glm::cross(p[triangle[1]] - p[triangle[0]], p[triangle[2]] - p[triangle[0]]);
		}
	}

	struct LocalVolumeSurface::Instance
	{
		struct Slot
		{
			Ref<Mesh> Surface;
			uint64_t Revision = 0;
			uint64_t LastSubmission = UINT64_MAX;
			bool Dirty = false;

			void Retire()
			{
				if (Surface) Renderer3D::PurgeMeshGpu(Surface.get());
				*this = {};
			}
		};

		Ref<Mesh> SourceMesh;
		glm::vec3 Center {}, HalfExtents {};
		MeshBounds ModelBounds;
		std::vector<glm::vec3> Bind, Positions, BindNormals, NormalDeltas, Posed;
		std::vector<uint32_t> Samples, Faces, Shaded;
		VertexRanges UploadRanges;
		std::vector<GpuSkinBone> Bones;
		std::array<Slot, Renderer::FramesInFlight> Slots;
		Slot* Current = nullptr;

		~Instance()
		{
			for (Slot& slot : Slots) slot.Retire();
		}

		bool Prepare(const Ref<Mesh>& source, const LocalVolumeFrame& frame)
		{
			const auto& desc = source->GetDesc();
			const size_t count = source->GetVertexCount();
			const uint32_t stride = desc.Layout.GetStride();
			const bool standard = desc.VertexLayoutId == Mesh::kVertexLayoutStandard && stride == sizeof(Vertex);
			const bool skinned = desc.VertexLayoutId == Mesh::kVertexLayoutSkinned && stride == sizeof(Vertex) + sizeof(Skin);
			if ((!standard && !skinned) || !count || desc.VertexData.size() != count * stride ||
				desc.Indices.empty() || desc.Indices.size() % 3 != 0 ||
				(source->HasVertexExt() && source->GetVertexExt().size() != count))
				return false;
			for (const auto& sm : source->GetSubmeshes())
				if (size_t(sm.IndexOffset) + sm.IndexCount > desc.Indices.size()) return false;

			SourceMesh = source;
			Center = frame.Center;
			HalfExtents = frame.HalfExtents;
			Bind.resize(count);
			std::vector<uint8_t> mask(count);
			for (uint32_t i = 0; i < count; ++i)
			{
				std::memcpy(&Bind[i], desc.VertexData.data() + size_t(i) * stride, sizeof(glm::vec3));
				if (!FinitePoint(Bind[i])) return false;
				if (glm::all(glm::lessThan(glm::abs(Bind[i] - Center), HalfExtents)))
				{
					Samples.push_back(i);
					mask[i] = 1;
				}
			}

			// Cache the rest one-ring. A vertex just outside the volume can
			// share a face with a moving vertex, but must stay at its bind point.
			Positions = Bind;
			BindNormals.assign(count, glm::vec3(0.0f));
			NormalDeltas.assign(count, glm::vec3(0.0f));
			for (size_t i = 0; i < desc.Indices.size(); i += 3)
			{
				const uint32_t* tri = desc.Indices.data() + i;
				if (tri[0] >= count || tri[1] >= count || tri[2] >= count) return false;
				const glm::vec3 normal = AreaNormal(Bind, tri);
				for (int j = 0; j < 3; ++j) BindNormals[tri[j]] += normal;
				if ((mask[tri[0]] | mask[tri[1]] | mask[tri[2]]) & 1)
				{
					Faces.push_back(static_cast<uint32_t>(i));
					for (int j = 0; j < 3; ++j) mask[tri[j]] |= 2;
				}
			}
			// Amortize tiny writes across split vertices. The mannequin's
			// chest patch spans 169 disjoint runs but just 9 such block runs.
			constexpr size_t block = 128;
			for (uint32_t i = 0; i < count; ++i)
			{
				if (mask[i] & 2) Shaded.push_back(i);
				if (!mask[i]) continue;
				const size_t first = (i / block) * block;
				const size_t end = std::min(first + block, count);
				if (UploadRanges.empty() || first > UploadRanges.back().second)
					UploadRanges.emplace_back(first, end);
				else
					UploadRanges.back().second = end;
			}
			return true;
		}

		// Only culling needs CPU pose positions. The actual vertex stream
		// remains in bind space and the normal GPU morph + skin path runs once.
		void PoseForBounds(const FrameMeshDraw& draw, const std::vector<float>* weights)
		{
			const Mesh& mesh = *SourceMesh;
			const size_t count = Positions.size();
			const size_t boneCount = (draw.Palette && mesh.GetVertexLayoutId() == Mesh::kVertexLayoutSkinned)
				? std::min<size_t>(draw.Palette->size(), Renderer3D::MaxBonePalette) : 0;
			const bool dqs = draw.SkinningMode == 1;
			const auto& deltas = mesh.GetPackedMorphDeltas();
			const size_t targets = weights
				? std::min<size_t>({ weights->size(), Renderer3D::MaxMorphTargets, deltas.size() / count }) : 0;
			Posed.clear();
			for (size_t t = 0; t < targets; ++t)
			{
				const float w = (*weights)[t];
				if (std::abs(w) <= 1.e-5f) continue;
				if (Posed.empty()) Posed = Positions;
				const auto* target = deltas.data() + t * count;
				for (size_t i = 0; i < count; ++i)
					Posed[i] += glm::vec3(target[i].DeltaPos) * w;
			}
			if (!boneCount) return;

			if (dqs)
			{
				Bones.resize(boneCount);
				for (size_t j = 0; j < boneCount; ++j)
					Bones[j] = BuildGpuSkinBone((*draw.Palette)[j], (*draw.Palette)[j]);
			}
			const bool skin8 = mesh.HasSkin8() && mesh.HasVertexExt();
			const size_t stride = mesh.GetLayout().GetStride();
			const auto* bytes = mesh.GetDesc().VertexData.data();
			if (Posed.empty()) Posed = Positions;
			for (size_t i = 0; i < count; ++i)
			{
				Skin skin;
				std::memcpy(&skin, bytes + i * stride + sizeof(Vertex), sizeof(skin));
				uint32_t joints[8];
				float influences[8];
				const uint32_t n = skin8 ? 8u : 4u;
				for (uint32_t j = 0; j < n; ++j)
				{
					const float joint = j < 4 ? skin.Joints[j] : mesh.GetVertexExt()[i].Joints1[j - 4];
					joints[j] = std::isfinite(joint)
						? static_cast<uint32_t>(std::clamp(std::round(joint), 0.0f, float(boneCount - 1))) : 0;
					influences[j] = j < 4 ? skin.Weights[j] : mesh.GetVertexExt()[i].Weights1[j - 4];
				}
				glm::vec3 result(0.0f);
				if (dqs)
					result = SkinPointDualQuaternion(Posed[i], Bones.data(), static_cast<uint32_t>(boneCount),
						joints, influences, n);
				else
					for (uint32_t j = 0; j < n; ++j)
						if (influences[j] != 0.0f)
							result += glm::vec3((*draw.Palette)[joints[j]] * glm::vec4(Posed[i], 1.0f)) * influences[j];
				if (FinitePoint(result)) Posed[i] = result;
			}
		}

		void ApplyDraws(FrameMeshDraw* draws, size_t count, const Ref<Mesh>& mesh)
		{
			const auto* defaults = &mesh->GetDefaultMorphWeights();
			const auto* active = draws->MorphWeights && !draws->MorphWeights->empty() ? draws->MorphWeights : defaults;
			const bool separateShadow = !draws->ApplyMorphToShadow && active != defaults && mesh->HasMorphTargets();
			ModelBounds = { glm::vec3(FLT_MAX), glm::vec3(-FLT_MAX) };
			for (int pass = 0; pass < (separateShadow ? 2 : 1); ++pass)
			{
				PoseForBounds(*draws, pass == 0 ? active : defaults);
				for (size_t d = 0; d < count; ++d)
				{
					auto& draw = draws[d];
					draw.MeshAsset = mesh;
					// MeshRenderer also accepts a skinned model in its bind pose.
					// All passes must select the same vertex stride for it.
					draw.Skinned = mesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned;
					const auto* sm = draw.SubmeshIndex < mesh->GetSubmeshes().size()
						? &mesh->GetSubmeshes()[draw.SubmeshIndex] : nullptr;
					MeshBounds bounds = sm ? sm->Bounds : mesh->GetBounds();
					if (!Posed.empty())
					{
						if (sm && sm->IndexCount)
							bounds = IndexedBounds(Posed, mesh->GetDesc().Indices, *sm);
						else
						{
							bounds = { glm::vec3(FLT_MAX), glm::vec3(-FLT_MAX) };
							for (const auto& p : Posed) Include(bounds, p);
						}
					}
					if (pass == 0)
					{
						Include(ModelBounds, bounds.Min);
						Include(ModelBounds, bounds.Max);
					}
					glm::vec3 low, high;
					TransformAabb(*draw.Model, bounds.Min, bounds.Max, low, high);
					draw.WorldMin = pass == 0 ? low : glm::min(draw.WorldMin, low);
					draw.WorldMax = pass == 0 ? high : glm::max(draw.WorldMax, high);
				}
			}
		}
	};

	struct LocalVolumeSurface::Cache
	{
		Cache() = default;
		Cache(const Cache&) = delete;
		Cache& operator=(const Cache&) = delete;
		std::unordered_map<entt::entity, Instance> Instances;
	};

	Ref<Mesh> LocalVolumeSurface::Resolve(Instance& instance, const Ref<Mesh>& source, const LocalVolumeFrame& frame)
	{
		auto& slot = instance.Slots[Renderer::FrameSlot()];
		instance.Current = &slot;
		if (slot.Surface && frame.Revision && slot.Revision == frame.Revision)
			return slot.Surface;

		// BeginFrame only waits for this slot. A second extraction in the
		// same frame or a re-submission of an older extract can still be live.
		if (slot.LastSubmission != UINT64_MAX &&
			(slot.LastSubmission >= Renderer::FrameNumber() ||
			 slot.LastSubmission % Renderer::FramesInFlight != Renderer::FrameSlot()))
			slot.Retire();

		if (!slot.Surface)
		{
			slot.Surface.reset(new Mesh(source->m_Desc, source->m_Bounds, source->m_Submeshes,
				source->m_Meshes, source->m_Nodes, source->m_MaterialSlots, source->m_SkinSource,
				source->m_VertexExt, source->m_HasSkin8, source->m_MorphTargetNames,
				source->m_DefaultMorphWeights, {}));
			slot.Surface->m_LocalVolumeSource = source;
			slot.Surface->m_Desc.DebugName += ".LocalVolume";
		}

		Mesh& mesh = *slot.Surface;
		const auto& indices = source->m_Desc.Indices;
		const size_t stride = source->GetLayout().GetStride();
		auto& points = instance.Positions;
		for (uint32_t i : instance.Samples)
		{
			const glm::vec3& rest = instance.Bind[i];
			points[i] = rest + LocalVolumeSystem::SampleOffset(frame, rest);
			if (!FinitePoint(points[i])) return nullptr;
			std::memcpy(mesh.m_Desc.VertexData.data() + i * stride, &points[i], sizeof(glm::vec3));
		}

		auto& deltas = instance.NormalDeltas;
		for (uint32_t i : instance.Shaded) deltas[i] = glm::vec3(0.0f);
		for (uint32_t face : instance.Faces)
		{
			const uint32_t* tri = indices.data() + face;
			const glm::vec3 change = AreaNormal(points, tri) - AreaNormal(instance.Bind, tri);
			for (int j = 0; j < 3; ++j) deltas[tri[j]] += change;
		}
		for (uint32_t i : instance.Shaded)
		{
			// Rotate the authored shading frame by the change in geometric
			// normal. This retains hard edges, split UVs and tangent handedness.
			const size_t offset = i * stride + offsetof(Vertex, Normal);
			glm::vec3 normal;
			std::memcpy(&normal, source->m_Desc.VertexData.data() + offset, sizeof(normal));
			const glm::vec3& before = instance.BindNormals[i];
			const glm::vec3 after = before + deltas[i];
			glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
			if (before != after && glm::dot(before, before) > 1.e-24f && glm::dot(after, after) > 1.e-24f)
				rotation = glm::quat(glm::normalize(before), glm::normalize(after));
			normal = rotation * normal;
			if (!FinitePoint(normal)) return nullptr;
			std::memcpy(mesh.m_Desc.VertexData.data() + offset, &normal, sizeof(normal));
			if (mesh.HasVertexExt())
			{
				const auto& tangent = source->m_VertexExt[i].Tangent;
				mesh.m_VertexExt[i].Tangent = glm::vec4(rotation * glm::vec3(tangent), tangent.w);
			}
		}
		mesh.m_Bounds = { glm::vec3(FLT_MAX), glm::vec3(-FLT_MAX) };
		for (const auto& p : points) Include(mesh.m_Bounds, p);
		for (auto& sm : mesh.m_Submeshes)
			if (sm.IndexCount) sm.Bounds = IndexedBounds(points, indices, sm);
		slot.Revision = frame.Revision;
		slot.Dirty = true;
		return slot.Surface;
	}

	void LocalVolumeSurface::Extract(const Scene& scene, entt::registry& registry, FrameExtract& extract)
	{
		auto* cache = registry.ctx().find<Cache>();
		if (std::as_const(registry).view<DeformableComponent>().empty())
		{
			if (cache) Clear(registry);
			return;
		}
		if (cache)
			for (auto& pair : cache->Instances) pair.second.Current = nullptr;

		// SceneRenderer emits one contiguous range per original model. Swap
		// only its mesh and bounds, retaining submesh/material/pose/ID data.
		auto& draws = extract.Draws;
		for (size_t first = 0, end = 0; first < draws.size(); first = end)
		{
			const entt::entity owner = draws[first].Entity;
			end = first + 1;
			while (end < draws.size() && draws[end].Entity == owner) ++end;
			if (!registry.all_of<DeformableComponent>(owner)) continue;
			const auto* frame = LocalVolumeSystem::GetFrame(scene, owner);
			if (!frame) continue;
			const Ref<Mesh> source = draws[first].MeshAsset;
			if (!source || Source(*source) || !draws[first].Model) continue;
			if (!cache) cache = &registry.ctx().emplace<Cache>();
			auto& instances = cache->Instances;
			auto it = instances.find(owner);
			if (it != instances.end() && (it->second.SourceMesh != source ||
				it->second.Center != frame->Center || it->second.HalfExtents != frame->HalfExtents))
			{
				instances.erase(it);
				it = instances.end();
			}
			if (it == instances.end())
			{
				it = instances.try_emplace(owner).first;
				if (!it->second.Prepare(source, *frame))
				{
					WLD_CORE_WARN("Local volume: unsupported or invalid mesh '{}'", source->GetDesc().DebugName);
					instances.erase(it);
					continue;
				}
			}
			auto& instance = it->second;
			if (Ref<Mesh> surface = Resolve(instance, source, *frame))
				instance.ApplyDraws(draws.data() + first, end - first, surface);
			else
			{
				WLD_CORE_WARN("Local volume: invalid surface for '{}'", source->GetDesc().DebugName);
				instances.erase(it);
			}
		}
		if (!cache) return;
		for (auto it = cache->Instances.begin(); it != cache->Instances.end();)
			if (!it->second.Current) it = cache->Instances.erase(it);
			else ++it;
		if (cache->Instances.empty()) Clear(registry);
	}

	void LocalVolumeSurface::MarkSubmitted(entt::registry& registry)
	{
		auto* cache = registry.ctx().find<Cache>();
		if (!cache) return;
		for (auto& pair : cache->Instances)
		{
			auto& slot = *pair.second.Current;
			if (slot.Dirty)
			{
				if (!Upload(slot.Surface, pair.second.UploadRanges))
				{
					Renderer3D::PurgeMeshGpu(slot.Surface.get());
					WLD_CORE_WARN("Local volume: failed to upload '{}'", slot.Surface->GetDesc().DebugName);
				}
				slot.Dirty = false;
			}
			slot.LastSubmission = Renderer::FrameNumber();
		}
	}

	bool LocalVolumeSurface::Clear(entt::registry& registry)
	{
		return registry.ctx().erase<Cache>();
	}

	const MeshBounds* LocalVolumeSurface::FindBounds(const entt::registry& registry, entt::entity owner)
	{
		const auto* cache = registry.ctx().find<Cache>();
		if (!cache) return nullptr;
		const auto it = cache->Instances.find(owner);
		return it == cache->Instances.end() ? nullptr : &it->second.ModelBounds;
	}
}
