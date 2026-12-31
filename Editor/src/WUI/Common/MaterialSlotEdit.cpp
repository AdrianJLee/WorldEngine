#include "wldpch.h"
#include "WUI/Common/MaterialSlotEdit.h"
#include "WUI/Shell/EditorShell.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/WUI/WuiLocalization.h"
#include <algorithm>

namespace World::Editor
{
	namespace
	{
		struct RendererInfo { AssetRef Model, Shared; int32_t Index; };
		bool ReadRenderer(Entity object, bool skinned, RendererInfo& out)
		{
			if (!object.IsValid() || object.GetScene()->IsPendingDestroy(object)) return false;
			if (skinned && object.HasComponent<SkinnedMeshRendererComponent>())
			{
				const auto& c = object.GetComponent<SkinnedMeshRendererComponent>();
				out = { c.Mesh, c.Material, c.MeshIndex };
				return true;
			}
			if (!skinned && object.HasComponent<MeshRendererComponent>())
			{
				const auto& c = object.GetComponent<MeshRendererComponent>();
				out = { c.Mesh, c.Material, c.MeshIndex };
				return true;
			}
			return false;
		}

		bool SameAddress(const MaterialSlotOverride& a, const MaterialSlotOverride& b)
		{
			return a.Skinned == b.Skinned && a.MeshIndex == b.MeshIndex && a.ModelPath == b.ModelPath
				&& a.Slot == b.Slot && a.SlotPath == b.SlotPath && a.SlotLayout == b.SlotLayout
				&& a.ModelId == b.ModelId && a.SlotId == b.SlotId;
		}

		bool SameValue(const MaterialSlotOverride& a, const MaterialSlotOverride& b)
		{
			return a.MaterialPath == b.MaterialPath && a.MaterialId == b.MaterialId && a.ParamTypes == b.ParamTypes
				&& a.Patch.Overridden == b.Patch.Overridden && a.Patch.Params == b.Patch.Params
				&& a.Patch.ParamBindings == b.Patch.ParamBindings
				&& MaterialIO::MergeDocument(a.Patch, nullptr) == MaterialIO::MergeDocument(b.Patch, nullptr);
		}

		// Keep the menu and the per-frame target check on the same definition of
		// an address, without copying the complete slot layout for every part.
		template<class Visitor>
		bool VisitSlots(const Mesh& mesh, int32_t index, Visitor visit)
		{
			if (index < 0 || size_t(index) >= mesh.GetMeshes().size()) return false;
			const auto& range = mesh.GetMeshes()[index];
			const auto& parts = mesh.GetSubmeshes();
			if (range.FirstSubmesh > parts.size() || range.SubmeshCount > parts.size() - range.FirstSubmesh) return false;
			if (!range.SubmeshCount) return visit(-1);
			for (size_t i = 0; i < range.SubmeshCount; ++i)
			{
				const auto slot = parts[range.FirstSubmesh + i].MaterialSlot;
				if (visit(slot >= 0 && size_t(slot) < mesh.GetMaterialSlots().size() ? slot : -1)) return true;
			}
			return false;
		}

		class SlotCommand final : public IEditorCommand
		{
		public:
			SlotCommand(Entity target, MaterialSlotList before, MaterialSlotList after, uint64_t gesture)
				: Owner(target.GetScene()), Id(target.GetComponent<UUIDComponent>().ID),
				Before(std::move(before)), After(std::move(after)), Gesture(gesture) {}
			std::string_view GetName() const override { return "Edit material slot"; }
			void Execute() override { Apply(After); }
			void Undo() override { Apply(Before); }
			bool Extend(Entity e, uint64_t gesture, const MaterialSlotList& records)
			{
				if (!gesture || Gesture != gesture || Owner != e.GetScene() || Id != e.GetComponent<UUIDComponent>().ID)
					return false;
				After = records;
				return true;
			}
		private:
			void Apply(const MaterialSlotList& records)
			{
				Entity e = Owner->GetEntityByUUID(Id);
				if (e.IsValid()) SetMaterialSlots(e, records);
			}
			Scene* Owner;
			UUID Id;
			MaterialSlotList Before, After;
			uint64_t Gesture;
		};

