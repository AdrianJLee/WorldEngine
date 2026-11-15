#include "wldpch.h"

#include "World/Script/Runtime/ComponentPropertyModel.h"

#include <algorithm>
#include <unordered_map>

namespace World
{
	namespace ComponentPropertyModel
	{
		const char* KindName(Schema::Kind kind)
		{
			switch (kind)
			{
				case Schema::Kind::Bool: return "Bool";
				case Schema::Kind::Int8: return "Int8";
				case Schema::Kind::Int16: return "Int16";
				case Schema::Kind::Int32: return "Int32";
				case Schema::Kind::Int64: return "Int64";
				case Schema::Kind::UInt8: return "UInt8";
				case Schema::Kind::UInt16: return "UInt16";
				case Schema::Kind::UInt32: return "UInt32";
				case Schema::Kind::UInt64: return "UInt64";
				case Schema::Kind::Float: return "Float";
				case Schema::Kind::Double: return "Double";
				case Schema::Kind::Vec2: return "Vec2";
				case Schema::Kind::Vec3: return "Vec3";
				case Schema::Kind::Vec4: return "Vec4";
				case Schema::Kind::IVec2: return "IVec2";
				case Schema::Kind::IVec3: return "IVec3";
				case Schema::Kind::IVec4: return "IVec4";
				case Schema::Kind::UVec2: return "UVec2";
				case Schema::Kind::UVec3: return "UVec3";
				case Schema::Kind::UVec4: return "UVec4";
				case Schema::Kind::Quat: return "Quat";
				case Schema::Kind::Mat3: return "Mat3";
				case Schema::Kind::Mat4: return "Mat4";
				case Schema::Kind::Enum: return "Enum";
				case Schema::Kind::Asset: return "Asset";
				case Schema::Kind::Name: return "Name";
				case Schema::Kind::Text: return "Text";
				case Schema::Kind::Object: return "Object";
				case Schema::Kind::String: return "String";
				case Schema::Kind::None:
				default: return "None";
			}
		}

		Schema::Kind KindFromName(const std::string& name)
		{
			if (name == "Bool") return Schema::Kind::Bool;
			if (name == "Int8") return Schema::Kind::Int8;
			if (name == "Int16") return Schema::Kind::Int16;
			if (name == "Int32") return Schema::Kind::Int32;
			if (name == "Int64") return Schema::Kind::Int64;
			if (name == "UInt8") return Schema::Kind::UInt8;
			if (name == "UInt16") return Schema::Kind::UInt16;
			if (name == "UInt32") return Schema::Kind::UInt32;
			if (name == "UInt64") return Schema::Kind::UInt64;
			if (name == "Float") return Schema::Kind::Float;
			if (name == "Double") return Schema::Kind::Double;
			if (name == "Vec2") return Schema::Kind::Vec2;
			if (name == "Vec3") return Schema::Kind::Vec3;
			if (name == "Vec4") return Schema::Kind::Vec4;
			if (name == "IVec2") return Schema::Kind::IVec2;
			if (name == "IVec3") return Schema::Kind::IVec3;
			if (name == "IVec4") return Schema::Kind::IVec4;
			if (name == "UVec2") return Schema::Kind::UVec2;
			if (name == "UVec3") return Schema::Kind::UVec3;
			if (name == "UVec4") return Schema::Kind::UVec4;
			if (name == "Quat") return Schema::Kind::Quat;
			if (name == "Mat3") return Schema::Kind::Mat3;
			if (name == "Mat4") return Schema::Kind::Mat4;
			if (name == "Enum") return Schema::Kind::Enum;
			if (name == "Asset") return Schema::Kind::Asset;
			if (name == "Name") return Schema::Kind::Name;
			if (name == "Text") return Schema::Kind::Text;
			if (name == "Object") return Schema::Kind::Object;
			if (name == "String") return Schema::Kind::String;
			return Schema::Kind::None;
		}

