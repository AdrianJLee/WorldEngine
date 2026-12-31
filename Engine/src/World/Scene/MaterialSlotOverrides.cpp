#include "wldpch.h"
#include "World/Scene/MaterialSlotOverrides.h"

#include "World/Asset/AssetCatalog.h"
#include "World/Core/Log.h"
#include "World/Schema/ComponentSchemaBridge.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <stdexcept>

namespace World
{
	namespace
	{
		struct TemplateSlots
		{
			uint64_t LocalId;
			MaterialSlotList Records;
		};

		// Registry context is scene-local. Separate sparse sets keep lookups O(1)
		// without adding vectors or resource ownership to the component itself.
		struct SlotTable
		{
			explicit SlotTable(Scene& scene) : Owner(scene) {}
			Scene& Owner;
			entt::storage<MaterialSlotList> Values;
			entt::storage<TemplateSlots> Templates;
		};

		const SlotTable& ReadTable(Entity entity)
		{
			return static_cast<const Scene&>(*entity.GetScene()).GetRegistry().ctx().get<SlotTable>();
		}

		const MaterialSlotList* ReadSlots(Entity entity)
		{
			if (!entity || !entity.HasComponent<MaterialSlotOverridesComponent>())
				return nullptr;
			const auto& values = ReadTable(entity).Values;
			return values.contains(entity) ? &values.get(entity) : nullptr;
		}

		void ResetCache(MaterialSlotOverride& record)
		{
			record.Resolved.reset();
			record.Base.reset();
			record.BaseRevision = 0;
		}

		void OnSlotWrite(entt::registry& registry, entt::entity handle)
		{
			auto& table = registry.ctx().get<SlotTable>();
			auto& owner = registry.get<MaterialSlotOverridesComponent>(handle).Records.Owner;
			const Entity destination(&table.Owner, handle);
			if (owner == destination && table.Values.contains(handle))
				return;
			// EnTT construct/update also covers raw emplace_or_replace, schema
			// CopyAll, scene duplication and transient import entities.
			auto copy = GetMaterialSlots(owner);
			owner = destination;
			if (table.Values.contains(handle))
				table.Values.get(handle) = std::move(copy);
			else
				table.Values.emplace(handle, std::move(copy));
		}

		void OnSlotDestroy(entt::registry& registry, entt::entity handle)
		{
			registry.ctx().get<SlotTable>().Values.remove(handle);
		}

		void OnIdentityDestroy(entt::registry& registry, entt::entity handle)
		{
			registry.ctx().get<SlotTable>().Templates.remove(handle);
		}

		uint64_t LayoutSignature(const std::vector<std::string>& slots)
		{
			uint64_t hash = 14695981039346656037ull;
			for (const auto& path : slots)
			{
				for (unsigned char ch : path)
					hash = (hash ^ ch) * 1099511628211ull;
				hash *= 1099511628211ull; // NUL separates paths even for empty slots.
			}
			return hash ? hash : 1;
		}

		template<class Record>
		bool SameSlot(const Record& a, const Record& b)
		{
			return a.Skinned == b.Skinned && a.MeshIndex == b.MeshIndex
				&& a.ModelPath == b.ModelPath && a.SlotPath == b.SlotPath
				&& (a.Slot == b.Slot || (!a.SlotPath.empty() && !a.SlotLayout && !b.SlotLayout));
		}

		void ResolveReference(const AssetCatalog* catalog, std::string& path, AssetId& identity)
		{
			path = MaterialIO::NormalizePath(path);
			if (path.empty())
				identity = {};
			else if (catalog)
			{
				auto& strings = StringPool::Get();
				if (!identity.IsValid())
					identity = catalog->FindIdentity(strings.InternPath(path));
				else if (const PathId current = catalog->FindPath(identity); current.IsValid())
					path = strings.PathOf(current);
			}
		}

