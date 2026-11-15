#pragma once

#include "World/Schema/Schema.h"

namespace YAML
{
	class Emitter;
	class Node;
}

namespace World::Schema
{
	class SchemaWriter
	{
	public:
		virtual ~SchemaWriter() = default;
		virtual bool BeginType(const TypeSchema& schema, void* instance) = 0;
		virtual bool EndType(const TypeSchema& schema) = 0;
		virtual bool WriteField(const FieldSchema& field, void* instance) = 0;
	};

	class SchemaReader
	{
	public:
		virtual ~SchemaReader() = default;
		virtual bool ReadFields(const TypeSchema& schema, void* instance, void* container) = 0;
	};

	class YamlSchemaWriter final : public SchemaWriter
	{
	public:
		explicit YamlSchemaWriter(YAML::Emitter& out);
		bool BeginType(const TypeSchema& schema, void* instance) override;
		bool EndType(const TypeSchema& schema) override;
		bool WriteField(const FieldSchema& field, void* instance) override;
		bool WriteValue(const FieldSchema& field, const Value& value);
	private:
		bool WriteFieldValue(const FieldSchema& field, const Value& value);
		bool WriteMapValue(const Value& value, const TypeSchema* valueStructType);
		bool WriteAnyValue(const Value& value, const TypeSchema* structType);
		YAML::Emitter* m_Out = nullptr;
	};

	class YamlSchemaReader final : public SchemaReader
	{
	public:
		bool ReadFields(const TypeSchema& schema, void* instance, void* container) override;
		bool ReadFields(const TypeSchema& schema, void* instance, const YAML::Node& node);
		bool ReadFieldValue(const FieldSchema& field, Value* outValue, const YAML::Node& node);
		bool ReadContainerValue(const FieldSchema& field, const YAML::Node& node, Value* outValue);
		bool ReadStructValue(const TypeSchema& type, const YAML::Node& node, Value* outValue);
	private:
		bool ReadChildValue(const FieldSchema& field, const YAML::Node& node, Value* outValue);
		bool ReadElementValue(const FieldSchema& container, const YAML::Node& node, Value* outValue);
	};
}
