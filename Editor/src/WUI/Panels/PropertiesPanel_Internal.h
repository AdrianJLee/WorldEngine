#include "wldpch.h"
#include "WUI/Panels/PropertiesPanel.h"
#include "WUI/Common/EditorAssetCatalog.h"

#include "App/EditorLayer.h"

#include "World/Core/KeyCodes.h"
#include "World/Asset/ScriptArtifact.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Script/Runtime/ComponentPropertyModel.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiModal.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <utility>

namespace World
{
namespace PropertiesPanelDetail {}
using namespace PropertiesPanelDetail;
	namespace PropertiesPanelDetail
	{
		constexpr float kContentTop = 40.0f;
		constexpr float kSectionHeader = 24.0f;
		constexpr float kSectionGap = 4.0f;
		const float kRowHeight = Wui::PropertyRowHeight();
		constexpr float kScrollbarWidth = 10.0f;
		constexpr float kScrollEpsilon = 0.5f;

		constexpr float kVecFieldNarrowWidth = 180.0f;
		const float kVecFieldSlotHeight = Wui::PropertyRowHeight();

		const float kCollectionActionWidth = Wui::CollectionActionColumnWidth();
int VecFieldLayout(float controlWidth);

int VecFieldRows(int layout, int components);

float VecFieldHeight(int layout, int components);

void RegisterNode(Wui::WuiId id, const char* kind, const Wui::WuiRect& rect, const std::string& label, const std::string& value, bool enabled = true, const std::string& tooltip = std::string(), bool focused = false);

std::string FormatFloatText(float value, int decimals = 3);

int StepDecimals(bool hasStep, float step);

void DrawScriptIntControl(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, int64_t& raw, int64_t lo, int64_t hi, const Schema::FieldMetadata& meta, const Wui::WuiTheme& theme);


const std::filesystem::path& CachedContentRoot();

bool PrefabSourceExists(const std::string& path);

std::string FormatValueByVariant(const Schema::Value& value);

std::string EnumNameOf(const Schema::EnumSchema& schema, int64_t raw);

int64_t EnumRawOf(const Schema::EnumSchema& schema, const Schema::Value& value);


		std::string ScriptLeafTypeText(Schema::Kind kind);
std::string FormatReadOnlyValue(const Schema::FieldSchema& field, const Schema::Value& value);

std::string PropPath(const std::string& typeName, const std::string& fieldName);

std::string SchemaTypeKeyName(const Schema::TypeSchema& schema);

std::string HumanizeIdentifier(const std::string& name);

std::string TermText(const Wui::LocalizedLabel& label);

Wui::LocalizedLabel SchemaComponentLabel(const Schema::TypeSchema& schema);

Wui::LocalizedLabel SchemaFieldLabel(const Schema::FieldSchema& field);

Wui::LocalizedLabel SchemaFieldLabel(const Schema::TypeSchema& schema, const std::string& fieldName);

std::string CameraProjectionLabel(const std::string& enumName);

Wui::WuiRect ComponentRect(const Wui::WuiRect& rect, int index, float height);

float DrawVec3Row(Wui::WuiContext& ctx, const std::string& baseId, float x, float y, float width, const Wui::LocalizedLabel& label, glm::vec3& value, const Wui::WuiTheme& theme, bool& changed);

bool DrawFloatRow(Wui::WuiContext& ctx, const std::string& idText, const Wui::WuiRect& row, const Wui::LocalizedLabel& label, float& value, float lo, float hi, const Wui::WuiTheme& theme, bool reachable);

void DrawReadOnlyRow(Wui::WuiContext& ctx, const std::string& idText, const Wui::WuiRect& row, const Wui::LocalizedLabel& label, const std::string& value, const Wui::WuiTheme& theme);

Schema::Value DefaultPropertyValue(Schema::Kind kind);

bool PropertyNodeValueMatchesType(const PropertyNode& property);

Schema::Value PropertyNodeDisplayValue(const PropertyNode& property);

Schema::Value PropertyNodeDisplayValueForRow(const PropertyNode& property);

std::string ScriptLeafTypeText(Schema::Kind kind);

std::string PropertyNodeTypeText(const PropertyNode& property);

bool PropertyNodeExpandable(const PropertyNode& property);

std::string ScriptFieldTypeText(const Schema::FieldSchema& field);


		//
		constexpr size_t kScriptTableMaxChildren = 64;
		constexpr size_t kScriptTableMaxNodes = 256;
		constexpr size_t kScriptTableMaxDepth = 4;
		constexpr size_t kScriptTableNoNode = static_cast<size_t>(-1);

		struct ScriptTableChildAccessors
		{
			Schema::Value (*Get)(const void*) = nullptr;
			void (*Set)(void*, const Schema::Value&) = nullptr;
			void* (*GetPtr)(void*) = nullptr;
			const void* (*GetPtrConst)(const void*) = nullptr;
		};

