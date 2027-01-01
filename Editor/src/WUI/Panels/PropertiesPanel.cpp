#include "PropertiesPanel_Internal.h"
#include "WUI/Common/MaterialSlotEdit.h"
#include "WUI/Shell/EditorShell.h"
#include "WUI/Panels/DeformableInspector.inl"
#include "World/Core/StringPool.h"
#include "World/Core/Utf8.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"

namespace World
{

using namespace PropertiesPanelDetail;

namespace PropertiesPanelDetail
{

int VecFieldLayout(float controlWidth){
			return controlWidth < kVecFieldNarrowWidth ? 1 : 0;
		}


int VecFieldRows(int layout, int components){
			if (layout == 1)
				return components;
			return components == 4 ? 2 : 1;
		}


float VecFieldHeight(int layout, int components){
			return kVecFieldSlotHeight * static_cast<float>(VecFieldRows(layout, components));
		}


// ----------------------------------------------------------------------------
void RegisterNode(Wui::WuiId id, const char* kind, const Wui::WuiRect& rect, const std::string& label, const std::string& value, bool enabled , const std::string& tooltip , bool focused ){
			if (id == 0)
				return;
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = enabled && node.Kind != "text" && node.Kind != "group";
			node.Focused = focused;
			Wui::WuiAccessibility::Get().Register(node);
		}


std::string FormatFloatText(float value, int decimals ){
			char buffer[48] = {};
			std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
			return buffer;
		}


// ----------------------------------------------------------------------------
int StepDecimals(bool hasStep, float step){
			if (!hasStep || !(step > 0.0f))
				return 3;
			if (step >= 1.0f) return 0;
			if (step >= 0.1f) return 1;
			if (step >= 0.01f) return 2;
			return 3;
		}


void DrawScriptIntControl(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, int64_t& raw, int64_t lo, int64_t hi, const Schema::FieldMetadata& meta, const Wui::WuiTheme& theme){
			if (meta.Unit.empty())
			{
				Wui::DragInt(ctx, id, rect, raw, lo, hi, theme);
				return;
			}
			Wui::WuiNumberStyle style;
			style.Unit = meta.Unit.c_str();
			style.Decimals = 0;
			style.Steppers = meta.Step.has_value() && std::fabs(*meta.Step - 1.0f) < 1e-4f;
			Wui::NumberFieldInt(ctx, id, rect, raw, lo, hi, theme, style);
		}


const std::filesystem::path& CachedContentRoot(){
			static const std::filesystem::path root = []
			{
				std::filesystem::path manifestPath;
				if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
					return std::filesystem::path {};
				std::string error;
				Asset::ProjectManifest manifest;
				if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
					return std::filesystem::path {};
				return manifest.ResolveContentRoot(manifestPath);
			}();
			return root;
		}


bool PrefabSourceExists(const std::string& path){
			if (path.empty())
				return false;
			std::error_code error;
			if (std::filesystem::exists(std::filesystem::path(path), error))
				return true;
			const std::filesystem::path& contentRoot = CachedContentRoot();
			return !contentRoot.empty() && std::filesystem::exists(contentRoot / path, error);
		}


std::string FormatValueByVariant(const Schema::Value& value){
			char buffer[160] = {};
			return std::visit([&buffer](const auto& item) -> std::string
			{
				using T = std::decay_t<decltype(item)>;
				if constexpr (std::is_same_v<T, std::monostate>)
					return Wui::Tr("panel.properties.value_none", "(none)");
				else if constexpr (std::is_same_v<T, bool>)
					return item ? "true" : "false";
				else if constexpr (std::is_same_v<T, int8_t> || std::is_same_v<T, int16_t>
					|| std::is_same_v<T, int32_t> || std::is_same_v<T, int64_t>)
					return std::to_string(static_cast<int64_t>(item));
				else if constexpr (std::is_same_v<T, uint8_t> || std::is_same_v<T, uint16_t>
					|| std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t>)
					return std::to_string(static_cast<uint64_t>(item));
				else if constexpr (std::is_same_v<T, float>)
					return FormatFloatText(item);
				else if constexpr (std::is_same_v<T, double>)
					return FormatFloatText(static_cast<float>(item));
				else if constexpr (std::is_same_v<T, glm::vec2>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%.2f, %.2f)", item.x, item.y);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::vec3>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%.2f, %.2f, %.2f)", item.x, item.y, item.z);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, glm::vec4>)
				{
					std::snprintf(buffer, sizeof(buffer), "(%.2f, %.2f, %.2f, %.2f)", item.x, item.y, item.z, item.w);
					return buffer;
				}
				else if constexpr (std::is_same_v<T, std::string>)
					return item;
				else
					return Wui::Tr("panel.properties.value_complex", "(...)");
			}, value);
		}


std::string EnumNameOf(const Schema::EnumSchema& schema, int64_t raw){
			if (const char* name = schema.FindName(raw))
				return name;
			return std::to_string(raw);
		}


int64_t EnumRawOf(const Schema::EnumSchema& schema, const Schema::Value& value){
			if (std::holds_alternative<int64_t>(value))
				return std::get<int64_t>(value);
			if (std::holds_alternative<uint64_t>(value))
				return static_cast<int64_t>(std::get<uint64_t>(value));
			return 0;
		}


std::string FormatReadOnlyValue(const Schema::FieldSchema& field, const Schema::Value& value){
			if (field.K == Schema::Kind::Enum)
			{
				const Schema::EnumSchema* schema = field.GetEnum ? field.GetEnum() : nullptr;
				if (schema)
					return EnumNameOf(*schema, EnumRawOf(*schema, value));
			}
			if (ComponentPropertyModel::IsSummaryKind(field.K))
				return ScriptLeafTypeText(field.K);
			return FormatValueByVariant(value);
		}


std::string PropPath(const std::string& typeName, const std::string& fieldName){
			return "properties." + typeName + "." + fieldName;
		}


// ----------------------------------------------------------------------------
std::string SchemaTypeKeyName(const Schema::TypeSchema& schema){
			const std::string& name = schema.Id.Name;
			const size_t separator = name.rfind("::");
			return separator == std::string::npos ? name : name.substr(separator + 2);
		}


std::string HumanizeIdentifier(const std::string& name){
			std::string text = name;
			if (text.size() > 2 && text[1] == '_'
				&& (text[0] == 'm' || text[0] == 's' || text[0] == 'g')
				&& std::isupper(static_cast<unsigned char>(text[2])))
				text.erase(0, 2);

			std::string out;
			out.reserve(text.size() + 4);
			bool previousUpper = false;
			for (size_t i = 0; i < text.size(); ++i)
			{
				const char c = text[i];
				if (c == '_' || c == '-' || c == ' ')
				{
					if (!out.empty() && out.back() != ' ')
						out.push_back(' ');
					previousUpper = false;
					continue;
				}
				const bool upper = std::isupper(static_cast<unsigned char>(c)) != 0;
				const bool digit = std::isdigit(static_cast<unsigned char>(c)) != 0;
				const char prev = out.empty() ? '\0' : out.back();
				const bool prevLower = prev != '\0' && prev != ' ' && std::islower(static_cast<unsigned char>(prev));
				const bool prevDigit = prev != '\0' && prev != ' ' && std::isdigit(static_cast<unsigned char>(prev));

				if (digit && prevLower)
				{
					out.push_back(' ');
				}
				else if (upper && prevLower)
				{
					out.push_back(' ');
				}
				else if (upper && prevDigit)
				{
					if (!((prev >= '1' && prev <= '4') && (c == 'D' || c == 'd')))
						out.push_back(' ');
				}
				else if (upper && previousUpper && i + 1 < text.size()
					&& std::islower(static_cast<unsigned char>(text[i + 1])))
				{
					out.push_back(' ');
				}
				out.push_back(c);
				previousUpper = upper;
			}
			while (!out.empty() && out.back() == ' ')
				out.pop_back();
			return out;
		}


std::string TermText(const Wui::LocalizedLabel& label){
			return label.Term.empty() ? label.Text : label.Text + " (" + label.Term + ")";
		}


Wui::LocalizedLabel SchemaComponentLabel(const Schema::TypeSchema& schema){
			if (schema.Id.Name == "World::PhysicsPaintSourceComponent" || schema.Id.Name == "World::SelectionLayerComponent")
			{
				const bool layer = schema.Id.Name == "World::SelectionLayerComponent";
				const std::string term = layer ? "Selection Layer" : "Physics Paint Source";
				if (Wui::GetLanguage().rfind("zh", 0) != 0) return { term, {} };
				return { layer ? "视口选择层" : "物理画笔来源", Wui::ShowTermHints() ? term : std::string{} };
			}
			if (schema.Id.Name == "World::DeformableComponent")
				return Wui::TrLabel("panel.properties.deform.title", "Local deformation");
			if (schema.Id.Name == "World::NetworkIdentityComponent")
				return Wui::TrLabel("panel.network.identity.title", "Network Identity");
			if (schema.Id.Name == "World::ClothComponent")
				return Wui::TrLabel("panel.properties.fabric.title", "Cloth");
			if (schema.Id.Name == "World::ClothInteractionComponent")
				return Wui::TrLabel("panel.properties.fabric.physics", "Cloth interaction");
			if (schema.Id.Name == "World::ClothDamageComponent")
				return Wui::TrLabel("panel.properties.fabric.damage", "Cloth grip, tearing and fragments");
			std::string term = schema.DisplayName.empty() ? SchemaTypeKeyName(schema) : schema.DisplayName;
			if (term.size() > 9 && term.rfind("Component") == term.size() - 9)
				term = term.substr(0, term.size() - 9);
			return Wui::TrLabel("schema.component." + SchemaTypeKeyName(schema), HumanizeIdentifier(term));
		}


Wui::LocalizedLabel SchemaFieldLabel(const Schema::FieldSchema& field){
			if (!field.Meta.DisplayName.empty())
				return Wui::TrLabel("schema.field." + field.Meta.DisplayName, field.Meta.DisplayName);
			return Wui::TrLabel("schema.field." + field.Name, HumanizeIdentifier(field.Name));
		}


