#pragma once

#include "World/Renderer/Material.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class Entity;
	class Scene;

	// Authoring values. Only explicitly set fields and parameters belong to Patch.
	// SlotPath is the original model slot, MaterialPath is an optional replacement.
	struct MaterialSlotOverride
	{
		bool Skinned = false;
		int32_t MeshIndex = 0;
		int32_t Slot = -1;
		std::string ModelPath, SlotPath, MaterialPath;
		MaterialDocument Patch;
		std::map<std::string, ParamType> ParamTypes;
		AssetId ModelId, SlotId, MaterialId;
		uint64_t SlotLayout = 0;

		// Runtime-only, discarded on every value copy into or out of a scene.
		mutable Ref<Material> Resolved;
		mutable std::weak_ptr<Material> Base;
		mutable uint32_t BaseRevision = 0;
	};

	// Lock the transfer layout on both sides of the WorldRuntime boundary. The
	// STL fields have different sizes under MSVC's checked and release runtimes.
	static_assert(offsetof(MaterialSlotOverride, Skinned) == 0);
	static_assert(offsetof(MaterialSlotOverride, MeshIndex) == 4);
	static_assert(offsetof(MaterialSlotOverride, Slot) == 8);
	static_assert(offsetof(MaterialSlotOverride, ModelPath) == 16);
	static_assert(offsetof(MaterialSlotOverride, SlotPath) == 16 + sizeof(std::string));
	static_assert(offsetof(MaterialSlotOverride, MaterialPath) == 16 + 2 * sizeof(std::string));
	static_assert(offsetof(MaterialSlotOverride, Patch) == 16 + 3 * sizeof(std::string));
	static_assert(offsetof(MaterialSlotOverride, ParamTypes) == offsetof(MaterialSlotOverride, Patch) + sizeof(MaterialDocument));
	static_assert(offsetof(MaterialSlotOverride, ModelId) == offsetof(MaterialSlotOverride, ParamTypes) + sizeof(MaterialSlotOverride::ParamTypes));
	static_assert(offsetof(MaterialSlotOverride, SlotId) == offsetof(MaterialSlotOverride, ModelId) + 8);
	static_assert(offsetof(MaterialSlotOverride, MaterialId) == offsetof(MaterialSlotOverride, SlotId) + 8);
	static_assert(offsetof(MaterialSlotOverride, SlotLayout) == offsetof(MaterialSlotOverride, MaterialId) + 8);
	static_assert(offsetof(MaterialSlotOverride, Resolved) == offsetof(MaterialSlotOverride, SlotLayout) + 8);
	static_assert(offsetof(MaterialSlotOverride, Base) == offsetof(MaterialSlotOverride, Resolved) + sizeof(Ref<Material>));
	static_assert(offsetof(MaterialSlotOverride, BaseRevision) == offsetof(MaterialSlotOverride, Base) + sizeof(std::weak_ptr<Material>));
	static_assert(sizeof(MaterialSlotOverride) == offsetof(MaterialSlotOverride, BaseRevision) + 8);

	using MaterialSlotList = std::vector<MaterialSlotOverride>;
	WLD_API MaterialSlotList GetMaterialSlots(Entity entity);
	// An empty list removes the component. Invalid records leave the previous value intact.
	WLD_API bool SetMaterialSlots(Entity entity, const MaterialSlotList& records);
	WLD_API void BindMaterialSlot(MaterialSlotOverride& record, int32_t slot, const std::vector<std::string>& slots);
	// Borrowed until the next change to this entity's slots, removal or scene teardown.
	// A missing/ambiguous slot is left unbound. A unique path can survive slot reordering.
	WLD_API const MaterialSlotOverride* FindMaterialSlot(Entity entity, bool skinned,
		int32_t meshIndex, int32_t slot, const std::string& modelPath, const std::vector<std::string>& slots);

	namespace MaterialSlotStorage
	{
		void Install(Scene& scene);
		void RememberTemplate(Entity instance, Entity source, uint64_t localId = 0);
		void CopyTemplate(Entity destination, Entity source);
		uint64_t TemplateId(Entity instance);
		std::string LocalChanges(Entity instance);
		std::string Diff(Entity instance, Entity source);
		bool ApplyDiff(Entity entity, const std::string& yaml, std::string* error);
	}
}
