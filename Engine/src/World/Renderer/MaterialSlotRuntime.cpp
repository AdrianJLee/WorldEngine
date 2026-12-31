#include "wldpch.h"
#include "World/Renderer/MaterialSlotRuntime.h"
#include "World/Scene/Components.h"
#include "World/Renderer/MaterialLibrary.h"

namespace World
{
	namespace
	{
		thread_local const SlotPreviewScope* s_Preview = nullptr;
	}

	SlotPreviewScope::SlotPreviewScope(const SceneRenderer* view, Entity target, bool skinned,
		int32_t meshIndex, int32_t slot, const Ref<Material>& material)
		: m_Previous(s_Preview), m_View(view), m_Scene(target.IsValid() ? target.GetScene() : nullptr),
		  m_Material(material), m_Target(static_cast<entt::entity>(target)),
		  m_MeshIndex(meshIndex), m_Slot(slot), m_Skinned(skinned)
	{
		s_Preview = this;
	}

	SlotPreviewScope::~SlotPreviewScope() { s_Preview = m_Previous; }

	bool IsSlotPreviewView(const SceneRenderer* view, const Scene* scene)
	{
		return s_Preview && scene && s_Preview->m_View == view && s_Preview->m_Scene == scene && s_Preview->m_Material;
	}

	Ref<Material> GetSlotPreview(const SceneRenderer* view, const Scene* scene, entt::entity entity,
		bool skinned, int32_t meshIndex, int32_t slot)
	{
		if (!IsSlotPreviewView(view, scene) || s_Preview->m_Target != entity || s_Preview->m_Skinned != skinned
			|| s_Preview->m_MeshIndex != meshIndex || s_Preview->m_Slot != slot)
			return {};
		return s_Preview->m_Material;
	}

	Ref<Material> SlotFallback(Entity entity, bool skinned, const Ref<Material>& cached)
	{
		const auto color = !skinned && entity.HasComponent<MeshRendererComponent>()
			? entity.GetComponent<MeshRendererComponent>().Color : glm::vec4(1.f);
		if (cached && cached->GetPath().empty() && cached->GetDesc().BaseColor == color) return cached;
		auto parent = MaterialLibrary::Get().CreateDefault();
		parent->SetBaseColor(color);
		parent->SetRoughness(.25f);
		parent->SetBlendMode(color.a < .999f ? MaterialBlendMode::Transparent : MaterialBlendMode::Opaque);
		parent->MarkDirty(false);
		return parent;
	}

	Ref<Material> CreateSlotLayer(const MaterialSlotOverride& record, const Ref<Material>& base, std::string* error)
	{
		auto& library = MaterialLibrary::Get();
		auto patch = record.Patch;
		patch.ParentPath = base ? base->GetPath() : std::string{};
		patch.HasShader = false;
		patch.Overridden.Clear(MaterialField::Name);
		patch.Identity = {};
		auto layer = library.CreateDefault();
		// Keep declarations that have disappeared or changed type in the serialized
		// record. They must not poison the remaining, compatible shader values.
		patch.Params.erase(std::remove_if(patch.Params.begin(), patch.Params.end(), [&](const auto& p)
		{
			const auto* decl = base ? FindParamDecl(base->Params(), p.Name) : nullptr;
			const auto type = record.ParamTypes.find(p.Name);
			return !decl || (type != record.ParamTypes.end() && type->second != decl->Type)
				|| !BuildParamWarnings(base->Params(), {p}, base->ShaderPath()).empty();
		}), patch.Params.end());
		if (!layer->RestoreDocument(patch, error)) return {};
		if (base && layer->ResolvedParent() != base && !layer->Rebase(base, error)) return {};
		layer->MarkDirty(false);
		return layer;
	}

	Ref<Material> ResolveSlotMaterial(Entity entity, bool skinned, int32_t meshIndex,
		int32_t slot, const std::string& modelPath, const std::vector<std::string>& slots, const Ref<Material>& base)
	{
		const auto* record = FindMaterialSlot(entity, skinned, meshIndex, slot, modelPath, slots);
		if (!record) return base;
		Ref<Material> parent = record->MaterialPath.empty() ? base : MaterialLibrary::Get().Load(record->MaterialPath);
		if (!record->MaterialPath.empty() && (!parent || (record->MaterialId.IsValid()
			&& record->MaterialId != parent->Identity()))) return base;
		if (record->Patch.Overridden.Empty() && record->Patch.Params.empty()) return parent;
		if (!parent) parent = SlotFallback(entity, skinned, record->Base.lock());
		const auto revision = parent ? parent->GetRevision() : 0;
		if (!record->Resolved || record->Base.lock() != parent || record->BaseRevision != revision)
		{
			record->Resolved = CreateSlotLayer(*record, parent);
			record->Base = parent;
			record->BaseRevision = revision;
		}
		return record->Resolved ? record->Resolved : parent;
	}
}
