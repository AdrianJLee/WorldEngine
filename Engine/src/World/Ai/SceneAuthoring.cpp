#include "wldpch.h"

#include "World/Ai/SceneAuthoring.h"

#include "World/Ai/CommandRegistry.h"
#include "World/Ai/ClothCommands.h"
#include "World/Core/UUID.h"
#include "World/Core/WorldContext.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Components.h"
#include "World/Renderer/Tilemap.h"
#include "World/Scene/Entity.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Schema/Schema.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <sstream>

namespace World::Ai
{
	namespace fs = std::filesystem;
	using namespace World::Wui;

	namespace
	{
		std::string Arg(const std::map<std::string, std::string>& args, const char* key)
		{
			const auto it = args.find(key);
			return it == args.end() ? std::string() : it->second;
		}

		bool ParseFloats(const std::string& text, std::vector<float>& out)
		{
			std::string cleaned = text;
			for (char& c : cleaned)
			{
				if (c == '[' || c == ']' || c == '(' || c == ')')
					c = ' ';
			}
			std::stringstream ss(cleaned);
			std::string token;
			while (std::getline(ss, token, ','))
			{
				if (token.empty() || token.find_first_not_of(" \t") == std::string::npos)
					continue;
				try { out.push_back(std::stof(token)); }
				catch (...) { return false; }
			}
			return !out.empty();
		}

		bool ParseVec3(const std::string& text, glm::vec3& out)
		{
			std::vector<float> values;
			if (!ParseFloats(text, values) || values.size() != 3)
				return false;
			out = glm::vec3 { values[0], values[1], values[2] };
			return true;
		}

		JsonValue JsonFromSchemaValue(const Schema::Value& value);

		JsonValue JsonFromList(const Schema::ValueList& list)
		{
			JsonValue arr;
			arr.type = JsonValue::Type::Array;
			for (const auto& item : list)
				arr.Array.push_back(JsonFromSchemaValue(item));
			return arr;
		}

		JsonValue JsonFromMap(const Schema::ValueMap& map)
		{
			JsonValue obj;
			obj.type = JsonValue::Type::Object;
			for (const auto& kv : map)
				obj.Object.push_back({ kv.first, JsonFromSchemaValue(kv.second) });
			return obj;
		}
		JsonValue JsonFromSchemaValue(const Schema::Value& value)
		{
			if (std::holds_alternative<std::monostate>(value))
				return JsonValue::Null();
			if (const auto* v = std::get_if<bool>(&value)) return JsonValue::MakeBool(*v);
			if (const auto* v = std::get_if<int8_t>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<int16_t>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<int32_t>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<int64_t>(&value)) return JsonValue::MakeNumber(static_cast<double>(*v));
			if (const auto* v = std::get_if<uint8_t>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<uint16_t>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<uint32_t>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<uint64_t>(&value)) return JsonValue::MakeNumber(static_cast<double>(*v));
			if (const auto* v = std::get_if<float>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<double>(&value)) return JsonValue::MakeNumber(*v);
			if (const auto* v = std::get_if<std::string>(&value)) return JsonValue::MakeString(*v);
			if (const auto* v = std::get_if<glm::vec2>(&value))
			{
				JsonValue arr; arr.type = JsonValue::Type::Array;
				arr.Array.push_back(JsonValue::MakeNumber(v->x));
				arr.Array.push_back(JsonValue::MakeNumber(v->y));
				return arr;
			}
			if (const auto* v = std::get_if<glm::vec3>(&value))
			{
				JsonValue arr; arr.type = JsonValue::Type::Array;
				arr.Array.push_back(JsonValue::MakeNumber(v->x));
				arr.Array.push_back(JsonValue::MakeNumber(v->y));
				arr.Array.push_back(JsonValue::MakeNumber(v->z));
				return arr;
			}
			if (const auto* v = std::get_if<glm::vec4>(&value))
			{
				JsonValue arr; arr.type = JsonValue::Type::Array;
				for (int i = 0; i < 4; ++i) arr.Array.push_back(JsonValue::MakeNumber((*v)[i]));
				return arr;
			}
			if (const auto* v = std::get_if<glm::quat>(&value))
			{
				JsonValue arr; arr.type = JsonValue::Type::Array;
				arr.Array.push_back(JsonValue::MakeNumber(v->x));
				arr.Array.push_back(JsonValue::MakeNumber(v->y));
				arr.Array.push_back(JsonValue::MakeNumber(v->z));
				arr.Array.push_back(JsonValue::MakeNumber(v->w));
				return arr;
			}
			if (const auto* v = std::get_if<Schema::ValueList>(&value))
				return JsonFromList(*v);
			if (const auto* v = std::get_if<Schema::ValueMap>(&value))
				return JsonFromMap(*v);
			return JsonValue::Null();
		}

		bool ParseSchemaValue(const Schema::FieldSchema& field, const std::string& text,
			Schema::Value& out, std::string& error)
		{
			auto parseInt = [&](auto dummy) -> bool
			{
				using T = decltype(dummy);
				try { out = static_cast<T>(std::stoll(text)); return true; }
				catch (...) { error = "value must be an integer (got '" + text + "')"; return false; }
			};
			auto parseUInt = [&](auto dummy) -> bool
			{
				using T = decltype(dummy);
				try { out = static_cast<T>(std::stoull(text)); return true; }
				catch (...) { error = "value must be an unsigned integer (got '" + text + "')"; return false; }
			};

			switch (field.K)
			{
			case Schema::Kind::Bool:
				if (text == "true" || text == "1") { out = true; return true; }
				if (text == "false" || text == "0") { out = false; return true; }
				error = "value must be true/false";
				return false;
			case Schema::Kind::Int8: return parseInt(int8_t {});
			case Schema::Kind::Int16: return parseInt(int16_t {});
			case Schema::Kind::Int32: return parseInt(int32_t {});
			case Schema::Kind::Int64: return parseInt(int64_t {});
			case Schema::Kind::UInt8: return parseUInt(uint8_t {});
			case Schema::Kind::UInt16: return parseUInt(uint16_t {});
			case Schema::Kind::UInt32: return parseUInt(uint32_t {});
			case Schema::Kind::UInt64: return parseUInt(uint64_t {});
			case Schema::Kind::Float:
			case Schema::Kind::Double:
			{
				try
				{
					const double parsed = std::stod(text);
					out = (field.K == Schema::Kind::Float) ? Schema::Value(static_cast<float>(parsed)) : Schema::Value(parsed);
					return true;
				}
				catch (...) { error = "value must be a number (got '" + text + "')"; return false; }
			}
			case Schema::Kind::Vec2:
			case Schema::Kind::Vec3:
			case Schema::Kind::Vec4:
			{
				std::vector<float> values;
				if (!ParseFloats(text, values))
				{
					error = "value must be 'x,y,z' (got '" + text + "')";
					return false;
				}
				const size_t expected = field.K == Schema::Kind::Vec2 ? 2 : (field.K == Schema::Kind::Vec3 ? 3 : 4);
				if (values.size() != expected)
				{
					error = "value needs " + std::to_string(expected) + " components";
					return false;
				}
				if (field.K == Schema::Kind::Vec2) out = glm::vec2 { values[0], values[1] };
				else if (field.K == Schema::Kind::Vec3) out = glm::vec3 { values[0], values[1], values[2] };
				else out = glm::vec4 { values[0], values[1], values[2], values[3] };
				return true;
			}
			case Schema::Kind::Quat:
			{
				std::vector<float> values;
				if (!ParseFloats(text, values) || values.size() != 4)
				{
					error = "value must be 'x,y,z,w'";
					return false;
				}
				out = glm::quat { values[3], values[0], values[1], values[2] };
				return true;
			}
			case Schema::Kind::String:
			case Schema::Kind::Name:
			case Schema::Kind::Text:
			case Schema::Kind::Asset:
			{
				std::string value = text;
				if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
					value = value.substr(1, value.size() - 2);
				out = value;
				return true;
			}
			case Schema::Kind::Enum:
			{
				const Schema::EnumSchema* enumSchema = field.GetEnum();
				if (enumSchema)
				{
					for (const auto& entry : enumSchema->Values)
					{
						if (entry.first == text)
						{
							if (enumSchema->IsSigned) out = static_cast<int64_t>(entry.second);
							else out = static_cast<uint64_t>(entry.second);
							return true;
						}
					}
				}
				try
				{
					if (enumSchema && !enumSchema->IsSigned)
						out = static_cast<uint64_t>(std::stoull(text));
					else
						out = static_cast<int64_t>(std::stoll(text));
					return true;
				}
				catch (...)
				{
					error = "value must be a valid enum name or integer (got '" + text + "')";
					return false;
				}
			}
			default:
				error = "field kind does not support text assignment yet";
				return false;
			}
		}

