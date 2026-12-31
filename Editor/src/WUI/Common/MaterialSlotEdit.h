#pragma once
#include "WUI/Common/EditorPanel.h"
#include "World/Renderer/MaterialSlotRuntime.h"
#include "World/Renderer/Mesh.h"

namespace World::Editor
{
	// An address is locked to the entity generation and original model layout.
	struct SlotTarget
	{
		Entity Object;
		bool Skinned = false;
		int32_t MeshIndex = 0, Slot = -1;
		std::string ModelPath;
		std::vector<std::string> Slots;
		AssetId ModelId;
		uint64_t ObjectId = 0;
		std::string Key() const;
		std::string Label() const;
		bool Valid(PanelHost& host) const;
		MaterialSlotOverride Record() const;
		Ref<Material> Parent(const Ref<Material>& cached = {}) const;
	};

	std::vector<SlotTarget> EnumerateSlots(Entity object, bool skinned);
	bool SetSlot(PanelHost& host, const SlotTarget& target, MaterialSlotOverride value,
		uint64_t gesture = 0, const MaterialSlotOverride* rebind = nullptr);
	bool WriteLayer(PanelHost& host, const SlotTarget& target, const Material& layer, uint64_t gesture);
	bool ClearUnboundSlot(PanelHost& host, Entity entity, const MaterialSlotOverride& old);
	void RecordSlotRemoval(PanelHost& host, Entity entity, MaterialSlotList before);
	uint64_t SlotGesture(Wui::WuiContext& ctx, uint64_t& gesture);
}