Wui::LocalizedLabel SchemaFieldLabel(const Schema::TypeSchema& schema, const std::string& fieldName){
			for (const Schema::FieldSchema& field : schema.Fields)
				if (field.Name == fieldName)
					return SchemaFieldLabel(field);
			return Wui::TrLabel("schema.field." + fieldName, HumanizeIdentifier(fieldName));
		}


std::string CameraProjectionLabel(const std::string& enumName){
			if (enumName == "Perspective")
				return Wui::Tr("panel.properties.camera.perspective", "Perspective");
			if (enumName == "Orthographic")
				return Wui::Tr("panel.properties.camera.orthographic", "Orthographic");
			return enumName;
		}


Wui::WuiRect ComponentRect(const Wui::WuiRect& rect, int index, float height){
			return { rect.X, rect.Y + kRowHeight * static_cast<float>(index), rect.W, height };
		}


float DrawVec3Row(Wui::WuiContext& ctx, const std::string& baseId, float x, float y, float width, const Wui::LocalizedLabel& label, glm::vec3& value, const Wui::WuiTheme& theme, bool& changed){
			const float labelWidth = Wui::PropertyRowLabelWidth({ x, y, width, kRowHeight });
			const float labelBudget = labelWidth - 12.0f;
			Wui::LabelWithTerm(ctx, { x + 8.0f, y + (kRowHeight - 13.0f) * 0.5f - 2.0f }, label.Text, label.Term,
				theme.TextMuted, 13.0f, theme, labelBudget);
			const Wui::WuiRect ctrl { x + labelWidth, y, width - labelWidth - 4.0f, 0.0f };
			const int layout = VecFieldLayout(ctrl.W);
			const Wui::WuiRect field { ctrl.X, ctrl.Y, ctrl.W, VecFieldHeight(layout, 3) };
			changed = Wui::Vec3Field(ctx, Wui::HashId(baseId.c_str()), field, value, 0.01f, 1.0f, -1.0f,
				theme, layout);
			return field.H;
		}


bool DrawFloatRow(Wui::WuiContext& ctx, const std::string& idText, const Wui::WuiRect& row, const Wui::LocalizedLabel& label, float& value, float lo, float hi, const Wui::WuiTheme& theme, bool reachable){
			const float labelWidth = Wui::PropertyRowLabelWidth(row);
			const float labelBudget = labelWidth - 12.0f;
			Wui::LabelWithTerm(ctx, { row.X + 8.0f, row.Y + (row.H - 13.0f) * 0.5f - 2.0f }, label.Text, label.Term,
				theme.TextMuted, 13.0f, theme, labelBudget);
			const Wui::WuiRect ctrl { row.X + labelWidth, row.Y + (row.H - 20.0f) * 0.5f,
				row.W - labelWidth - 4.0f, 20.0f };
			const float before = value;
			Wui::DragFloat(ctx, Wui::HashId(idText.c_str()), ctrl, value, 0.01f, lo, hi, theme);
			RegisterNode(Wui::HashId(idText.c_str()), "drag-float", ctrl, TermText(label), FormatFloatText(value), reachable);
			return value != before;
		}


void DrawReadOnlyRow(Wui::WuiContext& ctx, const std::string& idText, const Wui::WuiRect& row, const Wui::LocalizedLabel& label, const std::string& value, const Wui::WuiTheme& theme){
			const float labelBudget = std::min(140.0f, row.W * 0.45f) - 4.0f;
			Wui::LabelWithTerm(ctx, { row.X + 4, row.Y + 3 }, label.Text, label.Term, theme.TextMuted, 13.0f, theme, labelBudget);
			Label(ctx, { row.X + std::min(140.0f, row.W * 0.45f), row.Y + 3 }, value, theme.Text, 13.0f);
			RegisterNode(Wui::HashId(idText.c_str()), "text", row, TermText(label), value, false);
		}


// ----------------------------------------------------------------------------
		//