		MaterialSlotRecord ToRecord(const MaterialSlotOverride& value)
		{
			MaterialSlotRecord result;
			result.Skinned = value.Skinned;
			result.MeshIndex = value.MeshIndex;
			result.Slot = value.Slot;
			result.ModelPath = value.ModelPath;
			result.SlotPath = value.SlotPath;
			result.MaterialPath = value.MaterialPath;
			result.ModelId = value.ModelId.Value;
			result.SlotId = value.SlotId.Value;
			result.MaterialId = value.MaterialId.Value;
			result.SlotLayout = value.SlotLayout;
			for (size_t i = 0; i < kMaterialFieldCount; ++i)
			{
				const auto field = static_cast<MaterialField>(i);
				if (!value.Patch.Overridden.Has(field))
					continue;
				auto text = MaterialIO::FormatFieldValue(value.Patch.Values, field);
				// The formatter uses a UI placeholder for a cleared texture.
				if (text == "(none)" && field != MaterialField::Name)
					text.clear();
				result.Fields.emplace(MaterialIO::FieldKey(field), std::move(text));
			}
			for (const auto& param : value.Patch.Params)
			{
				const auto type = value.ParamTypes.find(param.Name);
				const auto binding = value.Patch.ParamBindings.find(param.Name);
				result.Params.emplace(param.Name, MaterialSlotParameter{
					type == value.ParamTypes.end() ? "" : ParamTypeName(type->second), param.Value,
					binding == value.Patch.ParamBindings.end() ? "" : binding->second.ShaderPath });
			}
			return result;
		}

		bool FromRecord(const MaterialSlotRecord& record, MaterialSlotOverride& result)
		{
			result.Skinned = record.Skinned;
			result.MeshIndex = record.MeshIndex;
			result.Slot = record.Slot;
			result.ModelPath = record.ModelPath;
			result.SlotPath = record.SlotPath;
			result.MaterialPath = record.MaterialPath;
			result.ModelId = AssetId{record.ModelId};
			result.SlotId = AssetId{record.SlotId};
			result.MaterialId = AssetId{record.MaterialId};
			result.SlotLayout = record.SlotLayout;
			if (!record.Fields.empty())
			{
				YAML::Node patch(YAML::NodeType::Map);
				for (const auto& [name, text] : record.Fields)
				{
					if (name == "BaseColor" || name == "Emissive" || name == "SubsurfaceColor")
						patch[name] = YAML::Load(text);
					else
						patch[name] = text;
				}
				std::string error;
				if (!MaterialIO::ParsePatch(YAML::Dump(patch), result.Patch, &error).Success
					|| !error.empty() || result.Patch.Overridden.Count() != static_cast<int>(record.Fields.size()))
				{
					WLD_CORE_WARN("Invalid material slot fields for '{0}': {1}", record.ModelPath, error);
					return false;
				}
			}
			for (const auto& [name, parameter] : record.Params)
			{
				if (!parameter.Type.empty())
				{
					ParamType type;
					if (!ParseParamTypeName(parameter.Type, &type))
						return false;
					result.ParamTypes.emplace(name, type);
					if (!parameter.ShaderPath.empty())
						result.Patch.ParamBindings.emplace(name, MaterialParamBinding{parameter.ShaderPath, type});
				}
				result.Patch.Params.push_back({name, parameter.Value});
			}
			return true;
		}

		std::vector<MaterialSlotRecord> ToRecords(const MaterialSlotList& slots)
		{
			std::vector<MaterialSlotRecord> result;
			result.reserve(slots.size());
			for (const auto& slot : slots)
				result.push_back(ToRecord(slot));
			return result;
		}

		bool StoreRecords(Entity entity, const std::vector<MaterialSlotRecord>& records)
		{
			MaterialSlotList slots(records.size());
			for (size_t i = 0; i < records.size(); ++i)
				if (!FromRecord(records[i], slots[i]))
					return false;
			return SetMaterialSlots(entity, slots);
		}
	}

	void MaterialSlotStorage::Install(Scene& scene)
	{
		auto& registry = scene.GetRegistry();
		registry.ctx().emplace<SlotTable>(scene);
		registry.on_construct<MaterialSlotOverridesComponent>().connect<&OnSlotWrite>();
		registry.on_update<MaterialSlotOverridesComponent>().connect<&OnSlotWrite>();
		registry.on_destroy<MaterialSlotOverridesComponent>().connect<&OnSlotDestroy>();
		registry.on_destroy<UUIDComponent>().connect<&OnIdentityDestroy>();
	}

	MaterialSlotList GetMaterialSlots(Entity entity)
	{
		const auto* slots = ReadSlots(entity);
		if (!slots)
			return {};
		MaterialSlotList result = *slots;
		for (auto& slot : result)
			ResetCache(slot);
		return result;
	}

