#include "PropertiesPanel_Internal.h"
#include "World/WUI/WuiResetField.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/EntityDrop.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "World/Physics/PhysicsMaterial.h"
#include "World/Core/StringPool.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include <cstdio>
#include <unordered_map>

namespace World
{

using namespace PropertiesPanelDetail;

namespace
{
	std::string FormatEntityRefDisplay(Scene* scene, uint64_t uuid)
	{
		if (uuid == 0)
			return Wui::Tr("panel.properties.entity_ref.none", "(None)");
		if (scene)
		{
			Entity target = scene->GetEntityByUUID(uuid);
			if (target.IsValid())
			{
				if (target.HasComponent<TagComponent>())
				{
					const std::string& tag = StringPool::Get().NameOf(target.GetComponent<TagComponent>().Tag);
					if (!tag.empty())
						return tag;
				}
				return "Entity #" + std::to_string(static_cast<uint32_t>(static_cast<entt::entity>(target)));
			}
		}
		return Wui::TrFormat("panel.properties.entity_ref.missing",
			"(Missing Entity #{id})", { { "id", std::to_string(uuid) } });
	}
}


float PropertiesPanel::DrawSchemaFields(Wui::WuiContext& ctx, Wui::WuiId base, const Wui::WuiRect& rect, void* instance, const std::string& typeName, const Schema::TypeSchema& schema, const Wui::WuiRect& visibleRect, std::vector<std::string>* changedFields, bool scriptPropertyRow, ScriptCollectionRows* collectionRows, int depth, const Schema::TypeSchema* componentSchema, const std::string& parentPath){
		if (!componentSchema) componentSchema = &schema;
		const bool sprite = schema.Id.Name == "World::SpriteComponent";
		const auto captureAsset = [&] {
			if (!componentSchema->Storage || !std::holds_alternative<std::monostate>(m_AssetBefore)) return;
			Entity owner = m_Target;
			if (owner.IsValid())
				if (void* component = owner.GetComponent(componentSchema->Storage->ComponentId))
					m_AssetBefore = Schema::ReadStructValue(*componentSchema, component);
		};
		const Wui::WuiTheme& theme = m_Host.Theme();
		float y = 0;
		bool changed = false;
		std::deque<PropertyNode> plainNodes;
		const float labelWidth = Wui::PropertyRowLabelWidth(rect);
		constexpr float kIndentPerLevel = 12.0f;
		const float labelIndent = static_cast<float>(depth) * kIndentPerLevel;
		const auto propId = [](const std::string& type, const std::string& field)
		{ return "properties." + type + "." + field; };
		const auto reachable = [&visibleRect](const Wui::WuiRect& control)
		{
			return control.X + control.W * 0.5f >= visibleRect.X
				&& control.X + control.W * 0.5f <= visibleRect.X + visibleRect.W
				&& control.Y + control.H * 0.5f >= visibleRect.Y
				&& control.Y + control.H * 0.5f <= visibleRect.Y + visibleRect.H;
		};
		const bool collectionWritable = collectionRows != nullptr && collectionRows->Writable
			&& collectionRows->Container != nullptr;
		std::string pendingEraseName;
		const auto drawCollectionRemove = [&](const std::string& rowName, const Wui::WuiRect& row)
		{
			if (!collectionWritable)
				return;
			const Wui::WuiRect button { row.X + row.W + 2.0f, row.Y + (row.H - kRowHeight) * 0.5f, kRowHeight,
				kRowHeight };
			if (Wui::CollectionActionButton(ctx,
				Wui::HashId((collectionRows->IdText + ".remove." + rowName).c_str()), button, "-",
				Wui::Tr("panel.properties.collection_remove.tooltip",
					"Remove this element from the collection (the scene stores the list)"), true, theme))
				pendingEraseName = rowName;
		};
		const auto fieldDocFor = [&](const Schema::FieldSchema& candidate)
		{
			if (!scriptPropertyRow)
				return FieldDocLabel(schema, candidate);
			if (!candidate.Meta.Doc.empty())
				return candidate.Meta.Doc;
			return ScriptFieldTypeText(candidate);
		};
		const auto scriptRowDeclaration = [this](const std::string& rowName)
			-> const ComponentPropertyModel::Declaration*
		{
			if (!m_ScriptDeclarationsValid)
				return nullptr;
			std::vector<std::string> path = m_ScriptRowPath;
			path.push_back(rowName);
			return ResolveDeclarationPath(m_ScriptDeclarations, path);
		};
		for (const Schema::FieldSchema& field : schema.Fields)
		{
			if (field.Meta.Transient) continue;
			// Atlas slices belong to the paired picker. Plain sprite sheets
			// still accept the renderer's __grid:columns:rows:frame notation.
			if (sprite && field.Name == "SubTextureName")
			{
				const auto& texture = static_cast<SpriteComponent*>(instance)->Texture;
				if (texture.HasPath() && Editor::AssetSearch::Matches(StringPool::Get().PathOf(texture.Path), ".watlas"))
					continue;
			}
			const Wui::WuiId fid = Wui::HashId(("f." + typeName + "." + field.Name).c_str()) ^ base;
			const std::string rowIdText = propId(typeName, field.Name);
			const bool spriteImage = sprite && field.Name == "Texture";
			std::string assetType = field.Meta.AssetType;
			if (field.K == Schema::Kind::Asset && assetType.empty())
				assetType = field.AssetTypeName && *field.AssetTypeName ? field.AssetTypeName : "Asset";
			if (spriteImage || (sprite && field.Name == "NormalMap")) assetType = "Image";
			const bool assetField = !assetType.empty() && !ScriptComponentRegistry::IsEntityReferenceField(field)
				&& (field.K == Schema::Kind::Asset || field.K == Schema::Kind::String
					|| field.K == Schema::Kind::Name || field.K == Schema::Kind::Text);
			const std::string assetPath = (parentPath.empty() ? componentSchema->Id.Name : parentPath)
				+ "/" + std::to_string(field.Name.size()) + "/" + field.Name;
			auto drawAsset = [&](const Wui::WuiRect& area, std::string& path, const std::string& text,
				const std::string& doc, bool enabled) {
				Editor::AssetFieldOptions options;
				options.Extensions = Editor::AssetExtensionsForType(assetType);
				options.Owner = assetPath + "/" + assetType;
				options.Tooltip = doc;
				if (schema.Id.Name == "World::AudioSourceComponent" && field.Name == "Sound")
					options.AllowEngine = false;
				if (schema.Id.Name == "World::PhysicsMaterialComponent" && field.Name == "Material")
					options.ValidateCommit = [&](const std::string& candidate) {
						if (candidate.empty()) return true;
						PhysicsMaterial material;
						if (PhysicsMaterial::LoadFromFile(Editor::AssetSearch::DiskPath(candidate).string(), material))
							return true;
						m_Host.Notify(Wui::Tr("panel.properties.pmat.invalid", "Could not load this physics material."));
						return false;
					};
				options.Enabled = enabled && !options.Extensions.empty();
				std::string slice;
				SpriteComponent* image = spriteImage ? static_cast<SpriteComponent*>(instance) : nullptr;
				if (image)
				{
					if (Editor::AssetSearch::Matches(path, ".watlas"))
						slice = StringPool::Get().NameOf(image->SubTextureName);
					options.Extensions += "|.watlas";
					options.Sprite = &slice;
				}
				if (!Editor::AssetReferenceField(ctx, Wui::HashId(assetPath.c_str()), area, text, path, options, m_Host) || !options.Enabled)
					return false;
				captureAsset();
				if (image && slice != StringPool::Get().NameOf(image->SubTextureName))
				{
					image->SubTextureName = slice.empty() ? NameId{} : StringPool::Get().InternName(slice);
					if (changedFields) changedFields->push_back(typeName + ".SubTextureName");
				}
				return true;
			};
			const Wui::WuiId rowNodeId = Wui::HashId(rowIdText.c_str());
			const Wui::WuiId resetId = Wui::HashId((rowIdText + ".reset").c_str());
			const size_t fieldIndex = static_cast<size_t>(&field - schema.Fields.data());
			const PropertyNode* scriptRow = (scriptPropertyRow && m_ScriptInspectingScriptRows && !m_PlainContainerRows)
				? ScriptRowModel(schema, instance, fieldIndex, true) : nullptr;
			const auto* declaration = scriptRow ? scriptRowDeclaration(field.Name) : nullptr;
			// Native containers reuse the script row renderer. A seed for a new
			// element (or a copy of its current value) is not an authored preset.
			const bool hasPreset = declaration && !declaration->FieldsUnknown && declaration->Type == field.K &&
				(field.K == Schema::Kind::Object || ComponentPropertyModel::ValueMatchesKind(declaration->Default, field.K));
			const bool resetEnabled = hasPreset && !m_ReadOnly && !field.Meta.ReadOnly && !declaration->ReadOnly;
			const std::string resetLabel = m_PlainContainerRows
				? Wui::Tr("panel.properties.plain_row_reset", "Reset this item to its declared default")
				: Wui::Tr("panel.properties.component_reset", "Reset this item to the script default");
			const std::string resetDoc = resetEnabled
				? Wui::Tr("panel.properties.component_reset.tooltip", ScriptItemResetDoc())
				: Wui::Tr("panel.properties.component_readonly_notice",
					"Play/Simulate: script properties are read-only (pause or stop to edit)");
			const bool resetModified = hasPreset && (field.K == Schema::Kind::Object
				? ScriptRowModified(*scriptRow, declaration)
				: !ComponentPropertyModel::IsUnset(*scriptRow) &&
					!ComponentPropertyModel::ValuesEqual(scriptRow->Value, declaration->Default));
			const auto applyItemReset = [&]()
			{
				if (!resetEnabled || !resetModified || !field.Set)
					return;
				if (assetField || m_PinnedUuid) captureAsset();
				field.Set(instance, declaration->Default);
				Wui::DiscardResetDraft(ctx, fid);
				Wui::DiscardResetDraft(ctx, rowNodeId); // Vector fields use the row ID.
				changed = true;
				if (changedFields)
					changedFields->push_back(typeName + "." + field.Name);
			};
			const Wui::LocalizedLabel label = scriptPropertyRow
				? Wui::LocalizedLabel { field.Name, std::string() }
				: SchemaFieldLabel(field);
			const std::string labelText = TermText(label);

			if (field.K == Schema::Kind::Object)
			{
				struct PlainContainerScopeGuard
				{
					bool& Plain;
					bool& ScriptRow;
					bool PlainSaved;
					bool ScriptRowSaved;
					PlainContainerScopeGuard(bool& plain, bool& scriptRow)
						: Plain(plain), ScriptRow(scriptRow), PlainSaved(plain), ScriptRowSaved(scriptRow) {}
					~PlainContainerScopeGuard()
					{
						Plain = PlainSaved;
						ScriptRow = ScriptRowSaved;
					}
				} plainScopeGuard(m_PlainContainerRows, scriptPropertyRow);
				const std::string& idText = rowIdText;
				const Schema::TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
				void* nestedInstance = field.GetPtr ? field.GetPtr(instance) : nullptr;
				//
				const bool plainContainerField = !scriptPropertyRow && m_ContainerElementSchemas != nullptr && !nested
					&& field.Collection != Schema::CollectionKind::None && field.K == Schema::Kind::Object;
				if (plainContainerField)
				{
					plainNodes.push_back(HydratePlainContainer(field, field.Get(instance), m_ContainerElementSchemas));
					PropertyNode& containerNode = plainNodes.back();
					containerNode.Name = field.Name;
					nestedInstance = &containerNode;
					const Schema::FieldSchema containerField =
						MakeScriptTableField(containerNode, rowIdText, m_ContainerElementSchemas, &field);
					nested = containerField.GetNested ? containerField.GetNested() : nullptr;
					scriptPropertyRow = true;
					m_PlainContainerRows = true;
				}
				if (scriptPropertyRow && (!nested || !nestedInstance))
				{
					const std::string summary = field.Meta.DisplayName.empty()
						? std::string("table") : field.Meta.DisplayName;
					const std::string summaryDoc = fieldDocFor(field);
					const Wui::WuiRect row { rect.X, rect.Y + y, rect.W, kRowHeight };
					Wui::PropertyRowDesc desc;
					desc.Label = label.Text;
					desc.Term = label.Term;
					desc.Tooltip = summaryDoc;
					desc.A11yKind = "text";
					desc.A11yLabel = labelText;
					desc.A11yValue = summary;
					desc.A11yEnabled = false;
					desc.InlineValue = true;
					desc.InlineValueText = summary;
					desc.LabelWidth = labelWidth;
					desc.LabelIndent = labelIndent;
					Wui::PropertyRow(ctx, rowNodeId, row, desc, theme);
					drawCollectionRemove(field.Name, row);
					y += kRowHeight;
					continue;
				}
				if (nested && nestedInstance && (nested->Id.Name == "World::UUID" || nested->DisplayName == "UUID"))
				{
					std::string display = Wui::Tr("panel.properties.invalid_value", "(invalid)");
					if (!nested->Fields.empty() && nested->Fields[0].Get)
					{
						const Schema::Value inner = nested->Fields[0].Get(nestedInstance);
						if (std::holds_alternative<uint64_t>(inner))
						{
							char buffer[32];
							std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(std::get<uint64_t>(inner)));
							display = buffer;
						}
					}
					const Wui::WuiRect row { rect.X, rect.Y + y, rect.W, kRowHeight };
					Wui::PropertyRowDesc desc;
					desc.Label = label.Text;
					desc.Term = label.Term;
					desc.A11yKind = "text";
					desc.A11yLabel = labelText;
					desc.A11yValue = display;
					desc.A11yEnabled = false;
					desc.InlineValue = true;
					desc.InlineValueText = display;
					desc.LabelWidth = labelWidth;
					desc.LabelIndent = labelIndent;
					Wui::PropertyRow(ctx, rowNodeId, row, desc, theme);
					drawCollectionRemove(field.Name, row);
					y += kRowHeight;
					continue;
				}
				const Wui::WuiRect row { rect.X, rect.Y + y, rect.W, kRowHeight };
				bool& open = ctx.Persist<bool>(fid, false);
				const bool headResetDrawn = scriptPropertyRow && nested != nullptr && nestedInstance != nullptr;
				const bool headScriptRow = headResetDrawn && m_ScriptInspectingScriptRows;
				const bool headPlainRow = headResetDrawn && m_PlainContainerRows;
				const bool headResettable = headScriptRow && !m_ReadOnly && !field.Meta.ReadOnly;
				PropertyCollection headKind = PropertyCollection::Struct;
				if (headScriptRow || headPlainRow)
					headKind = static_cast<const PropertyNode*>(nestedInstance)->Collection;
				const std::string headLabel = ScriptCollectionHeadResetLabel(headKind);
				const std::string headDoc = headResettable
					? std::string(ScriptCollectionHeadResetDoc())
					: Wui::Tr("panel.properties.component_readonly_notice",
						"Play/Simulate: script properties are read-only (pause or stop to edit)");
				Wui::PropertyGroupHeaderDesc head;
				head.Label = label.Text;
				head.Term = label.Term;
				head.Tooltip = fieldDocFor(field);
				head.LabelWidth = labelWidth;
				head.LabelIndent = labelIndent;
				if ((headScriptRow || headPlainRow) && !field.Meta.ReadOnly)
				{
					const size_t childCount = static_cast<const PropertyNode*>(nestedInstance)->Children.size();
					head.Trailing = Wui::Tr("panel.properties.collection_count", "{n} item(s)");
					const std::string marker = "{n}";
					const size_t at = head.Trailing.find(marker);
					if (at != std::string::npos)
						head.Trailing.replace(at, marker.size(), std::to_string(childCount));
					else
						head.Trailing = std::to_string(childCount);
				}
				head.A11yLabel = labelText;
				head.Open = open;
				head.Enabled = reachable(row);
				head.ShowReset = headResetDrawn && !headPlainRow && hasPreset;
				head.ResetEnabled = headResettable;
				head.ResetModified = headPlainRow ? false : resetModified;
				head.ResetId = resetId;
				head.ResetLabel = headLabel;
				head.ResetTooltip = headDoc;
				const Wui::PropertyGroupHeaderResult header =
					Wui::PropertyGroupHeader(ctx, rowNodeId, row, head, theme);
				if (header.Toggled)
					open = !open;
				if (header.ResetClicked && headResettable && !headPlainRow)
				{
					m_PendingCollectionReset = static_cast<PropertyNode*>(nestedInstance);
					m_PendingCollectionResetLuau = m_ScriptInspectingLuau;
					m_PendingCollectionResetPath = m_ScriptRowPath;
					m_PendingCollectionResetPath.push_back(field.Name);
				}
				drawCollectionRemove(field.Name, row);
				y += kRowHeight;
				if (open && nested && nestedInstance)
				{
					ScriptCollectionRows nestedRows;
					ScriptCollectionRows* nestedRowsPtr = nullptr;
					if (scriptPropertyRow)
					{
						PropertyCollection nestedCollection = ScriptTableCollectionOf(nested);
						if (nestedCollection == PropertyCollection::None)
							if (const PropertyNode* owner = ScriptTableNodeOwner(nested))
								nestedCollection = owner->Collection;
						if (nestedCollection == PropertyCollection::Array
							|| nestedCollection == PropertyCollection::Map)
						{
							nestedRows.Container = static_cast<PropertyNode*>(nestedInstance);
							nestedRows.Kind = nestedCollection;
							nestedRows.IdText = idText;
							nestedRows.Writable = !m_ReadOnly;
							nestedRows.PlainRows = m_PlainContainerRows;
							nestedRows.ElementSchemas = m_ContainerElementSchemas;
							nestedRows.WriteInstance = instance;
							nestedRows.WriteField = &field;
							nestedRowsPtr = &nestedRows;
						}
					}
					const float actionReserve = nestedRowsPtr ? kCollectionActionWidth : 0.0f;
					if (m_ScriptInspectingScriptRows)
						m_ScriptRowPath.push_back(field.Name);
					const size_t previousChanges = changedFields ? changedFields->size() : 0;
					y += DrawSchemaFields(ctx, fid ^ 0x9e3779b9u,
						{ row.X, row.Y + kRowHeight, std::max(40.0f, row.W - actionReserve), 0 },
						nestedInstance, nested->DisplayName, *nested, visibleRect, changedFields,
						scriptPropertyRow, nestedRowsPtr, depth + 1, componentSchema, assetPath);
					if (m_PlainContainerRows && changedFields && changedFields->size() != previousChanges)
						changed = true;
					if (m_ScriptInspectingScriptRows)
						m_ScriptRowPath.pop_back();
				}
				continue;
			}

			if (m_ReadOnly || field.Meta.ReadOnly || !field.Get || !field.Set)
			{
				const std::string docText = fieldDocFor(field);
				std::string display = field.Get ? FormatReadOnlyValue(field, field.Get(instance)) : std::string();
				if (field.Get && ScriptComponentRegistry::IsEntityReferenceField(field))
				{
					const Schema::Value rawVal = field.Get(instance);
					uint64_t uuid = 0;
					if (const auto* u64 = std::get_if<uint64_t>(&rawVal)) uuid = *u64;
					else if (const auto* i64 = std::get_if<int64_t>(&rawVal)) uuid = *i64 >= 0 ? static_cast<uint64_t>(*i64) : 0ull;
					const Ref<Scene> activeScene = m_Host.GetActiveScene();
					display = FormatEntityRefDisplay(activeScene.get(), uuid);
				}
				const Wui::WuiRect row { rect.X, rect.Y + y, rect.W, kRowHeight };
				Wui::PropertyRowDesc desc;
				desc.Label = label.Text;
				desc.Term = label.Term;
				desc.Tooltip = docText;
				desc.A11yKind = "text";
				desc.A11yLabel = labelText;
				desc.A11yValue = display;
				desc.A11yEnabled = false;
				desc.InlineValue = true;
				desc.InlineValueText = display;
				desc.LabelWidth = labelWidth;
				desc.LabelIndent = labelIndent;
				if (m_ReadOnly || field.Meta.ReadOnly)
				{
					const std::string reason = m_ReadOnly
						? Wui::Tr("panel.properties.readonly_notice",
							"Play/Simulate running: read-only (pause or exit to edit)")
						: (scriptPropertyRow && ComponentPropertyModel::IsSummaryKind(field.K)
							? Wui::Tr("panel.properties.component_summary_readonly",
								"This field type has no editor control yet — shown as a read-only "
								"summary and not saved here")
							: Wui::Tr("panel.properties.field_core_readonly",
								"Core field: read-only by design, it cannot be edited here"));
					desc.Tooltip = docText.empty() ? reason : (docText + "\n" + reason);
				}
				desc.ShowReset = hasPreset;
				desc.ResetEnabled = false;
				desc.ResetModified = resetModified;
				desc.ResetId = resetId;
				desc.ResetLabel = resetLabel;
				desc.ResetTooltip = resetDoc;
				if (assetField && field.Get)
				{
					desc.InlineValue = false;
					desc.A11yKind = "label";
					const auto result = Wui::PropertyRow(ctx, rowNodeId, row, desc, theme);
					const auto raw = field.Get(instance);
					if (const auto* path = std::get_if<std::string>(&raw))
					{
						std::string copy = *path;
						drawAsset(result.FieldRect, copy, labelText, desc.Tooltip, false);
					}
				}
				else Wui::PropertyRow(ctx, rowNodeId, row, desc, theme);
				y += kRowHeight;
				continue;
			}

			const std::string& idText = rowIdText;
			const std::string fieldDoc = fieldDocFor(field);
			const bool vectorRow = (field.K == Schema::Kind::Vec2 || field.K == Schema::Kind::Vec3
				|| field.K == Schema::Kind::Vec4) && !(field.Meta.Color && field.K != Schema::Kind::Vec2);
			const int vectorComponents = field.K == Schema::Kind::Vec2 ? 2
				: (field.K == Schema::Kind::Vec3 ? 3 : 4);
			const Wui::PropertyRowLayout measured = Wui::MeasurePropertyRow(
				{ rect.X, rect.Y + y, rect.W, kRowHeight }, labelWidth, hasPreset);
			float rowHeight = kRowHeight;
			if (vectorRow)
				rowHeight = VecFieldHeight(VecFieldLayout(measured.Field.W), vectorComponents);
			const Wui::WuiRect row { rect.X, rect.Y + y, rect.W, rowHeight };
			Schema::Value value = field.Get(instance);
			const bool valueUnavailable = scriptPropertyRow && field.K != Schema::Kind::Object
				&& std::holds_alternative<std::monostate>(value);
			const std::string unavailableDoc = Wui::Tr("panel.properties.value_unavailable.tooltip",
				"The stored value's type does not match the script declaration, so it is not editable here");
			// Measure with the row, then paint the suffix after the value. This
			// also lets a reset win over a simultaneous focus-loss submission.
			Wui::WuiRect ctrl, resetRect;
			const bool entityRef = ScriptComponentRegistry::IsEntityReferenceField(field);
			const auto finishReset = [&]() {
				return hasPreset && Wui::ResetFieldEnd(ctx, resetId, resetRect, resetModified, resetEnabled,
					theme, resetLabel, resetDoc, !valueUnavailable && !vectorRow && !entityRef && field.K != Schema::Kind::Bool);
			};
			if (collectionWritable)
			{
				Wui::CollectionRowDesc element;
				element.Label = label.Text;
				element.Term = label.Term;
				element.Tooltip = fieldDoc;
				element.A11yKind = "label";
				element.A11yLabel = labelText;
				element.A11yEnabled = false;
				element.LabelWidth = labelWidth;
				element.LabelIndent = labelIndent + kIndentPerLevel;
				if (valueUnavailable)
				{
					element.FieldPlaceholder = Wui::Tr("panel.properties.value_mixed", "\u2014");
					element.Tooltip = unavailableDoc;
				}
				element.FieldHeight = vectorRow ? rowHeight : 0.0f;
				element.ActionsOutside = true;
				element.ShowReset = hasPreset;
				element.ResetModified = false;
				element.ShowRemove = true;
				element.RemoveId = Wui::HashId((collectionRows->IdText + ".remove." + field.Name).c_str());
				element.RemoveTooltip = Wui::Tr("panel.properties.collection_remove.tooltip",
					"Remove this element from the collection (the scene stores the list)");
				const Wui::CollectionRowResult elementRow =
					Wui::CollectionRow(ctx, rowNodeId, row, element, theme);
				resetRect = elementRow.ResetRect;
				if (elementRow.RemoveClicked)
					pendingEraseName = field.Name;
				ctrl = elementRow.FieldRect;
			}
			else
			{
				Wui::PropertyRowDesc rowDesc;
				rowDesc.Label = label.Text;
				rowDesc.Term = label.Term;
				rowDesc.Tooltip = fieldDoc;
				rowDesc.A11yKind = "label";
				rowDesc.A11yLabel = labelText;
				rowDesc.A11yEnabled = false;
				rowDesc.LabelWidth = labelWidth;
				rowDesc.LabelIndent = labelIndent;
				if (valueUnavailable)
				{
					rowDesc.FieldPlaceholder = Wui::Tr("panel.properties.value_mixed", "\u2014");
					rowDesc.Tooltip = unavailableDoc;
					rowDesc.A11yValue = "unavailable";
				}
				rowDesc.FieldHeight = vectorRow ? rowHeight : 0.0f;
				rowDesc.ShowReset = hasPreset;
				rowDesc.ResetModified = false;
				const Wui::PropertyRowResult rowResult = Wui::PropertyRow(ctx, rowNodeId, row, rowDesc, theme);
				resetRect = rowResult.ResetRect;
				ctrl = rowResult.FieldRect;
			}
			const auto limitGroup = [&](Wui::SelectorUse use, float actions = 0.f) {
				const float original = ctrl.W;
				ctrl.W = Wui::SelectorWidth(use, original - actions) + actions;
				if (hasPreset) resetRect.X -= original - ctrl.W;
			};
			if (assetField) limitGroup(Wui::SelectorUse::Reference);
			else if (field.K == Schema::Kind::Enum || !field.Meta.Choices.empty())
				limitGroup(Wui::SelectorUse::Property);
			bool fieldChanged = false;
			float rowAdvance = rowHeight;
			if (valueUnavailable)
			{
				if (finishReset()) applyItemReset();
				y += rowAdvance;
				continue;
			}
			switch (field.K)
			{
				case Schema::Kind::Bool:
				{
					bool b = false;
					if (std::holds_alternative<bool>(value))
						b = std::get<bool>(value);
					else if (std::holds_alternative<uint8_t>(value))
						b = std::get<uint8_t>(value) != 0;
					else if (std::holds_alternative<int8_t>(value))
						b = std::get<int8_t>(value) != 0;
					else if (std::holds_alternative<uint32_t>(value))
						b = std::get<uint32_t>(value) != 0;
					else if (std::holds_alternative<int32_t>(value))
						b = std::get<int32_t>(value) != 0;
					else if (std::holds_alternative<uint64_t>(value))
						b = std::get<uint64_t>(value) != 0;
					else if (std::holds_alternative<int64_t>(value))
						b = std::get<int64_t>(value) != 0;
					const bool before = b;
					Checkbox(ctx, fid, ctrl, "", b, theme);
					fieldChanged = b != before;
					if (fieldChanged) value = b;
					RegisterNode(Wui::HashId(idText.c_str()), "checkbox", ctrl, labelText, b ? "true" : "false",
						reachable(ctrl), fieldDoc);
					break;
				}
				case Schema::Kind::Int8:
				case Schema::Kind::Int16:
				case Schema::Kind::Int32:
				case Schema::Kind::Int64:
				{
					int64_t raw = 0;
					if (std::holds_alternative<int8_t>(value)) raw = std::get<int8_t>(value);
					else if (std::holds_alternative<int16_t>(value)) raw = std::get<int16_t>(value);
					else if (std::holds_alternative<int32_t>(value)) raw = std::get<int32_t>(value);
					else if (std::holds_alternative<int64_t>(value)) raw = std::get<int64_t>(value);
					else if (std::holds_alternative<uint64_t>(value)) raw = static_cast<int64_t>(std::get<uint64_t>(value));
					else if (std::holds_alternative<uint32_t>(value)) raw = static_cast<int64_t>(std::get<uint32_t>(value));
					const int64_t before = raw;
					const int64_t lo = field.Meta.Min.has_value() ? static_cast<int64_t>(*field.Meta.Min) : INT64_MIN;
					const int64_t hi = field.Meta.Max.has_value() ? static_cast<int64_t>(*field.Meta.Max) : INT64_MAX;
					const bool unitRow = !field.Meta.Unit.empty();
					DrawScriptIntControl(ctx, fid, ctrl, raw, lo, hi, field.Meta, theme);
					fieldChanged = raw != before;
					if (fieldChanged)
					{
						if (field.K == Schema::Kind::Int8) value = static_cast<int8_t>(raw);
						else if (field.K == Schema::Kind::Int16) value = static_cast<int16_t>(raw);
						else if (field.K == Schema::Kind::Int32) value = static_cast<int32_t>(raw);
						else value = raw;
					}
					RegisterNode(Wui::HashId(idText.c_str()), unitRow ? "number-field" : "drag-int", ctrl, labelText,
						unitRow ? (std::to_string(raw) + " " + field.Meta.Unit) : std::to_string(raw),
						reachable(ctrl), fieldDoc);
					break;
				}
				case Schema::Kind::UInt8:
				case Schema::Kind::UInt16:
				case Schema::Kind::UInt32:
				case Schema::Kind::UInt64:
				{
					if (entityRef)
					{
						uint64_t currentUuid = 0;
						if (const auto* u64 = std::get_if<uint64_t>(&value)) currentUuid = *u64;
						else if (const auto* i64 = std::get_if<int64_t>(&value)) currentUuid = *i64 >= 0 ? static_cast<uint64_t>(*i64) : 0ull;
						else if (const auto* u32 = std::get_if<uint32_t>(&value)) currentUuid = static_cast<uint64_t>(*u32);
						const Ref<Scene> activeScene = m_Host.GetActiveScene();
						const uint64_t selfUuid = m_TargetUuid;

						struct EntityCandidate
						{
							uint64_t Uuid = 0;
							std::string Name;
							bool IsSelf = false;
						};
						std::vector<EntityCandidate> candidates;
						std::unordered_map<std::string, int> nameCounts;
						if (activeScene)
						{
							const entt::registry& reg = static_cast<const Scene*>(activeScene.get())->GetRegistry();
							for (const entt::entity handle : reg.view<UUIDComponent>())
							{
								if (!reg.valid(handle))
									continue;
								const uint64_t uuid = static_cast<uint64_t>(reg.get<UUIDComponent>(handle).ID);
								if (uuid == 0)
									continue;
								std::string name;
								if (const auto* tag = reg.try_get<TagComponent>(handle))
									name = StringPool::Get().NameOf(tag->Tag);
								if (name.empty())
									name = "Entity #" + std::to_string(static_cast<uint32_t>(handle));
								++nameCounts[name];
								candidates.push_back({ uuid, std::move(name), uuid == selfUuid });
							}
							std::sort(candidates.begin(), candidates.end(),
								[](const EntityCandidate& a, const EntityCandidate& b)
								{
									if (a.Name != b.Name)
										return a.Name < b.Name;
									return a.Uuid < b.Uuid;
								});
						}

						const std::string noneLabel = Wui::Tr("panel.properties.entity_ref.none", "(None)");
						const std::string selfSuffix = Wui::Tr("panel.properties.entity_ref.self_suffix", " (Self)");
						std::vector<std::string> options;
						std::vector<uint64_t> optionUuids;
						options.reserve(candidates.size() + 2);
						optionUuids.reserve(candidates.size() + 2);
						options.push_back(noneLabel);
						optionUuids.push_back(0);
						int selectedIdx = 0;
						for (const EntityCandidate& cand : candidates)
						{
							std::string display = cand.Name;
							if (nameCounts[cand.Name] > 1)
							{
								char shortHex[16] = {};
								std::snprintf(shortHex, sizeof(shortHex), " [%04x]",
									static_cast<unsigned int>(cand.Uuid & 0xFFFFu));
								display += shortHex;
							}
							if (cand.IsSelf)
								display += selfSuffix;
							if (cand.Uuid == currentUuid)
								selectedIdx = static_cast<int>(options.size());
							options.push_back(std::move(display));
							optionUuids.push_back(cand.Uuid);
						}
						if (currentUuid != 0 && selectedIdx == 0)
						{
							selectedIdx = static_cast<int>(options.size());
							options.push_back(Wui::TrFormat("panel.properties.entity_ref.missing",
								"(Missing Entity #{id})", { { "id", std::to_string(currentUuid) } }));
							optionUuids.push_back(currentUuid);
						}

						const float kBtnGap = std::min(4.0f, ctrl.W * 0.05f);
						const float kLocateW = std::min(24.0f, ctrl.W * 0.25f);
						const float kClearW = kLocateW;
						const float tools = kLocateW + kClearW + kBtnGap * 2.f;
						limitGroup(Wui::SelectorUse::Reference, tools);
						const float comboW = std::max(0.f, ctrl.W - tools);
						const Wui::WuiRect comboRect { ctrl.X, ctrl.Y, comboW, ctrl.H };
						const Wui::WuiRect locateRect { comboRect.X + comboRect.W + kBtnGap, ctrl.Y, kLocateW, ctrl.H };
						const Wui::WuiRect clearRect { locateRect.X + locateRect.W + kBtnGap, ctrl.Y, kClearW, ctrl.H };

						const int beforePick = selectedIdx;
						if (activeScene && !m_ReadOnly && !field.Meta.ReadOnly && m_Target.IsValid()
							&& m_Target.GetScene() == activeScene.get() && m_TargetUuid)
						{
							Editor::EntityDrop::Surface surface(ctx, m_Host, *activeScene);
							Editor::AssetDropBridge::Drop drop;
							const auto key = Editor::EntityDrop::Address(m_Target) + ":" + assetPath + ":"
								+ std::to_string(fid) + ":" + std::to_string(currentUuid);
							if (surface.Take(comboRect, "entity-field", key, "entity:", drop))
							{
								auto source = Editor::EntityDrop::Resolve(*activeScene, drop.Payload);
								if (source.IsValid())
								{
									const uint64_t uuid = source.GetComponent<UUIDComponent>().ID;
									const auto found = std::find(optionUuids.begin(), optionUuids.end(), uuid);
									if (found != optionUuids.end() && uuid != currentUuid)
									{
										selectedIdx = static_cast<int>(found - optionUuids.begin());
										currentUuid = uuid;
										captureAsset();
										value = uuid;
										fieldChanged = true;
									}
								}
							}
							std::string payload;
							if (ctx.IsHovered(comboRect) && ctx.IsDragActive(&payload)
								&& Editor::EntityDrop::Resolve(*activeScene, payload).IsValid())
								Wui::HighlightOutline(ctx, comboRect, theme.Accent, theme.Radius, 2.f);
						}
						if (Wui::SearchableCombo(ctx, fid, comboRect, "", options, selectedIdx, theme)
							&& selectedIdx != beforePick
							&& selectedIdx >= 0
							&& static_cast<size_t>(selectedIdx) < optionUuids.size())
						{
							currentUuid = optionUuids[static_cast<size_t>(selectedIdx)];
							value = currentUuid;
							fieldChanged = true;
						}

						Entity targetEntity = (activeScene && currentUuid != 0)
							? activeScene->GetEntityByUUID(currentUuid) : Entity {};
						const bool canLocate = targetEntity.IsValid();
						if (Wui::ButtonEx(ctx, Wui::HashId((idText + ".locate").c_str()), locateRect, ">", theme,
							canLocate, false,
							canLocate
								? Wui::Tr("panel.properties.entity_ref.locate.tooltip",
									"Select the referenced entity in Hierarchy and Viewport")
								: Wui::Tr("panel.properties.entity_ref.locate.disabled",
									"No valid entity is currently referenced")))
						{
							m_Host.SetSelectedEntity(targetEntity);
						}

						const bool canClear = currentUuid != 0;
						if (Wui::ButtonEx(ctx, Wui::HashId((idText + ".clear").c_str()), clearRect, "x", theme,
							canClear, false,
							canClear
								? Wui::Tr("panel.properties.entity_ref.clear.tooltip",
									"Clear this entity reference (reset to None)")
								: Wui::Tr("panel.properties.entity_ref.clear.disabled",
									"Entity reference is already empty")))
						{
							currentUuid = 0;
							selectedIdx = 0;
							value = static_cast<uint64_t>(0);
							fieldChanged = true;
						}

						const std::string a11yValue = (selectedIdx >= 0 && static_cast<size_t>(selectedIdx) < options.size())
							? options[static_cast<size_t>(selectedIdx)] : noneLabel;
						RegisterNode(Wui::HashId(idText.c_str()), "searchable-combo", comboRect, labelText,
							a11yValue, reachable(comboRect), fieldDoc);
						break;
					}
					uint64_t raw = 0;
					if (std::holds_alternative<uint8_t>(value)) raw = std::get<uint8_t>(value);
					else if (std::holds_alternative<uint16_t>(value)) raw = std::get<uint16_t>(value);
					else if (std::holds_alternative<uint32_t>(value)) raw = std::get<uint32_t>(value);
					else if (std::holds_alternative<uint64_t>(value)) raw = std::get<uint64_t>(value);
					else if (std::holds_alternative<int64_t>(value)) raw = static_cast<uint64_t>(std::get<int64_t>(value));
					else if (std::holds_alternative<int32_t>(value)) raw = static_cast<uint64_t>(std::get<int32_t>(value));
					int64_t signedRaw = static_cast<int64_t>(raw);
					const int64_t before = signedRaw;
					const int64_t lo = field.Meta.Min.has_value() ? static_cast<int64_t>(*field.Meta.Min) : 0;
					const int64_t hi = field.Meta.Max.has_value() ? static_cast<int64_t>(*field.Meta.Max) : INT64_MAX;
					const bool unitRow = !field.Meta.Unit.empty();
					DrawScriptIntControl(ctx, fid, ctrl, signedRaw, lo, hi, field.Meta, theme);
					fieldChanged = signedRaw != before;
					if (fieldChanged)
					{
						if (field.K == Schema::Kind::UInt8) value = static_cast<uint8_t>(signedRaw);
						else if (field.K == Schema::Kind::UInt16) value = static_cast<uint16_t>(signedRaw);
						else if (field.K == Schema::Kind::UInt32) value = static_cast<uint32_t>(signedRaw);
						else value = static_cast<uint64_t>(signedRaw);
					}
					RegisterNode(Wui::HashId(idText.c_str()), unitRow ? "number-field" : "drag-int", ctrl, labelText,
						unitRow ? (std::to_string(signedRaw) + " " + field.Meta.Unit) : std::to_string(signedRaw),
						reachable(ctrl), fieldDoc);
					break;
				}
				case Schema::Kind::Float:
				case Schema::Kind::Double:
				{
					float f = field.K == Schema::Kind::Float ? std::get<float>(value) : static_cast<float>(std::get<double>(value));
					const float before = f;
					const float lo = field.Meta.Min.has_value() ? *field.Meta.Min : 1.0f;
					const float hi = field.Meta.Max.has_value() ? *field.Meta.Max : -1.0f;
					const std::string& unit = field.Meta.Unit;
					const int decimals = StepDecimals(field.Meta.Step.has_value(),
						field.Meta.Step.has_value() ? *field.Meta.Step : 0.0f);
					const float speed = (field.Meta.Step.has_value() && *field.Meta.Step > 0.0f)
						? *field.Meta.Step : 0.01f;
					if (!unit.empty() && lo < hi)
					{
						Wui::WuiNumberStyle style;
						style.Unit = unit.c_str();
						style.Decimals = decimals;
						style.ValueWidth = 68.0f;
						Wui::DragBarFloat(ctx, fid, ctrl, f, lo, hi, theme, style);
					}
					else
					{
						DragFloat(ctx, fid, ctrl, f, speed, lo, hi, theme);
					}
					fieldChanged = f != before;
					if (fieldChanged) value = field.K == Schema::Kind::Float ? Schema::Value(f) : Schema::Value(static_cast<double>(f));
					if (!unit.empty() && lo < hi)
						RegisterNode(Wui::HashId(idText.c_str()), "slider", ctrl, labelText,
							FormatFloatText(f, decimals) + " " + unit, reachable(ctrl), fieldDoc);
					else
						RegisterNode(Wui::HashId(idText.c_str()), "drag-float", ctrl, labelText,
							FormatFloatText(f), reachable(ctrl), fieldDoc);
					break;
				}
				case Schema::Kind::Vec2:
				case Schema::Kind::Vec3:
				case Schema::Kind::Vec4:
				{
					if (field.Meta.Color && field.K != Schema::Kind::Vec2)
					{
						const glm::vec4 before = field.K == Schema::Kind::Vec3
							? glm::vec4 { std::get<glm::vec3>(value), 1.0f }
							: std::get<glm::vec4>(value);
						glm::vec4 edited = before;
						Wui::ColorField(ctx, fid, ctrl, edited, theme);
						if (edited != before)
						{
							fieldChanged = true;
							value = field.K == Schema::Kind::Vec3
								? Schema::Value(glm::vec3 { edited.x, edited.y, edited.z })
								: Schema::Value(edited);
						}
						RegisterNode(Wui::HashId(idText.c_str()), "color", ctrl, labelText,
							FormatColorHexText(edited), reachable(ctrl), fieldDoc);
						break;
					}
					const int components = field.K == Schema::Kind::Vec2 ? 2 : (field.K == Schema::Kind::Vec3 ? 3 : 4);
					const int layout = VecFieldLayout(ctrl.W);
					const float fieldHeight = VecFieldHeight(layout, components);
					const Wui::WuiRect fieldRect { ctrl.X, ctrl.Y, ctrl.W, fieldHeight };
					const Wui::WuiId rowId = Wui::HashId(idText.c_str());
					if (components == 2)
					{
						glm::vec2 vector = std::get<glm::vec2>(value);
						if (Wui::Vec2Field(ctx, rowId, fieldRect, vector, 0.01f, 1.0f, -1.0f, theme, layout))
						{
							value = vector;
							fieldChanged = true;
						}
					}
					else if (components == 3)
					{
						glm::vec3 vector = std::get<glm::vec3>(value);
						if (Wui::Vec3Field(ctx, rowId, fieldRect, vector, 0.01f, 1.0f, -1.0f, theme, layout))
						{
							value = vector;
							fieldChanged = true;
						}
					}
					else
					{
						glm::vec4 vector = std::get<glm::vec4>(value);
						if (Wui::Vec4Field(ctx, rowId, fieldRect, vector, 0.01f, 1.0f, -1.0f, theme, layout))
						{
							value = vector;
							fieldChanged = true;
						}
					}
					if (!fieldDoc.empty())
						Wui::Tooltip(ctx, fieldRect, fieldDoc);
					rowAdvance = fieldHeight + 2.0f;
					break;
				}
				case Schema::Kind::String:
				case Schema::Kind::Name:
				case Schema::Kind::Text:
				case Schema::Kind::Asset:
				{
					std::string current = std::get<std::string>(value);
					if (assetField)
					{
						if (drawAsset(ctrl, current, labelText, fieldDoc, true))
						{
							value = std::move(current);
							fieldChanged = true;
						}
						break;
					}
					if (!field.Meta.Choices.empty())
					{
						std::vector<std::string> options = field.Meta.Choices;
						int selected = 0;
						const auto found = std::find(options.begin(), options.end(), current);
						if (found != options.end())
							selected = static_cast<int>(found - options.begin());
						const int beforePick = selected;
						if (Wui::Combo(ctx, fid, ctrl, "", options, selected, theme) && selected != beforePick)
						{
							value = options[static_cast<size_t>(selected)];
							fieldChanged = true;
						}
						RegisterNode(Wui::HashId(idText.c_str()), "combo", ctrl, labelText,
							fieldChanged ? options[static_cast<size_t>(selected)] : current,
							reachable(ctrl), fieldDoc);
						break;
					}
					auto& state = ctx.Persist<SchemaTextState>(Wui::HashId("schema.text.state") ^ fid, {});
					state.Bind(ctx);
					if (!state.Editing)
						state.Buffer = current;
					bool cancelled = false;
					if (TextField(ctx, fid, ctrl, state.Buffer, theme, &cancelled))
					{
						if (state.Editing && state.Buffer != current)
						{
							value = state.Buffer;
							fieldChanged = true;
						}
						state.Editing = false;
					}
					else if (state.Editing)
					{
						if (cancelled)
						{
							state.Editing = false;
						}
						else if (ctx.Focus() != fid)
						{
							if (state.Buffer != current)
							{
								value = state.Buffer;
								fieldChanged = true;
							}
							state.Editing = false;
						}
					}
					if (!state.Editing && ctx.Focus() == fid)
						state.Editing = true;
					RegisterNode(Wui::HashId(idText.c_str()), "text-field", ctrl, labelText, current,
						reachable(ctrl), fieldDoc);
					break;
				}
				case Schema::Kind::Enum:
				{
					const Schema::EnumSchema* es = field.GetEnum ? field.GetEnum() : nullptr;
					if (es)
					{
						std::vector<std::string> names;
						int selected = 0;
						const int64_t raw = es->IsSigned ? std::get<int64_t>(value) : static_cast<int64_t>(std::get<uint64_t>(value));
						for (size_t i = 0; i < es->Values.size(); ++i)
						{
							names.push_back(es->Values[i].first);
							if (es->Values[i].second == raw)
								selected = static_cast<int>(i);
						}
						const int before = selected;
						Combo(ctx, fid, ctrl, "", names, selected, theme);
						fieldChanged = selected != before;
						if (fieldChanged)
							value = es->IsSigned ? Schema::Value(es->Values[selected].second) : Schema::Value(static_cast<uint64_t>(es->Values[selected].second));
						RegisterNode(Wui::HashId(idText.c_str()), "combo", ctrl, labelText,
							(selected >= 0 && selected < static_cast<int>(names.size())) ? names[selected] : std::string(),
							reachable(ctrl), fieldDoc);
					}
					break;
				}
				default:
					Label(ctx, { ctrl.X, ctrl.Y + 3 },
						Wui::Tr("panel.properties.unsupported", "(unsupported)"), theme.TextMuted, 12.0f);
					RegisterNode(Wui::HashId(idText.c_str()), "text", row, labelText,
						Wui::Tr("panel.properties.unsupported", "(unsupported)"), false);
					break;
			}
			if (finishReset())
				applyItemReset();
			else if (fieldChanged)
			{
				if (m_PinnedUuid || (sprite && field.Name == "SubTextureName")) captureAsset();
				field.Set(instance, value);
				changed = true;
				if (changedFields)
					changedFields->push_back(typeName + "." + field.Name);
			}
			if (!collectionWritable)
				drawCollectionRemove(field.Name, row);
			y += rowAdvance;
		}

