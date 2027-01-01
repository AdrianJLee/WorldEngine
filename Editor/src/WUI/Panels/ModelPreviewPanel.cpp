#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "MaterialEditorPanel_DraftIO.h"
#include "WUI/Common/AdaptiveToolbar.h"
#include "WUI/Common/PanelTargets.h"
namespace
{
	template<typename T, typename = void>
	struct HasCollisionMember : std::false_type {};

	template<typename T>
	struct HasCollisionMember<T, std::void_t<decltype(std::declval<T>().Collision)>> : std::true_type {};
}

#include "WUI/Panels/ModelPreviewPanel.h"
#include "World/Asset/AssetThumbnailCache.h"
#include "WUI/Panels/ViewportPanel.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/EditorAssetTypes.h"
#include <glm/gtc/quaternion.hpp>

#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/ProjectionConventions.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/AssetHotReload.h"
#include "World/Asset/FbxImporter.h"
#include "World/Asset/GltfImporter.h"
#include "World/Asset/ModelExporter.h"
#include "World/Utils/PlatformUtils.h"
#include "World/Asset/ObjImporter.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/SkeletonRetargeter.h"
#include "World/Core/Application.h"
#include "World/Core/Sha256.h"
#include "World/Core/KeyCodes.h"
#include "World/Profiling/ProfilingMacros.h"
#include "World/Utils/Paths.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiWidgets.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <sstream>

namespace World
{
	namespace
	{
		Wui::WuiColor Alpha(Wui::WuiColor color, float alpha)
		{
			color.A = alpha;
			return color;
		}

		std::string FormatNumber(size_t n)
		{
			std::string s = std::to_string(n);
			int insertPosition = static_cast<int>(s.length()) - 3;
			while (insertPosition > 0)
			{
				s.insert(static_cast<size_t>(insertPosition), ",");
				insertPosition -= 3;
			}
			return s;
		}

		std::string ToLower(std::string_view s)
		{
			std::string result(s);
			std::transform(result.begin(), result.end(), result.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return result;
		}
		std::string EllipsizeToWidthLocal(Wui::WuiContext& ctx, const std::string& text,
			float maxWidth, float fontSize)
		{
			if (text.empty() || maxWidth <= 0.0f)
				return std::string();
			if (ctx.MeasureTextWidth(text, fontSize) <= maxWidth)
				return text;
			const float ellipsisWidth = ctx.MeasureTextWidth("…", fontSize);
			std::string result;
			float width = 0.0f;
			for (size_t index = 0; index < text.size();)
			{
				size_t length = 1;
				const unsigned char lead = static_cast<unsigned char>(text[index]);
				if (lead >= 0xF0) length = 4;
				else if (lead >= 0xE0) length = 3;
				else if (lead >= 0xC0) length = 2;
				length = std::min(length, text.size() - index);
				const std::string glyph = text.substr(index, length);
				const float glyphWidth = ctx.MeasureTextWidth(glyph, fontSize);
				if (width + glyphWidth + ellipsisWidth > maxWidth)
					break;
				result += glyph;
				width += glyphWidth;
				index += length;
			}
			return result + "…";
		}

		std::string ModelStem(const std::string& logicalPath)
		{
			std::string stem;
			for (const char c : std::filesystem::path(logicalPath).stem().string())
				stem += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
			return stem.empty() ? "model" : stem;
		}

		std::filesystem::path ResolveModelSourceDiskPath(const std::string& logicalPath)
		{
			if (logicalPath.empty())
				return {};
			if (logicalPath.rfind("engine/content/", 0) == 0 || logicalPath.rfind("Engine/content/", 0) == 0)
			{
				const std::filesystem::path& engRoot = Paths::EngineContentRoot();
				if (!engRoot.empty())
					return engRoot / logicalPath.substr(15);
			}
			if (logicalPath.rfind("engine/", 0) == 0 || logicalPath.rfind("Engine/", 0) == 0)
			{
				const std::filesystem::path& engRoot = Paths::EngineContentRoot();
				if (!engRoot.empty())
					return engRoot / logicalPath.substr(7);
			}
			const std::filesystem::path assetPath = Paths::AssetRoot() / logicalPath;
			std::error_code ec;
			if (std::filesystem::is_regular_file(assetPath, ec))
				return assetPath;
			const std::filesystem::path& engRoot = Paths::EngineContentRoot();
			if (!engRoot.empty())
			{
				const std::filesystem::path engPath = engRoot / logicalPath;
				if (std::filesystem::is_regular_file(engPath, ec))
					return engPath;
			}
			return assetPath;
		}

		std::filesystem::path ModelAssetTarget(const std::string& logical)
		{
			const auto path = std::filesystem::u8path(logical);
			if (path.is_absolute()) return path.lexically_normal();
			for (const auto& part : path)
				if (part == "..") return {};
			if (logical.rfind("assets/", 0) == 0)
				return Paths::AssetRoot() / std::filesystem::u8path(logical.substr(7));
			if (logical.rfind("engine/", 0) == 0 || logical.rfind("Engine/", 0) == 0)
				return ResolveModelSourceDiskPath(logical);
			return Paths::AssetRoot() / path;
		}

		const uint8_t* AssetBytes(const std::string& bytes)
		{
			return reinterpret_cast<const uint8_t*>(bytes.data());
		}

		std::string AssetString(const std::vector<uint8_t>& bytes)
		{
			return std::string(bytes.begin(), bytes.end());
		}

		bool MatchesModelVersion(const std::filesystem::path& file, const std::string& digest, std::string& bytes)
		{
			return !digest.empty() && AssetDraftIO::Read(file, bytes)
				&& Crypto::Sha256Hex(Crypto::Sha256(AssetBytes(bytes), bytes.size())) == digest;
		}

		bool CreateClipFile(const std::filesystem::path& file, Asset::WAnimationClipData clip, std::string& error)
		{
			clip.Identity = GenerateAssetId();
			const auto bytes = Asset::WAnimationClipIO::Serialize(clip);
			Asset::WAnimationClipData intended, loaded;
			return Asset::WAnimationClipIO::Parse(bytes.data(), bytes.size(), intended, &error)
				&& AssetDraftIO::Write(file, AssetString(bytes), error, nullptr, true)
				&& Asset::WAnimationClipIO::ReadFile(file.string(), loaded, &error)
				&& Asset::WAnimationClipIO::Serialize(loaded, false) == Asset::WAnimationClipIO::Serialize(intended, false);
		}

		bool ModelSourceExistsFast(const std::string& logicalPath)
		{
			if (logicalPath.empty())
				return false;
			const std::filesystem::path diskPath = ResolveModelSourceDiskPath(logicalPath);
			std::error_code ec;
			if (!diskPath.empty() && std::filesystem::is_regular_file(diskPath, ec))
				return true;
			if (Application::HasInstance())
				return Application::Get().GetContext().Vfs().Exists(logicalPath);
			return false;
		}

		bool StatSourceDiskFile(const std::string& logicalPath, std::uintmax_t& outSize,
			std::filesystem::file_time_type& outMtime)
		{
			const std::filesystem::path diskPath = ResolveModelSourceDiskPath(logicalPath);
			if (diskPath.empty())
				return false;
			std::error_code ec;
			if (!std::filesystem::is_regular_file(diskPath, ec) || ec)
				return false;
			const std::uintmax_t size = std::filesystem::file_size(diskPath, ec);
			if (ec)
				return false;
			const std::filesystem::file_time_type mtime = std::filesystem::last_write_time(diskPath, ec);
			if (ec)
				return false;
			outSize = size;
			outMtime = mtime;
			return true;
		}

		int32_t FindNodeByNameCI(const Asset::WModelData& model, const std::string& name)
		{
			if (name.empty()) return -1;
			for (size_t i = 0; i < model.Nodes.size(); ++i)
				if (model.Nodes[i].Name == name) return static_cast<int32_t>(i);
			const std::string needle = ToLower(name);
			for (size_t i = 0; i < model.Nodes.size(); ++i)
				if (ToLower(model.Nodes[i].Name) == needle) return static_cast<int32_t>(i);
			return -1;
		}

		glm::quat SafeNormalizeQuatLocal(const glm::quat& q)
		{
			const float len = glm::length(q);
			return (!std::isfinite(len) || len <= 1e-6f) ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f) : (q / len);
		}

		glm::quat ExtractRotationFromMat(const glm::mat4& m)
		{
			glm::mat3 r(m);
			for (int c = 0; c < 3; ++c)
			{
				const float len = glm::length(r[c]);
				if (len > 1e-6f) r[c] /= len;
			}
			return SafeNormalizeQuatLocal(glm::quat_cast(r));
		}
	}

	const char* ModelPreviewPanel::Title() const
	{
		const auto generation = Wui::LocalizationGeneration();
		if (m_PanelTitle.empty() || m_TitleGeneration != generation)
		{
			m_TitleGeneration = generation;
			const auto path = std::filesystem::u8path(m_LogicalPath);
			const auto ext = LowerExtension(path);
			const auto label = ext == ".wskeleton" ? Wui::Tr("panel.model.type.skeleton", "Skeleton")
				: ext == ".wclip" ? Wui::Tr("panel.model.type.clip", "Animation clip")
				: ext == ".wpsd" ? Wui::Tr("panel.model.type.psd", "Pose space deformer")
				: Wui::Tr("panel.model.type.model", "Model");
			m_PanelTitle = label + " - " + path.filename().generic_u8string();
		}
		return m_PanelTitle.c_str();
	}

	ModelPreviewPanel::ModelPreviewPanel(std::string logicalPath)
	{
		Renderer::RegisterDeviceReleaseHook(this, [this]
		{
			ReleaseGpuResources(/*defer=*/false);
			m_PreviewTextureId = 0;
			m_UiTextureGeneration = 0;
		});
		m_LogicalPath = std::move(logicalPath);
		std::replace(m_LogicalPath.begin(), m_LogicalPath.end(), '\\', '/');
		m_PanelId = "model:" + m_LogicalPath;
		const std::string ext = LowerExtension(std::filesystem::u8path(m_LogicalPath));
		if (ext == ".wskeleton")
		{
			m_ActiveTab = 2;
			m_ShowBones = true;
		}
		else if (ext == ".wclip")
		{
			m_ActiveTab = 4;
			m_ShowBones = true;
			m_AnimPlaying = true;
			m_PreviewRestPose = false;
		}
		else if (ext == ".wpsd")
		{
			m_ActiveTab = 0;
			m_ShowBones = true;
			m_PreviewRestPose = false;
		}
		Reload();
	}

	ModelPreviewPanel::~ModelPreviewPanel()
	{
		if (m_AsyncLoadFuture.valid())
			m_AsyncLoadFuture.wait();
		if (m_AsyncSyncFuture.valid())
			m_AsyncSyncFuture.wait();
		if (m_AsyncGenFuture.valid())
			m_AsyncGenFuture.wait();
		if (m_AsyncSaveFuture.valid())
			m_AsyncSaveFuture.wait();
		Renderer::UnregisterDeviceReleaseHook(this);
		ReleaseGpuResources(/*defer=*/true);
	}

	void ModelPreviewPanel::InvalidatePoseAndBoundsCache()
	{
		m_WorldBoundsValid = false;
		m_PoseCacheValid = false;
		++m_PoseRevision;
	}

	MeshBounds ModelPreviewPanel::ComputeWorldBounds() const
	{
		if (m_WorldBoundsValid)
			return m_CachedWorldBounds;
		MeshBounds result;
		if (!m_Mesh)
		{
			if (m_DataValid && !m_Data.Nodes.empty())
			{
				bool any = false;
				glm::vec3 boundsMin { 0.0f };
				glm::vec3 boundsMax { 0.0f };
				const size_t nodeCount = m_Data.Nodes.size();
				std::vector<glm::mat4> world(nodeCount, glm::mat4(1.0f));
				for (size_t index = 0; index < nodeCount; ++index)
				{
					const auto& node = m_Data.Nodes[index];
					const glm::mat4 local = glm::translate(glm::mat4(1.0f), node.Translation)
						* glm::mat4_cast(node.Rotation)
						* glm::scale(glm::mat4(1.0f), node.Scale);
					world[index] = (node.Parent >= 0 && static_cast<size_t>(node.Parent) < index)
						? world[static_cast<size_t>(node.Parent)] * local : local;
					const glm::vec3 pos = glm::vec3(world[index][3]);
					if (!any)
					{
						boundsMin = boundsMax = pos;
						any = true;
					}
					else
					{
						boundsMin = glm::min(boundsMin, pos);
						boundsMax = glm::max(boundsMax, pos);
					}
				}
				if (any)
				{
					boundsMin -= glm::vec3(0.25f);
					boundsMax += glm::vec3(0.25f);
					result.Min = boundsMin;
					result.Max = boundsMax;
				}
			}
			m_CachedWorldBounds = result;
			m_WorldBoundsValid = true;
			return result;
		}
		const std::vector<MeshNode>& nodes = m_Mesh->GetNodes();
		const std::vector<MeshRange>& meshes = m_Mesh->GetMeshes();
		const std::vector<MeshSubmesh>& submeshes = m_Mesh->GetSubmeshes();
		if (nodes.empty() || meshes.empty())
		{
			m_CachedWorldBounds = m_Mesh->GetBounds();
			m_WorldBoundsValid = true;
			return m_CachedWorldBounds;
		}

		std::vector<glm::mat4> world(nodes.size(), glm::mat4(1.0f));
		bool any = false;
		glm::vec3 boundsMin { 0.0f };
		glm::vec3 boundsMax { 0.0f };
		for (size_t index = 0; index < nodes.size(); ++index)
		{
			const MeshNode& node = nodes[index];
			const glm::mat4 local = glm::translate(glm::mat4(1.0f), node.Translation)
				* glm::mat4_cast(node.Rotation)
				* glm::scale(glm::mat4(1.0f), node.Scale);
			world[index] = (node.Parent >= 0 && static_cast<size_t>(node.Parent) < index)
				? world[static_cast<size_t>(node.Parent)] * local : local;
			if (node.MeshIndex < 0 || static_cast<size_t>(node.MeshIndex) >= meshes.size())
				continue;
			const MeshRange& range = meshes[static_cast<size_t>(node.MeshIndex)];
			for (uint32_t sub = 0; sub < range.SubmeshCount; ++sub)
			{
				const uint32_t submeshIndex = range.FirstSubmesh + sub;
				if (submeshIndex >= submeshes.size())
					break;
				const MeshBounds& submeshBounds = submeshes[submeshIndex].Bounds;
				for (int corner = 0; corner < 8; ++corner)
				{
					const glm::vec3 point {
						(corner & 1) ? submeshBounds.Max.x : submeshBounds.Min.x,
						(corner & 2) ? submeshBounds.Max.y : submeshBounds.Min.y,
						(corner & 4) ? submeshBounds.Max.z : submeshBounds.Min.z };
					const glm::vec3 transformed = glm::vec3(world[index] * glm::vec4(point, 1.0f));
					if (!any)
					{
						boundsMin = boundsMax = transformed;
						any = true;
					}
					else
					{
						boundsMin = glm::min(boundsMin, transformed);
						boundsMax = glm::max(boundsMax, transformed);
					}
				}
			}
		}
		if (!any)
		{
			m_CachedWorldBounds = m_Mesh->GetBounds();
			m_WorldBoundsValid = true;
			return m_CachedWorldBounds;
		}
		result.Min = boundsMin;
		result.Max = boundsMax;
		m_CachedWorldBounds = result;
		m_WorldBoundsValid = true;
		return result;
	}

	void ModelPreviewPanel::ChangeModel(unsigned fields)
	{
		if (m_IsWPsdMode || (m_IsWClipMode && fields == Hierarchy)) return;
		if (!m_BoneToNode.empty()) fields &= Hierarchy;
		if (fields == 0) return;
		m_ModelChanges |= fields;
		if (m_IsWClipMode) m_ClipMetaDirty = true;
		m_ViewRevision = ++m_EditRevision;
	}

	void ModelPreviewPanel::MapSkeleton()
	{
		// The mesh supplies a palette and a view only. Retain an explicit map
		// to the original bone indices even after the user renames a bone.
		const auto& bones = m_SkeletonSource.Bones;
		m_NodeToBone.assign(m_Data.Nodes.size(), -1);
		for (size_t b = 0; b < bones.size(); ++b)
		{
			const auto& bone = bones[b];
			int32_t index = FindNodeByNameCI(m_Data, bone.NameStr);
			if (index < 0 || m_NodeToBone[index] != -1)
			{
				m_UnmappedBones.push_back(bone.NameStr);
				index = static_cast<int32_t>(m_Data.Nodes.size());
				m_Data.Nodes.emplace_back();
				m_NodeToBone.push_back(-1);
			}
			m_BoneToNode.push_back(index);
			m_NodeToBone[index] = static_cast<int32_t>(b);
			auto& node = m_Data.Nodes[index];
			node.Name = bone.NameStr;
			node.Translation = bone.BindPoseLocal.Translation;
			node.Rotation = bone.BindPoseLocal.Rotation;
			node.Scale = bone.BindPoseLocal.Scale;
		}
		const auto mapped = [&](int32_t parent){
			return parent >= 0 && static_cast<size_t>(parent) < m_BoneToNode.size() ? m_BoneToNode[parent] : -1;
		};
		for (size_t b = 0; b < bones.size(); ++b)
			m_Data.Nodes[m_BoneToNode[b]].Parent = mapped(bones[b].ParentIndex);
		for (const auto& socket : m_SkeletonSource.Sockets)
		{
			Asset::WModelNode node;
			node.Name = socket.NameStr;
			node.Parent = mapped(socket.BoneIndex);
			node.MeshIndex = -1;
			node.Translation = socket.RelativeTransform.Translation;
			node.Rotation = socket.RelativeTransform.Rotation;
			node.Scale = socket.RelativeTransform.Scale;
			m_Data.Nodes.push_back(std::move(node));
			m_NodeToBone.push_back(-2);
		}
	}

	bool ModelPreviewPanel::CaptureSkeleton(Asset::WSkeletonData& result, std::string& error) const
	{
		if (m_NodeToBone.size() != m_Data.Nodes.size() || m_BoneToNode.empty()) return false;
		result = m_SkeletonSource;
		result.Sockets.clear();
		std::unordered_set<std::string> names;
		for (size_t i = 0; i < m_NodeToBone.size(); ++i)
		{
			const auto b = m_NodeToBone[i];
			if (b == -1) continue;
			const auto& node = m_Data.Nodes[i];
			const int32_t parent = node.Parent < 0 ? -1 : static_cast<size_t>(node.Parent) < m_NodeToBone.size()
				? m_NodeToBone[node.Parent] : -2;
			if ((node.Parent >= 0 && parent < 0) || node.Name.empty() || (b >= 0 && !names.insert(node.Name).second))
			{
				error = Wui::Tr("panel.model.skeleton.invalid", "Check the bone names and parents.") + " " + node.Name;
				return false;
			}
			JointTransform* transform = nullptr;
			if (b >= 0)
			{
				auto& bone = result.Bones[b];
				bone.NameStr = node.Name;
				bone.Name = StringPool::Get().InternName(node.Name);
				bone.ParentIndex = parent;
				transform = &bone.BindPoseLocal;
			}
			else
			{
				auto& socket = result.Sockets.emplace_back();
				socket.NameStr = node.Name;
				socket.Name = StringPool::Get().InternName(node.Name);
				socket.BoneIndex = parent;
				transform = &socket.RelativeTransform;
			}
			transform->Translation = node.Translation;
			transform->Rotation = node.Rotation;
			transform->Scale = node.Scale;
		}
		return true;
	}

	void ModelPreviewPanel::ChangePreviewMesh()
	{
		if (!m_AnimationBaseline.empty())
		{
			std::string error;
			if (m_IsWClipMode)
			{
				Asset::WAnimationClipData clip;
				if (!CaptureClip(clip)) return;
				m_ClipSource = std::move(clip);
			}
			else if (!m_BoneToNode.empty())
			{
				Asset::WSkeletonData skeleton;
				if (!CaptureSkeleton(skeleton, error))
				{
					m_Status = error;
					m_StatusIsError = true;
					return;
				}
				m_SkeletonSource = std::move(skeleton);
			}
			m_UseAnimationDraft = true;
		}
		Reload();
		m_UseAnimationDraft = false;
	}

	bool ModelPreviewPanel::SaveSkeleton(std::string& error)
	{
		Asset::WSkeletonData skeleton, verify;
		if (!CaptureSkeleton(skeleton, error)) return false;
		const auto bytes = Asset::WSkeletonIO::Serialize(skeleton);
		const auto disk = ModelAssetTarget(m_LogicalPath);
		const auto encoded = AssetString(bytes);
		if (!Asset::WSkeletonIO::Parse(bytes.data(), bytes.size(), verify, &error)
			|| !AssetDraftIO::Write(disk, encoded, error, &m_AnimationBaseline)
			|| !Asset::WSkeletonIO::ReadFile(disk.string(), verify, &error)
			|| Asset::WSkeletonIO::Serialize(verify) != bytes) return false;
		m_AnimationBaseline = encoded;
		m_SkeletonSource = std::move(verify);
		m_ModelChanges = 0;
		AnimationSystem::ClearCache();
		return true;
	}

	void ModelPreviewPanel::CaptureCollision()
	{
		auto& collision = m_Data.Collision;
		collision.CollisionType = m_SelectedCollisionType;
		collision.ConcavityThreshold = m_BakeConcavityThreshold;
		collision.MaxVerticesPerHull = m_BakeMaxVerticesPerHull;
		collision.DefaultCollisionProfile = m_SelectedCollisionProfile;
		collision.ConvexHulls = m_SelectedCollisionType == 0 ? std::vector<ConvexHull>() : m_CollisionHulls;
		collision.HullCount = static_cast<uint32_t>(collision.ConvexHulls.size());
	}

	void ModelPreviewPanel::MergeModelEdits(Asset::WModelData& full, unsigned fields) const
	{
		if (fields & Collision) full.Collision = m_Data.Collision;
		if (fields & Animations) full.Animations = m_Data.Animations;
		if (fields & Hierarchy)
		{
			full.Nodes = m_Data.Nodes;
			full.Skins = m_Data.Skins;
		}
	}

	bool ModelPreviewPanel::SaveModelEdits(unsigned fields, std::string& error,
		const std::vector<std::string>* slots)
	{
		const auto disk = ModelAssetTarget(m_LogicalPath);
		std::string baseline;
		Asset::WModelData full;
		if (LowerExtension(disk) != ".wmodel" || !m_DataValid
			|| !MatchesModelVersion(disk, m_ModelDigest, baseline)
			|| !Asset::WModelIO::Parse(AssetBytes(baseline), baseline.size(), full, &error)
			|| full.Meta.Identity != m_Data.Meta.Identity)
		{
			if (error.empty()) error = Wui::Tr("panel.model.disk_changed", "Model changed on disk. Reload before saving.");
			return false;
		}
		// A deletion renumbers every mapped track, even if a new socket later
		// brings the node count back to the original value.
		if (m_RenumberedNodes && (fields & (Hierarchy | Animations)))
			fields |= Hierarchy | Animations;
		MergeModelEdits(full, fields);
		if (slots)
		{
			if (!m_Mesh || full.MaterialSlots.size() != slots->size() || m_Mesh->GetMaterialSlots().size() != slots->size()
				|| (full.MaterialSlots != m_Data.MaterialSlots && full.MaterialSlots != m_Mesh->GetMaterialSlots()))
			{
				error = Wui::Tr("panel.model.materials.changed", "Material slots changed on disk. Reload the model and try again.");
				return false;
			}
			for (size_t i = 0; i < slots->size(); ++i)
				if ((*slots)[i] != m_Mesh->GetMaterialSlots()[i]) full.MaterialSlots[i] = (*slots)[i];
		}
		const auto encoded = Asset::WModelIO::Serialize(full);
		Asset::WModelData verify;
		if (!Asset::WModelIO::Parse(encoded.data(), encoded.size(), verify, &error)
			|| !AssetDraftIO::Write(disk, AssetString(encoded), error, &baseline)
			|| !Asset::WModelIO::ReadFile(disk.string(), verify, &error)
			|| Asset::WModelIO::Serialize(verify) != encoded)
		{
			if (error.empty()) error = Wui::Tr("panel.model.verify_failed", "Read-back validation failed.") + " " + disk.u8string();
			return false;
		}
		m_ModelDigest = Crypto::Sha256Hex(encoded);
		if (slots) m_Data.MaterialSlots = std::move(verify.MaterialSlots);
		m_ModelChanges &= ~fields;
		if (fields & Hierarchy) m_RenumberedNodes = false;
		if (fields & Animations) AnimationSystem::ClearCache();
		return true;
	}

	std::string ModelPreviewPanel::SnapshotModel() const
	{
		std::string payload, error;
		if (m_IsWClipMode)
		{
			Asset::WAnimationClipData clip;
			if (!CaptureClip(clip)) return {};
			// Recovery stores lossless keys. Normal save keeps the original file's encoding.
			payload = AssetString(Asset::WAnimationClipIO::Serialize(clip, false));
		}
		else if (!m_BoneToNode.empty())
		{
			Asset::WSkeletonData skeleton;
			if (!CaptureSkeleton(skeleton, error)) return {};
			payload = AssetString(Asset::WSkeletonIO::Serialize(skeleton));
		}
		else if (m_ModelChanges)
		{
			Asset::WModelData model;
			if (!Asset::WModelIO::ReadFile(ModelAssetTarget(m_LogicalPath).string(), model, &error)) return {};
			MergeModelEdits(model, m_ModelChanges);
			payload = AssetString(Asset::WModelIO::Serialize(model));
		}
		std::ostringstream header;
		header.precision(9);
		header << m_ModelChanges << ' ' << m_RenumberedNodes << ' ' << 0 << ' ' << m_SettingsDirty
			<< ' ' << m_Settings.Scale << ' ' << static_cast<int>(m_Settings.UpAxis)
			<< ' ' << m_Settings.GenerateNormals << ' ' << m_Settings.ExportMaterials << ' ' << m_Settings.ExportTextures
			<< ' ' << m_Settings.ImportSkins << ' ' << m_Settings.ImportAnimations << ' ' << m_Settings.AnimationSampleRate
			<< ' ' << m_Settings.ReuseMaterials << ' ' << m_Settings.ReuseTextures << ' ' << std::quoted(m_Settings.SharedMaterialFolder)
			<< ' ' << m_Settings.GenerateCollision << ' ' << static_cast<int>(m_Settings.DefaultCollisionType)
			<< ' ' << m_Settings.ConvexHullCount << ' ' << m_Settings.ConvexConcavityThreshold;
		// The second field holds exact animation bytes or the opened model's content digest.
		const auto& baseline = LowerExtension(std::filesystem::u8path(m_LogicalPath)) == ".wmodel"
			? m_ModelDigest : m_AnimationBaseline;
		return AssetDraftIO::Pack({ header.str(), baseline, payload, m_PreviewMeshPath });
	}

	bool ModelPreviewPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		std::string header, baseline, payload, previewPath;
		if (key != m_LogicalPath || !AssetDraftIO::Unpack(bytes, { &header, &baseline, &payload, &previewPath })) return false;
		std::istringstream state(header);
		auto settings = m_Settings;
		int axis = 0, type = 0;
		unsigned changes = 0;
		bool settingsDirty = false, renumbered = false;
		std::filesystem::file_time_type::duration::rep stamp = 0;
		if (!(state >> changes >> renumbered >> stamp >> settingsDirty >> settings.Scale >> axis >> settings.GenerateNormals
			>> settings.ExportMaterials >> settings.ExportTextures >> settings.ImportSkins >> settings.ImportAnimations
			>> settings.AnimationSampleRate >> settings.ReuseMaterials >> settings.ReuseTextures
			>> std::quoted(settings.SharedMaterialFolder) >> settings.GenerateCollision >> type
			>> settings.ConvexHullCount >> settings.ConvexConcavityThreshold)
			|| changes > 7 || axis < 0 || axis > 2 || type < 0 || type > 3) return false;
		settings.UpAxis = static_cast<uint8_t>(axis);
		settings.DefaultCollisionType = static_cast<uint8_t>(type);
		const std::string ext = LowerExtension(std::filesystem::u8path(key));
		if (ext == ".wclip" || ext == ".wskeleton")
		{
			if (ext == ".wclip")
			{
				Asset::WAnimationClipData draft;
				if (!Asset::WAnimationClipIO::Parse(AssetBytes(payload), payload.size(), draft, &error)) return false;
				m_ClipSource = std::move(draft);
			}
			else
			{
				Asset::WSkeletonData draft;
				if (!Asset::WSkeletonIO::Parse(AssetBytes(payload), payload.size(), draft, &error)) return false;
				m_SkeletonSource = std::move(draft);
			}
			m_AnimationBaseline = std::move(baseline);
			m_PreviewMeshPath = std::move(previewPath);
			m_UseAnimationDraft = true;
			Reload();
			m_UseAnimationDraft = false;
			m_ClipMetaDirty = m_IsWClipMode;
		}
		else if (ext == ".wmodel")
		{
			if (m_AsyncLoadFuture.valid()) { m_AsyncLoadFuture.wait(); PollAsyncModelLoad(); }
			if (!m_DataValid) return false;
			if (changes)
			{
				Asset::WModelData draft;
				if (!Asset::WModelIO::Parse(AssetBytes(payload), payload.size(), draft, &error)) return false;
				if (changes & Hierarchy)
				{
					m_Data.Nodes = std::move(draft.Nodes);
					m_Data.Skins = std::move(draft.Skins);
					m_NodeKeys.clear();
					++m_NodeLayout;
				}
				if (changes & Animations) m_Data.Animations = std::move(draft.Animations);
				if (changes & Collision)
				{
					m_Data.Collision = std::move(draft.Collision);
					m_CollisionHulls = m_Data.Collision.ConvexHulls;
					m_SelectedCollisionType = m_Data.Collision.CollisionType;
					m_SelectedCollisionProfile = m_Data.Collision.DefaultCollisionProfile;
					m_BakeHullCount = std::max(1u, m_Data.Collision.HullCount);
					m_BakeConcavityThreshold = m_Data.Collision.ConcavityThreshold;
					m_BakeMaxVerticesPerHull = m_Data.Collision.MaxVerticesPerHull;
					RebuildCollisionEdgeCache();
				}
				InvalidatePoseAndBoundsCache();
			}
			// Older recovery records have no content baseline. Allow inspection but never
			// silently authorize a write against today's possibly unrelated disk copy.
			m_ModelDigest = std::move(baseline);
			if (settingsDirty) m_Settings = std::move(settings);
			m_SettingsDirty = settingsDirty;
		}
		else return false;
		m_ModelChanges = changes;
		m_RenumberedNodes = renumbered;
		++m_EditRevision;
		return true;
	}

	void ModelPreviewPanel::CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out)
	{
		if (!m_ModelChanges && !m_ClipMetaDirty && !m_SettingsDirty) return;
		auto label = m_LogicalPath;
		if (m_SettingsDirty) label += " · " + Wui::Tr("panel.model.import_settings.apply", "Apply & Reimport");
		out.push_back({ m_LogicalPath, label, m_EditRevision,
			[this, &host](std::string& error){
				if (m_IsWClipMode)
				{
					SaveCurrentClipToFile();
					if (m_StatusIsError) { error = m_Status; return false; }
				}
				else if (!m_BoneToNode.empty())
				{
					if (!SaveSkeleton(error)) return false;
				}
				else if (m_SettingsDirty)
				{
					if (!Reimport(&error)) return false;
				}
				else if (!SaveModelEdits(m_ModelChanges, error)) return false;
				host.RefreshAssetCatalog(m_LogicalPath);
				return true;
			},
			[this]{
				const auto path = ModelAssetTarget(m_LogicalPath).string();
				std::string error;
				Asset::WSkeletonData skeleton;
				Asset::WAnimationClipData clip;
				Asset::WModelData model;
				const bool valid = m_IsWClipMode ? Asset::WAnimationClipIO::ReadFile(path, clip, &error)
					: !m_BoneToNode.empty() ? Asset::WSkeletonIO::ReadFile(path, skeleton, &error)
					: Asset::WModelIO::ReadFile(path, model, &error);
				if (!valid) { m_Status = error; m_StatusIsError = true; return; }
				m_SettingsDirty = false;
				Reload();
			},
			[this]{ return SnapshotModel(); } });
	}

	void ModelPreviewPanel::Reload()
	{
		m_NodeKeys.clear();
		m_ViewNodeLayout = ++m_NodeLayout;
		m_SkeletonCollapsedNodes.clear();
		m_AssetHistory.Clear();
		m_EditedClipNodes.clear();
		m_RenumberedNodes = false;
		if (!m_UseAnimationDraft)
		{
			m_AnimationBaseline.clear();
			m_ModelDigest.clear();
			m_ModelChanges = 0;
			m_ClipMetaDirty = false;
			m_ClipSource = {};
			m_SkeletonSource = {};
		}
		m_UnmappedBones.clear();
		m_BoneToNode.clear();
		m_NodeToBone.clear();
		m_SelectedNode = -1;
		++m_AsyncLoadRevision;
		m_AsyncLoadRunning = false;
		if (m_AsyncSyncFuture.valid())
			m_AsyncSyncFuture.wait();
		m_AsyncSyncRunning = false;
		m_HasSourceDiskStamp = false;
		m_HasSourceFingerprint = false;
		m_CachedSourceFingerprint = {};
		InvalidatePoseAndBoundsCache();
		m_PreviewNodeEulerOffsets.clear();
		m_HasPreviewPoseOffsetsCache = false;
		m_CachedSkinPalettes.clear();
		m_CachedNodeWorld.clear();
		m_GridCacheValid = false;
		AnimationSystem::ClearCache();
		m_AnimTime = 0.0f;
		m_AnimClockValid = false;
		m_TransparentSkipWarned = false;
		m_SkinnedSubmitWarned = false;
		m_SlotMaterials.clear();
		m_Mesh.reset();
		m_Data = Asset::WModelData();
		m_DataValid = false;
		m_IsWClipMode = false;
		m_IsWPsdMode = false;
		m_PsdData = PoseSpaceDeformerData();
		m_PsdSolver = PoseSpaceDeformerSolver();
		m_SelectedPsdSample = -1;
		m_PreviewMorphWeights.clear();
		m_EditingNotifyStates.clear();
		m_EditingSyncMarkers.clear();
		m_RetargetMapComputed = false;
		m_RetargetMap = SkeletonRetargetMap();
		m_RetargetStatus.clear();
		m_LastRetargetedClipPath.clear();
		m_SkeletonTreeScroll = 0.0f;
		m_NodeInspectorScroll = 0.0f;

		const std::string ext = LowerExtension(std::filesystem::u8path(m_LogicalPath));

		if (ext == ".wskeleton")
		{
			std::string error;
			if (!m_UseAnimationDraft && (!AssetDraftIO::Read(ModelAssetTarget(m_LogicalPath), m_AnimationBaseline)
				|| !Asset::WSkeletonIO::Parse(AssetBytes(m_AnimationBaseline), m_AnimationBaseline.size(), m_SkeletonSource, &error)))
			{
				m_Status = Wui::Tr("panel.model.status.load_failed", "Model load failed: ")
					+ (error.empty() ? m_LogicalPath : error);
				m_StatusIsError = true;
				return;
			}
			std::string previewPath = m_PreviewMeshPath;
			if (previewPath.empty() && ModelSourceExistsFast(m_SkeletonSource.SourceModelPath))
				previewPath = m_SkeletonSource.SourceModelPath;
			if (previewPath.empty())
			{
				std::filesystem::path skelP(m_LogicalPath);
				std::string stem = skelP.stem().string();
				std::filesystem::path candidate = skelP.parent_path() / (stem + ".wmodel");
				if (ModelSourceExistsFast(candidate.generic_string()))
					previewPath = candidate.generic_string();
				else
					previewPath = "engine/models/characters/mannequin.wmodel";
			}
			m_PreviewMeshPath = previewPath;

			std::string meshError;
			m_Mesh = Mesh::LoadWModel(previewPath, &meshError);
			bool previewMetaLoaded = false;
			if (m_Mesh)
			{
				if (const Asset::WModelData* sourceData = m_Mesh->GetSkinSourceData())
				{
					m_Data = *sourceData;
					previewMetaLoaded = true;
				}
				else
				{
					previewMetaLoaded = Asset::WModelIO::ReadMetadata(previewPath, m_Data, &meshError);
				}
			}
			if (m_Mesh && previewMetaLoaded)
			{
				m_DataValid = true;
				m_SlotMaterials.resize(m_Mesh->GetMaterialSlots().size());
				for (size_t idx = 0; idx < m_Mesh->GetMaterialSlots().size(); ++idx)
				{
					const std::string& slotPath = m_Mesh->GetMaterialSlots()[idx];
					if (!slotPath.empty())
					{
						m_SlotMaterials[idx] = MaterialLibrary::Get().Load(slotPath);
						PrefetchMaterialTextures(m_SlotMaterials[idx]);
					}
				}
			}
			MapSkeleton();
			m_DataValid = !m_SkeletonSource.Bones.empty();
			m_Data.Animations.clear();
			m_PreviewRestPose = true;
			m_ShowBones = true;
			m_ShowMesh = true;
			m_ActiveTab = 2;

			const MeshBounds bounds = ComputeWorldBounds();
			m_Focus = bounds.GetCenter();
			const float radius = std::max(0.25f, glm::length(bounds.GetExtents()));
			m_MinDistance = radius * 0.6f;
			m_MaxDistance = radius * 40.0f;
			m_CameraDistance = radius * 3.2f;

			m_Status = Wui::TrFormat("panel.model.skeleton.loaded", "Loaded skeleton {path}", { { "path", m_LogicalPath } });
			m_StatusIsError = false;
			WLD_CORE_INFO("[skeleton] preview '{0}'", m_LogicalPath);
			return;
		}

		if (ext == ".wclip")
		{
			std::string error;
			auto& clipData = m_ClipSource;
			if (m_UseAnimationDraft || (AssetDraftIO::Read(ModelAssetTarget(m_LogicalPath), m_AnimationBaseline)
				&& Asset::WAnimationClipIO::Parse(AssetBytes(m_AnimationBaseline), m_AnimationBaseline.size(), clipData, &error)))
			{
				m_IsWClipMode = true;
				m_AnimLoop = clipData.Loop;
				m_EditingNotifyStates = clipData.NotifyStates;
				m_EditingSyncMarkers = clipData.SyncMarkers;
				std::string previewPath = m_PreviewMeshPath;
				if (previewPath.empty())
				{
					std::string skelPath = clipData.SkeletonPath;
					std::replace(skelPath.begin(), skelPath.end(), '\\', '/');
					if (!skelPath.empty())
					{
						std::filesystem::path skP(skelPath);
						const std::string cand = (skP.parent_path() / (skP.stem().string() + ".wmodel")).generic_string();
						std::error_code ec;
						const bool existsEngine = cand.rfind("engine/", 0) == 0
							&& std::filesystem::exists(Paths::EngineContentRoot() / cand.substr(7), ec);
						const bool existsAsset = std::filesystem::exists(Paths::AssetRoot() / cand, ec);
						if (existsEngine || existsAsset || std::filesystem::exists(cand, ec))
							previewPath = cand;
					}
					if (previewPath.empty())
						previewPath = "engine/models/characters/mannequin.wmodel";
				}
				m_PreviewMeshPath = previewPath;

				std::string meshError;
				m_Mesh = Mesh::LoadWModel(previewPath, &meshError);
				bool previewMetaLoaded = false;
				if (m_Mesh)
				{
					if (const Asset::WModelData* sourceData = m_Mesh->GetSkinSourceData())
					{
						m_Data = *sourceData;
						previewMetaLoaded = true;
					}
					else
					{
						previewMetaLoaded = Asset::WModelIO::ReadMetadata(previewPath, m_Data, &meshError);
					}
				}
				if (m_Mesh && previewMetaLoaded)
				{
					m_DataValid = true;
					m_SlotMaterials.resize(m_Mesh->GetMaterialSlots().size());
					for (size_t idx = 0; idx < m_Mesh->GetMaterialSlots().size(); ++idx)
					{
						const std::string& slotPath = m_Mesh->GetMaterialSlots()[idx];
						if (!slotPath.empty())
						{
							m_SlotMaterials[idx] = MaterialLibrary::Get().Load(slotPath);
							PrefetchMaterialTextures(m_SlotMaterials[idx]);
						}
					}
				}
				else
				{
					m_Data.Nodes.clear();
					for (const auto& ch : clipData.Channels)
					{
						Asset::WModelNode node;
						node.Name = ch.BoneNameStr.empty() ? StringPool::Get().NameOf(ch.BoneName) : ch.BoneNameStr;
						node.Parent = m_Data.Nodes.empty() ? -1 : 0;
						m_Data.Nodes.push_back(std::move(node));
					}
					m_DataValid = true;
				}

				m_Data.Animations.clear();
				Asset::WModelAnimation anim;
				anim.Name = clipData.Name.empty() ? std::filesystem::path(m_LogicalPath).stem().string() : clipData.Name;
				anim.Duration = std::max(0.05f, clipData.Duration);

				for (const auto& ch : clipData.Channels)
				{
					int32_t targetNode = -1;
					const std::string boneName = ch.BoneNameStr.empty() ? StringPool::Get().NameOf(ch.BoneName) : ch.BoneNameStr;
					for (size_t n = 0; n < m_Data.Nodes.size(); ++n)
					{
						if (m_Data.Nodes[n].Name == boneName)
						{
							targetNode = static_cast<int32_t>(n);
							break;
						}
					}
					if (targetNode < 0)
					{
						m_UnmappedBones.push_back(boneName);
						continue;
					}

					if (!ch.PositionKeys.empty())
					{
						Asset::WModelAnimationChannel ac;
						ac.TargetNode = static_cast<uint32_t>(targetNode);
						ac.Path = Asset::WModelIO::WModelAnimationPath::Translation;
						ac.Keys.reserve(ch.PositionKeys.size());
						for (const auto& k : ch.PositionKeys)
							ac.Keys.push_back({ k.Time, glm::vec4(k.Value, 0.0f) });
						anim.Channels.push_back(std::move(ac));
					}
					if (!ch.RotationKeys.empty())
					{
						Asset::WModelAnimationChannel ac;
						ac.TargetNode = static_cast<uint32_t>(targetNode);
						ac.Path = Asset::WModelIO::WModelAnimationPath::Rotation;
						ac.Keys.reserve(ch.RotationKeys.size());
						for (const auto& k : ch.RotationKeys)
							ac.Keys.push_back({ k.Time, glm::vec4(k.Value.x, k.Value.y, k.Value.z, k.Value.w) });
						anim.Channels.push_back(std::move(ac));
					}
					if (!ch.ScaleKeys.empty())
					{
						Asset::WModelAnimationChannel ac;
						ac.TargetNode = static_cast<uint32_t>(targetNode);
						ac.Path = Asset::WModelIO::WModelAnimationPath::Scale;
						ac.Keys.reserve(ch.ScaleKeys.size());
						for (const auto& k : ch.ScaleKeys)
							ac.Keys.push_back({ k.Time, glm::vec4(k.Value, 1.0f) });
						anim.Channels.push_back(std::move(ac));
					}
				}
				m_Data.Animations.push_back(std::move(anim));

				m_PreviewRestPose = false;
				m_AnimPlaying = true;
				m_AnimTime = 0.0f;
				m_AnimClockValid = false;
				m_AnimClipIndex = 0;
				m_ShowMesh = true;
				m_ShowBones = false;
				m_ActiveTab = 4;

				const MeshBounds bounds = ComputeWorldBounds();
				m_Focus = bounds.GetCenter();
				const float radius = std::max(0.25f, glm::length(bounds.GetExtents()));
				m_MinDistance = radius * 0.6f;
				m_MaxDistance = radius * 40.0f;
				m_CameraDistance = radius * 3.2f;

				m_Status = Wui::TrFormat("panel.model.clip.loaded", "Loaded clip {path} · {time} s", { { "path", m_LogicalPath }, { "time", std::to_string(clipData.Duration) } });
				m_StatusIsError = false;
				WLD_CORE_INFO("[clip] preview '{0}': duration={1} channels={2}", m_LogicalPath, clipData.Duration, clipData.Channels.size());
				return;
			}
			else
			{
				m_Status = Wui::Tr("panel.model.clip.load_failed", "Clip load failed: ") + (error.empty() ? m_LogicalPath : error);
				m_StatusIsError = true;
				WLD_CORE_WARN("[clip] preview load failed '{0}': {1}", m_LogicalPath, error);
				return;
			}
		}

		if (ext == ".wpsd")
		{
			std::string error;
			PoseSpaceDeformerData psdData;
			if (PoseSpaceDeformerIO::ReadFile(m_LogicalPath, psdData, &error))
			{
				m_IsWPsdMode = true;
				m_PsdData = std::move(psdData);
				m_PsdSolver.Build(m_PsdData);
				std::string previewPath = m_PreviewMeshPath;
				if (previewPath.empty())
				{
					std::string skelPath = m_PsdData.SkeletonPath;
					std::replace(skelPath.begin(), skelPath.end(), '\\', '/');
					if (!skelPath.empty())
					{
						std::filesystem::path skP(skelPath);
						const std::string cand = (skP.parent_path() / (skP.stem().string() + ".wmodel")).generic_string();
						std::error_code ec;
						const bool existsEngine = cand.rfind("engine/", 0) == 0
							&& std::filesystem::exists(Paths::EngineContentRoot() / cand.substr(7), ec);
						const bool existsAsset = std::filesystem::exists(Paths::AssetRoot() / cand, ec);
						if (existsEngine || existsAsset || std::filesystem::exists(cand, ec))
							previewPath = cand;
					}
					if (previewPath.empty())
						previewPath = "engine/models/characters/mannequin.wmodel";
				}
				m_PreviewMeshPath = previewPath;

				std::string meshError;
				m_Mesh = Mesh::LoadWModel(previewPath, &meshError);
				bool previewMetaLoaded = false;
				if (m_Mesh)
				{
					if (const Asset::WModelData* sourceData = m_Mesh->GetSkinSourceData())
					{
						m_Data = *sourceData;
						previewMetaLoaded = true;
					}
					else
					{
						previewMetaLoaded = Asset::WModelIO::ReadMetadata(previewPath, m_Data, &meshError);
					}
				}
				if (m_Mesh && previewMetaLoaded)
				{
					m_DataValid = true;
					m_PreviewMorphWeights = m_Mesh->GetDefaultMorphWeights();
					m_SlotMaterials.resize(m_Mesh->GetMaterialSlots().size());
					for (size_t idx = 0; idx < m_Mesh->GetMaterialSlots().size(); ++idx)
					{
						const std::string& slotPath = m_Mesh->GetMaterialSlots()[idx];
						if (!slotPath.empty())
						{
							m_SlotMaterials[idx] = MaterialLibrary::Get().Load(slotPath);
							PrefetchMaterialTextures(m_SlotMaterials[idx]);
						}
					}
					if (m_SelectedNode < 0 && !m_PsdData.DriverBones.empty())
					{
						const int32_t firstDriver = FindNodeByNameCI(m_Data, m_PsdData.DriverBones[0]);
						if (firstDriver >= 0 && static_cast<size_t>(firstDriver) < m_Data.Nodes.size())
						{
							m_SelectedNode = firstDriver;
							const auto& selNode = m_Data.Nodes[static_cast<size_t>(firstDriver)];
							m_SelectedNodeParent = selNode.Parent;
							m_SelectedNodeTranslation = selNode.Translation;
							m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(selNode.Rotation));
							m_SelectedNodeScale = selNode.Scale;
						}
					}
					EvaluatePsdPreviewMorphs(m_Mesh);
				}
				m_PreviewRestPose = false;
				m_AnimPlaying = false;
				m_AnimTime = 0.0f;
				m_AnimClockValid = false;
				m_ShowMesh = true;
				m_ShowBones = true;
				m_ActiveTab = 0;
				const MeshBounds bounds = ComputeWorldBounds();
				m_Focus = bounds.GetCenter();
				const float radius = std::max(0.25f, glm::length(bounds.GetExtents()));
				m_MinDistance = radius * 0.6f;
				m_MaxDistance = radius * 40.0f;
				m_CameraDistance = radius * 3.2f;
				m_Status = Wui::TrFormat("panel.model.psd.loaded", "Loaded PSD {path} | {samples} samples",
					{ { "path", m_LogicalPath }, { "samples", std::to_string(m_PsdData.Samples.size()) } });
				m_StatusIsError = false;
				WLD_CORE_INFO("[psd] preview '{0}': samples={1} drivers={2}",
					m_LogicalPath, m_PsdData.Samples.size(), m_PsdData.DriverBones.size());
				return;
			}
			else
			{
				m_Status = Wui::Tr("panel.model.psd.load_failed", "PSD load failed: ") + (error.empty() ? m_LogicalPath : error);
				m_StatusIsError = true;
				WLD_CORE_WARN("[psd] preview load failed '{0}': {1}", m_LogicalPath, error);
				return;
			}
		}

		m_PreviewLODIndex = 0;
		for (int i = 1; i <= 8; ++i)
			m_LODMeshes[i].reset();
		m_GeneratedLODs.clear();
		m_LODStatusMessage.clear();
		m_CollisionHulls.clear();
		m_CachedCollisionEdges.clear();
		m_CachedCollisionPoints.clear();
		m_CollisionStatusMessage.clear();
		m_CollisionStatusIsError = false;

		const bool forceSync = (std::getenv("WLD_HEADLESS") != nullptr || std::getenv("WLD_CAPTURE_PREVIEW") != nullptr);
		if (m_AsyncLoadFuture.valid())
			m_AsyncLoadFuture.wait();
		m_Status = Wui::Tr("panel.model.status.loading", "Loading ") + m_LogicalPath + "…";
		m_StatusIsError = false;
		// Cached meshes do not carry the original file digest. Build the editable
		// preview and its save baseline from a single byte snapshot on both paths.
		const auto load = [revision = m_AsyncLoadRevision, logicalPath = m_LogicalPath]() -> AsyncModelLoadResult
			{
				AsyncModelLoadResult res;
				res.Revision = revision;
				res.LogicalPath = logicalPath;
				std::vector<uint8_t> rawBytes;
				if (!Asset::WModelIO::ReadRawBytes(logicalPath, rawBytes, &res.Error))
					return res;
				Asset::WModelData fullData;
				if (!Asset::WModelIO::Parse(rawBytes.data(), rawBytes.size(), fullData, &res.Error))
					return res;
				res.Digest = Crypto::Sha256Hex(rawBytes);
				rawBytes.clear();
				rawBytes.shrink_to_fit();
				const bool keepSkinSource = (fullData.VertexLayoutId == Mesh::kVertexLayoutSkinned)
					|| !fullData.MorphTargets.empty();
				if (!keepSkinSource)
				{
					res.Metadata.Flags = fullData.Flags;
					res.Metadata.VertexLayoutId = fullData.VertexLayoutId;
					res.Metadata.Meta = fullData.Meta;
					res.Metadata.Bounds = fullData.Bounds;
					res.Metadata.Submeshes = fullData.Submeshes;
					res.Metadata.Meshes = fullData.Meshes;
					res.Metadata.Nodes = fullData.Nodes;
					res.Metadata.MaterialSlots = fullData.MaterialSlots;
					res.Metadata.Skins = fullData.Skins;
					res.Metadata.Animations = fullData.Animations;
					res.Metadata.Collision = fullData.Collision;
					res.MetadataLoaded = true;
				}
				res.LoadedMesh = Mesh::BuildFromWModel(std::move(fullData), logicalPath, &res.Error);
				if (res.LoadedMesh && keepSkinSource)
				{
					if (const Asset::WModelData* sourceData = res.LoadedMesh->GetSkinSourceData())
					{
						res.Metadata = *sourceData;
						res.MetadataLoaded = true;
					}
				}
				return res;
			};
		if (forceSync)
		{
			auto res = load();
			m_ModelDigest = std::move(res.Digest);
			if (res.LoadedMesh) Mesh::AdoptWModel(StringPool::Get().InternPath(m_LogicalPath), res.LoadedMesh);
			FinalizeModelLoad(std::move(res.LoadedMesh), std::move(res.Metadata), res.MetadataLoaded, res.Error);
			return;
		}
		m_AsyncLoadRunning = true;
		m_AsyncLoadFuture = std::async(std::launch::async, load);
	}

	void ModelPreviewPanel::PollAsyncModelLoad()
	{
		if (!m_AsyncLoadRunning || !m_AsyncLoadFuture.valid())
			return;
		if (m_AsyncLoadFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
			return;
		AsyncModelLoadResult res = m_AsyncLoadFuture.get();
		m_AsyncLoadRunning = false;
		if (res.Revision != m_AsyncLoadRevision || res.LogicalPath != m_LogicalPath)
			return;
		m_ModelDigest = std::move(res.Digest);
		if (res.LoadedMesh) Mesh::AdoptWModel(StringPool::Get().InternPath(m_LogicalPath), res.LoadedMesh);
		FinalizeModelLoad(std::move(res.LoadedMesh), std::move(res.Metadata), res.MetadataLoaded, res.Error);
	}

	void ModelPreviewPanel::FinalizeModelLoad(Ref<Mesh> mesh, Asset::WModelData metaData,
		bool metaLoaded, const std::string& error)
	{
		m_Mesh = std::move(mesh);
		m_Data = std::move(metaData);
		m_DataValid = metaLoaded;
		InvalidatePoseAndBoundsCache();
		m_PreviewNodeEulerOffsets.clear();
		m_HasPreviewPoseOffsetsCache = false;
		if (m_SelectedNode >= static_cast<int>(m_Data.Nodes.size()))
			m_SelectedNode = -1;
		if constexpr (HasCollisionMember<Asset::WModelData>::value)
		{
			if (m_DataValid && m_Data.Collision.CollisionType != 0)
			{
				m_SelectedCollisionType = m_Data.Collision.CollisionType;
				m_BakeHullCount = m_Data.Collision.HullCount > 0 ? m_Data.Collision.HullCount : 4;
				m_BakeConcavityThreshold = m_Data.Collision.ConcavityThreshold > 0.0f ? m_Data.Collision.ConcavityThreshold : 0.05f;
				m_BakeMaxVerticesPerHull = m_Data.Collision.MaxVerticesPerHull > 0 ? m_Data.Collision.MaxVerticesPerHull : 32;
				m_SelectedCollisionProfile = m_Data.Collision.DefaultCollisionProfile.empty() ? "Default" : m_Data.Collision.DefaultCollisionProfile;
				const auto* prof = World::PhysicsSettings::FindProfile(m_SelectedCollisionProfile);
				if (prof)
					m_SelectedCollisionChannel = prof->ObjectType;
				else
					m_SelectedCollisionChannel = 0;
				m_CollisionHulls = m_Data.Collision.ConvexHulls;
				RebuildCollisionEdgeCache();
			}
		}
		ResolveSource();
		RefreshSyncState();
		if (!m_Mesh)
		{
			m_Status = Wui::Tr("panel.model.status.load_failed", "Model load failed: ")
				+ (error.empty() ? m_LogicalPath : error)
				+ (m_SourceExists
					? Wui::Tr("panel.model.status.load_failed_hint",
						" — press Reimport to rebuild this asset from its source")
					: std::string());
			m_StatusIsError = true;
			WLD_CORE_WARN("[model] preview load failed '{0}': {1}", m_LogicalPath, error);
			return;
		}
		m_SlotMaterials.resize(m_Mesh->GetMaterialSlots().size());
		for (size_t index = 0; index < m_Mesh->GetMaterialSlots().size(); ++index)
		{
			const std::string& slotPath = m_Mesh->GetMaterialSlots()[index];
			if (!slotPath.empty())
			{
				m_SlotMaterials[index] = MaterialLibrary::Get().Load(slotPath);
				PrefetchMaterialTextures(m_SlotMaterials[index]);
			}
		}
		const MeshBounds bounds = ComputeWorldBounds();
		m_Focus = bounds.GetCenter();
		const float radius = std::max(0.25f, glm::length(bounds.GetExtents()));
		m_MinDistance = radius * 0.6f;
		m_MaxDistance = radius * 40.0f;
		m_CameraDistance = radius * 3.2f;
		WLD_CORE_INFO("[model] preview frame '{0}': worldBounds=({1},{2},{3})..({4},{5},{6}) focus=({7},{8},{9}) radius={10:.3f} dist={11:.3f}",
			m_LogicalPath, m_Focus.x - bounds.GetExtents().x, m_Focus.y - bounds.GetExtents().y,
			m_Focus.z - bounds.GetExtents().z, m_Focus.x + bounds.GetExtents().x,
			m_Focus.y + bounds.GetExtents().y, m_Focus.z + bounds.GetExtents().z,
			m_Focus.x, m_Focus.y, m_Focus.z, radius, m_CameraDistance);
		std::ostringstream text;
		text << Wui::Tr("panel.model.status.loaded", "Loaded ") << m_LogicalPath
			<< Wui::Tr("panel.model.status.stats_nodes", " | nodes ") << m_Mesh->GetNodes().size()
			<< Wui::Tr("panel.model.status.stats_meshes", " / mesh ") << m_Mesh->GetMeshes().size()
			<< Wui::Tr("panel.model.status.submeshes", " / submeshes ") << m_Mesh->GetSubmeshes().size()
			<< Wui::Tr("panel.model.status.stats_vertices", " / vertices ") << m_Mesh->GetVertexCount()
			<< Wui::Tr("panel.model.status.stats_indices", " / indices ") << m_Mesh->GetIndexCount();
		m_Status = text.str();
		m_StatusIsError = false;
		WLD_CORE_INFO("[model] preview '{0}': nodes={1} meshes={2} submeshes={3} vertices={4}",
			m_LogicalPath, m_Mesh->GetNodes().size(), m_Mesh->GetMeshes().size(),
			m_Mesh->GetSubmeshes().size(), m_Mesh->GetVertexCount());
	}

	void ModelPreviewPanel::PrefetchMaterialTextures(const Ref<Material>& material)
	{
		if (!material)
			return;
		if (std::getenv("WLD_HEADLESS") != nullptr || std::getenv("WLD_CAPTURE_PREVIEW") != nullptr)
			return;
		const MaterialDesc& desc = material->GetDesc();
		auto& lib = TextureLibrary::Get();
		if (!desc.AlbedoTexture.empty()) lib.RequestAsync(desc.AlbedoTexture, true);
		if (!desc.NormalTexture.empty()) lib.RequestAsync(desc.NormalTexture, false);
		if (!desc.MetallicRoughnessTexture.empty()) lib.RequestAsync(desc.MetallicRoughnessTexture, false);
		if (!desc.OcclusionTexture.empty()) lib.RequestAsync(desc.OcclusionTexture, false);
		if (!desc.EmissiveTexture.empty()) lib.RequestAsync(desc.EmissiveTexture, true);
		if (!desc.HeightTexture.empty()) lib.RequestAsync(desc.HeightTexture, false);
		for (const MaterialParamDecl& decl : material->Params())
		{
			if (IsTextureParamType(decl.Type))
			{
				const std::string val = material->ResolvedParamValue(decl.Name);
				if (!val.empty())
					lib.RequestAsync(val, true);
			}
		}
	}

	bool ModelPreviewPanel::EnsureFullModelDataLoaded()
	{
		if (!m_DataValid)
			return false;
		if (!m_Data.Vertices.empty())
			return true;
		std::string err, bytes;
		Asset::WModelData full;
		if (!MatchesModelVersion(ModelAssetTarget(m_LogicalPath), m_ModelDigest, bytes)
			|| !Asset::WModelIO::Parse(AssetBytes(bytes), bytes.size(), full, &err))
		{
			m_Status = err.empty() ? Wui::Tr("panel.model.disk_changed", "Model changed on disk. Reload before saving.") : err;
			m_StatusIsError = true;
			return false;
		}
		MergeModelEdits(full, m_ModelChanges);
		m_Data = std::move(full);
		return !m_Data.Vertices.empty();
	}

	void ModelPreviewPanel::ResolveSource()
	{
		m_SourceLogical.clear();
		m_SourceExists = false;
		m_SettingsLoaded = false;
		if (m_DataValid && !m_Data.Meta.SourcePath.empty())
		{
			if (ModelSourceExistsFast(m_Data.Meta.SourcePath))
			{
				m_SourceLogical = m_Data.Meta.SourcePath;
				m_SourceExists = true;
			}
		}
		std::filesystem::path modelPath(m_LogicalPath);
		for (const char* extension : { ".gltf", ".glb", ".obj", ".fbx" })
		{
			if (m_SourceExists)
				break;
			std::filesystem::path candidate = modelPath;
			candidate.replace_extension(extension);
			const std::string logical = candidate.generic_string();
			if (ModelSourceExistsFast(logical))
			{
				m_SourceLogical = logical;
				m_SourceExists = true;
				break;
			}
		}
		if (m_SourceExists)
		{
			std::string settingsWarning;
			const std::filesystem::path modelDiskPath = (m_LogicalPath.rfind("engine/", 0) == 0 || m_LogicalPath.rfind("Engine/", 0) == 0)
				? (World::Paths::EngineContentRoot() / m_LogicalPath.substr(7))
				: (World::Paths::AssetRoot() / m_LogicalPath);
			m_Settings = Asset::ModelImportSettings::ResolveForImport(
				modelDiskPath.string(),
				&settingsWarning, &m_SettingsFromAsset);
			if (!settingsWarning.empty())
				WLD_CORE_WARN("[model] import settings for '{0}': {1}", m_LogicalPath, settingsWarning);
			m_SettingsLoaded = true;
			m_SettingsDirty = false;
		}
	}

	void ModelPreviewPanel::EvaluateSyncStatus(const AssetFingerprint* fingerprint)
	{
		m_NeedsReimport = false;
		m_SyncDetail.clear();
		if (!m_DataValid)
		{
			m_SyncDetail = Wui::Tr("panel.model.sync.meta_unreadable", "Cannot read .wmodel metadata");
			m_NeedsReimport = true;
			return;
		}
		if (!m_SourceExists)
		{
			m_SyncDetail = Wui::Tr("panel.model.sync.source_missing",
				"Source file not found (same name .gltf/.glb/.obj/.fbx in the same folder)");
			return;
		}
		if (fingerprint && fingerprint->FromContent && fingerprint->Value != m_Data.Meta.SourceFingerprint)
		{
			m_NeedsReimport = true;
			m_SyncDetail = Wui::Tr("panel.model.sync.source_changed", "Source file changed");
			return;
		}
		if (m_SettingsLoaded)
		{
			const uint64_t settingsHash = Asset::ModelImportSettings::Hash(m_Settings);
			if (settingsHash != m_Data.Meta.SettingsHash)
			{
				m_NeedsReimport = true;
				m_SyncDetail = Wui::Tr("panel.model.sync.settings_changed", "Import settings changed");
				return;
			}
		}
		if (m_SettingsDirty)
		{
			m_NeedsReimport = true;
			m_SyncDetail = Wui::Tr("panel.model.sync.settings_edited", "Import settings edited — reimport to apply");
			return;
		}
		if (m_Data.Meta.ImporterVersion != 1u)
		{
			m_NeedsReimport = true;
			m_SyncDetail = Wui::Tr("panel.model.sync.importer_upgraded", "Importer version upgraded");
		}
	}

	void ModelPreviewPanel::PollAsyncSyncCheck()
	{
		if (!m_AsyncSyncRunning || !m_AsyncSyncFuture.valid())
			return;
		if (m_AsyncSyncFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
			return;
		const AsyncSyncCheckResult res = m_AsyncSyncFuture.get();
		m_AsyncSyncRunning = false;
		if (res.SourceLogical != m_SourceLogical)
			return;
		m_CachedSourceFingerprint = res.Fingerprint;
		m_HasSourceFingerprint = true;
		if (res.HasDiskStamp)
		{
			m_LastSourceDiskSize = res.DiskSize;
			m_LastSourceDiskMtime = res.DiskMtime;
			m_HasSourceDiskStamp = true;
		}
		else
		{
			m_HasSourceDiskStamp = false;
		}
		EvaluateSyncStatus(&m_CachedSourceFingerprint);
	}

	void ModelPreviewPanel::RefreshSyncState()
	{
		if (!m_DataValid || !m_SourceExists)
		{
			EvaluateSyncStatus(nullptr);
			return;
		}
		std::uintmax_t diskSize = 0;
		std::filesystem::file_time_type diskMtime {};
		const bool haveDiskStamp = StatSourceDiskFile(m_SourceLogical, diskSize, diskMtime);
		if (m_HasSourceFingerprint && m_HasSourceDiskStamp && haveDiskStamp
			&& diskSize == m_LastSourceDiskSize && diskMtime == m_LastSourceDiskMtime)
		{
			EvaluateSyncStatus(&m_CachedSourceFingerprint);
			return;
		}
		if (!m_AsyncSyncRunning)
		{
			const std::string sourceLogical = m_SourceLogical;
			m_AsyncSyncRunning = true;
			m_AsyncSyncFuture = std::async(std::launch::async,
				[sourceLogical, diskSize, diskMtime, haveDiskStamp]() -> AsyncSyncCheckResult
				{
					AsyncSyncCheckResult res;
					res.SourceLogical = sourceLogical;
					res.DiskSize = diskSize;
					res.DiskMtime = diskMtime;
					res.HasDiskStamp = haveDiskStamp;
					res.Fingerprint = FingerprintAsset(sourceLogical, nullptr);
					return res;
				});
		}
		EvaluateSyncStatus(m_HasSourceFingerprint ? &m_CachedSourceFingerprint : nullptr);
	}

	bool ModelPreviewPanel::Reimport(std::string* message)
	{
		std::string baseline;
		if (m_ModelChanges || !MatchesModelVersion(ModelAssetTarget(m_LogicalPath), m_ModelDigest, baseline))
		{
			m_Status = m_ModelChanges ? Wui::Tr("panel.model.pending_edits", "Save model edits before reimporting.")
				: Wui::Tr("panel.model.disk_changed", "Model changed on disk. Reload before saving.");
			m_StatusIsError = true;
			if (message) *message = m_Status;
			return false;
		}
		if (!m_SourceExists)
		{
			const std::string text = Wui::Tr("panel.model.reimport.source_missing",
				"Reimport failed: source file not found (same name .gltf/.glb/.obj/.fbx next to ")
				+ m_LogicalPath + ")";
			if (message) *message = text;
			m_Status = text;
			m_StatusIsError = true;
			return false;
		}
		const std::filesystem::path source = (m_SourceLogical.rfind("engine/", 0) == 0 || m_SourceLogical.rfind("Engine/", 0) == 0)
			? (World::Paths::EngineContentRoot() / m_SourceLogical.substr(7))
			: (World::Paths::AssetRoot() / m_SourceLogical);
		const bool isEngineTarget = (m_LogicalPath.rfind("engine/", 0) == 0 || m_LogicalPath.rfind("Engine/", 0) == 0);
		const std::filesystem::path outputRootPath = (isEngineTarget && !World::Paths::EngineContentRoot().empty())
			? World::Paths::EngineContentRoot()
			: World::Paths::AssetRoot();
		const std::string logicalInRoot = isEngineTarget ? m_LogicalPath.substr(7) : m_LogicalPath;
		std::string destDir = std::filesystem::path(logicalInRoot).parent_path().generic_string();
		if (destDir == ".") destDir.clear();
		const std::string srcExt = LowerExtension(source);
		Asset::GltfImportResult imported;
		std::string error;
		bool importOk = false;
		if (srcExt == ".fbx")
		{
			Asset::FbxImportResult fbxImported;
			importOk = Asset::FbxImporter::ImportFileWithSettings(
				source.string(), outputRootPath.string(), m_Settings, &fbxImported, &error, destDir);
			if (importOk)
			{
				imported.WModelPath = fbxImported.WModelPath;
				imported.MaterialPaths = fbxImported.MaterialPaths;
				imported.SubmeshCount = fbxImported.SubmeshCount;
				imported.MeshCount = (fbxImported.SubmeshCount > 0u) ? 1u : 0u;
				Asset::WModelData metaModel;
				std::string metaErr;
				if (Asset::WModelIO::ReadMetadata((outputRootPath / fbxImported.WModelPath).string(), metaModel, &metaErr))
				{
					imported.MeshCount = static_cast<uint32_t>(metaModel.Meshes.size());
					imported.NodeCount = static_cast<uint32_t>(metaModel.Nodes.size());
				}
			}
		}
		else if (srcExt == ".obj")
		{
			importOk = Asset::ObjImporter::ImportFile(
				source.string(), outputRootPath.string(), m_Settings, &imported, &error, destDir);
		}
		else
		{
			importOk = Asset::GltfImporter::ImportFileWithSettings(
				source.string(), outputRootPath.string(), m_Settings, &imported, &error, destDir);
		}
		if (!importOk)
		{
			const std::string text = Wui::Tr("panel.model.reimport.failed", "Reimport failed: ")
				+ (error.empty() ? Wui::Tr("panel.model.reimport.unknown_error", "unknown error") : error);
			if (message) *message = text;
			m_Status = text;
			m_StatusIsError = true;
			return false;
		}
		Mesh::ClearWModelCache();
		m_SettingsDirty = false;
		Reload();
		const std::string text = Wui::Tr("panel.model.reimport.done", "Reimported ") + m_LogicalPath
			+ "(mesh " + std::to_string(imported.MeshCount)
			+ Wui::Tr("panel.model.status.submeshes", " / submeshes ") + std::to_string(imported.SubmeshCount)
			+ Wui::TrFormat("panel.model.stats.nodes", " / nodes {count}",
				{ { "count", std::to_string(imported.NodeCount) } })
			+ Wui::Tr("panel.model.stats.materials", " / materials ")
			+ std::to_string(imported.MaterialPaths.size()) + ")";
		if (message) *message = text;
		m_Status = text;
		m_StatusIsError = false;
		WLD_CORE_INFO("[model] reimported '{0}' from '{1}' (nodes={2} submeshes={3})",
			m_LogicalPath, m_SourceLogical, imported.NodeCount, imported.SubmeshCount);
		return true;
	}

	void ModelPreviewPanel::ApplyPsdSample(int sampleIndex)
	{
		if (!m_IsWPsdMode || sampleIndex < 0 || static_cast<size_t>(sampleIndex) >= m_PsdData.Samples.size())
			return;
		m_SelectedPsdSample = sampleIndex;
		m_PreviewNodeEulerOffsets.clear();
		m_PreviewRestPose = false;
		m_AnimPlaying = false;
		const PsdPoseSample& sample = m_PsdData.Samples[static_cast<size_t>(sampleIndex)];
		const size_t driverCount = std::min(m_PsdData.DriverBones.size(), sample.DriverLocalRotations.size());
		for (size_t d = 0; d < driverCount; ++d)
		{
			const int32_t nodeIdx = FindNodeByNameCI(m_Data, m_PsdData.DriverBones[d]);
			if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= m_Data.Nodes.size()) continue;
			const glm::quat bindRot = SafeNormalizeQuatLocal(m_Data.Nodes[static_cast<size_t>(nodeIdx)].Rotation);
			const glm::quat targetRot = SafeNormalizeQuatLocal(sample.DriverLocalRotations[d]);
			glm::quat offsetQuat = SafeNormalizeQuatLocal(glm::inverse(bindRot) * targetRot);
			if (offsetQuat.w < 0.0f) offsetQuat = -offsetQuat;
			const glm::vec3 offsetDeg = glm::degrees(glm::eulerAngles(offsetQuat));
			if (std::isfinite(offsetDeg.x) && std::isfinite(offsetDeg.y) && std::isfinite(offsetDeg.z)
				&& (std::fabs(offsetDeg.x) > 1e-3f || std::fabs(offsetDeg.y) > 1e-3f || std::fabs(offsetDeg.z) > 1e-3f))
				m_PreviewNodeEulerOffsets[nodeIdx] = offsetDeg;
			if (d == 0)
			{
				m_SelectedNode = nodeIdx;
				const auto& selNode = m_Data.Nodes[static_cast<size_t>(nodeIdx)];
				m_SelectedNodeParent = selNode.Parent;
				m_SelectedNodeTranslation = selNode.Translation;
				m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(selNode.Rotation));
				m_SelectedNodeScale = selNode.Scale;
			}
		}
		InvalidatePoseAndBoundsCache();
	}

	void ModelPreviewPanel::EvaluatePsdPreviewMorphs(const Ref<Mesh>& activeMesh)
	{
		if (!m_IsWPsdMode || !m_PsdSolver.IsBuilt() || !activeMesh || !m_DataValid || m_Data.Nodes.empty())
			return;
		const uint32_t morphCount = activeMesh->GetMorphTargetCount();
		if (morphCount == 0u) { m_PreviewMorphWeights.clear(); return; }
		if (m_PreviewMorphWeights.size() != morphCount)
			m_PreviewMorphWeights = activeMesh->GetDefaultMorphWeights();
		const bool useCachedWorld = (m_CachedNodeWorld.size() == m_Data.Nodes.size());
		std::vector<glm::quat> driverRots;
		driverRots.reserve(m_PsdData.DriverBones.size());
		for (const std::string& driverName : m_PsdData.DriverBones)
		{
			const int32_t nodeIdx = FindNodeByNameCI(m_Data, driverName);
			if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= m_Data.Nodes.size())
			{ driverRots.emplace_back(1.0f, 0.0f, 0.0f, 0.0f); continue; }
			if (useCachedWorld)
			{
				const glm::quat childRot = ExtractRotationFromMat(m_CachedNodeWorld[static_cast<size_t>(nodeIdx)]);
				const int32_t parentIdx = m_Data.Nodes[static_cast<size_t>(nodeIdx)].Parent;
				if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < m_CachedNodeWorld.size())
				{
					const glm::quat parentRot = ExtractRotationFromMat(m_CachedNodeWorld[static_cast<size_t>(parentIdx)]);
					driverRots.push_back(SafeNormalizeQuatLocal(glm::inverse(parentRot) * childRot));
				}
				else
					driverRots.push_back(childRot);
			}
			else
			{
				glm::quat localRot = SafeNormalizeQuatLocal(m_Data.Nodes[static_cast<size_t>(nodeIdx)].Rotation);
				if (const auto it = m_PreviewNodeEulerOffsets.find(nodeIdx); it != m_PreviewNodeEulerOffsets.end())
					localRot = SafeNormalizeQuatLocal(localRot * SafeNormalizeQuatLocal(glm::quat(glm::radians(it->second))));
				driverRots.push_back(localRot);
			}
		}
		std::vector<float> evalWeights;
		m_PsdSolver.Evaluate(driverRots, evalWeights);
		for (size_t k = 0; k < evalWeights.size(); ++k)
		{
			const float w = std::isfinite(evalWeights[k]) ? std::clamp(evalWeights[k], 0.0f, 1.0f) : 0.0f;
			const std::string targetName = (k < m_PsdData.TargetMorphNames.size()) ? m_PsdData.TargetMorphNames[k] : std::string();
			if (!targetName.empty())
			{
				const int32_t foundIdx = activeMesh->FindMorphTargetIndex(targetName);
				if (foundIdx >= 0 && static_cast<uint32_t>(foundIdx) < morphCount)
					m_PreviewMorphWeights[static_cast<size_t>(foundIdx)] = w;
			}
			else if (k < m_PsdData.TargetMorphSlots.size())
			{
				const uint32_t fallbackSlot = static_cast<uint32_t>(m_PsdData.TargetMorphSlots[k]);
				if (fallbackSlot < morphCount)
					m_PreviewMorphWeights[static_cast<size_t>(fallbackSlot)] = w;
			}
		}
	}

	void ModelPreviewPanel::UpdatePreviewTargetSize(const Wui::WuiRect& previewRect)
	{
		const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		const uint32_t desiredW = std::clamp(static_cast<uint32_t>(std::round(previewRect.W * uiScale)), 256u, 4096u);
		const uint32_t desiredH = std::clamp(static_cast<uint32_t>(std::round(previewRect.H * uiScale)), 256u, 4096u);

		if (desiredW != m_PreviewWidth || desiredH != m_PreviewHeight)
		{
			m_PreviewWidth = desiredW;
			m_PreviewHeight = desiredH;
			ReleaseGpuResources(/*defer=*/true);
		}
	}

	void ModelPreviewPanel::EnsureGpuResources()
	{
		if (m_PreviewWidth == 0 || m_PreviewHeight == 0)
		{
			m_PreviewWidth = 512;
			m_PreviewHeight = 512;
		}
		const Rhi::Handle<Rhi::Device>& device = Renderer::GetDevice();
		if (!device)
			return;
		if (m_GpuDevice == device.get() && m_PreviewFramebuffer)
			return;
		ReleaseGpuResources(/*defer=*/true);
		m_GpuDevice = device.get();

		const Rhi::SampleCount previewSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
		const bool multisampled = previewSamples != Rhi::SampleCount::Count1;

		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment color;
		color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		color.Samples = previewSamples;
		color.Load = Rhi::LoadOp::Clear;
		color.Store = Rhi::StoreOp::Store;
		color.InitialLayout = Rhi::AttachmentLayout::Undefined;
		color.FinalLayout = multisampled ? Rhi::AttachmentLayout::ColorAttachment
			: Rhi::AttachmentLayout::ShaderReadOnly;
		color.Clear.Color = { 0.12f, 0.13f, 0.15f, 1.0f };

		Rhi::RenderPassAttachment entityId;
		entityId.Format = Rhi::Format::R32_SINT;
		entityId.Samples = previewSamples;
		entityId.Load = Rhi::LoadOp::Clear;
		entityId.Store = Rhi::StoreOp::Store;
		entityId.InitialLayout = Rhi::AttachmentLayout::Undefined;
		entityId.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		const int minusOne = -1;
		std::memcpy(&entityId.Clear.Color, &minusOne, sizeof(int));

		Rhi::RenderPassAttachment gbuffer;
		gbuffer.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		gbuffer.Samples = previewSamples;
		gbuffer.Load = Rhi::LoadOp::Clear;
		gbuffer.Store = Rhi::StoreOp::Store;
		gbuffer.InitialLayout = Rhi::AttachmentLayout::Undefined;
		gbuffer.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		gbuffer.Clear.Color = { 0.0f, 0.0f, 0.0f, -1.0f };

		Rhi::RenderPassAttachment albedo;
		albedo.Format = Rhi::Format::R8G8B8A8_UNORM;
		albedo.Samples = previewSamples;
		albedo.Load = Rhi::LoadOp::Clear;
		albedo.Store = Rhi::StoreOp::Store;
		albedo.InitialLayout = Rhi::AttachmentLayout::Undefined;
		albedo.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		albedo.Clear.Color = { 0.0f, 0.0f, 0.0f, 0.0f };

		Rhi::RenderPassAttachment depth;
		depth.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depth.Samples = previewSamples;
		depth.Load = Rhi::LoadOp::Clear;
		depth.Store = Rhi::StoreOp::Store;
		depth.InitialLayout = Rhi::AttachmentLayout::Undefined;
		depth.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
		depth.Clear.IsDepthStencil = true;
		depth.Clear.DepthStencil.Depth = 1.0f;

		passDesc.Attachments = { color, entityId, gbuffer, albedo, depth };
		Rhi::SubpassDesc subpass;
		subpass.ColorAttachments = {
			{ 0, Rhi::AttachmentLayout::ColorAttachment },
			{ 1, Rhi::AttachmentLayout::ColorAttachment },
			{ 2, Rhi::AttachmentLayout::ColorAttachment },
			{ 3, Rhi::AttachmentLayout::ColorAttachment },
		};
		subpass.DepthStencilAttachment = { 4, Rhi::AttachmentLayout::DepthStencilAttachment };
		if (multisampled)
		{
			Rhi::RenderPassAttachment colorResolve;
			colorResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			colorResolve.Samples = Rhi::SampleCount::Count1;
			colorResolve.Load = Rhi::LoadOp::DontCare;
			colorResolve.Store = Rhi::StoreOp::Store;
			colorResolve.InitialLayout = Rhi::AttachmentLayout::Undefined;
			colorResolve.FinalLayout = Rhi::AttachmentLayout::ShaderReadOnly;
			passDesc.Attachments.push_back(colorResolve);    // 5
			subpass.ResolveAttachments = { 5, UINT32_MAX, UINT32_MAX, UINT32_MAX };
		}
		passDesc.Subpasses = { subpass };
		passDesc.DebugName = "Model.PreviewPass";
		m_PreviewPass = device->CreateRenderPass(passDesc);

		Rhi::TextureDesc colorDesc;
		colorDesc.Type = Rhi::TextureType::Texture2D;
		colorDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		colorDesc.Extent = { m_PreviewWidth, m_PreviewHeight, 1 };
		colorDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		colorDesc.DebugName = "Model.PreviewColor";
		m_PreviewColor = device->CreateTexture(colorDesc);

		Rhi::TextureDesc depthDesc;
		depthDesc.Type = Rhi::TextureType::Texture2D;
		depthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depthDesc.Extent = { m_PreviewWidth, m_PreviewHeight, 1 };
		depthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
		depthDesc.DebugName = "Model.PreviewDepth";
		if (multisampled)
		{
			Rhi::TextureDesc msaaColorDesc = colorDesc;
			msaaColorDesc.Samples = previewSamples;
			msaaColorDesc.Usage = Rhi::TextureUsageColorAttachment;
			msaaColorDesc.DebugName = "Model.PreviewColorMSAA";
			m_PreviewColorMsaa = device->CreateTexture(msaaColorDesc);
			Rhi::TextureDesc msaaEntityDesc = msaaColorDesc;
			msaaEntityDesc.Format = Rhi::Format::R32_SINT;
			msaaEntityDesc.DebugName = "Model.PreviewEntityIdMSAA";
			m_PreviewEntityMsaa = device->CreateTexture(msaaEntityDesc);
			Rhi::TextureDesc msaaGbufferDesc = msaaColorDesc;
			msaaGbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			msaaGbufferDesc.DebugName = "Model.PreviewGBufferMSAA";
			m_PreviewGBufferMsaa = device->CreateTexture(msaaGbufferDesc);
			Rhi::TextureDesc msaaAlbedoDesc = msaaColorDesc;
			msaaAlbedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			msaaAlbedoDesc.DebugName = "Model.PreviewAlbedoMSAA";
			m_PreviewAlbedoMsaa = device->CreateTexture(msaaAlbedoDesc);
			Rhi::TextureDesc msaaDepthDesc = msaaColorDesc;
			msaaDepthDesc.Format = Rhi::Format::D24_UNORM_S8_UINT;
			msaaDepthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment;
			msaaDepthDesc.DebugName = "Model.PreviewDepthMSAA";
			m_PreviewDepthMsaa = device->CreateTexture(msaaDepthDesc);
		}
		else
		{
			Rhi::TextureDesc entityDesc;
			entityDesc.Type = Rhi::TextureType::Texture2D;
			entityDesc.Format = Rhi::Format::R32_SINT;
			entityDesc.Extent = { m_PreviewWidth, m_PreviewHeight, 1 };
			entityDesc.Usage = Rhi::TextureUsageColorAttachment;
			entityDesc.DebugName = "Model.PreviewEntityId";
			m_PreviewEntityId = device->CreateTexture(entityDesc);

			Rhi::TextureDesc gbufferDesc;
			gbufferDesc.Type = Rhi::TextureType::Texture2D;
			gbufferDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			gbufferDesc.Extent = { m_PreviewWidth, m_PreviewHeight, 1 };
			gbufferDesc.Usage = Rhi::TextureUsageColorAttachment;
			gbufferDesc.DebugName = "Model.PreviewGBuffer";
			m_PreviewGBuffer = device->CreateTexture(gbufferDesc);

			Rhi::TextureDesc albedoDesc;
			albedoDesc.Type = Rhi::TextureType::Texture2D;
			albedoDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			albedoDesc.Extent = { m_PreviewWidth, m_PreviewHeight, 1 };
			albedoDesc.Usage = Rhi::TextureUsageColorAttachment;
			albedoDesc.DebugName = "Model.PreviewAlbedo";
			m_PreviewAlbedo = device->CreateTexture(albedoDesc);

			m_PreviewDepth = device->CreateTexture(depthDesc);
		}

		Rhi::FramebufferDesc framebufferDesc;
		framebufferDesc.RenderPass = m_PreviewPass;
		framebufferDesc.Extent = { m_PreviewWidth, m_PreviewHeight };
		if (multisampled)
			framebufferDesc.Attachments = { m_PreviewColorMsaa, m_PreviewEntityMsaa, m_PreviewGBufferMsaa,
				m_PreviewAlbedoMsaa, m_PreviewDepthMsaa, m_PreviewColor };
		else
			framebufferDesc.Attachments = { m_PreviewColor, m_PreviewEntityId, m_PreviewGBuffer,
				m_PreviewAlbedo, m_PreviewDepth };
		framebufferDesc.DebugName = "Model.PreviewFramebuffer";
		m_PreviewFramebuffer = device->CreateFramebuffer(framebufferDesc);

		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
			m_PreviewCommands[slot] = device->CreateCommandBuffer("Model.Preview#" + std::to_string(slot));

		Rhi::BufferDesc cameraDesc;
		cameraDesc.Size = sizeof(glm::mat4);
		cameraDesc.Usage = Rhi::BufferUsageUniform;
		cameraDesc.Memory = Rhi::MemoryHint::HostVisible;
		cameraDesc.DebugName = "Model.Preview.Camera";
		m_PreviewCameraBuffer = device->CreateBuffer(cameraDesc);
		m_PreviewCameraSet = device->CreateDescriptorSet(Renderer::GetGlobalDescriptorSetLayout());
		if (m_PreviewCameraSet)
		{
			std::vector<Rhi::DescriptorWrite> writes;
			Rhi::DescriptorWrite camera;
			camera.Binding = 0;
			camera.Type = Rhi::DescriptorType::UniformBuffer;
			camera.Buffer = m_PreviewCameraBuffer;
			writes.push_back(camera);
			for (Rhi::DescriptorWrite& lighting : Renderer3D::MakeGlobalLightingWrites(nullptr))
				writes.push_back(std::move(lighting));
			m_PreviewCameraSet->Update(writes);
		}

		{
			Rhi::ShaderStageSource vsStage;
			Rhi::ShaderStageSource psStage;
			std::string shaderError;
			if (ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, "assets/shaders/Preview_Line.slang",
					"VSMain", "vs_6_0", vsStage, &shaderError)
				&& ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, "assets/shaders/Preview_Line.slang",
					"PSMain", "ps_6_0", psStage, &shaderError))
			{
				Rhi::ShaderDesc shaderDesc;
				shaderDesc.DebugName = "Model.PreviewLineShader";
				shaderDesc.Stages.push_back(std::move(vsStage));
				shaderDesc.Stages.push_back(std::move(psStage));
				m_PreviewLineShader = device->CreateShader(shaderDesc);
				if (m_PreviewLineShader)
				{
					Rhi::PipelineDesc pipeDesc;
					pipeDesc.Shader = m_PreviewLineShader;
					pipeDesc.RenderPass = m_PreviewPass;
					pipeDesc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout() };
					pipeDesc.Topology = Rhi::PrimitiveTopology::LineList;
					pipeDesc.LineWidth = 1.5f;
					pipeDesc.Samples = previewSamples;
					pipeDesc.Cull = Rhi::CullMode::None;
					pipeDesc.DepthStencil.DepthTest = true;
					pipeDesc.DepthStencil.DepthWrite = false;
					pipeDesc.DepthStencil.DepthCompare = Rhi::CompareOp::LessOrEqual;
					pipeDesc.VertexBindings.push_back({ 0, sizeof(PreviewLineVertex), false });
					pipeDesc.VertexAttributes = {
						{ 0, 0, Rhi::Format::R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(PreviewLineVertex, Position)) },
						{ 1, 0, Rhi::Format::R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(PreviewLineVertex, Color)) }
					};
					Rhi::BlendAttachmentState colorBlend;
					colorBlend.BlendEnable = true;
					colorBlend.SrcColor = Rhi::BlendFactor::SrcAlpha;
					colorBlend.DstColor = Rhi::BlendFactor::OneMinusSrcAlpha;
					colorBlend.ColorOp = Rhi::BlendOp::Add;
					colorBlend.SrcAlpha = Rhi::BlendFactor::SrcAlpha;
					colorBlend.DstAlpha = Rhi::BlendFactor::OneMinusSrcAlpha;
					colorBlend.AlphaOp = Rhi::BlendOp::Add;
					colorBlend.ColorWriteMask = 0xF;
					Rhi::BlendAttachmentState maskedOff;
					maskedOff.BlendEnable = false;
					maskedOff.ColorWriteMask = 0x0;
					pipeDesc.Blends = { colorBlend, maskedOff, maskedOff, maskedOff };
					pipeDesc.DebugName = "Model.PreviewLinePipeline";
					m_PreviewLinePipeline = device->CreatePipeline(pipeDesc);
				}
			}
			else if (!shaderError.empty())
			{
				WLD_CORE_WARN("[model] preview line shader unavailable: {0}", shaderError);
			}
		}
	}

	void ModelPreviewPanel::ReleaseGpuResources(bool defer)
	{
		if (defer)
		{
			std::array<Rhi::Handle<Rhi::Buffer>, Renderer::FramesInFlight> lineBuffers {};
			std::array<Rhi::Handle<Rhi::CommandBuffer>, Renderer::FramesInFlight> commands {};
			for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
			{
				lineBuffers[slot] = m_PreviewLineBuffers[slot];
				commands[slot] = m_PreviewCommands[slot];
			}
			Renderer::QueueRelease([
				color = m_PreviewColor, entityId = m_PreviewEntityId,
				gbuffer = m_PreviewGBuffer, albedo = m_PreviewAlbedo,
				depth = m_PreviewDepth, colorMsaa = m_PreviewColorMsaa,
				entityMsaa = m_PreviewEntityMsaa, gbufferMsaa = m_PreviewGBufferMsaa,
				albedoMsaa = m_PreviewAlbedoMsaa, depthMsaa = m_PreviewDepthMsaa,
				cameraBuffer = m_PreviewCameraBuffer, lineBuffers,
				lineShader = m_PreviewLineShader, pass = m_PreviewPass,
				framebuffer = m_PreviewFramebuffer, linePipeline = m_PreviewLinePipeline,
				cameraSet = m_PreviewCameraSet, commands]() {});
		}
		m_PreviewLinePipeline = nullptr;
		m_PreviewLineShader = nullptr;
		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
		{
			m_PreviewLineBuffers[slot] = nullptr;
			m_PreviewLineCapacities[slot] = 0;
			m_PreviewGridUploadedGen[slot] = 0;
			m_PreviewGridUploadedVerts[slot] = 0;
		}
		m_PreviewPass = nullptr;
		m_PreviewFramebuffer = nullptr;
		m_PreviewColor = nullptr;
		m_PreviewEntityId = nullptr;
		m_PreviewGBuffer = nullptr;
		m_PreviewAlbedo = nullptr;
		m_PreviewDepth = nullptr;
		m_PreviewColorMsaa = nullptr;
		m_PreviewEntityMsaa = nullptr;
		m_PreviewGBufferMsaa = nullptr;
		m_PreviewAlbedoMsaa = nullptr;
		m_PreviewDepthMsaa = nullptr;
		for (Rhi::Handle<Rhi::CommandBuffer>& command : m_PreviewCommands)
			command = nullptr;
		m_PreviewCameraBuffer = nullptr;
		m_PreviewCameraSet = nullptr;
		m_GpuDevice = nullptr;
		m_PreviewTextureHandle = nullptr;
		++m_UiTextureGeneration;
	}

	bool ModelPreviewPanel::HasSkinnedMesh() const
	{
		if (!m_DataValid || m_Data.Skins.empty())
			return false;
		for (const Asset::WModelMeshRange& mesh : m_Data.Meshes)
		{
			if (mesh.SkinIndex >= 0 && static_cast<size_t>(mesh.SkinIndex) < m_Data.Skins.size())
				return true;
		}
		return false;
	}

	float ModelPreviewPanel::AnimationClipDuration() const
	{
		const Asset::WModelAnimation* clip = ActiveClip();
		return clip ? clip->Duration : 0.0f;
	}

	const Asset::WModelAnimation* ModelPreviewPanel::ActiveClip() const
	{
		if (!m_DataValid || m_Data.Animations.empty())
			return nullptr;
		const size_t index = static_cast<size_t>(std::clamp(m_AnimClipIndex, 0,
			static_cast<int>(m_Data.Animations.size()) - 1));
		return &m_Data.Animations[index];
	}

	void ModelPreviewPanel::FramePreview()
	{
		if (!m_Mesh)
			return;
		const MeshBounds bounds = ComputeWorldBounds();
		m_Focus = bounds.GetCenter();
		const float radius = std::max(0.25f, glm::length(bounds.GetExtents()));
		m_MinDistance = radius * 0.6f;
		m_MaxDistance = radius * 40.0f;
		m_CameraDistance = radius * 3.2f;
		m_OrbitYaw = 0.6f;
		m_OrbitPitch = 0.25f;
	}

	uint64_t ModelPreviewPanel::RenderPreview(const Wui::WuiTheme& theme)
	{
		WLD_TRACE_FUNCTION();
		Ref<Mesh> activeMesh = m_Mesh;
		if (m_PreviewLODIndex >= 1 && m_PreviewLODIndex <= 8 && m_LODMeshes[m_PreviewLODIndex])
			activeMesh = m_LODMeshes[m_PreviewLODIndex];

		if (!activeMesh && !(m_DataValid && !m_Data.Nodes.empty()))
			return 0;
		EnsureGpuResources();
		const uint32_t frameSlot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		Rhi::Handle<Rhi::CommandBuffer>& command =
			m_PreviewCommands[frameSlot];
		if (!m_PreviewFramebuffer || !m_PreviewCameraSet || !command)
			return 0;

		const float distance = m_CameraDistance;
		const glm::vec3 eye {
			m_Focus.x + distance * std::cos(m_OrbitPitch) * std::sin(m_OrbitYaw),
			m_Focus.y + distance * std::sin(m_OrbitPitch),
			m_Focus.z + distance * std::cos(m_OrbitPitch) * std::cos(m_OrbitYaw) };
		const glm::mat4 view = glm::lookAt(eye, m_Focus, glm::vec3(0.0f, 1.0f, 0.0f));
		const float nearPlane = std::max(0.01f, m_CameraDistance * 0.01f);
		const float aspect = static_cast<float>(m_PreviewWidth) / static_cast<float>(std::max(1u, m_PreviewHeight));
		const glm::mat4 projection = glm::perspective(glm::radians(35.0f), aspect, nearPlane,
			m_CameraDistance * 4.0f + 100.0f);
		m_LastCameraView = view;
		m_LastCameraProj = projection;
		const glm::mat4 viewProjection = AdaptViewProjectionForOffscreen(projection * view,
			Renderer::GetBackendName() == "vulkan");
		m_PreviewCameraBuffer->SetData(&viewProjection, sizeof(glm::mat4));

		std::vector<Rhi::ClearValue> clears(5);
		clears[0].Color = { 0.12f, 0.13f, 0.15f, 1.0f };
		const int minusOne = -1;
		std::memcpy(&clears[1].Color, &minusOne, sizeof(int));
		clears[2].Color = { 0.0f, 0.0f, 0.0f, -1.0f };
		clears[3].Color = { 0.0f, 0.0f, 0.0f, 0.0f };
		clears[4].IsDepthStencil = true;
		clears[4].DepthStencil.Depth = 1.0f;

		command->Begin();
		command->BeginRenderPass(m_PreviewPass, m_PreviewFramebuffer, clears);
		command->SetViewport({ 0, 0, static_cast<float>(m_PreviewWidth), static_cast<float>(m_PreviewHeight) });
		command->SetScissor({ 0, 0, m_PreviewWidth, m_PreviewHeight });
		command->BindDescriptorSet(m_PreviewCameraSet, 0);
		const bool nonBlockingPreview = m_PendingPreviewCapture.empty()
			&& std::getenv("WLD_HEADLESS") == nullptr
			&& std::getenv("WLD_CAPTURE_PREVIEW") == nullptr;
		Renderer3D::SetNonBlockingTextures(nonBlockingPreview);
		Renderer3D::BeginScene(viewProjection, command);
		Renderer3D::SetGlobalDescriptorSet(m_PreviewCameraSet);
		Renderer3D::BindPipelineForCurrentPass();

		const uint32_t slotBase = activeMesh ? Renderer3D::ReserveSlotBase(
			static_cast<uint32_t>(Wui::HashId((m_ViewId.empty() ? m_PanelId : m_ViewId).c_str()) ^ 0x5F17u),
			static_cast<uint32_t>(std::max<size_t>(1, activeMesh->GetSubmeshes().size()))) : 0;
		const bool skinnedLayout = activeMesh && activeMesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned;
		const bool needPoseEval = m_DataValid && ((skinnedLayout && m_ShowMesh) || (m_ShowBones && !m_Data.Nodes.empty()) || m_IsWPsdMode);
		const bool hasPreviewPoseOffsets = !m_PreviewNodeEulerOffsets.empty();
		const bool poseUpToDate = m_PoseCacheValid
			&& m_PoseCacheClipIndex == m_AnimClipIndex
			&& m_PoseCacheAnimTime == m_AnimTime
			&& m_PoseCacheRestPose == m_PreviewRestPose
			&& m_HasPreviewPoseOffsetsCache == hasPreviewPoseOffsets
			&& m_PoseCacheRevision == m_PoseRevision;
		if (needPoseEval && !poseUpToDate)
		{
			static const Asset::WModelAnimation kEmptyClip;
			const Asset::WModelAnimation* active = ActiveClip();
			const Asset::WModelAnimation& clip = (m_PreviewRestPose || !active) ? kEmptyClip : *active;
			const float evalTime = m_PreviewRestPose ? 0.0f : m_AnimTime;
			const size_t meshCount = activeMesh ? activeMesh->GetMeshes().size() : 0;
			m_CachedSkinPalettes.assign(meshCount, {});
			m_CachedNodeWorld.clear();
			bool capturedNodeWorld = false;

			auto safeQuatNormalize = [](const glm::quat& q) -> glm::quat
			{
				const float len = glm::length(q);
				if (!std::isfinite(len) || len <= 1e-6f)
					return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				return q / len;
			};

			auto evalNodeWorldPose = [&]()
			{
				if (m_Data.Nodes.empty())
					return;
				const size_t nodeCount = m_Data.Nodes.size();
				std::vector<glm::vec3> translations(nodeCount);
				std::vector<glm::quat> rotations(nodeCount);
				std::vector<glm::vec3> scales(nodeCount);
				for (size_t i = 0; i < nodeCount; ++i)
				{
					translations[i] = m_Data.Nodes[i].Translation;
					rotations[i] = safeQuatNormalize(m_Data.Nodes[i].Rotation);
					scales[i] = m_Data.Nodes[i].Scale;
				}
				if (!m_PreviewRestPose && !clip.Channels.empty())
				{
					for (const auto& ch : clip.Channels)
					{
						if (ch.TargetNode >= nodeCount || ch.Keys.empty()) continue;
						if (evalTime <= ch.Keys.front().Time)
						{
							if (ch.Path == Asset::WModelIO::WModelAnimationPath::Translation) translations[ch.TargetNode] = glm::vec3(ch.Keys.front().Value);
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation) rotations[ch.TargetNode] = safeQuatNormalize(glm::quat(ch.Keys.front().Value.w, ch.Keys.front().Value.x, ch.Keys.front().Value.y, ch.Keys.front().Value.z));
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale) scales[ch.TargetNode] = glm::vec3(ch.Keys.front().Value);
						}
						else if (evalTime >= ch.Keys.back().Time)
						{
							if (ch.Path == Asset::WModelIO::WModelAnimationPath::Translation) translations[ch.TargetNode] = glm::vec3(ch.Keys.back().Value);
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation) rotations[ch.TargetNode] = safeQuatNormalize(glm::quat(ch.Keys.back().Value.w, ch.Keys.back().Value.x, ch.Keys.back().Value.y, ch.Keys.back().Value.z));
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale) scales[ch.TargetNode] = glm::vec3(ch.Keys.back().Value);
						}
						else
						{
							const auto it = std::upper_bound(ch.Keys.begin(), ch.Keys.end(), evalTime,
								[](float timeVal, const Asset::WModelAnimationKey& k) { return timeVal < k.Time; });
							const size_t k1 = static_cast<size_t>(std::distance(ch.Keys.begin(), it));
							const size_t k0 = k1 > 0 ? k1 - 1 : 0;
							if (k0 + 1 < ch.Keys.size())
							{
								const float factor = (evalTime - ch.Keys[k0].Time) / std::max(0.0001f, ch.Keys[k0 + 1].Time - ch.Keys[k0].Time);
								if (ch.Path == Asset::WModelIO::WModelAnimationPath::Translation)
									translations[ch.TargetNode] = glm::mix(glm::vec3(ch.Keys[k0].Value), glm::vec3(ch.Keys[k0 + 1].Value), factor);
								else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation)
								{
									const glm::quat q0 = safeQuatNormalize(glm::quat(ch.Keys[k0].Value.w, ch.Keys[k0].Value.x, ch.Keys[k0].Value.y, ch.Keys[k0].Value.z));
									const glm::quat q1 = safeQuatNormalize(glm::quat(ch.Keys[k0 + 1].Value.w, ch.Keys[k0 + 1].Value.x, ch.Keys[k0 + 1].Value.y, ch.Keys[k0 + 1].Value.z));
									rotations[ch.TargetNode] = safeQuatNormalize(glm::slerp(q0, q1, factor));
								}
								else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale)
									scales[ch.TargetNode] = glm::mix(glm::vec3(ch.Keys[k0].Value), glm::vec3(ch.Keys[k0 + 1].Value), factor);
							}
						}
					}
				}
				for (const auto& [nodeIdx, offsetDeg] : m_PreviewNodeEulerOffsets)
				{
					if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= nodeCount)
						continue;
					if (!std::isfinite(offsetDeg.x) || !std::isfinite(offsetDeg.y) || !std::isfinite(offsetDeg.z))
						continue;
					const glm::quat offsetQuat = safeQuatNormalize(glm::quat(glm::radians(offsetDeg)));
					rotations[static_cast<size_t>(nodeIdx)] = safeQuatNormalize(
						rotations[static_cast<size_t>(nodeIdx)] * offsetQuat);
				}
				m_CachedNodeWorld.assign(nodeCount, glm::mat4(1.0f));
				std::vector<uint8_t> state(nodeCount, 0);
				std::function<glm::mat4(size_t)> resolve = [&](size_t idx) -> glm::mat4
				{
					if (state[idx] == 2) return m_CachedNodeWorld[idx];
					if (state[idx] == 1) return glm::mat4(1.0f);
					state[idx] = 1;
					glm::mat4 parentWorld(1.0f);
					const int32_t p = m_Data.Nodes[idx].Parent;
					if (p >= 0 && static_cast<size_t>(p) < nodeCount && static_cast<size_t>(p) != idx)
						parentWorld = resolve(static_cast<size_t>(p));
					m_CachedNodeWorld[idx] = parentWorld * glm::translate(glm::mat4(1.0f), translations[idx])
						* glm::mat4_cast(rotations[idx])
						* glm::scale(glm::mat4(1.0f), scales[idx]);
					state[idx] = 2;
					return m_CachedNodeWorld[idx];
				};
				for (size_t i = 0; i < nodeCount; ++i)
					resolve(i);
			};

			if ((hasPreviewPoseOffsets || !m_BoneToNode.empty()) && !m_Data.Nodes.empty())
			{
				evalNodeWorldPose();
				capturedNodeWorld = !m_CachedNodeWorld.empty();
				if (skinnedLayout)
				{
					const size_t nodeCount = m_CachedNodeWorld.size();
					for (size_t meshIndex = 0; meshIndex < meshCount && meshIndex < m_Data.Meshes.size(); ++meshIndex)
					{
						const int32_t skinIndex = m_Data.Meshes[meshIndex].SkinIndex;
						if (skinIndex < 0 || static_cast<size_t>(skinIndex) >= m_Data.Skins.size())
							continue;
						const Asset::WModelSkin& skin = m_Data.Skins[static_cast<size_t>(skinIndex)];
						const size_t jointCount = skin.JointNodes.size();
						if (jointCount == 0 || skin.InverseBindMatrices.size() < jointCount)
							continue;
						glm::mat4 meshWorld(1.0f);
						for (size_t ni = 0; ni < nodeCount; ++ni)
						{
							const int32_t mIdx = m_Data.Nodes[ni].MeshIndex;
							if (mIdx >= 0 && static_cast<size_t>(mIdx) < m_Data.Meshes.size()
								&& m_Data.Meshes[static_cast<size_t>(mIdx)].SkinIndex == skinIndex)
							{
								meshWorld = m_CachedNodeWorld[ni];
								break;
							}
						}
						const float det = glm::determinant(meshWorld);
						const glm::mat4 inverseMesh = (std::isfinite(det) && std::fabs(det) > 1e-12f)
							? glm::inverse(meshWorld) : glm::mat4(1.0f);
						auto& palette = m_CachedSkinPalettes[meshIndex];
						palette.assign(jointCount, glm::mat4(1.0f));
						for (size_t j = 0; j < jointCount; ++j)
						{
							const uint32_t jn = skin.JointNodes[j];
							if (static_cast<size_t>(jn) < nodeCount)
								palette[j] = inverseMesh * m_CachedNodeWorld[static_cast<size_t>(jn)] * skin.InverseBindMatrices[j];
						}
					}
				}
			}
			else
			{
				if (skinnedLayout)
				{
					for (size_t meshIndex = 0; meshIndex < meshCount && meshIndex < m_Data.Meshes.size(); ++meshIndex)
					{
						const int32_t skinIndex = m_Data.Meshes[meshIndex].SkinIndex;
						if (skinIndex < 0 || static_cast<size_t>(skinIndex) >= m_Data.Skins.size())
							continue;
						if (m_PreviewRestPose)
						{
							m_CachedSkinPalettes[meshIndex].assign(m_Data.Skins[static_cast<size_t>(skinIndex)].JointNodes.size(), glm::mat4(1.0f));
						}
						else if (!capturedNodeWorld)
						{
							m_CachedSkinPalettes[meshIndex] = AnimationSystem::ComputePaletteAndNodeWorld(
								m_Data, static_cast<uint32_t>(skinIndex), clip, evalTime, m_CachedNodeWorld);
							capturedNodeWorld = !m_CachedNodeWorld.empty();
						}
						else
						{
							m_CachedSkinPalettes[meshIndex] = AnimationSystem::ComputePalette(
								m_Data, static_cast<uint32_t>(skinIndex), clip, evalTime);
						}
					}
				}
				if (!capturedNodeWorld && !m_Data.Nodes.empty() && (m_ShowBones || m_IsWPsdMode))
				{
					evalNodeWorldPose();
				}
			}
			m_PoseCacheValid = true;
			m_PoseCacheClipIndex = m_AnimClipIndex;
			m_PoseCacheAnimTime = m_AnimTime;
			m_PoseCacheRestPose = m_PreviewRestPose;
			m_HasPreviewPoseOffsetsCache = hasPreviewPoseOffsets;
			m_PoseCacheRevision = m_PoseRevision;
		}
		if (m_IsWPsdMode && m_PsdSolver.IsBuilt() && activeMesh
			&& (!poseUpToDate || m_PreviewMorphWeights.size() != activeMesh->GetMorphTargetCount()))
		{
			EvaluatePsdPreviewMorphs(activeMesh);
		}
		if (activeMesh && m_ShowMesh)
		{
		uint32_t drawIndex = 0;
		const std::vector<MeshNode>& nodes = activeMesh->GetNodes();
		const std::vector<MeshRange>& meshes = activeMesh->GetMeshes();
		const std::vector<MeshSubmesh>& submeshes = activeMesh->GetSubmeshes();

		const std::vector<std::vector<glm::mat4>>& skinPalettes = m_CachedSkinPalettes;

		const std::vector<std::string>& materialSlots = activeMesh->GetMaterialSlots();
		const auto submitSubmesh = [&](int32_t meshIndex, uint32_t submeshIndex, const glm::mat4& transform)
		{
			const int32_t slot = (submeshIndex < submeshes.size()) ? submeshes[submeshIndex].MaterialSlot : -1;
			const Ref<Material> material =
				(slot >= 0 && static_cast<size_t>(slot) < m_SlotMaterials.size())
					? m_SlotMaterials[static_cast<size_t>(slot)] : nullptr;
			const bool isSkinnedLayout = activeMesh && (activeMesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned);
			const float* previewMorphPtr = !m_PreviewMorphWeights.empty() ? m_PreviewMorphWeights.data() : nullptr;
			const uint32_t previewMorphCount = static_cast<uint32_t>(m_PreviewMorphWeights.size());
			if (isSkinnedLayout)
			{
				static const std::vector<glm::mat4> s_PreviewIdentityPalette(Renderer3D::MaxBonePalette, glm::mat4(1.0f));
				const bool hasPalette = meshIndex >= 0 && static_cast<size_t>(meshIndex) < skinPalettes.size()
					&& !skinPalettes[static_cast<size_t>(meshIndex)].empty();
				const std::vector<glm::mat4>& palette = hasPalette
					? skinPalettes[static_cast<size_t>(meshIndex)] : s_PreviewIdentityPalette;

				Renderer3D::SetNextDrawOptions(m_PreviewSkinningMode, previewMorphPtr, previewMorphCount);
				const uint32_t result = Renderer3D::SubmitSkinnedAtSlot(slotBase + drawIndex, activeMesh,
					submeshIndex, material, transform, palette.data(),
					static_cast<uint32_t>(palette.size()), -1);
				if (result == UINT32_MAX && !m_SkinnedSubmitWarned)
				{
					m_SkinnedSubmitWarned = true;
					WLD_CORE_WARN("[model] preview skinned submit failed for '{0}' submesh {1} "
						"(layout={2} joints={3}); submesh",
						m_LogicalPath, submeshIndex, activeMesh->GetVertexLayoutId(), palette.size());
				}
				++drawIndex;
				return;
			}
			if (previewMorphPtr)
				Renderer3D::SetNextDrawOptions(0, previewMorphPtr, previewMorphCount);
			Renderer3D::SubmitSubmeshAtSlot(slotBase + drawIndex, activeMesh, submeshIndex, material, transform, -1);
			++drawIndex;
		};

		if (nodes.empty())
		{
			if (!activeMesh->HasSubmeshes())
			{
				const bool skinned = skinnedLayout && !skinPalettes.empty() && !skinPalettes[0].empty();
				if (skinned)
				{
					const float* wholeMorphPtr = !m_PreviewMorphWeights.empty() ? m_PreviewMorphWeights.data() : nullptr;
					const uint32_t wholeMorphCount = static_cast<uint32_t>(m_PreviewMorphWeights.size());
					Renderer3D::SetNextDrawOptions(m_PreviewSkinningMode, wholeMorphPtr, wholeMorphCount);
					const std::vector<glm::mat4>& palette = skinPalettes[0];
					const uint32_t result = Renderer3D::SubmitSkinnedAtSlot(slotBase, activeMesh, UINT32_MAX,
						nullptr, glm::mat4(1.0f), palette.data(), static_cast<uint32_t>(palette.size()), -1);
					if (result == UINT32_MAX && !m_SkinnedSubmitWarned)
					{
						m_SkinnedSubmitWarned = true;
						WLD_CORE_WARN("[model] preview whole-mesh skinned submit failed for '{0}'", m_LogicalPath);
					}
				}
				else if (!skinnedLayout)
				{
					Renderer3D::SubmitAtSlot(slotBase, activeMesh, nullptr, glm::mat4(1.0f), -1);
				}
				else if (!m_SkinnedSubmitWarned)
				{
					m_SkinnedSubmitWarned = true;
					WLD_CORE_WARN("[model] preview skips skinned whole-mesh '{0}': Palette unavailable (layout={1})",
						m_LogicalPath, activeMesh->GetVertexLayoutId());
				}
			}
			else
			{
				const int32_t meshIndex = meshes.empty() ? -1 : 0;
				for (uint32_t submeshIndex = 0; submeshIndex < submeshes.size(); ++submeshIndex)
					submitSubmesh(meshIndex, submeshIndex, glm::mat4(1.0f));
			}
		}
		else
		{
			std::vector<glm::mat4> world(nodes.size(), glm::mat4(1.0f));
			for (size_t index = 0; index < nodes.size(); ++index)
			{
				const MeshNode& node = nodes[index];
				const glm::mat4 local = glm::translate(glm::mat4(1.0f), node.Translation)
					* glm::mat4_cast(node.Rotation)
					* glm::scale(glm::mat4(1.0f), node.Scale);
				world[index] = (node.Parent >= 0 && static_cast<size_t>(node.Parent) < index)
					? world[static_cast<size_t>(node.Parent)] * local : local;
				const int32_t meshIndex = node.MeshIndex;
				if (meshIndex < 0 || static_cast<size_t>(meshIndex) >= meshes.size())
					continue;
				const MeshRange& range = meshes[static_cast<size_t>(meshIndex)];
				for (uint32_t sub = 0; sub < range.SubmeshCount; ++sub)
				{
					const uint32_t submeshIndex = range.FirstSubmesh + sub;
					if (submeshIndex >= submeshes.size())
						break;
					const glm::mat4& nodeTransform = (hasPreviewPoseOffsets && m_PoseCacheValid
						&& nodes.size() == m_Data.Nodes.size() && index < m_CachedNodeWorld.size())
						? m_CachedNodeWorld[index] : world[index];
					submitSubmesh(meshIndex, submeshIndex, nodeTransform);
				}
			}
		}
		}
		Renderer3D::EndScene();

		if (m_PreviewLinePipeline)
		{
			const bool gridOnlyMode = m_ShowGrid && !m_ShowBounds && !m_ShowWireframe
				&& (!m_ShowCollisionWireframe || (m_CachedCollisionEdges.empty() && m_CachedCollisionPoints.empty()));
			const glm::vec3 axisXCol3 { theme.AxisX.R, theme.AxisX.G, theme.AxisX.B };
			const glm::vec3 axisZCol3 { theme.AxisZ.R, theme.AxisZ.G, theme.AxisZ.B };
			const bool gridCacheMatches = m_GridCacheValid
				&& m_CachedGridFocus == m_Focus
				&& m_CachedGridDist == m_CameraDistance
				&& m_CachedGridAxisX == axisXCol3
				&& m_CachedGridAxisZ == axisZCol3;
			if (gridOnlyMode && gridCacheMatches && m_PreviewLineBuffers[frameSlot]
				&& m_PreviewGridUploadedGen[frameSlot] == m_GridCacheGen
				&& m_PreviewGridUploadedVerts[frameSlot] > 0)
			{
				command->BindPipeline(m_PreviewLinePipeline);
				command->BindDescriptorSet(m_PreviewCameraSet, 0);
				command->BindVertexBuffer(0, m_PreviewLineBuffers[frameSlot], 0);
				command->Draw(m_PreviewGridUploadedVerts[frameSlot], 1, 0, 0);
			}
			else
			{
				std::vector<PreviewLineVertex> lineVertices;
				AppendGroundGridLines(lineVertices, theme);
				AppendBoundsWireframeLines(lineVertices, eye, theme);
				AppendCollisionWireframeLines(lineVertices);
				if (!lineVertices.empty())
				{
					const uint32_t neededVerts = static_cast<uint32_t>(lineVertices.size());
					if (!m_PreviewLineBuffers[frameSlot] || neededVerts > m_PreviewLineCapacities[frameSlot])
					{
						if (m_PreviewLineBuffers[frameSlot])
						{
							auto oldBuf = m_PreviewLineBuffers[frameSlot];
							Renderer::QueueRelease([oldBuf]() {});
						}
						const uint32_t newCapacity = std::max<uint32_t>(4096u, neededVerts * 2u);
						Rhi::BufferDesc vbDesc;
						vbDesc.Size = static_cast<uint64_t>(newCapacity) * sizeof(PreviewLineVertex);
						vbDesc.Usage = Rhi::BufferUsageVertex;
						vbDesc.Memory = Rhi::MemoryHint::HostVisible;
						vbDesc.DebugName = "Model.PreviewLineVB";
						m_PreviewLineBuffers[frameSlot] = Renderer::GetDevice()->CreateBuffer(vbDesc);
						m_PreviewLineCapacities[frameSlot] = m_PreviewLineBuffers[frameSlot] ? newCapacity : 0u;
						m_PreviewGridUploadedGen[frameSlot] = 0;
					}
					if (m_PreviewLineBuffers[frameSlot])
					{
						m_PreviewLineBuffers[frameSlot]->SetData(
							lineVertices.data(),
							static_cast<uint64_t>(neededVerts) * sizeof(PreviewLineVertex),
							0);
						if (gridOnlyMode)
						{
							m_PreviewGridUploadedGen[frameSlot] = m_GridCacheGen;
							m_PreviewGridUploadedVerts[frameSlot] = neededVerts;
						}
						else
						{
							m_PreviewGridUploadedGen[frameSlot] = 0;
						}
						command->BindPipeline(m_PreviewLinePipeline);
						command->BindDescriptorSet(m_PreviewCameraSet, 0);
						command->BindVertexBuffer(0, m_PreviewLineBuffers[frameSlot], 0);
						command->Draw(neededVerts, 1, 0, 0);
					}
				}
			}
		}

		command->EndRenderPass();
		command->End();
		Renderer::SubmitScene(command, m_PreviewColor);
		if (const char* trace = std::getenv("WLD_TRACE_MODEL_PREVIEW"))
		{
			static int traced = 0;
			if (traced++ < 5)
			{
				const Renderer3D::Statistics stats = Renderer3D::GetStats();
				WLD_CORE_INFO("[model] preview trace '{0}': slotBase={1} draws={2} submeshes={3}",
					m_LogicalPath, slotBase, stats.DrawCalls, m_Mesh->GetSubmeshes().size());
			}
		}
		if (!m_PendingPreviewCapture.empty())
		{
			if (Renderer::CaptureTexture(m_PendingPreviewCapture, m_PreviewColor,
				m_PreviewWidth, m_PreviewHeight))
				WLD_CORE_INFO("[ai] model preview capture written: {0}", m_PendingPreviewCapture);
			m_PendingPreviewCapture.clear();
		}
		CapturePreviewTextureSequence();

		Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
		if (m_PreviewTextureId == 0)
		{
			m_PreviewTextureId = registry.Register(m_PreviewColor);
			m_PreviewTextureHandle = m_PreviewColor.get();
			m_UiTextureGeneration = registry.Generation();
		}
		else if (m_PreviewTextureHandle != m_PreviewColor.get() || registry.Generation() != m_UiTextureGeneration)
		{
			registry.Update(m_PreviewTextureId, m_PreviewColor);
			m_PreviewTextureHandle = m_PreviewColor.get();
			m_UiTextureGeneration = registry.Generation();
		}
		if (m_ViewId.empty() && m_PreviewTextureId != 0 && !m_LogicalPath.empty()
			&& (m_RegisteredThumbnailTexId != m_PreviewTextureId
				|| m_RegisteredThumbnailW != m_PreviewWidth
				|| m_RegisteredThumbnailH != m_PreviewHeight
				|| m_RegisteredThumbnailPath != m_LogicalPath))
		{
			ThumbnailInfo info;
			info.Path = m_LogicalPath;
			info.Category = AssetCategory::Mesh;
			info.TextureId = m_PreviewTextureId;
			info.Width = m_PreviewWidth;
			info.Height = m_PreviewHeight;
			info.IsReady = true;
			info.IsOffscreenRender = true;
			AssetThumbnailCache::Get().RegisterThumbnail(m_LogicalPath, info);
			m_RegisteredThumbnailTexId = m_PreviewTextureId;
			m_RegisteredThumbnailW = m_PreviewWidth;
			m_RegisteredThumbnailH = m_PreviewHeight;
			m_RegisteredThumbnailPath = m_LogicalPath;
		}
		return m_PreviewTextureId;
	}

	void ModelPreviewPanel::CapturePreviewTextureSequence()
	{
		const char* dir = std::getenv("WLD_PREVIEW_TEX_CAPTURE");
		if (!dir || !*dir)
			return;
		static const int every = std::getenv("WLD_SCREEN_CAPTURE_EVERY") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_EVERY")) : 1;
		static const int start = std::getenv("WLD_SCREEN_CAPTURE_START") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_START")) : 0;
		static const int count = std::getenv("WLD_SCREEN_CAPTURE_COUNT") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_COUNT")) : 60;
		const int step = every > 0 ? every : 1;
		++m_PreviewCaptureFrame;
		if (m_PreviewCaptureFrame < start || m_PreviewCaptureWritten >= count
			|| (m_PreviewCaptureFrame - start) % step != 0)
			return;
		const std::string path = std::string(dir) + "/preview-model_" + ModelStem(m_LogicalPath) + "-"
			+ std::to_string(m_PreviewCaptureWritten) + ".ppm";
		Renderer::CaptureTexture(path, m_PreviewColor, m_PreviewWidth, m_PreviewHeight);
		++m_PreviewCaptureWritten;
	}

	void ModelPreviewPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		WLD_TRACE_FUNCTION();
		PollAsyncModelLoad();
		PollAsyncLODTasks(host);
		PollAsyncSyncCheck();
		if (m_ViewNodeLayout != m_NodeLayout)
		{
			m_ViewNodeLayout = m_NodeLayout;
			m_SelectedNode = -1;
			m_SkeletonCollapsedNodes.clear();
			m_PreviewNodeEulerOffsets.clear();
			m_HasPreviewPoseOffsetsCache = false;
		}
		if (m_ViewRevision != m_EditRevision)
		{
			m_ViewRevision = m_EditRevision;
			if (m_SelectedNode >= static_cast<int>(m_Data.Nodes.size())) m_SelectedNode = -1;
			if (m_SelectedNode >= 0)
			{
				const auto& selected = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)];
				m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(selected.Rotation));
				m_SelectedNodeTranslation = selected.Translation;
				m_SelectedNodeScale = selected.Scale;
				m_SelectedNodeParent = selected.Parent;
			}
		}

		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		const double now = std::chrono::duration<double>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (m_SettingsLoaded || m_SourceExists)
		{
			if (now >= m_NextSyncCheck)
			{
				if (m_Orbiting)
				{
					m_NextSyncCheck = now + 0.5;
				}
				else
				{
					m_NextSyncCheck = now + 1.0;
					RefreshSyncState();
				}
			}
		}

		const bool showAnimControls = m_DataValid && (HasSkinnedMesh() || !m_Data.Animations.empty());
		float animDelta = 0.0f;
		if (m_AnimClockValid)
			animDelta = std::clamp(static_cast<float>(now - m_LastAnimClock), 0.0f, 0.25f);
		m_LastAnimClock = now;
		m_AnimClockValid = true;
		const float animDuration = AnimationClipDuration();
		if (showAnimControls && animDuration > 0.0f)
		{
			m_AnimTime = std::clamp(AnimationSystem::AdvanceTime(m_AnimTime, animDelta, m_AnimSpeed,
				m_AnimPlaying, m_AnimLoop, animDuration), 0.0f, animDuration);
		}
		else if (showAnimControls)
		{
			m_AnimTime = 0.0f;
		}

		const float pad = 8.0f;
		const float x = rect.X + pad;
		const float width = rect.W - pad * 2.0f;
		if (width < 140.0f || rect.H < 80.0f)
			return;

		const float topBarH = DrawTopToolbar(ctx, rect, host, theme);
		float bodyTop = rect.Y + topBarH + 4;
		const float bodyBottom = rect.Y + rect.H - pad;
		float bodyH = bodyBottom - bodyTop;
		if (bodyH < 60) return;
		constexpr float minPreviewW = 200, minInfoW = 340, splitterW = 8;
		const bool twoColumn = width >= minPreviewW + minInfoW + splitterW;
		const float maxInfoW = std::max(minInfoW, width - minPreviewW - splitterW);
		if (twoColumn) m_RightPanelWidth = std::clamp(m_RightPanelWidth, minInfoW, maxInfoW);
		float previewW = twoColumn ? width - m_RightPanelWidth - splitterW : width;
		auto transportHeight = [&]() {
			return showAnimControls ? DrawTransportBar(ctx, x, 0, previewW, theme, true) : 0.0f;
		};
		float animBarH = transportHeight();
		float infoX = x, infoTop = bodyTop, infoW = width, infoH = bodyH;
		float previewH = 0;
		if (bodyH < animBarH + (twoColumn ? 160 : 340))
		{
			// A tall toolbar must never push the details scroller below the window.
			previewW = width;
			animBarH = transportHeight();
			const bool separatePlayback = showAnimControls && bodyH < animBarH + 160;
			std::vector<std::string> tabs { Wui::Tr("panel.model.compact.preview", "Preview"),
				Wui::Tr("panel.model.compact.details", "Details") };
			if (separatePlayback) tabs.push_back(Wui::Tr("panel.model.compact.playback", "Playback"));
			auto& page = ctx.Persist<int>(Wui::HashId((m_PanelId + "/compact").c_str()), 0);
			if (page < 0 || page >= static_cast<int>(tabs.size())) page = 0;
			Wui::Segmented(ctx, Wui::HashId("model.compact.tabs"), { x, bodyTop, width, 24 }, tabs, page, theme);
			bodyTop += 28;
			bodyH -= 28;
			if (page == 1)
			{
				DrawModuleTabs(ctx, { x, bodyTop, width, bodyH }, host, theme);
				return;
			}
			if (page == 2)
			{
				auto& offset = ctx.Persist<float>(Wui::HashId((m_PanelId + "/playback").c_str()), 0);
				Wui::BeginScrollArea(ctx, { x, bodyTop, width, bodyH }, animBarH, offset, theme,
					Wui::HashId("model.compact.playback.scroll"));
				DrawTransportBar(ctx, x, bodyTop - offset, width, theme);
				Wui::EndScrollArea(ctx);
				return;
			}
			if (separatePlayback) animBarH = 0;
			previewH = bodyH - animBarH;
			infoH = 0;
		}
		else if (twoColumn)
		{
			previewH = bodyH - animBarH;
			const Wui::WuiRect splitterRect { x + previewW, bodyTop, splitterW, bodyH };
			infoX = splitterRect.X + splitterW;
			infoW = m_RightPanelWidth;
			Wui::Splitter(ctx, Wui::HashId("model.split.right"), splitterRect, true,
				m_RightPanelWidth, minInfoW, maxInfoW, theme, true);
		}
		else
		{
			previewH = std::clamp((bodyH - animBarH) * 0.44f, 160.0f, 340.0f);
			infoTop = bodyTop + previewH + animBarH + 8;
			infoH = bodyBottom - infoTop;
		}

		const Wui::WuiRect previewRect { x, bodyTop, previewW, previewH };
		UpdatePreviewTargetSize(previewRect);
		const uint64_t textureId = RenderPreview(theme);
		if (textureId != 0)
		{
			Wui::Image(ctx, previewRect, textureId, ViewChrome::kPreviewImageUv, theme);

			const bool hovered = ctx.IsHovered(previewRect);
			if (hovered && ctx.Input().Wheel != 0.0f)
			{
				const float step = std::max(0.05f, m_CameraDistance * 0.1f);
				m_CameraDistance = std::clamp(m_CameraDistance - ctx.Input().Wheel * step,
					m_MinDistance, m_MaxDistance);
			}
			const auto orbit = PanelTargets::Drag(ctx, "model.preview.orbit", previewRect, m_LogicalPath, PanelTargets::Id(m_LogicalPath));
			if (orbit.Pressed)
			{
				m_Orbiting = !orbit.DoubleClicked;
				m_LastMouse = orbit.PressPosition;
			}
			if (m_Orbiting && PanelTargets::Tracking(orbit))
			{
				const glm::vec2 position = PanelTargets::Position(orbit, ctx);
				ViewChrome::ApplyOrbitDrag(m_OrbitYaw, m_OrbitPitch, position - m_LastMouse);
				m_LastMouse = position;
			}
			if (!orbit.Held) m_Orbiting = false;
			const bool shortcuts = !ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().BlocksShortcuts();
			if ((orbit.Activated && orbit.DoubleClicked) || (hovered && shortcuts && ctx.WasKeyPressed(KeyCodes::F)))
				FramePreview();

			if (shortcuts && ctx.WasKeyPressed(KeyCodes::K))
			{
				if (ctx.Input().Shift)
					RecordKeyframeForAllNodes(m_AnimTime);
				else if (m_SelectedNode >= 0)
					RecordKeyframeForNode(static_cast<uint32_t>(m_SelectedNode), m_AnimTime);
			}

			if (hovered)
				ctx.SetCursor(m_Orbiting ? Wui::WuiCursor::Hand : Wui::WuiCursor::Arrow);

			DrawViewportOverlay(ctx, previewRect, theme);
		}
		else
		{
			Wui::PanelBackground(ctx, previewRect, theme.ContentBg, theme.Radius);
			Wui::Label(ctx, { previewRect.X + 12.0f, previewRect.Y + 14.0f },
				m_AsyncLoadRunning
					? Wui::Tr("panel.model.loading_preview", "Loading 3D model…")
					: Wui::Tr("panel.model.preview_unavailable", "Preview unavailable (model not loaded or RHI device not ready)"),
				theme.TextMuted, theme.FontSizeSmall);
		}

		if (animBarH > 0)
		{
			const float animY = bodyTop + previewH + 4;
			DrawTransportBar(ctx, x, animY, previewW, theme);
		}

		if (infoH >= 40.0f && infoW >= 120.0f)
		{
			const Wui::WuiRect infoRect { infoX, infoTop, infoW, infoH };
			DrawModuleTabs(ctx, infoRect, host, theme);
		}
	}

	float ModelPreviewPanel::DrawTopToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& bar, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		const auto ext = LowerExtension(std::filesystem::u8path(m_LogicalPath));
		const bool isModelAsset = ext == ".wmodel";
		const bool showMesh = ext == ".wclip" || ext == ".wskeleton" || ext == ".wpsd";
		const auto badgeText = ext == ".wskeleton" ? Wui::Tr("panel.model.type.skeleton", "Skeleton")
			: ext == ".wclip" ? Wui::Tr("panel.model.type.clip", "Animation clip")
			: ext == ".wpsd" ? std::string("PSD") : Wui::Tr("panel.model.type.model", "Model");
		std::string syncBadgeText;
		Wui::WuiColor syncBadgeFill;
		Wui::WuiColor syncBadgeTextCol;
		if (m_NeedsReimport)
		{
			syncBadgeText = Wui::Tr("panel.model.badge.reimport", "REIMPORT NEEDED");
			syncBadgeFill = Alpha(theme.Warning, 0.22f);
			syncBadgeTextCol = theme.Warning;
		}
		else if (!m_SourceExists)
		{
			syncBadgeText = Wui::Tr("panel.model.badge.no_source", "NO SOURCE");
			syncBadgeFill = Alpha(theme.TextDisabled, 0.18f);
			syncBadgeTextCol = theme.TextDisabled;
		}
		else
		{
			syncBadgeText = Wui::Tr("panel.model.badge.in_sync", "IN SYNC");
			syncBadgeFill = Alpha(theme.Success, 0.20f);
			syncBadgeTextCol = theme.Success;
		}
		const bool dirty = isModelAsset && (m_NeedsReimport || m_SettingsDirty);
		const bool unsaved = isModelAsset && (m_ModelChanges || m_SettingsDirty);
		const auto savePlaceLabel = Wui::Tr("panel.model.save_place", "Save and place");
		const auto instanceLabel = unsaved ? Wui::Tr("panel.model.place_saved", "Place saved version")
			: bar.W < 840 ? Wui::Tr("panel.model.instance.compact", "Place")
			: Wui::Tr("panel.model.instance", "Place in Scene");
		const auto reimportLabel = dirty ? Wui::Tr("panel.model.reimport_dirty", "Reimport *")
			: Wui::Tr("panel.model.reimport", "Reimport");
		const auto exportLabel = Wui::Tr("panel.model.export", "Export…");
		const auto frameLabel = Wui::Tr("panel.model.frame", "Frame");
		const auto resetLabel = Wui::Tr("panel.model.reset_view", "Reset");
		const auto previewMeshLbl = Wui::Tr("panel.model.preview_mesh", "Preview Mesh:");
		Editor::AdaptiveToolbar tools(ctx, bar);
		const auto badge = tools.Take(ctx.MeasureTextWidth(badgeText, theme.FontSizeCaption) + 16);
		const auto syncBadge = tools.Take(ctx.MeasureTextWidth(syncBadgeText, theme.FontSizeCaption) + 16);
		const float meshLabelW = ctx.MeasureTextWidth(previewMeshLbl, theme.FontSizeCaption) + 8;
		const auto mesh = showMesh ? tools.Take(meshLabelW + 172) : Wui::WuiRect {};
		const auto path = tools.Take(std::clamp(ctx.MeasureTextWidth(m_LogicalPath, theme.FontSizeBody),
			112.0f, std::max(112.0f, bar.W * 0.32f)));
		const auto savePlace = unsaved ? tools.Button(savePlaceLabel) : Wui::WuiRect {};
		const auto instance = tools.Button(instanceLabel);
		const auto reimport = tools.Button(reimportLabel);
		const auto exportRect = tools.Button(exportLabel);
		const auto frame = tools.Button(frameLabel);
		const auto reset = tools.Button(resetLabel);
		Wui::BarSurface(ctx, tools.Bounds(), theme.PanelHeader, theme.Border);
		Wui::Badge(ctx, badge, badgeText, Alpha(theme.Accent, 0.22f), theme.Accent, theme, theme.FontSizeCaption, true, 4);
		Wui::Badge(ctx, syncBadge, syncBadgeText, syncBadgeFill, syncBadgeTextCol, theme, theme.FontSizeCaption, true, 4);
		if (showMesh)
		{
			const float labelW = std::min(meshLabelW, mesh.W * 0.45f);
			Wui::LiteralLabel(ctx, { mesh.X, mesh.Y, labelW, mesh.H }, previewMeshLbl, theme.TextMuted, theme.FontSizeCaption);
			Editor::AssetFieldOptions options;
			options.Extensions = ".wmodel";
			options.Owner = "model.preview.mesh/" + m_LogicalPath;
			if (Editor::AssetReferenceField(ctx, Wui::HashId(options.Owner.c_str()), { mesh.X + labelW, mesh.Y, mesh.W - labelW, mesh.H },
				previewMeshLbl, m_PreviewMeshPath, options, host))
				ChangePreviewMesh();
		}
		const std::string marker = (m_ModelChanges || m_ClipMetaDirty || m_SettingsDirty) ? "* " : "";
		std::string fullPathTip = m_LogicalPath;
		std::string warning;
		if (!m_UnmappedBones.empty())
		{
			warning = Wui::Tr("panel.model.preview.unmapped", "Unmatched bones") + " ("
				+ std::to_string(m_UnmappedBones.size()) + ")";
			fullPathTip += "\n" + warning;
			for (const auto& name : m_UnmappedBones) fullPathTip += "\n" + name;
		}
		Wui::LiteralLabel(ctx, path, marker + (warning.empty() ? m_LogicalPath : warning),
			warning.empty() ? theme.Text : theme.Warning, theme.FontSizeBody);
		if (!m_SourceLogical.empty())
			fullPathTip += "\n" + Wui::Tr("panel.model.source_line", "Source: ") + m_SourceLogical;
		Wui::Tooltip(ctx, path, fullPathTip);
		{
			Wui::WuiAccessNode document;
			document.Id = Wui::HashId("model.document");
			document.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			document.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			document.Kind = "status";
			document.Label = m_LogicalPath;
			document.Value = std::string(m_DataValid ? "loaded" : "unavailable")
				+ (marker.empty() ? ";clean" : ";dirty") + ";preview=" + m_PreviewMeshPath
				+ ";unmatched=" + std::to_string(m_UnmappedBones.size())
				+ ";hulls=" + std::to_string(m_CollisionHulls.size())
				+ ";markers=" + std::to_string(m_EditingSyncMarkers.size());
			document.Rect = path;
			document.Tooltip = fullPathTip;
			if (m_CollisionStatusIsError && !m_CollisionStatusMessage.empty())
				document.Tooltip += "\n" + m_CollisionStatusMessage;
			document.Interactive = false;
			Wui::WuiAccessibility::Get().Register(document);
		}
		if (unsaved && Wui::ActionButton(ctx, Wui::HashId("model.save_place"), savePlace, savePlaceLabel,
			theme, !host.IsReadOnlyMode(), savePlaceLabel, true))
		{
			std::string error;
			if (m_SettingsDirty ? Reimport(&error) : SaveModelEdits(m_ModelChanges, error))
			{
				Mesh::ClearWModelCache();
				host.RefreshAssetCatalog(m_LogicalPath);
				m_StatusIsError = !host.InstantiateModelFile(m_LogicalPath, &error);
			}
			else m_StatusIsError = true;
			m_Status = error;
		}
		if (Wui::ActionButton(ctx, Wui::HashId("model.instance"), instance, instanceLabel,
			theme, isModelAsset && !host.IsReadOnlyMode(),
			isModelAsset
				? Wui::Tr("panel.model.instance_tooltip", "Instantiate this model into the active scene at origin (or selection).")
				: Wui::Tr("panel.model.instance_tooltip.disabled", "Place in Scene is only available when viewing a .wmodel asset."),
			false))
		{
			std::string message;
			Asset::WModelData saved;
			m_StatusIsError = !Asset::WModelIO::ReadFile(ModelAssetTarget(m_LogicalPath).string(), saved, &message)
				|| !host.InstantiateModelFile(m_LogicalPath, &message);
			m_Status = message;
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("model.reimport"), reimport, reimportLabel, theme,
			isModelAsset, false,
			isModelAsset
				? Wui::Tr("panel.model.reimport_tooltip",
					"Apply the current import settings and rebuild this asset from its source (.wmodel is rewritten).")
				: Wui::Tr("panel.model.reimport_tooltip.disabled",
					"Reimport is only available when viewing a .wmodel asset.")))
		{
			std::string message;
			Reimport(&message);
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("model.export"), exportRect, exportLabel, theme, isModelAsset, false,
			isModelAsset
				? Wui::Tr("panel.model.export_tooltip", "Export this .wmodel asset to .glb / .gltf / .obj.")
				: Wui::Tr("panel.model.export_tooltip.disabled", "Export is only available when viewing a .wmodel asset.")))
		{
			ExportModelDialog(host);
		}

		// Frame (F)
		if (Wui::Button(ctx, Wui::HashId("model.frame"), frame, frameLabel, theme))
		{
			FramePreview();
		}
		Wui::Tooltip(ctx, frame, Wui::Tr("panel.model.frame_tooltip",
			"Frame the model in the preview (also: double-click the preview, or press F while hovering it)."));

		// Reset View
		if (Wui::Button(ctx, Wui::HashId("model.reset_view"), reset, resetLabel, theme))
		{
			m_OrbitYaw = 0.6f;
			m_OrbitPitch = 0.25f;
			FramePreview();
		}
		Wui::Tooltip(ctx, reset, Wui::Tr("panel.model.reset_view_tooltip",
			"Reset view orbit angles and distance to default."));

		std::string statusText;
		if (m_NeedsReimport)
			statusText = Wui::Tr("panel.model.sync.needs_reimport", "Reimport needed: ")
				+ (m_SyncDetail.empty() ? Wui::Tr("panel.model.sync.asset_stale", "asset is stale") : m_SyncDetail);
		else if (!m_SourceExists)
			statusText = Wui::Tr("panel.model.sync.in_sync_no_source", "In sync (no source file)");
		else
			statusText = Wui::Tr("panel.model.sync.in_sync", "In sync");
		Wui::WuiAccessNode statusNode;
		statusNode.Id = Wui::HashId("model.status");
		statusNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		statusNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		statusNode.Kind = "status";
		statusNode.Label = Wui::Tr("panel.model.sync.label", "Model status");
		statusNode.Value = statusText;
		statusNode.Rect = syncBadge;
		statusNode.Interactive = false;
		Wui::WuiAccessibility::Get().Register(statusNode);
		return tools.Bounds().H;
	}
	void ModelPreviewPanel::AppendGroundGridLines(std::vector<PreviewLineVertex>& outVertices,
		const Wui::WuiTheme& theme) const
	{
		if (!m_ShowGrid)
			return;
		const glm::vec3 axisXCol3 { theme.AxisX.R, theme.AxisX.G, theme.AxisX.B };
		const glm::vec3 axisZCol3 { theme.AxisZ.R, theme.AxisZ.G, theme.AxisZ.B };
		if (m_GridCacheValid
			&& m_CachedGridFocus == m_Focus
			&& m_CachedGridDist == m_CameraDistance
			&& m_CachedGridAxisX == axisXCol3
			&& m_CachedGridAxisZ == axisZCol3)
		{
			outVertices.insert(outVertices.end(), m_CachedGridLines.begin(), m_CachedGridLines.end());
			return;
		}
		m_CachedGridLines.clear();
		const float targetStep = std::max(0.05f, m_CameraDistance * 0.13f);
		const float exponent = std::floor(std::log10(targetStep));
		const float baseStep = std::pow(10.0f, exponent);
		const float fracStep = targetStep / baseStep;
		const float minorStep = (fracStep >= 5.0f) ? (baseStep * 5.0f)
			: ((fracStep >= 2.0f) ? (baseStep * 2.0f) : baseStep);
		constexpr int kHalfCells = 20;
		constexpr int kMajorEvery = 5;
		const float majorStep = minorStep * static_cast<float>(kMajorEvery);
		const float radius = minorStep * static_cast<float>(kHalfCells);

		const float centerX = std::round(m_Focus.x / majorStep) * majorStep;
		const float centerZ = std::round(m_Focus.z / majorStep) * majorStep;
		const int64_t baseIx = std::llround(centerX / minorStep);
		const int64_t baseIz = std::llround(centerZ / minorStep);
		const float gridY = -std::max(0.002f, m_CameraDistance * 0.0005f);

		const glm::vec4 minorCol { 0.42f, 0.49f, 0.58f, 0.44f };
		const glm::vec4 majorCol { 0.54f, 0.62f, 0.72f, 0.70f };
		const glm::vec4 axisXCol { theme.AxisX.R, theme.AxisX.G, theme.AxisX.B, 0.92f };
		const glm::vec4 axisZCol { theme.AxisZ.R, theme.AxisZ.G, theme.AxisZ.B, 0.92f };

		constexpr int kSegments = 16;
		const float invRadiusSq = 1.0f / std::max(1e-6f, radius * radius);
		auto radialFade = [&](float wx, float wz) -> float
		{
			const float dx = wx - centerX;
			const float dz = wz - centerZ;
			const float edge = std::clamp(1.0f - (dx * dx + dz * dz) * invRadiusSq, 0.0f, 1.0f);
			return edge * edge;
		};
		auto pushFadedLine = [&](const glm::vec3& startPos, const glm::vec3& endPos, const glm::vec4& baseCol)
		{
			for (int seg = 0; seg < kSegments; ++seg)
			{
				const float t0 = static_cast<float>(seg) / static_cast<float>(kSegments);
				const float t1 = static_cast<float>(seg + 1) / static_cast<float>(kSegments);
				const glm::vec3 p0 = glm::mix(startPos, endPos, t0);
				const glm::vec3 p1 = glm::mix(startPos, endPos, t1);
				const float f0 = radialFade(p0.x, p0.z);
				const float f1 = radialFade(p1.x, p1.z);
				if (f0 <= 0.001f && f1 <= 0.001f)
					continue;
				glm::vec4 c0 = baseCol;
				glm::vec4 c1 = baseCol;
				c0.a *= f0;
				c1.a *= f1;
				m_CachedGridLines.push_back({ p0, c0 });
				m_CachedGridLines.push_back({ p1, c1 });
			}
		};

		for (int i = -kHalfCells; i <= kHalfCells; ++i)
		{
			const int64_t iz = baseIz + i;
			const float z = static_cast<float>(iz) * minorStep;
			const bool isAxisX = (iz == 0);
			const bool isMajor = ((iz % kMajorEvery) == 0);
			const glm::vec4 colX = isAxisX ? axisXCol : (isMajor ? majorCol : minorCol);
			pushFadedLine({ centerX - radius, gridY, z }, { centerX + radius, gridY, z }, colX);

			const int64_t ix = baseIx + i;
			const float x = static_cast<float>(ix) * minorStep;
			const bool isAxisZ = (ix == 0);
			const bool isMajorZ = ((ix % kMajorEvery) == 0);
			const glm::vec4 colZ = isAxisZ ? axisZCol : (isMajorZ ? majorCol : minorCol);
			pushFadedLine({ x, gridY, centerZ - radius }, { x, gridY, centerZ + radius }, colZ);
		}
		m_CachedGridFocus = m_Focus;
		m_CachedGridDist = m_CameraDistance;
		m_CachedGridAxisX = axisXCol3;
		m_CachedGridAxisZ = axisZCol3;
		m_GridCacheValid = true;
		++m_GridCacheGen;
		outVertices.insert(outVertices.end(), m_CachedGridLines.begin(), m_CachedGridLines.end());
	}

	void ModelPreviewPanel::AppendBoundsWireframeLines(std::vector<PreviewLineVertex>& outVertices,
		const glm::vec3& eye, const Wui::WuiTheme& theme) const
	{
		if (!m_ShowBounds && !m_ShowWireframe)
			return;
		if (!m_Mesh)
			return;
		const MeshBounds bounds = ComputeWorldBounds();
		const glm::vec3 pad = glm::max(glm::vec3(0.002f), (bounds.Max - bounds.Min) * 0.002f);
		const glm::vec3 bmin = bounds.Min - pad;
		const glm::vec3 bmax = bounds.Max + pad;

		const glm::vec3 corners[8] = {
			{ bmin.x, bmin.y, bmin.z },
			{ bmax.x, bmin.y, bmin.z },
			{ bmax.x, bmin.y, bmax.z },
			{ bmin.x, bmin.y, bmax.z },
			{ bmin.x, bmax.y, bmin.z },
			{ bmax.x, bmax.y, bmin.z },
			{ bmax.x, bmax.y, bmax.z },
			{ bmin.x, bmax.y, bmax.z }
		};

		struct BoxFace
		{
			glm::vec3 Normal;
			glm::vec3 Center;
			int Edges[4];
		};

		const int edges[12][2] = {
			{0, 1}, {1, 2}, {2, 3}, {3, 0},
			{4, 5}, {5, 6}, {6, 7}, {7, 4},
			{0, 4}, {1, 5}, {2, 6}, {3, 7}
		};

		const glm::vec3 bcenter = (bmin + bmax) * 0.5f;
		const BoxFace faces[6] = {
			{ { -1.0f,  0.0f,  0.0f }, { bmin.x, bcenter.y, bcenter.z }, { 3, 7, 8, 11 } },
			{ {  1.0f,  0.0f,  0.0f }, { bmax.x, bcenter.y, bcenter.z }, { 1, 5, 9, 10 } },
			{ {  0.0f, -1.0f,  0.0f }, { bcenter.x, bmin.y, bcenter.z }, { 0, 1, 2, 3 } },
			{ {  0.0f,  1.0f,  0.0f }, { bcenter.x, bmax.y, bcenter.z }, { 4, 5, 6, 7 } },
			{ {  0.0f,  0.0f, -1.0f }, { bcenter.x, bcenter.y, bmin.z }, { 0, 4, 8, 9 } },
			{ {  0.0f,  0.0f,  1.0f }, { bcenter.x, bcenter.y, bmax.z }, { 2, 6, 10, 11 } },
		};

		bool edgeIsFront[12] = { false };
		for (int f = 0; f < 6; ++f)
		{
			if (glm::dot(faces[f].Normal, eye - faces[f].Center) > 0.0f)
			{
				for (int e = 0; e < 4; ++e)
					edgeIsFront[faces[f].Edges[e]] = true;
			}
		}

		const glm::vec4 frontCol { theme.Accent.R, theme.Accent.G, theme.Accent.B, 0.85f };
		const glm::vec4 backCol { theme.Accent.R, theme.Accent.G, theme.Accent.B, 0.12f };

		for (int i = 0; i < 12; ++i)
		{
			const int e0 = edges[i][0];
			const int e1 = edges[i][1];
			if (edgeIsFront[i])
			{
				outVertices.push_back({ corners[e0], frontCol });
				outVertices.push_back({ corners[e1], frontCol });
			}
			else if (!m_OccludeBackBounds)
			{
				outVertices.push_back({ corners[e0], backCol });
				outVertices.push_back({ corners[e1], backCol });
			}
		}
	}
	void ModelPreviewPanel::RebuildCollisionEdgeCache()
	{
		m_CachedCollisionEdges.clear();
		m_CachedCollisionPoints.clear();

		const bool hasSkin = m_DataValid && !m_Data.Skins.empty() && !m_Data.Skins[0].JointNodes.empty();

		for (const auto& hull : m_CollisionHulls)
		{
			if (hull.Vertices.empty())
				continue;

			int32_t dominantJoint = -1;
			if (hasSkin)
			{
				const auto& skin = m_Data.Skins[0];
				float bestDistSq = 1e9f;
				for (size_t j = 0; j < skin.JointNodes.size(); ++j)
				{
					if (j < skin.BindTranslations.size())
					{
						const glm::vec3 jointBindPos = skin.BindTranslations[j];
						const glm::vec3 diff = hull.Center - jointBindPos;
						const float d2 = glm::dot(diff, diff);
						if (d2 < bestDistSq)
						{
							bestDistSq = d2;
							dominantJoint = static_cast<int32_t>(j);
						}
					}
				}
			}

			if (hull.Indices.size() >= 3)
			{
				std::vector<std::pair<uint32_t, uint32_t>> edges;
				edges.reserve(hull.Indices.size());
				for (size_t i = 0; i + 2 < hull.Indices.size(); i += 3)
				{
					uint32_t idx[3] = { hull.Indices[i], hull.Indices[i + 1], hull.Indices[i + 2] };
					for (int e = 0; e < 3; ++e)
					{
						uint32_t a = idx[e];
						uint32_t b = idx[(e + 1) % 3];
						if (a > b) std::swap(a, b);
						edges.push_back({ a, b });
					}
				}
				std::sort(edges.begin(), edges.end());
				edges.erase(std::unique(edges.begin(), edges.end()), edges.end());

				m_CachedCollisionEdges.reserve(m_CachedCollisionEdges.size() + edges.size());
				for (const auto& edge : edges)
				{
					if (edge.first < hull.Vertices.size() && edge.second < hull.Vertices.size())
					{
						m_CachedCollisionEdges.push_back(LineEdge{
							hull.Vertices[edge.first],
							hull.Vertices[edge.second],
							dominantJoint
						});
					}
				}
			}
			else
			{
				for (const auto& v : hull.Vertices)
				{
					m_CachedCollisionPoints.push_back({ v, dominantJoint });
				}
			}
		}
	}

	void ModelPreviewPanel::AppendCollisionWireframeLines(std::vector<PreviewLineVertex>& outVertices) const
	{
		if (!m_ShowCollisionWireframe)
			return;
		if (m_CachedCollisionEdges.empty() && m_CachedCollisionPoints.empty())
			return;

		const glm::vec4 wireCol { 0.20f, 0.95f, 0.35f, 0.90f };
		const glm::vec4 pointCol { 0.90f, 1.0f, 0.40f, 1.0f };

		const bool isSkinned = m_Mesh && (m_Mesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned);
		std::vector<glm::mat4> currentJointPalette;
		if (isSkinned && !m_PreviewRestPose && m_DataValid && !m_Data.Skins.empty())
		{
			const Asset::WModelAnimation* active = ActiveClip();
			static const Asset::WModelAnimation kEmptyClip;
			const Asset::WModelAnimation& clip = active ? *active : kEmptyClip;
			currentJointPalette = AnimationSystem::ComputePalette(m_Data, 0, clip, m_AnimTime);
		}

		for (const auto& edge : m_CachedCollisionEdges)
		{
			glm::vec3 ep0 = edge.p0;
			glm::vec3 ep1 = edge.p1;
			if (edge.JointIndex >= 0 && !currentJointPalette.empty()
				&& static_cast<size_t>(edge.JointIndex) < currentJointPalette.size())
			{
				const glm::mat4& jmat = currentJointPalette[static_cast<size_t>(edge.JointIndex)];
				ep0 = glm::vec3(jmat * glm::vec4(ep0, 1.0f));
				ep1 = glm::vec3(jmat * glm::vec4(ep1, 1.0f));
			}
			outVertices.push_back({ ep0, wireCol });
			outVertices.push_back({ ep1, wireCol });
		}

		constexpr float kCrossHalf = 0.015f;
		for (const auto& ptPair : m_CachedCollisionPoints)
		{
			glm::vec3 p = ptPair.first;
			if (ptPair.second >= 0 && !currentJointPalette.empty()
				&& static_cast<size_t>(ptPair.second) < currentJointPalette.size())
			{
				const glm::mat4& jmat = currentJointPalette[static_cast<size_t>(ptPair.second)];
				p = glm::vec3(jmat * glm::vec4(p, 1.0f));
			}
			outVertices.push_back({ p - glm::vec3(kCrossHalf, 0.0f, 0.0f), pointCol });
			outVertices.push_back({ p + glm::vec3(kCrossHalf, 0.0f, 0.0f), pointCol });
			outVertices.push_back({ p - glm::vec3(0.0f, kCrossHalf, 0.0f), pointCol });
			outVertices.push_back({ p + glm::vec3(0.0f, kCrossHalf, 0.0f), pointCol });
			outVertices.push_back({ p - glm::vec3(0.0f, 0.0f, kCrossHalf), pointCol });
			outVertices.push_back({ p + glm::vec3(0.0f, 0.0f, kCrossHalf), pointCol });
		}
	}


	void ModelPreviewPanel::DrawViewportOverlay(Wui::WuiContext& ctx, const Wui::WuiRect& previewRect,
		const Wui::WuiTheme& theme)
	{
		const glm::mat4 vp = m_LastCameraProj * m_LastCameraView;
		auto project = [&](const glm::vec3& p, glm::vec2& out) -> bool
		{
			const glm::vec4 c = vp * glm::vec4(p, 1.0f);
			if (c.w <= 0.02f)
				return false;
			const float nx = c.x / c.w;
			const float ny = c.y / c.w;
			out.x = previewRect.X + (nx * 0.5f + 0.5f) * previewRect.W;
			out.y = previewRect.Y + (0.5f - ny * 0.5f) * previewRect.H;
			return true;
		};

		struct ScreenJoint
		{
			glm::vec2 Pos { 0.0f };
			bool Valid = false;
		};
		std::vector<ScreenJoint> sc;
		const auto displayPopup = PanelTargets::Id("model.overlay.display_modes");
		const auto cameraPopup = PanelTargets::Id("model.overlay.camera");

		if (m_ShowBones && m_DataValid && !m_Data.Nodes.empty())
		{
			sc.resize(m_Data.Nodes.size());
			const size_t nodeCount = m_Data.Nodes.size();
			const std::vector<glm::mat4>* nodeWorldPtr =
				(m_PoseCacheValid && m_CachedNodeWorld.size() == nodeCount) ? &m_CachedNodeWorld : nullptr;
			std::vector<glm::mat4> fallbackNodeWorld;
			if (!nodeWorldPtr)
			{
				std::vector<glm::vec3> translations(nodeCount);
				std::vector<glm::quat> rotations(nodeCount);
				std::vector<glm::vec3> scales(nodeCount);
				for (size_t i = 0; i < nodeCount; ++i)
				{
					translations[i] = m_Data.Nodes[i].Translation;
					rotations[i] = m_Data.Nodes[i].Rotation;
					scales[i] = m_Data.Nodes[i].Scale;
				}
				const Asset::WModelAnimation* clip = ActiveClip();
				if (!m_PreviewRestPose && clip != nullptr && !clip->Channels.empty())
				{
					const float t = m_AnimTime;
					for (const auto& ch : clip->Channels)
					{
						if (ch.TargetNode >= nodeCount || ch.Keys.empty()) continue;
						if (t <= ch.Keys.front().Time)
						{
							if (ch.Path == Asset::WModelIO::WModelAnimationPath::Translation) translations[ch.TargetNode] = glm::vec3(ch.Keys.front().Value);
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation) rotations[ch.TargetNode] = glm::normalize(glm::quat(ch.Keys.front().Value.w, ch.Keys.front().Value.x, ch.Keys.front().Value.y, ch.Keys.front().Value.z));
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale) scales[ch.TargetNode] = glm::vec3(ch.Keys.front().Value);
						}
						else if (t >= ch.Keys.back().Time)
						{
							if (ch.Path == Asset::WModelIO::WModelAnimationPath::Translation) translations[ch.TargetNode] = glm::vec3(ch.Keys.back().Value);
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation) rotations[ch.TargetNode] = glm::normalize(glm::quat(ch.Keys.back().Value.w, ch.Keys.back().Value.x, ch.Keys.back().Value.y, ch.Keys.back().Value.z));
							else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale) scales[ch.TargetNode] = glm::vec3(ch.Keys.back().Value);
						}
						else
						{
							const auto it = std::upper_bound(ch.Keys.begin(), ch.Keys.end(), t,
								[](float timeVal, const Asset::WModelAnimationKey& k) { return timeVal < k.Time; });
							const size_t k1 = static_cast<size_t>(std::distance(ch.Keys.begin(), it));
							const size_t k0 = k1 > 0 ? k1 - 1 : 0;
							if (k0 + 1 < ch.Keys.size())
							{
								const float factor = (t - ch.Keys[k0].Time) / std::max(0.0001f, ch.Keys[k0 + 1].Time - ch.Keys[k0].Time);
								if (ch.Path == Asset::WModelIO::WModelAnimationPath::Translation)
									translations[ch.TargetNode] = glm::mix(glm::vec3(ch.Keys[k0].Value), glm::vec3(ch.Keys[k0 + 1].Value), factor);
								else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation)
								{
									const glm::quat q0(ch.Keys[k0].Value.w, ch.Keys[k0].Value.x, ch.Keys[k0].Value.y, ch.Keys[k0].Value.z);
									const glm::quat q1(ch.Keys[k0 + 1].Value.w, ch.Keys[k0 + 1].Value.x, ch.Keys[k0 + 1].Value.y, ch.Keys[k0 + 1].Value.z);
									rotations[ch.TargetNode] = glm::slerp(glm::normalize(q0), glm::normalize(q1), factor);
								}
								else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale)
									scales[ch.TargetNode] = glm::mix(glm::vec3(ch.Keys[k0].Value), glm::vec3(ch.Keys[k0 + 1].Value), factor);
							}
						}
					}
				}
				for (const auto& [nodeIdx, offsetDeg] : m_PreviewNodeEulerOffsets)
				{
					if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= nodeCount)
						continue;
					if (!std::isfinite(offsetDeg.x) || !std::isfinite(offsetDeg.y) || !std::isfinite(offsetDeg.z))
						continue;
					const glm::quat combined = rotations[static_cast<size_t>(nodeIdx)] * glm::quat(glm::radians(offsetDeg));
					const float len = glm::length(combined);
					if (std::isfinite(len) && len > 1e-6f)
						rotations[static_cast<size_t>(nodeIdx)] = combined / len;
				}
				fallbackNodeWorld.assign(nodeCount, glm::mat4(1.0f));
				std::vector<uint8_t> state(nodeCount, 0);
				std::function<glm::mat4(size_t)> resolve = [&](size_t idx) -> glm::mat4
				{
					if (state[idx] == 2) return fallbackNodeWorld[idx];
					if (state[idx] == 1) return glm::mat4(1.0f);
					state[idx] = 1;
					glm::mat4 parentWorld(1.0f);
					int32_t p = m_Data.Nodes[idx].Parent;
					if (p >= 0 && static_cast<size_t>(p) < nodeCount && static_cast<size_t>(p) != idx)
						parentWorld = resolve(static_cast<size_t>(p));
					fallbackNodeWorld[idx] = parentWorld * glm::translate(glm::mat4(1.0f), translations[idx])
						* glm::mat4_cast(rotations[idx])
						* glm::scale(glm::mat4(1.0f), scales[idx]);
					state[idx] = 2;
					return fallbackNodeWorld[idx];
				};
				for (size_t i = 0; i < nodeCount; ++i)
					resolve(i);
				nodeWorldPtr = &fallbackNodeWorld;
			}
			const std::vector<glm::mat4>& nodeWorld = *nodeWorldPtr;

			for (size_t i = 0; i < nodeCount; ++i)
			{
				const glm::vec3 pos = glm::vec3(nodeWorld[i][3]);
				glm::vec2 screenPos;
				if (!project(pos, screenPos))
					continue;
				sc[i] = { screenPos, true };

				const int32_t p = m_Data.Nodes[i].Parent;
				if (p >= 0 && static_cast<size_t>(p) < nodeCount)
				{
					const glm::vec3 parentPos = glm::vec3(nodeWorld[static_cast<size_t>(p)][3]);
					glm::vec2 parentScreen;
					if (project(parentPos, parentScreen))
					{
						const bool isSel = static_cast<int>(i) == m_SelectedNode || p == m_SelectedNode;
						const Wui::WuiColor boneCol = isSel ? Alpha(theme.Accent, 0.95f) : Alpha(theme.TextMuted, 0.65f);
						Wui::LineSegment(ctx, parentScreen, screenPos, boneCol, isSel ? 2.0f : 1.2f);
					}
				}

				const bool isSel = static_cast<int>(i) == m_SelectedNode;
				const float markerRadius = isSel ? 5.0f : 3.5f;
				const Wui::WuiRect markerRect { screenPos.x - markerRadius, screenPos.y - markerRadius, markerRadius * 2.0f, markerRadius * 2.0f };
				Wui::PanelBackground(ctx, markerRect, isSel ? theme.Accent : Alpha(theme.TextBright, 0.8f), markerRadius);
				if (isSel)
					Wui::HighlightOutline(ctx, markerRect, theme.TextBright, markerRadius, 1.5f);

				if (m_ShowBoneNames)
				{
					const std::string& name = m_Data.Nodes[i].Name.empty() ? ("node_" + std::to_string(i)) : m_Data.Nodes[i].Name;
					Wui::Label(ctx, { screenPos.x + 6.0f, screenPos.y - 6.0f }, name, isSel ? theme.Accent : theme.TextDisabled, theme.FontSizeCaption);
				}

				if (isSel || m_ShowJointAxes)
				{
					const float axisLen = std::max(0.05f, m_CameraDistance * 0.04f);
					glm::vec2 xScreen, yScreen, zScreen;
					if (project(pos + glm::vec3(nodeWorld[i][0]) * axisLen, xScreen))
						Wui::LineSegment(ctx, screenPos, xScreen, Wui::WuiColor { 0.95f, 0.25f, 0.25f, 1.0f }, 2.0f);
					if (project(pos + glm::vec3(nodeWorld[i][1]) * axisLen, yScreen))
						Wui::LineSegment(ctx, screenPos, yScreen, Wui::WuiColor { 0.25f, 0.90f, 0.25f, 1.0f }, 2.0f);
					if (project(pos + glm::vec3(nodeWorld[i][2]) * axisLen, zScreen))
						Wui::LineSegment(ctx, screenPos, zScreen, Wui::WuiColor { 0.25f, 0.45f, 0.95f, 1.0f }, 2.0f);
				}
			}
		}

		if (m_ShowBones && m_DataValid)
		{
			for (size_t i = 0; i < sc.size() && i < m_Data.Nodes.size(); ++i)
			{
				if (!sc[i].Valid) continue;
				const auto& node = m_Data.Nodes[i];
				const auto joint = PanelTargets::Action(ctx, "model.joint." + std::to_string(i),
					PanelTargets::Around(sc[i].Pos, 14.0f, previewRect), node.Name, theme,
					true, PanelTargets::Id(m_LogicalPath + "/" + node.Name), "tree-item");
				if (!joint.Activated) continue;
				m_SelectedNode = static_cast<int>(i);
				m_SelectedNodeParent = node.Parent;
				m_SelectedNodeTranslation = node.Translation;
				m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(node.Rotation));
				m_SelectedNodeScale = node.Scale;
			}
		}

		const float btnH = 22.0f;

		if (m_ToolbarCollapsed)
		{
			const float expandW = 60.0f;
			const Wui::WuiRect miniPill { previewRect.X + 8.0f, previewRect.Y + 8.0f, expandW, btnH + 6.0f };
			PanelTargets::Press(ctx, "model.overlay.miniPill", miniPill, 0, 0);
			Wui::PanelBackground(ctx, miniPill, Alpha(theme.PanelBg, 0.88f), 4.0f);
			Wui::HighlightOutline(ctx, miniPill, Alpha(theme.BorderStrong, 0.70f), 4.0f, 1.0f);

			if (Wui::Button(ctx, Wui::HashId("model.overlay.expand"), { miniPill.X + 3.0f, miniPill.Y + 3.0f, expandW - 6.0f, btnH }, Wui::Tr("panel.model.overlay.expand", "View"), theme))
			{
				m_ToolbarCollapsed = false;
			}
			Wui::Tooltip(ctx, miniPill, Wui::Tr("panel.model.overlay.expand_tip", "Expand viewport controls toolbar"));
		}
		else
		{
			const std::string dispLbl = Wui::Tr("panel.model.overlay.display_modes", "Display v");
			const std::string camLbl = Wui::Tr("panel.model.overlay.camera", "Camera v");
			std::string lodPillText = Wui::Tr("panel.model.overlay.lod_base", "LOD 0");
			if (m_PreviewLODIndex >= 1 && m_PreviewLODIndex <= 8)
				lodPillText = "LOD " + std::to_string(m_PreviewLODIndex);
			const std::string frameLbl = Wui::Tr("panel.model.frame", "Frame");

			Editor::AdaptiveToolbar overlay(ctx, { previewRect.X + 8, previewRect.Y + 8, previewRect.W - 16, 0 });
			const auto dispRect = overlay.Button(dispLbl);
			const auto camRect = overlay.Button(camLbl);
			const auto lodPillRect = overlay.Button(lodPillText);
			const auto frameRect = overlay.Button(frameLbl);
			const auto colRect = overlay.Take(28);
			auto pill = overlay.Bounds();
			if (colRect.Y == dispRect.Y)
				pill.W = colRect.X + colRect.W + 8 - pill.X;
			PanelTargets::Press(ctx, "model.overlay.pill", pill, 0, 0);
			Wui::PanelBackground(ctx, pill, Alpha(theme.PanelBg, 0.88f), 4.0f);
			Wui::HighlightOutline(ctx, pill, Alpha(theme.BorderStrong, 0.70f), 4.0f, 1.0f);

			if (Wui::ButtonEx(ctx, Wui::HashId("model.overlay.display_modes"), dispRect, dispLbl, theme, true, m_DisplayModesOpen,
				Wui::Tr("panel.model.overlay.display_modes.tip", "Toggle viewport visual overlays and shading modes.")))
			{
				m_DisplayModesOpen = !m_DisplayModesOpen;
				PanelTargets::PopupOpen(ctx, displayPopup, m_DisplayModesOpen);
				ctx.ClosePopup(cameraPopup);
				m_CameraMenuOpen = false;
			}

			if (Wui::ButtonEx(ctx, Wui::HashId("model.overlay.camera"), camRect, camLbl, theme, true, m_CameraMenuOpen,
				Wui::Tr("panel.model.overlay.camera.tip", "Select camera perspective or standard orthographic angles.")))
			{
				m_CameraMenuOpen = !m_CameraMenuOpen;
				PanelTargets::PopupOpen(ctx, cameraPopup, m_CameraMenuOpen);
				ctx.ClosePopup(displayPopup);
				m_DisplayModesOpen = false;
			}

			if (Wui::ButtonEx(ctx, Wui::HashId("model.overlay.lod_toggle"), lodPillRect, lodPillText, theme, true, m_PreviewLODIndex > 0,
				Wui::Tr("panel.model.overlay.lod_toggle.tip", "Cycle active preview LOD level (Base -> LOD 1 -> ...).")))
			{
				const int maxLOD = std::clamp(static_cast<int>(m_LODConfigs.size()), 1, 8);
				m_PreviewLODIndex = (m_PreviewLODIndex + 1) % (maxLOD + 1);
			}

			if (Wui::ButtonEx(ctx, Wui::HashId("model.overlay.frame"), frameRect, frameLbl, theme, true, false,
				Wui::Tr("panel.model.overlay.frame", "Frame camera to model bounds (F).")))
				FramePreview();

			if (Wui::ButtonEx(ctx, Wui::HashId("model.overlay.collapse"), colRect, "<", theme, true, false,
				Wui::Tr("panel.model.overlay.collapse.tip", "Collapse viewport overlay controls.")))
			{
				m_ToolbarCollapsed = true;
				ctx.ClosePopup(displayPopup);
				ctx.ClosePopup(cameraPopup);
				m_DisplayModesOpen = false;
				m_CameraMenuOpen = false;
			}

			if (m_DisplayModesOpen)
			{
				const float popW = 160.0f;
				const float itemH = 22.0f;
				const float popH = itemH * 9.0f + 12.0f;
				const Wui::WuiRect popRect { pill.X, pill.Y + pill.H + 4.0f, popW, popH };
				PanelTargets::Menu menu(ctx, displayPopup, m_DisplayModesOpen, popRect, dispRect);
				if (m_DisplayModesOpen)
				{
					Wui::DrawPanelSurface(ctx, popRect, theme);

					float py = popRect.Y + 6.0f;
					auto drawCheck = [&](Wui::WuiId id, const std::string& label, bool& val)
					{
						Wui::Checkbox(ctx, id, { popRect.X + 8.0f, py, popW - 16.0f, itemH }, label, val, theme);
						py += itemH;
					};
					drawCheck(Wui::HashId("model.disp.mesh"), Wui::Tr("panel.model.overlay.mesh", "Mesh"), m_ShowMesh);
					drawCheck(Wui::HashId("model.disp.grid"), Wui::Tr("panel.model.overlay.grid", "Grid"), m_ShowGrid);
					drawCheck(Wui::HashId("model.disp.axes"), Wui::Tr("panel.model.overlay.gizmo", "Axes"), m_ShowGizmo);
					drawCheck(Wui::HashId("model.disp.bones"), Wui::Tr("panel.model.overlay.bones", "Bones"), m_ShowBones);
					drawCheck(Wui::HashId("model.disp.bone_names"), Wui::Tr("panel.model.overlay.bone_names", "Bone Names"), m_ShowBoneNames);
					drawCheck(Wui::HashId("model.disp.joint_axes"), Wui::Tr("panel.model.overlay.joint_axes", "Joint Axes"), m_ShowJointAxes);
					drawCheck(Wui::HashId("model.disp.bounds"), Wui::Tr("panel.model.overlay.wire", "Bounds"), m_ShowBounds);
					drawCheck(Wui::HashId("model.disp.occlude"), Wui::Tr("panel.model.overlay.occlude_back", "Occlude Back"), m_OccludeBackBounds);
					drawCheck(Wui::HashId("model.disp.collision"), Wui::Tr("panel.model.overlay.collision", "Collision wireframe"), m_ShowCollisionWireframe);
				}
			}

			if (m_CameraMenuOpen)
			{
				const float popW = 140.0f;
				const float itemH = 22.0f;
				const float popH = itemH * 6.0f + 12.0f;
				const Wui::WuiRect popRect { std::clamp(camRect.X, pill.X, std::max(pill.X, pill.X + pill.W - popW)), pill.Y + pill.H + 4.0f, popW, popH };
				PanelTargets::Menu menu(ctx, cameraPopup, m_CameraMenuOpen, popRect, camRect);
				if (m_CameraMenuOpen)
				{
					Wui::DrawPanelSurface(ctx, popRect, theme);

					float py = popRect.Y + 6.0f;
					auto drawItem = [&](Wui::WuiId id, const std::string& label, auto action)
					{
						if (Wui::MenuItem(ctx, id, { popRect.X + 4.0f, py, popW - 8.0f, itemH }, label, true, theme))
						{
							action();
							m_CameraMenuOpen = false;
						}
						py += itemH;
					};

					drawItem(Wui::HashId("model.cam.persp"), Wui::Tr("panel.model.overlay.cam_persp", "Perspective"), [&] {
						m_OrbitYaw = 0.6f; m_OrbitPitch = 0.25f; FramePreview();
					});
					drawItem(Wui::HashId("model.cam.top"), Wui::Tr("panel.model.overlay.cam_top", "Top (KP7)"), [&] {
						m_OrbitYaw = 0.0f; m_OrbitPitch = 1.57f; FramePreview();
					});
					drawItem(Wui::HashId("model.cam.front"), Wui::Tr("panel.model.overlay.cam_front", "Front (KP1)"), [&] {
						m_OrbitYaw = 0.0f; m_OrbitPitch = 0.0f; FramePreview();
					});
					drawItem(Wui::HashId("model.cam.side"), Wui::Tr("panel.model.overlay.cam_side", "Side (KP3)"), [&] {
						m_OrbitYaw = 1.57f; m_OrbitPitch = 0.0f; FramePreview();
					});
					drawItem(Wui::HashId("model.cam.frame"), Wui::Tr("panel.model.overlay.frame", "Frame (F)"), [&] {
						FramePreview();
					});
					drawItem(Wui::HashId("model.cam.reset"), Wui::Tr("panel.model.overlay.reset", "Reset View"), [&] {
						m_OrbitYaw = 0.6f; m_OrbitPitch = 0.25f; FramePreview();
					});
				}
			}
		}

		std::string statsPill = std::to_string(m_PreviewWidth) + "x" + std::to_string(m_PreviewHeight);
		if (m_Mesh)
			statsPill += " · " + Wui::TrFormat("panel.model.overlay.vertices", "{count} vertices", { { "count", FormatNumber(m_Mesh->GetVertexCount()) } });
		const float pillWidth = std::clamp(ctx.MeasureTextWidth(statsPill, theme.FontSizeCaption) + 12, 0.0f,
			std::max(0.0f, previewRect.W - (m_ShowGizmo ? 92 : 16)));
		const Wui::WuiRect infoBadge { previewRect.X + 8.0f, previewRect.Y + previewRect.H - 22.0f, pillWidth, 18.0f };
		PanelTargets::Press(ctx, "model.overlay.infoBadge", infoBadge, 0, 0);
		Wui::PanelBackground(ctx, infoBadge, Alpha(theme.PanelBg, 0.75f), 3.0f);
		Wui::LiteralLabel(ctx, { infoBadge.X + 6, infoBadge.Y, infoBadge.W - 12, infoBadge.H }, statsPill, theme.TextMuted, theme.FontSizeCaption);

		Ref<Mesh> activeMeshForStats = m_Mesh;
		std::string activeLODName = Wui::Tr("panel.model.lod.preview_base", "Base (LOD 0)");
		if (m_PreviewLODIndex >= 1 && m_PreviewLODIndex <= 8 && m_LODMeshes[m_PreviewLODIndex])
		{
			activeMeshForStats = m_LODMeshes[m_PreviewLODIndex];
			char buf[64];
			const float ratio = (m_PreviewLODIndex - 1 < static_cast<int>(m_LODConfigs.size()))
				? m_LODConfigs[m_PreviewLODIndex - 1].Ratio * 100.0f : 0.0f;
			std::snprintf(buf, sizeof(buf), "LOD %d (%.0f%%)", m_PreviewLODIndex, ratio);
			activeLODName = buf;
		}

		if (activeMeshForStats)
		{
			const uint32_t triCount = activeMeshForStats->GetIndexCount() / 3;
			const uint32_t vertCount = activeMeshForStats->GetVertexCount();
			const auto lodBadgeText = Wui::TrFormat("panel.model.overlay.lod_stats", "{lod} · {tris} triangles · {verts} vertices", { { "lod", activeLODName }, { "tris", FormatNumber(triCount) }, { "verts", FormatNumber(vertCount) } });
			const float lodBadgeW = std::min(ctx.MeasureTextWidth(lodBadgeText, theme.FontSizeCaption) + 16, std::max(0.0f, previewRect.W - 16));
			const float badgeX = previewRect.X + previewRect.W - lodBadgeW - 8.0f;
			const float badgeY = previewRect.Y + previewRect.H - 22.0f - (m_ShowGizmo ? 74.0f : 0.0f);
			const Wui::WuiRect lodBadgeRect { badgeX, badgeY, lodBadgeW, 18.0f };
			PanelTargets::Press(ctx, "model.overlay.lodBadgeRect", lodBadgeRect, 0, 0);

			Wui::WuiColor badgeBorder = (m_PreviewLODIndex == 0)
				? theme.Accent
				: Wui::WuiColor{ 0.95f, std::max(0.2f, 0.85f - m_PreviewLODIndex * 0.08f), 0.10f + m_PreviewLODIndex * 0.08f, 1.0f };
			Wui::PanelBackground(ctx, lodBadgeRect, Alpha(theme.PanelBg, 0.85f), 3.0f);
			Wui::HighlightOutline(ctx, lodBadgeRect, Alpha(badgeBorder, 0.70f), 3.0f, 1.0f);
			Wui::LiteralLabel(ctx, { lodBadgeRect.X + 8, lodBadgeRect.Y, lodBadgeRect.W - 16, lodBadgeRect.H }, lodBadgeText, badgeBorder, theme.FontSizeCaption);
		}

		if (m_ShowGizmo)
		{
			glm::vec3 axisRight { 1.0f, 0.0f, 0.0f };
			glm::vec3 axisUp { 0.0f, 1.0f, 0.0f };
			ViewChrome::OrbitBasis(m_OrbitYaw, m_OrbitPitch, &axisRight, &axisUp, nullptr);
			const Wui::WuiRect axisRect = ViewChrome::DrawAxisIndicator(ctx, previewRect, axisRight, axisUp);
			ViewChrome::RegisterAxisNode(axisRect, "model.axis",
				Wui::Tr("panel.model.axis", "Preview axes"),
				ViewChrome::AxisReadout(glm::degrees(m_OrbitYaw), glm::degrees(m_OrbitPitch), false),
				Wui::Tr("panel.model.axis.tooltip", "World axes: X red, Y green, Z blue."));
			PanelTargets::Press(ctx, "model.overlay.axisRect", axisRect, 0, 0);
		}

	}

	float ModelPreviewPanel::DrawTransportBar(Wui::WuiContext& ctx, float x, float y, float width,
		const Wui::WuiTheme& theme, bool measureOnly)
	{
		const Asset::WModelAnimation* clip = ActiveClip();
		const float duration = clip ? clip->Duration : 0.0f;
		const auto playLabel = Wui::Tr("panel.model.anim.play", "Play");
		const auto pauseLabel = Wui::Tr("panel.model.anim.pause", "Pause");
		const auto loopLabel = Wui::Tr("panel.model.anim.loop", "Loop");
		const auto keySelLabel = width < 680 ? Wui::Tr("panel.model.anim.key_selected_short", "Key (K)")
			: Wui::Tr("panel.model.anim.key_selected", "Key Bone (K)");
		const auto keyAllLabel = width < 680 ? Wui::Tr("panel.model.anim.key_all_short", "Key All")
			: Wui::Tr("panel.model.anim.key_all", "Key All (Shift+K)");
		const auto speedLabel = Wui::Tr("panel.model.anim.speed", "Speed");
		Editor::AdaptiveToolbar actions(ctx, { x, y + 28, width, 0 });
		const auto first = actions.Take(28);
		const auto previous = actions.Take(24);
		const auto play = actions.Take(std::max(Editor::ToolbarButtonWidth(ctx, playLabel), Editor::ToolbarButtonWidth(ctx, pauseLabel)));
		const auto next = actions.Take(24);
		const auto last = actions.Take(28);
		const auto loopRect = actions.Take(ctx.MeasureTextWidth(loopLabel, 15) + 32);
		const auto timeClickRect = actions.Take(112);
		const auto keySelRect = actions.Button(keySelLabel);
		const auto keyAllRect = actions.Button(keyAllLabel);
		const auto speed = actions.Take(ctx.MeasureTextWidth(speedLabel, theme.FontSizeCaption) + 80);
		const float totalH = 28 + actions.Bounds().H;
		if (measureOnly) return totalH + 8;
		const Wui::WuiRect container { x, y, width, totalH };
		Wui::PanelBackground(ctx, container, theme.CardBg, 4.0f);
		Wui::HighlightOutline(ctx, container, Alpha(theme.Border, 0.50f), 4.0f, 1.0f);

		float curY = y + 6.0f;
		const float trackH = 18.0f;
		const float trackPad = 8.0f;
		const Wui::WuiRect trackRect { x + trackPad, curY, width - trackPad * 2.0f, trackH };

		const bool trackHovered = ctx.IsHovered(trackRect);
		const auto scrub = ctx.RouteDragTarget(Wui::HashId("model.anim.time"), trackRect, "slider",
			clip && duration > 0, PanelTargets::Id(m_LogicalPath + "/" + std::to_string(m_AnimClipIndex)));
		m_Scrubbing = scrub.Held;
		if (PanelTargets::Tracking(scrub))
		{
			const float mouseX = PanelTargets::Position(scrub, ctx).x;
			const float frac = std::clamp((mouseX - trackRect.X) / std::max(1.0f, trackRect.W), 0.0f, 1.0f);
			m_AnimTime = frac * (duration > 0.0f ? duration : 0.0f);
		}

		if (trackHovered || m_Scrubbing)
			ctx.SetCursor(Wui::WuiCursor::Hand);

		Wui::PanelBackground(ctx, trackRect, theme.TrackBg, 3.0f);
		const float progressFrac = duration > 0.0f ? std::clamp(m_AnimTime / duration, 0.0f, 1.0f) : 0.0f;
		const float fillW = trackRect.W * progressFrac;
		if (fillW > 0.0f)
			Wui::PanelBackground(ctx, { trackRect.X, trackRect.Y, fillW, trackH }, Alpha(theme.Accent, 0.35f), 3.0f);

		for (int i = 0; i <= 4; ++i)
		{
			const float tx = trackRect.X + trackRect.W * (static_cast<float>(i) * 0.25f);
			Wui::LineSegment(ctx, { tx, trackRect.Y }, { tx, trackRect.Y + trackH },
				Alpha(theme.BorderStrong, 0.5f), 1.0f);
		}

		const float headX = trackRect.X + fillW;
		Wui::LineSegment(ctx, { headX, trackRect.Y - 1.0f }, { headX, trackRect.Y + trackH + 1.0f }, theme.Accent, 2.0f);
		Wui::PanelBackground(ctx, { headX - 3.0f, trackRect.Y - 2.0f, 6.0f, 5.0f }, theme.TextBright, 1.0f);

		{
			Wui::WuiAccessNode timeNode;
			timeNode.Id = Wui::HashId("model.anim.time");
			timeNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			timeNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			timeNode.Kind = "slider";
			timeNode.Label = Wui::Tr("panel.model.anim.time", "Time");
			char buf[64];
			std::snprintf(buf, sizeof(buf), "%.2f / %.2f", m_AnimTime, duration);
			timeNode.Value = buf;
			timeNode.Rect = trackRect;
			timeNode.Interactive = true;
			Wui::WuiAccessibility::Get().Register(timeNode);
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("model.anim.first"), first, "|<", theme, true, false,
			Wui::Tr("panel.model.anim.first", "First Frame (t = 0)")))
			m_AnimTime = 0;
		if (Wui::ButtonEx(ctx, Wui::HashId("model.anim.prev"), previous, "<", theme, true, false,
			Wui::Tr("panel.model.anim.prev", "Previous Frame (step 1/30s)")))
			m_AnimTime = std::max(0.0f, m_AnimTime - 1.0f / 30);
		if (Wui::ButtonEx(ctx, Wui::HashId("model.anim.play"), play, m_AnimPlaying ? pauseLabel : playLabel,
			theme, true, m_AnimPlaying, m_AnimPlaying ? pauseLabel : playLabel))
		{
			m_AnimPlaying = !m_AnimPlaying;
			if (m_AnimPlaying) m_PreviewRestPose = false;
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("model.anim.next"), next, ">", theme, true, false,
			Wui::Tr("panel.model.anim.next", "Next Frame (step 1/30s)")))
			m_AnimTime = std::min(duration, m_AnimTime + 1.0f / 30);
		if (Wui::ButtonEx(ctx, Wui::HashId("model.anim.last"), last, ">|", theme, true, false,
			Wui::Tr("panel.model.anim.last", "Last Frame")))
			m_AnimTime = duration;
		if (Wui::Checkbox(ctx, Wui::HashId("model.anim.loop"), loopRect, loopLabel, m_AnimLoop, theme) && m_IsWClipMode)
			ChangeModel(Animations);

		const int curFrame = static_cast<int>(std::round(m_AnimTime * 30.0f));
		const int totalFrames = static_cast<int>(std::round(duration * 30.0f));
		char timeStr[128];
		if (m_TimelineShowFrames)
			std::snprintf(timeStr, sizeof(timeStr), "F: %d / %d", curFrame, totalFrames);
		else
			std::snprintf(timeStr, sizeof(timeStr), "%.2fs / %.2fs", m_AnimTime, duration);

		Wui::LiteralLabel(ctx, timeClickRect, timeStr, theme.Text, theme.FontSizeCaption);
		if (ctx.IsHovered(timeClickRect))
		{
			ctx.SetCursor(Wui::WuiCursor::Hand);
			Wui::Tooltip(ctx, timeClickRect, Wui::Tr("panel.model.anim.units_tip", "Click to toggle Seconds vs Frames display."));
		}
		if (PanelTargets::Action(ctx, "model.anim.time.unit", timeClickRect, timeStr, theme).Activated)
			m_TimelineShowFrames = !m_TimelineShowFrames;

		const bool canKeySel = m_SelectedNode >= 0 && static_cast<size_t>(m_SelectedNode) < m_Data.Nodes.size();
		if (Wui::ButtonEx(ctx, Wui::HashId("model.anim.key_selected"), keySelRect, keySelLabel, theme, canKeySel, false,
			canKeySel ? Wui::Tr("panel.model.anim.key_selected_tip", "Record keyframe for selected bone at current time (K)")
				: Wui::Tr("panel.model.anim.key_selected_disabled", "Select a skeleton node in the Rig or Clips tab first.")))
			RecordKeyframeForNode(static_cast<uint32_t>(m_SelectedNode), m_AnimTime);
		if (Wui::ButtonEx(ctx, Wui::HashId("model.anim.key_all"), keyAllRect, keyAllLabel, theme, true, false,
			Wui::Tr("panel.model.anim.key_all_tip", "Record keyframe for all skeleton nodes at current time (Shift+K)")))
			RecordKeyframeForAllNodes(m_AnimTime);
		const float labelW = std::max(0.0f, speed.W - 72);
		Wui::LiteralLabel(ctx, {speed.X, speed.Y, labelW, speed.H}, speedLabel, theme.TextMuted, theme.FontSizeCaption);
		Wui::DragFloat(ctx, Wui::HashId("model.anim.speed"), { speed.X + labelW, speed.Y, speed.W - labelW, speed.H },
			m_AnimSpeed, 0.05f, 0.1f, 4.0f, theme);

		return totalH + 8.0f;
	}

	void ModelPreviewPanel::DrawModuleTabs(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		// 1. Primary Domain Bar (Segmented Control)
		const float domainH = 26.0f;
		const Wui::WuiRect domainArea { rect.X, rect.Y, rect.W, domainH };

		const std::vector<std::string> domainLabels = {
			Wui::Tr("panel.model.domain.mesh", "Mesh"),
			Wui::Tr("panel.model.domain.animation", "Rig & Anim"),
			Wui::Tr("panel.model.domain.physics", "Physics")
		};

		const int targetDomain = GetDomainForTab(m_ActiveTab);
		if (m_ActiveDomain != targetDomain)
		{
			m_ActiveDomain = targetDomain;
			m_DomainSubTabs[m_ActiveDomain] = m_ActiveTab;
		}

		int selectedDomain = m_ActiveDomain;
		if (Wui::Segmented(ctx, Wui::HashId("model.domain.segmented"), domainArea, domainLabels, selectedDomain, theme))
		{
			if (selectedDomain >= 0 && selectedDomain < 3 && selectedDomain != m_ActiveDomain)
			{
				m_ActiveDomain = selectedDomain;
				m_ActiveTab = m_DomainSubTabs[m_ActiveDomain];
			}
		}

		// 2. Secondary Sub-Tab Bar
		const float subTabH = 24.0f;
		const float subTabGap = 4.0f;
		const float subTabY = rect.Y + domainH + subTabGap;
		const Wui::WuiRect subTabArea { rect.X, subTabY, rect.W, subTabH };

		if (m_ActiveDomain == 0) // Mesh Domain: Overview, Materials, LOD, ImportSettings
		{
			const std::vector<int> meshTabs = { 0, 1, 5, 3 };
			int subIdx = 0;
			for (size_t i = 0; i < meshTabs.size(); ++i)
			{
				if (meshTabs[i] == m_ActiveTab)
				{
					subIdx = static_cast<int>(i);
					break;
				}
			}

			const std::vector<std::string> subLabels = {
				Wui::Tr("panel.model.tab.overview", "Overview"),
				Wui::Tr("panel.model.tab.materials", "Materials") + (m_Mesh ? " (" + std::to_string(m_Mesh->GetMaterialSlots().size()) + ")" : ""),
				Wui::Tr("panel.model.tab.lod", "LOD") + (m_GeneratedLODs.empty() ? "" : " (" + std::to_string(m_GeneratedLODs.size()) + ")"),
				Wui::Tr("panel.model.tab.settings", "Import Settings") + (m_SettingsDirty ? " *" : "")
			};

			if (Wui::TabBar(ctx, Wui::HashId("model.subtabs.mesh"), subTabArea, subLabels, subIdx, theme))
			{
				if (subIdx >= 0 && subIdx < static_cast<int>(meshTabs.size()))
				{
					m_ActiveTab = meshTabs[static_cast<size_t>(subIdx)];
					m_DomainSubTabs[0] = m_ActiveTab;
				}
			}
		}
		else if (m_ActiveDomain == 1) // Animation Domain: Skeleton, Clips
		{
			const std::vector<int> animTabs = { 2, 4 };
			int subIdx = (m_ActiveTab == 4) ? 1 : 0;

			const std::vector<std::string> subLabels = {
				Wui::Tr("panel.model.tab.skeleton", "Skeleton") + (m_DataValid && !m_Data.Skins.empty() ? " (" + std::to_string(m_Data.Skins[0].JointNodes.size()) + ")" : ""),
				Wui::Tr("panel.model.tab.clips", "Clips") + (m_DataValid && !m_Data.Animations.empty() ? " (" + std::to_string(m_Data.Animations.size()) + ")" : "")
			};

			if (Wui::TabBar(ctx, Wui::HashId("model.subtabs.anim"), subTabArea, subLabels, subIdx, theme))
			{
				if (subIdx >= 0 && subIdx < static_cast<int>(animTabs.size()))
				{
					m_ActiveTab = animTabs[static_cast<size_t>(subIdx)];
					m_DomainSubTabs[1] = m_ActiveTab;
				}
			}
		}
		else // Physics Domain: Collision
		{
			int subIdx = 0;
			const std::vector<std::string> subLabels = {
				Wui::Tr("panel.model.tab.collision", "Collision") + (m_CollisionHulls.empty() ? "" : " (" + std::to_string(m_CollisionHulls.size()) + ")")
			};

			Wui::TabBar(ctx, Wui::HashId("model.subtabs.phys"), subTabArea, subLabels, subIdx, theme);
			m_ActiveTab = 6;
			m_DomainSubTabs[2] = 6;
		}

		// 3. Content Scroll Area
		const float headerTotalH = domainH + subTabGap + subTabH + 6.0f;
		const float contentY = rect.Y + headerTotalH;
		const float contentH = std::max(20.0f, rect.H - headerTotalH);
		const Wui::WuiRect contentRect { rect.X, contentY, rect.W, contentH };

		if (m_ActiveTab == 2)
		{
			m_TabContentHeight[2] = DrawTabSkeleton(ctx, contentRect, host, theme);
			return;
		}

		const float scrollContentH = m_TabContentHeight[m_ActiveTab];

		Wui::BeginScrollArea(ctx, contentRect, scrollContentH, m_TabScroll[m_ActiveTab], theme);

		const Wui::WuiRect scrollSlice { rect.X, contentY - m_TabScroll[m_ActiveTab], rect.W - 14.0f, contentH };
		float actualH = 0.0f;
		if (m_ActiveTab == 0) actualH = DrawTabOverview(ctx, scrollSlice, host, theme);
		else if (m_ActiveTab == 1) actualH = DrawTabMaterials(ctx, scrollSlice, host, theme);
		else if (m_ActiveTab == 3) actualH = DrawTabImportSettings(ctx, scrollSlice, theme);
		else if (m_ActiveTab == 4) actualH = DrawTabClips(ctx, scrollSlice, host, theme);
		else if (m_ActiveTab == 5) actualH = DrawTabLOD(ctx, scrollSlice, host, theme);
		else if (m_ActiveTab == 6) actualH = DrawTabCollision(ctx, scrollSlice, host, theme);

		Wui::EndScrollArea(ctx);

		m_TabContentHeight[m_ActiveTab] = actualH;

		if (actualH > contentH + 1.0f)
		{
			const float barW = 6.0f;
			const Wui::WuiRect barRect { rect.X + rect.W - barW - 2.0f, contentY, barW, contentH };
			Wui::ScrollBar(ctx, Wui::HashId(("model.tab.scrollbar." + std::to_string(m_ActiveTab)).c_str()),
				barRect, actualH, contentH, m_TabScroll[m_ActiveTab], theme, false);
		}
	}
	void ModelPreviewPanel::PollAsyncLODTasks(PanelHost& host)
	{
		if (m_AsyncGenRunning && m_AsyncGenFuture.valid())
		{
			if (m_AsyncGenFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				auto res = m_AsyncGenFuture.get();
				m_AsyncGenRunning = false;
				if (res.Success)
				{
					m_GeneratedLODs = std::move(res.Assets);
					for (int i = 1; i <= 8; ++i)
						m_LODMeshes[i].reset();

					for (const auto& gen : m_GeneratedLODs)
					{
						if (gen.Level >= 1 && gen.Level <= 8)
						{
							std::string buildErr;
							m_LODMeshes[gen.Level] = Mesh::BuildFromWModel(gen.ModelData, gen.RelativePath, &buildErr);
						}
					}

					std::string summary;
					for (size_t i = 0; i < m_GeneratedLODs.size(); ++i)
					{
						if (i > 0) summary += ", ";
						char b[64];
						std::snprintf(b, sizeof(b), "LOD%u: %u %s (%.1f%%)",
							m_GeneratedLODs[i].Level, m_GeneratedLODs[i].TriangleCount, Wui::Tr("panel.model.overview.triangles", "Triangles").c_str(), m_GeneratedLODs[i].ActualRatio * 100.0f);
						summary += b;
					}
					m_LODStatusMessage = Wui::TrFormat("panel.model.lod.status.gen_done",
						"LOD auto-generation complete: {summary}", { { "summary", summary } });
					m_LODStatusIsError = false;
					m_Status = m_LODStatusMessage;
					m_StatusIsError = false;
					if (!m_GeneratedLODs.empty())
						m_PreviewLODIndex = 1;
					host.Notify(Wui::Tr("panel.model.lod.notify.gen_done", "LOD generation complete, switched viewport to LOD1 preview."));
				}
				else
				{
					m_LODStatusMessage = Wui::TrFormat("panel.model.lod.status.gen_failed",
						"LOD generation failed: {error}", { { "error", res.Error } });
					m_LODStatusIsError = true;
					m_Status = m_LODStatusMessage;
					m_StatusIsError = true;
					host.Notify(m_LODStatusMessage);
				}
			}
		}

		if (m_AsyncSaveRunning && m_AsyncSaveFuture.valid())
		{
			if (m_AsyncSaveFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				auto res = m_AsyncSaveFuture.get();
				m_AsyncSaveRunning = false;
				if (res.Success)
				{
					std::string paths;
					for (size_t i = 0; i < res.SavedPaths.size(); ++i)
					{
						if (i > 0) paths += ", ";
						paths += res.SavedPaths[i];
						host.RefreshAssetCatalog(res.SavedPaths[i]);
					}
					std::string msg = Wui::TrFormat("panel.model.lod.status.save_done",
						"Successfully saved LOD assets: {paths}", { { "paths", paths } });
					m_LODStatusMessage = msg;
					m_LODStatusIsError = false;
					m_Status = msg;
					m_StatusIsError = false;
					host.Notify(msg);
				}
				else
				{
					std::string msg = Wui::TrFormat("panel.model.lod.status.save_failed",
						"Failed to save LOD assets: {error}", { { "error", res.Error } });
					m_LODStatusMessage = msg;
					m_LODStatusIsError = true;
					m_Status = m_LODStatusMessage;
					m_StatusIsError = true;
					host.Notify(m_LODStatusMessage);
				}
			}
		}
	}

	float ModelPreviewPanel::DrawTabLOD(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		PollAsyncLODTasks(host);

		const float x = rect.X;
		const float width = rect.W;
		float y = rect.Y + 4.0f;

		if (!m_Mesh)
		{
			Wui::Label(ctx, { x, y }, Wui::Tr("panel.model.overview.no_mesh", "No mesh loaded."), theme.TextMuted, theme.FontSizeBody);
			return 24.0f;
		}

		if (m_AsyncGenRunning)
		{
			const Wui::WuiRect bannerRect { x, y, width, 26.0f };
			Wui::PanelBackground(ctx, bannerRect, Wui::WuiColor{ 0.12f, 0.22f, 0.35f, 0.90f }, 3.0f);
			Wui::HighlightOutline(ctx, bannerRect, theme.Accent, 3.0f, 1.0f);
			const auto now = std::chrono::high_resolution_clock::now();
			const double elapsed = std::chrono::duration<double>(now - m_AsyncGenStartTime).count();
			char secBuf[32];
			std::snprintf(secBuf, sizeof(secBuf), "%.1f", elapsed);
			const std::string bannerText = Wui::TrFormat("panel.model.lod.status.gen_running",
				"QEM decimating ({sec}s, UI 60+ FPS)...", { { "sec", secBuf } });
			Wui::Label(ctx, { bannerRect.X + 8.0f, bannerRect.Y + 5.0f }, bannerText, theme.Accent, theme.FontSizeSmall);
			y += 32.0f;
		}
		else if (m_AsyncSaveRunning)
		{
			const Wui::WuiRect bannerRect { x, y, width, 26.0f };
			Wui::PanelBackground(ctx, bannerRect, Wui::WuiColor{ 0.12f, 0.22f, 0.35f, 0.90f }, 3.0f);
			Wui::HighlightOutline(ctx, bannerRect, theme.Accent, 3.0f, 1.0f);
			const auto now = std::chrono::high_resolution_clock::now();
			const double elapsed = std::chrono::duration<double>(now - m_AsyncSaveStartTime).count();
			char secBuf[32];
			std::snprintf(secBuf, sizeof(secBuf), "%.1f", elapsed);
			const std::string bannerText = Wui::TrFormat("panel.model.lod.status.save_running",
				"Saving LOD assets ({sec}s, UI 60+ FPS)...", { { "sec", secBuf } });
			Wui::Label(ctx, { bannerRect.X + 8.0f, bannerRect.Y + 5.0f }, bannerText, theme.Accent, theme.FontSizeSmall);
			y += 32.0f;
		}
		else if (!m_LODStatusMessage.empty())
		{
			const Wui::WuiRect bannerRect { x, y, width, 26.0f };
			const Wui::WuiColor bgCol = m_LODStatusIsError
				? Wui::WuiColor{ 0.28f, 0.08f, 0.08f, 0.90f }
				: Wui::WuiColor{ 0.08f, 0.25f, 0.12f, 0.90f };
			const Wui::WuiColor borderCol = m_LODStatusIsError
				? theme.Danger
				: theme.Success;
			Wui::PanelBackground(ctx, bannerRect, bgCol, 3.0f);
			Wui::HighlightOutline(ctx, bannerRect, borderCol, 3.0f, 1.0f);
			Wui::Label(ctx, { bannerRect.X + 8.0f, bannerRect.Y + 5.0f }, m_LODStatusMessage, borderCol, theme.FontSizeSmall);
			y += 32.0f;
		}

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.lod.metrics", "Base Model Geometry Statistics"), theme.Accent, theme);
		y += 24.0f;

		const float colGap = 8.0f;
		const float colW = std::max(60.0f, (width - colGap * 3.0f) * 0.25f);
		const float cardH = 48.0f;

		auto drawStatCard = [&](float cx, const std::string& label, const std::string& term, const std::string& val, const Wui::WuiColor& valCol)
		{
			const Wui::WuiRect cRect { cx, y, colW, cardH };
			Wui::PanelBackground(ctx, cRect, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, cRect, theme.Border, 4.0f, 1.0f);
			Wui::LabelWithTerm(ctx, { cRect.X + 8.0f, cRect.Y + 6.0f }, label, term, theme.TextMuted, theme.FontSizeCaption, theme, colW - 16.0f);
			Wui::Label(ctx, { cRect.X + 8.0f, cRect.Y + 22.0f }, val, valCol, theme.FontSizeHeading);
		};

		drawStatCard(x, Wui::Tr("panel.model.overview.submeshes", "Submeshes"), "Submeshes",
			std::to_string(m_Mesh->GetSubmeshes().size()), theme.Text);
		drawStatCard(x + (colW + colGap), Wui::Tr("panel.model.lod.base_vertices", "Base Vertices"), "Base Vertices",
			FormatNumber(m_Mesh->GetVertexCount()), theme.Text);
		drawStatCard(x + (colW + colGap) * 2.0f, Wui::Tr("panel.model.lod.base_triangles", "Base Triangles"), "Base Triangles",
			FormatNumber(m_Mesh->GetIndexCount() / 3), theme.Text);

		std::string previewName = Wui::Tr("panel.model.lod.preview_base", "Base (LOD 0)");
		Wui::WuiColor previewCol = theme.Success;
		if (m_PreviewLODIndex >= 1 && m_PreviewLODIndex <= 8)
		{
			previewName = "LOD " + std::to_string(m_PreviewLODIndex);
			previewCol = Wui::WuiColor{ 0.95f, std::max(0.2f, 0.85f - m_PreviewLODIndex * 0.08f), 0.10f + m_PreviewLODIndex * 0.08f, 1.0f };
		}
		drawStatCard(x + (colW + colGap) * 3.0f, Wui::Tr("panel.model.lod.active_preview", "Active Preview"), "Active Preview",
			previewName, previewCol);

		y += cardH + 14.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.lod.preview_section", "Interactive 3D Viewport Preview Level"), theme.Accent, theme);
		y += 24.0f;

		Wui::LabelWithTerm(ctx, { x, y + 4.0f },
			Wui::Tr("panel.model.lod.preview_label", "Preview Level"), "Preview LOD", theme.Text, theme.FontSizeSmall, theme);
		y += 22.0f;

		const int totalPreviewCount = 1 + static_cast<int>(m_LODConfigs.size());
		const int cols = (totalPreviewCount <= 4) ? totalPreviewCount : ((totalPreviewCount <= 6) ? 3 : 4);
		const float lodBtnGap = 6.0f;
		const float lodBtnW = std::max(70.0f, (width - lodBtnGap * (cols - 1)) / static_cast<float>(cols));
		const float lodBtnH = 26.0f;

		for (int i = 0; i < totalPreviewCount; ++i)
		{
			const int row = i / cols;
			const int col = i % cols;
			const Wui::WuiRect bRect { x + (lodBtnW + lodBtnGap) * col, y + (lodBtnH + 6.0f) * row, lodBtnW, lodBtnH };
			const bool selected = (m_PreviewLODIndex == i);

			auto btnTheme = theme;
			if (selected)
			{
				btnTheme.ButtonBg = theme.ActiveBg;
				btnTheme.Border = theme.Accent;
			}

			std::string label;
			if (i == 0)
			{
				label = Wui::Tr("panel.model.lod.preview_base", "Base (LOD 0)");
			}
			else
			{
				label = "LOD " + std::to_string(i);
				if (i <= 8 && m_LODMeshes[i])
					label += " [" + FormatNumber(m_LODMeshes[i]->GetIndexCount() / 3) + "t]";
				else
					label += " [" + Wui::Tr("panel.model.lod.not_generated", "Not generated") + "]";
			}

			if (Wui::Button(ctx, Wui::HashId(("model.lod.preview_sel." + std::to_string(i)).c_str()),
				bRect, label, btnTheme))
			{
				m_PreviewLODIndex = i;
			}

			if (selected)
				Wui::HighlightOutline(ctx, bRect, theme.Accent, 3.0f, 1.5f);

			Wui::Tooltip(ctx, bRect, i == 0
				? Wui::Tr("panel.model.lod.preview_tip_base", "Switch back to the high-precision source mesh")
				: Wui::TrFormat("panel.model.lod.preview_tip_level", "3D LOD {lvl} decimated mesh and topology", { { "lvl", std::to_string(i) } }));
		}

		const int totalRows = (totalPreviewCount + cols - 1) / cols;
		y += (lodBtnH + 6.0f) * totalRows + 10.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.lod.section_levels", "LOD Level Count & Presets"), theme.Accent, theme);
		y += 24.0f;

		std::string countLabel = Wui::TrFormat("panel.model.lod.levels_summary",
			"Configured LOD levels: {count} (Total {total} levels including Base, max 8)",
			{ { "count", std::to_string(m_LODConfigs.size()) }, { "total", std::to_string(m_LODConfigs.size() + 1) } });
		Wui::Label(ctx, { x, y + 2.0f }, countLabel, theme.Text, theme.FontSizeSmall);
		y += 22.0f;

		const float rowBtnH = 24.0f;
		const float gapSmall = 6.0f;
		const float countBtnW = std::max(100.0f, (width - gapSmall) * 0.5f);

		const Wui::WuiRect addRect { x, y, countBtnW, rowBtnH };
		const bool canAdd = (m_LODConfigs.size() < 8);
		auto addTheme = theme;
		if (!canAdd) addTheme.ButtonBg = Alpha(theme.ButtonBg, 0.4f);
		if (Wui::Button(ctx, Wui::HashId("model.lod.add_level"), addRect,
			Wui::Tr("panel.model.lod.btn_add", "+ Add Level"), addTheme))
		{
			if (canAdd)
			{
				float prevRatio = m_LODConfigs.empty() ? 0.5f : m_LODConfigs.back().Ratio;
				float prevDist = m_LODConfigs.empty() ? 25.0f : m_LODConfigs.back().Distance;
				float newRatio = std::max(0.05f, std::round(prevRatio * 0.5f * 100.0f) / 100.0f);
				float newDist = std::min(2000.0f, std::round(prevDist * 1.6f));
				m_LODConfigs.push_back({ newRatio, newDist });
			}
		}
		Wui::Tooltip(ctx, addRect, canAdd
			? Wui::Tr("panel.model.lod.btn_add_tip", "Append a decimation level (max 8)")
			: Wui::Tr("panel.model.lod.btn_add_max", "Maximum of 8 levels reached"));

		const Wui::WuiRect removeRect { x + countBtnW + gapSmall, y, countBtnW, rowBtnH };
		const bool canRemove = (m_LODConfigs.size() > 1);
		auto remTheme = theme;
		if (!canRemove) remTheme.ButtonBg = Alpha(theme.ButtonBg, 0.4f);
		if (Wui::Button(ctx, Wui::HashId("model.lod.remove_level"), removeRect,
			Wui::Tr("panel.model.lod.btn_remove", "- Remove Level"), remTheme))
		{
			if (canRemove)
			{
				const int removedLvl = static_cast<int>(m_LODConfigs.size());
				if (removedLvl <= 8)
					m_LODMeshes[removedLvl].reset();
				m_LODConfigs.pop_back();
				if (m_PreviewLODIndex > static_cast<int>(m_LODConfigs.size()))
					m_PreviewLODIndex = static_cast<int>(m_LODConfigs.size());
			}
		}
		Wui::Tooltip(ctx, removeRect, canRemove
			? Wui::Tr("panel.model.lod.btn_remove_tip", "Remove the last decimation level (minimum 1)")
			: Wui::Tr("panel.model.lod.btn_remove_min", "At least 1 level is required"));

		y += rowBtnH + 8.0f;

		Wui::LabelWithTerm(ctx, { x, y + 2.0f },
			Wui::Tr("panel.model.lod.presets_label", "Presets"), "Presets", theme.TextMuted, theme.FontSizeCaption, theme);
		y += 18.0f;

		const float pBtnW = std::max(70.0f, (width - gapSmall * 3.0f) * 0.25f);
		const Wui::WuiRect p3Rect { x, y, pBtnW, rowBtnH };
		if (Wui::Button(ctx, Wui::HashId("model.lod.preset_3"), p3Rect,
			Wui::Tr("panel.model.lod.preset_3", "Common 3 Levels"), theme))
		{
			m_LODConfigs = { { 0.50f, 25.0f }, { 0.25f, 60.0f } };
			for (int k = 3; k <= 8; ++k) m_LODMeshes[k].reset();
			if (m_PreviewLODIndex > 2) m_PreviewLODIndex = 2;
			m_LODStatusMessage = Wui::Tr("panel.model.lod.status_preset_3", "Applied common 3-level profile: Base (100%), LOD1 (50% 25m), LOD2 (25% 60m)");
			m_LODStatusIsError = false;
		}
		Wui::Tooltip(ctx, p3Rect, Wui::Tr("panel.model.lod.preset_3_tip", "Apply the common 3-level profile: Base (100%), LOD1 (50% 25m), LOD2 (25% 60m)."));

		const Wui::WuiRect p4Rect { x + (pBtnW + gapSmall), y, pBtnW, rowBtnH };
		if (Wui::Button(ctx, Wui::HashId("model.lod.preset_4"), p4Rect,
			Wui::Tr("panel.model.lod.preset_4", "Detailed 4 Levels"), theme))
		{
			m_LODConfigs = { { 0.60f, 20.0f }, { 0.35f, 45.0f }, { 0.15f, 80.0f } };
			for (int k = 4; k <= 8; ++k) m_LODMeshes[k].reset();
			if (m_PreviewLODIndex > 3) m_PreviewLODIndex = 3;
			m_LODStatusMessage = Wui::Tr("panel.model.lod.status_preset_4", "Applied detailed 4-level preset (60% / 35% / 15%)");
			m_LODStatusIsError = false;
		}
		Wui::Tooltip(ctx, p4Rect, Wui::Tr("panel.model.lod.preset_4_tip", "Apply the detailed 4-level profile: Base, LOD1 (60% 20m), LOD2 (35% 45m), LOD3 (15% 80m)."));

		const Wui::WuiRect p6Rect { x + (pBtnW + gapSmall) * 2.0f, y, pBtnW, rowBtnH };
		if (Wui::Button(ctx, Wui::HashId("model.lod.preset_6"), p6Rect,
			Wui::Tr("panel.model.lod.preset_6", "Next-Gen 6 Levels"), theme))
		{
			m_LODConfigs = {
				{ 0.75f, 15.0f },
				{ 0.50f, 30.0f },
				{ 0.30f, 50.0f },
				{ 0.15f, 80.0f },
				{ 0.05f, 120.0f }
			};
			for (int k = 6; k <= 8; ++k) m_LODMeshes[k].reset();
			if (m_PreviewLODIndex > 5) m_PreviewLODIndex = 5;
			m_LODStatusMessage = Wui::Tr("panel.model.lod.status_preset_6", "Applied next-gen 6-level preset (75% / 50% / 30% / 15% / 5%)");
			m_LODStatusIsError = false;
		}
		Wui::Tooltip(ctx, p6Rect, Wui::Tr("panel.model.lod.preset_6_tip", "Apply next-gen 6-level preset: Base through LOD5."));

		const Wui::WuiRect p8Rect { x + (pBtnW + gapSmall) * 3.0f, y, pBtnW, rowBtnH };
		if (Wui::Button(ctx, Wui::HashId("model.lod.preset_8"), p8Rect,
			Wui::Tr("panel.model.lod.preset_8", "Full 8 Levels"), theme))
		{
			m_LODConfigs = {
				{ 0.75f, 15.0f },
				{ 0.55f, 30.0f },
				{ 0.38f, 50.0f },
				{ 0.24f, 75.0f },
				{ 0.14f, 105.0f },
				{ 0.08f, 140.0f },
				{ 0.04f, 180.0f },
				{ 0.02f, 220.0f }
			};
			m_LODStatusMessage = Wui::Tr("panel.model.lod.status_preset_8", "Applied full 8-level preset: Base through LOD8");
			m_LODStatusIsError = false;
		}
		Wui::Tooltip(ctx, p8Rect, Wui::Tr("panel.model.lod.preset_8_tip", "Apply all 8 LOD levels: Base through LOD8."));

		y += rowBtnH + 16.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.lod.config_section", "LOD Generation Settings & Distance Ladders"), theme.Accent, theme);
		y += 24.0f;

		const float paramLabelW = std::clamp(width * 0.40f, 120.0f, 150.0f);
		const float paramFieldW = std::max(60.0f, width - paramLabelW - 60.0f);

		for (size_t idx = 0; idx < m_LODConfigs.size(); ++idx)
		{
			const int lvl = static_cast<int>(idx + 1);
			auto& item = m_LODConfigs[idx];

			const float cardHeight = 68.0f;
			const Wui::WuiRect cRect { x, y, width, cardHeight };
			Wui::PanelBackground(ctx, cRect, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, cRect, Alpha(theme.Border, 0.75f), 4.0f, 1.0f);

			std::string cardTitle = "LOD " + std::to_string(lvl);
			Wui::Label(ctx, { cRect.X + 8.0f, cRect.Y + 6.0f }, cardTitle, theme.Accent, theme.FontSizeBody);

			if (lvl <= 8 && m_LODMeshes[lvl])
			{
				const uint32_t tri = m_LODMeshes[lvl]->GetIndexCount() / 3;
				const uint32_t baseTri = m_Mesh->GetIndexCount() / 3;
				const float pct = (baseTri > 0) ? (static_cast<float>(tri) / static_cast<float>(baseTri) * 100.0f) : 0.0f;
				char statBuf[128];
				std::snprintf(statBuf, sizeof(statBuf), "%s: %s (%.1f%%)",
					Wui::Tr("panel.model.overview.triangles", "Triangles").c_str(), FormatNumber(tri).c_str(), pct);
				const float statW = ctx.MeasureTextWidth(statBuf, theme.FontSizeSmall);
				Wui::Label(ctx, { cRect.X + cRect.W - statW - 10.0f, cRect.Y + 7.0f }, statBuf, theme.Success, theme.FontSizeSmall);
			}
			else
			{
				const std::string notGen = Wui::Tr("panel.model.lod.not_generated", "Not generated");
				const float statW = ctx.MeasureTextWidth(notGen, theme.FontSizeSmall);
				Wui::Label(ctx, { cRect.X + cRect.W - statW - 10.0f, cRect.Y + 7.0f }, notGen, theme.TextDisabled, theme.FontSizeSmall);
			}

			const float innerY1 = cRect.Y + 24.0f;
			Wui::LabelWithTerm(ctx, { cRect.X + 10.0f, innerY1 + 2.0f },
				Wui::Tr("panel.model.lod.ratio_label", "Target Ratio"), "Ratio", theme.Text, theme.FontSizeSmall, theme, paramLabelW - 14.0f);
			Wui::SliderFloat(ctx, Wui::HashId(("model.lod.ratio." + std::to_string(lvl)).c_str()),
				{ cRect.X + paramLabelW, innerY1, paramFieldW, 18.0f }, item.Ratio, 0.05f, 0.95f, theme);
			char ratioStr[32];
			std::snprintf(ratioStr, sizeof(ratioStr), "%.0f%%", item.Ratio * 100.0f);
			Wui::Label(ctx, { cRect.X + paramLabelW + paramFieldW + 8.0f, innerY1 + 2.0f }, ratioStr, theme.Accent, theme.FontSizeSmall);

			const float innerY2 = cRect.Y + 44.0f;
			Wui::LabelWithTerm(ctx, { cRect.X + 10.0f, innerY2 + 2.0f },
				Wui::Tr("panel.model.lod.dist_label", "View Distance (m)"), "Distance (m)", theme.Text, theme.FontSizeSmall, theme, paramLabelW - 14.0f);
			Wui::DragFloat(ctx, Wui::HashId(("model.lod.dist." + std::to_string(lvl)).c_str()),
				{ cRect.X + paramLabelW, innerY2, paramFieldW, 18.0f }, item.Distance, 0.5f, 1.0f, 2000.0f, theme);

			y += cardHeight + 8.0f;
		}

		Wui::Checkbox(ctx, Wui::HashId("model.lod.preserve_borders"),
			{ x, y, width, 22.0f }, Wui::Tr("panel.model.lod.preserve_borders", "Preserve Borders"),
			"Preserve Borders", m_LODPreserveBorders, theme);
		Wui::Tooltip(ctx, { x, y, width, 22.0f }, Wui::Tr("panel.model.lod.preserve_borders.tip",
			"Penalize open boundaries referenced by a single triangle to prevent hole deformation or boundary tearing"));
		y += 30.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.lod.actions", "Actions & Asset Generation"), theme.Accent, theme);
		y += 24.0f;

		const float actionBtnW = std::max(140.0f, (width - 8.0f) * 0.5f);
		const float actionBtnH = 28.0f;

		const Wui::WuiRect genBtnRect { x, y, actionBtnW, actionBtnH };
		auto genTheme = theme;
		genTheme.ButtonBg = theme.ActiveBg;
		genTheme.Border = theme.Accent;

		std::string genBtnText = Wui::Tr("panel.model.lod.btn_autogen", "Auto-Generate LODs")
			+ " (" + std::to_string(m_LODConfigs.size()) + ")";
		if (m_AsyncGenRunning)
		{
			const auto now = std::chrono::high_resolution_clock::now();
			const double elapsed = std::chrono::duration<double>(now - m_AsyncGenStartTime).count();
			char buf[64];
			std::snprintf(buf, sizeof(buf), " (%.1fs)", elapsed);
			genBtnText += buf;
			genTheme.ButtonBg = Alpha(theme.ActiveBg, 0.5f);
		}

		if (Wui::Button(ctx, Wui::HashId("model.lod.autogen_btn"), genBtnRect, genBtnText, genTheme))
		{
			if (!m_AsyncGenRunning && !m_AsyncSaveRunning)
			{
				if (!EnsureFullModelDataLoaded())
				{
					m_LODStatusMessage = "Error: model data is not ready or contains no valid vertices";
					m_LODStatusIsError = true;
					host.Notify(m_LODStatusMessage);
				}
				else
				{
					std::vector<LODLevelConfig> configs;
					for (size_t i = 0; i < m_LODConfigs.size(); ++i)
					{
						LODLevelConfig cfg;
						cfg.Level = static_cast<uint8_t>(i + 1);
						cfg.TargetRatio = m_LODConfigs[i].Ratio;
						cfg.Distance = m_LODConfigs[i].Distance;
						configs.push_back(cfg);
					}

					Asset::WModelData sourceCopy = m_Data;
					std::string sourcePath = m_LogicalPath;
					m_AsyncGenStartTime = std::chrono::high_resolution_clock::now();
					m_AsyncGenRunning = true;
					m_AsyncGenFuture = std::async(std::launch::async, [sourceCopy = std::move(sourceCopy), configs, sourcePath]() -> AsyncLODGenResult {
						AsyncLODGenResult result;
						std::string genError;
						result.Success = MeshLODGenerator::GenerateLODs(sourceCopy, configs, result.Assets, &genError);
						result.Error = genError;
						if (result.Success)
						{
							std::filesystem::path p(sourcePath);
							std::filesystem::path parentDir = p.parent_path();
							std::string stem = p.stem().string();
							for (auto& gen : result.Assets)
							{
								std::string filename = stem + "_LOD" + std::to_string(gen.Level) + ".wmodel";
								std::filesystem::path lodPath = parentDir.empty() ? std::filesystem::path(filename) : (parentDir / filename);
								gen.RelativePath = lodPath.generic_string();
							}
						}
						return result;
					});
					m_LODStatusMessage = Wui::Tr("panel.model.lod.notify.gen_started", "Background QEM decimation task started...");
					m_LODStatusIsError = false;
					host.Notify(m_LODStatusMessage);
				}
			}
		}
		Wui::Tooltip(ctx, genBtnRect, Wui::Tr("panel.model.lod.btn_autogen_tip", "QEM decimation levels 1-8; UI target 60+ FPS"));

		const Wui::WuiRect saveBtnRect { x + actionBtnW + 8.0f, y, actionBtnW, actionBtnH };
		std::string saveBtnText = Wui::Tr("panel.model.lod.btn_save_files", "Save LOD Files")
			+ " (" + std::to_string(m_LODConfigs.size()) + ")";
		auto saveTheme = theme;
		if (m_AsyncSaveRunning)
		{
			const auto now = std::chrono::high_resolution_clock::now();
			const double elapsed = std::chrono::duration<double>(now - m_AsyncSaveStartTime).count();
			char buf[64];
			std::snprintf(buf, sizeof(buf), " (%.1fs)", elapsed);
			saveBtnText += buf;
			saveTheme.ButtonBg = Alpha(theme.ButtonBg, 0.5f);
		}

		if (Wui::Button(ctx, Wui::HashId("model.lod.save_files_btn"), saveBtnRect, saveBtnText, saveTheme))
		{
			if (!m_AsyncSaveRunning && !m_AsyncGenRunning)
			{
				std::vector<LODLevelConfig> configs;
				for (size_t i = 0; i < m_LODConfigs.size(); ++i)
				{
					LODLevelConfig cfg;
					cfg.Level = static_cast<uint8_t>(i + 1);
					cfg.TargetRatio = m_LODConfigs[i].Ratio;
					cfg.Distance = m_LODConfigs[i].Distance;
					configs.push_back(cfg);
				}

				std::string logicalPath = m_LogicalPath;
				m_AsyncSaveStartTime = std::chrono::high_resolution_clock::now();
				m_AsyncSaveRunning = true;
				m_AsyncSaveFuture = std::async(std::launch::async, [logicalPath, configs]() -> AsyncLODSaveResult {
					AsyncLODSaveResult result;
					std::vector<GeneratedLODAsset> savedAssets;
					std::string saveErr;
					result.Success = MeshLODGenerator::GenerateAndSaveLODFiles(logicalPath, configs, savedAssets, &saveErr);
					result.Error = saveErr;
					if (result.Success)
					{
						for (const auto& a : savedAssets)
							result.SavedPaths.push_back(a.RelativePath);
					}
					return result;
				});
				m_LODStatusMessage = Wui::Tr("panel.model.lod.notify.save_started", "Background LOD asset save task started...");
				m_LODStatusIsError = false;
				host.Notify(m_LODStatusMessage);
			}
		}
		Wui::Tooltip(ctx, saveBtnRect, Wui::Tr("panel.model.lod.btn_save_files_tip",
			"Save all decimation levels to standalone asset files (<ModelStem>_LOD1.wmodel ~ <ModelStem>_LODN.wmodel)."));
		y += actionBtnH + 16.0f;

		if (!m_GeneratedLODs.empty())
		{
			Wui::SectionHeader(ctx, { x, y, width, 18.0f },
				Wui::Tr("panel.model.lod.details_section", "Generated LOD Details"), theme.Accent, theme);
			y += 24.0f;

			const float rowH = 22.0f;
			for (const auto& gen : m_GeneratedLODs)
			{
				const Wui::WuiRect rowRect { x, y, width, rowH };
				Wui::PanelBackground(ctx, rowRect, theme.CardBg, 3.0f);
				char rowText[256];
				std::snprintf(rowText, sizeof(rowText), "LOD %u: %u (%.1f%%) -> %s",
					gen.Level, gen.TriangleCount, gen.ActualRatio * 100.0f, gen.RelativePath.c_str());
				Wui::Label(ctx, { rowRect.X + 4.0f, rowRect.Y + 3.0f }, rowText, theme.Text, theme.FontSizeSmall);
				y += rowH + 4.0f;
			}
			y += 8.0f;
		}

		y += 24.0f;
		return y - rect.Y;
	}
	float ModelPreviewPanel::DrawTabCollision(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		const float x = rect.X;
		const float width = rect.W;
		float y = rect.Y + 4.0f;

		if (!m_DataValid || LowerExtension(std::filesystem::u8path(m_LogicalPath)) != ".wmodel")
		{
			Wui::Label(ctx, { x, y }, Wui::Tr("panel.model.overview.no_mesh", "No model loaded."), theme.TextMuted, theme.FontSizeBody);
			return 24.0f;
		}

		const auto previousOptions = std::make_tuple(m_SelectedCollisionType, m_SelectedCollisionProfile,
			m_BakeHullCount, m_BakeConcavityThreshold, m_BakeMaxVerticesPerHull);
		if (!m_CollisionStatusMessage.empty())
		{
			const Wui::WuiRect bannerRect { x, y, width, 26.0f };
			const Wui::WuiColor bgCol = m_CollisionStatusIsError
				? Wui::WuiColor{ 0.28f, 0.08f, 0.08f, 0.90f }
				: Wui::WuiColor{ 0.08f, 0.25f, 0.12f, 0.90f };
			const Wui::WuiColor borderCol = m_CollisionStatusIsError
				? theme.Danger
				: theme.Success;
			Wui::PanelBackground(ctx, bannerRect, bgCol, 4.0f);
			Wui::HighlightOutline(ctx, bannerRect, borderCol, 4.0f, 1.0f);
			Wui::Label(ctx, { bannerRect.X + 8.0f, bannerRect.Y + 5.0f }, m_CollisionStatusMessage, borderCol, theme.FontSizeSmall);
			y += 32.0f;
		}

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.col.section_stats", "Collision Statistics"), theme.Accent, theme);
		y += 24.0f;

		const float colGap = 8.0f;
		const bool narrow = width < 440.0f;
		const float cardH = 48.0f;
		const float colW = narrow
			? std::max(60.0f, (width - colGap) * 0.5f)
			: std::max(60.0f, (width - colGap * 3.0f) * 0.25f);

		auto drawStatCard = [&](float cx, float cy, const std::string& label, const std::string& term, const std::string& val, const Wui::WuiColor& valCol)
		{
			const Wui::WuiRect cRect { cx, cy, colW, cardH };
			Wui::PanelBackground(ctx, cRect, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, cRect, theme.Border, 4.0f, 1.0f);
			Wui::LabelWithTerm(ctx, { cRect.X + 8.0f, cRect.Y + 6.0f }, label, term, theme.TextMuted, theme.FontSizeCaption, theme, colW - 16.0f);
			Wui::Label(ctx, { cRect.X + 8.0f, cRect.Y + 22.0f }, val, valCol, theme.FontSizeHeading);
		};

		uint32_t totalVertices = 0;
		for (const auto& h : m_CollisionHulls)
			totalVertices += static_cast<uint32_t>(h.Vertices.size());

		char bakeTimeBuf[32];
		std::snprintf(bakeTimeBuf, sizeof(bakeTimeBuf), "%.2f ms", m_CollisionBakeTimeMs);

		const std::string lblHulls = Wui::Tr("panel.model.col.convex_hulls", "Convex Hulls");
		const std::string lblVerts = Wui::Tr("panel.model.col.total_vertices", "Total Vertices");
		const std::string lblBake = Wui::Tr("panel.model.col.bake_time", "Bake Time");
		const std::string lblProf = Wui::Tr("panel.model.col.profile", "Profile");

		if (!narrow)
		{
			drawStatCard(x, y, lblHulls, "Convex Hulls", std::to_string(m_CollisionHulls.size()),
				m_CollisionHulls.empty() ? theme.Text : theme.Success);
			drawStatCard(x + (colW + colGap), y, lblVerts, "Total Vertices", std::to_string(totalVertices), theme.Text);
			drawStatCard(x + (colW + colGap) * 2.0f, y, lblBake, "Bake Time", bakeTimeBuf, theme.Accent);
			drawStatCard(x + (colW + colGap) * 3.0f, y, lblProf, "Profile", m_SelectedCollisionProfile, theme.Text);
			y += cardH + 16.0f;
		}
		else
		{
			drawStatCard(x, y, lblHulls, "Convex Hulls", std::to_string(m_CollisionHulls.size()),
				m_CollisionHulls.empty() ? theme.Text : theme.Success);
			drawStatCard(x + colW + colGap, y, lblVerts, "Total Vertices", std::to_string(totalVertices), theme.Text);
			y += cardH + 6.0f;
			drawStatCard(x, y, lblBake, "Bake Time", bakeTimeBuf, theme.Accent);
			drawStatCard(x + colW + colGap, y, lblProf, "Profile", m_SelectedCollisionProfile, theme.Text);
			y += cardH + 16.0f;
		}

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.col.section_type", "Collision Type"), theme.Accent, theme);
		y += 24.0f;

		const float segGap = 4.0f;
		const float segBtnW = (width - segGap * 2.0f) / 3.0f;
		auto drawTypeSegment = [&](uint8_t type, const std::string& label, const std::string& tip, float bx)
		{
			const Wui::WuiRect btnR { bx, y, segBtnW, 24.0f };
			const bool isSel = (m_SelectedCollisionType == type);
			if (isSel)
				Wui::PanelBackground(ctx, btnR, Alpha(theme.Accent, 0.28f), 4.0f);
			else
				Wui::PanelBackground(ctx, btnR, theme.CardBg, 4.0f);

			if (Wui::Button(ctx, Wui::HashId(("model.col.type_" + std::to_string(type)).c_str()), btnR, label, theme))
			{
				m_SelectedCollisionType = type;
			}
			if (isSel)
				Wui::HighlightOutline(ctx, btnR, theme.Accent, 4.0f, 1.5f);
			else
				Wui::HighlightOutline(ctx, btnR, theme.Border, 4.0f, 1.0f);
			Wui::Tooltip(ctx, btnR, tip);
		};
		drawTypeSegment(0, Wui::Tr("panel.model.col.type_none", "None"),
			Wui::Tr("panel.model.col.type_none.tip", "None: Do not generate physical collision for this model."), x);
		drawTypeSegment(1, Wui::Tr("panel.model.col.type_auto", "Auto Convex"),
			Wui::Tr("panel.model.col.type_auto.tip", "Auto Convex: Automatically perform voxel-based convex decomposition on 3D mesh."), x + segBtnW + segGap);
		drawTypeSegment(2, Wui::Tr("panel.model.col.type_box", "Bounding Box"),
			Wui::Tr("panel.model.col.type_box.tip", "Bounding Box: Generate a single bounding box (AABB) convex hull."), x + (segBtnW + segGap) * 2.0f);
		y += 32.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.col.section_channels", "Collision Channels & Presets"), theme.Accent, theme);
		y += 24.0f;

		const auto& channelConfig = World::PhysicsSettings::GetChannels();
		const auto& registeredProfiles = channelConfig.Profiles.empty()
			? World::Asset::CollisionChannelConfig::Default().Profiles
			: channelConfig.Profiles;

		std::vector<std::string> objectChannelLabels;
		std::vector<uint8_t> objectChannelIndices;
		for (uint8_t ch = 0; ch < World::Asset::CollisionChannelConfig::kTraceChannelStart; ++ch)
		{
			const std::string_view chName = channelConfig.GetChannelName(ch);
			if (!chName.empty())
			{
				objectChannelIndices.push_back(ch);
				objectChannelLabels.push_back("#" + std::to_string(ch) + " " + std::string(chName));
			}
		}
		if (objectChannelLabels.empty())
		{
			objectChannelIndices.push_back(0);
			objectChannelLabels.push_back("#0 Default");
		}

		int curChannelIdx = 0;
		for (size_t i = 0; i < objectChannelIndices.size(); ++i)
		{
			if (objectChannelIndices[i] == m_SelectedCollisionChannel)
			{
				curChannelIdx = static_cast<int>(i);
				break;
			}
		}

		const float labelW = std::clamp(width * 0.42f, 130.0f, 160.0f);
		const float fieldW = std::max(60.0f, width - labelW);
		Wui::LabelWithTerm(ctx, { x, y + 3.0f },
			Wui::Tr("panel.model.col.obj_channel", "Object Channel:"), "Object Channel", theme.Text, theme.FontSizeSmall, theme, labelW - 6.0f);

		if (Wui::Combo(ctx, Wui::HashId("model.col.channel_combo"), { x + labelW, y, fieldW, 24.0f },
			"", objectChannelLabels, curChannelIdx, theme))
		{
			if (curChannelIdx >= 0 && curChannelIdx < static_cast<int>(objectChannelIndices.size()))
			{
				m_SelectedCollisionChannel = objectChannelIndices[curChannelIdx];
				const auto* p = World::PhysicsSettings::FindProfile(m_SelectedCollisionProfile);
				if (!p || p->ObjectType != m_SelectedCollisionChannel)
				{
					bool found = false;
					for (const auto& prof : registeredProfiles)
					{
						if (prof.ObjectType == m_SelectedCollisionChannel)
						{
							m_SelectedCollisionProfile = prof.Name;
							found = true;
							break;
						}
					}
					if (!found)
						m_SelectedCollisionProfile = "Default";
				}
			}
		}
		Wui::Tooltip(ctx, { x + labelW, y, fieldW, 24.0f },
			Wui::Tr("panel.model.col.obj_channel.tip", "Select the physics collision channel category for this model (Project Settings > Collision > Object Channels)"));
		y += 28.0f;

		std::vector<std::string> profileNames;
		profileNames.reserve(registeredProfiles.size() + 1);
		for (const auto& p : registeredProfiles)
			profileNames.push_back(p.Name);
		if (std::find(profileNames.begin(), profileNames.end(), "Default") == profileNames.end())
			profileNames.insert(profileNames.begin(), "Default");

		int curProfileIdx = 0;
		for (size_t i = 0; i < profileNames.size(); ++i)
		{
			if (profileNames[i] == m_SelectedCollisionProfile)
			{
				curProfileIdx = static_cast<int>(i);
				break;
			}
		}

		Wui::LabelWithTerm(ctx, { x, y + 3.0f },
			Wui::Tr("panel.model.col.preset_profile", "Preset Profile:"), "Profile", theme.Text, theme.FontSizeSmall, theme, labelW - 6.0f);

		if (Wui::Combo(ctx, Wui::HashId("model.col.profile_combo"), { x + labelW, y, fieldW, 24.0f },
			"", profileNames, curProfileIdx, theme))
		{
			if (curProfileIdx >= 0 && curProfileIdx < static_cast<int>(profileNames.size()))
			{
				m_SelectedCollisionProfile = profileNames[curProfileIdx];
				const auto* p = World::PhysicsSettings::FindProfile(m_SelectedCollisionProfile);
				if (p)
					m_SelectedCollisionChannel = p->ObjectType;
			}
		}
		Wui::Tooltip(ctx, { x + labelW, y, fieldW, 24.0f },
			Wui::Tr("panel.model.col.preset_profile.tip", "Select the physics channel response preset (kept in sync with Project Settings profiles)"));
		y += 28.0f;

		const World::Asset::CollisionProfile* selectedProf = World::PhysicsSettings::FindProfile(m_SelectedCollisionProfile);

		const float padX = 8.0f;
		const float padY = 8.0f;
		const float innerW = std::max(60.0f, width - padX * 2.0f);

		const std::string selChName = std::string(channelConfig.GetChannelName(m_SelectedCollisionChannel));
		char line1Buf[192];
		std::snprintf(line1Buf, sizeof(line1Buf), "Object Channel: #%u %s  |  Preset: %s",
			static_cast<unsigned>(m_SelectedCollisionChannel),
			selChName.empty() ? "Default" : selChName.c_str(),
			m_SelectedCollisionProfile.c_str());

		struct ChannelTag {
			std::string Tag;
			std::string Name;
			Wui::WuiColor Color;
		};
		std::vector<ChannelTag> channelTags;
		for (size_t c = 0; c < objectChannelIndices.size() && channelTags.size() < 6; ++c)
		{
			const uint8_t otherCh = objectChannelIndices[c];
			if (otherCh == m_SelectedCollisionChannel) continue;
			const auto resp = selectedProf
				? selectedProf->Responses.GetResponse(otherCh)
				: channelConfig.EvaluateInteraction(m_SelectedCollisionChannel, otherCh);
			const char* tag = (resp == World::Asset::CollisionResponse::Block) ? "[B]"
				: (resp == World::Asset::CollisionResponse::Overlap ? "[O]" : "[-]");
			const Wui::WuiColor col = (resp == World::Asset::CollisionResponse::Block) ? theme.Danger
				: (resp == World::Asset::CollisionResponse::Overlap ? theme.Warning : theme.TextMuted);
			const std::string_view otherName = channelConfig.GetChannelName(otherCh);
			channelTags.push_back({ tag, std::string(otherName), col });
		}

		std::string matrixTitle = Wui::Tr("panel.model.col.matrix_preview", "Project settings matrix interaction: ");

		std::string ruleSummary;
		if (m_SelectedCollisionProfile == "BlockAll")
			ruleSummary = Wui::Tr("panel.model.col.prof_blockall", "BlockAll: Block all physical actors and query channels.");
		else if (m_SelectedCollisionProfile == "OverlapAll")
			ruleSummary = Wui::Tr("panel.model.col.prof_overlapall", "OverlapAll: Trigger overlap events on all channels without blocking motion.");
		else if (m_SelectedCollisionProfile == "NoCollision")
			ruleSummary = Wui::Tr("panel.model.col.prof_nocollision", "NoCollision: Completely ignore all physics and collision queries.");
		else if (m_SelectedCollisionProfile == "Pawn")
			ruleSummary = Wui::Tr("panel.model.col.prof_pawn", "Pawn: Block world and entities, overlap triggers and foliage, ignore camera.");
		else if (m_SelectedCollisionProfile == "Glass")
			ruleSummary = Wui::Tr("panel.model.col.prof_glass", "Glass: Block physical objects, allow line-of-sight and Visibility queries to pass.");
		else if (m_SelectedCollisionProfile == "InvisibleWall")
			ruleSummary = Wui::Tr("panel.model.col.prof_invisiblewall", "InvisibleWall: Block Pawn and Vehicle actors only, pass through other channels.");
		else if (m_SelectedCollisionProfile == "TriggerOnly")
			ruleSummary = Wui::Tr("panel.model.col.prof_triggeronly", "TriggerOnly: Overlap with Pawn and Vehicle actors only, no blocking.");
		else
			ruleSummary = Wui::Tr("panel.model.col.prof_default", "Apply per-channel physics responses from the Project Settings collision matrix.");

		// Calculate total card height
		const float tagRowH = 18.0f;
		const float tagGap = 6.0f;
		float simTagX = 0.0f;
		float simTagH = channelTags.empty() ? 0.0f : tagRowH;
		for (const auto& tagItem : channelTags)
		{
			const std::string text = tagItem.Tag + " " + tagItem.Name;
			const float pillW = ctx.MeasureTextWidth(text, theme.FontSizeCaption) + 8.0f;
			if (simTagX > 0.0f && simTagX + pillW > innerW)
			{
				simTagX = 0.0f;
				simTagH += tagRowH + 4.0f;
			}
			simTagX += pillW + tagGap;
		}

		const float summaryH = Wui::MeasureWrappedTextHeight(ruleSummary, innerW, theme.FontSizeCaption);
		const float descCardH = padY + 18.0f + 6.0f + 16.0f + 4.0f + simTagH + 8.0f + summaryH + padY;

		const Wui::WuiRect descRect { x, y, width, descCardH };
		Wui::PanelBackground(ctx, descRect, Alpha(theme.Border, 0.20f), 4.0f);
		Wui::HighlightOutline(ctx, descRect, Alpha(theme.Accent, 0.35f), 4.0f, 1.0f);

		float cardCurY = y + padY;
		Wui::Label(ctx, { x + padX, cardCurY }, line1Buf, theme.Accent, theme.FontSizeSmall);
		cardCurY += 24.0f;

		Wui::Label(ctx, { x + padX, cardCurY }, matrixTitle, theme.Text, theme.FontSizeCaption);
		cardCurY += 18.0f;

		float tagX = x + padX;
		for (const auto& tagItem : channelTags)
		{
			const std::string text = tagItem.Tag + " " + tagItem.Name;
			const float textW = ctx.MeasureTextWidth(text, theme.FontSizeCaption);
			const float pillW = textW + 8.0f;
			if (tagX > x + padX && tagX + pillW > x + padX + innerW)
			{
				tagX = x + padX;
				cardCurY += tagRowH + 4.0f;
			}
			const Wui::WuiRect pillRect { tagX, cardCurY, pillW, tagRowH };
			Wui::PanelBackground(ctx, pillRect, Alpha(tagItem.Color, 0.15f), 3.0f);
			Wui::HighlightOutline(ctx, pillRect, Alpha(tagItem.Color, 0.40f), 3.0f, 1.0f);
			Wui::Label(ctx, { pillRect.X + 4.0f, pillRect.Y + 1.0f }, text, tagItem.Color, theme.FontSizeCaption);
		tagX += pillW + tagGap;
		}
		if (!channelTags.empty())
			cardCurY += tagRowH + 8.0f;

		Wui::LabelWrapped(ctx, { x + padX, cardCurY }, ruleSummary, innerW, theme.TextMuted, theme.FontSizeCaption, theme);
		y += descCardH + 10.0f;

		if (m_DataValid && !m_Data.Skins.empty())
		{
			Wui::SectionHeader(ctx, { x, y, width, 18.0f },
				Wui::Tr("panel.model.col.section_skinned", "Skinned Pose & Joint Follow"), theme.Accent, theme);
			y += 24.0f;

			const Wui::WuiRect restRect { x, y, width, 22.0f };
			Wui::Checkbox(ctx, Wui::HashId("model.col.rest_pose_chk"), restRect,
				Wui::Tr("panel.model.col.rest_pose", "Rest Pose / Bind Pose"), "Rest Pose", m_PreviewRestPose, theme);
			Wui::Tooltip(ctx, restRect, Wui::Tr("panel.model.col.rest_pose.tip",
				"When enabled, force the standard T-pose bind pose; compound hulls stay aligned with the mesh. When disabled, play skeletal animation in the viewport and let compound hull limbs follow joints."));
			y += 28.0f;

			const std::string skinTitle = Wui::Tr("panel.model.col.skin_note_title", "Skeletal mesh collision notes:");
			const std::string skinBody = Wui::Tr("panel.model.col.skin_note_body", "Rigid body simulation and ragdoll physics require bone constraint bodies in the skeleton asset.");
			const float skinInnerW = std::max(60.0f, width - 16.0f);
			const float skinBodyH = Wui::MeasureWrappedTextHeight(skinBody, skinInnerW, theme.FontSizeCaption);
			const float skinCardH = 6.0f + 16.0f + 4.0f + skinBodyH + 6.0f;
			const Wui::WuiRect skinCard { x, y, width, skinCardH };
			Wui::PanelBackground(ctx, skinCard, Alpha(theme.Accent, 0.12f), 4.0f);
			Wui::HighlightOutline(ctx, skinCard, Alpha(theme.Accent, 0.30f), 4.0f, 1.0f);
			Wui::Label(ctx, { skinCard.X + 8.0f, skinCard.Y + 6.0f }, skinTitle, theme.Accent, theme.FontSizeSmall);
			Wui::LabelWrapped(ctx, { skinCard.X + 8.0f, skinCard.Y + 24.0f }, skinBody, skinInnerW, theme.TextMuted, theme.FontSizeCaption, theme);
			y += skinCardH + 10.0f;
		}

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.col.section_decomp", "Decomposition Settings"), theme.Accent, theme);
		y += 24.0f;

		const float capsGap = 4.0f;
		const float capsW = (width - capsGap * 3.0f) * 0.25f;
		auto drawCapsulePreset = [&](const std::string& tag, uint32_t hulls, float concav, uint32_t verts, float bx, const std::string& tip)
		{
			const Wui::WuiRect cBtnR { bx, y, capsW, 24.0f };
			const bool isCur = (m_BakeHullCount == hulls && std::abs(m_BakeConcavityThreshold - concav) < 0.005f);
			if (isCur)
				Wui::PanelBackground(ctx, cBtnR, Alpha(theme.Accent, 0.25f), 12.0f);
			else
				Wui::PanelBackground(ctx, cBtnR, theme.CardBg, 12.0f);

			if (Wui::Button(ctx, Wui::HashId(("model.col.capsule_" + std::to_string(hulls)).c_str()), cBtnR, tag, theme))
			{
				m_BakeHullCount = hulls;
				m_BakeConcavityThreshold = concav;
				m_BakeMaxVerticesPerHull = verts;
				m_SelectedCollisionType = 1;
			}
			if (isCur)
				Wui::HighlightOutline(ctx, cBtnR, theme.Accent, 12.0f, 1.5f);
			else
				Wui::HighlightOutline(ctx, cBtnR, theme.Border, 12.0f, 1.0f);
			Wui::Tooltip(ctx, cBtnR, tip);
		};
		drawCapsulePreset(Wui::Tr("panel.model.col.preset_low", "Low (1)"), 1, 0.05f, 32, x,
			Wui::Tr("panel.model.col.preset_low.tip", "Low: 1 hull (QuickHull fast single hull)"));
		drawCapsulePreset(Wui::Tr("panel.model.col.preset_med", "Medium (4)"), 4, 0.05f, 32, x + (capsW + capsGap),
			Wui::Tr("panel.model.col.preset_med.tip", "Medium: 4 hulls (0.05m tolerance balance)"));
		drawCapsulePreset(Wui::Tr("panel.model.col.preset_high", "High (8)"), 8, 0.02f, 48, x + (capsW + capsGap) * 2.0f,
			Wui::Tr("panel.model.col.preset_high.tip", "High: 8 hulls (0.02m tolerance fine fit)"));
		drawCapsulePreset(Wui::Tr("panel.model.col.preset_ultra", "Ultra (16)"), 16, 0.01f, 64, x + (capsW + capsGap) * 3.0f,
			Wui::Tr("panel.model.col.preset_ultra.tip", "Ultra: 16 hulls (0.01m tolerance maximum precision)"));
		y += 30.0f;

		const float paramLabelW = std::clamp(width * 0.45f, 130.0f, 160.0f);
		const float paramFieldW = std::max(80.0f, width - paramLabelW);

		// Max Hulls
		Wui::LabelWithTerm(ctx, { x, y + 2.0f },
			Wui::Tr("panel.model.col.max_hulls", "Max Hulls:"), "Max Hulls", theme.Text, theme.FontSizeSmall, theme, paramLabelW - 6.0f);
		int64_t hc = static_cast<int64_t>(m_BakeHullCount);
		if (Wui::DragInt(ctx, Wui::HashId("model.col.hull_count"), { x + paramLabelW, y, paramFieldW, 22.0f }, hc, 1, 16, theme))
		{
			m_BakeHullCount = static_cast<uint32_t>(std::clamp(hc, int64_t(1), int64_t(16)));
		}
		Wui::Tooltip(ctx, { x + paramLabelW, y, paramFieldW, 22.0f },
			Wui::Tr("panel.model.col.max_hulls.tip", "Maximum convex hulls generated. 1 produces a fast QuickHull; >=2 uses voxel decomposition."));
		y += 26.0f;

		// Concavity Threshold
		Wui::LabelWithTerm(ctx, { x, y + 2.0f },
			Wui::Tr("panel.model.col.concavity", "Concavity Threshold (m):"), "Concavity (m)", theme.Text, theme.FontSizeSmall, theme, paramLabelW - 6.0f);
		Wui::WuiNumberStyle concavStyle;
		concavStyle.Unit = " m";
		concavStyle.Decimals = 3;
		concavStyle.ValueWidth = 64.0f;
		if (Wui::DragBarFloat(ctx, Wui::HashId("model.col.concavity"), { x + paramLabelW, y, paramFieldW, 22.0f },
			m_BakeConcavityThreshold, 0.005f, 0.5f, theme, concavStyle))
		{
			m_BakeConcavityThreshold = std::clamp(m_BakeConcavityThreshold, 0.005f, 0.5f);
		}
		Wui::Tooltip(ctx, { x + paramLabelW, y, paramFieldW, 22.0f },
			Wui::Tr("panel.model.col.concavity.tip", "Concavity tolerance (0.005m ~ 0.500m, default 0.050m). Smaller values split more finely; larger values merge more aggressively."));
		y += 26.0f;

		// Max Vertices / Hull
		Wui::LabelWithTerm(ctx, { x, y + 2.0f },
			Wui::Tr("panel.model.col.max_verts", "Max Vertices / Hull:"), "Max Verts/Hull", theme.Text, theme.FontSizeSmall, theme, paramLabelW - 6.0f);
		int64_t mv = static_cast<int64_t>(m_BakeMaxVerticesPerHull);
		if (Wui::DragInt(ctx, Wui::HashId("model.col.max_verts"), { x + paramLabelW, y, paramFieldW, 22.0f }, mv, 8, 128, theme))
		{
			m_BakeMaxVerticesPerHull = static_cast<uint32_t>(std::clamp(mv, int64_t(8), int64_t(128)));
		}
		Wui::Tooltip(ctx, { x + paramLabelW, y, paramFieldW, 22.0f },
			Wui::Tr("panel.model.col.max_verts.tip", "Maximum vertices allowed per convex hull (default 32, max 128). Larger values may increase Jolt narrowphase cost."));
		y += 32.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.col.section_viewport", "Viewport Display"), theme.Accent, theme);
		y += 24.0f;

		const float dotSize = 8.0f;
		const float dotY = y + 7.0f;
		const Wui::WuiColor dotCol = m_ShowCollisionWireframe
			? Wui::WuiColor{ 0.20f, 0.95f, 0.35f, 1.0f }
			: Wui::WuiColor{ 0.40f, 0.40f, 0.40f, 0.60f };
		Wui::PanelBackground(ctx, { x + 2.0f, dotY, dotSize, dotSize }, dotCol, 4.0f);

		const Wui::WuiRect chkRect { x + 16.0f, y, width - 16.0f, 22.0f };
		Wui::Checkbox(ctx, Wui::HashId("model.col.wire_check"), chkRect,
			Wui::Tr("panel.model.col.show_wire", "Show Convex Wireframe"), "Wireframe", m_ShowCollisionWireframe, theme);
		Wui::Tooltip(ctx, chkRect, Wui::Tr("panel.model.col.show_wire.tip", "Draw generated convex hulls as bright green wireframes in the 3D viewport."));
		y += 32.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.col.section_actions", "Actions & Baking"), theme.Accent, theme);
		y += 24.0f;

		const Wui::WuiRect genBtnRect { x, y, width, 28.0f };
		auto genTheme = theme;
		genTheme.ButtonBg = Alpha(theme.Accent, 0.32f);
		genTheme.ButtonHover = Alpha(theme.Accent, 0.48f);
		genTheme.Border = theme.Accent;
		genTheme.Text = theme.TextBright;
		if (Wui::Button(ctx, Wui::HashId("model.col.act_generate"), genBtnRect,
			Wui::Tr("panel.model.col.btn_generate", "Generate Convex Hulls"), genTheme))
		{
			std::vector<glm::vec3> positions;
			std::vector<uint32_t> indices;

			if (EnsureFullModelDataLoaded())
			{
				const bool isSkinned = !m_Data.Skins.empty();
				if (!m_Data.Nodes.empty() && !isSkinned)
				{
					std::vector<glm::mat4> nodeWorld(m_Data.Nodes.size(), glm::mat4(1.0f));
					for (size_t i = 0; i < m_Data.Nodes.size(); ++i)
					{
						const auto& node = m_Data.Nodes[i];
						const glm::mat4 local = glm::translate(glm::mat4(1.0f), node.Translation)
							* glm::mat4_cast(node.Rotation)
							* glm::scale(glm::mat4(1.0f), node.Scale);
						nodeWorld[i] = (node.Parent >= 0 && static_cast<size_t>(node.Parent) < i)
							? nodeWorld[static_cast<size_t>(node.Parent)] * local : local;
					}

					std::unordered_map<uint64_t, uint32_t> vertexRemap;
					for (size_t nodeIdx = 0; nodeIdx < m_Data.Nodes.size(); ++nodeIdx)
					{
						const int32_t meshIdx = m_Data.Nodes[nodeIdx].MeshIndex;
						if (meshIdx < 0 || static_cast<size_t>(meshIdx) >= m_Data.Meshes.size())
							continue;

						const auto& range = m_Data.Meshes[static_cast<size_t>(meshIdx)];
						const glm::mat4& xform = nodeWorld[nodeIdx];

						for (uint32_t sub = 0; sub < range.SubmeshCount; ++sub)
						{
							const uint32_t submeshIdx = range.FirstSubmesh + sub;
							if (submeshIdx >= m_Data.Submeshes.size())
								break;

							const auto& submesh = m_Data.Submeshes[submeshIdx];
							for (uint32_t k = 0; k < submesh.IndexCount; ++k)
							{
								if (submesh.IndexOffset + k >= m_Data.Indices.size())
									break;
								const uint32_t origIdx = m_Data.Indices[submesh.IndexOffset + k];
								if (origIdx >= m_Data.Vertices.size())
									continue;

								const uint64_t key = (static_cast<uint64_t>(nodeIdx) << 32) | static_cast<uint64_t>(origIdx);
								auto it = vertexRemap.find(key);
								if (it == vertexRemap.end())
								{
									const uint32_t newIdx = static_cast<uint32_t>(positions.size());
									const glm::vec3 worldPos = glm::vec3(xform * glm::vec4(m_Data.Vertices[origIdx].Position, 1.0f));
									positions.push_back(worldPos);
									vertexRemap[key] = newIdx;
									indices.push_back(newIdx);
								}
								else
								{
									indices.push_back(it->second);
								}
							}
						}
					}
				}

				if (positions.empty() && !m_Data.Vertices.empty())
				{
					positions.reserve(m_Data.Vertices.size());
					for (const auto& v : m_Data.Vertices)
						positions.push_back(v.Position);
					indices = m_Data.Indices;
				}
			}

			if (positions.empty())
			{
				m_CollisionStatusMessage = Wui::Tr("panel.model.col.invalid_geometry", "No usable geometry for collision.");
				m_CollisionStatusIsError = true;
			}
			else if (m_SelectedCollisionType == 0) // None
			{
				m_CollisionHulls.clear();
				RebuildCollisionEdgeCache();
				m_CollisionBakeTimeMs = 0.0;
				m_CollisionStatusMessage = Wui::Tr("panel.model.col.status.none", "Collision type set to None; cleared viewport hull cache.");
				m_CollisionStatusIsError = false;
			}
			else if (m_SelectedCollisionType == 2) // Bounding Box
			{
				auto t0 = std::chrono::high_resolution_clock::now();
				glm::vec3 bmin = positions[0];
				glm::vec3 bmax = positions[0];
				for (const auto& p : positions)
				{
					bmin = glm::min(bmin, p);
					bmax = glm::max(bmax, p);
				}
				ConvexHull boxHull;
				boxHull.Center = (bmin + bmax) * 0.5f;
				glm::vec3 sz = bmax - bmin;
				boxHull.Volume = sz.x * sz.y * sz.z;
				boxHull.Vertices = {
					{ bmin.x, bmin.y, bmin.z },
					{ bmax.x, bmin.y, bmin.z },
					{ bmax.x, bmin.y, bmax.z },
					{ bmin.x, bmin.y, bmax.z },
					{ bmin.x, bmax.y, bmin.z },
					{ bmax.x, bmax.y, bmin.z },
					{ bmax.x, bmax.y, bmax.z },
					{ bmin.x, bmax.y, bmax.z }
				};
				boxHull.Indices = {
					0, 2, 1,  0, 3, 2,  // Bottom
					4, 5, 6,  4, 6, 7,  // Top
					0, 1, 5,  0, 5, 4,  // Front
					2, 3, 7,  2, 7, 6,  // Back
					0, 4, 7,  0, 7, 3,  // Left
					1, 6, 5,  1, 2, 6   // Right
				};
				m_CollisionHulls = { boxHull };
				RebuildCollisionEdgeCache();
				auto t1 = std::chrono::high_resolution_clock::now();
				m_CollisionBakeTimeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
				char msBuf[32];
				std::snprintf(msBuf, sizeof(msBuf), "%.2f", m_CollisionBakeTimeMs);
				m_CollisionStatusMessage = Wui::TrFormat("panel.model.col.status.box_done",
					"Generated Bounding Box (AABB) hull ({ms} ms)", { { "ms", msBuf } });
				m_CollisionStatusIsError = false;
			}
			else // Auto Convex (type 1)
			{
				auto t0 = std::chrono::high_resolution_clock::now();
				std::vector<ConvexHull> hulls;
				ConvexDecomposer::Decompose(positions, indices, m_BakeHullCount, m_BakeConcavityThreshold, hulls);
				const bool generated = !hulls.empty();
				if (generated)
				{
					m_CollisionHulls = std::move(hulls);
					RebuildCollisionEdgeCache();
				}
				else
				{
					m_CollisionStatusMessage = Wui::Tr("panel.model.col.invalid_geometry", "No usable geometry for collision.");
					m_CollisionStatusIsError = true;
				}
				auto t1 = std::chrono::high_resolution_clock::now();
				m_CollisionBakeTimeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

				char msBuf[32];
				std::snprintf(msBuf, sizeof(msBuf), "%.2f", m_CollisionBakeTimeMs);
				if (generated) m_CollisionStatusMessage = Wui::TrFormat("panel.model.col.status.auto_done",
					"Auto-convex decomposition complete: generated {count} hulls ({ms} ms, max {maxv} verts/hull)",
					{
						{ "count", std::to_string(m_CollisionHulls.size()) },
						{ "ms", msBuf },
						{ "maxv", std::to_string(m_BakeMaxVerticesPerHull) }
					});
				m_CollisionStatusIsError = !generated;
			}
			if (!m_CollisionStatusIsError) ChangeModel(Collision);
		}
		Wui::Tooltip(ctx, genBtnRect, Wui::Tr("panel.model.col.btn_generate.tip", "Compute multi-hull geometry from the current parameters and preview it in the viewport."));
		y += 34.0f;

		const float actGap = 8.0f;
		if (previousOptions != std::make_tuple(m_SelectedCollisionType, m_SelectedCollisionProfile,
			m_BakeHullCount, m_BakeConcavityThreshold, m_BakeMaxVerticesPerHull)) ChangeModel(Collision);
		if (m_ModelChanges & Collision) CaptureCollision();
		const float saveBtnW = (width - actGap) * 0.70f;
		const float resetBtnW = width - actGap - saveBtnW;

		const Wui::WuiRect saveBtnRect { x, y, saveBtnW, 28.0f };
		auto saveTheme = theme;
		saveTheme.ButtonBg = Wui::WuiColor{ 0.10f, 0.35f, 0.18f, 0.95f };
		saveTheme.ButtonHover = Wui::WuiColor{ 0.14f, 0.45f, 0.24f, 0.98f };
		saveTheme.Border = theme.Success;
		saveTheme.Text = theme.TextBright;
		if (Wui::Button(ctx, Wui::HashId("model.col.act_save"), saveBtnRect,
			Wui::Tr("panel.model.col.btn_save", "Save to .wmodel"), saveTheme))
		{
			CaptureCollision();
			std::string saveErr;
			if (SaveModelEdits(Collision, saveErr))
			{
				m_CollisionStatusMessage = Wui::TrFormat("panel.model.col.status.saved",
					"Saved {count} hulls to {path} (default profile: {profile})",
					{
						{ "count", std::to_string(m_CollisionHulls.size()) },
						{ "path", ModelAssetTarget(m_LogicalPath).u8string() },
						{ "profile", m_SelectedCollisionProfile }
					});
				m_CollisionStatusIsError = false;
				host.RefreshAssetCatalog(m_LogicalPath);
			}
			else
			{
				m_CollisionStatusMessage = Wui::TrFormat("panel.model.col.status.save_failed",
					"Failed to save .wmodel collision data: {error}", { { "error", saveErr } });
				m_CollisionStatusIsError = true;
			}
		}
		Wui::Tooltip(ctx, saveBtnRect, Wui::Tr("panel.model.col.btn_save.tip",
			"Write current convex hull geometry and collision profile back to .wmodel asset file (0 hulls clears collision)."));

		const Wui::WuiRect resetBtnRect { x + saveBtnW + actGap, y, resetBtnW, 28.0f };
		auto resetTheme = theme;
		resetTheme.ButtonBg = theme.CardBg;
		resetTheme.Border = theme.Border;
		resetTheme.Text = theme.TextMuted;
		if (Wui::Button(ctx, Wui::HashId("model.col.act_reset"), resetBtnRect,
			Wui::Tr("panel.model.col.btn_reset", "Reset"), resetTheme))
		{
			m_CollisionHulls.clear();
			RebuildCollisionEdgeCache();
			m_SelectedCollisionType = 0;
			ChangeModel(Collision);
			CaptureCollision();
			if constexpr (HasCollisionMember<Asset::WModelData>::value)
			{
				m_Data.Collision.CollisionType = 0;
				m_Data.Collision.ConvexHulls.clear();
			}
			m_CollisionStatusMessage = Wui::Tr("panel.model.col.status.cleared", "Collision data cleared.");
			m_CollisionStatusIsError = false;
		}
		Wui::Tooltip(ctx, resetBtnRect, Wui::Tr("panel.model.col.btn_reset.tip", "Clear all convex hull data and reset collision type to None."));
		y += 36.0f;

		y += 16.0f;
		return y - rect.Y;
	}
	float ModelPreviewPanel::DrawTabOverview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		(void)host;
		const float x = rect.X;
		const float width = rect.W;
		float y = rect.Y + 4.0f;

		if (m_IsWPsdMode)
		{
			Wui::SectionHeader(ctx, { x, y, width, 18.0f },
				Wui::Tr("panel.model.psd.section", "Pose Space Deformer (.wpsd)"), theme.Accent, theme);
			y += 24.0f;

			const float psdPad = theme.Pad;
			const float psdGap = theme.PadSmall;
			const float psdRowH = theme.ControlHeight;
			const bool showPsdReset = (m_SelectedPsdSample >= 0) || !m_PreviewNodeEulerOffsets.empty();
			const float samplesBlockH = m_PsdData.Samples.empty()
				? (20.0f + psdGap)
				: (static_cast<float>(m_PsdData.Samples.size()) * (psdRowH + psdGap));
			const float psdCardH = psdPad * 2.0f + 5.0f * (20.0f + psdGap) + samplesBlockH
				+ (showPsdReset ? (psdRowH + psdGap) : 0.0f);
			const Wui::WuiRect psdCard { x, y, width, psdCardH };
			Wui::PanelBackground(ctx, psdCard, theme.CardBg, theme.Radius);
			Wui::HighlightOutline(ctx, psdCard, Alpha(theme.Border, 0.7f), theme.Radius, 1.0f);

			float py = y + psdPad;
			const float pInnerX = x + psdPad;
			const float pInnerW = std::max(120.0f, width - psdPad * 2.0f);

			const std::string kernelName = (m_PsdData.Kernel == RbfKernelKind::ThinPlate) ? "ThinPlate" : "Gaussian";
			char sigmaBuf[32];
			std::snprintf(sigmaBuf, sizeof(sigmaBuf), "%.1f", m_PsdData.SigmaDeg);
			const std::string psdMeta = Wui::TrFormat("panel.model.psd.meta",
				"Asset: {name}  |  Kernel: {kernel} (Sigma {sigma} deg)",
				{
					{ "name", m_PsdData.Name.empty() ? std::filesystem::path(m_LogicalPath).stem().string() : m_PsdData.Name },
					{ "kernel", kernelName },
					{ "sigma", std::string(sigmaBuf) }
				});
			Wui::Label(ctx, { pInnerX, py + 2.0f }, Wui::EllipsizeMiddleToWidth(ctx, psdMeta, pInnerW, theme.FontSizeSmall),
				theme.TextBright, theme.FontSizeSmall);
			py += 20.0f + psdGap;

			const std::string skelText = Wui::TrFormat("panel.model.psd.skeleton",
				"Skeleton: {path}", { { "path", m_PsdData.SkeletonPath.empty() ? "(none)" : m_PsdData.SkeletonPath } });
			Wui::Label(ctx, { pInnerX, py + 2.0f }, Wui::EllipsizeMiddleToWidth(ctx, skelText, pInnerW, theme.FontSizeCaption),
				theme.TextMuted, theme.FontSizeCaption);
			py += 20.0f + psdGap;

			auto joinList = [](const std::vector<std::string>& items) -> std::string
			{
				std::string out;
				for (size_t i = 0; i < items.size(); ++i)
				{
					if (i > 0) out += ", ";
					out += items[i];
				}
				return out.empty() ? "(none)" : out;
			};

			const std::string driversText = Wui::TrFormat("panel.model.psd.drivers",
				"Driver Bones ({count}): {list}",
				{ { "count", std::to_string(m_PsdData.DriverBones.size()) }, { "list", joinList(m_PsdData.DriverBones) } });
			Wui::Label(ctx, { pInnerX, py + 2.0f }, Wui::EllipsizeMiddleToWidth(ctx, driversText, pInnerW, theme.FontSizeCaption),
				theme.TextMuted, theme.FontSizeCaption);
			py += 20.0f + psdGap;

			const std::string morphsText = Wui::TrFormat("panel.model.psd.targets",
				"Target Morphs ({count}): {list}",
				{ { "count", std::to_string(m_PsdData.TargetMorphNames.size()) }, { "list", joinList(m_PsdData.TargetMorphNames) } });
			Wui::Label(ctx, { pInnerX, py + 2.0f }, Wui::EllipsizeMiddleToWidth(ctx, morphsText, pInnerW, theme.FontSizeCaption),
				theme.TextMuted, theme.FontSizeCaption);
			py += 20.0f + psdGap;

			const std::string samplesHeader = Wui::TrFormat("panel.model.psd.samples_header",
				"Pose Samples ({count}) - click to preview pose",
				{ { "count", std::to_string(m_PsdData.Samples.size()) } });
			Wui::Label(ctx, { pInnerX, py + 2.0f }, Wui::EllipsizeMiddleToWidth(ctx, samplesHeader, pInnerW, theme.FontSizeSmall),
				theme.Text, theme.FontSizeSmall);
			py += 20.0f + psdGap;

			if (m_PsdData.Samples.empty())
			{
				Wui::Label(ctx, { pInnerX, py + 2.0f },
					Wui::Tr("panel.model.psd.no_samples", "No pose samples recorded in this .wpsd asset."),
					theme.TextDisabled, theme.FontSizeCaption);
				py += 20.0f + psdGap;
			}
			else
			{
				for (size_t si = 0; si < m_PsdData.Samples.size(); ++si)
				{
					const PsdPoseSample& samp = m_PsdData.Samples[si];
					const std::string sName = samp.Name.empty() ? ("Sample #" + std::to_string(si)) : samp.Name;
					std::string wSummary;
					for (size_t wi = 0; wi < samp.MorphWeights.size(); ++wi)
					{
						char wb[16];
						std::snprintf(wb, sizeof(wb), "%.2f", samp.MorphWeights[wi]);
						if (wi > 0) wSummary += ", ";
						wSummary += wb;
					}
					const std::string btnText = wSummary.empty() ? sName : (sName + "  [" + wSummary + "]");
					const std::string sid = "model.psd.sample." + std::to_string(si);
					const Wui::WuiRect sRect { pInnerX, py, pInnerW, psdRowH };
					const bool isSelected = (m_SelectedPsdSample == static_cast<int>(si));
					if (Wui::ButtonEx(ctx, Wui::HashId(sid.c_str()), sRect,
						Wui::EllipsizeMiddleToWidth(ctx, btnText, std::max(40.0f, pInnerW - 16.0f), theme.FontSizeSmall),
						theme, true, isSelected,
						Wui::TrFormat("panel.model.psd.sample.tip",
							"Apply pose sample '{name}' driver rotations to preview RBF corrective morph deformation.",
							{ { "name", sName } })))
					{
						ApplyPsdSample(static_cast<int>(si));
					}
					py += psdRowH + psdGap;
				}
			}

			if (showPsdReset)
			{
				const Wui::WuiRect rstRect { pInnerX, py, pInnerW, psdRowH };
				if (Wui::ButtonEx(ctx, Wui::HashId("model.psd.sample.clear"), rstRect,
					Wui::Tr("panel.model.psd.clear_pose", "Clear Sample Pose"), theme, true, false,
					Wui::Tr("panel.model.psd.clear_pose.tip", "Reset preview joint twists and active sample selection back to bind pose."),
					Wui::ButtonTone::Muted))
				{
					m_SelectedPsdSample = -1;
					m_PreviewNodeEulerOffsets.clear();
					InvalidatePoseAndBoundsCache();
				}
				py += psdRowH + psdGap;
			}

			y += psdCard.H + 12.0f;
		}

		if (!m_Mesh)
		{
			Wui::Label(ctx, { x, y }, Wui::Tr("panel.model.overview.no_mesh", "No mesh loaded."), theme.TextMuted, theme.FontSizeBody);
			return (y - rect.Y) + 24.0f;
		}

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.overview.metrics", "Geometry Statistics"), theme.Accent, theme);
		y += 24.0f;

		const float colGap = 8.0f;
		const bool narrow = width < 440.0f;
		const float cardH = narrow ? 46.0f : 50.0f;
		const float colW = narrow
			? std::max(60.0f, (width - colGap) * 0.5f)
			: std::max(60.0f, (width - colGap * 3.0f) * 0.25f);

		auto drawStatCard = [&](float cx, float cy, const std::string& label, const std::string& term, const std::string& val)
		{
			const Wui::WuiRect cRect { cx, cy, colW, cardH };
			Wui::PanelBackground(ctx, cRect, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, cRect, Alpha(theme.Border, 0.6f), 4.0f, 1.0f);
			Wui::LabelWithTerm(ctx, { cx + 8.0f, cy + 6.0f }, label, term, theme.TextMuted, theme.FontSizeCaption, theme, colW - 16.0f);
			Wui::Label(ctx, { cx + 8.0f, cy + 24.0f }, val, theme.TextBright, theme.FontSizeTitle);
		};

		const std::string lblNodes = Wui::Tr("panel.model.overview.nodes", "Nodes");
		const std::string lblSubmeshes = Wui::Tr("panel.model.overview.submeshes", "Submeshes");
		const std::string lblVertices = Wui::Tr("panel.model.overview.vertices", "Vertices");
		const std::string lblTriangles = Wui::Tr("panel.model.overview.triangles", "Triangles");

		if (!narrow)
		{
			drawStatCard(x, y, lblNodes, "Nodes", std::to_string(m_Mesh->GetNodes().size()));
			drawStatCard(x + (colW + colGap), y, lblSubmeshes, "Submeshes", std::to_string(m_Mesh->GetSubmeshes().size()));
			drawStatCard(x + (colW + colGap) * 2.0f, y, lblVertices, "Vertices", FormatNumber(m_Mesh->GetVertexCount()));
			drawStatCard(x + (colW + colGap) * 3.0f, y, lblTriangles, "Triangles", FormatNumber(m_Mesh->GetIndexCount() / 3));
			y += cardH + 14.0f;
		}
		else
		{
			drawStatCard(x, y, lblNodes, "Nodes", std::to_string(m_Mesh->GetNodes().size()));
			drawStatCard(x + colW + colGap, y, lblSubmeshes, "Submeshes", std::to_string(m_Mesh->GetSubmeshes().size()));
			y += cardH + 6.0f;
			drawStatCard(x, y, lblVertices, "Vertices", FormatNumber(m_Mesh->GetVertexCount()));
			drawStatCard(x + colW + colGap, y, lblTriangles, "Triangles", FormatNumber(m_Mesh->GetIndexCount() / 3));
			y += cardH + 14.0f;
		}

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.overview.bounds", "Bounding Box & Dimensions"), theme.Accent, theme);
		y += 24.0f;

		const MeshBounds bounds = ComputeWorldBounds();
		const glm::vec3 extents = bounds.GetExtents() * 2.0f;
		const glm::vec3 center = bounds.GetCenter();

		const Wui::WuiRect bboxCard { x, y, width, 76.0f };
		Wui::PanelBackground(ctx, bboxCard, theme.CardBg, 4.0f);
		Wui::HighlightOutline(ctx, bboxCard, Alpha(theme.Border, 0.6f), 4.0f, 1.0f);

		char sizeBuf[128];
		std::snprintf(sizeBuf, sizeof(sizeBuf), "%s: %.2f m x %.2f m x %.2f m",
			Wui::Tr("panel.model.overview.size_label", "Size (W x H x D)").c_str(),
			extents.x, extents.y, extents.z);
		Wui::Label(ctx, { x + 10.0f, y + 8.0f }, sizeBuf, theme.Text, theme.FontSizeBody);

		char minMaxBuf[192];
		std::snprintf(minMaxBuf, sizeof(minMaxBuf), "%s: (%.2f, %.2f, %.2f)   %s: (%.2f, %.2f, %.2f)",
			Wui::Tr("panel.model.overview.min_label", "Min").c_str(), bounds.Min.x, bounds.Min.y, bounds.Min.z,
			Wui::Tr("panel.model.overview.max_label", "Max").c_str(), bounds.Max.x, bounds.Max.y, bounds.Max.z);
		Wui::Label(ctx, { x + 10.0f, y + 30.0f }, minMaxBuf, theme.TextMuted, theme.FontSizeCaption);

		char centerBuf[128];
		std::snprintf(centerBuf, sizeof(centerBuf), "%s: (%.2f, %.2f, %.2f)",
			Wui::Tr("panel.model.overview.center_label", "Center").c_str(), center.x, center.y, center.z);
		Wui::Label(ctx, { x + 10.0f, y + 50.0f }, centerBuf, theme.TextDisabled, theme.FontSizeCaption);

		y += bboxCard.H + 14.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.overview.source", "Source & Rig Details"), theme.Accent, theme);
		y += 24.0f;

		const Wui::WuiRect srcCard { x, y, width, 72.0f };
		Wui::PanelBackground(ctx, srcCard, theme.CardBg, 4.0f);
		Wui::HighlightOutline(ctx, srcCard, Alpha(theme.Border, 0.6f), 4.0f, 1.0f);

		const std::string srcText = m_SourceLogical.empty()
			? Wui::Tr("panel.model.overview.no_source", "No glTF/GLB import source found (standalone .wmodel)")
			: (Wui::Tr("panel.model.overview.source_label", "Source: ") + m_SourceLogical
				+ (m_SourceExists ? Wui::Tr("panel.model.overview.source_exists", " [Exists]")
				                  : Wui::Tr("panel.model.overview.source_missing", " [Missing on disk]")));
		Wui::Label(ctx, { x + 10.0f, y + 8.0f }, srcText, m_SourceExists ? theme.Text : theme.Warning,
			theme.FontSizeSmall);

		const bool isSkinned = m_Mesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned;
		std::string rigText = isSkinned
			? Wui::Tr("panel.model.overview.layout_skinned", "Vertex Layout: Skinned (64B/vtx)  |  ")
			: Wui::Tr("panel.model.overview.layout_static", "Vertex Layout: Static (32B/vtx)  |  ");
		if (m_DataValid && !m_Data.Skins.empty())
		{
			rigText += Wui::TrFormat("panel.model.overview.rig_info",
				"Skins: {skins}  Joints: {joints}  Clips: {clips}",
				{
					{ "skins", std::to_string(m_Data.Skins.size()) },
					{ "joints", std::to_string(m_Data.Skins[0].JointNodes.size()) },
					{ "clips", std::to_string(m_Data.Animations.size()) }
				});
		}
		else
		{
			rigText += Wui::Tr("panel.model.overview.static_model", "Static model (no skin or animation blocks)");
		}
		Wui::Label(ctx, { x + 10.0f, y + 30.0f }, rigText, theme.TextMuted, theme.FontSizeCaption);

		if (!m_Status.empty())
			Wui::Label(ctx, { x + 10.0f, y + 50.0f }, m_Status, m_StatusIsError ? theme.Danger : theme.TextDisabled,
				theme.FontSizeCaption);

		y += srcCard.H + 12.0f;

		// Extended geometry / skinning / morph target live preview controls
		const uint32_t morphCount = m_Mesh->GetMorphTargetCount();
		if (m_PreviewMorphWeights.size() != morphCount)
			m_PreviewMorphWeights = m_Mesh->GetDefaultMorphWeights();
		const uint32_t shownMorphs = std::min<uint32_t>(morphCount, 8u);
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		Wui::SectionHeader(ctx, { x, y, width, 20.0f },
			Wui::Tr("panel.model.preview.ext_section", "Vertex Streams & Deformation"), theme.Text, theme);
		y += 24.0f;

		const bool hasPoseRig = isSkinned && m_DataValid && !m_Data.Nodes.empty();
		const bool hasValidSelectedNode = hasPoseRig && m_SelectedNode >= 0
			&& static_cast<size_t>(m_SelectedNode) < m_Data.Nodes.size();
		const bool showPoseResetRow = hasValidSelectedNode || (hasPoseRig && !m_PreviewNodeEulerOffsets.empty());
		const float poseControlsH = hasPoseRig
			? ((rowH + gap)
				+ (hasValidSelectedNode ? (20.0f + gap + 3.0f * (rowH + gap)) : 0.0f)
				+ (showPoseResetRow ? (rowH + gap) : 0.0f))
			: 0.0f;
		const float extCardH = pad * 2.0f + 20.0f + gap
			+ (isSkinned ? (rowH + gap) : 0.0f)
			+ poseControlsH
			+ static_cast<float>(shownMorphs) * (rowH + gap);
		const Wui::WuiRect extCard { x, y, width, extCardH };
		Wui::PanelBackground(ctx, extCard, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, extCard, theme.Border, theme.Radius, 1.0f);

		float ey = y + pad;
		const float innerX = x + pad;
		const float innerW = std::max(120.0f, width - pad * 2.0f);

		std::string streams = "MikkTSpace";
		if (m_DataValid && (m_Data.HasUv1 || !m_Data.TexCoords1.empty())) streams += " + UV1";
		if (m_DataValid && (m_Data.HasColors || !m_Data.Colors.empty())) streams += " + Color";
		if (m_Mesh->HasSkin8()) streams += " + 8-Bone";
		const std::string extSummary = Wui::TrFormat("panel.model.preview.streams",
			"Streams: {streams}  |  Morph Targets: {count}",
			{ { "streams", streams }, { "count", std::to_string(morphCount) } });
		Wui::Label(ctx, { innerX, ey + 2.0f },
			Wui::EllipsizeMiddleToWidth(ctx, extSummary, innerW, theme.FontSizeSmall),
			theme.TextMuted, theme.FontSizeSmall);
		ey += 20.0f + gap;

		if (isSkinned)
		{
			const float skinLblW = std::clamp(innerW * 0.34f, 80.0f, 120.0f);
			const float skinFieldW = std::max(80.0f, innerW - skinLblW - gap);
			Wui::Label(ctx, { innerX, ey + (rowH - theme.FontSizeSmall) * 0.5f },
				Wui::Tr("panel.model.preview.skinning_mode", "Skinning"), theme.TextMuted, theme.FontSizeSmall);
			const Wui::WuiRect segRect { innerX + skinLblW + gap, ey, skinFieldW, rowH };
			int skinModeIdx = (m_PreviewSkinningMode == 1) ? 1 : 0;
			const std::vector<std::string> skinOpts = {
				Wui::Tr("panel.model.preview.skin_lbs", "LBS"),
				Wui::Tr("panel.model.preview.skin_dqs", "DQS")
			};
			if (Wui::Segmented(ctx, Wui::HashId("model.preview.skin.mode"), segRect, skinOpts, skinModeIdx, theme))
				m_PreviewSkinningMode = static_cast<uint8_t>(skinModeIdx);
			Wui::Tooltip(ctx, segRect, Wui::Tr("panel.model.preview.skin_mode.tip",
				"Preview GPU skinning algorithm: LBS (Linear Blend) vs DQS (Dual Quaternion volume-preserving). Default: LBS."));
			ey += rowH + gap;

			if (hasPoseRig)
			{
				Wui::Label(ctx, { innerX, ey + (rowH - theme.FontSizeSmall) * 0.5f },
					Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.model.preview.pose_joint", "Preview Joint"), skinLblW, theme.FontSizeSmall),
					theme.TextMuted, theme.FontSizeSmall);
				std::vector<std::string> boneOptions;
				boneOptions.reserve(m_Data.Nodes.size() + 1);
				boneOptions.push_back(Wui::Tr("panel.model.preview.no_joint_selected", "(None - Click bone in viewport)"));
				for (size_t ni = 0; ni < m_Data.Nodes.size(); ++ni)
				{
					const std::string& nName = m_Data.Nodes[ni].Name;
					std::string item = nName.empty() ? ("node_" + std::to_string(ni)) : nName;
					item += " [#" + std::to_string(ni) + "]";
					if (m_PreviewNodeEulerOffsets.find(static_cast<int32_t>(ni)) != m_PreviewNodeEulerOffsets.end())
						item += " *";
					boneOptions.push_back(std::move(item));
				}
				int boneComboIdx = hasValidSelectedNode ? (m_SelectedNode + 1) : 0;
				const int prevBoneComboIdx = boneComboIdx;
				const Wui::WuiRect boneComboRect { innerX + skinLblW + gap, ey, skinFieldW, rowH };
				if (Wui::SearchableCombo(ctx, Wui::HashId("model.preview.pose.joint"), boneComboRect,
					Wui::Tr("panel.model.preview.pose_joint", "Preview Joint"),
					boneOptions, boneComboIdx, theme) && boneComboIdx != prevBoneComboIdx)
				{
					if (boneComboIdx <= 0)
					{
						m_SelectedNode = -1;
					}
					else
					{
						const int nextIdx = boneComboIdx - 1;
						if (nextIdx >= 0 && static_cast<size_t>(nextIdx) < m_Data.Nodes.size())
						{
							m_SelectedNode = nextIdx;
							const auto& selNode = m_Data.Nodes[static_cast<size_t>(nextIdx)];
							m_SelectedNodeParent = selNode.Parent;
							m_SelectedNodeTranslation = selNode.Translation;
							m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(selNode.Rotation));
							m_SelectedNodeScale = selNode.Scale;
						}
					}
				}
				Wui::Tooltip(ctx, boneComboRect, Wui::Tr("panel.model.preview.pose_joint.tip",
					"Select a joint node for non-destructive local twist preview (syncs with clicking bones in the 3D viewport when Bones are visible)."));
				ey += rowH + gap;

				if (hasValidSelectedNode)
				{
					const auto& selNodeRef = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)];
					const std::string selJointName = selNodeRef.Name.empty()
						? ("node_" + std::to_string(m_SelectedNode))
						: selNodeRef.Name;
					const std::string twistHeader = Wui::TrFormat("panel.model.preview.twist_header",
						"Preview Twist (°): {joint}  (Non-destructive, {count} edited)",
						{
							{ "joint", selJointName },
							{ "count", std::to_string(m_PreviewNodeEulerOffsets.size()) }
						});
					Wui::Label(ctx, { innerX, ey + 2.0f },
						Wui::EllipsizeMiddleToWidth(ctx, twistHeader, innerW, theme.FontSizeSmall),
						theme.TextMuted, theme.FontSizeSmall);
					ey += 20.0f + gap;

					glm::vec3 offsetDeg { 0.0f };
					if (const auto it = m_PreviewNodeEulerOffsets.find(m_SelectedNode); it != m_PreviewNodeEulerOffsets.end())
						offsetDeg = it->second;

					Wui::WuiNumberStyle degStyle;
					degStyle.Unit = "°";
					degStyle.Decimals = 1;
					degStyle.ValueWidth = 68.0f;

					bool offsetChanged = false;
					Wui::Label(ctx, { innerX, ey + (rowH - theme.FontSizeSmall) * 0.5f },
						Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.model.preview.twist_pitch", "Pitch (X)"), skinLblW, theme.FontSizeSmall),
						theme.TextMuted, theme.FontSizeSmall);
					const Wui::WuiRect pitchRect { innerX + skinLblW + gap, ey, skinFieldW, rowH };
					offsetChanged |= Wui::DragBarFloat(ctx, Wui::HashId("model.preview.pose.pitch"), pitchRect,
						offsetDeg.x, -180.0f, 180.0f, theme, degStyle);
					Wui::Tooltip(ctx, pitchRect, Wui::Tr("panel.model.preview.twist_pitch.tip",
						"Non-destructive local Pitch (X-axis) preview rotation offset in degrees [-180..180]. Default: 0.0° (does not modify .wmodel)."));
					ey += rowH + gap;

					Wui::Label(ctx, { innerX, ey + (rowH - theme.FontSizeSmall) * 0.5f },
						Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.model.preview.twist_yaw", "Yaw (Y)"), skinLblW, theme.FontSizeSmall),
						theme.TextMuted, theme.FontSizeSmall);
					const Wui::WuiRect yawRect { innerX + skinLblW + gap, ey, skinFieldW, rowH };
					offsetChanged |= Wui::DragBarFloat(ctx, Wui::HashId("model.preview.pose.yaw"), yawRect,
						offsetDeg.y, -180.0f, 180.0f, theme, degStyle);
					Wui::Tooltip(ctx, yawRect, Wui::Tr("panel.model.preview.twist_yaw.tip",
						"Non-destructive local Yaw (Y-axis) preview rotation offset in degrees [-180..180]. Default: 0.0° (does not modify .wmodel)."));
					ey += rowH + gap;

					Wui::Label(ctx, { innerX, ey + (rowH - theme.FontSizeSmall) * 0.5f },
						Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.model.preview.twist_roll", "Roll (Z)"), skinLblW, theme.FontSizeSmall),
						theme.TextMuted, theme.FontSizeSmall);
					const Wui::WuiRect rollRect { innerX + skinLblW + gap, ey, skinFieldW, rowH };
					offsetChanged |= Wui::DragBarFloat(ctx, Wui::HashId("model.preview.pose.roll"), rollRect,
						offsetDeg.z, -180.0f, 180.0f, theme, degStyle);
					Wui::Tooltip(ctx, rollRect, Wui::Tr("panel.model.preview.twist_roll.tip",
						"Non-destructive local Roll (Z-axis) preview rotation offset in degrees [-180..180]. Default: 0.0° (does not modify .wmodel)."));
					ey += rowH + gap;

					if (offsetChanged)
					{
						offsetDeg.x = std::clamp(offsetDeg.x, -180.0f, 180.0f);
						offsetDeg.y = std::clamp(offsetDeg.y, -180.0f, 180.0f);
						offsetDeg.z = std::clamp(offsetDeg.z, -180.0f, 180.0f);
						if (std::fabs(offsetDeg.x) <= 1e-4f && std::fabs(offsetDeg.y) <= 1e-4f && std::fabs(offsetDeg.z) <= 1e-4f)
							m_PreviewNodeEulerOffsets.erase(m_SelectedNode);
						else
							m_PreviewNodeEulerOffsets[m_SelectedNode] = offsetDeg;
						m_SelectedPsdSample = -1;
						InvalidatePoseAndBoundsCache();
					}
				}

				if (showPoseResetRow)
				{
					const bool hasOffsets = !m_PreviewNodeEulerOffsets.empty();
					Wui::WuiButtonStyle resetStyle;
					resetStyle.FontSize = theme.FontSizeSmall;
					resetStyle.Disabled = !hasOffsets;
					const Wui::WuiRect resetBtnRect { innerX, ey, innerW, rowH };
					if (Wui::Button(ctx, Wui::HashId("model.preview.pose.reset"), resetBtnRect,
						Wui::Tr("panel.model.preview.reset_pose_offsets", "Reset Pose Offsets"), theme, &resetStyle) && hasOffsets)
					{
						m_SelectedPsdSample = -1;
						m_PreviewNodeEulerOffsets.clear();
						InvalidatePoseAndBoundsCache();
					}
					Wui::Tooltip(ctx, resetBtnRect, hasOffsets
						? Wui::Tr("panel.model.preview.reset_pose_offsets.tip",
							"Clear all non-destructive preview joint rotation offsets and restore the current animation or rest pose.")
						: Wui::Tr("panel.model.preview.reset_pose_offsets_disabled.tip",
							"Disabled: no preview joint rotation offsets are currently applied."));
					ey += rowH + gap;
				}
			}
		}
		if (shownMorphs > 0u)
		{
			const auto& names = m_Mesh->GetMorphTargetNames();
			const float lw = std::clamp(innerW * 0.36f, 80.0f, 128.0f);
			const float sw = std::max(60.0f, innerW - lw - gap);
			for (uint32_t mi = 0; mi < shownMorphs; ++mi)
			{
				const std::string mLbl = mi < names.size()
					? names[mi]
					: Wui::TrFormat("panel.model.preview.morph_slot", "Morph {idx}", { { "idx", std::to_string(mi) } });
				Wui::Label(ctx, { innerX, ey + (rowH - theme.FontSizeSmall) * 0.5f },
					Wui::EllipsizeMiddleToWidth(ctx, mLbl, lw, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
				const std::string sid = "model.preview.morph." + std::to_string(mi);
				const Wui::WuiRect mr { innerX + lw + gap, ey, sw, rowH };
				Wui::DragBarFloat(ctx, Wui::HashId(sid.c_str()), mr, m_PreviewMorphWeights[mi], 0.0f, 1.0f, theme);
				Wui::Tooltip(ctx, mr, Wui::Tr("panel.model.preview.morph_weight.tip", "Live preview morph target blend weight [0..1] (does not modify the .wmodel asset)."));
				ey += rowH + gap;
			}
		}
		y += extCard.H + 12.0f;
		return y - rect.Y;
	}

	bool ModelPreviewPanel::SaveMaterialSlots(const std::vector<std::string>& slots)
	{
		std::string error;
		const bool saved = SaveModelEdits(0, error, &slots);
		m_Status = saved
			? Wui::Tr("panel.model.materials.saved_ok", "Saved material slots to .wmodel") + " " + ModelAssetTarget(m_LogicalPath).u8string()
			: Wui::Tr("panel.model.materials.save_failed", "Save failed: ") + error;
		m_StatusIsError = !saved;
		return saved;
	}

	bool ModelPreviewPanel::ApplySlotChange(size_t index, const std::string& newPath, bool recordUndo)
	{
		if (!m_Mesh || index >= m_Mesh->GetMaterialSlots().size())
			return false;
		auto slots = m_Mesh->GetMaterialSlots();
		const std::string previous = slots[index];
		if (previous == newPath)
			return true;
		slots[index] = newPath;
		if (!SaveMaterialSlots(slots))
			return false;
		m_Mesh->SetMaterialSlot(index, newPath);
		if (index >= m_SlotMaterials.size())
			m_SlotMaterials.resize(index + 1);
		m_SlotMaterials[index] = newPath.empty() ? nullptr : MaterialLibrary::Get().Load(newPath);
		if (m_SlotMaterials[index])
			PrefetchMaterialTextures(m_SlotMaterials[index]);
		if (recordUndo)
		{
			m_AssetHistory.Push(Wui::Tr("panel.model.tab.materials", "Materials"), previous, newPath,
				[this, index](const std::string& expected, const std::string& replacement)
				{
					return m_Mesh && index < m_Mesh->GetMaterialSlots().size()
						&& m_Mesh->GetMaterialSlots()[index] == expected && ApplySlotChange(index, replacement, false);
				});
		}
		return true;
	}

	void ModelPreviewPanel::CreateAndAssignMaterial(size_t index)
	{
		const std::string stem = ModelStem(m_LogicalPath);
		const std::string targetPath = "materials/models/" + stem + "_slot" + std::to_string(index) + ".wmat";
		const std::filesystem::path physical = Paths::AssetRoot() / targetPath;
		std::error_code ec;
		std::filesystem::create_directories(physical.parent_path(), ec);

		if (!std::filesystem::exists(physical, ec))
		{
			Ref<Material> newMat = MaterialLibrary::Get().CreateDefault(stem + "_slot" + std::to_string(index));
			std::string saveErr;
			if (!MaterialLibrary::Get().Save(newMat, targetPath, &saveErr))
			{
				m_Status = Wui::Tr("panel.model.materials.create_failed", "Failed creating material: ") + saveErr;
				m_StatusIsError = true;
				return;
			}
		}

		ApplySlotChange(index, targetPath);
	}

	float ModelPreviewPanel::DrawTabMaterials(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		const float x = rect.X;
		const float width = rect.W;
		float y = rect.Y + 4.0f;

		if (!m_Mesh || m_Mesh->GetMaterialSlots().empty())
		{
			Wui::EmptyState(ctx, { x, y, width, 180.0f }, "MAT",
				Wui::Tr("panel.model.materials.empty_title", "No Material Slots"),
				Wui::Tr("panel.model.materials.empty_desc", "This model has no material slots defined in its geometry."),
				"", 0, theme);
			return 200.0f;
		}

		const std::vector<std::string>& slots = m_Mesh->GetMaterialSlots();
		const bool writable = LowerExtension(std::filesystem::u8path(m_LogicalPath)) == ".wmodel";
		const std::string readOnlyTip = writable ? std::string()
			: Wui::Tr("panel.model.materials.preview_only", "Open the model to change its material slots.");

		// Header & Save to .wmodel Action Button
		const float saveSlotsW = 160.0f;
		Wui::SectionHeader(ctx, { x, y, width - saveSlotsW - 8.0f, 22.0f },
			Wui::Tr("panel.model.tab.materials", "Material Slots") + " (" + std::to_string(slots.size()) + ")",
			theme.Accent, theme);

		const Wui::WuiRect saveSlotsBtn { x + width - saveSlotsW, y, saveSlotsW, 22.0f };
		if (Wui::ActionButton(ctx, Wui::HashId("model.materials.save_all"), saveSlotsBtn,
			Wui::Tr("panel.model.materials.save_slots", "Save Slots to .wmodel"), theme, writable,
			writable ? Wui::Tr("panel.model.materials.save_slots_tip", "Persist all material slot assignments directly into the .wmodel file.") : readOnlyTip, false))
			SaveMaterialSlots(slots);
		y += 28.0f;

		for (size_t index = 0; index < slots.size(); ++index)
		{
			const std::string& slot = slots[index];
			const float cardH = 116.0f;
			const Wui::WuiRect slotCard { x, y, width, cardH };
			Wui::PanelBackground(ctx, slotCard, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, slotCard, Alpha(theme.Border, 0.6f), 4.0f, 1.0f);

			// Bind directly to the live mesh. Reopening a model with the same slot count must not reuse stale values.
			char slotBadge[32];
			std::snprintf(slotBadge, sizeof(slotBadge), "SLOT #%zu", index);
			Wui::Badge(ctx, { x + 10.0f, y + 8.0f, 62.0f, 20.0f }, slotBadge, Alpha(theme.Accent, 0.20f),
				theme.Accent, theme, theme.FontSizeCaption, true, 3.0f);

			const float fieldX = x + 80.0f;
			const Wui::WuiRect fieldRect { fieldX, y + 8.0f, std::max(40.0f, x + width - 12.0f - fieldX), 24.0f };
			Editor::AssetFieldOptions options;
			options.Extensions = ".wmat";
			options.Owner = "model.slot/" + m_LogicalPath + "/" + std::to_string(index);
			options.Enabled = writable;
			options.Tooltip = writable ? Wui::Tr("panel.model.pick_mat_tip", "Select an existing .wmat material from the project catalog.") : readOnlyTip;
			std::string picked = slot;
			const std::string slotLabel = Wui::TrFormat("panel.model.materials.slot_label", "Material Slot {index}", { { "index", std::to_string(index) } });
			if (Editor::AssetReferenceField(ctx, Wui::HashId(options.Owner.c_str()), fieldRect, slotLabel, picked, options, host))
				ApplySlotChange(index, picked);

			const float actionW = std::max(40.0f, (width - 28.0f) * 0.5f);
			const Wui::WuiRect editBtnRect { x + 12.0f, y + 36.0f, actionW, 24.0f };
			const Wui::WuiRect createBtnRect { editBtnRect.X + actionW + 4.0f, editBtnRect.Y, actionW, 24.0f };
			if (Wui::ActionButton(ctx, Wui::HashId(("model.slot.open." + std::to_string(index)).c_str()), editBtnRect,
				Wui::Tr("panel.model.open_mat", "Edit Material"), theme, !slot.empty(),
				Wui::Tr("panel.model.open_mat_tip", "Open this material in the Material Editor."), false))
				host.OpenMaterialEditor(slot);
			if (Wui::ActionButton(ctx, Wui::HashId(("model.slot.create." + std::to_string(index)).c_str()), createBtnRect,
				Wui::Tr("panel.model.create_wmat", "Create .wmat"), theme, writable,
				writable ? Wui::Tr("panel.model.create_wmat_tip", "Create a new PBR material for this slot and assign it.") : readOnlyTip, false))
				CreateAndAssignMaterial(index);

			// Line 3: Material load status / albedo / normal info
			const float line3Y = y + 64.0f;
			const Ref<Material> material = (index < m_SlotMaterials.size()) ? m_SlotMaterials[index] : nullptr;
			const bool missing = material == nullptr && !slot.empty();
			Wui::Label(ctx, { x + 10.0f, line3Y },
				missing ? Wui::Tr("panel.model.materials.bad", "Material could not be loaded") : (slot.empty() ? Wui::Tr("panel.model.materials.unassigned", "Unassigned material") : Wui::Tr("panel.model.materials.loaded", "Material loaded")),
				missing ? theme.Danger : (slot.empty() ? theme.TextDisabled : theme.Success), theme.FontSizeCaption);

			if (material)
			{
				const MaterialDesc& desc = material->GetDesc();
				const float colW = std::max(0.0f, width * 0.5f - 12);
				const auto none = Wui::Tr("panel.model.materials.none", "None");
				Wui::LiteralLabel(ctx, { x + 8, line3Y + 16, colW, 18 },
					Wui::Tr("panel.model.materials.albedo_label", "Albedo: ") + (desc.AlbedoTexture.empty() ? none : desc.AlbedoTexture),
					theme.TextMuted, theme.FontSizeCaption);
				Wui::LiteralLabel(ctx, { x + width * 0.5f + 4, line3Y + 16, colW, 18 },
					Wui::Tr("panel.model.materials.normal_label", "Normal: ") + (desc.NormalTexture.empty() ? none : desc.NormalTexture),
					theme.TextMuted, theme.FontSizeCaption);
			}
			else
			{
				Wui::Label(ctx, { x + 10.0f, line3Y + 18.0f }, Wui::Tr("panel.model.materials.unavailable", "No texture inspection available."),
					theme.TextDisabled, theme.FontSizeCaption);
			}

			y += cardH + 8.0f;
		}

		return y - rect.Y;
	}

void ModelPreviewPanel::DrawNodeInspector(Wui::WuiContext& ctx, const Wui::WuiRect& bounds, const Wui::WuiTheme& theme)
	{
		if (bounds.W <= 20.0f || bounds.H <= 20.0f)
			return;
		Wui::PanelBackground(ctx, bounds, theme.CardBg, 4.0f);
		if (m_SelectedNode < 0 || static_cast<size_t>(m_SelectedNode) >= m_Data.Nodes.size())
		{
			Wui::HighlightOutline(ctx, bounds, theme.Border, 4.0f, 1.0f);
			const std::string emptyMsg = Wui::Tr("panel.model.skeleton.inspector_empty",
				"Select a skeleton node above or in the viewport to inspect & edit.");
			Wui::LabelWrapped(ctx, { bounds.X + 10.0f, bounds.Y + 10.0f }, emptyMsg,
				std::max(40.0f, bounds.W - 20.0f), theme.TextMuted, theme.FontSizeSmall, theme, 2.0f);
			Wui::WuiAccessNode emptyNode;
			emptyNode.Id = Wui::HashId("model.node.empty_hint");
			emptyNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			emptyNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			emptyNode.Kind = "text";
			emptyNode.Label = Wui::Tr("panel.model.skeleton.inspector", "Node Inspector");
			emptyNode.Value = emptyMsg;
			emptyNode.Rect = bounds;
			emptyNode.Enabled = true;
			emptyNode.Interactive = false;
			emptyNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(emptyNode);
			return;
		}

		if (!m_NodeToBone.empty() && m_NodeToBone[static_cast<size_t>(m_SelectedNode)] == -1)
		{
			Wui::LiteralLabel(ctx, bounds, Wui::Tr("panel.model.skeleton.preview_only",
				"This node belongs to the preview mesh only."), theme.TextMuted, theme.FontSizeSmall);
			return;
		}
		while (m_NodeKeys.size() < m_Data.Nodes.size()) m_NodeKeys.push_back(++m_LastNodeKey);
		const uint64_t nodeKey = m_NodeKeys[static_cast<size_t>(m_SelectedNode)];
		const auto previousBinding = ctx.SetEditBinding(Wui::HashId(m_LogicalPath.c_str()), nodeKey);
		Asset::WModelNode& node = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)];
		const auto beforeEdit = node;
		Wui::HighlightOutline(ctx, bounds, Alpha(theme.Accent, 0.70f), 4.0f, 1.0f);

		const float x = bounds.X;
		const float width = bounds.W;
		float cy = bounds.Y + 8.0f;

		const std::string headerTitle = Wui::Tr("panel.model.skeleton.inspector", "Node Inspector") + ": "
			+ (node.Name.empty() ? ("node_" + std::to_string(m_SelectedNode)) : node.Name)
			+ " [#" + std::to_string(m_SelectedNode) + "]";
		const std::string shownTitle = EllipsizeToWidthLocal(ctx, headerTitle, std::max(40.0f, width - 20.0f), theme.FontSizeSmall);
		Wui::Label(ctx, { x + 10.0f, cy }, shownTitle, theme.Accent, theme.FontSizeSmall);
		cy += 20.0f;

		const std::string keyLbl = Wui::Tr("panel.model.anim.key_selected", "Key Bone (K)");
		const std::string resetLbl = Wui::Tr("panel.model.skeleton.reset_bind", "Reset Bind");
		const std::string saveLbl = Wui::Tr("panel.model.skeleton.save_hierarchy", "Save Asset");
		Wui::WuiButtonStyle compactBtnStyle;
		compactBtnStyle.FontSize = theme.FontSizeSmall;
		compactBtnStyle.PaddingX = 6.0f;
		const float availBtnW = std::max(60.0f, width - 20.0f);
		float keyBtnW = std::ceil((ctx.MeasureTextWidth(keyLbl, theme.FontSizeSmall) + 16.0f) / 4.0f) * 4.0f;
		float resetBtnW = std::ceil((ctx.MeasureTextWidth(resetLbl, theme.FontSizeSmall) + 16.0f) / 4.0f) * 4.0f;
		float saveBtnW = std::ceil((ctx.MeasureTextWidth(saveLbl, theme.FontSizeSmall) + 16.0f) / 4.0f) * 4.0f;
		const float btnGap = 6.0f;
		const float sumBtnW = keyBtnW + resetBtnW + saveBtnW + btnGap * 2.0f;
		if (sumBtnW > availBtnW)
		{
			const float scale = (availBtnW - btnGap * 2.0f) / std::max(1.0f, keyBtnW + resetBtnW + saveBtnW);
			keyBtnW = std::floor(keyBtnW * scale);
			resetBtnW = std::floor(resetBtnW * scale);
			saveBtnW = std::max(36.0f, availBtnW - btnGap * 2.0f - keyBtnW - resetBtnW);
		}

		const Wui::WuiRect keyBtnRect { x + 10.0f, cy, keyBtnW, 20.0f };
		if (Wui::ButtonEx(ctx, Wui::HashId("model.node.key_bone"), keyBtnRect, keyLbl, theme,
			m_BoneToNode.empty() && !m_IsWPsdMode))
			RecordKeyframeForNode(static_cast<uint32_t>(m_SelectedNode), m_AnimTime);
		Wui::Tooltip(ctx, keyBtnRect, Wui::Tr("panel.model.anim.key_selected_tip", "Record keyframe for this bone at current timeline position (K)"));

		const Wui::WuiRect resetBtnRect { keyBtnRect.X + keyBtnW + btnGap, cy, resetBtnW, 20.0f };
		if (Wui::Button(ctx, Wui::HashId("model.node.reset_bind"), resetBtnRect, resetLbl, theme, &compactBtnStyle))
		{
			if (!m_Data.Skins.empty())
			{
				const auto& skin = m_Data.Skins[0];
				for (size_t j = 0; j < skin.JointNodes.size(); ++j)
				{
					if (skin.JointNodes[j] == static_cast<uint32_t>(m_SelectedNode))
					{
						if (j < skin.BindTranslations.size()) node.Translation = skin.BindTranslations[j];
						if (j < skin.BindRotations.size()) node.Rotation = skin.BindRotations[j];
						if (j < skin.BindScales.size()) node.Scale = skin.BindScales[j];
						m_SelectedNodeTranslation = node.Translation;
						m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(node.Rotation));
						m_SelectedNodeScale = node.Scale;
						InvalidatePoseAndBoundsCache();
						break;
					}
				}
			}
		}
		Wui::Tooltip(ctx, resetBtnRect, Wui::Tr("panel.model.skeleton.reset_bind_tip", "Reset translation/rotation/scale to bind pose"));

		const Wui::WuiRect saveBtnRect { resetBtnRect.X + resetBtnW + btnGap, cy, saveBtnW, 20.0f };
		if (Wui::Button(ctx, Wui::HashId("model.node.save"), saveBtnRect, saveLbl, theme, &compactBtnStyle))
		{
			const std::string curExt = LowerExtension(std::filesystem::u8path(m_LogicalPath));
			if (curExt == ".wclip")
				SaveCurrentClipToFile();
			else
			{
				std::string error;
				const bool saved = curExt == ".wskeleton" ? SaveSkeleton(error) : SaveModelEdits(Hierarchy, error);
				m_Status = saved
					? Wui::Tr("panel.model.skeleton.saved", "Skeleton saved to ") + ModelAssetTarget(m_LogicalPath).u8string()
					: Wui::Tr("panel.model.skeleton.save_failed", "Failed saving skeleton: ") + error;
				m_StatusIsError = !saved;
			}
		}
		Wui::Tooltip(ctx, saveBtnRect, saveLbl + " · " + ModelAssetTarget(m_LogicalPath).u8string());
		cy += 24.0f;

		Wui::PanelBackground(ctx, { x + 8.0f, cy, std::max(10.0f, width - 16.0f), 1.0f }, theme.Border, 0.0f);
		cy += 5.0f;

		const Wui::WuiRect bodyViewport { x + 2.0f, cy, std::max(20.0f, width - 4.0f), std::max(16.0f, bounds.Y + bounds.H - cy - 2.0f) };
		constexpr float kInspectorBodyH = 152.0f;
		const bool needBodyScroll = (bodyViewport.H + 1.0f < kInspectorBodyH);
		if (needBodyScroll)
			Wui::BeginScrollArea(ctx, bodyViewport, kInspectorBodyH, m_NodeInspectorScroll, theme, Wui::HashId("model.node.inspector_scroll"));
		else
			m_NodeInspectorScroll = 0.0f;

		const float bodyRightPad = needBodyScroll ? 10.0f : 0.0f;
		const float bodyWidth = std::max(40.0f, width - bodyRightPad);
		float rowY = bodyViewport.Y + 2.0f - m_NodeInspectorScroll;
		const float labelW = std::min(90.0f, bodyWidth * 0.25f);
		const float fieldW = std::max(40.0f, bodyWidth - labelW - 20.0f);

		Wui::Label(ctx, { x + 10.0f, rowY + 3.0f }, Wui::Tr("panel.model.skeleton.node_name", "Name"), theme.TextMuted, theme.FontSizeCaption);
		const Wui::WuiId nameId = Wui::HashId("model.node.name_field");
		Wui::TextFieldA11y nameA11y;
		nameA11y.Label = nameA11y.Placeholder = Wui::Tr("panel.model.skeleton.name_field", "Node Name");
		if (m_IsWClipMode)
			Wui::LiteralLabel(ctx, { x + labelW + 10.0f, rowY, fieldW, 20.0f }, node.Name, theme.TextMuted, theme.FontSizeSmall);
		else
		{
			auto& names = m_NodeNames[m_ViewId];
			auto& edit = names.try_emplace(nodeKey, NameEdit{ node.Name, node.Name }).first->second;
			bool cancel = false;
			const bool submit = Wui::TextField(ctx, nameId, { x + labelW + 10.0f, rowY, fieldW, 20.0f },
				edit.Text, theme, &cancel, &nameA11y);
			if (submit && edit.Text != node.Name && edit.Baseline != node.Name)
			{
				m_Status = Wui::Tr("panel.model.skeleton.name_changed",
					"Node name changed. Enter again to replace it, or Esc to keep it.") + "  " + node.Name;
				m_StatusIsError = true;
				edit.Baseline = node.Name;
				ctx.SetFocus(nameId);
			}
			else if (submit && !cancel)
			{
				node.Name = edit.Text;
				for (auto& skin : m_Data.Skins)
					for (size_t j = 0; j < skin.JointNodes.size(); ++j)
						if (skin.JointNodes[j] == static_cast<uint32_t>(m_SelectedNode) && j < skin.JointNames.size())
							skin.JointNames[j] = node.Name;
			}
			if (cancel || edit.Text == node.Name) names.erase(nodeKey);
		}
		if (ctx.Focus() == nameId) ctx.SetTextInputActive(true);
		rowY += 24.0f;

		Wui::Label(ctx, { x + 10.0f, rowY + 3.0f }, Wui::Tr("panel.model.skeleton.parent", "Parent"), theme.TextMuted, theme.FontSizeCaption);
		auto wouldCauseCycle = [this](int candidateParent) -> bool
		{
			if (candidateParent < 0) return false;
			if (candidateParent == m_SelectedNode) return true;
			int cur = candidateParent; int depth = 0;
			while (cur >= 0 && static_cast<size_t>(depth) <= m_Data.Nodes.size())
			{ if (cur == m_SelectedNode) return true; if (static_cast<size_t>(cur) >= m_Data.Nodes.size()) break; cur = m_Data.Nodes[static_cast<size_t>(cur)].Parent; ++depth; }
			return false;
		};
		std::vector<std::string> parentOptions; std::vector<int> parentIndices;
		parentOptions.push_back(Wui::Tr("panel.model.skeleton.parent_root", "-1 (Root)")); parentIndices.push_back(-1);
		int curComboIdx = 0;
		for (size_t idx = 0; idx < m_Data.Nodes.size(); ++idx)
		{
			if ((!m_NodeToBone.empty() && m_NodeToBone[idx] < 0)
				|| static_cast<int>(idx) == m_SelectedNode || wouldCauseCycle(static_cast<int>(idx))) continue;
			std::string optName = std::to_string(idx) + ": " + (m_Data.Nodes[idx].Name.empty() ? "node" : m_Data.Nodes[idx].Name);
			if (node.Parent == static_cast<int32_t>(idx)) curComboIdx = static_cast<int>(parentIndices.size());
			parentIndices.push_back(static_cast<int>(idx)); parentOptions.push_back(optName);
		}
		if (m_IsWClipMode)
			Wui::LiteralLabel(ctx, { x + labelW + 10.0f, rowY, fieldW, 20.0f }, parentOptions[static_cast<size_t>(curComboIdx)],
				theme.TextMuted, theme.FontSizeSmall);
		else if (Wui::Combo(ctx, Wui::HashId("model.node.parent_combo"), { x + labelW + 10.0f, rowY, fieldW, 20.0f }, "", parentOptions, curComboIdx, theme, parentOptions[static_cast<size_t>(curComboIdx)]))
			if (curComboIdx >= 0 && static_cast<size_t>(curComboIdx) < parentIndices.size()) node.Parent = parentIndices[static_cast<size_t>(curComboIdx)];
		rowY += 24.0f;

		Wui::Label(ctx, { x + 10.0f, rowY + 3.0f }, Wui::Tr("panel.model.skeleton.translation", "Translation"), theme.TextMuted, theme.FontSizeCaption);
		const float compW = (fieldW - 8.0f) / 3.0f;
		if (Wui::DragFloat(ctx, Wui::HashId("model.node.tx"), { x + labelW + 10.0f, rowY, compW, 20.0f }, node.Translation.x, 0.01f, -1000.0f, 1000.0f, theme)) { m_SelectedNodeTranslation.x = node.Translation.x; InvalidatePoseAndBoundsCache(); }
		if (Wui::DragFloat(ctx, Wui::HashId("model.node.ty"), { x + labelW + 10.0f + compW + 4.0f, rowY, compW, 20.0f }, node.Translation.y, 0.01f, -1000.0f, 1000.0f, theme)) { m_SelectedNodeTranslation.y = node.Translation.y; InvalidatePoseAndBoundsCache(); }
		if (Wui::DragFloat(ctx, Wui::HashId("model.node.tz"), { x + labelW + 10.0f + (compW + 4.0f) * 2.0f, rowY, compW, 20.0f }, node.Translation.z, 0.01f, -1000.0f, 1000.0f, theme)) { m_SelectedNodeTranslation.z = node.Translation.z; InvalidatePoseAndBoundsCache(); }
		rowY += 24.0f;

		Wui::Label(ctx, { x + 10.0f, rowY + 3.0f }, Wui::Tr("panel.model.skeleton.rotation", "Rotation (deg)"), theme.TextMuted, theme.FontSizeCaption);
		bool rotChanged = false;
		rotChanged |= Wui::DragFloat(ctx, Wui::HashId("model.node.ry"), { x + labelW + 10.0f, rowY, compW, 20.0f }, m_SelectedNodeRotationEuler.x, 0.5f, -360.0f, 360.0f, theme);
		rotChanged |= Wui::DragFloat(ctx, Wui::HashId("model.node.rp"), { x + labelW + 10.0f + compW + 4.0f, rowY, compW, 20.0f }, m_SelectedNodeRotationEuler.y, 0.5f, -360.0f, 360.0f, theme);
		rotChanged |= Wui::DragFloat(ctx, Wui::HashId("model.node.rr"), { x + labelW + 10.0f + (compW + 4.0f) * 2.0f, rowY, compW, 20.0f }, m_SelectedNodeRotationEuler.z, 0.5f, -360.0f, 360.0f, theme);
		if (rotChanged) { node.Rotation = glm::quat(glm::radians(m_SelectedNodeRotationEuler)); InvalidatePoseAndBoundsCache(); }
		rowY += 24.0f;

		Wui::Label(ctx, { x + 10.0f, rowY + 3.0f }, Wui::Tr("panel.model.skeleton.scale", "Scale"), theme.TextMuted, theme.FontSizeCaption);
		bool scaleChanged = false;
		scaleChanged |= Wui::DragFloat(ctx, Wui::HashId("model.node.sx"), { x + labelW + 10.0f, rowY, compW, 20.0f }, node.Scale.x, 0.01f, 0.001f, 100.0f, theme);
		scaleChanged |= Wui::DragFloat(ctx, Wui::HashId("model.node.sy"), { x + labelW + 10.0f + compW + 4.0f, rowY, compW, 20.0f }, node.Scale.y, 0.01f, 0.001f, 100.0f, theme);
		scaleChanged |= Wui::DragFloat(ctx, Wui::HashId("model.node.sz"), { x + labelW + 10.0f + (compW + 4.0f) * 2.0f, rowY, compW, 20.0f }, node.Scale.z, 0.01f, 0.001f, 100.0f, theme);
		if (scaleChanged) InvalidatePoseAndBoundsCache();
		rowY += 26.0f;

		if (beforeEdit.Name != node.Name || beforeEdit.Parent != node.Parent || beforeEdit.Translation != node.Translation
			|| beforeEdit.Rotation != node.Rotation || beforeEdit.Scale != node.Scale)
		{
			ChangeModel(Hierarchy);
			InvalidatePoseAndBoundsCache();
		}
		const float actBtnW = std::min(140.0f, (fieldW - 8.0f) * 0.5f);
		const Wui::WuiRect addSocketRect { x + labelW + 10.0f, rowY, actBtnW, 22.0f };
		if (!m_IsWClipMode && (m_NodeToBone.empty() || m_NodeToBone[m_SelectedNode] >= 0)
			&& Wui::Button(ctx, Wui::HashId("model.node.add_socket"), addSocketRect, Wui::Tr("panel.model.skeleton.add_socket", "Add Child Socket"), theme))
		{
			Asset::WModelNode socketNode; socketNode.Parent = m_SelectedNode; socketNode.MeshIndex = -1;
			const std::string stem = "socket_" + (node.Name.empty() ? std::to_string(m_SelectedNode) : node.Name);
			socketNode.Name = stem;
			for (unsigned n = 2; FindNodeByNameCI(m_Data, socketNode.Name) >= 0; ++n)
				socketNode.Name = stem + "_" + std::to_string(n);
			socketNode.Translation = glm::vec3(0.0f); socketNode.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); socketNode.Scale = glm::vec3(1.0f);
			m_Data.Nodes.push_back(socketNode);
			m_NodeKeys.push_back(++m_LastNodeKey);
			if (!m_NodeToBone.empty()) m_NodeToBone.push_back(-2);
			ChangeModel(Hierarchy);
			m_SelectedNode = static_cast<int>(m_Data.Nodes.size() - 1);
			m_SelectedNodeTranslation = socketNode.Translation;
			m_SelectedNodeRotationEuler = glm::vec3(0.0f); m_SelectedNodeScale = socketNode.Scale;
			InvalidatePoseAndBoundsCache();
		}
		Wui::Tooltip(ctx, addSocketRect, Wui::Tr("panel.model.skeleton.add_socket_tip", "Append a new child socket node under this bone."));

		bool isSkinJoint = false;
		for (const auto& skin : m_Data.Skins)
			if (std::find(skin.JointNodes.begin(), skin.JointNodes.end(), static_cast<uint32_t>(m_SelectedNode))
				!= skin.JointNodes.end()) isSkinJoint = true;
		const bool canDelete = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)].MeshIndex < 0 && !isSkinJoint && !m_IsWClipMode
			&& (m_NodeToBone.empty() || (static_cast<size_t>(m_SelectedNode) < m_NodeToBone.size()
				&& m_NodeToBone[static_cast<size_t>(m_SelectedNode)] < -1));
		const Wui::WuiRect delSocketRect { addSocketRect.X + actBtnW + 8.0f, rowY, actBtnW, 22.0f };
		if (canDelete)
		{
			const bool remove = Wui::Button(ctx, Wui::HashId("model.node.delete"), delSocketRect,
				Wui::Tr("panel.model.skeleton.delete_socket", "Delete Socket"), theme);
			if (remove && std::any_of(m_NodeNames.begin(), m_NodeNames.end(),
				[nodeKey](const auto& view) { return view.second.count(nodeKey) != 0; }))
			{
				m_Status = Wui::Tr("panel.model.skeleton.name_pending",
					"Finish or cancel the node name edit before deleting this socket.");
				m_StatusIsError = true;
			}
			else if (remove)
			{
				const auto oldParent = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)].Parent;
				m_RenumberedNodes = m_NodeToBone.empty();
				for (size_t k = 0; k < m_Data.Nodes.size(); ++k)
				{
					if (m_Data.Nodes[k].Parent == m_SelectedNode) m_Data.Nodes[k].Parent = oldParent;
					if (m_Data.Nodes[k].Parent > m_SelectedNode) m_Data.Nodes[k].Parent--;
				}
				if (!m_NodeToBone.empty())
				{
					m_NodeToBone.erase(m_NodeToBone.begin() + m_SelectedNode);
					for (auto& mapped : m_BoneToNode) if (mapped > m_SelectedNode) --mapped;
				}
				for (auto& skin : m_Data.Skins)
					for (auto& joint : skin.JointNodes) if (joint > static_cast<uint32_t>(m_SelectedNode)) --joint;
				for (auto& clip : m_Data.Animations)
				{
					const auto remap = [this](auto& channels) {
						channels.erase(std::remove_if(channels.begin(), channels.end(),
							[this](const auto& ch){ return ch.TargetNode == static_cast<uint32_t>(m_SelectedNode); }), channels.end());
						for (auto& ch : channels) if (ch.TargetNode > static_cast<uint32_t>(m_SelectedNode)) --ch.TargetNode;
					};
					remap(clip.Channels);
					remap(clip.MorphChannels);
				}
				ChangeModel(Hierarchy | Animations);
				m_Data.Nodes.erase(m_Data.Nodes.begin() + m_SelectedNode);
				m_NodeKeys.erase(m_NodeKeys.begin() + m_SelectedNode);
				++m_NodeLayout;
				m_SelectedNode = -1;
				InvalidatePoseAndBoundsCache();
			}
			Wui::Tooltip(ctx, delSocketRect, Wui::Tr("panel.model.skeleton.delete_socket_tip", "Delete this socket node and reparent children to its parent."));
		}

		if (needBodyScroll)
		{
			Wui::EndScrollArea(ctx);
			const Wui::WuiRect barRect { bounds.X + bounds.W - 10.0f, bodyViewport.Y, 6.0f, bodyViewport.H };
			Wui::ScrollBar(ctx, Wui::HashId("model.node.inspector_scrollbar"), barRect, kInspectorBodyH, bodyViewport.H, m_NodeInspectorScroll, theme, false);
		}
		ctx.SetEditBinding(previousBinding);
	}

	void ModelPreviewPanel::RecordKeyframeForNode(uint32_t nodeIndex, float time)
	{
		if (!m_DataValid || nodeIndex >= m_Data.Nodes.size() || !m_BoneToNode.empty() || m_IsWPsdMode)
			return;

		if (m_Data.Animations.empty())
		{
			Asset::WModelAnimation defaultClip;
			defaultClip.Name = "DefaultClip";
			defaultClip.Duration = std::max(1.0f, time);
			m_Data.Animations.push_back(std::move(defaultClip));
			m_AnimClipIndex = 0;
		}

		if (m_AnimClipIndex < 0 || m_AnimClipIndex >= static_cast<int>(m_Data.Animations.size()))
			m_AnimClipIndex = 0;

		if (m_IsWClipMode)
		{
			const auto& name = m_Data.Nodes[nodeIndex].Name;
			if (name.empty()
				|| std::count_if(m_Data.Nodes.begin(), m_Data.Nodes.end(), [&](const auto& n){ return n.Name == name; }) != 1
				|| std::count_if(m_ClipSource.Channels.begin(), m_ClipSource.Channels.end(),
					[&](const auto& c){ return c.BoneNameStr == name; }) > 1)
			{
				m_Status = Wui::Tr("panel.model.animation.invalid", "Cannot save. Check bones, clip names and keyframes.");
				m_StatusIsError = true;
				return;
			}
			m_EditedClipNodes.insert(nodeIndex);
		}
		ChangeModel(Animations);
		Asset::WModelAnimation& clip = m_Data.Animations[static_cast<size_t>(m_AnimClipIndex)];
		if (time > clip.Duration)
			clip.Duration = time;

		const Asset::WModelNode& node = m_Data.Nodes[nodeIndex];

		auto recordChannel = [&](Asset::WModelIO::WModelAnimationPath path, const glm::vec4& value)
		{
			Asset::WModelAnimationChannel* targetChannel = nullptr;
			for (auto& ch : clip.Channels)
			{
				if (ch.TargetNode == nodeIndex && ch.Path == path)
				{
					targetChannel = &ch;
					break;
				}
			}
			if (!targetChannel)
			{
				clip.Channels.push_back({ nodeIndex, path, {} });
				targetChannel = &clip.Channels.back();
			}

			bool updated = false;
			for (auto& key : targetChannel->Keys)
			{
				if (std::abs(key.Time - time) < 0.001f)
				{
					key.Value = value;
					updated = true;
					break;
				}
			}
			if (!updated)
			{
				targetChannel->Keys.push_back({ time, value });
				std::sort(targetChannel->Keys.begin(), targetChannel->Keys.end(),
					[](const Asset::WModelAnimationKey& a, const Asset::WModelAnimationKey& b) {
						return a.Time < b.Time;
					});
			}
		};

		recordChannel(Asset::WModelIO::WModelAnimationPath::Translation, glm::vec4(node.Translation, 0.0f));
		recordChannel(Asset::WModelIO::WModelAnimationPath::Rotation,
			glm::vec4(node.Rotation.x, node.Rotation.y, node.Rotation.z, node.Rotation.w));
		recordChannel(Asset::WModelIO::WModelAnimationPath::Scale, glm::vec4(node.Scale, 0.0f));
		InvalidatePoseAndBoundsCache();

		const std::string nodeLabel = node.Name.empty() ? ("node_" + std::to_string(nodeIndex)) : node.Name;
		char buf[128];
		std::snprintf(buf, sizeof(buf), "Keyframe recorded for %s at t=%.2fs", nodeLabel.c_str(), time);
		m_Status = buf;
		m_StatusIsError = false;
	}

	void ModelPreviewPanel::RecordKeyframeForAllNodes(float time)
	{
		if (!m_DataValid || m_Data.Nodes.empty() || !m_BoneToNode.empty() || m_IsWPsdMode)
			return;

		for (uint32_t i = 0; i < static_cast<uint32_t>(m_Data.Nodes.size()); ++i)
		{
			RecordKeyframeForNode(i, time);
			if (m_StatusIsError) return;
		}

		char buf[128];
		std::snprintf(buf, sizeof(buf), "Keyframe recorded for all %zu nodes at t=%.2fs", m_Data.Nodes.size(), time);
		m_Status = buf;
		m_StatusIsError = false;
	}

	float ModelPreviewPanel::DrawTabSkeleton(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		(void)host;
		const float x = rect.X;
		const float width = std::max(80.0f, rect.W - 4.0f);
		float y = rect.Y + 4.0f;

		const bool hasNodes = (m_Mesh && !m_Mesh->GetNodes().empty()) || (m_DataValid && !m_Data.Nodes.empty());
		if (!hasNodes)
		{
			Wui::EmptyState(ctx, { x, y, width, std::min(180.0f, std::max(80.0f, rect.H - 16.0f)) }, "SKEL",
				Wui::Tr("panel.model.skeleton.empty_title", "No Skeleton Nodes"),
				Wui::Tr("panel.model.skeleton.empty_desc", "This model has no transform nodes or skeletal hierarchy."),
				"", 0, theme);
			return rect.H;
		}

		const float searchH = 22.0f;
		const float clearW = 22.0f;
		const Wui::WuiRect searchRect { x, y, std::max(40.0f, width - clearW - 4.0f), searchH };
		const Wui::WuiId searchId = Wui::HashId("model.skeleton.search");

		Wui::TextFieldA11y a11y;
		a11y.Label = Wui::Tr("panel.model.skeleton.search_hint", "Search skeleton / joint nodes...");
		a11y.Placeholder = a11y.Label;
		Wui::TextField(ctx, searchId, searchRect, m_SkeletonFilter, theme, nullptr, &a11y);
		if (m_SkeletonFilter.empty() && ctx.Focus() != searchId)
			Wui::Label(ctx, { searchRect.X + 8.0f, searchRect.Y + 5.0f }, a11y.Placeholder, theme.TextDisabled, theme.FontSizeCaption);
		if (ctx.Focus() == searchId)
			ctx.SetTextInputActive(true);

		if (Wui::Button(ctx, Wui::HashId("model.skeleton.clear"), { x + width - clearW, y, clearW, searchH }, "X", theme))
			m_SkeletonFilter.clear();

		y += searchH + 8.0f;

		std::vector<MeshNode> tempNodes;
		const std::vector<MeshNode>& nodes = (!m_DataValid && m_Mesh && !m_Mesh->GetNodes().empty())
			? m_Mesh->GetNodes()
			: (m_DataValid ? (tempNodes = [&]() {
				std::vector<MeshNode> r;
				r.reserve(m_Data.Nodes.size());
				for (const auto& dn : m_Data.Nodes)
				{
					MeshNode mn; mn.Name = dn.Name; mn.Parent = dn.Parent; mn.MeshIndex = dn.MeshIndex;
					mn.Translation = dn.Translation; mn.Rotation = dn.Rotation; mn.Scale = dn.Scale;
					r.push_back(mn);
				}
				return r;
			}()) : tempNodes);
		size_t jointCount = 0;
		if (m_DataValid && !m_Data.Skins.empty())
			jointCount = m_Data.Skins[0].JointNodes.size();

		std::vector<std::vector<size_t>> children(nodes.size());
		std::vector<size_t> roots;
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			int32_t p = nodes[i].Parent;
			if (p >= 0 && static_cast<size_t>(p) < nodes.size() && static_cast<size_t>(p) != i)
				children[static_cast<size_t>(p)].push_back(i);
			else
				roots.push_back(i);
		}

		const std::string headerText = jointCount > 0
			? Wui::TrFormat("panel.model.skeleton.hierarchy_header_joints", "Hierarchy ({nodes} nodes, {joints} joints)",
				{ { "nodes", std::to_string(nodes.size()) }, { "joints", std::to_string(jointCount) } })
			: Wui::TrFormat("panel.model.skeleton.hierarchy_header", "Hierarchy ({nodes} nodes)",
				{ { "nodes", std::to_string(nodes.size()) } });

		const std::string expandAllLbl = Wui::Tr("panel.model.skeleton.expand_all", "Expand All");
		const std::string collapseAllLbl = Wui::Tr("panel.model.skeleton.collapse_all", "Collapse All");
		Wui::WuiButtonStyle treeHdrBtnStyle;
		treeHdrBtnStyle.FontSize = theme.FontSizeSmall;
		treeHdrBtnStyle.PaddingX = 6.0f;
		const float expandBtnW = std::ceil((ctx.MeasureTextWidth(expandAllLbl, theme.FontSizeSmall) + 16.0f) / 4.0f) * 4.0f;
		const float collapseBtnW = std::ceil((ctx.MeasureTextWidth(collapseAllLbl, theme.FontSizeSmall) + 16.0f) / 4.0f) * 4.0f;
		const float hdrTextMaxW = std::max(40.0f, width - expandBtnW - collapseBtnW - 12.0f);
		Wui::SectionHeader(ctx, { x, y, hdrTextMaxW, 20.0f }, EllipsizeToWidthLocal(ctx, headerText, hdrTextMaxW, theme.FontSizeSmall), theme.Accent, theme, theme.FontSizeSmall);
		if (Wui::Button(ctx, Wui::HashId("model.skeleton.expand_all"), { x + width - expandBtnW - collapseBtnW - 4.0f, y, expandBtnW, 20.0f }, expandAllLbl, theme, &treeHdrBtnStyle))
			m_SkeletonCollapsedNodes.clear();
		if (Wui::Button(ctx, Wui::HashId("model.skeleton.collapse_all"), { x + width - collapseBtnW, y, collapseBtnW, 20.0f }, collapseAllLbl, theme, &treeHdrBtnStyle))
		{
			for (size_t i = 0; i < nodes.size(); ++i)
				if (!children[i].empty()) m_SkeletonCollapsedNodes.insert(static_cast<int>(i));
			m_SkeletonTreeScroll = 0.0f;
		}
		y += 24.0f;

		const bool hasValidSelection = (m_SelectedNode >= 0 && static_cast<size_t>(m_SelectedNode) < m_Data.Nodes.size());
		constexpr float kGap = 8.0f;
		constexpr float kFullInspectorH = 216.0f;
		constexpr float kEmptyInspectorH = 56.0f;
		const float availAfterTop = std::max(80.0f, rect.Y + rect.H - y - kGap - 4.0f);
		float inspectorH = kEmptyInspectorH;
		if (hasValidSelection)
		{
			const float minTreeH = std::min(120.0f, std::max(60.0f, availAfterTop * 0.42f));
			inspectorH = std::min(kFullInspectorH, std::max(96.0f, availAfterTop - minTreeH));
		}
		const float treeH = std::max(48.0f, rect.Y + rect.H - y - kGap - inspectorH - 4.0f);
		const Wui::WuiRect treeViewport { x, y, width, treeH };
		const Wui::WuiRect inspectorRect { x, y + treeH + kGap, width, inspectorH };

		const float barW = 6.0f;
		const bool needsTreeScroll = (m_SkeletonTreeContentHeight > treeViewport.H + 1.0f);
		const float rowAreaW = std::max(40.0f, treeViewport.W - (needsTreeScroll ? (barW + 4.0f) : 0.0f));

		Wui::PanelBackground(ctx, treeViewport, Alpha(theme.PanelBg, 0.55f), 4.0f);
		Wui::BeginScrollArea(ctx, treeViewport, m_SkeletonTreeContentHeight, m_SkeletonTreeScroll, theme, Wui::HashId("model.skeleton.tree_scroll"));

		const std::string filterLower = ToLower(m_SkeletonFilter);
		std::vector<bool> subtreeMatches(nodes.size(), false);
		if (!filterLower.empty())
		{
			for (size_t i = 0; i < nodes.size(); ++i)
			{
				if (ToLower(nodes[i].Name).find(filterLower) != std::string::npos)
				{
					int cur = static_cast<int>(i);
					while (cur >= 0 && static_cast<size_t>(cur) < nodes.size())
					{
						subtreeMatches[static_cast<size_t>(cur)] = true;
						cur = nodes[static_cast<size_t>(cur)].Parent;
					}
				}
			}
		}

		float treeY = treeViewport.Y + 2.0f - m_SkeletonTreeScroll;
		const float treeStartY = treeY;
		std::vector<bool> visited(nodes.size(), false);
		std::function<void(size_t, int)> drawNodeBranch = [&](size_t index, int depth)
		{
			if (index >= nodes.size() || visited[index]) return;
			visited[index] = true;
			if (!filterLower.empty() && !subtreeMatches[index]) return;

			const MeshNode& node = nodes[index];
			const bool hasChildren = !children[index].empty();
			const bool isCollapsed = m_SkeletonCollapsedNodes.count(static_cast<int>(index)) > 0;
			const float rowH = 22.0f;
			const Wui::WuiRect rowRect { treeViewport.X + 2.0f, treeY, std::max(20.0f, rowAreaW - 4.0f), rowH };
			const bool rowVisible = !(rowRect.Y + rowRect.H < treeViewport.Y || rowRect.Y > treeViewport.Y + treeViewport.H);

			if (rowVisible)
			{
				const bool isSelected = static_cast<int>(index) == m_SelectedNode;
				Wui::HoverRow(ctx, rowRect, ctx.IsHovered(rowRect), isSelected, theme, 3.0f);

				const float indent = static_cast<float>(depth) * 14.0f;
				float nodeX = rowRect.X + indent;
				const auto rowId = PanelTargets::Id("model.skel.node." + std::to_string(index));
				const auto select = PanelTargets::Existing(ctx, rowId, rowRect, "tree-item", theme,
					true, PanelTargets::Id(m_LogicalPath + "/" + node.Name));
				if (hasChildren)
				{
					const Wui::WuiRect foldRect { nodeX, rowRect.Y + 2.0f, 16.0f, 18.0f };
					const char* foldIcon = isCollapsed ? ">" : "v";
					if (Wui::Button(ctx, Wui::HashId(("model.skel.fold." + std::to_string(index)).c_str()), foldRect, foldIcon, theme))
					{
						if (isCollapsed) m_SkeletonCollapsedNodes.erase(static_cast<int>(index));
						else m_SkeletonCollapsedNodes.insert(static_cast<int>(index));
					}
				}
				nodeX += 18.0f;

				const std::string nameText = node.Name.empty() ? ("node_" + std::to_string(index)) : node.Name;
				
				Wui::WuiAccessNode rowNode;
				rowNode.Id = rowId;
				rowNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				rowNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				rowNode.Kind = "tree-item";
				rowNode.Label = nameText;
				rowNode.Value = isSelected ? "selected" : "";
				rowNode.Rect = rowRect;
				rowNode.Enabled = true;
				rowNode.Interactive = true;
				rowNode.Visible = true;
				const float rowCenterY = rowRect.Y + rowRect.H * 0.5f;
				if (rowCenterY >= treeViewport.Y && rowCenterY <= treeViewport.Y + treeViewport.H)
					Wui::WuiAccessibility::Get().Register(rowNode);

				if (select.Activated)
				{
					m_SelectedNode = static_cast<int>(index);
					m_SelectedNodeParent = node.Parent;
					m_SelectedNodeTranslation = node.Translation;
					m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(node.Rotation));
					m_SelectedNodeScale = node.Scale;
				}

				bool isJoint = false;
				if (m_DataValid && !m_Data.Skins.empty())
					for (uint32_t jn : m_Data.Skins[0].JointNodes) if (jn == index) { isJoint = true; break; }

				const std::string tag = isJoint ? "[J]" : (node.MeshIndex >= 0 ? "[M]" : "[N]");
				const Wui::WuiColor tagCol = isJoint ? theme.Accent : (node.MeshIndex >= 0 ? theme.Success : theme.TextDisabled);
				Wui::Label(ctx, { nodeX, rowRect.Y + 4.0f }, tag, tagCol, theme.FontSizeCaption);

				const float nameBudget = std::max(24.0f, rowRect.X + rowRect.W - (nodeX + 22.0f) - 4.0f);
				const std::string shownName = EllipsizeToWidthLocal(ctx, nameText, nameBudget, theme.FontSizeSmall);
				Wui::Label(ctx, { nodeX + 22.0f, rowRect.Y + 3.0f }, shownName, isSelected ? theme.TextBright : theme.Text, theme.FontSizeSmall);

				if (ctx.IsHovered(rowRect))
				{
					char transformTip[256];
					std::snprintf(transformTip, sizeof(transformTip),
						"Node: %s (Index %zu, Parent %d)\nTrans: (%.2f, %.2f, %.2f)\nScale: (%.2f, %.2f, %.2f)",
						nameText.c_str(), index, node.Parent,
						node.Translation.x, node.Translation.y, node.Translation.z,
						node.Scale.x, node.Scale.y, node.Scale.z);
					Wui::Tooltip(ctx, rowRect, transformTip);
				}
			}

			treeY += rowH;
			if (hasChildren && (!isCollapsed || !filterLower.empty()))
				for (size_t childIdx : children[index]) drawNodeBranch(childIdx, depth + 1);
			else if (hasChildren)
			{
				std::function<void(size_t)> markSubtreeVisited = [&](size_t subIdx)
				{
					if (subIdx >= nodes.size() || visited[subIdx]) return;
					visited[subIdx] = true;
					for (size_t c : children[subIdx]) markSubtreeVisited(c);
				};
				for (size_t childIdx : children[index]) markSubtreeVisited(childIdx);
			}
		};

		for (size_t rootIdx : roots) drawNodeBranch(rootIdx, 0);
		for (size_t i = 0; i < nodes.size(); ++i) if (!visited[i]) drawNodeBranch(i, 0);

		m_SkeletonTreeContentHeight = std::max(0.0f, treeY - treeStartY + 4.0f);
		Wui::EndScrollArea(ctx);

		if (m_SkeletonTreeContentHeight > treeViewport.H + 1.0f)
		{
			const Wui::WuiRect barRect { treeViewport.X + treeViewport.W - barW - 2.0f, treeViewport.Y, barW, treeViewport.H };
			Wui::ScrollBar(ctx, Wui::HashId("model.skeleton.tree_scrollbar"),
				barRect, m_SkeletonTreeContentHeight, treeViewport.H, m_SkeletonTreeScroll, theme, false);
		}

		DrawNodeInspector(ctx, inspectorRect, theme);
		return rect.H;
	}

	float ModelPreviewPanel::DrawTabImportSettings(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		const Wui::WuiTheme& theme)
	{
		const float x = rect.X;
		const float width = rect.W;
		float y = rect.Y + 4.0f;

		Wui::SectionHeader(ctx, { x, y, width, 18.0f },
			Wui::Tr("panel.model.import_settings", "Import Settings"), theme.Accent, theme);
		y += 24.0f;

		if (!m_SourceExists || !m_SettingsLoaded)
		{
			Wui::Label(ctx, { x, y }, Wui::Tr("panel.model.import_settings.unavailable",
				"No source file: import settings cannot be edited (reimport unavailable)."),
				theme.TextMuted, theme.FontSizeSmall);
			return (y - rect.Y) + 24.0f;
		}

		Wui::Label(ctx, { x, y }, m_SettingsFromAsset
			? Wui::Tr("panel.model.import_settings.from_asset", "Source: Stored inside this .wmodel (Asset self-describing)")
			: Wui::Tr("panel.model.import_settings.from_project_defaults",
				"Source: Project defaults (saved to .wmodel upon reimport)"),
			theme.TextDisabled, theme.FontSizeCaption);
		y += 18.0f;

		if (m_SettingsDirty)
		{
			Wui::Label(ctx, { x, y },
				Wui::Tr("panel.model.import_settings.dirty", "* Settings modified — press Reimport to apply changes to .wmodel"),
				theme.Warning, theme.FontSizeCaption);
			y += 18.0f;
		}

		Wui::Label(ctx, { x, y }, Wui::Tr("panel.model.import_settings.geometry", "Geometry"), theme.Accent, theme.FontSizeSmall);
		y += 18.0f;

		const bool stack = width < 320;
		const float halfW = stack ? width : (width - 8) * 0.5f;
		const float secondX = stack ? x : x + halfW + 8;
		const float labelW = std::min(halfW * 0.45f, 60.0f);
		const float fieldW = std::max(0.0f, halfW - labelW);

		// Scale
		Wui::Label(ctx, { x, y + 3.0f }, Wui::Tr("panel.model.import_settings.scale", "Scale"), theme.TextMuted, theme.FontSizeCaption);
		const float scaleBefore = m_Settings.Scale;
		Wui::DragFloat(ctx, Wui::HashId("model.import.scale"), { x + labelW, y, fieldW, 20 },
			m_Settings.Scale, 0.05f, 0.01f, 100.0f, theme);
		if (m_Settings.Scale != scaleBefore)
			{ m_SettingsDirty = true; ++m_EditRevision; }
		Wui::Tooltip(ctx, { x + labelW, y, fieldW, 20 }, Wui::Tr("panel.model.import_settings.scale_tip", "Uniform scale baked into geometry during import."));

		// Up Axis
		static const std::vector<std::string> upAxes { "Y", "Z" };
		int upAxisIndex = m_Settings.UpAxis == 0 ? 0 : 1;
		if (stack) y += 24;
		Wui::Label(ctx, { secondX, y + 3 }, Wui::Tr("panel.model.import_settings.up", "Up Axis"), theme.TextMuted, theme.FontSizeCaption);
		if (Wui::Combo(ctx, Wui::HashId("model.import.upaxis"),
			{ secondX + labelW, y, fieldW, 20 },
			Wui::Tr("panel.model.import_settings.up", "Up Axis"), upAxes, upAxisIndex, theme))
		{
			m_Settings.UpAxis = upAxisIndex == 0 ? 0 : 1;
			{ m_SettingsDirty = true; ++m_EditRevision; }
		}
		y += 24.0f;

		// Generate Normals
		bool generateNormals = m_Settings.GenerateNormals;
		if (Wui::Checkbox(ctx, Wui::HashId("model.import.normals"), { x, y, width, 18.0f },
			Wui::Tr("panel.model.import_settings.generate_normals", "Generate Missing Normals"), generateNormals, theme))
		{
			m_Settings.GenerateNormals = generateNormals;
			{ m_SettingsDirty = true; ++m_EditRevision; }
		}
		y += 24.0f;

		Wui::Label(ctx, { x, y }, Wui::Tr("panel.model.import_settings.materials", "Materials & Textures"), theme.Accent, theme.FontSizeSmall);
		y += 18.0f;

		bool exportMaterials = m_Settings.ExportMaterials;
		if (Wui::Checkbox(ctx, Wui::HashId("model.import.materials"), { x, y, halfW, 18.0f },
			Wui::Tr("panel.model.import_settings.export_materials", "Export Materials"), exportMaterials, theme))
		{
			m_Settings.ExportMaterials = exportMaterials;
			{ m_SettingsDirty = true; ++m_EditRevision; }
		}

		if (stack) y += 24;
		bool exportTextures = m_Settings.ExportTextures;
		if (Wui::Checkbox(ctx, Wui::HashId("model.import.textures"), { secondX, y, halfW, 20 },
			Wui::Tr("panel.model.import_settings.export_textures", "Export Textures"), exportTextures, theme))
		{
			m_Settings.ExportTextures = exportTextures;
			{ m_SettingsDirty = true; ++m_EditRevision; }
		}
		y += 24.0f;

		Wui::Label(ctx, { x, y }, Wui::Tr("panel.model.import_settings.rig", "Rig & Animation"), theme.Accent, theme.FontSizeSmall);
		y += 18.0f;

		bool importSkins = m_Settings.ImportSkins;
		if (Wui::Checkbox(ctx, Wui::HashId("model.import.skins"), { x, y, halfW, 18.0f },
			Wui::Tr("panel.model.import_settings.import_skins", "Import Skins"), importSkins, theme))
		{
			m_Settings.ImportSkins = importSkins;
			{ m_SettingsDirty = true; ++m_EditRevision; }
		}

		if (stack) y += 24;
		bool importAnimations = m_Settings.ImportAnimations;
		if (Wui::Checkbox(ctx, Wui::HashId("model.import.animations"), { secondX, y, halfW, 20 },
			Wui::Tr("panel.model.import_settings.import_animations", "Import Animations"), importAnimations, theme))
		{
			m_Settings.ImportAnimations = importAnimations;
			{ m_SettingsDirty = true; ++m_EditRevision; }
		}
		y += 30.0f;

		Editor::AdaptiveToolbar actions(ctx, { x - 8, y, width + 16, 0 });
		const auto resetRect = actions.Button(Wui::Tr("panel.model.import_settings.reset", "Reset Defaults"));
		const auto applyRect = actions.Button(Wui::Tr("panel.model.import_settings.apply", "Apply & Reimport"));
		if (Wui::Button(ctx, Wui::HashId("model.import.reset_defaults"), resetRect,
			Wui::Tr("panel.model.import_settings.reset", "Reset Defaults"), theme))
		{
			m_Settings = Asset::ModelImportSettings {};
			{ m_SettingsDirty = true; ++m_EditRevision; }
		}
		Wui::Tooltip(ctx, resetRect, Wui::Tr("panel.model.import_settings.reset_tip", "Reset settings to system defaults."));

		if (Wui::ActionButton(ctx, Wui::HashId("model.import.apply_reimport"), applyRect,
			Wui::Tr("panel.model.import_settings.apply", "Apply & Reimport"), theme, true, Wui::Tr("panel.model.import_settings.apply_tip", "Save settings to .wmodel and reimport from source."), true))
		{
			std::string message;
			Reimport(&message);
		}

		return y + actions.Bounds().H - rect.Y;
	}

float ModelPreviewPanel::DrawTabClips(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		(void)host;
		const float x = rect.X;
		const float width = rect.W;
		float y = rect.Y + 4.0f;

		const std::string currentExt = LowerExtension(std::filesystem::u8path(m_LogicalPath));
		const bool isWClip = (currentExt == ".wclip");

		if (isWClip)
		{
			Wui::SectionHeader(ctx, { x, y, 160.0f, 22.0f },
				Wui::Tr("panel.model.tab.clip_editor", "Clip Editor (.wclip)"), theme.Accent, theme);

			y += 24;
			Editor::AdaptiveToolbar actions(ctx, { x - 8, y, width + 16, 0 });
			const auto saveRect = actions.Button(Wui::Tr("panel.model.clips.save_clip", "Save .wclip"));
			const auto newRect = actions.Button(Wui::Tr("panel.model.clips.new_clip", "New Clip"));
			if (Wui::Button(ctx, Wui::HashId("model.clips.save_wclip"), saveRect,
				Wui::Tr("panel.model.clips.save_clip", "Save .wclip"), theme))
			{
				SaveCurrentClipToFile();
			}
			Wui::Tooltip(ctx, saveRect, Wui::Tr("panel.model.clips.save_tip", "Save all animation channels and keys back to .wclip file"));

			if (Wui::Button(ctx, Wui::HashId("model.clips.toggle_new"), newRect,
				Wui::Tr("panel.model.clips.new_clip", "New Clip"), theme))
			{
				m_NewClipOpen = !m_NewClipOpen;
				m_SplitClipOpen = false;
			}
			Wui::Tooltip(ctx, newRect, Wui::Tr("panel.model.clips.create_tip", "Create a new .wclip asset"));

			y += actions.Bounds().H;
		}
		else
		{
			Wui::SectionHeader(ctx, { x, y, width, 22.0f },
				Wui::Tr("panel.model.tab.clips", "Animation Clips") + " (" + std::to_string(m_Data.Animations.size()) + ")",
				theme.Accent, theme);
			y += 26.0f;

			Editor::AdaptiveToolbar actions(ctx, { x - 8, y, width + 16, 0 });
			const auto saveAllRect = actions.Button(Wui::Tr("panel.model.clips.save_clips", "Save to .wmodel"));
			if (Wui::Button(ctx, Wui::HashId("model.clips.save_all"), saveAllRect,
				Wui::Tr("panel.model.clips.save_clips", "Save to .wmodel"), theme))
			{
				std::string err;
				if (SaveModelEdits(Animations, err))
				{
					AnimationSystem::ClearCache();
					m_Status = Wui::Tr("panel.model.clips.saved", "Clips saved to .wmodel");
					m_StatusIsError = false;
				}
				else
				{
					m_Status = Wui::Tr("panel.model.clips.save_failed", "Failed saving clips: ") + err;
					m_StatusIsError = true;
				}
			}
			Wui::Tooltip(ctx, saveAllRect, Wui::Tr("panel.model.clips.save_all_tip", "Save all animation clips into .wmodel"));


			if (m_AnimClipIndex >= 0 && static_cast<size_t>(m_AnimClipIndex) < m_Data.Animations.size())
			{
				const auto exportRect = actions.Button(Wui::Tr("panel.model.clips.export_clip", "Export .wclip"));
				if (Wui::Button(ctx, Wui::HashId("model.clips.export_wclip"), exportRect,
					Wui::Tr("panel.model.clips.export_clip", "Export .wclip"), theme))
				{
					ExportActiveClipToWClip(host);
				}
				Wui::Tooltip(ctx, exportRect, Wui::Tr("panel.model.clips.export_tip", "Export active clip into a standalone .wclip file"));

			}

			const auto newRect = actions.Button(Wui::Tr("panel.model.clips.new_clip", "New Clip"));
			if (Wui::Button(ctx, Wui::HashId("model.clips.toggle_new"), newRect,
				Wui::Tr("panel.model.clips.new_clip", "New Clip"), theme))
			{
				m_NewClipOpen = !m_NewClipOpen;
				m_SplitClipOpen = false;
			}


			if (m_AnimClipIndex >= 0 && static_cast<size_t>(m_AnimClipIndex) < m_Data.Animations.size())
			{
				const auto splitRect = actions.Button(Wui::Tr("panel.model.clips.split_clip", "Split Clip"));
				if (Wui::Button(ctx, Wui::HashId("model.clips.toggle_split"), splitRect,
					Wui::Tr("panel.model.clips.split_clip", "Split Clip"), theme))
				{
					m_SplitClipOpen = !m_SplitClipOpen;
					m_NewClipOpen = false;
				}


				const auto dupRect = actions.Button(Wui::Tr("panel.model.clips.duplicate_clip", "Duplicate"));
				if (Wui::Button(ctx, Wui::HashId("model.clips.duplicate"), dupRect,
					Wui::Tr("panel.model.clips.duplicate_clip", "Duplicate"), theme))
				{
					Asset::WModelAnimation copy = m_Data.Animations[static_cast<size_t>(m_AnimClipIndex)];
					copy.Name = copy.Name + "_copy";
					m_Data.Animations.push_back(copy);
					ChangeModel(Animations);
					m_AnimClipIndex = static_cast<int>(m_Data.Animations.size() - 1);
				}
			}
			y += actions.Bounds().H;
		}

		if (m_NewClipOpen)
		{
			Editor::AdaptiveToolbar form(ctx, { x, y, width, 0 });
			const auto nameGroup = form.Take(184);
			const auto durationGroup = form.Take(144);
			const auto createRect = form.Button(Wui::Tr("panel.model.clips.create", "Create"));
			const float formH = form.Bounds().H;
			const Wui::WuiRect formRect { x, y, width, formH };
			Wui::PanelBackground(ctx, formRect, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, formRect, Alpha(theme.BorderStrong, 0.7f), 4.0f, 1.0f);

			Wui::Label(ctx, { nameGroup.X, nameGroup.Y + 4 }, Wui::Tr("panel.model.clips.clip_name", "Name:"), theme.TextMuted, theme.FontSizeCaption);
			const Wui::WuiId newNameId = Wui::HashId("model.clip.new_name");
			Wui::TextFieldA11y a11y;
			a11y.Label = Wui::Tr("panel.model.clips.new_name", "New clip name");
			a11y.Placeholder = a11y.Label;
			Wui::TextField(ctx, newNameId, { nameGroup.X + 52, nameGroup.Y, std::max(0.0f, nameGroup.W - 52), 24 }, m_NewClipNameBuffer, theme, nullptr, &a11y);
			if (ctx.Focus() == newNameId)
				ctx.SetTextInputActive(true);

			Wui::Label(ctx, { durationGroup.X, durationGroup.Y + 4 }, Wui::Tr("panel.model.clips.duration", "Duration:"), theme.TextMuted, theme.FontSizeCaption);
			Wui::DragFloat(ctx, Wui::HashId("model.clip.new_duration"), { durationGroup.X + 68, durationGroup.Y, std::max(0.0f, durationGroup.W - 68), 24 },
				m_NewClipDurationBuffer, 0.05f, 0.1f, 120.0f, theme);

			if (Wui::Button(ctx, Wui::HashId("model.clip.new_create_btn"), createRect,
				Wui::Tr("panel.model.clips.create", "Create"), theme))
			{
				CreateNewClipAsset(host);
			}

			y += formH + 8.0f;
		}

		if (m_Data.Animations.empty())
		{
			Wui::EmptyState(ctx, { x, y, width, 180.0f }, "CLIP",
				Wui::Tr("panel.model.clips.empty_title", "No Animation Clips"),
				Wui::Tr("panel.model.clips.empty_desc", "This model contains no skeletal animation sequences. Click 'New Clip' to create one."),
				"", 0, theme);
			m_TabContentHeight[4] = y + 200.0f - rect.Y;
			return y + 200.0f - rect.Y;
		}

		if (m_AnimClipIndex >= 0 && static_cast<size_t>(m_AnimClipIndex) < m_Data.Animations.size())
		{
			Asset::WModelAnimation& anim = m_Data.Animations[static_cast<size_t>(m_AnimClipIndex)];

			const auto clipLabel = Wui::Tr("panel.model.clips.clip_label", "Clip:");
			const auto durationLabel = Wui::Tr("panel.model.clips.duration", "Duration:");
			const auto loopLabel = Wui::Tr("panel.model.anim.loop", "Loop");
			const float clipLabelW = std::ceil(ctx.MeasureTextWidth(clipLabel, theme.FontSizeCaption)) + 8;
			const float durationLabelW = std::ceil(ctx.MeasureTextWidth(durationLabel, theme.FontSizeCaption)) + 8;
			Editor::AdaptiveToolbar fields(ctx, { x, y + 4, width, 0 });
			const auto nameGroup = fields.Take(clipLabelW + std::clamp(width * 0.32f, 100.0f, 180.0f));
			const auto durationGroup = fields.Take(durationLabelW + 68);
			const auto loopRect = fields.Take(Editor::ToolbarButtonWidth(ctx, loopLabel) + 12);
			const float propCardH = fields.Bounds().H + 36;
			const Wui::WuiRect propCard { x, y, width, propCardH };
			Wui::PanelBackground(ctx, propCard, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, propCard, Alpha(theme.Accent, 0.45f), 4.0f, 1.0f);

			Wui::Label(ctx, { nameGroup.X, nameGroup.Y + 4 }, clipLabel, theme.TextMuted, theme.FontSizeCaption);
			const Wui::WuiId cNameId = Wui::HashId("model.active_clip.name");
			Wui::TextFieldA11y ca11y;
			ca11y.Label = Wui::Tr("panel.model.clips.active_name", "Active Clip Name");
			const auto oldName = anim.Name;
			const auto oldDuration = anim.Duration;
			const bool oldLoop = m_AnimLoop;
			Wui::TextField(ctx, cNameId, { nameGroup.X + clipLabelW, nameGroup.Y,
				std::max(0.0f, nameGroup.W - clipLabelW), nameGroup.H }, anim.Name, theme, nullptr, &ca11y);
			if (ctx.Focus() == cNameId) ctx.SetTextInputActive(true);

			Wui::Label(ctx, { durationGroup.X, durationGroup.Y + 4 }, durationLabel, theme.TextMuted, theme.FontSizeCaption);
			Wui::DragFloat(ctx, Wui::HashId("model.active_clip.dur"), { durationGroup.X + durationLabelW,
				durationGroup.Y, std::max(0.0f, durationGroup.W - durationLabelW), durationGroup.H },
				anim.Duration, 0.05f, 0.1f, 300.0f, theme);
			Wui::Checkbox(ctx, Wui::HashId("model.active_clip.loop"), loopRect, loopLabel, m_AnimLoop, theme);
			if (oldName != anim.Name || oldDuration != anim.Duration || (m_IsWClipMode && oldLoop != m_AnimLoop))
				ChangeModel(Animations);

			const float py = fields.Bounds().Y + fields.Bounds().H;
			size_t totalKeys = 0;
			for (const auto& ch : anim.Channels) totalKeys += ch.Keys.size();
			const int totalFrames = static_cast<int>(std::round(anim.Duration * 30.0f));
			const std::string statText = Wui::TrFormat("panel.model.clips.stats", "{frames} frames @ 30 FPS  |  {channels} channels  |  {keys} keys",
				{ { "frames", std::to_string(totalFrames) }, { "channels", std::to_string(anim.Channels.size()) }, { "keys", std::to_string(totalKeys) } });
			const auto shownStats = EllipsizeToWidthLocal(ctx, statText, width - 16, theme.FontSizeCaption);
			Wui::Label(ctx, { x + 8, py + 2 }, shownStats, theme.TextMuted, theme.FontSizeCaption);
			if (shownStats != statText) Wui::Tooltip(ctx, { x + 8, py, width - 16, 20 }, statText);

			y += propCardH + 10.0f;

			const float poseCardH = 176.0f;
			const Wui::WuiRect poseCard { x, y, width, poseCardH };
			Wui::PanelBackground(ctx, poseCard, theme.CardBg, 4.0f);
			Wui::HighlightOutline(ctx, poseCard, Alpha(theme.BorderStrong, 0.7f), 4.0f, 1.0f);

			float cy = y + 8.0f;

			std::vector<std::string> boneNames;
			boneNames.reserve(m_Data.Nodes.size());
			int boneComboIdx = 0;
			for (size_t n = 0; n < m_Data.Nodes.size(); ++n)
			{
				std::string bname = m_Data.Nodes[n].Name.empty() ? ("node_" + std::to_string(n)) : m_Data.Nodes[n].Name;
				if (static_cast<int>(n) == m_SelectedNode)
					boneComboIdx = static_cast<int>(n);
				boneNames.push_back(std::to_string(n) + ": " + bname);
			}
			if (m_SelectedNode < 0 && !m_Data.Nodes.empty())
			{
				m_SelectedNode = 0;
				boneComboIdx = 0;
			}

			const float bComboW = std::clamp(width * 0.40f, 120.0f, 200.0f);
			const float bComboX = x + width - bComboW - 8.0f;
			const auto poseTitle = Wui::Tr("panel.model.clips.bone_pose", "Bone Pose & Keyframes");
			const auto shownPose = EllipsizeToWidthLocal(ctx, poseTitle, bComboX - x - 16, theme.FontSizeSmall);
			Wui::Label(ctx, { x + 8, cy }, shownPose, theme.Text, theme.FontSizeSmall);
			if (shownPose != poseTitle) Wui::Tooltip(ctx, { x + 8, cy, bComboX - x - 16, 20 }, poseTitle);
			std::string selBoneLabel = (m_SelectedNode >= 0 && static_cast<size_t>(m_SelectedNode) < boneNames.size())
				? boneNames[static_cast<size_t>(m_SelectedNode)] : Wui::Tr("panel.model.clips.select_bone", "Select bone");
			if (Wui::Combo(ctx, Wui::HashId("model.clip.bone_sel"), { bComboX, cy - 2.0f, bComboW, 20.0f }, "",
				boneNames, boneComboIdx, theme, selBoneLabel))
			{
				if (boneComboIdx >= 0 && static_cast<size_t>(boneComboIdx) < m_Data.Nodes.size())
				{
					m_SelectedNode = boneComboIdx;
					const auto& snode = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)];
					m_SelectedNodeTranslation = snode.Translation;
					m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(snode.Rotation));
					m_SelectedNodeScale = snode.Scale;
				}
			}

			cy += 24.0f;
			if (m_SelectedNode >= 0 && static_cast<size_t>(m_SelectedNode) < m_Data.Nodes.size())
			{
				Asset::WModelNode& snode = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)];
				const float labelW = std::clamp(width * 0.30f, 90.0f, 120.0f);
				const float fieldW = std::max(120.0f, width - labelW - 20.0f);
				const float compW = (fieldW - 8.0f) / 3.0f;

				// Translation
				Wui::LabelWithTerm(ctx, { x + 8.0f, cy + 3.0f }, Wui::Tr("panel.model.clips.translation", "Translation"), "", theme.TextMuted, theme.FontSizeCaption, theme, labelW - 12.0f);
				if (Wui::DragFloat(ctx, Wui::HashId("model.cpose.tx"), { x + labelW, cy, compW, 20.0f }, snode.Translation.x, 0.01f, -100.0f, 100.0f, theme))
					{ m_SelectedNodeTranslation.x = snode.Translation.x; InvalidatePoseAndBoundsCache(); }
				if (Wui::DragFloat(ctx, Wui::HashId("model.cpose.ty"), { x + labelW + compW + 4.0f, cy, compW, 20.0f }, snode.Translation.y, 0.01f, -100.0f, 100.0f, theme))
					{ m_SelectedNodeTranslation.y = snode.Translation.y; InvalidatePoseAndBoundsCache(); }
				if (Wui::DragFloat(ctx, Wui::HashId("model.cpose.tz"), { x + labelW + (compW + 4.0f) * 2.0f, cy, compW, 20.0f }, snode.Translation.z, 0.01f, -100.0f, 100.0f, theme))
					{ m_SelectedNodeTranslation.z = snode.Translation.z; InvalidatePoseAndBoundsCache(); }
				cy += 24.0f;

				// Rotation
				Wui::LabelWithTerm(ctx, { x + 8.0f, cy + 3.0f }, Wui::Tr("panel.model.clips.rotation", "Rotation (°)"), "", theme.TextMuted, theme.FontSizeCaption, theme, labelW - 12.0f);
				bool rch = false;
				rch |= Wui::DragFloat(ctx, Wui::HashId("model.cpose.ry"), { x + labelW, cy, compW, 20.0f }, m_SelectedNodeRotationEuler.x, 0.5f, -360.0f, 360.0f, theme);
				rch |= Wui::DragFloat(ctx, Wui::HashId("model.cpose.rp"), { x + labelW + compW + 4.0f, cy, compW, 20.0f }, m_SelectedNodeRotationEuler.y, 0.5f, -360.0f, 360.0f, theme);
				rch |= Wui::DragFloat(ctx, Wui::HashId("model.cpose.rr"), { x + labelW + (compW + 4.0f) * 2.0f, cy, compW, 20.0f }, m_SelectedNodeRotationEuler.z, 0.5f, -360.0f, 360.0f, theme);
				if (rch) { snode.Rotation = glm::quat(glm::radians(m_SelectedNodeRotationEuler)); InvalidatePoseAndBoundsCache(); }
				cy += 24.0f;

				// Scale
				Wui::LabelWithTerm(ctx, { x + 8.0f, cy + 3.0f }, Wui::Tr("panel.model.clips.scale", "Scale"), "", theme.TextMuted, theme.FontSizeCaption, theme, labelW - 12.0f);
				bool cscaleChanged = false;
				cscaleChanged |= Wui::DragFloat(ctx, Wui::HashId("model.cpose.sx"), { x + labelW, cy, compW, 20.0f }, snode.Scale.x, 0.01f, 0.001f, 100.0f, theme);
				cscaleChanged |= Wui::DragFloat(ctx, Wui::HashId("model.cpose.sy"), { x + labelW + compW + 4.0f, cy, compW, 20.0f }, snode.Scale.y, 0.01f, 0.001f, 100.0f, theme);
				cscaleChanged |= Wui::DragFloat(ctx, Wui::HashId("model.cpose.sz"), { x + labelW + (compW + 4.0f) * 2.0f, cy, compW, 20.0f }, snode.Scale.z, 0.01f, 0.001f, 100.0f, theme);
				if (cscaleChanged) InvalidatePoseAndBoundsCache();
				cy += 26.0f;

				const float kbtnW = (width - 24.0f) / 3.0f;
				if (Wui::Button(ctx, Wui::HashId("model.cpose.key_bone"), { x + 8.0f, cy, kbtnW, 22.0f },
					Wui::Tr("panel.model.anim.key_selected", "Key Bone (K)"), theme))
				{
					RecordKeyframeForNode(static_cast<uint32_t>(m_SelectedNode), m_AnimTime);
				}
				Wui::Tooltip(ctx, { x + 8.0f, cy, kbtnW, 22.0f }, Wui::Tr("panel.model.anim.key_selected_tip", "Record keyframe for selected bone at current time (K)"));

				if (Wui::Button(ctx, Wui::HashId("model.cpose.key_all"), { x + 8.0f + kbtnW + 4.0f, cy, kbtnW, 22.0f },
					Wui::Tr("panel.model.anim.key_all", "Key All (Shift+K)"), theme))
				{
					RecordKeyframeForAllNodes(m_AnimTime);
				}
				Wui::Tooltip(ctx, { x + 8.0f + kbtnW + 4.0f, cy, kbtnW, 22.0f }, Wui::Tr("panel.model.anim.key_all_tip", "Record keyframe for all skeleton nodes at current time (Shift+K)"));

				if (Wui::Button(ctx, Wui::HashId("model.cpose.reset_bind"), { x + 8.0f + (kbtnW + 4.0f) * 2.0f, cy, kbtnW, 22.0f },
					Wui::Tr("panel.model.clips.reset_pose", "Reset Pose"), theme))
				{
					if (!m_Data.Skins.empty())
					{
						const auto& skin = m_Data.Skins[0];
						for (size_t j = 0; j < skin.JointNodes.size(); ++j)
						{
							if (skin.JointNodes[j] == static_cast<uint32_t>(m_SelectedNode))
							{
								if (j < skin.BindTranslations.size()) snode.Translation = skin.BindTranslations[j];
								if (j < skin.BindRotations.size()) snode.Rotation = skin.BindRotations[j];
								if (j < skin.BindScales.size()) snode.Scale = skin.BindScales[j];
								m_SelectedNodeTranslation = snode.Translation;
								m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(snode.Rotation));
								m_SelectedNodeScale = snode.Scale;
								InvalidatePoseAndBoundsCache();
								break;
							}
						}
					}
				}
			}
			y += poseCardH + 10.0f;

			const std::string channelsTitle = Wui::TrFormat("panel.model.clips.channels_header", "Animated Channels ({count})",
				{ { "count", std::to_string(anim.Channels.size()) } });
			const std::string channelsTrailing = m_ShowAnimatedChannels
				? Wui::Tr("panel.model.clips.channels_collapse", "Collapse")
				: Wui::Tr("panel.model.clips.channels_expand", "Expand");
			const std::string channelsTip = Wui::Tr("panel.model.clips.channels_toggle.tip",
				"Show or hide the skeletal animation channel list (collapsed by default so controls below stay easy to reach).");
			Wui::CollapsibleHeader(ctx, Wui::HashId("model.clips.channels_toggle"), { x, y, width, 24.0f },
				channelsTitle, m_ShowAnimatedChannels, theme, "", channelsTrailing, channelsTip, theme.FontSizeSmall);
			y += 28.0f;

			if (m_ShowAnimatedChannels)
			{
				for (size_t ci = 0; ci < anim.Channels.size(); ++ci)
				{
					const auto& ch = anim.Channels[ci];
					const std::string bname = (ch.TargetNode < m_Data.Nodes.size())
						? m_Data.Nodes[ch.TargetNode].Name : ("node_" + std::to_string(ch.TargetNode));
					const char* pathTag = ch.Path == Asset::WModelIO::WModelAnimationPath::Translation ? " [T]"
						: (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation ? " [R]"
						: (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale ? " [S]" : ""));
					const std::string shownChannel = EllipsizeToWidthLocal(ctx, bname + pathTag,
						std::max(40.0f, width - 132.0f), theme.FontSizeCaption);
					const bool isSelectedBone = static_cast<int>(ch.TargetNode) == m_SelectedNode;

					const float chRowH = 24.0f;
					const Wui::WuiRect chRow { x, y, width, chRowH };
					Wui::PanelBackground(ctx, chRow, isSelectedBone ? Alpha(theme.Accent, 0.22f) : theme.CardBg, 3.0f);

					Wui::Label(ctx, { x + 8.0f, y + 4.0f }, shownChannel, isSelectedBone ? theme.Accent : theme.TextBright, theme.FontSizeCaption);

					const std::string kcountText = Wui::TrFormat("panel.model.clips.key_count", "{count} keys", { { "count", std::to_string(ch.Keys.size()) } });
					Wui::Label(ctx, { x + width - 116.0f, y + 4.0f }, kcountText, theme.TextMuted, theme.FontSizeCaption);

					if (Wui::Button(ctx, Wui::HashId(("model.ch.select." + std::to_string(ci)).c_str()),
						{ x + width - 50.0f, y + 2.0f, 44.0f, 20.0f }, Wui::Tr("panel.model.clips.edit", "Edit"), theme))
					{
						m_SelectedNode = static_cast<int>(ch.TargetNode);
						if (m_SelectedNode < static_cast<int>(m_Data.Nodes.size()))
						{
							const auto& snode = m_Data.Nodes[static_cast<size_t>(m_SelectedNode)];
							m_SelectedNodeTranslation = snode.Translation;
							m_SelectedNodeRotationEuler = glm::degrees(glm::eulerAngles(snode.Rotation));
							m_SelectedNodeScale = snode.Scale;
						}
					}

					y += chRowH + 4.0f;
				}
			}
		}

		if (m_Data.Animations.size() > 1)
		{
			y += 10.0f;
			Wui::SectionHeader(ctx, { x, y, width, 20.0f },
				Wui::TrFormat("panel.model.clips.other_header", "Other Clips ({count})", { { "count", std::to_string(m_Data.Animations.size()) } }), theme.TextMuted, theme);
			y += 24.0f;

			for (size_t index = 0; index < m_Data.Animations.size(); ++index)
			{
				if (static_cast<int>(index) == m_AnimClipIndex) continue;
				Asset::WModelAnimation& oanim = m_Data.Animations[index];

				const float oCardH = 32.0f;
				const Wui::WuiRect oCard { x, y, width, oCardH };
				Wui::PanelBackground(ctx, oCard, theme.CardBg, 3.0f);

				Wui::Label(ctx, { x + 8.0f, y + 8.0f }, oanim.Name, theme.Text, theme.FontSizeCaption);

				char durBuf[64];
				std::snprintf(durBuf, sizeof(durBuf), "%.2fs", oanim.Duration);
				Wui::Label(ctx, { x + width - 130.0f, y + 8.0f }, durBuf, theme.TextMuted, theme.FontSizeCaption);

				if (Wui::Button(ctx, Wui::HashId(("model.oclip.switch." + std::to_string(index)).c_str()),
					{ x + width - 70.0f, y + 5.0f, 60.0f, 22.0f }, Wui::Tr("panel.model.clips.switch", "Switch"), theme))
				{
					m_AnimClipIndex = static_cast<int>(index);
					m_AnimTime = 0.0f;
				}

				y += oCardH + 4.0f;
			}
		}

		y += 10.0f;
		if (m_IsWClipMode) DrawClipNotifiesAndMarkersCard(ctx, x, y, width, host, theme);
		y += 10.0f;
		DrawSkeletonRetargetCard(ctx, x, y, width, host, theme);

		y += 12.0f;
		m_TabContentHeight[4] = y - rect.Y;
		return y - rect.Y;
	}

	void ModelPreviewPanel::DrawClipNotifiesAndMarkersCard(Wui::WuiContext& ctx, float x, float& y, float width, PanelHost& host, const Wui::WuiTheme& theme)
	{
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float duration = (m_AnimClipIndex >= 0 && static_cast<size_t>(m_AnimClipIndex) < m_Data.Animations.size())
			? std::max(0.05f, m_Data.Animations[static_cast<size_t>(m_AnimClipIndex)].Duration) : 1.0f;

		const std::string hdr = Wui::TrFormat("panel.model.clip_meta.header", "Notify States ({notifies}) & Sync Markers ({markers})",
			{ { "notifies", std::to_string(m_EditingNotifyStates.size()) }, { "markers", std::to_string(m_EditingSyncMarkers.size()) } });
		Wui::SectionHeader(ctx, { x, y, width, 20.0f }, hdr, theme.Text, theme);
		y += 24.0f;

		const float exactH = pad * 2.0f
			+ (rowH + gap)
			+ (rowH + gap)
			+ static_cast<float>(m_EditingNotifyStates.size()) * ((rowH + gap) * 2.0f + gap)
			+ (rowH + gap)
			+ static_cast<float>(m_EditingSyncMarkers.size()) * (rowH + gap);

		const float cardStart = y;
		Wui::PanelBackground(ctx, { x, cardStart, width, exactH }, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, { x, cardStart, width, exactH }, theme.Border, theme.Radius, 1.0f);

		float cy = cardStart + pad;
		const float ix = x + pad;
		const float iw = std::max(120.0f, width - pad * 2.0f);

		const std::string saveLbl = m_ClipMetaDirty
			? Wui::Tr("panel.model.clip_meta.save_dirty", "Save .wclip •")
			: Wui::Tr("panel.model.clip_meta.save", "Save .wclip");
		const float saveW = std::max(96.0f, std::ceil((ctx.MeasureTextWidth(saveLbl, theme.FontSizeSmall) + 20.0f) / 4.0f) * 4.0f);
		Wui::Label(ctx, { ix, cy + (rowH - theme.FontSizeSmall) * 0.5f },
			Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.model.clip_meta.notifies_sub", "Timed Notify Windows"), std::max(60.0f, iw - saveW - gap), theme.FontSizeSmall),
			theme.TextMuted, theme.FontSizeSmall);
		const Wui::WuiRect saveRect { ix + iw - saveW, cy, saveW, rowH };
		if (Wui::ButtonEx(ctx, Wui::HashId("model.clip.save_meta"), saveRect, saveLbl, theme, m_IsWClipMode, m_IsWClipMode && m_ClipMetaDirty,
			m_IsWClipMode ? Wui::Tr("panel.model.clip_meta.save.tip", "Persist NotifyStates and SyncMarkers to this .wclip asset and hot-reload runtime caches.")
				: Wui::Tr("panel.model.clip_meta.save.disabled", "Export this embedded clip to a standalone .wclip first to persist NotifyStates and SyncMarkers.")))
		{
			SaveCurrentClipToFile();
			if (!m_StatusIsError)
			{
				host.RefreshAssetCatalog(m_LogicalPath);
				AnimGraphSystem::ClearCache();
			}
			host.Notify(m_Status);
		}
		cy += rowH + gap;

		const std::string addNsLbl = Wui::Tr("panel.model.clip_meta.add_notify", "+ Notify @ T");
		const float addBtnW = std::max(96.0f, std::ceil((ctx.MeasureTextWidth(addNsLbl, theme.FontSizeSmall) + 18.0f) / 4.0f) * 4.0f);
		const float halfInp = std::max(44.0f, (iw - addBtnW - gap * 2.0f) * 0.5f);
		Wui::TextFieldA11y nsNameA11y { Wui::Tr("panel.model.clip_meta.notify_name", "Notify Name"), Wui::Tr("panel.model.clip_meta.notify_name", "Notify Name") };
		Wui::TextFieldA11y nsPayA11y { Wui::Tr("panel.model.clip_meta.notify_payload", "Payload"), Wui::Tr("panel.model.clip_meta.notify_payload", "Payload") };
		const Wui::WuiId newNsNameId = Wui::HashId("model.clip.new_ns_name");
		const Wui::WuiId newNsPayId = Wui::HashId("model.clip.new_ns_payload");
		Wui::TextField(ctx, newNsNameId, { ix, cy, halfInp, rowH }, m_NewNotifyName, theme, nullptr, &nsNameA11y);
		if (ctx.Focus() == newNsNameId) ctx.SetTextInputActive(true);
		Wui::TextField(ctx, newNsPayId, { ix + halfInp + gap, cy, halfInp, rowH }, m_NewNotifyPayload, theme, nullptr, &nsPayA11y);
		if (ctx.Focus() == newNsPayId) ctx.SetTextInputActive(true);
		if (Wui::ButtonEx(ctx, Wui::HashId("model.clip.add_ns"), { ix + iw - addBtnW, cy, addBtnW, rowH }, addNsLbl, theme, true, false,
			Wui::Tr("panel.model.clip_meta.add_notify.tip", "Add a timed AnimationNotifyState window starting at the current preview playhead.")))
		{
			Asset::AnimationNotifyState ns;
			ns.NameStr = m_NewNotifyName.empty() ? "NotifyState" : m_NewNotifyName;
			ns.Name = StringPool::Get().InternName(ns.NameStr);
			ns.Payload = m_NewNotifyPayload;
			ns.StartTime = std::clamp(m_AnimTime, 0.0f, duration);
			ns.EndTime = std::clamp(ns.StartTime + std::min(0.25f, duration * 0.25f), ns.StartTime, duration);
			m_EditingNotifyStates.push_back(std::move(ns));
			ChangeModel(Animations);
		}
		cy += rowH + gap;

		for (size_t i = 0; i < m_EditingNotifyStates.size(); ++i)
		{
			auto& ns = m_EditingNotifyStates[i];
			const float delW = rowH;
			const float nameW = std::max(56.0f, (iw - delW - gap * 2.0f) * 0.5f);
			const Wui::WuiId nId = Wui::HashId(("model.clip.ns.name." + std::to_string(i)).c_str());
			const Wui::WuiId pId = Wui::HashId(("model.clip.ns.pay." + std::to_string(i)).c_str());
			if (Wui::TextField(ctx, nId, { ix, cy, nameW, rowH }, ns.NameStr, theme))
			{
				ns.Name = StringPool::Get().InternName(ns.NameStr);
				ChangeModel(Animations);
			}
			if (ctx.Focus() == nId) ctx.SetTextInputActive(true);
			if (Wui::TextField(ctx, pId, { ix + nameW + gap, cy, nameW, rowH }, ns.Payload, theme))
				ChangeModel(Animations);
			if (ctx.Focus() == pId) ctx.SetTextInputActive(true);
			if (Wui::ActionButton(ctx, Wui::HashId(("model.clip.ns.del." + std::to_string(i)).c_str()), { ix + iw - delW, cy, delW, rowH },
				"×", theme, true, Wui::Tr("panel.model.clip_meta.del_notify.tip", "Remove this NotifyState window."), true))
			{
				m_EditingNotifyStates.erase(m_EditingNotifyStates.begin() + static_cast<std::ptrdiff_t>(i));
				ChangeModel(Animations);
				break;
			}
			cy += rowH + gap;

			const std::string stLbl = Wui::Tr("panel.model.clip_meta.start", "Start (s)");
			const std::string etLbl = Wui::Tr("panel.model.clip_meta.end", "End (s)");
			const float stLblW = ctx.MeasureTextWidth(stLbl, theme.FontSizeCaption) + 6.0f;
			const float etLblW = ctx.MeasureTextWidth(etLbl, theme.FontSizeCaption) + 6.0f;
			const float tW = std::max(48.0f, (iw - stLblW - etLblW - gap * 2.0f) * 0.5f);
			Wui::Label(ctx, { ix, cy + (rowH - theme.FontSizeCaption) * 0.5f }, stLbl, theme.TextMuted, theme.FontSizeCaption);
			if (Wui::DragFloat(ctx, Wui::HashId(("model.clip.ns.st." + std::to_string(i)).c_str()), { ix + stLblW, cy, tW, rowH }, ns.StartTime, 0.01f, 0.0f, duration, theme))
			{
				ns.EndTime = std::max(ns.EndTime, ns.StartTime);
				ChangeModel(Animations);
			}
			const float etX = ix + stLblW + tW + gap * 2.0f;
			Wui::Label(ctx, { etX, cy + (rowH - theme.FontSizeCaption) * 0.5f }, etLbl, theme.TextMuted, theme.FontSizeCaption);
			if (Wui::DragFloat(ctx, Wui::HashId(("model.clip.ns.et." + std::to_string(i)).c_str()), { etX + etLblW, cy, tW, rowH }, ns.EndTime, 0.01f, ns.StartTime, duration, theme))
				ChangeModel(Animations);
			cy += rowH + gap * 2.0f;
		}

		const std::string addMkLbl = Wui::Tr("panel.model.clip_meta.add_marker", "+ Marker @ T");
		const float mkBtnW = std::max(96.0f, std::ceil((ctx.MeasureTextWidth(addMkLbl, theme.FontSizeSmall) + 18.0f) / 4.0f) * 4.0f);
		const float mkInpW = std::max(60.0f, iw - mkBtnW - gap);
		Wui::TextFieldA11y mkA11y { Wui::Tr("panel.model.clip_meta.marker_name", "Sync Marker Name"), Wui::Tr("panel.model.clip_meta.marker_name", "Sync Marker Name") };
		const Wui::WuiId newMkId = Wui::HashId("model.clip.new_mk_name");
		Wui::TextField(ctx, newMkId, { ix, cy, mkInpW, rowH }, m_NewMarkerName, theme, nullptr, &mkA11y);
		if (ctx.Focus() == newMkId) ctx.SetTextInputActive(true);
		if (Wui::ButtonEx(ctx, Wui::HashId("model.clip.add_mk"), { ix + iw - mkBtnW, cy, mkBtnW, rowH }, addMkLbl, theme, true, false,
			Wui::Tr("panel.model.clip_meta.add_marker.tip", "Add a SyncGroup phase marker (e.g. FootL / FootR) at the current preview playhead.")))
		{
			Asset::AnimationSyncMarker mk;
			mk.NameStr = m_NewMarkerName.empty() ? "FootL" : m_NewMarkerName;
			mk.Name = StringPool::Get().InternName(mk.NameStr);
			mk.Time = std::clamp(m_AnimTime, 0.0f, duration);
			m_EditingSyncMarkers.push_back(std::move(mk));
			ChangeModel(Animations);
		}
		cy += rowH + gap;

		for (size_t i = 0; i < m_EditingSyncMarkers.size(); ++i)
		{
			auto& mk = m_EditingSyncMarkers[i];
			const float delW = rowH;
			const float tW = 72.0f;
			const float nameW = std::max(60.0f, iw - delW - tW - gap * 2.0f);
			const Wui::WuiId mId = Wui::HashId(("model.clip.mk.name." + std::to_string(i)).c_str());
			if (Wui::TextField(ctx, mId, { ix, cy, nameW, rowH }, mk.NameStr, theme))
			{
				mk.Name = StringPool::Get().InternName(mk.NameStr);
				ChangeModel(Animations);
			}
			if (ctx.Focus() == mId) ctx.SetTextInputActive(true);
			if (Wui::DragFloat(ctx, Wui::HashId(("model.clip.mk.t." + std::to_string(i)).c_str()), { ix + nameW + gap, cy, tW, rowH }, mk.Time, 0.01f, 0.0f, duration, theme))
				ChangeModel(Animations);
			if (Wui::ActionButton(ctx, Wui::HashId(("model.clip.mk.del." + std::to_string(i)).c_str()), { ix + iw - delW, cy, delW, rowH },
				"×", theme, true, Wui::Tr("panel.model.clip_meta.del_marker.tip", "Remove this SyncMarker."), true))
			{
				m_EditingSyncMarkers.erase(m_EditingSyncMarkers.begin() + static_cast<std::ptrdiff_t>(i));
				ChangeModel(Animations);
				break;
			}
			cy += rowH + gap;
		}

		y = std::max(cardStart + exactH, cy + pad);
	}

	void ModelPreviewPanel::DrawSkeletonRetargetCard(Wui::WuiContext& ctx, float x, float& y, float width, PanelHost& host, const Wui::WuiTheme& theme)
	{
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const size_t shownPairs = m_RetargetMapComputed ? std::min<size_t>(m_RetargetMap.Mappings.size(), 8u) : 0u;

		Wui::SectionHeader(ctx, { x, y, width, 20.0f },
			Wui::Tr("panel.model.retarget.title", "Skeleton Retargeting"), theme.Text, theme);
		y += 24.0f;

		const float cardH = pad * 2.0f
			+ (rowH + gap) * 2.0f
			+ (m_RetargetStatus.empty() ? 0.0f : 20.0f)
			+ static_cast<float>(shownPairs) * 16.0f
			+ (m_LastRetargetedClipPath.empty() ? 0.0f : (rowH + gap));

		const float cardStart = y;
		Wui::PanelBackground(ctx, { x, cardStart, width, cardH }, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, { x, cardStart, width, cardH }, theme.Border, theme.Radius, 1.0f);

		float cy = cardStart + pad;
		const float ix = x + pad;
		const float iw = std::max(120.0f, width - pad * 2.0f);

		Editor::AssetFieldOptions options;
		options.Extensions = ".wskeleton";
		options.Owner = "model.retarget.target_skel/" + m_LogicalPath;
		options.Tooltip = Wui::Tr("panel.model.retarget.target_skel.tip", "Select the target skeleton.");
		if (Editor::AssetReferenceField(ctx, Wui::HashId(options.Owner.c_str()), { ix, cy, iw, rowH },
			Wui::Tr("panel.model.retarget.target_skel.label", "Target Skeleton (.wskeleton)"), m_RetargetTargetSkelPath, options, host))
		{
			m_RetargetMapComputed = false;
			m_RetargetMap = SkeletonRetargetMap();
			m_RetargetStatus.clear();
			m_RetargetStatusError = false;
			m_LastRetargetedClipPath.clear();
		}
		cy += rowH + gap;

		const auto resolveSourceSkeleton = [&](Asset::WSkeletonData& outSkel, std::string& outErr) -> bool
		{
			const std::string ext = LowerExtension(std::filesystem::u8path(m_LogicalPath));
			if (ext == ".wskeleton")
				return CaptureSkeleton(outSkel, outErr);
			if (ext == ".wclip")
			{
				Asset::WAnimationClipData cd;
				if (Asset::WAnimationClipIO::ReadFile(m_LogicalPath, cd, &outErr) && !cd.SkeletonPath.empty())
					if (Asset::WSkeletonIO::ReadFile(cd.SkeletonPath, outSkel, &outErr))
						return true;
			}
			if (m_DataValid)
			{
				std::vector<Asset::WAnimationClipData> dummyClips;
				Asset::WSkeletonIO::ExtractSkeletonAndClips(m_Data, outSkel, dummyClips);
				if (!outSkel.Bones.empty())
					return true;
			}
			outErr = Wui::Tr("panel.model.retarget.err_no_source", "Could not extract source skeleton.");
			return false;
		};

		const float halfW = std::max(60.0f, (iw - gap) * 0.5f);
		if (Wui::ButtonEx(ctx, Wui::HashId("model.retarget.automap"), { ix, cy, halfW, rowH },
			Wui::Tr("panel.model.retarget.automap", "Auto-Map Bones"), theme, true, false,
			Wui::Tr("panel.model.retarget.automap.tip", "Build an automatic humanoid bone mapping between the current skeleton and the target .wskeleton.")))
		{
			Asset::WSkeletonData srcSkel, dstSkel;
			std::string err;
			if (!resolveSourceSkeleton(srcSkel, err))
			{
				m_RetargetStatus = Wui::TrFormat("panel.model.retarget.status.automap_failed", "Auto-Map failed: {error}", { { "error", err } });
				m_RetargetStatusError = true;
			}
			else if (!Asset::WSkeletonIO::ReadFile(m_RetargetTargetSkelPath, dstSkel, &err))
			{
				m_RetargetStatus = Wui::TrFormat("panel.model.retarget.status.target_read_failed", "Target skeleton read failed: {error}", { { "error", err } });
				m_RetargetStatusError = true;
			}
			else
			{
				m_RetargetMap = SkeletonRetargeter::BuildAutoHumanoidMap(srcSkel, dstSkel);
				m_RetargetMapComputed = true;
				const float cov = dstSkel.Bones.empty() ? 0.0f : (100.0f * static_cast<float>(m_RetargetMap.Mappings.size()) / static_cast<float>(dstSkel.Bones.size()));
				char covBuf[32] = {};
				std::snprintf(covBuf, sizeof(covBuf), "%.0f", cov);
				m_RetargetStatus = Wui::TrFormat("panel.model.retarget.status.mapped", "Mapped {mapped} / {total} bones ({pct}% coverage)",
					{ { "mapped", std::to_string(m_RetargetMap.Mappings.size()) }, { "total", std::to_string(dstSkel.Bones.size()) }, { "pct", covBuf } });
				m_RetargetStatusError = m_RetargetMap.Mappings.empty();
			}
		}

		const bool hasClip = (m_AnimClipIndex >= 0 && static_cast<size_t>(m_AnimClipIndex) < m_Data.Animations.size());
		if (Wui::ButtonEx(ctx, Wui::HashId("model.retarget.export"), { ix + halfW + gap, cy, halfW, rowH },
			Wui::Tr("panel.model.retarget.export", "Retarget & Save .wclip"), theme, hasClip, false,
			hasClip ? Wui::Tr("panel.model.retarget.export.tip", "Retarget the active animation clip onto the target skeleton and write a new .wclip asset.")
				: Wui::Tr("panel.model.retarget.export.disabled", "Select an animation clip (or open a .wclip) first to retarget.")))
		{
			Asset::WSkeletonData srcSkel, dstSkel;
			std::string err;
			if (!resolveSourceSkeleton(srcSkel, err) || !Asset::WSkeletonIO::ReadFile(m_RetargetTargetSkelPath, dstSkel, &err))
			{
				m_RetargetStatus = Wui::TrFormat("panel.model.retarget.status.retarget_failed", "Retarget failed: {error}", { { "error", err } });
				m_RetargetStatusError = true;
			}
			else
			{
				if (!m_RetargetMapComputed)
				{
					m_RetargetMap = SkeletonRetargeter::BuildAutoHumanoidMap(srcSkel, dstSkel);
					m_RetargetMapComputed = true;
				}
				Asset::WAnimationClipData srcClip;
				bool gotSrcClip = false;
				if (m_IsWClipMode)
				{
					gotSrcClip = CaptureClip(srcClip);
				}
				else if (hasClip)
				{
					Asset::WSkeletonData dummySkel;
					std::vector<Asset::WAnimationClipData> extracted;
					Asset::WSkeletonIO::ExtractSkeletonAndClips(m_Data, dummySkel, extracted);
					const std::string& targetName = m_Data.Animations[static_cast<size_t>(m_AnimClipIndex)].Name;
					for (auto& c : extracted)
						if (c.Name == targetName) { srcClip = std::move(c); gotSrcClip = true; break; }
				}
				Asset::WAnimationClipData outClip;
				if (!gotSrcClip || !SkeletonRetargeter::RetargetClip(srcClip, srcSkel, dstSkel, m_RetargetMap, outClip))
				{
					m_RetargetStatus = Wui::Tr("panel.model.retarget.status.clip_failed", "Retarget failed (check bone mapping).");
					m_RetargetStatusError = true;
				}
				else
				{
					outClip.SkeletonPath = m_RetargetTargetSkelPath;
					std::filesystem::path outDir = World::Paths::AssetRoot() / "animation";
					std::error_code ec;
					std::filesystem::create_directories(outDir, ec);
					std::string stem = outClip.Name.empty() ? "retargeted_clip" : (outClip.Name + "_retargeted");
					for (char& ch : stem)
						if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) ch = '_';
					std::filesystem::path outPath = outDir / (stem + ".wclip");
					if (CreateClipFile(outPath, outClip, err))
					{
						const std::string rel = std::filesystem::relative(outPath, World::Paths::AssetRoot(), ec).generic_string();
						m_LastRetargetedClipPath = rel.empty() ? outPath.generic_string() : rel;
						host.RefreshAssetCatalog(m_LastRetargetedClipPath);
						m_RetargetStatus = Wui::TrFormat("panel.model.retarget.status.saved", "Saved retargeted clip: {path}", { { "path", m_LastRetargetedClipPath } });
						m_RetargetStatusError = false;
						host.Notify(m_RetargetStatus);
					}
					else
					{
						m_RetargetStatus = Wui::TrFormat("panel.model.retarget.status.write_failed", "Write failed: {error}", { { "error", err } });
						m_RetargetStatusError = true;
					}
				}
			}
		}
		cy += rowH + gap;

		if (!m_RetargetStatus.empty())
		{
			Wui::Label(ctx, { ix, cy + 2.0f },
				Wui::EllipsizeMiddleToWidth(ctx, m_RetargetStatus, iw, theme.FontSizeCaption),
				m_RetargetStatusError ? theme.Danger : theme.Success, theme.FontSizeCaption);
			cy += 20.0f;
		}
		if (m_RetargetMapComputed && shownPairs > 0u)
		{
			size_t drawn = 0;
			for (const auto& m : m_RetargetMap.Mappings)
			{
				if (drawn >= shownPairs) break;
				const std::string pairStr = "  " + m.SourceBoneName + " -> " + m.TargetBoneName;
				Wui::Label(ctx, { ix, cy }, Wui::EllipsizeMiddleToWidth(ctx, pairStr, iw, theme.FontSizeCaption), theme.TextMuted, theme.FontSizeCaption);
				cy += 16.0f;
				++drawn;
			}
		}
		if (!m_LastRetargetedClipPath.empty())
		{
			if (Wui::ButtonEx(ctx, Wui::HashId("model.retarget.open_out"), { ix, cy, iw, rowH },
				Wui::Tr("panel.model.retarget.open_out", "Open Retargeted Clip"), theme, true, false,
				Wui::Tr("panel.model.retarget.open_out.tip", "Open the exported retargeted .wclip asset in Model Preview.")))
				host.OpenModelPreview(m_LastRetargetedClipPath);
			cy += rowH + gap;
		}
		y = std::max(cardStart + cardH, cy + pad);
	}

	bool ModelPreviewPanel::CaptureClip(Asset::WAnimationClipData& clipData) const
	{
		if (!m_IsWClipMode || m_AnimClipIndex < 0 || static_cast<size_t>(m_AnimClipIndex) >= m_Data.Animations.size())
			return false;
		const auto& anim = m_Data.Animations[static_cast<size_t>(m_AnimClipIndex)];
		clipData = m_ClipSource;
		if (anim.Name != (clipData.Name.empty() ? std::filesystem::path(m_LogicalPath).stem().string() : clipData.Name))
			clipData.Name = anim.Name;
		if (anim.Duration != std::max(0.05f, clipData.Duration)) clipData.Duration = anim.Duration;
		clipData.Loop = m_AnimLoop;
		clipData.NotifyStates = m_EditingNotifyStates;
		clipData.SyncMarkers = m_EditingSyncMarkers;

		// A preview mesh may contain only a subset of the source skeleton. A
		// metadata edit must not rebuild source tracks from preview channels.
		for (const auto& ch : anim.Channels)
		{
			if (!m_EditedClipNodes.count(ch.TargetNode) || ch.TargetNode >= m_Data.Nodes.size())
				continue;
			const std::string boneName = m_Data.Nodes[ch.TargetNode].Name;
			if (boneName.empty())
				continue;

			Asset::AnimationChannel* targetCh = nullptr;
			for (auto& candidate : clipData.Channels)
			{
				if (candidate.BoneNameStr == boneName)
				{
					targetCh = &candidate;
					break;
				}
			}
			if (!targetCh)
			{
				Asset::AnimationChannel newCh;
				newCh.BoneName = StringPool::Get().InternName(boneName);
				newCh.BoneNameStr = boneName;
				clipData.Channels.push_back(std::move(newCh));
				targetCh = &clipData.Channels.back();
			}

			if (ch.Path == Asset::WModelIO::WModelAnimationPath::Translation)
			{
				targetCh->PositionKeys.clear();
				for (const auto& k : ch.Keys)
					targetCh->PositionKeys.push_back({ k.Time, glm::vec3(k.Value) });
			}
			else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Rotation)
			{
				targetCh->RotationKeys.clear();
				for (const auto& k : ch.Keys)
					targetCh->RotationKeys.push_back({ k.Time, glm::quat(k.Value.w, k.Value.x, k.Value.y, k.Value.z) });
			}
			else if (ch.Path == Asset::WModelIO::WModelAnimationPath::Scale)
			{
				targetCh->ScaleKeys.clear();
				for (const auto& k : ch.Keys)
					targetCh->ScaleKeys.push_back({ k.Time, glm::vec3(k.Value) });
			}
		}

		return true;
	}

	void ModelPreviewPanel::SaveCurrentClipToFile()
	{
		std::string error;
		Asset::WAnimationClipData draft, verify;
		const auto disk = ModelAssetTarget(m_LogicalPath);
		const auto bytes = CaptureClip(draft) ? Asset::WAnimationClipIO::SerializeEdits(draft,
			AssetBytes(m_AnimationBaseline), m_AnimationBaseline.size(), &error) : std::vector<uint8_t>();
		const auto encoded = AssetString(bytes);
		if (bytes.empty() || !Asset::WAnimationClipIO::Parse(bytes.data(), bytes.size(), verify, &error)
			|| !AssetDraftIO::Write(disk, encoded, error, &m_AnimationBaseline)
			|| !Asset::WAnimationClipIO::ReadFile(disk.string(), verify, &error)
			|| verify.Identity != draft.Identity || verify.Channels.size() != draft.Channels.size()
			|| verify.NotifyStates.size() != draft.NotifyStates.size() || verify.SyncMarkers.size() != draft.SyncMarkers.size())
		{
			m_Status = Wui::Tr("panel.model.clips.failure", "Save failed: ") + (error.empty() ? disk.u8string() : error);
			m_StatusIsError = true;
			return;
		}
		m_AnimationBaseline = encoded;
		m_ClipSource = std::move(verify);
		m_EditedClipNodes.clear();
		m_ModelChanges = 0;
		m_ClipMetaDirty = false;
		AnimationSystem::ClearCache();
		AnimGraphSystem::ClearCache();
		m_Status = Wui::Tr("panel.model.clips.saved_file", "Saved animation clip to ") + disk.u8string();
		m_StatusIsError = false;
	}

	void ModelPreviewPanel::ExportModelDialog(PanelHost& host)
	{
		const std::string ext = LowerExtension(std::filesystem::u8path(m_LogicalPath));
		if (ext != ".wmodel")
			return;

		const std::string defaultName = std::filesystem::path(m_LogicalPath).stem().string() + ".glb";
		const std::string picked = FileDialogs::SaveFile(
			"glTF Binary (*.glb)\0*.glb\0glTF 2.0 (*.gltf)\0*.gltf\0Wavefront OBJ (*.obj)\0*.obj\0All Files (*.*)\0*.*\0",
			defaultName, "glb");
		if (picked.empty())
			return;

		Asset::ModelExportOptions opts;
		opts.SearchRoots = { World::Paths::AssetRoot(), World::Paths::EngineContentRoot() };
		Asset::ModelExportResult res;
		std::string exportError;
		bool ok = false;
		if (EnsureFullModelDataLoaded())
			ok = Asset::ExportWModelData(m_Data, std::filesystem::path(picked), opts, &res, &exportError);
		else
			ok = Asset::ExportModelFile(m_LogicalPath, std::filesystem::path(picked), opts, &res, &exportError);

		if (ok)
		{
			m_Status = Wui::TrFormat("panel.model.export.done",
				"Exported model ({meshes} mesh, {materials} mat, {textures} tex) -> {path}",
				{
					{ "meshes", std::to_string(res.MeshCount) },
					{ "materials", std::to_string(res.MaterialCount) },
					{ "textures", std::to_string(res.TextureCount) },
					{ "path", picked }
				});
			m_StatusIsError = false;
			host.Notify(m_Status);
		}
		else
		{
			m_Status = Wui::TrFormat("panel.model.export.failed",
				"Export failed: {error}", { { "error", exportError } });
			m_StatusIsError = true;
		}
	}

	void ModelPreviewPanel::ExportActiveClipToWClip(PanelHost& host)
	{
		if (m_AnimClipIndex < 0 || static_cast<size_t>(m_AnimClipIndex) >= m_Data.Animations.size())
			return;

		const auto& anim = m_Data.Animations[static_cast<size_t>(m_AnimClipIndex)];
		std::string cleanName = anim.Name.empty() ? ("clip_" + std::to_string(m_AnimClipIndex)) : anim.Name;
		for (char& c : cleanName)
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') c = '_';

		std::filesystem::path dir = World::Paths::AssetRoot() / "animation";
		std::filesystem::path target = dir / (cleanName + ".wclip");

		Asset::WSkeletonData skeleton;
		std::vector<Asset::WAnimationClipData> extractedClips;
		std::string err;
		if (!Asset::WSkeletonIO::ExtractSkeletonAndClips(m_Data, skeleton, extractedClips, &err) || extractedClips.empty())
		{
			m_Status = Wui::Tr("panel.model.clips.export_failed", "Export failed: ") + err;
			m_StatusIsError = true;
			return;
		}
		const auto skelDisk = dir / (std::filesystem::path(m_LogicalPath).stem().string() + ".wskeleton");
		const auto skelPath = skelDisk.lexically_relative(Paths::AssetRoot()).generic_string();
		std::error_code existsError;
		if (std::filesystem::exists(target, existsError) || existsError)
		{
			m_Status = Wui::Tr("panel.model.clips.export_failed", "Export failed: ") + target.u8string();
			m_StatusIsError = true;
			return;
		}
		if (!std::filesystem::exists(skelDisk, existsError))
		{
			Asset::WSkeletonData check;
			skeleton.Identity = GenerateAssetId();
			const auto bytes = Asset::WSkeletonIO::Serialize(skeleton);
			if (!Asset::WSkeletonIO::Parse(bytes.data(), bytes.size(), check, &err)
				|| !AssetDraftIO::Write(skelDisk, AssetString(bytes), err, nullptr, true)
				|| !Asset::WSkeletonIO::ReadFile(skelDisk.string(), check, &err)
				|| Asset::WSkeletonIO::Serialize(check) != bytes)
			{
				m_Status = Wui::Tr("panel.model.clips.export_failed", "Export failed: ") + err;
				m_StatusIsError = true;
				return;
			}
			host.RefreshAssetCatalog(skelPath);
		}
		else
		{
			Asset::WSkeletonData existing;
			if (!Asset::WSkeletonIO::ReadFile(skelDisk.string(), existing, &err)
				|| skeleton.Bones.size() != existing.Bones.size()
				|| !std::equal(skeleton.Bones.begin(), skeleton.Bones.end(), existing.Bones.begin(),
					[](const auto& a, const auto& b) { return a.NameStr == b.NameStr && a.ParentIndex == b.ParentIndex; }))
			{
				m_Status = Wui::Tr("panel.model.clips.export_failed", "Export failed: ") + skelDisk.u8string() + " " + err;
				m_StatusIsError = true;
				return;
			}
		}

		Asset::WAnimationClipData toWrite;
		bool found = false;
		for (const auto& c : extractedClips)
		{
			if (c.Name == anim.Name)
			{
				toWrite = c;
				toWrite.SkeletonPath = skelPath;
				found = true;
				break;
			}
		}
		if (!found && !extractedClips.empty())
		{
			toWrite = extractedClips[static_cast<size_t>(m_AnimClipIndex % extractedClips.size())];
			toWrite.SkeletonPath = skelPath;
		}

		if (CreateClipFile(target, toWrite, err))
		{
			m_Status = Wui::Tr("panel.model.clips.exported", "Exported clip to ") + target.generic_string();
			m_StatusIsError = false;
			host.RefreshAssetCatalog(target.lexically_relative(Paths::AssetRoot()).generic_string());
		}
		else
		{
			m_Status = Wui::Tr("panel.model.clips.export_failed", "Export failed: ") + err;
			m_StatusIsError = true;
		}
	}

	void ModelPreviewPanel::CreateNewClipAsset(PanelHost& host)
	{
		std::string cleanName = m_NewClipNameBuffer.empty() ? "NewClip" : m_NewClipNameBuffer;
		for (char& c : cleanName)
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') c = '_';

		std::filesystem::path dir = World::Paths::AssetRoot() / "animation";
		std::filesystem::path target = dir / (cleanName + ".wclip");

		Asset::WAnimationClipData clip;
		clip.Name = cleanName;
		clip.Duration = std::max(0.1f, m_NewClipDurationBuffer);
		clip.SkeletonPath = m_IsWClipMode ? m_ClipSource.SkeletonPath
			: !m_BoneToNode.empty() ? m_LogicalPath : "engine/models/characters/mannequin.wskeleton";

		if (m_DataValid && !m_Data.Nodes.empty())
		{
			clip.Channels.reserve(m_Data.Nodes.size());
			for (const auto& node : m_Data.Nodes)
			{
				if (node.Name.empty()) continue;
				Asset::AnimationChannel ch;
				ch.BoneName = StringPool::Get().InternName(node.Name);
				ch.BoneNameStr = node.Name;
				ch.PositionKeys.push_back({ 0.0f, node.Translation });
				ch.RotationKeys.push_back({ 0.0f, node.Rotation });
				ch.ScaleKeys.push_back({ 0.0f, node.Scale });
				clip.Channels.push_back(std::move(ch));
			}
		}

		std::string err;
		if (CreateClipFile(target, clip, err))
		{
			m_Status = Wui::Tr("panel.model.clips.created", "Created animation clip: ") + target.generic_string();
			m_StatusIsError = false;
			m_NewClipOpen = false;
			const auto logical = target.lexically_relative(Paths::AssetRoot()).generic_string();
			host.RefreshAssetCatalog(logical);
			host.OpenModelPreview(logical);
		}
		else
		{
			m_Status = Wui::Tr("panel.model.clips.create_failed", "Creation failed: ") + err;
			m_StatusIsError = true;
		}
	}
}

namespace World
{
	void ModelPreviewPanel::BindDocumentView(EditorViewState& view)
	{
		view.Init(m_ViewId, view.Id);
		view.Fresh(m_ViewRevision);
		view.Copy(m_ViewNodeLayout);
		view.Copy(m_OrbitYaw, m_OrbitPitch, m_CameraDistance, m_MinDistance, m_MaxDistance, m_Focus,
			m_ShowGrid, m_ShowWireframe, m_ShowMesh, m_ShowGizmo, m_ShowBounds, m_LastCameraView,
			m_LastCameraProj, m_AnimPlaying, m_AnimLoop, m_AnimSpeed, m_AnimTime, m_AnimClipIndex,
			m_TimelineShowFrames, m_ActiveTab, m_TabScroll, m_TabContentHeight, m_RightPanelWidth,
			m_ActiveDomain, m_DomainSubTabs, m_SkeletonFilter, m_SkeletonCollapsed,
			m_SkeletonCollapsedNodes, m_SkeletonTreeScroll, m_SkeletonTreeContentHeight,
			m_NodeInspectorScroll, m_PreviewLODIndex, m_ShowBones, m_ShowBoneNames, m_ShowJointAxes,
			m_OccludeBackBounds, m_ToolbarCollapsed, m_ShowAnimatedChannels, m_ShowCollisionWireframe,
			m_PreviewRestPose, m_PreviewSkinningMode, m_PreviewMorphWeights, m_PreviewNodeEulerOffsets,
			m_HasPreviewPoseOffsetsCache);
		view.Init(m_SelectedNode, -1);
		view.Init(m_SelectedPsdSample, -1);
		view.Init(m_ClipRenameIndex, -1);
		view.Fresh(m_SelectedNodeParent, m_SelectedNodeTranslation,
			m_SelectedNodeRotationEuler, m_SelectedNodeScale, m_Orbiting, m_LastMouse, m_LastAnimClock,
			m_AnimClockValid, m_Scrubbing, m_DisplayModesOpen, m_CameraMenuOpen, m_NewClipOpen,
			m_SplitClipOpen, m_SplitStart, m_SplitEnd, m_ClipRenameBuffer, m_PendingPreviewCapture,
			m_PreviewCaptureFrame, m_PreviewCaptureWritten);
		view.Copy(m_NewClipNameBuffer, m_NewClipDurationBuffer, m_NewNotifyName,
			m_NewNotifyPayload, m_NewMarkerName);
		view.Fresh(m_PreviewWidth, m_PreviewHeight, m_PreviewTextureHandle, m_PreviewTextureId,
			m_UiTextureGeneration, m_GpuDevice, m_PreviewPass, m_PreviewFramebuffer, m_PreviewColor,
			m_PreviewEntityId, m_PreviewGBuffer, m_PreviewAlbedo, m_PreviewDepth, m_PreviewColorMsaa,
			m_PreviewEntityMsaa, m_PreviewGBufferMsaa, m_PreviewAlbedoMsaa, m_PreviewDepthMsaa,
			m_PreviewCommands, m_PreviewCameraBuffer, m_PreviewCameraSet, m_PreviewLineShader,
			m_PreviewLinePipeline, m_PreviewLineBuffers, m_PreviewLineCapacities, m_PreviewGridUploadedGen,
			m_PreviewGridUploadedVerts, m_CachedGridLines, m_GridCacheValid, m_CachedGridFocus,
			m_CachedGridDist, m_CachedGridAxisX, m_CachedGridAxisZ, m_GridCacheGen);
		view.ReleasePreview = [this](bool defer) {
			if (defer) m_NodeNames.erase(m_ViewId);
			auto& registry = Wui::WuiTextureRegistry::Get();
			if (m_PreviewTextureId && m_UiTextureGeneration == registry.Generation())
				registry.Update(m_PreviewTextureId, nullptr);
			m_PreviewTextureId = 0;
			ReleaseGpuResources(defer);
		};
	}
}
