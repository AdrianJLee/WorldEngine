#include "wldpch.h"
#include "World/Renderer/Mesh.h"

#include "World/Asset/WModelIO.h"
#include "World/Core/Application.h"
#include "World/Core/StringPool.h"
#include "World/Utils/Paths.h"
#include "World/Renderer/Renderer3D.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

namespace World
{
	namespace
	{
		struct StandardVertex
		{
			glm::vec3 Position;
			glm::vec3 Normal;
			glm::vec2 TexCoord;
		};
		static_assert(sizeof(StandardVertex) == 32, "StandardVertex must stay 32 bytes (stride contract)");
		static_assert(offsetof(StandardVertex, Position) == 0, "StandardVertex.Position at 0");
		static_assert(offsetof(StandardVertex, Normal) == 12, "StandardVertex.Normal at 12");
		static_assert(offsetof(StandardVertex, TexCoord) == 24, "StandardVertex.TexCoord at 24");

		struct SkinnedVertex
		{
			glm::vec3 Position;
			glm::vec3 Normal;
			glm::vec2 TexCoord;
			glm::vec4 Joints;
			glm::vec4 Weights;
		};
		static_assert(sizeof(SkinnedVertex) == 64, "SkinnedVertex must stay 64 bytes (stride contract)");
		static_assert(offsetof(SkinnedVertex, Joints) == 32, "SkinnedVertex joints must start at byte 32");
		static_assert(offsetof(SkinnedVertex, Position) == 0, "SkinnedVertex.Position at 0");
		static_assert(offsetof(SkinnedVertex, Normal) == 12, "SkinnedVertex.Normal at 12");
		static_assert(offsetof(SkinnedVertex, TexCoord) == 24, "SkinnedVertex.TexCoord at 24");
		static_assert(offsetof(SkinnedVertex, Weights) == 48, "SkinnedVertex.Weights at 48");
		static_assert(sizeof(SkinnedVertex) - offsetof(SkinnedVertex, Joints) == 32,
			"skin vertex block (joints+weights) must be 32 bytes");

		uint32_t FormatSize(Rhi::Format format)
		{
			using Rhi::Format;
			switch (format)
			{
			case Format::R32_SFLOAT: return 4;
			case Format::R32G32_SFLOAT: return 8;
			case Format::R32G32B32_SFLOAT: return 12;
			case Format::R32G32B32A32_SFLOAT: return 16;
			default: return 0;
			}
		}

		std::unordered_map<PathId, Ref<Mesh>>& WModelCache()
		{
			static std::unordered_map<PathId, Ref<Mesh>> cache;
			return cache;
		}

		std::unordered_set<PathId>& MissingWModelCache()
		{
			static std::unordered_set<PathId> missing;
			return missing;
		}
	}

	uint32_t MeshVertexLayout::GetStride(uint32_t binding) const
	{
		for (const Rhi::VertexBinding& declared : Bindings)
			if (declared.Binding == binding)
				return declared.Stride;

		uint32_t stride = 0;
		for (const Rhi::VertexAttribute& attribute : Attributes)
		{
			if (attribute.Binding != binding)
				continue;
			stride = std::max(stride, attribute.Offset + FormatSize(attribute.Format));
		}
		return stride;
	}

