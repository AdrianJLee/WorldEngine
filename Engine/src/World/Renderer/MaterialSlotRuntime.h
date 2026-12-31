#pragma once

#include "World/Scene/Entity.h"
#include "World/Scene/MaterialSlotOverrides.h"

namespace World
{
	class SceneRenderer;
	// The fallback is an in-memory parent only. Never persist its defaults as overrides.
	WLD_API Ref<Material> SlotFallback(Entity entity, bool skinned, const Ref<Material>& cached = {});

	// Returns a detached, editable layer. Its parent and all other slots remain read-only.
	WLD_API Ref<Material> CreateSlotLayer(const MaterialSlotOverride& record,
		const Ref<Material>& base, std::string* error = nullptr);
	WLD_API Ref<Material> ResolveSlotMaterial(Entity entity, bool skinned, int32_t meshIndex,
		int32_t slot, const std::string& modelPath, const std::vector<std::string>& slots, const Ref<Material>& base);

	// Only the issuing view can see this override. A scope is confined to one submission.
	class WLD_API SlotPreviewScope final
	{
	public:
		SlotPreviewScope(const SceneRenderer* view, Entity target, bool skinned,
			int32_t meshIndex, int32_t slot, const Ref<Material>& material);
		~SlotPreviewScope();
		SlotPreviewScope(const SlotPreviewScope&) = delete;
		SlotPreviewScope& operator=(const SlotPreviewScope&) = delete;
	private:
		friend WLD_API bool IsSlotPreviewView(const SceneRenderer*, const Scene*);
		friend WLD_API Ref<Material> GetSlotPreview(const SceneRenderer*, const Scene*, entt::entity, bool, int32_t, int32_t);
		const SlotPreviewScope* m_Previous;
		const SceneRenderer* m_View;
		const Scene* m_Scene;
		Ref<Material> m_Material;
		entt::entity m_Target;
		int32_t m_MeshIndex, m_Slot;
		bool m_Skinned;
	};
	WLD_API bool IsSlotPreviewView(const SceneRenderer* view, const Scene* scene);
	WLD_API Ref<Material> GetSlotPreview(const SceneRenderer* view, const Scene* scene,
		entt::entity entity, bool skinned, int32_t meshIndex, int32_t slot);
}
