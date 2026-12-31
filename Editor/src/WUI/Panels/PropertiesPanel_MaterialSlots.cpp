#include "PropertiesPanel_Internal.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/MaterialSlotEdit.h"
#include "WUI/Shell/EditorShell.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/WUI/WuiResetField.h"

namespace World
{
	float PropertiesPanel::DrawMaterialSlots(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity, bool skinned)
	{
		using namespace Wui;
		const auto& theme = m_Host.Theme();
		const auto slots = Editor::EnumerateSlots(entity, skinned);
		if (slots.empty()) return 0;
		if (m_SlotSelection != entity)
		{
			m_SlotSelection = entity;
			m_SlotIndex[0] = m_SlotIndex[1] = 0;
			m_SlotGesture[0] = m_SlotGesture[1] = 0;
		}
		auto& index = m_SlotIndex[skinned];
		if (index < 0 || size_t(index) >= slots.size()) index = 0;
		std::vector<std::string> names;
		for (const auto& slot : slots) names.push_back(slot.Label());
		const float x = rect.X + 4, w = std::max(0.f, rect.W - 8);
		float y = rect.Y + 8;
		const bool writable = !m_Host.IsReadOnlyMode();
		const auto text = Tr("material.local.part", "Material slot");
		const auto prefix = skinned ? "properties.material.skin" : "properties.material.mesh";
		Combo(ctx, HashId(prefix), {x, y, w, 24}, text, names, index, theme, text + " · " + names[index]);
		y += 28;
		const auto& target = slots[index];
		const auto key = target.Key();
		const auto id = [&](const char* name) { return HashId((key + name).c_str()); };
		const auto previous = ctx.SetEditBinding(EditorShell::SceneEditKey(entity.GetScene()), target.ObjectId, HashId(key.c_str()));
		auto record = target.Record();
		auto parent = target.Parent(m_SlotBase[skinned]);
		m_SlotBase[skinned] = parent;
		Editor::AssetFieldOptions options;
		options.Owner = key;
		options.Extensions = ".wmat";
		options.Enabled = writable;
		options.EmptyLabel = Tr("material.local.follow", "Inherit");
		if (parent && !parent->GetPath().empty()) options.EmptyLabel += " · " + std::filesystem::u8path(parent->GetPath()).stem().u8string();
		options.Tooltip = Tr("material.local.binding_tip", "Assign only to this part. Clear to inherit the mesh or model material.");
		options.ValidateCommit = [&](const std::string& path)
		{
			if (path.empty()) return true;
			std::string error;
			if (MaterialLibrary::Get().LoadIndependent(path, &error)) return true;
			m_Host.Notify(error);
			return false;
		};
		std::string replacement = record.MaterialPath;
		if (Editor::AssetReferenceField(ctx, id("/asset"), {x, y, w, 24}, text, replacement, options, m_Host)
			&& writable && replacement != record.MaterialPath)
		{
			record.MaterialPath = replacement;
			record.MaterialId = {};
			if (!replacement.empty())
				if (auto material = MaterialLibrary::Get().Load(replacement)) record.MaterialId = material->Identity();
			if (!Editor::SetSlot(m_Host, target, record))
				m_Host.Notify(Tr("material.local.failed", "Material slot changed. Check the binding."));
			parent = target.Parent();
			record = target.Record();
		}
		y += 28;
		if (!parent)
		{
			const auto warning = Tr("material.local.failed", "Material slot changed. Check the binding.");
			Label(ctx,{x,y+4},EllipsizeMiddleToWidth(ctx,warning,w,theme.FontSizeSmall),theme.Warning,theme.FontSizeSmall);
			Tooltip(ctx,{x,y,w,24},warning);
			ctx.SetEditBinding(previous);
			return y+28-rect.Y;
		}
		const auto gesture = Editor::SlotGesture(ctx, m_SlotGesture[skinned]);
		auto parameter = [&](MaterialField field, const std::string& label, float MaterialDesc::*member)
		{
			const auto address = id(MaterialIO::FieldKey(field));
			const float inherited = (parent ? parent->GetDesc() : MaterialIO::DefaultMaterialDesc()).*member;
			const bool modified = record.Patch.Overridden.Has(field);
			float value = modified ? record.Patch.Values.*member : inherited;
			const float width = std::min(88.f, w * .40f);
			Label(ctx, {x, y + 4}, EllipsizeMiddleToWidth(ctx, label, width - 4, theme.FontSizeSmall),
				modified ? theme.Accent : theme.TextMuted, theme.FontSizeSmall);
			auto layout = SplitResetField({ x + width, y, w - width, 24 });
			bool changed = false;
			if (writable && DragFloat(ctx, address, layout.Field, value, .005f, 0.f, 1.f, theme))
			{
				record.Patch.Values.*member = value;
				record.Patch.Overridden.Set(field);
				changed = true;
			}
			if (!writable) Label(ctx, {layout.Field.X, y+4}, std::to_string(value), theme.TextMuted, theme.FontSizeSmall);
			const auto tip = Tr("material.local.inherited", "Inherited value") + " · " + std::to_string(inherited);
			Tooltip(ctx, layout.Field, label + "  0–1 · " + tip);
			const bool reset = ResetFieldEnd(ctx, address ^ HashId("local.reset"), layout.Reset, modified, writable, theme, label, tip);
			if (reset) record.Patch.Overridden.Clear(field);
			if (changed || reset)
			{
				if (Editor::SetSlot(m_Host, target, record, reset ? 0 : gesture))
				{
					if (reset) DiscardResetDraft(ctx, address);
				}
				else m_Host.Notify(Tr("material.local.failed", "Material slot changed. Check the binding."));
			}
			y += 28;
		};
		parameter(MaterialField::Roughness, Tr("material.local.roughness", "Roughness"), &MaterialDesc::Roughness);
		parameter(MaterialField::Metallic, Tr("material.local.metallic", "Metallic"), &MaterialDesc::Metallic);
		const bool stack = w < 216;
		const float bw = stack ? w : (w - 4) * .5f;
		if (ButtonEx(ctx, id("/edit"), {x,y,bw,24}, Tr("material.local.edit", "Edit this part"), theme, writable, true,
			Tr("material.local.edit_tip", "Edit appearance, textures and rendering for this object only.")))
			m_Host.OpenLocalMaterial(entity, skinned, target.Slot);
		if (stack) y += 28;
		if (ButtonEx(ctx, id("/shared"), {stack ? x : x+bw+4,y,bw,24}, Tr("material.local.shared", "Open shared"), theme,
			parent && !parent->GetPath().empty(), false, Tr("material.local.shared_tip", "Editing the shared material can affect all of its users.")))
			m_Host.OpenMaterialEditor(parent->GetPath());
		ctx.SetEditBinding(previous);
		return y + 28 - rect.Y;
	}