	bool SetMaterialSlots(Entity entity, const MaterialSlotList& records)
	{
		if (!entity)
			return false;
		auto& registry = entity.GetScene()->GetRegistry();
		auto& table = registry.ctx().get<SlotTable>();
		const auto* catalog = entity.GetScene()->GetContext().Resources().TryGet<AssetCatalog>();
		MaterialSlotList normalized;
		normalized.reserve(records.size());
		for (auto record : records)
		{
			auto& patch = record.Patch;
			if (record.Slot < -1 || record.MeshIndex < 0 || (record.Slot == -1 && !record.SlotPath.empty())
				|| (record.Slot >= 0 && record.ModelPath.empty()) || patch.HasShader || !patch.ParentPath.empty()
				|| (patch.Overridden.Bits & ~MaterialFieldSet::Everything().Bits) != 0)
				return false;
			if (record.MaterialPath.empty() && patch.Overridden.Empty() && patch.Params.empty())
				continue;
			ResolveReference(catalog, record.ModelPath, record.ModelId);
			ResolveReference(catalog, record.SlotPath, record.SlotId);
			ResolveReference(catalog, record.MaterialPath, record.MaterialId);
			if (std::any_of(normalized.begin(), normalized.end(), [&](const auto& old) { return SameSlot(old, record); }))
				return false;
			patch.Identity = {};
			patch.Values = MaterialIO::MergeDocument(patch, nullptr);
			std::sort(patch.Params.begin(), patch.Params.end(), [](const auto& a, const auto& b) { return a.Name < b.Name; });
			std::map<std::string, ParamType> types;
			std::map<std::string, MaterialParamBinding> bindings;
			for (size_t i = 0; i < patch.Params.size(); ++i)
			{
				const auto& param = patch.Params[i];
				if (!IsUsableParamName(param.Name) || (i && patch.Params[i - 1].Name == param.Name))
					return false;
				const auto binding = patch.ParamBindings.find(param.Name);
				if (binding != patch.ParamBindings.end())
				{
					types.emplace(param.Name, binding->second.Type);
					bindings.emplace(*binding);
				}
				else if (const auto type = record.ParamTypes.find(param.Name); type != record.ParamTypes.end())
					types.emplace(*type);
			}
			patch.ParamBindings = std::move(bindings);
			record.ParamTypes = std::move(types);
			ResetCache(record);
			normalized.push_back(std::move(record));
		}
		if (normalized.empty())
		{
			if (entity.HasComponent<MaterialSlotOverridesComponent>())
				entity.RemoveComponent<MaterialSlotOverridesComponent>();
			return true;
		}
		if (!entity.HasComponent<MaterialSlotOverridesComponent>())
			entity.AddComponent<MaterialSlotOverridesComponent>();
		table.Values.get(entity) = std::move(normalized);
		return true;
	}

	void BindMaterialSlot(MaterialSlotOverride& record, int32_t slot, const std::vector<std::string>& slots)
	{
		if (slot < -1 || (slot >= 0 && static_cast<size_t>(slot) >= slots.size()))
			return;
		record.Slot = slot;
		record.SlotPath = slot < 0 ? std::string{} : slots[slot];
		record.SlotId = {};
		record.SlotLayout = !slots.empty() && (record.SlotPath.empty()
			|| std::count(slots.begin(), slots.end(), record.SlotPath) > 1) ? LayoutSignature(slots) : 0;
		ResetCache(record);
	}

	const MaterialSlotOverride* FindMaterialSlot(Entity entity, bool skinned, int32_t meshIndex,
		int32_t slot, const std::string& modelPath, const std::vector<std::string>& slots)
	{
		const auto* records = ReadSlots(entity);
		if (!records || slot < -1
			|| (slot >= 0 && static_cast<size_t>(slot) >= slots.size()))
			return nullptr;
		const MaterialSlotOverride* match = nullptr;
		for (const auto& record : *records)
		{
			if (record.Skinned != skinned || record.MeshIndex != meshIndex || record.ModelPath != modelPath)
				continue;
			if (record.ModelId.IsValid())
			{
				AssetId current;
				if (skinned && entity.HasComponent<SkinnedMeshRendererComponent>())
					current = entity.GetComponent<SkinnedMeshRendererComponent>().Mesh.Identity;
				else if (!skinned && entity.HasComponent<MeshRendererComponent>())
					current = entity.GetComponent<MeshRendererComponent>().Mesh.Identity;
				if (current.IsValid() && current != record.ModelId)
					continue;
			}
			if (slot < 0)
			{
				if (record.Slot >= 0 || record.SlotLayout != (slots.empty() ? 0 : LayoutSignature(slots)))
					continue;
			}
			else if (record.Slot < 0 || record.SlotPath != slots[slot])
				continue;
			else if (record.SlotLayout)
			{
				if (record.Slot != slot || record.SlotLayout != LayoutSignature(slots))
					continue;
			}
			else if (record.SlotPath.empty() || std::count(slots.begin(), slots.end(), record.SlotPath) != 1)
				continue;
			if (record.SlotId.IsValid() && !record.SlotPath.empty())
			{
				const auto* catalog = entity.GetScene()->GetContext().Resources().TryGet<AssetCatalog>();
				const AssetId current = catalog ? catalog->FindIdentity(StringPool::Get().InternPath(record.SlotPath)) : AssetId{};
				if (current.IsValid() && current != record.SlotId) continue;
			}
			if (match)
				return nullptr;
			match = &record;
		}
		return match;
	}