		std::string ResolveComponentAlias(const std::string& name)
		{
			std::string lower = name;
			for (char& ch : lower)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

			if (lower == "buoyancy" || lower == "buoyancycomponent")
				return "BuoyancyComponent";
			if (lower == "vehicle" || lower == "vehiclecomponent")
				return "VehicleComponent";
			if (lower == "ragdoll" || lower == "ragdollcomponent")
				return "RagdollComponent";
			if (lower == "softbody" || lower == "soft_body" || lower == "softbodycomponent")
				return "SoftBodyComponent";
			if (lower == "destructible" || lower == "destructiblecomponent")
				return "DestructibleComponent";
			return std::string(ClothCommands::ComponentName(name));
		}

		const Schema::TypeSchema* FindSchema(Schema::SchemaRegistry& schemas, const std::string& name)
		{
			const std::string resolved = ResolveComponentAlias(name);
			if (const auto* found = schemas.Find(resolved))
				return found;
			for (const auto* schema : schemas.List(Schema::TypeCategory::Component))
			{
				if (!schema)
					continue;
				if (schema->Id.Name == resolved || schema->DisplayName == resolved)
					return schema;
				const size_t sep = schema->Id.Name.rfind("::");
				if (sep != std::string::npos && schema->Id.Name.substr(sep + 2) == resolved)
					return schema;
			}
			return nullptr;
		}

		const Schema::FieldSchema* FindField(const Schema::TypeSchema& schema, const std::string& name)
		{
			for (const auto& field : schema.Fields)
			{
				if (field.Name == name || field.Meta.DisplayName == name)
					return &field;
			}
			return nullptr;
		}

		void AppendComponentJson(JsonValue& components, const Schema::TypeSchema& schema, const void* instance)
		{
			const Schema::Value values = Schema::ReadStructValue(schema, instance);
			JsonValue obj;
			obj.type = JsonValue::Type::Object;
			if (const auto* map = std::get_if<Schema::ValueMap>(&values))
			{
				for (const auto& kv : *map)
					obj.Object.push_back({ kv.first, JsonFromSchemaValue(kv.second) });
			}
			components.Object.push_back({ schema.Id.Name, std::move(obj) });
		}

		JsonValue EntitySummary(Scene& scene, entt::entity handle)
		{
			JsonValue obj;
			obj.type = JsonValue::Type::Object;
			obj.Object.push_back({ "handle", JsonValue::MakeNumber(static_cast<uint32_t>(handle)) });

			const auto& registry = scene.GetRegistry();
			if (const auto* tag = registry.try_get<TagComponent>(handle))
				obj.Object.push_back({ "name", JsonValue::MakeString(StringPool::Get().NameOf(tag->Tag)) });
			if (const auto* uuid = registry.try_get<UUIDComponent>(handle))
				obj.Object.push_back({ "uuid", JsonValue::MakeString(std::to_string(static_cast<uint64_t>(uuid->ID))) });
			return obj;
		}
	}

	SceneAuthoring& SceneAuthoring::Get()
	{
		static SceneAuthoring instance;
		return instance;
	}

	void SceneAuthoring::Close()
	{
		m_Scene.reset();
		m_Package = Level::LevelPackage {};
		m_EntryPath.clear();
		m_Dirty = false;
	}

	std::string SceneAuthoring::ResolveEntryPath(const std::string& path) const
	{
		if (path.empty())
			return std::string();

		std::vector<fs::path> candidates;
		const fs::path raw = fs::u8path(path);
		if (raw.is_absolute())
			candidates.push_back(raw);
		else
		{
			candidates.push_back(Paths::ProjectDir() / raw);
			candidates.push_back(Paths::ProjectDir() / "assets" / raw);
			candidates.push_back(Paths::ProjectDir() / "assets" / "scenes" / raw);
			candidates.push_back(fs::current_path() / raw);
		}

		for (const fs::path& candidate : candidates)
		{
			if (fs::exists(candidate) && fs::is_regular_file(candidate))
				return candidate.string();
		}
		if (!raw.has_extension())
		{
			for (const fs::path& candidate : candidates)
			{
				fs::path withExt = candidate;
				withExt += ".wlevel";
				if (fs::exists(withExt) && fs::is_regular_file(withExt))
					return withExt.string();
			}
		}
		return std::string();
	}

	bool SceneAuthoring::Open(const std::string& path, std::string* outError)
	{
		const std::string resolved = ResolveEntryPath(path);
		if (resolved.empty())
		{
			if (outError) *outError = "level entry not found: '" + path + "' (expected assets/scenes/<Id>.wlevel)";
			return false;
		}

		auto context = std::make_unique<WorldContext>();
		Level::LevelPackage package;
		std::string loadError;
		if (!package.Load(fs::u8path(resolved), &loadError))
		{
			if (outError) *outError = "failed to load level package '" + resolved + "': " + loadError;
			return false;
		}

		Ref<Scene> scene = package.Instantiate(*context);
		if (!scene)
		{
			if (outError) *outError = "failed to instantiate level scene from '" + resolved + "'";
			return false;
		}

		m_Context = std::move(context);
		m_Package = std::move(package);
		m_Scene = std::move(scene);
		m_EntryPath = resolved;
		m_Dirty = false;
		return true;
	}

	bool SceneAuthoring::CreateLevel(const std::string& path, const std::string& id, std::string* outError)
	{
		const std::string levelId = id.empty() ? fs::u8path(path).stem().string() : id;
		if (levelId.empty())
		{
			if (outError) *outError = "level id is required";
			return false;
		}

		const fs::path given = fs::u8path(path);
		fs::path entry;
		if (given.is_absolute())
			entry = given;
		else if (given.parent_path().empty())
			entry = Paths::AssetRoot() / "scenes" / given;
		else
			entry = Paths::ProjectDir() / given;
		if (!entry.has_extension())
			entry += ".wlevel";

		std::error_code ec;
		fs::create_directories(entry.parent_path(), ec);

		auto context = std::make_unique<WorldContext>();
		std::string createError;
		if (!Level::LevelPackage::CreateEmpty(*context, entry, levelId, &createError))
		{
			if (outError) *outError = createError.empty() ? "failed to create level" : createError;
			return false;
		}
		return Open(entry.string(), outError);
	}

	bool SceneAuthoring::Save(std::string* outError)
	{
		if (!m_Scene || m_EntryPath.empty())
		{
			if (outError) *outError = "no active level; call scene.open or scene.create_level first";
			return false;
		}

		const fs::path entry = fs::u8path(m_EntryPath);
		m_Package.SetEntryPath(entry);
		const std::string levelName = m_Package.GetName().empty() ? m_Package.GetId() : m_Package.GetName();
		const uint32_t grid = m_Package.GetGridCellSize() == 0 ? 64u : m_Package.GetGridCellSize();
		m_Package.CaptureFromScene(*m_Scene, levelName, grid);

		std::string saveError;
		if (!m_Package.Save(entry, &saveError))
		{
			if (outError) *outError = "failed to save level '" + entry.string() + "': " + saveError;
			return false;
		}
		m_Dirty = false;
		return true;
	}