		//
		if (collectionWritable)
		{
			PropertyNode& container = *collectionRows->Container;
			const Schema::SchemaRegistry* collectionElementSchemas = nullptr;
			if (m_ScriptInspectingScriptRows && !m_ScriptInspectingLuau)
			{
				Entity rowEntity = m_ScriptInspectingEntity;
				Scene* rowScene = rowEntity.IsValid() ? rowEntity.GetScene() : nullptr;
				if (rowScene)
					collectionElementSchemas = &rowScene->GetContext().Schemas();
			}
			const Wui::WuiId addingId = Wui::HashId(("script.collection.adding." + collectionRows->IdText).c_str());
			bool& adding = ctx.Persist<bool>(addingId, false);
			const Wui::WuiId keyFieldId = Wui::HashId((collectionRows->IdText + ".add.key").c_str());
			SchemaTextState& keyState = ctx.Persist<SchemaTextState>(
				Wui::HashId(("script.collection.add.state." + collectionRows->IdText).c_str()), {});
			if (keyState.Bind(ctx)) adding = false;
			const auto markContainerChanged = [&]()
			{
				changed = true;
				if (changedFields)
					changedFields->push_back(typeName);
			};
			if (container.Children.empty())
			{
				const Wui::WuiRect emptyRow { rect.X, rect.Y + y, rect.W, kRowHeight };
				Wui::PropertyRowDesc emptyDesc;
				emptyDesc.A11yKind = "text";
				emptyDesc.A11yLabel = collectionRows->IdText;
				emptyDesc.A11yValue = "0";
				emptyDesc.A11yEnabled = false;
				emptyDesc.Enabled = false;
				emptyDesc.LabelWidth = labelWidth;
				emptyDesc.LabelIndent = labelIndent + kIndentPerLevel;
				emptyDesc.InlineValue = true;
				emptyDesc.InlineValueText = Wui::Tr("panel.properties.collection_empty", "No items yet");
				Wui::PropertyRow(ctx, Wui::HashId((collectionRows->IdText + ".empty").c_str()), emptyRow,
					emptyDesc, theme);
				y += kRowHeight;
			}
			if (collectionRows->Kind == PropertyCollection::Map && adding)
			{
				const Wui::WuiRect keyRect { rect.X, rect.Y + y + (kRowHeight - 20.0f) * 0.5f,
					std::max(60.0f, rect.W - 4.0f), 20.0f };
				bool cancelled = false;
				const bool committed = Wui::TextField(ctx, keyFieldId, keyRect, keyState.Buffer, theme, &cancelled);
				const std::string keyText = keyState.Buffer;
				RegisterNode(keyFieldId, "text-field", keyRect, "key",
					keyText.empty() ? "new key" : keyText, true,
					Wui::Tr("panel.properties.collection_add_key.tooltip",
						"Type a new key name, then press Enter to add the row (empty or duplicate keys are ignored)"));
				if (committed)
				{
					if (!keyText.empty() && !CollectionKeyTaken(container, keyText))
					{
						PropertyNode child = MakeCollectionElement(container, collectionElementSchemas,
						collectionRows->PlainRows);
						child.Name = keyText;
						container.Children.push_back(std::move(child));
						markContainerChanged();
						WLD_CORE_INFO("[script-ui] collection add: {0}.{1}[{2}]", typeName, container.Name, keyText);
					}
					keyState.Buffer.clear();
					adding = false;
				}
				else if (cancelled || (keyText.empty() && ctx.Focus() != keyFieldId))
				{
					keyState.Buffer.clear();
					adding = false;
				}
				y += kRowHeight;
			}
			else
			{
				const Wui::WuiRect addButton { rect.X + rect.W + 2.0f,
					rect.Y + y, kRowHeight, kRowHeight };
				const std::string addDoc = collectionRows->Kind == PropertyCollection::Map
					? Wui::Tr("panel.properties.collection_add_map.tooltip",
						"Add a key/value row (the key name is typed next)")
					: Wui::Tr("panel.properties.collection_append.tooltip", "Append one element to the list");
				if (Wui::CollectionActionButton(ctx, Wui::HashId((collectionRows->IdText + ".add").c_str()),
					addButton, "+", addDoc, true, theme, false))
				{
					if (collectionRows->Kind == PropertyCollection::Array)
					{
						PropertyNode child = MakeCollectionElement(container, collectionElementSchemas,
						collectionRows->PlainRows);
						child.Name = std::to_string(container.Children.size() + 1);
						container.Children.push_back(std::move(child));
						markContainerChanged();
						WLD_CORE_INFO("[script-ui] collection add: {0}.{1} -> {2} element(s)", typeName,
							container.Name, container.Children.size());
					}
					else
					{
						adding = true;
						keyState.Buffer.clear();
						ctx.SetFocus(keyFieldId);
					}
				}
				y += kRowHeight;
			}
			if (!pendingEraseName.empty())
			{
				const auto found = std::find_if(container.Children.begin(), container.Children.end(),
					[&pendingEraseName](const PropertyNode& child) { return child.Name == pendingEraseName; });
				if (found != container.Children.end())
				{
					WLD_CORE_INFO("[script-ui] collection remove: {0}.{1}[{2}]", typeName, container.Name,
						pendingEraseName);
					container.Children.erase(found);
					if (collectionRows->Kind == PropertyCollection::Array)
						RenumberArrayChildren(container);
					markContainerChanged();
				}
			}
		}

		if (changed && collectionRows && collectionRows->PlainRows
			&& collectionRows->WriteField && collectionRows->WriteField->Set && collectionRows->WriteInstance)
		{
			Schema::Value folded;
			if (ComponentPropertyModel::FoldContainerRows(*collectionRows->Container, &folded))
				collectionRows->WriteField->Set(collectionRows->WriteInstance, folded);
		}

		if (changed)
			m_Host.MarkDocumentDirty();
		return y;
	}

}