	std::vector<MaterialSlotRecord> Schema::ReadSlotRecords(const MaterialSlotHandle& handle)
	{
		const auto* slots = ReadSlots(handle.Owner);
		return slots ? ToRecords(*slots) : std::vector<MaterialSlotRecord>{};
	}

	bool Schema::WriteSlotRecords(const MaterialSlotHandle& handle, const std::vector<MaterialSlotRecord>& records)
	{
		const Entity owner = handle.Owner;
		const bool emptyEntry = std::any_of(records.begin(), records.end(), [](const MaterialSlotRecord& record) {
			return record.MaterialPath.empty() && record.Fields.empty() && record.Params.empty();
		});
		if (!owner || emptyEntry || !StoreRecords(owner, records))
			throw std::invalid_argument("Invalid material slot override records");
		return true;
	}

	namespace
	{
		YAML::Node SlotKey(const MaterialSlotRecord& record)
		{
			YAML::Node key(YAML::NodeType::Map);
			key["Skinned"] = record.Skinned;
			key["MeshIndex"] = record.MeshIndex;
			key["ModelPath"] = record.ModelPath;
			key["ModelId"] = record.ModelId;
			key["Slot"] = record.Slot;
			key["SlotPath"] = record.SlotPath;
			key["SlotId"] = record.SlotId;
			key["SlotLayout"] = record.SlotLayout;
			return key;
		}

		// Removed fields inherit the underlying shared value. An explicitly empty
		// texture instead remains in Fields, including when the template changes.
		std::string DiffSlots(const MaterialSlotList& current, const MaterialSlotList& original)
		{
			const auto after = ToRecords(current);
			const auto before = ToRecords(original);
			YAML::Node changes(YAML::NodeType::Sequence);
			for (const auto& old : before)
			{
				if (std::any_of(after.begin(), after.end(), [&](const auto& item) { return SameSlot(item, old); }))
					continue;
				auto removed = SlotKey(old);
				removed["Remove"] = true;
				changes.push_back(removed);
			}
			for (const auto& record : after)
			{
				const auto found = std::find_if(before.begin(), before.end(),
					[&](const auto& item) { return SameSlot(item, record); });
				const MaterialSlotRecord empty;
				const auto& old = found == before.end() ? empty : *found;
				auto item = SlotKey(record);
				const auto keySize = item.size();
				if (old.MaterialPath != record.MaterialPath || old.MaterialId != record.MaterialId)
				{
					item["MaterialPath"] = record.MaterialPath;
					item["MaterialId"] = record.MaterialId;
				}
				for (const auto& [key, text] : record.Fields)
				{
					const auto originalField = old.Fields.find(key);
					if (originalField == old.Fields.end() || originalField->second != text)
						item["Fields"][key] = text;
				}
				for (const auto& field : old.Fields)
					if (!record.Fields.count(field.first))
						item["RemovedFields"].push_back(field.first);
				for (const auto& [name, param] : record.Params)
				{
					const auto previous = old.Params.find(name);
					if (previous == old.Params.end() || previous->second.Type != param.Type
						|| previous->second.Value != param.Value || previous->second.ShaderPath != param.ShaderPath)
					{
						item["Params"][name]["Type"] = param.Type;
						item["Params"][name]["Value"] = param.Value;
						item["Params"][name]["ShaderPath"] = param.ShaderPath;
					}
				}
				for (const auto& param : old.Params)
					if (!record.Params.count(param.first))
						item["RemovedParams"].push_back(param.first);
				if (item.size() != keySize || old.SlotLayout != record.SlotLayout
					|| old.ModelId != record.ModelId || old.SlotId != record.SlotId)
					changes.push_back(item);
			}
			if (!changes.size())
				return {};
			YAML::Node result;
			result["Records"] = changes;
			return YAML::Dump(result);
		}
	}