		bool IsPropertyKind(Schema::Kind kind)
		{
			switch (kind)
			{
				case Schema::Kind::Bool:
				case Schema::Kind::Int8:
				case Schema::Kind::Int16:
				case Schema::Kind::Int32:
				case Schema::Kind::Int64:
				case Schema::Kind::UInt8:
				case Schema::Kind::UInt16:
				case Schema::Kind::UInt32:
				case Schema::Kind::UInt64:
				case Schema::Kind::Float:
				case Schema::Kind::Double:
				case Schema::Kind::Vec2:
				case Schema::Kind::Vec3:
				case Schema::Kind::Vec4:
				case Schema::Kind::Object:
				case Schema::Kind::String:
				case Schema::Kind::Name:
				case Schema::Kind::Text:
				case Schema::Kind::Enum:
				case Schema::Kind::Asset:
					return true;
				default:
					return false;
			}
		}

		bool IsSummaryKind(Schema::Kind kind)
		{
			switch (kind)
			{
				case Schema::Kind::IVec2:
				case Schema::Kind::IVec3:
				case Schema::Kind::IVec4:
				case Schema::Kind::UVec2:
				case Schema::Kind::UVec3:
				case Schema::Kind::UVec4:
				case Schema::Kind::Quat:
				case Schema::Kind::Mat3:
				case Schema::Kind::Mat4:
					return true;
				default:
					return false;
			}
		}

		const char* CollectionName(PropertyCollection collection)
		{
			switch (collection)
			{
				case PropertyCollection::Struct: return "Struct";
				case PropertyCollection::Array: return "Array";
				case PropertyCollection::Map: return "Map";
				case PropertyCollection::None:
				default: return "None";
			}
		}

		namespace
		{
			constexpr int kMaxObjectDepth = 4;
			constexpr size_t kMaxObjectFields = 64;

			bool SameShape(const PropertyNode& property, const Declaration& declaration)
			{
				if (property.Type != declaration.Type)
					return false;
				if (property.Collection != declaration.Collection)
					return false;
				if (declaration.Collection == PropertyCollection::Array)
					return property.ElementKind == declaration.ElementKind;
				if (declaration.Collection == PropertyCollection::Map)
					return property.KeyKind == declaration.KeyKind &&
						property.ElementKind == declaration.ElementKind;
				return true;
			}

			bool ValueIsUnsetOrDefault(const Schema::Value& value, const Schema::Value& declaredDefault)
			{
				if (std::holds_alternative<std::monostate>(value))
					return true;
				if (std::holds_alternative<std::monostate>(declaredDefault))
					return false;
				return ValuesEqual(value, declaredDefault);
			}

			void ApplyInto(std::vector<PropertyNode>& out, const std::vector<Declaration>& declarations,
				const std::vector<PropertyNode>& previous, int depth);
			void AdoptSceneRows(std::vector<PropertyNode>& out,
				const std::vector<PropertyNode>& sceneRows,
				const std::vector<Declaration>& declaredRows, int depth);

			void ApplyLeafInto(PropertyNode& property, const Declaration& declaration,
				const PropertyNode* old)
			{
				const Schema::Value oldValue = old ? old->Value : Schema::Value {};
				const Schema::Value oldDefault = old ? old->Default : Schema::Value {};
				property.Default = declaration.Default;
				if (!old)
				{
					property.Value = declaration.Default;
					return;
				}
				const Schema::Value& reference = std::holds_alternative<std::monostate>(oldDefault)
					? declaration.Default : oldDefault;
				if (ValueIsUnsetOrDefault(oldValue, reference))
					property.Value = declaration.Default;
				else
					property.Value = oldValue;
			}