	Entity SceneAuthoring::ResolveEntity(const std::map<std::string, std::string>& args, std::string* outError)
	{
		if (!m_Scene)
		{
			if (outError) *outError = "no active level; call scene.open first";
			return Entity {};
		}

		const std::string handleText = Arg(args, "handle");
		const std::string uuidText = Arg(args, "uuid");
		const std::string nameText = Arg(args, "name");
		auto& registry = m_Scene->GetRegistry();

		if (!handleText.empty())
		{
			const auto handle = static_cast<entt::entity>(std::strtoul(handleText.c_str(), nullptr, 10));
			if (registry.valid(handle) && registry.all_of<TagComponent>(handle))
				return Entity(m_Scene.get(), handle);
			if (outError) *outError = "entity handle not found: " + handleText;
			return Entity {};
		}

		if (!uuidText.empty())
		{
			try
			{
				const uint64_t wanted = std::stoull(uuidText);
				for (auto handle : registry.view<UUIDComponent>())
				{
					if (static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID) == wanted)
						return Entity(m_Scene.get(), handle);
				}
			}
			catch (...) {}
			if (outError) *outError = "entity uuid not found: " + uuidText;
			return Entity {};
		}

		if (!nameText.empty())
		{
			std::vector<entt::entity> matches;
			for (auto handle : registry.view<TagComponent>())
			{
				if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == nameText)
					matches.push_back(handle);
			}
			if (matches.size() == 1)
				return Entity(m_Scene.get(), matches.front());
			if (matches.empty())
				if (outError) *outError = "entity name not found: " + nameText;
			if (matches.size() > 1)
				if (outError) *outError = "entity name is ambiguous (" + std::to_string(matches.size()) + " matches); use handle or uuid";
			return Entity {};
		}

		if (outError) *outError = "entity selector required: handle=<id>, uuid=<id> or name=<Tag>";
		return Entity {};
	}

	void SceneAuthoring::RegisterCommands(CommandRegistry& reg)
	{
		using Handler = std::function<bool(const std::map<std::string, std::string>&, std::string&, std::string&)>;
		auto add = [&](const char* name, const char* description, CommandEffect effect, const char* params, Handler handler)
		{
			CommandDescriptor desc;
			desc.name = name;
			desc.description = description;
			desc.effect = effect;
			desc.scope = CommandScope::Both;
			desc.owner = "engine";
			desc.paramsSchema = params;
			desc.resultSchema = "{\"type\":\"object\"}";
			desc.handler = std::move(handler);
			reg.RegisterCommand(std::move(desc));
		};
		auto addWrite = [&](const char* name, const char* description, const char* params, Handler handler)
		{
			add(name, description, CommandEffect::Write, params, std::move(handler));
		};
		auto addRead = [&](const char* name, const char* description, const char* params, Handler handler)
		{
			add(name, description, CommandEffect::Read, params, std::move(handler));
		};

		ClothCommands::RegisterAll([&](const char* name, const char* help, CommandEffect effect, const std::string& schema)
		{
			add(name, help, effect, schema.c_str(), [name](const auto& args, std::string& result, std::string& error)
			{
				return ClothCommands::Execute(name, args, SceneAuthoring::Get().GetScene(), {}, true, true, result, error);
			});
		});

		addWrite("scene.open", "Open a real level package (.wlevel) into the headless authoring scene.",
			R"raw({"type":"object","properties":{"path":{"type":"string"}},"required":["path"]})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.Open(Arg(args, "path"), &error))
					return false;

				JsonValue out; out.type = JsonValue::Type::Object;
				out.Object.push_back({ "opened", JsonValue::MakeString(self.EntryPath()) });
				out.Object.push_back({ "entity_count", JsonValue::MakeNumber(static_cast<double>(self.GetScene()->GetRegistry().view<TagComponent>().size())) });
				result = out.Dump();
				return true;
			});

		addWrite("scene.create_level", "Create and open a new level package (writes .wlevel + entities on disk).",
			R"raw({"type":"object","properties":{"path":{"type":"string"},"id":{"type":"string"}},"required":["path"]})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.CreateLevel(Arg(args, "path"), Arg(args, "id"), &error))
					return false;

				JsonValue out; out.type = JsonValue::Type::Object;
				out.Object.push_back({ "created", JsonValue::MakeString(self.EntryPath()) });
				out.Object.push_back({ "entity_count", JsonValue::MakeNumber(static_cast<double>(self.GetScene()->GetRegistry().view<TagComponent>().size())) });
				result = out.Dump();
				return true;
			});

		addWrite("scene.save", "Save the active headless level (regenerates .wlevel + levels/<Id>/entities/*.entity).",
			R"raw({"type":"object","properties":{}})raw",
			[](const std::map<std::string, std::string>&, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.Save(&error))
					return false;

				JsonValue out; out.type = JsonValue::Type::Object;
				out.Object.push_back({ "saved", JsonValue::MakeString(self.EntryPath()) });
				out.Object.push_back({ "entity_count", JsonValue::MakeNumber(static_cast<double>(self.GetScene()->GetRegistry().view<TagComponent>().size())) });
				result = out.Dump();
				return true;
			});

		addRead("scene.list", "List entities of the active headless level.",
			R"raw({"type":"object","properties":{}})raw",
			[](const std::map<std::string, std::string>&, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				JsonValue out; out.type = JsonValue::Type::Object;
				out.Object.push_back({ "entry", JsonValue::MakeString(self.EntryPath()) });
				out.Object.push_back({ "dirty", JsonValue::MakeBool(self.IsDirty()) });
				JsonValue arr; arr.type = JsonValue::Type::Array;
				for (auto handle : self.GetScene()->GetRegistry().view<TagComponent>())
					arr.Array.push_back(EntitySummary(*self.GetScene(), handle));
				out.Object.push_back({ "entities", std::move(arr) });
				result = out.Dump();
				return true;
			});

		addRead("scene.query", "List entities carrying a specific component type.",
			R"raw({"type":"object","properties":{"component":{"type":"string"}},"required":["component"]})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				const std::string componentName = Arg(args, "component");
				const Schema::TypeSchema* schema = FindSchema(self.GetScene()->GetContext().Schemas(), componentName);
				if (!schema || !schema->Storage) { error = "unknown component type: " + componentName; return false; }

				JsonValue out; out.type = JsonValue::Type::Object;
				out.Object.push_back({ "component", JsonValue::MakeString(schema->Id.Name) });
				JsonValue arr; arr.type = JsonValue::Type::Array;
				auto& registry = self.GetScene()->GetRegistry();
				auto* storage = registry.storage(schema->Storage->ComponentId);
				if (storage)
				{
					for (auto handle : registry.view<TagComponent>())
						if (storage->contains(handle))
							arr.Array.push_back(EntitySummary(*self.GetScene(), handle));
				}
				out.Object.push_back({ "entities", std::move(arr) });
				result = out.Dump();
				return true;
			});

		addRead("scene.get", "Get every schema component of an entity (handle/uuid/name selector).",
			R"raw({"type":"object","properties":{"handle":{"type":"string"},"uuid":{"type":"string"},"name":{"type":"string"}}})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				Entity target = self.ResolveEntity(args, &error);
				if (!target.IsValid())
					return false;

				JsonValue out = EntitySummary(*self.GetScene(), static_cast<entt::entity>(target));
				JsonValue components; components.type = JsonValue::Type::Object;
				auto& registry = self.GetScene()->GetRegistry();
				for (const auto* schema : self.GetScene()->GetContext().Schemas().List(Schema::TypeCategory::Component))
				{
					if (!schema || !schema->Storage)
						continue;
					auto* storage = registry.storage(schema->Storage->ComponentId);
					if (storage && storage->contains(static_cast<entt::entity>(target)))
						AppendComponentJson(components, *schema, storage->value(static_cast<entt::entity>(target)));
				}
				out.Object.push_back({ "components", std::move(components) });
				result = out.Dump();
				return true;
			});

		addWrite("scene.set", "Set a component field on an entity.",
			R"raw({"type":"object","properties":{"handle":{"type":"string"},"uuid":{"type":"string"},"name":{"type":"string"},"component":{"type":"string"},"property":{"type":"string"},"value":{"type":"string"}},"required":["property","value"]})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				Entity target = self.ResolveEntity(args, &error);
				if (!target.IsValid())
					return false;

				const std::string property = Arg(args, "property");
				const std::string valueText = Arg(args, "value");
				const std::string componentName = Arg(args, "component");
				const bool clothField = ClothCommands::IsCloth(componentName);
				if (property.empty())
				{
					error = "property is required";
					return false;
				}

				auto& registry = self.GetScene()->GetRegistry();
				const entt::entity handle = static_cast<entt::entity>(target);

				if (!clothField && property == "Tag")
				{
					auto* tag = registry.try_get<TagComponent>(handle);
					if (!tag) { error = "entity has no TagComponent"; return false; }
					tag->Tag = StringPool::Get().InternName(valueText);
					self.MarkDirty();
					result = "Tag='" + valueText + "'";
					return true;
				}

				for (const char* transformField : { "Location", "Rotation", "Scale" })
				{
					if (clothField || property != transformField)
						continue;
					glm::vec3 vec { 0.0f };
					if (!ParseVec3(valueText, vec)) { error = "value must be 'x,y,z'"; return false; }
					auto* transform = registry.try_get<TransformComponent>(handle);
					if (!transform) { error = "entity has no TransformComponent"; return false; }
					if (std::string(transformField) == "Location") transform->SetLocation(vec);
					else if (std::string(transformField) == "Rotation") transform->SetRotation(vec);
					else transform->SetScale(vec);
					self.MarkDirty();
					result = property + "=(" + valueText + ")";
					return true;
				}

				const Schema::TypeSchema* schema = nullptr;
				if (!componentName.empty())
				{
					schema = FindSchema(self.GetScene()->GetContext().Schemas(), componentName);
					if (!schema)
					{
						error = "unknown component type: " + componentName;
						return false;
					}
					if (!schema->Storage)
					{
						error = "component '" + schema->Id.Name + "' has no storage";
						return false;
					}
				}
				else
				{
					auto* mesh = registry.try_get<MeshRendererComponent>(handle);
					if (mesh)
					{
						if (property == "Material")
						{
							mesh->Material = AssetRef { valueText.empty() ? PathId() : StringPool::Get().InternPath(valueText), AssetId() };
							self.MarkDirty();
							result = "Material='" + valueText + "'";
							return true;
						}
						if (property == "Primitive")
						{
							try { mesh->Primitive = static_cast<MeshRendererComponent::PrimitiveShape>(std::stoi(valueText)); }
							catch (...) { error = "Primitive must be 0(Cube)/1(Sphere)/2(Plane)"; return false; }
							self.MarkDirty();
							result = "Primitive=" + valueText;
							return true;
						}
					}
					error = "component=<type> is required for property '" + property + "'";
					return false;
				}

				const Schema::FieldSchema* field = FindField(*schema, property);
				if (!field)
				{
					error = "component '" + schema->Id.Name + "' has no field '" + property + "'";
					return false;
				}
				auto* storage = registry.storage(schema->Storage->ComponentId);
				void* instance = storage && storage->contains(handle) ? storage->value(handle) : nullptr;
				if (!instance)
				{
					error = "entity does not have component '" + schema->Id.Name + "' (use scene.add_component first)";
					return false;
				}

				Schema::Value parsed;
				std::string parseError;
				const bool parsedOk = ClothCommands::IsCloth(schema->Id.Name) && field->K != Schema::Kind::Asset
					? ClothCommands::ParseNumericField(*field, valueText, parsed, parseError)
					: ParseSchemaValue(*field, valueText, parsed, parseError);
				if (!parsedOk)
				{
					error = parseError;
					return false;
				}
				if (!Schema::WriteSchemaField(*field, instance, parsed))
				{
					error = "schema rejected the value for '" + property + "'";
					return false;
				}
				self.MarkDirty();
				result = schema->Id.Name + "." + field->Name + "=" + JsonFromSchemaValue(parsed).Dump();
				return true;
			});

		addWrite("scene.add_component", "Add a schema component (including plugin components) to an entity.",
			R"raw({"type":"object","properties":{"handle":{"type":"string"},"uuid":{"type":"string"},"name":{"type":"string"},"component":{"type":"string"}},"required":["component"]})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				Entity target = self.ResolveEntity(args, &error);
				if (!target.IsValid())
					return false;

				const std::string componentName = Arg(args, "component");
				const Schema::TypeSchema* schema = FindSchema(self.GetScene()->GetContext().Schemas(), componentName);
				if (!schema || !schema->Storage)
				{
					error = "unknown component type: " + componentName;
					return false;
				}
				if (target.HasComponent(schema->Storage->ComponentId))
				{
					result = "already present: " + schema->Id.Name;
					return true;
				}
				target.AddComponent(schema->Storage->ComponentId);
				self.MarkDirty();
				result = "added " + schema->Id.Name;
				return true;
			});

		addWrite("scene.remove_component", "Remove a non-core schema component from an entity.",
			R"raw({"type":"object","properties":{"handle":{"type":"string"},"uuid":{"type":"string"},"name":{"type":"string"},"component":{"type":"string"}},"required":["component"]})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				Entity target = self.ResolveEntity(args, &error);
				if (!target.IsValid())
					return false;

				const std::string componentName = Arg(args, "component");
				const Schema::TypeSchema* schema = FindSchema(self.GetScene()->GetContext().Schemas(), componentName);
				if (!schema || !schema->Storage)
				{
					error = "unknown component type: " + componentName;
					return false;
				}
				if (schema->Core)
				{
					error = "component '" + schema->Id.Name + "' is core and cannot be removed";
					return false;
				}
				std::string reason;
				if (!target.CanRemoveComponent(schema->Storage->ComponentId, &reason))
				{
					error = "cannot remove component: " + reason;
					return false;
				}
				target.RemoveComponent(schema->Storage->ComponentId);
				self.MarkDirty();
				result = "removed " + schema->Id.Name;
				return true;
			});

		addWrite("scene.create_entity", "Create a real entity with Tag/UUID/Transform in the active level.",
			R"raw({"type":"object","properties":{"name":{"type":"string"},"location":{"type":"string"},"rotation":{"type":"string"},"scale":{"type":"string"}}})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				std::string name = Arg(args, "name");
				if (name.empty())
					name = "Entity";

				glm::vec3 location { 0.0f };
				glm::vec3 rotation { 0.0f };
				glm::vec3 scale { 1.0f };
				if (!Arg(args, "location").empty() && !ParseVec3(Arg(args, "location"), location)) { error = "location must be 'x,y,z'"; return false; }
				if (!Arg(args, "rotation").empty() && !ParseVec3(Arg(args, "rotation"), rotation)) { error = "rotation must be 'x,y,z'"; return false; }
				if (!Arg(args, "scale").empty() && !ParseVec3(Arg(args, "scale"), scale)) { error = "scale must be 'x,y,z'"; return false; }

				Scene* scene = self.GetScene();
				Entity entity = scene->CreateEntityShell(name);
				entity.AddComponent<TransformComponent>(location, rotation, scale);
				self.MarkDirty();

				result = EntitySummary(*scene, static_cast<entt::entity>(entity)).Dump();
				return true;
			});

		addWrite("scene.delete_entity", "Delete an entity from the active level.",
			R"raw({"type":"object","properties":{"handle":{"type":"string"},"uuid":{"type":"string"},"name":{"type":"string"}}})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				Entity target = self.ResolveEntity(args, &error);
				if (!target.IsValid())
					return false;

				const std::string summary = EntitySummary(*self.GetScene(), static_cast<entt::entity>(target)).Dump();
				Entity::DestroyEntity(self.GetScene(), target);
				self.GetScene()->FlushStructuralChanges();
				self.MarkDirty();
				result = summary;
				return true;
			});

		auto parseHexColorVec4 = [](const std::string& hexIn, glm::vec4 fallback) -> glm::vec4
		{
			std::string hex = hexIn;
			if (!hex.empty() && hex.front() == '#') hex.erase(0, 1);
			if (hex.size() == 6 || hex.size() == 8)
			{
				try
				{
					unsigned long val = std::stoul(hex, nullptr, 16);
					if (hex.size() == 6)
						return { ((val >> 16) & 0xFF) / 255.0f, ((val >> 8) & 0xFF) / 255.0f, (val & 0xFF) / 255.0f, 1.0f };
					return { ((val >> 24) & 0xFF) / 255.0f, ((val >> 16) & 0xFF) / 255.0f, ((val >> 8) & 0xFF) / 255.0f, (val & 0xFF) / 255.0f };
				}
				catch (...) {}
			}
			return fallback;
		};

		addWrite("scene.spawn_whitebox", "Create a 3D procedural whitebox entity (Box, Cylinder, Sphere, Stairs, Wedge, Arch) with color and static collider in one step.",
			R"raw({"type":"object","properties":{"name":{"type":"string"},"shape":{"type":"string"},"location":{"type":"string"},"scale":{"type":"string"},"color":{"type":"string"},"collider":{"type":"string"}}})raw",
			[parseHexColorVec4](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				std::string name = Arg(args, "name");
				if (name.empty()) name = "Whitebox";
				std::string shape = Arg(args, "shape");
				for (char& c : shape) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

				glm::vec3 loc { 0.0f };
				glm::vec3 dims { 2.0f, 2.0f, 2.0f };
				if (!Arg(args, "location").empty() && !ParseVec3(Arg(args, "location"), loc)) { error = "location must be 'x,y,z'"; return false; }
				if (!Arg(args, "scale").empty() && !ParseVec3(Arg(args, "scale"), dims)) { error = "scale must be 'x,y,z'"; return false; }

				const glm::vec4 col = parseHexColorVec4(Arg(args, "color"), { 0.72f, 0.75f, 0.80f, 1.0f });
				const std::string colArg = Arg(args, "collider");
				const bool withCollider = (colArg != "false" && colArg != "0");

				Scene* scene = self.GetScene();
				Entity entity = scene->CreateEntityShell(name);
				entity.AddComponent<TransformComponent>(loc);
				auto& wb = entity.AddComponent<WhiteboxComponent>();
				if (shape == "cylinder" || shape == "1") wb.Shape = 1;
				else if (shape == "sphere" || shape == "2") wb.Shape = 2;
				else if (shape == "stairs" || shape == "3") wb.Shape = 3;
				else if (shape == "wedge" || shape == "ramp" || shape == "4") wb.Shape = 4;
				else if (shape == "arch" || shape == "5") wb.Shape = 5;
				else wb.Shape = 0;
				wb.Dimensions = glm::max(dims, glm::vec3(0.1f));
				wb.GenerateCollision = withCollider ? 1 : 0;

				auto& mr = entity.AddComponent<MeshRendererComponent>();
				mr.Color = col;

				if (withCollider)
				{
					auto& rb = entity.AddComponent<RigidBody3DComponent>();
					rb.Type = RigidBody3DComponent::MotionType::Static;
					auto& bc = entity.AddComponent<BoxCollider3DComponent>();
					bc.HalfExtents = wb.Dimensions * 0.5f;
				}
				self.MarkDirty();
				result = EntitySummary(*scene, static_cast<entt::entity>(entity)).Dump();
				return true;
			});

		addWrite("scene.spawn_sprite2d", "Create a 2D Sprite entity with texture, transform, tint color, sorting order, and optional Box2D collider in one step.",
			R"raw({"type":"object","properties":{"name":{"type":"string"},"texture":{"type":"string"},"location":{"type":"string"},"scale":{"type":"string"},"color":{"type":"string"},"sorting_order":{"type":"string"},"collider":{"type":"string"}}})raw",
			[parseHexColorVec4](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				std::string name = Arg(args, "name");
				if (name.empty()) name = "Sprite2D";
				const std::string tex = Arg(args, "texture");

				glm::vec3 loc { 0.0f };
				glm::vec3 scale { 1.0f, 1.0f, 1.0f };
				if (!Arg(args, "location").empty() && !ParseVec3(Arg(args, "location"), loc)) { error = "location must be 'x,y,z'"; return false; }
				if (!Arg(args, "scale").empty() && !ParseVec3(Arg(args, "scale"), scale)) { error = "scale must be 'x,y,z'"; return false; }

				const glm::vec4 col = parseHexColorVec4(Arg(args, "color"), { 1.0f, 1.0f, 1.0f, 1.0f });
				int32_t order = 0;
				if (!Arg(args, "sorting_order").empty())
				{
					try { order = std::stoi(Arg(args, "sorting_order")); } catch (...) {}
				}

				Scene* scene = self.GetScene();
				Entity entity = scene->CreateEntityShell(name);
				entity.AddComponent<TransformComponent>(loc, glm::vec3(0.0f), scale);
				auto& sp = entity.AddComponent<SpriteComponent>(col);
				if (!tex.empty()) sp.Texture = AssetRef::FromPath(tex);
				sp.OrderInLayer = order;

				const std::string colliderMode = Arg(args, "collider");
				if (colliderMode == "static" || colliderMode == "dynamic" || colliderMode == "sensor" || colliderMode == "box")
				{
					auto& rb = entity.AddComponent<RigidBody2DComponent>();
					rb.Type = (colliderMode == "dynamic") ? RigidBody2DComponent::BodyType::Dynamic : RigidBody2DComponent::BodyType::Static;
					rb.FixedRotation = true;
					
					auto& bc = entity.AddComponent<BoxCollider2DComponent>();
					bc.Size = { 0.5f, 0.5f };
					bc.IsSensor = (colliderMode == "sensor");
				}
				self.MarkDirty();
				result = EntitySummary(*scene, static_cast<entt::entity>(entity)).Dump();
				return true;
			});

		addWrite("scene.spawn_tilemap2d", "Create a 2D Tilemap entity and optional .wtilemap asset with floor fill and solid border walls in one step.",
			R"raw({"type":"object","properties":{"name":{"type":"string"},"width":{"type":"string"},"height":{"type":"string"},"cell_size":{"type":"string"},"atlas":{"type":"string"},"fill_tile":{"type":"string"},"border_tile":{"type":"string"}}})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				std::string name = Arg(args, "name");
				if (name.empty()) name = "LevelTilemap";
				uint32_t w = 16, h = 16;
				float cellSize = 1.0f;
				if (!Arg(args, "width").empty()) { try { w = static_cast<uint32_t>(std::stoul(Arg(args, "width"))); } catch (...) {} }
				if (!Arg(args, "height").empty()) { try { h = static_cast<uint32_t>(std::stoul(Arg(args, "height"))); } catch (...) {} }
				if (!Arg(args, "cell_size").empty()) { try { cellSize = std::stof(Arg(args, "cell_size")); } catch (...) {} }
				const std::string atlas = Arg(args, "atlas");

				Scene* scene = self.GetScene();
				Entity entity = scene->CreateEntityShell(name);
				entity.AddComponent<TransformComponent>(glm::vec3(0.0f));
				auto& tmc = entity.AddComponent<TilemapComponent>();
				tmc.CellSize = glm::vec2(cellSize, cellSize);
				tmc.GenerateCollision = true;

				auto tm = std::make_shared<Tilemap>(name, std::max(1u, w), std::max(1u, h), atlas);
				tm->SetCellSize(glm::vec2(cellSize, cellSize));
				if (!Arg(args, "fill_tile").empty())
				{
					try
					{
						const uint16_t fillId = static_cast<uint16_t>(std::stoul(Arg(args, "fill_tile")));
						if (fillId > 0) tm->FillRect(0, 0, w - 1, h - 1, fillId, false);
					}
					catch (...) {}
				}
				if (!Arg(args, "border_tile").empty())
				{
					try
					{
						const uint16_t borderId = static_cast<uint16_t>(std::stoul(Arg(args, "border_tile")));
						if (borderId > 0 && w >= 2 && h >= 2)
						{
							tm->FillRect(0, 0, w - 1, 0, borderId, true);
							tm->FillRect(0, h - 1, w - 1, h - 1, borderId, true);
							tm->FillRect(0, 0, 0, h - 1, borderId, true);
							tm->FillRect(w - 1, 0, w - 1, h - 1, borderId, true);
						}
					}
					catch (...) {}
				}
				const std::string relPath = "tilemaps/" + name + ".wtilemap";
				const fs::path fullPath = Paths::AssetRoot() / relPath;
				std::error_code ec;
				fs::create_directories(fullPath.parent_path(), ec);
				tm->SaveToFile(fullPath.string());
				Tilemap::RegisterInCache(relPath, tm);
				tmc.Tilemap = AssetRef::FromPath(relPath);

				self.MarkDirty();
				result = EntitySummary(*scene, static_cast<entt::entity>(entity)).Dump();
				return true;
			});

				addWrite("scene.spawn_light", "Create a 2D or 3D light or environment entity ('directional', 'point', 'spot', 'area', 'reflection_probe', 'gi_probe', 'volumetric_fog', 'lighting_settings', 'point2d', 'global2d', 'ambient') in one step.",
			R"raw({"type":"object","properties":{"name":{"type":"string"},"type":{"type":"string","description":"directional, point, spot, area, reflection_probe, gi_probe, volumetric_fog, lighting_settings, point2d, global2d, ambient"},"location":{"type":"string","description":"Position 'x,y,z'"},"direction":{"type":"string","description":"Orientation 'x,y,z' for directional or spot light"},"color":{"type":"string","description":"Hex or rgba color"},"intensity":{"type":"string","description":"Radiance, bounce, or intensity multiplier"},"radius":{"type":"string","description":"Radius or range in meters"},"cast_shadow":{"type":"string","description":"Whether to cast shadows ('true'/'false')"},"angles":{"type":"string","description":"inner,outer cone angles in degrees for spot light"},"dimensions":{"type":"string","description":"width,height in meters for area light"},"shape":{"type":"string","description":"rect, disk, or tube for area light"},"extents":{"type":"string","description":"x,y,z half-extents in meters for reflection or GI probe"},"blend_distance":{"type":"string","description":"Boundary smooth falloff margin in meters for probes"},"grid":{"type":"string","description":"grid resolution 'x,y,z' for GI probe volume"},"density":{"type":"string","description":"Base density for volumetric fog"},"anisotropy":{"type":"string","description":"Phase anisotropy [-1..1] for volumetric fog"},"exposure":{"type":"string","description":"EV compensation in stops [-6..6] for lighting settings"}}})raw",
			[parseHexColorVec4](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				std::string name = Arg(args, "name");
				if (name.empty()) name = "Light";
				std::string type = Arg(args, "type");
				for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

				glm::vec3 loc { 0.0f, 5.0f, 0.0f };
				if (!Arg(args, "location").empty() && !ParseVec3(Arg(args, "location"), loc)) { error = "location must be 'x,y,z'"; return false; }
				const glm::vec4 col = parseHexColorVec4(Arg(args, "color"), { 1.0f, 0.98f, 0.92f, 1.0f });
				float intensity = 1.0f;
				float radius = 10.0f;
				if (!Arg(args, "intensity").empty()) { try { intensity = std::stof(Arg(args, "intensity")); } catch (...) {} }
				if (!Arg(args, "radius").empty()) { try { radius = std::stof(Arg(args, "radius")); } catch (...) {} }

				auto parseBool = [](const std::string& val, bool defaultVal) -> bool {
					if (val.empty()) return defaultVal;
					std::string s = val;
					for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					return s == "true" || s == "1" || s == "yes" || s == "on";
				};
				const std::string shadowArg = Arg(args, "cast_shadow");

				Scene* scene = self.GetScene();
				Entity entity = scene->CreateEntityShell(name);
				entity.AddComponent<TransformComponent>(loc);
				if (type == "point2d")
				{
					auto& pl = entity.AddComponent<PointLight2DComponent>();
					pl.Color = glm::vec3(col);
					pl.Intensity = intensity;
					pl.OuterRadius = radius;
				}
				else if (type == "global2d")
				{
					auto& gl = entity.AddComponent<GlobalLight2DComponent>();
					gl.Color = glm::vec3(col);
					gl.Intensity = intensity;
				}
				else if (type == "point")
				{
					auto& pl = entity.AddComponent<PointLightComponent>();
					pl.Color = glm::vec3(col);
					pl.Intensity = intensity;
					pl.Range = radius;
					if (!shadowArg.empty()) pl.CastShadow = parseBool(shadowArg, pl.CastShadow);
				}
				else if (type == "spot")
				{
					auto& sl = entity.AddComponent<SpotLight3DComponent>();
					sl.Color = glm::vec3(col);
					sl.Intensity = intensity;
					if (!Arg(args, "radius").empty()) sl.Range = radius;
					if (!shadowArg.empty()) sl.CastShadow = parseBool(shadowArg, sl.CastShadow);
					if (!Arg(args, "angles").empty())
					{
						float inner = 20.0f, outer = 35.0f;
						if (std::sscanf(Arg(args, "angles").c_str(), "%f,%f", &inner, &outer) >= 1)
						{
							sl.InnerConeAngle = inner;
							sl.OuterConeAngle = (outer > inner ? outer : inner + 5.0f);
						}
					}
				}
				else if (type == "area")
				{
					auto& al = entity.AddComponent<AreaLightComponent>();
					al.Color = glm::vec3(col);
					al.Intensity = (!Arg(args, "intensity").empty() ? intensity : 4.0f);
					if (!Arg(args, "radius").empty()) al.Range = radius;
					if (!shadowArg.empty()) al.SetCastShadow(parseBool(shadowArg, al.CastsShadow()));
					if (!Arg(args, "dimensions").empty())
					{
						float w = 2.0f, h = 2.0f;
						if (std::sscanf(Arg(args, "dimensions").c_str(), "%f,%f", &w, &h) >= 2)
						{
							al.Width = w;
							al.Height = h;
						}
					}
					std::string shape = Arg(args, "shape");
					for (char& c : shape) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					if (shape == "disk") al.Shape = 1;
					else if (shape == "tube") al.Shape = 2;
					else al.Shape = 0;
				}
				else if (type == "reflection_probe" || type == "probe")
				{
					auto& rp = entity.AddComponent<ReflectionProbeComponent>();
					rp.Intensity = intensity;
					if (!Arg(args, "extents").empty()) ParseVec3(Arg(args, "extents"), rp.Extents);
					if (!Arg(args, "radius").empty()) rp.Extents = glm::vec3(radius);
					if (!Arg(args, "blend_distance").empty()) { try { rp.BlendDistance = std::stof(Arg(args, "blend_distance")); } catch (...) {} }
				}
				else if (type == "gi_probe" || type == "ddgi")
				{
					auto& gp = entity.AddComponent<GIProbeVolumeComponent>();
					gp.BounceIntensity = intensity;
					if (!Arg(args, "extents").empty()) ParseVec3(Arg(args, "extents"), gp.Extents);
					if (!Arg(args, "radius").empty()) gp.Extents = glm::vec3(radius);
					if (!Arg(args, "blend_distance").empty()) { try { gp.BlendDistance = std::stof(Arg(args, "blend_distance")); } catch (...) {} }
					if (!Arg(args, "grid").empty())
					{
						float gx = 6, gy = 4, gz = 6;
						if (std::sscanf(Arg(args, "grid").c_str(), "%f,%f,%f", &gx, &gy, &gz) >= 3)
						{
							gp.GridCountX = static_cast<uint8_t>(std::clamp(static_cast<int>(gx), 2, 16));
							gp.GridCountY = static_cast<uint8_t>(std::clamp(static_cast<int>(gy), 2, 16));
							gp.GridCountZ = static_cast<uint8_t>(std::clamp(static_cast<int>(gz), 2, 16));
						}
					}
				}
				else if (type == "volumetric_fog" || type == "fog")
				{
					auto& vf = entity.AddComponent<VolumetricFogComponent>();
					vf.ScatteringColor = glm::vec3(col);
					if (!Arg(args, "density").empty()) { try { vf.Density = std::stof(Arg(args, "density")); } catch (...) {} }
					if (!Arg(args, "radius").empty()) vf.MaxDistance = radius;
					if (!Arg(args, "anisotropy").empty()) { try { vf.Anisotropy = std::stof(Arg(args, "anisotropy")); } catch (...) {} }
				}
				else if (type == "lighting_settings" || type == "hdr" || type == "postprocess")
				{
					auto& ls = entity.AddComponent<LightingSettingsComponent>();
					if (!Arg(args, "exposure").empty()) { try { ls.ExposureEV = std::stof(Arg(args, "exposure")); } catch (...) {} }
					if (!Arg(args, "ao_intensity").empty()) { try { ls.AoIntensity = std::stof(Arg(args, "ao_intensity")); } catch (...) {} }
					if (!Arg(args, "bloom_intensity").empty()) { try { ls.BloomIntensity = std::stof(Arg(args, "bloom_intensity")); } catch (...) {} }
				}
				else if (type == "ambient")
				{
					auto& al = entity.AddComponent<AmbientLightComponent>();
					al.Color = glm::vec3(col);
					al.Intensity = intensity;
				}
				else
				{
					auto& dl = entity.AddComponent<DirectionalLightComponent>();
					dl.Color = glm::vec3(col);
					dl.Intensity = intensity;
					if (!shadowArg.empty()) dl.CastShadow = parseBool(shadowArg, dl.CastShadow);
					if (!Arg(args, "direction").empty())
					{
						glm::vec3 dir { -0.85f, -0.15f, -0.5f };
						if (ParseVec3(Arg(args, "direction"), dir) && glm::length(dir) > 1e-4f)
						{
							dl.Direction = glm::normalize(dir);
						}
					}
				}
				self.MarkDirty();
				result = EntitySummary(*scene, static_cast<entt::entity>(entity)).Dump();
				return true;
			});

		addWrite("scene.spawn_physics", "Create a 3D advanced physics entity ('Buoyancy', 'Vehicle', 'Ragdoll', 'SoftBody', 'Destructible') in one step.",
			R"raw({"type":"object","properties":{"name":{"type":"string"},"type":{"type":"string","description":"Buoyancy, Vehicle, Ragdoll, SoftBody, or Destructible (Component suffix optional)"},"location":{"type":"string","description":"Position 'x,y,z'"},"scale":{"type":"string","description":"Dimensions or scale 'x,y,z'"},"mass":{"type":"string","description":"Rigid body or ragdoll mass in kg"},"fluid_density":{"type":"string"},"buoyancy_scale":{"type":"string"},"linear_drag":{"type":"string"},"angular_drag":{"type":"string"},"water_level_y":{"type":"string"},"flow_velocity":{"type":"string"},"wheelbase":{"type":"string"},"track_width":{"type":"string"},"wheel_radius":{"type":"string"},"suspension_rest_length":{"type":"string"},"suspension_frequency":{"type":"string"},"suspension_damping":{"type":"string"},"max_engine_torque":{"type":"string"},"max_brake_torque":{"type":"string"},"max_steer_angle":{"type":"string"},"drive_mode":{"type":"string"},"height":{"type":"string"},"shoulder_width":{"type":"string"},"swing_limit":{"type":"string"},"twist_limit":{"type":"string"},"pose_stiffness":{"type":"string"},"joint_damping":{"type":"string"},"preset":{"type":"string"},"state":{"type":"string"},"self_collision":{"type":"string"},"pelvis_impulse":{"type":"string"},"pressure":{"type":"string"},"edge_compliance":{"type":"string"},"bend_compliance":{"type":"string"},"vertex_mass":{"type":"string"},"linear_damping":{"type":"string"},"restitution":{"type":"string"},"friction":{"type":"string"},"wind_force":{"type":"string"},"shape":{"type":"string"},"grid_resolution":{"type":"string"},"solver_iterations":{"type":"string"},"pin_top_corners":{"type":"string"},"damage_threshold":{"type":"string"},"explosion_impulse":{"type":"string"},"debris_lifetime":{"type":"string"},"chunk_mass_scale":{"type":"string"},"inherit_velocity_scale":{"type":"string"},"fracture_radius":{"type":"string"},"fracture_seed":{"type":"string"},"chunk_count":{"type":"string"},"trigger_on_impact":{"type":"string"}},"required":["type"]})raw",
			[](const std::map<std::string, std::string>& args, std::string& result, std::string& error)
			{
				auto& self = SceneAuthoring::Get();
				if (!self.IsOpen()) { error = "no active level; call scene.open first"; return false; }

				std::string type = Arg(args, "type");
				for (char& ch : type)
					ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

				const bool isBuoyancy = (type == "buoyancy" || type == "buoyancycomponent");
				const bool isVehicle = (type == "vehicle" || type == "vehiclecomponent");
				const bool isRagdoll = (type == "ragdoll" || type == "ragdollcomponent");
				const bool isSoftBody = (type == "softbody" || type == "soft_body" || type == "softbodycomponent");
				const bool isDestructible = (type == "destructible" || type == "destructiblecomponent");
				if (!isBuoyancy && !isVehicle && !isRagdoll && !isSoftBody && !isDestructible)
				{
					error = "unknown physics type: '" + Arg(args, "type") + "' (expected Buoyancy, Vehicle, Ragdoll, SoftBody, or Destructible)";
					return false;
				}

				glm::vec3 loc { 0.0f, 1.0f, 0.0f };
				glm::vec3 scale { 1.0f, 1.0f, 1.0f };
				const bool hasScale = !Arg(args, "scale").empty();
				if (!Arg(args, "location").empty() && !ParseVec3(Arg(args, "location"), loc)) { error = "location must be 'x,y,z'"; return false; }
				if (hasScale && !ParseVec3(Arg(args, "scale"), scale)) { error = "scale must be 'x,y,z'"; return false; }
				scale = glm::max(scale, glm::vec3(0.05f));

				auto tryParseFloat = [&](const char* key, float& target, float minVal, float maxVal)
				{
					const std::string raw = Arg(args, key);
					if (raw.empty()) return;
					try { target = std::clamp(std::stof(raw), minVal, maxVal); } catch (...) {}
				};
				auto parseBoolFlag = [](const std::string& raw, uint8_t fallback) -> uint8_t
				{
					if (raw.empty()) return fallback;
					std::string lower = raw;
					for (char& ch : lower)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") return 1u;
					if (lower == "false" || lower == "0" || lower == "no" || lower == "off") return 0u;
					return fallback;
				};

				std::string name = Arg(args, "name");
				if (name.empty())
				{
					if (isBuoyancy) name = "BuoyancyBody";
					else if (isVehicle) name = "Vehicle";
					else if (isRagdoll) name = "Ragdoll";
					else if (isSoftBody) name = "SoftBody";
					else name = "Destructible";
				}

				Scene* scene = self.GetScene();
				Entity entity = scene->CreateEntityShell(name);
				if (isBuoyancy)
				{
					entity.AddComponent<TransformComponent>(loc, glm::vec3(0.0f), scale);
					auto& rb = entity.AddComponent<RigidBody3DComponent>();
					rb.Type = RigidBody3DComponent::MotionType::Dynamic;
					rb.Mass = 10.0f;
					tryParseFloat("mass", rb.Mass, 0.01f, 100000.0f);
					auto& bc = entity.AddComponent<BoxCollider3DComponent>();
					bc.HalfExtents = glm::vec3(0.5f);

					auto& buoyancy = entity.AddComponent<BuoyancyComponent>();
					tryParseFloat("fluid_density", buoyancy.FluidDensity, 10.0f, 10000.0f);
					tryParseFloat("buoyancy_scale", buoyancy.BuoyancyScale, 0.0f, 10.0f);
					tryParseFloat("linear_drag", buoyancy.LinearDrag, 0.0f, 50.0f);
					tryParseFloat("angular_drag", buoyancy.AngularDrag, 0.0f, 50.0f);
					tryParseFloat("water_level_y", buoyancy.WaterLevelY, -10000.0f, 10000.0f);
					if (!Arg(args, "flow_velocity").empty())
						ParseVec3(Arg(args, "flow_velocity"), buoyancy.FlowVelocity);
				}
				else if (isVehicle)
				{
					entity.AddComponent<TransformComponent>(loc);
					auto& rb = entity.AddComponent<RigidBody3DComponent>();
					rb.Type = RigidBody3DComponent::MotionType::Dynamic;
					rb.Mass = 1200.0f;
					tryParseFloat("mass", rb.Mass, 1.0f, 100000.0f);
					auto& bc = entity.AddComponent<BoxCollider3DComponent>();
					bc.HalfExtents = hasScale ? (scale * 0.5f) : glm::vec3(0.9f, 0.45f, 2.1f);

					auto& vehicle = entity.AddComponent<VehicleComponent>();
					tryParseFloat("wheelbase", vehicle.Wheelbase, 0.5f, 20.0f);
					tryParseFloat("track_width", vehicle.TrackWidth, 0.5f, 10.0f);
					tryParseFloat("wheel_radius", vehicle.WheelRadius, 0.1f, 3.0f);
					tryParseFloat("suspension_rest_length", vehicle.SuspensionRestLength, 0.05f, 2.0f);
					tryParseFloat("suspension_frequency", vehicle.SuspensionFrequency, 0.5f, 10.0f);
					tryParseFloat("suspension_damping", vehicle.SuspensionDamping, 0.1f, 2.0f);
					tryParseFloat("max_engine_torque", vehicle.MaxEngineTorque, 0.0f, 10000.0f);
					tryParseFloat("max_brake_torque", vehicle.MaxBrakeTorque, 0.0f, 20000.0f);
					tryParseFloat("max_steer_angle", vehicle.MaxSteerAngleDeg, 5.0f, 60.0f);
					std::string driveMode = Arg(args, "drive_mode");
					for (char& ch : driveMode)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					if (driveMode == "rwd" || driveMode == "1") vehicle.DriveMode = 1u;
					else if (driveMode == "fwd" || driveMode == "2") vehicle.DriveMode = 2u;
					else if (driveMode == "awd" || driveMode == "0") vehicle.DriveMode = 0u;
				}
				else if (isRagdoll)
				{
					entity.AddComponent<TransformComponent>(loc);
					auto& ragdoll = entity.AddComponent<RagdollComponent>();
					tryParseFloat("mass", ragdoll.TotalMass, 5.0f, 500.0f);
					tryParseFloat("height", ragdoll.Height, 0.4f, 5.0f);
					tryParseFloat("shoulder_width", ragdoll.ShoulderWidth, 0.15f, 2.0f);
					tryParseFloat("swing_limit", ragdoll.SwingLimitDeg, 5.0f, 120.0f);
					tryParseFloat("twist_limit", ragdoll.TwistLimitDeg, 5.0f, 90.0f);
					tryParseFloat("pose_stiffness", ragdoll.PoseStiffness, 0.0f, 1000.0f);
					tryParseFloat("joint_damping", ragdoll.JointDamping, 0.0f, 50.0f);
					if (!Arg(args, "pelvis_impulse").empty())
						ParseVec3(Arg(args, "pelvis_impulse"), ragdoll.PelvisImpulse);
					std::string preset = Arg(args, "preset");
					for (char& ch : preset)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					if (preset == "quadruped" || preset == "1") ragdoll.Preset = 1u;
					else if (preset == "chain" || preset == "articulatedchain" || preset == "2") ragdoll.Preset = 2u;
					else if (preset == "humanoid" || preset == "0") ragdoll.Preset = 0u;
					std::string state = Arg(args, "state");
					for (char& ch : state)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					if (state == "kinematic" || state == "inactive" || state == "0") ragdoll.State = 0u;
					else if (state == "powered" || state == "poweredragdoll" || state == "2") ragdoll.State = 2u;
					else if (state == "dynamic" || state == "dynamicragdoll" || state == "1") ragdoll.State = 1u;
					ragdoll.SelfCollision = parseBoolFlag(Arg(args, "self_collision"), ragdoll.SelfCollision);
				}
				else if (isSoftBody)
				{
					entity.AddComponent<TransformComponent>(loc, glm::vec3(0.0f), scale);
					auto& softBody = entity.AddComponent<SoftBodyComponent>();
					tryParseFloat("pressure", softBody.Pressure, 0.0f, 50000.0f);
					tryParseFloat("edge_compliance", softBody.EdgeCompliance, 0.0f, 1.0f);
					tryParseFloat("bend_compliance", softBody.BendCompliance, 0.0f, 1.0f);
					tryParseFloat("vertex_mass", softBody.VertexMass, 0.01f, 50.0f);
					tryParseFloat("linear_drag", softBody.LinearDamping, 0.0f, 10.0f);
					tryParseFloat("linear_damping", softBody.LinearDamping, 0.0f, 10.0f);
					tryParseFloat("restitution", softBody.Restitution, 0.0f, 1.0f);
					tryParseFloat("friction", softBody.Friction, 0.0f, 1.0f);
					if (!Arg(args, "wind_force").empty())
						ParseVec3(Arg(args, "wind_force"), softBody.WindForce);
					std::string shape = Arg(args, "shape");
					for (char& ch : shape)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					if (shape == "cube" || shape == "lattice" || shape == "1") softBody.ShapePreset = 1u;
					else if (shape == "cloth" || shape == "patch" || shape == "2") softBody.ShapePreset = 2u;
					else if (shape == "sphere" || shape == "0") softBody.ShapePreset = 0u;
					if (!Arg(args, "grid_resolution").empty())
					{
						try { softBody.GridResolution = static_cast<uint8_t>(std::clamp(std::stoi(Arg(args, "grid_resolution")), 3, 12)); } catch (...) {}
					}
					if (!Arg(args, "solver_iterations").empty())
					{
						try { softBody.SolverIterations = static_cast<uint8_t>(std::clamp(std::stoi(Arg(args, "solver_iterations")), 1, 20)); } catch (...) {}
					}
					softBody.PinTopCorners = parseBoolFlag(Arg(args, "pin_top_corners"), softBody.PinTopCorners);
				}
				else
				{
					entity.AddComponent<TransformComponent>(loc, glm::vec3(0.0f), scale);
					auto& rb = entity.AddComponent<RigidBody3DComponent>();
					rb.Type = RigidBody3DComponent::MotionType::Dynamic;
					rb.Mass = 10.0f;
					tryParseFloat("mass", rb.Mass, 0.01f, 100000.0f);
					auto& bc = entity.AddComponent<BoxCollider3DComponent>();
					bc.HalfExtents = glm::vec3(0.5f);

					auto& destructible = entity.AddComponent<DestructibleComponent>();
					tryParseFloat("damage_threshold", destructible.DamageThreshold, 0.1f, 10000.0f);
					tryParseFloat("explosion_impulse", destructible.ExplosionImpulse, 0.0f, 500.0f);
					tryParseFloat("debris_lifetime", destructible.DebrisLifetime, 0.0f, 300.0f);
					tryParseFloat("chunk_mass_scale", destructible.ChunkMassScale, 0.1f, 10.0f);
					tryParseFloat("inherit_velocity_scale", destructible.InheritVelocityScale, 0.0f, 2.0f);
					tryParseFloat("fracture_radius", destructible.FractureRadius, 0.1f, 50.0f);
					if (!Arg(args, "fracture_seed").empty())
					{
						try { destructible.FractureSeed = static_cast<uint32_t>(std::stoul(Arg(args, "fracture_seed"))); } catch (...) {}
					}
					if (!Arg(args, "chunk_count").empty())
					{
						try { destructible.ChunkCount = static_cast<uint8_t>(std::clamp(std::stoi(Arg(args, "chunk_count")), 4, 32)); } catch (...) {}
					}
					destructible.TriggerOnImpact = parseBoolFlag(Arg(args, "trigger_on_impact"), destructible.TriggerOnImpact);
				}

				self.MarkDirty();
				result = EntitySummary(*scene, static_cast<entt::entity>(entity)).Dump();
				return true;
			});
	}
}
