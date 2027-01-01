#include "World/Animation/Sequencer.h"
#include "App/NetworkPlaySession.h"
#include "WUI/Panels/SequencerPanel.h"
#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/MotionMatching.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Foliage/Foliage.h"
#include "World/Command/CommandHistory.h"
#include "World/Physics/PhysicsMaterial.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Physics/Physics3D.h"
#include "World/Audio/AudioSystem.h"
#include "World/Renderer/Tilemap.h"
#include "World/Renderer/Mesh.h"
#include "World/Asset/WModelIO.h"
#include "World/Renderer/MeshLOD.h"
#include "World/Renderer/MeshLODGenerator.h"
#include "World/Renderer/ParticleSystem.h"
#include "World/Renderer/ParticleAsset.h"
#include "World/Renderer/GIProbeSolver.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include <unordered_set>
#include "World/Core/StringPool.h"
#include "World/Utils/Paths.h"
#include "PropertiesPanel_Internal.h"
#include "WUI/Panels/ClothAuthoring.h"
#include "WUI/Panels/DeformableInspector.inl"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "World/Gameplay/Framework/BehaviorTreeSystem.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "NavMeshPanel.h"
#include "PCGEditorPanel.h"
#include "World/Level/WhiteboxBuilder.h"
#include "World/Level/Spline3D.h"
#include <chrono>
#include <future>
#include <mutex>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <type_traits>
#include "World/Environment/PCGBiome.h"
#include "World/Level/AI/EQSCoverSystem.h"
#include "World/Level/AI/EQS/EQSQuery.h"
#include "World/Level/AI/EQS/EQSAsset.h"
#include "World/Level/AI/EQS/EQSGenerator.h"
#include "World/Level/AI/EQS/EQSTest.h"
#include "World/Level/AI/EQS/EQSContext.h"
#include "World/Foliage/FoliageInteraction.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"
#include "WUI/Common/EQSPreviewState.h"

namespace
{
	// Presets share columns within a group. Their last row determines where the next group starts.
	struct InspectorPresetGrid
	{
		float Left, Top, Width;
		int Columns, Count;

		InspectorPresetGrid(const World::Wui::WuiRect& rect, float y, int count, float minWidth)
			: Left(rect.X + 12.0f), Top(y), Width(std::max(0.0f, rect.W - 24.0f)),
			  Columns(std::clamp(static_cast<int>((Width + 4.0f) / (minWidth + 4.0f)), 1, count)), Count(count)
		{
			if (count == 4 && Columns == 3) Columns = 2;
		}

		World::Wui::WuiRect Cell(int index) const
		{
			const float width = std::max(0.0f, (Width + 4.0f) / Columns - 4.0f);
			return { Left + (index % Columns) * (width + 4.0f), Top + (index / Columns) * 28.0f, width, 24.0f };
		}

		float Bottom() const { return Top + ((Count + Columns - 1) / Columns) * 28.0f; }
	};
}


namespace World
{
	struct FoliagePreviewState
	{
		bool Active = false;
		entt::entity TargetEntity = entt::null;
		glm::vec3 Displacement { 0.0f };
		glm::vec3 PushDirection { 1.0f, 0.0f, 0.0f };
		float PushMagnitude { 0.0f };
		float LastImpulseTime { 0.0f };
	};

	EQSPreviewState g_EQSPreviewState;
	FoliagePreviewState g_FoliagePreviewState;

namespace
{
	// Routed numeric widgets own the press/release edges. The panel still sees
	// the held state, and the widget may return a final value on the first
	// frame without it. Keep that frame in the same undo operation.
	struct InspectorDrag
	{
		Wui::WuiContext::EditBinding Binding {};
		uint64_t Mount = 0, Frame = 0;
		Wui::WuiId Field = 0;

		bool Update(const Wui::WuiContext& ctx, Wui::WuiId field)
		{
			const bool focused = field && field == ctx.Focus();
			const bool continued = focused && Field == field && Frame + 1 == ctx.Frame()
				&& Binding == ctx.CurrentEditBinding() && Mount == ctx.Mount() && !ctx.Input().MouseClicked[0];
			Binding = ctx.CurrentEditBinding();
			Mount = ctx.Mount();
			Frame = ctx.Frame();
			Field = focused && ctx.Input().MouseDown[0] && ctx.IsTextInputActive() ? field : 0;
			return continued;
		}
	};

	template<typename T, typename = void>
	struct HasCollisionMember : std::false_type {};

	template<typename T>
	struct HasCollisionMember<T, std::void_t<decltype(std::declval<T>().Collision)>> : std::true_type {};

	// A picker can trigger a component reallocation or a script reload. History
	// owns values and resolves the destination again, never a component pointer.
	class InspectorChange final : public IEditorCommand
	{
	public:
		using Apply = std::function<void(Entity, bool)>;
		InspectorChange(const Ref<Scene>& scene, Entity owner, Apply change, std::string name, bool exact)
			: m_Scene(scene), m_Uuid(owner.GetComponent<UUIDComponent>().ID),
			  m_Exact(exact ? owner : Entity{}), m_Change(std::move(change)), m_Name(std::move(name)) {}
		void Execute() override { Restore(true); }
		void Undo() override { Restore(false); }
		std::string_view GetName() const override { return m_Name; }

	private:
		void Restore(bool forward)
		{
			auto scene = m_Scene.lock();
			if (!scene || scene->IsActive()) return;
			Entity owner = scene->GetEntityByUUID(m_Uuid);
			if (owner.IsValid() && (m_Exact == Entity{} || m_Exact == owner)) m_Change(owner, forward);
		}
		std::weak_ptr<Scene> m_Scene;
		uint64_t m_Uuid;
		Entity m_Exact;
		Apply m_Change;
		std::string m_Name;
	};

	void RememberInspectorEdit(PanelHost& host, Entity owner, InspectorChange::Apply change,
		std::string name = {}, bool exact = true)
	{
		const auto scene = host.GetActiveScene();
		if (!scene || !owner.IsValid() || owner.GetScene() != scene.get() || !owner.HasComponent<UUIDComponent>()) return;
		if (name.empty()) name = Wui::Tr("panel.properties.asset.edit", "Change asset reference");
		host.PushCommand(std::make_unique<InspectorChange>(scene, owner, std::move(change), std::move(name), exact));
	}

	void RememberSchemaEdit(PanelHost& host, Wui::WuiContext& ctx, Entity owner, const Schema::TypeSchema& schema,
		const void* component, const Schema::ValueMap& before, bool pinned)
	{
		// Include the sprite name and imported physics coefficients in the same
		// operation, without rolling back unrelated edits made after this one.
		Schema::ValueMap previous, next;
		const auto after = std::get<Schema::ValueMap>(Schema::ReadStructValue(schema, component));
		for (const auto& field : schema.Fields)
		{
			const auto a = before.find(field.Name), b = after.find(field.Name);
			if (a == before.end() || b == after.end() || a->second == b->second) continue;
			previous.emplace(*a);
			next.emplace(*b);
			if (!field.GetAssetIdentity) continue;
			const auto key = field.Name + "Id";
			if (const auto id = before.find(key); id != before.end()) previous.emplace(*id);
			if (const auto id = after.find(key); id != after.end()) next.emplace(*id);
		}
		if (previous.empty()) return;
		struct SchemaEdit
		{
			InspectorDrag Drag;
			std::weak_ptr<Schema::ValueMap> End;
			const IEditorCommand* Command = nullptr;
		};
		auto& edit = ctx.Persist<SchemaEdit>(Wui::HashId(("properties.edit." + schema.Id.Name).c_str()), {});
		const auto latest = host.GetCommandHistory().LatestUndoCommand();
		const bool continued = edit.Drag.Update(ctx, ctx.Focus());
		if (pinned && continued && latest && latest == edit.Command)
		{
			if (auto end = edit.End.lock(); end && *end == previous)
			{
				*end = std::move(next);
				return;
			}
		}
		auto end = std::make_shared<Schema::ValueMap>(std::move(next));
		RememberInspectorEdit(host, owner, [type = schema.Id.Name, previous = std::move(previous),
			end](Entity entity, bool forward) {
			const auto* current = entity.GetScene()->GetContext().Schemas().Find(type);
			if (!current || !current->Storage) return;
			void* target = entity.GetComponent(current->Storage->ComponentId);
			if (!target) return;
			const auto& expected = forward ? previous : *end;
			const auto live = std::get<Schema::ValueMap>(Schema::ReadStructValue(*current, target));
			for (const auto& [name, value] : expected)
			{
				const auto field = live.find(name);
				if (field == live.end() || field->second != value) return;
			}
			Schema::WriteStructValue(*current, target, Schema::Value(forward ? *end : previous));
		}, pinned ? Wui::Tr("panel.workspace_tools.edit_property", "Edit entity property") : std::string(), pinned);
		edit.Command = host.GetCommandHistory().LatestUndoCommand();
		edit.End = end;
	}

	template <typename Component, typename T>
	void SetAssetMember(PanelHost& host, Entity owner, Component& component, T Component::*member,
		T value, const char* field, std::vector<std::string>* changes)
	{
		const T previous = component.*member;
		component.*member = value;
		if (changes) changes->push_back(field);
		RememberInspectorEdit(host, owner, [member, previous, value](Entity target, bool forward) {
			if (target.HasComponent<Component>())
				target.GetComponent<Component>().*member = forward ? value : previous;
		});
		host.MarkDocumentDirty();
	}

	template <typename Component>
	void DrawAssetMember(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity,
		Component& component, AssetRef Component::*member, const char* field, const char* key,
		const std::string& label, const std::string& extensions, const std::string& hint,
		std::vector<std::string>* changes, bool allowEngine = true)
	{
		const auto& ref = component.*member;
		std::string path = ref.HasPath() ? StringPool::Get().PathOf(ref.Path) : std::string();
		Editor::AssetFieldOptions options;
		options.Extensions = extensions;
		options.Owner = key;
		options.Enabled = !host.IsReadOnlyMode();
		options.AllowEngine = allowEngine;
		options.Tooltip = hint;
		if (Editor::AssetReferenceField(ctx, Wui::HashId(key), rect, label, path, options, host) && options.Enabled)
			SetAssetMember(host, entity, component, member, path.empty() ? AssetRef{} : AssetRef::FromPath(path), field, changes);
	}

	struct CachedBakedCollision
	{
		std::string Path;
		bool HasBaked = false;
		uint32_t HullCount = 0;
		float Concavity = 0.05f;
		uint32_t MaxVerts = 32;
		std::string Profile = "Default";
	};
}


using namespace PropertiesPanelDetail;

	static float DrawTerrainInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<TerrainComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		
		const Wui::WuiRect editBtnRect { startX, curY, contentW, 28.0f };
		auto editTheme = theme;
		editTheme.ButtonBg = theme.ActiveBg;
		editTheme.Border = theme.Accent;
		if (Wui::Button(ctx, Wui::HashId("inspect.terrain.edit_mode"), editBtnRect,
			Wui::Tr("panel.properties.terrain.edit_btn", "Open Terrain Sculpt & Paint Panel"), editTheme))
		{
			host.SetEditorToolMode(EditorToolMode::Landscape);
			host.ActivatePanel("terrain_editor");
		}
		curY += 32.0f;

		const Wui::WuiRect focusBtnRect { startX, curY, contentW, 24.0f };
		if (Wui::Button(ctx, Wui::HashId("inspect.terrain.focus"), focusBtnRect,
			Wui::Tr("panel.properties.terrain.focus_btn", "Focus Terrain in Viewport"), theme))
		{
			host.SetSelectedEntity(entity);
			host.FocusIndependentWindow("view");
		}
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f },
			Wui::Tr("panel.properties.terrain.section_specs", "Terrain Specs & Chunk Layout"),
			theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		// Chunk resolution
		Wui::Label(ctx, { startX, curY + 2.0f },
			Wui::Tr("panel.properties.terrain.chunk_res", "Chunk Resolution:"),
			theme.Text, theme.FontSizeSmall);
		int64_t chunkRes = static_cast<int64_t>(comp->ChunkResolution);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.terrain.chunk_res"),
			{ startX + 110.0f, curY, contentW - 110.0f, 22.0f }, chunkRes, 16, 256, theme))
		{
			comp->ChunkResolution = static_cast<uint32_t>(chunkRes);
			if (changedFields) changedFields->push_back("ChunkResolution");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Cell size
		Wui::Label(ctx, { startX, curY + 2.0f },
			Wui::Tr("panel.properties.terrain.cell_size", "Cell Size (m):"),
			theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.terrain.cell_size"),
			{ startX + 110.0f, curY, contentW - 110.0f, 22.0f }, comp->CellSize, 0.1f, 0.1f, 50.0f, theme))
		{
			if (changedFields) changedFields->push_back("CellSize");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Height scale
		Wui::Label(ctx, { startX, curY + 2.0f },
			Wui::Tr("panel.properties.terrain.height_scale", "Height Scale:"),
			theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.terrain.height_scale"),
			{ startX + 110.0f, curY, contentW - 110.0f, 22.0f }, comp->HeightScale, 0.5f, 0.1f, 500.0f, theme))
		{
			if (changedFields) changedFields->push_back("HeightScale");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// CDLOD distance ratio
		Wui::Label(ctx, { startX, curY + 2.0f },
			Wui::Tr("panel.properties.terrain.lod_ratio", "CDLOD Distance Ratio:"),
			theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.terrain.lod_ratio"),
			{ startX + 110.0f, curY, contentW - 110.0f, 22.0f }, comp->LodDistanceRatio, 0.1f, 0.5f, 10.0f, theme))
		{
			if (changedFields) changedFields->push_back("LodDistanceRatio");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		const float halfToggleW = (contentW - theme.PadSmall) * 0.5f;
		bool castShadow = (comp->CastShadow != 0);
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.terrain.cast_shadow"),
			{ startX, curY, halfToggleW, 22.0f },
			Wui::Tr("panel.properties.terrain.cast_shadow", "Cast Shadow"), castShadow, theme))
		{
			comp->CastShadow = castShadow ? 1 : 0;
			if (changedFields) changedFields->push_back("CastShadow");
			host.MarkDocumentDirty();
		}

		bool recvShadow = (comp->ReceiveShadow != 0);
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.terrain.recv_shadow"),
			{ startX + halfToggleW + theme.PadSmall, curY, halfToggleW, 22.0f },
			Wui::Tr("panel.properties.terrain.recv_shadow", "Receive Shadow"), recvShadow, theme))
		{
			comp->ReceiveShadow = recvShadow ? 1 : 0;
			if (changedFields) changedFields->push_back("ReceiveShadow");
			host.MarkDocumentDirty();
		}
		curY += 24.0f;

		bool enableCollision = (comp->EnableCollision != 0);
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.terrain.enable_collision"),
			{ startX, curY, halfToggleW, 22.0f },
			Wui::Tr("panel.properties.terrain.enable_collision", "Enable Collision"), enableCollision, theme))
		{
			comp->EnableCollision = enableCollision ? 1 : 0;
			if (changedFields) changedFields->push_back("EnableCollision");
			host.MarkDocumentDirty();
		}

		bool holeCutout = (comp->HoleCutoutEnabled != 0);
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.terrain.hole_cutout"),
			{ startX + halfToggleW + theme.PadSmall, curY, halfToggleW, 22.0f },
			Wui::Tr("panel.properties.terrain.hole_cutout", "Enable Hole Cutout"), holeCutout, theme))
		{
			comp->HoleCutoutEnabled = holeCutout ? 1 : 0;
			if (changedFields) changedFields->push_back("HoleCutoutEnabled");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		const auto terrainLabel = Wui::Tr("panel.properties.terrain.asset", "Terrain asset");
		Wui::Label(ctx, { startX, curY }, terrainLabel, theme.TextMuted, theme.FontSizeSmall);
		curY += 20.0f;
		DrawAssetMember(host, ctx, { startX, curY, contentW, theme.ControlHeight }, entity, *comp,
			&TerrainComponent::TerrainAsset, "TerrainAsset", "inspect.terrain.asset", terrainLabel, ".wterrain",
			Wui::Tr("panel.properties.terrain.asset.tip", "Select a terrain file. Clear to remove this binding."), changedFields, false);
		curY += theme.ControlHeight + theme.PadSmall;

		return curY - rect.Y;
	}

	static float DrawNavMeshAgentInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* agent = static_cast<NavMeshAgentComponent*>(instance);
		if (!agent)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		// =========================================================================
		// =========================================================================
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.agent", "Agent Properties"), theme.Accent, theme.FontSizeSmall);
		curY += 22.0f;

		const float paramLabelW = 120.0f;
		const float paramFieldW = contentW - paramLabelW;

		// Movement speed
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.speed", "Move Speed (m/s):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.speed"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, agent->Speed, 0.1f, 0.1f, 50.0f, theme))
		{
			if (changedFields) changedFields->push_back("Speed");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Acceleration
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.acceleration", "Acceleration (m/s^2):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.accel"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, agent->Acceleration, 0.2f, 0.5f, 100.0f, theme))
		{
			if (changedFields) changedFields->push_back("Acceleration");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Stopping distance
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.stopping_distance", "Stopping Distance (m):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.stop_dist"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, agent->StoppingDistance, 0.05f, 0.01f, 10.0f, theme))
		{
			if (changedFields) changedFields->push_back("StoppingDistance");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Agent radius
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.radius", "Agent Radius (m):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.radius"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, agent->AgentRadius, 0.05f, 0.1f, 5.0f, theme))
		{
			if (changedFields) changedFields->push_back("AgentRadius");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Standing height
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.height", "Standing Height (m):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.height"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, agent->AgentHeight, 0.05f, 0.1f, 10.0f, theme))
		{
			if (changedFields) changedFields->push_back("AgentHeight");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Crouch height
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.crouch_height", "Crouch Height (m):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.crouch_height"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, agent->CrouchHeight, 0.05f, 0.1f, 10.0f, theme))
		{
			if (changedFields) changedFields->push_back("CrouchHeight");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		// Area mask
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.mask", "Area Mask:"), theme.Text, theme.FontSizeSmall);
		int64_t maskVal = static_cast<int64_t>(agent->AreaMask);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.nav_agent.area_mask"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, maskVal, 0, 0xFFFFFFFF, theme))
		{
			agent->AreaMask = static_cast<uint32_t>(maskVal);
			if (changedFields) changedFields->push_back("AreaMask");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		bool autoRepath = (agent->AutoRepath != 0);
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.nav_agent.auto_repath"),
			{ startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.nav.repath", "Auto Repath"), autoRepath, theme))
		{
			agent->AutoRepath = autoRepath ? 1 : 0;
			if (changedFields) changedFields->push_back("AutoRepath");
			host.MarkDocumentDirty();
		}
		curY += 32.0f;

		// =========================================================================
		// =========================================================================
		const float dbgCardPad = 6.0f;
		const float dbgCardH = 248.0f;
		const Wui::WuiRect dbgRect { startX, curY, contentW, dbgCardH };
		Wui::PanelBackground(ctx, dbgRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, dbgRect, theme.Border, theme.Radius, 1.0f);

		float dbgY = curY + dbgCardPad;
		Wui::Label(ctx, { startX + 8.0f, dbgY + 2.0f }, Wui::Tr("panel.properties.nav.debug", "Runtime Debug"), theme.Warning, theme.FontSizeSmall);
		dbgY += 22.0f;

		std::string statusDesc = Wui::Tr("panel.properties.nav.idle", "Idle");
		Wui::WuiColor statusColor = theme.TextMuted;
		if (agent->ReachedDestination)
		{
			statusDesc = Wui::Tr("panel.properties.nav.arrived", "Reached Destination");
			statusColor = theme.Success;
		}
		else if (agent->HasPath)
		{
			statusDesc = Wui::Tr("panel.properties.nav.navigating", "Navigating");
			statusColor = theme.Info;
		}
		Wui::Label(ctx, { startX + 8.0f, dbgY + 2.0f }, statusDesc, statusColor, theme.FontSizeBody);
		dbgY += 24.0f;

		bool isCrouching = (agent->Crouching != 0);
		const std::string crouchLabel = Wui::TrFormat("panel.properties.nav.pose", "{pose} (height: {height} m)",
			{ { "pose", isCrouching ? Wui::Tr("panel.properties.nav.crouching", "Crouching")
				: Wui::Tr("panel.properties.nav.standing", "Standing") },
			  { "height", FormatFloatText(agent->GetEffectiveHeight(), 2) } });
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.nav_agent.dbg_crouch"),
			{ startX + 8.0f, dbgY, contentW - 16.0f, 20.0f }, crouchLabel, isCrouching, theme))
		{
			agent->Crouching = isCrouching ? 1 : 0;
			if (changedFields) changedFields->push_back("Crouching");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 8.0f, dbgY, contentW - 16.0f, 20.0f },
			Wui::Tr("panel.properties.nav.pose.tip", "Toggle crouch/stand pose for navigation testing"));
		dbgY += 24.0f;

		const float coordLabelW = 16.0f;
		const float coordFieldW = (contentW - 16.0f - coordLabelW * 3.0f - 12.0f) / 3.0f;

		Wui::Label(ctx, { startX + 8.0f, dbgY + 2.0f }, "X", theme.AxisX, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.dest_x"),
			{ startX + 8.0f + coordLabelW, dbgY, coordFieldW, 20.0f }, agent->Destination.x, 0.2f, -2000.0f, 2000.0f, theme))
		{
			if (changedFields) changedFields->push_back("Destination");
			host.MarkDocumentDirty();
		}

		Wui::Label(ctx, { startX + 8.0f + coordLabelW + coordFieldW + 6.0f, dbgY + 2.0f }, "Y", theme.AxisY, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.dest_y"),
			{ startX + 8.0f + coordLabelW * 2.0f + coordFieldW + 6.0f, dbgY, coordFieldW, 20.0f }, agent->Destination.y, 0.2f, -500.0f, 500.0f, theme))
		{
			if (changedFields) changedFields->push_back("Destination");
			host.MarkDocumentDirty();
		}

		Wui::Label(ctx, { startX + 8.0f + (coordLabelW + coordFieldW + 6.0f) * 2.0f, dbgY + 2.0f }, "Z", theme.AxisZ, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_agent.dest_z"),
			{ startX + 8.0f + (coordLabelW + coordFieldW + 6.0f) * 2.0f + coordLabelW, dbgY, coordFieldW, 20.0f }, agent->Destination.z, 0.2f, -2000.0f, 2000.0f, theme))
		{
			if (changedFields) changedFields->push_back("Destination");
			host.MarkDocumentDirty();
		}
		dbgY += 24.0f;

		const Wui::WuiRect pickBtnRect { startX + 8.0f, dbgY, contentW - 16.0f, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("inspect.nav_agent.btn_cam_dest"), pickBtnRect, Wui::Tr("panel.properties.nav.focus", "Set to Viewport Focus"), theme))
		{
			const auto cam = host.GetGizmoCamera();
			agent->Destination = cam.Position + cam.Forward * cam.Distance;
			if (changedFields) changedFields->push_back("Destination");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, pickBtnRect, Wui::Tr("panel.properties.nav.focus.tip", "Use viewport camera focus as navigation target"));
		dbgY += 26.0f;

		const auto resetLabel = Wui::Tr("panel.properties.nav.reset", "Reset Defaults");
		const float resetBtnW = std::min(contentW * 0.48f, ctx.MeasureTextWidth(resetLabel, theme.FontSizeTitle) + 16.0f);
		const float clrFieldW = std::max(0.0f, contentW - 16.0f - resetBtnW - 6.0f);

		Wui::Label(ctx, { startX + 8.0f, dbgY + 2.0f }, Wui::Tr("panel.properties.nav.path_color", "Path Line Color:"), theme.Text, theme.FontSizeSmall);
		dbgY += 20.0f;

		const Wui::WuiRect pathClrRect { startX + 8.0f, dbgY, clrFieldW, 20.0f };
		const glm::vec4 defaultPathColor { 1.00f, 0.85f, 0.20f, 0.95f };
		glm::vec4 curPathCol = agent->HasCustomColor()
			? agent->GetCustomColor()
			: defaultPathColor;
		if (Wui::ColorField(ctx, Wui::HashId("inspect.nav_agent.path_clr_field"), pathClrRect, curPathCol, theme))
		{
			agent->SetCustomColor(curPathCol);
			if (changedFields) changedFields->push_back("PathColor");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, pathClrRect, Wui::Tr("panel.properties.nav.path_color.tip", "Open color picker to customize path corridor line color"));

		const Wui::WuiRect resetPathClrBtn { startX + 8.0f + clrFieldW + 6.0f, dbgY, resetBtnW, 20.0f };
		if (Wui::Button(ctx, Wui::HashId("inspect.nav_agent.btn_reset_path_clr"), resetPathClrBtn, resetLabel, theme))
		{
			agent->ClearCustomColor();
			if (changedFields) changedFields->push_back("PathColor");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, resetPathClrBtn, Wui::Tr("panel.properties.nav.path_reset.tip", "Reset path line color to default"));
		dbgY += 26.0f;

		Wui::Label(ctx, { startX + 8.0f, dbgY + 2.0f }, Wui::Tr("panel.properties.nav.agent_color", "Agent Marker Color:"), theme.Text, theme.FontSizeSmall);
		dbgY += 20.0f;

		const Wui::WuiRect agentClrRect { startX + 8.0f, dbgY, clrFieldW, 20.0f };
		const glm::vec4 defaultAgentColor { 0.20f, 0.75f, 1.00f, 0.90f };
		glm::vec4 curAgentCol = agent->HasCustomAgentColor()
			? agent->GetCustomAgentColor()
			: defaultAgentColor;
		if (Wui::ColorField(ctx, Wui::HashId("inspect.nav_agent.agent_clr_field"), agentClrRect, curAgentCol, theme))
		{
			agent->SetCustomAgentColor(curAgentCol);
			if (changedFields) changedFields->push_back("AgentColor");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, agentClrRect, Wui::Tr("panel.properties.nav.agent_color.tip", "Open color picker to customize agent cylinder marker color"));

		const Wui::WuiRect resetAgentClrBtn { startX + 8.0f + clrFieldW + 6.0f, dbgY, resetBtnW, 20.0f };
		if (Wui::Button(ctx, Wui::HashId("inspect.nav_agent.btn_reset_agent_clr"), resetAgentClrBtn, resetLabel, theme))
		{
			agent->ClearCustomAgentColor();
			if (changedFields) changedFields->push_back("AgentColor");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, resetAgentClrBtn, Wui::Tr("panel.properties.nav.agent_reset.tip", "Reset agent marker color to default"));
		dbgY += 26.0f;

				curY += dbgCardH + 8.0f;
		return curY - rect.Y;
	}

	static float DrawSelectionLayerInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, SelectionLayerComponent& selection, std::vector<std::string>* changes)
	{
		const auto& theme = host.Theme();
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const std::vector<std::string> layers = zh ?
			std::vector<std::string>{ "自动", "背景", "装饰", "触发", "碰撞", "灯光", "角色", "UI" } :
			std::vector<std::string>{ "Automatic", "Background", "Decoration", "Trigger", "Collision", "Light", "Character", "UI" };
		const auto label = zh ? "选择层" : "Selection layer";
		const Wui::WuiRect row { rect.X + theme.Pad, rect.Y + theme.PadSmall,
			std::max(0.0f, rect.W - theme.Pad * 2), theme.ControlHeight };
		Wui::PropertyRowDesc desc;
		desc.Label = desc.A11yLabel = label;
		desc.A11yEnabled = false;
		desc.LabelWidth = Wui::PropertyRowLabelWidth(row);
		const auto field = Wui::PropertyRow(ctx, Wui::HashId("inspect.selection.row"), row, desc, theme).FieldRect;
		int selected = selection.Layer < layers.size() ? static_cast<int>(selection.Layer) : -1;
		if (host.IsReadOnlyMode())
			Wui::LiteralLabel(ctx, field, selected >= 0 ? layers[selected] : "?", theme.TextMuted, theme.FontSizeSmall);
		else if (Wui::Combo(ctx, Wui::HashId(("inspect.selection.layer/" + std::to_string(static_cast<uint32_t>(entity))).c_str()),
			field, label, layers, selected, theme) && selected >= 0 && static_cast<size_t>(selected) < layers.size() &&
			selected != selection.Layer)
			SetAssetMember(host, entity, selection, &SelectionLayerComponent::Layer, static_cast<uint8_t>(selected), "Layer", changes);
		Wui::Tooltip(ctx, row, zh ? "指定此实体参与视口点选的层。默认自动，根据挂载的组件判断。" :
			"Choose the viewport selection layer. Automatic (default) derives it from the entity's components.");
		return theme.ControlHeight + theme.PadSmall * 2;
	}

	static float DrawPhysicsPaintSourceInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, PhysicsPaintSourceComponent& source, std::vector<std::string>* changedFields)
	{
		const auto& theme = host.Theme();
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const float x = rect.X + theme.Pad;
		const float w = std::max(1.0f, rect.W - 2.0f * theme.Pad);
		std::vector<uint64_t> batches { 0 };
		for (auto [handle, origin] : static_cast<const Scene&>(*entity.GetScene()).GetRegistry().view<PhysicsPaintSourceComponent>().each())
			if (origin.Batch) batches.push_back(origin.Batch);
		std::sort(batches.begin(), batches.end());
		batches.erase(std::unique(batches.begin(), batches.end()), batches.end());
		std::vector<std::string> choices { zh ? "未分批 · 排除清理" : "Unassigned · Exclude from cleanup" };
		int selected = 0;
		for (size_t i = 1; i < batches.size(); ++i)
		{
			choices.push_back(std::to_string(batches[i]));
			if (batches[i] == source.Batch) selected = static_cast<int>(i);
		}
		Wui::Label(ctx, { x, rect.Y + 4.0f }, zh ? "画笔批次" : "Paint batch", theme.Text, theme.FontSizeSmall);
		const Wui::WuiRect combo { x, rect.Y + 24.0f, w, 24.0f };
		const auto id = std::to_string(static_cast<uint32_t>(entity));
		if (Wui::Combo(ctx, Wui::HashId(("inspect.paint.batch/" + id).c_str()), combo, "", choices, selected, theme)
			&& !host.IsReadOnlyMode() && selected >= 0 && static_cast<size_t>(selected) < batches.size()
			&& batches[selected] != source.Batch)
			SetAssetMember(host, entity, source, &PhysicsPaintSourceComponent::Batch, batches[selected], "Batch", changedFields);
		Wui::Tooltip(ctx, combo, zh ? "同批实体可在物理画笔中一起清理。默认未分批，不参与清理。"
			: "The Physics Painter can clear all entities in this batch. Unassigned objects are excluded by default.");
		if (Wui::Button(ctx, Wui::HashId(("inspect.paint.new_batch/" + id).c_str()),
			{ x, rect.Y + 52.0f, w, 24.0f }, zh ? "为此实体新建批次" : "Start a batch for this entity", theme)
			&& !host.IsReadOnlyMode())
			SetAssetMember(host, entity, source, &PhysicsPaintSourceComponent::Batch, static_cast<uint64_t>(UUID{}), "Batch", changedFields);
		return 80.0f;
	}

	static float DrawNavMeshObstacleInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* obs = static_cast<NavMeshObstacleComponent*>(instance);
		if (!obs)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.carving", "Carving Status:"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		if (obs->CarveNavMesh)
		{
			Wui::Label(ctx, { startX + 4.0f, curY + 2.0f }, Wui::Tr("panel.properties.nav.active", "Carving Active"), theme.Warning, theme.FontSizeBody);
		}
		else
		{
			Wui::Label(ctx, { startX + 4.0f, curY + 2.0f }, Wui::Tr("panel.properties.nav.inactive", "Pass-Through"), theme.TextMuted, theme.FontSizeBody);
		}
		curY += 24.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.extents", "Extents (Half Size m):"), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;

		const float coordLabelW = 16.0f;
		const float coordFieldW = (contentW - coordLabelW * 3.0f - 12.0f) / 3.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, "X", theme.AxisX, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_obstacle.ext_x"),
			{ startX + coordLabelW, curY, coordFieldW, 22.0f }, obs->Extents.x, 0.1f, 0.1f, 50.0f, theme))
		{
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}

		Wui::Label(ctx, { startX + coordLabelW + coordFieldW + 6.0f, curY + 2.0f }, "Y", theme.AxisY, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_obstacle.ext_y"),
			{ startX + coordLabelW * 2.0f + coordFieldW + 6.0f, curY, coordFieldW, 22.0f }, obs->Extents.y, 0.1f, 0.1f, 50.0f, theme))
		{
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}

		Wui::Label(ctx, { startX + (coordLabelW + coordFieldW + 6.0f) * 2.0f, curY + 2.0f }, "Z", theme.AxisZ, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.nav_obstacle.ext_z"),
			{ startX + (coordLabelW + coordFieldW + 6.0f) * 2.0f + coordLabelW, curY, coordFieldW, 22.0f }, obs->Extents.z, 0.1f, 0.1f, 50.0f, theme))
		{
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.nav.preset", "Apply Shape Preset:"), theme.TextMuted, theme.FontSizeSmall);
		curY += 18.0f;

		const float presetBtnGap = 6.0f;
		const float presetBtnW = (contentW - presetBtnGap * 2.0f) / 3.0f;
		const float presetBtnH = 24.0f;

		if (Wui::Button(ctx, Wui::HashId("inspect.nav_obstacle.preset_roadblock"),
			{ startX, curY, presetBtnW, presetBtnH }, "2x1x0.5m", theme))
		{
			obs->Extents = glm::vec3(2.0f, 1.0f, 0.5f);
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, presetBtnW, presetBtnH }, Wui::Tr("panel.properties.nav.barrier.tip", "Apply barrier/gate half extents (2.0m, 1.0m, 0.5m)"));

		if (Wui::Button(ctx, Wui::HashId("inspect.nav_obstacle.preset_crate"),
			{ startX + presetBtnW + presetBtnGap, curY, presetBtnW, presetBtnH }, "0.8m", theme))
		{
			obs->Extents = glm::vec3(0.8f, 0.8f, 0.8f);
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + presetBtnW + presetBtnGap, curY, presetBtnW, presetBtnH }, Wui::Tr("panel.properties.nav.crate.tip", "Apply wooden crate half extents (0.8m, 0.8m, 0.8m)"));

		if (Wui::Button(ctx, Wui::HashId("inspect.nav_obstacle.preset_boulder"),
			{ startX + (presetBtnW + presetBtnGap) * 2.0f, curY, presetBtnW, presetBtnH }, "1.5m", theme))
		{
			obs->Extents = glm::vec3(1.5f, 1.5f, 1.5f);
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + (presetBtnW + presetBtnGap) * 2.0f, curY, presetBtnW, presetBtnH }, Wui::Tr("panel.properties.nav.rock.tip", "Apply boulder half extents (1.5m, 1.5m, 1.5m)"));

		curY += presetBtnH + 8.0f;

		bool carve = (obs->CarveNavMesh != 0);
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.nav_obstacle.carve_chk"),
			{ startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.nav.carve", "Carve NavMesh"), carve, theme))
		{
			obs->CarveNavMesh = carve ? 1 : 0;
			if (changedFields) changedFields->push_back("CarveNavMesh");
			host.MarkDocumentDirty();
		}
		curY += 26.0f;

		return curY - rect.Y;
	}


	struct AsyncInspectLODResult
	{
		bool Success = false;
		std::string Error;
		std::vector<GeneratedLODAsset> Generated;
		float Distances[7] = { 15.0f, 30.0f, 50.0f, 75.0f, 105.0f, 140.0f, 180.0f };
		float CullDist = 240.0f;
	};
	struct InspectLODJob
	{
		std::future<AsyncInspectLODResult> Future;
		std::chrono::high_resolution_clock::time_point StartTime;
		bool Running = false;
		Entity Target, NotificationTarget;
		Wui::WuiContext::EditBinding Binding {};
		std::string SourcePath, Notification;
	};

	static float DrawMeshLODComponentInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* lod = static_cast<MeshLODComponent*>(instance);
		if (!lod)
			return 0.0f;

		auto& state = ctx.Persist(Wui::HashId("properties.lod.job"), std::shared_ptr<InspectLODJob>{});
		if (!state) state = std::make_shared<InspectLODJob>();
		auto& job = *state;
		if (job.Running)
		{
			if (job.Future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				job.Running = false;
				auto res = job.Future.get();
				if (res.Success)
				{
					const bool sameTarget = entity.IsValid() && entity == job.Target && !host.IsReadOnlyMode()
						&& entity.GetScene() == host.GetActiveScene().get() && ctx.CurrentEditBinding() == job.Binding
						&& entity.HasComponent<MeshRendererComponent>()
						&& entity.GetComponent<MeshRendererComponent>().Mesh.HasPath()
						&& StringPool::Get().PathOf(entity.GetComponent<MeshRendererComponent>().Mesh.Path) == job.SourcePath;
					if (sameTarget)
					{
						lod->LOD1Distance = res.Distances[0];
						lod->LOD2Distance = res.Distances[1];
						lod->LOD3Distance = res.Distances[2];
						lod->LOD4Distance = res.Distances[3];
						lod->LOD5Distance = res.Distances[4];
						lod->LOD6Distance = res.Distances[5];
						lod->LOD7Distance = res.Distances[6];
						lod->CullDistance = res.CullDist;
						if (changedFields)
						{
							changedFields->push_back("LOD1Distance");
							changedFields->push_back("LOD2Distance");
							changedFields->push_back("LOD3Distance");
							changedFields->push_back("LOD4Distance");
							changedFields->push_back("LOD5Distance");
							changedFields->push_back("LOD6Distance");
							changedFields->push_back("LOD7Distance");
							changedFields->push_back("CullDistance");
						}
						host.MarkDocumentDirty();
					}
					for (const auto& gen : res.Generated)
					{
						host.RefreshAssetCatalog(gen.RelativePath);
					}
					job.Notification = sameTarget
						? Wui::TrFormat("panel.properties.lod.generated", "Generated LOD levels: {count}",
							{ { "count", std::to_string(res.Generated.size()) } })
						: Wui::Tr("panel.workspace_tools.lod_changed", "LOD files generated. The target changed, so its settings were left untouched.");
					job.NotificationTarget = job.Target;
					host.Notify(job.Notification);
				}
				else
				{
					job.Notification = Wui::Tr("panel.properties.lod.failed", "Generation failed: ") + res.Error;
					job.NotificationTarget = job.Target;
					host.Notify(job.Notification);
				}
			}
		}

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		// =========================================================================
		// =========================================================================
		const glm::vec3 cameraPos = host.GetGizmoCamera().Position;
		glm::vec3 entPos(0.0f);
		if (entity.HasComponent<TransformComponent>())
			entPos = entity.GetComponent<TransformComponent>().Location;
		const float distance = glm::length(cameraPos - entPos);

		const uint8_t activeLOD = lod->CurrentLOD;
		std::string badgeText = Wui::Tr("panel.properties.lod.base", "[LOD 0 (Base)]");
		Wui::WuiColor badgeCol { 0.20f, 0.90f, 0.20f, 1.0f };
		Wui::WuiColor bgCol { 0.05f, 0.22f, 0.08f, 0.90f };

		if (activeLOD == 255)
		{
			badgeText = Wui::Tr("panel.properties.lod.culled", "[CULLED View Distance]");
			badgeCol = Wui::WuiColor{ 0.95f, 0.20f, 0.20f, 1.0f };
			bgCol = Wui::WuiColor{ 0.25f, 0.05f, 0.05f, 0.90f };
		}
		else if (activeLOD >= 1 && activeLOD <= 7)
		{
			const std::string lodNames[] = {
				Wui::Tr("panel.properties.lod.base", "[LOD 0 (Base)]"), Wui::Tr("panel.properties.lod.high", "LOD 1 (High)"),
				"LOD 2", "LOD 3", Wui::Tr("panel.properties.lod.low", "LOD 4 (Low)"),
				Wui::Tr("panel.properties.lod.very_low", "LOD 5 (Very Low)"),
				Wui::Tr("panel.properties.lod.silhouette", "LOD 6 (Silhouette)"), Wui::Tr("panel.properties.lod.micro", "LOD 7 (Micro)")
			};
			badgeText = lodNames[activeLOD];
			const glm::vec4 col = MeshLODManager::Get().GetLODColor(activeLOD);
			badgeCol = Wui::WuiColor{ col.r, col.g, col.b, 1.0f };
			bgCol = Wui::WuiColor{ col.r * 0.25f, col.g * 0.25f, col.b * 0.25f, 0.90f };
		}

		const auto distText = Wui::TrFormat("panel.properties.lod.stats", "Dist: {distance} m | Bias: {bias} | Hyst: {hysteresis} m",
			{ { "distance", FormatFloatText(distance, 1) }, { "bias", FormatFloatText(lod->LODBias, 2) },
			  { "hysteresis", FormatFloatText(lod->Hysteresis, 1) } });
		const float distW = ctx.MeasureTextWidth(distText, theme.FontSizeSmall);
		const float badgeW = ctx.MeasureTextWidth(badgeText, theme.FontSizeBody);
		const bool stackStats = distW + badgeW + 24.0f > contentW;
		const Wui::WuiRect bannerRect { startX, curY, contentW, stackStats ? 48.0f : 28.0f };
		Wui::PanelBackground(ctx, bannerRect, bgCol, 4.0f);
		Wui::HighlightOutline(ctx, bannerRect, badgeCol, 4.0f, 1.2f);
		Wui::LiteralLabel(ctx, { startX + 8.0f, curY + 4.0f, stackStats ? contentW - 16.0f : badgeW, 20.0f },
			badgeText, badgeCol, theme.FontSizeBody);
		Wui::LiteralLabel(ctx, { startX + (stackStats ? 8.0f : contentW - distW - 8.0f), curY + (stackStats ? 24.0f : 4.0f),
			stackStats ? contentW - 16.0f : distW, 20.0f }, distText, theme.Text, theme.FontSizeSmall);
		curY += bannerRect.H + 4.0f;

		// =========================================================================
		// =========================================================================
		if (job.Running)
		{
			const Wui::WuiRect runningRect { startX, curY, contentW, 26.0f };
			Wui::PanelBackground(ctx, runningRect, Wui::WuiColor{ 0.12f, 0.22f, 0.35f, 0.90f }, 3.0f);
			Wui::HighlightOutline(ctx, runningRect, theme.Accent, 3.0f, 1.0f);
			const auto now = std::chrono::high_resolution_clock::now();
			const double elapsed = std::chrono::duration<double>(now - job.StartTime).count();
			Wui::LiteralLabel(ctx, { startX + 8.0f, curY, contentW - 16.0f, runningRect.H },
				Wui::TrFormat("panel.properties.lod.elapsed", "Generating LODs ({seconds} s)",
					{ { "seconds", FormatFloatText(static_cast<float>(elapsed), 1) } }), theme.Accent, theme.FontSizeSmall);
			curY += 32.0f;
		}
		else if (job.NotificationTarget == entity && !job.Notification.empty())
		{
			const Wui::WuiRect noteRect { startX, curY, contentW, 24.0f };
			Wui::PanelBackground(ctx, noteRect, Wui::WuiColor{ 0.10f, 0.35f, 0.15f, 0.90f }, 3.0f);
			Wui::HighlightOutline(ctx, noteRect, Wui::WuiColor{ 0.25f, 0.85f, 0.35f, 1.0f }, 3.0f, 1.0f);
			Wui::LiteralLabel(ctx, { noteRect.X + 8.0f, noteRect.Y, contentW - 16.0f, noteRect.H }, job.Notification, Wui::WuiColor{ 0.40f, 0.98f, 0.50f, 1.0f }, theme.FontSizeSmall);
			curY += 28.0f;
		}

		const Wui::WuiRect autoGenRect { startX, curY, contentW, 28.0f };
		auto autoGenTheme = theme;
		autoGenTheme.ButtonBg = theme.ActiveBg;
		autoGenTheme.Border = theme.Accent;
		if (Wui::Button(ctx, Wui::HashId("inspect.lod.autogen_bind"), autoGenRect,
			job.Running ? Wui::Tr("panel.properties.lod.generating", "Generating in background...")
				: Wui::Tr("panel.properties.lod.generate", "Generate and configure LODs"), autoGenTheme))
		{
			if (!job.Running && !host.IsReadOnlyMode())
			{
				if (!entity.HasComponent<MeshRendererComponent>())
				{
					job.Notification = Wui::Tr("panel.properties.lod.missing_renderer", "Add a MeshRendererComponent first.");
					job.NotificationTarget = entity;
					host.Notify(job.Notification);
				}
				else
				{
					const auto& mr = entity.GetComponent<MeshRendererComponent>();
					std::string sourceMeshPath;
					if (mr.Mesh.HasPath())
						sourceMeshPath = StringPool::Get().PathOf(mr.Mesh.Path);

					if (sourceMeshPath.empty())
					{
						job.Notification = Wui::Tr("panel.properties.lod.missing_model", "Assign a .wmodel asset first.");
						job.NotificationTarget = entity;
						host.Notify(job.Notification);
					}
					else
					{
						glm::vec3 scale(1.0f);
						if (entity.HasComponent<TransformComponent>())
							scale = glm::abs(entity.GetComponent<TransformComponent>().Scale);
						const float maxScale = std::max({ scale.x, scale.y, scale.z, 0.001f });

						float maxExtent = 1.0f;
						std::string loadErr;
						Ref<Mesh> mesh = Mesh::LoadWModel(mr.Mesh.Path, &loadErr);
						if (mesh)
						{
							const MeshBounds& bounds = mesh->GetBounds();
							const glm::vec3 ext = bounds.Max - bounds.Min;
							maxExtent = std::max({ ext.x, ext.y, ext.z, 0.1f });
						}

						const float S = maxScale * maxExtent;
						float d[7] = {
							std::max(12.0f, S * 12.0f),
							std::max(24.0f, S * 24.0f),
							std::max(40.0f, S * 40.0f),
							std::max(60.0f, S * 60.0f),
							std::max(85.0f, S * 85.0f),
							std::max(115.0f, S * 115.0f),
							std::max(150.0f, S * 150.0f)
						};
						float cullD = std::max(200.0f, S * 200.0f);

						std::vector<LODLevelConfig> configs = {
							{ 1, 0.70f, d[0] },
							{ 2, 0.45f, d[1] },
							{ 3, 0.28f, d[2] },
							{ 4, 0.16f, d[3] },
							{ 5, 0.09f, d[4] },
							{ 6, 0.05f, d[5] },
							{ 7, 0.025f, d[6] }
						};

						job.Target = entity;
						job.Binding = ctx.CurrentEditBinding();
						job.SourcePath = sourceMeshPath;
						job.StartTime = std::chrono::high_resolution_clock::now();
						job.Running = true;

						job.Future = std::async(std::launch::async, [sourceMeshPath, configs, d, cullD]() -> AsyncInspectLODResult {
							// Two views may inspect the same asset and therefore write the same files.
							static std::mutex outputMutex;
							std::lock_guard<std::mutex> guard(outputMutex);
							AsyncInspectLODResult res;
							std::string genErr;
							if (MeshLODGenerator::GenerateAndSaveLODFiles(sourceMeshPath, configs, res.Generated, &genErr))
							{
								res.Success = true;
								for (int i = 0; i < 7; ++i) res.Distances[i] = d[i];
								res.CullDist = cullD;
							}
							else
							{
								res.Success = false;
								res.Error = genErr;
							}
							return res;
						});
					}
				}
			}
		}
		Wui::Tooltip(ctx, autoGenRect, "LOD");
		curY += 34.0f;

		const float paramLabelW = 120.0f;
		const float paramFieldW = contentW - paramLabelW;

		// =========================================================================
		// =========================================================================
		std::vector<std::string> forceOptions { Wui::Tr("panel.properties.lod.auto", "Auto") };
		for (int level = 0; level <= 7; ++level)
			forceOptions.push_back(Wui::TrFormat("panel.properties.lod.forced", "Force LOD {level}",
				{ { "level", std::to_string(level) } }));
		const int8_t curForced = (lod->ForcedLOD >= 0) ? lod->ForcedLOD : MeshLODManager::Get().GetForcedLOD();
		int selectedForce = (curForced >= 0 && curForced <= 7) ? (curForced + 1) : 0;
		const int beforeForce = selectedForce;
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.lod.force", "Force LOD:"), theme.Text, theme.FontSizeSmall);
		if (Wui::Combo(ctx, Wui::HashId("inspect.lod.force_combo"),
			{ startX + paramLabelW, curY, paramFieldW, 22.0f }, "", forceOptions, selectedForce, theme))
		{
			if (selectedForce != beforeForce)
			{
				const int8_t newForced = (selectedForce == 0) ? -1 : static_cast<int8_t>(selectedForce - 1);
				lod->ForcedLOD = newForced;
				if (changedFields) changedFields->push_back("ForcedLOD");
				host.MarkDocumentDirty();
			}
		}
		curY += 26.0f;

		// =========================================================================
		// =========================================================================
		auto drawDistField = [&](const std::string& label, const char* fieldName, float& val, float minV, float maxV, uint32_t idHash)
		{
			Wui::Label(ctx, { startX, curY + 2.0f }, label, theme.Text, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, idHash,
				{ startX + paramLabelW, curY, paramFieldW, 22.0f }, val, 0.5f, minV, maxV, theme))
			{
				if (changedFields) changedFields->push_back(fieldName);
				host.MarkDocumentDirty();
			}
			curY += 26.0f;
		};

		drawDistField("LOD1 (m):", "LOD1Distance", lod->LOD1Distance, 1.0f, 1000.0f, Wui::HashId("inspect.lod.dist1"));
		drawDistField("LOD2 (m):", "LOD2Distance", lod->LOD2Distance, 2.0f, 1500.0f, Wui::HashId("inspect.lod.dist2"));
		drawDistField("LOD3 (m):", "LOD3Distance", lod->LOD3Distance, 3.0f, 2000.0f, Wui::HashId("inspect.lod.dist3"));
		drawDistField("LOD4 (m):", "LOD4Distance", lod->LOD4Distance, 4.0f, 2500.0f, Wui::HashId("inspect.lod.dist4"));
		drawDistField("LOD5 (m):", "LOD5Distance", lod->LOD5Distance, 5.0f, 3000.0f, Wui::HashId("inspect.lod.dist5"));
		drawDistField("LOD6 (m):", "LOD6Distance", lod->LOD6Distance, 6.0f, 3500.0f, Wui::HashId("inspect.lod.dist6"));
		drawDistField("LOD7 (m):", "LOD7Distance", lod->LOD7Distance, 7.0f, 4000.0f, Wui::HashId("inspect.lod.dist7"));
		drawDistField(Wui::Tr("panel.properties.lod.cull", "Cull Distance (m):"), "CullDistance", lod->CullDistance, 10.0f, 5000.0f, Wui::HashId("inspect.lod.cull_dist"));
		drawDistField(Wui::Tr("panel.properties.lod.hysteresis", "Hysteresis (m):"), "Hysteresis", lod->Hysteresis, 0.1f, 50.0f, Wui::HashId("inspect.lod.hysteresis"));
		drawDistField(Wui::Tr("panel.properties.lod.bias", "(Bias):"), "LODBias", lod->LODBias, 0.1f, 10.0f, Wui::HashId("inspect.lod.bias"));

		bool crossFade = (lod->EnableCrossFade != 0);
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.lod.cross_fade"),
			{ startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.lod.fade", "Cross Fade"), crossFade, theme))
		{
			lod->EnableCrossFade = crossFade ? 1 : 0;
			if (changedFields) changedFields->push_back("EnableCrossFade");
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		// =========================================================================
		// =========================================================================
		std::string lod0MeshName = Wui::Tr("panel.properties.lod.empty", "(No Mesh)");
		std::string sourceMeshPath;
		if (entity.HasComponent<MeshRendererComponent>())
		{
			const auto& mr = entity.GetComponent<MeshRendererComponent>();
			if (mr.Mesh.HasPath())
			{
				lod0MeshName = StringPool::Get().PathOf(mr.Mesh.Path);
				sourceMeshPath = lod0MeshName;
			}
			else
			{
				switch (mr.Primitive)
				{
				case MeshRendererComponent::PrimitiveShape::Cube: lod0MeshName = Wui::Tr("panel.properties.lod.cube", "Cube"); break;
				case MeshRendererComponent::PrimitiveShape::Sphere: lod0MeshName = Wui::Tr("panel.properties.lod.sphere", "Sphere"); break;
				case MeshRendererComponent::PrimitiveShape::Plane: lod0MeshName = Wui::Tr("panel.properties.lod.plane", "Plane"); break;
				}
			}
		}
		Wui::Label(ctx, { startX, curY + 2.0f }, "LOD0 :", theme.Text, theme.FontSizeSmall);
		const Wui::WuiRect lod0Rect { startX + paramLabelW, curY, paramFieldW, 22.0f };
		Wui::PanelBackground(ctx, lod0Rect, theme.CardBg, 3.0f);
		Wui::HighlightOutline(ctx, lod0Rect, theme.Border, 3.0f, 1.0f);
		Wui::LiteralLabel(ctx, { lod0Rect.X + 8.0f, lod0Rect.Y, lod0Rect.W - 16.0f, lod0Rect.H }, lod0MeshName, theme.TextDisabled, theme.FontSizeSmall);
		curY += 26.0f;

		int discoveredLODCount = 0;
		if (!sourceMeshPath.empty())
		{
			std::filesystem::path srcP(sourceMeshPath);
			std::filesystem::path srcParent = srcP.parent_path();
			std::string srcStem = srcP.stem().string();

			auto checkAutoFile = [](const std::string& rel) -> bool {
				if (rel.empty()) return false;
				std::error_code ec;
				std::filesystem::path p(rel);
				if (std::filesystem::exists(p, ec) && !std::filesystem::is_directory(p, ec)) return true;
				if (std::filesystem::exists(World::Paths::AssetRoot() / p, ec) && !std::filesystem::is_directory(World::Paths::AssetRoot() / p, ec)) return true;
				if (std::filesystem::exists(World::Paths::EngineContentRoot() / p, ec) && !std::filesystem::is_directory(World::Paths::EngineContentRoot() / p, ec)) return true;
				if (std::filesystem::exists(World::Paths::ProjectDir() / p, ec) && !std::filesystem::is_directory(World::Paths::ProjectDir() / p, ec)) return true;
				const auto& catalog = Editor::AssetCatalog::PathsForName("Mesh");
				return std::find(catalog.begin(), catalog.end(), rel) != catalog.end();
			};

			for (int lvl = 1; lvl <= 8; ++lvl)
			{
				std::string rel = (srcParent.empty() ? (srcStem + "_LOD" + std::to_string(lvl) + ".wmodel") : (srcParent / (srcStem + "_LOD" + std::to_string(lvl) + ".wmodel"))).generic_string();
				if (checkAutoFile(rel))
					++discoveredLODCount;
			}
		}

		if (discoveredLODCount > 0)
		{
			const Wui::WuiRect autoBadge { startX, curY, contentW, 24.0f };
			Wui::PanelBackground(ctx, autoBadge, Wui::WuiColor{ 0.08f, 0.25f, 0.12f, 0.90f }, 3.0f);
			Wui::HighlightOutline(ctx, autoBadge, theme.Success, 3.0f, 1.0f);
			std::string badgeStr = Wui::TrFormat("panel.properties.lod.auto_ready", "[Auto-inherit ready: found {count} matching LOD assets, auto-bound by the renderer]", { { "count", std::to_string(discoveredLODCount) } });
			Wui::LiteralLabel(ctx, { autoBadge.X + 8.0f, autoBadge.Y, autoBadge.W - 16.0f, autoBadge.H }, badgeStr, theme.Success, theme.FontSizeSmall);
			Wui::Tooltip(ctx, autoBadge, Wui::Tr("panel.properties.lod.inherit.tip", "Modern AAA asset-driven LOD: entities do not configure slots manually; the renderer matches LOD assets by name automatically."));
			curY += 28.0f;
		}

		{
			const auto label = Wui::Tr("panel.properties.lod.mesh_override", "Mesh override");
			Wui::Label(ctx, { startX, curY + 2.0f }, label, theme.Text, theme.FontSizeSmall);
			DrawAssetMember(host, ctx, { startX + paramLabelW, curY, paramFieldW, 22.0f }, entity, *lod,
				&MeshLODComponent::CustomMeshOverride, "CustomMeshOverride", "inspect.lod.custom_combo", label,
				".wmodel", Wui::Tr("panel.properties.lod.mesh_override.tip", "Clear to inherit the matching LOD meshes."), changedFields);
			curY += 26.0f;
		}

		const float btnHalfW = (contentW - 6.0f) * 0.5f;
		const Wui::WuiRect quickSetRect { startX, curY, btnHalfW, 26.0f };
		const Wui::WuiRect focusRect { startX + btnHalfW + 6.0f, curY, btnHalfW, 26.0f };

		if (Wui::Button(ctx, Wui::HashId("inspect.lod.quick_set"), quickSetRect, Wui::Tr("panel.properties.lod.quick", "Set 8 LODs"), theme))
		{
			lod->LOD1Distance = 15.0f;
			lod->LOD2Distance = 30.0f;
			lod->LOD3Distance = 50.0f;
			lod->LOD4Distance = 75.0f;
			lod->LOD5Distance = 105.0f;
			lod->LOD6Distance = 140.0f;
			lod->LOD7Distance = 180.0f;
			lod->CullDistance = 240.0f;
			lod->Hysteresis = 2.0f;
			lod->LODBias = 1.0f;
			lod->ForcedLOD = -1;
			lod->MaxLODLevel = 7;

			if (changedFields)
			{
				changedFields->push_back("LOD1Distance");
				changedFields->push_back("LOD2Distance");
				changedFields->push_back("LOD3Distance");
				changedFields->push_back("LOD4Distance");
				changedFields->push_back("LOD5Distance");
				changedFields->push_back("LOD6Distance");
				changedFields->push_back("LOD7Distance");
				changedFields->push_back("CullDistance");
				changedFields->push_back("Hysteresis");
				changedFields->push_back("LODBias");
			}
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, quickSetRect, Wui::Tr("panel.properties.lod.quick.tip", "Apply the standard 8-level distance ladder (15m-180m) and inherit same-name LOD assets automatically."));

		if (Wui::Button(ctx, Wui::HashId("inspect.lod.focus"), focusRect, Wui::Tr("panel.properties.lod.focus", "Focus"), theme))
		{
			host.ResetViewportCamera();
		}
		Wui::Tooltip(ctx, focusRect, Wui::Tr("panel.properties.lod.focus.tip", "Reset the viewport camera and smoothly focus on this entity"));

		curY += 32.0f;
		return curY - rect.Y;
	}

	static float DrawDecalInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<DecalComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		const auto label = Wui::Tr("panel.properties.decal.asset", "Decal material or texture");
		Wui::Label(ctx, { startX, curY + 2.0f }, label, theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;
		DrawAssetMember(host, ctx, { startX, curY, contentW, 24.0f }, entity, *comp,
			&DecalComponent::DecalMaterial, "DecalMaterial", "inspect.decal.mat_combo", label,
			".wmat|" + Editor::AssetExtensionsForType("Image"),
			Wui::Tr("panel.properties.decal.asset.tip", "Clear to use the engine default decal."), changedFields);
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.decal.extents", "Extents (X/Z face width, Y depth in meters):"), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;

		const float coordLabelW = 16.0f;
		const float coordFieldW = (contentW - coordLabelW * 3.0f - 12.0f) / 3.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, "X", theme.AxisX, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.decal.ext_x"),
			{ startX + coordLabelW, curY, coordFieldW, 22.0f }, comp->Extents.x, 0.02f, 0.01f, 100.0f, theme))
		{
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + coordLabelW, curY, coordFieldW, 22.0f }, Wui::Tr("panel.properties.decal.x.tip", "X half size (m): local horizontal half-width of the projection"));

		Wui::Label(ctx, { startX + coordLabelW + coordFieldW + 6.0f, curY + 2.0f }, "Y", theme.AxisY, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.decal.ext_y"),
			{ startX + coordLabelW * 2.0f + coordFieldW + 6.0f, curY, coordFieldW, 22.0f }, comp->Extents.y, 0.02f, 0.01f, 100.0f, theme))
		{
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + coordLabelW * 2.0f + coordFieldW + 6.0f, curY, coordFieldW, 22.0f }, Wui::Tr("panel.properties.decal.y.tip", "Y half size (m): penetration depth along the projection normal"));

		Wui::Label(ctx, { startX + (coordLabelW + coordFieldW + 6.0f) * 2.0f, curY + 2.0f }, "Z", theme.AxisZ, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.decal.ext_z"),
			{ startX + (coordLabelW + coordFieldW + 6.0f) * 2.0f + coordLabelW, curY, coordFieldW, 22.0f }, comp->Extents.z, 0.02f, 0.01f, 100.0f, theme))
		{
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + (coordLabelW + coordFieldW + 6.0f) * 2.0f + coordLabelW, curY, coordFieldW, 22.0f }, Wui::Tr("panel.properties.decal.z.tip", "Z half size (m): local vertical half-length of the projection"));
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.decal.fade", "Fade Factor:"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.decal.fade_factor"),
			{ startX + 130.0f, curY, contentW - 130.0f, 22.0f }, comp->FadeFactor, 0.01f, 0.0f, 1.0f, theme))
		{
			if (changedFields) changedFields->push_back("FadeFactor");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 130.0f, curY, contentW - 130.0f, 22.0f }, Wui::Tr("panel.properties.decal.fade.tip", "Decal opacity multiplier (0.0 = fully transparent, 1.0 = fully opaque)"));
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.decal.normal_cutoff", "Normal Cutoff (deg):"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.decal.angle_cutoff"),
			{ startX + 160.0f, curY, contentW - 160.0f, 22.0f }, comp->NormalAngleCutoff, 0.5f, 0.0f, 89.0f, theme))
		{
			if (changedFields) changedFields->push_back("NormalAngleCutoff");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 160.0f, curY, contentW - 160.0f, 22.0f },
			Wui::Tr("panel.properties.decal.normal_cutoff.tip", "Maximum angle between surface normal and projection direction (recommended 60 deg). Fades smoothly on steep surfaces to prevent stretching artifacts"));
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.decal.targets", "Target Mask:"), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;

		const float chkHalfW = (contentW - 6.0f) * 0.5f;
		bool affectTerrain = comp->AffectTerrain != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.decal.chk_terrain"),
			{ startX, curY, chkHalfW, 22.0f }, Wui::Tr("panel.properties.decal.terrain", "Terrain"), affectTerrain, theme))
		{
			comp->AffectTerrain = affectTerrain ? 1 : 0;
			if (changedFields) changedFields->push_back("AffectTerrain");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, chkHalfW, 22.0f }, Wui::Tr("panel.properties.decal.terrain.tip", "Landscape 3D"));

		bool affectMeshes = comp->AffectMeshes != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.decal.chk_meshes"),
			{ startX + chkHalfW + 6.0f, curY, chkHalfW, 22.0f }, Wui::Tr("panel.properties.decal.meshes", "Meshes"), affectMeshes, theme))
		{
			comp->AffectMeshes = affectMeshes ? 1 : 0;
			if (changedFields) changedFields->push_back("AffectMeshes");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + chkHalfW + 6.0f, curY, chkHalfW, 22.0f }, Wui::Tr("panel.properties.decal.meshes.tip", "Project onto static and dynamic 3D mesh surfaces"));
		curY += 28.0f;

		return curY - rect.Y;
	}

	static float DrawConvexCollider3DInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<ConvexCollider3DComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		std::string targetModelPath;
		if (comp->MeshSource.HasPath())
		{
			targetModelPath = StringPool::Get().PathOf(comp->MeshSource.Path);
		}
		else if (entity.IsValid() && entity.HasComponent<MeshRendererComponent>())
		{
			const auto& mr = entity.GetComponent<MeshRendererComponent>();
			if (mr.Mesh.HasPath())
				targetModelPath = StringPool::Get().PathOf(mr.Mesh.Path);
		}

		if (!targetModelPath.empty())
		{
			auto& baked = ctx.Persist<CachedBakedCollision>(Wui::HashId("properties.collision.baked"), {});
			if (baked.Path != targetModelPath)
			{
				baked.Path = targetModelPath;
				baked.HasBaked = false;

				Asset::WModelData mdata;
				std::string loadErr;
				if (Asset::WModelIO::ReadFile(targetModelPath, mdata, &loadErr))
				{
					if constexpr (HasCollisionMember<Asset::WModelData>::value)
					{
						if (mdata.Collision.CollisionType != 0 && !mdata.Collision.ConvexHulls.empty())
						{
							baked.HasBaked = true;
							baked.HullCount = static_cast<uint32_t>(mdata.Collision.ConvexHulls.size());
							baked.Concavity = mdata.Collision.ConcavityThreshold;
							baked.MaxVerts = mdata.Collision.MaxVerticesPerHull;
							baked.Profile = mdata.Collision.DefaultCollisionProfile;
						}
					}
				}
			}

			if (baked.HasBaked)
			{
				const Wui::WuiRect badgeRect { startX, curY, contentW, 24.0f };
				Wui::PanelBackground(ctx, badgeRect, Wui::WuiColor{ 0.08f, 0.28f, 0.12f, 0.90f }, 3.0f);
				Wui::HighlightOutline(ctx, badgeRect, theme.Success, 3.0f, 1.0f);
			const auto badgeText = Wui::TrFormat("panel.properties.convex.baked", "Pre-baked: {count} hulls | {profile}",
				{ { "count", std::to_string(baked.HullCount) }, { "profile", baked.Profile } });
			Wui::LiteralLabel(ctx, { startX + 8.0f, curY, contentW - 16.0f, badgeRect.H },
				badgeText, theme.Success, theme.FontSizeSmall);
				curY += 28.0f;

				const Wui::WuiRect syncBtnRect { startX, curY, contentW, 22.0f };
				if (Wui::Button(ctx, Wui::HashId("inspect.convex.sync_asset"), syncBtnRect,
					Wui::Tr("panel.properties.convex.sync", "Sync Parameters from Asset"), theme))
				{
					Asset::WModelData mdata;
					std::string loadErr;
					if (Asset::WModelIO::ReadFile(targetModelPath, mdata, &loadErr))
					{
						if constexpr (HasCollisionMember<Asset::WModelData>::value)
						{
							if (mdata.Collision.CollisionType != 0 && !mdata.Collision.ConvexHulls.empty())
							{
								baked.HasBaked = true;
								baked.HullCount = static_cast<uint32_t>(mdata.Collision.ConvexHulls.size());
								baked.Concavity = mdata.Collision.ConcavityThreshold;
								baked.MaxVerts = mdata.Collision.MaxVerticesPerHull;
								baked.Profile = mdata.Collision.DefaultCollisionProfile;
							}
						}
					}

					comp->HullCount = baked.HullCount;
					comp->ConcavityThreshold = baked.Concavity;
					comp->MaxVerticesPerHull = baked.MaxVerts;
					if (changedFields)
					{
						changedFields->push_back("HullCount");
						changedFields->push_back("ConcavityThreshold");
						changedFields->push_back("MaxVerticesPerHull");
					}
					host.MarkDocumentDirty();
				}
				Wui::Tooltip(ctx, syncBtnRect, Wui::Tr("panel.properties.convex.sync.tip", "Synchronize hull count and concavity tolerance from the model import settings"));
				curY += 26.0f;
			}
			else
			{
				const Wui::WuiRect badgeRect { startX, curY, contentW, 24.0f };
				Wui::PanelBackground(ctx, badgeRect, Wui::WuiColor{ 0.28f, 0.20f, 0.08f, 0.90f }, 3.0f);
				Wui::HighlightOutline(ctx, badgeRect, theme.Warning, 3.0f, 1.0f);
				Wui::LiteralLabel(ctx, { startX + 8.0f, curY, contentW - 16.0f, badgeRect.H },
					Wui::Tr("panel.properties.convex.runtime", "[Runtime Decomposed (CPU)]"), theme.Warning, theme.FontSizeSmall);
				curY += 26.0f;

				curY += Wui::LabelWrapped(ctx, { startX, curY + 2.0f },
					Wui::Tr("panel.properties.convex.prebake.tip", "Tip: Double-click model in Content Browser to pre-bake in Model Editor."),
					contentW, theme.TextMuted, theme.FontSizeCaption, theme) + theme.PadSmall;
			}
		}

		const auto label = Wui::Tr("panel.properties.convex.source", "Source mesh");
		Wui::Label(ctx, { startX, curY + 2.0f }, label, theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;
		DrawAssetMember(host, ctx, { startX, curY, contentW, 22.0f }, entity, *comp,
			&ConvexCollider3DComponent::MeshSource, "MeshSource", "inspect.convex.mesh_pick", label, ".wmodel",
			Wui::Tr("panel.properties.convex.source.tip", "Clear to use the mesh on this entity."), changedFields);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.convex.hull_count", "Hull Count 1~16:"), theme.Text, theme.FontSizeSmall);
		int64_t hullCount = static_cast<int64_t>(comp->HullCount);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.convex.hull_count"),
			{ startX + 160.0f, curY, contentW - 160.0f, 22.0f }, hullCount, 1, 16, theme))
		{
			comp->HullCount = static_cast<uint32_t>(std::clamp(hullCount, int64_t(1), int64_t(16)));
			if (changedFields) changedFields->push_back("HullCount");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 160.0f, curY, contentW - 160.0f, 22.0f },
			Wui::Tr("panel.properties.convex.hull_count.tip", "Maximum convex hull count [1..16]. 1 uses a single QuickHull; >=2 runs V-HACD decomposition."));
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.convex.concavity", "Concavity Error:"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.convex.concavity"),
			{ startX + 160.0f, curY, contentW - 160.0f, 22.0f }, comp->ConcavityThreshold, 0.005f, 0.001f, 1.0f, theme))
		{
			if (changedFields) changedFields->push_back("ConcavityThreshold");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 160.0f, curY, contentW - 160.0f, 22.0f },
			Wui::Tr("panel.properties.convex.concavity.tip", "Concavity tolerance (default 0.05). Smaller values produce finer hulls; larger values merge more aggressively"));
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.convex.vertices", "Max Vertices:"), theme.Text, theme.FontSizeSmall);
		int64_t maxVerts = static_cast<int64_t>(comp->MaxVerticesPerHull);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.convex.max_verts"),
			{ startX + 160.0f, curY, contentW - 160.0f, 22.0f }, maxVerts, 8, 128, theme))
		{
			comp->MaxVerticesPerHull = static_cast<uint32_t>(std::clamp(maxVerts, int64_t(8), int64_t(128)));
			if (changedFields) changedFields->push_back("MaxVerticesPerHull");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 160.0f, curY, contentW - 160.0f, 22.0f },
			Wui::Tr("panel.properties.convex.vertices.tip", "Maximum vertices per Jolt convex hull (8–128)."));
		curY += 26.0f;

		bool isTrigger = comp->IsTrigger != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.convex.is_trigger"),
			{ startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.convex.trigger", "Is Trigger Volume"), isTrigger, theme))
		{
			comp->IsTrigger = isTrigger ? 1 : 0;
			if (changedFields) changedFields->push_back("IsTrigger");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.convex.trigger.tip", "Only sense physics contact events (OnTriggerEnter/Exit); no rigid-body push or blocking."));
		curY += 26.0f;

		const float pBtnGap = 4.0f;
		const float pBtnW = (contentW - pBtnGap * 2.0f) / 3.0f;
		if (Wui::Button(ctx, Wui::HashId("inspect.convex.preset_single"), { startX, curY, pBtnW, 22.0f }, Wui::Tr("panel.properties.convex.single", "1 Hull"), theme))
		{
			comp->HullCount = 1;
			comp->ConcavityThreshold = 0.05f;
			comp->MaxVerticesPerHull = 32;
			if (changedFields) { changedFields->push_back("HullCount"); changedFields->push_back("ConcavityThreshold"); }
			host.MarkDocumentDirty();
		}
		if (Wui::Button(ctx, Wui::HashId("inspect.convex.preset_standard"), { startX + (pBtnW + pBtnGap), curY, pBtnW, 22.0f }, Wui::Tr("panel.properties.convex.standard", "4 Hulls"), theme))
		{
			comp->HullCount = 4;
			comp->ConcavityThreshold = 0.03f;
			comp->MaxVerticesPerHull = 32;
			if (changedFields) { changedFields->push_back("HullCount"); changedFields->push_back("ConcavityThreshold"); }
			host.MarkDocumentDirty();
		}
		if (Wui::Button(ctx, Wui::HashId("inspect.convex.preset_precise"), { startX + (pBtnW + pBtnGap) * 2.0f, curY, pBtnW, 22.0f }, Wui::Tr("panel.properties.convex.precise", "8 Hulls"), theme))
		{
			comp->HullCount = 8;
			comp->ConcavityThreshold = 0.01f;
			comp->MaxVerticesPerHull = 48;
			if (changedFields) { changedFields->push_back("HullCount"); changedFields->push_back("ConcavityThreshold"); }
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		return curY - rect.Y;
	}

	static float DrawWhiteboxInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<WhiteboxComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.whitebox.shape", "Whitebox Shape:"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		const std::vector<std::string> shapeOptions = {
			Wui::Tr("panel.properties.whitebox.box", "Box"),
			Wui::Tr("panel.properties.whitebox.cylinder", "Cylinder"),
			Wui::Tr("panel.properties.whitebox.sphere", "Sphere"),
			Wui::Tr("panel.properties.whitebox.stairs", "Stairs"),
			Wui::Tr("panel.properties.whitebox.wedge", "Wedge"),
			Wui::Tr("panel.properties.whitebox.arch", "Arch")
		};
		int currentShapeIdx = static_cast<int>(comp->Shape);
		if (currentShapeIdx < 0 || currentShapeIdx >= static_cast<int>(shapeOptions.size()))
			currentShapeIdx = 0;

		const Wui::WuiRect shapeRect { startX, curY, contentW, 22.0f };
		Wui::Tooltip(ctx, shapeRect, Wui::Tr("panel.properties.whitebox.shape.tip", "Select a parametric procedural geometry shape"));
		const int beforeShape = currentShapeIdx;
		if (Wui::SearchableCombo(ctx, Wui::HashId("inspect.whitebox.shape_combo"), shapeRect, "",
			shapeOptions, currentShapeIdx, theme, "", false) && currentShapeIdx != beforeShape)
		{
			comp->Shape = static_cast<uint8_t>(currentShapeIdx);
			if (changedFields) changedFields->push_back("Shape");
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.whitebox.dimensions", "Dimensions (X width, Y height, Z length in meters):"), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;

		const float coordLabelW = 14.0f;
		const float coordFieldW = (contentW - (coordLabelW + 6.0f) * 3.0f) / 3.0f;

		// X
		Wui::Label(ctx, { startX, curY + 3.0f }, "X", theme.TextMuted, theme.FontSizeSmall);
		float dimX = comp->Dimensions.x;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.whitebox.dim_x"),
			{ startX + coordLabelW + 2.0f, curY, coordFieldW, 22.0f }, dimX, 0.1f, 0.1f, 500.0f, theme))
		{
			comp->Dimensions.x = std::max(0.1f, dimX);
			if (changedFields) changedFields->push_back("Dimensions");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + coordLabelW + 2.0f, curY, coordFieldW, 22.0f }, Wui::Tr("panel.properties.whitebox.width.tip", "Width X (m)"));

		// Y
		const float col1X = startX + coordLabelW + coordFieldW + 6.0f;
		Wui::Label(ctx, { col1X, curY + 3.0f }, "Y", theme.TextMuted, theme.FontSizeSmall);
		float dimY = comp->Dimensions.y;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.whitebox.dim_y"),
			{ col1X + coordLabelW + 2.0f, curY, coordFieldW, 22.0f }, dimY, 0.1f, 0.1f, 500.0f, theme))
		{
			comp->Dimensions.y = std::max(0.1f, dimY);
			if (changedFields) changedFields->push_back("Dimensions");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { col1X + coordLabelW + 2.0f, curY, coordFieldW, 22.0f }, Wui::Tr("panel.properties.whitebox.height.tip", "Height Y (m)"));

		// Z
		const float col2X = col1X + coordLabelW + coordFieldW + 6.0f;
		Wui::Label(ctx, { col2X, curY + 3.0f }, "Z", theme.TextMuted, theme.FontSizeSmall);
		float dimZ = comp->Dimensions.z;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.whitebox.dim_z"),
			{ col2X + coordLabelW + 2.0f, curY, coordFieldW, 22.0f }, dimZ, 0.1f, 0.1f, 500.0f, theme))
		{
			comp->Dimensions.z = std::max(0.1f, dimZ);
			if (changedFields) changedFields->push_back("Dimensions");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { col2X + coordLabelW + 2.0f, curY, coordFieldW, 22.0f }, Wui::Tr("panel.properties.whitebox.depth.tip", "Length/Depth Z (m)"));
		curY += 28.0f;

		if (comp->GetShapeType() == WhiteboxComponent::ShapeType::Stairs)
		{
			Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.whitebox.steps", "Steps:"), theme.Text, theme.FontSizeSmall);
			curY += 20.0f;
			int64_t stepsVal = comp->Steps;
			if (Wui::DragInt(ctx, Wui::HashId("inspect.whitebox.steps"),
				{ startX, curY, contentW, 22.0f }, stepsVal, 1, 64, theme))
			{
				comp->Steps = static_cast<uint8_t>(std::clamp(stepsVal, int64_t(1), int64_t(64)));
				if (changedFields) changedFields->push_back("Steps");
				host.MarkDocumentDirty();
			}
			Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.whitebox.steps.tip", "Stair steps (1 ~ 64)"));
			curY += 28.0f;
		}
		else if (comp->GetShapeType() == WhiteboxComponent::ShapeType::Cylinder || comp->GetShapeType() == WhiteboxComponent::ShapeType::Sphere || comp->GetShapeType() == WhiteboxComponent::ShapeType::Arch)
		{
			Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.whitebox.subdivisions", "Subdivisions:"), theme.Text, theme.FontSizeSmall);
			curY += 20.0f;
			int64_t subVal = comp->Subdivisions;
			if (Wui::DragInt(ctx, Wui::HashId("inspect.whitebox.subdivs"),
				{ startX, curY, contentW, 22.0f }, subVal, 3, 64, theme))
			{
				comp->Subdivisions = static_cast<uint8_t>(std::clamp(subVal, int64_t(3), int64_t(64)));
				if (changedFields) changedFields->push_back("Subdivisions");
				host.MarkDocumentDirty();
			}
			Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.whitebox.subdivisions.tip", "Cylinder/arc subdivisions (3 ~ 64)"));
			curY += 28.0f;
		}
		else if (comp->GetShapeType() == WhiteboxComponent::ShapeType::Box)
		{
			Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.whitebox.bevel", "Bevel Size:"), theme.Text, theme.FontSizeSmall);
			curY += 20.0f;
			float bevel = comp->BevelSize;
			if (Wui::DragFloat(ctx, Wui::HashId("inspect.whitebox.bevel"),
				{ startX, curY, contentW, 22.0f }, bevel, 0.01f, 0.0f, 0.5f, theme))
			{
				comp->BevelSize = std::clamp(bevel, 0.0f, 0.5f);
				if (changedFields) changedFields->push_back("BevelSize");
				host.MarkDocumentDirty();
			}
			Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.whitebox.bevel.tip", "Box edge bevel radius (0.0 ~ 0.5 m)"));
			curY += 28.0f;
		}

		bool genCol = comp->GenerateCollision != 0;
		const Wui::WuiRect colRect { startX, curY, contentW, 22.0f };
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.whitebox.gencol"), colRect, Wui::Tr("panel.properties.whitebox.collision", "Generate Collision"), genCol, theme))
		{
			comp->GenerateCollision = genCol ? 1 : 0;
			if (changedFields) changedFields->push_back("GenerateCollision");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, colRect, Wui::Tr("panel.properties.whitebox.collision.tip", "Generate a static physics collider for this whitebox entity"));
		curY += 28.0f;

		const Wui::WuiRect bakeBtnRect { startX, curY, contentW, 26.0f };
		if (Wui::Button(ctx, Wui::HashId("inspect.whitebox.bake_btn"), bakeBtnRect, Wui::Tr("panel.properties.whitebox.bake", "Bake to Static Mesh"), theme))
		{
			WhiteboxMesh mesh;
			switch (comp->GetShapeType())
			{
			case WhiteboxComponent::ShapeType::Box:
				WhiteboxBuilder::BuildBox(comp->Dimensions, comp->BevelSize, mesh);
				break;
			case WhiteboxComponent::ShapeType::Cylinder:
				WhiteboxBuilder::BuildCylinder(comp->Dimensions.x * 0.5f, comp->Dimensions.y, comp->Subdivisions, mesh);
				break;
			case WhiteboxComponent::ShapeType::Stairs:
				WhiteboxBuilder::BuildStairs(comp->Dimensions, comp->Steps, mesh);
				break;
			case WhiteboxComponent::ShapeType::Wedge:
				WhiteboxBuilder::BuildWedge(comp->Dimensions, mesh);
				break;
			case WhiteboxComponent::ShapeType::Arch:
				WhiteboxBuilder::BuildArch(comp->Dimensions, comp->Dimensions.x * 0.25f, mesh);
				break;
			}

			if (!mesh.Vertices.empty())
			{
				std::filesystem::create_directories("assets/models");
				std::string modelRelPath = "assets/models/whitebox_" + std::to_string(static_cast<uint32_t>(entity)) + ".wmodel";

				Asset::WModelData mdata;
				mdata.Meta.Valid = true;
				mdata.VertexLayoutId = Asset::WModelIO::kVertexLayoutStandard;
				mdata.Vertices.resize(mesh.Vertices.size());
				for (size_t i = 0; i < mesh.Vertices.size(); ++i)
				{
					mdata.Vertices[i].Position = mesh.Vertices[i];
					mdata.Vertices[i].Normal = i < mesh.Normals.size() ? mesh.Normals[i] : glm::vec3(0, 1, 0);
					mdata.Vertices[i].TexCoord = i < mesh.UVs.size() ? mesh.UVs[i] : glm::vec2(0, 0);
				}
				mdata.Indices = mesh.Indices;

				Asset::WModelSubmesh submesh;
				submesh.IndexOffset = 0;
				submesh.IndexCount = static_cast<uint32_t>(mesh.Indices.size());
				submesh.MaterialSlot = -1;
				mdata.Submeshes.push_back(submesh);

				Asset::WModelMeshRange mrange;
				mrange.FirstSubmesh = 0;
				mrange.SubmeshCount = 1;
				mdata.Meshes.push_back(mrange);

				Asset::WModelNode rootNode;
				rootNode.Parent = -1;
				rootNode.MeshIndex = 0;
				mdata.Nodes.push_back(rootNode);

				std::string writeErr;
				if (Asset::WModelIO::WriteFile(modelRelPath, mdata, &writeErr))
				{
					if (!entity.HasComponent<MeshRendererComponent>())
						entity.AddComponent<MeshRendererComponent>();
					auto& mr = entity.GetComponent<MeshRendererComponent>();
					mr.Mesh = AssetRef{ StringPool::Get().InternPath(modelRelPath), AssetId{} };
					host.Notify(Wui::Tr("panel.properties.whitebox.baked", "Baked whitebox mesh: ") + modelRelPath);
					host.MarkDocumentDirty();
				}
				else
				{
					host.Notify(Wui::Tr("panel.properties.bake_failed", "Bake failed: ") + writeErr);
				}
			}
		}
		Wui::Tooltip(ctx, bakeBtnRect, ".wmodel");
		curY += 32.0f;

		return curY - rect.Y;
	}

	static float DrawSplineInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<SplineComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.spline.settings", "Spline Road Settings:"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		// SceneRenderer resolves the extruded road's surface as a material
		// despite the historical SplineMeshAsset name in the schema.
		const auto surfaceLabel = Wui::Tr("panel.properties.spline.surface", "Road material");
		Wui::Label(ctx, { startX, curY + 2.0f }, surfaceLabel, theme.TextMuted, theme.FontSizeSmall);
		curY += 20.0f;
		DrawAssetMember(host, ctx, { startX, curY, contentW, theme.ControlHeight }, entity, *comp,
			&SplineComponent::SplineMeshAsset, "SplineMeshAsset", "inspect.spline.surface", surfaceLabel, ".wmat",
			Wui::Tr("panel.properties.spline.surface.tip", "Clear to inherit the renderer material on this entity."), changedFields);
		curY += theme.ControlHeight + theme.PadSmall;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.spline.width", "Road Width:"), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;
		float roadW = comp->RoadWidth;
		const Wui::WuiRect widthRect { startX, curY, contentW, 22.0f };
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.spline.road_width"), widthRect, roadW, 0.1f, 0.5f, 50.0f, theme))
		{
			comp->RoadWidth = std::clamp(roadW, 0.5f, 50.0f);
			if (changedFields) changedFields->push_back("RoadWidth");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, widthRect, Wui::Tr("panel.properties.spline.width.tip", "Total width of the extruded road cross-section (m)"));
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.spline.spacing", "Mesh Spacing:"), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;
		float spacing = comp->MeshSpacing;
		const Wui::WuiRect spaceRect { startX, curY, contentW, 22.0f };
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.spline.mesh_spacing"), spaceRect, spacing, 0.1f, 0.2f, 20.0f, theme))
		{
			comp->MeshSpacing = std::clamp(spacing, 0.2f, 20.0f);
			if (changedFields) changedFields->push_back("MeshSpacing");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, spaceRect, Wui::Tr("panel.properties.spline.spacing.tip", "Sampling step along the spline arc length (m)"));
		curY += 28.0f;

		bool closed = comp->ClosedLoop != 0;
		const Wui::WuiRect closedRect { startX, curY, contentW, 22.0f };
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.spline.closed"), closedRect, Wui::Tr("panel.properties.spline.closed", "Closed Loop"), closed, theme))
		{
			comp->ClosedLoop = closed ? 1 : 0;
			if (changedFields) changedFields->push_back("ClosedLoop");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, closedRect, Wui::Tr("panel.properties.spline.closed.tip", "Close the spline by connecting its first and last control points"));
		curY += 26.0f;

		bool extrude = comp->ExtrudeRoad != 0;
		const Wui::WuiRect extrudeRect { startX, curY, contentW, 22.0f };
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.spline.extrude"), extrudeRect, Wui::Tr("panel.properties.spline.extrude", "Extrude Road"), extrude, theme))
		{
			comp->ExtrudeRoad = extrude ? 1 : 0;
			if (changedFields) changedFields->push_back("ExtrudeRoad");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, extrudeRect, Wui::Tr("panel.properties.spline.extrude.tip", "Automatically generate continuous double-sided road geometry along the curve"));
		curY += 26.0f;

		bool genCol = comp->GenerateCollision != 0;
		const Wui::WuiRect colRect { startX, curY, contentW, 22.0f };
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.spline.gencol"), colRect, Wui::Tr("panel.properties.whitebox.collision", "Generate Collision"), genCol, theme))
		{
			comp->GenerateCollision = genCol ? 1 : 0;
			if (changedFields) changedFields->push_back("GenerateCollision");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, colRect, Wui::Tr("panel.properties.spline.collision.tip", "Generate a physics collision mesh for the extruded road"));
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.spline.knots", "Control Knots:"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		Ref<Scene> scene = host.GetActiveScene();
		std::vector<Entity> knots;
		if (scene && entity.IsValid())
		{
			const auto& children = Hierarchy::ChildrenOf(scene->GetRegistry(), static_cast<entt::entity>(entity));
			for (const entt::entity h : children)
			{
				knots.push_back(Entity(scene.get(), h));
			}
		}

		const float knotsBoxH = std::max(60.0f, static_cast<float>(knots.size() * 26.0f + 36.0f));
		const Wui::WuiRect knotsBoxRect { startX, curY, contentW, knotsBoxH };
		Wui::PanelBackground(ctx, knotsBoxRect, theme.ContentBg, 4.0f);
		Wui::HighlightOutline(ctx, knotsBoxRect, theme.Border, 4.0f, 1.0f);

		float innerY = knotsBoxRect.Y + 6.0f;
		for (size_t i = 0; i < knots.size(); ++i)
		{
			Entity knot = knots[i];
			std::string knotName = "Knot_" + std::to_string(i);
			if (knot.HasComponent<TagComponent>())
				knotName = StringPool::Get().NameOf(knot.GetComponent<TagComponent>().Tag);

			glm::vec3 pos = knot.GetComponent<TransformComponent>().Location;
			char posBuf[64];
			std::snprintf(posBuf, sizeof(posBuf), "(%.1f, %.1f, %.1f)", pos.x, pos.y, pos.z);

			const Wui::WuiRect rowRect { knotsBoxRect.X + 4.0f, innerY, knotsBoxRect.W - 8.0f, 22.0f };
			Wui::HoverRow(ctx, rowRect, ctx.IsHovered(rowRect), false, theme);

			Wui::Label(ctx, { rowRect.X + 6.0f, rowRect.Y + 3.0f }, knotName, theme.Text, theme.FontSizeSmall);
			Wui::Label(ctx, { rowRect.X + 75.0f, rowRect.Y + 3.0f }, posBuf, theme.TextMuted, theme.FontSizeSmall);

			const Wui::WuiRect selBtn { rowRect.X + rowRect.W - 54.0f, rowRect.Y + 1.0f, 24.0f, 20.0f };
			if (Wui::Button(ctx, Wui::HashId(("spline.knot.sel." + std::to_string(i)).c_str()), selBtn, "Q", theme))
			{
				host.SetSelectedEntity(knot);
			}
			Wui::Tooltip(ctx, selBtn, Wui::Tr("panel.properties.spline.select.tip", "Select and focus this control point in the viewport"));

			const Wui::WuiRect delBtn { rowRect.X + rowRect.W - 26.0f, rowRect.Y + 1.0f, 24.0f, 20.0f };
			if (Wui::Button(ctx, Wui::HashId(("spline.knot.del." + std::to_string(i)).c_str()), delBtn, "x", theme))
			{
				scene->DeferStructuralChange([knot](Scene& s) {
					Entity k = knot;
					s.DestroyEntity(k);
				});
				host.MarkDocumentDirty();
			}
			Wui::Tooltip(ctx, delBtn, Wui::Tr("panel.properties.spline.remove.tip", "Delete this control point"));

			innerY += 24.0f;
		}

		const Wui::WuiRect addKnotBtn { knotsBoxRect.X + 4.0f, innerY + 2.0f, knotsBoxRect.W - 8.0f, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("inspect.spline.add_knot"), addKnotBtn, Wui::Tr("panel.properties.spline.append", "Add Knot"), theme))
		{
			glm::vec3 newPos { 0.0f };
			if (!knots.empty())
			{
				glm::vec3 lastPos = knots.back().GetComponent<TransformComponent>().Location;
				newPos = lastPos + glm::vec3(10.0f, 0.0f, 0.0f);
			}
			else if (entity.HasComponent<TransformComponent>())
			{
				newPos = entity.GetComponent<TransformComponent>().Location;
			}

			scene->DeferStructuralChange([entity, newPos, knotCount = knots.size()](Scene& s) {
				Entity newKnot = Entity::CreateEntity(&s, "Knot_" + std::to_string(knotCount));
				auto& xf = newKnot.AddComponent<TransformComponent>();
				xf.SetLocation(newPos);
				Hierarchy::SetParent(s.GetRegistry(), static_cast<entt::entity>(newKnot), static_cast<entt::entity>(entity));
			});
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, addKnotBtn, Wui::Tr("panel.properties.spline.append.tip", "Append a new control point at the end of the spline"));

		curY += knotsBoxH + 8.0f;

		const Wui::WuiRect bakeRoadBtn { startX, curY, contentW, 26.0f };
		if (Wui::Button(ctx, Wui::HashId("inspect.spline.bake_road"), bakeRoadBtn, Wui::Tr("panel.properties.spline.bake", "Bake Road to Static Mesh"), theme))
		{
			if (knots.size() >= 2)
			{
				Spline3D spline;
				for (Entity k : knots)
				{
					spline.AddPoint(k.GetComponent<TransformComponent>().Location);
				}

				std::vector<glm::vec3> verts;
				std::vector<glm::vec3> norms;
				std::vector<glm::vec2> uvs;
				std::vector<uint32_t> indices;
				spline.GenerateRoadMesh(comp->RoadWidth, comp->MeshSpacing, verts, norms, uvs, indices);

				if (!verts.empty())
				{
					std::filesystem::create_directories("assets/models");
					std::string modelRelPath = "assets/models/road_" + std::to_string(static_cast<uint32_t>(entity)) + ".wmodel";

					Asset::WModelData mdata;
					mdata.Meta.Valid = true;
					mdata.VertexLayoutId = Asset::WModelIO::kVertexLayoutStandard;
					mdata.Vertices.resize(verts.size());
					for (size_t i = 0; i < verts.size(); ++i)
					{
						mdata.Vertices[i].Position = verts[i];
						mdata.Vertices[i].Normal = i < norms.size() ? norms[i] : glm::vec3(0, 1, 0);
						mdata.Vertices[i].TexCoord = i < uvs.size() ? uvs[i] : glm::vec2(0, 0);
					}
					mdata.Indices = indices;

					Asset::WModelSubmesh submesh;
					submesh.IndexOffset = 0;
					submesh.IndexCount = static_cast<uint32_t>(indices.size());
					submesh.MaterialSlot = -1;
					mdata.Submeshes.push_back(submesh);

					Asset::WModelMeshRange mrange;
					mrange.FirstSubmesh = 0;
					mrange.SubmeshCount = 1;
					mdata.Meshes.push_back(mrange);

					Asset::WModelNode rootNode;
					rootNode.Parent = -1;
					rootNode.MeshIndex = 0;
					mdata.Nodes.push_back(rootNode);

					std::string writeErr;
					if (Asset::WModelIO::WriteFile(modelRelPath, mdata, &writeErr))
					{
						if (!entity.HasComponent<MeshRendererComponent>())
							entity.AddComponent<MeshRendererComponent>();
						auto& mr = entity.GetComponent<MeshRendererComponent>();
						mr.Mesh = AssetRef{ StringPool::Get().InternPath(modelRelPath), AssetId{} };
						host.Notify(Wui::Tr("panel.properties.spline.baked", "Baked spline road mesh: ") + modelRelPath);
						host.MarkDocumentDirty();
					}
					else
					{
						host.Notify(Wui::Tr("panel.properties.bake_failed", "Bake failed: ") + writeErr);
					}
				}
			}
			else
			{
				host.Notify(Wui::Tr("panel.properties.spline.minimum", "A spline road requires at least 2 control points."));
			}
		}
		Wui::Tooltip(ctx, bakeRoadBtn, ".wmodel");
		curY += 32.0f;

		return curY - rect.Y;
	}


	static float DrawWaterBodyInspector(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		Entity entity, void* instance, const Schema::TypeSchema&, const Wui::WuiRect&,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<WaterBodyComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		const Wui::WuiRect badgeRect { startX, curY, 144.0f, 18.0f };
		const Wui::WuiColor badgeBg { 0.05f, 0.40f, 0.65f, 0.28f };
		const Wui::WuiColor badgeBorder { 0.15f, 0.70f, 0.95f, 0.90f };
		Wui::Badge(ctx, badgeRect, Wui::Tr("panel.properties.water.title", "PHYSICAL WATER BODY"), badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);

		const auto subTitle = Wui::TrFormat("panel.properties.water.grid", "{octaves} octaves | Grid {size}x{size}",
			{ { "octaves", std::to_string(static_cast<int>(comp->WaveOctaves)) },
			  { "size", std::to_string(static_cast<int>(comp->GridResolution)) } });
		Wui::LiteralLabel(ctx, { startX + 152.0f, curY, contentW - 152.0f, 20.0f },
			subTitle, theme.TextMuted, theme.FontSizeSmall);
		curY += 26.0f;

		const float fieldLabelW = 150.0f;
		const float fieldControlW = contentW - fieldLabelW;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.water.domain", "Domain & Mesh:"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		// Grid Resolution
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.resolution", "Tessellation:"), theme.Text, theme.FontSizeSmall);
		int64_t gridRes = comp->GridResolution;
		if (Wui::DragInt(ctx, Wui::HashId("inspect.water.grid_res"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, gridRes, 8, 64, theme))
		{
			comp->GridResolution = static_cast<uint8_t>(std::clamp<int64_t>(gridRes, 8, 64));
			if (changedFields) changedFields->push_back("GridResolution");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.resolution.tip", "Water mesh subdivisions per axis [8, 64]; higher values produce finer waves"));
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.water.dynamics", "Gerstner (Wave Dynamics):"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		// Wave Direction Angle
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.heading", "Heading deg:"), theme.Text, theme.FontSizeSmall);
		float waveHeading = comp->WaveDirectionAngle;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.water.heading"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, waveHeading, 1.0f, 0.0f, 360.0f, theme))
		{
			comp->WaveDirectionAngle = std::fmod(waveHeading + 360.0f, 360.0f);
			if (changedFields) changedFields->push_back("WaveDirectionAngle");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.heading.tip", "Primary wave heading [0, 360] degrees"));
		curY += 26.0f;

		// Wave Coupling to Atmospheric Wind
		bool coupleWind = comp->WaveCouplingWind != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.water.chk_couple_wind"),
			{ startX, curY, contentW, 20.0f }, Wui::Tr("panel.properties.water.wind", "Couple Wave Heading to Atmospheric Wind"), coupleWind, theme))
		{
			comp->WaveCouplingWind = coupleWind ? 1 : 0;
			if (changedFields) changedFields->push_back("WaveCouplingWind");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 20.0f }, Wui::Tr("panel.properties.water.wind.tip", "When enabled, wave direction and steepness are driven by the scene weather wind vector"));
		curY += 24.0f;

		// Wave Steepness
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.steepness", "Steepness Q:"), theme.Text, theme.FontSizeSmall);
		float steepness = comp->WaveSteepness;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.water.steepness"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, steepness, 0.01f, 0.01f, 1.0f, theme))
		{
			comp->WaveSteepness = std::clamp(steepness, 0.01f, 1.0f);
			if (changedFields) changedFields->push_back("WaveSteepness");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.steepness.tip", "Gerstner [0.01, 1.0]"));
		curY += 26.0f;

		// Wave Length
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.wavelength", "Wavelength m:"), theme.Text, theme.FontSizeSmall);
		float waveLen = comp->WaveLength;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.water.wavelength"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, waveLen, 0.5f, 1.0f, 300.0f, theme))
		{
			comp->WaveLength = std::clamp(waveLen, 1.0f, 500.0f);
			if (changedFields) changedFields->push_back("WaveLength");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.wavelength.tip", "Base wave length [1.0, 300.0] m"));
		curY += 26.0f;

		// Wave Speed
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.speed", "Wave Speed m/s:"), theme.Text, theme.FontSizeSmall);
		float speed = comp->WaveSpeed;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.water.wavespeed"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, speed, 0.1f, 0.1f, 30.0f, theme))
		{
			comp->WaveSpeed = std::clamp(speed, 0.1f, 50.0f);
			if (changedFields) changedFields->push_back("WaveSpeed");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.speed.tip", "Primary wave speed [0.1, 30.0] m/s"));
		curY += 26.0f;

		// Wave Octaves
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.octaves", "Wave Octaves:"), theme.Text, theme.FontSizeSmall);
		int64_t octaves = comp->WaveOctaves;
		if (Wui::DragInt(ctx, Wui::HashId("inspect.water.octaves"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, octaves, 1, 8, theme))
		{
			comp->WaveOctaves = static_cast<uint8_t>(std::clamp<int64_t>(octaves, 1, 8));
			if (changedFields) changedFields->push_back("WaveOctaves");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.octaves.tip", "Number of stacked Gerstner harmonics [1, 8]; more layers produce richer wave micro-surfaces."));
		curY += 30.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.water.optics", "Optics & Material:"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		// Water Color
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.tint", "Absorption Tint:"), theme.Text, theme.FontSizeSmall);
		const Wui::WuiRect clrRect { startX + fieldLabelW, curY, fieldControlW, 22.0f };
		glm::vec4 curCol(comp->WaterColor.r, comp->WaterColor.g, comp->WaterColor.b, 1.0f);
		if (Wui::ColorField(ctx, Wui::HashId("inspect.water.color"), clrRect, curCol, theme))
		{
			comp->WaterColor = glm::vec3(curCol.r, curCol.g, curCol.b);
			if (changedFields) changedFields->push_back("WaterColor");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, clrRect, Wui::Tr("panel.properties.water.tint.tip", "Beer-Lambert"));
		curY += 26.0f;

		// Water Clarity
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.clarity", "Clarity Depth m:"), theme.Text, theme.FontSizeSmall);
		float clarity = comp->WaterClarity;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.water.clarity"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, clarity, 0.2f, 0.1f, 100.0f, theme))
		{
			comp->WaterClarity = std::max(0.1f, clarity);
			if (changedFields) changedFields->push_back("WaterClarity");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.clarity.tip", "Water light extinction depth [0.1, 100.0] m"));
		curY += 26.0f;

		// Enable Foam & Caustics
		bool foam = comp->EnableFoam != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.water.chk_foam"),
			{ startX, curY, contentW, 20.0f }, Wui::Tr("panel.properties.water.foam", "Wave Crest Foam"), foam, theme))
		{
			comp->EnableFoam = foam ? 1 : 0;
			if (changedFields) changedFields->push_back("EnableFoam");
			host.MarkDocumentDirty();
		}
		curY += 22.0f;

		bool caustics = comp->EnableCaustics != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.water.chk_caustics"),
			{ startX, curY, contentW, 20.0f }, Wui::Tr("panel.properties.water.caustics", "Caustics Projection"), caustics, theme))
		{
			comp->EnableCaustics = caustics ? 1 : 0;
			if (changedFields) changedFields->push_back("EnableCaustics");
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.water.hydro", "Hydrodynamics & Buoyancy:"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		bool buoyancy = comp->EnableBuoyancy != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.water.chk_buoyancy"),
			{ startX, curY, contentW, 20.0f }, Wui::Tr("panel.properties.water.buoyancy", "Enable Physics Buoyancy"), buoyancy, theme))
		{
			comp->EnableBuoyancy = buoyancy ? 1 : 0;
			if (changedFields) changedFields->push_back("EnableBuoyancy");
			host.MarkDocumentDirty();
		}
		curY += 24.0f;

		// Fluid Density
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.density", "Density (kg/m^3):"), theme.Text, theme.FontSizeSmall);
		float density = comp->FluidDensity;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.water.density"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, density, 5.0f, 500.0f, 2000.0f, theme))
		{
			comp->FluidDensity = std::clamp(density, 500.0f, 2500.0f);
			if (changedFields) changedFields->push_back("FluidDensity");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.density.tip", "Fluid density (fresh water 1000, sea water 1025, heavy oil 900)"));
		curY += 26.0f;

		// Fluid Damping
		Wui::Label(ctx, { startX, curY + 3.0f }, Wui::Tr("panel.properties.water.drag", "Viscous Drag:"), theme.Text, theme.FontSizeSmall);
		float damping = comp->FluidDamping;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.water.damping"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, damping, 0.02f, 0.05f, 1.0f, theme))
		{
			comp->FluidDamping = std::clamp(damping, 0.05f, 1.0f);
			if (changedFields) changedFields->push_back("FluidDamping");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.water.drag.tip", "Viscous drag coefficient in fluid [0.05, 1.0]"));
		curY += 30.0f;

		const float cardH = 58.0f;
		const Wui::WuiRect cardRect { startX, curY, contentW, cardH };
		Wui::PanelBackground(ctx, cardRect, theme.CardBg, 4.0f);
		Wui::HighlightOutline(ctx, cardRect, theme.Accent, 4.0f, 1.0f);

		const float theoreticalAmp = comp->WaveLength * 0.04f * comp->WaveSteepness;
		const float wavePeriod = comp->WaveSpeed > 0.01f ? (comp->WaveLength / comp->WaveSpeed) : 0.0f;

		char ampBuf[24] = {}, periodBuf[24] = {}, densBuf[24] = {};
		std::snprintf(ampBuf, sizeof(ampBuf), "%.2f", theoreticalAmp);
		std::snprintf(periodBuf, sizeof(periodBuf), "%.2f", wavePeriod);
		std::snprintf(densBuf, sizeof(densBuf), "%.0f", comp->FluidDensity);
		const std::string teleLine1 = Wui::TrFormat("panel.properties.water.tele_wave",
			"Wave Amp: {amp}m | Period: {period}s",
			{ { "amp", ampBuf }, { "period", periodBuf } });
		const std::string buoyancyState = comp->EnableBuoyancy
			? Wui::Tr("panel.properties.water.buoyancy_active", "Active")
			: Wui::Tr("panel.properties.water.buoyancy_disabled", "Disabled");
		const std::string teleLine2 = Wui::TrFormat("panel.properties.water.tele_buoyancy",
			"Density: {density} kg/m3 | Buoyancy: {state}",
			{ { "density", densBuf }, { "state", buoyancyState } });

		Wui::LiteralLabel(ctx, { cardRect.X + 8.0f, cardRect.Y + 4.0f, cardRect.W - 16.0f, 20.0f }, teleLine1, theme.Accent, 11.5f);
		Wui::LiteralLabel(ctx, { cardRect.X + 8.0f, cardRect.Y + 26.0f, cardRect.W - 16.0f, 20.0f }, teleLine2,
			comp->EnableBuoyancy ? theme.Info : theme.TextMuted, 11.5f);

		curY += cardH + 12.0f;
		return curY - rect.Y;
	}

	static float DrawWeatherSystemInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<WeatherSystemComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const auto markChanged = [&host, changedFields](const char* fieldName)
		{
			if (changedFields && fieldName)
				changedFields->push_back(fieldName);
			host.MarkDocumentDirty();
		};

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.55f, 0.40f, 0.10f, 0.28f };
		const Wui::WuiColor badgeBorder { 0.95f, 0.75f, 0.20f, 0.90f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.weather.badge", "WEATHER SYSTEM");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.weather.badge.tip",
				"Weather System: global dynamic atmospheric weather controller driving time of day, cloud cover, precipitation, ground wetness, and wind. Updates live."));
		}

		int hour = static_cast<int>(comp->TimeOfDay);
		int minute = static_cast<int>((comp->TimeOfDay - static_cast<float>(hour)) * 60.0f);
		const std::string periodStr = (hour >= 5 && hour < 8) ? Wui::Tr("panel.properties.weather.period.sunrise", "Sunrise") :
			((hour >= 8 && hour < 17) ? Wui::Tr("panel.properties.weather.period.daytime", "Daytime") :
			((hour >= 17 && hour < 20) ? Wui::Tr("panel.properties.weather.period.sunset", "Sunset") :
			Wui::Tr("panel.properties.weather.period.night", "Night")));

		char todClock[64];
		std::snprintf(todClock, sizeof(todClock), "%02d:%02d  %s", hour, minute, periodStr.c_str());
		Wui::Label(ctx, { startX + 178.0f, curY + 2.0f }, todClock, theme.Accent, theme.FontSizeSmall);
		curY += 28.0f;

		const float fieldLabelW = std::clamp(contentW * 0.44f, 72.0f, 150.0f);
		const float fieldControlW = std::max(60.0f, contentW - fieldLabelW);

		const auto drawSection = [&](const char* key, const char* fallback)
		{
			curY += 8.0f;
			const Wui::LocalizedLabel label = Wui::TrLabel(key, fallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, label.Text, label.Term, theme.Accent, theme.FontSizeSmall, theme, contentW);
			curY += 20.0f;
		};

		const auto drawToggle = [&](const char* widgetId, const char* labelKey, const char* labelFallback,
			const char* tipKey, const char* tipFallback, bool currentVal, auto&& setter)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 20.0f };
			bool checked = currentVal;
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			if (Wui::Checkbox(ctx, Wui::HashId(widgetId), rowRect, label.Text, label.Term, checked, theme))
			{
				setter(checked);
				markChanged("Flags");
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 24.0f;
		};

		const auto drawFloat = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			float& value, float minVal, float maxVal, const char* unit, int decimals, float valueWidth)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.Decimals = decimals;
			style.ValueWidth = valueWidth;
			bool changed = false;
			if (Wui::DragBarFloat(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, value, minVal, maxVal, theme, style))
			{
				value = std::clamp(value, minVal, maxVal);
				markChanged(fieldName);
				changed = true;
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
			return changed;
		};

		drawSection("panel.properties.weather.section.sun_cycle", "Sun & Cycle");

		drawFloat("inspect.weather.time_of_day", "TimeOfDay",
			"panel.properties.weather.time_of_day", "Time of Day (24h):",
			"panel.properties.weather.time_of_day.tip",
			"Solar time over 24 hours [0.0, 24.0]; elevation and blackbody color are solved continuously.",
			comp->TimeOfDay, 0.0f, 24.0f, "h", 2, 56.0f);

		bool autoCycle = comp->AutoCycleTime != 0;
		const Wui::WuiRect autoCycleRect { startX, curY, contentW, 20.0f };
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.weather.chk_auto_cycle"),
			autoCycleRect, Wui::Tr("panel.properties.weather.auto_cycle", "Auto Cycle Time"), autoCycle, theme))
		{
			comp->AutoCycleTime = autoCycle ? 1 : 0;
			markChanged("AutoCycleTime");
		}
		if (ctx.IsHovered(autoCycleRect))
			ctx.SetTooltip(Wui::Tr("panel.properties.weather.auto_cycle.tip",
				"Auto Cycle: advances solar time continuously frame-by-frame. Default: On. Updates live."));
		curY += 24.0f;

		drawFloat("inspect.weather.cycle_speed", "DayCycleSpeed",
			"panel.properties.weather.cycle_speed", "Cycle Speed:",
			"panel.properties.weather.cycle_speed.tip",
			"Day/night advance speed (hours per real second). Range: 0.001..10.0 h/s. Updates live.",
			comp->DayCycleSpeed, 0.001f, 10.0f, "h/s", 3, 60.0f);

		drawSection("panel.properties.weather.section.atmosphere", "Atmosphere & Precipitation");

		drawFloat("inspect.weather.cloud_cov", "CloudCoverage",
			"panel.properties.weather.cloud_cov", "Cloud Cover:",
			"panel.properties.weather.cloud_cov.tip",
			"Cloud coverage [0.0, 1.0]; attenuates direct light and boosts scattered ambient light.",
			comp->CloudCoverage, 0.0f, 1.0f, "", 2, 52.0f);

		drawFloat("inspect.weather.cloud_dense", "CloudDensity",
			"panel.properties.weather.cloud_dense", "Cloud Density:",
			"panel.properties.weather.cloud_dense.tip",
			"Cloud extinction density and optical thickness [0.1, 10.0]. Updates live.",
			comp->CloudDensity, 0.1f, 10.0f, "", 2, 52.0f);

		drawFloat("inspect.weather.precip", "PrecipitationIntensity",
			"panel.properties.weather.precip", "Precipitation:",
			"panel.properties.weather.precip.tip",
			"Precipitation intensity [0.0, 1.0]; drives ground wetness and humidity integration.",
			comp->PrecipitationIntensity, 0.0f, 1.0f, "", 2, 52.0f);

		drawFloat("inspect.weather.wetness", "Wetness",
			"panel.properties.weather.wetness", "Ground Wetness:",
			"panel.properties.weather.wetness.tip",
			"Ground wetness; accumulates during rain and evaporates with wind and sunlight.",
			comp->Wetness, 0.0f, 1.0f, "", 2, 52.0f);

		drawSection("panel.properties.weather.section.fog", "Atmospheric Fog");

		drawFloat("inspect.weather.fog_density", "FogDensity",
			"panel.properties.weather.fog_density", "Fog Density:",
			"panel.properties.weather.fog_density.tip",
			"Atmospheric height fog density [0.0001, 0.05]. Updates live.",
			comp->FogDensity, 0.0001f, 0.05f, "", 4, 64.0f);

		drawSection("panel.properties.weather.section.wind", "Global Wind Field");

		drawFloat("inspect.weather.wind_speed", "WindSpeed",
			"panel.properties.weather.wind_speed", "Wind Speed:",
			"panel.properties.weather.wind_speed.tip",
			"Atmospheric horizontal wind speed (m/s), driving vegetation sway and wave heading.",
			comp->WindSpeed, 0.0f, 50.0f, "m/s", 1, 60.0f);

		const std::string beaufortDesc = (comp->WindSpeed < 0.3f) ? Wui::Tr("panel.properties.weather.wind_scale.calm", "0 Calm") :
			((comp->WindSpeed < 3.4f) ? Wui::Tr("panel.properties.weather.wind_scale.light", "1-2 Light Breeze") :
			((comp->WindSpeed < 7.9f) ? Wui::Tr("panel.properties.weather.wind_scale.moderate", "3-4 Moderate Breeze") :
			((comp->WindSpeed < 13.8f) ? Wui::Tr("panel.properties.weather.wind_scale.strong", "5-6 Strong Breeze") :
			((comp->WindSpeed < 20.7f) ? Wui::Tr("panel.properties.weather.wind_scale.gale", "7-8 Gale") :
			Wui::Tr("panel.properties.weather.wind_scale.storm", "9+ Violent Storm")))));
		Wui::Label(ctx, { startX + fieldLabelW, curY - 4.0f }, beaufortDesc, theme.Info, 11.5f);
		curY += 20.0f;

		{
			const Wui::WuiRect dirRowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel dirLabel = Wui::TrLabel("panel.properties.weather.wind_dir", "Wind Direction (X/Z):");
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, dirLabel.Text, dirLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			const float halfControlW = (fieldControlW - 4.0f) * 0.5f;
			float dirX = comp->WindDirection.x;
			float dirZ = comp->WindDirection.z;
			bool dirChanged = false;
			if (Wui::DragFloat(ctx, Wui::HashId("inspect.weather.wind_dir_x"),
				{ startX + fieldLabelW, curY, halfControlW, 24.0f }, dirX, 0.05f, -1.0f, 1.0f, theme))
			{
				comp->WindDirection.x = dirX;
				dirChanged = true;
			}
			if (Wui::DragFloat(ctx, Wui::HashId("inspect.weather.wind_dir_z"),
				{ startX + fieldLabelW + halfControlW + 4.0f, curY, halfControlW, 24.0f }, dirZ, 0.05f, -1.0f, 1.0f, theme))
			{
				comp->WindDirection.z = dirZ;
				dirChanged = true;
			}
			if (dirChanged)
			{
				if (glm::length(comp->WindDirection) > 1e-4f)
					comp->WindDirection = glm::normalize(comp->WindDirection);
				markChanged("WindDirection");
			}
			if (ctx.IsHovered(dirRowRect))
				ctx.SetTooltip(Wui::Tr("panel.properties.weather.wind_dir.tip",
					"Atmospheric horizontal wind vector (X/Z), directly driving wave heading. Updates live."));
			curY += 28.0f;
		}

		drawToggle("inspect.weather.chk_vol_cloud",
			"panel.properties.weather.vol_clouds", "Enable Volumetric Clouds",
			"panel.properties.weather.vol_clouds.tip",
			"Enable Volumetric Clouds: activates full-scale 3D raymarched volumetric cloud rendering. Default: On. Updates live.",
			comp->EnableVolumetricCloud != 0, [comp](bool enabled) { comp->EnableVolumetricCloud = enabled ? 1 : 0; });

		drawToggle("inspect.weather.chk_puddles",
			"panel.properties.weather.puddles", "Enable Puddles Reflection",
			"panel.properties.weather.puddles.tip",
			"Enable Puddles Reflection: blends screen-space puddle specular highlights on low ground. Default: On. Updates live.",
			comp->EnablePuddles != 0, [comp](bool enabled) { comp->EnablePuddles = enabled ? 1 : 0; });

		return curY - rect.Y;
	}


	static float DrawWeatherVolumeInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<WeatherVolumeComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const auto markChanged = [&host, changedFields](const char* fieldName)
		{
			if (changedFields && fieldName)
				changedFields->push_back(fieldName);
			host.MarkDocumentDirty();
		};

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.20f, 0.45f, 0.65f, 0.28f };
		const Wui::WuiColor badgeBorder { 0.40f, 0.75f, 0.95f, 0.90f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.weathervol.badge", "BIOME WEATHER VOLUME");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.weathervol.badge.tip",
				"Biome Weather Volume: local trigger and smooth blend volume for regional weather transitions. Updates live."));
		}
		curY += 28.0f;

		const float fieldLabelW = std::clamp(contentW * 0.44f, 72.0f, 150.0f);
		const float fieldControlW = std::max(60.0f, contentW - fieldLabelW);
		const float subGap = 4.0f;
		const float subW = std::max(36.0f, (contentW - subGap * 2.0f) / 3.0f);

		const auto drawToggle = [&](const char* widgetId, const char* labelKey, const char* labelFallback,
			const char* tipKey, const char* tipFallback, bool currentVal, auto&& setter)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 20.0f };
			bool checked = currentVal;
			if (Wui::Checkbox(ctx, Wui::HashId(widgetId), rowRect, Wui::Tr(labelKey, labelFallback), checked, theme))
			{
				setter(checked);
				markChanged("Enabled");
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 24.0f;
		};

		const auto drawFloat = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			float& value, float minVal, float maxVal, const char* unit, int decimals, float valueWidth)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.Decimals = decimals;
			style.ValueWidth = valueWidth;
			bool changed = false;
			if (Wui::DragBarFloat(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, value, minVal, maxVal, theme, style))
			{
				value = std::clamp(value, minVal, maxVal);
				markChanged(fieldName);
				changed = true;
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
			return changed;
		};

		drawToggle("inspect.weathervol.enabled",
			"panel.properties.weathervol.enabled", "Enable Weather Volume",
			"panel.properties.weathervol.enabled.tip",
			"Enable Weather Volume: toggles this local weather zone. Default: On. Updates live.",
			comp->Enabled != 0, [comp](bool enabled) { comp->Enabled = enabled ? 1 : 0; });

		{
			const std::vector<std::string> weatherNames {
				Wui::Tr("panel.properties.weathervol.weather.clear", "Clear"),
				Wui::Tr("panel.properties.weathervol.weather.overcast", "Overcast"),
				Wui::Tr("panel.properties.weathervol.weather.rain", "Rain"),
				Wui::Tr("panel.properties.weathervol.weather.storm", "Storm"),
				Wui::Tr("panel.properties.weathervol.weather.snow", "Snow"),
				Wui::Tr("panel.properties.weathervol.weather.custom", "Custom")
			};
			int weatherIdx = std::clamp(static_cast<int>(comp->TargetWeather), 0, 5);
			const Wui::WuiRect weatherRowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel weatherLabel = Wui::TrLabel("panel.properties.weathervol.target_weather", "Target Weather:");
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, weatherLabel.Text, weatherLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			const int before = weatherIdx;
			if (Wui::Combo(ctx, Wui::HashId("inspect.weathervol.target_weather"),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, weatherLabel.Text, weatherNames, weatherIdx, theme)
				&& weatherIdx != before)
			{
				comp->TargetWeather = static_cast<WeatherSystemComponent::WeatherType>(std::clamp(weatherIdx, 0, 5));
				markChanged("TargetWeather");
			}
			if (ctx.IsHovered(weatherRowRect))
				ctx.SetTooltip(Wui::Tr("panel.properties.weathervol.target_weather.tip",
					"Target Weather: biome atmospheric weather state triggered when entering this volume. Updates live."));
			curY += 28.0f;
		}

		{
			const Wui::WuiRect extGroupRect { startX, curY, contentW, 44.0f };
			const Wui::LocalizedLabel extLabel = Wui::TrLabel("panel.properties.weathervol.extents", "Extents (m) [X / Y / Z]:");
			Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, extLabel.Text, extLabel.Term, theme.Text, theme.FontSizeSmall, theme, contentW);
			curY += 20.0f;
			if (Wui::DragFloat(ctx, Wui::HashId("inspect.weathervol.ext_x"),
				{ startX, curY, subW, 24.0f }, comp->Extents.x, 1.0f, 1.0f, 5000.0f, theme))
			{
				comp->Extents.x = std::max(1.0f, comp->Extents.x);
				markChanged("Extents");
			}
			if (Wui::DragFloat(ctx, Wui::HashId("inspect.weathervol.ext_y"),
				{ startX + subW + subGap, curY, subW, 24.0f }, comp->Extents.y, 1.0f, 1.0f, 5000.0f, theme))
			{
				comp->Extents.y = std::max(1.0f, comp->Extents.y);
				markChanged("Extents");
			}
			if (Wui::DragFloat(ctx, Wui::HashId("inspect.weathervol.ext_z"),
				{ startX + (subW + subGap) * 2.0f, curY, subW, 24.0f }, comp->Extents.z, 1.0f, 1.0f, 5000.0f, theme))
			{
				comp->Extents.z = std::max(1.0f, comp->Extents.z);
				markChanged("Extents");
			}
			if (ctx.IsHovered(extGroupRect))
				ctx.SetTooltip(Wui::Tr("panel.properties.weathervol.extents.tip",
					"Extents (m): local half-extents of the weather volume box along X, Y, Z. Range: 1..5000 m. Updates live."));
			curY += 28.0f;
		}

		drawFloat("inspect.weathervol.blend_dist", "BlendDistance",
			"panel.properties.weathervol.blend_distance", "Blend Distance:",
			"panel.properties.weathervol.blend_distance.tip",
			"Edge blend distance: transition margin around the boundary over which biome weather blends into global weather. Range: 0.1..500.0 m. Updates live.",
			comp->BlendDistance, 0.1f, 500.0f, "m", 1, 60.0f);

		drawFloat("inspect.weathervol.weight", "Weight",
			"panel.properties.weathervol.weight", "Weight:",
			"panel.properties.weathervol.weight.tip",
			"Weight: maximum blend influence factor of this volume [0.0, 1.0]. Range: 0.0..1.0, Default: 1.0. Updates live.",
			comp->Weight, 0.0f, 1.0f, "", 2, 52.0f);

		return curY - rect.Y;
	}

	static float DrawGIProbeVolumeInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<GIProbeVolumeComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.72f, 0.50f, 0.12f, 0.28f };
		const Wui::WuiColor badgeBorder { 0.98f, 0.78f, 0.30f, 0.95f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.giprobe.badge", "GLOBAL ILLUMINATION PROBE VOLUME");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.badge.tip",
				"GI Probe Volume: 3D spherical-harmonics irradiance probe grid with sky/ground bounce color bleeding and OBB transition blending. Updates live."));
		}
		curY += 28.0f;

		const float fieldLabelW = std::min(148.0f, contentW * 0.48f);
		const float fieldControlW = std::max(64.0f, contentW - fieldLabelW);
		const float subGap = 4.0f;
		const float subW = std::max(36.0f, (contentW - subGap * 2.0f) / 3.0f);

		const Wui::WuiRect enabledRect { startX, curY, contentW, 20.0f };
		bool enabled = comp->IsEnabled();
		const Wui::LocalizedLabel enabledLabel = Wui::TrLabel("panel.properties.giprobe.enabled", "Enable GI Probe Volume");
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.giprobe.enabled"), enabledRect, enabledLabel.Text, enabledLabel.Term, enabled, theme))
		{
			comp->SetEnabled(enabled);
			if (changedFields) changedFields->push_back("Flags");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(enabledRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.enabled.tip",
				"Enable GI Probe Volume: toggles indirect GI contribution and viewport gizmos for this volume. Default: On. Updates live."));
		}
		curY += 24.0f;

		const Wui::WuiRect showGizmoRect { startX, curY, contentW, 20.0f };
		bool showGizmo = comp->ShowProbesGizmo();
		const Wui::LocalizedLabel showGizmoLabel = Wui::TrLabel("panel.properties.giprobe.show_gizmo", "Show 3D Probes Gizmo");
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.giprobe.show_gizmo"), showGizmoRect, showGizmoLabel.Text, showGizmoLabel.Term, showGizmo, theme))
		{
			comp->SetShowProbesGizmo(showGizmo);
			if (changedFields) changedFields->push_back("Flags");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(showGizmoRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.show_gizmo.tip",
				"Show 3D Probes Gizmo: renders depth-occluded 3D irradiance probe spheres inside the viewport volume. Default: On. Updates live."));
		}
		curY += 24.0f;

		const Wui::WuiRect autoWeatherRect { startX, curY, contentW, 20.0f };
		bool autoWeather = comp->AutoSyncWeather();
		const Wui::LocalizedLabel autoWeatherLabel = Wui::TrLabel("panel.properties.giprobe.auto_weather", "Auto Sync With Weather");
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.giprobe.auto_weather"), autoWeatherRect, autoWeatherLabel.Text, autoWeatherLabel.Term, autoWeather, theme))
		{
			comp->SetAutoSyncWeather(autoWeather);
			if (changedFields) changedFields->push_back("Flags");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(autoWeatherRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.auto_weather.tip",
				"Auto Sync With Weather: modulates probe sky and ground bounce irradiance using the active weather atmosphere and sun elevation. Default: On. Updates live."));
		}
		curY += 28.0f;

		const Wui::WuiRect extGroupRect { startX, curY, contentW, 44.0f };
		const Wui::LocalizedLabel extLabel = Wui::TrLabel("panel.properties.giprobe.extents", "Extents (m) [X / Y / Z]:");
		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, extLabel.Text, extLabel.Term, theme.Text, theme.FontSizeSmall, theme, contentW);
		curY += 20.0f;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.ext_x"),
			{ startX, curY, subW, 24.0f }, comp->Extents.x, 0.5f, 0.5f, 2000.0f, theme))
		{
			comp->Extents.x = std::clamp(comp->Extents.x, 0.5f, 2000.0f);
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.ext_y"),
			{ startX + subW + subGap, curY, subW, 24.0f }, comp->Extents.y, 0.5f, 0.5f, 2000.0f, theme))
		{
			comp->Extents.y = std::clamp(comp->Extents.y, 0.5f, 2000.0f);
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.ext_z"),
			{ startX + (subW + subGap) * 2.0f, curY, subW, 24.0f }, comp->Extents.z, 0.5f, 0.5f, 2000.0f, theme))
		{
			comp->Extents.z = std::clamp(comp->Extents.z, 0.5f, 2000.0f);
			if (changedFields) changedFields->push_back("Extents");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(extGroupRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.extents.tip",
				"Extents (m): local half-extents of the GI probe volume along X, Y, Z (multiplied by Transform Scale). Range: 0.5..2000 m, Default: (20, 10, 20). Updates live."));
		}
		curY += 28.0f;

		const Wui::WuiRect blendRowRect { startX, curY, contentW, 24.0f };
		const Wui::LocalizedLabel blendDistLabel = Wui::TrLabel("panel.properties.giprobe.blend_dist", "Blend Distance (m):");
		Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, blendDistLabel.Text, blendDistLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.blend_dist"),
			{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, comp->BlendDistance, 0.25f, 0.1f, 200.0f, theme))
		{
			comp->BlendDistance = std::clamp(comp->BlendDistance, 0.1f, 200.0f);
			if (changedFields) changedFields->push_back("BlendDistance");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(blendRowRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.blend_dist.tip",
				"Blend Distance (m): world-space transition margin around the OBB over which probe irradiance blends into global sky GI. Range: 0.1..200 m, Default: 4.0 m. Updates live."));
		}
		curY += 32.0f;

		const Wui::WuiRect bounceRowRect { startX, curY, contentW, 24.0f };
		const Wui::LocalizedLabel bounceLabel = Wui::TrLabel("panel.properties.giprobe.bounce_intensity", "Bounce Intensity:");
		Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, bounceLabel.Text, bounceLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.bounce_intensity"),
			{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, comp->BounceIntensity, 0.05f, 0.0f, 10.0f, theme))
		{
			comp->BounceIntensity = std::clamp(comp->BounceIntensity, 0.0f, 10.0f);
			if (changedFields) changedFields->push_back("BounceIntensity");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(bounceRowRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.bounce_intensity.tip",
				"Bounce Intensity: indirect diffuse and specular bounce radiance multiplier. Range: 0.0..10.0, Default: 1.0 (preset 1.2). Updates live."));
		}
		curY += 28.0f;

		const Wui::WuiRect skyGroupRect { startX, curY, contentW, 44.0f };
		const Wui::LocalizedLabel skyLabel = Wui::TrLabel("panel.properties.giprobe.sky_tint", "Sky Bounce Tint (RGB):");
		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, skyLabel.Text, skyLabel.Term, theme.Text, theme.FontSizeSmall, theme, contentW);
		curY += 20.0f;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.sky_r"),
			{ startX, curY, subW, 24.0f }, comp->SkyBounceTint.r, 0.02f, 0.0f, 2.0f, theme))
		{
			comp->SkyBounceTint.r = std::clamp(comp->SkyBounceTint.r, 0.0f, 2.0f);
			if (changedFields) changedFields->push_back("SkyBounceTint");
			host.MarkDocumentDirty();
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.sky_g"),
			{ startX + subW + subGap, curY, subW, 24.0f }, comp->SkyBounceTint.g, 0.02f, 0.0f, 2.0f, theme))
		{
			comp->SkyBounceTint.g = std::clamp(comp->SkyBounceTint.g, 0.0f, 2.0f);
			if (changedFields) changedFields->push_back("SkyBounceTint");
			host.MarkDocumentDirty();
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.sky_b"),
			{ startX + (subW + subGap) * 2.0f, curY, subW, 24.0f }, comp->SkyBounceTint.b, 0.02f, 0.0f, 2.0f, theme))
		{
			comp->SkyBounceTint.b = std::clamp(comp->SkyBounceTint.b, 0.0f, 2.0f);
			if (changedFields) changedFields->push_back("SkyBounceTint");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(skyGroupRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.sky_tint.tip",
				"Sky Bounce Tint (RGB): upper hemisphere sky diffuse irradiance tint inside the volume. Range: 0.0..2.0, Default: (0.85, 0.92, 1.00). Updates live."));
		}
		curY += 28.0f;

		const Wui::WuiRect groundGroupRect { startX, curY, contentW, 44.0f };
		const Wui::LocalizedLabel groundLabel = Wui::TrLabel("panel.properties.giprobe.ground_color", "Ground Bounce Color (RGB):");
		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, groundLabel.Text, groundLabel.Term, theme.Text, theme.FontSizeSmall, theme, contentW);
		curY += 20.0f;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.ground_r"),
			{ startX, curY, subW, 24.0f }, comp->GroundBounceColor.r, 0.02f, 0.0f, 2.0f, theme))
		{
			comp->GroundBounceColor.r = std::clamp(comp->GroundBounceColor.r, 0.0f, 2.0f);
			if (changedFields) changedFields->push_back("GroundBounceColor");
			host.MarkDocumentDirty();
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.ground_g"),
			{ startX + subW + subGap, curY, subW, 24.0f }, comp->GroundBounceColor.g, 0.02f, 0.0f, 2.0f, theme))
		{
			comp->GroundBounceColor.g = std::clamp(comp->GroundBounceColor.g, 0.0f, 2.0f);
			if (changedFields) changedFields->push_back("GroundBounceColor");
			host.MarkDocumentDirty();
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.giprobe.ground_b"),
			{ startX + (subW + subGap) * 2.0f, curY, subW, 24.0f }, comp->GroundBounceColor.b, 0.02f, 0.0f, 2.0f, theme))
		{
			comp->GroundBounceColor.b = std::clamp(comp->GroundBounceColor.b, 0.0f, 2.0f);
			if (changedFields) changedFields->push_back("GroundBounceColor");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(groundGroupRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.ground_color.tip",
				"Ground Bounce Color (RGB): lower hemisphere ground and wall color bleeding into shadowed/downward surfaces. Range: 0.0..2.0, Default: (0.32, 0.28, 0.22). Updates live."));
		}
		curY += 32.0f;

		const Wui::WuiRect gridGroupRect { startX, curY, contentW, 44.0f };
		const Wui::LocalizedLabel gridLabel = Wui::TrLabel("panel.properties.giprobe.grid", "Probe Grid (X / Y / Z) [1..16]:");
		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, gridLabel.Text, gridLabel.Term, theme.Text, theme.FontSizeSmall, theme, contentW);
		curY += 20.0f;
		int64_t gridX = static_cast<int64_t>(comp->GridCountX);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.giprobe.grid_x"),
			{ startX, curY, subW, 24.0f }, gridX, 1, 16, theme))
		{
			comp->GridCountX = static_cast<uint8_t>(std::clamp<int64_t>(gridX, 1, 16));
			if (changedFields) changedFields->push_back("GridCountX");
			host.MarkDocumentDirty();
		}
		int64_t gridY = static_cast<int64_t>(comp->GridCountY);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.giprobe.grid_y"),
			{ startX + subW + subGap, curY, subW, 24.0f }, gridY, 1, 16, theme))
		{
			comp->GridCountY = static_cast<uint8_t>(std::clamp<int64_t>(gridY, 1, 16));
			if (changedFields) changedFields->push_back("GridCountY");
			host.MarkDocumentDirty();
		}
		int64_t gridZ = static_cast<int64_t>(comp->GridCountZ);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.giprobe.grid_z"),
			{ startX + (subW + subGap) * 2.0f, curY, subW, 24.0f }, gridZ, 1, 16, theme))
		{
			comp->GridCountZ = static_cast<uint8_t>(std::clamp<int64_t>(gridZ, 1, 16));
			if (changedFields) changedFields->push_back("GridCountZ");
			host.MarkDocumentDirty();
		}
		if (ctx.IsHovered(gridGroupRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.grid.tip",
				"Probe Grid (X / Y / Z): subdivision count of 3D irradiance probes along each local axis. Range: 1..16, Default: 4 x 2 x 4. Updates live."));
		}
		curY += 32.0f;

		const GIBakeStatus bakeStatus = GIProbeSolver::GetBakeStatus();
		{
			if (bakeStatus.IsBaking)
			{
				const int pct = static_cast<int>(std::round(std::clamp(bakeStatus.Progress, 0.0f, 1.0f) * 100.0f));
				const std::string bakingText = Wui::TrFormat(
					"panel.properties.giprobe.baking",
					"Baking GI probes asynchronously ({pct}%, {rays} rays)...",
					{ { "pct", std::to_string(pct) }, { "rays", std::to_string(bakeStatus.RaysPerProbe) } });
				Wui::Label(ctx, { startX, curY + 2.0f }, bakingText, theme.Accent, theme.FontSizeSmall);
				curY += 18.0f;

				const Wui::WuiRect progressRect { startX, curY, contentW, 10.0f };
				Wui::WuiProgress progressBar;
				progressBar.Fraction = std::clamp(bakeStatus.Progress, 0.0f, 1.0f);
				progressBar.TrackColor = theme.ContentBg;
				progressBar.FillColor = theme.Accent;
				progressBar.Arrange(progressRect);
				Wui::WuiPaintContext paintCtx(ctx);
				progressBar.Paint(paintCtx);
				curY += 16.0f;
			}
			else
			{
				const float avgSkyVisPct = std::clamp(bakeStatus.AverageSkyVisibility, 0.0f, 1.0f) * 100.0f;
				char skyVisBuf[32] = {};
				char msBuf[32] = {};
				std::snprintf(skyVisBuf, sizeof(skyVisBuf), "%.1f", avgSkyVisPct);
				std::snprintf(msBuf, sizeof(msBuf), "%.1f", bakeStatus.LastDurationMs);
				const std::string bakedStatus = Wui::TrFormat(
					"panel.properties.giprobe.baked_status_full",
					"Baked: {probes} probes | Sky: {sky}% | #{gen} ({ms} ms)",
					{
						{ "probes", std::to_string(bakeStatus.ProbeCount) },
						{ "sky", skyVisBuf },
						{ "gen", std::to_string(bakeStatus.Generation) },
						{ "ms", msBuf }
					});
				Wui::Label(ctx, { startX, curY + 2.0f }, bakedStatus, theme.TextMuted, theme.FontSizeSmall);
				curY += 20.0f;
			}
		}

		const Wui::WuiRect rebuildRect { startX, curY, contentW, 24.0f };
		const Wui::LocalizedLabel rebuildLabel = Wui::TrLabel(
			bakeStatus.IsBaking ? "panel.properties.giprobe.rebuilding_btn" : "panel.properties.giprobe.rebuild",
			bakeStatus.IsBaking ? "Baking GI Probes..." : "Rebuild GI Probes Now");
		const std::string rebuildBtnText = rebuildLabel.Term.empty() ? rebuildLabel.Text : (rebuildLabel.Text + " (" + rebuildLabel.Term + ")");
		if (Wui::Button(ctx, Wui::HashId("inspect.giprobe.rebuild"), rebuildRect, rebuildBtnText, theme))
		{
			GIProbeSolver::RequestForceRebuild();
			host.Notify(Wui::Tr("notice.giprobe.rebuild_started",
				"Rebuilding GI probes asynchronously (128 rays, 2 bounces)..."));
		}
		if (ctx.IsHovered(rebuildRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.giprobe.rebuild.tip",
				"Rebuild GI Probes Now: triggers an immediate 2-bounce raytraced world-space probe bake with shadow rays and hemisphere sky occlusion on the next frame."));
		}
		curY += 28.0f;

		return curY - rect.Y;
	}

	static float DrawLightingSettingsInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<LightingSettingsComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const auto markChanged = [&host, changedFields](const char* fieldName)
		{
			if (changedFields && fieldName)
				changedFields->push_back(fieldName);
			host.MarkDocumentDirty();
		};

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.16f, 0.36f, 0.56f, 0.30f };
		const Wui::WuiColor badgeBorder { 0.44f, 0.78f, 0.98f, 0.95f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.lighting_settings.badge", "HDR LIGHTING & POST-PROCESS");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.lighting_settings.badge.tip",
				"Lighting & Post-Process: configures HDR exposure, filmic tonemapping, GTAO, screen-space contact shadows, Dual-Kawase bloom, indirect GI/SSR, color grading, and buffer visualization. Updates live."));
		}
		curY += 28.0f;

		const float fieldLabelW = std::clamp(contentW * 0.44f, 72.0f, 144.0f);
		const float fieldControlW = std::max(60.0f, contentW - fieldLabelW);
		const float subGap = 4.0f;

		const auto drawSection = [&](const char* key, const char* fallback)
		{
			curY += 8.0f;
			const Wui::LocalizedLabel label = Wui::TrLabel(key, fallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, label.Text, label.Term, theme.Accent, theme.FontSizeSmall, theme, contentW);
			curY += 20.0f;
		};

		const auto drawToggle = [&](const char* widgetId, const char* labelKey, const char* labelFallback,
			const char* tipKey, const char* tipFallback, bool currentVal, auto&& setter)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 20.0f };
			bool checked = currentVal;
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			if (Wui::Checkbox(ctx, Wui::HashId(widgetId), rowRect, label.Text, label.Term, checked, theme))
			{
				setter(checked);
				markChanged("Flags");
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 24.0f;
		};

		const auto drawFloat = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			float& value, float minVal, float maxVal, const char* unit, int decimals, float valueWidth)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.Decimals = decimals;
			style.ValueWidth = valueWidth;
			if (Wui::DragBarFloat(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, value, minVal, maxVal, theme, style))
			{
				value = std::clamp(value, minVal, maxVal);
				markChanged(fieldName);
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
		};

		const auto drawCombo = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			const std::vector<std::string>& options, uint8_t& value)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			const int maxIdx = static_cast<int>(options.size()) - 1;
			int selected = std::clamp<int>(static_cast<int>(value), 0, maxIdx);
			const int before = selected;
			if (Wui::Combo(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, label.Text, options, selected, theme)
				&& selected != before)
			{
				value = static_cast<uint8_t>(std::clamp<int>(selected, 0, maxIdx));
				markChanged(fieldName);
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
		};

		drawToggle("inspect.lighting_settings.enabled",
			"panel.properties.lighting_settings.enabled", "Enable Lighting & Post-Process",
			"panel.properties.lighting_settings.enabled.tip",
			"Enable Lighting & Post-Process: master switch for the HDR post-lighting pipeline. Default: On. Updates live.",
			comp->IsEnabled(), [comp](bool enabled) { comp->SetEnabled(enabled); });

		drawToggle("inspect.lighting_settings.taa",
			"panel.properties.lighting_settings.taa", "Enable TAA & Temporal Accumulation",
			"panel.properties.lighting_settings.taa.tip",
			"Enable TAA & Temporal Accumulation: activates Halton(2,3) sub-pixel filmic TAA with Catmull-Rom YCoCg clipping and temporal denoising for SSGI, SSR, and Volumetric Fog. Default: On. Updates live.",
			comp->IsTaaEnabled(), [comp](bool enabled) { comp->SetTaaEnabled(enabled); });

		const std::vector<std::string> qualityOptions {
			Wui::Tr("panel.properties.lighting_settings.quality.low", "Low"),
			Wui::Tr("panel.properties.lighting_settings.quality.medium", "Medium"),
			Wui::Tr("panel.properties.lighting_settings.quality.high", "High"),
			Wui::Tr("panel.properties.lighting_settings.quality.ultra", "Ultra")
		};
		drawCombo("inspect.lighting_settings.quality_preset", "QualityPreset",
			"panel.properties.lighting_settings.quality", "Quality Preset:",
			"panel.properties.lighting_settings.quality.tip",
			"Quality Preset: scales GTAO sampling count, denoise kernel, and bloom mip resolution. Default: High. Updates live.",
			qualityOptions, comp->QualityPreset);

		const std::vector<std::string> debugViewOptions {
			Wui::Tr("panel.properties.lighting_settings.debug.final_lit", "Final Lit"),
			Wui::Tr("panel.properties.lighting_settings.debug.gtao", "GTAO Occlusion"),
			Wui::Tr("panel.properties.lighting_settings.debug.contact_shadows", "Contact Shadows"),
			Wui::Tr("panel.properties.lighting_settings.debug.world_normals", "World Normals"),
			Wui::Tr("panel.properties.lighting_settings.debug.roughness", "Roughness"),
			Wui::Tr("panel.properties.lighting_settings.debug.bloom", "HDR Bloom"),
			Wui::Tr("panel.properties.lighting_settings.debug.indirect_gi", "Indirect GI"),
			Wui::Tr("panel.properties.lighting_settings.debug.ssr", "Screen-Space Reflections (SSR)"),
			Wui::Tr("panel.properties.lighting_settings.debug.volumetric", "Volumetric Fog & God Rays"),
			Wui::Tr("panel.properties.lighting_settings.debug.hiz_depth", "Hi-Z Depth Pyramid"),
			Wui::Tr("panel.properties.lighting_settings.debug.velocity", "Temporal Motion Vectors"),
			Wui::Tr("panel.properties.lighting_settings.debug.auto_exposure", "Auto-Exposure Meter"),
			Wui::Tr("panel.properties.lighting_settings.debug.pmrem_ibl", "Prefiltered Reflection Probe (PMREM)")
		};
		drawCombo("inspect.lighting_settings.debug_view", "DebugView",
			"panel.properties.lighting_settings.debug_view", "Debug View:",
			"panel.properties.lighting_settings.debug_view.tip",
			"Debug View: isolates individual lighting or G-Buffer render targets in the viewport for inspection. Default: Final Lit. Updates live.",
			debugViewOptions, comp->DebugView);


		drawSection("panel.properties.lighting_settings.section.tonemapping", "Exposure & Tonemapping");
		const std::vector<std::string> tonemapOptions {
			Wui::Tr("panel.properties.lighting_settings.tonemap.agx", "AgX Filmic"),
			Wui::Tr("panel.properties.lighting_settings.tonemap.aces", "ACES Filmic"),
			Wui::Tr("panel.properties.lighting_settings.tonemap.pbr_neutral", "PBR Neutral"),
			Wui::Tr("panel.properties.lighting_settings.tonemap.reinhard", "Reinhard"),
			Wui::Tr("panel.properties.lighting_settings.tonemap.none", "None")
		};
		drawCombo("inspect.lighting_settings.tonemap_mode", "TonemapMode",
			"panel.properties.lighting_settings.tonemap_mode", "Tonemapper:",
			"panel.properties.lighting_settings.tonemap_mode.tip",
			"Tonemapper: selects the HDR-to-display filmic tone reproduction curve. Default: AgX Filmic. Updates live.",
			tonemapOptions, comp->TonemapMode);
		drawFloat("inspect.lighting_settings.exposure_ev", "ExposureEV",
			"panel.properties.lighting_settings.exposure_ev", "Exposure (EV):",
			"panel.properties.lighting_settings.exposure_ev.tip",
			"Exposure (EV): manual exposure compensation in photographic stops. Range: -6.0..6.0 EV, Default: 0.0 EV. Updates live.",
			comp->ExposureEV, -6.0f, 6.0f, "EV", 2, 64.0f);
		drawToggle("inspect.lighting_settings.auto_exposure",
			"panel.properties.lighting_settings.auto_exposure", "Enable Auto Exposure",
			"panel.properties.lighting_settings.auto_exposure.tip",
			"Enable Auto Exposure: enables luminance histogram eye adaptation on top of Exposure EV. Default: Off. Updates live.",
			comp->IsAutoExposureEnabled(), [comp, &markChanged](bool enabled) { comp->SetAutoExposureEnabled(enabled); if (enabled && comp->AutoExposureSpeed <= 0.01f) { comp->AutoExposureSpeed = 2.0f; markChanged("AutoExposureSpeed"); } });
		drawFloat("inspect.lighting_settings.auto_exposure_speed", "AutoExposureSpeed",
			"panel.properties.lighting_settings.auto_exposure_speed", "Adaptation Speed:",
			"panel.properties.lighting_settings.auto_exposure_speed.tip",
			"Adaptation Speed: rate at which auto exposure adapts to scene luminance changes (0 uses manual EV). Range: 0.0..10.0, Default: 0.0. Updates live.",
			comp->AutoExposureSpeed, 0.0f, 10.0f, "", 2, 52.0f);

		drawSection("panel.properties.lighting_settings.section.ao", "Ambient Occlusion & Contact Shadows");
		drawToggle("inspect.lighting_settings.gtao",
			"panel.properties.lighting_settings.gtao", "Enable GTAO",
			"panel.properties.lighting_settings.gtao.tip",
			"Enable GTAO: toggles screen-space Ground-Truth Ambient Occlusion with multi-bounce albedo preservation. Default: On. Updates live.",
			comp->IsGtaoEnabled(), [comp](bool enabled) { comp->SetGtaoEnabled(enabled); });
		drawFloat("inspect.lighting_settings.ao_intensity", "AoIntensity",
			"panel.properties.lighting_settings.ao_intensity", "AO Intensity:",
			"panel.properties.lighting_settings.ao_intensity.tip",
			"AO Intensity: strength multiplier for GTAO crevice darkening. Range: 0.0..2.0, Default: 1.0. Updates live.",
			comp->AoIntensity, 0.0f, 2.0f, "", 2, 52.0f);
		drawFloat("inspect.lighting_settings.ao_radius", "AoRadius",
			"panel.properties.lighting_settings.ao_radius", "AO Radius (m):",
			"panel.properties.lighting_settings.ao_radius.tip",
			"AO Radius (m): world-space horizon search radius for ambient occlusion. Range: 0.1..5.0 m, Default: 0.85 m. Updates live.",
			comp->AoRadius, 0.1f, 5.0f, "m", 2, 58.0f);
		drawToggle("inspect.lighting_settings.contact_shadows",
			"panel.properties.lighting_settings.contact_shadows", "Enable Contact Shadows",
			"panel.properties.lighting_settings.contact_shadows.tip",
			"Enable Contact Shadows: toggles fine-scale screen-space raymarched shadows along the primary directional light. Default: On. Updates live.",
			comp->IsContactShadowsEnabled(), [comp](bool enabled) { comp->SetContactShadowsEnabled(enabled); });
		drawFloat("inspect.lighting_settings.contact_shadow_length", "ContactShadowLength",
			"panel.properties.lighting_settings.contact_shadow_length", "Ray Length (m):",
			"panel.properties.lighting_settings.contact_shadow_length.tip",
			"Ray Length (m): maximum world-space screen-space raymarch distance for contact shadows. Range: 0.0..2.0 m, Default: 0.35 m. Updates live.",
			comp->ContactShadowLength, 0.0f, 2.0f, "m", 2, 58.0f);
		drawFloat("inspect.lighting_settings.contact_shadow_intensity", "ContactShadowIntensity",
			"panel.properties.lighting_settings.contact_shadow_intensity", "Shadow Intensity:",
			"panel.properties.lighting_settings.contact_shadow_intensity.tip",
			"Shadow Intensity: opacity of screen-space contact shadow darkening. Range: 0.0..1.0, Default: 0.70. Updates live.",
			comp->ContactShadowIntensity, 0.0f, 1.0f, "", 2, 52.0f);

		drawSection("panel.properties.lighting_settings.section.bloom", "HDR Bloom");
		drawToggle("inspect.lighting_settings.bloom",
			"panel.properties.lighting_settings.bloom", "Enable HDR Bloom",
			"panel.properties.lighting_settings.bloom.tip",
			"Enable HDR Bloom: toggles physically-based 5-mip Dual-Kawase bloom with Karis anti-firefly weighting. Default: On. Updates live.",
			comp->IsBloomEnabled(), [comp](bool enabled) { comp->SetBloomEnabled(enabled); });
		drawFloat("inspect.lighting_settings.bloom_intensity", "BloomIntensity",
			"panel.properties.lighting_settings.bloom_intensity", "Bloom Intensity:",
			"panel.properties.lighting_settings.bloom_intensity.tip",
			"Bloom Intensity: energy-conserving additive scatter weight of HDR bloom. Range: 0.0..4.0, Default: 0.14. Updates live.",
			comp->BloomIntensity, 0.0f, 4.0f, "", 2, 52.0f);
		drawFloat("inspect.lighting_settings.bloom_threshold", "BloomThreshold",
			"panel.properties.lighting_settings.bloom_threshold", "Bloom Threshold:",
			"panel.properties.lighting_settings.bloom_threshold.tip",
			"Bloom Threshold: linear HDR luminance threshold above which highlights emit bloom. Range: 0.0..10.0, Default: 1.15. Updates live.",
			comp->BloomThreshold, 0.0f, 10.0f, "", 2, 52.0f);
		drawFloat("inspect.lighting_settings.bloom_knee", "BloomKnee",
			"panel.properties.lighting_settings.bloom_knee", "Bloom Soft Knee:",
			"panel.properties.lighting_settings.bloom_knee.tip",
			"Bloom Soft Knee: smooth transition width around the luminance threshold to avoid harsh bloom cutoffs. Range: 0.0..1.0, Default: 0.50. Updates live.",
			comp->BloomKnee, 0.0f, 1.0f, "", 2, 52.0f);

		drawSection("panel.properties.lighting_settings.section.indirect", "Screen-Space Indirect Lighting");
		drawToggle("inspect.lighting_settings.ssgi",
			"panel.properties.lighting_settings.ssgi", "Enable SSGI",
			"panel.properties.lighting_settings.ssgi.tip",
			"Enable SSGI: toggles screen-space global illumination diffuse color bounce. Default: On. Updates live.",
			comp->IsSsgiEnabled(), [comp](bool enabled) { comp->SetSsgiEnabled(enabled); });
		drawFloat("inspect.lighting_settings.ssgi_intensity", "SsgiIntensity",
			"panel.properties.lighting_settings.ssgi_intensity", "SSGI Intensity:",
			"panel.properties.lighting_settings.ssgi_intensity.tip",
			"SSGI Intensity: multiplier for screen-space diffuse bounce illumination. Range: 0.0..3.0, Default: 1.0. Updates live.",
			comp->SsgiIntensity, 0.0f, 3.0f, "", 2, 52.0f);
		drawToggle("inspect.lighting_settings.ssr",
			"panel.properties.lighting_settings.ssr", "Enable SSR",
			"panel.properties.lighting_settings.ssr.tip",
			"Enable SSR: toggles screen-space glossy and mirror reflections. Default: On. Updates live.",
			comp->IsSsrEnabled(), [comp](bool enabled) { comp->SetSsrEnabled(enabled); });
		drawFloat("inspect.lighting_settings.ssr_intensity", "SsrIntensity",
			"panel.properties.lighting_settings.ssr_intensity", "SSR Intensity:",
			"panel.properties.lighting_settings.ssr_intensity.tip",
			"SSR Intensity: intensity multiplier for screen-space reflections. Range: 0.0..2.0, Default: 1.0. Updates live.",
			comp->SsrIntensity, 0.0f, 2.0f, "", 2, 52.0f);

		drawSection("panel.properties.lighting_settings.section.grading", "Color Grading");
		drawFloat("inspect.lighting_settings.saturation", "Saturation",
			"panel.properties.lighting_settings.saturation", "Saturation:",
			"panel.properties.lighting_settings.saturation.tip",
			"Saturation: post-tonemap chroma multiplier (0 = grayscale, 1 = neutral). Range: 0.0..2.0, Default: 1.04. Updates live.",
			comp->Saturation, 0.0f, 2.0f, "", 2, 52.0f);
		drawFloat("inspect.lighting_settings.contrast", "Contrast",
			"panel.properties.lighting_settings.contrast", "Contrast:",
			"panel.properties.lighting_settings.contrast.tip",
			"Contrast: post-tonemap tonal contrast around middle gray. Range: 0.5..2.0, Default: 1.02. Updates live.",
			comp->Contrast, 0.5f, 2.0f, "", 2, 52.0f);
		drawFloat("inspect.lighting_settings.temperature", "Temperature",
			"panel.properties.lighting_settings.temperature", "Temperature:",
			"panel.properties.lighting_settings.temperature.tip",
			"Temperature: white balance warm (+) / cool (-) shift. Range: -1.0..1.0, Default: 0.0. Updates live.",
			comp->Temperature, -1.0f, 1.0f, "", 2, 52.0f);
		drawFloat("inspect.lighting_settings.tint", "Tint",
			"panel.properties.lighting_settings.tint", "Tint:",
			"panel.properties.lighting_settings.tint.tip",
			"Tint: white balance magenta (+) / green (-) shift. Range: -1.0..1.0, Default: 0.0. Updates live.",
			comp->Tint, -1.0f, 1.0f, "", 2, 52.0f);

		return curY - rect.Y;
	}

	static float DrawReflectionProbeInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<ReflectionProbeComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const auto markChanged = [&host, changedFields](const char* fieldName)
		{
			if (changedFields && fieldName)
				changedFields->push_back(fieldName);
			host.MarkDocumentDirty();
		};

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.14f, 0.38f, 0.48f, 0.30f };
		const Wui::WuiColor badgeBorder { 0.49f, 0.83f, 0.99f, 0.95f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.reflection_probe.badge", "REFLECTION PROBE VOLUME");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.reflection_probe.badge.tip",
				"Reflection Probe Volume: local box-parallax environment reflection volume for PBR specular IBL and screen-space reflection fallback. Updates live."));
		}
		curY += 28.0f;

		const float fieldLabelW = std::clamp(contentW * 0.44f, 72.0f, 144.0f);
		const float fieldControlW = std::max(60.0f, contentW - fieldLabelW);
		const float subGap = 4.0f;
		const float subW = std::max(36.0f, (contentW - subGap * 2.0f) / 3.0f);

		const auto drawSection = [&](const char* key, const char* fallback)
		{
			curY += 8.0f;
			const Wui::LocalizedLabel label = Wui::TrLabel(key, fallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, label.Text, label.Term, theme.Accent, theme.FontSizeSmall, theme, contentW);
			curY += 20.0f;
		};

		const auto drawToggle = [&](const char* widgetId, const char* labelKey, const char* labelFallback,
			const char* tipKey, const char* tipFallback, bool currentVal, auto&& setter)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 20.0f };
			bool checked = currentVal;
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			if (Wui::Checkbox(ctx, Wui::HashId(widgetId), rowRect, label.Text, label.Term, checked, theme))
			{
				setter(checked);
				markChanged("Flags");
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 24.0f;
		};

		const auto drawFloat = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			float& value, float minVal, float maxVal, const char* unit, int decimals, float valueWidth)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.Decimals = decimals;
			style.ValueWidth = valueWidth;
			bool changed = false;
			if (Wui::DragBarFloat(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, value, minVal, maxVal, theme, style))
			{
				value = std::clamp(value, minVal, maxVal);
				markChanged(fieldName);
				changed = true;
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
			return changed;
		};

		const auto drawColor3 = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback, glm::vec3& color)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			glm::vec4 rgba(color.r, color.g, color.b, 1.0f);
			if (Wui::ColorField(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, rgba, theme))
			{
				color = glm::clamp(glm::vec3(rgba.r, rgba.g, rgba.b), glm::vec3(0.0f), glm::vec3(1.0f));
				markChanged(fieldName);
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
		};

		drawToggle("inspect.reflection_probe.enabled",
			"panel.properties.reflection_probe.enabled", "Enable Reflection Probe",
			"panel.properties.reflection_probe.enabled.tip",
			"Enable Reflection Probe: toggles local specular IBL reflection contribution and viewport volume gizmos. Default: On. Updates live.",
			comp->IsEnabled(), [comp](bool enabled) { comp->SetEnabled(enabled); });

		drawToggle("inspect.reflection_probe.show_gizmo",
			"panel.properties.reflection_probe.show_gizmo", "Show 3D Volume Gizmo",
			"panel.properties.reflection_probe.show_gizmo.tip",
			"Show 3D Volume Gizmo: draws depth-occluded OBB extents, blend margin, and center chrome meridian sphere in the viewport. Default: On. Updates live.",
			comp->ShowGizmo(), [comp](bool show) { comp->SetShowGizmo(show); });

		drawToggle("inspect.reflection_probe.use_box_projection",
			"panel.properties.reflection_probe.use_box_projection", "Use Box Parallax Projection",
			"panel.properties.reflection_probe.use_box_projection.tip",
			"Use Box Parallax Projection: applies finite box parallax correction so local reflections align with room walls and floors. Default: On. Updates live.",
			comp->UseBoxProjection(), [comp](bool enabled) { comp->SetBoxProjection(enabled); });

		drawToggle("inspect.reflection_probe.realtime_update",
			"panel.properties.reflection_probe.realtime_update", "Realtime Cubemap Update",
			"panel.properties.reflection_probe.realtime_update.tip",
			"Realtime Cubemap Update: refreshes the probe cubemap dynamically when scene lighting or moving objects change. Default: Off. Updates live.",
			comp->IsRealtimeUpdate(), [comp](bool enabled) { comp->SetRealtimeUpdate(enabled); });


		drawSection("panel.properties.reflection_probe.section.volume", "Volume & Blending");

		const Wui::WuiRect extGroupRect { startX, curY, contentW, 44.0f };
		const Wui::LocalizedLabel extLabel = Wui::TrLabel("panel.properties.reflection_probe.extents", "Extents (m) [X / Y / Z]:");
		Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, extLabel.Text, extLabel.Term, theme.Text, theme.FontSizeSmall, theme, contentW);
		curY += 20.0f;
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.reflection_probe.ext_x"),
			{ startX, curY, subW, 24.0f }, comp->Extents.x, 0.25f, 0.25f, 2000.0f, theme))
		{
			comp->Extents.x = std::clamp(comp->Extents.x, 0.25f, 2000.0f);
			markChanged("Extents");
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.reflection_probe.ext_y"),
			{ startX + subW + subGap, curY, subW, 24.0f }, comp->Extents.y, 0.25f, 0.25f, 2000.0f, theme))
		{
			comp->Extents.y = std::clamp(comp->Extents.y, 0.25f, 2000.0f);
			markChanged("Extents");
		}
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.reflection_probe.ext_z"),
			{ startX + (subW + subGap) * 2.0f, curY, subW, 24.0f }, comp->Extents.z, 0.25f, 0.25f, 2000.0f, theme))
		{
			comp->Extents.z = std::clamp(comp->Extents.z, 0.25f, 2000.0f);
			markChanged("Extents");
		}
		if (ctx.IsHovered(extGroupRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.reflection_probe.extents.tip",
				"Extents (m): local half-extents of the reflection probe box along X, Y, Z (scaled by Transform Scale). Range: 0.25..2000 m, Default: (12, 6, 12). Updates live."));
		}
		curY += 28.0f;

		drawFloat("inspect.reflection_probe.blend_distance", "BlendDistance",
			"panel.properties.reflection_probe.blend_distance", "Blend Distance:",
			"panel.properties.reflection_probe.blend_distance.tip",
			"Blend Distance: smooth world-space falloff margin around the probe box boundary. Range: 0.1..100.0 m, Default: 2.5 m. Updates live.",
			comp->BlendDistance, 0.1f, 100.0f, "m", 2, 56.0f);

		{
			const Wui::WuiRect priorityRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel prioLabel = Wui::TrLabel("panel.properties.reflection_probe.priority", "Priority [0..255]:");
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, prioLabel.Text, prioLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			int64_t priorityVal = static_cast<int64_t>(comp->Priority);
			if (Wui::DragInt(ctx, Wui::HashId("inspect.reflection_probe.priority"),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, priorityVal, 0, 255, theme))
			{
				comp->Priority = static_cast<uint8_t>(std::clamp<int64_t>(priorityVal, 0, 255));
				markChanged("Priority");
			}
			if (ctx.IsHovered(priorityRect))
			{
				ctx.SetTooltip(Wui::Tr("panel.properties.reflection_probe.priority.tip",
					"Priority: overlap selection weight when multiple reflection probes cover the same surface (higher wins). Range: 0..255, Default: 1. Updates live."));
			}
			curY += 28.0f;
		}

		drawSection("panel.properties.reflection_probe.section.reflection", "Reflection Shading");

		drawFloat("inspect.reflection_probe.intensity", "Intensity",
			"panel.properties.reflection_probe.intensity", "Intensity:",
			"panel.properties.reflection_probe.intensity.tip",
			"Intensity: specular environment reflection radiance multiplier inside the volume. Range: 0.0..8.0, Default: 1.0. Updates live.",
			comp->Intensity, 0.0f, 8.0f, "", 2, 52.0f);

		drawFloat("inspect.reflection_probe.box_projection_weight", "BoxProjectionWeight",
			"panel.properties.reflection_probe.box_projection_weight", "Box Projection:",
			"panel.properties.reflection_probe.box_projection_weight.tip",
			"Box Projection: blend weight between infinite environment lookup (0) and finite box parallax projection (1). Range: 0.0..1.0, Default: 1.0. Updates live.",
			comp->BoxProjectionWeight, 0.0f, 1.0f, "", 2, 52.0f);

		drawColor3("inspect.reflection_probe.tint", "Tint",
			"panel.properties.reflection_probe.tint", "Reflection Tint:",
			"panel.properties.reflection_probe.tint.tip",
			"Reflection Tint: RGB color tint applied to local environment specular reflections. Default: (1.00, 1.00, 1.00). Updates live.",
			comp->Tint);

		drawColor3("inspect.reflection_probe.sky_tint", "SkyTint",
			"panel.properties.reflection_probe.sky_tint", "Sky Reflection Tint:",
			"panel.properties.reflection_probe.sky_tint.tip",
			"Sky Reflection Tint: upper-hemisphere reflection tint for glossy and metallic surfaces. Default: (0.85, 0.92, 1.00). Updates live.",
			comp->SkyTint);

		drawSection("panel.properties.reflection_probe.section.capture", "Cubemap Capture");

		{
			static constexpr uint16_t kResolutions[4] = { 64u, 128u, 256u, 512u };
			const std::vector<std::string> resOptions {
				Wui::Tr("panel.properties.reflection_probe.resolution.64", "64 px"),
				Wui::Tr("panel.properties.reflection_probe.resolution.128", "128 px"),
				Wui::Tr("panel.properties.reflection_probe.resolution.256", "256 px"),
				Wui::Tr("panel.properties.reflection_probe.resolution.512", "512 px")
			};
			int resIndex = 2;
			if (comp->Resolution <= 64u)
				resIndex = 0;
			else if (comp->Resolution <= 128u)
				resIndex = 1;
			else if (comp->Resolution <= 256u)
				resIndex = 2;
			else
				resIndex = 3;

			const Wui::WuiRect resRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel resLabel = Wui::TrLabel("panel.properties.reflection_probe.resolution", "Resolution:");
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, resLabel.Text, resLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			const int before = resIndex;
			if (Wui::Combo(ctx, Wui::HashId("inspect.reflection_probe.resolution"),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, resLabel.Text, resOptions, resIndex, theme)
				&& resIndex != before)
			{
				comp->Resolution = kResolutions[std::clamp(resIndex, 0, 3)];
				markChanged("Resolution");
			}
			if (ctx.IsHovered(resRect))
			{
				ctx.SetTooltip(Wui::Tr("panel.properties.reflection_probe.resolution.tip",
					"Resolution: cubemap face resolution in pixels (64, 128, 256, or 512 px). Higher values sharpen mirror reflections. Default: 256 px. Updates live."));
			}
			curY += 28.0f;
		}

		if (drawFloat("inspect.reflection_probe.near_clip", "NearClip",
			"panel.properties.reflection_probe.near_clip", "Near Clip:",
			"panel.properties.reflection_probe.near_clip.tip",
			"Near Clip: cubemap capture near plane distance in meters. Range: 0.01..10.0 m, Default: 0.10 m. Updates live.",
			comp->NearClip, 0.01f, 10.0f, "m", 2, 56.0f))
		{
			if (comp->FarClip < comp->NearClip + 0.5f)
			{
				comp->FarClip = std::clamp(comp->NearClip + 0.5f, 1.0f, 2000.0f);
				markChanged("FarClip");
			}
		}

		if (drawFloat("inspect.reflection_probe.far_clip", "FarClip",
			"panel.properties.reflection_probe.far_clip", "Far Clip:",
			"panel.properties.reflection_probe.far_clip.tip",
			"Far Clip: cubemap capture far plane distance in meters. Range: 1.0..2000.0 m, Default: 100.0 m. Updates live.",
			comp->FarClip, 1.0f, 2000.0f, "m", 1, 60.0f))
		{
			if (comp->FarClip < comp->NearClip + 0.5f)
			{
				comp->FarClip = std::clamp(comp->NearClip + 0.5f, 1.0f, 2000.0f);
			}
		}

		curY += 4.0f;
		{
			uint32_t probeGen = 0u;
			uint32_t probeRes = 0u;
			bool probeReady = false;
			LightingPostProcessMath::GetReflectionProbeStatus(probeGen, probeRes, probeReady);
			const std::string statusText = probeReady
				? (Wui::Tr("panel.properties.reflection_probe.status.ready", "PMREM Ready") + " | #" +
				   std::to_string(probeGen) + " | " + std::to_string(probeRes) + "px x 6")
				: Wui::Tr("panel.properties.reflection_probe.status.pending", "PMREM Pending Capture");
			Wui::Label(ctx, { startX, curY + 2.0f }, statusText, theme.TextMuted, theme.FontSizeSmall);
			curY += 20.0f;

			const Wui::WuiRect recaptureRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel recapLabel = Wui::TrLabel("panel.properties.reflection_probe.recapture", "Recapture Reflection Probe Now");
			const std::string recapBtnText = recapLabel.Term.empty() ? recapLabel.Text : (recapLabel.Text + " (" + recapLabel.Term + ")");
			if (Wui::Button(ctx, Wui::HashId("inspect.reflection_probe.recapture"), recaptureRect,
				recapBtnText, theme))
			{
				LightingPostProcessMath::RequestReflectionProbeRecapture();
				host.Notify(Wui::Tr("panel.properties.reflection_probe.recapture_notice",
					"Recapturing 6-face HDR reflection probe and GGX PMREM atlas..."));
			}
			if (ctx.IsHovered(recaptureRect))
			{
				ctx.SetTooltip(Wui::Tr("panel.properties.reflection_probe.recapture.tip",
					"Recapture Reflection Probe Now: renders all 6 linear HDR cubemap faces from this probe and runs GPU GGX PMREM prefiltering immediately."));
			}
			curY += 28.0f;
		}

		return curY - rect.Y;
	}

	static float DrawSpotLight3DInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<SpotLight3DComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const auto markChanged = [&host, changedFields](const char* fieldName)
		{
			if (changedFields && fieldName)
				changedFields->push_back(fieldName);
			host.MarkDocumentDirty();
		};

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.56f, 0.44f, 0.12f, 0.30f };
		const Wui::WuiColor badgeBorder { 1.0f, 0.86f, 0.38f, 0.95f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.spot_light.badge", "SPOT LIGHT 3D");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.spot_light.badge.tip",
				"Spot Light 3D: directional cone light with distance range, penumbra angles, and local shadow atlas support. Updates live."));
		}
		curY += 28.0f;

		const float fieldLabelW = std::clamp(contentW * 0.44f, 72.0f, 144.0f);
		const float fieldControlW = std::max(60.0f, contentW - fieldLabelW);

		const auto drawToggle = [&](const char* widgetId, const char* labelKey, const char* labelFallback,
			const char* tipKey, const char* tipFallback, bool currentVal, auto&& setter)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 20.0f };
			bool checked = currentVal;
			if (Wui::Checkbox(ctx, Wui::HashId(widgetId), rowRect, Wui::Tr(labelKey, labelFallback), checked, theme))
			{
				setter(checked);
				markChanged("CastShadow");
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 24.0f;
		};

		const auto drawFloat = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			float& value, float minVal, float maxVal, const char* unit, int decimals, float valueWidth)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.Decimals = decimals;
			style.ValueWidth = valueWidth;
			bool changed = false;
			if (Wui::DragBarFloat(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, value, minVal, maxVal, theme, style))
			{
				value = std::clamp(value, minVal, maxVal);
				markChanged(fieldName);
				changed = true;
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
			return changed;
		};

		const auto drawColor3 = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback, glm::vec3& color)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			glm::vec4 rgba(color.r, color.g, color.b, 1.0f);
			if (Wui::ColorField(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, rgba, theme))
			{
				color = glm::clamp(glm::vec3(rgba.r, rgba.g, rgba.b), glm::vec3(0.0f), glm::vec3(1.0f));
				markChanged(fieldName);
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
		};

		drawToggle("inspect.spot_light.cast_shadow",
			"panel.properties.spot_light.cast_shadow", "Cast Shadow",
			"panel.properties.spot_light.cast_shadow.tip",
			"Cast Shadow: enables real-time perspective shadow tile allocation in the local shadow atlas. Default: Off. Updates live.",
			comp->CastShadow != 0, [comp](bool shadow) { comp->CastShadow = shadow ? 1 : 0; });

		drawColor3("inspect.spot_light.color", "Color",
			"panel.properties.spot_light.color", "Light Color:",
			"panel.properties.spot_light.color.tip",
			"Light Color: linear RGB color emission of the spot light. Default: (1.00, 1.00, 1.00). Updates live.",
			comp->Color);

		drawFloat("inspect.spot_light.intensity", "Intensity",
			"panel.properties.spot_light.intensity", "Intensity:",
			"panel.properties.spot_light.intensity.tip",
			"Intensity: brightness multiplier of the spot light. Range: 0.0..100.0, Default: 1.0. Updates live.",
			comp->Intensity, 0.0f, 100.0f, "", 2, 52.0f);

		drawFloat("inspect.spot_light.range", "Range",
			"panel.properties.spot_light.range", "Range:",
			"panel.properties.spot_light.range.tip",
			"Range: maximum illumination range along the cone axis in meters. Range: 0.1..1000.0 m, Default: 20.0 m. Updates live.",
			comp->Range, 0.1f, 1000.0f, "m", 1, 60.0f);

		if (drawFloat("inspect.spot_light.inner_cone", "InnerConeAngle",
			"panel.properties.spot_light.inner_cone", "Inner Cone:",
			"panel.properties.spot_light.inner_cone.tip",
			"Inner Cone: inner cone half-angle in degrees where light is at full intensity. Range: 0.0..89.0 deg, Default: 30.0 deg. Updates live.",
			comp->InnerConeAngle, 0.0f, 89.0f, " deg", 1, 60.0f))
		{
			if (comp->OuterConeAngle < comp->InnerConeAngle + 0.1f)
			{
				comp->OuterConeAngle = std::clamp(comp->InnerConeAngle + 0.1f, 0.1f, 90.0f);
				markChanged("OuterConeAngle");
			}
		}

		if (drawFloat("inspect.spot_light.outer_cone", "OuterConeAngle",
			"panel.properties.spot_light.outer_cone", "Outer Cone:",
			"panel.properties.spot_light.outer_cone.tip",
			"Outer Cone: outer cone half-angle in degrees where light attenuates to zero. Range: 0.1..90.0 deg, Default: 45.0 deg. Updates live.",
			comp->OuterConeAngle, 0.1f, 90.0f, " deg", 1, 60.0f))
		{
			if (comp->InnerConeAngle > comp->OuterConeAngle - 0.1f)
			{
				comp->InnerConeAngle = std::clamp(comp->OuterConeAngle - 0.1f, 0.0f, 89.0f);
				markChanged("InnerConeAngle");
			}
		}

		return curY - rect.Y;
	}

	static float DrawAreaLightInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<AreaLightComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const auto markChanged = [&host, changedFields](const char* fieldName)
		{
			if (changedFields && fieldName)
				changedFields->push_back(fieldName);
			host.MarkDocumentDirty();
		};

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.56f, 0.40f, 0.12f, 0.30f };
		const Wui::WuiColor badgeBorder { 1.0f, 0.84f, 0.42f, 0.95f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.area_light.badge", "AREA LIGHT");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.area_light.badge.tip",
				"Area Light: physically-based 3D emitter (Rectangle softbox, Circular Disk, or Linear Tube) with energy-normalized GGX specular and solid-angle diffuse shading. Updates live."));
		}
		curY += 28.0f;

		const float fieldLabelW = std::clamp(contentW * 0.44f, 72.0f, 144.0f);
		const float fieldControlW = std::max(60.0f, contentW - fieldLabelW);


		const auto drawSection = [&](const char* key, const char* fallback)
		{
			curY += 8.0f;
			const Wui::LocalizedLabel label = Wui::TrLabel(key, fallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, label.Text, label.Term, theme.Accent, theme.FontSizeSmall, theme, contentW);
			curY += 20.0f;
		};

		const auto drawToggle = [&](const char* widgetId, const char* labelKey, const char* labelFallback,
			const char* tipKey, const char* tipFallback, bool currentVal, auto&& setter)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 20.0f };
			bool checked = currentVal;
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			if (Wui::Checkbox(ctx, Wui::HashId(widgetId), rowRect, label.Text, label.Term, checked, theme))
			{
				setter(checked);
				markChanged("Flags");
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 24.0f;
		};

		const auto drawFloat = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			float& value, float minVal, float maxVal, const char* unit, int decimals, float valueWidth)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.Decimals = decimals;
			style.ValueWidth = valueWidth;
			bool changed = false;
			if (Wui::DragBarFloat(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, value, minVal, maxVal, theme, style))
			{
				value = std::clamp(value, minVal, maxVal);
				markChanged(fieldName);
				changed = true;
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
			return changed;
		};

		const auto drawColor3 = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback, glm::vec3& color)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			glm::vec4 rgba(color.r, color.g, color.b, 1.0f);
			if (Wui::ColorField(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, rgba, theme))
			{
				color = glm::clamp(glm::vec3(rgba.r, rgba.g, rgba.b), glm::vec3(0.0f), glm::vec3(1.0f));
				markChanged(fieldName);
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
		};

		drawToggle("inspect.area_light.enabled",
			"panel.properties.area_light.enabled", "Enable Area Light",
			"panel.properties.area_light.enabled.tip",
			"Enable Area Light: toggles direct area-light illumination and viewport light gizmos. Default: On. Updates live.",
			comp->IsEnabled(), [comp](bool enabled) { comp->SetEnabled(enabled); });

		drawToggle("inspect.area_light.two_sided",
			"panel.properties.area_light.two_sided", "Two-Sided Emission",
			"panel.properties.area_light.two_sided.tip",
			"Two-Sided Emission: emits light from both the front (-Z) and back (+Z) faces of the panel or disk. Default: Off. Updates live.",
			comp->IsTwoSided(), [comp](bool twoSided) { comp->SetTwoSided(twoSided); });

		drawToggle("inspect.area_light.show_gizmo",
			"panel.properties.area_light.show_gizmo", "Show 3D Light Gizmo",
			"panel.properties.area_light.show_gizmo.tip",
			"Show 3D Light Gizmo: draws depth-occluded 3D shape outline and emission direction rays in the viewport. Default: On. Updates live.",
			comp->ShowGizmo(), [comp](bool show) { comp->SetShowGizmo(show); });

		drawToggle("inspect.area_light.cast_shadow",
			"panel.properties.area_light.cast_shadow", "Cast Shadow",
			"panel.properties.area_light.cast_shadow.tip",
			"Cast Shadow: enables shadow casting for this area light when shadow maps are active. Default: Off. Updates live.",
			comp->CastsShadow(), [comp](bool castShadow) { comp->SetCastShadow(castShadow); });


		drawSection("panel.properties.area_light.section.geometry", "Emitter Shape & Dimensions");

		{
			const std::vector<std::string> shapeOptions {
				Wui::Tr("panel.properties.area_light.shape.rectangle", "Rectangle Softbox"),
				Wui::Tr("panel.properties.area_light.shape.disk", "Circular Disk"),
				Wui::Tr("panel.properties.area_light.shape.tube", "Linear Tube")
			};
			int shapeIndex = std::clamp(static_cast<int>(comp->Shape), 0, 2);
			const Wui::WuiRect shapeRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel shapeLabel = Wui::TrLabel("panel.properties.area_light.shape", "Shape:");
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, shapeLabel.Text, shapeLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			const int before = shapeIndex;
			if (Wui::Combo(ctx, Wui::HashId("inspect.area_light.shape"),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, shapeLabel.Text, shapeOptions, shapeIndex, theme)
				&& shapeIndex != before)
			{
				comp->Shape = static_cast<uint8_t>(std::clamp(shapeIndex, 0, 2));
				markChanged("Shape");
			}
			if (ctx.IsHovered(shapeRect))
			{
				ctx.SetTooltip(Wui::Tr("panel.properties.area_light.shape.tip",
					"Shape: geometric emitter profile (Rectangle Softbox, Circular Disk, or Linear Tube). Default: Rectangle Softbox. Updates live."));
			}
			curY += 28.0f;
		}

		drawFloat("inspect.area_light.width", "Width",
			"panel.properties.area_light.width", "Width:",
			"panel.properties.area_light.width.tip",
			"Width: emitter panel width (Rectangle), diameter (Disk), or length (Tube) in meters (scaled by Transform Scale X). Range: 0.05..100.0 m, Default: 3.00 m. Updates live.",
			comp->Width, 0.05f, 100.0f, "m", 2, 56.0f);

		drawFloat("inspect.area_light.height", "Height",
			"panel.properties.area_light.height", "Height:",
			"panel.properties.area_light.height.tip",
			"Height: emitter panel height (Rectangle) or cross-section thickness (Tube) in meters (scaled by Transform Scale Y). Range: 0.05..100.0 m, Default: 1.50 m. Updates live.",
			comp->Height, 0.05f, 100.0f, "m", 2, 56.0f);

		drawSection("panel.properties.area_light.section.emission", "Emission & Shading");

		drawColor3("inspect.area_light.color", "Color",
			"panel.properties.area_light.color", "Light Color:",
			"panel.properties.area_light.color.tip",
			"Light Color: linear RGB emissive color of the area light surface. Default: (1.00, 0.96, 0.90). Updates live.",
			comp->Color);

		drawFloat("inspect.area_light.intensity", "Intensity",
			"panel.properties.area_light.intensity", "Intensity:",
			"panel.properties.area_light.intensity.tip",
			"Intensity: luminous radiance multiplier of the area light surface. Range: 0.0..100.0, Default: 4.00. Updates live.",
			comp->Intensity, 0.0f, 100.0f, "", 2, 56.0f);

		drawFloat("inspect.area_light.range", "Range",
			"panel.properties.area_light.range", "Range:",
			"panel.properties.area_light.range.tip",
			"Range: maximum illumination attenuation radius in meters. Range: 0.1..500.0 m, Default: 20.0 m. Updates live.",
			comp->Range, 0.1f, 500.0f, "m", 1, 60.0f);

		drawFloat("inspect.area_light.specular_scale", "SpecularScale",
			"panel.properties.area_light.specular_scale", "Specular Scale:",
			"panel.properties.area_light.specular_scale.tip",
			"Specular Scale: specular highlight radiance multiplier on glossy and metallic materials. Range: 0.0..4.0, Default: 1.00. Updates live.",
			comp->SpecularScale, 0.0f, 4.0f, "", 2, 52.0f);

		drawFloat("inspect.area_light.softness", "Softness",
			"panel.properties.area_light.softness", "Softness:",
			"panel.properties.area_light.softness.tip",
			"Softness: angular edge falloff softness from crisp barn-door beam (0.0) to broad softbox diffusion (1.0). Range: 0.0..1.0, Default: 0.50. Updates live.",
			comp->Softness, 0.0f, 1.0f, "", 2, 52.0f);

		return curY - rect.Y;
	}

	static float DrawVolumetricFogInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		(void)visibleRect;

		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<VolumetricFogComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = std::max(120.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + 4.0f;

		const auto markChanged = [&host, changedFields](const char* fieldName)
		{
			if (changedFields && fieldName)
				changedFields->push_back(fieldName);
			host.MarkDocumentDirty();
		};

		const Wui::WuiRect badgeRect { startX, curY, std::min(contentW, 252.0f), 20.0f };
		const Wui::WuiColor badgeBg { 0.16f, 0.36f, 0.54f, 0.30f };
		const Wui::WuiColor badgeBorder { 0.54f, 0.82f, 1.0f, 0.95f };
		const Wui::LocalizedLabel badge = Wui::TrLabel("panel.properties.volumetric_fog.badge", "VOLUMETRIC FOG");
		const std::string badgeText = badge.Term.empty() ? badge.Text : (badge.Text + " (" + badge.Term + ")");
		Wui::Badge(ctx, badgeRect, badgeText,
			badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		if (ctx.IsHovered(badgeRect))
		{
			ctx.SetTooltip(Wui::Tr("panel.properties.volumetric_fog.badge.tip",
				"Volumetric Fog: physically-based raymarched atmospheric fog with Henyey-Greenstein scattering, CSM sun god rays, and spotlight volumetric cones. Updates live."));
		}
		curY += 28.0f;

		const float fieldLabelW = std::clamp(contentW * 0.44f, 72.0f, 148.0f);
		const float fieldControlW = std::max(60.0f, contentW - fieldLabelW);

		const auto drawSection = [&](const char* key, const char* fallback)
		{
			curY += 8.0f;
			const Wui::LocalizedLabel label = Wui::TrLabel(key, fallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 2.0f }, label.Text, label.Term, theme.Accent, theme.FontSizeSmall, theme, contentW);
			curY += 20.0f;
		};

		const auto drawToggle = [&](const char* widgetId, const char* labelKey, const char* labelFallback,
			const char* tipKey, const char* tipFallback, bool currentVal, auto&& setter)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 20.0f };
			bool checked = currentVal;
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			if (Wui::Checkbox(ctx, Wui::HashId(widgetId), rowRect, label.Text, label.Term, checked, theme))
			{
				setter(checked);
				markChanged("Flags");
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 24.0f;
		};

		const auto drawFloat = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback,
			float& value, float minVal, float maxVal, const char* unit, int decimals, float valueWidth)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.Decimals = decimals;
			style.ValueWidth = valueWidth;
			bool changed = false;
			if (Wui::DragBarFloat(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, value, minVal, maxVal, theme, style))
			{
				value = std::clamp(value, minVal, maxVal);
				markChanged(fieldName);
				changed = true;
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
			return changed;
		};

		const auto drawColor3 = [&](const char* widgetId, const char* fieldName, const char* labelKey,
			const char* labelFallback, const char* tipKey, const char* tipFallback, glm::vec3& color)
		{
			const Wui::WuiRect rowRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel label = Wui::TrLabel(labelKey, labelFallback);
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, label.Text, label.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			glm::vec4 rgba(color.r, color.g, color.b, 1.0f);
			if (Wui::ColorField(ctx, Wui::HashId(widgetId),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, rgba, theme))
			{
				color = glm::clamp(glm::vec3(rgba.r, rgba.g, rgba.b), glm::vec3(0.0f), glm::vec3(1.0f));
				markChanged(fieldName);
			}
			if (ctx.IsHovered(rowRect))
				ctx.SetTooltip(Wui::Tr(tipKey, tipFallback));
			curY += 28.0f;
		};

		drawToggle("inspect.volumetric_fog.enabled",
			"panel.properties.volumetric_fog.enabled", "Enable Volumetric Fog",
			"panel.properties.volumetric_fog.enabled.tip",
			"Enable Volumetric Fog: toggles full-screen raymarched volumetric fog and atmospheric light shafts. Default: On. Updates live.",
			comp->IsEnabled(), [comp](bool enabled) { comp->SetEnabled(enabled); });

		drawToggle("inspect.volumetric_fog.sun_god_rays",
			"panel.properties.volumetric_fog.sun_god_rays", "Directional Sun God Rays",
			"panel.properties.volumetric_fog.sun_god_rays.tip",
			"Directional Sun God Rays: samples cascaded shadow maps along each view ray to carve volumetric sunlight shafts. Default: On. Updates live.",
			comp->IsSunGodRaysEnabled(), [comp](bool enabled) { comp->SetSunGodRaysEnabled(enabled); });

		drawToggle("inspect.volumetric_fog.local_light_shafts",
			"panel.properties.volumetric_fog.local_light_shafts", "Local Light Volumetric Shafts",
			"panel.properties.volumetric_fog.local_light_shafts.tip",
			"Local Light Volumetric Shafts: accumulates volumetric scattering cones from spotlights and local light sources. Default: On. Updates live.",
			comp->IsLocalLightShaftsEnabled(), [comp](bool enabled) { comp->SetLocalLightShaftsEnabled(enabled); });

		drawToggle("inspect.volumetric_fog.height_fog",
			"panel.properties.volumetric_fog.height_fog", "Exponential Height Fog",
			"panel.properties.volumetric_fog.height_fog.tip",
			"Exponential Height Fog: decays fog density exponentially with elevation above Base Height for low-lying ground mist. Default: On. Updates live.",
			comp->IsHeightFogEnabled(), [comp](bool enabled) { comp->SetHeightFogEnabled(enabled); });


		drawSection("panel.properties.volumetric_fog.section.atmosphere", "Atmosphere & Density");

		drawColor3("inspect.volumetric_fog.scattering_color", "ScatteringColor",
			"panel.properties.volumetric_fog.scattering_color", "Scattering Color:",
			"panel.properties.volumetric_fog.scattering_color.tip",
			"Scattering Color: aerosol in-scattering RGB color tint for volumetric fog and light shafts. Default: (0.90, 0.93, 0.98). Updates live.",
			comp->ScatteringColor);

		drawColor3("inspect.volumetric_fog.emissive_ambient", "EmissiveAmbient",
			"panel.properties.volumetric_fog.emissive_ambient", "Ambient In-Scattering:",
			"panel.properties.volumetric_fog.emissive_ambient.tip",
			"Ambient In-Scattering: ambient sky radiance scattered inside shadowed fog volumes. Default: (0.07, 0.09, 0.14). Updates live.",
			comp->EmissiveAmbient);

		drawFloat("inspect.volumetric_fog.density", "Density",
			"panel.properties.volumetric_fog.density", "Fog Density:",
			"panel.properties.volumetric_fog.density.tip",
			"Fog Density: base volumetric extinction density controlling overall fog thickness. Range: 0.000..0.500, Default: 0.016. Updates live.",
			comp->Density, 0.0f, 0.5f, "", 3, 56.0f);

		drawFloat("inspect.volumetric_fog.extinction_scale", "ExtinctionScale",
			"panel.properties.volumetric_fog.extinction_scale", "Extinction Scale:",
			"panel.properties.volumetric_fog.extinction_scale.tip",
			"Extinction Scale: Beer-Lambert optical depth transmittance multiplier controlling scene attenuation through fog. Range: 0.00..4.00, Default: 1.00. Updates live.",
			comp->ExtinctionScale, 0.0f, 4.0f, "", 2, 52.0f);

		drawFloat("inspect.volumetric_fog.height_falloff", "HeightFalloff",
			"panel.properties.volumetric_fog.height_falloff", "Height Falloff:",
			"panel.properties.volumetric_fog.height_falloff.tip",
			"Height Falloff: exponential vertical density decay rate above Base Height. Range: 0.00..2.00, Default: 0.14. Updates live.",
			comp->HeightFalloff, 0.0f, 2.0f, "", 2, 52.0f);

		drawFloat("inspect.volumetric_fog.base_height", "BaseHeight",
			"panel.properties.volumetric_fog.base_height", "Base Height:",
			"panel.properties.volumetric_fog.base_height.tip",
			"Base Height: reference ground elevation in meters where exponential height fog reaches base density. Range: -500.0..500.0 m, Default: 0.0 m. Updates live.",
			comp->BaseHeight, -500.0f, 500.0f, "m", 1, 60.0f);

		drawSection("panel.properties.volumetric_fog.section.scattering", "Scattering & Light Shafts");

		drawFloat("inspect.volumetric_fog.anisotropy", "Anisotropy",
			"panel.properties.volumetric_fog.anisotropy", "Anisotropy (g):",
			"panel.properties.volumetric_fog.anisotropy.tip",
			"Anisotropy (g): Henyey-Greenstein phase function anisotropy controlling forward god-ray glow vs back-scatter. Range: -0.80..0.95, Default: 0.70. Updates live.",
			comp->Anisotropy, -0.8f, 0.95f, "", 2, 52.0f);

		drawFloat("inspect.volumetric_fog.sun_shaft_intensity", "SunShaftIntensity",
			"panel.properties.volumetric_fog.sun_shaft_intensity", "Sun Shaft Intensity:",
			"panel.properties.volumetric_fog.sun_shaft_intensity.tip",
			"Sun Shaft Intensity: directional sunlight volumetric god-ray multiplier sampled against CSM shadows. Range: 0.00..8.00, Default: 1.40. Updates live.",
			comp->SunShaftIntensity, 0.0f, 8.0f, "", 2, 52.0f);

		drawFloat("inspect.volumetric_fog.local_light_scattering", "LocalLightScattering",
			"panel.properties.volumetric_fog.local_light_scattering", "Local Light Scattering:",
			"panel.properties.volumetric_fog.local_light_scattering.tip",
			"Local Light Scattering: volumetric scattering intensity multiplier for spotlight cones and local light shadows. Range: 0.00..4.00, Default: 1.15. Updates live.",
			comp->LocalLightScattering, 0.0f, 4.0f, "", 2, 52.0f);

		drawSection("panel.properties.volumetric_fog.section.range_quality", "Range & Raymarch Quality");

		if (drawFloat("inspect.volumetric_fog.start_distance", "StartDistance",
			"panel.properties.volumetric_fog.start_distance", "Start Distance:",
			"panel.properties.volumetric_fog.start_distance.tip",
			"Start Distance: camera distance in meters before volumetric fog begins accumulating. Range: 0.0..100.0 m, Default: 1.2 m. Updates live.",
			comp->StartDistance, 0.0f, 100.0f, "m", 1, 60.0f))
		{
			if (comp->MaxDistance < comp->StartDistance + 1.0f)
			{
				comp->MaxDistance = std::clamp(comp->StartDistance + 1.0f, 5.0f, 500.0f);
				markChanged("MaxDistance");
			}
		}

		if (drawFloat("inspect.volumetric_fog.max_distance", "MaxDistance",
			"panel.properties.volumetric_fog.max_distance", "Max Distance:",
			"panel.properties.volumetric_fog.max_distance.tip",
			"Max Distance: maximum volumetric raymarch distance in meters from the camera. Range: 5.0..500.0 m, Default: 110.0 m. Updates live.",
			comp->MaxDistance, 5.0f, 500.0f, "m", 1, 60.0f))
		{
			if (comp->MaxDistance < comp->StartDistance + 1.0f)
			{
				comp->StartDistance = std::clamp(comp->MaxDistance - 1.0f, 0.0f, 100.0f);
				markChanged("StartDistance");
			}
		}

		{
			const Wui::WuiRect stepsRect { startX, curY, contentW, 24.0f };
			const Wui::LocalizedLabel stepsLabel = Wui::TrLabel("panel.properties.volumetric_fog.ray_steps", "Raymarch Steps:");
			Wui::LabelWithTerm(ctx, { startX, curY + 4.0f }, stepsLabel.Text, stepsLabel.Term, theme.Text, theme.FontSizeSmall, theme, fieldLabelW - 4.0f);
			int64_t rayStepsVal = static_cast<int64_t>(comp->RaySteps);
			if (Wui::DragInt(ctx, Wui::HashId("inspect.volumetric_fog.ray_steps"),
				{ startX + fieldLabelW, curY, fieldControlW, 24.0f }, rayStepsVal, 12, 64, theme))
			{
				comp->RaySteps = static_cast<uint8_t>(std::clamp<int64_t>(rayStepsVal, 12, 64));
				markChanged("RaySteps");
			}
			if (ctx.IsHovered(stepsRect))
			{
				ctx.SetTooltip(Wui::Tr("panel.properties.volumetric_fog.ray_steps.tip",
					"Raymarch Steps: number of volumetric raymarch samples per pixel (higher values reduce banding at higher GPU cost). Range: 12..64, Default: 32. Updates live."));
			}
			curY += 28.0f;
		}

		return curY - rect.Y;
	}

	static void BeginPhysicsInspectorCard(
		Wui::WuiContext& ctx,
		const Wui::WuiRect& cardRect,
		const Wui::WuiColor& accent,
		const std::string& badgeText,
		const std::string& badgeTooltip,
		const std::string& telemetryText,
		const std::string& telemetryTooltip,
		const Wui::WuiTheme& theme,
		float& outInnerX,
		float& outInnerW,
		float& outNextY)
	{
		const float pad = theme.Pad;
		const float radius = theme.Radius;
		const Wui::WuiColor borderColor { accent.R, accent.G, accent.B, 0.55f };
		const Wui::WuiColor badgeBg { accent.R, accent.G, accent.B, 0.22f };

		Wui::PanelBackground(ctx, cardRect, theme.CardBg, radius);
		Wui::HighlightOutline(ctx, cardRect, borderColor, radius, 1.0f);

		outInnerX = cardRect.X + pad;
		outInnerW = std::max(120.0f, cardRect.W - pad * 2.0f);
		float y = cardRect.Y + pad;

		const Wui::WuiRect badgeRect { outInnerX, y, std::min(outInnerW, 240.0f), 20.0f };
		Wui::Badge(ctx, badgeRect, badgeText, badgeBg, accent, theme, 10.5f, true, 3.0f);
		Wui::Tooltip(ctx, badgeRect, badgeTooltip);
		y += 24.0f;

		const Wui::WuiRect telemetryRect { outInnerX, y, outInnerW, 18.0f };
		const std::string clipped = Wui::EllipsizeMiddleToWidth(ctx, telemetryText, outInnerW, theme.FontSizeCaption);
		Wui::Label(ctx, { outInnerX, y + 2.0f }, clipped, theme.TextMuted, theme.FontSizeCaption);
		Wui::Tooltip(ctx, telemetryRect, clipped == telemetryText ? telemetryTooltip : telemetryText + "\n" + telemetryTooltip);
		y += 24.0f;

		outNextY = y;
	}

	static float DrawBuoyancyInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		BuoyancyComponent& comp,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float btnH = theme.ControlHeight;
		const float cardH = 88.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const float flowSpeed = glm::length(comp.FlowVelocity);
		const auto telemetryBuf = Wui::TrFormat("panel.properties.buoyancy.telemetry",
			"{state} | Density: {density} kg/m3 | Water Y: {height} m | Flow: {flow} m/s",
			{ { "state", comp.BuoyancyScale >= 1.0f ? Wui::Tr("panel.properties.buoyancy.floating", "Floating")
				: Wui::Tr("panel.properties.buoyancy.sinking", "Sinking") },
			  { "density", FormatFloatText(comp.FluidDensity, 0) }, { "height", FormatFloatText(comp.WaterLevelY, 2) },
			  { "flow", FormatFloatText(flowSpeed, 1) } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Info,
			Wui::Tr("panel.properties.buoyancy.badge", "BUOYANCY / HYDRODYNAMICS"),
			Wui::Tr("panel.properties.buoyancy.badge.tip",
				"Archimedes 3D submerged-volume buoyancy with Gerstner WaterBody interaction, current push, and hydrodynamic drag. Updates live."),
			telemetryBuf,
			Wui::Tr("panel.properties.buoyancy.telemetry.tip",
				"Live buoyancy summary: regime (>1 floats, <1 sinks), fluid density, reference water Y, and current speed."),
			theme, innerX, innerW, y);

		const auto markPreset = [&host, changedFields]()
		{
			if (changedFields)
			{
				changedFields->push_back("FluidDensity");
				changedFields->push_back("BuoyancyScale");
				changedFields->push_back("LinearDrag");
				changedFields->push_back("AngularDrag");
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		};

		const float btnW = std::max(36.0f, (innerW - gap * 2.0f) / 3.0f);
		const Wui::WuiRect b0 { innerX, y, btnW, btnH };
		const Wui::WuiRect b1 { innerX + btnW + gap, y, btnW, btnH };
		const Wui::WuiRect b2 { innerX + (btnW + gap) * 2.0f, y, btnW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.buoyancy.preset.fresh"), b0,
			Wui::Tr("panel.properties.buoyancy.preset.fresh", "Fresh Water"), theme))
		{
			comp.FluidDensity = 1000.0f; comp.BuoyancyScale = 1.25f; comp.LinearDrag = 3.0f; comp.AngularDrag = 1.5f;
			markPreset();
		}
		Wui::Tooltip(ctx, b0, Wui::Tr("panel.properties.buoyancy.preset.fresh.tip",
			"Preset: Fresh Water (1000 kg/m3, Buoyancy 1.25, Drag 3.0/1.5). Default floating timber or crate."));

		if (Wui::Button(ctx, Wui::HashId("inspect.buoyancy.preset.sea"), b1,
			Wui::Tr("panel.properties.buoyancy.preset.sea", "Sea Water"), theme))
		{
			comp.FluidDensity = 1025.0f; comp.BuoyancyScale = 1.35f; comp.LinearDrag = 3.5f; comp.AngularDrag = 1.8f;
			markPreset();
		}
		Wui::Tooltip(ctx, b1, Wui::Tr("panel.properties.buoyancy.preset.sea.tip",
			"Preset: Sea Water (1025 kg/m3, Buoyancy 1.35, Drag 3.5/1.8). Higher lift for ocean hulls and buoys."));

		if (Wui::Button(ctx, Wui::HashId("inspect.buoyancy.preset.sink"), b2,
			Wui::Tr("panel.properties.buoyancy.preset.sink", "Heavy Sink"), theme))
		{
			comp.FluidDensity = 1000.0f; comp.BuoyancyScale = 0.55f; comp.LinearDrag = 5.0f; comp.AngularDrag = 2.5f;
			markPreset();
		}
		Wui::Tooltip(ctx, b2, Wui::Tr("panel.properties.buoyancy.preset.sink.tip",
			"Preset: Heavy Sink (1000 kg/m3, Buoyancy 0.55, Drag 5.0/2.5). Submerges slowly with strong water resistance."));

		return cardH + gap * 3.0f;
	}

	static float DrawVehicleInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		VehicleComponent& comp,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float btnH = theme.ControlHeight;
		const float cardH = 116.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const char* driveLabel = (comp.DriveMode == 1) ? "RWD" : ((comp.DriveMode == 2) ? "FWD" : "AWD");
		const auto telemetryBuf = Wui::TrFormat("panel.properties.vehicle.telemetry",
			"Speed: {speed} km/h | Wheels: {wheels}/4 | {drive} | {state}",
			{ { "speed", FormatFloatText(comp.CurrentSpeedKmh, 1) }, { "wheels", std::to_string(comp.GroundedWheels) },
			  { "drive", driveLabel }, { "state", comp.Enabled ? Wui::Tr("panel.properties.vehicle.active", "Active")
				: Wui::Tr("panel.properties.vehicle.disabled", "Disabled") } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Accent,
			Wui::Tr("panel.properties.vehicle.badge", "4-WHEEL VEHICLE"),
			Wui::Tr("panel.properties.vehicle.badge.tip",
				"4-wheel physical vehicle with spring-damper raycast suspension, Ackermann steering, engine/brake torque, and tire grip."),
			telemetryBuf,
			Wui::Tr("panel.properties.vehicle.telemetry.tip",
				"Live read-only vehicle telemetry: chassis speed (km/h), grounded wheels [0..4], drivetrain mode, and simulation status."),
			theme, innerX, innerW, y);

		const auto markChassisPreset = [&host, changedFields]()
		{
			if (changedFields)
			{
				for (const char* fieldName : { "Wheelbase", "TrackWidth", "WheelRadius", "SuspensionRestLength",
					"SuspensionFrequency", "SuspensionDamping", "MaxEngineTorque", "MaxBrakeTorque",
					"MaxSteerAngleDeg", "TireLateralGrip", "TireLongitudinalGrip", "DriveMode" })
					changedFields->push_back(fieldName);
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		};

		const float btnW = std::max(36.0f, (innerW - gap * 2.0f) / 3.0f);
		const Wui::WuiRect p0 { innerX, y, btnW, btnH };
		const Wui::WuiRect p1 { innerX + btnW + gap, y, btnW, btnH };
		const Wui::WuiRect p2 { innerX + (btnW + gap) * 2.0f, y, btnW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.vehicle.preset.sedan"), p0,
			Wui::Tr("panel.properties.vehicle.preset.sedan", "Sedan FWD"), theme))
		{
			comp.Wheelbase = 2.65f; comp.TrackWidth = 1.58f; comp.WheelRadius = 0.34f;
			comp.SuspensionRestLength = 0.42f; comp.SuspensionFrequency = 2.0f; comp.SuspensionDamping = 0.72f;
			comp.MaxEngineTorque = 420.0f; comp.MaxBrakeTorque = 1200.0f; comp.MaxSteerAngleDeg = 35.0f;
			comp.TireLateralGrip = 2.2f; comp.TireLongitudinalGrip = 1.8f; comp.DriveMode = 2;
			markChassisPreset();
		}
		Wui::Tooltip(ctx, p0, Wui::Tr("panel.properties.vehicle.preset.sedan.tip",
			"Preset: Balanced FWD Sedan (Wheelbase 2.65m, 420 N*m, 2.0 Hz suspension)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.vehicle.preset.sport"), p1,
			Wui::Tr("panel.properties.vehicle.preset.sport", "Sport RWD"), theme))
		{
			comp.Wheelbase = 2.55f; comp.TrackWidth = 1.72f; comp.WheelRadius = 0.33f;
			comp.SuspensionRestLength = 0.32f; comp.SuspensionFrequency = 2.8f; comp.SuspensionDamping = 0.85f;
			comp.MaxEngineTorque = 680.0f; comp.MaxBrakeTorque = 1800.0f; comp.MaxSteerAngleDeg = 32.0f;
			comp.TireLateralGrip = 3.1f; comp.TireLongitudinalGrip = 2.6f; comp.DriveMode = 1;
			markChassisPreset();
		}
		Wui::Tooltip(ctx, p1, Wui::Tr("panel.properties.vehicle.preset.sport.tip",
			"Preset: Stiff RWD Sport Coupe (680 N*m, 2.8 Hz suspension, high lateral cornering grip)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.vehicle.preset.offroad"), p2,
			Wui::Tr("panel.properties.vehicle.preset.offroad", "Offroad AWD"), theme))
		{
			comp.Wheelbase = 2.90f; comp.TrackWidth = 1.85f; comp.WheelRadius = 0.45f;
			comp.SuspensionRestLength = 0.65f; comp.SuspensionFrequency = 1.5f; comp.SuspensionDamping = 0.65f;
			comp.MaxEngineTorque = 780.0f; comp.MaxBrakeTorque = 1600.0f; comp.MaxSteerAngleDeg = 38.0f;
			comp.TireLateralGrip = 2.0f; comp.TireLongitudinalGrip = 2.4f; comp.DriveMode = 0;
			markChassisPreset();
		}
		Wui::Tooltip(ctx, p2, Wui::Tr("panel.properties.vehicle.preset.offroad.tip",
			"Preset: Long-travel AWD Offroad 4x4 (0.65m strut travel, 0.45m wheels, 780 N*m torque)."));

		y += btnH + gap;
		const float actW = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect a0 { innerX, y, actW, btnH };
		const Wui::WuiRect a1 { innerX + actW + gap, y, actW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.vehicle.action.throttle"), a0,
			Wui::Tr("panel.properties.vehicle.action.throttle", "Test Throttle"), theme))
		{
			comp.Enabled = 1; comp.ThrottleInput = 0.65f; comp.BrakeInput = 0.0f;
			if (changedFields)
			{
				changedFields->push_back("Enabled");
				changedFields->push_back("ThrottleInput");
				changedFields->push_back("BrakeInput");
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, a0, Wui::Tr("panel.properties.vehicle.action.throttle.tip",
			"Set ThrottleInput = 0.65 and release brake to test forward acceleration in Play mode."));

		if (Wui::Button(ctx, Wui::HashId("inspect.vehicle.action.neutral"), a1,
			Wui::Tr("panel.properties.vehicle.action.neutral", "Neutral / Stop"), theme))
		{
			comp.ThrottleInput = 0.0f; comp.SteerInput = 0.0f; comp.BrakeInput = 0.0f;
			if (changedFields)
			{
				changedFields->push_back("ThrottleInput");
				changedFields->push_back("SteerInput");
				changedFields->push_back("BrakeInput");
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, a1, Wui::Tr("panel.properties.vehicle.action.neutral.tip",
			"Zero ThrottleInput, SteerInput, and BrakeInput controls."));

		return cardH + gap * 3.0f;
	}

	static float DrawSkinnedMeshInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		SkinnedMeshRendererComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float btnH = theme.ControlHeight;
		const float cardH = 88.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		uint32_t jointCount = 0;
		uint32_t morphCount = 0;
		bool hasSkin8 = false;
		if (comp.Mesh.HasPath())
		{
			if (Ref<Mesh> mesh = Mesh::LoadWModel(comp.Mesh.Path))
			{
				morphCount = mesh->GetMorphTargetCount();
				hasSkin8 = mesh->HasSkin8();
				if (const Asset::WModelData* data = mesh->GetSkinSourceData(); data && !data->Skins.empty())
					jointCount = static_cast<uint32_t>(data->Skins[0].JointNodes.size());
			}
		}
		const std::string modeLabel = (comp.SkinningMode == 1)
			? Wui::Tr("panel.properties.skinned.mode_short.dqs", "DQS")
			: Wui::Tr("panel.properties.skinned.mode_short.lbs", "LBS");
		const std::string weightLabel = hasSkin8
			? Wui::Tr("panel.properties.skinned.weights.8", "8-Weight")
			: Wui::Tr("panel.properties.skinned.weights.4", "4-Weight");
		const std::string telemetry = Wui::TrFormat("panel.properties.skinned.telemetry",
			"Mode: {mode} | Bones: {bones}/256 | {weights} | Morphs: {morphs}",
			{
				{ "mode", modeLabel },
				{ "bones", std::to_string(jointCount) },
				{ "weights", weightLabel },
				{ "morphs", std::to_string(morphCount) }
			});

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Accent,
			Wui::Tr("panel.properties.skinned.badge", "GPU Skinned Mesh (256-Bone)"),
			Wui::Tr("panel.properties.skinned.badge.tip",
				"GPU SSBO skeletal skinning supporting up to 256 bones, 8 influences/vertex, MikkTSpace tangents, and LBS/DQS modes."),
			telemetry,
			Wui::Tr("panel.properties.skinned.telemetry.tip",
				"Current skinning algorithm, skeleton joint count, per-vertex influence count, and attached morph target count."),
			theme, innerX, innerW, y);

		const float btnW = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect b0 { innerX, y, btnW, btnH };
		const Wui::WuiRect b1 { innerX + btnW + gap, y, btnW, btnH };
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.skinned.mode.lbs"), b0,
			Wui::Tr("panel.properties.skinned.mode.lbs", "Linear (LBS)"), theme, true, comp.SkinningMode == 0,
			Wui::Tr("panel.properties.skinned.mode.lbs.tip",
				"Classic Linear Blend Skinning (fast matrix blend, supports non-uniform bone scaling). Default: LBS.")))
		{
			if (comp.SkinningMode != 0)
			{
				comp.SkinningMode = 0;
				if (changedFields) changedFields->push_back("SkinningMode");
				if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			}
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.skinned.mode.dqs"), b1,
			Wui::Tr("panel.properties.skinned.mode.dqs", "Dual Quat (DQS)"), theme, true, comp.SkinningMode == 1,
			Wui::Tr("panel.properties.skinned.mode.dqs.tip",
				"Dual Quaternion Skinning: preserves shoulder/wrist/elbow volume under extreme twisting with zero candy-wrapper collapse.")))
		{
			if (comp.SkinningMode != 1)
			{
				comp.SkinningMode = 1;
				if (changedFields) changedFields->push_back("SkinningMode");
				if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			}
		}

		(void)entity;
		return cardH + gap * 3.0f;
	}

	static float DrawMorphTargetInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		MorphTargetComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;

		Ref<Mesh> boundMesh;
		if (entity.IsValid())
		{
			if (entity.HasComponent<SkinnedMeshRendererComponent>())
			{
				const auto& smr = entity.GetComponent<SkinnedMeshRendererComponent>();
				if (smr.Mesh.HasPath()) boundMesh = Mesh::LoadWModel(smr.Mesh.Path);
			}
			else if (entity.HasComponent<MeshRendererComponent>())
			{
				const auto& mr = entity.GetComponent<MeshRendererComponent>();
				if (mr.Mesh.HasPath()) boundMesh = Mesh::LoadWModel(mr.Mesh.Path);
			}
		}
		const uint32_t modelTargets = boundMesh ? boundMesh->GetMorphTargetCount() : 0u;
		const uint32_t shownSlots = modelTargets > 0u ? std::min<uint32_t>(modelTargets, 8u) : 4u;
		const float cardH = 88.0f + static_cast<float>(shownSlots) * (rowH + gap);
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		char scaleBuf[32] = {};
		std::snprintf(scaleBuf, sizeof(scaleBuf), "%.2f", comp.GlobalWeightScale);
		const std::string telemetry = Wui::TrFormat("panel.properties.morph.telemetry",
			"Targets: {targets} | Active: {active} | Scale: {scale}x",
			{
				{ "targets", std::to_string(modelTargets) },
				{ "active", std::to_string(comp.ActiveChannelCount) },
				{ "scale", scaleBuf }
			});

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Accent,
			Wui::Tr("panel.properties.morph.badge", "Morph Targets / Blendshapes"),
			Wui::Tr("panel.properties.morph.badge.tip",
				"GPU vertex morph target controller (Morph -> Skin pipeline) for facial expressions, lip-sync, and corrective shapes."),
			telemetry,
			Wui::Tr("panel.properties.morph.telemetry.tip",
				"Number of morph targets in the bound .wmodel, active non-zero channels, and global weight multiplier."),
			theme, innerX, innerW, y);

		const float btnW = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect b0 { innerX, y, btnW, rowH };
		const Wui::WuiRect b1 { innerX + btnW + gap, y, btnW, rowH };
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.morph.action.zero"), b0,
			Wui::Tr("panel.properties.morph.zero", "Zero All"), theme, true, false,
			Wui::Tr("panel.properties.morph.zero.tip", "Reset all 8 morph target slot weights to 0.")))
		{
			comp.Weights0 = glm::vec4(0.0f);
			comp.Weights1 = glm::vec4(0.0f);
			if (changedFields) { changedFields->push_back("Weights0"); changedFields->push_back("Weights1"); }
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.morph.action.defaults"), b1,
			Wui::Tr("panel.properties.morph.defaults", "Load Defaults"), theme, boundMesh != nullptr, false,
			boundMesh ? Wui::Tr("panel.properties.morph.defaults.tip", "Populate slots from the bound .wmodel default morph weights.")
				: Wui::Tr("panel.properties.morph.defaults.disabled", "Attach a mesh asset with morph targets first.")))
		{
			comp.Weights0 = glm::vec4(0.0f);
			comp.Weights1 = glm::vec4(0.0f);
			const auto& defs = boundMesh->GetDefaultMorphWeights();
			for (uint32_t i = 0; i < 8u; ++i)
			{
				const uint8_t ti = comp.GetChannelTargetIndex(i);
				if (ti < defs.size()) comp.SetChannelWeight(i, defs[ti]);
			}
			if (changedFields) { changedFields->push_back("Weights0"); changedFields->push_back("Weights1"); }
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		y += rowH + gap;

		const float labelW = std::clamp(innerW * 0.38f, 64.0f, 116.0f);
		const float sliderW = std::max(60.0f, innerW - labelW - gap);
		for (uint32_t slot = 0; slot < shownSlots; ++slot)
		{
			const uint8_t tIdx = comp.GetChannelTargetIndex(slot);
			std::string slotLabel = Wui::TrFormat("panel.properties.morph.slot_label", "Slot {idx}", { { "idx", std::to_string(slot) } });
			if (boundMesh && tIdx < boundMesh->GetMorphTargetNames().size())
				slotLabel = boundMesh->GetMorphTargetNames()[tIdx];
			Wui::Label(ctx, { innerX, y + (rowH - theme.FontSizeSmall) * 0.5f },
				Wui::EllipsizeMiddleToWidth(ctx, slotLabel, labelW, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
			const Wui::WuiRect sRect { innerX + labelW + gap, y, sliderW, rowH };
			float wVal = comp.GetChannelWeight(slot);
			const std::string cid = "inspect.morph.slot." + std::to_string(slot);
			Wui::DragBarFloat(ctx, Wui::HashId(cid.c_str()), sRect, wVal, 0.0f, 1.0f, theme);
			Wui::Tooltip(ctx, sRect, Wui::Tr("panel.properties.morph.slot.tip", "Blend weight for this morph target channel [0..1] (default 0.0)."));
			if (std::fabs(wVal - comp.GetChannelWeight(slot)) > 1e-5f)
			{
				comp.SetChannelWeight(slot, wVal);
				if (changedFields) changedFields->push_back(slot < 4u ? "Weights0" : "Weights1");
				if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			}
			y += rowH + gap;
		}
		return cardH + gap * 3.0f;
	}

	static float DrawBoneSocketInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		BoneSocketAttachmentComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float cardH = 116.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const std::string sockName = comp.SocketOrBoneName.IsValid()
			? StringPool::Get().NameOf(comp.SocketOrBoneName)
			: Wui::Tr("panel.properties.socket.unset", "(unset)");
		const std::string statusStr = comp.AttachedValid
			? Wui::Tr("panel.properties.socket.status.locked", "Locked")
			: Wui::Tr("panel.properties.socket.status.unbound", "Unbound");
		char pctBuf[24] = {};
		std::snprintf(pctBuf, sizeof(pctBuf), "%.0f", static_cast<double>(comp.BlendWeight * 100.0f));
		const std::string telemetry = Wui::TrFormat("panel.properties.socket.telemetry",
			"Socket: {socket} | {status} | {weight}%",
			{ { "socket", sockName }, { "status", statusStr }, { "weight", pctBuf } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, comp.AttachedValid ? theme.Success : theme.Accent,
			Wui::Tr("panel.properties.socket.badge", "Bone / Socket Attachment"),
			Wui::Tr("panel.properties.socket.badge.tip",
				"Real-time skeletal bone/socket attachment for weapons, props, VFX, and cameras following animated and IK rigs."),
			telemetry,
			Wui::Tr("panel.properties.socket.telemetry.tip",
				"Bound socket/bone name, live resolution status, and attachment blend weight."),
			theme, innerX, innerW, y);

		const char* kQuickBones[4] = { "Hand.R", "Hand.L", "Head", "Spine2" };
		const float bw = std::max(32.0f, (innerW - gap * 3.0f) * 0.25f);
		for (int i = 0; i < 4; ++i)
		{
			const Wui::WuiRect bRect { innerX + (bw + gap) * static_cast<float>(i), y, bw, rowH };
			const std::string bid = std::string("inspect.socket.bone.") + kQuickBones[i];
			const bool activeBone = (sockName == kQuickBones[i]);
			if (Wui::ButtonEx(ctx, Wui::HashId(bid.c_str()), bRect, kQuickBones[i], theme, true, activeBone,
				Wui::TrFormat("panel.properties.socket.quick_bone.tip", "Bind attachment to skeleton bone '{bone}'.", { { "bone", kQuickBones[i] } })))
			{
				comp.SocketOrBoneName = StringPool::Get().InternName(kQuickBones[i]);
				comp.Enabled = 1;
				if (changedFields) { changedFields->push_back("SocketOrBoneName"); changedFields->push_back("Enabled"); }
				if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			}
		}
		y += rowH + gap;

		const float actW = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect a0 { innerX, y, actW, rowH };
		const Wui::WuiRect a1 { innerX + actW + gap, y, actW, rowH };
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.socket.action.zero"), a0,
			Wui::Tr("panel.properties.socket.zero", "Zero Offsets"), theme, true, false,
			Wui::Tr("panel.properties.socket.zero.tip", "Reset local position, rotation, and scale offsets to identity.")))
		{
			comp.LocalPositionOffset = glm::vec3(0.0f);
			comp.LocalRotationEulerDeg = glm::vec3(0.0f);
			comp.LocalScale = glm::vec3(1.0f);
			if (changedFields) { changedFields->push_back("LocalPositionOffset"); changedFields->push_back("LocalRotationEulerDeg"); changedFields->push_back("LocalScale"); }
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.socket.action.toggle"), a1,
			comp.Enabled ? Wui::Tr("panel.properties.socket.detach", "Detach") : Wui::Tr("panel.properties.socket.attach", "Attach"),
			theme, true, comp.Enabled != 0,
			Wui::Tr("panel.properties.socket.toggle.tip", "Toggle active bone socket tracking on or off.")))
		{
			comp.Enabled = comp.Enabled ? 0 : 1;
			if (changedFields) changedFields->push_back("Enabled");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}

		(void)entity;
		return cardH + gap * 3.0f;
	}

	static float DrawSpringBoneInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		SpringBoneComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float cardH = 88.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const std::string rootName = comp.RootBone.IsValid() ? StringPool::Get().NameOf(comp.RootBone) : Wui::Tr("panel.properties.common.auto", "(auto)");
		char spdBuf[32] = {};
		std::snprintf(spdBuf, sizeof(spdBuf), "%.2f", comp.LastTipSpeed);
		const std::string telemetry = Wui::TrFormat("panel.properties.springbone.telemetry",
			"Root: {root} | Bones: {bones} | Tip: {speed} m/s",
			{ { "root", rootName }, { "bones", std::to_string(comp.ActiveBoneCount) }, { "speed", spdBuf } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Accent,
			Wui::Tr("panel.properties.springbone.badge", "Spring Bone Secondary Physics"),
			Wui::Tr("panel.properties.springbone.badge.tip",
				"Verlet secondary dynamics chain for hair, capes, skirts, and accessories with gravity, wind coupling, and torso collision."),
			telemetry,
			Wui::Tr("panel.properties.springbone.telemetry.tip",
				"Root bone, active simulated bone count, and real-time tip velocity in m/s."),
			theme, innerX, innerW, y);

		const float bw = std::max(40.0f, (innerW - gap * 2.0f) / 3.0f);
		const Wui::WuiRect b0 { innerX, y, bw, rowH };
		const Wui::WuiRect b1 { innerX + bw + gap, y, bw, rowH };
		const Wui::WuiRect b2 { innerX + (bw + gap) * 2.0f, y, bw, rowH };
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.spring.preset.hair"), b0,
			Wui::Tr("panel.properties.springbone.preset.hair", "Hair"), theme, true, false,
			Wui::Tr("panel.properties.springbone.preset.hair.tip", "Preset: Hair / Ponytail (Stiffness 22, Damping 0.85, Wind 0.8, MaxAngle 45 deg).")))
		{
			comp.Stiffness = 22.0f; comp.Damping = 0.85f; comp.GravityScale = 1.0f; comp.WindInfluence = 0.8f; comp.MaxAngleDeg = 45.0f;
			if (changedFields) for (const char* f : { "Stiffness", "Damping", "GravityScale", "WindInfluence", "MaxAngleDeg" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.spring.preset.cape"), b1,
			Wui::Tr("panel.properties.springbone.preset.cape", "Cape"), theme, true, false,
			Wui::Tr("panel.properties.springbone.preset.cape.tip", "Preset: Cape / Cloth (Stiffness 8, Damping 0.75, Gravity 1.4, Wind 1.5, MaxAngle 75 deg).")))
		{
			comp.Stiffness = 8.0f; comp.Damping = 0.75f; comp.GravityScale = 1.4f; comp.WindInfluence = 1.5f; comp.MaxAngleDeg = 75.0f;
			if (changedFields) for (const char* f : { "Stiffness", "Damping", "GravityScale", "WindInfluence", "MaxAngleDeg" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.spring.preset.rigid"), b2,
			Wui::Tr("panel.properties.springbone.preset.rigid", "Stiff Gear"), theme, true, false,
			Wui::Tr("panel.properties.springbone.preset.rigid.tip", "Preset: Stiff Equipment / Pouch (Stiffness 65, Damping 0.92, Wind 0.15, MaxAngle 20 deg).")))
		{
			comp.Stiffness = 65.0f; comp.Damping = 0.92f; comp.GravityScale = 0.5f; comp.WindInfluence = 0.15f; comp.MaxAngleDeg = 20.0f;
			if (changedFields) for (const char* f : { "Stiffness", "Damping", "GravityScale", "WindInfluence", "MaxAngleDeg" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		(void)entity;
		return cardH + gap * 3.0f;
	}

	static float DrawAimIkInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		AimIkComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float cardH = 88.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const std::string boneName = comp.AimBone.IsValid() ? StringPool::Get().NameOf(comp.AimBone) : Wui::Tr("panel.properties.aimik.head_auto", "Head (auto)");
		char yawBuf[24] = {}, pitchBuf[24] = {};
		std::snprintf(yawBuf, sizeof(yawBuf), "%.0f", comp.MaxYawDeg);
		std::snprintf(pitchBuf, sizeof(pitchBuf), "%.0f", comp.MaxPitchDeg);
		const std::string telemetry = Wui::TrFormat("panel.properties.aimik.telemetry",
			"Bone: {bone} | Spine: {depth} | +/-{yaw} deg / +/-{pitch} deg",
			{ { "bone", boneName }, { "depth", std::to_string(comp.SpineChainLength) }, { "yaw", yawBuf }, { "pitch", pitchBuf } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Accent,
			Wui::Tr("panel.properties.aimik.badge", "Hierarchical Aim / Look-At IK"),
			Wui::Tr("panel.properties.aimik.badge.tip",
				"Distributes anatomical yaw/pitch tracking across Head, Neck, and Spine toward a world point or target entity."),
			telemetry,
			Wui::Tr("panel.properties.aimik.telemetry.tip",
				"Primary aim bone, distributed spine depth, and yaw/pitch anatomical limits."),
			theme, innerX, innerW, y);

		const float bw = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect b0 { innerX, y, bw, rowH };
		const Wui::WuiRect b1 { innerX + bw + gap, y, bw, rowH };
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.aimik.preset.head"), b0,
			Wui::Tr("panel.properties.aimik.preset.head", "Head Look-At"), theme, true, false,
			Wui::Tr("panel.properties.aimik.preset.head.tip", "Preset: Head Look-At (Bone Head, Spine Depth 3, Yaw +/-70 deg, Pitch +/-45 deg).")))
		{
			comp.AimBone = StringPool::Get().InternName("Head");
			comp.SpineChainLength = 3; comp.MaxYawDeg = 70.0f; comp.MaxPitchDeg = 45.0f; comp.Weight = 1.0f; comp.Enabled = 1;
			if (changedFields) for (const char* f : { "AimBone", "SpineChainLength", "MaxYawDeg", "MaxPitchDeg", "Weight", "Enabled" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.aimik.preset.weapon"), b1,
			Wui::Tr("panel.properties.aimik.preset.weapon", "Upper Body"), theme, true, false,
			Wui::Tr("panel.properties.aimik.preset.weapon.tip", "Preset: Upper Body Weapon Aim (Bone Spine2, Spine Depth 2, Yaw +/-55 deg, Pitch +/-35 deg).")))
		{
			comp.AimBone = StringPool::Get().InternName("Spine2");
			comp.SpineChainLength = 2; comp.MaxYawDeg = 55.0f; comp.MaxPitchDeg = 35.0f; comp.Weight = 1.0f; comp.Enabled = 1;
			if (changedFields) for (const char* f : { "AimBone", "SpineChainLength", "MaxYawDeg", "MaxPitchDeg", "Weight", "Enabled" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		(void)entity;
		return cardH + gap * 3.0f;
	}

	static float DrawAnimGraphInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		AnimGraphComponent& comp,
		std::vector<std::string>* changedFields)
	{
		(void)changedFields;
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float cardH = 116.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		AnimGraphRuntimeInfo rtInfo;
		const bool hasRt = entity.IsValid() && AnimGraphSystem::GetRuntimeInfo(static_cast<entt::entity>(entity), rtInfo);
		const bool montagePlaying = entity.IsValid() && AnimGraphSystem::IsMontagePlaying(static_cast<entt::entity>(entity));
		char spdBuf[24] = {};
		std::snprintf(spdBuf, sizeof(spdBuf), "%.2f", comp.PlaybackSpeed);
		const std::string stateStr = (hasRt && !rtInfo.CurrentState.empty())
			? rtInfo.CurrentState : Wui::Tr("panel.properties.animgraph.state_idle", "(idle)");
		const std::string montStr = montagePlaying
			? Wui::Tr("panel.properties.animgraph.montage_active", "Active")
			: Wui::Tr("panel.properties.animgraph.montage_off", "Off");
		const std::string telemetry = Wui::TrFormat("panel.properties.animgraph.telemetry",
			"State: {state} | Montage: {montage} | {speed}x",
			{ { "state", stateStr }, { "montage", montStr }, { "speed", spdBuf } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, montagePlaying ? theme.Success : theme.Accent,
			Wui::Tr("panel.properties.animgraph.badge", "Animation State Machine"),
			Wui::Tr("panel.properties.animgraph.badge.tip",
				"Drives skeletal state machine, BlendSpaces, additive layers, SyncGroups, quintic PoseInertializer, and one-shot Montages."),
			telemetry,
			Wui::Tr("panel.properties.animgraph.telemetry.tip", "Live active state, montage overlay state, and playback speed."),
			theme, innerX, innerW, y);

		const std::string agPath = comp.AnimGraphAsset.HasPath()
			? StringPool::Get().PathOf(comp.AnimGraphAsset.Path) : "";
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.animgraph.open"), { innerX, y, innerW, rowH },
			Wui::Tr("panel.properties.animgraph.open_editor", "Open Animation Graph Editor"), theme, true, true,
			Wui::Tr("panel.properties.animgraph.open_editor.tip",
				"Open the Animation Graph Editor to author states, SyncGroups, Additive layers, Inertialization, and Montages.")))
		{
			host.OpenAnimGraph(agPath);
		}
		y += rowH + gap;

		const float bw = std::max(48.0f, (innerW - gap) * 0.5f);
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.animgraph.montage.play"), { innerX, y, bw, rowH },
			Wui::Tr("panel.properties.animgraph.montage_play", "Test Montage"), theme, true, false,
			Wui::Tr("panel.properties.animgraph.montage_play.tip",
				"Trigger a one-shot additive Aim Montage preview (BlendIn 0.12s -> Hold -> BlendOut 0.18s) on this entity.")))
		{
			if (entity.IsValid() && entity.GetScene())
			{
				AnimMontageRequest req;
				req.ClipName = "engine/animation/mannequin_aim.wclip";
				req.BlendIn = 0.12f;
				req.BlendOut = 0.18f;
				req.Weight = 1.0f;
				req.IsAdditive = true;
				if (AnimGraphSystem::PlayMontage(*entity.GetScene(), static_cast<entt::entity>(entity), req))
					host.Notify(Wui::TrFormat("panel.properties.animgraph.montage_started", "Playing test montage: {clip}", { { "clip", req.ClipName } }));
			}
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.animgraph.montage.stop"), { innerX + bw + gap, y, bw, rowH },
			Wui::Tr("panel.properties.animgraph.montage_stop", "Stop Montage"), theme, montagePlaying, false,
			montagePlaying ? Wui::Tr("panel.properties.animgraph.montage_stop.tip", "Fade out the active AnimMontage over 0.15 s.")
				: Wui::Tr("panel.properties.animgraph.montage_stop.disabled", "No montage is currently playing on this entity.")))
		{
			if (entity.IsValid() && entity.GetScene())
				AnimGraphSystem::StopMontage(*entity.GetScene(), static_cast<entt::entity>(entity), 0.15f);
		}
		return cardH + gap * 3.0f;
	}

	static float DrawFabrikIkInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		FabrikIkComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float cardH = 88.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const std::string rootName = comp.RootBone.IsValid() ? StringPool::Get().NameOf(comp.RootBone) : Wui::Tr("panel.properties.common.auto", "(auto)");
		const std::string tipName = comp.TipBone.IsValid() ? StringPool::Get().NameOf(comp.TipBone) : std::string("Hand.R");
		char errBuf[24] = {};
		std::snprintf(errBuf, sizeof(errBuf), "%.3f", comp.LastErrorDist);
		const std::string stateStr = comp.ReachedTarget
			? Wui::Tr("panel.properties.fabrik.state.reached", "Reached")
			: Wui::Tr("panel.properties.fabrik.state.stretching", "Stretching");
		const std::string telemetry = Wui::TrFormat("panel.properties.fabrik.telemetry",
			"{root} -> {tip} ({count}) | Err: {err}m | {state}",
			{
				{ "root", rootName },
				{ "tip", tipName },
				{ "count", std::to_string(comp.ActiveChainBones) },
				{ "err", errBuf },
				{ "state", stateStr }
			});

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, comp.ReachedTarget ? theme.Success : theme.Accent,
			Wui::Tr("panel.properties.fabrik.badge", "FABRIK Multi-Bone IK"),
			Wui::Tr("panel.properties.fabrik.badge.tip",
				"Forward And Backward Reaching Inverse Kinematics preserving exact bone segment lengths across arbitrary skeletal chains."),
			telemetry,
			Wui::Tr("panel.properties.fabrik.telemetry.tip",
				"Resolved bone chain, bone count, post-solve end-effector error in meters, and convergence state."),
			theme, innerX, innerW, y);

		glm::vec3 basePos(0.0f);
		if (entity.IsValid() && entity.HasComponent<TransformComponent>())
			basePos = entity.GetComponent<TransformComponent>().Location;

		const float bw = std::max(40.0f, (innerW - gap * 2.0f) / 3.0f);
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.fabrik.preset.rarm"), { innerX, y, bw, rowH },
			Wui::Tr("panel.properties.fabrik.preset.rarm", "Right Arm"), theme, true, false,
			Wui::Tr("panel.properties.fabrik.preset.rarm.tip", "Configure right arm chain (UpperArm.R -> Hand.R) with an in-reach forward target.")))
		{
			comp.RootBone = StringPool::Get().InternName("UpperArm.R");
			comp.TipBone = StringPool::Get().InternName("Hand.R");
			comp.TargetWorldPos = basePos + glm::vec3(-0.22f, 1.42f, 0.35f);
			comp.Weight = 1.0f; comp.Enabled = 1;
			if (changedFields) for (const char* f : { "RootBone", "TipBone", "TargetWorldPos", "Weight", "Enabled" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.fabrik.preset.larm"), { innerX + bw + gap, y, bw, rowH },
			Wui::Tr("panel.properties.fabrik.preset.larm", "Left Arm"), theme, true, false,
			Wui::Tr("panel.properties.fabrik.preset.larm.tip", "Configure left arm chain (UpperArm.L -> Hand.L) with an in-reach forward target.")))
		{
			comp.RootBone = StringPool::Get().InternName("UpperArm.L");
			comp.TipBone = StringPool::Get().InternName("Hand.L");
			comp.TargetWorldPos = basePos + glm::vec3(0.22f, 1.42f, 0.35f);
			comp.Weight = 1.0f; comp.Enabled = 1;
			if (changedFields) for (const char* f : { "RootBone", "TipBone", "TargetWorldPos", "Weight", "Enabled" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.fabrik.preset.spine"), { innerX + (bw + gap) * 2.0f, y, bw, rowH },
			Wui::Tr("panel.properties.fabrik.preset.spine", "Spine+Head"), theme, true, false,
			Wui::Tr("panel.properties.fabrik.preset.spine.tip", "Configure multi-bone spine reach chain (Spine -> Head).")))
		{
			comp.RootBone = StringPool::Get().InternName("Spine");
			comp.TipBone = StringPool::Get().InternName("Head");
			comp.TargetWorldPos = basePos + glm::vec3(0.15f, 1.68f, 0.25f);
			comp.Weight = 1.0f; comp.Enabled = 1;
			if (changedFields) for (const char* f : { "RootBone", "TipBone", "TargetWorldPos", "Weight", "Enabled" }) changedFields->push_back(f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		return cardH + gap * 3.0f;
	}

	static float DrawMotionMatchingInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		MotionMatchingComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float cardH = 116.0f + rowH + gap;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const std::string activeClip = entity.IsValid() ? MotionMatchingSystem::GetActiveClipName(static_cast<entt::entity>(entity)) : "";
		const std::string clipDisp = activeClip.empty()
			? (comp.DatabaseLoaded ? Wui::Tr("panel.properties.mm.state.searching", "searching") : Wui::Tr("panel.properties.mm.state.unloaded", "unloaded"))
			: activeClip;
		char timeBuf[24] = {}, costBuf[24] = {};
		std::snprintf(timeBuf, sizeof(timeBuf), "%.2f", comp.CurrentClipTime);
		std::snprintf(costBuf, sizeof(costBuf), "%.2f", comp.LastMatchCost);
		const std::string telemetry = Wui::TrFormat("panel.properties.mm.telemetry",
			"Poses: {poses} | {clip} @ {time}s | Cost: {cost}",
			{ { "poses", std::to_string(comp.TotalPoseCount) }, { "clip", clipDisp }, { "time", timeBuf }, { "cost", costBuf } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, comp.DatabaseLoaded ? theme.Success : theme.Accent,
			Wui::Tr("panel.properties.mm.badge", "Motion Matching (.wmm)"),
			Wui::Tr("panel.properties.mm.badge.tip",
				"27-dim Z-score feature search matching future trajectory and foot kinematics with quintic PoseInertializer transitions."),
			telemetry,
			Wui::Tr("panel.properties.mm.telemetry.tip",
				"Indexed pose count, currently matched animation clip, playback timestamp, and Z-score matching cost."),
			theme, innerX, innerW, y);

		const float vw = std::max(32.0f, (innerW - gap * 3.0f) * 0.25f);
		struct VelPreset { const char* Id; std::string Label; std::string Tooltip; glm::vec3 Vel; };
		const VelPreset presets[4] = {
			{ "inspect.mm.vel.idle",   Wui::Tr("panel.properties.mm.vel.idle", "Idle"),     Wui::Tr("panel.properties.mm.vel.idle.tip",   "Set DesiredVelocity to (0, 0, 0) m/s to test idle matching."),     { 0.0f, 0.0f, 0.0f } },
			{ "inspect.mm.vel.walk",   Wui::Tr("panel.properties.mm.vel.walk", "Walk"),     Wui::Tr("panel.properties.mm.vel.walk.tip",   "Set DesiredVelocity to (0, 0, 1.6) m/s to test walk matching."),   { 0.0f, 0.0f, 1.6f } },
			{ "inspect.mm.vel.run",    Wui::Tr("panel.properties.mm.vel.run", "Run"),       Wui::Tr("panel.properties.mm.vel.run.tip",    "Set DesiredVelocity to (0, 0, 4.5) m/s to test run matching."),    { 0.0f, 0.0f, 4.5f } },
			{ "inspect.mm.vel.strafe", Wui::Tr("panel.properties.mm.vel.strafe", "Strafe"), Wui::Tr("panel.properties.mm.vel.strafe.tip", "Set DesiredVelocity to (1.6, 0, 0) m/s to test strafe matching."), { 1.6f, 0.0f, 0.0f } },
		};
		for (int i = 0; i < 4; ++i)
		{
			const Wui::WuiRect br { innerX + (vw + gap) * static_cast<float>(i), y, vw, rowH };
			const bool isActiveVel = glm::length(comp.DesiredVelocity - presets[i].Vel) < 0.15f;
			if (Wui::ButtonEx(ctx, Wui::HashId(presets[i].Id), br,
				presets[i].Label, theme, true, isActiveVel, presets[i].Tooltip))
			{
				comp.DesiredVelocity = presets[i].Vel;
				comp.Enabled = 1;
				if (changedFields) { changedFields->push_back("DesiredVelocity"); changedFields->push_back("Enabled"); }
				if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			}
		}
		y += rowH + gap;

		const float aw = std::max(48.0f, (innerW - gap) * 0.5f);
		const std::string dbPath = comp.DatabaseAsset.HasPath() ? StringPool::Get().PathOf(comp.DatabaseAsset.Path) : "";
		const bool writable = !host.IsReadOnlyMode() && !dbPath.empty() && dbPath.rfind("engine/", 0) != 0;
		struct ClipDraft
		{
			Wui::WuiContext::EditBinding Binding {};
			std::string Database, Clip;
		};
		auto& draft = ctx.Persist<ClipDraft>(Wui::HashId("inspect.mm.clip.draft"), {});
		if (draft.Binding != ctx.CurrentEditBinding() || draft.Database != dbPath)
			draft = { ctx.CurrentEditBinding(), dbPath, {} };
		Editor::AssetFieldOptions options;
		options.Extensions = ".wclip";
		options.Owner = "inspect.mm.clip/" + dbPath;
		options.Enabled = writable;
		options.EmptyLabel = Wui::Tr("panel.properties.mm.clip.choose", "Choose a clip");
		options.Tooltip = writable
			? Wui::Tr("panel.properties.mm.add_clip.tip", "Append a .wclip asset into the bound .wmm database file and rebuild feature index.")
			: Wui::Tr("panel.properties.mm.clip.readonly", "Bind an editable project motion database first.");
		Editor::AssetReferenceField(ctx, Wui::HashId("inspect.mm.clip"), { innerX, y, innerW, rowH },
			Wui::Tr("panel.properties.mm.picker_title", "Add Animation Clip to Motion Matching DB"), draft.Clip, options, host);
		y += rowH + gap;
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.mm.add_clip"), { innerX, y, aw, rowH },
			Wui::Tr("panel.properties.mm.append", "Add clip"), theme, writable && !draft.Clip.empty(), false, options.Tooltip))
		{
			MotionMatchingAssetData data;
			Asset::WAnimationClipData clip;
			std::string err;
			if (!MotionMatchingIO::ReadFile(dbPath, data, &err) || !Asset::WAnimationClipIO::ReadFile(draft.Clip, clip, &err))
				host.Notify(err);
			else if (std::find(data.ClipPaths.begin(), data.ClipPaths.end(), draft.Clip) != data.ClipPaths.end())
				host.Notify(Wui::Tr("panel.properties.mm.clip.duplicate", "This clip is already in the database."));
			else
			{
				data.ClipPaths.push_back(draft.Clip);
				if (MotionMatchingIO::WriteFile(dbPath, data, &err))
				{
					MotionMatchingSystem::ClearCache();
					host.Notify(Wui::TrFormat("panel.properties.mm.notify.added_clip", "Added clip and rebuilt Motion Matching DB: {path}", { { "path", draft.Clip } }));
					draft.Clip.clear();
				}
				else host.Notify(err);
			}
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.mm.rebuild"), { innerX + aw + gap, y, aw, rowH },
			Wui::Tr("panel.properties.mm.rebuild", "Rebuild DB"), theme, true, false,
			Wui::Tr("panel.properties.mm.rebuild.tip", "Reload .wmm and .wclip assets from disk and recompute 27-dim Z-score feature tables.")))
		{
			MotionMatchingSystem::ClearCache();
			host.Notify(Wui::Tr("panel.properties.mm.notify.rebuilt", "Motion Matching feature database cache rebuilt."));
		}

		return cardH + gap * 3.0f;
	}

	static float DrawSequencerInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		SequencerComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const float cardH = 152.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		char curBuf[24] = {}, durBuf[24] = {};
		std::snprintf(curBuf, sizeof(curBuf), "%.2f", comp.CurrentTime);
		std::snprintf(durBuf, sizeof(durBuf), "%.2f", comp.Duration);
		const bool controlledByPanel = SequencerSystem::IsEditorControlActive(entity.GetScene());
		const std::string stateStr = controlledByPanel
			? Wui::Tr("panel.properties.sequencer.state.panel_controlled", "Paused (Sequencer Active)")
			: (comp.Playing
				? Wui::Tr("panel.properties.sequencer.state.playing", "Playing")
				: (comp.Loaded ? Wui::Tr("panel.properties.sequencer.state.ready", "Ready") : Wui::Tr("panel.properties.sequencer.state.unloaded", "Unloaded")));
		const std::string telemetry = Wui::TrFormat("panel.properties.sequencer.telemetry",
			"{cur}s / {dur}s | Tracks: {tracks} | {state}",
			{ { "cur", curBuf }, { "dur", durBuf }, { "tracks", std::to_string(comp.ActiveTrackCount) }, { "state", stateStr } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, controlledByPanel ? theme.Warning : (comp.Playing ? theme.Success : theme.Accent),
			Wui::Tr("panel.properties.sequencer.badge", "Cinematic Sequencer (.wseq)"),
			Wui::Tr("panel.properties.sequencer.badge.tip",
				"Non-linear cinematic timeline driving transforms, skeletal clips, morph targets, camera FOV, lights, and events."),
			telemetry,
			Wui::Tr("panel.properties.sequencer.telemetry.tip",
				"Live sequence playhead, total duration, active track count, and playback state."),
			theme, innerX, innerW, y);

		const std::string seqPath = comp.SequenceAsset.HasPath()
			? StringPool::Get().PathOf(comp.SequenceAsset.Path) : "";
		const bool canKeyPose = !seqPath.empty() && entity.IsValid() && entity.HasComponent<TransformComponent>();

		const std::string fullEditLbl = Wui::Tr("panel.properties.sequencer.open_editor", "Open Sequencer");
		const std::string shortEditLbl = Wui::Tr("panel.properties.sequencer.open_editor_short", "Sequencer");
		const std::string fullKeyLbl = Wui::Tr("panel.properties.sequencer.key_pose", "+ Key Pose");
		const std::string shortKeyLbl = Wui::Tr("panel.properties.sequencer.key_pose_short", "+ Key");
		const float needFullEditW = ctx.MeasureTextWidth(fullEditLbl, 15.0f) + 16.0f;
		const float needFullKeyW = ctx.MeasureTextWidth(fullKeyLbl, 15.0f) + 16.0f;
		const bool useFullRow1 = (needFullEditW + gap + needFullKeyW) <= innerW;
		const std::string rawEditLbl = useFullRow1 ? fullEditLbl : shortEditLbl;
		const std::string rawKeyLbl = useFullRow1 ? fullKeyLbl : shortKeyLbl;
		const float desiredKeyW = ctx.MeasureTextWidth(rawKeyLbl, 15.0f) + 16.0f;
		const float keyBtnW = std::clamp(desiredKeyW, 48.0f, std::max(48.0f, innerW * 0.46f));
		const float editBtnW = std::max(56.0f, innerW - keyBtnW - gap);
		const std::string shownEditLbl = Wui::EllipsizeMiddleToWidth(ctx, rawEditLbl, std::max(20.0f, editBtnW - 16.0f), 15.0f);
		const std::string shownKeyLbl = Wui::EllipsizeMiddleToWidth(ctx, rawKeyLbl, std::max(20.0f, keyBtnW - 16.0f), 15.0f);

		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.seq.openeditor"), { innerX, y, editBtnW, rowH },
			shownEditLbl, theme, true, true,
			Wui::Tr("panel.properties.sequencer.open_editor.tip",
				"Open the Sequencer timeline editor to edit tracks, keyframes, clips, cameras, lights, and events.")))
		{
			host.OpenSequencer(seqPath);
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.seq.keypose"), { innerX + editBtnW + gap, y, keyBtnW, rowH },
			shownKeyLbl, theme, canKeyPose, false,
			canKeyPose ? Wui::Tr("panel.properties.sequencer.key_pose.tip",
				"Record this entity's current Transform as a new keyframe at CurrentTime and save the .wseq file.")
				: Wui::Tr("panel.properties.sequencer.key_pose.disabled", "Assign a .wseq SequenceAsset first to record keyframes.")))
		{
			if (auto* seq = host.GetSequencerPanel())
			{
				if (seq->HasLoadedSequence() && (seqPath.empty() || seq->GetLoadedPath() == seqPath))
				{
					seq->RecordTransformKeyForEntity(entity, &host);
					const auto& seqData = seq->GetSequence();
					comp.ActiveTrackCount = seqData.TotalTrackCount();
					comp.Duration = seqData.Duration;
					const std::string entName = entity.HasComponent<TagComponent>()
						? StringPool::Get().NameOf(entity.GetComponent<TagComponent>().Tag) : "Entity";
					host.Notify(Wui::TrFormat("panel.properties.sequencer.notify.key_recorded", "Keyframe recorded to sequence: {entity}", { { "entity", entName } }));
					return cardH + gap * 3.0f;
				}
			}

			std::filesystem::path phys(seqPath);
			if (!phys.is_absolute() && !Paths::AssetRoot().empty())
				phys = Paths::AssetRoot() / phys;

			SequenceAssetData seqData;
			std::string err;
			if (SequenceIO::ReadFile(phys.string(), seqData, &err))
			{
				const auto& tc = entity.GetComponent<TransformComponent>();
				const std::string entName = entity.HasComponent<TagComponent>()
					? StringPool::Get().NameOf(entity.GetComponent<TagComponent>().Tag) : "Entity";

				bool found = false;
				for (auto& tr : seqData.TransformTracks)
				{
					if (tr.TargetEntityName == entName)
					{
						tr.Keys.push_back({ comp.CurrentTime, tc.Location,
							glm::degrees(glm::eulerAngles(tc.Rotation)), tc.Scale });
						std::sort(tr.Keys.begin(), tr.Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
						found = true;
						break;
					}
				}
				if (!found)
				{
					SeqTransformTrack tr;
					tr.TargetEntityName = entName;
					tr.Keys.push_back({ comp.CurrentTime, tc.Location,
						glm::degrees(glm::eulerAngles(tc.Rotation)), tc.Scale });
					seqData.TransformTracks.push_back(std::move(tr));
				}
				SequenceIO::WriteFile(phys.string(), seqData);
				comp.ActiveTrackCount = seqData.TotalTrackCount();
				comp.Duration = seqData.Duration;
				host.Notify(Wui::TrFormat("panel.properties.sequencer.notify.key_recorded", "Keyframe recorded to sequence: {entity}", { { "entity", entName } }));
			}
		}
		y += rowH + gap;

		const float bw = std::max(40.0f, (innerW - gap * 2.0f) / 3.0f);
		const float cellTextBudget = std::max(18.0f, bw - 16.0f);
		const std::string fullTakePlayLabel = Wui::Tr("panel.properties.sequencer.take_play", "Play Comp");
		const std::string shortTakePlayLabel = Wui::Tr("panel.properties.sequencer.take_play_short", "Play");
		const std::string playLabel = controlledByPanel
			? ((ctx.MeasureTextWidth(fullTakePlayLabel, 15.0f) <= cellTextBudget) ? fullTakePlayLabel : shortTakePlayLabel)
			: (comp.Playing ? Wui::Tr("panel.properties.sequencer.pause", "Pause") : Wui::Tr("panel.properties.sequencer.play", "Play"));
		const std::string stopLabel = Wui::Tr("panel.properties.sequencer.stop", "Stop");
		const std::string fullLoopLabel = comp.Loop
			? Wui::Tr("panel.properties.sequencer.loop_on", "Loop: On")
			: Wui::Tr("panel.properties.sequencer.loop_off", "Loop: Off");
		const std::string loopLabel = (ctx.MeasureTextWidth(fullLoopLabel, 15.0f) <= cellTextBudget)
			? fullLoopLabel
			: Wui::Tr("panel.properties.sequencer.loop_short", "Loop");
		const std::string playTip = controlledByPanel
			? Wui::Tr("panel.properties.sequencer.take_play.tip", "Release Sequencer panel takeover and play this component in the scene.")
			: Wui::Tr("panel.properties.sequencer.play.tip", "Toggle live sequence playback on this entity.");
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.seq.play"), { innerX, y, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, playLabel, cellTextBudget, 15.0f),
			theme, true, !controlledByPanel && comp.Playing != 0, playTip))
		{
			if (controlledByPanel)
			{
				if (auto* seq = host.GetSequencerPanel())
					seq->SetEditorControlYielded(true);
				SequencerSystem::SetEditorControlScene(entity.GetScene(), false);
				comp.Playing = 1;
			}
			else
			{
				comp.Playing = comp.Playing ? 0 : 1;
			}
			if (changedFields) changedFields->push_back("Playing");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.seq.stop"), { innerX + bw + gap, y, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, stopLabel, cellTextBudget, 15.0f), theme, true, false,
			Wui::Tr("panel.properties.sequencer.stop.tip", "Stop playback and rewind CurrentTime to 0.00 s.")))
		{
			comp.Playing = 0; comp.CurrentTime = 0.0f;
			if (changedFields) { changedFields->push_back("Playing"); changedFields->push_back("CurrentTime"); }
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.seq.loop"), { innerX + (bw + gap) * 2.0f, y, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, loopLabel, cellTextBudget, 15.0f),
			theme, true, comp.Loop != 0,
			Wui::Tr("panel.properties.sequencer.loop.tip", "Toggle looping when playback reaches sequence Duration.")))
		{
			comp.Loop = comp.Loop ? 0 : 1;
			if (changedFields) changedFields->push_back("Loop");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		y += rowH + gap;

		const float maxT = std::max(comp.Duration, 0.1f);
		float scrubT = comp.CurrentTime;
		const Wui::WuiRect scrubRect { innerX, y, innerW, rowH };
		Wui::DragBarFloat(ctx, Wui::HashId("inspect.seq.scrub"), scrubRect, scrubT, 0.0f, maxT, theme);
		Wui::Tooltip(ctx, scrubRect, Wui::Tr("panel.properties.sequencer.scrub.tip", "Scrub sequence playhead timestamp in seconds."));
		if (std::fabs(scrubT - comp.CurrentTime) > 1e-4f)
		{
			if (controlledByPanel)
			{
				if (auto* seq = host.GetSequencerPanel())
					seq->SetEditorControlYielded(true);
				SequencerSystem::SetEditorControlScene(entity.GetScene(), false);
			}
			comp.CurrentTime = scrubT;
			if (changedFields) changedFields->push_back("CurrentTime");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		return cardH + gap * 3.0f;
	}

	namespace
	{
		void DrawInspectorToggleRow(
			PanelHost& host,
			Wui::WuiContext& ctx,
			const Wui::WuiRect& rowRect,
			const Wui::WuiRect& visibleRect,
			const char* idPrefix,
			const char* fieldName,
			const std::string& label,
			const std::string& tooltip,
			uint8_t& fieldValue,
			bool writable,
			std::vector<std::string>* changedFields,
			bool markSceneDirty = true)
		{
			const Wui::WuiTheme& theme = host.Theme();
			const bool checked = (fieldValue != 0);
			const std::string rowIdStr = std::string(idPrefix) + ".row." + fieldName;
			const std::string ctrlIdStr = std::string(idPrefix) + "." + fieldName;
			const Wui::WuiId rowNodeId = Wui::HashId(rowIdStr.c_str());
			const Wui::WuiId ctrlId = Wui::HashId(ctrlIdStr.c_str());

			Wui::PropertyRowDesc desc;
			desc.Label = label;
			desc.Tooltip = tooltip;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(rowRect);
			desc.A11yLabel = label;
			if (!writable)
			{
				const std::string readText = checked
					? Wui::Tr("panel.properties.common.on", "On")
					: Wui::Tr("panel.properties.common.off", "Off");
				desc.A11yKind = "text";
				desc.A11yValue = readText;
				desc.A11yEnabled = false;
				desc.InlineValue = true;
				desc.InlineValueText = readText;
				Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);
				return;
			}
			desc.A11yKind = "label";
			desc.A11yEnabled = false;
			const Wui::PropertyRowResult rowRes = Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);
			bool val = checked;
			Wui::Checkbox(ctx, ctrlId, rowRes.FieldRect, "", val, theme);
			Wui::Tooltip(ctx, rowRes.FieldRect, tooltip);
			const bool reachable = rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f >= visibleRect.X
				&& rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f <= visibleRect.X + visibleRect.W
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f >= visibleRect.Y
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f <= visibleRect.Y + visibleRect.H;
			RegisterNode(ctrlId, "checkbox", rowRes.FieldRect, label, val ? "true" : "false", reachable, tooltip);
			if (val != checked)
			{
				fieldValue = val ? 1 : 0;
				if (changedFields) changedFields->push_back(fieldName);
				if (markSceneDirty) host.MarkDocumentDirty();
			}
		}

		bool DrawInspectorFloatRow(
			PanelHost& host,
			Wui::WuiContext& ctx,
			const Wui::WuiRect& rowRect,
			const Wui::WuiRect& visibleRect,
			const char* idPrefix,
			const char* fieldName,
			const std::string& label,
			const std::string& tooltip,
			float& fieldValue,
			float minVal,
			float maxVal,
			const char* unit,
			int decimals,
			bool writable,
			std::vector<std::string>* changedFields)
		{
			const Wui::WuiTheme& theme = host.Theme();
			const std::string rowIdStr = std::string(idPrefix) + ".row." + fieldName;
			const std::string ctrlIdStr = std::string(idPrefix) + "." + fieldName;
			const Wui::WuiId rowNodeId = Wui::HashId(rowIdStr.c_str());
			const Wui::WuiId ctrlId = Wui::HashId(ctrlIdStr.c_str());
			const std::string unitStr = unit ? std::string(unit) : std::string();
			const std::string formatted = FormatFloatText(fieldValue, decimals)
				+ (unitStr.empty() ? std::string() : (" " + unitStr));

			Wui::PropertyRowDesc desc;
			desc.Label = label;
			desc.Tooltip = tooltip;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(rowRect);
			desc.A11yLabel = label;
			if (!writable)
			{
				desc.A11yKind = "text";
				desc.A11yValue = formatted;
				desc.A11yEnabled = false;
				desc.InlineValue = true;
				desc.InlineValueText = formatted;
				Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);
				return false;
			}
			desc.A11yKind = "label";
			desc.A11yEnabled = false;
			const Wui::PropertyRowResult rowRes = Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);
			float val = std::clamp(fieldValue, minVal, maxVal);
			const float before = fieldValue;
			Wui::WuiNumberStyle style;
			style.Unit = unit ? unit : "";
			style.Decimals = decimals;
			style.ValueWidth = 68.0f;
			Wui::DragBarFloat(ctx, ctrlId, rowRes.FieldRect, val, minVal, maxVal, theme, style);
			val = std::clamp(val, minVal, maxVal);
			Wui::Tooltip(ctx, rowRes.FieldRect, tooltip);
			const bool reachable = rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f >= visibleRect.X
				&& rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f <= visibleRect.X + visibleRect.W
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f >= visibleRect.Y
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f <= visibleRect.Y + visibleRect.H;
			const std::string displayVal = FormatFloatText(val, decimals)
				+ (unitStr.empty() ? std::string() : (" " + unitStr));
			RegisterNode(ctrlId, "slider", rowRes.FieldRect, label, displayVal, reachable, tooltip);
			if (std::fabs(val - before) > 1e-6f)
			{
				fieldValue = val;
				if (changedFields) changedFields->push_back(fieldName);
				host.MarkDocumentDirty();
				return true;
			}
			return false;
		}

		template<typename IntT>
		void DrawInspectorIntRow(
			PanelHost& host,
			Wui::WuiContext& ctx,
			const Wui::WuiRect& rowRect,
			const Wui::WuiRect& visibleRect,
			const char* idPrefix,
			const char* fieldName,
			const std::string& label,
			const std::string& tooltip,
			IntT& fieldValue,
			int64_t minVal,
			int64_t maxVal,
			bool writable,
			std::vector<std::string>* changedFields,
			bool markSceneDirty = true)
		{
			const Wui::WuiTheme& theme = host.Theme();
			const std::string rowIdStr = std::string(idPrefix) + ".row." + fieldName;
			const std::string ctrlIdStr = std::string(idPrefix) + "." + fieldName;
			const Wui::WuiId rowNodeId = Wui::HashId(rowIdStr.c_str());
			const Wui::WuiId ctrlId = Wui::HashId(ctrlIdStr.c_str());
			int64_t raw = static_cast<int64_t>(fieldValue);

			Wui::PropertyRowDesc desc;
			desc.Label = label;
			desc.Tooltip = tooltip;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(rowRect);
			desc.A11yLabel = label;
			if (!writable)
			{
				const std::string strVal = std::to_string(raw);
				desc.A11yKind = "text";
				desc.A11yValue = strVal;
				desc.A11yEnabled = false;
				desc.InlineValue = true;
				desc.InlineValueText = strVal;
				Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);
				return;
			}
			desc.A11yKind = "label";
			desc.A11yEnabled = false;
			const Wui::PropertyRowResult rowRes = Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);
			const int64_t before = raw;
			Wui::DragInt(ctx, ctrlId, rowRes.FieldRect, raw, minVal, maxVal, theme);
			raw = std::clamp(raw, minVal, maxVal);
			Wui::Tooltip(ctx, rowRes.FieldRect, tooltip);
			const bool reachable = rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f >= visibleRect.X
				&& rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f <= visibleRect.X + visibleRect.W
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f >= visibleRect.Y
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f <= visibleRect.Y + visibleRect.H;
			RegisterNode(ctrlId, "drag-int", rowRes.FieldRect, label, std::to_string(raw), reachable, tooltip);
			if (raw != before)
			{
				fieldValue = static_cast<IntT>(raw);
				if (changedFields) changedFields->push_back(fieldName);
				if (markSceneDirty) host.MarkDocumentDirty();
			}
		}

		void DrawInspectorNameRow(
			PanelHost& host,
			Wui::WuiContext& ctx,
			const Wui::WuiRect& rowRect,
			const Wui::WuiRect& visibleRect,
			const char* idPrefix,
			const char* fieldName,
			const std::string& label,
			const std::string& tooltip,
			NameId& fieldValue,
			bool writable,
			std::vector<std::string>* changedFields)
		{
			const Wui::WuiTheme& theme = host.Theme();
			const std::string rowIdStr = std::string(idPrefix) + ".row." + fieldName;
			const std::string ctrlIdStr = std::string(idPrefix) + "." + fieldName;
			const Wui::WuiId rowNodeId = Wui::HashId(rowIdStr.c_str());
			const Wui::WuiId ctrlId = Wui::HashId(ctrlIdStr.c_str());
			const std::string current = fieldValue.IsValid() ? StringPool::Get().NameOf(fieldValue) : std::string();

			Wui::PropertyRowDesc desc;
			desc.Label = label;
			desc.Tooltip = tooltip;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(rowRect);
			desc.A11yLabel = label;
			if (!writable)
			{
				desc.A11yKind = "text";
				desc.A11yValue = current.empty() ? std::string("(none)") : current;
				desc.A11yEnabled = false;
				desc.InlineValue = true;
				desc.InlineValueText = desc.A11yValue;
				Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);
				return;
			}
			desc.A11yKind = "label";
			desc.A11yEnabled = false;
			const Wui::PropertyRowResult rowRes = Wui::PropertyRow(ctx, rowNodeId, rowRect, desc, theme);

			auto& state = ctx.Persist<SchemaTextState>(Wui::HashId("inspector.name.state") ^ ctrlId, {});
			state.Bind(ctx);
			if (!state.Editing)
				state.Buffer = current;
			bool cancelled = false;
			bool committed = false;
			Wui::TextFieldA11y a11y;
			a11y.Label = label;
			a11y.Placeholder = "(auto / none)";
			if (Wui::TextField(ctx, ctrlId, rowRes.FieldRect, state.Buffer, theme, &cancelled, &a11y))
			{
				if (state.Editing && state.Buffer != current)
					committed = true;
				state.Editing = false;
			}
			else if (state.Editing)
			{
				if (cancelled)
				{
					state.Editing = false;
				}
				else if (ctx.Focus() != ctrlId)
				{
					if (state.Buffer != current)
						committed = true;
					state.Editing = false;
				}
			}
			if (!state.Editing && ctx.Focus() == ctrlId)
				state.Editing = true;

			if (committed)
			{
				fieldValue = state.Buffer.empty() ? NameId{} : StringPool::Get().InternName(state.Buffer);
				if (changedFields) changedFields->push_back(fieldName);
				host.MarkDocumentDirty();
			}

			const bool reachable = rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f >= visibleRect.X
				&& rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f <= visibleRect.X + visibleRect.W
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f >= visibleRect.Y
				&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f <= visibleRect.Y + visibleRect.H;
			RegisterNode(ctrlId, "text-field", rowRes.FieldRect, label,
				fieldValue.IsValid() ? StringPool::Get().NameOf(fieldValue) : std::string(), reachable, tooltip);
		}

		void DrawInspectorReadOnlyRow(
			PanelHost& host,
			Wui::WuiContext& ctx,
			const Wui::WuiRect& rowRect,
			const char* idPrefix,
			const char* fieldName,
			const std::string& label,
			const std::string& valueText,
			const std::string& tooltip)
		{
			const std::string rowIdStr = std::string(idPrefix) + ".ro." + fieldName;
			Wui::PropertyRowDesc desc;
			desc.Label = label;
			desc.Tooltip = tooltip;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(rowRect);
			desc.A11yKind = "text";
			desc.A11yLabel = label;
			desc.A11yValue = valueText;
			desc.A11yEnabled = false;
			desc.InlineValue = true;
			desc.InlineValueText = valueText;
			Wui::PropertyRow(ctx, Wui::HashId(rowIdStr.c_str()), rowRect, desc, host.Theme());
		}
	}

	static float DrawPoseSpaceDeformerInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		PoseSpaceDeformerComponent& comp,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const bool writable = !host.IsReadOnlyMode();
		const float cardH = pad * 2.0f + 48.0f + rowH;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		char maxWBuf[24] = {};
		std::snprintf(maxWBuf, sizeof(maxWBuf), "%.3f", comp.MaxCorrectiveWeight);
		const std::string kernelShort = (comp.KernelType == 1)
			? Wui::Tr("panel.properties.psd.kernel_short.tps", "Thin-Plate TPS")
			: Wui::Tr("panel.properties.psd.kernel_short.gauss", "Gaussian");
		const std::string telemetry = Wui::TrFormat("panel.properties.psd.telemetry",
			"Poses: {poses} | Peak Weight: {maxw} | {kernel}",
			{
				{ "poses", std::to_string(comp.ActivePoseCount) },
				{ "maxw", maxWBuf },
				{ "kernel", kernelShort }
			});

		float innerX = 0.0f, innerW = 0.0f, cardY = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, comp.ActivePoseCount > 0 ? theme.Success : theme.Accent,
			Wui::Tr("panel.properties.psd.badge", "Pose Space Deformer (RBF PSD)"),
			Wui::Tr("panel.properties.psd.badge.tip",
				"Radial Basis Function (RBF) pose space deformer driving corrective MorphTarget channels (.wpsd) from skeletal joint swing angles."),
			telemetry,
			Wui::Tr("panel.properties.psd.telemetry.tip",
				"Live read-only telemetry: active RBF pose sample count, peak corrective weight this frame, and interpolation kernel."),
			theme, innerX, innerW, cardY);

		const bool canRecordKey = writable && entity.IsValid() && entity.GetScene() != nullptr;
		const std::string recRaw = Wui::Tr("panel.properties.psd.record_pose_key", "Record Current Pose to Sequencer");
		const std::string recLabel = Wui::EllipsizeMiddleToWidth(ctx, recRaw, std::max(24.0f, innerW - 16.0f), 15.0f);
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.psd.record_pose_key"), { innerX, cardY, innerW, rowH },
			recLabel, theme, canRecordKey, true,
			canRecordKey
				? Wui::Tr("panel.properties.psd.record_pose_key.tip",
					"Write the entity's current pose, IK targets, and active corrective MorphTarget weights to the current Sequencer playhead keyframe and save.")
				: Wui::Tr("panel.properties.psd.record_pose_key.disabled",
					"Cannot write Sequencer keyframes in Play/Simulate read-only mode; pause or stop first.")))
		{
			if (Scene* scene = entity.GetScene())
			{
				if (!SequencerPanel::RecordEntityPoseKeyframe(*scene, static_cast<entt::entity>(entity), -1.0f, &host))
				{
					host.Notify(Wui::Tr("panel.properties.psd.record_pose_key.failed",
						"Failed to record current pose keyframe: verify the active scene and Sequencer configuration."));
				}
			}
		}

		float curY = cardRect.Y + cardRect.H + gap;
		const auto nextRowRect = [&]() -> Wui::WuiRect
		{
			const Wui::WuiRect r { rect.X, curY, rect.W, kRowHeight };
			curY += kRowHeight;
			return r;
		};

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "Enabled",
			Wui::Tr("panel.properties.psd.enabled", "Enable PSD Solver"),
			Wui::Tr("panel.properties.psd.enabled.tip", "Enable or disable the RBF pose space corrective deformer. Default: on."),
			comp.Enabled, writable, changedFields);

		// PsdAsset (.wpsd) asset picker slot
		{
			const Wui::WuiRect rowRect = nextRowRect();
			const std::string assetLabel = Wui::Tr("panel.properties.psd.asset", "PSD Asset (.wpsd)");
			const std::string assetTip = Wui::Tr("panel.properties.psd.asset.tip",
				"Bind a .wpsd RBF pose space deformer asset; falls back to DriverBone0/1 procedural driving when empty. Default: none.");

			Wui::PropertyRowDesc assetDesc;
			assetDesc.Label = assetLabel;
			assetDesc.Tooltip = assetTip;
			assetDesc.LabelWidth = Wui::PropertyRowLabelWidth(rowRect);
			assetDesc.A11yLabel = assetLabel;
			assetDesc.A11yKind = "label";
			assetDesc.A11yEnabled = false;
			const auto rowRes = Wui::PropertyRow(ctx, Wui::HashId("inspect.psd.row.PsdAsset"), rowRect, assetDesc, theme);
			DrawAssetMember(host, ctx, rowRes.FieldRect, entity, comp, &PoseSpaceDeformerComponent::PsdAsset,
				"PsdAsset", "inspect.psd.PsdAsset", assetLabel, ".wpsd", assetTip, changedFields);
		}

		// KernelType combo (0=Gaussian, 1=Thin-Plate)
		{
			const Wui::WuiRect rowRect = nextRowRect();
			const std::string kernelLabel = Wui::Tr("panel.properties.psd.kernel_type", "RBF Kernel Type");
			const std::string kernelTip = Wui::Tr("panel.properties.psd.kernel_type.tip",
				"RBF interpolation kernel: 0=Gaussian (local smooth falloff), 1=Thin-Plate (global biharmonic fit). Default: Gaussian.");
			const std::vector<std::string> kernelOptions {
				Wui::Tr("panel.properties.psd.kernel.gaussian", "0 = Gaussian"),
				Wui::Tr("panel.properties.psd.kernel.tps", "1 = Thin-Plate")
			};
			int selectedKernel = comp.KernelType == 1 ? 1 : 0;
			Wui::PropertyRowDesc kDesc;
			kDesc.Label = kernelLabel;
			kDesc.Tooltip = kernelTip;
			kDesc.LabelWidth = Wui::PropertyRowLabelWidth(rowRect);
			kDesc.A11yLabel = kernelLabel;
			if (!writable)
			{
				kDesc.A11yKind = "text";
				kDesc.A11yValue = kernelOptions[static_cast<size_t>(selectedKernel)];
				kDesc.A11yEnabled = false;
				kDesc.InlineValue = true;
				kDesc.InlineValueText = kDesc.A11yValue;
				Wui::PropertyRow(ctx, Wui::HashId("inspect.psd.row.KernelType"), rowRect, kDesc, theme);
			}
			else
			{
				kDesc.A11yKind = "label";
				kDesc.A11yEnabled = false;
				const Wui::PropertyRowResult rowRes = Wui::PropertyRow(ctx, Wui::HashId("inspect.psd.row.KernelType"), rowRect, kDesc, theme);
				const int beforeKernel = selectedKernel;
				const Wui::WuiId comboId = Wui::HashId("inspect.psd.KernelType");
				if (Wui::Combo(ctx, comboId, rowRes.FieldRect, kernelLabel, kernelOptions, selectedKernel, theme)
					&& selectedKernel != beforeKernel)
				{
					comp.KernelType = static_cast<uint8_t>(std::clamp(selectedKernel, 0, 1));
					if (changedFields) changedFields->push_back("KernelType");
					host.MarkDocumentDirty();
				}
				Wui::Tooltip(ctx, rowRes.FieldRect, kernelTip);
				const bool reachable = rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f >= visibleRect.X
					&& rowRes.FieldRect.X + rowRes.FieldRect.W * 0.5f <= visibleRect.X + visibleRect.W
					&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f >= visibleRect.Y
					&& rowRes.FieldRect.Y + rowRes.FieldRect.H * 0.5f <= visibleRect.Y + visibleRect.H;
				RegisterNode(comboId, "combo", rowRes.FieldRect, kernelLabel,
					kernelOptions[static_cast<size_t>(comp.KernelType == 1 ? 1 : 0)], reachable, kernelTip);
			}
		}

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "KernelSigmaDeg",
			Wui::Tr("panel.properties.psd.sigma", "RBF Kernel Sigma"),
			Wui::Tr("panel.properties.psd.sigma.tip", "RBF angular kernel falloff width [5..180 deg], controlling angular influence radius between sample poses. Default: 35.0 deg."),
			comp.KernelSigmaDeg, 5.0f, 180.0f, "deg", 1, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "Weight",
			Wui::Tr("panel.properties.psd.weight", "Blend Weight"),
			Wui::Tr("panel.properties.psd.weight.tip", "Global pose space deformer MorphTarget weight multiplier [0..2]. Default: 1.00."),
			comp.Weight, 0.0f, 2.0f, "", 2, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "SmoothSpeed",
			Wui::Tr("panel.properties.psd.smooth_speed", "Smooth Speed"),
			Wui::Tr("panel.properties.psd.smooth_speed.tip", "Exponential smoothing rate for corrective weights [0..60 /s]; 0 applies instantaneously. Default: 15.0 /s."),
			comp.SmoothSpeed, 0.0f, 60.0f, "/s", 1, writable, changedFields);

		DrawInspectorNameRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "DriverBone0",
			Wui::Tr("panel.properties.psd.driver0", "Primary Driver Bone"),
			Wui::Tr("panel.properties.psd.driver0.tip", "Primary procedural driver bone name (e.g. UpperArm.L) used when no .wpsd asset is bound."),
			comp.DriverBone0, writable, changedFields);

		DrawInspectorNameRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "DriverBone1",
			Wui::Tr("panel.properties.psd.driver1", "Secondary Driver Bone"),
			Wui::Tr("panel.properties.psd.driver1.tip", "Secondary procedural driver bone name (e.g. UpperArm.R) used when no .wpsd asset is bound."),
			comp.DriverBone1, writable, changedFields);

		DrawInspectorIntRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "TargetMorphSlot0",
			Wui::Tr("panel.properties.psd.slot0", "Primary Morph Slot"),
			Wui::Tr("panel.properties.psd.slot0.tip", "MorphTargetComponent channel index driven by DriverBone0 [0..7]. Default: 0."),
			comp.TargetMorphSlot0, 0, 7, writable, changedFields);

		DrawInspectorIntRow(host, ctx, nextRowRect(), visibleRect, "inspect.psd", "TargetMorphSlot1",
			Wui::Tr("panel.properties.psd.slot1", "Secondary Morph Slot"),
			Wui::Tr("panel.properties.psd.slot1.tip", "MorphTargetComponent channel index driven by DriverBone1 [0..7]. Default: 1."),
			comp.TargetMorphSlot1, 0, 7, writable, changedFields);

		// Read-only telemetry rows
		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.psd", "ActivePoseCount",
			Wui::Tr("panel.properties.psd.active_poses", "Active Poses"),
			std::to_string(comp.ActivePoseCount),
			Wui::Tr("panel.properties.psd.active_poses.tip", "Runtime read-only telemetry: number of RBF sample poses participating in evaluation."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.psd", "MaxCorrectiveWeight",
			Wui::Tr("panel.properties.psd.max_weight", "Peak Corrective Weight"),
			FormatFloatText(comp.MaxCorrectiveWeight, 3),
			Wui::Tr("panel.properties.psd.max_weight.tip", "Runtime read-only telemetry: highest corrective morph weight evaluated this frame."));

		return (curY - rect.Y) + gap;
	}

#include "WUI/Panels/ClothInspector.inl"

	static float DrawCharacterClothInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		CharacterClothComponent& comp,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const bool writable = !host.IsReadOnlyMode();
		const float cardH = pad * 2.0f + 48.0f + rowH;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		char spdBuf[24] = {}, penBuf[24] = {};
		std::snprintf(spdBuf, sizeof(spdBuf), "%.2f", comp.LastAvgSpeed);
		std::snprintf(penBuf, sizeof(penBuf), "%.4f", comp.LastMaxPenetration);
		const std::string telemetry = Wui::TrFormat("panel.properties.cloth.telemetry",
			"Verts: {verts} | Avg Speed: {speed} m/s | Max Pen: {pen} m",
			{
				{ "verts", std::to_string(comp.SimulatedVertexCount) },
				{ "speed", spdBuf },
				{ "pen", penBuf }
			});

		const Wui::WuiColor accent = comp.Enabled
			? (comp.LastMaxPenetration > 0.01f ? theme.Warning : theme.Success)
			: theme.BorderStrong;
		float innerX = 0.0f, innerW = 0.0f, cardY = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, accent,
			Wui::Tr("panel.properties.cloth.badge", "Character XPBD Cloth"),
			Wui::Tr("panel.properties.cloth.badge.tip",
				"Anisotropic XPBD character cape and skirt cloth solver supporting warp/weft stretch, dihedral bend, max tether distance, local wind, and skeleton capsule collision."),
			telemetry,
			Wui::Tr("panel.properties.cloth.telemetry.tip",
				"Live read-only telemetry: simulated cloth vertex count, average speed (m/s), and max skeletal capsule penetration depth (m)."),
			theme, innerX, innerW, cardY);

		const float bw = std::max(40.0f, (innerW - gap * 2.0f) / 3.0f);
		const float txtW = std::max(20.0f, bw - 16.0f);
		const auto markClothPreset = [&host, changedFields]()
		{
			if (changedFields)
			{
				for (const char* f : { "StretchStiffness", "BendStiffness", "Damping", "GravityScale", "WindInfluence", "MaxTetherDist", "Substeps" })
					changedFields->push_back(f);
			}
			host.MarkDocumentDirty();
		};
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.cloth.preset.silk"), { innerX, cardY, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.properties.cloth.preset.silk", "Light Cape"), txtW, 15.0f),
			theme, writable, false,
			Wui::Tr("panel.properties.cloth.preset.silk.tip", "Preset: Light silk cape (Stretch 0.88, Bend 0.12, Damping 0.03, Wind 1.25, Tether 0.45 m).")))
		{
			comp.StretchStiffness = 0.88f; comp.BendStiffness = 0.12f; comp.Damping = 0.03f;
			comp.GravityScale = 0.9f; comp.WindInfluence = 1.25f; comp.MaxTetherDist = 0.45f; comp.Substeps = 4;
			markClothPreset();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.cloth.preset.standard"), { innerX + bw + gap, cardY, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.properties.cloth.preset.standard", "Standard Cloth"), txtW, 15.0f),
			theme, writable, false,
			Wui::Tr("panel.properties.cloth.preset.standard.tip", "Preset: Standard linen/fabric cloak (Stretch 0.92, Bend 0.25, Damping 0.04, Wind 0.75, Tether 0.35 m).")))
		{
			comp.StretchStiffness = 0.92f; comp.BendStiffness = 0.25f; comp.Damping = 0.04f;
			comp.GravityScale = 1.0f; comp.WindInfluence = 0.75f; comp.MaxTetherDist = 0.35f; comp.Substeps = 4;
			markClothPreset();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.cloth.preset.heavy"), { innerX + (bw + gap) * 2.0f, cardY, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.properties.cloth.preset.heavy", "Heavy Cloak"), txtW, 15.0f),
			theme, writable, false,
			Wui::Tr("panel.properties.cloth.preset.heavy.tip", "Preset: Heavy leather/armor hem (Stretch 0.98, Bend 0.65, Damping 0.08, Wind 0.35, Substeps 6).")))
		{
			comp.StretchStiffness = 0.98f; comp.BendStiffness = 0.65f; comp.Damping = 0.08f;
			comp.GravityScale = 1.2f; comp.WindInfluence = 0.35f; comp.MaxTetherDist = 0.22f; comp.Substeps = 6;
			markClothPreset();
		}

		float curY = cardRect.Y + cardRect.H + gap;
		const auto nextRowRect = [&]() -> Wui::WuiRect
		{
			const Wui::WuiRect r { rect.X, curY, rect.W, kRowHeight };
			curY += kRowHeight;
			return r;
		};

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "Enabled",
			Wui::Tr("panel.properties.cloth.enabled", "Enable Cloth Sim"),
			Wui::Tr("panel.properties.cloth.enabled.tip", "Enable or disable character XPBD cloth simulation. Default: on."),
			comp.Enabled, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "StretchStiffness",
			Wui::Tr("panel.properties.cloth.stretch", "Stretch Stiffness"),
			Wui::Tr("panel.properties.cloth.stretch.tip", "Warp/weft structural edge stretch stiffness [0.05..1.0]. Default: 0.92."),
			comp.StretchStiffness, 0.05f, 1.0f, "", 2, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "BendStiffness",
			Wui::Tr("panel.properties.cloth.bend", "Bend Stiffness"),
			Wui::Tr("panel.properties.cloth.bend.tip", "Cross-edge dihedral bending stiffness [0.0..1.0]; higher values produce stiffer fabric. Default: 0.25."),
			comp.BendStiffness, 0.0f, 1.0f, "", 2, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "Damping",
			Wui::Tr("panel.properties.cloth.damping", "Air Damping"),
			Wui::Tr("panel.properties.cloth.damping.tip", "Per-substep aerodynamic velocity damping factor [0.0..0.95]. Default: 0.04."),
			comp.Damping, 0.0f, 0.95f, "", 2, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "GravityScale",
			Wui::Tr("panel.properties.cloth.gravity", "Gravity Scale"),
			Wui::Tr("panel.properties.cloth.gravity.tip", "World gravity acceleration multiplier [0.0..3.0]. Default: 1.00."),
			comp.GravityScale, 0.0f, 3.0f, "", 2, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "WindInfluence",
			Wui::Tr("panel.properties.cloth.wind", "Wind Influence"),
			Wui::Tr("panel.properties.cloth.wind.tip", "Coupling weight of scene LocalWindComponent forces on cloth vertices [0.0..5.0]. Default: 0.75."),
			comp.WindInfluence, 0.0f, 5.0f, "", 2, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "MaxTetherDist",
			Wui::Tr("panel.properties.cloth.tether", "Max Tether Dist"),
			Wui::Tr("panel.properties.cloth.tether.tip", "Maximum distance a cloth vertex may drift from its skinned reference pose [0.01..2.0 m]. Default: 0.35 m."),
			comp.MaxTetherDist, 0.01f, 2.0f, "m", 2, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "CapsuleRadius",
			Wui::Tr("panel.properties.cloth.capsule_radius", "Capsule Radius"),
			Wui::Tr("panel.properties.cloth.capsule_radius.tip", "Torso and leg anti-penetration collision capsule radius [0.01..0.5 m]. Default: 0.090 m."),
			comp.CapsuleRadius, 0.01f, 0.5f, "m", 3, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "PinTopRatio",
			Wui::Tr("panel.properties.cloth.pin_top", "Pin Top Ratio"),
			Wui::Tr("panel.properties.cloth.pin_top.tip", "Top height fraction pinned directly to shoulder/collar skinned pose [0.02..0.9]. Default: 0.18."),
			comp.PinTopRatio, 0.02f, 0.9f, "", 2, writable, changedFields);

		DrawInspectorIntRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "TargetSubmesh",
			Wui::Tr("panel.properties.cloth.submesh", "Target Submesh"),
			Wui::Tr("panel.properties.cloth.submesh.tip", "Submesh index to simulate; -1 auto-detects cape/garment submeshes. Default: -1."),
			comp.TargetSubmesh, -1, 64, writable, changedFields);

		DrawInspectorIntRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "Substeps",
			Wui::Tr("panel.properties.cloth.substeps", "Solver Substeps"),
			Wui::Tr("panel.properties.cloth.substeps.tip", "XPBD constraint solver substeps per frame [1..12]; higher reduces stretch and penetration. Default: 4."),
			comp.Substeps, 1, 12, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "CollideWithSkeleton",
			Wui::Tr("panel.properties.cloth.collide", "Collide With Skeleton"),
			Wui::Tr("panel.properties.cloth.collide.tip", "Enable continuous cloth-vs-skeleton body capsule anti-penetration projection. Default: on."),
			comp.CollideWithSkeleton, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.cloth", "ShowCollisionCapsules",
			Wui::Tr("panel.properties.cloth.show_capsules", "Show Capsule Gizmos"),
			Wui::Tr("panel.properties.cloth.show_capsules.tip", "Draw skeletal anti-penetration collision capsule wireframes in the editor viewport. Default: on."),
			comp.ShowCollisionCapsules, writable, changedFields);

		// Read-only telemetry rows
		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.cloth", "SimulatedVertexCount",
			Wui::Tr("panel.properties.cloth.sim_verts", "Simulated Vertices"),
			std::to_string(comp.SimulatedVertexCount),
			Wui::Tr("panel.properties.cloth.sim_verts.tip", "Live read-only telemetry: total free and pinned cloth vertices currently simulated."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.cloth", "LastAvgSpeed",
			Wui::Tr("panel.properties.cloth.avg_speed", "Average Speed"),
			FormatFloatText(comp.LastAvgSpeed, 3) + " m/s",
			Wui::Tr("panel.properties.cloth.avg_speed.tip", "Live read-only telemetry: mean velocity of free cloth vertices (m/s)."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.cloth", "LastMaxPenetration",
			Wui::Tr("panel.properties.cloth.max_pen", "Max Penetration"),
			FormatFloatText(comp.LastMaxPenetration, 4) + " m",
			Wui::Tr("panel.properties.cloth.max_pen.tip", "Live read-only telemetry: worst remaining penetration depth into skeletal capsules after projection (0.0000 m = penetration-free)."));

		return (curY - rect.Y) + gap;
	}

	static float DrawAnimOptimizationInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		AnimOptimizationComponent& comp,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		const bool writable = !host.IsReadOnlyMode();
		const float cardH = pad * 2.0f + 48.0f + rowH;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		char distBuf[24] = {};
		std::snprintf(distBuf, sizeof(distBuf), "%.1f", comp.LastCameraDist);
		const uint8_t divVal = std::max<uint8_t>(1, comp.CurrentRateDivisor);
		const std::string frustumStr = comp.InFrustum
			? Wui::Tr("panel.properties.uro.in_frustum_yes", "In Frustum")
			: Wui::Tr("panel.properties.uro.in_frustum_no", "Offscreen");
		const std::string secStr = comp.SecondaryActive
			? Wui::Tr("panel.properties.uro.sec_active", "Active")
			: Wui::Tr("panel.properties.uro.sec_sleep", "Sleeping");
		const std::string telemetry = Wui::TrFormat("panel.properties.uro.telemetry",
			"Dist: {dist} m | Rate: 1/{div} | {frustum} | Secondary: {sec}",
			{
				{ "dist", distBuf },
				{ "div", std::to_string(divVal) },
				{ "frustum", frustumStr },
				{ "sec", secStr }
			});

		const Wui::WuiColor accent = !comp.Enabled ? theme.BorderStrong
			: (!comp.InFrustum ? theme.Warning : (comp.SecondaryActive ? theme.Success : theme.Accent));
		float innerX = 0.0f, innerW = 0.0f, cardY = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, accent,
			Wui::Tr("panel.properties.uro.badge", "Update Rate Optimization (URO)"),
			Wui::Tr("panel.properties.uro.badge.tip",
				"Dynamically reduces skeletal evaluation rate by camera distance and frustum visibility, and sleeps secondary IK/SpringBone/Cloth solvers at range."),
			telemetry,
			Wui::Tr("panel.properties.uro.telemetry.tip",
				"Live read-only telemetry: distance to active camera, effective update divisor, frustum visibility, and secondary solver state."),
			theme, innerX, innerW, cardY);

		const float bw = std::max(40.0f, (innerW - gap * 2.0f) / 3.0f);
		const float txtW = std::max(20.0f, bw - 16.0f);
		const auto markUroPreset = [&host, changedFields]()
		{
			if (changedFields)
			{
				for (const char* f : { "FullRateDist", "HalfRateDist", "QuarterRateDist", "DisableSecondaryDist", "OffscreenRateDivisor", "InterpolateSkippedFrames" })
					changedFields->push_back(f);
			}
			host.MarkDocumentDirty();
		};
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.uro.preset.hero"), { innerX, cardY, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.properties.uro.preset.hero", "Hero High"), txtW, 15.0f),
			theme, writable, false,
			Wui::Tr("panel.properties.uro.preset.hero.tip", "Preset: Hero close-up (Full 25 m / Half 50 m / Quarter 90 m / Secondary 40 m / Offscreen 1/2).")))
		{
			comp.FullRateDist = 25.0f; comp.HalfRateDist = 50.0f; comp.QuarterRateDist = 90.0f;
			comp.DisableSecondaryDist = 40.0f; comp.OffscreenRateDivisor = 2; comp.InterpolateSkippedFrames = 1;
			markUroPreset();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.uro.preset.npc"), { innerX + bw + gap, cardY, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.properties.uro.preset.npc", "Standard"), txtW, 15.0f),
			theme, writable, false,
			Wui::Tr("panel.properties.uro.preset.npc.tip", "Preset: Standard NPC (Full 15 m / Half 35 m / Quarter 70 m / Secondary 25 m / Offscreen 1/4).")))
		{
			comp.FullRateDist = 15.0f; comp.HalfRateDist = 35.0f; comp.QuarterRateDist = 70.0f;
			comp.DisableSecondaryDist = 25.0f; comp.OffscreenRateDivisor = 4; comp.InterpolateSkippedFrames = 1;
			markUroPreset();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.uro.preset.crowd"), { innerX + (bw + gap) * 2.0f, cardY, bw, rowH },
			Wui::EllipsizeMiddleToWidth(ctx, Wui::Tr("panel.properties.uro.preset.crowd", "Crowd"), txtW, 15.0f),
			theme, writable, false,
			Wui::Tr("panel.properties.uro.preset.crowd.tip", "Preset: High-throughput crowd (Full 8 m / Half 18 m / Quarter 40 m / Secondary 12 m / Offscreen 1/8).")))
		{
			comp.FullRateDist = 8.0f; comp.HalfRateDist = 18.0f; comp.QuarterRateDist = 40.0f;
			comp.DisableSecondaryDist = 12.0f; comp.OffscreenRateDivisor = 8; comp.InterpolateSkippedFrames = 1;
			markUroPreset();
		}

		float curY = cardRect.Y + cardRect.H + gap;
		const auto nextRowRect = [&]() -> Wui::WuiRect
		{
			const Wui::WuiRect r { rect.X, curY, rect.W, kRowHeight };
			curY += kRowHeight;
			return r;
		};

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.uro", "Enabled",
			Wui::Tr("panel.properties.uro.enabled", "Enable URO"),
			Wui::Tr("panel.properties.uro.enabled.tip", "Enable or disable distance and frustum-based animation update throttling. Default: on."),
			comp.Enabled, writable, changedFields);

		if (DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.uro", "FullRateDist",
			Wui::Tr("panel.properties.uro.full_dist", "Full Rate Distance"),
			Wui::Tr("panel.properties.uro.full_dist.tip", "Max camera distance for full per-frame (1/1) skeletal evaluation [1..500 m]. Default: 15.0 m."),
			comp.FullRateDist, 1.0f, 500.0f, "m", 1, writable, changedFields))
		{
			if (comp.HalfRateDist < comp.FullRateDist)
			{
				comp.HalfRateDist = comp.FullRateDist;
				if (changedFields) changedFields->push_back("HalfRateDist");
			}
			if (comp.QuarterRateDist < comp.HalfRateDist)
			{
				comp.QuarterRateDist = comp.HalfRateDist;
				if (changedFields) changedFields->push_back("QuarterRateDist");
			}
		}

		if (DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.uro", "HalfRateDist",
			Wui::Tr("panel.properties.uro.half_dist", "Half Rate Distance"),
			Wui::Tr("panel.properties.uro.half_dist.tip", "Max camera distance for half-rate (1/2) interpolated updates [2..1000 m]. Default: 35.0 m."),
			comp.HalfRateDist, std::max(2.0f, comp.FullRateDist), 1000.0f, "m", 1, writable, changedFields))
		{
			if (comp.QuarterRateDist < comp.HalfRateDist)
			{
				comp.QuarterRateDist = comp.HalfRateDist;
				if (changedFields) changedFields->push_back("QuarterRateDist");
			}
		}

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.uro", "QuarterRateDist",
			Wui::Tr("panel.properties.uro.quarter_dist", "Quarter Rate Distance"),
			Wui::Tr("panel.properties.uro.quarter_dist.tip", "Distance threshold beyond which skeletal evaluation drops to quarter rate (1/4) or lower [5..2000 m]. Default: 70.0 m."),
			comp.QuarterRateDist, std::max(5.0f, comp.HalfRateDist), 2000.0f, "m", 1, writable, changedFields);

		DrawInspectorFloatRow(host, ctx, nextRowRect(), visibleRect, "inspect.uro", "DisableSecondaryDist",
			Wui::Tr("panel.properties.uro.secondary_dist", "Secondary Sleep Dist"),
			Wui::Tr("panel.properties.uro.secondary_dist.tip", "Camera distance beyond which secondary IK, SpringBone, and CharacterCloth solvers sleep [2..500 m]. Default: 25.0 m."),
			comp.DisableSecondaryDist, 2.0f, 500.0f, "m", 1, writable, changedFields);

		DrawInspectorIntRow(host, ctx, nextRowRect(), visibleRect, "inspect.uro", "OffscreenRateDivisor",
			Wui::Tr("panel.properties.uro.offscreen_div", "Offscreen Divisor"),
			Wui::Tr("panel.properties.uro.offscreen_div.tip", "Update skip divisor applied while the character is outside the camera frustum [1..8]. Default: 4."),
			comp.OffscreenRateDivisor, 1, 8, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.uro", "InterpolateSkippedFrames",
			Wui::Tr("panel.properties.uro.interp_skipped", "Interpolate Skipped"),
			Wui::Tr("panel.properties.uro.interp_skipped.tip", "SLERP/LERP cached skeletal pose across skipped frames to prevent motion stutter. Default: on."),
			comp.InterpolateSkippedFrames, writable, changedFields);

		// Live read-only telemetry rows
		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.uro", "LastCameraDist",
			Wui::Tr("panel.properties.uro.ro_cam_dist", "Camera Distance"),
			FormatFloatText(comp.LastCameraDist, 2) + " m",
			Wui::Tr("panel.properties.uro.ro_cam_dist.tip", "Live read-only telemetry: straight-line distance from character entity to active camera (m)."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.uro", "CurrentRateDivisor",
			Wui::Tr("panel.properties.uro.ro_rate", "Current Rate"),
			std::string("1/") + std::to_string(divVal),
			Wui::Tr("panel.properties.uro.ro_rate.tip", "Live read-only telemetry: effective skeletal evaluation frequency this frame (1/1, 1/2, 1/4, or offscreen divisor)."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.uro", "InFrustum",
			Wui::Tr("panel.properties.uro.ro_frustum", "In Frustum"),
			comp.InFrustum ? Wui::Tr("panel.properties.uro.yes_frustum", "Yes (Visible)") : Wui::Tr("panel.properties.uro.no_frustum", "No (Offscreen)"),
			Wui::Tr("panel.properties.uro.ro_frustum.tip", "Live read-only telemetry: whether the character bounds intersect the active camera frustum."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.uro", "SecondaryActive",
			Wui::Tr("panel.properties.uro.ro_secondary", "Secondary Active"),
			comp.SecondaryActive ? Wui::Tr("panel.properties.uro.yes_sec", "Active") : Wui::Tr("panel.properties.uro.no_sec", "Sleeping"),
			Wui::Tr("panel.properties.uro.ro_secondary.tip", "Live read-only telemetry: whether IK / SpringBone / CharacterCloth secondary solvers are active."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.uro", "EvalCounts",
			Wui::Tr("panel.properties.uro.ro_counts", "Eval / Skip Counts"),
			std::to_string(comp.TotalEvaluations) + " / " + std::to_string(comp.SkippedEvaluations),
			Wui::Tr("panel.properties.uro.ro_counts.tip", "Live read-only telemetry: cumulative full skeletal evaluations vs skipped interpolated frames saved by URO."));

		return (curY - rect.Y) + gap;
	}

	static float DrawRagdollInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		RagdollComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float btnH = theme.ControlHeight;
		const float cardH = 116.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		std::string stateLabel = (comp.State == 0) ? Wui::Tr("panel.properties.physics_summary.kinematic", "Kinematic") : ((comp.State == 2) ? Wui::Tr("panel.properties.physics_summary.powered", "Powered") : Wui::Tr("panel.properties.physics_summary.dynamic", "Dynamic"));
		std::string presetLabel = (comp.Preset == 1) ? Wui::Tr("panel.properties.physics_summary.quadruped", "Quadruped") : ((comp.Preset == 2) ? Wui::Tr("panel.properties.physics_summary.chain", "Chain") : Wui::Tr("panel.properties.physics_summary.humanoid", "Humanoid"));
		const auto telemetryBuf = Wui::TrFormat("panel.properties.ragdoll.telemetry",
			"State: {state} | Bones: {bones} | Max Sep: {distance} m | {preset}",
			{ { "state", stateLabel }, { "bones", std::to_string(comp.ActiveBoneCount) },
			  { "distance", FormatFloatText(comp.CurrentMaxSeparation, 4) }, { "preset", presetLabel } });

		float innerX = 0.0f, innerW = 0.0f, y = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Warning,
			Wui::Tr("panel.properties.ragdoll.badge", "ARTICULATED RAGDOLL"),
			Wui::Tr("panel.properties.ragdoll.badge.tip",
				"Articulated multi-bone ragdoll using Jolt SwingTwist/Hinge constraints with optional PD physical animation pose drive."),
			telemetryBuf,
			Wui::Tr("panel.properties.ragdoll.telemetry.tip",
				"Live read-only ragdoll telemetry: active mode, Jolt limb body count, max joint anchor separation (m), and anatomy preset."),
			theme, innerX, innerW, y);

		const float btnW = std::max(36.0f, (innerW - gap * 2.0f) / 3.0f);
		const Wui::WuiRect p0 { innerX, y, btnW, btnH };
		const Wui::WuiRect p1 { innerX + btnW + gap, y, btnW, btnH };
		const Wui::WuiRect p2 { innerX + (btnW + gap) * 2.0f, y, btnW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.ragdoll.preset.humanoid"), p0,
			Wui::Tr("panel.properties.ragdoll.preset.humanoid", "Humanoid"), theme))
		{
			comp.Preset = 0; comp.TotalMass = 75.0f; comp.Height = 1.75f; comp.ShoulderWidth = 0.45f;
			comp.SwingLimitDeg = 45.0f; comp.TwistLimitDeg = 30.0f; comp.PoseStiffness = 0.0f; comp.JointDamping = 2.5f;
			if (changedFields)
				for (const char* fieldName : { "Preset", "TotalMass", "Height", "ShoulderWidth", "SwingLimitDeg", "TwistLimitDeg", "PoseStiffness", "JointDamping" })
					changedFields->push_back(fieldName);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, p0, Wui::Tr("panel.properties.ragdoll.preset.humanoid.tip",
			"Preset: 10-bone Humanoid (75 kg, 1.75m height, 45 deg swing / 30 deg twist anatomical limits)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.ragdoll.preset.quadruped"), p1,
			Wui::Tr("panel.properties.ragdoll.preset.quadruped", "Quadruped"), theme))
		{
			comp.Preset = 1; comp.TotalMass = 55.0f; comp.Height = 1.05f; comp.ShoulderWidth = 0.40f;
			comp.SwingLimitDeg = 50.0f; comp.TwistLimitDeg = 25.0f; comp.PoseStiffness = 0.0f; comp.JointDamping = 2.2f;
			if (changedFields)
				for (const char* fieldName : { "Preset", "TotalMass", "Height", "ShoulderWidth", "SwingLimitDeg", "TwistLimitDeg", "PoseStiffness", "JointDamping" })
					changedFields->push_back(fieldName);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, p1, Wui::Tr("panel.properties.ragdoll.preset.quadruped.tip",
			"Preset: 8-bone Quadruped creature (55 kg, 1.05m stature)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.ragdoll.preset.powered"), p2,
			Wui::Tr("panel.properties.ragdoll.preset.powered", "Powered PD"), theme))
		{
			comp.State = 2; comp.PoseStiffness = 220.0f; comp.JointDamping = 6.0f;
			if (changedFields)
				for (const char* fieldName : { "State", "PoseStiffness", "JointDamping" })
					changedFields->push_back(fieldName);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, p2, Wui::Tr("panel.properties.ragdoll.preset.powered.tip",
			"Preset: Powered Active Ragdoll (State = 2, PoseStiffness = 220, JointDamping = 6.0)."));

		y += btnH + gap;
		const float actW = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect a0 { innerX, y, actW, btnH };
		const Wui::WuiRect a1 { innerX + actW + gap, y, actW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.ragdoll.action.activate"), a0,
			Wui::Tr("panel.properties.ragdoll.action.activate", "Activate Ragdoll"), theme))
		{
			comp.State = 1;
			if (changedFields)
				changedFields->push_back("State");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
			Scene* targetScene = entity.IsValid() ? entity.GetScene() : nullptr;
			if (targetScene && targetScene->IsPhysics3DRunning() && targetScene->GetPhysics3DWorld())
			{
				const glm::vec3 imp = (glm::dot(comp.PelvisImpulse, comp.PelvisImpulse) > 1e-6f)
					? comp.PelvisImpulse : glm::vec3(0.0f, 1.5f, 3.0f);
				if (targetScene->GetPhysics3DWorld()->ActivateRagdoll(static_cast<entt::entity>(entity), imp))
					host.Notify(Wui::Tr("panel.properties.ragdoll.notify.activated", "Ragdoll activated in 3D physics world."));
				else
					host.Notify(Wui::Tr("panel.properties.ragdoll.notify.armed", "Ragdoll state set to Dynamic."));
			}
			else
			{
				host.Notify(Wui::Tr("panel.properties.ragdoll.notify.edit_armed",
					"Ragdoll armed (State = Dynamic) - enter Play mode to simulate."));
			}
		}
		Wui::Tooltip(ctx, a0, Wui::Tr("panel.properties.ragdoll.action.activate.tip",
			"Switch ragdoll to Dynamic state and trigger Physics3DWorld::ActivateRagdoll with PelvisImpulse during Play."));

		if (Wui::Button(ctx, Wui::HashId("inspect.ragdoll.action.kinematic"), a1,
			Wui::Tr("panel.properties.ragdoll.action.kinematic", "Reset Kinematic"), theme))
		{
			comp.State = 0; comp.PelvisImpulse = glm::vec3(0.0f);
			if (changedFields)
			{
				changedFields->push_back("State");
				changedFields->push_back("PelvisImpulse");
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, a1, Wui::Tr("panel.properties.ragdoll.action.kinematic.tip",
			"Return ragdoll to State = 0 (Kinematic/Inactive) and clear pending PelvisImpulse."));

		return cardH + gap * 3.0f;
	}

	static float DrawSoftBodyInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		SoftBodyComponent& comp,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float btnH = theme.ControlHeight;
		const float cardH = 88.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		std::string shapeLabel = (comp.ShapePreset == 1) ? Wui::Tr("panel.properties.physics_summary.cube", "Cube") : ((comp.ShapePreset == 2) ? Wui::Tr("panel.properties.physics_summary.cloth", "Cloth") : Wui::Tr("panel.properties.physics_summary.sphere", "Sphere"));
		const auto telemetryBuf = Wui::TrFormat("panel.properties.softbody.telemetry",
			"Shape: {shape} | Grid: {grid} | Vol: {volume}x | Iters: {iterations}",
			{ { "shape", shapeLabel }, { "grid", std::to_string(comp.GridResolution) },
			  { "volume", FormatFloatText(comp.CurrentVolumeRatio, 2) }, { "iterations", std::to_string(comp.SolverIterations) } });

		float innerX = 0.0f, innerW = 0.0f, rowY = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Success,
			Wui::Tr("panel.properties.softbody.badge", "XPBD SOFT BODY"),
			Wui::Tr("panel.properties.softbody.badge.tip",
				"Jolt XPBD deformable soft body and physical cloth lattice with internal gas pressure, edge/bend compliance, and wind forces."),
			telemetryBuf,
			Wui::Tr("panel.properties.softbody.telemetry.tip",
				"Live read-only soft body telemetry: topology preset, lattice resolution, deformed/rest volume ratio, and XPBD iterations."),
			theme, innerX, innerW, rowY);

		const auto markSoftPreset = [&host, changedFields]()
		{
			if (changedFields)
			{
				for (const char* fieldName : { "ShapePreset", "Pressure", "EdgeCompliance", "BendCompliance",
					"GridResolution", "SolverIterations", "PinTopCorners" })
					changedFields->push_back(fieldName);
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		};

		const float btnW = std::max(36.0f, (innerW - gap * 2.0f) / 3.0f);
		const Wui::WuiRect btn0 { innerX, rowY, btnW, btnH };
		const Wui::WuiRect btn1 { innerX + btnW + gap, rowY, btnW, btnH };
		const Wui::WuiRect btn2 { innerX + (btnW + gap) * 2.0f, rowY, btnW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.softbody.preset.ball"), btn0,
			Wui::Tr("panel.properties.softbody.preset.ball", "Inflated Ball"), theme))
		{
			comp.ShapePreset = 0; comp.Pressure = 3500.0f; comp.EdgeCompliance = 0.0001f;
			comp.BendCompliance = 0.001f; comp.GridResolution = 5; comp.SolverIterations = 6; comp.PinTopCorners = 0;
			markSoftPreset();
		}
		Wui::Tooltip(ctx, btn0, Wui::Tr("panel.properties.softbody.preset.ball.tip",
			"Preset: Pressurized Sphere (Pressure 3500 Pa, Grid 5, 6 XPBD iterations). Bouncy inflated ball."));

		if (Wui::Button(ctx, Wui::HashId("inspect.softbody.preset.cube"), btn1,
			Wui::Tr("panel.properties.softbody.preset.cube", "Gel Cube"), theme))
		{
			comp.ShapePreset = 1; comp.Pressure = 800.0f; comp.EdgeCompliance = 0.002f;
			comp.BendCompliance = 0.005f; comp.GridResolution = 4; comp.SolverIterations = 6; comp.PinTopCorners = 0;
			markSoftPreset();
		}
		Wui::Tooltip(ctx, btn1, Wui::Tr("panel.properties.softbody.preset.cube.tip",
			"Preset: Elastic Gel Cube (Soft Cube Lattice, Pressure 800 Pa, higher stretch/bend compliance)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.softbody.preset.cloth"), btn2,
			Wui::Tr("panel.properties.softbody.preset.cloth", "Hanging Cloth"), theme))
		{
			comp.ShapePreset = 2; comp.Pressure = 0.0f; comp.EdgeCompliance = 0.00005f;
			comp.BendCompliance = 0.004f; comp.GridResolution = 8; comp.SolverIterations = 8; comp.PinTopCorners = 1;
			markSoftPreset();
		}
		Wui::Tooltip(ctx, btn2, Wui::Tr("panel.properties.softbody.preset.cloth.tip",
			"Preset: Hanging Cloth Patch (Grid 8, PinTopCorners = 1, inextensible fibers with soft bending)."));

		return cardH + gap * 3.0f;
	}

	static float DrawDestructibleInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		DestructibleComponent& comp,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float btnH = theme.ControlHeight;
		const float cardH = 116.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		std::string statusLabel = (comp.IsFractured != 0) ? Wui::Tr("panel.properties.physics_summary.shattered", "Shattered") : Wui::Tr("panel.properties.physics_summary.intact", "Intact");
		const auto telemetryBuf = Wui::TrFormat("panel.properties.destructible.telemetry",
			"Status: {state} | Damage: {damage} / {threshold} | Debris: {debris} / {count}",
			{ { "state", statusLabel }, { "damage", FormatFloatText(comp.AccumulatedDamage, 1) },
			  { "threshold", FormatFloatText(comp.DamageThreshold, 1) }, { "debris", std::to_string(comp.SpawnedDebrisCount) },
			  { "count", std::to_string(comp.ChunkCount) } });

		float innerX = 0.0f, innerW = 0.0f, rowY = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Danger,
			Wui::Tr("panel.properties.destructible.badge", "VORONOI DESTRUCTIBLE"),
			Wui::Tr("panel.properties.destructible.badge.tip",
				"Real-time Voronoi/convex rigid body destruction that splits into momentum-conserving 3D debris chunks on impact or trigger."),
			telemetryBuf,
			Wui::Tr("panel.properties.destructible.telemetry.tip",
				"Live read-only fracture telemetry: intact/shattered state, accumulated vs threshold damage, and spawned debris count."),
			theme, innerX, innerW, rowY);

		const auto markDestructPreset = [&host, changedFields]()
		{
			if (changedFields)
			{
				for (const char* fieldName : { "DamageThreshold", "ExplosionImpulse", "ChunkCount",
					"ChunkMassScale", "FractureRadius", "DebrisLifetime" })
					changedFields->push_back(fieldName);
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		};

		const float btnW = std::max(36.0f, (innerW - gap * 2.0f) / 3.0f);
		const Wui::WuiRect btn0 { innerX, rowY, btnW, btnH };
		const Wui::WuiRect btn1 { innerX + btnW + gap, rowY, btnW, btnH };
		const Wui::WuiRect btn2 { innerX + (btnW + gap) * 2.0f, rowY, btnW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.destructible.preset.glass"), btn0,
			Wui::Tr("panel.properties.destructible.preset.glass", "Brittle Glass"), theme))
		{
			comp.DamageThreshold = 8.0f; comp.ExplosionImpulse = 4.5f; comp.ChunkCount = 16;
			comp.ChunkMassScale = 0.7f; comp.FractureRadius = 1.2f; comp.DebrisLifetime = 8.0f;
			markDestructPreset();
		}
		Wui::Tooltip(ctx, btn0, Wui::Tr("panel.properties.destructible.preset.glass.tip",
			"Preset: Brittle Glass (Low threshold 8, 16 fine shards, moderate blast impulse)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.destructible.preset.stone"), btn1,
			Wui::Tr("panel.properties.destructible.preset.stone", "Stone Block"), theme))
		{
			comp.DamageThreshold = 45.0f; comp.ExplosionImpulse = 7.5f; comp.ChunkCount = 10;
			comp.ChunkMassScale = 1.0f; comp.FractureRadius = 1.6f; comp.DebrisLifetime = 12.0f;
			markDestructPreset();
		}
		Wui::Tooltip(ctx, btn1, Wui::Tr("panel.properties.destructible.preset.stone.tip",
			"Preset: Heavy Stone Block (Threshold 45, 10 medium chunks, 7.5 impulse)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.destructible.preset.crate"), btn2,
			Wui::Tr("panel.properties.destructible.preset.crate", "Reinforced"), theme))
		{
			comp.DamageThreshold = 80.0f; comp.ExplosionImpulse = 10.0f; comp.ChunkCount = 8;
			comp.ChunkMassScale = 1.1f; comp.FractureRadius = 1.8f; comp.DebrisLifetime = 15.0f;
			markDestructPreset();
		}
		Wui::Tooltip(ctx, btn2, Wui::Tr("panel.properties.destructible.preset.crate.tip",
			"Preset: Reinforced Crate/Wall (High threshold 80, 8 heavy chunks, strong radial blast)."));

		rowY += btnH + gap;
		const float actW = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect act0 { innerX, rowY, actW, btnH };
		const Wui::WuiRect act1 { innerX + actW + gap, rowY, actW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.destructible.action.fracture"), act0,
			Wui::Tr("panel.properties.destructible.action.fracture", "Trigger Fracture"), theme))
		{
			Scene* targetScene = entity.IsValid() ? entity.GetScene() : nullptr;
			if (targetScene && targetScene->IsPhysics3DRunning() && targetScene->GetPhysics3DWorld())
			{
				const glm::vec3 impactPos = entity.HasComponent<TransformComponent>()
					? entity.GetComponent<TransformComponent>().Location : glm::vec3(0.0f);
				const float impulse = std::max(comp.DamageThreshold * 1.5f, 10.0f);
				if (targetScene->GetPhysics3DWorld()->TriggerFracture(
					static_cast<entt::entity>(entity), impactPos, glm::vec3(0.0f, 1.0f, 0.0f), impulse))
				{
					host.Notify(Wui::Tr("panel.properties.destructible.notify.shattered",
						"Fracture triggered - spawned physical debris chunks."));
				}
				else
				{
					host.Notify(Wui::Tr("panel.properties.destructible.notify.already",
						"Entity already fractured or missing active 3D rigid body."));
				}
			}
			else
			{
				comp.AccumulatedDamage = comp.DamageThreshold;
				if (changedFields)
					changedFields->push_back("AccumulatedDamage");
				if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
				host.Notify(Wui::Tr("panel.properties.destructible.notify.primed",
					"Damage primed at threshold - enter Play mode to fracture into debris."));
			}
		}
		Wui::Tooltip(ctx, act0, Wui::Tr("panel.properties.destructible.action.fracture.tip",
			"Immediately shatter this body via Physics3DWorld::TriggerFracture during Play, or prime damage to threshold in Edit mode."));

		if (Wui::Button(ctx, Wui::HashId("inspect.destructible.action.reset"), act1,
			Wui::Tr("panel.properties.destructible.action.reset", "Reset Intact"), theme))
		{
			comp.AccumulatedDamage = 0.0f; comp.IsFractured = 0; comp.SpawnedDebrisCount = 0;
			comp.LastImpactNormal = glm::vec3(0.0f, 1.0f, 0.0f);
			if (changedFields)
			{
				changedFields->push_back("AccumulatedDamage");
				changedFields->push_back("IsFractured");
				changedFields->push_back("SpawnedDebrisCount");
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, act1, Wui::Tr("panel.properties.destructible.action.reset.tip",
			"Clear accumulated damage and reset fracture telemetry back to Intact."));

		return cardH + gap * 3.0f;
	}

	static float DrawJointInspectorCard(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		JointComponent& comp,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float btnH = theme.ControlHeight;
		const float cardH = 116.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		std::string kindName = Wui::Tr("panel.properties.physics_summary.fixed", "Fixed");
		switch (comp.Type)
		{
		case JointComponent::JointKind::Distance: kindName = Wui::Tr("panel.properties.physics_summary.distance", "Distance"); break;
		case JointComponent::JointKind::Hinge: kindName = Wui::Tr("panel.properties.physics_summary.hinge", "Hinge"); break;
		case JointComponent::JointKind::Slider: kindName = Wui::Tr("panel.properties.physics_summary.slider", "Slider"); break;
		case JointComponent::JointKind::Cone: kindName = Wui::Tr("panel.properties.physics_summary.cone", "Cone"); break;
		case JointComponent::JointKind::SwingTwist: kindName = Wui::Tr("panel.properties.physics_summary.swingtwist", "SwingTwist"); break;
		case JointComponent::JointKind::SixDOF: kindName = Wui::Tr("panel.properties.physics_summary.sixdof", "SixDOF"); break;
		default: break;
		}
		std::string linkState = (comp.Connected != entt::null) ? Wui::Tr("panel.properties.physics_summary.linked", "Linked") : Wui::Tr("panel.properties.physics_summary.world_anchor", "World Anchor");
		const auto telemetryBuf = Wui::TrFormat("panel.properties.joint.telemetry",
			"{kind} | {link} | Motor: {motor} (v={speed}, F={force})",
			{ { "kind", kindName }, { "link", linkState }, { "motor", comp.EnableMotor
				? Wui::Tr("panel.properties.joint.on", "On") : Wui::Tr("panel.properties.joint.off", "Off") },
			  { "speed", FormatFloatText(comp.MotorTargetVelocity, 1) }, { "force", FormatFloatText(comp.MotorMaxForce, 0) } });

		float innerX = 0.0f, innerW = 0.0f, rowY = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, theme.Accent,
			Wui::Tr("panel.properties.joint.badge", "3D PHYSICS CONSTRAINT"),
			Wui::Tr("panel.properties.joint.badge.tip",
				"Jolt 3D constraint supporting Fixed, Distance, Hinge, Slider, Cone, SwingTwist, and SixDOF with optional powered motor drive."),
			telemetryBuf,
			Wui::Tr("panel.properties.joint.telemetry.tip",
				"Live constraint summary: joint type, connected anchor target, motor drive status, target speed, and max force/torque."),
			theme, innerX, innerW, rowY);

		const float btnW = std::max(36.0f, (innerW - gap * 2.0f) / 3.0f);
		const Wui::WuiRect btn0 { innerX, rowY, btnW, btnH };
		const Wui::WuiRect btn1 { innerX + btnW + gap, rowY, btnW, btnH };
		const Wui::WuiRect btn2 { innerX + (btnW + gap) * 2.0f, rowY, btnW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.joint.preset.hinge_motor"), btn0,
			Wui::Tr("panel.properties.joint.preset.hinge_motor", "Motor Hinge"), theme))
		{
			comp.Type = JointComponent::JointKind::Hinge; comp.Axis = glm::vec3(0.0f, 1.0f, 0.0f);
			comp.EnableMotor = true; comp.MotorTargetVelocity = 3.14159f; comp.MotorMaxForce = 250.0f;
			if (changedFields)
				for (const char* fieldName : { "Type", "Axis", "EnableMotor", "MotorTargetVelocity", "MotorMaxForce" })
					changedFields->push_back(fieldName);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, btn0, Wui::Tr("panel.properties.joint.preset.hinge_motor.tip",
			"Preset: Powered Hinge rotating around Y axis at pi rad/s (250 N*m max torque)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.joint.preset.slider"), btn1,
			Wui::Tr("panel.properties.joint.preset.slider", "Linear Piston"), theme))
		{
			comp.Type = JointComponent::JointKind::Slider; comp.Axis = glm::vec3(1.0f, 0.0f, 0.0f);
			comp.MinDistance = -1.5f; comp.MaxDistance = 1.5f;
			comp.EnableMotor = true; comp.MotorTargetVelocity = 2.0f; comp.MotorMaxForce = 500.0f;
			if (changedFields)
				for (const char* fieldName : { "Type", "Axis", "MinDistance", "MaxDistance", "EnableMotor", "MotorTargetVelocity", "MotorMaxForce" })
					changedFields->push_back(fieldName);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, btn1, Wui::Tr("panel.properties.joint.preset.slider.tip",
			"Preset: Motorized Slider Piston along X [-1.5m .. +1.5m] at 2.0 m/s (500 N max force)."));

		if (Wui::Button(ctx, Wui::HashId("inspect.joint.preset.swingtwist"), btn2,
			Wui::Tr("panel.properties.joint.preset.swingtwist", "SwingTwist"), theme))
		{
			comp.Type = JointComponent::JointKind::SwingTwist; comp.Axis = glm::vec3(0.0f, -1.0f, 0.0f);
			comp.MinDistance = 45.0f; comp.MaxDistance = 30.0f; comp.EnableMotor = false;
			if (changedFields)
				for (const char* fieldName : { "Type", "Axis", "MinDistance", "MaxDistance", "EnableMotor" })
					changedFields->push_back(fieldName);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, btn2, Wui::Tr("panel.properties.joint.preset.swingtwist.tip",
			"Preset: Anatomical SwingTwist Joint (45 deg swing cone, 30 deg twist half-angle)."));

		rowY += btnH + gap;
		const float actW = std::max(48.0f, (innerW - gap) * 0.5f);
		const Wui::WuiRect act0 { innerX, rowY, actW, btnH };
		const Wui::WuiRect act1 { innerX + actW + gap, rowY, actW, btnH };

		if (Wui::Button(ctx, Wui::HashId("inspect.joint.action.toggle_motor"), act0,
			comp.EnableMotor
				? Wui::Tr("panel.properties.joint.action.motor_off", "Disable Motor")
				: Wui::Tr("panel.properties.joint.action.motor_on", "Enable Motor"), theme))
		{
			comp.EnableMotor = !comp.EnableMotor;
			if (changedFields)
				changedFields->push_back("EnableMotor");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, act0, Wui::Tr("panel.properties.joint.action.toggle_motor.tip",
			"Toggle powered motor drive (EnableMotor) on this joint."));

		if (Wui::Button(ctx, Wui::HashId("inspect.joint.action.reverse_motor"), act1,
			Wui::Tr("panel.properties.joint.action.reverse_motor", "Reverse Velocity"), theme))
		{
			comp.MotorTargetVelocity = -comp.MotorTargetVelocity;
			if (changedFields)
				changedFields->push_back("MotorTargetVelocity");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, act1, Wui::Tr("panel.properties.joint.action.reverse_motor.tip",
			"Invert MotorTargetVelocity direction for bidirectional motor actuation."));

		return cardH + gap * 3.0f;
	}

	static float DrawMeshletInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)entity;
		(void)schema;
		auto* comp = static_cast<MeshletComponent*>(instance);
		if (!comp) return 0.0f;

		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const bool writable = !host.IsReadOnlyMode();
		const float cardH = pad * 2.0f + 48.0f;
		const Wui::WuiRect cardRect { rect.X + pad, rect.Y + gap, std::max(140.0f, rect.W - pad * 2.0f), cardH };

		const std::string clusterSummary = Wui::TrFormat("panel.properties.meshlet.clusters",
			"Clusters: {total}  (Visible: {vis} | Culled: {culled})",
			{
				{ "total", std::to_string(comp->ClusterCount) },
				{ "vis", std::to_string(comp->VisibleClusterCount) },
				{ "culled", std::to_string(comp->CulledClusterCount) }
			});
		const std::string geomSummary = Wui::TrFormat("panel.properties.meshlet.geometry",
			"Vertices: {verts}  |  Triangles: {tris}",
			{
				{ "verts", std::to_string(comp->VertexCount) },
				{ "tris", std::to_string(comp->TriangleCount) }
			});
		const std::string pipeLabel = comp->UseGpuCulling
			? (comp->UseHiZOcclusion
				? Wui::Tr("panel.properties.meshlet.pipe_gpu_hiz", "GPU Compute + Hi-Z Occlusion Culling")
				: Wui::Tr("panel.properties.meshlet.pipe_gpu", "GPU Compute + Frustum/Cone"))
			: Wui::Tr("panel.properties.meshlet.pipe_cpu", "CPU Frustum/Cone");
		const std::string pipeTelemetry = Wui::TrFormat("panel.properties.meshlet.pipeline",
			"Pipeline: {mode}", { { "mode", pipeLabel } });

		const Wui::WuiColor accent = comp->Enabled
			? (comp->UseGpuCulling ? theme.Success : theme.Accent)
			: theme.BorderStrong;
		float innerX = 0.0f, innerW = 0.0f, cardY = 0.0f;
		BeginPhysicsInspectorCard(ctx, cardRect, accent,
			Wui::Tr("panel.properties.meshlet.badge", "GPU-DRIVEN MESHLET"),
			Wui::Tr("panel.properties.meshlet.badge.tip",
				"GPU-driven hardware Meshlet cluster partitioning, frustum/normal-cone culling, 5-mip Hi-Z occlusion culling, and DrawIndexedIndirect rendering."),
			clusterSummary,
			Wui::Tr("panel.properties.meshlet.telemetry.tip",
				"Live read-only telemetry: compiled Meshlet cluster count, surviving visible clusters, and GPU/Hi-Z culled clusters."),
			theme, innerX, innerW, cardY);
		(void)innerX;
		(void)innerW;
		(void)cardY;

		float curY = cardRect.Y + cardRect.H + gap;
		const auto nextRowRect = [&]() -> Wui::WuiRect
		{
			const Wui::WuiRect r { rect.X, curY, rect.W, kRowHeight };
			curY += kRowHeight;
			return r;
		};

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "Enabled",
			Wui::Tr("panel.properties.meshlet.enabled", "Enable Meshlet Pipeline"),
			Wui::Tr("panel.properties.meshlet.enabled.tip",
				"Enable or disable GPU Meshlet cluster partitioning and indirect culling/rendering. Default: on."),
			comp->Enabled, writable, changedFields);

		DrawInspectorIntRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "MaxVertices",
			Wui::Tr("panel.properties.meshlet.max_vertices", "Max Vertices / Cluster"),
			Wui::Tr("panel.properties.meshlet.max_vertices.tip",
				"Maximum vertex budget per hardware Meshlet cluster [8..64]. Default: 64."),
			comp->MaxVertices, 8, 64, writable, changedFields);

		DrawInspectorIntRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "MaxTriangles",
			Wui::Tr("panel.properties.meshlet.max_triangles", "Max Triangles / Cluster"),
			Wui::Tr("panel.properties.meshlet.max_triangles.tip",
				"Maximum triangle budget per hardware Meshlet cluster [4..126]. Default: 126."),
			comp->MaxTriangles, 4, 126, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "ShowClusters",
			Wui::Tr("panel.properties.meshlet.show_clusters", "Cluster Pseudocolors"),
			Wui::Tr("panel.properties.meshlet.show_clusters.tip",
				"Render distinct per-cluster wireframe and pseudocolor overlays in the viewport. Default: on."),
			comp->ShowClusters, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "ShowNormalCones",
			Wui::Tr("panel.properties.meshlet.show_cones", "Normal Cones"),
			Wui::Tr("panel.properties.meshlet.show_cones.tip",
				"Render backface-culling normal cone direction vectors for each Meshlet cluster in the viewport. Default: on."),
			comp->ShowNormalCones, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "ShowBoundingSpheres",
			Wui::Tr("panel.properties.meshlet.show_spheres", "Bounding Spheres"),
			Wui::Tr("panel.properties.meshlet.show_spheres.tip",
				"Render hardware culling bounding spheres for each Meshlet cluster in the viewport. Default: off."),
			comp->ShowBoundingSpheres, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "UseGpuCulling",
			Wui::Tr("panel.properties.meshlet.gpu_cull", "GPU Compute Culling"),
			Wui::Tr("panel.properties.meshlet.gpu_cull.tip",
				"Dispatch MeshletCull.slang compute shader for frustum and backface-cone cluster culling on GPU. Default: on."),
			comp->UseGpuCulling, writable, changedFields);

		DrawInspectorToggleRow(host, ctx, nextRowRect(), visibleRect, "inspect.meshlet", "UseHiZOcclusion",
			Wui::Tr("panel.properties.meshlet.hiz_cull", "Hi-Z Occlusion Culling"),
			Wui::Tr("panel.properties.meshlet.hiz_cull.tip",
				"Enable 5-mip Hi-Z hierarchical depth pyramid screen-space occlusion culling in the GPU Meshlet compute pass. Default: on."),
			comp->UseHiZOcclusion, writable, changedFields);

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.meshlet", "ClusterCount",
			Wui::Tr("panel.properties.meshlet.ro_clusters", "Cluster Stats"),
			clusterSummary,
			Wui::Tr("panel.properties.meshlet.ro_clusters.tip",
				"Live read-only telemetry: total compiled Meshlet clusters, visible clusters, and culled clusters."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.meshlet", "Geometry",
			Wui::Tr("panel.properties.meshlet.ro_geometry", "Geometry"),
			geomSummary,
			Wui::Tr("panel.properties.meshlet.ro_geometry.tip",
				"Live read-only telemetry: total mesh vertex and triangle counts partitioned into Meshlets."));

		DrawInspectorReadOnlyRow(host, ctx, nextRowRect(), "inspect.meshlet", "Pipeline",
			Wui::Tr("panel.properties.meshlet.ro_pipeline", "Culling Pipeline"),
			pipeTelemetry,
			Wui::Tr("panel.properties.meshlet.ro_pipeline.tip",
				"Live read-only telemetry: active GPU or CPU Meshlet culling and indirect draw pipeline stage."));

		return (curY - rect.Y) + gap;
	}


		static float DrawBiomePCGInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		(void)schema;
		(void)visibleRect;
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<BiomePCGComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		const Wui::WuiRect badgeRect { startX, curY, 210.0f, 18.0f };
		const Wui::WuiColor badgeBg { 0.35f, 0.30f, 0.08f, 0.35f };
		const Wui::WuiColor badgeBorder { 0.95f, 0.80f, 0.20f, 0.90f };
		Wui::Badge(ctx, badgeRect, Wui::Tr("panel.properties.pcg.title", "BIOME PCG GENERATOR"), badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		curY += 24.0f;

		const Wui::WuiRect openBtnRect { startX, curY, contentW, 26.0f };
		auto openTheme = theme;
		openTheme.ButtonBg = Wui::WuiColor{ 0.35f, 0.28f, 0.08f, 0.85f };
		openTheme.Text = Wui::WuiColor{ 0.95f, 0.85f, 0.30f, 1.0f };
		openTheme.Border = Wui::WuiColor{ 0.95f, 0.78f, 0.20f, 0.90f };
		if (Wui::Button(ctx, Wui::HashId("inspect.pcg.btn_open_workbench"), openBtnRect,
			Wui::Tr("panel.properties.pcg.open_editor", "Open PCG Editor"), openTheme))
		{
			host.OpenPcgEditorForEntity(entity, comp->RuleAsset.HasPath() ? StringPool::Get().PathOf(comp->RuleAsset.Path) : "");
		}
		Wui::Tooltip(ctx, openBtnRect, Wui::Tr("panel.properties.pcg.open.tip", "Open PCG graph"));
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.pcg.asset", "PCG (.wpcggraph):"), theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;

		DrawAssetMember(host, ctx, { startX, curY, std::max(0.0f, contentW - 92.0f), 24.0f }, entity, *comp,
			&BiomePCGComponent::RuleAsset, "RuleAsset", "inspect.pcg.rule_combo",
			Wui::Tr("panel.properties.pcg.graph", "PCG graph"), ".wpcggraph|.wpcg",
			Wui::Tr("panel.properties.pcg.graph.tip", "Choose a project rule graph or clear to use a blank graph."), changedFields, false);

		if (Wui::ButtonEx(ctx, Wui::HashId("inspect.pcg.btn_new_asset"),
			{ startX + contentW - 88.0f, curY, 88.0f, 24.0f }, Wui::Tr("panel.properties.pcg.new", "New asset"),
			theme, !host.IsReadOnlyMode(), false, Wui::Tr("panel.properties.pcg.new.tip", "Create and bind a project rule graph.")))
		{
			std::string newPath = "pcg/custom_rules.wpcggraph";
			std::error_code dirEc;
			for (size_t n = 2; std::filesystem::exists(Paths::AssetRoot() / newPath, dirEc) && !dirEc; ++n)
				newPath = "pcg/custom_rules_" + std::to_string(n) + ".wpcggraph";
			const auto fullPath = Paths::AssetRoot() / newPath;
			if (!dirEc) std::filesystem::create_directories(fullPath.parent_path(), dirEc);
			PCGGraphAsset newAsset;
			newAsset.Name = "CustomRules";
			newAsset.RuleGraph = PCGRuleGraphDesc::CreateBlank();
			if (!dirEc && newAsset.SaveToFile(fullPath.string()))
			{
				PCGGraphAsset::ClearCache();
				SetAssetMember(host, entity, *comp, &BiomePCGComponent::RuleAsset,
					AssetRef::FromPath(newPath), "RuleAsset", changedFields);
				host.RefreshAssetCatalog(newPath);
			}
			else host.Notify(Wui::Tr("panel.properties.pcg.create_error", "Could not create the project rule graph."));
		}
		curY += 28.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;
		Wui::LiteralLabel(ctx, { startX, curY, contentW, 20.0f },
			Wui::Tr("panel.properties.pcg.bounds", "Spatial generation range and sampling density:"), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;

		const auto radiusLabel = Wui::Tr("panel.properties.pcg.radius", "Radius m:");
		const auto heightLabel = Wui::Tr("panel.properties.pcg.height", "Height m:");
		const auto densityLabel = Wui::Tr("panel.properties.pcg.density", "Density:");
		const auto clearanceLabel = Wui::Tr("panel.properties.pcg.clearance", "Road clearance (m):");
		const float widestLabel = std::max({ ctx.MeasureTextWidth(radiusLabel, theme.FontSizeSmall),
			ctx.MeasureTextWidth(heightLabel, theme.FontSizeSmall), ctx.MeasureTextWidth(densityLabel, theme.FontSizeSmall),
			ctx.MeasureTextWidth(clearanceLabel, theme.FontSizeSmall) }) + theme.Pad;
		const bool stackFields = halfW < widestLabel + 80.0f;
		const float columnW = stackFields ? contentW : halfW;
		const float labelW = std::min(widestLabel, std::max(0.0f, columnW * 0.55f));
		const float fieldW = std::max(0.0f, columnW - labelW);
		const float secondX = stackFields ? startX : startX + halfW + theme.PadSmall;

		Wui::LiteralLabel(ctx, { startX, curY, labelW - theme.PadSmall, 24.0f }, radiusLabel, theme.TextMuted, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.pcg.radius"),
			{ startX + labelW, curY, fieldW, 24.0f }, comp->BoundsRadius, 1.0f, 1.0f, 2000.0f, theme))
		{
			comp->BoundsRadius = std::clamp(comp->BoundsRadius, 1.0f, 2000.0f);
			if (changedFields) changedFields->push_back("BoundsRadius");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}

		if (stackFields) curY += 28.0f;
		Wui::LiteralLabel(ctx, { secondX, curY, labelW - theme.PadSmall, 24.0f }, heightLabel, theme.TextMuted, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.pcg.height"),
			{ secondX + labelW, curY, fieldW, 24.0f }, comp->BoundsHeight, 1.0f, 1.0f, 1000.0f, theme))
		{
			comp->BoundsHeight = std::clamp(comp->BoundsHeight, 1.0f, 1000.0f);
			if (changedFields) changedFields->push_back("BoundsHeight");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 28.0f;

		Wui::LiteralLabel(ctx, { startX, curY, labelW - theme.PadSmall, 24.0f }, densityLabel, theme.TextMuted, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.pcg.density"),
			{ startX + labelW, curY, fieldW, 24.0f }, comp->DensityMultiplier, 0.05f, 0.05f, 10.0f, theme))
		{
			comp->DensityMultiplier = std::clamp(comp->DensityMultiplier, 0.05f, 10.0f);
			if (changedFields) changedFields->push_back("DensityMultiplier");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}

		if (stackFields) curY += 28.0f;
		Wui::LiteralLabel(ctx, { secondX, curY, labelW - theme.PadSmall, 24.0f }, clearanceLabel, theme.TextMuted, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.pcg.clearance"),
			{ secondX + labelW, curY, fieldW, 24.0f }, comp->ClearanceMargin, 0.5f, 0.0f, 50.0f, theme))
		{
			comp->ClearanceMargin = std::clamp(comp->ClearanceMargin, 0.0f, 50.0f);
			if (changedFields) changedFields->push_back("ClearanceMargin");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 28.0f;

		const auto randomSeed = Wui::Tr("panel.properties.pcg.random_seed", "Random seed");
		const float seedLabelW = std::min(std::max(0.0f, contentW * 0.32f), 88.0f);
		Wui::LiteralLabel(ctx, { startX, curY, seedLabelW - theme.PadSmall, 24.0f },
			Wui::Tr("panel.properties.pcg.seed", "Seed:"), theme.TextMuted, theme.FontSizeSmall);
		const float randomW = std::min(contentW * 0.40f, ctx.MeasureTextWidth(randomSeed, theme.FontSizeTitle) + 16.0f);
		int64_t seedVal = static_cast<int64_t>(comp->Seed);
		if (Wui::DragInt(ctx, Wui::HashId("inspect.pcg.seed"),
			{ startX + seedLabelW, curY, std::max(0.0f, contentW - seedLabelW - randomW - 4.0f), 22.0f }, seedVal, 0, 9999999, theme))
		{
			comp->Seed = static_cast<uint32_t>(seedVal);
			if (changedFields) changedFields->push_back("Seed");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (Wui::Button(ctx, Wui::HashId("inspect.pcg.btn_rand_seed"), { startX + contentW - randomW, curY, randomW, 22.0f }, randomSeed, theme))
		{
			comp->Seed = static_cast<uint32_t>(rand() % 900000 + 10000);
			if (changedFields) changedFields->push_back("Seed");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 26.0f;

		const auto playLabel = Wui::Tr("panel.properties.pcg.play", "Generate on Play");
		const auto wireLabel = Wui::Tr("panel.properties.pcg.wire", "Live viewport wireframe");
		const bool stackFlags = std::max(ctx.MeasureTextWidth(playLabel, theme.FontSizeTitle),
			ctx.MeasureTextWidth(wireLabel, theme.FontSizeTitle)) + 28.0f > halfW;
		bool genOnPlay = comp->GenerateOnPlay != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.pcg.gen_on_play"),
			{ startX, curY, stackFlags ? contentW : halfW, 20.0f }, playLabel, genOnPlay, theme))
		{
			comp->GenerateOnPlay = genOnPlay ? 1 : 0;
			if (changedFields) changedFields->push_back("GenerateOnPlay");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		if (stackFlags) curY += 24.0f;
		bool livePreview = comp->LivePreview != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.pcg.live_preview"),
			{ stackFlags ? startX : startX + halfW + theme.PadSmall, curY, stackFlags ? contentW : halfW, 20.0f }, wireLabel, livePreview, theme))
		{
			comp->LivePreview = livePreview ? 1 : 0;
			if (changedFields) changedFields->push_back("LivePreview");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 24.0f;

		bool autoDeform = comp->AutoDeformTerrain != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.pcg.autodeform"),
			{ startX, curY, contentW, 20.0f }, Wui::Tr("panel.properties.pcg.deform", "Auto Deform Along Splines"), autoDeform, theme))
		{
			comp->AutoDeformTerrain = autoDeform ? 1 : 0;
			if (changedFields) changedFields->push_back("AutoDeformTerrain");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 28.0f;

		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const auto openScatter = [&](bool preview) {
			host.OpenPcgEditorForEntity(entity);
			if (auto* panel = host.GetPcgEditorPanel())
				panel->ShowScatterTab(preview);
		};
		if (Wui::Button(ctx, Wui::HashId("inspect.pcg.btn_generate"), { startX, curY, contentW, 24.0f },
			Wui::Tr("panel.properties.pcg.solve_preview", "1. Solve & Preview Points"), theme))
			openScatter(true);
		curY += 28.0f;
		if (Wui::Button(ctx, Wui::HashId("inspect.pcg.btn_bake_instances"), { startX, curY, contentW, 24.0f },
			zh ? "2. 选择目标植被层与烘焙方式…" : "2. Choose target layer and bake mode…", theme))
			openScatter(false);
		curY += 28.0f;

		if (Wui::Button(ctx, Wui::HashId("inspect.pcg.btn_deform_spline"),
			{ startX, curY, contentW, 24.0f }, Wui::Tr("panel.properties.pcg.flatten", "Automatically flatten and slope the terrain along the spline road"), theme))
		{
			Scene* scene = entity.GetScene();
			if (scene)
			{
				std::shared_ptr<TerrainData> terrainData;
				glm::mat4 terrainWorld(1.0f);
				for (auto [h, tc] : scene->GetRegistry().view<TerrainComponent>().each())
				{
					Entity te(scene, h);
					if (te.HasComponent<TransformComponent>())
						terrainWorld = te.GetComponent<TransformComponent>().GetLocalMatrix();
					if (te.HasComponent<WorldTransformComponent>())
						terrainWorld = te.GetComponent<WorldTransformComponent>().Matrix;
					terrainData = TerrainRenderer::GetOrCreateTerrainData(tc.TerrainAsset, tc.CellSize, tc.HeightScale);
					if (terrainData) break;
				}

				if (terrainData)
				{
					for (auto [sh, splineComp] : scene->GetRegistry().view<SplineComponent>().each())
					{
						Spline3D spline;
						std::vector<glm::vec3> knots;
						const auto& children = Hierarchy::ChildrenOf(scene->GetRegistry(), sh);
						for (entt::entity ch : children)
						{
							if (const auto* kxf = scene->GetRegistry().try_get<TransformComponent>(ch))
								knots.push_back(kxf->Location);
						}
						if (knots.size() >= 2)
						{
							for (const auto& k : knots) spline.AddPoint(k);
							spline.SetClosedLoop(splineComp.ClosedLoop != 0);
							spline.UpdateTangents();
							PCGBiomeGenerator::DeformTerrainAlongSpline(*terrainData, spline, 6.0f, 0.5f, 4.0f, terrainWorld);
						}
					}
				}
			}
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 28.0f;

		const Wui::WuiRect cardRect { startX, curY, contentW, 58.0f };
		Wui::PanelBackground(ctx, cardRect, Wui::WuiColor{ 0.08f, 0.12f, 0.16f, 0.85f }, 4.0f);
		Wui::HighlightOutline(ctx, cardRect, Wui::WuiColor{ 0.85f, 0.70f, 0.20f, 0.45f }, 4.0f, 1.0f);

		const auto* workbench = host.GetPcgEditorPanel();
		const auto* preview = workbench ? workbench->PreviewFor(entity) : nullptr;
		const auto line1 = preview
			? Wui::TrFormat("panel.properties.pcg.preview_count", "Preview points: {count}",
				{ { "count", std::to_string(preview->size()) } })
			: Wui::Tr("panel.properties.pcg.pending", "No point preview yet. Use the preview button above.");
		const auto line2 = Wui::TrFormat("panel.properties.pcg.summary", "Radius: {radius} m | Height: {height} m | Seed: {seed}",
			{ { "radius", FormatFloatText(comp->BoundsRadius, 1) }, { "height", FormatFloatText(comp->BoundsHeight, 1) },
			  { "seed", std::to_string(comp->Seed) } });
		Wui::LiteralLabel(ctx, { startX + 8.0f, curY + 4.0f, contentW - 16.0f, 24.0f }, line1, theme.Text, theme.FontSizeSmall);
		Wui::LiteralLabel(ctx, { startX + 8.0f, curY + 28.0f, contentW - 16.0f, 24.0f }, line2, theme.TextMuted, theme.FontSizeSmall);
		curY += 66.0f;

		return curY - rect.Y;
	}

void LoadEQSPreset(uint8_t mode, EQSPreviewState& state)
	{
		state.QueryMode = mode;
		state.PipelineTests.clear();
		if (mode == 1) // Flank
		{
			state.GeneratorMode = 1;
			state.QueryRadius = 15.0f;
			state.GridSpacing = 2.0f;
			state.OcclusionWeight = 1.5f;
			state.WallProximityWeight = 0.5f;
			state.OptimalDistance = 8.0f;
			state.ElevationWeight = 0.3f;
			state.PipelineTests.push_back({ 1, 1, 1, 1.5f, 0.0f, "Trace LOS", 2 });
			state.PipelineTests.push_back({ 2, 1, 2, 2.0f, 90.0f, "Dot Angle", 0 });
			state.PipelineTests.push_back({ 0, 1, 2, 0.8f, 8.0f, "Distance", 0 });
		}
		else if (mode == 2) // Retreat
		{
			state.GeneratorMode = 0;
			state.QueryRadius = 25.0f;
			state.GridSpacing = 2.5f;
			state.OcclusionWeight = 2.0f;
			state.WallProximityWeight = 0.2f;
			state.OptimalDistance = 25.0f;
			state.ElevationWeight = 0.2f;
			state.PipelineTests.push_back({ 1, 1, 0, 2.0f, 1.0f, "Trace LOS", 2 });
			state.PipelineTests.push_back({ 0, 1, 1, 1.5f, 0.0f, "Distance", 0 });
		}
		else if (mode == 3) // Sniper
		{
			state.GeneratorMode = 0;
			state.QueryRadius = 30.0f;
			state.GridSpacing = 2.5f;
			state.OcclusionWeight = 2.0f;
			state.WallProximityWeight = 0.8f;
			state.OptimalDistance = 25.0f;
			state.ElevationWeight = 2.0f;
			state.PipelineTests.push_back({ 4, 1, 0, 2.0f, 5.0f, "Height", 0 });
			state.PipelineTests.push_back({ 1, 1, 1, 2.0f, 0.0f, "Trace LOS", 2 });
			state.PipelineTests.push_back({ 0, 1, 0, 1.2f, 25.0f, "Distance", 0 });
			state.PipelineTests.push_back({ 3, 0, 2, 0.8f, 0.85f, "Wall Proximity", 0 });
		}
		else // 0: Cover
		{
			state.GeneratorMode = 0;
			state.QueryRadius = 20.0f;
			state.GridSpacing = 2.0f;
			state.OcclusionWeight = 1.8f;
			state.WallProximityWeight = 1.2f;
			state.OptimalDistance = 8.0f;
			state.ElevationWeight = 0.3f;
			state.PipelineTests.push_back({ 5, 0, 0, 1.0f, 0.0f, "Overlap Guard", 1 });
			state.PipelineTests.push_back({ 1, 1, 0, 1.8f, 1.0f, "Trace LOS", 2 });
			state.PipelineTests.push_back({ 3, 0, 2, 1.2f, 0.85f, "Wall Proximity", 0 });
			state.PipelineTests.push_back({ 0, 0, 1, 0.7f, 0.0f, "Distance", 0 });
			state.PipelineTests.push_back({ 4, 1, 0, 0.3f, 0.0f, "Height", 0 });
		}
	}

	bool ExecuteEQSPipeline(
		Scene* scene,
		Entity entity,
		EQSPreviewState& state)
	{
		const float queryRadius = state.QueryRadius > 0.0f ? state.QueryRadius : 20.0f;
		const float gridSpacing = state.GridSpacing > 0.0f ? state.GridSpacing : 2.0f;
		const uint32_t threatEntityHint = state.ThreatEntityHint;

		const glm::vec3 querierPos = entity.IsValid() && entity.HasComponent<TransformComponent>()
			? entity.GetComponent<TransformComponent>().Location
			: (glm::length(state.QuerierPos) > 0.001f ? state.QuerierPos : glm::vec3(0.0f));

		uint32_t resolvedThreatRaw = 0;
		glm::vec3 threatPos(0.0f);
		if (!scene || !EQSCoverSystem::ResolveSceneThreatPosition(*scene, static_cast<uint32_t>(entity), threatEntityHint, querierPos, threatPos, &resolvedThreatRaw))
		{
			threatPos = (state.TargetEntity == static_cast<entt::entity>(entity) && state.Evaluated)
				? state.ThreatPos : (querierPos + glm::vec3(15.0f, 2.0f, 15.0f));
		}
		state.ThreatPos = threatPos;

		std::vector<CoverBox> obstacles;
		if (scene)
		{
			EQSCoverSystem::GatherSceneObstacles(*scene, static_cast<uint32_t>(entity), resolvedThreatRaw, obstacles);
		}

		std::shared_ptr<TerrainData> terrainData;
		glm::mat4 terrainWorld(1.0f);
		if (scene)
		{
			for (auto [h, tc] : static_cast<const Scene&>(*scene).GetRegistry().view<TerrainComponent>().each())
			{
				Entity te(scene, h);
				if (te.HasComponent<TransformComponent>())
					terrainWorld = te.GetComponent<TransformComponent>().GetLocalMatrix();
				if (te.HasComponent<WorldTransformComponent>())
					terrainWorld = te.GetComponent<WorldTransformComponent>().Matrix;
				terrainData = TerrainRenderer::GetOrCreateTerrainData(tc.TerrainAsset, tc.CellSize, tc.HeightScale);
				if (terrainData) break;
			}
		}

		EQS::EQSQueryContext ctx;
		ctx.QuerierPos = querierPos;
		ctx.QuerierEntityRaw = static_cast<uint32_t>(entity);
		ctx.ThreatPos = threatPos;
		ctx.ThreatEntityHint = threatEntityHint;
		ctx.QueryRadius = std::max(1.0f, queryRadius);
		ctx.GridSpacing = std::clamp(gridSpacing, 0.2f, 10.0f);
		ctx.ScenePtr = scene;
		ctx.Terrain = terrainData.get();
		ctx.TerrainWorldTransform = terrainWorld;
		ctx.Obstacles = obstacles;

		EQS::EQSAsset preview;
		WriteQueryPreview(state, preview);
		const auto query = preview.BuildQuery(resolvedThreatRaw);
		EQS::EQSQueryResult result;
		auto t0 = std::chrono::high_resolution_clock::now();
		const bool found = query ? query->Execute(ctx, result) : false;
		auto t1 = std::chrono::high_resolution_clock::now();
		state.ExecutionTimeMs = std::chrono::duration<float, std::milli>(t1 - t0).count();

		state.TotalSampleCount = result.Items.size();
		state.HardFilteredCount = 0;
		state.QualifiedCount = 0;
		state.Candidates.clear();
		state.MinSampleDistance = state.MaxSampleDistance = 0.0f;

		for (const auto& item : result.Items)
		{
			const auto delta = item.Position - querierPos;
			const float distance = glm::length(glm::vec2(delta.x, delta.z));
			if (state.Candidates.empty() || distance < state.MinSampleDistance) state.MinSampleDistance = distance;
			state.MaxSampleDistance = std::max(state.MaxSampleDistance, distance);
			if (item.FilteredOut)
			{
				state.HardFilteredCount++;
				state.Candidates.push_back({ item.Position, item.TotalScore, false, true, item.TestScores, item.TestRawValues });
			}
			else
			{
				if (item.TotalScore > 0.0f)
					state.QualifiedCount++;
				state.Candidates.push_back({ item.Position, item.TotalScore, true, false, item.TestScores, item.TestRawValues });
			}
		}

		const glm::vec3 bestPos = found ? result.BestPosition : querierPos;
		const float bestScore = found ? result.BestScore : 0.0f;

		state.TargetEntity = static_cast<entt::entity>(entity);
		state.QuerierPos = querierPos;
		state.BestCoverPos = bestPos;
		state.BestScore = bestScore;
		state.Evaluated = found;
		state.SelectedCandidateIdx = -1;
		
		std::stable_sort(state.Candidates.begin(), state.Candidates.end(),
			[](const EQSCandidatePreview& a, const EQSCandidatePreview& b) {
				return a.TotalScore > b.TotalScore;
			});

		if (found)
		{
			char xBuf[24] = {}, yBuf[24] = {}, zBuf[24] = {}, scoreBuf[24] = {};
			std::snprintf(xBuf, sizeof(xBuf), "%.1f", bestPos.x);
			std::snprintf(yBuf, sizeof(yBuf), "%.1f", bestPos.y);
			std::snprintf(zBuf, sizeof(zBuf), "%.1f", bestPos.z);
			std::snprintf(scoreBuf, sizeof(scoreBuf), "%.2f", bestScore);
			state.LastStatus = Wui::TrFormat("panel.properties.eqs.found",
				"Best cover candidate: {samples} samples | pos ({x}, {y}, {z}) | score {score}",
				{
					{ "samples", std::to_string(state.TotalSampleCount) },
					{ "x", xBuf },
					{ "y", yBuf },
					{ "z", zBuf },
					{ "score", scoreBuf }
				});
		}
		else
		{
			state.LastStatus = Wui::TrFormat("panel.properties.eqs.not_found",
				"No valid cover candidate found (total samples: {samples})",
				{ { "samples", std::to_string(state.TotalSampleCount) } });
		}

		return found;
	}


	static float DrawFoliageInteractionInspector(
		PanelHost& host,
		Wui::WuiContext& ctx,
		const Wui::WuiRect& rect,
		Entity entity,
		void* instance,
		const Schema::TypeSchema& schema,
		const Wui::WuiRect& visibleRect,
		std::vector<std::string>* changedFields)
	{
		const Wui::WuiTheme& theme = host.Theme();
		auto* comp = static_cast<FoliageInteractionComponent*>(instance);
		if (!comp)
			return 0.0f;

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		const Wui::WuiRect badgeRect { startX, curY, 230.0f, 18.0f };
		const Wui::WuiColor badgeBg { 0.08f, 0.35f, 0.25f, 0.35f };
		const Wui::WuiColor badgeBorder { 0.20f, 0.90f, 0.65f, 0.90f };
		Wui::Badge(ctx, badgeRect, Wui::Tr("panel.properties.foliage_interaction.title", "FOLIAGE PHYSICAL INTERACTION"), badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		curY += 26.0f;

		const float fieldLabelW = 120.0f;
		const float fieldControlW = contentW - fieldLabelW;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.foliage_interaction.radius", "Radius:"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.foliage.radius"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, comp->PushRadius, 0.1f, 0.2f, 10.0f, theme))
		{
			comp->PushRadius = std::clamp(comp->PushRadius, 0.2f, 10.0f);
			if (changedFields) changedFields->push_back("PushRadius");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + fieldLabelW, curY, fieldControlW, 22.0f }, Wui::Tr("panel.properties.foliage_interaction.radius.tip", "Displacement bend radius (0.2~10.0 m)"));
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.foliage_interaction.strength", "Strength:"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.foliage.strength"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, comp->PushStrength, 0.1f, 0.1f, 5.0f, theme))
		{
			comp->PushStrength = std::clamp(comp->PushStrength, 0.1f, 5.0f);
			if (changedFields) changedFields->push_back("PushStrength");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + fieldLabelW, curY, fieldControlW, 22.0f }, Wui::Tr("panel.properties.foliage_interaction.strength.tip", "Displacement strength (0.1~5.0)"));
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.foliage_interaction.recovery", "Recovery:"), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("inspect.foliage.recovery"),
			{ startX + fieldLabelW, curY, fieldControlW, 22.0f }, comp->RecoverySpeed, 0.2f, 0.5f, 20.0f, theme))
		{
			comp->RecoverySpeed = std::clamp(comp->RecoverySpeed, 0.5f, 20.0f);
			if (changedFields) changedFields->push_back("RecoverySpeed");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + fieldLabelW, curY, fieldControlW, 22.0f }, Wui::Tr("panel.properties.foliage_interaction.recovery.tip", "Spring recovery rate (0.5~20.0 /s)"));
		curY += 26.0f;

		bool leaveTracks = comp->LeaveTracks != 0;
		if (Wui::Checkbox(ctx, Wui::HashId("inspect.foliage.tracks"),
			{ startX, curY, contentW, 20.0f }, Wui::Tr("panel.properties.foliage_interaction.tracks", "Leave Tracks"), leaveTracks, theme))
		{
			comp->LeaveTracks = leaveTracks ? 1 : 0;
			if (changedFields) changedFields->push_back("LeaveTracks");
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 26.0f;

		if (Wui::Button(ctx, Wui::HashId("inspect.foliage.btn_impulse"),
			{ startX, curY, contentW, 24.0f }, Wui::Tr("panel.properties.foliage_interaction.simulate", "Simulate Push Impulse"), theme))
		{
			const glm::vec3 entPos = entity.HasComponent<TransformComponent>()
				? entity.GetComponent<TransformComponent>().Location : glm::vec3(0.0f);
			const glm::vec3 testFoliage = entPos + glm::vec3(comp->PushRadius * 0.4f, 0.0f, comp->PushRadius * 0.4f);
			const glm::vec3 pusherVel { 2.5f, 0.0f, 1.2f };
			glm::vec3 disp(0.0f);
			FoliageInteractionSystem::ComputePushDisplacement(
				testFoliage, entPos, pusherVel, comp->PushRadius, comp->PushStrength, disp);

			FoliageInteractionSystem::TriggerImpulse(entPos, comp->PushRadius, comp->PushStrength, comp->RecoverySpeed);

			g_FoliagePreviewState.Active = true;
			g_FoliagePreviewState.TargetEntity = static_cast<entt::entity>(entity);
			g_FoliagePreviewState.Displacement = disp;
			g_FoliagePreviewState.PushMagnitude = glm::length(disp);
			g_FoliagePreviewState.PushDirection = (g_FoliagePreviewState.PushMagnitude > 0.001f)
				? glm::normalize(disp) : glm::vec3(1.0f, 0.0f, 0.0f);
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 28.0f;

		if (Wui::Button(ctx, Wui::HashId("inspect.foliage.btn_inject_wind"),
			{ startX, curY, contentW, 24.0f }, Wui::Tr("panel.properties.foliage_interaction.impulse", "Inject Impulse to Foliage"), theme))
		{
			const glm::vec3 entPos = entity.HasComponent<TransformComponent>()
				? entity.GetComponent<TransformComponent>().Location : glm::vec3(0.0f);
			FoliageInteractionSystem::TriggerImpulse(entPos, comp->PushRadius * 1.5f, comp->PushStrength * 2.0f, comp->RecoverySpeed);
			FoliageRenderer::AddLocalWind(entPos, comp->PushRadius, comp->PushStrength * 3.0f,
				comp->RecoverySpeed * 0.5f, 1.5f, LocalWindType::Radial, glm::vec3(0.0f, 1.0f, 0.0f));
			if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
		}
		curY += 28.0f;

		const Wui::WuiRect cardRect { startX, curY, contentW, 64.0f };
		Wui::PanelBackground(ctx, cardRect, Wui::WuiColor{ 0.08f, 0.14f, 0.12f, 0.85f }, 4.0f);
		Wui::HighlightOutline(ctx, cardRect, Wui::WuiColor{ 0.20f, 0.90f, 0.70f, 0.50f }, 4.0f, 1.0f);

		const size_t activeCells = FoliageInteractionSystem::GetActiveCellCount();
		std::string line1;
		std::string line2;
		if (g_FoliagePreviewState.Active && g_FoliagePreviewState.TargetEntity == static_cast<entt::entity>(entity))
		{
			const glm::vec3 d = g_FoliagePreviewState.Displacement;
			char dxBuf[24] = {}, dyBuf[24] = {}, dzBuf[24] = {}, magBuf[24] = {};
			std::snprintf(dxBuf, sizeof(dxBuf), "%.2f", d.x);
			std::snprintf(dyBuf, sizeof(dyBuf), "%.2f", d.y);
			std::snprintf(dzBuf, sizeof(dzBuf), "%.2f", d.z);
			std::snprintf(magBuf, sizeof(magBuf), "%.2f", g_FoliagePreviewState.PushMagnitude);
			line1 = Wui::TrFormat("panel.properties.foliage.tele_active",
				"Disp: ({dx}, {dy}, {dz}) Mag: {mag}m | Cells: {cells}",
				{
					{ "dx", dxBuf },
					{ "dy", dyBuf },
					{ "dz", dzBuf },
					{ "mag", magBuf },
					{ "cells", std::to_string(activeCells) }
				});
			line2 = comp->LeaveTracks ? Wui::Tr("panel.properties.foliage.recording", "Dynamic response | Trails: recorded")
				: Wui::Tr("panel.properties.foliage.no_tracks", "Dynamic response | Trails: disabled");
		}
		else
		{
			line1 = Wui::TrFormat("panel.properties.foliage.tele_idle",
				"Idle (Displacement: 0.00, 0.00, 0.00) | Active Cells: {cells}",
				{ { "cells", std::to_string(activeCells) } });
			line2 = Wui::TrFormat("panel.properties.foliage.recovery", "Damping recovery: {speed} /s | Radius: {radius} m",
				{ { "speed", FormatFloatText(comp->RecoverySpeed, 1) }, { "radius", FormatFloatText(comp->PushRadius, 1) } });
		}
		Wui::LiteralLabel(ctx, { startX + 8.0f, curY + 4.0f, contentW - 16.0f, 24.0f }, line1, theme.Accent, theme.FontSizeBody);
		Wui::LiteralLabel(ctx, { startX + 8.0f, curY + 32.0f, contentW - 16.0f, 24.0f }, line2, theme.TextMuted, theme.FontSizeSmall);
		curY += 72.0f;

		return curY - rect.Y;
	}

namespace
{
	// A missing endpoint means adding/removing the component. Resolve by UUID
	// because an undo of entity deletion may recreate it with a different handle.
	class NetworkIdentityCommand final : public IEditorCommand
	{
	public:
		NetworkIdentityCommand(const Ref<Scene>& scene, uint64_t uuid, const NetworkIdentityComponent* before,
			std::shared_ptr<NetworkIdentityComponent> after, Entity exact)
			: m_Scene(scene), m_Uuid(uuid), m_Exact(exact), m_After(std::move(after))
		{
			if (before)
				m_Before = *before;
			m_Name = !before ? Wui::Tr("panel.network.identity.add", "Add Network Identity")
				: !m_After ? Wui::Tr("panel.network.identity.remove", "Remove Network Identity")
				: Wui::Tr("panel.network.identity.edit", "Edit Network Identity");
		}

		void Execute() override { Apply(m_After.get()); }
		void Undo() override { Apply(m_Before ? &*m_Before : nullptr); }
		std::string_view GetName() const override { return m_Name; }
		size_t GetMemorySize() const override { return sizeof(*this) + m_Name.capacity() + (m_After ? sizeof(*m_After) : 0); }

	private:
		void Apply(const NetworkIdentityComponent* value)
		{
			const auto scene = m_Scene.lock();
			if (!scene || scene->IsActive())
				return;
			Entity entity = scene->GetEntityByUUID(m_Uuid);
			if (!entity.IsValid() || (m_Exact != Entity{} && m_Exact != entity))
				return;
			if (value && entity.HasComponent<NetworkIdentityComponent>())
				entity.GetComponent<NetworkIdentityComponent>() = *value;
			else if (value && entity.CanAddComponent(entt::type_id<NetworkIdentityComponent>().hash()))
				entity.AddComponent<NetworkIdentityComponent>(*value);
			else if (!value && entity.HasComponent<NetworkIdentityComponent>()
				&& entity.CanRemoveComponent(entt::type_id<NetworkIdentityComponent>().hash()))
				entity.RemoveComponent<NetworkIdentityComponent>();
		}

		std::weak_ptr<Scene> m_Scene;
		uint64_t m_Uuid;
		Entity m_Exact;
		std::optional<NetworkIdentityComponent> m_Before;
		std::shared_ptr<NetworkIdentityComponent> m_After;
		std::string m_Name;
	};
}

void PropertiesPanel::RecordNetworkChange(Entity entity, const NetworkIdentityComponent* before,
	const NetworkIdentityComponent* after, bool dragging)
{
	if (!entity.IsValid() || !entity.HasComponent<UUIDComponent>())
		return;
	// One history entry per mouse drag. The command owns its final value, so
	// discarding history or removing the entity never invalidates a raw pointer.
	if (dragging && after && entity == m_NetworkDragEntity && m_NetworkCommand
		&& m_Host.GetCommandHistory().LatestUndoCommand() == m_NetworkCommand)
		if (auto end = m_NetworkDrag.lock())
		{
			*end = *after;
			return;
		}
	m_NetworkDrag.reset();
	auto end = after ? std::make_shared<NetworkIdentityComponent>(*after) : nullptr;
	if (dragging)
	{
		m_NetworkDrag = end;
		m_NetworkDragEntity = entity;
	}
	m_Host.PushCommand(std::make_unique<NetworkIdentityCommand>(m_Host.GetActiveScene(),
		static_cast<uint64_t>(entity.GetComponent<UUIDComponent>().ID), before, std::move(end),
		m_PinnedUuid ? entity : Entity{}));
	m_NetworkCommand = m_Host.GetCommandHistory().LatestUndoCommand();
}

float PropertiesPanel::DrawNetworkIdentityInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
	Entity entity, NetworkIdentityComponent& identity, const Wui::WuiRect& visibleRect,
	std::vector<std::string>& changedFields)
{
	const auto& theme = m_Host.Theme();
	const NetworkIdentityComponent before = identity;
	const NetworkIdentityComponent defaults;
	auto& drag = ctx.Persist<InspectorDrag>(Wui::HashId("properties.network.drag"), {});
	Wui::WuiId editedNumber = 0;
	float y = rect.Y;
	const bool writable = !m_ReadOnly;
	const auto row = [&](const char* name, const std::string& label, const std::string& help,
		auto& value, auto initial, const char* unit = "", int64_t minimum = 0, int64_t maximum = UINT32_MAX)
	{
		using T = std::decay_t<decltype(value)>;
		const std::string path = PropPath("NetworkIdentityComponent", name);
		const auto id = Wui::HashId(path.c_str());
		const auto formatted = [&]() -> std::string
		{
			if constexpr (std::is_same_v<T, bool>)
				return value ? "true" : "false";
			else if constexpr (std::is_same_v<T, float>)
				return FormatFloatText(value, 3);
			else
				return std::to_string(value);
		};
		const Wui::WuiRect bounds { rect.X, y, rect.W, theme.ControlHeight + theme.PadSmall };
		y += bounds.H;
		Wui::PropertyRowDesc desc;
		desc.Label = label;
		desc.Tooltip = help;
		desc.A11yLabel = label;
		desc.A11yEnabled = false;
		desc.LabelWidth = Wui::PropertyRowLabelWidth(bounds);
		desc.FieldHeight = theme.ControlHeight;
		desc.ResetModified = value != initial;
		desc.ResetId = Wui::HashId((path + ".reset").c_str());
		desc.ResetLabel = Wui::Tr("panel.network.identity.reset", "Reset field") + "  " + label;
		desc.ResetTooltip = help;
		const std::string suffix = *unit ? std::string(" ") + unit : std::string();
		if (!writable)
		{
			desc.InlineValue = true;
			desc.A11yKind = "text";
			desc.InlineValueText = formatted() + suffix;
			desc.A11yValue = desc.InlineValueText;
			Wui::PropertyRow(ctx, id, bounds, desc, theme);
			return;
		}
		const auto old = value;
		const auto result = Wui::PropertyRow(ctx, Wui::HashId((path + ".row").c_str()), bounds, desc, theme);
		const auto split = Wui::SplitResetField(result.FieldRect);
		auto control = split.Field;
		if (*unit)
		{
			const float width = ctx.MeasureTextWidth(unit, theme.FontSizeSmall) + theme.PadSmall;
			control.W = std::max(0.0f, control.W - width - theme.PadSmall);
			Wui::Label(ctx, { control.X + control.W + theme.PadSmall, control.Y + (control.H - theme.FontSizeSmall) * 0.5f },
				unit, theme.TextMuted, theme.FontSizeSmall);
		}
		if constexpr (std::is_same_v<T, bool>)
			Wui::Checkbox(ctx, id, control, "", value, theme);
		else if constexpr (std::is_same_v<T, float>)
			Wui::DragFloat(ctx, id, control, value, 0.1f, 0.0f, 100000.0f, theme);
		else
		{
			int64_t edited = value;
			if (Wui::DragInt(ctx, id, control, edited, minimum, maximum, theme))
				value = static_cast<uint32_t>(edited);
		}
		const bool reset = Wui::ResetFieldEnd(ctx, desc.ResetId, split.Reset, desc.ResetModified,
			writable, theme, desc.ResetLabel, desc.ResetTooltip, !std::is_same_v<T, bool> && !*unit);
		if (reset)
		{
			Wui::DiscardResetDraft(ctx, id);
			value = initial;
		}
		Wui::Tooltip(ctx, control, help);
		auto& access = Wui::WuiAccessibility::Get();
		if (access.Enabled())
			if (const auto* raw = access.Find(id))
			{
				auto node = *raw;
				node.Label = label;
				node.Tooltip = help;
				if (node.Kind != "text-field")
					node.Value = formatted() + suffix;
				const float center = control.Y + control.H * 0.5f;
				node.Enabled = node.Interactive = center >= visibleRect.Y && center < visibleRect.Y + visibleRect.H;
				access.Register(node);
			}
		if (old != value)
		{
			if constexpr (!std::is_same_v<T, bool>)
				if (!reset) editedNumber = id;
			changedFields.emplace_back(std::string("NetworkIdentityComponent.") + name);
		}
	};
	row("Enabled", Wui::Tr("panel.network.identity.enabled", "Enabled"),
		Wui::Tr("panel.network.identity.enabled_tip", "Enable replication for this entity. On by default."), identity.Enabled, defaults.Enabled);
	row("SyncTransform", Wui::Tr("panel.network.identity.transform", "Sync transform"),
		Wui::Tr("panel.network.identity.transform_tip", "Replicate position, rotation and scale from the authority. On by default."),
		identity.SyncTransform, defaults.SyncTransform);
	row("Owner", Wui::Tr("panel.network.identity.owner", "Owner ID"),
		Wui::Tr("panel.network.identity.owner_tip", "Session player ID. The owner always sees the entity. Default 0 keeps authority ownership."),
		identity.Owner, defaults.Owner);
	row("OwnerOnly", Wui::Tr("panel.network.identity.private", "Owner only"),
		Wui::Tr("panel.network.identity.private_tip", "Send only to the owner. With owner ID 0 no remote player receives this entity. Off by default."),
		identity.OwnerOnly, defaults.OwnerOnly);
	row("Team", Wui::Tr("panel.network.identity.team", "Team ID"),
		Wui::Tr("panel.network.identity.team_tip", "Only matching teams and the owner can see this entity. Default 0 disables team filtering."),
		identity.Team, defaults.Team);
	row("Region", Wui::Tr("panel.network.identity.region", "Level region ID"),
		Wui::Tr("panel.network.identity.region_tip", "Replicate to the owner or viewers whose anchor is in this region. Team and distance filters still apply to viewers. Default 0 disables region filtering. Takes effect on the next authority tick."),
		identity.Region, defaults.Region);
	row("Radius", Wui::Tr("panel.network.identity.radius", "Relevance radius"),
		Wui::Tr("panel.network.identity.radius_tip", "0–100000 local metres. Multiplied by the largest world scale axis. Default 0 disables distance filtering."),
		identity.Radius, defaults.Radius, "m");
	row("RateHz", Wui::Tr("panel.network.identity.rate", "Snapshot rate"),
		Wui::Tr("panel.network.identity.rate_tip", "Maximum snapshot frequency, limited by the simulation tick rate. Default 20 Hz, range 1–120 Hz."),
		identity.RateHz, defaults.RateHz, "Hz", 1, 120);
	row("Dormant", Wui::Tr("panel.network.identity.dormant", "Dormant"),
		Wui::Tr("panel.network.identity.dormant_tip", "Send the initial state and pause updates until awakened. Off by default."),
		identity.Dormant, defaults.Dormant);
	const bool continued = drag.Update(ctx, !writable || changedFields.size() > 1 ? 0
		: (changedFields.empty() ? drag.Field : editedNumber));
	if (!continued) m_NetworkDrag.reset();
	if (!changedFields.empty())
	{
		RecordNetworkChange(entity, &before, &identity, continued || drag.Field != 0);
		m_Host.MarkDocumentDirty();
	}
	if (!drag.Field) m_NetworkDrag.reset();
	std::string note;
	if (!entity.HasComponent<TransformComponent>())
		note = Wui::Tr("panel.network.identity.missing", "Add a Transform to replicate this entity.");
	else if (identity.Enabled && identity.SyncTransform && identity.OwnerOnly && identity.Owner == 0)
		note = Wui::Tr("panel.network.identity.no_receivers", "No remote recipients. Assign a player ID or turn off Owner only.");
	if (!note.empty())
		y += Wui::LabelWrapped(ctx, { rect.X, y }, note, rect.W, theme.Warning, theme.FontSizeSmall, theme);
	if (m_Network && entity.HasComponent<UUIDComponent>())
	{
		const auto object = uint64_t(entity.GetComponent<UUIDComponent>().ID);
		if (const auto live = m_Network->InspectReplication(m_Host.GetOpenDocumentPath(), object))
		{
			const auto readout = [&](const char* field, const std::string& label, const std::string& value,
				const std::string& help)
			{
				const Wui::WuiRect bounds { rect.X, y, rect.W, theme.ControlHeight + theme.PadSmall };
				y += bounds.H;
				Wui::PropertyRowDesc desc;
				desc.Label = desc.A11yLabel = label;
				desc.A11yKind = "text";
				desc.InlineValue = true;
				desc.A11yValue = desc.InlineValueText = value;
				desc.Tooltip = value + "\n" + help;
				desc.LabelWidth = Wui::PropertyRowLabelWidth(bounds);
				desc.FieldHeight = theme.ControlHeight;
				const auto id = Wui::HashId(PropPath("NetworkIdentityComponent", field).c_str());
				Wui::PropertyRow(ctx, id, bounds, desc, theme);
			};
			std::string players;
			for (auto player : live->Players)
			{
				if (!players.empty()) players += ", ";
				players += "P" + std::to_string(player);
			}
			if (players.empty()) players = Wui::Tr("panel.network.identity.none_live", "None");
			readout("Recipients", Wui::Tr("panel.network.identity.recipients", "Remote players"), players,
				Wui::Tr("panel.network.identity.recipients_tip", "Players whose editor-launched client currently applies this entity's transform or a bound field. Excludes the host."));
			readout("Received", Wui::Tr("panel.network.identity.received", "Received"),
				std::to_string(live->Bytes) + " B", Wui::Tr("panel.network.identity.received_tip", "Total transform and bound field bytes received by these clients since launch, including message headers."));
			readout("ReceiveRate", Wui::Tr("panel.network.identity.receive_rate", "Receive rate"),
				std::to_string(live->BytesPerSecond) + " B/s", Wui::Tr("panel.network.identity.receive_rate_tip", "Combined receive rate over the latest client samples. An unchanged replica can receive zero bytes."));
			if (live->Partial)
				y += Wui::LabelWrapped(ctx, { rect.X, y },
					Wui::Tr("panel.network.identity.partial", "Partial data. A client sample is stale or its traffic list is full."),
					rect.W, theme.Warning, theme.FontSizeSmall, theme);
		}
	}
	return y - rect.Y;
}

float PropertiesPanel::DrawComponentInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect){
		const Wui::WuiTheme& theme = m_Host.Theme();
		void* instance = entity.GetComponent(schema.Storage->ComponentId);
		if (!instance)
			return 0;
		const Wui::WuiId base = Wui::HashId(schema.DisplayName.c_str());
		std::vector<std::string> changedFields;
		float height = 0.0f;

		m_AssetBefore = Schema::Value{};
		ResetScriptRowArenas();
		{
			Scene* rowScene = entity.IsValid() ? entity.GetScene() : nullptr;
			m_ContainerElementSchemas = rowScene ? &rowScene->GetContext().Schemas() : nullptr;
		}

		if (schema.Id.Name == "World::MaterialSlotOverridesComponent")
			height = DrawUnboundMaterials(ctx, rect, entity);
		else if (schema.Id.Name == "World::EditorOnlyComponent")
			height = DrawEditorOnlyInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::NetworkIdentityComponent")
			height = DrawNetworkIdentityInspector(ctx, rect, entity,
				*static_cast<NetworkIdentityComponent*>(instance), visibleRect, changedFields);
		else if (schema.Id.Name == "World::TransformComponent")
			height = DrawTransformInspector(ctx, rect, *static_cast<TransformComponent*>(instance), schema,
				visibleRect, &changedFields);
		else if (schema.Id.Name == "World::PhysicsMaterialComponent")
			height = DrawPhysicsMaterialInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::VfxComponent")
			height = DrawVfxInspector(ctx, rect, entity, instance, schema, visibleRect, &changedFields);

		else if (schema.Id.Name == "World::CameraComponent")
			height = DrawCameraInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::AudioSourceComponent")
			height = DrawAudioSourceInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::SpriteComponent")
			height = DrawSpriteInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::CapsuleCollider2DComponent")
			height = DrawCapsuleCollider2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::PolygonCollider2DComponent")
			height = DrawPolygonCollider2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::ChainCollider2DComponent")
			height = DrawChainCollider2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::CompositeCollider2DComponent")
			height = DrawCompositeCollider2DInspector(ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::PlatformEffector2DComponent")
			height = DrawPlatformEffector2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::AreaEffector2DComponent")
			height = DrawAreaEffector2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::BuoyancyEffector2DComponent")
			height = DrawBuoyancyEffector2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::SurfaceEffector2DComponent")
			height = DrawSurfaceEffector2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::DistanceJoint2DComponent")
			height = DrawDistanceJoint2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::RevoluteJoint2DComponent")
			height = DrawRevoluteJoint2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::PrismaticJoint2DComponent")
			height = DrawPrismaticJoint2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::WheelJoint2DComponent")
			height = DrawWheelJoint2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::BoxCollider2DComponent")
			height = DrawBoxCollider2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::CircleCollider2DComponent")
			height = DrawCircleCollider2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::SpriteAnimatorComponent")
			height = DrawSpriteAnimatorInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::TilemapComponent")
			height = DrawTilemapInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::PixelPerfectCameraComponent")
			height = DrawPixelPerfectCameraInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::ParallaxLayerComponent")
			height = DrawParallaxLayerInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::PointLight2DComponent")
			height = DrawPointLight2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::GlobalLight2DComponent")
			height = DrawGlobalLight2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::ShadowCaster2DComponent")
			height = DrawShadowCaster2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::FreeformLight2DComponent")
			height = DrawFreeformLight2DInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::LevelEntityComponent" && !m_ReadOnly)
			height = DrawLevelEntityInspector(ctx, rect, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::TerrainComponent")
			height = DrawTerrainInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::NavMeshAgentComponent")
			height = DrawNavMeshAgentInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::NavMeshObstacleComponent")
			height = DrawNavMeshObstacleInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::MeshLODComponent")
			height = DrawMeshLODComponentInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::BehaviorTreeComponent")
			height = DrawBehaviorTreeInspector(ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::SmartObjectComponent")
			height = DrawSmartObjectInspector(ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::DecalComponent")
			height = DrawDecalInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::ConvexCollider3DComponent")
			height = DrawConvexCollider3DInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::WhiteboxComponent")
			height = DrawWhiteboxInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::SplineComponent")
			height = DrawSplineInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::WaterBodyComponent")
			height = DrawWaterBodyInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::WeatherSystemComponent")
			height = DrawWeatherSystemInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::WeatherVolumeComponent")
			height = DrawWeatherVolumeInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::GIProbeVolumeComponent")
			height = DrawGIProbeVolumeInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::LightingSettingsComponent")
			height = DrawLightingSettingsInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::ReflectionProbeComponent")
			height = DrawReflectionProbeInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::SpotLight3DComponent")
			height = DrawSpotLight3DInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::AreaLightComponent")
			height = DrawAreaLightInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::VolumetricFogComponent")
			height = DrawVolumetricFogInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::BuoyancyComponent")
		{
			const float cardH = DrawBuoyancyInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<BuoyancyComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::VehicleComponent")
		{
			const float cardH = DrawVehicleInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<VehicleComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::SkinnedMeshRendererComponent")
		{
			const float cardH = DrawSkinnedMeshInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<SkinnedMeshRendererComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::MorphTargetComponent")
		{
			const float cardH = DrawMorphTargetInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<MorphTargetComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::BoneSocketAttachmentComponent")
		{
			const float cardH = DrawBoneSocketInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<BoneSocketAttachmentComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::SpringBoneComponent")
		{
			const float cardH = DrawSpringBoneInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<SpringBoneComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::AimIkComponent")
		{
			const float cardH = DrawAimIkInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<AimIkComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::FabrikIkComponent")
		{
			const float cardH = DrawFabrikIkInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<FabrikIkComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::MotionMatchingComponent")
		{
			const float cardH = DrawMotionMatchingInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<MotionMatchingComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::AnimGraphComponent")
		{
			const float cardH = DrawAnimGraphInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<AnimGraphComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::SequencerComponent")
		{
			const float cardH = DrawSequencerInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<SequencerComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::RagdollComponent")
		{
			const float cardH = DrawRagdollInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<RagdollComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::DeformableComponent")
			height = DeformableAuthoring::Draw(m_Host, ctx, rect, visibleRect, entity,
				*static_cast<DeformableComponent*>(instance), changedFields);
		else if (schema.Id.Name == "World::SoftBodyComponent")
		{
			const float cardH = DrawSoftBodyInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<SoftBodyComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::DestructibleComponent")
		{
			const float cardH = DrawDestructibleInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<DestructibleComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::JointComponent")
		{
			const float cardH = DrawJointInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<JointComponent*>(instance), &changedFields);
			const Wui::WuiRect fieldsRect { rect.X, rect.Y + cardH, rect.W, std::max(0.0f, rect.H - cardH) };
			height = cardH + DrawSchemaFields(ctx, base, fieldsRect, instance, schema.DisplayName, schema,
				visibleRect, &changedFields);
		}
		else if (schema.Id.Name == "World::MeshletComponent")
			height = DrawMeshletInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::PoseSpaceDeformerComponent")
			height = DrawPoseSpaceDeformerInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<PoseSpaceDeformerComponent*>(instance), visibleRect, &changedFields);
		else if (schema.Id.Name == "World::ClothComponent")
		{
			height = DrawFabricInspector(m_Host, ctx, rect, visibleRect, entity,
				*static_cast<ClothComponent*>(instance), changedFields);
			if (std::find(changedFields.begin(), changedFields.end(), "ClothDamageComponent") != changedFields.end())
			{
				m_RevealSection = "ClothDamageComponent";
				m_RevealFrames = kPickerRevealFrames;
				ctx.Persist<bool>(Wui::HashId(("prop.open." + m_RevealSection).c_str()), true) = true;
			}
		}
		else if (schema.Id.Name == "World::ClothInteractionComponent")
			height = DrawFabricPhysics(m_Host, ctx, rect, visibleRect, entity,
				*static_cast<ClothInteractionComponent*>(instance), changedFields);
		else if (schema.Id.Name == "World::ClothDamageComponent")
			height = DrawFabricDamage(m_Host, ctx, rect, visibleRect, entity,
				*static_cast<ClothDamageComponent*>(instance), changedFields);
		else if (schema.Id.Name == "World::CharacterClothComponent")
			height = DrawCharacterClothInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<CharacterClothComponent*>(instance), visibleRect, &changedFields);
		else if (schema.Id.Name == "World::AnimOptimizationComponent")
			height = DrawAnimOptimizationInspectorCard(m_Host, ctx, rect, entity,
				*static_cast<AnimOptimizationComponent*>(instance), visibleRect, &changedFields);
		else if (schema.Id.Name == "World::SelectionLayerComponent")
			height = DrawSelectionLayerInspector(m_Host, ctx, rect, entity, *static_cast<SelectionLayerComponent*>(instance), &changedFields);
		else if (schema.Id.Name == "World::PhysicsPaintSourceComponent")
			height = DrawPhysicsPaintSourceInspector(m_Host, ctx, rect, entity,
				*static_cast<PhysicsPaintSourceComponent*>(instance), &changedFields);
		else if (schema.Id.Name == "World::BiomePCGComponent")
			height = DrawBiomePCGInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);
		else if (schema.Id.Name == "World::FoliageInteractionComponent")
			height = DrawFoliageInteractionInspector(m_Host, ctx, rect, entity, instance, schema, visibleRect, &changedFields);


		else
			height = DrawSchemaFields(ctx, base, rect, instance, schema.DisplayName, schema, visibleRect,
				&changedFields);

		if (const auto* before = std::get_if<Schema::ValueMap>(&m_AssetBefore))
		{
			RememberSchemaEdit(m_Host, ctx, entity, schema, instance, *before, m_PinnedUuid != 0);
			m_AssetBefore = Schema::Value{};
		}
		RegisterPrefabOverrides(entity, changedFields);
		if (schema.Id.Name == "World::MeshRendererComponent" || schema.Id.Name == "World::SkinnedMeshRendererComponent")
			height += DrawMaterialSlots(ctx, { rect.X, rect.Y + height, rect.W, std::max(0.f, rect.H - height) },
				entity, schema.Id.Name == "World::SkinnedMeshRendererComponent");
		return height;
	}


	//
	//
	//
float PropertiesPanel::DrawScriptComponentInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect, std::vector<std::string>* changedFields){
		(void)ctx;
		(void)rect;
		(void)entity;
		(void)instance;
		(void)schema;
		(void)visibleRect;
		(void)changedFields;
		return 0.0f;
	}


float PropertiesPanel::DrawTransformInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, TransformComponent& transform, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect, std::vector<std::string>* changedFields){
		const Wui::WuiTheme& theme = m_Host.Theme();
		const std::string& typeName = schema.DisplayName;
		const bool writable = !m_ReadOnly;
		const Wui::LocalizedLabel locationLabel = SchemaFieldLabel(schema, "Location");
		const Wui::LocalizedLabel rotationLabel = SchemaFieldLabel(schema, "Rotation");
		const Wui::LocalizedLabel scaleLabel = SchemaFieldLabel(schema, "Scale");

		struct TransformEdit
		{
			InspectorDrag Drag;
			Entity Owner;
			uint64_t Pin = 0;
			TransformComponent Before, After;
		};
		auto& edit = ctx.Persist<TransformEdit>(Wui::HashId("properties.transform.edit"), {});
		const auto commit = [&]() {
			if (!edit.Owner.IsValid() || edit.Owner.GetScene() != m_Host.GetActiveScene().get()
				|| (edit.Before.Location == edit.After.Location && edit.Before.Rotation == edit.After.Rotation
					&& edit.Before.Scale == edit.After.Scale)) return;
			if (edit.Pin)
			{
				if (!edit.Owner.HasComponent<UUIDComponent>() ||
					static_cast<uint64_t>(edit.Owner.GetComponent<UUIDComponent>().ID) != edit.Pin) return;
				RememberInspectorEdit(m_Host, edit.Owner,
					[command = EntityTransformCommand(edit.Owner, edit.Before, edit.After)](Entity, bool forward) mutable {
						if (forward) command.Execute();
						else command.Undo();
					}, "Inspect Transform");
			}
			else
				m_Host.PushCommand(std::make_unique<EntityTransformCommand>(
					edit.Owner, edit.Before, edit.After, "Inspect Transform"));
		};

		if (!writable)
		{
			if (edit.Drag.Field) commit();
			edit.Drag = {};
			DrawReadOnlyRow(ctx, PropPath(typeName, "Location"), ComponentRect(rect, 0, 20),
				locationLabel, FormatFloatText(transform.Location.x, 2) + ", "
					+ FormatFloatText(transform.Location.y, 2) + ", " + FormatFloatText(transform.Location.z, 2), theme);
			const glm::vec3 degrees = glm::degrees(transform.GetEulerAngles());
			DrawReadOnlyRow(ctx, PropPath(typeName, "Rotation"), ComponentRect(rect, 1, 20),
				rotationLabel, FormatFloatText(degrees.x, 2) + ", " + FormatFloatText(degrees.y, 2) + ", "
					+ FormatFloatText(degrees.z, 2), theme);
			DrawReadOnlyRow(ctx, PropPath(typeName, "Scale"), ComponentRect(rect, 2, 20),
				scaleLabel, FormatFloatText(transform.Scale.x, 2) + ", " + FormatFloatText(transform.Scale.y, 2) + ", "
					+ FormatFloatText(transform.Scale.z, 2), theme);
			return 66.0f;
		}

		const auto before = transform;
		glm::vec3 rotationDegrees = glm::degrees(transform.GetEulerAngles());
		bool locationChanged = false;
		const float locationHeight = DrawVec3Row(ctx, PropPath(typeName, "Location"), rect.X, rect.Y, rect.W,
			locationLabel, transform.Location, theme, locationChanged);
		bool rotationChanged = false;
		const float rotationHeight = DrawVec3Row(ctx, PropPath(typeName, "Rotation"), rect.X,
			rect.Y + locationHeight, rect.W, rotationLabel, rotationDegrees, theme, rotationChanged);
		bool scaleChanged = false;
		const float scaleHeight = DrawVec3Row(ctx, PropPath(typeName, "Scale"), rect.X,
			rect.Y + locationHeight + rotationHeight, rect.W, scaleLabel, transform.Scale, theme, scaleChanged);
		const bool changed = locationChanged || rotationChanged || scaleChanged;
		const auto priorField = edit.Drag.Field;
		const auto field = changed ? Wui::HashId(PropPath(typeName,
			locationChanged ? "Location" : rotationChanged ? "Rotation" : "Scale").c_str()) : priorField;
		const bool continued = edit.Drag.Update(ctx, field);
		if (priorField && !continued) commit();
		if (!continued && !changed) edit.Drag.Field = 0;
		if (changed)
		{
			if (!continued)
			{
				edit.Owner = m_Target;
				edit.Pin = m_PinnedUuid;
				edit.Before = before;
			}
			transform.SetTransform(transform.Location, glm::radians(rotationDegrees), transform.Scale);
			edit.After = transform;
			m_Host.MarkDocumentDirty();
			if (changedFields)
			{
				if (locationChanged) changedFields->push_back(typeName + ".Location");
				if (rotationChanged) changedFields->push_back(typeName + ".Rotation");
				if (scaleChanged) changedFields->push_back(typeName + ".Scale");
			}
		}

		if (!edit.Drag.Field && (continued || changed)) commit();
		return locationHeight + rotationHeight + scaleHeight;
	}


float PropertiesPanel::DrawLevelEntityInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect, std::vector<std::string>* changedFields){
		const Wui::WuiTheme& theme = m_Host.Theme();

		std::vector<Level::DataLayerDefinition> layers;
		if (!m_Host.GetEditableDataLayers(&layers) || layers.empty())
			return 0.0f;

		auto* component = static_cast<LevelEntityComponent*>(instance);
		if (!component)
			return 0.0f;

		const Schema::FieldSchema* maskField = nullptr;
		for (const Schema::FieldSchema& field : schema.Fields)
			if (field.Name == "DataLayerMask")
				maskField = &field;
		if (!maskField)
			return 0.0f;

		const std::string& typeName = schema.DisplayName;
		const auto reachable = [&visibleRect](const Wui::WuiRect& control)
		{
			return control.X + control.W * 0.5f >= visibleRect.X
				&& control.X + control.W * 0.5f <= visibleRect.X + visibleRect.W
				&& control.Y + control.H * 0.5f >= visibleRect.Y
				&& control.Y + control.H * 0.5f <= visibleRect.Y + visibleRect.H;
		};
		const auto markField = [changedFields, &typeName]()
		{
			if (changedFields)
				changedFields->push_back(typeName + ".DataLayerMask");
		};

		float y = 0.0f;
		uint32_t mask = component->DataLayerMask;
		const uint32_t original = mask;

		const auto hex32 = [](uint32_t value)
		{
			static const char* digits = "0123456789ABCDEF";
			std::string text;
			for (int shift = 28; shift >= 0; shift -= 4)
				text.push_back(digits[(value >> shift) & 0xF]);
			return text;
		};
		Wui::Label(ctx, { rect.X + 4.0f, rect.Y + y + 3.0f },
			Wui::Tr("panel.properties.level_layers", "Level data layers"),
			theme.TextMuted, 13.0f);
		Wui::Label(ctx, { rect.X + rect.W - 74.0f, rect.Y + y + 3.0f }, "0x" + hex32(mask),
			theme.TextMuted, 12.0f);
		y += kRowHeight;

		for (const Level::DataLayerDefinition& layer : layers)
		{
			const Wui::WuiRect row { rect.X, rect.Y + y, rect.W, kRowHeight };
			if (reachable(row))
			{
				bool on = (mask & layer.LayerMask) != 0;
				const std::string label = layer.Name.empty()
					? ("Layer" + std::to_string(layer.LayerMask)) : layer.Name;
				const std::string term = "mask " + std::to_string(layer.LayerMask);
				const Wui::WuiRect box { row.X + 8.0f, row.Y + 2.0f, row.W - 16.0f, row.H - 4.0f };
				if (Wui::Checkbox(ctx,
					Wui::HashId(("panel.properties.level_layers." + std::to_string(layer.LayerMask)).c_str()),
					box, label, term, on, theme))
				{
					mask = on ? (mask | layer.LayerMask) : (mask & ~layer.LayerMask);
				}
			}
			y += kRowHeight;
		}

		{
			const Wui::WuiRect row { rect.X, rect.Y + y, rect.W, kRowHeight };
			if (reachable(row))
			{
				bool always = mask == 0;
				const Wui::WuiRect box { row.X + 8.0f, row.Y + 2.0f, row.W - 16.0f, row.H - 4.0f };
				if (Wui::Checkbox(ctx, Wui::HashId("panel.properties.level_layers.always"),
					box, Wui::Tr("panel.properties.level_always", "Always visible (no layer)"),
					always, theme))
				{
					mask = always ? 0u : 1u;
				}
			}
			y += kRowHeight;
		}

		if (mask != original)
		{
			component->DataLayerMask = mask;
			markField();
		}
		return y;
	}


float PropertiesPanel::DrawCameraInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect, std::vector<std::string>* changedFields){
		const Wui::WuiTheme& theme = m_Host.Theme();
		const Schema::FieldSchema* primaryField = nullptr;
		const Schema::FieldSchema* fixedField = nullptr;
		const Schema::FieldSchema* cameraField = nullptr;
		for (const Schema::FieldSchema& field : schema.Fields)
		{
			if (field.Name == "Primary") primaryField = &field;
			else if (field.Name == "FixedAspectRatio") fixedField = &field;
			else if (field.K == Schema::Kind::Object) cameraField = &field;
		}
		void* cameraInstance = cameraField && cameraField->GetPtr ? cameraField->GetPtr(instance) : nullptr;
		const Schema::TypeSchema* cameraSchema = cameraField && cameraField->GetNested ? cameraField->GetNested() : nullptr;
		if (!primaryField || !fixedField || !cameraInstance || !cameraSchema)
			return 0;
		auto* camera = static_cast<CameraSettings*>(cameraInstance);
		const auto& component = *static_cast<CameraComponent*>(instance);
		const CameraComponent beforeEdit = component;

		const std::string& typeName = schema.DisplayName;
		const std::string& cameraType = cameraSchema->DisplayName;
		const bool writable = !m_ReadOnly;
		const auto reachable = [&visibleRect](const Wui::WuiRect& control)
		{
			return control.X + control.W * 0.5f >= visibleRect.X
				&& control.X + control.W * 0.5f <= visibleRect.X + visibleRect.W
				&& control.Y + control.H * 0.5f >= visibleRect.Y
				&& control.Y + control.H * 0.5f <= visibleRect.Y + visibleRect.H;
		};
		float y = 0.0f;
		bool changed = false;
		const auto markField = [changedFields](const std::string& field)
		{
			if (changedFields)
				changedFields->push_back(field);
		};

		const auto cameraNumber = [&](const std::string& path, const Wui::WuiRect& row,
			const Wui::LocalizedLabel& label, float& value) {
			if (writable) return DrawFloatRow(ctx, path, row, label, value, 1.f, -1.f, theme, reachable(row));
			DrawReadOnlyRow(ctx, path, row, label, FormatFloatText(value), theme);
			return false;
		};

		const Wui::WuiRect primaryRow { rect.X, rect.Y + y, rect.W, kRowHeight };
		const Wui::LocalizedLabel primaryLabel = SchemaFieldLabel(*primaryField);
		if (writable)
		{
			bool primary = std::get<bool>(primaryField->Get(instance));
			const bool before = primary;
			Wui::LabelWithTerm(ctx, { primaryRow.X + 4, primaryRow.Y + 3 }, primaryLabel.Text, primaryLabel.Term,
				theme.TextMuted, 13.0f, theme, 136.0f);
			Wui::Checkbox(ctx, Wui::HashId(PropPath(typeName, "Primary").c_str()),
				{ primaryRow.X + 140.0f, primaryRow.Y + 1, 20, 20 }, "", primary, theme);
			const Wui::WuiRect primaryBox { primaryRow.X + 140.0f, primaryRow.Y + 1, 20, 20 };
			RegisterNode(Wui::HashId(PropPath(typeName, "Primary").c_str()), "checkbox",
				primaryBox, TermText(primaryLabel), primary ? "true" : "false", reachable(primaryBox));
			if (primary != before)
			{
				primaryField->Set(instance, Schema::Value(primary));
				changed = true;
				markField(typeName + ".Primary");
			}
		}
		else
		{
			DrawReadOnlyRow(ctx, PropPath(typeName, "Primary"), primaryRow, primaryLabel,
				std::get<bool>(primaryField->Get(instance)) ? "true" : "false", theme);
		}
		y += kRowHeight;

		const Wui::WuiRect fixedRow { rect.X, rect.Y + y, rect.W, kRowHeight };
		const Wui::LocalizedLabel fixedLabel = SchemaFieldLabel(*fixedField);
		if (writable)
		{
			bool fixed = std::get<bool>(fixedField->Get(instance));
			const bool before = fixed;
			Wui::LabelWithTerm(ctx, { fixedRow.X + 4, fixedRow.Y + 3 }, fixedLabel.Text, fixedLabel.Term,
				theme.TextMuted, 13.0f, theme, 136.0f);
			Wui::Checkbox(ctx, Wui::HashId(PropPath(typeName, "FixedAspectRatio").c_str()),
				{ fixedRow.X + 140.0f, fixedRow.Y + 1, 20, 20 }, "", fixed, theme);
			const Wui::WuiRect fixedBox { fixedRow.X + 140.0f, fixedRow.Y + 1, 20, 20 };
			RegisterNode(Wui::HashId(PropPath(typeName, "FixedAspectRatio").c_str()), "checkbox",
				fixedBox, TermText(fixedLabel), fixed ? "true" : "false", reachable(fixedBox));
			if (fixed != before)
			{
				fixedField->Set(instance, Schema::Value(fixed));
				changed = true;
				markField(typeName + ".FixedAspectRatio");
			}
		}
		else
		{
			DrawReadOnlyRow(ctx, PropPath(typeName, "FixedAspectRatio"), fixedRow, fixedLabel,
				std::get<bool>(fixedField->Get(instance)) ? "true" : "false", theme);
		}
		y += kRowHeight;

		const Schema::FieldSchema* projectionField = nullptr;
		for (const Schema::FieldSchema& field : cameraSchema->Fields)
			if (field.K == Schema::Kind::Enum)
			{
				projectionField = &field;
				break;
			}
		const std::string projectionId = PropPath(cameraType, "ProjectionType");
		const Wui::WuiRect projectionRow { rect.X, rect.Y + y, rect.W, kRowHeight };
		const Wui::LocalizedLabel projectionLabel = Wui::TrLabel("panel.properties.camera.projection", "Projection");
		CameraSettings::ProjectionType projection = camera->m_ProjectionType;
		if (projectionField && projectionField->GetEnum && projectionField->Set && writable)
		{
			const Schema::EnumSchema* enumSchema = projectionField->GetEnum();
			const int64_t raw = enumSchema ? EnumRawOf(*enumSchema, projectionField->Get(cameraInstance)) : 0;
			std::vector<std::string> names;
			int selected = 0;
			if (enumSchema)
			{
				for (size_t i = 0; i < enumSchema->Values.size(); ++i)
				{
					names.push_back(CameraProjectionLabel(enumSchema->Values[i].first));
					if (enumSchema->Values[i].second == raw)
						selected = static_cast<int>(i);
				}
			}
			Wui::LabelWithTerm(ctx, { projectionRow.X + 4, projectionRow.Y + 3 }, projectionLabel.Text,
				projectionLabel.Term, theme.TextMuted, 13.0f, theme, 136.0f);
			const auto comboRect = Wui::SelectorRect({ projectionRow.X + 140.f, projectionRow.Y + 1,
				projectionRow.W - 144.f, 20 }, Wui::SelectorUse::Property);
			if (Wui::Combo(ctx, Wui::HashId(projectionId.c_str()), comboRect, "", names, selected, theme))
			{
				projectionField->Set(cameraInstance, Schema::Value(enumSchema->Values[selected].second));
				projection = camera->m_ProjectionType;
				changed = true;
				markField(cameraType + ".ProjectionType");
			}
			RegisterNode(Wui::HashId(projectionId.c_str()), "combo", comboRect, TermText(projectionLabel),
				(selected >= 0 && selected < static_cast<int>(names.size())) ? names[selected] : std::string(),
				reachable(comboRect));
		}
		else
		{
			DrawReadOnlyRow(ctx, projectionId, projectionRow, projectionLabel,
				CameraProjectionLabel(projection == CameraSettings::ProjectionType::Perspective ? "Perspective" : "Orthographic"),
				theme);
		}
		y += kRowHeight;

		if (projection == CameraSettings::ProjectionType::Perspective)
		{
			float fov = camera->m_PerspectiveFOV;
			const Wui::WuiRect fovRow { rect.X, rect.Y + y, rect.W, kRowHeight };
			const bool fovChanged = cameraNumber(PropPath(cameraType, "Perspective.FOV"),
				fovRow, Wui::TrLabel("panel.properties.camera.fov", "FOV"), fov);
			y += kRowHeight;
			float nearClip = camera->m_PerspectiveNearClip;
			const Wui::WuiRect nearRow { rect.X, rect.Y + y, rect.W, kRowHeight };
			const bool nearChanged = cameraNumber(PropPath(cameraType, "Perspective.NearClip"),
				nearRow, Wui::TrLabel("panel.properties.camera.near_clip", "NearClip"), nearClip);
			y += kRowHeight;
			float farClip = camera->m_PerspectiveFarClip;
			const Wui::WuiRect farRow { rect.X, rect.Y + y, rect.W, kRowHeight };
			const bool farChanged = cameraNumber(PropPath(cameraType, "Perspective.FarClip"),
				farRow, Wui::TrLabel("panel.properties.camera.far_clip", "FarClip"), farClip);
			y += kRowHeight;
			if (fovChanged)
			{
				camera->m_PerspectiveFOV = fov;
				changed = true;
				markField(cameraType + ".Perspective.FOV");
			}
			if (nearChanged)
			{
				camera->m_PerspectiveNearClip = nearClip;
				changed = true;
				markField(cameraType + ".Perspective.NearClip");
			}
			if (farChanged)
			{
				camera->m_PerspectiveFarClip = farClip;
				changed = true;
				markField(cameraType + ".Perspective.FarClip");
			}
		}
		else
		{
			float zoom = camera->m_OrthographicZoom;
			const Wui::WuiRect zoomRow { rect.X, rect.Y + y, rect.W, kRowHeight };
			const bool zoomChanged = cameraNumber(PropPath(cameraType, "Orthographic.Zoom"),
				zoomRow, Wui::TrLabel("panel.properties.camera.zoom", "Zoom"), zoom);
			y += kRowHeight;
			float nearClip = camera->m_OrthographicNearClip;
			const Wui::WuiRect nearRow { rect.X, rect.Y + y, rect.W, kRowHeight };
			const bool nearChanged = cameraNumber(PropPath(cameraType, "Orthographic.NearClip"),
				nearRow, Wui::TrLabel("panel.properties.camera.near_clip", "NearClip"), nearClip);
			y += kRowHeight;
			float farClip = camera->m_OrthographicFarClip;
			const Wui::WuiRect farRow { rect.X, rect.Y + y, rect.W, kRowHeight };
			const bool farChanged = cameraNumber(PropPath(cameraType, "Orthographic.FarClip"),
				farRow, Wui::TrLabel("panel.properties.camera.far_clip", "FarClip"), farClip);
			y += kRowHeight;
			if (zoomChanged)
			{
				camera->m_OrthographicZoom = zoom;
				changed = true;
				markField(cameraType + ".Orthographic.Zoom");
			}
			if (nearChanged)
			{
				camera->m_OrthographicNearClip = nearClip;
				changed = true;
				markField(cameraType + ".Orthographic.NearClip");
			}
			if (farChanged)
			{
				camera->m_OrthographicFarClip = farClip;
				changed = true;
				markField(cameraType + ".Orthographic.FarClip");
			}
		}

		struct CameraEdit
		{
			InspectorDrag Drag;
			std::weak_ptr<CameraComponent> End;
			const IEditorCommand* Command = nullptr;
		};
		auto& edit = ctx.Persist<CameraEdit>(Wui::HashId("properties.camera.edit"), {});
		const bool continued = edit.Drag.Update(ctx, changed ? ctx.Focus() : edit.Drag.Field);
		if (changed && writable)
		{
			auto latest = m_Host.GetCommandHistory().LatestUndoCommand();
			auto after = continued && latest && latest == edit.Command ? edit.End.lock() : nullptr;
			if (after)
				*after = component;
			else
			{
				after = std::make_shared<CameraComponent>(component);
				RememberInspectorEdit(m_Host, m_Target, [beforeEdit, after](Entity owner, bool forward) {
					if (!owner.HasComponent<CameraComponent>()) return;
					auto& live = owner.GetComponent<CameraComponent>();
					const float aspect = live.Camera.m_AspectRatio;
					live = forward ? *after : beforeEdit;
					live.Camera.m_AspectRatio = aspect; // Transient, owned by the viewport.
				}, Wui::Tr("panel.workspace_tools.edit_camera", "Edit camera properties"), m_PinnedUuid != 0);
				edit.End = after;
				edit.Command = m_Host.GetCommandHistory().LatestUndoCommand();
			}
			m_Host.MarkDocumentDirty();
		}
		if (!edit.Drag.Field) edit.End.reset();
		return y + 2.0f;
	}


float PropertiesPanel::DrawPhysicsMaterialInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	auto* comp = static_cast<World::PhysicsMaterialComponent*>(instance);
	std::string oldPath;
	if (comp && comp->Material.HasPath())
	{
		oldPath = StringPool::Get().PathOf(comp->Material.Path);
	}

	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 4.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	if (comp)
	{
		std::string currentPath;
		if (comp->Material.HasPath())
		{
			currentPath = StringPool::Get().PathOf(comp->Material.Path);
		}

		const auto syncMaterial = [&] {
			auto logical = currentPath;
			if (!Editor::AssetSearch::Normalize(logical, true)) return;
			PhysicsMaterial mat;
			if (!PhysicsMaterial::LoadFromFile(Editor::AssetSearch::DiskPath(logical).string(), mat))
			{
				m_Host.Notify(Wui::Tr("panel.properties.pmat.invalid", "Could not load this physics material."));
				return;
			}
			comp->Friction = mat.Friction;
			comp->Restitution = mat.Restitution;
			comp->FrictionCombine = mat.FrictionCombine;
			comp->RestitutionCombine = mat.RestitutionCombine;
			if (changedFields)
				changedFields->insert(changedFields->end(), { "Friction", "Restitution", "FrictionCombine", "RestitutionCombine" });
			m_Host.MarkDocumentDirty();
		};
		if (!currentPath.empty() && currentPath != oldPath) syncMaterial();

		if (!currentPath.empty())
		{
			const auto editLabel = Wui::Tr("panel.properties.physics_material.edit", "Open Physics Material Editor");
			const auto syncLabel = Wui::Tr("panel.properties.pmat.sync", "Sync from Asset");
			const float editW = ctx.MeasureTextWidth(editLabel, theme.FontSizeTitle) + 16.0f;
			const float syncW = ctx.MeasureTextWidth(syncLabel, theme.FontSizeTitle) + 16.0f;
			const float available = std::max(0.0f, rect.W - 16.0f);
			const bool stacked = editW + syncW + 4.0f > available;
			const Wui::WuiRect editBtnRect { rect.X + 8.0f, y, stacked ? available : editW, 24.0f };
			Wui::Tooltip(ctx, editBtnRect, Wui::Tr("panel.properties.physics_material.edit.tip", "Open this asset in the Physics Material Editor for fine-tuning"));
			if (Wui::Button(ctx, Wui::HashId("pmat.inspector.open"), editBtnRect, editLabel, theme))
			{
				m_Host.OpenPhysicsMaterialEditor(currentPath);
			}

			if (stacked) y += 28.0f;
			const Wui::WuiRect syncBtnRect { editBtnRect.X + (stacked ? 0.0f : editW + 4.0f), y,
				stacked ? available : syncW, 24.0f };
			if (Wui::ButtonEx(ctx, Wui::HashId("pmat.inspector.sync"), syncBtnRect,
				syncLabel, theme, !m_ReadOnly, false,
				Wui::Tr("panel.properties.pmat.sync.tip", "Reload friction and restitution values from the asset.")))
			{
				m_AssetBefore = Schema::ReadStructValue(schema, instance);
				syncMaterial();
			}
			y += 28.0f;
		}
	}

	return (y - rect.Y);
}

float PropertiesPanel::DrawAudioSourceInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* comp = static_cast<World::AudioSourceComponent*>(instance);
	std::string soundPath;
	if (comp && comp->Sound.HasPath())
	{
		soundPath = StringPool::Get().PathOf(comp->Sound.Path);
	}

	const bool hasSound = !soundPath.empty();
	const bool event = Editor::AssetSearch::Matches(soundPath, ".wsound");
	// PostEvent resolves both saved events and raw audio buffers. Do not
	// attempt to deserialize a selected audio file as YAML during painting.
	const std::string& soundEventId = soundPath;
	const auto display = hasSound ? std::filesystem::u8path(soundPath).stem().u8string()
		: Wui::Tr("panel.properties.asset_none", "(none)");
	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::EllipsizeMiddleToWidth(ctx, display,
		std::max(0.0f, rect.W - 24.0f), theme.FontSizeSmall), hasSound ? theme.Accent : theme.TextMuted, theme.FontSizeSmall);
	y += 22.0f;

	const InspectorPresetGrid audioGrid(rect, y, 3, 80.0f);
	const auto btnPlay = audioGrid.Cell(0);
	const auto btnStop = audioGrid.Cell(1);

	const std::string playTooltip = hasSound
		? Wui::TrFormat("panel.properties.audio.preview.tip", "Preview sound: {sound}", { { "sound", soundEventId } })
		: Wui::Tr("panel.properties.audio.empty.tip", "No sound assigned. Bind a sound asset first.");

	Wui::Tooltip(ctx, btnPlay, playTooltip);
	if (Wui::Button(ctx, Wui::HashId("prop.audiosrc.play"), btnPlay, Wui::Tr("panel.properties.audio.preview", "Preview"), theme))
	{
		if (hasSound)
		{
			auto& audio = Audio::AudioSystem::Get();
			if (comp->Spatial3D)
			{
				audio.PostEvent(soundEventId, glm::vec3(0.0f), comp->Volume, comp->Pitch);
			}
			else
			{
				audio.PostEvent2D(soundEventId, comp->Volume, comp->Pitch);
			}
		}
	}

	Wui::Tooltip(ctx, btnStop, Wui::Tr("panel.properties.audio.stop.tip", "Stop sound preview"));
	if (Wui::Button(ctx, Wui::HashId("prop.audiosrc.stop"), btnStop, Wui::Tr("panel.properties.audio.stop", "Stop"), theme))
	{
		Audio::AudioSystem::Get().StopAll(0.05f);
	}

	const auto btnEdit = audioGrid.Cell(2);
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.audiosrc.edit"), btnEdit,
		Wui::Tr("panel.properties.audio.edit_event", "Edit Event"), theme, !hasSound || event, false, ".wsound"))
	{
		if (hasSound)
		{
			m_Host.OpenSoundEventEditor(soundPath);
		}
		else
		{
			m_Host.OpenSoundEventEditor();
		}
	}

	float curY = audioGrid.Bottom();
	float noticeY = curY + 4.0f;
	if (hasSound)
	{
		std::string statusText = Wui::Tr("panel.properties.audio.status_ready", "Status: Ready");
		Wui::Label(ctx, { rect.X + 14.0f, noticeY }, statusText, theme.Success, 10.5f);
	}

	return (noticeY + 20.0f) - rect.Y;
}

float PropertiesPanel::DrawSpriteInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* sprite = static_cast<World::SpriteComponent*>(instance);
	if (!sprite) return height;

	// Pivot Presets
	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.sprite.pivot", "Pivot Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid pivotGrid(rect, y, 3, 76.0f);
	const auto btnCenter = pivotGrid.Cell(0);
	const auto btnFoot = pivotGrid.Cell(1);
	const auto btnTopLeft = pivotGrid.Cell(2);

	Wui::Tooltip(ctx, btnCenter, Wui::Tr("panel.properties.sprite.center.tip", "Set to geometric center (0.5, 0.5)"));
	if (Wui::Button(ctx, Wui::HashId("prop.sprite.pivot_center"), btnCenter, Wui::Tr("panel.properties.sprite.center", "Center (0.5, 0.5)"), theme))
	{
		sprite->Pivot = { 0.5f, 0.5f };
		if (changedFields) changedFields->push_back("Pivot");
	}

	Wui::Tooltip(ctx, btnFoot, Wui::Tr("panel.properties.sprite.feet.tip", "Set to feet center (0.5, 0.0) - for characters standing on the ground"));
	if (Wui::Button(ctx, Wui::HashId("prop.sprite.pivot_foot"), btnFoot, Wui::Tr("panel.properties.sprite.feet", "Feet (0.5, 0.0)"), theme))
	{
		sprite->Pivot = { 0.5f, 0.0f };
		if (changedFields) changedFields->push_back("Pivot");
	}

	Wui::Tooltip(ctx, btnTopLeft, Wui::Tr("panel.properties.sprite.top_left.tip", "Set top-left (0.0, 1.0) for UI or grid tiles"));
	if (Wui::Button(ctx, Wui::HashId("prop.sprite.pivot_topleft"), btnTopLeft, Wui::Tr("panel.properties.sprite.top_left", "Top-Left (0.0, 1.0)"), theme))
	{
		sprite->Pivot = { 0.0f, 1.0f };
		if (changedFields) changedFields->push_back("Pivot");
	}
	y = pivotGrid.Bottom();

	// Quick Flip Toggles
	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.sprite.flip", "Quick Flip:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid flipGrid(rect, y, 2, 80.0f);
	const auto btnFlipX = flipGrid.Cell(0);
	const auto btnFlipY = flipGrid.Cell(1);

	std::string flipXText = Wui::Tr("panel.properties.sprite.flip_x", "Flip X");
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.sprite.flip_x"), btnFlipX, flipXText, theme, true, sprite->FlipX, {}))
	{
		sprite->FlipX = !sprite->FlipX;
		if (changedFields) changedFields->push_back("FlipX");
	}

	std::string flipYText = Wui::Tr("panel.properties.sprite.flip_y", "Flip Y");
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.sprite.flip_y"), btnFlipY, flipYText, theme, true, sprite->FlipY, {}))
	{
		sprite->FlipY = !sprite->FlipY;
		if (changedFields) changedFields->push_back("FlipY");
	}
	y = flipGrid.Bottom();

	// Quick Sorting Layer Presets
	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.sprite.sorting", "Sorting Layer:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid layerGrid(rect, y, 4, 48.0f);
	const auto btnLyrBg = layerGrid.Cell(0);
	const auto btnLyrDef = layerGrid.Cell(1);
	const auto btnLyrEnt = layerGrid.Cell(2);
	const auto btnLyrFg = layerGrid.Cell(3);

	if (Wui::Button(ctx, Wui::HashId("prop.sprite.lyr_bg"), btnLyrBg, "-10", theme))
	{
		sprite->SortingLayer = -10;
		if (changedFields) changedFields->push_back("SortingLayer");
	}
	if (Wui::Button(ctx, Wui::HashId("prop.sprite.lyr_def"), btnLyrDef, "0", theme))
	{
		sprite->SortingLayer = 0;
		if (changedFields) changedFields->push_back("SortingLayer");
	}
	if (Wui::Button(ctx, Wui::HashId("prop.sprite.lyr_ent"), btnLyrEnt, "5", theme))
	{
		sprite->SortingLayer = 5;
		if (changedFields) changedFields->push_back("SortingLayer");
	}
	if (Wui::Button(ctx, Wui::HashId("prop.sprite.lyr_fg"), btnLyrFg, "20", theme))
	{
		sprite->SortingLayer = 20;
		if (changedFields) changedFields->push_back("SortingLayer");
	}
	y = layerGrid.Bottom();

	return (y + 10.0f) - rect.Y;
}

bool PropertiesPanel::IsEditingTargetCollider() const
{
	return m_Host.IsEditingCollider() && m_Host.GetSelectedEntity() == m_Target;
}

void PropertiesPanel::ToggleTargetCollider(bool editing)
{
	if (m_ReadOnly || !m_Target.IsValid() || m_Target.GetScene() != m_Host.GetActiveScene().get()) return;
	// Viewport collider editing is selection based. Only the explicit edit
	// action may transfer that selection from another view to our pinned entity.
	if (editing && m_Host.GetSelectedEntity() != m_Target) m_Host.SetSelectedEntity(m_Target);
	if (m_Host.GetSelectedEntity() == m_Target) m_Host.SetEditingCollider(editing);
}

float PropertiesPanel::DrawCapsuleCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* cap = static_cast<World::CapsuleCollider2DComponent*>(instance);
	if (!cap) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.collider2d.direction", "Direction:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid directionGrid(rect, y, 2, 92.0f);
	const auto btnVert = directionGrid.Cell(0);
	const auto btnHoriz = directionGrid.Cell(1);

	std::string vertText = Wui::Tr("panel.properties.collider2d.vertical", "Vertical");
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.cap2d.vert"), btnVert, vertText, theme, true, cap->Direction == 0, {}))
	{
		cap->Direction = 0;
		if (changedFields) changedFields->push_back("Direction");
	}

	std::string horizText = Wui::Tr("panel.properties.collider2d.horizontal", "Horizontal");
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.cap2d.horiz"), btnHoriz, horizText, theme, true, cap->Direction == 1, {}))
	{
		cap->Direction = 1;
		if (changedFields) changedFields->push_back("Direction");
	}
	y = directionGrid.Bottom();

	const bool editingCollider = IsEditingTargetCollider();
	const Wui::WuiRect btnEditCol { rect.X + 12.0f, y, std::min(220.0f, rect.W - 24.0f), 24.0f };
	std::string editColText = editingCollider ? Wui::Tr("panel.properties.collider2d.done_editing", "Done Editing") : Wui::Tr("panel.properties.collider2d.edit_collider", "Edit Collider");
	Wui::Tooltip(ctx, btnEditCol, Wui::Tr("panel.properties.collider2d.capsule.tip", "Edit the capsule collider in the viewport"));
	if (Wui::Button(ctx, Wui::HashId("prop.cap2d.edit"), btnEditCol, editColText, theme))
	{
		ToggleTargetCollider(!editingCollider);
	}
	y += 28.0f;

	return (y + 10.0f) - rect.Y;
}

float PropertiesPanel::DrawBoxCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	const bool editingCollider = IsEditingTargetCollider();
	const Wui::WuiRect btnEditCol { rect.X + 12.0f, y, std::min(220.0f, rect.W - 24.0f), 24.0f };
	std::string editColText = editingCollider ? Wui::Tr("panel.properties.collider2d.done_editing", "Done Editing") : Wui::Tr("panel.properties.collider2d.edit_collider", "Edit Collider");
	Wui::Tooltip(ctx, btnEditCol, Wui::Tr("panel.properties.collider2d.box.tip", "Edit the box collider in the viewport"));
	if (Wui::Button(ctx, Wui::HashId("prop.box2d.edit"), btnEditCol, editColText, theme))
	{
		ToggleTargetCollider(!editingCollider);
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawCircleCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	const bool editingCollider = IsEditingTargetCollider();
	const Wui::WuiRect btnEditCol { rect.X + 12.0f, y, std::min(220.0f, rect.W - 24.0f), 24.0f };
	std::string editColText = editingCollider ? Wui::Tr("panel.properties.collider2d.done_editing", "Done Editing") : Wui::Tr("panel.properties.collider2d.edit_collider", "Edit Collider");
	Wui::Tooltip(ctx, btnEditCol, Wui::Tr("panel.properties.collider2d.circle.tip", "Edit the circle collider in the viewport"));
	if (Wui::Button(ctx, Wui::HashId("prop.circle2d.edit"), btnEditCol, editColText, theme))
	{
		ToggleTargetCollider(!editingCollider);
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawSpriteAnimatorInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* anim = static_cast<World::SpriteAnimatorComponent*>(instance);
	if (!anim) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.sprite_anim.controls", "Playback Controls:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid playbackGrid(rect, y, 2, 76.0f);
	const auto btnPlay = playbackGrid.Cell(0);
	const auto btnReset = playbackGrid.Cell(1);

	std::string playText = anim->Playing ? Wui::Tr("panel.properties.sprite_anim.pause", "Pause") : Wui::Tr("panel.properties.sprite_anim.play", "Play");
	if (Wui::Button(ctx, Wui::HashId("prop.anim.play"), btnPlay, playText, theme))
	{
		anim->Playing = !anim->Playing;
		if (anim->Playing) anim->Finished = false;
		if (changedFields) changedFields->push_back("Playing");
	}

	if (Wui::Button(ctx, Wui::HashId("prop.anim.reset"), btnReset, Wui::Tr("panel.properties.sprite_anim.reset", "Reset"), theme))
	{
		anim->CurrentTime = 0.0f;
		anim->CurrentFrame = 0;
		anim->Finished = false;
		if (changedFields) { changedFields->push_back("CurrentTime"); changedFields->push_back("CurrentFrame"); }
	}
	y = playbackGrid.Bottom();

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.sprite_anim.mode", "Loop Mode:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid loopGrid(rect, y, 3, 76.0f);
	const auto btnLoop = loopGrid.Cell(0);
	const auto btnOnce = loopGrid.Cell(1);
	const auto btnPing = loopGrid.Cell(2);

	std::string loopStr = Wui::Tr("panel.properties.sprite_anim.loop", "Loop");
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.anim.mode_loop"), btnLoop, loopStr, theme, true, anim->LoopMode == 0, {}))
	{
		anim->LoopMode = 0;
		if (changedFields) changedFields->push_back("LoopMode");
	}

	std::string onceStr = Wui::Tr("panel.properties.sprite_anim.once", "One-shot");
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.anim.mode_once"), btnOnce, onceStr, theme, true, anim->LoopMode == 1, {}))
	{
		anim->LoopMode = 1;
		if (changedFields) changedFields->push_back("LoopMode");
	}

	std::string pingStr = Wui::Tr("panel.properties.sprite_anim.ping", "Ping-pong");
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.anim.mode_ping"), btnPing, pingStr, theme, true, anim->LoopMode == 2, {}))
	{
		anim->LoopMode = 2;
		if (changedFields) changedFields->push_back("LoopMode");
	}
	y = loopGrid.Bottom();

	std::string statusMsg = anim->Playing
		? Wui::TrFormat("panel.properties.sprite_anim.playing", "Playing | Progress: {time}s | Frame {frame}", { { "time", std::to_string(anim->CurrentTime).substr(0, 4) }, { "frame", std::to_string(anim->CurrentFrame) } })
		: (anim->Finished ? Wui::Tr("panel.properties.sprite_anim.finished", "Finished") : Wui::Tr("panel.properties.sprite_anim.paused", "|| Paused"));
	Wui::Label(ctx, { rect.X + 14.0f, y + 2.0f }, statusMsg, anim->Playing ? theme.Accent : theme.TextMuted, 10.5f);
	y += 20.0f;

	return y - rect.Y;
}

float PropertiesPanel::DrawFreeformLight2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* light = static_cast<World::FreeformLight2DComponent*>(instance);
	if (!light) return height;

	auto pts = light->GetLocalPolygon();
	std::string summary = Wui::TrFormat("panel.properties.freeform2d.summary", "2D Freeform Shape ({count} vertices):", { { "count", std::to_string(pts.size()) } });
	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, summary, theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid lightGrid(rect, y, 3, 100.0f);
	const auto btnTrapezoid = lightGrid.Cell(0);
	const auto btnCone = lightGrid.Cell(1);
	const auto btnDiamond = lightGrid.Cell(2);

		Wui::Tooltip(ctx, btnTrapezoid, Wui::Tr("panel.properties.freeform2d.trapezoid.tip", "Trapezoid preset: -1,-0.7;1,-0.7;0.6,0.8;-0.6,0.8"));
	if (Wui::Button(ctx, Wui::HashId("prop.freeform.preset_trapezoid"), btnTrapezoid, Wui::Tr("panel.properties.freeform2d.trapezoid", "Trapezoid Light Area"), theme))
	{
		light->Points = StringPool::Get().InternName("-1,-0.7;1,-0.7;0.6,0.8;-0.6,0.8");
		m_Host.MarkDocumentDirty();
		if (changedFields) changedFields->push_back("Points");
	}

		Wui::Tooltip(ctx, btnCone, Wui::Tr("panel.properties.freeform2d.cone.tip", "Cone preset: 0,-1;1.2,1;-1.2,1"));
	if (Wui::Button(ctx, Wui::HashId("prop.freeform.preset_cone"), btnCone, Wui::Tr("panel.properties.freeform2d.cone", "Spot Light Cone"), theme))
	{
		light->Points = StringPool::Get().InternName("0,-1;1.2,1;-1.2,1");
		m_Host.MarkDocumentDirty();
		if (changedFields) changedFields->push_back("Points");
	}

		Wui::Tooltip(ctx, btnDiamond, Wui::Tr("panel.properties.freeform2d.diamond.tip", "Diamond preset: 0,-1;1,0;0,1;-1,0"));
	if (Wui::Button(ctx, Wui::HashId("prop.freeform.preset_diamond"), btnDiamond, Wui::Tr("panel.properties.freeform2d.diamond", "Diamond Skylight"), theme))
	{
		light->Points = StringPool::Get().InternName("0,-1;1,0;0,1;-1,0");
		m_Host.MarkDocumentDirty();
		if (changedFields) changedFields->push_back("Points");
	}
	y = lightGrid.Bottom();

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawTilemapInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* tmComp = static_cast<World::TilemapComponent*>(instance);
	if (!tmComp) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.tilemap.topology", "Grid Topology:"), theme.TextMuted, 11.0f);
	y += 20.0f;

	const InspectorPresetGrid topologyGrid(rect, y, 4, 104.0f);
	struct TopoPreset { const char* id; std::string label; uint8_t type; float cw; float ch; };
	const TopoPreset topos[4] = {
		{ "prop.tm.topo_ortho", Wui::Tr("panel.properties.tilemap.ortho", "Orthographic"), 0, 1.0f, 1.0f },
		{ "prop.tm.topo_iso",   Wui::Tr("panel.properties.tilemap.iso", "Isometric 2.5D"), 1, 1.5f, 0.75f },
		{ "prop.tm.topo_hexp",  Wui::Tr("panel.properties.tilemap.pointy", "Pointy Hex"), 2, 1.0f, 1.0f },
		{ "prop.tm.topo_hexf",  Wui::Tr("panel.properties.tilemap.flat", "Flat Hex"), 3, 1.0f, 1.0f }
	};
	for (int i = 0; i < 4; ++i)
	{
		const auto bRect = topologyGrid.Cell(i);
		auto btnTheme = theme;
		if (tmComp->GridType == topos[i].type)
		{
			btnTheme.ButtonBg = theme.ActiveBg;
			btnTheme.Border = theme.Accent;
		}
		if (Wui::Button(ctx, Wui::HashId(topos[i].id), bRect, topos[i].label, btnTheme))
		{
			tmComp->GridType = topos[i].type;
			tmComp->CellSize = { topos[i].cw, topos[i].ch };
			tmComp->ShowGrid = true;
			if (changedFields)
			{
				changedFields->push_back("GridType");
				changedFields->push_back("CellSize");
				changedFields->push_back("ShowGrid");
			}
		}
	}
	y = topologyGrid.Bottom();

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.tilemap.collision", "Collider Mode:"), theme.TextMuted, 11.0f);
	y += 20.0f;

	const InspectorPresetGrid colliderGrid(rect, y, 3, 108.0f);
	struct ColPreset { const char* id; std::string label; std::string tip; uint8_t type; };
	const ColPreset colliders[3] = {
		{ "prop.tm.col_merged", Wui::Tr("panel.properties.tilemap.merged", "Greedy Rectangles"), Wui::Tr("panel.properties.tilemap.merged.tip", "Merge adjacent solid tiles into boxes."), 0 },
		{ "prop.tm.col_chain",  Wui::Tr("panel.properties.tilemap.chain", "Edge Chain"),   Wui::Tr("panel.properties.tilemap.chain.tip", "Use a continuous chain along the tile edges."), 1 },
		{ "prop.tm.col_none",   Wui::Tr("panel.properties.tilemap.none", "No Collision"),   Wui::Tr("panel.properties.tilemap.none.tip", "Disable tile collisions."), 2 }
	};
	for (int i = 0; i < 3; ++i)
	{
		const auto bRect = colliderGrid.Cell(i);
		auto btnTheme = theme;
		if (tmComp->ColliderType == colliders[i].type)
		{
			btnTheme.ButtonBg = theme.ActiveBg;
			btnTheme.Border = theme.Accent;
		}
		Wui::Tooltip(ctx, bRect, colliders[i].tip);
		if (Wui::Button(ctx, Wui::HashId(colliders[i].id), bRect, colliders[i].label, btnTheme))
		{
			tmComp->ColliderType = colliders[i].type;
			tmComp->GenerateCollision = (colliders[i].type != 2);
			m_Host.MarkDocumentDirty();
			if (changedFields)
			{
				changedFields->push_back("ColliderType");
				changedFields->push_back("GenerateCollision");
			}
		}
	}
	y = colliderGrid.Bottom();

	const std::string tmPath = tmComp->Tilemap.HasPath() ? StringPool::Get().PathOf(tmComp->Tilemap.Path) : "";

	const Wui::WuiRect btnOpen { rect.X + 12.0f, y, std::min(220.0f, rect.W - 24.0f), 24.0f };
	Wui::Tooltip(ctx, btnOpen, tmPath.empty() ? Wui::Tr("panel.properties.tilemap.unbound", "No tilemap asset is linked")
		: Wui::TrFormat("panel.properties.tilemap.open.tip", "Open in Tilemap Workbench: {path}", { { "path", tmPath } }));
	if (Wui::Button(ctx, Wui::HashId("prop.tilemap.open"), btnOpen, Wui::Tr("panel.properties.tilemap.open", "Open Tilemap Editor"), theme))
	{
		if (!tmPath.empty())
			m_Host.OpenTilemapEditor(tmPath);
	}
	y += 28.0f;

	if (!tmPath.empty())
	{
		if (auto tm = Tilemap::GetOrLoad(tmPath))
		{
			const size_t mergedCount = tm->ComputeMergedColliderRects().size();
			const std::string colModeStr = tmComp->ColliderType == 0
				? Wui::TrFormat("panel.properties.tilemap.box_count", "Merged rectangles ({count})",
					{ { "count", std::to_string(mergedCount) } })
				: (tmComp->ColliderType == 1 ? colliders[1].label : colliders[2].label);
			const auto summary = Wui::TrFormat("panel.properties.tilemap.summary",
				"Grid: {size} | Painted tiles: {count} | Collision: {mode}",
				{ { "size", std::to_string(tm->GetWidth()) + "x" + std::to_string(tm->GetHeight()) },
				  { "count", std::to_string(tm->CountPaintedTiles()) }, { "mode", colModeStr } });
			Wui::LiteralLabel(ctx, { rect.X + 12.0f, y, rect.W - 24.0f, 20.0f }, summary, theme.Accent, theme.FontSizeCaption);
			y += 20.0f;
		}
	}

	return y - rect.Y;
}


float PropertiesPanel::DrawPixelPerfectCameraInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* ppc = static_cast<World::PixelPerfectCameraComponent*>(instance);
	if (!ppc) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.pixel_camera.presets", "Common retro pixel resolution presets:"), theme.TextMuted, 11.0f);
	y += 20.0f;

	const InspectorPresetGrid resolutionGrid(rect, y, 4, 84.0f);
	struct ResPreset { const char* id; const char* label; int w; int h; };
	const ResPreset presets[4] = {
		{ "prop.ppc.320", "320x180", 320, 180 },
		{ "prop.ppc.640", "640x360", 640, 360 },
		{ "prop.ppc.256", "256x240", 256, 240 },
		{ "prop.ppc.160", "160x144", 160, 144 }
	};
	for (int i = 0; i < 4; ++i)
	{
		const auto bRect = resolutionGrid.Cell(i);
		if (Wui::Button(ctx, Wui::HashId(presets[i].id), bRect, presets[i].label, theme))
		{
			ppc->ReferenceResolution = { presets[i].w, presets[i].h };
			if (changedFields) changedFields->push_back("ReferenceResolution");
		}
	}
	y = resolutionGrid.Bottom();

	const auto status = Wui::TrFormat("panel.properties.pixel_camera.status", "Scale: {scale}x | {ppu} px/m | Pixel snap: {snap}",
		{ { "scale", std::to_string(ppc->CurrentScale) }, { "ppu", std::to_string(ppc->PixelsPerUnit) },
		  { "snap", ppc->SnapToPixelGrid ? Wui::Tr("panel.properties.pixel_camera.on", "On")
			: Wui::Tr("panel.properties.pixel_camera.off", "Off") } });
	Wui::LiteralLabel(ctx, { rect.X + 12.0f, y, rect.W - 24.0f, 20.0f }, status, theme.Accent, theme.FontSizeCaption);
	y += 20.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawParallaxLayerInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* plx = static_cast<World::ParallaxLayerComponent*>(instance);
	if (!plx) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.pixel_camera.scroll", "ScrollFactor:"), theme.TextMuted, 11.0f);
	y += 20.0f;

	const InspectorPresetGrid parallaxGrid(rect, y, 4, 56.0f);
	struct PlxPreset { const char* id; const char* label; float fx; float fy; };
	const PlxPreset presets[4] = {
		{ "prop.plx.sky", "0.0", 0.0f, 0.0f },
		{ "prop.plx.far", "0.2", 0.2f, 0.1f },
		{ "prop.plx.mid", "0.5", 0.5f, 0.3f },
		{ "prop.plx.fg",  "1.2", 1.2f, 1.0f }
	};
	for (int i = 0; i < 4; ++i)
	{
		const auto bRect = parallaxGrid.Cell(i);
		if (Wui::Button(ctx, Wui::HashId(presets[i].id), bRect, presets[i].label, theme))
		{
			plx->ScrollFactor = { presets[i].fx, presets[i].fy };
			if (changedFields) changedFields->push_back("ScrollFactor");
		}
	}
	y = parallaxGrid.Bottom();

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawPolygonCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* poly = static_cast<World::PolygonCollider2DComponent*>(instance);
	if (!poly) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.collider2d.presets", "Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid shapeGrid(rect, y, 4, 72.0f);
	const auto btnTri = shapeGrid.Cell(0);
	const auto btnQuad = shapeGrid.Cell(1);
	const auto btnPenta = shapeGrid.Cell(2);
	const auto btnStar = shapeGrid.Cell(3);

	if (Wui::Button(ctx, Wui::HashId("prop.poly2d.preset_tri"), btnTri, Wui::Tr("panel.properties.collider2d.triangle", "Triangle"), theme))
	{
		poly->SetPoints({ { -0.5f, -0.5f }, { 0.5f, -0.5f }, { 0.0f, 0.5f } });
		if (changedFields) changedFields->push_back("Points");
	}
	if (Wui::Button(ctx, Wui::HashId("prop.poly2d.preset_quad"), btnQuad, Wui::Tr("panel.properties.collider2d.rectangle", "Rectangle"), theme))
	{
		poly->SetPoints({ { -0.5f, -0.5f }, { 0.5f, -0.5f }, { 0.5f, 0.5f }, { -0.5f, 0.5f } });
		if (changedFields) changedFields->push_back("Points");
	}
	if (Wui::Button(ctx, Wui::HashId("prop.poly2d.preset_penta"), btnPenta, Wui::Tr("panel.properties.collider2d.pentagon", "Pentagon"), theme))
	{
		std::vector<glm::vec2> pts;
		for (int i = 0; i < 5; ++i)
		{
			float angle = glm::radians(90.0f + i * 72.0f);
			pts.push_back({ 0.5f * std::cos(angle), 0.5f * std::sin(angle) });
		}
		poly->SetPoints(pts);
		if (changedFields) changedFields->push_back("Points");
	}
	if (Wui::Button(ctx, Wui::HashId("prop.poly2d.preset_star"), btnStar, Wui::Tr("panel.properties.collider2d.star", "Star"), theme))
	{
		std::vector<glm::vec2> pts;
		for (int i = 0; i < 10; ++i)
		{
			float angle = glm::radians(90.0f + i * 36.0f);
			float r = (i % 2 == 0) ? 0.6f : 0.25f;
			pts.push_back({ r * std::cos(angle), r * std::sin(angle) });
		}
		poly->SetPoints(pts);
		if (changedFields) changedFields->push_back("Points");
	}
	y = shapeGrid.Bottom();

	const bool editingCollider = IsEditingTargetCollider();
	const Wui::WuiRect btnEditCol { rect.X + 12.0f, y, std::min(220.0f, rect.W - 24.0f), 24.0f };
	std::string editColText = editingCollider ? Wui::Tr("panel.properties.collider2d.done_editing", "Done Editing") : Wui::Tr("panel.properties.collider2d.edit_polygon", "Edit Polygon");
	Wui::Tooltip(ctx, btnEditCol, Wui::Tr("panel.properties.collider2d.polygon.tip", "Edit the polygon collider in the viewport"));
	if (Wui::Button(ctx, Wui::HashId("prop.poly2d.edit"), btnEditCol, editColText, theme))
	{
		ToggleTargetCollider(!editingCollider);
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawChainCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* chain = static_cast<World::ChainCollider2DComponent*>(instance);
	if (!chain) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.collider2d.presets", "Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid chainGrid(rect, y, 4, 72.0f);
	const auto btnFlat = chainGrid.Cell(0);
	const auto btnSlope = chainGrid.Cell(1);
	const auto btnValley = chainGrid.Cell(2);
	const auto btnWave = chainGrid.Cell(3);

	if (Wui::Button(ctx, Wui::HashId("prop.chain2d.preset_flat"), btnFlat, Wui::Tr("panel.properties.collider2d.flat", "Flat Ground"), theme))
	{
		chain->SetPoints({ { -3.0f, 0.0f }, { -1.0f, 0.0f }, { 1.0f, 0.0f }, { 3.0f, 0.0f } });
		chain->Loop = false;
		if (changedFields) { changedFields->push_back("Points"); changedFields->push_back("Loop"); }
	}
	if (Wui::Button(ctx, Wui::HashId("prop.chain2d.preset_slope"), btnSlope, Wui::Tr("panel.properties.collider2d.slope", "Slope"), theme))
	{
		chain->SetPoints({ { -3.0f, -1.0f }, { -1.0f, 0.0f }, { 1.0f, 1.0f }, { 3.0f, 2.0f } });
		chain->Loop = false;
		if (changedFields) { changedFields->push_back("Points"); changedFields->push_back("Loop"); }
	}
	if (Wui::Button(ctx, Wui::HashId("prop.chain2d.preset_valley"), btnValley, Wui::Tr("panel.properties.collider2d.valley", "U-Shaped Valley"), theme))
	{
		chain->SetPoints({ { -3.0f, 2.0f }, { -1.5f, 0.0f }, { 1.5f, 0.0f }, { 3.0f, 2.0f } });
		chain->Loop = false;
		if (changedFields) { changedFields->push_back("Points"); changedFields->push_back("Loop"); }
	}
	if (Wui::Button(ctx, Wui::HashId("prop.chain2d.preset_wave"), btnWave, Wui::Tr("panel.properties.collider2d.waves", "Waves"), theme))
	{
		chain->SetPoints({ { -3.0f, 0.0f }, { -1.5f, 1.0f }, { 0.0f, 0.0f }, { 1.5f, -1.0f }, { 3.0f, 0.0f } });
		chain->Loop = false;
		if (changedFields) { changedFields->push_back("Points"); changedFields->push_back("Loop"); }
	}
	y = chainGrid.Bottom();

	const bool editingCollider = IsEditingTargetCollider();
	const Wui::WuiRect btnEditCol { rect.X + 12.0f, y, std::min(220.0f, rect.W - 24.0f), 24.0f };
	std::string editColText = editingCollider ? Wui::Tr("panel.properties.collider2d.done_editing", "Done Editing") : Wui::Tr("panel.properties.collider2d.edit_chain", "Edit Chain");
	Wui::Tooltip(ctx, btnEditCol, Wui::Tr("panel.properties.collider2d.chain.tip", "Edit the chain collider in the viewport"));
	if (Wui::Button(ctx, Wui::HashId("prop.chain2d.edit"), btnEditCol, editColText, theme))
	{
		ToggleTargetCollider(!editingCollider);
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawCompositeCollider2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* comp = static_cast<World::CompositeCollider2DComponent*>(instance);
	if (!comp) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.comp2d.geometry", "Geometry Type:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid geometryGrid(rect, y, 2, 112.0f);
	const auto btnPoly = geometryGrid.Cell(0);
	const auto btnChain = geometryGrid.Cell(1);

	const std::string polyText = (comp->GeometryType == 0) ? Wui::Tr("panel.properties.comp2d.polygons_active", "* Polygons") : Wui::Tr("panel.properties.comp2d.polygons", "Polygons");
	const std::string chainText = (comp->GeometryType == 1) ? Wui::Tr("panel.properties.comp2d.chain_active", "* OutlineChain") : Wui::Tr("panel.properties.comp2d.chain", "OutlineChain");

	Wui::Tooltip(ctx, btnPoly, Wui::Tr("panel.properties.comp2d.polygons.tip", "Merge into a polygon union (Box2D polygon collider)"));
	if (Wui::Button(ctx, Wui::HashId("prop.comp2d.geom_poly"), btnPoly, polyText, theme))
	{
		comp->GeometryType = 0;
		if (changedFields) changedFields->push_back("GeometryType");
		m_Host.MarkDocumentDirty();
	}

	Wui::Tooltip(ctx, btnChain, Wui::Tr("panel.properties.comp2d.chain.tip", "Merge into a closed outline chain (Box2D chain collider)"));
	if (Wui::Button(ctx, Wui::HashId("prop.comp2d.geom_chain"), btnChain, chainText, theme))
	{
		comp->GeometryType = 1;
		if (changedFields) changedFields->push_back("GeometryType");
		m_Host.MarkDocumentDirty();
	}
	y = geometryGrid.Bottom();

	int boxCount = 0;
	int circleCount = 0;
	int capsuleCount = 0;
	int polyCount = 0;
	int totalColliders = 0;

	if (entity.IsValid() && entity.GetScene())
	{
		const entt::registry& reg = static_cast<const Scene*>(entity.GetScene())->GetRegistry();
		std::unordered_set<entt::entity> visited;
		std::vector<entt::entity> stack;
		stack.push_back(static_cast<entt::entity>(entity));

		while (!stack.empty())
		{
			entt::entity curr = stack.back();
			stack.pop_back();

			if (!reg.valid(curr) || visited.count(curr))
				continue;
			visited.insert(curr);

			if (reg.all_of<BoxCollider2DComponent>(curr)) { ++boxCount; ++totalColliders; }
			if (reg.all_of<CircleCollider2DComponent>(curr)) { ++circleCount; ++totalColliders; }
			if (reg.all_of<CapsuleCollider2DComponent>(curr)) { ++capsuleCount; ++totalColliders; }
			if (reg.all_of<PolygonCollider2DComponent>(curr)) { ++polyCount; ++totalColliders; }

			const auto& children = Hierarchy::ChildrenOf(reg, curr);
			for (entt::entity child : children)
			{
				if (reg.valid(child))
					stack.push_back(child);
			}
		}
	}

	const float cardW = std::max(200.0f, rect.W - 24.0f);
	const float cardH = (totalColliders > 0) ? 52.0f : 44.0f;
	const Wui::WuiRect cardRect { rect.X + 12.0f, y, cardW, cardH };
	Wui::PanelBackground(ctx, cardRect, theme.PanelBg, 4.0f);
	Wui::HighlightOutline(ctx, cardRect, (totalColliders > 0) ? theme.Success : theme.Border, 4.0f, 1.0f);

	if (totalColliders > 0)
	{
		std::string summary = Wui::TrFormat("panel.properties.comp2d.summary", "Aggregated {total} (Box:{box}, Poly:{poly}, Circle:{circle}, Cap:{cap})", { { "total", std::to_string(totalColliders) }, { "box", std::to_string(boxCount) }, { "poly", std::to_string(polyCount) }, { "circle", std::to_string(circleCount) }, { "cap", std::to_string(capsuleCount) } });
		Wui::Label(ctx, { cardRect.X + 10.0f, cardRect.Y + 6.0f }, summary, theme.Success, 11.5f);

		std::string geomNote = (comp->GeometryType == 0)
			? Wui::Tr("panel.properties.comp2d.polygon_target", "Composite target: polygon union (Polygons mode)")
			: Wui::Tr("panel.properties.comp2d.chain_target", "Composite target: closed outline (OutlineChain mode)");
		Wui::Label(ctx, { cardRect.X + 10.0f, cardRect.Y + 28.0f }, geomNote, theme.TextMuted, 10.5f);
	}
	else
	{
		Wui::Label(ctx, { cardRect.X + 10.0f, cardRect.Y + 6.0f }, Wui::Tr("panel.properties.comp2d.empty", "No sub-colliders aggregated yet"), theme.Warning, 11.5f);
		Wui::Label(ctx, { cardRect.X + 10.0f, cardRect.Y + 24.0f }, Wui::Tr("panel.properties.comp2d.shapes", "Shape: Box/Polygon"), theme.TextMuted, 10.5f);
	}
	y += cardH + 8.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawPlatformEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* effector = static_cast<World::PlatformEffector2DComponent*>(instance);
	if (!effector) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.collider2d.presets", "Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid platformGrid(rect, y, 2, 120.0f);
	const auto btn180 = platformGrid.Cell(0);
	const auto btn90 = platformGrid.Cell(1);

	if (Wui::Button(ctx, Wui::HashId("prop.plat2d.preset_180"), btn180, Wui::Tr("panel.properties.plat2d.preset_180", "Upper hemisphere 180 deg"), theme))
	{
		effector->SurfaceArc = 180.0f;
		effector->RotationalOffset = 0.0f;
		effector->OneWay = true;
		if (changedFields) { changedFields->push_back("SurfaceArc"); changedFields->push_back("RotationalOffset"); changedFields->push_back("OneWay"); }
	}
	if (Wui::Button(ctx, Wui::HashId("prop.plat2d.preset_90"), btn90, Wui::Tr("panel.properties.plat2d.preset_90", "Vertical top 90 deg"), theme))
	{
		effector->SurfaceArc = 90.0f;
		effector->RotationalOffset = 0.0f;
		effector->OneWay = true;
		if (changedFields) { changedFields->push_back("SurfaceArc"); changedFields->push_back("RotationalOffset"); changedFields->push_back("OneWay"); }
	}
	y = platformGrid.Bottom();

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawPointLight2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* light = static_cast<World::PointLight2DComponent*>(instance);
	if (!light) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.light2d.presets", "Light Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid lightGrid(rect, y, 3, 104.0f);
	const auto btnTorch = lightGrid.Cell(0);
	const auto btnCrystal = lightGrid.Cell(1);
	const auto btnSpot = lightGrid.Cell(2);

	Wui::Tooltip(ctx, btnTorch, Wui::Tr("panel.properties.light2d.preset_torch.tip", "(Intensity=1.8, OuterRadius=5.5m, 360 deg)"));
	if (Wui::Button(ctx, Wui::HashId("prop.light2d.preset_torch"), btnTorch, Wui::Tr("panel.properties.light2d.torch", "Torch Warm Light"), theme))
	{
		light->Color = { 1.0f, 0.62f, 0.22f };
		light->Intensity = 1.8f;
		light->InnerRadius = 0.4f;
		light->OuterRadius = 5.5f;
		light->InnerAngle = 360.0f;
		light->OuterAngle = 360.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Color");
			changedFields->push_back("Intensity");
			changedFields->push_back("InnerRadius");
			changedFields->push_back("OuterRadius");
			changedFields->push_back("InnerAngle");
			changedFields->push_back("OuterAngle");
		}
	}

	Wui::Tooltip(ctx, btnCrystal, Wui::Tr("panel.properties.light2d.preset_crystal.tip", "(Intensity=1.5, OuterRadius=4.5m, 360 deg)"));
	if (Wui::Button(ctx, Wui::HashId("prop.light2d.preset_crystal"), btnCrystal, Wui::Tr("panel.properties.light2d.crystal", "Magic Crystal"), theme))
	{
		light->Color = { 0.25f, 0.82f, 1.0f };
		light->Intensity = 1.5f;
		light->InnerRadius = 0.3f;
		light->OuterRadius = 4.5f;
		light->InnerAngle = 360.0f;
		light->OuterAngle = 360.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Color");
			changedFields->push_back("Intensity");
			changedFields->push_back("InnerRadius");
			changedFields->push_back("OuterRadius");
			changedFields->push_back("InnerAngle");
			changedFields->push_back("OuterAngle");
		}
	}

	Wui::Tooltip(ctx, btnSpot, Wui::Tr("panel.properties.light2d.preset_spot.tip", "(Intensity=2.0, OuterRadius=8.0m, 32-65 deg)"));
	if (Wui::Button(ctx, Wui::HashId("prop.light2d.preset_spot"), btnSpot, Wui::Tr("panel.properties.light2d.spot", "Cone Flashlight"), theme))
	{
		light->Color = { 0.95f, 0.96f, 0.85f };
		light->Intensity = 2.0f;
		light->InnerRadius = 0.2f;
		light->OuterRadius = 8.0f;
		light->InnerAngle = 32.0f;
		light->OuterAngle = 65.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Color");
			changedFields->push_back("Intensity");
			changedFields->push_back("InnerRadius");
			changedFields->push_back("OuterRadius");
			changedFields->push_back("InnerAngle");
			changedFields->push_back("OuterAngle");
		}
	}
	y = lightGrid.Bottom();

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawGlobalLight2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* globalLight = static_cast<World::GlobalLight2DComponent*>(instance);
	if (!globalLight) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.light2d.atmosphere", "Atmosphere Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid atmosphereGrid(rect, y, 4, 80.0f);
	const auto btnDay = atmosphereGrid.Cell(0);
	const auto btnDusk = atmosphereGrid.Cell(1);
	const auto btnDungeon = atmosphereGrid.Cell(2);
	const auto btnNight = atmosphereGrid.Cell(3);

	Wui::Tooltip(ctx, btnDay, Wui::Tr("panel.properties.light2d.day.tip", "(Intensity=1.0, DirectionIntensity=0.15)"));
	if (Wui::Button(ctx, Wui::HashId("prop.glight2d.preset_day"), btnDay, Wui::Tr("panel.properties.light2d.day", "Clear Day"), theme))
	{
		globalLight->Color = { 1.0f, 1.0f, 1.0f };
		globalLight->Intensity = 1.0f;
		globalLight->DirectionIntensity = 0.15f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Color");
			changedFields->push_back("Intensity");
			changedFields->push_back("DirectionIntensity");
		}
	}

	Wui::Tooltip(ctx, btnDusk, Wui::Tr("panel.properties.light2d.sunset.tip", "(Intensity=0.8, Direction=(-0.6, -0.8), DirectionIntensity=0.45)"));
	if (Wui::Button(ctx, Wui::HashId("prop.glight2d.preset_dusk"), btnDusk, Wui::Tr("panel.properties.light2d.sunset", "Sunset"), theme))
	{
		globalLight->Color = { 1.0f, 0.72f, 0.48f };
		globalLight->Intensity = 0.8f;
		globalLight->Direction = { -0.6f, -0.8f };
		globalLight->DirectionIntensity = 0.45f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Color");
			changedFields->push_back("Intensity");
			changedFields->push_back("Direction");
			changedFields->push_back("DirectionIntensity");
		}
	}

	Wui::Tooltip(ctx, btnDungeon, Wui::Tr("panel.properties.light2d.dungeon.tip", "(Intensity=0.45, DirectionIntensity=0.35)"));
	if (Wui::Button(ctx, Wui::HashId("prop.glight2d.preset_dungeon"), btnDungeon, Wui::Tr("panel.properties.light2d.dungeon", "Dark Dungeon"), theme))
	{
		globalLight->Color = { 0.22f, 0.25f, 0.35f };
		globalLight->Intensity = 0.45f;
		globalLight->DirectionIntensity = 0.35f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Color");
			changedFields->push_back("Intensity");
			changedFields->push_back("DirectionIntensity");
		}
	}

	Wui::Tooltip(ctx, btnNight, Wui::Tr("panel.properties.light2d.night.tip", "(Intensity=0.55, Direction=(0.3, -0.95), DirectionIntensity=0.4)"));
	if (Wui::Button(ctx, Wui::HashId("prop.glight2d.preset_night"), btnNight, Wui::Tr("panel.properties.light2d.night", "Quiet Moonlit Night"), theme))
	{
		globalLight->Color = { 0.35f, 0.48f, 0.75f };
		globalLight->Intensity = 0.55f;
		globalLight->Direction = { 0.3f, -0.95f };
		globalLight->DirectionIntensity = 0.4f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Color");
			changedFields->push_back("Intensity");
			changedFields->push_back("Direction");
			changedFields->push_back("DirectionIntensity");
		}
	}
	y = atmosphereGrid.Bottom();

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawShadowCaster2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* caster = static_cast<World::ShadowCaster2DComponent*>(instance);
	if (!caster) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.shadow2d.hull", "Hull Shape:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid hullGrid(rect, y, 2, 92.0f);
	const auto btnShapeBox = hullGrid.Cell(0);
	const auto btnShapePoly = hullGrid.Cell(1);

	const std::string boxText = Wui::Tr("panel.properties.shadow2d.box", "Box");
	Wui::Tooltip(ctx, btnShapeBox, Wui::Tr("panel.properties.shadow2d.box.tip", "Size (ShapeType=0)"));
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.shadow2d.shape_box"), btnShapeBox, boxText, theme, true, caster->ShapeType == 0, {}))
	{
		caster->ShapeType = 0;
		m_Host.MarkDocumentDirty();
		if (changedFields) changedFields->push_back("ShapeType");
	}

	const std::string polyText = Wui::Tr("panel.properties.shadow2d.polygon", "Polygon");
	Wui::Tooltip(ctx, btnShapePoly, Wui::Tr("panel.properties.shadow2d.polygon.tip", "Points (ShapeType=1)"));
	if (Wui::ButtonEx(ctx, Wui::HashId("prop.shadow2d.shape_poly"), btnShapePoly, polyText, theme, true, caster->ShapeType == 1, {}))
	{
		caster->ShapeType = 1;
		if (!caster->Points.IsValid())
		{
			caster->SetPoints({ { -0.5f, -0.5f }, { 0.5f, -0.5f }, { 0.5f, 0.5f }, { -0.5f, 0.5f } });
			if (changedFields) changedFields->push_back("Points");
		}
		m_Host.MarkDocumentDirty();
		if (changedFields) changedFields->push_back("ShapeType");
	}
	y = hullGrid.Bottom();

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.shadow2d.presets", "Polygon Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const InspectorPresetGrid polygonGrid(rect, y, 3, 92.0f);
	const auto btnSquare = polygonGrid.Cell(0);
	const auto btnOctagon = polygonGrid.Cell(1);
	const auto btnLWall = polygonGrid.Cell(2);

	Wui::Tooltip(ctx, btnSquare, Wui::Tr("panel.properties.shadow2d.square.tip", "Generate a 1x1 square shadow outline and switch to polygon mode"));
	if (Wui::Button(ctx, Wui::HashId("prop.shadow2d.preset_square"), btnSquare, Wui::Tr("panel.properties.shadow2d.square", "Square"), theme))
	{
		caster->ShapeType = 1;
		caster->SetPoints({ { -0.5f, -0.5f }, { 0.5f, -0.5f }, { 0.5f, 0.5f }, { -0.5f, 0.5f } });
		m_Host.MarkDocumentDirty();
		if (changedFields) { changedFields->push_back("ShapeType"); changedFields->push_back("Points"); }
	}

	Wui::Tooltip(ctx, btnOctagon, Wui::Tr("panel.properties.shadow2d.octagon.tip", "Generate an 8-vertex octagonal shadow outline and switch to polygon mode"));
	if (Wui::Button(ctx, Wui::HashId("prop.shadow2d.preset_octagon"), btnOctagon, Wui::Tr("panel.properties.shadow2d.octagon", "Octagonal Prism"), theme))
	{
		std::vector<glm::vec2> pts;
		pts.reserve(8);
		for (int i = 0; i < 8; ++i)
		{
			float angle = glm::radians(22.5f + static_cast<float>(i) * 45.0f);
			pts.push_back({ 0.5f * std::cos(angle), 0.5f * std::sin(angle) });
		}
		caster->ShapeType = 1;
		caster->SetPoints(pts);
		m_Host.MarkDocumentDirty();
		if (changedFields) { changedFields->push_back("ShapeType"); changedFields->push_back("Points"); }
	}

	Wui::Tooltip(ctx, btnLWall, Wui::Tr("panel.properties.shadow2d.wall.tip", "Generate a 6-vertex L-shaped wall shadow outline and switch to polygon mode"));
	if (Wui::Button(ctx, Wui::HashId("prop.shadow2d.preset_lwall"), btnLWall, Wui::Tr("panel.properties.shadow2d.wall", "L-Shaped Wall"), theme))
	{
		caster->ShapeType = 1;
		caster->SetPoints({
			{ -0.5f, -0.5f },
			{  0.5f, -0.5f },
			{  0.5f, -0.15f },
			{ -0.15f, -0.15f },
			{ -0.15f,  0.5f },
			{ -0.5f,  0.5f }
		});
		m_Host.MarkDocumentDirty();
		if (changedFields) { changedFields->push_back("ShapeType"); changedFields->push_back("Points"); }
	}
	y = polygonGrid.Bottom();

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawDistanceJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* joint = static_cast<World::DistanceJoint2DComponent*>(instance);
	if (!joint) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.joint2d.distance", "Distance Joint Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const float gap = 6.0f;
	const float btnH = 22.0f;
	const float availW = std::max(270.0f, rect.W - 24.0f);
	const float btnW = (availW - gap * 2.0f) / 3.0f;
	const Wui::WuiRect btnRigid  { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnSpring { rect.X + 12.0f + btnW + gap, y, btnW, btnH };
	const Wui::WuiRect btnRope   { rect.X + 12.0f + (btnW + gap) * 2.0f, y, btnW, btnH };

	Wui::Tooltip(ctx, btnRigid, Wui::Tr("panel.properties.joint2d.rigid.tip", "Rigid: no spring (EnableSpring=false, Hertz=0.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.dist2d.preset_rigid"), btnRigid, Wui::Tr("panel.properties.joint2d.rigid", "Rigid"), theme))
	{
		joint->EnableSpring = false;
		joint->Hertz = 0.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableSpring");
			changedFields->push_back("Hertz");
		}
	}

	Wui::Tooltip(ctx, btnSpring, Wui::Tr("panel.properties.joint2d.spring.tip", "Spring: 5 Hz (EnableSpring=true, Hertz=5.0, DampingRatio=0.7)"));
	if (Wui::Button(ctx, Wui::HashId("prop.dist2d.preset_spring"), btnSpring, Wui::Tr("panel.properties.joint2d.spring", "Spring 5Hz"), theme))
	{
		joint->EnableSpring = true;
		joint->Hertz = 5.0f;
		joint->DampingRatio = 0.7f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableSpring");
			changedFields->push_back("Hertz");
			changedFields->push_back("DampingRatio");
		}
	}

	Wui::Tooltip(ctx, btnRope, Wui::Tr("panel.properties.joint2d.rope.tip", "Rope: 0-3 m (EnableLimit=true, MinDistance=0.0, MaxDistance=3.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.dist2d.preset_rope"), btnRope, Wui::Tr("panel.properties.joint2d.rope", "Limit"), theme))
	{
		joint->EnableLimit = true;
		joint->MinDistance = 0.0f;
		joint->MaxDistance = 3.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableLimit");
			changedFields->push_back("MinDistance");
			changedFields->push_back("MaxDistance");
		}
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawRevoluteJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* joint = static_cast<World::RevoluteJoint2DComponent*>(instance);
	if (!joint) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.joint2d.pivot", "Revolute Joint Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const float gap = 6.0f;
	const float btnH = 22.0f;
	const float availW = std::max(270.0f, rect.W - 24.0f);
	const float btnW = (availW - gap * 2.0f) / 3.0f;
	const Wui::WuiRect btnFree   { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnPend   { rect.X + 12.0f + btnW + gap, y, btnW, btnH };
	const Wui::WuiRect btnMotor  { rect.X + 12.0f + (btnW + gap) * 2.0f, y, btnW, btnH };

	Wui::Tooltip(ctx, btnFree, Wui::Tr("panel.properties.joint2d.free.tip", "Free: 360 degrees (EnableLimit=false, EnableMotor=false)"));
	if (Wui::Button(ctx, Wui::HashId("prop.revolute2d.preset_free"), btnFree, Wui::Tr("panel.properties.rev2d.preset_free", "Free Hinge 360 deg"), theme))
	{
		joint->EnableLimit = false;
		joint->EnableMotor = false;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableLimit");
			changedFields->push_back("EnableMotor");
		}
	}

	Wui::Tooltip(ctx, btnPend, Wui::Tr("panel.properties.joint2d.pendulum.tip", "Pendulum: -45 to +45 degrees (EnableLimit=true, LowerAngle=-45.0, UpperAngle=45.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.revolute2d.preset_pendulum"), btnPend, Wui::Tr("panel.properties.rev2d.preset_pendulum", "Pendulum +/-45 deg"), theme))
	{
		joint->EnableLimit = true;
		joint->LowerAngle = -45.0f;
		joint->UpperAngle = 45.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableLimit");
			changedFields->push_back("LowerAngle");
			changedFields->push_back("UpperAngle");
		}
	}

	Wui::Tooltip(ctx, btnMotor, Wui::Tr("panel.properties.joint2d.motor.tip", "Motor: 180 deg/s (EnableMotor=true, MotorSpeed=180.0, MaxMotorTorque=25.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.revolute2d.preset_motor"), btnMotor, Wui::Tr("panel.properties.rev2d.preset_motor", "Rotating Motor (180 deg/s)"), theme))
	{
		joint->EnableMotor = true;
		joint->MotorSpeed = 180.0f;
		joint->MaxMotorTorque = 25.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableMotor");
			changedFields->push_back("MotorSpeed");
			changedFields->push_back("MaxMotorTorque");
		}
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawPrismaticJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* joint = static_cast<World::PrismaticJoint2DComponent*>(instance);
	if (!joint) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.joint2d.slider", "Prismatic Joint Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const float gap = 6.0f;
	const float btnH = 22.0f;
	const float availW = std::max(270.0f, rect.W - 24.0f);
	const float btnW = (availW - gap * 2.0f) / 3.0f;
	const Wui::WuiRect btnRailX  { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnLiftY  { rect.X + 12.0f + btnW + gap, y, btnW, btnH };
	const Wui::WuiRect btnMotor  { rect.X + 12.0f + (btnW + gap) * 2.0f, y, btnW, btnH };

	Wui::Tooltip(ctx, btnRailX, Wui::Tr("panel.properties.joint2d.rail.tip", "Horizontal rail along X, limited to -2 to 2 m."));
	if (Wui::Button(ctx, Wui::HashId("prop.prismatic2d.preset_rail_x"), btnRailX, Wui::Tr("panel.properties.joint2d.rail", "Horizontal Rail X"), theme))
	{
		joint->Axis = { 1.0f, 0.0f };
		joint->LowerTranslation = -2.0f;
		joint->UpperTranslation = 2.0f;
		joint->EnableLimit = true;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Axis");
			changedFields->push_back("LowerTranslation");
			changedFields->push_back("UpperTranslation");
			changedFields->push_back("EnableLimit");
		}
	}

	Wui::Tooltip(ctx, btnLiftY, Wui::Tr("panel.properties.joint2d.lift.tip", "Vertical lift along Y, limited to -1.5 to 3 m."));
	if (Wui::Button(ctx, Wui::HashId("prop.prismatic2d.preset_lift_y"), btnLiftY, Wui::Tr("panel.properties.joint2d.lift", "Vertical Lift Y"), theme))
	{
		joint->Axis = { 0.0f, 1.0f };
		joint->LowerTranslation = -1.5f;
		joint->UpperTranslation = 3.0f;
		joint->EnableLimit = true;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Axis");
			changedFields->push_back("LowerTranslation");
			changedFields->push_back("UpperTranslation");
			changedFields->push_back("EnableLimit");
		}
	}

	Wui::Tooltip(ctx, btnMotor, Wui::Tr("panel.properties.joint2d.slide_motor.tip", "Motor: 2 m/s (EnableMotor=true, MotorSpeed=2.0, MaxMotorForce=100.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.prismatic2d.preset_motor"), btnMotor, Wui::Tr("panel.properties.joint2d.slide_motor", "Reciprocating Motor"), theme))
	{
		joint->EnableMotor = true;
		joint->MotorSpeed = 2.0f;
		joint->MaxMotorForce = 100.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableMotor");
			changedFields->push_back("MotorSpeed");
			changedFields->push_back("MaxMotorForce");
		}
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawWheelJoint2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* joint = static_cast<World::WheelJoint2DComponent*>(instance);
	if (!joint) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.joint2d.wheel", "Wheel Joint Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const float gap = 6.0f;
	const float btnH = 22.0f;
	const float availW = std::max(270.0f, rect.W - 24.0f);
	const float btnW = (availW - gap * 2.0f) / 3.0f;
	const Wui::WuiRect btnOffroad { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnSport   { rect.X + 12.0f + btnW + gap, y, btnW, btnH };
	const Wui::WuiRect btnMotor   { rect.X + 12.0f + (btnW + gap) * 2.0f, y, btnW, btnH };

	Wui::Tooltip(ctx, btnOffroad, Wui::Tr("panel.properties.joint2d.offroad.tip", "(Hertz=4.0, DampingRatio=0.7, LowerTranslation=-0.3, UpperTranslation=0.3)"));
	if (Wui::Button(ctx, Wui::HashId("prop.wheel2d.preset_offroad"), btnOffroad, "4Hz", theme))
	{
		joint->Hertz = 4.0f;
		joint->DampingRatio = 0.7f;
		joint->LowerTranslation = -0.3f;
		joint->UpperTranslation = 0.3f;
		joint->EnableLimit = true;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Hertz");
			changedFields->push_back("DampingRatio");
			changedFields->push_back("LowerTranslation");
			changedFields->push_back("UpperTranslation");
			changedFields->push_back("EnableLimit");
		}
	}

	Wui::Tooltip(ctx, btnSport, Wui::Tr("panel.properties.joint2d.sport.tip", "(Hertz=8.0, DampingRatio=0.85, LowerTranslation=-0.1, UpperTranslation=0.1)"));
	if (Wui::Button(ctx, Wui::HashId("prop.wheel2d.preset_sport"), btnSport, "8Hz", theme))
	{
		joint->Hertz = 8.0f;
		joint->DampingRatio = 0.85f;
		joint->LowerTranslation = -0.1f;
		joint->UpperTranslation = 0.1f;
		joint->EnableLimit = true;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Hertz");
			changedFields->push_back("DampingRatio");
			changedFields->push_back("LowerTranslation");
			changedFields->push_back("UpperTranslation");
			changedFields->push_back("EnableLimit");
		}
	}

	Wui::Tooltip(ctx, btnMotor, Wui::Tr("panel.properties.joint2d.wheel_motor.tip", "Motor: 720 deg/s (EnableMotor=true, MotorSpeed=720.0, MaxMotorTorque=30.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.wheel2d.preset_motor"), btnMotor, Wui::Tr("panel.properties.joint2d.wheel_motor", "Wheel Motor"), theme))
	{
		joint->EnableMotor = true;
		joint->MotorSpeed = 720.0f;
		joint->MaxMotorTorque = 30.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("EnableMotor");
			changedFields->push_back("MotorSpeed");
			changedFields->push_back("MaxMotorTorque");
		}
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}


float PropertiesPanel::DrawAreaEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* effector = static_cast<World::AreaEffector2DComponent*>(instance);
	if (!effector) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.effect2d.area", "Area Effector Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const float gap = 6.0f;
	const float btnH = 22.0f;
	const float availW = std::max(270.0f, rect.W - 24.0f);
	const float btnW = (availW - gap) / 2.0f;

	const Wui::WuiRect btnUpdraft   { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnCrosswind { rect.X + 12.0f + btnW + gap, y, btnW, btnH };

	Wui::Tooltip(ctx, btnUpdraft, Wui::Tr("panel.properties.effect2d.updraft.tip", "Directional lift upwards, magnitude 18."));
	if (Wui::Button(ctx, Wui::HashId("prop.area2d.preset_updraft"), btnUpdraft, Wui::Tr("panel.properties.effect2d.updraft", "Updraft"), theme))
	{
		effector->ForceDirection = { 0.0f, 1.0f };
		effector->ForceMagnitude = 18.0f;
		effector->ForceMode = 0;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("ForceDirection");
			changedFields->push_back("ForceMagnitude");
			changedFields->push_back("ForceMode");
		}
	}

	Wui::Tooltip(ctx, btnCrosswind, Wui::Tr("panel.properties.effect2d.crosswind.tip", "Directional wind to the right, magnitude 15."));
	if (Wui::Button(ctx, Wui::HashId("prop.area2d.preset_crosswind"), btnCrosswind, Wui::Tr("panel.properties.effect2d.crosswind", "Crosswind"), theme))
	{
		effector->ForceDirection = { 1.0f, 0.0f };
		effector->ForceMagnitude = 15.0f;
		effector->ForceMode = 0;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("ForceDirection");
			changedFields->push_back("ForceMagnitude");
			changedFields->push_back("ForceMode");
		}
	}
	y += 28.0f;

	const Wui::WuiRect btnAttractor { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnRepulsor  { rect.X + 12.0f + btnW + gap, y, btnW, btnH };

	Wui::Tooltip(ctx, btnAttractor, Wui::Tr("panel.properties.effect2d.attractor.tip", "Gravity Well: attract toward center (ForceMode=1 [point gravity], ForceMagnitude=25.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.area2d.preset_attractor"), btnAttractor, Wui::Tr("panel.properties.effect2d.attractor", "Attractor"), theme))
	{
		effector->ForceMode = 1;
		effector->ForceMagnitude = 25.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("ForceMode");
			changedFields->push_back("ForceMagnitude");
		}
	}

	Wui::Tooltip(ctx, btnRepulsor, Wui::Tr("panel.properties.effect2d.repulsor.tip", "Shock Repulsion: push outward (ForceMode=2 [point repulsion], ForceMagnitude=30.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.area2d.preset_repulsor"), btnRepulsor, Wui::Tr("panel.properties.effect2d.repulsor", "Repulsor"), theme))
	{
		effector->ForceMode = 2;
		effector->ForceMagnitude = 30.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("ForceMode");
			changedFields->push_back("ForceMagnitude");
		}
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawBuoyancyEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* effector = static_cast<World::BuoyancyEffector2DComponent*>(instance);
	if (!effector) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.effect2d.buoyancy", "Buoyancy Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const float gap = 6.0f;
	const float btnH = 22.0f;
	const float availW = std::max(270.0f, rect.W - 24.0f);
	const float btnW = (availW - gap * 2.0f) / 3.0f;

	const Wui::WuiRect btnWater { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnRiver { rect.X + 12.0f + btnW + gap, y, btnW, btnH };
	const Wui::WuiRect btnMud   { rect.X + 12.0f + (btnW + gap) * 2.0f, y, btnW, btnH };

	Wui::Tooltip(ctx, btnWater, Wui::Tr("panel.properties.effect2d.water.tip", "Still water: density 2, linear drag 2.5, angular drag 1.5."));
	if (Wui::Button(ctx, Wui::HashId("prop.buoy2d.preset_water"), btnWater, Wui::Tr("panel.properties.effect2d.water", "Still Deep Pool"), theme))
	{
		effector->Density = 2.0f;
		effector->LinearDrag = 2.5f;
		effector->AngularDrag = 1.5f;
		effector->FlowVelocity = { 0.0f, 0.0f };
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Density");
			changedFields->push_back("LinearDrag");
			changedFields->push_back("AngularDrag");
			changedFields->push_back("FlowVelocity");
		}
	}

	Wui::Tooltip(ctx, btnRiver, Wui::Tr("panel.properties.effect2d.river.tip", "River: density 1.8, linear drag 2, flow to the right at 4."));
	if (Wui::Button(ctx, Wui::HashId("prop.buoy2d.preset_river"), btnRiver, Wui::Tr("panel.properties.effect2d.river", "Rapid River (Right)"), theme))
	{
		effector->Density = 1.8f;
		effector->LinearDrag = 2.0f;
		effector->FlowVelocity = { 4.0f, 0.0f };
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Density");
			changedFields->push_back("LinearDrag");
			changedFields->push_back("FlowVelocity");
		}
	}

	Wui::Tooltip(ctx, btnMud, Wui::Tr("panel.properties.effect2d.mud.tip", "Mud (Density=3.0, LinearDrag=6.0, AngularDrag=4.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.buoy2d.preset_mud"), btnMud, Wui::Tr("panel.properties.effect2d.mud", "High-Viscosity Mud"), theme))
	{
		effector->Density = 3.0f;
		effector->LinearDrag = 6.0f;
		effector->AngularDrag = 4.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Density");
			changedFields->push_back("LinearDrag");
			changedFields->push_back("AngularDrag");
		}
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawSurfaceEffector2DInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	float height = DrawSchemaFields(ctx, rect.Y, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	auto* effector = static_cast<World::SurfaceEffector2DComponent*>(instance);
	if (!effector) return height;

	Wui::Label(ctx, { rect.X + 12.0f, y + 2.0f }, Wui::Tr("panel.properties.effect2d.conveyor", "Conveyor Presets:"), theme.TextMuted, 11.5f);
	y += 20.0f;

	const float gap = 6.0f;
	const float btnH = 22.0f;
	const float availW = std::max(270.0f, rect.W - 24.0f);
	const float btnW = (availW - gap * 2.0f) / 3.0f;

	const Wui::WuiRect btnNormal  { rect.X + 12.0f, y, btnW, btnH };
	const Wui::WuiRect btnFast    { rect.X + 12.0f + btnW + gap, y, btnW, btnH };
	const Wui::WuiRect btnReverse { rect.X + 12.0f + (btnW + gap) * 2.0f, y, btnW, btnH };

	Wui::Tooltip(ctx, btnNormal, Wui::Tr("panel.properties.effect2d.normal.tip", "Conveyor: 3.0 m/s (Speed=3.0, ForceScale=1.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.surf2d.preset_normal"), btnNormal, "3m/s", theme))
	{
		effector->Speed = 3.0f;
		effector->ForceScale = 1.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Speed");
			changedFields->push_back("ForceScale");
		}
	}

	Wui::Tooltip(ctx, btnFast, Wui::Tr("panel.properties.effect2d.fast.tip", "Conveyor: 8.0 m/s (Speed=8.0, ForceScale=2.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.surf2d.preset_fast"), btnFast, "8m/s", theme))
	{
		effector->Speed = 8.0f;
		effector->ForceScale = 2.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Speed");
			changedFields->push_back("ForceScale");
		}
	}

	Wui::Tooltip(ctx, btnReverse, Wui::Tr("panel.properties.effect2d.reverse.tip", "Conveyor: -3.0 m/s (Speed=-3.0, ForceScale=1.0)"));
	if (Wui::Button(ctx, Wui::HashId("prop.surf2d.preset_reverse"), btnReverse, "-3m/s", theme))
	{
		effector->Speed = -3.0f;
		effector->ForceScale = 1.0f;
		m_Host.MarkDocumentDirty();
		if (changedFields)
		{
			changedFields->push_back("Speed");
			changedFields->push_back("ForceScale");
		}
	}
	y += 28.0f;

	return (y + 6.0f) - rect.Y;
}

float PropertiesPanel::DrawVfxInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	auto* comp = static_cast<World::VfxComponent*>(instance);
	const Wui::WuiId base = Wui::HashId(schema.DisplayName.c_str());
	float height = DrawSchemaFields(ctx, base, rect, instance, schema.DisplayName, schema, visibleRect, changedFields);
	float y = rect.Y + height + 6.0f;
	const Wui::WuiTheme& theme = m_Host.Theme();

	if (comp)
	{
		const Wui::WuiRect openBtnRect { rect.X + 8.0f, y, 220.0f, 24.0f };
		Wui::Tooltip(ctx, openBtnRect, Wui::Tr("panel.properties.vfx.open.tip", "WorldVFX 3D"));
		if (Wui::Button(ctx, Wui::HashId("vfx.comp.open_studio"), openBtnRect, Wui::Tr("panel.properties.vfx.open", "VFX"), theme))
		{
			const std::string logical = comp->Effect.HasPath() ? StringPool::Get().PathOf(comp->Effect.Path) : "";
			m_Host.OpenParticleEditor(logical);
		}
		y += 28.0f;

		Wui::Label(ctx, { rect.X + 8.0f, y + 3.0f }, Wui::Tr("panel.properties.vfx.transport", "Transport:"), theme.Accent, 11.0f);
	y += 20.0f;
	float bx = rect.X + 8.0f;
	const float bw = std::max(0.0f, (rect.W - 24.0f) / 3.0f);

		const Wui::WuiRect playBtn { bx, y, bw, 22.0f };
		Wui::Tooltip(ctx, playBtn, Wui::Tr("panel.properties.vfx.play.tip", "Start or resume the effect"));
		if (Wui::Button(ctx, Wui::HashId("vfx.comp.play"), playBtn, Wui::Tr("panel.properties.vfx.play", "[Play]"), theme))
		{
			comp->PlaybackState = VfxPlaybackState::Playing;
			if (changedFields) changedFields->push_back("PlaybackState");
		}
		bx += bw + 4.0f;

		const Wui::WuiRect pauseBtn { bx, y, bw, 22.0f };
		Wui::Tooltip(ctx, pauseBtn, Wui::Tr("panel.properties.vfx.pause.tip", "Pause the effect simulation"));
		if (Wui::Button(ctx, Wui::HashId("vfx.comp.pause"), pauseBtn, Wui::Tr("panel.properties.vfx.pause", "[Pause]"), theme))
		{
			comp->PlaybackState = VfxPlaybackState::Paused;
			if (changedFields) changedFields->push_back("PlaybackState");
		}
		bx += bw + 4.0f;

		const Wui::WuiRect resetBtn { bx, y, bw, 22.0f };
		Wui::Tooltip(ctx, resetBtn, Wui::Tr("panel.properties.vfx.reset.tip", "Reset the effect simulation to the start"));
		if (Wui::Button(ctx, Wui::HashId("vfx.comp.reset"), resetBtn, Wui::Tr("panel.properties.vfx.reset", "[Reset]"), theme))
		{
			uint32_t entId = static_cast<uint32_t>(static_cast<entt::entity>(entity));
			for (size_t i = 0; i < 8; ++i)
			{
				uint32_t poolId = (entId << 8) | static_cast<uint32_t>(i);
				if (GetGlobalParticleSystem().HasPoolForEntity(poolId))
					GetGlobalParticleSystem().GetPoolForEntity(poolId).Reset();
			}
			comp->PlaybackState = VfxPlaybackState::Playing;
			if (changedFields) changedFields->push_back("PlaybackState");
		}
		y += 28.0f;

		y += Wui::LabelWrapped(ctx, { rect.X + 8.0f, y + 3.0f }, Wui::Tr("panel.properties.vfx.hint", "Tip: select official effect assets from the picker above or [Engine Content] in the Content Browser"), rect.W - 16.0f, theme.TextMuted, theme.FontSizeCaption, theme);
	y += 8.0f;
	}

	return (y - rect.Y);
}


float PropertiesPanel::DrawBehaviorTreeInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect, std::vector<std::string>* changedFields)
{
	(void)schema;
	(void)visibleRect;
	const Wui::WuiTheme& theme = m_Host.Theme();
	auto* bt = static_cast<BehaviorTreeComponent*>(instance);
	if (!bt)
		return 0.0f;

	const float pad = theme.Pad;
	const float startX = rect.X + pad;
	const float contentW = rect.W - pad * 2.0f;
	float curY = rect.Y + 4.0f;

	// =========================================================================
	// =========================================================================
	Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.behaviortree.inspect.section_title", "Behavior Tree Asset"), theme.Accent, theme.FontSizeSmall);
	curY += 22.0f;

	bool enabled = (bt->Enabled != 0);
	if (Wui::Checkbox(ctx, Wui::HashId("inspect.bt.enabled"),
		{ startX, curY, contentW, 22.0f }, Wui::Tr("panel.behaviortree.inspect.enabled", "Enabled"), enabled, theme))
	{
		bt->Enabled = enabled ? 1 : 0;
		if (changedFields) changedFields->push_back("Enabled");
		m_Host.MarkDocumentDirty();
	}
	curY += 26.0f;

	// Resolve the persisted reference first. Older scenes may only have the numeric ID.
	const auto treeDefault = Wui::Tr("panel.behaviortree.inspect.demo", "Built-in demo tree");
	const auto hashOf = [](const std::string& path) { return static_cast<uint32_t>(std::hash<std::string>{}(path)); };
	auto hashedField = [&](const char* key, const char* field, const std::string& label, EditorAssetKind kind,
		const std::string& extensions, uint32_t BehaviorTreeComponent::*member) {
		const uint32_t id = bt->*member;
		const bool demo = kind == EditorAssetKind::BehaviorTree && id == 1;
		const auto& paths = Editor::AssetCatalog::PathsFor(kind);
		auto found = id && !demo ? std::find_if(paths.begin(), paths.end(),
			[&](const auto& path) { return hashOf(path) == id; }) : paths.end();
		std::string result = found == paths.end() ? std::string() : *found;
		if (entity.HasComponent<BehaviorTreeBindingComponent>())
		{
			const auto& binding = entity.GetComponent<BehaviorTreeBindingComponent>();
			const auto& ref = kind == EditorAssetKind::BehaviorTree ? binding.Tree : binding.Blackboard;
			if (ref.HasPath()) result = StringPool::Get().PathOf(ref.Path);
		}
		std::string path = result;
		if (id && path.empty())
			path = demo ? treeDefault : Wui::TrFormat("panel.behaviortree.inspect.unresolved",
				"Unresolved ID {id}", { { "id", std::to_string(id) } });
		const Wui::WuiRect row { startX, curY, contentW, theme.ControlHeight };
		Wui::PropertyRowDesc desc;
		desc.Label = desc.A11yLabel = label;
		desc.A11yEnabled = false;
		desc.LabelWidth = Wui::PropertyRowLabelWidth(row);
		const auto fieldRect = Wui::PropertyRow(ctx, Wui::HashId((std::string(key) + ".row").c_str()), row, desc, theme).FieldRect;
		Editor::AssetFieldOptions options;
		options.Extensions = extensions;
		options.Owner = std::string(key) + "/" + std::to_string(id);
		options.Enabled = !m_ReadOnly;
		options.Tooltip = label;
		if (kind == EditorAssetKind::BehaviorTree) options.LocalValues.push_back(treeDefault);
		if (Editor::AssetReferenceField(ctx, Wui::HashId(key), fieldRect, label, path, options, m_Host) && options.Enabled)
		{
			const bool builtin = kind == EditorAssetKind::BehaviorTree && path == treeDefault;
			result = builtin ? std::string() : path;
			BehaviorTreeEditorPanel::BindAsset(m_Host, entity, result, kind == EditorAssetKind::Blackboard, builtin);
			if (changedFields) changedFields->push_back(field);
		}
		curY += theme.ControlHeight + theme.PadSmall;
		return result;
	};
	const auto currentPath = hashedField("inspect.bt.asset_combo", "TreeAssetId",
		Wui::Tr("panel.behaviortree.inspect.label_wbt", "Behavior Tree (.wbt):"), EditorAssetKind::BehaviorTree,
		".wbt|.wbehaviortree", &BehaviorTreeComponent::TreeAssetId);
	const auto blackboard = hashedField("inspect.bt.bb_asset_combo", "BlackboardAssetId",
		Wui::Tr("panel.behaviortree.inspect.label_wbb", "Blackboard (.wbb):"), EditorAssetKind::Blackboard,
		".wbb|.wblackboard", &BehaviorTreeComponent::BlackboardAssetId);

	const auto eqsLabel = Wui::Tr("panel.behaviortree.inspect.label_weqs", "EQS Query (.weqs):");
	Wui::PropertyRowDesc eqsDesc;
	eqsDesc.Label = eqsDesc.A11yLabel = eqsLabel;
	eqsDesc.A11yEnabled = false;
	const Wui::WuiRect eqsRow { startX, curY, contentW, theme.ControlHeight };
	eqsDesc.LabelWidth = Wui::PropertyRowLabelWidth(eqsRow);
	const auto eqsRect = Wui::PropertyRow(ctx, Wui::HashId("inspect.bt.eqs.row"), eqsRow, eqsDesc, theme).FieldRect;
	Editor::AssetFieldOptions eqsOptions;
	eqsOptions.Extensions = ".weqs|.weqsquery";
	eqsOptions.Owner = "inspect.bt.eqs.preview";
	eqsOptions.Tooltip = Wui::Tr("panel.behaviortree.inspect.tip_open_eqs", "Open in EQS Query Editor (.weqs)");
	// EQS belongs to the preview workspace and does not modify this scene.
	Editor::AssetReferenceField(ctx, Wui::HashId("inspect.bt.eqs_asset_combo"), eqsRect, eqsLabel,
		g_EQSPreviewState.BoundAssetPath, eqsOptions, m_Host);
	curY += theme.ControlHeight + theme.PadSmall;
	const float editWidth = (contentW - theme.PadSmall) * 0.5f;
	auto editButton = [&](float x, const char* id, const std::string& name, const std::string& path, const std::string& tip) {
		if (Wui::ButtonEx(ctx, Wui::HashId(id), { x, curY, editWidth, theme.ControlHeight },
			Wui::EllipsizeMiddleToWidth(ctx, name, editWidth - theme.Pad, theme.FontSizeBody), theme, true, false, tip))
		{
			m_Host.OpenBehaviorTreeEditor(path);
		}
	};
	editButton(startX, "inspect.bt.btn_open_bb", Wui::Tr("panel.behaviortree.inspect.btn_edit_bb", "[Edit Blackboard]"),
		blackboard, Wui::Tr("panel.behaviortree.inspect.tip_open_bb", "Open in Blackboard Editor (.wbb)"));
	editButton(startX + editWidth + theme.PadSmall, "inspect.bt.btn_open_eqs",
		Wui::Tr("panel.behaviortree.inspect.btn_edit_eqs", "[Edit EQS]"), g_EQSPreviewState.BoundAssetPath, eqsOptions.Tooltip);
	curY += theme.ControlHeight + theme.PadSmall;

	// =========================================================================
	// =========================================================================
	const Wui::WuiRect openBtnRect { startX, curY, contentW, 30.0f };
	Wui::WuiTheme openTheme = theme;
	openTheme.ButtonBg = Wui::WuiColor { 0.18f, 0.32f, 0.65f, 0.95f };
	openTheme.Border = Wui::WuiColor { 0.35f, 0.65f, 0.95f, 1.0f };
	const std::string openEditorText = Wui::Tr("panel.behaviortree.inspect.btn_open_editor", "Open in BT Editor");
	if (Wui::Button(ctx, Wui::HashId("inspect.bt.btn_open_editor"), openBtnRect, openEditorText, openTheme))
	{
		m_Host.OpenBehaviorTreeEditor(currentPath);
	}
	Wui::Tooltip(ctx, openBtnRect, Wui::Tr("panel.behaviortree.inspect.tip_open_editor", "Open the Behavior Tree workspace to author the tree outline, properties, and blackboard variables"));
	curY += 34.0f;

	const float halfBtnW = (contentW - 6.0f) * 0.5f;
	Wui::WuiTheme abortTheme = theme;
	abortTheme.ButtonBg = Wui::WuiColor { 0.55f, 0.20f, 0.15f, 0.90f };
	const std::string abortText = Wui::Tr("panel.behaviortree.inspect.btn_abort", "Abort");
	if (Wui::Button(ctx, Wui::HashId("inspect.bt.btn_abort_test"), { startX, curY, halfBtnW, 24.0f }, abortText, abortTheme))
	{
		bt->AbortRequested = 1;
		m_Host.Notify("AI (AbortRequested = 1)");
	}
	Wui::Tooltip(ctx, { startX, curY, halfBtnW, 24.0f }, Wui::Tr("panel.behaviortree.inspect.tip_abort", "Trigger Decorator flow abort test (AbortRequested = 1)"));

	Wui::WuiTheme resetTheme = theme;
	resetTheme.ButtonBg = Wui::WuiColor { 0.25f, 0.35f, 0.45f, 0.90f };
	const std::string resetText = Wui::Tr("panel.behaviortree.inspect.btn_reset", "Reset");
	if (Wui::Button(ctx, Wui::HashId("inspect.bt.btn_reset_test"), { startX + halfBtnW + 6.0f, curY, halfBtnW, 24.0f }, resetText, resetTheme))
	{
		bt->ClearPath();
		bt->Status = BehaviorStatus::Inactive;
		bt->ExecutionTimer = 0.0f;
		if (m_Host.IsReadOnlyMode()) bt->AbortRequested = 1;
		m_Host.Notify("AI");
	}
	Wui::Tooltip(ctx, { startX + halfBtnW + 6.0f, curY, halfBtnW, 24.0f }, Wui::Tr("panel.behaviortree.inspect.tip_reset", "Reset current node index and timer (Inactive)"));
	curY += 32.0f;

	// =========================================================================
	// =========================================================================
	const float cardH = 148.0f;
	const Wui::WuiRect cardRect { startX, curY, contentW, cardH };
	Wui::PanelBackground(ctx, cardRect, Wui::WuiColor { 0.12f, 0.14f, 0.18f, 0.95f }, theme.Radius);
	Wui::HighlightOutline(ctx, cardRect, theme.Border, theme.Radius, 1.0f);
	float cardY = curY + 8.0f;

	Wui::Label(ctx, { startX + 8.0f, cardY }, Wui::Tr("panel.properties.ai_monitor.title", "AI (Runtime Monitor)"), theme.Warning, theme.FontSizeSmall);
	cardY += 22.0f;

	std::string statusText = Wui::Tr("panel.properties.ai_monitor.inactive", "Inactive");
	Wui::WuiColor statusColor = theme.TextMuted;
	const auto running = Gameplay::BehaviorTreeSystem::Inspect(*entity.GetScene(), static_cast<entt::entity>(entity));
	switch (running.Status)
	{
	case BehaviorStatus::Running:
		statusText = Wui::Tr("panel.properties.ai_monitor.running", "Running");
		statusColor = theme.Warning;
		break;
	case BehaviorStatus::Success:
		statusText = Wui::Tr("panel.properties.ai_monitor.success", "Success");
		statusColor = theme.Success;
		break;
	case BehaviorStatus::Failure:
		statusText = Wui::Tr("panel.properties.ai_monitor.failure", "Failure");
		statusColor = theme.Danger;
		break;
	case BehaviorStatus::Inactive:
	default:
		statusText = Wui::Tr("panel.properties.ai_monitor.inactive", "Inactive");
		statusColor = theme.TextMuted;
		break;
	}

	const Wui::WuiRect badgeRect { startX + 8.0f, cardY, contentW - 16.0f, 22.0f };
	Wui::PanelBackground(ctx, badgeRect, Wui::WuiColor { statusColor.R * 0.20f, statusColor.G * 0.20f, statusColor.B * 0.20f, 0.9f }, theme.Radius);
	Wui::HighlightOutline(ctx, badgeRect, statusColor, theme.Radius, 1.0f);
	Wui::Label(ctx, { startX + 16.0f, cardY + 3.0f }, statusText, statusColor, theme.FontSizeSmall);
	cardY += 28.0f;

	std::string activeNodeStr = !running.Error.empty() ? GameplayDraft::Text("Load failed · ", "加载失败 · ") + running.Error :
		!bt->Enabled ? GameplayDraft::Text("Disabled", "已停用") :
		!running.Loaded ? GameplayDraft::Text("Awaiting Play", "等待播放") :
		running.RunningNode && running.Status == BehaviorStatus::Running ? "ID #" + std::to_string(running.RunningNode) :
		GameplayDraft::Text("Loaded · no active node", "已加载 · 当前无活动节点");
	const Wui::WuiRect nodeRow { startX + 8.0f, cardY, contentW - 16.0f, 20.0f };
	Wui::LiteralLabel(ctx, nodeRow, activeNodeStr, running.Error.empty() ? theme.Text : theme.Danger, theme.FontSizeSmall);
	Wui::Tooltip(ctx, nodeRow, activeNodeStr);
	cardY += 24.0f;

	const std::string fsmNames[] = {
		Wui::Tr("panel.properties.ai_monitor.patrol", "Patrolling"),
		Wui::Tr("panel.properties.ai_monitor.seek", "Seeking smart object"),
		Wui::Tr("panel.properties.ai_monitor.interact", "Interacting"),
		Wui::Tr("panel.properties.ai_monitor.cooldown", "Cooling down")
	};
	const auto fsmDesc = bt->StateMachineState < 4 ? fsmNames[bt->StateMachineState]
		: Wui::Tr("panel.properties.ai_monitor.unknown", "Unknown");
	const auto fsmText = Wui::TrFormat("panel.properties.ai_monitor.fsm", "FSM: {id} - {state}",
		{ { "id", std::to_string(bt->StateMachineState) }, { "state", fsmDesc } });
	Wui::LiteralLabel(ctx, { startX + 8.0f, cardY, contentW - 16.0f, 20.0f }, fsmText, theme.Accent, theme.FontSizeSmall);
	cardY += 24.0f;

	const auto info = Wui::TrFormat("panel.properties.ai_monitor.blackboard",
		"Target: {position} | Entity #{entity} | Timer: {time} s | Value: {value}",
		{ { "position", FormatFloatText(bt->BlackboardTargetPos.x, 1) + ", " + FormatFloatText(bt->BlackboardTargetPos.y, 1)
			+ ", " + FormatFloatText(bt->BlackboardTargetPos.z, 1) }, { "entity", std::to_string(bt->TargetEntity) },
		  { "time", FormatFloatText(bt->ExecutionTimer, 2) }, { "value", FormatFloatText(bt->BlackboardValue, 2) } });
	Wui::LiteralLabel(ctx, { startX + 8.0f, cardY, contentW - 16.0f, 20.0f }, info, theme.TextMuted, theme.FontSizeSmall);

	curY += cardH + 12.0f;
	return (curY - rect.Y);
}

float PropertiesPanel::DrawSmartObjectInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect, std::vector<std::string>* changedFields)
{
	(void)schema;
	(void)visibleRect;
	const Wui::WuiTheme& theme = m_Host.Theme();
	auto* so = static_cast<SmartObjectComponent*>(instance);
	if (!so)
		return 0.0f;

	const float pad = theme.Pad;
	const float startX = rect.X + pad;
	const float contentW = rect.W - pad * 2.0f;
	float curY = rect.Y + 4.0f;
	const float paramLabelW = 120.0f;
	const float paramFieldW = contentW - paramLabelW;

	// =========================================================================
	// =========================================================================
	Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.smart.title", "Smart Object Properties"), theme.Accent, theme.FontSizeSmall);
	curY += 22.0f;

	bool enabled = so->Enabled;
	if (Wui::Checkbox(ctx, Wui::HashId("inspect.so.enabled"),
		{ startX, curY, contentW, 22.0f }, Wui::Tr("panel.properties.smart.enabled", "Enabled"), enabled, theme))
	{
		so->Enabled = enabled;
		if (changedFields) changedFields->push_back("Enabled");
		m_Host.MarkDocumentDirty();
	}
	curY += 26.0f;

	Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.smart.distance", "Distance m:"), theme.Text, theme.FontSizeSmall);
	if (Wui::DragFloat(ctx, Wui::HashId("inspect.so.interact_dist"),
		{ startX + paramLabelW, curY, paramFieldW, 22.0f }, so->InteractionDistance, 0.1f, 0.1f, 30.0f, theme))
	{
		if (changedFields) changedFields->push_back("InteractionDistance");
		m_Host.MarkDocumentDirty();
	}
	curY += 26.0f;

	Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.smart.cooldown", "Cooldown s:"), theme.Text, theme.FontSizeSmall);
	if (Wui::DragFloat(ctx, Wui::HashId("inspect.so.cooldown_dur"),
		{ startX + paramLabelW, curY, paramFieldW, 22.0f }, so->CooldownDuration, 0.1f, 0.0f, 60.0f, theme))
	{
		if (changedFields) changedFields->push_back("CooldownDuration");
		m_Host.MarkDocumentDirty();
	}
	curY += 26.0f;

	Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.smart.facing", "Facing Deg:"), theme.Text, theme.FontSizeSmall);
	if (Wui::DragFloat(ctx, Wui::HashId("inspect.so.facing_angle"),
		{ startX + paramLabelW, curY, paramFieldW, 22.0f }, so->FacingAngleDeg, 1.0f, 0.0f, 360.0f, theme))
	{
		if (changedFields) changedFields->push_back("FacingAngleDeg");
		m_Host.MarkDocumentDirty();
	}
	curY += 26.0f;

	Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.smart.offset", "SlotOffset:"), theme.Text, theme.FontSizeSmall);
	curY += 22.0f;
	const float coordLabelW = 16.0f;
	const float coordFieldW = (contentW - coordLabelW * 3.0f - 12.0f) / 3.0f;

	Wui::Label(ctx, { startX, curY + 2.0f }, "X", theme.AxisX, theme.FontSizeSmall);
	if (Wui::DragFloat(ctx, Wui::HashId("inspect.so.offset_x"),
		{ startX + coordLabelW, curY, coordFieldW, 20.0f }, so->SlotOffset.x, 0.05f, -100.0f, 100.0f, theme))
	{
		if (changedFields) changedFields->push_back("SlotOffset");
		m_Host.MarkDocumentDirty();
	}
	Wui::Label(ctx, { startX + coordLabelW + coordFieldW + 6.0f, curY + 2.0f }, "Y", theme.AxisY, theme.FontSizeSmall);
	if (Wui::DragFloat(ctx, Wui::HashId("inspect.so.offset_y"),
		{ startX + coordLabelW * 2.0f + coordFieldW + 6.0f, curY, coordFieldW, 20.0f }, so->SlotOffset.y, 0.05f, -100.0f, 100.0f, theme))
	{
		if (changedFields) changedFields->push_back("SlotOffset");
		m_Host.MarkDocumentDirty();
	}
	Wui::Label(ctx, { startX + (coordLabelW + coordFieldW + 6.0f) * 2.0f, curY + 2.0f }, "Z", theme.AxisZ, theme.FontSizeSmall);
	if (Wui::DragFloat(ctx, Wui::HashId("inspect.so.offset_z"),
		{ startX + (coordLabelW + coordFieldW + 6.0f) * 2.0f + coordLabelW, curY, coordFieldW, 20.0f }, so->SlotOffset.z, 0.05f, -100.0f, 100.0f, theme))
	{
		if (changedFields) changedFields->push_back("SlotOffset");
		m_Host.MarkDocumentDirty();
	}
	curY += 26.0f;

	Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.properties.smart.tag", "ActivityTag:"), theme.Text, theme.FontSizeSmall);
	int64_t actTag = static_cast<int64_t>(so->ActivityTag);
	if (Wui::DragInt(ctx, Wui::HashId("inspect.so.activity_tag"),
		{ startX + paramLabelW, curY, paramFieldW, 22.0f }, actTag, 0, 0xFFFFFFFF, theme))
	{
		so->ActivityTag = static_cast<uint32_t>(actTag);
		if (changedFields) changedFields->push_back("ActivityTag");
		m_Host.MarkDocumentDirty();
	}
	curY += 32.0f;

	// =========================================================================
	// =========================================================================
	const float cardH = 196.0f;
	const Wui::WuiRect cardRect { startX, curY, contentW, cardH };
	Wui::PanelBackground(ctx, cardRect, theme.CardBg, theme.Radius);
	Wui::HighlightOutline(ctx, cardRect, theme.Border, theme.Radius, 1.0f);
	float cardY = curY + 8.0f;

	Wui::Label(ctx, { startX + 8.0f, cardY }, Wui::Tr("panel.properties.smart.state", "Slot State"), theme.Warning, theme.FontSizeSmall);
	cardY += 22.0f;

	std::string slotStateText = Wui::Tr("panel.properties.smart.available", "Available");
	Wui::WuiColor slotStateColor { 0.2f, 0.85f, 0.35f, 1.0f }; // Green
	switch (so->SlotState)
	{
	case SmartObjectSlotState::Available:
		slotStateColor = Wui::WuiColor { 0.2f, 0.85f, 0.35f, 1.0f }; // Green
		break;
	case SmartObjectSlotState::Claimed:
		slotStateText = Wui::Tr("panel.properties.smart.claimed", "Claimed");
		slotStateColor = Wui::WuiColor { 0.95f, 0.85f, 0.2f, 1.0f }; // Yellow
		break;
	case SmartObjectSlotState::InUse:
		slotStateText = Wui::Tr("panel.properties.smart.in_use", "In use");
		slotStateColor = Wui::WuiColor { 0.25f, 0.65f, 0.95f, 1.0f }; // Blue
		break;
	case SmartObjectSlotState::Cooldown:
		slotStateText = Wui::Tr("panel.properties.smart.cooling", "Cooling down");
		slotStateColor = Wui::WuiColor { 0.95f, 0.55f, 0.15f, 1.0f }; // Orange
		break;
	}

	const Wui::WuiRect badgeRect { startX + 8.0f, cardY, contentW - 16.0f, 24.0f };
	Wui::PanelBackground(ctx, badgeRect, Wui::WuiColor { slotStateColor.R * 0.18f, slotStateColor.G * 0.18f, slotStateColor.B * 0.18f, 0.85f }, theme.Radius);
	Wui::HighlightOutline(ctx, badgeRect, slotStateColor, theme.Radius, 1.0f);
	Wui::Label(ctx, { startX + 16.0f, cardY + 4.0f }, slotStateText, slotStateColor, theme.FontSizeSmall);
	cardY += 30.0f;

	const auto cooldownText = Wui::TrFormat("panel.properties.smart.cooldown_status", "Cooldown: {time} s / {total} s",
		{ { "time", FormatFloatText(so->CooldownTimer, 2) }, { "total", FormatFloatText(so->CooldownDuration, 2) } });
	Wui::LiteralLabel(ctx, { startX + 8.0f, cardY, contentW - 16.0f, 20.0f }, cooldownText, theme.Text, theme.FontSizeSmall);
	cardY += 20.0f;

	const Wui::WuiRect pbRect { startX + 8.0f, cardY, contentW - 16.0f, 10.0f };
	Wui::PanelBackground(ctx, pbRect, theme.PanelBg, 3.0f);
	const float ratio = (so->CooldownDuration > 0.0f) ? std::clamp(so->CooldownTimer / so->CooldownDuration, 0.0f, 1.0f) : 0.0f;
	if (ratio > 0.0f)
	{
		Wui::WuiRect fillRect = pbRect;
		fillRect.W = pbRect.W * ratio;
		Wui::PanelBackground(ctx, fillRect, slotStateColor, 3.0f);
	}
	Wui::HighlightOutline(ctx, pbRect, theme.Border, 3.0f, 1.0f);
	cardY += 18.0f;

	const auto claimant = so->ClaimedByEntity != 0
		? Wui::TrFormat("panel.properties.smart.owner", "Claimant ID: {id}", { { "id", std::to_string(so->ClaimedByEntity) } })
		: Wui::Tr("panel.properties.smart.no_owner", "No claimant");
	Wui::LiteralLabel(ctx, { startX + 8.0f, cardY, contentW - 16.0f, 20.0f }, claimant,
		so->ClaimedByEntity != 0 ? theme.Warning : theme.TextMuted, theme.FontSizeSmall);
	cardY += 26.0f;

	const float btnW = (contentW - 24.0f) * 0.5f;
	const Wui::WuiRect releaseBtnRect { startX + 8.0f, cardY, btnW, 24.0f };
	if (Wui::Button(ctx, Wui::HashId("inspect.so.btn_release"), releaseBtnRect, Wui::Tr("panel.properties.smart.release", "Reset slot"), theme))
	{
		so->SlotState = SmartObjectSlotState::Available;
		so->ClaimedByEntity = 0;
		so->CooldownTimer = 0.0f;
		if (changedFields)
		{
			changedFields->push_back("SlotState");
			changedFields->push_back("ClaimedByEntity");
			changedFields->push_back("CooldownTimer");
		}
		m_Host.Notify(Wui::Tr("panel.properties.smart.available", "Available"));
		m_Host.MarkDocumentDirty();
	}
	Wui::Tooltip(ctx, releaseBtnRect, Wui::Tr("panel.properties.smart.available", "Available"));

	const Wui::WuiRect claimBtnRect { startX + 8.0f + btnW + 8.0f, cardY, btnW, 24.0f };
	if (Wui::Button(ctx, Wui::HashId("inspect.so.btn_force_claim"), claimBtnRect, Wui::Tr("panel.properties.smart.claim", "Toggle occupancy test"), theme))
	{
		so->SlotState = SmartObjectSlotState::Claimed;
		so->ClaimedByEntity = static_cast<uint32_t>(static_cast<entt::entity>(entity));
		if (changedFields)
		{
			changedFields->push_back("SlotState");
			changedFields->push_back("ClaimedByEntity");
		}
		m_Host.Notify(Wui::Tr("panel.properties.smart.claimed", "Claimed"));
		m_Host.MarkDocumentDirty();
	}
	Wui::Tooltip(ctx, claimBtnRect, Wui::Tr("panel.properties.smart.claimed", "Claimed"));
	cardY += 32.0f;

	curY += cardH + 12.0f;
	return (curY - rect.Y);
}


float PropertiesPanel::DrawEditorOnlyInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, void* instance,
	const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect,
	std::vector<std::string>* changedFields)
{
	const Wui::WuiTheme& theme = m_Host.Theme();
	float y = rect.Y;

	const auto hint = Wui::Tr("panel.properties.editor_only.tip",
		"This entity and its children will be excluded during level cook and standalone runtime.");
	const float hintW = std::max(1.0f, rect.W - 16.0f);
	const float cardH = 32.0f + Wui::MeasureWrappedTextHeight(hint, hintW, theme.FontSizeCaption);
	const Wui::WuiRect cardRect{ rect.X, y, rect.W, cardH };
	Wui::PanelBackground(ctx, cardRect, Wui::WuiColor{ 0.15f, 0.10f, 0.05f, 0.85f }, 6.0f);
	Wui::HighlightOutline(ctx, cardRect, Wui::WuiColor{ 0.95f, 0.55f, 0.15f, 0.90f }, 6.0f, 1.0f);

	Wui::Label(ctx, { cardRect.X + 8.0f, cardRect.Y + 6.0f },
		Wui::Tr("panel.properties.editor_only.badge", "[Editor-Only Entity]"), Wui::WuiColor{ 0.95f, 0.60f, 0.18f, 1.0f }, 12.0f);
	Wui::LabelWrapped(ctx, { cardRect.X + 8.0f, cardRect.Y + 24.0f }, hint, hintW, theme.TextMuted, theme.FontSizeCaption, theme);

	y += cardH + 8.0f;

	const Wui::WuiRect fieldsRect{ rect.X, y, rect.W, rect.H };
	const float fieldsHeight = DrawSchemaFields(ctx, y, fieldsRect, instance, schema.DisplayName, schema, visibleRect, changedFields);

	return (y - rect.Y) + fieldsHeight;
}
}