		bool Commit(PanelHost& host, Entity entity, MaterialSlotList before, MaterialSlotList after, uint64_t gesture)
		{
			if (host.IsReadOnlyMode() || !entity.IsValid() || host.GetActiveScene().get() != entity.GetScene()
				|| !entity.HasComponent<UUIDComponent>() || !SetMaterialSlots(entity, after)) return false;
			auto& history = host.GetCommandHistory();
			auto* prior = dynamic_cast<SlotCommand*>(history.LatestUndoCommand());
			if (!prior || !prior->Extend(entity, gesture, after))
				host.PushCommand(std::make_unique<SlotCommand>(entity, std::move(before), std::move(after), gesture));
			host.MarkDocumentDirty();
			return true;
		}
	}

	uint64_t SlotGesture(Wui::WuiContext& ctx, uint64_t& gesture)
	{
		static uint64_t next = 0;
		if (!ctx.Input().MouseDown[0]) gesture = 0;
		else if (!gesture || ctx.Input().MouseClicked[0]) gesture = ++next;
		return gesture;
	}

	std::vector<SlotTarget> EnumerateSlots(Entity object, bool skinned)
	{
		RendererInfo info {};
		if (!ReadRenderer(object, skinned, info) || !object.HasComponent<UUIDComponent>()) return {};
		SlotTarget target;
		target.Object = object;
		target.Skinned = skinned;
		target.MeshIndex = info.Index;
		target.ObjectId = static_cast<uint64_t>(object.GetComponent<UUIDComponent>().ID);
		target.ModelPath = StringPool::Get().PathOf(info.Model.Path);
		target.ModelId = info.Model.Identity;
		if (!info.Model.HasPath()) return skinned ? std::vector<SlotTarget>{} : std::vector<SlotTarget>{target};
		auto mesh = Mesh::LoadWModel(info.Model.Path);
		if (!mesh) return {};
		target.Slots = mesh->GetMaterialSlots();
		std::vector<SlotTarget> results;
		VisitSlots(*mesh, info.Index, [&](int32_t slot)
		{
			target.Slot = slot;
			if (std::none_of(results.begin(), results.end(), [&](const auto& t) { return t.Slot == target.Slot; }))
				results.push_back(target);
			return false;
		});
		return results;
	}

	bool SlotTarget::Valid(PanelHost& host) const
	{
		auto object = Object;
		RendererInfo info {};
		if (!ReadRenderer(object, Skinned, info) || host.GetActiveScene().get() != object.GetScene()
			|| !object.HasComponent<UUIDComponent>() || static_cast<uint64_t>(object.GetComponent<UUIDComponent>().ID) != ObjectId
			|| info.Index != MeshIndex || info.Model.Identity != ModelId
			|| StringPool::Get().PathOf(info.Model.Path) != ModelPath) return false;
		if (!info.Model.HasPath()) return !Skinned && Slot == -1 && Slots.empty();
		const auto mesh = Mesh::LoadWModel(info.Model.Path);
		return mesh && mesh->GetMaterialSlots() == Slots
			&& VisitSlots(*mesh, MeshIndex, [&](int32_t slot) { return slot == Slot; });
	}

	std::string SlotTarget::Key() const
	{
		return std::to_string(EditorShell::SceneEditKey(Object.GetScene())) + "/" + std::to_string(ObjectId)
			+ (Skinned ? "/skin/" : "/mesh/") + std::to_string(MeshIndex) + "/" + std::to_string(Slot)
			+ "/" + std::to_string(Wui::HashId(ModelPath.c_str()));
	}

	std::string SlotTarget::Label() const
	{
		if (Slot < 0) return Wui::Tr("material.local.whole", "Whole mesh");
		const auto stem = std::filesystem::u8path(Slots[Slot]).stem().u8string();
		return std::to_string(Slot + 1) + " · " + (stem.empty() ? Wui::Tr("material.local.empty", "Unassigned") : stem);
	}

	MaterialSlotOverride SlotTarget::Record() const
	{
		if (const auto* p = FindMaterialSlot(Object, Skinned, MeshIndex, Slot, ModelPath, Slots))
			return *p;
		MaterialSlotOverride record;
		record.Skinned = Skinned;
		record.MeshIndex = MeshIndex;
		record.ModelPath = ModelPath;
		record.ModelId = ModelId;
		BindMaterialSlot(record, Slot, Slots);
		return record;
	}