			void RefreshSceneRow(PropertyNode& row, const Declaration& declaration, int depth)
			{
				row.Type = declaration.Type;
				row.Doc = declaration.Doc;
				row.TypeName = declaration.TypeName;
				row.Collection = declaration.Collection;
				row.ElementKind = declaration.ElementKind;
				row.KeyKind = declaration.KeyKind;
				row.ReadOnly = declaration.ReadOnly;
				if (depth >= kMaxObjectDepth)
					return;
				if (declaration.Collection == PropertyCollection::Array ||
					declaration.Collection == PropertyCollection::Map)
				{
					if (declaration.FieldsUnknown)
						return;
					const std::vector<PropertyNode> nested = row.Children;
					if (row.ShapeFromScene)
						AdoptSceneRows(row.Children, nested, declaration.Fields, depth + 1);
					else
					{
						row.Children.clear();
						ApplyInto(row.Children, declaration.Fields, nested, depth + 1);
					}
					return;
				}
				if (declaration.Type == Schema::Kind::Object)
				{
					const std::vector<PropertyNode> nested = row.Children;
					row.Children.clear();
					if (declaration.Fields.empty())
					{
						row.ReadOnly = true;
						return;
					}
					ApplyInto(row.Children, declaration.Fields, nested, depth + 1);
					return;
				}
				ApplyLeafInto(row, declaration, &row);
			}

			void AdoptSceneRows(std::vector<PropertyNode>& out,
				const std::vector<PropertyNode>& sceneRows,
				const std::vector<Declaration>& declaredRows, int depth)
			{
				out.clear();
				out.reserve(sceneRows.size());
				for (const PropertyNode& sceneRow : sceneRows)
				{
					const Declaration* declaration = nullptr;
					for (const Declaration& candidate : declaredRows)
					{
						if (candidate.Name == sceneRow.Name && SameShape(sceneRow, candidate))
						{
							declaration = &candidate;
							break;
						}
					}
					PropertyNode row = sceneRow;
					if (declaration)
					{
						RefreshSceneRow(row, *declaration, depth);
					}
					else
					{
						row.Default = Schema::Value {};
						if (row.Collection != PropertyCollection::None)
							row.ShapeFromScene = true;
					}
					out.push_back(std::move(row));
				}
			}

			void ApplyInto(std::vector<PropertyNode>& out, const std::vector<Declaration>& declarations,
				const std::vector<PropertyNode>& previous, int depth)
			{
				std::unordered_map<std::string, const PropertyNode*> previousByName;
				previousByName.reserve(previous.size());
				for (const PropertyNode& property : previous)
					previousByName.emplace(property.Name, &property);

				static const std::vector<PropertyNode> kNoChildren;
				static const std::vector<Declaration> kNoDeclarations;

				out.clear();
				out.reserve(declarations.size());
				for (const Declaration& declaration : declarations)
				{
					if (!IsPropertyKind(declaration.Type) && !IsSummaryKind(declaration.Type))
						continue;
					if (std::any_of(out.begin(), out.end(),
							[&declaration](const PropertyNode& item) { return item.Name == declaration.Name; }))
						continue;
					if (out.size() >= kMaxObjectFields)
						break;

					PropertyNode property;
					property.Name = declaration.Name;
					property.Type = declaration.Type;
					property.Doc = declaration.Doc;
					property.TypeName = declaration.TypeName;
					property.Collection = declaration.Collection;
					property.ElementKind = declaration.ElementKind;
					property.KeyKind = declaration.KeyKind;
					property.ReadOnly = declaration.ReadOnly;

					const auto found = previousByName.find(declaration.Name);
					const PropertyNode* old = (found != previousByName.end()
						&& SameShape(*found->second, declaration)) ? found->second : nullptr;

					if (!IsPropertyKind(declaration.Type))
					{
						property.ReadOnly = true;
						out.push_back(std::move(property));
						continue;
					}
					if (declaration.Collection == PropertyCollection::Array ||
						declaration.Collection == PropertyCollection::Map)
					{
						property.ReadOnly = declaration.ReadOnly;
						property.ShapeFromScene = old ? old->ShapeFromScene : false;
						if (declaration.FieldsUnknown)
						{
							if (old)
								property.Children = old->Children;
						}
						else if (!property.ReadOnly && property.ShapeFromScene && old)
						{
							AdoptSceneRows(property.Children, old->Children, declaration.Fields, depth + 1);
						}
						else if (!property.ReadOnly && depth < kMaxObjectDepth)
						{
							ApplyInto(property.Children, declaration.Fields,
								old ? old->Children : kNoChildren, depth + 1);
						}
					}
					else if (declaration.Type == Schema::Kind::Object)
					{
						property.ReadOnly = declaration.ReadOnly || declaration.Fields.empty();
						if (!property.ReadOnly && depth < kMaxObjectDepth)
							ApplyInto(property.Children, declaration.Fields,
								old ? old->Children : kNoChildren, depth + 1);
					}
					else
					{
						ApplyLeafInto(property, declaration, old);
					}
					out.push_back(std::move(property));
				}
			}

