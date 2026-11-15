#include "wldpch.h"

#include "World/Core/AssetId.h"
#include "World/Schema/Schema.h"


namespace World::Schema
{
	const char* CollectionKindName(CollectionKind collection)
	{
		switch (collection)
		{
			case CollectionKind::Array: return "Array";
			case CollectionKind::Map: return "Map";
			case CollectionKind::None:
			default: return "None";
		}
	}

	Value ReadSchemaField(const FieldSchema& field, const void* instance)
	{
		if (!instance || field.Meta.Transient)
			return Value {};
		if (field.Collection != CollectionKind::None)
			return field.Get ? field.Get(instance) : Value {};
		if (field.K == Kind::Object)
		{
			const TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
			const void* nestedInstance = field.GetPtrConst ? field.GetPtrConst(instance) : nullptr;
			if (!nested || !nestedInstance)
				return Value {};
			return ReadStructValue(*nested, nestedInstance);
		}
		return field.Get ? field.Get(instance) : Value {};
	}

	Value ReadStructValue(const TypeSchema& type, const void* instance)
	{
		ValueMap fields;
		if (!instance)
			return Value(std::move(fields));
		for (const FieldSchema& child : type.Fields)
		{
			if (child.Meta.Transient)
				continue;
			fields.emplace(child.Name, ReadSchemaField(child, instance));
			if (child.K == Kind::Asset && child.GetAssetIdentity)
			{
				const uint64_t identity = child.GetAssetIdentity(instance);
				if (identity != 0)
					fields.emplace(child.Name + "Id", Value(FormatAssetId(AssetId { identity })));
			}
		}
		return Value(std::move(fields));
	}

	bool WriteSchemaField(const FieldSchema& field, void* instance, const Value& value)
	{
		if (!instance || field.Meta.Transient)
			return false;
		if (std::holds_alternative<std::monostate>(value))
			return false;
		if (field.Collection != CollectionKind::None)
		{
			if (!field.Set)
				return false;
			field.Set(instance, value);
			return true;
		}
		if (field.K == Kind::Object)
		{
			const TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
			void* nestedInstance = field.GetPtr ? field.GetPtr(instance) : nullptr;
			if (!nested || !nestedInstance || !std::holds_alternative<ValueMap>(value))
				return false;
			return WriteStructValue(*nested, nestedInstance, value);
		}
		if (!field.Set)
			return false;
		field.Set(instance, value);
		return true;
	}

	bool WriteStructValue(const TypeSchema& type, void* instance, const Value& value)
	{
		const ValueMap* fields = std::get_if<ValueMap>(&value);
		if (!fields || !instance)
			return false;
		bool anyWritten = false;
		for (const FieldSchema& child : type.Fields)
		{
			if (child.Meta.Transient)
				continue;
			const auto found = fields->find(child.Name);
			if (found == fields->end() || std::holds_alternative<std::monostate>(found->second))
				continue;
			anyWritten = WriteSchemaField(child, instance, found->second) || anyWritten;
			if (child.K == Kind::Asset && child.SetAssetIdentity)
			{
				const auto identity = fields->find(child.Name + "Id");
				if (identity != fields->end())
				{
					const std::string* text = std::get_if<std::string>(&identity->second);
					AssetId parsed;
					if (text && ParseAssetId(*text, &parsed))
						child.SetAssetIdentity(instance, parsed.Value);
				}
			}
		}
		return anyWritten;
	}
}
