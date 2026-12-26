#include "wldpch.h"
#include "World/Core/StringPool.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Script/Bindings/BindComponentAccess.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/Utils/Paths.h"
#include "World/Script/LuaType/LuaTypeHelpers.h"

#include <box2d/box2d.h>
#include <filesystem>
#include <new>
#include <stdexcept>
#include <string>

namespace World
{
	using namespace LuaTypeDetail;

	namespace
	{
		void RequireEntity(const Entity& entity, const char* operation)
		{
			ScriptEngine::AssertOwnerThread();
			// IsValid checks the weak scene lifetime before dereferencing its Scene*.
			if (!entity.IsValid())
				throw std::logic_error(std::string("Entity:") + operation + " on invalid/expired handle " + std::to_string(static_cast<uint32_t>(entity)));
		}

		const Schema::TypeSchema& RequireComponentType(const Entity& entity, const std::string& name, const char* operation)
		{
			const auto& schemas = entity.GetScene()->GetContext().Schemas();
			const Schema::TypeSchema* type = schemas.Find(name);
			if ((!type || type->Category != Schema::TypeCategory::Component || !type->Storage) &&
				name.find("::") == std::string::npos)
			{
				type = schemas.Find("Script::" + name);
				if (!type || type->Category != Schema::TypeCategory::Component || !type->Storage)
					type = schemas.Find("World::" + name);
			}
			if (!type || type->Category != Schema::TypeCategory::Component || !type->Storage)
				throw std::logic_error(std::string("Entity:") + operation + " requires a registered component type; got '" + name + "'");
			return *type;
		}

		Entity* Receiver(ScriptBindingContext& bindings, const ScriptValue* args, std::size_t count, const char* operation)
		{
			Entity* self = nullptr;
			if (count < 1 || !bindings.Unwrap<Entity>("Entity", args[0], &self) || !self)
				throw std::logic_error(std::string("Entity:") + operation + " requires an Entity receiver");
			return self;
		}

		bool IsSynchronousScriptComponent(entt::id_type component)
		{
			return component == entt::type_id<TransformComponent>().hash()
				|| component == entt::type_id<SpriteComponent>().hash()
				|| component == entt::type_id<CircleRendererComponent>().hash()
				|| component == entt::type_id<MeshRendererComponent>().hash()
				|| component == entt::type_id<CameraComponent>().hash()
				|| component == entt::type_id<HierarchyComponent>().hash();
		}

		bool IsPhysicsComponent(entt::id_type component)
		{
			return component == entt::type_id<RigidBody2DComponent>().hash()
				|| component == entt::type_id<BoxCollider2DComponent>().hash()
				|| component == entt::type_id<CircleCollider2DComponent>().hash();
		}

		std::string ResolvePrefabPath(const std::string& path)
		{
			const std::filesystem::path requested(path);
			if (requested.is_absolute())
				return requested.string();
			return (World::Paths::AssetRoot() / requested).string();
		}

		template <typename Fn>
		auto WithScriptWrite(Scene& scene, Fn&& fn) -> decltype(fn())
		{
			if (scene.IsActive())
			{
				if (!scene.IsInsideScriptCallback())
					throw std::logic_error("Entity structural writes are only available inside script lifecycle callbacks while the scene is running");
				Scene::ScriptWriteScope scope(scene);
				return fn();
			}
			return fn();
		}

		b2BodyId RequirePhysicsBody(Entity& entity, const char* operation)
		{
			if (!entity.IsValid())
				throw std::logic_error(std::string("Entity:") + operation + " requires a live entity");
			const Scene& scene = *entity.GetScene();
			auto* body = scene.GetRegistry().try_get<RigidBody2DComponent>(static_cast<entt::entity>(entity));
			if (!body)
				throw std::logic_error(std::string("Entity:") + operation +
					" requires a 2D rigid body; this entity has no RigidBody2DComponent");
			if (!scene.IsPhysics2DRunning())
				throw std::logic_error(std::string("Entity:") + operation +
					" requires a running 2D physics world; start the runtime first");
			const b2BodyId bodyId = entity.GetScene()->GetPhysicsBody2D(static_cast<entt::entity>(entity));
			if (!b2Body_IsValid(bodyId))
				throw std::logic_error(std::string("Entity:") + operation +
					" has a RigidBody2DComponent but no live Box2D body; this entity was not added to the running world");
			return bodyId;
		}

		glm::vec2 RequireVec2(const ScriptValue* args, std::size_t count, const char* operation, std::size_t index)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			glm::vec2* value = nullptr;
			if (count <= index || !bindings.Unwrap<glm::vec2>("vec2", args[index], &value) || !value)
				throw std::logic_error(std::string("Entity:") + operation + " expects a vec2");
			return *value;
		}

		float RequireFiniteFloat(const ScriptValue* args, std::size_t count, const char* operation, std::size_t index)
		{
			if (count <= index || !args[index].IsNumber())
				throw std::logic_error(std::string("Entity:") + operation + " expects a number");
			const double number = RequireNumber(args[index], operation);
			if (!std::isfinite(number))
				throw std::logic_error(std::string("Entity:") + operation + " expects a finite number");
			return static_cast<float>(number);
		}