		struct ScriptTableSchemaArena
		{
			std::array<Schema::TypeSchema, kScriptTableMaxNodes> Nodes;
			std::array<PropertyCollection, kScriptTableMaxNodes> Collections {};
			std::array<const PropertyNode*, kScriptTableMaxNodes> Owners {};
			size_t Used = 0;
		};
ScriptTableSchemaArena& ScriptTableArena();


		template <size_t Index>
		Schema::Value ScriptTableChildGet(const void* instance)
		{
			const auto* parent = static_cast<const PropertyNode*>(instance);
			if (!parent || Index >= parent->Children.size())
				return Schema::Value();
			return PropertyNodeDisplayValueForRow(parent->Children[Index]);
		}

		template <size_t Index>
		void ScriptTableChildSet(void* instance, const Schema::Value& edited)
		{
			auto* parent = static_cast<PropertyNode*>(instance);
			if (!parent || Index >= parent->Children.size())
				return;
			PropertyNode& child = parent->Children[Index];
			child.Value = std::holds_alternative<std::monostate>(edited) ? child.Default : edited;
		}

		template <size_t Index>
		void* ScriptTableChildPtr(void* instance)
		{
			auto* parent = static_cast<PropertyNode*>(instance);
			return (parent && Index < parent->Children.size())
				? static_cast<void*>(&parent->Children[Index]) : nullptr;
		}

		template <size_t Index>
		const void* ScriptTableChildPtrConst(const void* instance)
		{
			const auto* parent = static_cast<const PropertyNode*>(instance);
			return (parent && Index < parent->Children.size())
				? static_cast<const void*>(&parent->Children[Index]) : nullptr;
		}

		template <size_t Node>
		const Schema::TypeSchema* ScriptTableNode()
		{
			ScriptTableSchemaArena& arena = ScriptTableArena();
			return Node < arena.Used ? &arena.Nodes[Node] : nullptr;
		}

		template <size_t... Index>
		constexpr std::array<ScriptTableChildAccessors, sizeof...(Index)> MakeScriptTableChildAccessors(
			std::index_sequence<Index...>)
		{
			return { ScriptTableChildAccessors { &ScriptTableChildGet<Index>, &ScriptTableChildSet<Index>,
				&ScriptTableChildPtr<Index>, &ScriptTableChildPtrConst<Index> }... };
		}

		template <size_t... Node>
		constexpr std::array<const Schema::TypeSchema* (*)(), sizeof...(Node)> MakeScriptTableNodeTable(
			std::index_sequence<Node...>)
		{
			return { &ScriptTableNode<Node>... };
		}

		const auto kScriptTableChildAccessors =
			MakeScriptTableChildAccessors(std::make_index_sequence<kScriptTableMaxChildren> {});
		const auto kScriptTableNodeTable =
			MakeScriptTableNodeTable(std::make_index_sequence<kScriptTableMaxNodes> {});

		//
		constexpr size_t kScriptEnumMax = 32;

		struct ScriptEnumArena
		{
			std::array<Schema::EnumSchema, kScriptEnumMax> Enums {};
			size_t Used = 0;
		};
ScriptEnumArena& ScriptEnumArenaStore();


		template <size_t Index>
		const Schema::EnumSchema* ScriptEnumNode()
		{
			ScriptEnumArena& arena = ScriptEnumArenaStore();
			return Index < arena.Used ? &arena.Enums[Index] : nullptr;
		}

		template <size_t... Index>
		constexpr std::array<const Schema::EnumSchema* (*)(), sizeof...(Index)> MakeScriptEnumTable(
			std::index_sequence<Index...>)
		{
			return { &ScriptEnumNode<Index>... };
		}

		const auto kScriptEnumTable = MakeScriptEnumTable(std::make_index_sequence<kScriptEnumMax> {});
void ResetScriptRowArenas();


		using ScriptEnumGetter = const Schema::EnumSchema* (*)();
ScriptEnumGetter ScriptEnumAccessorFor(const Schema::SchemaRegistry& schemas, const std::string& enumName);

PropertyCollection ScriptTableCollectionOf(const Schema::TypeSchema* node);

const PropertyNode* ScriptTableNodeOwner(const Schema::TypeSchema* node);

const PropertyNode* ScriptRowModel(const Schema::TypeSchema& node, const void* instance, size_t fieldIndex, bool scriptRows);

bool ScriptLeafRowModified(const PropertyNode& row);

const ComponentPropertyModel::Declaration* FindDeclarationField( const ComponentPropertyModel::Declaration& parent, const std::string& name);

bool ScriptRowModified(const PropertyNode& row, const ComponentPropertyModel::Declaration* declaration);

Schema::Value CollectionElementLeafSeed(const Schema::FieldSchema& field);

void AppendCollectionElementFields(std::vector<PropertyNode>& out, const Schema::TypeSchema& type, int depth);