Schema::Value DefaultPropertyValue(Schema::Kind kind){
			switch (kind)
			{
				case Schema::Kind::Bool: return Schema::Value(false);
				case Schema::Kind::Int8: return Schema::Value(static_cast<int8_t>(0));
				case Schema::Kind::Int16: return Schema::Value(static_cast<int16_t>(0));
				case Schema::Kind::Int32: return Schema::Value(static_cast<int32_t>(0));
				case Schema::Kind::Int64: return Schema::Value(static_cast<int64_t>(0));
				case Schema::Kind::UInt8: return Schema::Value(static_cast<uint8_t>(0));
				case Schema::Kind::UInt16: return Schema::Value(static_cast<uint16_t>(0));
				case Schema::Kind::UInt32: return Schema::Value(static_cast<uint32_t>(0));
				case Schema::Kind::UInt64: return Schema::Value(static_cast<uint64_t>(0));
				case Schema::Kind::Float: return Schema::Value(0.0f);
				case Schema::Kind::Double: return Schema::Value(0.0);
				case Schema::Kind::String: return Schema::Value(std::string());
				case Schema::Kind::Name: return Schema::Value(std::string());
				case Schema::Kind::Text: return Schema::Value(std::string());
				case Schema::Kind::Vec2: return Schema::Value(glm::vec2(0.0f));
				case Schema::Kind::Vec3: return Schema::Value(glm::vec3(0.0f));
				case Schema::Kind::Vec4: return Schema::Value(glm::vec4(0.0f));
				case Schema::Kind::IVec2: return Schema::Value(glm::ivec2(0));
				case Schema::Kind::IVec3: return Schema::Value(glm::ivec3(0));
				case Schema::Kind::IVec4: return Schema::Value(glm::ivec4(0));
				case Schema::Kind::UVec2: return Schema::Value(glm::uvec2(0u));
				case Schema::Kind::UVec3: return Schema::Value(glm::uvec3(0u));
				case Schema::Kind::UVec4: return Schema::Value(glm::uvec4(0u));
				case Schema::Kind::Quat: return Schema::Value(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
				case Schema::Kind::Mat3: return Schema::Value(glm::mat3(1.0f));
				case Schema::Kind::Mat4: return Schema::Value(glm::mat4(1.0f));
				case Schema::Kind::Enum: return Schema::Value(static_cast<int64_t>(0));
				case Schema::Kind::Asset: return Schema::Value(std::string());
				case Schema::Kind::Object: return Schema::Value();
				default: return Schema::Value();
			}
		}


bool PropertyNodeValueMatchesType(const PropertyNode& property){
			switch (property.Type)
			{
				case Schema::Kind::Bool: return std::holds_alternative<bool>(property.Value);
				case Schema::Kind::Int8: return std::holds_alternative<int8_t>(property.Value);
				case Schema::Kind::Int16: return std::holds_alternative<int16_t>(property.Value);
				case Schema::Kind::Int32: return std::holds_alternative<int32_t>(property.Value);
				case Schema::Kind::Int64: return std::holds_alternative<int64_t>(property.Value);
				case Schema::Kind::UInt8: return std::holds_alternative<uint8_t>(property.Value);
				case Schema::Kind::UInt16: return std::holds_alternative<uint16_t>(property.Value);
				case Schema::Kind::UInt32: return std::holds_alternative<uint32_t>(property.Value);
				case Schema::Kind::UInt64: return std::holds_alternative<uint64_t>(property.Value);
				case Schema::Kind::Float: return std::holds_alternative<float>(property.Value);
				case Schema::Kind::Double: return std::holds_alternative<double>(property.Value);
				case Schema::Kind::String: return std::holds_alternative<std::string>(property.Value);
				case Schema::Kind::Name: return std::holds_alternative<std::string>(property.Value);
				case Schema::Kind::Text: return std::holds_alternative<std::string>(property.Value);
				case Schema::Kind::Vec2: return std::holds_alternative<glm::vec2>(property.Value);
				case Schema::Kind::Vec3: return std::holds_alternative<glm::vec3>(property.Value);
				case Schema::Kind::Vec4: return std::holds_alternative<glm::vec4>(property.Value);
				case Schema::Kind::IVec2: return std::holds_alternative<glm::ivec2>(property.Value);
				case Schema::Kind::IVec3: return std::holds_alternative<glm::ivec3>(property.Value);
				case Schema::Kind::IVec4: return std::holds_alternative<glm::ivec4>(property.Value);
				case Schema::Kind::UVec2: return std::holds_alternative<glm::uvec2>(property.Value);
				case Schema::Kind::UVec3: return std::holds_alternative<glm::uvec3>(property.Value);
				case Schema::Kind::UVec4: return std::holds_alternative<glm::uvec4>(property.Value);
				case Schema::Kind::Quat: return std::holds_alternative<glm::quat>(property.Value);
				case Schema::Kind::Mat3: return std::holds_alternative<glm::mat3>(property.Value);
				case Schema::Kind::Mat4: return std::holds_alternative<glm::mat4>(property.Value);
				case Schema::Kind::Enum: return std::holds_alternative<int64_t>(property.Value)
					|| std::holds_alternative<uint64_t>(property.Value);
				case Schema::Kind::Asset: return std::holds_alternative<std::string>(property.Value);
				case Schema::Kind::Object: return std::holds_alternative<std::monostate>(property.Value);
				default: return false;
			}
		}


		//
		//
Schema::Value PropertyNodeDisplayValue(const PropertyNode& property){
			if (std::holds_alternative<std::monostate>(property.Value)
				&& ComponentPropertyModel::ValueMatchesKind(property.Default, property.Type))
				return property.Default;
			return PropertyNodeValueMatchesType(property)
				? property.Value : DefaultPropertyValue(property.Type);
		}


Schema::Value PropertyNodeDisplayValueForRow(const PropertyNode& property){
			if (!std::holds_alternative<std::monostate>(property.Value)
				&& !PropertyNodeValueMatchesType(property))
				return Schema::Value();
			return PropertyNodeDisplayValue(property);
		}


// ----------------------------------------------------------------------------
		//
std::string ScriptLeafTypeText(Schema::Kind kind){
			switch (kind)
			{
				case Schema::Kind::Bool: return "boolean";
				case Schema::Kind::Int8:
				case Schema::Kind::Int16:
				case Schema::Kind::Int32:
				case Schema::Kind::Int64:
				case Schema::Kind::UInt8:
				case Schema::Kind::UInt16:
				case Schema::Kind::UInt32:
				case Schema::Kind::UInt64: return "integer";
				case Schema::Kind::Float:
				case Schema::Kind::Double: return "number";
				case Schema::Kind::String: return "string";
				case Schema::Kind::Vec2: return "vec2";
				case Schema::Kind::Vec3: return "vec3";
				case Schema::Kind::Vec4: return "vec4";
				case Schema::Kind::IVec2: return "ivec2";
				case Schema::Kind::IVec3: return "ivec3";
				case Schema::Kind::IVec4: return "ivec4";
				case Schema::Kind::UVec2: return "uvec2";
				case Schema::Kind::UVec3: return "uvec3";
				case Schema::Kind::UVec4: return "uvec4";
				case Schema::Kind::Quat: return "quat";
				case Schema::Kind::Mat3: return "mat3";
				case Schema::Kind::Mat4: return "mat4";
				default: return "table";
			}
		}


std::string PropertyNodeTypeText(const PropertyNode& property){
			switch (property.Collection)
			{
				case PropertyCollection::Array: return "array";
				case PropertyCollection::Map: return "map";
				default: break;
			}
			if (property.Type == Schema::Kind::Object)
			{
				const bool expandable = !property.ReadOnly && !property.Children.empty();
				return expandable ? "struct" : "table";
			}
			if (property.Type == Schema::Kind::Enum)
				return property.TypeName.empty() ? std::string("enum") : property.TypeName;
			if (property.Type == Schema::Kind::Asset)
			if (property.Type == Schema::Kind::Name)
				return std::string("name");
			if (property.Type == Schema::Kind::Text)
				return std::string("text");
				return property.TypeName.empty() ? std::string("asset") : property.TypeName;
			return ScriptLeafTypeText(property.Type);
		}


bool PropertyNodeExpandable(const PropertyNode& property){
			if (property.ReadOnly)
				return false;
			if (property.Collection == PropertyCollection::Array
				|| property.Collection == PropertyCollection::Map)
				return true;
			return !property.Children.empty();
		}


std::string ScriptFieldTypeText(const Schema::FieldSchema& field){
			if (field.K != Schema::Kind::Object)
				return ScriptLeafTypeText(field.K);
			if (!field.Meta.DisplayName.empty())
				return field.Meta.DisplayName;
			return field.GetNested ? "struct" : "table";
		}


ScriptTableSchemaArena& ScriptTableArena(){
			static thread_local ScriptTableSchemaArena arena;
			return arena;
		}


ScriptEnumArena& ScriptEnumArenaStore(){
			static thread_local ScriptEnumArena arena;
			return arena;
		}


void ResetScriptRowArenas(){
			ScriptTableArena().Used = 0;
			ScriptEnumArenaStore().Used = 0;
		}


ScriptEnumGetter ScriptEnumAccessorFor(const Schema::SchemaRegistry& schemas, const std::string& enumName){
			if (enumName.empty())
				return nullptr;
			const Schema::EnumSchema* source = schemas.FindEnum(enumName);
			if (!source)
				return nullptr;
			ScriptEnumArena& arena = ScriptEnumArenaStore();
			if (arena.Used >= kScriptEnumMax)
				return nullptr;
			const size_t index = arena.Used++;
			arena.Enums[index] = *source;
			return kScriptEnumTable[index];
		}


PropertyCollection ScriptTableCollectionOf(const Schema::TypeSchema* node){
			if (!node)
				return PropertyCollection::None;
			ScriptTableSchemaArena& arena = ScriptTableArena();
			const uintptr_t address = reinterpret_cast<uintptr_t>(node);
			const uintptr_t begin = reinterpret_cast<uintptr_t>(arena.Nodes.data());
			const uintptr_t end = reinterpret_cast<uintptr_t>(arena.Nodes.data() + arena.Used);
			if (address < begin || address >= end)
				return PropertyCollection::None;
			return arena.Collections[static_cast<size_t>(node - arena.Nodes.data())];
		}


const PropertyNode* ScriptTableNodeOwner(const Schema::TypeSchema* node){
			if (!node)
				return nullptr;
			ScriptTableSchemaArena& arena = ScriptTableArena();
			const uintptr_t address = reinterpret_cast<uintptr_t>(node);
			const uintptr_t begin = reinterpret_cast<uintptr_t>(arena.Nodes.data());
			const uintptr_t end = reinterpret_cast<uintptr_t>(arena.Nodes.data() + arena.Used);
			if (address < begin || address >= end)
				return nullptr;
			return arena.Owners[static_cast<size_t>(node - arena.Nodes.data())];
		}


const PropertyNode* ScriptRowModel(const Schema::TypeSchema& node, const void* instance, size_t fieldIndex, bool scriptRows){
			if (const PropertyNode* owner = ScriptTableNodeOwner(&node))
				return fieldIndex < owner->Children.size() ? &owner->Children[fieldIndex] : nullptr;
			return scriptRows ? static_cast<const PropertyNode*>(instance) : nullptr;
		}


bool ScriptLeafRowModified(const PropertyNode& row){
			if (ComponentPropertyModel::IsUnset(row))
				return false;
			if (std::holds_alternative<std::monostate>(row.Default))
				return true;
			return !ComponentPropertyModel::ValuesEqual(row.Value, row.Default);
		}


const ComponentPropertyModel::Declaration* FindDeclarationField( const ComponentPropertyModel::Declaration& parent, const std::string& name){
			for (const ComponentPropertyModel::Declaration& field : parent.Fields)
				if (field.Name == name)
					return &field;
			return nullptr;
		}


bool ScriptRowModified(const PropertyNode& row, const ComponentPropertyModel::Declaration* declaration){
			const bool container = row.Type == Schema::Kind::Object
				|| row.Collection == PropertyCollection::Array
				|| row.Collection == PropertyCollection::Map;
			if (!container)
				return ScriptLeafRowModified(row);
			if (declaration && !declaration->FieldsUnknown && !declaration->ReadOnly
				&& (row.Collection == PropertyCollection::Array
					|| row.Collection == PropertyCollection::Map))
			{
				if (row.Children.size() != declaration->Fields.size())
					return true;
				for (size_t index = 0; index < row.Children.size(); ++index)
					if (row.Children[index].Name != declaration->Fields[index].Name)
						return true;
			}
			for (const PropertyNode& child : row.Children)
				if (ScriptRowModified(child, declaration ? FindDeclarationField(*declaration, child.Name) : nullptr))
					return true;
			return false;
		}


// ----------------------------------------------------------------------------
		//
		//
Schema::Value CollectionElementLeafSeed(const Schema::FieldSchema& field){
			if (ComponentPropertyModel::ValueMatchesKind(field.Default, field.K))
				return field.Default;
			if (field.K == Schema::Kind::Enum)
			{
				const Schema::EnumSchema* enumSchema = field.GetEnum ? field.GetEnum() : nullptr;
				if (enumSchema && !enumSchema->IsSigned)
					return Schema::Value(static_cast<uint64_t>(0));
			}
			return DefaultPropertyValue(field.K);
		}


void AppendCollectionElementFields(std::vector<PropertyNode>& out, const Schema::TypeSchema& type, int depth){
			if (depth > kScriptTableMaxDepth)
				return;
			for (const Schema::FieldSchema& field : type.Fields)
			{
				if (!ComponentPropertyModel::IsPropertyKind(field.K) && !ComponentPropertyModel::IsSummaryKind(field.K))
					continue;
				if (out.size() >= kScriptTableMaxChildren)
					return;
				PropertyNode row;
				row.Name = field.Name;
				row.Type = field.K;
				row.Doc = field.Meta.Doc;
				row.ReadOnly = field.Meta.ReadOnly;
				if (field.Collection != Schema::CollectionKind::None)
				{
					row.Type = Schema::Kind::Object;
					row.Collection = field.Collection == Schema::CollectionKind::Map
						? PropertyCollection::Map : PropertyCollection::Array;
					row.ElementKind = field.ElementKind;
					row.KeyKind = field.KeyKind;
					if (field.ElementKind == Schema::Kind::Object)
					{
						const Schema::TypeSchema* nested = field.GetElementNested ? field.GetElementNested() : nullptr;
						if (!nested)
							continue;
						row.TypeName = nested->Id.Name;
					}
					else if (field.ElementKind == Schema::Kind::Enum)
					{
						const Schema::EnumSchema* enumSchema = field.GetEnum ? field.GetEnum() : nullptr;
						if (enumSchema)
							row.TypeName = enumSchema->Name;
						else
							row.ReadOnly = true;
					}
					else if (field.ElementKind == Schema::Kind::Asset || !field.Meta.AssetType.empty())
						row.TypeName = !field.Meta.AssetType.empty() ? field.Meta.AssetType
							: (field.AssetTypeName ? field.AssetTypeName : "");
					else if (ComponentPropertyModel::IsSummaryKind(field.ElementKind))
						row.ReadOnly = true;
				}
				else if (field.K == Schema::Kind::Object)
				{
					const Schema::TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
					if (!nested)
						continue;
					row.Collection = PropertyCollection::Struct;
					row.TypeName = nested->Id.Name;
					AppendCollectionElementFields(row.Children, *nested, depth + 1);
					if (row.Children.empty())
						continue;
				}
				else
				{
					if (field.K == Schema::Kind::Enum)
					{
						const Schema::EnumSchema* enumSchema = field.GetEnum ? field.GetEnum() : nullptr;
						if (enumSchema)
							row.TypeName = enumSchema->Name;
						else
							row.ReadOnly = true;
					}
					else if (field.K == Schema::Kind::Asset || !field.Meta.AssetType.empty())
						row.TypeName = !field.Meta.AssetType.empty() ? field.Meta.AssetType
							: (field.AssetTypeName ? field.AssetTypeName : "");
					else if (ComponentPropertyModel::IsSummaryKind(field.K))
						row.ReadOnly = true;
					row.Value = CollectionElementLeafSeed(field);
				}
				out.push_back(std::move(row));
			}
		}


PropertyNode MakeCollectionElement(const PropertyNode& container, const Schema::SchemaRegistry* schemas, bool plainRows){
			PropertyNode child;
			child.Type = container.ElementKind;
			if (!container.Children.empty())
			{
				const PropertyNode& model = container.Children.back();
				child.Type = model.Type;
				child.TypeName = model.TypeName;
				child.Collection = model.Collection;
				child.ElementKind = model.ElementKind;
				child.KeyKind = model.KeyKind;
				child.ReadOnly = model.ReadOnly;
				if (plainRows && child.Type == Schema::Kind::Object)
					HydratePlainStructElement(child, schemas);
			}
			else
			{
				child.TypeName = container.TypeName;
				child.ReadOnly = container.ReadOnly;
				if (child.Type == Schema::Kind::Object && !child.ReadOnly && schemas && !container.TypeName.empty())
					if (const Schema::TypeSchema* elementSchema = schemas->Find(container.TypeName))
						AppendCollectionElementFields(child.Children, *elementSchema, 0);
				if (!child.Children.empty())
					child.Value = Schema::Value(Schema::ValueMap {});
			}
			if (child.Type != Schema::Kind::Object)
				child.Value = DefaultPropertyValue(child.Type);
			return child;
		}


bool CollectionKeyTaken(const PropertyNode& container, const std::string& key){
			return std::any_of(container.Children.begin(), container.Children.end(),
				[&key](const PropertyNode& child) { return child.Name == key; });
		}


void RenumberArrayChildren(PropertyNode& container){
			for (size_t index = 0; index < container.Children.size(); ++index)
				container.Children[index].Name = std::to_string(index + 1);
		}


// ----------------------------------------------------------------------------
		//
		//
PropertyNode* ResolveScriptRowPath(std::vector<PropertyNode>& properties, const std::vector<std::string>& path, size_t index ){
			if (index >= path.size())
				return nullptr;
			for (PropertyNode& property : properties)
			{
				if (property.Name != path[index])
					continue;
				if (index + 1 == path.size())
					return &property;
				return ResolveScriptRowPath(property.Children, path, index + 1);
			}
			return nullptr;
		}


const ComponentPropertyModel::Declaration* ResolveDeclarationPath( const std::vector<ComponentPropertyModel::Declaration>& declarations, const std::vector<std::string>& path, size_t index ){
			if (index >= path.size())
				return nullptr;
			for (const ComponentPropertyModel::Declaration& declaration : declarations)
			{
				if (declaration.Name != path[index])
					continue;
				if (index + 1 == path.size())
					return &declaration;
				return ResolveDeclarationPath(declaration.Fields, path, index + 1);
			}
			return nullptr;
		}


void ResetScriptRowValues(PropertyNode& row){
			const bool container = row.Type == Schema::Kind::Object
				|| row.Collection == PropertyCollection::Array
				|| row.Collection == PropertyCollection::Map;
			if (container)
			{
				for (PropertyNode& child : row.Children)
					ResetScriptRowValues(child);
				return;
			}
			row.Value = row.Default;
		}


std::string ScriptRowPathText(const std::vector<std::string>& path){
			std::string text;
			for (const std::string& segment : path)
			{
				if (!text.empty())
					text += '.';
				text += segment;
			}
			return text;
		}


std::string ScriptCollectionHeadResetLabel(PropertyCollection collection){
			switch (collection)
			{
				case PropertyCollection::Array: return "Reset the whole array";
				case PropertyCollection::Map: return "Reset the whole map";
				default: return "Reset the whole struct";
			}
		}


const char* ScriptCollectionHeadResetDoc(){
			return "Restore the entire collection to the script's default shape and values "
				"(discards all adds, edits and removals)";
		}


const char* ScriptItemResetDoc(){
			return "Restore only this item to the script's default value (the row goes back to unset)";
		}


void* ScriptTableIdentityPtr(void* instance){ return instance; }

const void* ScriptTableIdentityPtrConst(const void* instance){ return instance; }


size_t BuildScriptTableSchema(const PropertyNode& property, const std::string& idPath, size_t depth, const Schema::SchemaRegistry* schemas, const Schema::FieldSchema* declared ){
			ScriptTableSchemaArena& arena = ScriptTableArena();
			if (depth > kScriptTableMaxDepth || arena.Used >= kScriptTableMaxNodes)
				return kScriptTableNoNode;
			const size_t nodeIndex = arena.Used++;
			Schema::TypeSchema& node = arena.Nodes[nodeIndex];
			node = Schema::TypeSchema {};
			node.DisplayName = idPath;
			node.Category = Schema::TypeCategory::Struct;
			arena.Collections[nodeIndex] = property.Collection;
			const size_t childCount = std::min(property.Children.size(), kScriptTableMaxChildren);
			node.Fields.reserve(childCount);
			arena.Owners[nodeIndex] = &property;
			for (size_t index = 0; index < childCount; ++index)
			{
				const PropertyNode& child = property.Children[index];
				Schema::FieldSchema field;
				field.Name = child.Name;
				field.K = child.Type;
				field.Meta.Doc = child.Doc;
				field.Meta.ReadOnly = child.ReadOnly;
				if (child.Type == Schema::Kind::Enum)
				{
					if (schemas && !child.TypeName.empty())
						field.GetEnum = ScriptEnumAccessorFor(*schemas, child.TypeName);
					if (!field.GetEnum)
						field.Meta.ReadOnly = true;
				}
				else if (child.Type == Schema::Kind::Asset
					|| (child.Type == Schema::Kind::UInt64 && child.TypeName == kScriptEntityRefAssetType))
				{
					field.Meta.AssetType = child.TypeName;
				}
				else if (ComponentPropertyModel::IsSummaryKind(child.Type))
				{
					field.Meta.ReadOnly = true;
				}
				const bool elementRow = child.Type != Schema::Kind::Object
					&& (property.Collection == PropertyCollection::Array
						|| property.Collection == PropertyCollection::Map);
				if (declared && elementRow)
				{
					if (!declared->Meta.AssetType.empty())
						field.Meta.AssetType = declared->Meta.AssetType;
					else if (declared->AssetTypeName && child.Type == Schema::Kind::Asset)
						field.Meta.AssetType = declared->AssetTypeName;
					field.Meta.Min = declared->Meta.Min;
					field.Meta.Max = declared->Meta.Max;
					field.Meta.Unit = declared->Meta.Unit;
					field.Meta.Step = declared->Meta.Step;
				}
				// A plain string's TypeName can be "String". Only the actual
				// declaration may promote it to an asset or an entity reference.
				const Schema::FieldSchema* childDeclared = nullptr;
				if (schemas && property.Collection == PropertyCollection::Struct && !property.TypeName.empty())
					if (const Schema::TypeSchema* owner = schemas->Find(property.TypeName))
						childDeclared = FindScriptSchemaField(*owner, child.Name);
				if (childDeclared && !childDeclared->Meta.AssetType.empty())
					field.Meta.AssetType = childDeclared->Meta.AssetType;
				if (child.Type == Schema::Kind::Object)
				{
					field.Meta.DisplayName = PropertyNodeTypeText(child);
					const size_t childNode = PropertyNodeExpandable(child)
						? BuildScriptTableSchema(child, idPath + "." + child.Name, depth + 1, schemas, childDeclared)
						: kScriptTableNoNode;
					if (childNode == kScriptTableNoNode)
					{
						field.Meta.DisplayName = "table";
					}
					else
					{
						field.GetNested = kScriptTableNodeTable[childNode];
						field.GetPtr = kScriptTableChildAccessors[index].GetPtr;
						field.GetPtrConst = kScriptTableChildAccessors[index].GetPtrConst;
					}
				}
				else
				{
					field.Get = kScriptTableChildAccessors[index].Get;
					field.Set = kScriptTableChildAccessors[index].Set;
				}
				node.Fields.push_back(std::move(field));
			}
			return nodeIndex;
		}


Schema::FieldSchema MakeScriptTableField(const PropertyNode& property, const std::string& idPath, const Schema::SchemaRegistry* schemas, const Schema::FieldSchema* declared ){
			Schema::FieldSchema field;
			field.Name = property.Name;
			field.K = Schema::Kind::Object;
			field.Meta.Doc = property.Doc;
			field.Meta.DisplayName = PropertyNodeTypeText(property);
			if (!PropertyNodeExpandable(property))
				return field;
			const size_t nodeIndex = BuildScriptTableSchema(property, idPath, 1, schemas, declared);
			if (nodeIndex == kScriptTableNoNode)
			{
				field.Meta.DisplayName = "table";
				return field;
			}
			field.GetNested = kScriptTableNodeTable[nodeIndex];
			field.GetPtr = ScriptTableIdentityPtr;
			field.GetPtrConst = ScriptTableIdentityPtrConst;
			return field;
		}


const Schema::TypeSchema* FindNamedStructSchema(const Schema::SchemaRegistry* schemas, const std::string& typeName){
			return (schemas && !typeName.empty()) ? schemas->Find(typeName) : nullptr;
		}


void HydratePlainStructElement(PropertyNode& element, const Schema::SchemaRegistry* schemas){
			if (element.Type != Schema::Kind::Object || !element.Children.empty() || element.ReadOnly)
				return;
			const Schema::TypeSchema* elementSchema = FindNamedStructSchema(schemas, element.TypeName);
			if (!elementSchema)
			{
				element.ReadOnly = true;
				return;
			}
			HydrateStructElementChildren(element, *elementSchema, Schema::Value(Schema::ValueMap {}), 0, schemas);
		}


void CapturePlainRowDefaults(PropertyNode& row){
			if (row.Type == Schema::Kind::Object)
			{
				for (PropertyNode& child : row.Children)
					CapturePlainRowDefaults(child);
				return;
			}
			if (std::holds_alternative<std::monostate>(row.Default))
				row.Default = row.Value;
		}


void HydrateStructElementChildren(PropertyNode& row, const Schema::TypeSchema& nested, const Schema::Value& value, int depth, const Schema::SchemaRegistry* schemas){
			AppendCollectionElementFields(row.Children, nested, depth);
			for (PropertyNode& child : row.Children)
				CapturePlainRowDefaults(child);
			const Schema::ValueMap* map = std::get_if<Schema::ValueMap>(&value);
			if (!map)
				return;
			for (PropertyNode& child : row.Children)
			{
				const Schema::ValueMap::const_iterator found = map->find(child.Name);
				if (found == map->end())
					continue;
				if (child.Type == Schema::Kind::Object)
				{
					const Schema::TypeSchema* childSchema = (schemas && !child.TypeName.empty())
						? schemas->Find(child.TypeName) : nullptr;
					if (childSchema && depth + 1 <= kPlainContainerMaxDepth)
						HydrateStructElementChildren(child, *childSchema, found->second, depth + 1, schemas);
				}
				else
					child.Value = found->second;
			}
		}


PropertyNode HydratePlainContainer(const Schema::FieldSchema& field, const Schema::Value& value, const Schema::SchemaRegistry* schemas){
			PropertyNode container;
			container.Name = field.Name;
			container.Type = Schema::Kind::Object;
			container.Doc = field.Meta.Doc;
			container.Collection = field.Collection == Schema::CollectionKind::Map
				? PropertyCollection::Map : PropertyCollection::Array;
			container.ElementKind = field.ElementKind;
			container.KeyKind = field.KeyKind;
			if (!field.Meta.AssetType.empty())
				container.TypeName = field.Meta.AssetType;
			else if (field.ElementKind == Schema::Kind::Asset && field.AssetTypeName)
				container.TypeName = field.AssetTypeName;
			else if (field.ElementTypeName && (field.ElementKind == Schema::Kind::Asset
				|| field.ElementKind == Schema::Kind::Object || field.ElementKind == Schema::Kind::Enum))
				container.TypeName = field.ElementTypeName;
			const Schema::TypeSchema* elementSchema = field.GetElementNested ? field.GetElementNested() : nullptr;
			if (!elementSchema && schemas && !container.TypeName.empty())
				elementSchema = schemas->Find(container.TypeName);
			if (container.ElementKind == Schema::Kind::Enum)
			{
				const Schema::EnumSchema* enumSchema = field.GetEnum ? field.GetEnum() : nullptr;
				if (enumSchema)
					container.TypeName = enumSchema->Name;
				else
					container.ReadOnly = true;
			}
			else if (container.ElementKind == Schema::Kind::Object && !elementSchema)
			{
				container.ReadOnly = true;
			}
			else if (ComponentPropertyModel::IsSummaryKind(container.ElementKind))
			{
				container.ReadOnly = true;
			}

			const auto makeElement = [&](const Schema::Value& elementValue, const std::string& name, int depth)
			{
				PropertyNode child;
				child.Name = name;
				child.Type = container.ElementKind;
				child.TypeName = container.TypeName;
				child.ReadOnly = container.ReadOnly;
				if (child.Type == Schema::Kind::Object && elementSchema)
					HydrateStructElementChildren(child, *elementSchema, elementValue, depth, schemas);
				else
					child.Value = elementValue;
				CapturePlainRowDefaults(child);
				if (child.Type != Schema::Kind::Object && !PropertyNodeValueMatchesType(child))
					child.Value = DefaultPropertyValue(child.Type);
				return child;
			};

			if (const Schema::ValueList* items = std::get_if<Schema::ValueList>(&value))
			{
				container.Children.reserve(items->size());
				for (size_t index = 0; index < items->size(); ++index)
					container.Children.push_back(makeElement((*items)[index], std::to_string(index + 1), 0));
			}
			else if (const Schema::ValueMap* items = std::get_if<Schema::ValueMap>(&value))
			{
				container.Children.reserve(items->size());
				for (const auto& [key, elementValue] : *items)
					container.Children.push_back(makeElement(elementValue, key, 0));
			}
			return container;
		}


const Schema::FieldSchema* FindScriptSchemaField(const Schema::TypeSchema& schema, const std::string& name){
			for (const Schema::FieldSchema& field : schema.Fields)
				if (field.Name == name)
					return &field;
			return nullptr;
		}


// ----------------------------------------------------------------------------
		//
		//
void AppendDeclarationSignature(std::string& out, const std::vector<ComponentPropertyModel::Declaration>& declarations, int depth){
			if (depth > 6)
				return;
			for (const ComponentPropertyModel::Declaration& declaration : declarations)
			{
				out += declaration.Name;
				out += '|';
				out += ComponentPropertyModel::KindName(declaration.Type);
				out += '|';
				out += ComponentPropertyModel::CollectionName(declaration.Collection);
				out += '|';
				out += ComponentPropertyModel::KindName(declaration.ElementKind);
				out += '|';
				out += ComponentPropertyModel::KindName(declaration.KeyKind);
				out += declaration.ReadOnly ? "|ro" : "";
				out += declaration.FieldsUnknown ? "|unknown" : "";
				out += '|';
				out += declaration.Doc;
				out += '|';
				out += FormatValueByVariant(declaration.Default);
				out += '{';
				AppendDeclarationSignature(out, declaration.Fields, depth + 1);
				out += '}';
			}
		}


std::string ScriptDeclarationSignature(const std::vector<ComponentPropertyModel::Declaration>& declarations){
			std::string out;
			AppendDeclarationSignature(out, declarations, 0);
			return out;
		}


std::string TruncateForPanel(const std::string& text, size_t limit ){
			const size_t newline = text.find('\n');
			std::string line = text.substr(0, newline == std::string::npos ? text.size() : newline);
			if (line.size() > limit)
				line = World::Utf8::TrimToBytes(line, limit) + "...";
			return line;
		}


std::string LowerAscii(std::string text){
			std::transform(text.begin(), text.end(), text.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
		}


bool ContainsInsensitive(const std::string& haystack, const std::string& needleLower){
			if (needleLower.empty())
				return true;
			return LowerAscii(haystack).find(needleLower) != std::string::npos;
		}


std::string CategoryKeyName(const std::string& category){
			std::string key = category;
			for (char& character : key)
				if (character == '/')
					character = '.';
			return key;
		}


std::string CategoryLabel(const std::string& category){
			if (category == "Network")
				return Wui::Tr("panel.network.identity.category", "Network");
			if (category.empty())
				return Wui::Tr("panel.properties.add.uncategorized", "Uncategorized");
			return Wui::Tr("schema.category." + CategoryKeyName(category), category);
		}


std::string ComponentDocLabel(const Schema::TypeSchema& schema){
			if (schema.Id.Name == "World::DeformableComponent")
				return Wui::Tr("panel.properties.deform.doc",
					"Select a box in mesh bind space and apply test pressure to its free face. Disabled by default.");
			if (schema.Id.Name == "World::NetworkIdentityComponent")
				return Wui::Tr("panel.network.identity.doc",
					"Replicate the saved entity's transform from the authority. Each peer must load the same entity UUID.");
			if (schema.Doc.empty())
				return std::string();
			return Wui::Tr("schema.component." + SchemaTypeKeyName(schema) + ".doc", schema.Doc);
		}


std::string FieldDocLabel(const Schema::TypeSchema& schema, const Schema::FieldSchema& field){
			if (field.Meta.Doc.empty())
				return std::string();
			return Wui::Tr(("schema.field." + SchemaTypeKeyName(schema) + "." + field.Name + ".doc").c_str(),
				field.Meta.Doc);
		}


std::string FormatColorHexText(const glm::vec4& color){
			const auto channel = [](float value)
			{
				return static_cast<int>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
			};
			char buffer[16] = {};
			std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X%02X",
				channel(color.r), channel(color.g), channel(color.b), channel(color.a));
			return buffer;
		}


bool MatchesComponentFilter(const Schema::TypeSchema& schema, const std::string& needleLower){
			if (needleLower.empty())
				return true;
			if (ContainsInsensitive(SchemaComponentLabel(schema).Text, needleLower))
				return true;
			if ((schema.Id.Name == "World::SelectionLayerComponent" && ContainsInsensitive("Selection Layer", needleLower))
				|| (schema.Id.Name == "World::PhysicsPaintSourceComponent" && ContainsInsensitive("Physics Paint Source", needleLower)))
				return true;
			if (ContainsInsensitive(schema.DisplayName, needleLower))
				return true;
			if (ContainsInsensitive(SchemaTypeKeyName(schema), needleLower))
				return true;
			for (const Schema::FieldSchema& field : schema.Fields)
			{
				if (ContainsInsensitive(field.Name, needleLower))
					return true;
				if (!field.Meta.DisplayName.empty() && ContainsInsensitive(field.Meta.DisplayName, needleLower))
					return true;
			}
			return false;
		}

}

