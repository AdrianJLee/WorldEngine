#pragma once

#include "World/Schema/Schema.h"
#include "World/Core/Export.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace World::Schema
{
	class WLD_API SchemaRegistry
	{
	public:
		enum class Status : uint8_t
		{
			Ok,
			DuplicateType,
			DuplicateComponentId,
			Conflict,
			AbiMismatch,
		};

		static const char* StatusName(Status status);

		Status Register(const ModuleId& module, const TypeSchema& schema);
		Status RegisterEnum(const ModuleId& module, const EnumSchema& schema);
		Status RegisterModule(const ModuleId& module, const std::vector<TypeSchema>& schemas);
		void UnregisterModule(const ModuleId& module);

		const TypeSchema* Find(const std::string& typeIdName) const;
		const TypeSchema* FindByComponentId(uint32_t componentId) const;
		const EnumSchema* FindEnum(const std::string& name) const;

		std::vector<const TypeSchema*> List(TypeCategory category) const;
		std::vector<const TypeSchema*> ListByModule(const std::string& moduleName) const;

		size_t TypeCount() const { return m_Entries.size(); }
		size_t EnumCount() const { return m_EnumEntries.size(); }

	private:
		struct TypeEntry
		{
			ModuleId Module;
			TypeSchema Schema;
		};
		struct EnumEntry
		{
			ModuleId Module;
			EnumSchema Schema;
		};

		bool ValidateNew(const ModuleId& module, const TypeSchema& schema, Status* outStatus) const;

		std::vector<TypeEntry> m_Entries;
		std::unordered_map<std::string, std::vector<size_t>> m_ByName;
		std::unordered_map<std::string, std::vector<size_t>> m_ByAlias;
		std::unordered_map<uint32_t, size_t> m_ByComponentId;

		std::vector<EnumEntry> m_EnumEntries;
		std::unordered_map<std::string, std::vector<size_t>> m_EnumByName;
	};
}