		TransformComponent& RequireTransform(Entity& entity, const char* operation)
		{
			RequireEntity(entity, operation);
			const entt::id_type transformId = entt::type_id<TransformComponent>().hash();
			if (!entity.HasComponent(transformId))
				throw std::logic_error(std::string("Entity:") + operation + " requires a TransformComponent");
			return *static_cast<TransformComponent*>(entity.GetComponent(transformId));
		}

		void MarkTransformDirtyAndSync2D(Entity& entity, TransformComponent& tr)
		{
			tr.Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
			if (Scene* scene = entity.GetScene())
			{
				if (scene->IsPhysics2DRunning())
				{
					const entt::entity handle = static_cast<entt::entity>(entity);
					if (static_cast<const Scene*>(scene)->GetRegistry().all_of<RigidBody2DComponent>(handle))
					{
						scene->SyncPhysicsBodyFromTransform(handle);
					}
				}
			}
		}

		ScriptValue Box2DVec2ToScript(const b2Vec2& value)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			ScriptValue result = bindings.NewUserdata("vec2");
			glm::vec2* target = nullptr;
			if (!bindings.Unwrap<glm::vec2>("vec2", result, &target) || !target)
				throw std::logic_error("vec2: failed to allocate a script value");
			new (target) glm::vec2(value.x, value.y);
			return result;
		}
	}

	void RegisterBuiltinEntityLuaType()
	{
		LuaTypeReflection type;
		type.ClassName = "Entity";
		type.Methods = {
			{ "IsValid", {}, "boolean", "Whether this handle and its scene still exist; safe to call on an expired entity." },
			{ "GetID", {}, "integer", "Return this entity's runtime handle (including its generation), not a persistent UUID." },
			{ "GetName", {}, "string", "Return the TagComponent name; raises a readable error when the tag is missing." },
			{ "SetName", { { "name", "string", "New TagComponent name." } }, "", "Set the TagComponent name immediately; this is data, not a structural write." },
			{ "CreateChild", {}, "Entity", "Create a child shell (Tag+UUID only) and attach it under this entity in the current frame." },
			{ "CreateChild", { { "name", "string", "Optional child name; defaults to Empty Entity." } }, "Entity", "Create a named child shell (Tag+UUID only) and attach it under this entity in the current frame." },
			{ "SetParent", { { "parent", "Entity", "New parent entity in the same scene." } }, "boolean", "Attach under parent synchronously; cycles, self-parenting and depth overflow return false. HierarchyComponent.Parent stays read-only." },
			{ "ClearParent", {}, "boolean", "Detach this entity to the scene root synchronously; returns false when the handle is invalid." },
			{ "GetParent", {}, "Entity|nil", "Return the current parent handle immediately, or nil when this entity is a scene root." },
			{ "GetChildren", {}, "Entity[]", "Return direct children in HierarchyComponent order (immediate live query)." },
			{ "FindByName", { { "name", "string", "TagComponent name to find." } }, "Entity|nil", "Find the first matching entity in the scene. Entities synchronously created during the current script update stay hidden until the next frame." },
			{ "InstantiatePrefab", { { "path", "string", "Prefab path; relative paths resolve under the content root (WLD_ASSETPATH)." } }, "Entity", "Instantiate a .wprefab synchronously and return its root handle. Synchronous I/O: large prefabs can stall the frame; raises on a missing or invalid prefab." },
			{ "HasComponent", { { "componentType", "string", "Registered component type name." } }, "boolean", "Check whether this entity has the component; invalid entities or non-component types raise an error." },
						{ "Get", { { "componentType", "string", "Registered component type name." } }, "userdata|nil", "Alias for GetComponent: return a schema-driven field proxy, or nil when the component is absent." },
			{ "GetComponent", { { "componentType", "string", "Registered component type name." } }, "userdata|nil", "Return a schema-driven field proxy, or nil when the component is absent. Every field access re-checks the entity and component; writes type-check against the schema." },
			{ "AddComponent", { { "componentType", "string", "Registered component type name." } }, "", "Add a default component. Pure-data components (Transform/Sprite/Circle/MeshRenderer/Camera/Hierarchy) commit synchronously inside callbacks; script/physics components keep their existing deferred or rejected rules." },
			{ "RemoveComponent", { { "componentType", "string", "Registered component type name." } }, "", "Remove the component through scene cleanup; requests during callbacks are deferred and duplicates are ignored." },
			{ "Destroy", {}, "", "Destroy this entity through scene cleanup; requests during callbacks are deferred and duplicates are ignored." },
			{ "GetLinearVelocity", {}, "vec2", "Return the Box2D linear velocity (metres per second) of this entity's 2D rigid body; raises when the entity has no live body or the 2D physics world is not running." },
			{ "SetLinearVelocity", { { "velocity", "vec2", "New linear velocity in metres per second." } }, "", "Set the linear velocity of this entity's 2D rigid body; raises when the entity has no live body or the 2D physics world is not running." },
			{ "GetAngularVelocity", {}, "number", "Return the Box2D angular velocity (radians per second) of this entity's 2D rigid body; raises when the entity has no live body or the 2D physics world is not running." },
			{ "SetAngularVelocity", { { "velocity", "number", "New angular velocity in radians per second." } }, "", "Set the angular velocity of this entity's 2D rigid body; raises when the entity has no live body or the 2D physics world is not running." },
			{ "ApplyLinearImpulse", { { "impulse", "vec2", "Impulse vector in kilogram-metres per second, applied at the centre of mass." } }, "", "Apply a linear impulse to this entity's dynamic 2D rigid body (also wakes it); raises when the entity has no live body or the 2D physics world is not running." },
			{ "ApplyForce", { { "force", "vec2", "Force vector in newtons, applied at the centre of mass for one step." } }, "", "Apply a force to this entity's dynamic 2D rigid body (also wakes it); raises when the entity has no live body or the 2D physics world is not running." },
			{ "SyncPhysicsBody", {}, "", "Teleport this entity's 2D rigid body to the current Transform location/rotation (Z radian) and wake it; used for kinematic/static bodies; raises when the entity has no live body or the 2D physics world is not running." },
			{ "DropThrough", { { "duration", "number", "Optional duration in seconds (default 0.35)." } }, "", "Enable one-way platform drop-through for this entity across one-way platforms in the scene." },
			{ "DropThroughPlatform", { { "platformEntity", "Entity", "Platform entity to drop through." }, { "duration", "number", "Optional duration in seconds (default 0.35)." } }, "", "Enable one-way platform drop-through for this entity specifically on the specified platform." },
			{ "GetPosition", {}, "vec3", "Return the entity's local location as a vec3." },
			{ "GetWorldPosition", {}, "vec3", "Resolve the current world position through the complete parent hierarchy." },
			{ "SetPosition", { { "x", "number", "X coordinate (or pass a vec3 as first argument)." }, { "y", "number", "Y coordinate." }, { "z", "number", "Optional Z coordinate (defaults to current Z)." } }, "", "Set the entity's 3D location immediately and sync any active 2D physics body." },
			{ "GetPosition2D", {}, "vec2", "Return the entity's 2D XY location as a vec2." },
			{ "SetPosition2D", { { "x", "number", "X coordinate (or pass a vec2 as first argument)." }, { "y", "number", "Y coordinate." } }, "", "Set the entity's 2D XY location immediately while preserving Z." },
			{ "Translate", { { "dx", "number", "Delta X (or pass a vec3 as first argument)." }, { "dy", "number", "Delta Y." }, { "dz", "number", "Optional Delta Z (default 0)." } }, "", "Translate the entity's location by (dx, dy, dz)." },
			{ "GetScale", {}, "vec3", "Return the entity's 3D scale as a vec3." },
			{ "SetScale", { { "sx", "number", "Scale X (or uniform scale when sy/sz are omitted, or a vec3)." }, { "sy", "number", "Optional Scale Y." }, { "sz", "number", "Optional Scale Z." } }, "", "Set the entity's scale (supports uniform scalar, 2D (sx, sy), 3D (sx, sy, sz), or vec3)." },
			{ "GetRotationEuler", {}, "vec3", "Return the entity's Euler angles in degrees (pitch, yaw, roll)." },
			{ "SetRotationEuler", { { "pitchDeg", "number", "Pitch X in degrees (or pass a vec3)." }, { "yawDeg", "number", "Yaw Y in degrees." }, { "rollDeg", "number", "Roll Z in degrees." } }, "", "Set the entity's 3D rotation from Euler angles in degrees." },
			{ "GetRotation2D", {}, "number", "Return the entity's 2D Z-axis rotation angle in degrees." },
			{ "SetRotation2D", { { "angleDeg", "number", "Z-axis rotation angle in degrees." } }, "", "Set the entity's 2D Z-axis rotation angle in degrees." },
			{ "LookAt", { { "targetX", "number", "Target X coordinate (or pass a vec3 or Entity)." }, { "targetY", "number", "Target Y coordinate." }, { "targetZ", "number", "Target Z coordinate." } }, "", "Rotate the 3D entity so its forward (-Z) axis points toward the target position or entity." },
			{ "LookAt2D", { { "targetX", "number", "Target X coordinate (or pass a vec2 or Entity)." }, { "targetY", "number", "Target Y coordinate." } }, "", "Rotate the 2D entity around the Z axis so its +X axis points toward the target 2D position or entity." },
			{ "GetForward", {}, "vec3", "Return the entity's normalized 3D forward (-Z) direction vector." },
			{ "GetRight", {}, "vec3", "Return the entity's normalized 3D right (+X) direction vector." },
			{ "GetUp", {}, "vec3", "Return the entity's normalized 3D up (+Y) direction vector." },
			{ "DistanceTo", { { "other", "Entity", "Other Entity, vec3, or vec2 target." } }, "number", "Return the Euclidean distance between this entity and another Entity or position vector." },
			{ "StartTask", { { "fn", "function", "Coroutine function bound to this entity lifetime." } }, "number", "Spawn a frame-synced coroutine task owned by this entity and return its handle." },
			{ "CancelTasks", {}, "number", "Cancel all active coroutine tasks owned by this entity and return the number cancelled." }
		};
		type.BindFunc = [](ScriptBindingContext& bindings)
		{
			const ScriptMethodBinding methods[] = {
				{ "IsValid", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "IsValid");
						return ScriptValue::Boolean(entity->IsValid());
					} },
				{ "GetID", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetID");
						RequireEntity(*entity, "GetID");
						return ScriptValue::Number(static_cast<double>(static_cast<uint32_t>(*entity)));
					} },
				{ "GetName", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetName");
						RequireEntity(*entity, "GetName");
						const entt::id_type tagId = entt::type_id<TagComponent>().hash();
						if (!entity->HasComponent(tagId))
							throw std::logic_error("Entity:GetName requires a TagComponent");
						return ScriptValue::String(StringPool::Get().NameOf(
							static_cast<TagComponent*>(entity->GetComponent(tagId))->Tag));
					} },
				{ "SetName", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetName");
						RequireEntity(*entity, "SetName");
						const std::string name = RequireStringArgument(args, count, 1, "Entity:SetName");
						const entt::id_type tagId = entt::type_id<TagComponent>().hash();
						if (!entity->HasComponent(tagId))
							throw std::logic_error("Entity:SetName requires a TagComponent");
						static_cast<TagComponent*>(entity->GetComponent(tagId))->Tag = StringPool::Get().InternName(name);
						return ScriptValue::Nil();
					} },
				{ "CreateChild", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "CreateChild");
						RequireEntity(*entity, "CreateChild");
						std::string name = "Empty Entity";
						if (count >= 2) name = RequireString(args[1], "Entity:CreateChild");
						Scene* scene = entity->GetScene();
						Entity child = WithScriptWrite(*scene, [&]() -> Entity
						{
							Entity created = scene->CreateEntityShell(name);
							if (!Hierarchy::SetParent(scene->GetRegistry(), static_cast<entt::entity>(created),
								static_cast<entt::entity>(*entity)))
								throw std::logic_error("Entity:CreateChild could not attach the new entity to its parent");
							return created;
						});
						return NewUserdataOf(context, "Entity", child);
					} },
				{ "SetParent", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetParent");
						RequireEntity(*entity, "SetParent");
						Entity* parent = nullptr;
						if (count < 2 || !context.Unwrap<Entity>("Entity", args[1], &parent) || !parent)
							throw std::logic_error("Entity:SetParent expects an Entity parent");
						if (!parent->IsValid() || parent->GetScene() != entity->GetScene())
							return ScriptValue::Boolean(false);
						Scene* scene = entity->GetScene();
						const bool attached = WithScriptWrite(*scene, [&]()
						{
							return Hierarchy::SetParent(scene->GetRegistry(), static_cast<entt::entity>(*entity),
								static_cast<entt::entity>(*parent));
						});
						return ScriptValue::Boolean(attached);
					} },
				{ "ClearParent", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "ClearParent");
						RequireEntity(*entity, "ClearParent");
						Scene* scene = entity->GetScene();
						const bool detached = WithScriptWrite(*scene, [&]()
						{
							return Hierarchy::SetParent(scene->GetRegistry(), static_cast<entt::entity>(*entity), entt::null);
						});
						return ScriptValue::Boolean(detached);
					} },
				{ "GetParent", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetParent");
						RequireEntity(*entity, "GetParent");
						const entt::id_type hierarchyId = entt::type_id<HierarchyComponent>().hash();
						if (!entity->HasComponent(hierarchyId))
							return ScriptValue::Nil();
						const auto* hierarchy = static_cast<const HierarchyComponent*>(entity->GetComponent(hierarchyId));
						if (!hierarchy || hierarchy->Parent == entt::null)
							return ScriptValue::Nil();
						Entity parent(entity->GetScene(), hierarchy->Parent);
						if (!parent.IsValid())
							return ScriptValue::Nil();
						return NewUserdataOf(context, "Entity", parent);
					} },
				{ "GetChildren", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetChildren");
						RequireEntity(*entity, "GetChildren");
						ScriptTableRef children = ScriptEngine::GetState().CreateTable();
						const entt::id_type hierarchyId = entt::type_id<HierarchyComponent>().hash();
						if (entity->HasComponent(hierarchyId))
						{
							std::size_t index = 1;
							const entt::registry& registry =
								static_cast<const Scene&>(*entity->GetScene()).GetRegistry();
							for (const entt::entity childHandle :
								Hierarchy::ChildrenOf(registry, static_cast<entt::entity>(*entity)))
							{
								Entity child(entity->GetScene(), childHandle);
								if (!child.IsValid())
									continue;
								children.SetArrayElement(index++, NewUserdataOf(context, "Entity", child));
							}
						}
						return children.ToValue();
					} },
				{ "FindByName", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "FindByName");
						RequireEntity(*entity, "FindByName");
						const std::string name = RequireStringArgument(args, count, 1, "Entity:FindByName");
						Scene* scene = entity->GetScene();
						const entt::registry& registry = static_cast<const Scene&>(*scene).GetRegistry();
						for (const entt::entity handle : registry.view<TagComponent>())
						{
							if (!scene->IsVisibleToCurrentScriptUpdate(handle))
								continue;
							if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == name)
								return NewUserdataOf(context, "Entity", Entity(scene, handle));
						}
						return ScriptValue::Nil();
					} },
				{ "InstantiatePrefab", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "InstantiatePrefab");
						RequireEntity(*entity, "InstantiatePrefab");
						const std::string path = RequireStringArgument(args, count, 1, "Entity:InstantiatePrefab");
						const std::string resolved = ResolvePrefabPath(path);
						Scene* scene = entity->GetScene();
						const Gameplay::PrefabInstanceResult result = WithScriptWrite(*scene, [&]()
						{
							return Gameplay::InstantiateFromFile(resolved, *scene, entt::null);
						});
						if (!result.IsValid())
							throw std::logic_error("Entity:InstantiatePrefab could not load '" + path +
								"' (resolved: " + resolved + "); synchronous I/O large prefabs can stall the frame");
						return NewUserdataOf(context, "Entity", result.Root);
					} },
				{ "HasComponent", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "HasComponent");
						RequireEntity(*entity, "HasComponent");
						const std::string typeName = RequireStringArgument(args, count, 1, "Entity:HasComponent");
						return ScriptValue::Boolean(entity->HasComponent(RequireComponentType(*entity, typeName, "HasComponent").Storage->ComponentId));
					} },
								{ "Get", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "Get");
						RequireEntity(*entity, "Get");
						const std::string typeName = RequireStringArgument(args, count, 1, "Entity:Get");
						const Schema::TypeSchema& schema = RequireComponentType(*entity, typeName, "Get");
						if (!entity->HasComponent(schema.Storage->ComponentId))
							return ScriptValue::Nil();
						return MakeComponentProxy(context, *entity, schema);
					} },
				{ "GetComponent", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetComponent");
						RequireEntity(*entity, "GetComponent");
						const std::string typeName = RequireStringArgument(args, count, 1, "Entity:GetComponent");
						const Schema::TypeSchema& schema = RequireComponentType(*entity, typeName, "GetComponent");
						if (!entity->HasComponent(schema.Storage->ComponentId))
							return ScriptValue::Nil();
						return MakeComponentProxy(context, *entity, schema);
					} },
				{ "AddComponent", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "AddComponent");
						RequireEntity(*entity, "AddComponent");
						const std::string typeName = RequireStringArgument(args, count, 1, "Entity:AddComponent");
						const Schema::TypeSchema& schema = RequireComponentType(*entity, typeName, "AddComponent");
						const entt::id_type componentId = schema.Storage->ComponentId;
						std::string reason;
						if (!entity->CanAddComponent(componentId, &reason))
							throw std::logic_error("Entity:AddComponent '" + typeName + "': " + reason);
						Scene* scene = entity->GetScene();
						if (scene->IsActive())
						{
							if (scene->IsInsideScriptCallback() &&
								(IsSynchronousScriptComponent(componentId) || IsPhysicsComponent(componentId) ||
									ScriptComponentRegistry::IsScriptComponent(schema)))
							{
								Scene::ScriptWriteScope scope(*scene);
								Entity handle = *entity;
								handle.AddComponent(componentId);
								return ScriptValue::Nil();
							}
							// Capture only a lifetime-checked handle and a type ID, never a component pointer.
							Entity handle = *entity;
							if (!scene->DeferStructuralChange([handle, componentId](Scene& targetScene) mutable
							{
								if (handle.IsValid() && !targetScene.IsPendingDestroy(static_cast<entt::entity>(handle)))
									handle.AddComponent(componentId);
							}))
								throw std::logic_error("Entity:AddComponent '" + typeName + "' was rejected during scene/script shutdown");
						}
						else entity->AddComponent(componentId);
						return ScriptValue::Nil();
					} },
				{ "RemoveComponent", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "RemoveComponent");
						RequireEntity(*entity, "RemoveComponent");
						const std::string typeName = RequireStringArgument(args, count, 1, "Entity:RemoveComponent");
						entity->RemoveComponent(RequireComponentType(*entity, typeName, "RemoveComponent").Storage->ComponentId);
						return ScriptValue::Nil();
					} },
				{ "Destroy", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "Destroy");
						RequireEntity(*entity, "Destroy");
						ScriptTaskScheduler::CancelEntityTasks(*entity);
						Entity::DestroyEntity(entity->GetScene(), *entity);
						return ScriptValue::Nil();
					} },
				{ "GetLinearVelocity", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetLinearVelocity");
						return Box2DVec2ToScript(b2Body_GetLinearVelocity(RequirePhysicsBody(*entity, "GetLinearVelocity")));
					} },
				{ "SetLinearVelocity", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetLinearVelocity");
						const glm::vec2 velocity = RequireVec2(args, count, "SetLinearVelocity", 1);
						b2Body_SetLinearVelocity(RequirePhysicsBody(*entity, "SetLinearVelocity"), { velocity.x, velocity.y });
						return ScriptValue::Nil();
					} },
				{ "GetAngularVelocity", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetAngularVelocity");
						return ScriptValue::Number(b2Body_GetAngularVelocity(RequirePhysicsBody(*entity, "GetAngularVelocity")));
					} },
				{ "SetAngularVelocity", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetAngularVelocity");
						const float velocity = RequireFiniteFloat(args, count, "SetAngularVelocity", 1);
						b2Body_SetAngularVelocity(RequirePhysicsBody(*entity, "SetAngularVelocity"), velocity);
						return ScriptValue::Nil();
					} },
				{ "ApplyLinearImpulse", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "ApplyLinearImpulse");
						const glm::vec2 impulse = RequireVec2(args, count, "ApplyLinearImpulse", 1);
						b2Body_ApplyLinearImpulseToCenter(RequirePhysicsBody(*entity, "ApplyLinearImpulse"), { impulse.x, impulse.y }, true);
						return ScriptValue::Nil();
					} },
				{ "ApplyForce", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "ApplyForce");
						const glm::vec2 force = RequireVec2(args, count, "ApplyForce", 1);
						b2Body_ApplyForceToCenter(RequirePhysicsBody(*entity, "ApplyForce"), { force.x, force.y }, true);
						return ScriptValue::Nil();
					} },
				{ "SyncPhysicsBody", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SyncPhysicsBody");
						RequirePhysicsBody(*entity, "SyncPhysicsBody");
						entity->GetScene()->SyncPhysicsBodyFromTransform(static_cast<entt::entity>(*entity));
						return ScriptValue::Nil();
					} },
				{ "DropThrough", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "DropThrough");
						RequireEntity(*entity, "DropThrough");
						float duration = 0.35f;
						if (count >= 2 && !args[1].IsNil())
							duration = RequireFiniteFloat(args, count, "DropThrough", 1);
						Scene* scene = entity->GetScene();
						if (!scene)
							throw std::logic_error("Entity:DropThrough scene is invalid");
						const entt::entity selfEnt = static_cast<entt::entity>(*entity);
						scene->RegisterPlatformDropThrough(entt::null, selfEnt, duration);
						for (const auto [platEnt, effector] : scene->GetRegistry().view<PlatformEffector2DComponent>().each())
						{
							scene->RegisterPlatformDropThrough(platEnt, selfEnt, duration);
						}
						return ScriptValue::Nil();
					} },
				{ "DropThroughPlatform", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "DropThroughPlatform");
						RequireEntity(*entity, "DropThroughPlatform");
						Entity* platform = nullptr;
						if (count < 2 || !context.Unwrap<Entity>("Entity", args[1], &platform) || !platform)
							throw std::logic_error("Entity:DropThroughPlatform expects an Entity platform");
						if (!platform->IsValid() || platform->GetScene() != entity->GetScene())
							throw std::logic_error("Entity:DropThroughPlatform platform entity is invalid or belongs to another scene");
						float duration = 0.35f;
						if (count >= 3 && !args[2].IsNil())
							duration = RequireFiniteFloat(args, count, "DropThroughPlatform", 2);
						Scene* scene = entity->GetScene();
						if (!scene)
							throw std::logic_error("Entity:DropThroughPlatform scene is invalid");
						scene->RegisterPlatformDropThrough(static_cast<entt::entity>(*platform), static_cast<entt::entity>(*entity), duration);
						return ScriptValue::Nil();
					} },
				{ "GetPosition", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetPosition");
						TransformComponent& tr = RequireTransform(*entity, "GetPosition");
						return NewUserdataOf(context, "vec3", tr.Location);
					} },
				{ "GetWorldPosition", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						auto& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetWorldPosition");
						auto& tr = RequireTransform(*entity, "GetWorldPosition");
						Scene& scene = *entity->GetScene();
						scene.EnsureWorldTransforms();
						const auto& registry = static_cast<const Scene&>(scene).GetRegistry();
						const auto* world = registry.try_get<WorldTransformComponent>(static_cast<entt::entity>(*entity));
						return NewUserdataOf(context, "vec3", world ? glm::vec3(world->Matrix[3]) : tr.Location);
					} },
				{ "SetPosition", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetPosition");
						TransformComponent& tr = RequireTransform(*entity, "SetPosition");
						glm::vec3* vec3Arg = nullptr;
						glm::vec2* vec2Arg = nullptr;
						if (count >= 2 && context.Unwrap<glm::vec3>("vec3", args[1], &vec3Arg) && vec3Arg)
						{
							tr.Location = *vec3Arg;
						}
						else if (count >= 2 && context.Unwrap<glm::vec2>("vec2", args[1], &vec2Arg) && vec2Arg)
						{
							tr.Location.x = vec2Arg->x;
							tr.Location.y = vec2Arg->y;
						}
						else
						{
							const float x = RequireFiniteFloat(args, count, "SetPosition", 1);
							const float y = RequireFiniteFloat(args, count, "SetPosition", 2);
							const float z = (count >= 4 && !args[3].IsNil()) ? RequireFiniteFloat(args, count, "SetPosition", 3) : tr.Location.z;
							tr.Location = glm::vec3(x, y, z);
						}
						MarkTransformDirtyAndSync2D(*entity, tr);
						return ScriptValue::Nil();
					} },
				{ "GetPosition2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetPosition2D");
						TransformComponent& tr = RequireTransform(*entity, "GetPosition2D");
						return NewUserdataOf(context, "vec2", glm::vec2(tr.Location.x, tr.Location.y));
					} },
				{ "SetPosition2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetPosition2D");
						TransformComponent& tr = RequireTransform(*entity, "SetPosition2D");
						glm::vec2* vec2Arg = nullptr;
						if (count >= 2 && context.Unwrap<glm::vec2>("vec2", args[1], &vec2Arg) && vec2Arg)
						{
							tr.Location.x = vec2Arg->x;
							tr.Location.y = vec2Arg->y;
						}
						else
						{
							tr.Location.x = RequireFiniteFloat(args, count, "SetPosition2D", 1);
							tr.Location.y = RequireFiniteFloat(args, count, "SetPosition2D", 2);
						}
						MarkTransformDirtyAndSync2D(*entity, tr);
						return ScriptValue::Nil();
					} },
				{ "Translate", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "Translate");
						TransformComponent& tr = RequireTransform(*entity, "Translate");
						glm::vec3* vec3Arg = nullptr;
						glm::vec2* vec2Arg = nullptr;
						if (count >= 2 && context.Unwrap<glm::vec3>("vec3", args[1], &vec3Arg) && vec3Arg)
						{
							tr.Location += *vec3Arg;
						}
						else if (count >= 2 && context.Unwrap<glm::vec2>("vec2", args[1], &vec2Arg) && vec2Arg)
						{
							tr.Location.x += vec2Arg->x;
							tr.Location.y += vec2Arg->y;
						}
						else
						{
							const float dx = RequireFiniteFloat(args, count, "Translate", 1);
							const float dy = RequireFiniteFloat(args, count, "Translate", 2);
							const float dz = (count >= 4 && !args[3].IsNil()) ? RequireFiniteFloat(args, count, "Translate", 3) : 0.0f;
							tr.Location += glm::vec3(dx, dy, dz);
						}
						MarkTransformDirtyAndSync2D(*entity, tr);
						return ScriptValue::Nil();
					} },
				{ "GetScale", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetScale");
						TransformComponent& tr = RequireTransform(*entity, "GetScale");
						return NewUserdataOf(context, "vec3", tr.Scale);
					} },
				{ "SetScale", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetScale");
						TransformComponent& tr = RequireTransform(*entity, "SetScale");
						glm::vec3* vec3Arg = nullptr;
						glm::vec2* vec2Arg = nullptr;
						if (count >= 2 && context.Unwrap<glm::vec3>("vec3", args[1], &vec3Arg) && vec3Arg)
						{
							tr.Scale = *vec3Arg;
						}
						else if (count >= 2 && context.Unwrap<glm::vec2>("vec2", args[1], &vec2Arg) && vec2Arg)
						{
							tr.Scale.x = vec2Arg->x;
							tr.Scale.y = vec2Arg->y;
						}
						else
						{
							const float sx = RequireFiniteFloat(args, count, "SetScale", 1);
							if (count < 3 || args[2].IsNil())
							{
								tr.Scale = glm::vec3(sx, sx, sx);
							}
							else
							{
								const float sy = RequireFiniteFloat(args, count, "SetScale", 2);
								const float sz = (count >= 4 && !args[3].IsNil()) ? RequireFiniteFloat(args, count, "SetScale", 3) : tr.Scale.z;
								tr.Scale = glm::vec3(sx, sy, sz);
							}
						}
						tr.Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
						return ScriptValue::Nil();
					} },
				{ "GetRotationEuler", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetRotationEuler");
						TransformComponent& tr = RequireTransform(*entity, "GetRotationEuler");
						return NewUserdataOf(context, "vec3", TransformSystem::ToEulerDegrees(tr.Rotation));
					} },
				{ "SetRotationEuler", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetRotationEuler");
						TransformComponent& tr = RequireTransform(*entity, "SetRotationEuler");
						glm::vec3* vec3Arg = nullptr;
						if (count >= 2 && context.Unwrap<glm::vec3>("vec3", args[1], &vec3Arg) && vec3Arg)
						{
							TransformSystem::SetRotation(tr, *vec3Arg);
						}
						else
						{
							const float rx = RequireFiniteFloat(args, count, "SetRotationEuler", 1);
							const float ry = RequireFiniteFloat(args, count, "SetRotationEuler", 2);
							const float rz = RequireFiniteFloat(args, count, "SetRotationEuler", 3);
							TransformSystem::SetRotation(tr, glm::vec3(rx, ry, rz));
						}
						MarkTransformDirtyAndSync2D(*entity, tr);
						return ScriptValue::Nil();
					} },
				{ "GetRotation2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetRotation2D");
						TransformComponent& tr = RequireTransform(*entity, "GetRotation2D");
						return ScriptValue::Number(static_cast<double>(TransformSystem::ToEulerDegrees(tr.Rotation).z));
					} },
				{ "SetRotation2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "SetRotation2D");
						TransformComponent& tr = RequireTransform(*entity, "SetRotation2D");
						const float deg = RequireFiniteFloat(args, count, "SetRotation2D", 1);
						glm::vec3 euler = TransformSystem::ToEulerDegrees(tr.Rotation);
						euler.z = deg;
						TransformSystem::SetRotation(tr, euler);
						MarkTransformDirtyAndSync2D(*entity, tr);
						return ScriptValue::Nil();
					} },
				{ "LookAt", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "LookAt");
						TransformComponent& tr = RequireTransform(*entity, "LookAt");
						glm::vec3 targetPos(0.0f);
						Entity* targetEnt = nullptr;
						glm::vec3* vec3Arg = nullptr;
						if (count >= 2 && context.Unwrap<Entity>("Entity", args[1], &targetEnt) && targetEnt)
						{
							TransformComponent& targetTr = RequireTransform(*targetEnt, "LookAt");
							targetPos = targetTr.Location;
						}
						else if (count >= 2 && context.Unwrap<glm::vec3>("vec3", args[1], &vec3Arg) && vec3Arg)
						{
							targetPos = *vec3Arg;
						}
						else
						{
							targetPos.x = RequireFiniteFloat(args, count, "LookAt", 1);
							targetPos.y = RequireFiniteFloat(args, count, "LookAt", 2);
							targetPos.z = RequireFiniteFloat(args, count, "LookAt", 3);
						}
						const glm::vec3 dir = targetPos - tr.Location;
						const float lenSq = glm::dot(dir, dir);
						if (lenSq > 1e-8f)
						{
							const glm::vec3 fwd = dir / std::sqrt(lenSq);
							glm::vec3 up(0.0f, 1.0f, 0.0f);
							if (std::abs(glm::dot(fwd, up)) > 0.999f)
								up = glm::vec3(0.0f, 0.0f, 1.0f);
							TransformSystem::SetRotation(tr, glm::quatLookAt(fwd, up));
						}
						return ScriptValue::Nil();
					} },
				{ "LookAt2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "LookAt2D");
						TransformComponent& tr = RequireTransform(*entity, "LookAt2D");
						glm::vec2 targetPos(0.0f);
						Entity* targetEnt = nullptr;
						glm::vec2* vec2Arg = nullptr;
						glm::vec3* vec3Arg = nullptr;
						if (count >= 2 && context.Unwrap<Entity>("Entity", args[1], &targetEnt) && targetEnt)
						{
							TransformComponent& targetTr = RequireTransform(*targetEnt, "LookAt2D");
							targetPos = glm::vec2(targetTr.Location.x, targetTr.Location.y);
						}
						else if (count >= 2 && context.Unwrap<glm::vec2>("vec2", args[1], &vec2Arg) && vec2Arg)
						{
							targetPos = *vec2Arg;
						}
						else if (count >= 2 && context.Unwrap<glm::vec3>("vec3", args[1], &vec3Arg) && vec3Arg)
						{
							targetPos = glm::vec2(vec3Arg->x, vec3Arg->y);
						}
						else
						{
							targetPos.x = RequireFiniteFloat(args, count, "LookAt2D", 1);
							targetPos.y = RequireFiniteFloat(args, count, "LookAt2D", 2);
						}
						const float dx = targetPos.x - tr.Location.x;
						const float dy = targetPos.y - tr.Location.y;
						if (dx * dx + dy * dy > 1e-8f)
						{
							const float angleDeg = glm::degrees(std::atan2(dy, dx));
							glm::vec3 euler = TransformSystem::ToEulerDegrees(tr.Rotation);
							euler.z = angleDeg;
							TransformSystem::SetRotation(tr, euler);
							MarkTransformDirtyAndSync2D(*entity, tr);
						}
						return ScriptValue::Nil();
					} },
				{ "GetForward", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetForward");
						TransformComponent& tr = RequireTransform(*entity, "GetForward");
						return NewUserdataOf(context, "vec3", glm::normalize(tr.Rotation * glm::vec3(0.0f, 0.0f, -1.0f)));
					} },
				{ "GetRight", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetRight");
						TransformComponent& tr = RequireTransform(*entity, "GetRight");
						return NewUserdataOf(context, "vec3", glm::normalize(tr.Rotation * glm::vec3(1.0f, 0.0f, 0.0f)));
					} },
				{ "GetUp", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "GetUp");
						TransformComponent& tr = RequireTransform(*entity, "GetUp");
						return NewUserdataOf(context, "vec3", glm::normalize(tr.Rotation * glm::vec3(0.0f, 1.0f, 0.0f)));
					} },
				{ "DistanceTo", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "DistanceTo");
						TransformComponent& tr = RequireTransform(*entity, "DistanceTo");
						glm::vec3 targetPos(0.0f);
						Entity* targetEnt = nullptr;
						glm::vec3* vec3Arg = nullptr;
						glm::vec2* vec2Arg = nullptr;
						if (count >= 2 && context.Unwrap<Entity>("Entity", args[1], &targetEnt) && targetEnt)
						{
							TransformComponent& targetTr = RequireTransform(*targetEnt, "DistanceTo");
							targetPos = targetTr.Location;
						}
						else if (count >= 2 && context.Unwrap<glm::vec3>("vec3", args[1], &vec3Arg) && vec3Arg)
						{
							targetPos = *vec3Arg;
						}
						else if (count >= 2 && context.Unwrap<glm::vec2>("vec2", args[1], &vec2Arg) && vec2Arg)
						{
							targetPos = glm::vec3(vec2Arg->x, vec2Arg->y, tr.Location.z);
						}
						else
						{
							throw std::logic_error("Entity:DistanceTo expects an Entity, vec3, or vec2 argument");
						}
						return ScriptValue::Number(static_cast<double>(glm::distance(tr.Location, targetPos)));
					} },
				{ "StartTask", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "StartTask");
						RequireEntity(*entity, "StartTask");
						if (count < 2 || !args[1].IsFunction())
							throw std::logic_error("Entity:StartTask expects a function argument");
						std::string err;
						const ScriptTaskHandle handle = ScriptTaskScheduler::SpawnEntityTask(*entity, args[1], &err);
						if (handle == 0)
							throw std::logic_error(err.empty() ? "Entity:StartTask failed to spawn task" : err);
						return ScriptValue::Number(static_cast<double>(handle));
					} },
				{ "CancelTasks", [](const ScriptValue* args, std::size_t count) -> ScriptValue
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						Entity* entity = Receiver(context, args, count, "CancelTasks");
						RequireEntity(*entity, "CancelTasks");
						return ScriptValue::Number(static_cast<double>(ScriptTaskScheduler::CancelEntityTasks(*entity)));
					} },
			};

			ScriptUserTypeDesc desc;
			desc.Name = "Entity";
			desc.UserdataSize = sizeof(Entity);
			desc.Methods = methods;
			desc.MethodCount = sizeof(methods) / sizeof(methods[0]);
			desc.Destructor = nullptr;

			std::string error;
			if (!bindings.RegisterUserType(desc, &error))
				throw std::logic_error("Entity registration failed: " + error);
		};
		LuaReflectionRegistry::Register(type);
	}
}