PropertiesPanel::PropertiesPanel(PanelHost& host, const NetworkPlaySession* network)
	: m_Host(host), m_Network(network)
{
}


void PropertiesPanel::LoadState(){
		try
		{
			std::error_code existsError;
			if (!std::filesystem::exists(m_StatePath, existsError))
				return;
			std::ifstream stream(m_StatePath, std::ios::binary);
			if (!stream)
				return;
			const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
			std::string error;
			const auto parsed = Wui::JsonValue::Parse(text, &error);
			if (!parsed)
				return;
			if (const Wui::JsonValue* value = parsed->Find("recentComponents"))
			{
				m_RecentComponents.clear();
				for (const Wui::JsonValue& item : value->Array)
				{
					const std::string name = item.AsString("");
					if (name.empty())
						continue;
					m_RecentComponents.push_back(name);
					if (m_RecentComponents.size() >= kPickerRecentMax)
						break;
				}
			}
		}
		catch (const std::exception& error)
		{
			WLD_CORE_WARN("Failed to load properties panel state: {0}", error.what());
		}
	}


void PropertiesPanel::SaveState() const{
		try
		{
			const std::filesystem::path path(m_StatePath);
			std::error_code dirError;
			if (!path.parent_path().empty())
				std::filesystem::create_directories(path.parent_path(), dirError);
			Wui::JsonValue root;
			root.type = Wui::JsonValue::Type::Object;
			Wui::JsonValue recent;
			recent.type = Wui::JsonValue::Type::Array;
			for (const std::string& name : m_RecentComponents)
				recent.Array.push_back(Wui::JsonValue::MakeString(name));
			root.Object.push_back({ "recentComponents", std::move(recent) });
			std::ofstream stream(m_StatePath, std::ios::binary | std::ios::trunc);
			if (stream)
				stream << root.Dump();
		}
		catch (const std::exception& error)
		{
			WLD_CORE_WARN("Failed to save properties panel state: {0}", error.what());
		}
	}