	void MaterialSlotStorage::RememberTemplate(Entity instance, Entity source, uint64_t localId)
	{
		if (!instance || !source || !source.HasComponent<UUIDComponent>())
			return;
		if (!localId)
			localId = static_cast<uint64_t>(source.GetComponent<UUIDComponent>().ID);
		auto& templates = instance.GetScene()->GetRegistry().ctx().get<SlotTable>().Templates;
		templates.remove(instance);
		templates.emplace(instance, TemplateSlots{localId, GetMaterialSlots(source)});
	}

	void MaterialSlotStorage::CopyTemplate(Entity destination, Entity source)
	{
		const auto& templates = ReadTable(source).Templates;
		if (templates.contains(source) && destination != source)
		{
			auto& target = destination.GetScene()->GetRegistry().ctx().get<SlotTable>().Templates;
			target.remove(destination);
			target.emplace(destination, templates.get(source));
		}
	}

	uint64_t MaterialSlotStorage::TemplateId(Entity instance)
	{
		const auto& templates = ReadTable(instance).Templates;
		return templates.contains(instance) ? templates.get(instance).LocalId : 0;
	}

	std::string MaterialSlotStorage::LocalChanges(Entity instance)
	{
		const auto& templates = ReadTable(instance).Templates;
		if (!templates.contains(instance))
			return {};
		return DiffSlots(GetMaterialSlots(instance), templates.get(instance).Records);
	}

	std::string MaterialSlotStorage::Diff(Entity instance, Entity source)
	{
		return DiffSlots(GetMaterialSlots(instance), GetMaterialSlots(source));
	}

	bool MaterialSlotStorage::ApplyDiff(Entity entity, const std::string& yaml, std::string* error)
	{
		try
		{
			auto records = ToRecords(GetMaterialSlots(entity));
			const auto changes = YAML::Load(yaml)["Records"];
			if (!changes.IsSequence())
				throw std::invalid_argument("Expected a material override Records sequence");
			for (const auto& item : changes)
			{
				if (!item.IsMap() || !item["Skinned"] || !item["MeshIndex"] || !item["SlotPath"]
					|| (item["Fields"] && !item["Fields"].IsMap()) || (item["Params"] && !item["Params"].IsMap())
					|| (item["RemovedFields"] && !item["RemovedFields"].IsSequence())
					|| (item["RemovedParams"] && !item["RemovedParams"].IsSequence()))
					throw std::invalid_argument("Invalid material slot override structure");
				MaterialSlotRecord key;
				key.Skinned = item["Skinned"].as<bool>(false);
				key.MeshIndex = item["MeshIndex"].as<int32_t>(0);
				key.ModelPath = item["ModelPath"].as<std::string>();
				key.ModelId = item["ModelId"].as<uint64_t>(0);
				key.Slot = item["Slot"].as<int32_t>();
				key.SlotPath = item["SlotPath"].as<std::string>("");
				key.SlotId = item["SlotId"].as<uint64_t>(0);
				key.SlotLayout = item["SlotLayout"].as<uint64_t>(0);
				auto found = std::find_if(records.begin(), records.end(), [&](const auto& old) { return SameSlot(old, key); });
				if (item["Remove"].as<bool>(false))
				{
					if (found != records.end())
						records.erase(found);
					continue;
				}
				if (found != records.end())
				{
					key.MaterialPath = found->MaterialPath;
					key.MaterialId = found->MaterialId;
					key.Fields = found->Fields;
					key.Params = found->Params;
				}
				if (item["MaterialPath"])
				{
					key.MaterialPath = item["MaterialPath"].as<std::string>();
					key.MaterialId = item["MaterialId"].as<uint64_t>(0);
				}
				if (const auto removed = item["RemovedFields"])
					for (const auto& field : removed)
						key.Fields.erase(field.as<std::string>());
				if (const auto removed = item["RemovedParams"])
					for (const auto& param : removed)
						key.Params.erase(param.as<std::string>());
				if (const auto fields = item["Fields"])
					for (const auto& field : fields)
						key.Fields[field.first.as<std::string>()] = field.second.as<std::string>();
				if (const auto params = item["Params"])
					for (const auto& param : params)
						key.Params[param.first.as<std::string>()] = {
							param.second["Type"].as<std::string>(""), param.second["Value"].as<std::string>(),
							param.second["ShaderPath"].as<std::string>("") };
				if (found == records.end())
					records.push_back(std::move(key));
				else
					*found = std::move(key);
			}
			if (!StoreRecords(entity, records))
				throw std::invalid_argument("Invalid material slot override");
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}
}