	MeshVertexLayout Mesh::MakeStandardLayout()
	{
		MeshVertexLayout layout;
		layout.Attributes = {
			{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(StandardVertex, Position)) },
			{ 1, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(StandardVertex, Normal)) },
			{ 2, 0, Rhi::Format::R32G32_SFLOAT, static_cast<uint32_t>(offsetof(StandardVertex, TexCoord)) },
		};
		layout.Bindings = { { 0, static_cast<uint32_t>(sizeof(StandardVertex)), false } };
		return layout;
	}

	MeshVertexLayout Mesh::MakeSkinnedLayout()
	{
		MeshVertexLayout layout;
		layout.Attributes = {
			{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(SkinnedVertex, Position)) },
			{ 1, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(SkinnedVertex, Normal)) },
			{ 2, 0, Rhi::Format::R32G32_SFLOAT, static_cast<uint32_t>(offsetof(SkinnedVertex, TexCoord)) },
			{ 3, 0, Rhi::Format::R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(SkinnedVertex, Joints)) },
			{ 4, 0, Rhi::Format::R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(SkinnedVertex, Weights)) },
		};
		layout.Bindings = { { 0, static_cast<uint32_t>(sizeof(SkinnedVertex)), false } };
		return layout;
	}

	MeshBounds Mesh::ComputeBounds(const MeshVertexLayout& layout, const std::vector<uint8_t>& vertexData)
	{
		MeshBounds bounds;
		const uint32_t stride = layout.GetStride(0);
		if (stride == 0 || vertexData.empty() || vertexData.size() % stride != 0)
			return bounds;

		uint32_t positionOffset = UINT32_MAX;
		for (const Rhi::VertexAttribute& attribute : layout.Attributes)
			if (attribute.Location == 0 && attribute.Binding == 0)
				positionOffset = attribute.Offset;
		if (positionOffset == UINT32_MAX || positionOffset + sizeof(float) * 3 > stride)
			return bounds;

		const uint32_t vertexCount = static_cast<uint32_t>(vertexData.size() / stride);
		glm::vec3 min(std::numeric_limits<float>::max());
		glm::vec3 max(std::numeric_limits<float>::lowest());
		for (uint32_t vertex = 0; vertex < vertexCount; ++vertex)
		{
			float position[3] = { 0.0f, 0.0f, 0.0f };
			std::memcpy(position, vertexData.data() + vertex * stride + positionOffset, sizeof(position));
			const glm::vec3 value(position[0], position[1], position[2]);
			min = glm::min(min, value);
			max = glm::max(max, value);
		}
		bounds.Min = min;
		bounds.Max = max;
		return bounds;
	}

	Mesh::Mesh(MeshDesc desc, MeshBounds bounds, std::vector<GpuVertexExt> vertexExt)
		: m_Desc(std::move(desc)), m_Bounds(bounds), m_VertexExt(std::move(vertexExt)) {}

	Mesh::Mesh(MeshDesc desc, MeshBounds bounds, std::vector<MeshSubmesh> submeshes,
		std::vector<MeshRange> meshes, std::vector<MeshNode> nodes, std::vector<std::string> materialSlots,
		Ref<const Asset::WModelData> skinSource, std::vector<GpuVertexExt> vertexExt,
		bool hasSkin8, std::vector<std::string> morphTargetNames,
		std::vector<float> defaultMorphWeights, std::vector<GpuMorphDelta> packedMorphDeltas)
		: m_Desc(std::move(desc)), m_Bounds(bounds), m_Submeshes(std::move(submeshes)),
		m_Meshes(std::move(meshes)), m_Nodes(std::move(nodes)), m_MaterialSlots(std::move(materialSlots)),
		m_SkinSource(std::move(skinSource)), m_VertexExt(std::move(vertexExt)), m_HasSkin8(hasSkin8),
		m_MorphTargetNames(std::move(morphTargetNames)),
		m_DefaultMorphWeights(std::move(defaultMorphWeights)),
		m_PackedMorphDeltas(std::move(packedMorphDeltas))
	{
	}

	int32_t Mesh::FindMorphTargetIndex(const std::string& name) const
	{
		for (size_t i = 0; i < m_MorphTargetNames.size(); ++i)
			if (m_MorphTargetNames[i] == name)
				return static_cast<int32_t>(i);
		return -1;
	}

	Ref<Mesh> Mesh::BuildFromWModel(Asset::WModelData data, const std::string& debugPath, std::string* error)
	{
		if (data.Vertices.empty() || data.Indices.empty())
		{
			if (error) *error = ".wmodel has no geometry";
			return nullptr;
		}
		const auto finite = [](const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		};
		if (!finite(data.Bounds.Min) || !finite(data.Bounds.Max)
			|| data.Bounds.Min.x > data.Bounds.Max.x
			|| data.Bounds.Min.y > data.Bounds.Max.y
			|| data.Bounds.Min.z > data.Bounds.Max.z)
		{
			if (error) *error = ".wmodel has invalid bounds";
			return nullptr;
		}

		MeshDesc desc;
		desc.DebugName = std::filesystem::path(debugPath).stem().string();
		desc.VertexLayoutId = data.VertexLayoutId;
		if (data.VertexLayoutId == kVertexLayoutSkinned)
		{
			if (data.SkinVertices.size() != data.Vertices.size())
			{
				if (error) *error = "skinned .wmodel has mismatched joints/weights count";
				return nullptr;
			}
			desc.Layout = MakeSkinnedLayout();
			desc.VertexData.resize(data.Vertices.size() * sizeof(SkinnedVertex));
			for (size_t vertex = 0; vertex < data.Vertices.size(); ++vertex)
			{
				auto* target = reinterpret_cast<SkinnedVertex*>(
					desc.VertexData.data() + vertex * sizeof(SkinnedVertex));
				std::memcpy(&target->Position, &data.Vertices[vertex], sizeof(StandardVertex));
				std::memcpy(&target->Joints, &data.SkinVertices[vertex],
					sizeof(SkinnedVertex) - offsetof(SkinnedVertex, Joints));
			}
		}
		else
		{
			desc.Layout = MakeStandardLayout();
			desc.VertexData.resize(data.Vertices.size() * sizeof(StandardVertex));
			std::memcpy(desc.VertexData.data(), data.Vertices.data(), desc.VertexData.size());
		}
		const bool keepSource = data.VertexLayoutId == kVertexLayoutSkinned || !data.MorphTargets.empty();
		desc.Indices = data.Indices;

		Ref<Mesh> mesh = Create(desc);
		if (!mesh)
		{
			if (error) *error = ".wmodel geometry is invalid (index out of range)";
			return nullptr;
		}

		const size_t vCount = data.Vertices.size();
		std::vector<glm::vec4> tangents = data.Tangents;
		if (tangents.size() != vCount)
		{
			tangents = Asset::WModelIO::ComputeTangentsFromArrays(
				data.Vertices.data(), vCount, data.Indices.data(), data.Indices.size());
		}
		const bool hasUv1 = data.TexCoords1.size() == vCount;
		const bool hasColors = data.Colors.size() == vCount;
		const bool hasSkin8 = (data.VertexLayoutId == kVertexLayoutSkinned)
			&& (data.SkinVertices1.size() == vCount) && !data.SkinVertices1.empty();
		std::vector<GpuVertexExt> vertexExt(vCount);
		for (size_t v = 0; v < vCount; ++v)
		{
			GpuVertexExt& ext = vertexExt[v];
			ext.Tangent = tangents[v];
			ext.Color = hasColors ? data.Colors[v] : glm::vec4(1.0f);
			if (hasSkin8)
			{
				ext.Joints1 = data.SkinVertices1[v].Joints;
				ext.Weights1 = data.SkinVertices1[v].Weights;
			}
			const glm::vec2 uv1 = hasUv1 ? data.TexCoords1[v] : data.Vertices[v].TexCoord;
			ext.TexCoord1AndPad = glm::vec4(uv1.x, uv1.y, 0.0f, 0.0f);
		}

		std::vector<std::string> morphNames;
		std::vector<float> defaultMorphWeights;
		std::vector<GpuMorphDelta> packedMorphDeltas;
		if (!data.MorphTargets.empty() && vCount > 0u)
		{
			const size_t tCount = std::min<size_t>(data.MorphTargets.size(), Asset::WModelIO::kMaxMorphTargets);
			morphNames.reserve(tCount);
			defaultMorphWeights.resize(tCount, 0.0f);
			packedMorphDeltas.resize(tCount * vCount);
			for (size_t t = 0; t < tCount; ++t)
			{
				const Asset::WModelMorphTarget& mt = data.MorphTargets[t];
				morphNames.push_back(mt.Name.empty() ? ("MorphTarget_" + std::to_string(t)) : mt.Name);
				if (t < data.DefaultMorphWeights.size())
					defaultMorphWeights[t] = data.DefaultMorphWeights[t];
				const bool hasP = mt.PositionDeltas.size() == vCount;
				const bool hasN = mt.NormalDeltas.size() == vCount;
				const bool hasT = mt.TangentDeltas.size() == vCount;
				for (size_t v = 0; v < vCount; ++v)
				{
					GpuMorphDelta& dst = packedMorphDeltas[t * vCount + v];
					if (hasP) dst.DeltaPos = glm::vec4(mt.PositionDeltas[v], 0.0f);
					if (hasN) dst.DeltaNormal = glm::vec4(mt.NormalDeltas[v], 0.0f);
					if (hasT) dst.DeltaTangent = glm::vec4(mt.TangentDeltas[v], 0.0f);
				}
			}
		}

		std::vector<MeshSubmesh> submeshes;
		submeshes.reserve(data.Submeshes.size());
		for (const Asset::WModelSubmesh& source : data.Submeshes)
			submeshes.push_back({ source.IndexOffset, source.IndexCount, source.MaterialSlot,
				MeshBounds { source.Bounds.Min, source.Bounds.Max } });
		std::vector<MeshRange> ranges;
		ranges.reserve(data.Meshes.size());
		for (const Asset::WModelMeshRange& source : data.Meshes)
			ranges.push_back({ source.FirstSubmesh, source.SubmeshCount });
		std::vector<MeshNode> nodes;
		nodes.reserve(data.Nodes.size());
		for (const Asset::WModelNode& source : data.Nodes)
			nodes.push_back({ source.Parent, source.MeshIndex, source.Translation, source.Rotation,
				source.Scale, source.Name });

		const MeshBounds bounds { data.Bounds.Min, data.Bounds.Max };
		std::vector<std::string> materialSlots = data.MaterialSlots;
		{
			std::string normModelPath = debugPath;
			std::replace(normModelPath.begin(), normModelPath.end(), '\\', '/');
			const bool isEngineModel = normModelPath.rfind("engine/", 0) == 0
				|| normModelPath.rfind("Engine/", 0) == 0;
			if (isEngineModel)
			{
				std::error_code ec;
				const bool hasVfs = Application::HasInstance();
				for (std::string& slot : materialSlots)
				{
					if (slot.empty()) continue;
					std::replace(slot.begin(), slot.end(), '\\', '/');
					if (slot.rfind("engine/", 0) == 0 || slot.rfind("Engine/", 0) == 0)
						continue;
					const bool onEngineDisk = !World::Paths::EngineContentRoot().empty()
						&& std::filesystem::exists(World::Paths::EngineContentRoot() / slot, ec);
					const bool inEngineVfs = hasVfs
						&& Application::Get().GetContext().Vfs().Exists("engine/" + slot);
					if (onEngineDisk || inEngineVfs)
					{
						slot = "engine/" + slot;
					}
				}
			}
		}
		Ref<const Asset::WModelData> skinSource;
		if (keepSource)
			skinSource = CreateRef<const Asset::WModelData>(std::move(data));

		if (error) error->clear();
		return Ref<Mesh>(new Mesh(std::move(desc), bounds,
			std::move(submeshes), std::move(ranges), std::move(nodes), std::move(materialSlots),
			std::move(skinSource), std::move(vertexExt), hasSkin8,
			std::move(morphNames), std::move(defaultMorphWeights), std::move(packedMorphDeltas)));
	}

	bool Mesh::AdoptWModel(PathId path, Ref<Mesh> mesh)
	{
		if (!path.IsValid() || !mesh)
			return false;
		MissingWModelCache().erase(path);
		auto& cache = WModelCache();
		if (cache.find(path) != cache.end())
			return false;
		cache.emplace(path, std::move(mesh));
		return true;
	}

	Ref<Mesh> Mesh::FindCachedWModel(const std::string& path)
	{
		if (path.empty())
			return nullptr;
		return FindCachedWModel(StringPool::Get().InternPath(path));
	}

	Ref<Mesh> Mesh::FindCachedWModel(PathId path)
	{
		if (!path.IsValid())
			return nullptr;
		auto& cache = WModelCache();
		const auto cached = cache.find(path);
		return cached != cache.end() ? cached->second : nullptr;
	}

	bool Mesh::IsWModelMissing(const std::string& path)
	{
		if (path.empty())
			return false;
		return IsWModelMissing(StringPool::Get().InternPath(path));
	}

	bool Mesh::IsWModelMissing(PathId path)
	{
		if (!path.IsValid())
			return false;
		return MissingWModelCache().count(path) > 0;
	}

	bool Mesh::UpdateMutableGeometry(std::vector<uint8_t> vertexData, const MeshBounds& bounds,
		std::vector<GpuVertexExt> vertexExt)
	{
		if (vertexData.size() != m_Desc.VertexData.size())
			return false;
		if (vertexExt.size() != m_VertexExt.size())
			return false;
		m_Desc.VertexData = std::move(vertexData);
		m_Bounds = bounds;
		m_VertexExt = std::move(vertexExt);
		return true;
	}

	Ref<Mesh> Mesh::LoadWModel(const std::string& path, std::string* error)
	{
		if (path.empty())
		{
			if (error) *error = "path is empty";
			return nullptr;
		}

		const PathId key = StringPool::Get().InternPath(path);
		auto& cache = WModelCache();
		const auto cached = cache.find(key);
		if (cached != cache.end())
		{
			if (error) error->clear();
			return cached->second;
		}
		if (MissingWModelCache().count(key) > 0)
		{
			if (error) *error = "Mesh unavailable (cached miss): '" + path + "'";
			return nullptr;
		}

		Asset::WModelData data;
		std::string loadError;
		if (!Asset::WModelIO::ReadFile(path, data, &loadError))
		{
			MissingWModelCache().insert(key);
			if (error) *error = loadError;
			return nullptr;
		}

		Ref<Mesh> result = BuildFromWModel(std::move(data), path, error);
		if (!result)
		{
			MissingWModelCache().insert(key);
			if (error) *error = "'" + path + "': " + *error;
			return nullptr;
		}
		cache.emplace(key, result);
		return result;
	}

	Ref<Mesh> Mesh::LoadWModel(PathId path, std::string* error)
	{
		if (!path.IsValid())
		{
			if (error) *error = "path is empty";
			return nullptr;
		}

		auto& cache = WModelCache();
		const auto cached = cache.find(path);
		if (cached != cache.end())
		{
			if (error) error->clear();
			return cached->second;
		}
		if (MissingWModelCache().count(path) > 0)
		{
			if (error) *error = "Mesh unavailable (cached miss): '" + StringPool::Get().PathOf(path) + "'";
			return nullptr;
		}

		return LoadWModel(StringPool::Get().PathOf(path), error);
	}
	bool Mesh::EvictWModel(PathId path)
	{
		MissingWModelCache().erase(path);
		auto& cache = WModelCache();
		const auto found = cache.find(path);
		if (found == cache.end())
			return false;

		Ref<Mesh> victim = std::move(found->second);
		cache.erase(found);
		Renderer3D::PurgeMeshGpu(victim.get());
		return true;
	}
	void Mesh::ClearWModelCache()
	{
		WModelCache().clear();
		MissingWModelCache().clear();
	}

	Ref<Mesh> Mesh::Create(const MeshDesc& desc)
	{
		const uint32_t stride = desc.Layout.GetStride(0);
		if (stride == 0 || desc.VertexData.empty())
			return nullptr;
		if (desc.VertexData.size() % stride != 0)
			return nullptr;

		const uint32_t vertexCount = static_cast<uint32_t>(desc.VertexData.size() / stride);
		for (const uint32_t index : desc.Indices)
			if (index >= vertexCount)
				return nullptr;

		std::vector<GpuVertexExt> vertexExt;
		if (stride == sizeof(StandardVertex) && desc.Layout.Attributes.size() >= 3 && !desc.Indices.empty())
		{
			const auto* verts = reinterpret_cast<const Asset::WModelVertex*>(desc.VertexData.data());
			const std::vector<glm::vec4> tangents = Asset::WModelIO::ComputeTangentsFromArrays(
				verts, vertexCount, desc.Indices.data(), desc.Indices.size());
			vertexExt.resize(vertexCount);
			for (uint32_t v = 0; v < vertexCount; ++v)
			{
				vertexExt[v].Tangent = tangents[v];
				vertexExt[v].Color = glm::vec4(1.0f);
				vertexExt[v].TexCoord1AndPad = glm::vec4(verts[v].TexCoord.x, verts[v].TexCoord.y, 0.0f, 0.0f);
			}
		}
		return Ref<Mesh>(new Mesh(desc, ComputeBounds(desc.Layout, desc.VertexData), std::move(vertexExt)));
	}

	uint32_t Mesh::GetVertexCount() const
	{
		if (m_StreamVertexCount)
			return m_StreamVertexCount;
		const uint32_t stride = m_Desc.Layout.GetStride(0);
		return stride == 0 ? 0 : static_cast<uint32_t>(m_Desc.VertexData.size() / stride);
	}

	Ref<Mesh> Mesh::CreateUnitCube(float size)
	{
		const float h = size * 0.5f;
		struct Face
		{
			glm::vec3 Normal;
			glm::vec3 Corners[4];
		};
		const Face faces[6] = {
			{ {  0,  0,  1 }, { { -h, -h,  h }, {  h, -h,  h }, {  h,  h,  h }, { -h,  h,  h } } },
			{ {  0,  0, -1 }, { {  h, -h, -h }, { -h, -h, -h }, { -h,  h, -h }, {  h,  h, -h } } },
			{ {  1,  0,  0 }, { {  h, -h,  h }, {  h, -h, -h }, {  h,  h, -h }, {  h,  h,  h } } },
			{ { -1,  0,  0 }, { { -h, -h, -h }, { -h, -h,  h }, { -h,  h,  h }, { -h,  h, -h } } },
			{ {  0,  1,  0 }, { { -h,  h,  h }, {  h,  h,  h }, {  h,  h, -h }, { -h,  h, -h } } },
			{ {  0, -1,  0 }, { { -h, -h, -h }, {  h, -h, -h }, {  h, -h,  h }, { -h, -h,  h } } },
		};
		const glm::vec2 uvs[4] = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } };

		MeshDesc desc;
		desc.DebugName = "UnitCube";
		desc.Layout = MakeStandardLayout();
		desc.VertexData.resize(sizeof(StandardVertex) * 24);
		auto* vertices = reinterpret_cast<StandardVertex*>(desc.VertexData.data());
		for (uint32_t face = 0; face < 6; ++face)
			for (uint32_t corner = 0; corner < 4; ++corner)
			{
				StandardVertex& vertex = vertices[face * 4 + corner];
				vertex.Position = faces[face].Corners[corner];
				vertex.Normal = faces[face].Normal;
				vertex.TexCoord = uvs[corner];
			}
		desc.Indices.reserve(36);
		for (uint32_t face = 0; face < 6; ++face)
		{
			const uint32_t base = face * 4;
			desc.Indices.insert(desc.Indices.end(),
				{ base + 0, base + 1, base + 2, base + 0, base + 2, base + 3 });
		}
		return Create(desc);
	}

	Ref<Mesh> Mesh::CreateUnitPlane(float size)
	{
		const float h = size * 0.5f;
		MeshDesc desc;
		desc.DebugName = "UnitPlane";
		desc.Layout = MakeStandardLayout();
		desc.VertexData.resize(sizeof(StandardVertex) * 4);
		auto* vertices = reinterpret_cast<StandardVertex*>(desc.VertexData.data());
		vertices[0] = { { -h, 0.0f, -h }, { 0, 1, 0 }, { 0, 1 } };
		vertices[1] = { {  h, 0.0f, -h }, { 0, 1, 0 }, { 1, 1 } };
		vertices[2] = { {  h, 0.0f,  h }, { 0, 1, 0 }, { 1, 0 } };
		vertices[3] = { { -h, 0.0f,  h }, { 0, 1, 0 }, { 0, 0 } };
		desc.Indices = { 0, 2, 1, 2, 0, 3 };
		return Create(desc);
	}

	Ref<Mesh> Mesh::CreateUnitSphere(float size, uint32_t segments, uint32_t rings)
	{
		segments = std::max(3u, segments);
		rings = std::max(2u, rings);
		const float radius = size * 0.5f;

		MeshDesc desc;
		desc.DebugName = "UnitSphere";
		desc.Layout = MakeStandardLayout();

		const uint32_t vertexColumns = segments + 1;
		const uint32_t vertexRows = rings + 1;
		desc.VertexData.resize(sizeof(StandardVertex) * vertexColumns * vertexRows);
		auto* vertices = reinterpret_cast<StandardVertex*>(desc.VertexData.data());

		constexpr float kPi = 3.14159265358979323846f;
		for (uint32_t row = 0; row < vertexRows; ++row)
		{
			const float v = static_cast<float>(row) / static_cast<float>(rings);
			const float phi = v * kPi;
			const float sinPhi = std::sin(phi);
			const float cosPhi = std::cos(phi);
			for (uint32_t column = 0; column < vertexColumns; ++column)
			{
				const float u = static_cast<float>(column) / static_cast<float>(segments);
				const float theta = u * 2.0f * kPi;
				const glm::vec3 normal { sinPhi * std::cos(theta), cosPhi, sinPhi * std::sin(theta) };
				StandardVertex& vertex = vertices[row * vertexColumns + column];
				vertex.Position = normal * radius;
				vertex.Normal = normal;
				vertex.TexCoord = { u, v };
			}
		}

		desc.Indices.reserve(static_cast<size_t>(segments) * rings * 6);
		for (uint32_t row = 0; row < rings; ++row)
		{
			for (uint32_t column = 0; column < segments; ++column)
			{
				const uint32_t a = row * vertexColumns + column;
				const uint32_t b = a + 1;
				const uint32_t c = a + vertexColumns;
				const uint32_t d = c + 1;
				desc.Indices.insert(desc.Indices.end(), { a, b, c, b, d, c });
			}
		}
		return Create(desc);
	}
}