void PropertiesPanel::TouchRecent(const std::string& shortName){
		if (shortName.empty())
			return;
		m_RecentComponents.erase(std::remove(m_RecentComponents.begin(), m_RecentComponents.end(), shortName),
			m_RecentComponents.end());
		m_RecentComponents.insert(m_RecentComponents.begin(), shortName);
		if (m_RecentComponents.size() > kPickerRecentMax)
			m_RecentComponents.resize(kPickerRecentMax);
		SaveState();
	}


void PropertiesPanel::OpenAddComponentPicker(Wui::WuiContext& ctx){
		m_AddSearch.clear();
		m_AddSearchLast.clear();
		m_AddHighlight = -1;
		m_AddListFocus = false;
		m_AddScroll = 0.0f;
		m_AddCategoryAll = true;
		m_AddCategoryFilter.clear();
		m_AddCategoryScroll = 0.0f;
		m_AddCategoryThumbDragging = false;
		m_AddCategoryThumbGrabOffset = 0.0f;
		m_AddOpenedFrame = ctx.Frame();
		m_AddOpen = true;
		const Wui::WuiId modalId = Wui::HashId("prop.add.modal");
		ctx.SetModal(modalId);
		m_Host.SetPanelModalOwner(ctx.PanelId().empty() ? Id() : ctx.PanelId());
		ctx.SetFocus(Wui::HashId("prop.add.search"));
		ctx.RecordOp("properties", "open-add-picker", "prop.add", "focus=search");
	}


