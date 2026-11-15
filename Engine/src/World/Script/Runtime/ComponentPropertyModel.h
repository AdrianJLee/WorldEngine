#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"
#include "World/Schema/Schema.h"

#include <string>
#include <utility>
#include <vector>

namespace World
{
	enum class PropertyCollection : uint8_t
	{
		None = 0,
		Struct,
		Array,
		Map,
	};

	struct PropertyNode
	{
		std::string Name;
		Schema::Kind Type = Schema::Kind::None;
		Schema::Value Value;
		std::string Doc;
		std::string TypeName;
		std::vector<PropertyNode> Children;
		bool ReadOnly = false;
		PropertyCollection Collection = PropertyCollection::None;
		Schema::Kind ElementKind = Schema::Kind::None;
		Schema::Kind KeyKind = Schema::Kind::String;
		Schema::Value Default;
		bool ShapeFromScene = false;
	};

	//
	namespace ComponentPropertyModel
	{
		struct Declaration
		{
			std::string Name;
			Schema::Kind Type = Schema::Kind::None;
			std::string Doc;
			Schema::Value Default;
			std::string TypeName;
			std::vector<Declaration> Fields;
			PropertyCollection Collection = PropertyCollection::None;
			Schema::Kind ElementKind = Schema::Kind::None;
			Schema::Kind KeyKind = Schema::Kind::String;
			bool ReadOnly = false;
			bool FieldsUnknown = false;
		};

		WLD_API bool IsPropertyKind(Schema::Kind kind);
		WLD_API bool IsSummaryKind(Schema::Kind kind);

		WLD_API const char* KindName(Schema::Kind kind);
		WLD_API Schema::Kind KindFromName(const std::string& name);
		WLD_API const char* CollectionName(PropertyCollection collection);

		WLD_API void SyncFromSchema(std::vector<PropertyNode>& properties, const Schema::TypeSchema& type);

		WLD_API void SyncFromDeclarations(std::vector<PropertyNode>& properties,
			const std::vector<Declaration>& declarations);

		WLD_API void SyncFromDeclarations(std::vector<PropertyNode>& properties,
			const std::vector<std::pair<std::string, Schema::Kind>>& declarations);

		WLD_API bool IsUnset(const PropertyNode& property);

		WLD_API bool ValuesEqual(const Schema::Value& left, const Schema::Value& right);
		WLD_API bool IsDefaultValue(const PropertyNode& property);
		WLD_API bool IsSceneRecorded(const PropertyNode& property);

		WLD_API bool ValueMatchesKind(const Schema::Value& value, Schema::Kind kind);

		WLD_API bool BuildContainerValue(const PropertyNode& property, Schema::Value* outValue);

		WLD_API bool FoldContainerRows(const PropertyNode& property, Schema::Value* outValue);

		WLD_API PropertyNode* Find(std::vector<PropertyNode>& properties, const std::string& name);
		WLD_API const PropertyNode* Find(const std::vector<PropertyNode>& properties, const std::string& name);
	}
}