	float PropertiesPanel::DrawUnboundMaterials(Wui::WuiContext& ctx, const Wui::WuiRect& rect, Entity entity)
	{
		using namespace Wui;
		const auto& theme = m_Host.Theme();
		const auto records = GetMaterialSlots(entity);
		float y = rect.Y + 4;
		const auto label = [&](const std::string& text, bool warning)
		{
			Label(ctx, {rect.X+4,y+4}, EllipsizeMiddleToWidth(ctx, text, rect.W-8, theme.FontSizeSmall),
				warning ? theme.Warning : theme.TextMuted, theme.FontSizeSmall);
			Tooltip(ctx, {rect.X,y,rect.W,24}, text);
			y += 24;
		};
		label(Tr("material.local.slot_info", "Edit each part in the mesh renderer above."), false);
		for (size_t i = 0; i < records.size(); ++i)
		{
			const auto& r = records[i];
			const auto slots = Editor::EnumerateSlots(entity, r.Skinned);
			const auto match = std::find_if(slots.begin(), slots.end(), [&](const auto& t)
			{
				const auto* p = FindMaterialSlot(entity, t.Skinned, t.MeshIndex, t.Slot, t.ModelPath, t.Slots);
				return p && p->Slot == r.Slot && p->SlotPath == r.SlotPath && p->ModelPath == r.ModelPath
					&& p->MeshIndex == r.MeshIndex && p->SlotLayout == r.SlotLayout;
			});
			const auto key = "material.record." + std::to_string(i);
			if (match != slots.end())
			{
				if (ActionButton(ctx, HashId(key.c_str()), {rect.X+4,y,rect.W-8,24},
					match->Label() + " · " + std::to_string(r.Patch.Overridden.Count() + r.Patch.Params.size()), theme))
					m_Host.OpenLocalMaterial(entity, r.Skinned, match->Slot);
				y += 28;
				continue;
			}
			label(Tr("material.local.orphan", "Needs rebinding") + " · " + r.SlotPath, true);
			std::vector<std::string> options { Tr("material.local.choose", "Rebind to…") };
			for (const auto& t : slots) options.push_back(t.Label());
			int choice = 0;
			if (!m_Host.IsReadOnlyMode() && !slots.empty()
				&& Combo(ctx, HashId((key+".rebind").c_str()), {rect.X+4,y,rect.W-8,24}, options[0], options, choice, theme)
				&& choice > 0 && size_t(choice) <= slots.size())
			{
				if (!Editor::SetSlot(m_Host, slots[choice-1], r, 0, &r))
					m_Host.Notify(Tr("material.local.occupied", "That slot already has overrides. Choose an unused slot."));
				break;
			}
			y += 28;
			if (ActionButton(ctx, HashId((key+".discard").c_str()), {rect.X+4,y,rect.W-8,24},
				Tr("material.local.discard", "Remove unbound override"), theme, !m_Host.IsReadOnlyMode(), {}, true))
			{
				Editor::ClearUnboundSlot(m_Host, entity, r);
				break;
			}
			y += 28;
		}
		return y + 4 - rect.Y;
	}
}