void PropertiesPanel::CloseAddComponentPicker(Wui::WuiContext& ctx){
		m_AddOpen = false;
		ctx.ClearModal();
		m_Host.SetPanelModalOwner(std::string());
	}


// ----------------------------------------------------------------------------
void PropertiesPanel::OpenRemoveComponentConfirm(Wui::WuiContext& ctx, uint32_t componentId, const std::string& displayName){
		m_RemovePendingId = componentId;
		m_RemovePendingName = displayName;
		ctx.SetModal(Wui::HashId("prop.remove.modal"));
		m_Host.SetPanelModalOwner(ctx.PanelId().empty() ? Id() : ctx.PanelId());
		ctx.RecordOp("properties", "remove-component-ask", displayName, std::to_string(componentId));
	}


void PropertiesPanel::CloseRemoveComponentConfirm(Wui::WuiContext& ctx){
		m_RemovePendingId = 0;
		m_RemovePendingName.clear();
		ctx.ClearModal();
		m_Host.SetPanelModalOwner(std::string());
	}


void PropertiesPanel::DrawRemoveComponentConfirm(Wui::WuiContext& ctx, Entity entity){
		const Wui::WuiTheme& theme = m_Host.Theme();
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = Wui::HashId("prop.remove.modal");
		frameDesc.Title = Wui::Tr("panel.properties.remove_component", "Remove Component");
		frameDesc.Size = { 460.0f, 170.0f };
		Wui::WuiRect frame;
		bool escapePressed = false;
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, theme))
			return;

		Wui::Label(ctx, { frame.X + 16.0f, frame.Y + 50.0f },
			Wui::Tr("panel.properties.remove_confirm_body",
				"Remove this component from the selected entity? Its settings will be lost."),
			theme.Text, 13.0f);
		Wui::LabelWithTerm(ctx, { frame.X + 16.0f, frame.Y + 72.0f }, m_RemovePendingName, std::string(),
			theme.Warning, 13.0f, theme, frame.W - 32.0f);

		const Wui::ModalButtonDesc buttons[2] = {
			{ Wui::Tr("panel.properties.remove_cancel", "Cancel"), Wui::HashId("prop.remove.cancel"), true },
			{ Wui::Tr("panel.properties.remove_confirm", "Remove"), Wui::HashId("prop.remove.confirm"), true },
		};
		const int clicked = Wui::ModalButtons(ctx, frame, buttons, 2, theme);
		bool closeRequested = false;
		if (clicked == 1)
		{
			const uint32_t componentId = m_RemovePendingId;
			const std::string displayName = m_RemovePendingName;
			const entt::entity handle = entity;
			if (entity.IsValid() && entity.HasComponent(componentId))
			{
				const bool network = componentId == entt::type_id<NetworkIdentityComponent>().hash();
				const bool materialSlots = componentId == entt::type_id<MaterialSlotOverridesComponent>().hash();
				auto previousSlots = materialSlots ? GetMaterialSlots(entity) : MaterialSlotList{};
				NetworkIdentityComponent previous;
				if (network)
					previous = entity.GetComponent<NetworkIdentityComponent>();
				std::optional<DeformableComponent> deformation;
				if (componentId == entt::type_id<DeformableComponent>().hash() && entity.HasComponent<UUIDComponent>())
					deformation = entity.GetComponent<DeformableComponent>();
				if (entity.GetScene()->DeferStructuralChange([handle, componentId](Scene& target)
					{
						Entity removed(&target, handle);
						if (removed.IsValid() && removed.HasComponent(componentId))
							removed.RemoveComponent(componentId);
					}))
				{
					if (network && !entity.HasComponent(componentId))
						RecordNetworkChange(entity, &previous, nullptr);
					if (materialSlots && !entity.HasComponent(componentId))
						Editor::RecordSlotRemoval(m_Host, entity, std::move(previousSlots));
					if (deformation && !entity.HasComponent(componentId))
						m_Host.PushCommand(std::make_unique<DeformableAuthoring::Change>(
							entity, m_Host.GetActiveScene(), deformation, nullptr));
					m_Host.MarkDocumentDirty();
				}
				ctx.RecordOp("properties", "remove-component", displayName, std::to_string(componentId));
			}
			closeRequested = true;
		}
		else if (clicked == 0 || escapePressed)
			closeRequested = true;
		Wui::EndModalFrame(ctx);
		if (closeRequested && ctx.Modal() == frameDesc.Id)
			CloseRemoveComponentConfirm(ctx);
	}


// ----------------------------------------------------------------------------
	//
void PropertiesPanel::ApplyScriptCollectionReset(Wui::WuiContext& ctx, PropertyNode& container, bool luau, const std::vector<std::string>& path){
		if (m_ReadOnly || container.ReadOnly)
			return;
		if (luau)
		{
			const ComponentPropertyModel::Declaration* declaration = m_ScriptDeclarationsValid
				? ResolveDeclarationPath(m_ScriptDeclarations, path) : nullptr;
			if (declaration && !declaration->FieldsUnknown && !declaration->ReadOnly)
			{
				PropertyNode seed = container;
				seed.Children.clear();
				seed.ShapeFromScene = false;
				std::vector<PropertyNode> next { std::move(seed) };
				ComponentPropertyModel::SyncFromDeclarations(next, { *declaration });
				if (!next.empty() && next[0].Name == container.Name)
				{
					container = std::move(next[0]);
				}
				else
				{
					ResetScriptRowValues(container);
				}
			}
			else
			{
				ResetScriptRowValues(container);
			}
		}
		else
		{
			if (container.Collection == PropertyCollection::Array
				|| container.Collection == PropertyCollection::Map)
			{
				container.Children.clear();
				container.ShapeFromScene = false;
			}
			else
			{
				ResetScriptRowValues(container);
			}
		}

		m_Host.MarkDocumentDirty();
		RegisterPrefabOverrides(m_ScriptInspectingEntity,
			{ m_ScriptInspectingComponentName + "." + ScriptRowPathText(path) });
		ctx.RecordOp("properties", "script-collection-reset", ScriptRowPathText(path), "applied");
	}


// ----------------------------------------------------------------------------

void PropertiesPanel::ResetTargetState(Wui::WuiContext& ctx)
{
	// A confirmation belongs to the entity for which it was opened. In
	// particular, changing the selection must never retarget a removal.
	if (m_AddOpen) CloseAddComponentPicker(ctx);
	if (m_RemovePendingId) CloseRemoveComponentConfirm(ctx);
	if (m_PrefabActionPending != PrefabAction::None) ClosePrefabActionConfirm(ctx);
	m_NetworkDrag.reset();
	m_ScrollThumbDragging = false;
	m_PendingCollectionReset = nullptr;
	m_RevealSection.clear();
	m_RevealFrames = 0;
	m_SlotSelection = {};
	m_LuaReloadMessage.clear();
	ctx.ErasePersist(Wui::HashId("prop.scroll.state"));
}

void PropertiesPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& bounds, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		if (m_StatePath.empty())
		{
			const std::string suffix = ctx.PanelId().empty() || ctx.PanelId() == Id() ? std::string()
				: "-" + std::to_string(Wui::HashId(ctx.PanelId().c_str()));
			m_StatePath = std::string(WLD_LOCAL_DIR) + "wui-properties" + suffix + ".json";
			LoadState();
		}
		m_ReadOnly = host.IsReadOnlyMode();
		const auto active = host.GetActiveScene();
		const bool pinned = m_PinnedUuid != 0;
		Entity entity = pinned ? m_PinnedEntity : host.GetSelectedEntity();
		if (!active || !entity.IsValid() || entity.GetScene() != active.get() || active->IsPendingDestroy(entity))
			entity = {};
		uint64_t uuid = entity.IsValid() && entity.HasComponent<UUIDComponent>()
			? static_cast<uint64_t>(entity.GetComponent<UUIDComponent>().ID) : 0;
		if (pinned && uuid != m_PinnedUuid)
		{
			entity = {};
			uuid = 0;
		}
		if (entity != m_Target || uuid != m_TargetUuid || (m_ReadOnly && (m_AddOpen || m_RemovePendingId ||
			m_PrefabActionPending != PrefabAction::None)))
			ResetTargetState(ctx);
		m_Target = entity;
		m_TargetUuid = uuid;
		if (m_ReadOnly) m_NetworkDrag.reset();
		if (entity.IsValid())
		{
			const uint64_t handle = 1ull + static_cast<uint32_t>(entity);
			ctx.SetEditBinding(EditorShell::SceneEditKey(entity.GetScene()), uuid ? uuid : handle, handle);
		}

		Wui::WuiRect rect = bounds;
		if (pinned || entity.IsValid())
		{
			std::string name;
			if (entity.IsValid())
			{
				if (entity.HasComponent<TagComponent>())
					name = StringPool::Get().NameOf(entity.GetComponent<TagComponent>().Tag);
				if (name.empty()) name = "#" + std::to_string(static_cast<uint32_t>(entity));
				if (pinned) m_PinnedName = name;
			}
			else name = m_PinnedName;
			const float width = std::max(0.f, bounds.W - 16.f);
			const float buttonWidth = std::min(width, 80.f);
			const Wui::WuiRect button { bounds.X + 8.f + width - buttonWidth, bounds.Y + 4.f, buttonWidth, 24.f };
			const Wui::WuiRect label { bounds.X + 8.f, button.Y, std::max(0.f, width - buttonWidth - 8.f), button.H };
			const auto title = pinned ? Wui::Tr("panel.workspace_tools.pinned", "Pinned entity")
				: Wui::Tr("panel.workspace_tools.selected", "Selected entity");
			if (label.W > 0.f)
			{
				Wui::LiteralLabel(ctx, label, name, pinned ? theme.Accent : theme.Text, theme.FontSizeBody);
				RegisterNode(Wui::HashId("properties.target"), "text", label, title, name, entity.IsValid(),
					title + " · " + std::to_string(pinned ? m_PinnedUuid : uuid));
			}
			const auto action = pinned ? Wui::Tr("panel.workspace_tools.unpin", "Unpin")
				: Wui::Tr("panel.workspace_tools.pin", "Pin");
			const auto hint = pinned ? Wui::Tr("panel.workspace_tools.unpin.tip", "Follow the current selection again.")
				: uuid ? Wui::Tr("panel.workspace_tools.pin.tip", "Keep inspecting this entity when the selection changes.")
				: Wui::Tr("panel.workspace_tools.pin.unavailable", "This entity has no stable ID.");
			if (Wui::ButtonEx(ctx, Wui::HashId("properties.pin"), button, action, theme, pinned || uuid,
				pinned, hint))
			{
				m_PinnedEntity = pinned ? Entity{} : entity;
				m_PinnedUuid = pinned ? 0 : uuid;
				m_PinnedName = pinned ? std::string() : name;
				ctx.RecordOp("properties", pinned ? "unpin" : "pin", ctx.PanelId(), name);
			}
			rect.Y += 32.f;
			rect.H = std::max(0.f, rect.H - 32.f);
		}
		if (!entity.IsValid())
		{
			if (pinned)
			{
				Wui::EmptyState(ctx, rect, {},
					Wui::Tr("panel.workspace_tools.missing", "Pinned entity unavailable"),
					Wui::Tr("panel.workspace_tools.missing.tip", "The scene changed or the entity was removed. Unpin to follow the selection."),
					{}, 0, theme);
				return;
			}
			Wui::EmptyState(ctx, rect,
				Wui::Tr("panel.properties.no_entity_glyph", "\u2022"),
				Wui::Tr("panel.properties.no_entity_selected", "No entity selected"),
				Wui::Tr("panel.properties.no_entity_hint",
					"Select an entity in the hierarchy or the viewport to inspect its properties"),
				std::string(), 0, theme);
			return;
		}
		Scene* scene = entity.GetScene();
		Schema::SchemaRegistry& schemas = scene->GetContext().Schemas();
		if (m_ReadOnly)
		{
			if (std::getenv("WLD_TRACE_UI") && entity != m_LastReadOnlyTrace)
			{
				m_LastReadOnlyTrace = entity;
				WLD_CORE_INFO("[ui] properties resolved entity (read-only): handle={0} scene={1}",
					static_cast<uint32_t>(entity), static_cast<const void*>(scene));
			}
			Label(ctx, { rect.X + 8, rect.Y + 8 },
				Wui::Tr("panel.properties.readonly_notice",
					"Play/Simulate running: read-only (pause or exit to edit)"),
				theme.TextMuted, 13.0f);
		}

		const InstanceBarInfo instanceInfo = ResolveInstanceBar(host, entity);
		float instanceBarOffset = 0.0f;
		if (instanceInfo.InInstance)
		{
			const Wui::WuiRect barRect { rect.X + 6.0f,
				rect.Y + (m_ReadOnly ? 30.0f : 8.0f),
				std::max(0.0f, rect.W - 12.0f), 0.0f };
			const InstanceBarLayout layout = LayoutInstanceBar(ctx, barRect, instanceInfo);
			DrawInstanceBar(ctx, host, { barRect.X, barRect.Y, barRect.W, layout.Height }, instanceInfo, layout);
			if (!entity.IsValid() || entity.GetScene() != host.GetActiveScene().get()) return;
			instanceBarOffset = layout.Height + 8.0f;
		}
		const float contentTop = kContentTop + instanceBarOffset;

		const Wui::WuiRect addButton { rect.X + 8,
			rect.Y + (m_ReadOnly ? 30.0f : 8.0f) + instanceBarOffset, std::clamp(rect.W - 16.f, 0.f, 140.f), 24 };
		if (!m_ReadOnly && Button(ctx, Wui::HashId("prop.add"), addButton,
			Wui::Tr("panel.properties.add_component", "Add Component"), theme))
			OpenAddComponentPicker(ctx);
		if (!m_ReadOnly && m_AddOpen)
			DrawAddComponentPicker(ctx, entity, scene, schemas);
		if (m_RemovePendingId != 0)
			DrawRemoveComponentConfirm(ctx, entity);
		if (m_PrefabActionPending != PrefabAction::None)
			DrawPrefabActionConfirm(ctx);
		if (!entity.IsValid() || entity.GetScene() != host.GetActiveScene().get()) return;

		auto& revealDeformation = DeformationRevealForWindow(ctx);
		if (revealDeformation == entity && entity.HasComponent<DeformableComponent>())
		{
			m_RevealSection = "DeformableComponent";
			m_RevealFrames = kPickerRevealFrames;
			ctx.Persist<bool>(Wui::HashId("prop.open.DeformableComponent"), true) = true;
			revealDeformation = {};
		}

		std::vector<const Schema::TypeSchema*> componentSchemas;
		for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
		{
			if (!schema || !schema->Storage || !entity.HasComponent(schema->Storage->ComponentId))
				continue;
			componentSchemas.push_back(schema);
		}

		std::vector<std::string> schemaNames;
		for (const Schema::TypeSchema* schema : componentSchemas)
			schemaNames.push_back(schema->DisplayName);
		if (schemaNames != m_LastSchemaNames)
		{
			m_LastSchemaNames = std::move(schemaNames);
			m_Sections.clear();
			for (const Schema::TypeSchema* schema : componentSchemas)
			{
				const bool defaultOpen = schema->DisplayName == "BiomePCGComponent" || schema->DisplayName == "FoliageInteractionComponent"
					|| schema->Id.Name == "World::DeformableComponent"
					|| schema->Id.Name == "World::NetworkIdentityComponent"
					|| schema->Id.Name == "World::ClothComponent" || schema->Id.Name == "World::ClothInteractionComponent"
					|| schema->Id.Name == "World::ClothDamageComponent"
					|| ScriptComponentRegistry::IsScriptComponent(*schema);
				m_Sections.push_back({ schema->DisplayName, defaultOpen, 0.0f });
			}
		}

