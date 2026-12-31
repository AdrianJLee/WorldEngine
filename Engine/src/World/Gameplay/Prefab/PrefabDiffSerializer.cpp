#include "wldpch.h"
#include "World/Gameplay/Prefab/PrefabDiffSerializer.h"

#include "World/Schema/SchemaWriter.h"
#include "World/Scene/MaterialSlotOverrides.h"

#include <yaml-cpp/yaml.h>
#include <cstring>

namespace World::Gameplay
{
	bool PrefabDiffSerializer::DiffEntityComponents(
		const Entity& instanceEntity,
		const Entity& templateEntity,
		const Schema::SchemaRegistry& schemas,
		std::unordered_map<std::string, std::string>& outOverrides)
	{
		outOverrides.clear();
		if (!instanceEntity.IsValid() || !templateEntity.IsValid())
			return false;

		for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
		{
			if (!schema || !schema->Storage)
				continue;
			if (schema->NotInPrefab || schema->Id.Name == "World::UUIDComponent"
				|| schema->Id.Name == "World::HierarchyComponent")
				continue;

			const bool hasInst = instanceEntity.HasComponent(schema->Storage->ComponentId);
			const bool hasTmpl = templateEntity.HasComponent(schema->Storage->ComponentId);

			if (schema->Id.Name == "World::MaterialSlotOverridesComponent")
			{
				const auto changes = MaterialSlotStorage::TemplateId(instanceEntity)
					? MaterialSlotStorage::LocalChanges(instanceEntity)
					: MaterialSlotStorage::Diff(instanceEntity, templateEntity);
				if (!changes.empty())
					outOverrides.emplace(schema->Id.Name, changes);
				continue;
			}
			if (!hasInst && !hasTmpl)
				continue;

			void* instPtr = hasInst ? const_cast<Entity&>(instanceEntity).GetComponent(schema->Storage->ComponentId) : nullptr;
			void* tmplPtr = hasTmpl ? const_cast<Entity&>(templateEntity).GetComponent(schema->Storage->ComponentId) : nullptr;

			if (hasInst && !hasTmpl && instPtr)
			{
				YAML::Emitter out;
				out << YAML::BeginMap;
				Schema::YamlSchemaWriter writer(out);
				for (const Schema::FieldSchema& field : schema->Fields)
					writer.WriteField(field, instPtr);
				out << YAML::EndMap;
				outOverrides[schema->Id.Name] = out.c_str();
				continue;
			}

			if (hasInst && hasTmpl && instPtr && tmplPtr)
			{
				if (schema->Size <= 64 && std::memcmp(instPtr, tmplPtr, schema->Size) == 0)
					continue;

				YAML::Emitter out;
				out << YAML::BeginMap;
				Schema::YamlSchemaWriter writer(out);
				bool anyFieldDiff = false;

				for (const Schema::FieldSchema& field : schema->Fields)
				{
					if (field.Meta.Transient)
						continue;
					const Schema::Value instVal = Schema::ReadSchemaField(field, instPtr);
					const Schema::Value tmplVal = Schema::ReadSchemaField(field, tmplPtr);
					if (instVal != tmplVal)
					{
						anyFieldDiff = true;
						writer.WriteField(field, instPtr);
					}
				}

				out << YAML::EndMap;
				if (anyFieldDiff)
					outOverrides[schema->Id.Name] = out.c_str();
			}
		}

		return !outOverrides.empty();
	}
}


