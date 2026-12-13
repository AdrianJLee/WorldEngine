#include "wldpch.h"
#include "World/Script/Bindings/BindComponentAccess.h"

#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauHeaders.h"
#include "World/Script/Vm/ScriptBindingContext.h"

#include <array>
#include <cmath>
#include <cstring>
#include <string_view>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace World
{
	namespace
	{
		constexpr std::size_t kMaxNestedProxyDepth = 4;

		struct ComponentProxy
		{
			Entity Owner;
			uint32_t ComponentId = 0;
			std::string ComponentName;
			std::vector<std::string> Path;
		};

		struct ResolvedProxy
		{
			ComponentProxy* Proxy = nullptr;
			const Schema::TypeSchema* Type = nullptr;
			void* Instance = nullptr;
			Scene* OwnerScene = nullptr;
		};

		const char* SchemaKindName(Schema::Kind kind)
		{
			switch (kind)
			{
			case Schema::Kind::None: return "None";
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
			case Schema::Kind::String: return "String";
			case Schema::Kind::Enum: return "Enum";
			case Schema::Kind::Asset: return "Asset";
			case Schema::Kind::Name: return "Name";
			case Schema::Kind::Text: return "Text";
			case Schema::Kind::Object: return "Object";
			}
			return "Unknown";
		}

		std::string DescribeProxy(const ComponentProxy& proxy)
		{
			std::string name = proxy.ComponentName;
			for (const std::string& segment : proxy.Path)
				name += "." + segment;
			return name;
		}

		[[noreturn]] void Fail(const ComponentProxy& proxy, const std::string& message)
		{
			throw std::logic_error("ComponentProxy(" + DescribeProxy(proxy) + "): " + message);
		}

		inline void PushLuaVec3(lua_State* state, const glm::vec3& value)
		{
#if LUA_VECTOR_SIZE == 4
			lua_pushvector(state, value.x, value.y, value.z, 0.0f);
#else
			lua_pushvector(state, value.x, value.y, value.z);
#endif
		}

		const Schema::FieldSchema* FindField(const Schema::TypeSchema& type, std::string_view name)
		{
			for (const Schema::FieldSchema& field : type.Fields)
				if (field.Name == name)
					return &field;
			return nullptr;
		}

		struct FieldCacheEntry
		{
			const Schema::TypeSchema* Type = nullptr;
			uint64_t TypeHash = 0;
			const Schema::FieldSchema* FieldsData = nullptr;
			std::size_t FieldCount = 0;
			std::size_t FieldIndex = 0;
			uint64_t FieldIdValue = 0;
			std::int16_t Atom = -1;
			Schema::Kind Kind = Schema::Kind::None;
			bool IsEntityRef = false;
		};

		constexpr std::size_t kFieldCacheSize = 2048;
		constexpr std::size_t kFieldCacheMask = kFieldCacheSize - 1;

		const Schema::FieldSchema* FindFieldCached(const Schema::TypeSchema& type, std::string_view key,
			int atom, bool* outIsEntityRef)
		{
			const auto& fields = type.Fields;
			const std::size_t fieldCount = fields.size();
			if (fieldCount == 0)
				return nullptr;

			if (atom > 0)
			{
				thread_local std::array<FieldCacheEntry, kFieldCacheSize> s_Cache {};
				const std::size_t slot =
					((reinterpret_cast<std::uintptr_t>(&type) >> 4) ^
						(static_cast<std::size_t>(atom) * 2654435761u)) & kFieldCacheMask;
				FieldCacheEntry& entry = s_Cache[slot];
				if (entry.Type == &type &&
					entry.Atom == static_cast<std::int16_t>(atom) &&
					entry.TypeHash == type.Id.Hash &&
					entry.FieldsData == fields.data() &&
					entry.FieldCount == fieldCount &&
					entry.FieldIndex < fieldCount)
				{
					const Schema::FieldSchema& cached = fields[entry.FieldIndex];
					if (cached.Id.Value == entry.FieldIdValue &&
						cached.K == entry.Kind &&
						entry.IsEntityRef == ScriptComponentRegistry::IsEntityReferenceField(cached))
					{
						if (outIsEntityRef)
							*outIsEntityRef = entry.IsEntityRef;
						return &cached;
					}
				}

				for (std::size_t index = 0; index < fieldCount; ++index)
				{
					const Schema::FieldSchema& field = fields[index];
					if (field.Name == key)
					{
						const bool isEntityRef = ScriptComponentRegistry::IsEntityReferenceField(field);
						entry.Type = &type;
						entry.TypeHash = type.Id.Hash;
						entry.FieldsData = fields.data();
						entry.FieldCount = fieldCount;
						entry.FieldIndex = index;
						entry.FieldIdValue = field.Id.Value;
						entry.Atom = static_cast<std::int16_t>(atom);
						entry.Kind = field.K;
						entry.IsEntityRef = isEntityRef;
						if (outIsEntityRef)
							*outIsEntityRef = isEntityRef;
						return &field;
					}
				}
				return nullptr;
			}

			for (const Schema::FieldSchema& field : fields)
			{
				if (field.Name == key)
				{
					if (outIsEntityRef)
						*outIsEntityRef = ScriptComponentRegistry::IsEntityReferenceField(field);
					return &field;
				}
			}
			return nullptr;
		}

		std::string DescribeFields(const Schema::TypeSchema& type)
		{
			std::string list;
			for (const Schema::FieldSchema& field : type.Fields)
			{
				if (!list.empty())
					list += ", ";
				list += field.Name;
			}
			return list.empty() ? std::string("(none)") : list;
		}

		template <typename T>
		ScriptValue MakeMathUserdata(ScriptBindingContext& bindings, const char* typeName, const T& value)
		{
			if constexpr (std::is_same_v<T, glm::vec3>)
			{
				if (typeName && (std::strcmp(typeName, "vec3") == 0 || std::strcmp(typeName, "vector") == 0))
					return ScriptValue::Vector(value);
			}
			ScriptValue result = bindings.NewUserdata(typeName);
			T* target = nullptr;
			if (!bindings.Unwrap<T>(typeName, result, &target) || !target)
				throw std::logic_error(std::string(typeName) + ": failed to allocate a script value");
			new (target) T(value);
			return result;
		}

		ResolvedProxy RequireLiveProxyPtr(ComponentProxy* proxy, const char* operation)
		{
			if (!proxy)
				throw std::logic_error(std::string("ComponentProxy:") + operation + " expects a component proxy receiver");
			if (!proxy->Owner.IsValid())
				Fail(*proxy, "the entity handle is invalid or its scene has expired; call Entity:GetComponent again");
			Scene* scene = proxy->Owner.GetScene();
			const Schema::TypeSchema* type = scene->GetContext().Schemas().FindByComponentId(proxy->ComponentId);
			if (!type || !type->Storage)
				Fail(*proxy, "the component type is no longer registered in this scene; call Entity:GetComponent again");
			if (!proxy->Owner.HasComponent(proxy->ComponentId))
				Fail(*proxy, "the component was removed from the entity; call Entity:GetComponent again");
			void* instance = proxy->Owner.GetComponent(proxy->ComponentId);
			if (!instance)
				Fail(*proxy, "the component was removed from the entity; call Entity:GetComponent again");

			for (std::size_t index = 0; index < proxy->Path.size(); ++index)
			{
				const Schema::FieldSchema* field = FindField(*type, proxy->Path[index]);
				if (!field || field->K != Schema::Kind::Object)
					Fail(*proxy, "nested field '" + proxy->Path[index] + "' is no longer a schema object field; call Entity:GetComponent again");
				if (!field->GetPtr || !field->GetPtrConst || !field->GetNested)
					Fail(*proxy, "nested field '" + proxy->Path[index] + "' has no schema accessors; call Entity:GetComponent again");
				const Schema::TypeSchema* nested = field->GetNested();
				if (!nested)
					Fail(*proxy, "nested field '" + proxy->Path[index] + "' has no registered nested type; call Entity:GetComponent again");
				void* nestedInstance = field->GetPtr(instance);
				if (!nestedInstance)
					Fail(*proxy, "nested field '" + proxy->Path[index] + "' is no longer available on the component; call Entity:GetComponent again");
				type = nested;
				instance = nestedInstance;
			}
			return { proxy, type, instance, scene };
		}

		bool IsProxyObject(const ComponentProxy& proxy, const Schema::FieldSchema& field, Scene& scene)
		{
			if (field.K != Schema::Kind::Object)
				return false;
			const Schema::TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
			if (!nested || nested->Fields.empty())
				return false;
			if (nested->Id.Name == "World::UUID" || nested->DisplayName == "UUID")
				return false;
			const Schema::TypeSchema* registered = scene.GetContext().Schemas().Find(nested->Id.Name);
			if (!registered || registered->Id.Hash != nested->Id.Hash)
				return false;
			if (proxy.Path.size() >= kMaxNestedProxyDepth)
				Fail(proxy, "nested object field '" + field.Name + "' exceeds the maximum nested proxy depth (" +
					std::to_string(kMaxNestedProxyDepth) +
					" field segments); deeply nested or self-referencing schema objects are not exposed to scripts");
			return true;
		}

		ScriptValue MakeNestedProxy(ScriptBindingContext& bindings, const ComponentProxy& parent,
			const Schema::FieldSchema& field, const ResolvedProxy& resolved)
		{
			if (!field.GetPtr || !field.GetPtrConst || !field.GetNested)
				Fail(parent, "nested object field '" + field.Name + "' has no schema accessors");
			void* nestedInstance = field.GetPtr(resolved.Instance);
			if (!nestedInstance)
				Fail(parent, "nested object field '" + field.Name + "' is not available on the component");

			ComponentProxy payload;
			payload.Owner = parent.Owner;
			payload.ComponentId = parent.ComponentId;
			payload.ComponentName = parent.ComponentName;
			payload.Path = parent.Path;
			payload.Path.push_back(field.Name);

			const ScriptValue value = bindings.NewUserdata(ComponentProxyLuaTypeName);
			ComponentProxy* target = nullptr;
			if (!bindings.Unwrap<ComponentProxy>(ComponentProxyLuaTypeName, value, &target) || !target)
				throw std::logic_error("ComponentProxy: failed to allocate the nested component proxy userdata");
			new (target) ComponentProxy(std::move(payload));
			return value;
		}

		std::string ReadUuidIdentity(const ComponentProxy& proxy, const Schema::FieldSchema& field, const void* instance)
		{
			const Schema::TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
			const void* nestedInstance = field.GetPtrConst ? field.GetPtrConst(instance) : nullptr;
			if (nested && nestedInstance && !nested->Fields.empty() && nested->Fields[0].Get)
			{
				const Schema::Value inner = nested->Fields[0].Get(nestedInstance);
				if (const uint64_t* unsignedValue = std::get_if<uint64_t>(&inner))
					return std::to_string(*unsignedValue);
				if (const int64_t* signedValue = std::get_if<int64_t>(&inner))
					return std::to_string(*signedValue);
			}
			Fail(proxy, "field '" + field.Name + "' cannot be read as an identity value");
		}

		void NotifyComponentFieldsChanged(const Schema::TypeSchema& leafType, void* leafInstance)
		{
			if (leafType.Id.Name == "World::TransformComponent")
				static_cast<TransformComponent*>(leafInstance)->RecalculateTransform();
		}

		int ComponentProxyRawIndex(lua_State* state)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			ComponentProxy* proxy = nullptr;
			if (lua_gettop(state) < 1 || !bindings.UnwrapOnStack<ComponentProxy>(state, 1, ComponentProxyLuaTypeName, &proxy) || !proxy)
				throw std::logic_error("ComponentProxy:__index expects a component proxy receiver");
			const ResolvedProxy resolved = RequireLiveProxyPtr(proxy, ":__index");
			if (lua_gettop(state) < 2 || lua_type(state, 2) != LUA_TSTRING)
				Fail(*resolved.Proxy, "field access needs a string field name");

			int atom = -1;
			const char* keyPtr = lua_tostringatom(state, 2, &atom);
			if (!keyPtr)
				Fail(*resolved.Proxy, "field access needs a string field name");
			const std::size_t keyLen = static_cast<std::size_t>(lua_objlen(state, 2));
			const std::string_view keyView(keyPtr, keyLen);

			bool isEntityRef = false;
			const Schema::FieldSchema* field = FindFieldCached(*resolved.Type, keyView, atom, &isEntityRef);
			if (!field)
				Fail(*resolved.Proxy, "no field '" + std::string(keyView) + "'; schema fields: " + DescribeFields(*resolved.Type));

			// Hot-path stack-direct read (zero std::string / zero ScriptValue / zero lua_ref)
			if (field->K == Schema::Kind::Float || field->K == Schema::Kind::Double ||
				field->K == Schema::Kind::Bool || field->K == Schema::Kind::Int32 ||
				field->K == Schema::Kind::UInt32 || field->K == Schema::Kind::Vec3 ||
				(field->K == Schema::Kind::UInt64 && isEntityRef))
			{
				if (!field->Get)
					Fail(*resolved.Proxy, "field '" + field->Name + "' has no schema getter");
				const Schema::Value rawValue = field->Get(resolved.Instance);
				switch (field->K)
				{
				case Schema::Kind::Float:
					if (const float* v = std::get_if<float>(&rawValue))
					{
						lua_pushnumber(state, static_cast<double>(*v));
						return 1;
					}
					break;
				case Schema::Kind::Double:
					if (const double* v = std::get_if<double>(&rawValue))
					{
						lua_pushnumber(state, *v);
						return 1;
					}
					break;
				case Schema::Kind::Bool:
					if (const bool* v = std::get_if<bool>(&rawValue))
					{
						lua_pushboolean(state, *v ? 1 : 0);
						return 1;
					}
					break;
				case Schema::Kind::Int32:
					if (const int32_t* v = std::get_if<int32_t>(&rawValue))
					{
						lua_pushnumber(state, static_cast<double>(*v));
						return 1;
					}
					break;
				case Schema::Kind::UInt32:
					if (const uint32_t* v = std::get_if<uint32_t>(&rawValue))
					{
						lua_pushnumber(state, static_cast<double>(*v));
						return 1;
					}
					break;
				case Schema::Kind::Vec3:
					if (const glm::vec3* v = std::get_if<glm::vec3>(&rawValue))
					{
						PushLuaVec3(state, *v);
						return 1;
					}
					break;
				case Schema::Kind::UInt64:
				{
					const uint64_t* uuidPtr = std::get_if<uint64_t>(&rawValue);
					const uint64_t uuid = uuidPtr ? *uuidPtr : 0;
					if (uuid == 0 || !resolved.OwnerScene)
					{
						lua_pushnil(state);
						return 1;
					}
					Entity target = resolved.OwnerScene->GetEntityByUUID(uuid);
					if (!target.IsValid())
					{
						lua_pushnil(state);
						return 1;
					}
					void* rawEnt = bindings.PushNewUserdata(state, "Entity");
					if (!rawEnt)
						throw std::logic_error("Entity: failed to allocate a script value");
					new (rawEnt) Entity(target);
					return 1;
				}
				default:
					break;
				}
			}

			const ScriptFieldMapping mapping = DescribeScriptField(*field);
			if (mapping.UuidIdentity)
			{
				const std::string id = ReadUuidIdentity(*resolved.Proxy, *field, resolved.Instance);
				lua_pushlstring(state, id.data(), id.size());
				return 1;
			}
			if (IsProxyObject(*resolved.Proxy, *field, *resolved.OwnerScene))
			{
				ScriptValue nested = MakeNestedProxy(bindings, *resolved.Proxy, *field, resolved);
				std::string pushError;
				if (!LuauDetail::PushValueToStack(state, nested, &pushError))
					Fail(*resolved.Proxy, pushError);
				return 1;
			}
			if (!mapping.LuaTypeName)
				Fail(*resolved.Proxy, "field '" + field->Name + "' has schema kind '" + SchemaKindName(field->K) +
					"' which has no script mapping yet");
			if (!field->Get)
				Fail(*resolved.Proxy, "field '" + field->Name + "' has no schema getter");
			ScriptValue outValue = SchemaValueToScript(bindings, *field, field->Get(resolved.Instance));
			std::string pushError;
			if (!LuauDetail::PushValueToStack(state, outValue, &pushError))
				Fail(*resolved.Proxy, pushError);
			return 1;
		}

		int ComponentProxyRawNewIndex(lua_State* state)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			ComponentProxy* proxy = nullptr;
			if (lua_gettop(state) < 1 || !bindings.UnwrapOnStack<ComponentProxy>(state, 1, ComponentProxyLuaTypeName, &proxy) || !proxy)
				throw std::logic_error("ComponentProxy:__newindex expects a component proxy receiver");
			const ResolvedProxy resolved = RequireLiveProxyPtr(proxy, ":__newindex");
			if (lua_gettop(state) < 2 || lua_type(state, 2) != LUA_TSTRING)
				Fail(*resolved.Proxy, "field access needs a string field name");
			if (lua_gettop(state) < 3)
				Fail(*resolved.Proxy, "field assignment needs a value");

			int atom = -1;
			const char* keyPtr = lua_tostringatom(state, 2, &atom);
			if (!keyPtr)
				Fail(*resolved.Proxy, "field access needs a string field name");
			const std::size_t keyLen = static_cast<std::size_t>(lua_objlen(state, 2));
			const std::string_view keyView(keyPtr, keyLen);

			bool isEntityRef = false;
			const Schema::FieldSchema* field = FindFieldCached(*resolved.Type, keyView, atom, &isEntityRef);
			if (!field)
				Fail(*resolved.Proxy, "no field '" + std::string(keyView) + "'; schema fields: " + DescribeFields(*resolved.Type));

			if (field->K == Schema::Kind::Object && IsProxyObject(*resolved.Proxy, *field, *resolved.OwnerScene))
			{
				if (field->Meta.ReadOnly)
					Fail(*resolved.Proxy, "field '" + field->Name + "' is marked ReadOnly by its schema");
				if (field->Meta.Transient)
					Fail(*resolved.Proxy, "field '" + field->Name + "' is transient (derived state); write its source field instead");
				Fail(*resolved.Proxy, "field '" + field->Name + "' is a nested schema object and is read-only for scripts; " +
					"write one of its leaf fields instead (for example component.<field>.<leaf>)");
			}
			if (resolved.Type->Id.Name == "World::HierarchyComponent" && field->Name == "Parent")
				Fail(*resolved.Proxy, "field 'Parent' is managed by the hierarchy and is read-only for scripts; use Entity:SetParent or Entity:ClearParent");
			if (field->Meta.ReadOnly)
				Fail(*resolved.Proxy, "field '" + field->Name + "' is marked ReadOnly by its schema");
			if (field->Meta.Transient)
				Fail(*resolved.Proxy, "field '" + field->Name + "' is transient (derived state); write its source field instead");
			if (!field->Set)
				Fail(*resolved.Proxy, "field '" + field->Name + "' has no schema setter");

			bool wroteFast = false;
			switch (field->K)
			{
			case Schema::Kind::Float:
			{
				if (lua_type(state, 3) != LUA_TNUMBER)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got " + luaL_typename(state, 3));
				const double number = lua_tonumber(state, 3);
				if (!std::isfinite(number))
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got number");
				field->Set(resolved.Instance, Schema::Value(static_cast<float>(number)));
				wroteFast = true;
				break;
			}
			case Schema::Kind::Double:
			{
				if (lua_type(state, 3) != LUA_TNUMBER)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got " + luaL_typename(state, 3));
				const double number = lua_tonumber(state, 3);
				if (!std::isfinite(number))
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got number");
				field->Set(resolved.Instance, Schema::Value(number));
				wroteFast = true;
				break;
			}
			case Schema::Kind::Bool:
			{
				if (lua_type(state, 3) != LUA_TBOOLEAN)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a boolean, got " + luaL_typename(state, 3));
				field->Set(resolved.Instance, Schema::Value(lua_toboolean(state, 3) != 0));
				wroteFast = true;
				break;
			}
			case Schema::Kind::Int32:
			{
				if (lua_type(state, 3) != LUA_TNUMBER)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got " + luaL_typename(state, 3));
				const double number = lua_tonumber(state, 3);
				if (!std::isfinite(number))
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got number");
				if (std::floor(number) != number)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects an integer, got " + std::to_string(number));
				if (number < static_cast<double>(std::numeric_limits<int32_t>::lowest()) ||
					number > static_cast<double>(std::numeric_limits<int32_t>::max()))
					Fail(*resolved.Proxy, "field '" + field->Name + "' is outside the range of schema kind 'Int32'");
				field->Set(resolved.Instance, Schema::Value(static_cast<int32_t>(number)));
				wroteFast = true;
				break;
			}
			case Schema::Kind::UInt32:
			{
				if (lua_type(state, 3) != LUA_TNUMBER)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got " + luaL_typename(state, 3));
				const double number = lua_tonumber(state, 3);
				if (!std::isfinite(number))
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a finite number, got number");
				if (std::floor(number) != number)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects an integer, got " + std::to_string(number));
				if (number < 0.0 || number > static_cast<double>(std::numeric_limits<uint32_t>::max()))
					Fail(*resolved.Proxy, "field '" + field->Name + "' is outside the range of schema kind 'UInt32'");
				field->Set(resolved.Instance, Schema::Value(static_cast<uint32_t>(number)));
				wroteFast = true;
				break;
			}
			case Schema::Kind::Vec3:
			{
				if (lua_type(state, 3) != LUA_TVECTOR)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a vec3 userdata, got " + luaL_typename(state, 3));
				const float* v = lua_tovector(state, 3);
				if (!v)
					Fail(*resolved.Proxy, "field '" + field->Name + "' expects a vec3 userdata");
				field->Set(resolved.Instance, Schema::Value(glm::vec3(v[0], v[1], v[2])));
				wroteFast = true;
				break;
			}
			case Schema::Kind::UInt64:
				if (isEntityRef)
				{
					const int valueType = lua_type(state, 3);
					if (valueType == LUA_TNIL)
					{
						field->Set(resolved.Instance, Schema::Value(static_cast<uint64_t>(0)));
					}
					else if (valueType == LUA_TUSERDATA)
					{
						Entity* ent = nullptr;
						if (!bindings.UnwrapOnStack<Entity>(state, 3, "Entity", &ent) || !ent)
							Fail(*resolved.Proxy, "field '" + field->Name + "' expects an Entity, nil, or non-negative integer UUID, got " + luaL_typename(state, 3));
						if (!ent->IsValid())
							Fail(*resolved.Proxy, "field '" + field->Name + "' expects a live Entity, nil, or non-negative integer UUID; got an invalid/expired Entity");
						if (!ent->HasComponent<UUIDComponent>())
							Fail(*resolved.Proxy, "field '" + field->Name + "' requires an Entity with a UUIDComponent");
						field->Set(resolved.Instance, Schema::Value(static_cast<uint64_t>(ent->GetComponent<UUIDComponent>().ID)));
					}
					else if (valueType == LUA_TNUMBER)
					{
						const double number = lua_tonumber(state, 3);
						if (!std::isfinite(number) || std::floor(number) != number ||
							!(number >= 0.0 && number < 18446744073709551616.0))
							Fail(*resolved.Proxy, "field '" + field->Name + "' expects a non-negative integer UUID");
						field->Set(resolved.Instance, Schema::Value(static_cast<uint64_t>(number)));
					}
					else
					{
						Fail(*resolved.Proxy, "field '" + field->Name + "' expects an Entity, nil, or non-negative integer UUID, got " + luaL_typename(state, 3));
					}
					wroteFast = true;
				}
				break;
			default:
				break;
			}

			if (!wroteFast)
			{
				const ScriptFieldMapping mapping = DescribeScriptField(*field);
				if (!mapping.LuaTypeName)
					Fail(*resolved.Proxy, "field '" + field->Name + "' has schema kind '" + SchemaKindName(field->K) +
						"' which has no script mapping yet");
				if (mapping.ReadOnly)
					Fail(*resolved.Proxy, "field '" + field->Name + "' is read-only for scripts (identity field)");
				Schema::Value value;
				try
				{
					ScriptValue scriptVal = ScriptValue::FromStack(state, 3);
					value = ScriptValueToSchemaValue(bindings, *field, scriptVal);
				}
				catch (const std::exception& error)
				{
					Fail(*resolved.Proxy, error.what());
				}
				field->Set(resolved.Instance, value);
			}

			NotifyComponentFieldsChanged(*resolved.Type, resolved.Instance);
			if (resolved.OwnerScene && resolved.Proxy && resolved.Proxy->ComponentId != 0)
			{
				resolved.OwnerScene->NotifyComponentChanged(resolved.Proxy->Owner, resolved.Proxy->ComponentId);
			}
			return 0;
		}

		ScriptValue ComponentProxyToString(const ScriptValue* args, std::size_t argCount)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			ComponentProxy* proxy = nullptr;
			if (argCount < 1 || !bindings.Unwrap<ComponentProxy>(ComponentProxyLuaTypeName, args[0], &proxy) || !proxy)
				return ScriptValue::String("ComponentProxy");
			return ScriptValue::String("ComponentProxy(" + DescribeProxy(*proxy) + ")");
		}

		bool RequireBool(const Schema::FieldSchema& field, const ScriptValue& value)
		{
			bool result = false;
			if (!value.AsBool(&result))
				throw std::logic_error("field '" + field.Name + "' expects a boolean, got " + value.TypeName());
			return result;
		}

		double RequireFiniteNumber(const Schema::FieldSchema& field, const ScriptValue& value)
		{
			double number = 0.0;
			if (!value.AsNumber(&number) || !std::isfinite(number))
				throw std::logic_error("field '" + field.Name + "' expects a finite number, got " + value.TypeName());
			return number;
		}

		template <typename T>
		T RequireInteger(const Schema::FieldSchema& field, const ScriptValue& value)
		{
			const double number = RequireFiniteNumber(field, value);
			if (std::floor(number) != number)
				throw std::logic_error("field '" + field.Name + "' expects an integer, got " + std::to_string(number));
			if constexpr (std::is_same_v<T, uint64_t>)
			{
				if (!(number >= 0.0 && number < 18446744073709551616.0))
					throw std::logic_error("field '" + field.Name + "' is outside the range of schema kind '" +
						SchemaKindName(field.K) + "'");
			}
			else if constexpr (std::is_same_v<T, int64_t>)
			{
				if (!(number >= -9223372036854775808.0 && number < 9223372036854775808.0))
					throw std::logic_error("field '" + field.Name + "' is outside the range of schema kind '" +
						SchemaKindName(field.K) + "'");
			}
			else
			{
				if (number < static_cast<double>(std::numeric_limits<T>::lowest()) ||
					number > static_cast<double>(std::numeric_limits<T>::max()))
					throw std::logic_error("field '" + field.Name + "' is outside the range of schema kind '" +
						SchemaKindName(field.K) + "'");
			}
			return static_cast<T>(number);
		}

		std::string RequireString(const Schema::FieldSchema& field, const ScriptValue& value, const char* what)
		{
			std::string text;
			if (!value.AsString(&text))
				throw std::logic_error("field '" + field.Name + "' expects " + what + ", got " + value.TypeName());
			return text;
		}

		template <typename T>
		T RequireMathUserdata(ScriptBindingContext& bindings, const Schema::FieldSchema& field,
			const ScriptValue& value, const char* typeName)
		{
			T* pointer = nullptr;
			if (!bindings.Unwrap<T>(typeName, value, &pointer) || !pointer)
				throw std::logic_error("field '" + field.Name + "' expects a " + std::string(typeName) +
					" userdata, got " + value.TypeName());
			return *pointer;
		}

		std::string DescribeEnumNames(const Schema::EnumSchema& schema)
		{
			std::string list;
			for (const auto& entry : schema.Values)
			{
				if (!list.empty())
					list += ", ";
				list += entry.first;
			}
			return list.empty() ? std::string("(none)") : list;
		}
	}

	ScriptFieldMapping DescribeScriptField(const Schema::FieldSchema& field)
	{
		ScriptFieldMapping mapping;
		switch (field.K)
		{
		case Schema::Kind::Bool:
			mapping.LuaTypeName = "boolean";
			break;
		case Schema::Kind::Int8:
		case Schema::Kind::Int16:
		case Schema::Kind::Int32:
		case Schema::Kind::Int64:
		case Schema::Kind::UInt8:
		case Schema::Kind::UInt16:
		case Schema::Kind::UInt32:
		case Schema::Kind::Float:
		case Schema::Kind::Double:
		case Schema::Kind::Enum:
			mapping.LuaTypeName = "number";
			break;
		case Schema::Kind::UInt64:
			mapping.LuaTypeName = ScriptComponentRegistry::IsEntityReferenceField(field) ? "Entity" : "number";
			break;
		case Schema::Kind::Vec2:
		case Schema::Kind::IVec2:
		case Schema::Kind::UVec2:
			mapping.LuaTypeName = "vec2";
			break;
		case Schema::Kind::Vec3:
		case Schema::Kind::IVec3:
		case Schema::Kind::UVec3:
			mapping.LuaTypeName = "vec3";
			break;
		case Schema::Kind::Vec4:
		case Schema::Kind::IVec4:
		case Schema::Kind::UVec4:
			mapping.LuaTypeName = "vec4";
			break;
		case Schema::Kind::Mat3:
			mapping.LuaTypeName = "mat3";
			break;
		case Schema::Kind::Mat4:
			mapping.LuaTypeName = "mat4";
			break;
		case Schema::Kind::Quat:
			mapping.LuaTypeName = "quat";
			break;
		case Schema::Kind::String:
			mapping.LuaTypeName = "string";
			break;
		case Schema::Kind::Asset:
		case Schema::Kind::Name:
		case Schema::Kind::Text:
			mapping.LuaTypeName = "string";
			break;
		case Schema::Kind::Object:
		{
			const Schema::TypeSchema* nested = field.GetNested ? field.GetNested() : nullptr;
			if (nested && (nested->Id.Name == "World::UUID" || nested->DisplayName == "UUID"))
			{
				mapping.LuaTypeName = "string";
				mapping.ReadOnly = true;
				mapping.UuidIdentity = true;
			}
			else if (nested && !nested->Fields.empty())
				mapping.NestedObject = true;
			break;
		}
		default:
			break;
		}
		return mapping;
	}

	ScriptValue SchemaValueToScript(ScriptBindingContext& bindings, const Schema::FieldSchema& field,
		const Schema::Value& value)
	{
		if (field.K == Schema::Kind::UInt64 && ScriptComponentRegistry::IsEntityReferenceField(field))
		{
			const uint64_t* uuidPtr = std::get_if<uint64_t>(&value);
			const uint64_t uuid = uuidPtr ? *uuidPtr : 0;
			if (uuid == 0)
				return ScriptValue::Nil();
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				return ScriptValue::Nil();
			Entity target = scene->GetEntityByUUID(uuid);
			if (!target.IsValid())
				return ScriptValue::Nil();
			return MakeMathUserdata(bindings, "Entity", target);
		}
		return std::visit([&bindings, &field](const auto& payload) -> ScriptValue
		{
			using Payload = std::decay_t<decltype(payload)>;
			if constexpr (std::is_same_v<Payload, std::monostate>)
				return ScriptValue::Nil();
			else if constexpr (std::is_same_v<Payload, bool>)
				return ScriptValue::Boolean(payload);
			else if constexpr (std::is_arithmetic_v<Payload>)
				return ScriptValue::Number(static_cast<double>(payload));
			else if constexpr (std::is_same_v<Payload, glm::vec2>)
				return MakeMathUserdata(bindings, "vec2", payload);
			else if constexpr (std::is_same_v<Payload, glm::ivec2> || std::is_same_v<Payload, glm::uvec2>)
				return MakeMathUserdata(bindings, "vec2", glm::vec2(payload));
			else if constexpr (std::is_same_v<Payload, glm::vec3>)
				return MakeMathUserdata(bindings, "vec3", payload);
			else if constexpr (std::is_same_v<Payload, glm::ivec3> || std::is_same_v<Payload, glm::uvec3>)
				return MakeMathUserdata(bindings, "vec3", glm::vec3(payload));
			else if constexpr (std::is_same_v<Payload, glm::vec4>)
				return MakeMathUserdata(bindings, "vec4", payload);
			else if constexpr (std::is_same_v<Payload, glm::ivec4> || std::is_same_v<Payload, glm::uvec4>)
				return MakeMathUserdata(bindings, "vec4", glm::vec4(payload));
			else if constexpr (std::is_same_v<Payload, glm::mat3>)
				return MakeMathUserdata(bindings, "mat3", payload);
			else if constexpr (std::is_same_v<Payload, glm::mat4>)
				return MakeMathUserdata(bindings, "mat4", payload);
			else if constexpr (std::is_same_v<Payload, glm::quat>)
				return MakeMathUserdata(bindings, "quat", payload);
			else if constexpr (std::is_same_v<Payload, std::string>)
				return ScriptValue::String(payload);
			else
				throw std::logic_error("field '" + field.Name + "' has schema kind '" +
					SchemaKindName(field.K) + "' which has no script mapping yet");
		}, value);
	}

	Schema::Value ScriptValueToSchemaValue(ScriptBindingContext& bindings, const Schema::FieldSchema& field,
		const ScriptValue& value)
	{
		switch (field.K)
		{
		case Schema::Kind::Bool:
			return Schema::Value(RequireBool(field, value));
		case Schema::Kind::Int8:
			return Schema::Value(RequireInteger<int8_t>(field, value));
		case Schema::Kind::Int16:
			return Schema::Value(RequireInteger<int16_t>(field, value));
		case Schema::Kind::Int32:
			return Schema::Value(RequireInteger<int32_t>(field, value));
		case Schema::Kind::Int64:
			return Schema::Value(RequireInteger<int64_t>(field, value));
		case Schema::Kind::UInt8:
			return Schema::Value(RequireInteger<uint8_t>(field, value));
		case Schema::Kind::UInt16:
			return Schema::Value(RequireInteger<uint16_t>(field, value));
		case Schema::Kind::UInt32:
			return Schema::Value(RequireInteger<uint32_t>(field, value));
		case Schema::Kind::UInt64:
			if (ScriptComponentRegistry::IsEntityReferenceField(field))
			{
				if (value.IsNil())
					return Schema::Value(static_cast<uint64_t>(0));
				Entity* ent = nullptr;
				if (bindings.Unwrap<Entity>("Entity", value, &ent) && ent)
				{
					if (!ent->IsValid())
						throw std::logic_error("field '" + field.Name + "' expects a live Entity, nil, or non-negative integer UUID; got an invalid/expired Entity");
					if (!ent->HasComponent<UUIDComponent>())
						throw std::logic_error("field '" + field.Name + "' requires an Entity with a UUIDComponent");
					return Schema::Value(static_cast<uint64_t>(ent->GetComponent<UUIDComponent>().ID));
				}
				if (value.IsNumber())
					return Schema::Value(RequireInteger<uint64_t>(field, value));
				throw std::logic_error("field '" + field.Name + "' expects an Entity, nil, or non-negative integer UUID, got " + value.TypeName());
			}
			return Schema::Value(RequireInteger<uint64_t>(field, value));
		case Schema::Kind::Float:
			return Schema::Value(static_cast<float>(RequireFiniteNumber(field, value)));
		case Schema::Kind::Double:
			return Schema::Value(RequireFiniteNumber(field, value));
		case Schema::Kind::Vec2:
			return Schema::Value(RequireMathUserdata<glm::vec2>(bindings, field, value, "vec2"));
		case Schema::Kind::IVec2:
		{
			const glm::vec2 v = RequireMathUserdata<glm::vec2>(bindings, field, value, "vec2");
			return Schema::Value(glm::ivec2(static_cast<int32_t>(std::round(v.x)),
											static_cast<int32_t>(std::round(v.y))));
		}
		case Schema::Kind::UVec2:
		{
			const glm::vec2 v = RequireMathUserdata<glm::vec2>(bindings, field, value, "vec2");
			return Schema::Value(glm::uvec2(static_cast<uint32_t>(std::max(0.0f, std::round(v.x))),
											static_cast<uint32_t>(std::max(0.0f, std::round(v.y)))));
		}
		case Schema::Kind::Vec3:
			return Schema::Value(RequireMathUserdata<glm::vec3>(bindings, field, value, "vec3"));
		case Schema::Kind::IVec3:
		{
			const glm::vec3 v = RequireMathUserdata<glm::vec3>(bindings, field, value, "vec3");
			return Schema::Value(glm::ivec3(static_cast<int32_t>(std::round(v.x)),
											static_cast<int32_t>(std::round(v.y)),
											static_cast<int32_t>(std::round(v.z))));
		}
		case Schema::Kind::UVec3:
		{
			const glm::vec3 v = RequireMathUserdata<glm::vec3>(bindings, field, value, "vec3");
			return Schema::Value(glm::uvec3(static_cast<uint32_t>(std::max(0.0f, std::round(v.x))),
											static_cast<uint32_t>(std::max(0.0f, std::round(v.y))),
											static_cast<uint32_t>(std::max(0.0f, std::round(v.z)))));
		}
		case Schema::Kind::Vec4:
			return Schema::Value(RequireMathUserdata<glm::vec4>(bindings, field, value, "vec4"));
		case Schema::Kind::IVec4:
		{
			const glm::vec4 v = RequireMathUserdata<glm::vec4>(bindings, field, value, "vec4");
			return Schema::Value(glm::ivec4(static_cast<int32_t>(std::round(v.x)),
											static_cast<int32_t>(std::round(v.y)),
											static_cast<int32_t>(std::round(v.z)),
											static_cast<int32_t>(std::round(v.w))));
		}
		case Schema::Kind::UVec4:
		{
			const glm::vec4 v = RequireMathUserdata<glm::vec4>(bindings, field, value, "vec4");
			return Schema::Value(glm::uvec4(static_cast<uint32_t>(std::max(0.0f, std::round(v.x))),
											static_cast<uint32_t>(std::max(0.0f, std::round(v.y))),
											static_cast<uint32_t>(std::max(0.0f, std::round(v.z))),
											static_cast<uint32_t>(std::max(0.0f, std::round(v.w)))));
		}
		case Schema::Kind::Mat3:
			return Schema::Value(RequireMathUserdata<glm::mat3>(bindings, field, value, "mat3"));
		case Schema::Kind::Mat4:
			return Schema::Value(RequireMathUserdata<glm::mat4>(bindings, field, value, "mat4"));
		case Schema::Kind::Quat:
			return Schema::Value(RequireMathUserdata<glm::quat>(bindings, field, value, "quat"));
		case Schema::Kind::String:
			return Schema::Value(RequireString(field, value, "a string"));
		case Schema::Kind::Asset:
		case Schema::Kind::Name:
		case Schema::Kind::Text:
			return Schema::Value(RequireString(field, value, "an asset path string"));
		case Schema::Kind::Enum:
		{
			const Schema::EnumSchema* schema = field.GetEnum ? field.GetEnum() : nullptr;
			std::string name;
			if (value.AsString(&name))
			{
				if (!schema)
					throw std::logic_error("field '" + field.Name + "' has no enum metadata");
				for (const auto& [enumName, enumValue] : schema->Values)
					if (enumName == name)
						return schema->IsSigned
							? Schema::Value(static_cast<int64_t>(enumValue))
							: Schema::Value(static_cast<uint64_t>(enumValue));
				throw std::logic_error("field '" + field.Name + "' has no enum name '" + name +
					"'; known names: " + DescribeEnumNames(*schema));
			}
			const int64_t number = RequireInteger<int64_t>(field, value);
			if (schema && !schema->Values.empty() && !schema->FindName(number))
				throw std::logic_error("field '" + field.Name + "' has no enum value " + std::to_string(number) +
					"; known names: " + DescribeEnumNames(*schema));
			return schema && !schema->IsSigned
				? Schema::Value(static_cast<uint64_t>(number))
				: Schema::Value(number);
		}
		default:
			throw std::logic_error("field '" + field.Name + "' has schema kind '" + SchemaKindName(field.K) +
				"' which has no script mapping yet");
		}
	}

	bool RegisterComponentProxyBinding(ScriptBindingContext& bindings, std::string* error)
	{
		const ScriptMetaMethodBinding metaMethods[] = {
			{ "__index", nullptr, &ComponentProxyRawIndex },
			{ "__newindex", nullptr, &ComponentProxyRawNewIndex },
			{ "__tostring", &ComponentProxyToString, nullptr },
		};

		ScriptUserTypeDesc desc;
		desc.Name = ComponentProxyLuaTypeName;
		desc.UserdataSize = sizeof(ComponentProxy);
		desc.MetaMethods = metaMethods;
		desc.MetaMethodCount = sizeof(metaMethods) / sizeof(metaMethods[0]);
		desc.Destructor = [](void* data) { static_cast<ComponentProxy*>(data)->~ComponentProxy(); };
		return bindings.RegisterUserType(desc, error);
	}

	ScriptValue MakeComponentProxy(ScriptBindingContext& bindings, const Entity& entity,
		const Schema::TypeSchema& type)
	{
		if (bindings.UserTypeSize(ComponentProxyLuaTypeName) != sizeof(ComponentProxy))
			throw std::logic_error("ComponentProxy: the component proxy type is not registered in this VM");

		ComponentProxy payload;
		payload.Owner = entity;
		payload.ComponentId = type.Storage ? type.Storage->ComponentId : 0;
		payload.ComponentName = type.DisplayName.empty() ? type.Id.Name : type.DisplayName;

		const ScriptValue value = bindings.NewUserdata(ComponentProxyLuaTypeName);
		ComponentProxy* target = nullptr;
		if (!bindings.Unwrap<ComponentProxy>(ComponentProxyLuaTypeName, value, &target) || !target)
			throw std::logic_error("ComponentProxy: failed to allocate the component proxy userdata");
		new (target) ComponentProxy(std::move(payload));
		return value;
	}

	bool UpdateComponentProxyEntity(ScriptBindingContext& bindings,
		const ScriptValue& proxyValue, const Entity& newOwner)
	{
		ComponentProxy* proxy = nullptr;
		if (!bindings.Unwrap<ComponentProxy>(ComponentProxyLuaTypeName, proxyValue, &proxy) || !proxy)
			return false;
		proxy->Owner = newOwner;
		return true;
	}

	void* PushComponentProxy(ScriptBindingContext& bindings, lua_State* state,
		const Entity& entity, const Schema::TypeSchema& type)
	{
		if (!state || bindings.UserTypeSize(ComponentProxyLuaTypeName) != sizeof(ComponentProxy))
			throw std::logic_error("ComponentProxy: the component proxy type is not registered in this VM");

		ComponentProxy payload;
		payload.Owner = entity;
		payload.ComponentId = type.Storage ? type.Storage->ComponentId : 0;
		payload.ComponentName = type.DisplayName.empty() ? type.Id.Name : type.DisplayName;

		void* target = bindings.PushNewUserdata(state, ComponentProxyLuaTypeName);
		if (!target)
			throw std::logic_error("ComponentProxy: failed to allocate the component proxy userdata");
		new (target) ComponentProxy(std::move(payload));
		return target;
	}

	void* ComponentProxyHandleOnStack(ScriptBindingContext& bindings, lua_State* state, int stackIndex)
	{
		ComponentProxy* proxy = nullptr;
		if (!bindings.UnwrapOnStack<ComponentProxy>(state, stackIndex, ComponentProxyLuaTypeName, &proxy))
			return nullptr;
		return proxy;
	}

	void SetComponentProxyEntity(void* proxyHandle, const Entity& newOwner)
	{
		if (proxyHandle)
			static_cast<ComponentProxy*>(proxyHandle)->Owner = newOwner;
	}

	ScriptFieldAnnotation DescribeScriptFieldAnnotation(const Schema::FieldSchema& field)
	{
		const ScriptFieldMapping mapping = DescribeScriptField(field);
		ScriptFieldAnnotation annotation;
		annotation.LuaType = mapping.LuaTypeName ? mapping.LuaTypeName : "unknown";
		if (!mapping.LuaTypeName)
			annotation.Note = std::string("no script mapping for schema kind '") + SchemaKindName(field.K) + "'";
		if (field.Meta.Transient)
			annotation.Note += annotation.Note.empty() ? "transient" : "; transient";
		if (field.Meta.ReadOnly || mapping.ReadOnly)
			annotation.Note += annotation.Note.empty() ? "read-only" : "; read-only";
		return annotation;
	}
}