			void Apply(std::vector<PropertyNode>& properties, const std::vector<Declaration>& declarations)
			{
				std::vector<PropertyNode> next;
				ApplyInto(next, declarations, properties, 0);
				properties = std::move(next);
			}

			Schema::Value ElementValueOf(const PropertyNode& row);

			Schema::Value FoldContainer(const PropertyNode& container)
			{
				if (container.Collection == PropertyCollection::Map)
				{
					Schema::ValueMap fields;
					for (const PropertyNode& row : container.Children)
					{
						if (row.ReadOnly)
							continue;
						fields.emplace(row.Name, ElementValueOf(row));
					}
					return Schema::Value(std::move(fields));
				}
				Schema::ValueList items;
				items.reserve(container.Children.size());
				for (const PropertyNode& row : container.Children)
					items.push_back(ElementValueOf(row));
				return Schema::Value(std::move(items));
			}

			Schema::Value ElementValueOf(const PropertyNode& row)
			{
				if (row.Collection == PropertyCollection::Array ||
					row.Collection == PropertyCollection::Map)
					return FoldContainer(row);
				if (row.Type == Schema::Kind::Object)
				{
					Schema::ValueMap fields;
					for (const PropertyNode& child : row.Children)
					{
						if (child.ReadOnly)
							continue;
						fields.emplace(child.Name, ElementValueOf(child));
					}
					return Schema::Value(std::move(fields));
				}
				return row.Value;
			}
		}

		namespace
		{
			void AppendSchemaDeclarations(std::vector<Declaration>& out, const Schema::TypeSchema& type, int depth)
			{
				if (depth >= kMaxObjectDepth)
					return;
				for (const Schema::FieldSchema& field : type.Fields)
				{
					if (!IsPropertyKind(field.K) && !IsSummaryKind(field.K))
						continue;
					if (out.size() >= kMaxObjectFields)
						return;
					Declaration declaration;
					declaration.Name = field.Name;
					declaration.Type = field.K;
					declaration.Doc = field.Meta.Doc;
					if (field.Collection != Schema::CollectionKind::None)
					{
						declaration.Collection = field.Collection == Schema::CollectionKind::Map
							? PropertyCollection::Map : PropertyCollection::Array;
						declaration.ElementKind = field.ElementKind;
						declaration.KeyKind = field.KeyKind;
						if (field.ElementTypeName)
							declaration.TypeName = field.ElementTypeName;
						if (field.ElementKind == Schema::Kind::Object)
						{
							const Schema::TypeSchema* nested = field.GetElementNested ? field.GetElementNested() : nullptr;
							if (nested)
								declaration.TypeName = nested->Id.Name;
							else
								declaration.ReadOnly = true;
						}
						else if (field.ElementKind == Schema::Kind::Enum)
						{
							const Schema::EnumSchema* enumSchema = field.GetEnum ? field.GetEnum() : nullptr;
							if (enumSchema)
								declaration.TypeName = enumSchema->Name;
							else
								declaration.ReadOnly = true;
						}
						else if (field.ElementKind == Schema::Kind::Asset)
						{
							declaration.TypeName = field.AssetTypeName ? field.AssetTypeName : "";
						}
						else if (IsSummaryKind(field.ElementKind))
						{
							declaration.ReadOnly = true;
						}
						out.push_back(std::move(declaration));
						continue;
					}
					if (field.K == Schema::Kind::Object)
					{
						const Schema::TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
						if (!nested)
							continue;
						declaration.Collection = PropertyCollection::Struct;
						declaration.TypeName = nested->Id.Name;
						AppendSchemaDeclarations(declaration.Fields, *nested, depth + 1);
					}
					else if (field.K == Schema::Kind::Enum)
					{
						const Schema::EnumSchema* enumSchema = field.GetEnum ? field.GetEnum() : nullptr;
						if (!enumSchema)
						{
							declaration.ReadOnly = true;
						}
						else
						{
							declaration.TypeName = enumSchema->Name;
							declaration.Default = field.Default;
						}
					}
					else if (field.K == Schema::Kind::Asset)
					{
						declaration.TypeName = field.AssetTypeName ? field.AssetTypeName : "";
						declaration.Default = field.Default;
					}
					else if (field.K == Schema::Kind::Name)
					{
						declaration.TypeName = "String";
						declaration.Default = field.Default;
					}
					else if (field.K == Schema::Kind::Text)
					{
						declaration.TypeName = "String";
						declaration.Default = field.Default;
					}
					else if (IsSummaryKind(field.K))
					{
						declaration.ReadOnly = true;
					}
					else
					{
						declaration.Default = field.Default;
					}
					out.push_back(std::move(declaration));
				}
			}
		}