	Ref<Material> SlotTarget::Parent(const Ref<Material>& cached) const
	{
		RendererInfo info {};
		if (!ReadRenderer(Object, Skinned, info)) return {};
		const auto* p = FindMaterialSlot(Object, Skinned, MeshIndex, Slot, ModelPath, Slots);
		if (p && !p->MaterialPath.empty())
		{
			const auto chosen = MaterialLibrary::Get().Load(p->MaterialPath);
			return chosen && (!p->MaterialId.IsValid() || p->MaterialId == chosen->Identity()) ? chosen : nullptr;
		}
		if (info.Shared.HasPath())
			if (auto parent = MaterialLibrary::Get().Load(info.Shared.Path)) return parent;
		if (Slot >= 0 && !Slots[Slot].empty())
			if (auto parent = MaterialLibrary::Get().Load(Slots[Slot])) return parent;
		return SlotFallback(Object, Skinned, cached);
	}

	bool SetSlot(PanelHost& host, const SlotTarget& target, MaterialSlotOverride value, uint64_t gesture, const MaterialSlotOverride* rebind)
	{
		if (host.IsReadOnlyMode() || !target.Valid(host)) return false;
		const auto old = target.Record();
		auto before = GetMaterialSlots(target.Object);
		if (rebind)
		{
			const auto source = std::find_if(before.begin(), before.end(), [&](const auto& r) { return SameAddress(r, *rebind); });
			if (source == before.end() || !SameValue(*source, *rebind)
				|| std::any_of(before.begin(), before.end(), [&](const auto& r) { return !SameAddress(r, *rebind) && SameAddress(r, old); }))
				return false;
		}
		else if (SameValue(old, value)) return true;
		auto after = before;
		after.erase(std::remove_if(after.begin(), after.end(), [&](const auto& r)
			{ return SameAddress(r, rebind ? *rebind : old); }), after.end());
		value.Skinned = target.Skinned;
		value.MeshIndex = target.MeshIndex;
		value.ModelPath = target.ModelPath;
		value.ModelId = target.ModelId;
		BindMaterialSlot(value, target.Slot, target.Slots);
		if (!value.MaterialPath.empty() || !value.Patch.Overridden.Empty() || !value.Patch.Params.empty())
			after.push_back(std::move(value));
		return Commit(host, target.Object, std::move(before), std::move(after), gesture);
	}

	bool ClearUnboundSlot(PanelHost& host, Entity entity, const MaterialSlotOverride& old)
	{
		if (host.IsReadOnlyMode() || !entity.IsValid() || entity.GetScene() != host.GetActiveScene().get()
			|| entity.GetScene()->IsPendingDestroy(entity)) return false;
		auto before = GetMaterialSlots(entity);
		auto after = before;
		after.erase(std::remove_if(after.begin(), after.end(), [&](const auto& r) { return SameAddress(r, old) && SameValue(r, old); }), after.end());
		if (before.size() == after.size()) return false;
		return Commit(host, entity, std::move(before), std::move(after), 0);
	}

	void RecordSlotRemoval(PanelHost& host, Entity entity, MaterialSlotList before)
	{
		if (!before.empty() && entity.IsValid() && entity.HasComponent<UUIDComponent>())
			host.PushCommand(std::make_unique<SlotCommand>(entity, std::move(before), MaterialSlotList{}, 0));
	}

	bool WriteLayer(PanelHost& host, const SlotTarget& target, const Material& layer, uint64_t gesture)
	{
		if (!target.Valid(host)) return false;
		auto record = target.Record();
		auto next = layer.ToDocument();
		next.ParentPath.clear();
		next.Identity = {};
		next.HasShader = false;
		next.Overridden.Clear(MaterialField::Name);
		// Preserve orphaned declarations until explicitly reset or their type returns.
		for (const auto& previous : record.Patch.Params)
		{
			const auto* decl = FindParamDecl(layer.Params(), previous.Name);
			const auto oldType = record.ParamTypes.find(previous.Name);
			if ((!decl || (oldType != record.ParamTypes.end() && oldType->second != decl->Type))
				&& !layer.HasParamOverride(previous.Name))
				next.Params.push_back(previous);
		}
		for (const auto& param : layer.ParamOverrides())
			if (const auto* decl = FindParamDecl(layer.Params(), param.Name))
			{
				if (layer.ParamOwner(param.Name) != &layer) continue;
				record.ParamTypes[param.Name] = decl->Type;
				next.ParamBindings[param.Name] = {layer.ShaderPath(), decl->Type};
			}
		record.Patch = std::move(next);
		return SetSlot(host, target, std::move(record), gesture);
	}
}
