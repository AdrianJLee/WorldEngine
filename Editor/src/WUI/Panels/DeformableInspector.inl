#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiResetField.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <type_traits>

namespace World::DeformableAuthoring
{
	inline bool HasTarget(Entity entity)
	{
		return entity.IsValid() && entity.HasComponent<TransformComponent>()
			&& (entity.HasComponent<SkinnedMeshRendererComponent>() || entity.HasComponent<MeshRendererComponent>());
	}

	inline bool CanAttach(Entity entity)
	{
		return HasTarget(entity) && entity.HasComponent<UUIDComponent>() && !entity.GetScene()->IsActive()
			&& entity.CanAddComponent(entt::type_id<DeformableComponent>().hash());
	}

	// Changes, addition and removal share one history path. Keep snapshots, never
	// pointers into component storage, which can move during a structural edit.
	class Change final : public IEditorCommand
	{
	public:
		Change(Entity owner, const Ref<Scene>& scene, std::optional<DeformableComponent> before,
			std::shared_ptr<DeformableComponent> after)
			: m_Scene(scene), m_Uuid(static_cast<uint64_t>(owner.GetComponent<UUIDComponent>().ID)),
			  m_Before(before), m_After(std::move(after))
		{
			m_Name = !m_Before ? Wui::Tr("panel.properties.deform.add", "Add local deformation")
				: !m_After ? Wui::Tr("panel.properties.deform.remove", "Remove local deformation")
				: Wui::Tr("panel.properties.deform.edit", "Edit local deformation");
		}

		void Execute() override { Apply(m_After.get()); }
		void Undo() override { Apply(m_Before ? &*m_Before : nullptr); }
		std::string_view GetName() const override { return m_Name; }
		size_t GetMemorySize() const override { return sizeof(*this) + m_Name.capacity() + (m_After ? sizeof(*m_After) : 0); }

	private:
		void Apply(const DeformableComponent* value)
		{
			const auto scene = m_Scene.lock();
			if (!scene || scene->IsActive()) return;
			Entity owner = scene->GetEntityByUUID(m_Uuid);
			if (!owner.IsValid()) return;
			const auto id = entt::type_id<DeformableComponent>().hash();
			if (!value)
			{
				if (owner.CanRemoveComponent(id)) owner.RemoveComponent(id);
				return;
			}
			if (!owner.HasComponent<DeformableComponent>())
			{
				if (!owner.CanAddComponent(id)) return;
				owner.AddComponent(id);
			}
			owner.GetComponent<DeformableComponent>() = *value;
		}

		std::weak_ptr<Scene> m_Scene;
		uint64_t m_Uuid;
		std::optional<DeformableComponent> m_Before;
		std::shared_ptr<DeformableComponent> m_After;
		std::string m_Name;
	};

	inline bool Attach(PanelHost& host, Entity entity)
	{
		const auto scene = host.GetActiveScene();
		if (!scene || host.IsReadOnlyMode() || !CanAttach(entity) || entity.GetScene() != scene.get())
			return false;
		const entt::entity handle = entity;
		if (!scene->DeferStructuralChange([handle](Scene& target) {
			Entity owner(&target, handle);
			if (CanAttach(owner)) owner.AddComponent(entt::type_id<DeformableComponent>().hash());
		}) || !entity.HasComponent<DeformableComponent>())
			return false;
		host.PushCommand(std::make_unique<Change>(entity, scene, std::nullopt,
			std::make_shared<DeformableComponent>(entity.GetComponent<DeformableComponent>())));
		host.MarkDocumentDirty();
		return true;
	}

	struct EditSession
	{
		Entity Owner;
		Wui::WuiContext::EditBinding Binding {};
		uint64_t Mount = 0;
		uint64_t Frame = 0;
		Wui::WuiId DragId = 0;
		std::weak_ptr<DeformableComponent> DragEnd;
	};