		void SyncFromSchema(std::vector<PropertyNode>& properties, const Schema::TypeSchema& type)
		{
			std::vector<Declaration> declared;
			AppendSchemaDeclarations(declared, type, 0);
			Apply(properties, declared);
		}

		bool BuildContainerValue(const PropertyNode& property, Schema::Value* outValue)
		{
			if (!outValue || property.ReadOnly ||
				(property.Collection != PropertyCollection::Array &&
					property.Collection != PropertyCollection::Map))
				return false;
			if (!IsSceneRecorded(property) && !property.ShapeFromScene)
				return false;
			*outValue = FoldContainer(property);
			return true;
		}

		bool FoldContainerRows(const PropertyNode& property, Schema::Value* outValue)
		{
			if (!outValue || property.ReadOnly ||
				(property.Collection != PropertyCollection::Array &&
					property.Collection != PropertyCollection::Map))
				return false;
			*outValue = FoldContainer(property);
			return true;
		}

		void SyncFromDeclarations(std::vector<PropertyNode>& properties,
			const std::vector<Declaration>& declarations)
		{
			Apply(properties, declarations);
		}

		void SyncFromDeclarations(std::vector<PropertyNode>& properties,
			const std::vector<std::pair<std::string, Schema::Kind>>& declarations)
		{
			std::vector<Declaration> declared;
			declared.reserve(declarations.size());
			for (const auto& [name, kind] : declarations)
			{
				if (!IsPropertyKind(kind))
					continue;
				Declaration declaration;
				declaration.Name = name;
				declaration.Type = kind;
				declared.push_back(std::move(declaration));
			}
			Apply(properties, declared);
		}

		bool IsUnset(const PropertyNode& property)
		{
			return std::holds_alternative<std::monostate>(property.Value);
		}

		bool ValuesEqual(const Schema::Value& left, const Schema::Value& right)
		{
			if (left.index() != right.index())
				return false;
			return std::visit([](const auto& rawLeft, const auto& rawRight) -> bool
			{
				using Left = std::decay_t<decltype(rawLeft)>;
				using Right = std::decay_t<decltype(rawRight)>;
				if constexpr (!std::is_same_v<Left, Right>)
					return false;
				else if constexpr (std::is_same_v<Left, std::monostate>)
					return true;
				else if constexpr (std::is_same_v<Left, glm::vec2>)
					return rawLeft.x == rawRight.x && rawLeft.y == rawRight.y;
				else if constexpr (std::is_same_v<Left, glm::vec3>)
					return rawLeft.x == rawRight.x && rawLeft.y == rawRight.y && rawLeft.z == rawRight.z;
				else if constexpr (std::is_same_v<Left, glm::vec4>)
					return rawLeft.x == rawRight.x && rawLeft.y == rawRight.y
						&& rawLeft.z == rawRight.z && rawLeft.w == rawRight.w;
				else if constexpr (std::is_same_v<Left, glm::quat>)
					return rawLeft.x == rawRight.x && rawLeft.y == rawRight.y
						&& rawLeft.z == rawRight.z && rawLeft.w == rawRight.w;
				else if constexpr (std::is_same_v<Left, glm::mat3> || std::is_same_v<Left, glm::mat4>)
				{
					for (int column = 0; column < rawLeft.length(); ++column)
						for (int row = 0; row < rawLeft[column].length(); ++row)
							if (rawLeft[column][row] != rawRight[column][row])
								return false;
					return true;
				}
				else
					return rawLeft == rawRight;
			}, left, right);
		}

