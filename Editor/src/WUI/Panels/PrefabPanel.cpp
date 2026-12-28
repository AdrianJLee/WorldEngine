#include "wldpch.h"
#include "WUI/Common/PanelTargets.h"
#include "World/Core/StringPool.h"
#include "WUI/Panels/PrefabPanel.h"
#include "WUI/Panels/ViewportPanel.h"

#include "WUI/Common/EditorAssetCatalog.h"

#include "World/Core/Application.h"
#include "World/Asset/ScenePrefetch.h"
#include "World/Core/KeyCodes.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Gameplay/Prefab/PrefabTypes.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Utils/Paths.h"
#include "World/Renderer/Renderer.h"
#include "World/Scene/Components.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Scene/Systems/CameraSystem.h"
#include "World/Schema/Schema.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace World
{
	namespace
	{
		constexpr float kRowHeight = 22.0f;
		constexpr float kSectionHeaderHeight = 20.0f;
		constexpr float kTwoColumnMinWidth = 560.0f;
		constexpr double kDiskScanInterval = 2.0;
		constexpr double kStatusHoldInterval = 30.0;
		constexpr float kFieldRowHeight = 22.0f;
		constexpr float kReadOnlyLineHeight = 16.0f;
		constexpr float kVecFieldNarrowWidth = 180.0f;
		constexpr float kVecFieldSlotHeight = 20.0f;

		int VecFieldLayout(float controlWidth)
		{
			return controlWidth < kVecFieldNarrowWidth ? 1 : 0;
		}

		float VecRowHeight(float fieldsWidth)
		{
			const int rows = VecFieldLayout(fieldsWidth) == 1 ? 3 : 1;
			return kVecFieldSlotHeight * static_cast<float>(rows) + 2.0f;
		}
		constexpr float kPreviewTargetMaxSide = 2048.0f;
		constexpr float kPreviewTargetMinSide = 128.0f;
		constexpr float kPreviewPitchLimit = 1.55334f;

		uint32_t RequestedExtentForTarget(uint32_t target, float renderScale)
		{
			const float scale = renderScale > 0.0f ? renderScale : 1.0f;
			const long base = std::max(1L, std::lround(static_cast<double>(target) / scale));
			long best = base;
			long bestError = std::numeric_limits<long>::max();
			for (long candidate = std::max(1L, base - 3); candidate <= base + 3; ++candidate)
			{
				const long error = std::labs(std::lround(static_cast<double>(candidate) * scale)
					- static_cast<long>(target));
				if (error < bestError || (error == bestError && candidate < best))
				{
					bestError = error;
					best = candidate;
				}
			}
			return static_cast<uint32_t>(best);
		}

		double NowSeconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		std::string NormalizePath(std::string path)
		{
			std::replace(path.begin(), path.end(), '\\', '/');
			return path;
		}

		std::string TruncateUtf8(const std::string& text, std::size_t maxBytes)
		{
			if (text.size() <= maxBytes)
				return text;
			std::size_t cut = maxBytes;
			while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
				--cut;
			return text.substr(0, cut) + "…";
		}

		std::string FormatVec3(const glm::vec3& value)
		{
			char buffer[96] = {};
			std::snprintf(buffer, sizeof(buffer), "%.3g, %.3g, %.3g", value.x, value.y, value.z);
			return buffer;
		}

		std::string FormatFloat(float value, int decimals = 3)
		{
			char buffer[48] = {};
			std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
			return buffer;
		}

		std::string FormatSchemaValue(const Schema::Value& value, const Schema::FieldSchema* field)
		{
			return std::visit([field](const auto& item) -> std::string
			{
				using T = std::decay_t<decltype(item)>;
				if constexpr (std::is_same_v<T, std::monostate>)
				{
					return "(none)";
				}
				else if constexpr (std::is_same_v<T, bool>)
				{
					return item ? "true" : "false";
				}
				else if constexpr (std::is_same_v<T, std::string>)
				{
					return item.empty() ? "(empty)" : item;
				}
				else if constexpr (std::is_same_v<T, int8_t> || std::is_same_v<T, int16_t>
					|| std::is_same_v<T, int32_t> || std::is_same_v<T, int64_t>)
				{
					const int64_t asInt = static_cast<int64_t>(item);
					if (field && field->GetEnum)
					{
						if (const Schema::EnumSchema* enumSchema = field->GetEnum())
						{
							if (const char* name = enumSchema->FindName(asInt))
								return std::string(name);
						}
					}
					return std::to_string(asInt);
				}
				else if constexpr (std::is_same_v<T, uint8_t> || std::is_same_v<T, uint16_t>
					|| std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t>)
				{
					const int64_t asInt = static_cast<int64_t>(item);
					if (field && field->GetEnum)
					{
						if (const Schema::EnumSchema* enumSchema = field->GetEnum())
						{
							if (const char* name = enumSchema->FindName(asInt))
								return std::string(name);
						}
					}
					return std::to_string(item);
				}
				else if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>)
				{
					return FormatFloat(static_cast<float>(item), 2);
				}
				else if constexpr (std::is_same_v<T, glm::vec2>)
				{
					return "[" + FormatFloat(item.x, 2) + ", " + FormatFloat(item.y, 2) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::vec3>)
				{
					return "[" + FormatFloat(item.x, 2) + ", " + FormatFloat(item.y, 2) + ", "
						+ FormatFloat(item.z, 2) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::vec4>)
				{
					return "[" + FormatFloat(item.x, 2) + ", " + FormatFloat(item.y, 2) + ", "
						+ FormatFloat(item.z, 2) + ", " + FormatFloat(item.w, 2) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::ivec2>)
				{
					return "[" + std::to_string(item.x) + ", " + std::to_string(item.y) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::ivec3>)
				{
					return "[" + std::to_string(item.x) + ", " + std::to_string(item.y) + ", "
						+ std::to_string(item.z) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::ivec4>)
				{
					return "[" + std::to_string(item.x) + ", " + std::to_string(item.y) + ", "
						+ std::to_string(item.z) + ", " + std::to_string(item.w) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::uvec2>)
				{
					return "[" + std::to_string(item.x) + ", " + std::to_string(item.y) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::uvec3>)
				{
					return "[" + std::to_string(item.x) + ", " + std::to_string(item.y) + ", "
						+ std::to_string(item.z) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::uvec4>)
				{
					return "[" + std::to_string(item.x) + ", " + std::to_string(item.y) + ", "
						+ std::to_string(item.z) + ", " + std::to_string(item.w) + "]";
				}
				else if constexpr (std::is_same_v<T, glm::quat>)
				{
					return "[" + FormatFloat(item.w, 2) + ", " + FormatFloat(item.x, 2) + ", "
						+ FormatFloat(item.y, 2) + ", " + FormatFloat(item.z, 2) + "]";
				}
				else if constexpr (std::is_same_v<T, Schema::ValueList>)
				{
					return "[" + std::to_string(item.size()) + " items]";
				}
				else if constexpr (std::is_same_v<T, Schema::ValueMap>)
				{
					return "{" + std::to_string(item.size()) + " entries}";
				}
				else
				{
					return "(none)";
				}
			}, value);
		}

		constexpr const char* kTransformComponent = "Transform";
		constexpr const char* kMeshRendererComponent = "MeshRenderer";
		constexpr const char* kCameraComponent = "Camera";
		constexpr const char* kDirectionalLightComponent = "DirectionalLight";
		constexpr const char* kPointLightComponent = "PointLight";
		constexpr const char* kAmbientLightComponent = "AmbientLight";

		std::string LocalTimeStamp()
		{
			const std::time_t now = std::time(nullptr);
			std::tm local {};
			localtime_s(&local, &now);
			char buffer[32] = {};
			std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
			return buffer;
		}

		std::filesystem::path AbsoluteAssetPath(const std::string& logical)
		{
			if (logical.rfind("engine/", 0) == 0 || logical.rfind("Engine/", 0) == 0)
				return World::Paths::EngineContentRoot() / logical.substr(7);
			return World::Paths::AssetRoot() / logical;
		}

		bool AssetPathExists(const std::string& logical)
		{
			if (logical.empty())
				return true;
			std::error_code ec;
			return std::filesystem::is_regular_file(AbsoluteAssetPath(logical), ec);
		}

		bool ParseFloat3Text(const std::string& text, glm::vec3* out)
		{
			std::stringstream stream(text);
			std::string part;
			float values[3] = { 0.0f, 0.0f, 0.0f };
			int index = 0;
			while (std::getline(stream, part, ',') && index < 3)
				values[index++] = std::strtof(part.c_str(), nullptr);
			if (index == 0)
				return false;
			for (; index < 3; ++index)
				values[index] = 0.0f;
			*out = { values[0], values[1], values[2] };
			return true;
		}

		void RegisterNode(Wui::WuiId id, const char* kind, const Wui::WuiRect& rect, const std::string& label,
			const std::string& value, bool enabled, const std::string& tooltip, bool interactive)
		{
			if (id == 0)
				return;
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = enabled && interactive;
			Wui::WuiAccessibility::Get().Register(node);
		}

		bool PanelActionButton(Wui::WuiContext& ctx, const char* idText, const Wui::WuiRect& rect,
			const std::string& label, const std::string& tooltip, bool enabled, const Wui::WuiTheme& theme)
		{
			const bool hovered = ctx.IsHovered(rect);
			Wui::PanelBackground(ctx, rect,
				enabled ? (hovered ? theme.ButtonHover : theme.ButtonBg) : theme.PanelBg, 3.0f);
			Wui::HighlightOutline(ctx, rect, hovered && enabled ? theme.Accent : theme.Border, 3.0f, 1.0f);
			Wui::Label(ctx, { rect.X + 9.0f, rect.Y + (rect.H - 13.0f) * 0.5f }, label,
				enabled ? theme.Text : theme.TextDisabled, 13.0f);
			RegisterNode(Wui::HashId(idText), "button", rect, label, tooltip, enabled, tooltip, true);
			if (hovered)
			{
				if (enabled)
					ctx.SetCursor(Wui::WuiCursor::Hand);
				if (!tooltip.empty())
					ctx.SetTooltip(tooltip);
			}
			return PanelTargets::Existing(ctx, Wui::HashId(idText), rect, "button", theme, enabled).Activated;
		}

		struct RowSpec
		{
			std::string Id;
			std::string Label;
			std::string DisplayText;
			std::string Value;
			std::string Tooltip;
			bool Interactive = false;
		};

		int DrawRows(Wui::WuiContext& ctx, const Wui::WuiRect& viewport, float& scroll,
			const std::vector<RowSpec>& rows, int selected, const Wui::WuiTheme& theme,
			const std::string& emptyText)
		{
			if (rows.empty())
			{
				Wui::Label(ctx, { viewport.X + 4.0f, viewport.Y + 2.0f }, emptyText, theme.TextMuted, 12.0f);
				return -1;
			}
			const float contentHeight = kRowHeight * static_cast<float>(rows.size());
			Wui::BeginScrollArea(ctx, viewport, contentHeight, scroll, theme);
			int clicked = -1;
			for (std::size_t i = 0; i < rows.size(); ++i)
			{
				const Wui::WuiRect row { viewport.X, viewport.Y - scroll + kRowHeight * static_cast<float>(i),
					viewport.W, kRowHeight - 2.0f };
				const bool hovered = ctx.IsHovered(row);
				const bool isSelected = static_cast<int>(i) == selected;
				if (hovered && rows[i].Interactive)
					Wui::PanelBackground(ctx, row, theme.ButtonHover, 2.0f);
				else if (isSelected)
					Wui::PanelBackground(ctx, row, theme.Selection, 2.0f);
				const std::string& shown = rows[i].DisplayText.empty() ? rows[i].Label : rows[i].DisplayText;
				Wui::Label(ctx, { row.X + 6.0f, row.Y + 3.0f }, TruncateUtf8(shown, 110),
					isSelected ? theme.Text : theme.TextMuted, 12.0f);
				RegisterNode(Wui::HashId(rows[i].Id.c_str()), "list-row", row, rows[i].Label, rows[i].Value,
					true, rows[i].Tooltip, rows[i].Interactive);
				if (rows[i].Interactive && hovered)
				{
					ctx.SetCursor(Wui::WuiCursor::Hand);
					if (!rows[i].Tooltip.empty())
						ctx.SetTooltip(rows[i].Tooltip);
				}
				if (PanelTargets::Existing(ctx, PanelTargets::Id(rows[i].Id), row, "list-row", theme,
					rows[i].Interactive, PanelTargets::Id(rows[i].Label + "/" + rows[i].Value)).Activated)
					clicked = static_cast<int>(i);
			}
			Wui::EndScrollArea(ctx);
			return clicked;
		}
	}

	PrefabPanel::PrefabPanel(std::string logicalPath)
	{
		Renderer::RegisterDeviceReleaseHook(this, [this] { ReleasePreviewResources(); });
		m_LogicalPath = NormalizePath(std::move(logicalPath));
		m_PanelId = "prefab:" + m_LogicalPath;
		const std::string name = std::filesystem::path(m_LogicalPath).filename().string();
		m_PanelTitle = "Prefab - " + (name.empty() ? m_LogicalPath : name);
		m_Status = Wui::Tr("panel.prefab.status.loading", "Loading prefab...");
	}

	PrefabPanel::~PrefabPanel()
	{
		Renderer::UnregisterDeviceReleaseHook(this);
		ReleasePreviewResources();
	}

	bool PrefabPanel::ReloadNow(Scene* activeScene, std::string* message)
	{
		if (m_Dirty)
		{
			if (message)
				*message = Wui::Tr("panel.prefab.reload.dirty",
					"Not reloaded: this window has unsaved changes (Save or Revert first).");
			return true;
		}
		RefreshFromDisk(activeScene, true);
		m_PreviewFramed = false;
		if (message)
			*message = m_Status;
		return m_DocumentValid;
	}

	void PrefabPanel::RefreshFromDisk(Scene* activeScene, bool force)
	{
		if (m_Dirty && !force)
			return;
		const double now = NowSeconds();
		if (!force && now < m_NextDiskScan)
			return;
		m_NextDiskScan = now + kDiskScanInterval;
		const std::filesystem::path absolute = AbsoluteAssetPath(m_LogicalPath);
		std::error_code ec;
		const bool exists = std::filesystem::is_regular_file(absolute, ec);
		const auto stamp = exists ? std::filesystem::last_write_time(absolute, ec)
			: std::filesystem::file_time_type {};
		if (!force && m_Staging && m_DiskStampValid && exists == m_DiskExists
			&& (!exists || (!ec && stamp == m_DiskStamp)))
		{
			return;
		}
		LoadStaging(activeScene);
		m_DiskExists = exists;
		m_DiskStamp = stamp;
		m_DiskStampValid = !ec || !exists;
	}

	void PrefabPanel::LoadStaging(Scene* activeScene)
	{
		m_Staging = nullptr;
		m_Rows.clear();
		m_Assets.clear();
		m_DocumentValid = false;
		m_AssetWarning.clear();
		m_LastSavedText.clear();

		WorldContext* context = activeScene ? &activeScene->GetContext()
			: (Application::HasInstance() ? &Application::Get().GetContext() : nullptr);
		if (!context)
		{
			m_Status = Wui::Tr("panel.prefab.status.no_context", "Editor context is not ready yet");
			m_StatusIsError = true;
			return;
		}

		m_Staging = CreateRef<Scene>(*context);
		const std::filesystem::path absolute = AbsoluteAssetPath(m_LogicalPath);
		std::error_code ec;
		const bool onDisk = std::filesystem::is_regular_file(absolute, ec);

		SceneSerializer serializer(m_Staging);
		if (!serializer.Deserialize(absolute.string()))
		{
			const std::string reason = serializer.GetLastError();
			m_Status = onDisk
				? std::string(Wui::Tr("panel.prefab.status.parse_failed",
					"Not a parseable prefab document: ")) + reason
				: std::string(Wui::Tr("panel.prefab.status.missing", "Prefab file not found: ")) + m_LogicalPath;
			m_StatusIsError = true;
			m_Staging = nullptr;
			return;
		}

		m_DocumentValid = true;
		PrefetchSceneAssets(*context, *m_Staging);
		RebuildRows();
		m_Assets = CollectReferencedAssets();
		RefreshStatusText();
	}


	void PrefabPanel::RefreshStatusText()
	{
		if (!m_DocumentValid)
			return;
		if (!m_AssetWarning.empty())
		{
			m_Status = m_AssetWarning;
			m_StatusIsError = true;
			return;
		}
		if (m_Dirty)
		{
			m_Status = Wui::Tr("panel.prefab.status.edited",
				"Unsaved changes — Save writes them back into this .wprefab.");
			m_StatusIsError = false;
			return;
		}
		if (!m_LastSavedText.empty())
		{
			m_Status = m_LastSavedText;
			m_StatusIsError = false;
			return;
		}
		m_Status = std::to_string(m_Rows.size()) + " entities · "
			+ std::to_string(m_Assets.size()) + " referenced assets";
		m_StatusIsError = false;
	}

	void PrefabPanel::MarkDirty()
	{
		m_Dirty = true;
		m_LastSavedText.clear();
		m_Assets = CollectReferencedAssets();
		RefreshStatusText();
	}

	void PrefabPanel::RefreshAssetWarning()
	{
		m_AssetWarning.clear();
		if (!m_Staging)
			return;
		const entt::registry& registry = m_Staging->GetRegistry();
		const auto* entities = registry.storage<entt::entity>();
		if (!entities)
			return;
		const auto check = [this](AssetRef asset) -> bool
		{
			const std::string& path = StringPool::Get().PathOf(asset.Path);
				return false;
			m_AssetWarning = std::string(Wui::Tr("panel.prefab.status.asset_missing",
				"Warning: asset path not found in the content root: ")) + path;
			return true;
		};
		for (const entt::entity handle : *entities)
		{
			if (const auto* mesh = registry.try_get<MeshRendererComponent>(handle))
			{
				if (check(mesh->Mesh) || check(mesh->Material))
					return;
			}
			if (const auto* skinned = registry.try_get<SkinnedMeshRendererComponent>(handle))
			{
				if (check(skinned->Mesh) || check(skinned->Material))
					return;
			}
		}
	}

	entt::entity PrefabPanel::StagingRoot() const
	{
		if (!m_Staging)
			return entt::null;
		const entt::registry& registry = m_Staging->GetRegistry();
		for (const entt::entity handle : registry.view<UUIDComponent>())
		{
			const auto* hierarchy = registry.try_get<HierarchyComponent>(handle);
			if (!hierarchy || hierarchy->Parent == entt::null || !registry.valid(hierarchy->Parent))
				return handle;
		}
		return entt::null;
	}

	void PrefabPanel::DiscardUnsavedChanges()
	{
		m_Dirty = false;
		m_AssetWarning.clear();
		m_LastSavedText.clear();
		m_NextDiskScan = 0.0;
	}

	bool PrefabPanel::SaveToDisk(std::string* message)
	{
		if (!m_Staging)
		{
			if (message) *message = Wui::Tr("panel.prefab.save.no_document", "Nothing to save: the prefab could not be read");
			return false;
		}
		const entt::entity root = StagingRoot();
		if (root == entt::null)
		{
			if (message) *message = Wui::Tr("panel.prefab.save.no_root",
				"Cannot save: this prefab has no root entity to export");
			m_Status = *message;
			m_StatusIsError = true;
			return false;
		}
		const std::filesystem::path absolute = AbsoluteAssetPath(m_LogicalPath);
		std::string error;
		if (!Gameplay::SaveFromScene(*m_Staging, Entity(m_Staging.get(), root), absolute, &error))
		{
			m_Status = error.empty()
				? (std::string(Wui::Tr("panel.prefab.save.failed", "Save failed: ")) + m_LogicalPath)
				: error;
			m_StatusIsError = true;
			if (message) *message = m_Status;
			return false;
		}
		m_Dirty = false;
		m_LastSavedText = std::string(Wui::Tr("panel.prefab.status.saved", "Saved ")) + LocalTimeStamp();
		RefreshStatusText();
		m_NextDiskScan = NowSeconds() + kStatusHoldInterval;
		WLD_CORE_INFO("[prefab] window saved '{0}' (entities={1})", m_LogicalPath, m_Rows.size());
		if (message) *message = m_Status;
		return true;
	}

	bool PrefabPanel::RevertFromDisk(Scene* activeScene, std::string* message)
	{
		m_Dirty = false;
		m_AssetWarning.clear();
		m_LastSavedText.clear();
		LoadStaging(activeScene);
		if (!m_DocumentValid)
		{
			if (message) *message = m_Status;
			return false;
		}
		m_LastSavedText = Wui::Tr("panel.prefab.status.reverted",
			"Reverted: reloaded this asset from disk (unsaved edits discarded).");
		RefreshStatusText();
		m_NextDiskScan = NowSeconds() + kStatusHoldInterval;
		WLD_CORE_INFO("[prefab] window reverted '{0}'", m_LogicalPath);
		if (message) *message = m_Status;
		return true;
	}

	void PrefabPanel::RebuildRows()
	{
		m_Rows.clear();
		if (!m_Staging)
			return;
		const entt::registry& registry = m_Staging->GetRegistry();

		std::vector<entt::entity> handles;
		if (const auto* entities = registry.storage<entt::entity>())
			for (const entt::entity handle : *entities)
				handles.push_back(handle);

		std::unordered_map<entt::entity, std::vector<entt::entity>> children;
		std::vector<entt::entity> roots;
		for (const entt::entity handle : handles)
		{
			const auto* hierarchy = registry.try_get<HierarchyComponent>(handle);
			const bool hasParent = hierarchy && hierarchy->Parent != entt::null
				&& registry.valid(hierarchy->Parent);
			if (hasParent)
				children[hierarchy->Parent].push_back(handle);
			else
				roots.push_back(handle);
		}

		const Schema::SchemaRegistry& schemas = m_Staging->GetContext().Schemas();
		const auto componentCount = [&registry, &schemas](entt::entity handle)
		{
			std::size_t count = 0;
			for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
			{
				if (!schema || !schema->Storage)
					continue;
				const auto* storage = registry.storage(schema->Storage->ComponentId);
				if (storage && storage->contains(handle))
					++count;
			}
			return count;
		};

		constexpr int kMaxDepth = 64;
		std::function<void(entt::entity, int)> visit = [&](entt::entity handle, int depth)
		{
			if (depth > kMaxDepth)
				return;
			const auto* tag = registry.try_get<TagComponent>(handle);
			EntityRow row;
			row.Handle = handle;
			row.Name = (tag && !StringPool::Get().NameOf(tag->Tag).empty())
				? StringPool::Get().NameOf(tag->Tag) : ("Entity " + std::to_string(static_cast<uint32_t>(handle)));
			row.ComponentCount = componentCount(handle);
			row.Depth = depth;
			m_Rows.push_back(std::move(row));
			if (const auto found = children.find(handle); found != children.end())
				for (const entt::entity child : found->second)
					visit(child, depth + 1);
		};
		for (const entt::entity root : roots)
			visit(root, 0);
	}

	std::vector<std::string> PrefabPanel::BuildComponentSummary(std::size_t rowIndex) const
	{
		std::vector<std::string> lines;
		if (!m_Staging || rowIndex >= m_Rows.size())
			return lines;
		const entt::entity handle = m_Rows[rowIndex].Handle;
		const entt::registry& registry = m_Staging->GetRegistry();
		if (!registry.valid(handle))
			return lines;

		if (const auto* tag = registry.try_get<TagComponent>(handle))
			lines.push_back("Tag: " + StringPool::Get().NameOf(tag->Tag));
		if (const auto* transform = registry.try_get<TransformComponent>(handle))
			lines.push_back("Transform: T(" + FormatVec3(transform->Location) + ")  R("
				+ FormatVec3(transform->GetEulerAngles()) + ")  S(" + FormatVec3(transform->Scale) + ")");
		if (const auto* mesh = registry.try_get<MeshRendererComponent>(handle))
			lines.push_back("MeshRenderer: Primitive=" + std::string(PrimitiveShapeName(mesh->Primitive))
				+ "  Mesh=" + (mesh->Mesh.HasPath() ? StringPool::Get().PathOf(mesh->Mesh.Path) : std::string("(none)"))
				+ "  Material=" + (mesh->Material.HasPath() ? StringPool::Get().PathOf(mesh->Material.Path) : std::string("(none)")));
		if (const auto* skinned = registry.try_get<SkinnedMeshRendererComponent>(handle))
			lines.push_back("SkinnedMeshRenderer: Mesh="
				+ (skinned->Mesh.HasPath() ? StringPool::Get().PathOf(skinned->Mesh.Path) : std::string("(none)"))
				+ "  Material=" + (skinned->Material.HasPath() ? StringPool::Get().PathOf(skinned->Material.Path) : std::string("(none)")));
		if (const auto* camera = registry.try_get<CameraComponent>(handle))
		{
			const bool perspective = camera->Camera.m_ProjectionType == CameraSettings::ProjectionType::Perspective;
			lines.push_back(std::string("Camera: Projection=") + (perspective ? "Perspective" : "Orthographic")
				+ "  Fov=" + FormatFloat(camera->Camera.m_PerspectiveFOV, 1)
				+ "  Primary=" + (camera->Primary ? "yes" : "no"));
		}
		if (const auto* sprite = registry.try_get<SpriteComponent>(handle))
			lines.push_back("Sprite: TilingFactor=" + FormatFloat(sprite->TilingFactor, 2));
		return lines;
	}

	std::vector<std::string> PrefabPanel::BuildReadOnlySummary(entt::entity handle) const
	{
		std::vector<std::string> lines;
		if (!m_Staging)
			return lines;
		const entt::registry& registry = m_Staging->GetRegistry();
		if (!registry.valid(handle))
			return lines;

		const Schema::SchemaRegistry& schemas = m_Staging->GetContext().Schemas();
		for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
		{
			if (!schema || !schema->Storage)
				continue;
			const std::string& display = !schema->DisplayName.empty() ? schema->DisplayName : schema->Id.Name;
			const std::string shortName = display.find("::") != std::string::npos
				? display.substr(display.rfind("::") + 2)
				: display;
			const std::string typeName = schema->Id.Name.find("::") != std::string::npos
				? schema->Id.Name.substr(schema->Id.Name.rfind("::") + 2)
				: schema->Id.Name;
			if (shortName == "TransformComponent" || shortName == "MeshRendererComponent"
				|| shortName == "CameraComponent" || shortName == "DirectionalLightComponent"
				|| shortName == "PointLightComponent" || shortName == "AmbientLightComponent"
				|| shortName == "UUIDComponent" || shortName == "RelationshipComponent"
				|| shortName == "HierarchyComponent" || shortName == "HierarchyChildrenComponent"
				|| typeName == "TransformComponent" || typeName == "MeshRendererComponent"
				|| typeName == "CameraComponent" || typeName == "DirectionalLightComponent"
				|| typeName == "PointLightComponent" || typeName == "AmbientLightComponent"
				|| typeName == "UUIDComponent" || typeName == "RelationshipComponent"
				|| typeName == "HierarchyComponent" || typeName == "HierarchyChildrenComponent")
			{
				continue;
			}

			const auto* storage = registry.storage(schema->Storage->ComponentId);
			if (!storage || !storage->contains(handle))
				continue;

			const void* instance = storage->value(handle);
			if (!instance)
				continue;

			lines.push_back("• " + shortName);
			bool hasField = false;
			for (const Schema::FieldSchema& field : schema->Fields)
			{
				if (field.Meta.Transient)
					continue;
				const Schema::Value val = Schema::ReadSchemaField(field, instance);
				if (std::holds_alternative<std::monostate>(val))
					continue;
				const std::string fieldLabel = !field.Meta.DisplayName.empty() ? field.Meta.DisplayName : field.Name;
				lines.push_back("    " + fieldLabel + ": " + FormatSchemaValue(val, &field));
				hasField = true;
			}
			if (!hasField)
			{
				lines.push_back("    (present)");
			}
		}
		return lines;
	}

	bool PrefabPanel::SetEditableField(const std::string& component, const std::string& field,
		const std::string& value, const std::string& axis, std::string* message)
	{
		if (!m_Staging || m_SelectedRow < 0 || m_SelectedRow >= static_cast<int>(m_Rows.size()))
		{
			if (message) *message = "no entity selected in the prefab window";
			return false;
		}
		const entt::entity handle = m_Rows[static_cast<std::size_t>(m_SelectedRow)].Handle;
		entt::registry& registry = m_Staging->GetRegistry();
		if (!registry.valid(handle))
		{
			if (message) *message = "selected entity is no longer valid";
			return false;
		}
		const auto reject = [&](const char* reason)
		{
			if (message)
				*message = std::string(reason) + ": " + component + "." + field;
			return false;
		};
		const auto parseScalar = [&](float* out)
		{
			char* end = nullptr;
			const float parsed = std::strtof(value.c_str(), &end);
			if (!end || end == value.c_str() || *end != 0)
				return false;
			*out = parsed;
			return true;
		};

		if (component == kTransformComponent)
		{
			auto* transform = registry.try_get<TransformComponent>(handle);
			if (!transform)
				return reject("entity has no such component");
			glm::vec3 target;
			if (field == "Location") target = transform->Location;
			else if (field == "Rotation") target = transform->GetEulerAngles();
			else if (field == "Scale") target = transform->Scale;
			else return reject("field is not editable");
			if (axis == "x" || axis == "y" || axis == "z")
			{
				float scalar = 0.0f;
				if (!parseScalar(&scalar))
					return reject("value is not a number");
				target[axis == "x" ? 0 : (axis == "y" ? 1 : 2)] = scalar;
			}
			else if (!ParseFloat3Text(value, &target))
			{
				return reject("value is not a number");
			}
			if (field == "Location") transform->SetLocation(target);
			else if (field == "Rotation") transform->SetRotation(target);
			else transform->SetScale(target);
		}
		else if (component == kMeshRendererComponent)
		{
			auto* mesh = registry.try_get<MeshRendererComponent>(handle);
			if (!mesh)
				return reject("entity has no such component");
			if (field == "Primitive") { if (!ParsePrimitiveShape(value, &mesh->Primitive)) return reject("Primitive must be Cube/Sphere/Plane or 0/1/2"); }
			else if (field == "MeshPath") mesh->Mesh = AssetRef { value.empty() ? PathId() : StringPool::Get().InternPath(value), AssetId() };
			else if (field == "MaterialPath") mesh->Material = AssetRef { value.empty() ? PathId() : StringPool::Get().InternPath(value), AssetId() };
			else if (field == "MeshIndex")
			{
				float scalar = 0.0f;
				if (!parseScalar(&scalar))
					return reject("value is not a number");
				mesh->MeshIndex = static_cast<int32_t>(scalar);
			}
			else return reject("field is not editable");
			RefreshAssetWarning();
		}
		else if (component == kCameraComponent)
		{
			auto* camera = registry.try_get<CameraComponent>(handle);
			if (!camera)
				return reject("entity has no such component");
			float scalar = 0.0f;
			if (!parseScalar(&scalar))
				return reject("value is not a number");
			if (field == "Fov") camera->Camera.m_PerspectiveFOV = scalar;
			else if (field == "NearClip") camera->Camera.m_PerspectiveNearClip = scalar;
			else if (field == "FarClip") camera->Camera.m_PerspectiveFarClip = scalar;
			else return reject("field is not editable");
		}
		else if (component == kDirectionalLightComponent || component == kPointLightComponent
			|| component == kAmbientLightComponent)
		{
			glm::vec3* color = nullptr;
			float* intensity = nullptr;
			float* range = nullptr;
			if (auto* light = registry.try_get<DirectionalLightComponent>(handle);
				component == kDirectionalLightComponent && light)
			{
				color = &light->Color;
				intensity = &light->Intensity;
			}
			else if (auto* light = registry.try_get<PointLightComponent>(handle);
				component == kPointLightComponent && light)
			{
				color = &light->Color;
				intensity = &light->Intensity;
				range = &light->Range;
			}
			else if (auto* light = registry.try_get<AmbientLightComponent>(handle);
				component == kAmbientLightComponent && light)
			{
				color = &light->Color;
				intensity = &light->Intensity;
			}
			if (!color)
				return reject("entity has no such component");
			if (field == "Color")
			{
				glm::vec3 rgb;
				if (!ParseFloat3Text(value, &rgb))
					return reject("value is not a number");
				*color = rgb;
			}
			else if (field == "Intensity")
			{
				float scalar = 0.0f;
				if (!parseScalar(&scalar))
					return reject("value is not a number");
				*intensity = scalar;
			}
			else if (field == "Range" && range)
			{
				float scalar = 0.0f;
				if (!parseScalar(&scalar))
					return reject("value is not a number");
				*range = scalar;
			}
			else return reject("field is not editable");
		}
		else
		{
			return reject("component is not editable in the prefab window");
		}

		MarkDirty();
		RefreshStatusText();
		if (message)
			*message = "set " + component + "." + field + (axis.empty() ? "" : ("." + axis))
				+ " = " + value;
		return true;
	}

	std::vector<std::string> PrefabPanel::CollectReferencedAssets() const
	{
		std::vector<std::string> assets;
		if (!m_Staging)
			return assets;
		const entt::registry& registry = m_Staging->GetRegistry();
		const auto add = [&assets](AssetRef asset)
		{
			const std::string& path = StringPool::Get().PathOf(asset.Path);
			if (!asset.HasPath() || path.empty())
				return;
			if (std::find(assets.begin(), assets.end(), path) == assets.end())
				assets.push_back(path);
		};
		const auto* entities = registry.storage<entt::entity>();
		if (!entities)
			return assets;
		for (const entt::entity handle : *entities)
		{
			if (const auto* mesh = registry.try_get<MeshRendererComponent>(handle))
			{
				add(mesh->Mesh);
				add(mesh->Material);
			}
			if (const auto* skinned = registry.try_get<SkinnedMeshRendererComponent>(handle))
			{
				add(skinned->Mesh);
				add(skinned->Material);
			}
		}
		std::sort(assets.begin(), assets.end());
		return assets;
	}

	void PrefabPanel::RefreshInstances(Scene* scene)
	{
		m_Instances.clear();
		if (!scene)
			return;
		const Scene& sceneRef = *scene;
		const entt::registry& registry = sceneRef.GetRegistry();
		const std::string target = NormalizePath(m_LogicalPath);
		for (const Gameplay::PrefabInstanceRecord& record : sceneRef.PrefabInstances())
		{
			if (NormalizePath(record.PrefabPath) != target)
				continue;
			if (record.Root == entt::null || !registry.valid(record.Root))
				continue;
			InstanceRow row;
			row.Handle = record.Root;
			const auto* tag = registry.try_get<TagComponent>(record.Root);
			row.Name = (tag && !StringPool::Get().NameOf(tag->Tag).empty())
				? StringPool::Get().NameOf(tag->Tag) : ("Entity " + std::to_string(static_cast<uint32_t>(record.Root)));
			m_Instances.push_back(std::move(row));
		}
	}

	void PrefabPanel::SelectInstance(PanelHost& host, Scene* scene, entt::entity root)
	{
		if (!scene || root == entt::null)
			return;
		const entt::registry& registry = scene->GetRegistry();
		if (!registry.valid(root))
			return;
		host.SetSelectedEntity(Entity(scene, root));
		m_SelectedInstance = root;
	}

	void PrefabPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, { 0.10f, 0.105f, 0.115f, 1.0f });

		const Ref<Scene> activeScene = host.GetActiveScene();
		Scene* const scene = activeScene.get();
		RefreshFromDisk(scene, false);
		RefreshInstances(scene);
		if (!m_Rows.empty())
			m_SelectedRow = std::clamp(m_SelectedRow, 0, static_cast<int>(m_Rows.size()) - 1);
		else
			m_SelectedRow = 0;
		if (m_SelectedAsset >= static_cast<int>(m_Assets.size()))
			m_SelectedAsset = -1;

		const float pad = 8.0f;
		float y = rect.Y + 6.0f;

		const std::string fileName = std::filesystem::path(m_LogicalPath).filename().string();
		const std::string title = std::string(Wui::Tr("panel.prefab.title", "Prefab")) + ": "
			+ (fileName.empty() ? m_LogicalPath : fileName) + (m_Dirty ? " *" : "");
		if (rect.W >= 380.0f)
			Wui::Label(ctx, { rect.X + pad, y + 4.0f }, TruncateUtf8(title, 72), theme.Text, 14.0f);
		RegisterNode(Wui::HashId("prefab.title"), "title",
			{ rect.X + pad, y, std::max(0.0f, rect.W * 0.5f), 22.0f },
			Wui::Tr("panel.prefab.title", "Prefab"), title, true,
			Wui::Tr("panel.prefab.title.tooltip",
				"Editing this window writes back into the asset file (Save). A trailing * marks unsaved edits."),
			false);
		if (m_Dirty)
			RegisterNode(Wui::HashId("prefab.dirty"), "status",
				{ rect.X + pad, y + 22.0f, 120.0f, 14.0f },
				Wui::Tr("panel.prefab.dirty", "Unsaved changes"), "true", true,
				Wui::Tr("panel.prefab.dirty.tooltip",
					"This window has edits that are not written into the .wprefab yet; Save writes them, Revert reloads from disk."),
				false);

		const bool hasDocument = m_DocumentValid;
		const bool hasInstance = !m_Instances.empty();
		const bool readOnly = host.IsReadOnlyMode();
		const bool canPlace = hasDocument && !readOnly;
		const std::string unreadableHint = Wui::Tr("panel.prefab.blocked.unreadable",
			"Unavailable: this file is not a parseable prefab document (see the status line).");
		const std::string placeText = Wui::Tr("panel.prefab.place", "Place in Scene");
		const std::string editText = Wui::Tr("panel.prefab.edit", "Edit Prefab");
		const std::string locateText = Wui::Tr("panel.prefab.locate", "Locate Instance");
		const std::string saveText = Wui::Tr("panel.prefab.save", "Save");
		const std::string revertText = Wui::Tr("panel.prefab.revert", "Revert");
		const std::string placeHint = !hasDocument ? unreadableHint
			: (readOnly
				? Wui::Tr("panel.prefab.place.readonly",
					"Read-only while Play/Simulate is running; exit Play to place the prefab.")
				: Wui::Tr("panel.prefab.place.tooltip",
					"Instantiate this prefab into the current scene (world origin)."));
		const std::string editHint = hasDocument
			? Wui::Tr("panel.prefab.edit.tooltip",
				"Open this prefab in the full editor (better for large hierarchy reworks); saving there writes the asset back.")
			: unreadableHint;
		const std::string locateHint = hasInstance
			? Wui::Tr("panel.prefab.locate.tooltip",
				"Select this prefab's first instance root in the Hierarchy panel.")
			: Wui::Tr("panel.prefab.locate.disabled",
				"Disabled: the current scene has no instance of this prefab (use Place in Scene first).");
		const std::string saveHint = Wui::Tr("panel.prefab.save.tooltip",
			"Write the current values back into this .wprefab; the window goes clean afterwards.");
		const std::string revertHint = Wui::Tr("panel.prefab.revert.tooltip",
			"Discard the edits in this window and reload the asset from disk.");

		const float buttonH = 24.0f;
		float buttonRight = rect.X + rect.W - pad;
		const auto placeButton = [&](const char* id, const std::string& text, float& right, bool enabled,
			const std::string& hint)
		{
			const float width = std::max(96.0f, ctx.MeasureTextWidth(text, 13.0f) + 20.0f);
			const Wui::WuiRect button { right - width, y, width, buttonH };
			right = button.X - 6.0f;
			return PanelActionButton(ctx, id, button, text, hint, enabled, theme);
		};
		const bool saveClicked = m_Dirty
			? placeButton("prefab.save", saveText, buttonRight, hasDocument, saveHint) : false;
		const bool revertClicked = m_Dirty
			? placeButton("prefab.revert", revertText, buttonRight, true, revertHint) : false;
		const bool locateClicked = placeButton("prefab.locate", locateText, buttonRight, hasInstance, locateHint);
		const bool editClicked = placeButton("prefab.edit", editText, buttonRight, hasDocument, editHint);
		const bool placeClicked = placeButton("prefab.place", placeText, buttonRight, canPlace, placeHint);
		y += buttonH + 6.0f;

		if (saveClicked)
		{
			std::string message;
			if (!SaveToDisk(&message))
				host.Notify(message);
		}
		if (revertClicked)
		{
			std::string message;
			RevertFromDisk(scene, &message);
		}
		if (placeClicked)
		{
			std::string message;
			if (host.InstantiatePrefabAsset(m_LogicalPath, &message))
			{
				m_Status = message.empty() ? ("placed " + m_LogicalPath) : message;
				m_StatusIsError = false;
			}
			else
			{
				m_Status = message.empty() ? "place failed" : message;
				m_StatusIsError = true;
				host.Notify(m_Status);
			}
		}
		if (editClicked)
		{
			host.OpenPrefabEditor(m_LogicalPath);
			if (!m_Dirty)
			{
				m_Status = std::string(Wui::Tr("panel.prefab.status.editing", "Opened the edit session: "))
					+ m_LogicalPath;
				m_StatusIsError = false;
			}
		}
		if (locateClicked && hasInstance)
			SelectInstance(host, scene, m_Instances.front().Handle);

		const Wui::WuiRect statusRect { rect.X + pad, y, std::max(0.0f, rect.W - pad * 2.0f), 18.0f };
		RegisterNode(Wui::HashId("prefab.status"), "status", statusRect,
			Wui::Tr("panel.prefab.status", "Prefab status"), m_Status, true,
			m_StatusIsError ? m_Status : std::string(), false);
		Wui::Label(ctx, { statusRect.X + 1.0f, statusRect.Y + 2.0f }, TruncateUtf8(m_Status, 180),
			m_StatusIsError ? theme.Danger : theme.TextMuted, 12.0f);
		y += statusRect.H + 6.0f;

		const Wui::WuiRect content { rect.X + pad, y, std::max(0.0f, rect.W - pad * 2.0f),
			std::max(0.0f, rect.Y + rect.H - pad - y) };
		Wui::WuiRect previewRect = content;
		Wui::WuiRect treeRect = content;
		Wui::WuiRect editorRect = content;
		Wui::WuiRect assetsRect = content;
		Wui::WuiRect instancesRect = content;
		if (content.W >= kTwoColumnMinWidth)
		{
			const float leftWidth = std::clamp(content.W * 0.44f, 200.0f,
				std::max(200.0f, content.W - 240.0f));
			const float previewSide = std::clamp(leftWidth * 0.86f, 120.0f,
				std::max(120.0f, content.H * 0.58f));
			previewRect = { content.X, content.Y, leftWidth, previewSide };
			treeRect = { content.X, content.Y + previewSide + 6.0f, leftWidth,
				std::max(0.0f, content.H - previewSide - 6.0f) };
			const Wui::WuiRect right { content.X + leftWidth + 10.0f, content.Y,
				std::max(0.0f, content.W - leftWidth - 10.0f), content.H };
			const float editorHeight = std::floor(right.H * 0.56f);
			const float assetsHeight = std::floor(right.H * 0.18f);
			editorRect = { right.X, right.Y, right.W, editorHeight };
			assetsRect = { right.X, right.Y + editorHeight, right.W, assetsHeight };
			instancesRect = { right.X, right.Y + editorHeight + assetsHeight, right.W,
				std::max(0.0f, right.H - editorHeight - assetsHeight) };
		}
		else
		{
			const float previewSide = std::min(content.W, std::max(120.0f, content.H * 0.34f));
			previewRect = { content.X, content.Y, content.W, previewSide };
			const float restY = content.Y + previewSide + 6.0f;
			const float restH = std::max(0.0f, content.Y + content.H - restY);
			const float treeHeight = std::floor(restH * 0.22f);
			const float editorHeight = std::floor(restH * 0.44f);
			const float assetsHeight = std::floor(restH * 0.14f);
			treeRect = { content.X, restY, content.W, treeHeight };
			editorRect = { content.X, restY + treeHeight, content.W, editorHeight };
			assetsRect = { content.X, restY + treeHeight + editorHeight, content.W, assetsHeight };
			instancesRect = { content.X, restY + treeHeight + editorHeight + assetsHeight, content.W,
				std::max(0.0f, restH - treeHeight - editorHeight - assetsHeight) };
		}

		DrawPreview(ctx, previewRect, theme);
		DrawEntityTree(ctx, treeRect, theme);
		DrawEditableComponents(ctx, editorRect, theme);
		DrawAssets(ctx, assetsRect, theme);
		DrawInstances(ctx, instancesRect, host, scene, theme);
	}


	void PrefabPanel::EnsurePreviewResources()
	{
		const Rhi::Handle<Rhi::Device>& device = Renderer::GetDevice();
		if (!device)
			return;
		if (m_PreviewGpuDevice == device.get() && m_PreviewRenderer)
			return;
		ReleasePreviewResources();
		m_PreviewGpuDevice = device.get();
		m_PreviewRenderer = CreateRef<SceneRenderer>();
		m_PreviewRenderer->Init();
		m_PreviewSizeDirty = true;
	}

	void PrefabPanel::ReleasePreviewResources()
	{
		if (m_PreviewRenderer)
		{
			m_PreviewRenderer->Shutdown();
			m_PreviewRenderer.reset();
		}
		m_PreviewGpuDevice = nullptr;
		m_PreviewSizeDirty = true;
		m_PreviewTextureHandle = nullptr;
		m_UiTextureGeneration = 0;
	}

	void PrefabPanel::UpdatePreviewTargetSize(const Wui::WuiRect& view)
	{
		if (!m_PreviewRenderer)
			return;
		const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		const float pixelW = std::max(1.0f, view.W * uiScale);
		const float pixelH = std::max(1.0f, view.H * uiScale);
		const float longSide = std::max(pixelW, pixelH);
		float clampScale = 1.0f;
		if (longSide > kPreviewTargetMaxSide)
			clampScale = kPreviewTargetMaxSide / longSide;
		else if (longSide < kPreviewTargetMinSide)
			clampScale = kPreviewTargetMinSide / longSide;
		const uint32_t desiredW = static_cast<uint32_t>(
			std::max(1.0f, std::round(pixelW * clampScale)));
		const uint32_t desiredH = static_cast<uint32_t>(
			std::max(1.0f, std::round(pixelH * clampScale)));

		const float renderScale = std::clamp(RenderSettings::RenderScale(),
			Asset::RenderingSettings::MinRenderScale, Asset::RenderingSettings::MaxRenderScale);
		const uint32_t requestedW = RequestedExtentForTarget(desiredW, renderScale);
		const uint32_t requestedH = RequestedExtentForTarget(desiredH, renderScale);
		m_PreviewUiScale = uiScale;
		m_PreviewRenderScale = renderScale;
		if (!m_PreviewSizeDirty && requestedW == m_PreviewRequestedW
			&& requestedH == m_PreviewRequestedH)
			return;

		m_PreviewSizeDirty = false;
		m_PreviewRequestedW = requestedW;
		m_PreviewRequestedH = requestedH;
		m_PreviewRenderer->OnResize(requestedW, requestedH);
		m_PreviewTargetW = std::max(1u, m_PreviewRenderer->GetWidth());
		m_PreviewTargetH = std::max(1u, m_PreviewRenderer->GetHeight());
		WLD_CORE_INFO("[prefab] preview target {0}x{1} (view {2:.0f}x{3:.0f} design, uiScale={4:.2f}, "
			"renderScale={5:.2f}, requested={6}x{7})",
			m_PreviewTargetW, m_PreviewTargetH, view.W, view.H, uiScale, renderScale,
			requestedW, requestedH);
	}

	void PrefabPanel::PreviewFocusBounds(glm::vec3* center, float* radius) const
	{
		glm::vec3 minimum { 0.0f };
		glm::vec3 maximum { 0.0f };
		bool any = false;
		if (m_Staging)
		{
			const entt::registry& registry = m_Staging->GetRegistry();
			const auto* entities = registry.storage<entt::entity>();
			if (entities)
			{
				for (const entt::entity handle : *entities)
				{
					const auto* transform = registry.try_get<TransformComponent>(handle);
					if (!transform)
						continue;
					glm::mat4 matrix = transform->GetLocalMatrix();
					if (const auto* world = registry.try_get<WorldTransformComponent>(handle))
						matrix = world->Matrix;
					const glm::vec3 position { matrix[3] };
					const glm::vec3 half {
						std::max(0.5f, 0.5f * glm::length(glm::vec3(matrix[0]))),
						std::max(0.5f, 0.5f * glm::length(glm::vec3(matrix[1]))),
						std::max(0.5f, 0.5f * glm::length(glm::vec3(matrix[2]))) };
					if (!any)
					{
						minimum = position - half;
						maximum = position + half;
						any = true;
					}
					else
					{
						minimum = glm::min(minimum, position - half);
						maximum = glm::max(maximum, position + half);
					}
				}
			}
		}
		const glm::vec3 extent = any ? (maximum - minimum) * 0.5f : glm::vec3 { 1.0f };
		if (center)
			*center = any ? (minimum + maximum) * 0.5f : glm::vec3 { 0.0f };
		if (radius)
			*radius = std::max(0.5f, glm::length(extent));
	}

	void PrefabPanel::FramePreview()
	{
		glm::vec3 center { 0.0f };
		float radius = 2.0f;
		PreviewFocusBounds(&center, &radius);
		m_Focus = center;
		m_MinDistance = std::max(0.1f, radius * 0.5f);
		m_MaxDistance = std::max(4.0f, radius * 40.0f);
		m_CameraDistance = std::clamp(radius * 3.0f, m_MinDistance, m_MaxDistance);
		m_OrbitYaw = 0.6f;
		m_OrbitPitch = 0.25f;
		m_PreviewFramed = true;
	}

	std::string PrefabPanel::PreviewUnavailableReason() const
	{
		if (!m_DocumentValid || !m_Staging)
			return Wui::Tr("panel.prefab.preview.no_document",
				"Preview unavailable: this prefab could not be read (see the status line).");
		if (m_Rows.empty())
			return Wui::Tr("panel.prefab.preview.empty", "Preview unavailable: this prefab has no entities.");
		if (!Renderer::GetDevice())
			return Wui::Tr("panel.prefab.preview.no_device",
				"Preview unavailable: the graphics device is not ready yet.");
		if (!m_PreviewRenderer)
			return Wui::Tr("panel.prefab.preview.no_target",
				"Preview unavailable: the offscreen render target could not be created.");
		return {};
	}

	uint64_t PrefabPanel::RenderPreview()
	{
		if (!m_Staging || m_Rows.empty())
			return 0;
		EnsurePreviewResources();
		if (!m_PreviewRenderer)
			return 0;
		if (!m_PreviewFramed)
			FramePreview();
		const float distance = m_CameraDistance;
		const glm::vec3 eye {
			m_Focus.x + distance * std::cos(m_OrbitPitch) * std::sin(m_OrbitYaw),
			m_Focus.y + distance * std::sin(m_OrbitPitch),
			m_Focus.z + distance * std::cos(m_OrbitPitch) * std::cos(m_OrbitYaw) };
		const glm::mat4 view = glm::lookAt(eye, m_Focus, glm::vec3(0.0f, 1.0f, 0.0f));
		CameraSettings cameraSettings;
		cameraSettings.m_ProjectionType = CameraSettings::ProjectionType::Perspective;
		cameraSettings.m_PerspectiveFOV = 40.0f;
		cameraSettings.m_PerspectiveNearClip = std::max(0.01f, distance * 0.01f);
		cameraSettings.m_PerspectiveFarClip = distance * 4.0f + 100.0f;
		const float previewAspect = m_PreviewTargetH
			? static_cast<float>(m_PreviewTargetW) / static_cast<float>(m_PreviewTargetH) : 1.0f;
		const Camera camera(CameraSystem::ComputeProjection(cameraSettings, previewAspect));
		SceneRendererOptions options;
		options.ShowGrid = false;
		m_PreviewRenderer->BeginScene(m_Staging.get(), options);
		m_PreviewRenderer->SubmitScene(camera, glm::inverse(view));
		m_PreviewRenderer->EndScene();

		const Rhi::Handle<Rhi::Texture>& color = m_PreviewRenderer->GetColorTexture();
		if (!color)
			return 0;
		Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
		const bool generationChanged = registry.Generation() != m_UiTextureGeneration;
		if (m_PreviewTextureId == 0)
		{
			m_PreviewTextureId = registry.Register(color);
			m_UiTextureGeneration = registry.Generation();
			m_PreviewTextureHandle = color.get();
		}
		else if (generationChanged || m_PreviewTextureHandle != color.get())
		{
			registry.Update(m_PreviewTextureId, color);
			m_UiTextureGeneration = registry.Generation();
			m_PreviewTextureHandle = color.get();
		}
		return m_PreviewTextureId;
	}

	void PrefabPanel::DrawPreview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
	{
		const std::string header = Wui::Tr("panel.prefab.preview", "Preview");
		Wui::SectionHeader(ctx, { rect.X, rect.Y, rect.W, kSectionHeaderHeight }, header, theme.Accent, theme);
		const Wui::WuiRect view { rect.X, rect.Y + kSectionHeaderHeight + 1.0f, rect.W,
			std::max(0.0f, rect.H - kSectionHeaderHeight - 1.0f) };
		if (view.W <= 8.0f || view.H <= 8.0f)
			return;

		if (m_Staging && !m_Rows.empty())
		{
			EnsurePreviewResources();
			UpdatePreviewTargetSize(view);
		}
		const uint64_t textureId = RenderPreview();
		const std::string reason = textureId != 0 ? std::string() : PreviewUnavailableReason();
		if (textureId != 0)
		{
			const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
			const Wui::WuiRect pixelView {
				std::round(view.X * uiScale) / uiScale,
				std::round(view.Y * uiScale) / uiScale,
				static_cast<float>(std::lround(view.W * uiScale)) / uiScale,
				static_cast<float>(std::lround(view.H * uiScale)) / uiScale };
			Wui::Image(ctx, pixelView, textureId, ViewChrome::kPreviewImageUv, theme);
			if (ctx.Input().Wheel != 0.0f && ctx.IsHovered(view))
			{
				const float step = std::max(0.05f, m_CameraDistance * 0.1f);
				m_CameraDistance = std::clamp(m_CameraDistance - ctx.Input().Wheel * step,
					m_MinDistance, m_MaxDistance);
			}
			const auto orbit = ctx.RouteDragTarget(Wui::HashId("prefab.preview"), view, "image", true, PanelTargets::Id(m_LogicalPath));
			if (orbit.Pressed)
			{
				m_Orbiting = !orbit.DoubleClicked;
				m_LastMouse = orbit.PressPosition;
			}
			if (m_Orbiting && PanelTargets::Tracking(orbit))
			{
				const glm::vec2 position = PanelTargets::Position(orbit, ctx);
				ViewChrome::ApplyOrbitDrag(m_OrbitYaw, m_OrbitPitch, position - m_LastMouse, kPreviewPitchLimit);
				m_LastMouse = position;
			}
			if (!orbit.Held) m_Orbiting = false;
			if ((orbit.Activated && orbit.DoubleClicked) || (ctx.IsHovered(view) && !ctx.IsTextInputActive() && ctx.WasKeyPressed(KeyCodes::F)))
				FramePreview();
			if (ctx.IsHovered(view))
				ctx.SetCursor(m_Orbiting ? Wui::WuiCursor::Hand : Wui::WuiCursor::Arrow);
			glm::vec3 axisRight { 1.0f, 0.0f, 0.0f };
			glm::vec3 axisUp { 0.0f, 1.0f, 0.0f };
			ViewChrome::OrbitBasis(m_OrbitYaw, m_OrbitPitch, &axisRight, &axisUp, nullptr);
			const Wui::WuiRect axisRect = ViewChrome::DrawAxisIndicator(ctx, view, axisRight, axisUp);
			ViewChrome::RegisterAxisNode(axisRect, "prefab.axis",
				Wui::Tr("panel.prefab.axis", "Preview axes"),
				ViewChrome::AxisReadout(glm::degrees(m_OrbitYaw), glm::degrees(m_OrbitPitch), false),
				Wui::Tr("panel.prefab.axis.tooltip",
					"World axes in the preview corner: X red, Y green, Z blue. They follow the "
					"preview camera; yaw/pitch of that camera are in the value."));
		}
		else
		{
			Wui::Label(ctx, { view.X + 8.0f, view.Y + 8.0f }, TruncateUtf8(reason, 160), theme.TextMuted, 12.0f);
		}
		const std::string targetLabel = std::to_string(m_PreviewTargetW) + "×"
			+ std::to_string(m_PreviewTargetH) + "px";
		const float targetLabelW = ctx.MeasureTextWidth(targetLabel, 10.0f);
		Wui::Label(ctx, { view.X + std::max(4.0f, view.W - targetLabelW - 6.0f),
			view.Y + 4.0f }, targetLabel, theme.TextDisabled, 10.0f);
		const std::string hint = Wui::Tr("panel.prefab.preview.hint",
			"Drag = orbit, wheel = zoom, double-click or F = frame");
		Wui::Label(ctx, { view.X + 6.0f, view.Y + view.H - 15.0f }, TruncateUtf8(hint, 60),
			theme.TextDisabled, 11.0f);
		Wui::Tooltip(ctx, view, hint);

		RegisterNode(Wui::HashId("prefab.preview"), "image", view,
			Wui::Tr("panel.prefab.preview", "Preview"),
			textureId != 0 ? ("3D preview of " + m_LogicalPath) : reason, textureId != 0, hint, true);
		RegisterNode(Wui::HashId("prefab.preview.hint"), "text",
			{ view.X + 4.0f, view.Y + view.H - 16.0f, std::max(0.0f, view.W - 8.0f), 14.0f },
			Wui::Tr("panel.prefab.preview.hint", "Drag = orbit, wheel = zoom, double-click or F = frame"),
			hint, true, hint, false);
		char cameraText[192] = {};
		std::snprintf(cameraText, sizeof(cameraText),
			"yaw=%.2f pitch=%.2f pitchLimitDeg=89 dist=%.3f minDist=%.3f maxDist=%.3f focus=%.2f,%.2f,%.2f",
			m_OrbitYaw, m_OrbitPitch, m_CameraDistance, m_MinDistance, m_MaxDistance,
			m_Focus.x, m_Focus.y, m_Focus.z);
		RegisterNode(Wui::HashId("prefab.preview.camera"), "text",
			{ view.X + 4.0f, view.Y + 4.0f, std::max(0.0f, view.W - 8.0f), 14.0f },
			Wui::Tr("panel.prefab.preview.camera", "Preview camera"), cameraText, true, cameraText, false);
		char targetText[192] = {};
		std::snprintf(targetText, sizeof(targetText),
			"target=%ux%u view=%.0fx%.0f renderScale=%.2f uiScale=%.2f requested=%ux%u",
			m_PreviewTargetW, m_PreviewTargetH, view.W, view.H, m_PreviewRenderScale,
			m_PreviewUiScale, m_PreviewRequestedW, m_PreviewRequestedH);
		RegisterNode(Wui::HashId("prefab.preview.target"), "text",
			{ view.X + 4.0f, view.Y + 18.0f, std::max(0.0f, view.W - 8.0f), 14.0f },
			Wui::Tr("panel.prefab.preview.target", "Preview render target"), targetText, true,
			targetText, false);
	}

	void PrefabPanel::DrawEntityTree(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
	{
		const std::string header = std::string(Wui::Tr("panel.prefab.entities", "Entities")) + " ("
			+ std::to_string(m_Rows.size()) + ")";
		Wui::SectionHeader(ctx, { rect.X, rect.Y, rect.W, kSectionHeaderHeight }, header, theme.Accent, theme);
		RegisterNode(Wui::HashId("prefab.entities"), "list", { rect.X, rect.Y, rect.W, kSectionHeaderHeight },
			Wui::Tr("panel.prefab.entities", "Entities"), std::to_string(m_Rows.size()), true, std::string(), false);

		const Wui::WuiRect viewport { rect.X, rect.Y + kSectionHeaderHeight + 1.0f, rect.W,
			std::max(0.0f, rect.H - kSectionHeaderHeight - 1.0f) };
		std::vector<RowSpec> rows;
		rows.reserve(m_Rows.size());
		for (std::size_t i = 0; i < m_Rows.size(); ++i)
		{
			RowSpec row;
			row.Id = "prefab.entity." + std::to_string(i);
			row.Label = m_Rows[i].Name + " (" + std::to_string(m_Rows[i].ComponentCount) + " components)";
			row.DisplayText = std::string(static_cast<std::size_t>(std::max(0, m_Rows[i].Depth)) * 2, ' ')
				+ row.Label;
			row.Value = "#" + std::to_string(static_cast<uint32_t>(m_Rows[i].Handle));
			row.Tooltip = Wui::Tr("panel.prefab.entity_row.tooltip",
				"Click to select this entity and edit its components on the right.");
			row.Interactive = true;
			rows.push_back(std::move(row));
		}
		const std::string emptyText = m_DocumentValid
			? Wui::Tr("panel.prefab.entities.none", "This prefab has no entities")
			: Wui::Tr("panel.prefab.entities.unavailable", "No entities: the prefab could not be read");
		const int clicked = DrawRows(ctx, viewport, m_TreeScroll, rows, m_SelectedRow, theme, emptyText);
		if (clicked >= 0)
			m_SelectedRow = clicked;
	}


	float PrefabPanel::DrawVec3Row(Wui::WuiContext& ctx, float x, float y, float width, const char* idPrefix,
		const std::string& label, const std::string& tooltip, glm::vec3& value, float speed,
		const Wui::WuiTheme& theme, bool& changed)
	{
		const float labelWidth = std::clamp(width * 0.32f, 56.0f, 120.0f);
		Wui::Label(ctx, { x, y + 3.0f }, TruncateUtf8(label, 48), theme.TextMuted, 12.0f);
		const float fieldsWidth = std::max(60.0f, width - labelWidth);
		const int layout = VecFieldLayout(fieldsWidth);
		const Wui::WuiRect field { x + labelWidth, y, fieldsWidth, VecRowHeight(fieldsWidth) };
		if (Wui::Vec3Field(ctx, Wui::HashId(idPrefix), field, value, speed, 1.0f, -1.0f, theme, layout))
			changed = true;
		Wui::Tooltip(ctx, field, tooltip);
		return field.H;
	}

	float PrefabPanel::DrawScalarRow(Wui::WuiContext& ctx, float x, float y, float width, const char* idText,
		const std::string& label, const std::string& tooltip, float& value, float speed,
		float min, float max, const Wui::WuiTheme& theme, bool& changed)
	{
		const float labelWidth = std::clamp(width * 0.32f, 56.0f, 120.0f);
		Wui::Label(ctx, { x, y + 3.0f }, TruncateUtf8(label, 48), theme.TextMuted, 12.0f);
		const Wui::WuiRect ctrl { x + labelWidth, y, std::max(60.0f, width - labelWidth), 18.0f };
		if (Wui::DragFloat(ctx, Wui::HashId(idText), ctrl, value, speed, min, max, theme))
			changed = true;
		RegisterNode(Wui::HashId(idText), "drag-float", ctrl, label, FormatFloat(value), true, tooltip, true);
		Wui::Tooltip(ctx, ctrl, tooltip);
		return kFieldRowHeight;
	}

	float PrefabPanel::DrawColorRow(Wui::WuiContext& ctx, float x, float y, float width, const char* idText,
		const std::string& label, const std::string& tooltip, glm::vec4& value,
		const Wui::WuiTheme& theme, bool& changed)
	{
		const float labelWidth = std::clamp(width * 0.32f, 56.0f, 120.0f);
		Wui::Label(ctx, { x, y + 3.0f }, TruncateUtf8(label, 48), theme.TextMuted, 12.0f);
		const Wui::WuiRect ctrl { x + labelWidth, y, std::max(80.0f, width - labelWidth), 18.0f };
		if (Wui::ColorField(ctx, Wui::HashId(idText), ctrl, value, theme))
			changed = true;
		char buffer[16] = {};
		std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X%02X",
			static_cast<int>(std::lround(std::clamp(value.x, 0.0f, 1.0f) * 255.0f)),
			static_cast<int>(std::lround(std::clamp(value.y, 0.0f, 1.0f) * 255.0f)),
			static_cast<int>(std::lround(std::clamp(value.z, 0.0f, 1.0f) * 255.0f)),
			static_cast<int>(std::lround(std::clamp(value.w, 0.0f, 1.0f) * 255.0f)));
		RegisterNode(Wui::HashId(idText), "color", ctrl, label, buffer, true, tooltip, true);
		Wui::Tooltip(ctx, ctrl, tooltip);
		return kFieldRowHeight;
	}

	float PrefabPanel::DrawAssetRow(Wui::WuiContext& ctx, float x, float y, float width, const char* idText,
		const std::string& label, const std::string& tooltip, const std::string& assetType,
		AssetRef& value, const Wui::WuiTheme& theme, bool& changed)
	{
		const float labelWidth = std::clamp(width * 0.32f, 56.0f, 120.0f);
		Wui::Label(ctx, { x, y + 3.0f }, TruncateUtf8(label, 48), theme.TextMuted, 12.0f);
		const Wui::WuiRect ctrl { x + labelWidth, y, std::max(80.0f, width - labelWidth), 18.0f };
		const std::vector<std::string>& paths = Editor::AssetCatalog::PathsForName(assetType);
		std::vector<std::string> options;
		options.reserve(paths.size() + 2);
		options.push_back(Wui::Tr("panel.prefab.asset_none", "(none)"));
		options.insert(options.end(), paths.begin(), paths.end());
		const std::string current = StringPool::Get().PathOf(value.Path);
		int selected = 0;
		const auto found = std::find(paths.begin(), paths.end(), current);
		if (found != paths.end())
			selected = static_cast<int>(found - paths.begin()) + 1;
		else if (!current.empty())
		{
			options.push_back(current);
			selected = static_cast<int>(options.size()) - 1;
		}
		const int beforePick = selected;
		if (Wui::SearchableCombo(ctx, Wui::HashId(idText), ctrl, "", options, selected, theme)
			&& selected != beforePick)
		{
			const std::string picked = selected <= 0 ? std::string() : options[static_cast<std::size_t>(selected)];
			const PathId next = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
			if (next != value.Path)
				value.Identity = AssetId();
			value.Path = next;
			changed = true;
		}
		RegisterNode(Wui::HashId(idText), "searchable-combo", ctrl, label, StringPool::Get().PathOf(value.Path), true, tooltip, true);
		Wui::Tooltip(ctx, ctrl, tooltip);
		return kFieldRowHeight;
	}

	float PrefabPanel::EstimateEditorHeight() const
	{
		if (!m_DocumentValid || !m_Staging || m_SelectedRow < 0
			|| m_SelectedRow >= static_cast<int>(m_Rows.size()))
			return 40.0f;
		const entt::registry& registry = m_Staging->GetRegistry();
		const entt::entity handle = m_Rows[static_cast<std::size_t>(m_SelectedRow)].Handle;
		if (!registry.valid(handle))
			return 40.0f;
		constexpr float kSection = 20.0f;
		float height = 8.0f;
		if (registry.try_get<TransformComponent>(handle))
			height += kSection + kFieldRowHeight * 3.0f + 6.0f;
		if (registry.try_get<MeshRendererComponent>(handle))
			height += kSection + kFieldRowHeight * 4.0f + 6.0f;
		if (registry.try_get<CameraComponent>(handle))
			height += kSection + kFieldRowHeight * 3.0f + 6.0f;
		if (registry.try_get<DirectionalLightComponent>(handle))
			height += kSection + kFieldRowHeight * 2.0f + 6.0f;
		if (registry.try_get<PointLightComponent>(handle))
			height += kSection + kFieldRowHeight * 3.0f + 6.0f;
		if (registry.try_get<AmbientLightComponent>(handle))
			height += kSection + kFieldRowHeight * 2.0f + 6.0f;
		const std::vector<std::string> readOnly = BuildReadOnlySummary(handle);
		if (!readOnly.empty())
		{
			float roHeight = 0.0f;
			for (const std::string& line : readOnly)
			{
				if (line.rfind("• ", 0) == 0)
					roHeight += 3.0f;
				roHeight += kReadOnlyLineHeight;
			}
			height += kSection + roHeight + 8.0f;
		}
		return std::max(60.0f, height);
	}

	void PrefabPanel::DrawEditableComponents(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		const Wui::WuiTheme& theme)
	{
		const bool rowSelected = m_DocumentValid && m_SelectedRow >= 0
			&& m_SelectedRow < static_cast<int>(m_Rows.size());
		std::vector<std::string> summary;
		if (rowSelected)
			summary = BuildComponentSummary(static_cast<std::size_t>(m_SelectedRow));
		std::string joined;
		for (std::size_t i = 0; i < summary.size(); ++i)
		{
			if (i)
				joined += " | ";
			joined += summary[i];
		}
		if (joined.empty())
			joined = Wui::Tr("panel.prefab.no_components", "No components");
		RegisterNode(Wui::HashId("prefab.details"), "text",
			{ rect.X, rect.Y + kSectionHeaderHeight, rect.W,
				std::max(0.0f, rect.H - kSectionHeaderHeight) },
			Wui::Tr("panel.prefab.details", "Component summary"), joined, true, joined, false);

		const std::string header = std::string(Wui::Tr("panel.prefab.components", "Components")) + " ("
			+ std::to_string(summary.size()) + ")";
		Wui::SectionHeader(ctx, { rect.X, rect.Y, rect.W, kSectionHeaderHeight }, header, theme.Accent, theme);

		const Wui::WuiRect viewport { rect.X, rect.Y + kSectionHeaderHeight + 1.0f, rect.W,
			std::max(0.0f, rect.H - kSectionHeaderHeight - 1.0f) };
		if (viewport.H <= 8.0f || viewport.W <= 40.0f)
			return;
		const float x = viewport.X + 2.0f;
		const float width = std::max(40.0f, viewport.W - 4.0f);
		float contentHeight = EstimateEditorHeight();
		if (rowSelected && m_Staging)
		{
			const entt::entity selectedHandle = m_Rows[static_cast<std::size_t>(m_SelectedRow)].Handle;
			entt::registry& selectedRegistry = m_Staging->GetRegistry();
			if (selectedRegistry.valid(selectedHandle) && selectedRegistry.try_get<TransformComponent>(selectedHandle))
			{
				const float vecLabelWidth = std::clamp(width * 0.32f, 56.0f, 120.0f);
				const float vecFieldsWidth = std::max(60.0f, width - vecLabelWidth);
				contentHeight += 3.0f * (VecRowHeight(vecFieldsWidth) - kFieldRowHeight);
			}
		}
		Wui::BeginScrollArea(ctx, viewport, std::max(viewport.H, contentHeight), m_DetailsScroll, theme);
		float y = viewport.Y + 2.0f;
		if (!rowSelected || !m_Staging)
		{
			Wui::Label(ctx, { x, y }, Wui::Tr("panel.prefab.select_entity",
				"Select an entity to view and edit its components."), theme.TextMuted, 12.0f);
			Wui::EndScrollArea(ctx);
			return;
		}

		entt::registry& registry = m_Staging->GetRegistry();
		const entt::entity handle = m_Rows[static_cast<std::size_t>(m_SelectedRow)].Handle;
		if (!registry.valid(handle))
		{
			Wui::Label(ctx, { x, y }, Wui::Tr("panel.prefab.select_entity",
				"Select an entity to view and edit its components."), theme.TextMuted, 12.0f);
			Wui::EndScrollArea(ctx);
			return;
		}

		if (auto* transform = registry.try_get<TransformComponent>(handle))
		{
			Wui::SectionHeader(ctx, { x, y, width, 18.0f },
				Wui::Tr("panel.prefab.section.transform", "Transform"), theme.Accent, theme, 13.0f);
			y += 20.0f;
			bool changed = false;
			glm::vec3 location = transform->Location;
			y += DrawVec3Row(ctx, x, y, width, "prefab.field.TransformComponent.Location",
				Wui::Tr("panel.prefab.field.location", "Location"),
				Wui::Tr("panel.prefab.field.location.tooltip",
					"Local position in the parent's space (world units); drag a number or click it to type."),
				location, 0.1f, theme, changed);
			if (changed)
			{
				transform->SetLocation(location);
				MarkDirty();
				changed = false;
			}
			glm::vec3 rotation = transform->GetEulerAngles();
			y += DrawVec3Row(ctx, x, y, width, "prefab.field.TransformComponent.Rotation",
				Wui::Tr("panel.prefab.field.rotation", "Rotation"),
				Wui::Tr("panel.prefab.field.rotation.tooltip",
					"Local Euler rotation in degrees (X/Y/Z); the engine stores the equivalent quaternion."),
				rotation, 0.5f, theme, changed);
			if (changed)
			{
				transform->SetRotation(rotation);
				MarkDirty();
				changed = false;
			}
			glm::vec3 scale = transform->Scale;
			y += DrawVec3Row(ctx, x, y, width, "prefab.field.TransformComponent.Scale",
				Wui::Tr("panel.prefab.field.scale", "Scale"),
				Wui::Tr("panel.prefab.field.scale.tooltip",
					"Local scale per axis; 1,1,1 = unscaled, negative values mirror."),
				scale, 0.1f, theme, changed);
			if (changed)
			{
				transform->SetScale(scale);
				MarkDirty();
				changed = false;
			}
			y += 6.0f;
		}

		// ---- MeshRenderer:Primitive / Mesh / Material / MeshIndex ----
		if (auto* mesh = registry.try_get<MeshRendererComponent>(handle))
		{
			Wui::SectionHeader(ctx, { x, y, width, 18.0f },
				Wui::Tr("panel.prefab.section.mesh", "Mesh Renderer"), theme.Accent, theme, 13.0f);
			y += 20.0f;
			bool changed = false;
			{
				const std::vector<std::string> options { "Cube", "Sphere", "Plane" };
				int selected = static_cast<int>(mesh->Primitive);
				if (selected < 0 || selected >= static_cast<int>(options.size()))
					selected = 0;
				const int beforePick = selected;
				const float labelWidth = std::clamp(width * 0.32f, 56.0f, 120.0f);
				Wui::Label(ctx, { x, y + 3.0f },
					Wui::Tr("panel.prefab.field.primitive", "Primitive"), theme.TextMuted, 12.0f);
				const Wui::WuiRect ctrl { x + labelWidth, y, std::max(80.0f, width - labelWidth), 18.0f };
				if (Wui::Combo(ctx, Wui::HashId("prefab.field.MeshRendererComponent.Primitive"), ctrl, "",
					options, selected, theme) && selected != beforePick)
				{
					mesh->Primitive = static_cast<MeshRendererComponent::PrimitiveShape>(selected);
					changed = true;
				}
				RegisterNode(Wui::HashId("prefab.field.MeshRendererComponent.Primitive"), "combo", ctrl,
					Wui::Tr("panel.prefab.field.primitive", "Primitive"), PrimitiveShapeName(mesh->Primitive), true,
					Wui::Tr("panel.prefab.field.primitive.tooltip",
						"Built-in primitive used when Mesh Path is empty (cube / sphere / plane)."),
					true);
				Wui::Tooltip(ctx, ctrl, Wui::Tr("panel.prefab.field.primitive.tooltip",
					"Built-in primitive used when Mesh Path is empty (cube / sphere / plane)."));
			}
			y += kFieldRowHeight;
			y += DrawAssetRow(ctx, x, y, width, "prefab.field.MeshRendererComponent.MeshPath",
				Wui::Tr("panel.prefab.field.mesh_path", "Mesh Path"),
				Wui::Tr("panel.prefab.field.mesh_path.tooltip",
					"Imported model asset (.wmodel) relative to the project content root; empty = use Primitive. glTF/GLB must be imported first."),
				"Model", mesh->Mesh, theme, changed);
			y += DrawAssetRow(ctx, x, y, width, "prefab.field.MeshRendererComponent.MaterialPath",
				Wui::Tr("panel.prefab.field.material_path", "Material Path"),
				Wui::Tr("panel.prefab.field.material_path.tooltip",
					"Material asset (.wmat); overrides the entity Color and the model's own material slots."),
				"Material", mesh->Material, theme, changed);
			{
				const float labelWidth = std::clamp(width * 0.32f, 56.0f, 120.0f);
				Wui::Label(ctx, { x, y + 3.0f },
					Wui::Tr("panel.prefab.field.mesh_index", "Mesh Index"), theme.TextMuted, 12.0f);
				const Wui::WuiRect ctrl { x + labelWidth, y, std::max(60.0f, width - labelWidth), 18.0f };
				int64_t meshIndex = mesh->MeshIndex;
				if (Wui::DragInt(ctx, Wui::HashId("prefab.field.MeshRendererComponent.MeshIndex"), ctrl,
					meshIndex, 0, 1024, theme) && meshIndex != mesh->MeshIndex)
				{
					mesh->MeshIndex = static_cast<int32_t>(meshIndex);
					changed = true;
				}
				RegisterNode(Wui::HashId("prefab.field.MeshRendererComponent.MeshIndex"), "drag-int", ctrl,
					Wui::Tr("panel.prefab.field.mesh_index", "Mesh Index"),
					std::to_string(mesh->MeshIndex), true,
					Wui::Tr("panel.prefab.field.mesh_index.tooltip",
						"Selects which mesh inside a .wmodel this entity draws (ignored by built-in primitives)."),
					true);
				Wui::Tooltip(ctx, ctrl, Wui::Tr("panel.prefab.field.mesh_index.tooltip",
					"Selects which mesh inside a .wmodel this entity draws (ignored by built-in primitives)."));
				y += kFieldRowHeight;
			}
			if (changed)
			{
				RefreshAssetWarning();
				MarkDirty();
				changed = false;
			}
			y += 6.0f;
		}

		// ---- Camera:Fov / NearClip / FarClip ----
		if (auto* camera = registry.try_get<CameraComponent>(handle))
		{
			Wui::SectionHeader(ctx, { x, y, width, 18.0f },
				Wui::Tr("panel.prefab.section.camera", "Camera"), theme.Accent, theme, 13.0f);
			y += 20.0f;
			bool changed = false;
			float fov = camera->Camera.m_PerspectiveFOV;
			y += DrawScalarRow(ctx, x, y, width, "prefab.field.CameraComponent.Fov",
				Wui::Tr("panel.prefab.field.fov", "Fov"),
				Wui::Tr("panel.prefab.field.fov.tooltip",
					"Vertical field of view in degrees for the perspective projection (1..179)."),
				fov, 0.5f, 1.0f, 179.0f, theme, changed);
			if (changed)
			{
				camera->Camera.m_PerspectiveFOV = fov;
				MarkDirty();
				changed = false;
			}
			float nearClip = camera->Camera.m_PerspectiveNearClip;
			y += DrawScalarRow(ctx, x, y, width, "prefab.field.CameraComponent.NearClip",
				Wui::Tr("panel.prefab.field.near_clip", "Near Clip"),
				Wui::Tr("panel.prefab.field.near_clip.tooltip",
					"Near plane distance of the perspective projection; keep it as large as the scene allows."),
				nearClip, 0.01f, 0.001f, 1000.0f, theme, changed);
			if (changed)
			{
				camera->Camera.m_PerspectiveNearClip = nearClip;
				MarkDirty();
				changed = false;
			}
			float farClip = camera->Camera.m_PerspectiveFarClip;
			y += DrawScalarRow(ctx, x, y, width, "prefab.field.CameraComponent.FarClip",
				Wui::Tr("panel.prefab.field.far_clip", "Far Clip"),
				Wui::Tr("panel.prefab.field.far_clip.tooltip",
					"Far plane distance of the perspective projection (visible range end)."),
				farClip, 1.0f, 0.01f, 100000.0f, theme, changed);
			if (changed)
			{
				camera->Camera.m_PerspectiveFarClip = farClip;
				MarkDirty();
			}
			y += 6.0f;
		}

		const auto drawLightHeader = [&](const char* id, const char* fallback)
		{
			Wui::SectionHeader(ctx, { x, y, width, 18.0f }, Wui::Tr(id, fallback), theme.Accent, theme, 13.0f);
			y += 20.0f;
		};
		if (auto* light = registry.try_get<DirectionalLightComponent>(handle))
		{
			drawLightHeader("panel.prefab.section.directional_light", "Directional Light");
			bool changed = false;
			glm::vec4 color { light->Color, 1.0f };
			y += DrawColorRow(ctx, x, y, width, "prefab.field.DirectionalLightComponent.Color",
				Wui::Tr("panel.prefab.field.light_color", "Color"),
				Wui::Tr("panel.prefab.field.light_color.tooltip",
					"Linear color of the light (the shader decodes it with pow 2.2)."),
				color, theme, changed);
			if (changed)
			{
				light->Color = { color.x, color.y, color.z };
				MarkDirty();
				changed = false;
			}
			float intensity = light->Intensity;
			y += DrawScalarRow(ctx, x, y, width, "prefab.field.DirectionalLightComponent.Intensity",
				Wui::Tr("panel.prefab.field.intensity", "Intensity"),
				Wui::Tr("panel.prefab.field.intensity.tooltip", "Brightness multiplier applied to the light color."),
				intensity, 0.05f, 0.0f, 100.0f, theme, changed);
			if (changed)
			{
				light->Intensity = intensity;
				MarkDirty();
			}
			y += 6.0f;
		}
		if (auto* light = registry.try_get<PointLightComponent>(handle))
		{
			drawLightHeader("panel.prefab.section.point_light", "Point Light");
			bool changed = false;
			glm::vec4 color { light->Color, 1.0f };
			y += DrawColorRow(ctx, x, y, width, "prefab.field.PointLightComponent.Color",
				Wui::Tr("panel.prefab.field.light_color", "Color"),
				Wui::Tr("panel.prefab.field.light_color.tooltip",
					"Linear color of the light (the shader decodes it with pow 2.2)."),
				color, theme, changed);
			if (changed)
			{
				light->Color = { color.x, color.y, color.z };
				MarkDirty();
				changed = false;
			}
			float intensity = light->Intensity;
			y += DrawScalarRow(ctx, x, y, width, "prefab.field.PointLightComponent.Intensity",
				Wui::Tr("panel.prefab.field.intensity", "Intensity"),
				Wui::Tr("panel.prefab.field.intensity.tooltip", "Brightness multiplier applied to the light color."),
				intensity, 0.05f, 0.0f, 100.0f, theme, changed);
			if (changed)
			{
				light->Intensity = intensity;
				MarkDirty();
				changed = false;
			}
			float range = light->Range;
			y += DrawScalarRow(ctx, x, y, width, "prefab.field.PointLightComponent.Range",
				Wui::Tr("panel.prefab.field.range", "Range"),
				Wui::Tr("panel.prefab.field.range.tooltip",
					"Falloff radius in world units; attenuation is (1 - d/Range)^2."),
				range, 0.1f, 0.0f, 1000.0f, theme, changed);
			if (changed)
			{
				light->Range = range;
				MarkDirty();
			}
			y += 6.0f;
		}
		if (auto* light = registry.try_get<AmbientLightComponent>(handle))
		{
			drawLightHeader("panel.prefab.section.ambient_light", "Ambient Light");
			bool changed = false;
			glm::vec4 color { light->Color, 1.0f };
			y += DrawColorRow(ctx, x, y, width, "prefab.field.AmbientLightComponent.Color",
				Wui::Tr("panel.prefab.field.light_color", "Color"),
				Wui::Tr("panel.prefab.field.light_color.tooltip",
					"Linear ambient color added to every surface (the shader decodes it with pow 2.2)."),
				color, theme, changed);
			if (changed)
			{
				light->Color = { color.x, color.y, color.z };
				MarkDirty();
				changed = false;
			}
			float intensity = light->Intensity;
			y += DrawScalarRow(ctx, x, y, width, "prefab.field.AmbientLightComponent.Intensity",
				Wui::Tr("panel.prefab.field.intensity", "Intensity"),
				Wui::Tr("panel.prefab.field.intensity.tooltip", "Brightness multiplier applied to the light color."),
				intensity, 0.05f, 0.0f, 100.0f, theme, changed);
			if (changed)
			{
				light->Intensity = intensity;
				MarkDirty();
			}
			y += 6.0f;
		}

		const std::vector<std::string> readOnly = BuildReadOnlySummary(handle);
		if (!readOnly.empty())
		{
			const std::string readOnlyTitle = Wui::Tr("panel.prefab.readonly_section",
				"Other Components (read-only)");
			Wui::SectionHeader(ctx, { x, y, width, 18.0f },
				readOnlyTitle, theme.TextMuted, theme, 13.0f);
			RegisterNode(Wui::HashId("prefab.readonly_section"), "text", { x, y, width, 18.0f },
				readOnlyTitle, readOnlyTitle, true,
				Wui::Tr("panel.prefab.readonly_section.tooltip",
					"These components are shown as a read-only summary; edit them in the full editor."),
				false);
			y += 20.0f;
			for (const std::string& line : readOnly)
			{
				if (line.rfind("• ", 0) == 0)
				{
					y += 3.0f;
					Wui::Label(ctx, { x + 2.0f, y + 1.0f }, TruncateUtf8(line, 140), theme.Accent, 12.5f);
				}
				else if (line.rfind("    ", 0) == 0)
				{
					const size_t colon = line.find(':');
					if (colon != std::string::npos)
					{
						const std::string labelText = line.substr(0, colon + 1);
						std::string valueText = line.substr(colon + 1);
						if (!valueText.empty() && valueText.front() == ' ')
							valueText.erase(0, 1);
						Wui::Label(ctx, { x + 2.0f, y + 1.0f }, labelText, theme.TextMuted, 11.5f);
						const float labelWidth = ctx.MeasureTextWidth(labelText + " ", 11.5f);
						Wui::Label(ctx, { x + 2.0f + labelWidth, y + 1.0f }, TruncateUtf8(valueText, 140), theme.Text, 11.5f);
					}
					else
					{
						Wui::Label(ctx, { x + 2.0f, y + 1.0f }, TruncateUtf8(line, 140), theme.TextMuted, 11.5f);
					}
				}
				else
				{
					Wui::Label(ctx, { x + 2.0f, y + 1.0f }, TruncateUtf8(line, 140), theme.TextMuted, 12.0f);
				}
				y += kReadOnlyLineHeight;
			}
		}
		Wui::EndScrollArea(ctx);
	}

	void PrefabPanel::DrawAssets(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
	{
		const std::string header = std::string(Wui::Tr("panel.prefab.assets", "Referenced assets")) + " ("
			+ std::to_string(m_Assets.size()) + ")";
		Wui::SectionHeader(ctx, { rect.X, rect.Y, rect.W, kSectionHeaderHeight }, header, theme.Accent, theme);
		RegisterNode(Wui::HashId("prefab.assets"), "list", { rect.X, rect.Y, rect.W, kSectionHeaderHeight },
			Wui::Tr("panel.prefab.assets", "Referenced assets"), std::to_string(m_Assets.size()), true,
			Wui::Tr("panel.prefab.assets.tooltip",
				"Material/mesh logical paths referenced by this prefab (deduplicated, read-only)."), false);
		RegisterNode(Wui::HashId("prefab.assets.selected"), "text",
			{ rect.X + 4.0f, rect.Y + kSectionHeaderHeight, std::max(0.0f, rect.W - 4.0f), 16.0f },
			Wui::Tr("panel.prefab.assets.selected", "Selected asset path"),
			m_SelectedAsset >= 0 && m_SelectedAsset < static_cast<int>(m_Assets.size())
				? m_Assets[static_cast<std::size_t>(m_SelectedAsset)] : std::string(),
			true, std::string(), false);

		const Wui::WuiRect viewport { rect.X, rect.Y + kSectionHeaderHeight + 18.0f, rect.W,
			std::max(0.0f, rect.H - kSectionHeaderHeight - 18.0f) };
		std::vector<RowSpec> rows;
		rows.reserve(m_Assets.size());
		for (std::size_t i = 0; i < m_Assets.size(); ++i)
		{
			RowSpec row;
			row.Id = "prefab.assets." + std::to_string(i);
			row.Label = m_Assets[i];
			row.Value = "logical asset path";
			row.Tooltip = Wui::Tr("panel.prefab.asset_row.tooltip",
				"Click to select this logical path text (read-only list).");
			row.Interactive = true;
			rows.push_back(std::move(row));
		}
		const int clicked = DrawRows(ctx, viewport, m_AssetsScroll, rows, m_SelectedAsset, theme,
			Wui::Tr("panel.prefab.assets.none", "No material/mesh references"));
		if (clicked >= 0)
			m_SelectedAsset = clicked;
	}

	void PrefabPanel::DrawInstances(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
		Scene* scene, const Wui::WuiTheme& theme)
	{
		const std::string header = std::string(Wui::Tr("panel.prefab.instances", "Scene instances")) + " ("
			+ std::to_string(m_Instances.size()) + ")";
		Wui::SectionHeader(ctx, { rect.X, rect.Y, rect.W, kSectionHeaderHeight }, header, theme.Accent, theme);
		RegisterNode(Wui::HashId("prefab.instances"), "list", { rect.X, rect.Y, rect.W, kSectionHeaderHeight },
			Wui::Tr("panel.prefab.instances", "Scene instances"), std::to_string(m_Instances.size()), true,
			Wui::Tr("panel.prefab.instances.tooltip",
				"Instances of this prefab in the current scene; click a row to select its root."), false);

		const Wui::WuiRect viewport { rect.X, rect.Y + kSectionHeaderHeight + 1.0f, rect.W,
			std::max(0.0f, rect.H - kSectionHeaderHeight - 1.0f) };
		std::vector<RowSpec> rows;
		int selected = -1;
		rows.reserve(m_Instances.size());
		for (std::size_t i = 0; i < m_Instances.size(); ++i)
		{
			RowSpec row;
			row.Id = "prefab.instances.row." + std::to_string(i);
			row.Label = "#" + std::to_string(static_cast<uint32_t>(m_Instances[i].Handle)) + " "
				+ m_Instances[i].Name;
			row.Value = "instance root";
			row.Tooltip = Wui::Tr("panel.prefab.instance_row.tooltip",
				"Click to select this instance root in the Hierarchy panel.");
			row.Interactive = true;
			if (m_Instances[i].Handle == m_SelectedInstance)
				selected = static_cast<int>(i);
			rows.push_back(std::move(row));
		}
		const int clicked = DrawRows(ctx, viewport, m_InstancesScroll, rows, selected, theme,
			Wui::Tr("panel.prefab.instances.none", "No instance of this prefab in the current scene"));
		if (clicked >= 0)
			SelectInstance(host, scene, m_Instances[static_cast<std::size_t>(clicked)].Handle);
	}
}