	inline float Draw(PanelHost& host, Wui::WuiContext& ctx, const Wui::WuiRect& bounds,
		const Wui::WuiRect& visible, Entity entity, DeformableComponent& volume, std::vector<std::string>& changes)
	{
		const auto& theme = host.Theme();
		const auto before = volume;
		const DeformableComponent defaults;
		const bool writable = !host.IsReadOnlyMode() && !entity.GetScene()->IsActive() && entity.HasComponent<UUIDComponent>();
		const auto locked = writable ? std::string() : Wui::Tr("panel.properties.deform.locked",
			"Editing requires an entity with a UUID and a stopped scene.");
		const auto live = Wui::Tr("panel.properties.deform.live", "No restart needed.");
		const std::string prefix = "properties.DeformableComponent.";
		auto& session = ctx.Persist<EditSession>(Wui::HashId("properties.deform.session"), {});
		const bool newSession = session.Owner != entity || session.Binding != ctx.CurrentEditBinding()
			|| session.Mount != ctx.Mount() || session.Frame + 1 != ctx.Frame() || !writable;
		if (newSession || ctx.Input().MouseClicked[0] || session.DragId != ctx.Focus())
			session.DragEnd.reset();
		session.Owner = entity;
		session.Binding = ctx.CurrentEditBinding();
		session.Mount = ctx.Mount();
		session.Frame = ctx.Frame();
		Wui::WuiId dragged = 0;
		bool editedField = false;
		float y = bounds.Y;
		const auto nextRow = [&]() {
			const Wui::WuiRect row { bounds.X, y, bounds.W, theme.ControlHeight };
			y += row.H + theme.PadSmall;
			return row;
		};
		const auto reachable = [&](const Wui::WuiRect& rect) {
			return ctx.HitTestRaw(visible, { rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f });
		};
		// Keep WUI's live text buffer while editing, but expose the component value
		// (including units) as soon as the drag, submission or reset commits.
		const auto annotate = [&](Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label,
			const std::string& hint, const std::string& value, bool enabled) {
			auto& tree = Wui::WuiAccessibility::Get();
			if (!tree.Enabled()) return;
			const auto* source = tree.Find(id);
			if (!source) return;
			auto node = *source;
			node.Label = label;
			node.Tooltip = hint;
			if (node.Kind != "text-field") node.Value = value;
			node.Rect = rect;
			node.Enabled = node.Interactive = enabled && reachable(rect);
			node.Focused = ctx.Focus() == id;
			tree.Register(node);
		};

		if (!HasTarget(entity))
			y += Wui::LabelWrapped(ctx, { bounds.X, y }, Wui::Tr("panel.properties.deform.missing",
				"Add a Transform and a mesh or skinned mesh renderer to preview this region."),
				bounds.W, theme.Warning, theme.FontSizeSmall, theme) + theme.PadSmall;

		const auto field = [&](const std::string& key, const char* name, const char* description,
			auto& value, auto initial, float lo, float hi, float step, const char* unit,
			const std::vector<std::string>* options = nullptr, const std::string& axis = {}) {
			using T = std::decay_t<decltype(value)>;
			const auto path = prefix + key + (axis.empty() ? "" : "." + axis);
			const auto id = Wui::HashId(path.c_str());
			if (newSession)
			{
				ctx.ErasePersist(id);
				if (ctx.Focus() == id) ctx.SetFocus(0);
				if (options && ctx.IsPopupOpen(id)) ctx.ClosePopup(id);
			}
			const auto format = [&](T v) -> std::string {
				if constexpr (std::is_same_v<T, bool>)
					return v ? Wui::Tr("panel.properties.common.on", "On") : Wui::Tr("panel.properties.common.off", "Off");
				else if constexpr (std::is_same_v<T, float>)
				{
					char text[64];
					const auto result = std::to_chars(text, text + sizeof(text), v, std::chars_format::fixed);
					return std::string(text, result.ptr) + (*unit ? " " : "") + unit;
				}
				else
					return options && v < options->size() ? (*options)[v] : std::to_string(v);
			};
			const auto label = Wui::TrLabel("panel.properties.deform." + key, name);
			Wui::PropertyRowDesc desc;
			desc.Label = label.Text + (axis.empty() ? "" : " " + axis);
			desc.Term = label.Term;
			desc.Tooltip = desc.Label + "  " + Wui::Tr("panel.properties.deform." + key + ".tip", description)
				+ "  " + Wui::Tr("panel.properties.deform.default", "Component default") + " " + format(initial)
				+ "  " + (writable ? live : locked);
			desc.A11yEnabled = false;
			desc.FieldHeight = theme.ControlHeight;
			desc.ResetModified = value != initial;
			desc.ResetId = Wui::HashId((path + ".reset").c_str());
			desc.ResetLabel = Wui::Tr("panel.properties.deform.reset", "Reset") + " " + desc.Label;
			desc.ResetTooltip = desc.Tooltip;
			const auto row = nextRow();
			if (!writable)
			{
				desc.InlineValue = true;
				desc.InlineValueText = desc.A11yValue = format(value);
				desc.A11yKind = "text";
				Wui::PropertyRow(ctx, id, row, desc, theme);
				return;
			}
			// In a narrow dock, keep a full-width numeric field below the label
			// instead of hiding the unit or allowing it to overlap the reset button.
			const float suffix = *unit ? ctx.MeasureTextWidth(unit, theme.FontSizeSmall) + theme.PadSmall : 0.0f;
			const bool stack = Wui::MeasurePropertyRow(row, 0.0f, true, 0.0f).Field.W < theme.ControlHeight * 3 + suffix;
			if (stack) desc.LabelWidth = row.W;
			const auto result = Wui::PropertyRow(ctx, 0, row, desc, theme);
			const auto split = Wui::SplitResetField(stack ? nextRow() : result.FieldRect);
			auto rect = split.Field;
			if (suffix > 0.0f && rect.W > suffix + theme.ControlHeight)
			{
				rect.W -= suffix;
				Wui::Label(ctx, { rect.X + rect.W + theme.PadSmall, rect.Y + (rect.H - theme.FontSizeSmall) * 0.5f },
					unit, theme.TextMuted, theme.FontSizeSmall);
			}
			const bool numeric = !options && !std::is_same_v<T, bool>;
			const auto old = value;
			bool submitted = false;
			if constexpr (std::is_same_v<T, bool>)
				submitted = Wui::Checkbox(ctx, id, rect, "", value, theme);
			else if constexpr (std::is_same_v<T, float>)
			{
				float edited = value;
				submitted = Wui::DragFloat(ctx, id, rect, edited, step, lo, hi, theme) && std::isfinite(edited);
				if (submitted) value = std::clamp(edited, lo, hi);
			}
			else if (options)
			{
				int index = value;
				submitted = Wui::Combo(ctx, id, rect, "", *options, index, theme) && index >= 0 && index < int(options->size());
				if (submitted) value = static_cast<T>(index);
			}
			else
			{
				int64_t edited = value;
				submitted = Wui::DragInt(ctx, id, rect, edited, static_cast<int64_t>(lo), static_cast<int64_t>(hi), theme);
				if (submitted) value = static_cast<T>(edited);
			}
			const bool reset = Wui::ResetFieldEnd(ctx, desc.ResetId, split.Reset, desc.ResetModified,
				writable, theme, desc.ResetLabel, desc.ResetTooltip, !std::is_same_v<T, bool> && suffix == 0.0f);
			if (desc.ResetModified)
			{
				annotate(desc.ResetId, split.Reset, desc.ResetLabel, desc.ResetTooltip, format(initial), true);
				if (ctx.IsHovered(split.Reset))
					Wui::ResetValueTooltip(ctx, split.Reset, desc.ResetLabel, format(old), format(initial));
			}
			if (reset)
			{
				Wui::DiscardResetDraft(ctx, id);
				value = initial;
			}
			if (value != old && (submitted || reset))
			{
				editedField = true;
				if (numeric && !reset && ctx.Focus() == id)
					dragged = id;
			}
			Wui::Tooltip(ctx, rect, desc.Tooltip);
			if constexpr (std::is_same_v<T, bool>)
				annotate(id, rect, desc.Label, desc.Tooltip, value ? "true" : "false", true);
			else
				annotate(id, rect, desc.Label, desc.Tooltip, format(value), true);
		};

		bool enabled = volume.Enabled != 0;
		field("Enabled", "Enabled", "Run the local volume on this mesh. The box stays visible when disabled.",
			enabled, defaults.Enabled != 0, 0, 1, 1, "");
		if (enabled != (volume.Enabled != 0)) volume.Enabled = enabled ? 1 : 0;

		const auto action = [&](const Wui::WuiRect& rect, const char* key, const std::string& label, const char* help) {
			const auto id = Wui::HashId((prefix + key).c_str());
			const auto hint = writable ? Wui::Tr(std::string("panel.properties.deform.") + key + ".tip", help) : locked;
			const auto text = Wui::EllipsizeMiddleToWidth(ctx, label, std::max(0.0f, rect.W - theme.Pad * 2), theme.FontSizeTitle);
			const bool clicked = Wui::ButtonEx(ctx, id, rect, text, theme, writable, false, hint);
			annotate(id, rect, label, hint, "", writable);
			return clicked && writable;
		};
		const auto presetName = Wui::Tr("panel.properties.deform.LeftChest", "Left chest preset");
		const auto mirrorName = Wui::Tr("panel.properties.deform.MirrorX", "Mirror X");
		const float nameWidth = std::max(ctx.MeasureTextWidth(presetName, theme.FontSizeTitle),
			ctx.MeasureTextWidth(mirrorName, theme.FontSizeTitle));
		auto left = nextRow();
		const bool stacked = left.W < (nameWidth + theme.Pad * 2) * 2 + theme.PadSmall;
		if (!stacked) left.W = (left.W - theme.PadSmall) * 0.5f;
		auto right = stacked ? nextRow() : left;
		if (!stacked) right.X += left.W + theme.PadSmall;
		const bool preset = action(left, "LeftChest", presetName,
			"Replace this box with the mannequin's left chest region in bind space and fix the -Z face. Preserve material and load.");
		const bool mirror = action(right, "MirrorX", mirrorName,
			"Move this region across the model's X = 0 plane. Swap -X and +X fixed faces. No second region is created.");

		const std::vector<std::string> faces { "-X", "+X", "-Y", "+Y", "-Z", "+Z" };
		field("AnchorFace", "Fixed face", "The crossed face is fixed. The arrow points from the opposite face towards it.",
			volume.AnchorFace, defaults.AnchorFace, 0, 5, 1, "", &faces);
		field("Pressure", "Test pressure", "Apply 0–50000 Pa inward on the free face when enabled. Reset to zero to release.",
			volume.Pressure, defaults.Pressure, 0, 50000, 10, "Pa");
		if (!volume.Enabled && volume.Pressure > 0)
			y += Wui::LabelWrapped(ctx, { bounds.X, y }, Wui::Tr("panel.properties.deform.inactive",
				"Enable local deformation to apply this pressure."), bounds.W, theme.Warning,
				theme.FontSizeSmall, theme) + theme.PadSmall;
		for (int i = 0; i < 3; ++i)
			field("Center", "Center", "Position in the model's bind pose, before entity scaling. Range -100000 to 100000 m.",
				volume.Center[i], defaults.Center[i], -100000, 100000, 0.001f, "m", nullptr, std::string(1, "XYZ"[i]));
		for (int i = 0; i < 3; ++i)
			field("HalfExtents", "Half size", "Distance from center to face along this local axis. Range 0.001–1000 m.",
				volume.HalfExtents[i], defaults.HalfExtents[i], 0.001f, 1000, 0.001f, "m", nullptr, std::string(1, "XYZ"[i]));
		field("Falloff", "Edge fraction", "Fraction of each half size used to blend into the original surface. Range 0.01–1.",
			volume.Falloff, defaults.Falloff, 0.01f, 1, 0.005f, "");
		field("Density", "Density", "Rest mass per unit volume. Range 1–30000 kg/m3.",
			volume.Density, defaults.Density, 1, 30000, 5, "kg/m3");
		field("BulkModulus", "Bulk modulus", "Resistance to volume change. Range 1–100000000 Pa.",
			volume.BulkModulus, defaults.BulkModulus, 1, 100000000, 100, "Pa");
		field("ShearModulus", "Shear modulus", "Resistance to shear. Range 1–100000000 Pa.",
			volume.ShearModulus, defaults.ShearModulus, 1, 100000000, 10, "Pa");
		field("Damping", "Damping", "Rate of velocity loss. Range 0–200 per second.",
			volume.Damping, defaults.Damping, 0, 200, 0.1f, "1/s");
		field("GravityScale", "Gravity scale", "Multiplier for scene gravity. Range 0–5.",
			volume.GravityScale, defaults.GravityScale, 0, 5, 0.01f, "x");
		field("Substeps", "Substeps", "Solver subdivisions per fixed tick. Range 1–16.",
			volume.Substeps, defaults.Substeps, 1, 16, 1, "");
		field("Iterations", "Iterations", "Constraint passes per substep. Range 1–32.",
			volume.Iterations, defaults.Iterations, 1, 32, 1, "");

		// The routed widget consumes mouse-up. Its last sample still belongs
		// to the previous command, even if no raw release reached the panel.
		const auto priorEnd = session.DragEnd;
		const bool held = ctx.Input().MouseDown[0] && ctx.IsTextInputActive();
		if (!held || ctx.Focus() != session.DragId)
			session.DragEnd.reset();
		if (!editedField && !preset && !mirror) return y - bounds.Y;
		// Apply after the controls have committed any in-progress numeric edit.
		if (preset)
		{
			volume.Center = { 0.10f, 1.40f, 0.11f };
			volume.HalfExtents = { 0.10f, 0.13f, 0.10f };
			volume.AnchorFace = 4;
		}
		if (mirror)
		{
			volume.Center.x = -volume.Center.x;
			if (volume.AnchorFace < 2) volume.AnchorFace ^= 1;
		}

		const auto mark = [&](const char* name, const auto& a, const auto& b) {
			if (a != b) changes.emplace_back(std::string("DeformableComponent.") + name);
		};
		mark("Center", before.Center, volume.Center);
		mark("HalfExtents", before.HalfExtents, volume.HalfExtents);
		mark("AnchorFace", before.AnchorFace, volume.AnchorFace);
		mark("Enabled", before.Enabled, volume.Enabled);
		mark("Pressure", before.Pressure, volume.Pressure);
		mark("Falloff", before.Falloff, volume.Falloff);
		mark("Density", before.Density, volume.Density);
		mark("BulkModulus", before.BulkModulus, volume.BulkModulus);
		mark("ShearModulus", before.ShearModulus, volume.ShearModulus);
		mark("Damping", before.Damping, volume.Damping);
		mark("GravityScale", before.GravityScale, volume.GravityScale);
		mark("Substeps", before.Substeps, volume.Substeps);
		mark("Iterations", before.Iterations, volume.Iterations);
		if (writable && !changes.empty())
		{
			auto end = dragged && session.DragId == dragged ? priorEnd.lock() : nullptr;
			if (end)
				*end = volume;
			else
			{
				end = std::make_shared<DeformableComponent>(volume);
				host.PushCommand(std::make_unique<Change>(entity, host.GetActiveScene(), before, end));
				session.DragId = held ? dragged : 0;
				if (session.DragId) session.DragEnd = end;
				else session.DragEnd.reset();
			}
			host.MarkDocumentDirty();
		}
		return y - bounds.Y;
	}
}
