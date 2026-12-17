#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Physics/ClothSystem.h"

#include <array>
#include <optional>

namespace World::ClothAuthoring
{
	enum class Tool { Select, Grab, Cut, Paint, Smooth };
	using Fabric = Asset::ClothAsset;
	using Draft = std::shared_ptr<const Fabric>;

	// Frozen when the first asset edit is made. All subsequent strokes and undo
	// entries for this working copy share the same unmodified source.
	struct DraftOrigin
	{
		Draft Original;
		ClothComponent Cloth;
		std::optional<ClothInteractionComponent> Interaction;
	};
	using Origin = std::shared_ptr<const DraftOrigin>;

	// Only the editor stores a working copy. Never mutate a shared asset while brushing.
	struct Snapshot
	{
		std::optional<ClothComponent> Cloth;
		std::optional<ClothInteractionComponent> Interaction;
		std::optional<ClothDamageComponent> Damage;
		Draft Preview;
		Origin Base;
	};
	struct Workspace
	{
		Entity Owner;
		Tool Mode = Tool::Select;
		bool AutoWeights = false;
		int Channel = 0;
		float Radius = 0.12f, Strength = 0.5f, CutRadius = 0.012f;
		std::array<float, 5> Values { 1.0f, 0.0f, 1.0f, 1.0f, 1.0f };
		Draft Preview;
		Origin Base;
		uint64_t PreviewTopology = 0;
		std::string SaveAs = "cloth/cloth.wcloth";
		std::string Error;
		std::weak_ptr<Snapshot> DragEnd;
		std::string DragField;
	};
	struct Stroke
	{
		Entity Owner;
		Tool Mode = Tool::Select;
		glm::vec3 LastPoint {}, PlaneNormal {}, Offset {};
		glm::vec2 LastCursor {};
		uint64_t LastCutFrame = 0;
		bool HasPoint = false;
		uint32_t Vertex = UINT32_MAX;
		Snapshot Before;
		std::shared_ptr<Fabric> Working;
		std::vector<std::vector<uint32_t>> Neighbors;
		bool Changed = false;
	};
	Workspace& For(Entity owner);
	void SetTool(Workspace& work, Tool mode);
	void SyncWeightPreview(Entity active);
	void SyncPreviews(const Ref<Scene>& scene);
	Snapshot Capture(Entity owner);
	void Commit(PanelHost& host, Entity owner, const Snapshot& before, const std::string& label,
		const std::string& dragField = {});
	bool ApplyDraft(Entity owner, Draft asset);
	void BeginOverride(Entity owner, const Snapshot& before);
	bool Save(PanelHost& host, Entity owner, const std::string& logical, bool copy);
	bool CreateAsset(PanelHost& host, const std::filesystem::path& path, std::string* error);
	void Open(PanelHost& host, const std::string& logical);
	bool CanConvert(Entity entity);
	void Create(PanelHost& host, const glm::vec3& spawn, uint8_t shape, const std::string& name);
	std::vector<std::string> ShapeNames();
	bool Paint(Stroke& stroke, const ClothHit& hit, bool smooth);
	void EndStroke(PanelHost& host, Stroke& stroke);
}