// ----------------------------------------------------------------------------
		const float viewportHeight = std::max(0.0f, rect.H - contentTop - 4.0f);
		float contentHeight = 0.0f;
		float revealTargetY = -1.0f;
		float sectionTop = 0.0f;
		for (size_t i = 0; i < m_Sections.size(); ++i)
		{
			if (i >= componentSchemas.size())
				break;
			const Schema::TypeSchema* schema = componentSchemas[i];
			const bool defaultOpen = schema->DisplayName == "BiomePCGComponent" || schema->DisplayName == "FoliageInteractionComponent"
				|| schema->Id.Name == "World::DeformableComponent"
				|| schema->Id.Name == "World::NetworkIdentityComponent"
				|| schema->Id.Name == "World::ClothComponent" || schema->Id.Name == "World::ClothInteractionComponent"
				|| schema->Id.Name == "World::ClothDamageComponent";
			bool& open = ctx.Persist<bool>(Wui::HashId(("prop.open." + schema->DisplayName).c_str()), defaultOpen);
			m_Sections[i].Open = open;
			if (!m_RevealSection.empty() && m_Sections[i].Title == m_RevealSection)
				revealTargetY = sectionTop;
			contentHeight += kSectionHeader + (open ? m_Sections[i].ContentHeight : 0.0f) + kSectionGap;
			sectionTop += kSectionHeader + (open ? m_Sections[i].ContentHeight : 0.0f) + kSectionGap;
		}

		//
		if (contentHeight > viewportHeight)
		{
			const float viewportBottom = rect.Y + contentTop + viewportHeight;
			const float panelOverflow = std::max(0.0f, viewportBottom - ctx.ViewportSize().y);
			contentHeight += kRowHeight + panelOverflow;
		}

		const Wui::WuiRect scrollViewport { rect.X + 6, rect.Y + contentTop, rect.W - 12 - kScrollbarWidth, viewportHeight };
		const Wui::WuiRect visibleContent { scrollViewport.X, scrollViewport.Y, scrollViewport.W, viewportHeight };
		const float maxScroll = std::max(0.0f, contentHeight - viewportHeight);
		ScrollState& scroll = ctx.Persist<ScrollState>(Wui::HashId("prop.scroll.state"), {});
		const uint32_t entityHandle = static_cast<uint32_t>(static_cast<entt::entity>(entity));
		if (scroll.Handle != entityHandle)
		{
			scroll.Handle = entityHandle;
			scroll.Offset = 0.0f;
		}
		if (ctx.IsHovered(scrollViewport) && ctx.Input().Wheel != 0.0f)
			scroll.Offset -= ctx.Input().Wheel * 40.0f;
		scroll.Offset = std::clamp(scroll.Offset, 0.0f, maxScroll);

// ----------------------------------------------------------------------------
		if (!m_RevealSection.empty())
		{
			if (revealTargetY >= 0.0f)
				scroll.Offset = std::clamp(revealTargetY, 0.0f, maxScroll);
			if (revealTargetY < 0.0f || --m_RevealFrames <= 0)
			{
				m_RevealSection.clear();
				m_RevealFrames = 0;
			}
		}

		const Wui::WuiRect contentRect { rect.X + 6, rect.Y + contentTop - scroll.Offset,
			rect.W - 12 - kScrollbarWidth, contentHeight };
		float sectionY = 0.0f;
		{
			Wui::ClipScope sectionScrollClip(ctx, scrollViewport);
			for (size_t i = 0; i < m_Sections.size(); ++i)
			{
				if (i >= componentSchemas.size())
					break;
				const Schema::TypeSchema* schema = componentSchemas[i];
				SectionEntry& section = m_Sections[i];
				if (section.Title != schema->DisplayName)
					break;
				const bool defaultOpen = schema->DisplayName == "BiomePCGComponent" || schema->DisplayName == "FoliageInteractionComponent"
					|| schema->Id.Name == "World::DeformableComponent"
					|| schema->Id.Name == "World::NetworkIdentityComponent"
					|| schema->Id.Name == "World::ClothComponent" || schema->Id.Name == "World::ClothInteractionComponent"
					|| schema->Id.Name == "World::ClothDamageComponent"
					|| ScriptComponentRegistry::IsScriptComponent(*schema);
				bool& open = ctx.Persist<bool>(Wui::HashId(("prop.open." + schema->DisplayName).c_str()), defaultOpen);

				const float rowY = contentRect.Y + sectionY;
				const Wui::WuiRect header { contentRect.X, rowY, contentRect.W, kSectionHeader };
				const std::string headerId = "properties.section." + section.Title;
				std::string blockedReason;
				const bool core = schema->Core;
				const bool canRemove = !m_ReadOnly && !core
					&& entity.CanRemoveComponent(schema->Storage->ComponentId, &blockedReason);
				if (core)
					blockedReason = Wui::Tr("panel.properties.remove.core",
						"Core components cannot be removed");
				else if (m_ReadOnly)
					blockedReason = Wui::Tr("panel.properties.remove.readonly",
						"Read-only while Play/Simulate is running");
				const std::string removeHint = canRemove
					? Wui::Tr("panel.properties.remove.tooltip", "Remove this component")
					: blockedReason;
				const Wui::LocalizedLabel sectionLabel = SchemaComponentLabel(*schema);
				Wui::PropertyGroupHeaderDesc sectionHead;
				sectionHead.Label = sectionLabel.Text;
				sectionHead.Term = sectionLabel.Term;
				sectionHead.Tooltip = ComponentDocLabel(*schema);
				sectionHead.A11yLabel = TermText(sectionLabel);
				sectionHead.Open = open;
				sectionHead.ShowRemove = true;
				sectionHead.RemoveEnabled = canRemove;
				sectionHead.RemoveId = Wui::HashId(("properties.section.remove." + section.Title).c_str());
				sectionHead.RemoveLabel = Wui::Tr("panel.properties.remove_component", "Remove Component");
				sectionHead.RemoveTooltip = removeHint;
				const Wui::PropertyGroupHeaderResult sectionHeader =
					Wui::PropertyGroupHeader(ctx, Wui::HashId(headerId.c_str()), header, sectionHead, theme);
				if (sectionHeader.Toggled)
				{
					open = !open;
					section.Open = open;
					ctx.RecordOp("properties", "toggle-section", section.Title, open ? "open" : "closed");
				}
				if (sectionHeader.RemoveClicked)
					OpenRemoveComponentConfirm(ctx, schema->Storage->ComponentId, schema->DisplayName);

				const Wui::WuiRect inner { contentRect.X + 10, rowY + kSectionHeader, contentRect.W - 10, 0 };
				if (open)
				{
					const float measured = DrawComponentInspector(ctx, inner, entity, *schema, visibleContent);
					section.ContentHeight = measured + 4.0f;
					sectionY += kSectionHeader + section.ContentHeight + kSectionGap;
				}
				else
				{
					sectionY += kSectionHeader + kSectionGap;
				}
			}
		}

// ----------------------------------------------------------------------------
		if (viewportHeight >= kSectionHeader * 3.0f)
		{
			const Wui::WuiRect track { rect.X + rect.W - kScrollbarWidth - 2, scrollViewport.Y, kScrollbarWidth, viewportHeight };
			const float trackInner = std::max(0.0f, track.H - kSectionHeader * 2.0f);
			const float thumbLength = contentHeight > viewportHeight
				? std::clamp(viewportHeight * viewportHeight / std::max(viewportHeight, contentHeight), 24.0f, trackInner)
				: trackInner;
			const float thumbTravel = std::max(0.0f, trackInner - thumbLength);
			const float fraction = maxScroll > 0.0f ? scroll.Offset / maxScroll : 0.0f;
			const Wui::WuiRect upButton { track.X, track.Y, track.W, kSectionHeader };
			const Wui::WuiRect downButton { track.X, track.Y + track.H - kSectionHeader, track.W, kSectionHeader };
			const Wui::WuiRect thumb { track.X, track.Y + kSectionHeader + thumbTravel * fraction, track.W, thumbLength };

			Wui::PanelBackground(ctx, track, theme.PanelHeader, 2.0f);
			Wui::PanelBackground(ctx, upButton, ctx.IsHovered(upButton) ? theme.ButtonHover : theme.ButtonBg, 2.0f);
			Wui::PanelBackground(ctx, downButton, ctx.IsHovered(downButton) ? theme.ButtonHover : theme.ButtonBg, 2.0f);
			Wui::PanelBackground(ctx, thumb, theme.Accent, 2.0f);
			Wui::Label(ctx, { upButton.X + 1, upButton.Y + 4 }, "^", theme.Text, 13.0f);
			Wui::Label(ctx, { downButton.X + 1, downButton.Y + 4 }, "v", theme.Text, 13.0f);

			const bool canScrollUp = scroll.Offset > kScrollEpsilon;
			const bool canScrollDown = scroll.Offset < maxScroll - kScrollEpsilon;
			const std::string upId = PropPath("properties", "scroll.up");
			const std::string downId = PropPath("properties", "scroll.down");
			RegisterNode(Wui::HashId(upId.c_str()), "button", upButton, upId,
				canScrollUp ? "enabled" : "top", canScrollUp);
			RegisterNode(Wui::HashId(downId.c_str()), "button", downButton, downId,
				canScrollDown ? "enabled" : "bottom", canScrollDown);
			if (ctx.RouteActionTarget(Wui::HashId(upId.c_str()), upButton, "button", canScrollUp).Activated)
				scroll.Offset = std::max(0.0f, scroll.Offset - (viewportHeight - kRowHeight));
			if (ctx.RouteActionTarget(Wui::HashId(downId.c_str()), downButton, "button", canScrollDown).Activated)
				scroll.Offset = std::min(maxScroll, scroll.Offset + (viewportHeight - kRowHeight));

			const auto thumbId = Wui::HashId("properties.scroll.thumb");
			const auto drag = ctx.RouteDragTarget(thumbId, thumb, "scrollbar");
			RegisterNode(thumbId, "scrollbar", thumb, Wui::Tr("panel.properties.add.scroll", "Scroll"),
				std::to_string(static_cast<int>(fraction * 100)) + "%", true);
			if (drag.Pressed)
			{
				m_ScrollThumbDragging = true;
				m_ScrollThumbGrabOffset = drag.PressPosition.y - thumb.Y;
			}
			if (m_ScrollThumbDragging)
			{
				if (drag.Held)
				{
					const float travel = std::max(0.0f, thumbTravel);
					if (travel > 0.0f)
					{
						const float local = ctx.Input().MousePos.y - track.Y - kSectionHeader - m_ScrollThumbGrabOffset;
						scroll.Offset = std::clamp(local / travel, 0.0f, 1.0f) * maxScroll;
					}
				}
				else
					m_ScrollThumbDragging = false;
			}
		}

// ----------------------------------------------------------------------------
		if (!m_ReadOnly && !ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().BlocksShortcuts()
			&& ctx.Input().Ctrl && ctx.Input().Shift
			&& !ctx.Modal() && !ctx.HasOpenPopup() && ctx.KeyboardPanel() == ctx.BindingScope()
			&& ctx.WasKeyTriggered(KeyCodes::A))
			OpenAddComponentPicker(ctx);
	}

}