		bool IsDefaultValue(const PropertyNode& property)
		{
			if (std::holds_alternative<std::monostate>(property.Default))
				return false;
			return ValuesEqual(property.Value, property.Default);
		}

		bool IsSceneRecorded(const PropertyNode& property)
		{
			if (property.ReadOnly)
				return false;
			if (property.Collection == PropertyCollection::None)
			{
				if (std::holds_alternative<std::monostate>(property.Value))
					return false;
				return !IsDefaultValue(property);
			}
			return std::any_of(property.Children.begin(), property.Children.end(),
				[](const PropertyNode& child) { return IsSceneRecorded(child); });
		}

		bool ValueMatchesKind(const Schema::Value& value, Schema::Kind kind)
		{
			switch (kind)
			{
				case Schema::Kind::Bool: return std::holds_alternative<bool>(value);
				case Schema::Kind::Int8: return std::holds_alternative<int8_t>(value);
				case Schema::Kind::Int16: return std::holds_alternative<int16_t>(value);
				case Schema::Kind::Int32: return std::holds_alternative<int32_t>(value);
				case Schema::Kind::Int64: return std::holds_alternative<int64_t>(value);
				case Schema::Kind::UInt8: return std::holds_alternative<uint8_t>(value);
				case Schema::Kind::UInt16: return std::holds_alternative<uint16_t>(value);
				case Schema::Kind::UInt32: return std::holds_alternative<uint32_t>(value);
				case Schema::Kind::UInt64: return std::holds_alternative<uint64_t>(value);
				case Schema::Kind::Float: return std::holds_alternative<float>(value);
				case Schema::Kind::Double: return std::holds_alternative<double>(value);
				case Schema::Kind::Vec2: return std::holds_alternative<glm::vec2>(value);
				case Schema::Kind::IVec2: return std::holds_alternative<glm::ivec2>(value);
				case Schema::Kind::UVec2: return std::holds_alternative<glm::uvec2>(value);
				case Schema::Kind::Vec3: return std::holds_alternative<glm::vec3>(value);
				case Schema::Kind::IVec3: return std::holds_alternative<glm::ivec3>(value);
				case Schema::Kind::UVec3: return std::holds_alternative<glm::uvec3>(value);
				case Schema::Kind::Vec4: return std::holds_alternative<glm::vec4>(value);
				case Schema::Kind::IVec4: return std::holds_alternative<glm::ivec4>(value);
				case Schema::Kind::UVec4: return std::holds_alternative<glm::uvec4>(value);
				case Schema::Kind::Object:
					return std::holds_alternative<std::monostate>(value)
						|| std::holds_alternative<Schema::ValueMap>(value);
				case Schema::Kind::String: return std::holds_alternative<std::string>(value);
				case Schema::Kind::Name:
				case Schema::Kind::Text:
					return std::holds_alternative<std::string>(value);
				case Schema::Kind::Enum:
					return std::holds_alternative<int64_t>(value) || std::holds_alternative<uint64_t>(value);
				case Schema::Kind::Asset: return std::holds_alternative<std::string>(value);
				default: return false;
			}
		}

		PropertyNode* Find(std::vector<PropertyNode>& properties, const std::string& name)
		{
			const auto found = std::find_if(properties.begin(), properties.end(),
				[&name](const PropertyNode& property) { return property.Name == name; });
			return found == properties.end() ? nullptr : &*found;
		}

		const PropertyNode* Find(const std::vector<PropertyNode>& properties, const std::string& name)
		{
			const auto found = std::find_if(properties.begin(), properties.end(),
				[&name](const PropertyNode& property) { return property.Name == name; });
			return found == properties.end() ? nullptr : &*found;
		}
	}
}