		//
		void HydratePlainStructElement(PropertyNode& element, const Schema::SchemaRegistry* schemas);
		void HydrateStructElementChildren(PropertyNode& row, const Schema::TypeSchema& nested,
			const Schema::Value& value, int depth, const Schema::SchemaRegistry* schemas);
PropertyNode MakeCollectionElement(const PropertyNode& container, const Schema::SchemaRegistry* schemas, bool plainRows);

bool CollectionKeyTaken(const PropertyNode& container, const std::string& key);

void RenumberArrayChildren(PropertyNode& container);

PropertyNode* ResolveScriptRowPath(std::vector<PropertyNode>& properties, const std::vector<std::string>& path, size_t index = 0);

const ComponentPropertyModel::Declaration* ResolveDeclarationPath( const std::vector<ComponentPropertyModel::Declaration>& declarations, const std::vector<std::string>& path, size_t index = 0);

void ResetScriptRowValues(PropertyNode& row);

std::string ScriptRowPathText(const std::vector<std::string>& path);

std::string ScriptCollectionHeadResetLabel(PropertyCollection collection);

const char* ScriptCollectionHeadResetDoc();

const char* ScriptItemResetDoc();

void* ScriptTableIdentityPtr(void* instance);

const void* ScriptTableIdentityPtrConst(const void* instance);

size_t BuildScriptTableSchema(const PropertyNode& property, const std::string& idPath, size_t depth, const Schema::SchemaRegistry* schemas, const Schema::FieldSchema* declared = nullptr);

Schema::FieldSchema MakeScriptTableField(const PropertyNode& property, const std::string& idPath, const Schema::SchemaRegistry* schemas, const Schema::FieldSchema* declared = nullptr);


		//
		constexpr int kPlainContainerMaxDepth = 4;
const Schema::TypeSchema* FindNamedStructSchema(const Schema::SchemaRegistry* schemas, const std::string& typeName);

void HydratePlainStructElement(PropertyNode& element, const Schema::SchemaRegistry* schemas);

void CapturePlainRowDefaults(PropertyNode& row);

void HydrateStructElementChildren(PropertyNode& row, const Schema::TypeSchema& nested, const Schema::Value& value, int depth, const Schema::SchemaRegistry* schemas);

PropertyNode HydratePlainContainer(const Schema::FieldSchema& field, const Schema::Value& value, const Schema::SchemaRegistry* schemas);

const Schema::FieldSchema* FindScriptSchemaField(const Schema::TypeSchema& schema, const std::string& name);

void AppendDeclarationSignature(std::string& out, const std::vector<ComponentPropertyModel::Declaration>& declarations, int depth);

std::string ScriptDeclarationSignature(const std::vector<ComponentPropertyModel::Declaration>& declarations);

std::string TruncateForPanel(const std::string& text, size_t limit = 72);


		struct SchemaTextState
		{
			std::string Buffer;
			bool Editing = false;
			Wui::WuiContext::EditBinding Binding {};

			bool Bind(const Wui::WuiContext& ctx)
			{
				if (Binding == ctx.CurrentEditBinding()) return false;
				Binding = ctx.CurrentEditBinding();
				Buffer.clear();
				Editing = false;
				return true;
			}
		};

		constexpr float kPickerWidth = 320.0f;
		constexpr float kPickerMaxHeight = 420.0f;
		constexpr float kPickerSearchRow = 30.0f;
		constexpr float kPickerGroupHeader = 20.0f;
		constexpr float kPickerRow = 40.0f;
		constexpr float kPickerPad = 4.0f;
		constexpr size_t kPickerRecentMax = 5;
		constexpr int kPickerRevealFrames = 5;
		constexpr float kPickerCategoryRow = 22.0f;
		constexpr float kPickerCategoryScrollbarWidth = 6.0f;

		struct PickerRow
		{
			bool Header = false;
			std::string Text;
			std::string Term;
			std::string Doc;
			std::string Category;
			std::string NodeId;
			const Schema::TypeSchema* Schema = nullptr;
		};
std::string LowerAscii(std::string text);

bool ContainsInsensitive(const std::string& haystack, const std::string& needleLower);

std::string CategoryKeyName(const std::string& category);

std::string CategoryLabel(const std::string& category);

std::string ComponentDocLabel(const Schema::TypeSchema& schema);

std::string FieldDocLabel(const Schema::TypeSchema& schema, const Schema::FieldSchema& field);

std::string FormatColorHexText(const glm::vec4& color);

bool MatchesComponentFilter(const Schema::TypeSchema& schema, const std::string& needleLower);

	}
}
