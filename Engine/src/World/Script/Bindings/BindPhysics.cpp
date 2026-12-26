#include "wldpch.h"
#include "World/Script/Bindings/BindPhysics.h"

#include "World/Physics/CharacterController.h"
#include "World/Physics/ClothSystem.h"
#include "World/Physics/Deformation/LocalVolume.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/PhysicsQuery.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Physics/PhysicsMaterial.h"
#include "World/Utils/Paths.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	namespace
	{
		const char* TypeNameOf(const ScriptValue& value)
		{
			return value.TypeName();
		}

		std::string MethodSignature(const std::string& table, const ScriptServiceMethod& method)
		{
			std::string signature = table + "." + method.Name + "(";
			for (std::size_t i = 0; i < method.ParamCount; ++i)
			{
				if (i) signature += ", ";
				signature += method.Params[i].Name;
				if (!method.Params[i].Required) signature += "?";
				signature += ": ";
				signature += method.Params[i].LuaType;
			}
			return signature + ")";
		}

		void NormalizeArgs(const ScriptValue*& args, std::size_t& count)
		{
			if (count > 0 && args[0].IsTable())
			{
				++args;
				--count;
			}
		}

		void CheckArgumentCount(const std::string& table, const ScriptServiceMethod& method,
			std::size_t count, std::size_t minimum)
		{
			if (count < minimum || count > method.ExpectedArgs)
				throw std::logic_error(MethodSignature(table, method) + " expects between " +
					std::to_string(minimum) + " and " + std::to_string(method.ExpectedArgs) +
					" argument(s); got " + std::to_string(count));
		}

		bool MatchesType(ScriptServiceArgType accepted, const ScriptValue& value)
		{
			if ((static_cast<uint32_t>(accepted) & static_cast<uint32_t>(ScriptServiceArgType::Boolean)) &&
				value.IsBoolean())
				return true;
			if ((static_cast<uint32_t>(accepted) & static_cast<uint32_t>(ScriptServiceArgType::Number)) &&
				(value.IsNumber() || value.IsUserdata()))
				return true;
			if ((static_cast<uint32_t>(accepted) & static_cast<uint32_t>(ScriptServiceArgType::String)) &&
				value.IsString())
				return true;
			if ((static_cast<uint32_t>(accepted) & static_cast<uint32_t>(ScriptServiceArgType::Table)) &&
				value.IsTable())
				return true;
			return false;
		}

		const ScriptValue& RequireArg(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			if (index >= argCount || args[index].IsNil())
				throw std::logic_error(MethodSignature(table, method) + " is missing required argument " +
					std::to_string(index + 1));
			if (!MatchesType(method.Params[index].Accepted, args[index]))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be " + method.Params[index].LuaType +
					", got " + TypeNameOf(args[index]));
			return args[index];
		}

		double RequireNumber(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const ScriptValue& value = RequireArg(table, method, args, argCount, index);
			double result = 0.0;
			if (!value.AsNumber(&result))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be " + method.Params[index].LuaType);
			return result;
		}

		double OptionalNumber(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index, double fallback)
		{
			if (index >= argCount || args[index].IsNil())
				return fallback;
			if (!MatchesType(method.Params[index].Accepted, args[index]))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be " + method.Params[index].LuaType +
					", got " + TypeNameOf(args[index]));
			double result = fallback;
			args[index].AsNumber(&result);
			return result;
		}

		std::string RequireString(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const ScriptValue& value = RequireArg(table, method, args, argCount, index);
			std::string result;
			if (!value.AsString(&result))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be " + method.Params[index].LuaType);
			return result;
		}

		bool RequireBool(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const ScriptValue& value = RequireArg(table, method, args, argCount, index);
			bool result = false;
			if (!value.AsBool(&result))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be " + method.Params[index].LuaType);
			return result;
		}

		entt::entity RequireEntityId(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t count, std::size_t index)
		{
			if (index >= count || args[index].IsNil())
				throw std::logic_error(MethodSignature(table, method) + " is missing required argument " +
					std::to_string(index + 1) + " ('" + method.Params[index].Name + "')");

			const ScriptValue& val = args[index];
			if (val.IsNumber())
			{
				double num = 0.0;
				val.AsNumber(&num);
				return static_cast<entt::entity>(static_cast<uint32_t>(num));
			}

			ScriptBindingContext& context = ScriptEngine::GetBindingContext();
			Entity* entityPtr = nullptr;
			if (context.Unwrap<Entity>("Entity", val, &entityPtr) && entityPtr && entityPtr->IsValid())
			{
				return static_cast<entt::entity>(*entityPtr);
			}

			throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
				" ('" + method.Params[index].Name + "') must be number or Entity, got " + TypeNameOf(val));
		}


		ScriptValue PhysicsRaycastImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[0];
			CheckArgumentCount("Physics", method, count, 6);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.Raycast requires an active scene");

			const float ox = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float oy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float oz = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float dx = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			const float dy = static_cast<float>(RequireNumber("Physics", method, args, count, 4));
			const float dz = static_cast<float>(RequireNumber("Physics", method, args, count, 5));
			const float maxDist = static_cast<float>(OptionalNumber("Physics", method, args, count, 6, 1000.0));
			const uint32_t mask = static_cast<uint32_t>(static_cast<uint64_t>(OptionalNumber("Physics", method, args, count, 7, 4294967295.0)));

			Physics::RaycastHit hit = Physics::PhysicsQuerySystem::Raycast(*scene, glm::vec3(ox, oy, oz), glm::vec3(dx, dy, dz), maxDist, mask);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("Hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("Distance", ScriptValue::Number(static_cast<double>(hit.Distance)));
			result.SetField("distance", ScriptValue::Number(static_cast<double>(hit.Distance)));

			ScriptTableRef pt = ScriptEngine::GetState().CreateTable();
			pt.SetField("x", ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetField("y", ScriptValue::Number(static_cast<double>(hit.Point.y)));
			pt.SetField("z", ScriptValue::Number(static_cast<double>(hit.Point.z)));
			pt.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Point.y)));
			pt.SetArrayElement(3, ScriptValue::Number(static_cast<double>(hit.Point.z)));
			result.SetField("Point", pt.ToValue());
			result.SetField("point", pt.ToValue());

			ScriptTableRef norm = ScriptEngine::GetState().CreateTable();
			norm.SetField("x", ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetField("y", ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			norm.SetField("z", ScriptValue::Number(static_cast<double>(hit.Normal.z)));
			norm.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			norm.SetArrayElement(3, ScriptValue::Number(static_cast<double>(hit.Normal.z)));
			result.SetField("Normal", norm.ToValue());
			result.SetField("normal", norm.ToValue());

			const double entId = (hit.Hit && hit.Entity != entt::null) ? static_cast<double>(static_cast<uint32_t>(hit.Entity)) : 0.0;
			result.SetField("Entity", ScriptValue::Number(entId));
			result.SetField("entity", ScriptValue::Number(entId));

			return result.ToValue();
		}

		ScriptValue PhysicsRaycast2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[1];
			CheckArgumentCount("Physics", method, count, 4);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.Raycast2D requires an active scene");

			const float ox = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float oy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float dx = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float dy = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			const float maxDist = static_cast<float>(OptionalNumber("Physics", method, args, count, 4, 1000.0));
			const uint32_t mask = static_cast<uint32_t>(static_cast<uint64_t>(OptionalNumber("Physics", method, args, count, 5, 4294967295.0)));

			Physics::RaycastHit hit = Physics::PhysicsQuerySystem::Raycast2D(*scene, glm::vec2(ox, oy), glm::vec2(dx, dy), maxDist, mask);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("Hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("Distance", ScriptValue::Number(static_cast<double>(hit.Distance)));
			result.SetField("distance", ScriptValue::Number(static_cast<double>(hit.Distance)));

			ScriptTableRef pt = ScriptEngine::GetState().CreateTable();
			pt.SetField("x", ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetField("y", ScriptValue::Number(static_cast<double>(hit.Point.y)));
			pt.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Point.y)));
			result.SetField("Point", pt.ToValue());
			result.SetField("point", pt.ToValue());

			ScriptTableRef norm = ScriptEngine::GetState().CreateTable();
			norm.SetField("x", ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetField("y", ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			norm.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			result.SetField("Normal", norm.ToValue());
			result.SetField("normal", norm.ToValue());

			const double entId = (hit.Hit && hit.Entity != entt::null) ? static_cast<double>(static_cast<uint32_t>(hit.Entity)) : 0.0;
			result.SetField("Entity", ScriptValue::Number(entId));
			result.SetField("entity", ScriptValue::Number(entId));

			return result.ToValue();
		}

		ScriptValue PhysicsSphereCastImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[2];
			CheckArgumentCount("Physics", method, count, 7);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.SphereCast requires an active scene");

			const float ox = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float oy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float oz = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float radius = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			const float dx = static_cast<float>(RequireNumber("Physics", method, args, count, 4));
			const float dy = static_cast<float>(RequireNumber("Physics", method, args, count, 5));
			const float dz = static_cast<float>(RequireNumber("Physics", method, args, count, 6));
			const float maxDist = static_cast<float>(OptionalNumber("Physics", method, args, count, 7, 1000.0));
			const uint32_t mask = static_cast<uint32_t>(static_cast<uint64_t>(OptionalNumber("Physics", method, args, count, 8, 4294967295.0)));

			Physics::ShapeCastHit hit = Physics::PhysicsQuerySystem::SphereCast(*scene, glm::vec3(ox, oy, oz), radius, glm::vec3(dx, dy, dz), maxDist, mask);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("Hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("Distance", ScriptValue::Number(static_cast<double>(hit.Distance)));
			result.SetField("distance", ScriptValue::Number(static_cast<double>(hit.Distance)));
			result.SetField("PenetrationDepth", ScriptValue::Number(static_cast<double>(hit.PenetrationDepth)));
			result.SetField("penetrationDepth", ScriptValue::Number(static_cast<double>(hit.PenetrationDepth)));

			ScriptTableRef pt = ScriptEngine::GetState().CreateTable();
			pt.SetField("x", ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetField("y", ScriptValue::Number(static_cast<double>(hit.Point.y)));
			pt.SetField("z", ScriptValue::Number(static_cast<double>(hit.Point.z)));
			pt.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Point.y)));
			pt.SetArrayElement(3, ScriptValue::Number(static_cast<double>(hit.Point.z)));
			result.SetField("Point", pt.ToValue());
			result.SetField("point", pt.ToValue());

			ScriptTableRef norm = ScriptEngine::GetState().CreateTable();
			norm.SetField("x", ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetField("y", ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			norm.SetField("z", ScriptValue::Number(static_cast<double>(hit.Normal.z)));
			norm.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			norm.SetArrayElement(3, ScriptValue::Number(static_cast<double>(hit.Normal.z)));
			result.SetField("Normal", norm.ToValue());
			result.SetField("normal", norm.ToValue());

			const double entId = (hit.Hit && hit.Entity != entt::null) ? static_cast<double>(static_cast<uint32_t>(hit.Entity)) : 0.0;
			result.SetField("Entity", ScriptValue::Number(entId));
			result.SetField("entity", ScriptValue::Number(entId));

			return result.ToValue();
		}

		ScriptValue PhysicsOverlapSphereImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[3];
			CheckArgumentCount("Physics", method, count, 4);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.OverlapSphere requires an active scene");

			const float cx = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float cy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float cz = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float radius = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			const uint32_t mask = static_cast<uint32_t>(static_cast<uint64_t>(OptionalNumber("Physics", method, args, count, 4, 4294967295.0)));

			std::vector<entt::entity> entities = Physics::PhysicsQuerySystem::OverlapSphere(*scene, glm::vec3(cx, cy, cz), radius, mask);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			for (std::size_t i = 0; i < entities.size(); ++i)
			{
				result.SetArrayElement(i + 1, ScriptValue::Number(static_cast<double>(static_cast<uint32_t>(entities[i]))));
			}
			result.SetField("Count", ScriptValue::Number(static_cast<double>(entities.size())));
			result.SetField("count", ScriptValue::Number(static_cast<double>(entities.size())));

			return result.ToValue();
		}

		ScriptValue PhysicsOverlapCircleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[4];
			CheckArgumentCount("Physics", method, count, 3);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.OverlapCircle requires an active scene");

			const float cx = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float cy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float radius = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const uint32_t mask = static_cast<uint32_t>(static_cast<uint64_t>(OptionalNumber("Physics", method, args, count, 3, 4294967295.0)));

			std::vector<entt::entity> entities = Physics::PhysicsQuerySystem::OverlapSphere(*scene, glm::vec3(cx, cy, 0.0f), radius, mask);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			for (std::size_t i = 0; i < entities.size(); ++i)
			{
				result.SetArrayElement(i + 1, ScriptValue::Number(static_cast<double>(static_cast<uint32_t>(entities[i]))));
			}
			result.SetField("Count", ScriptValue::Number(static_cast<double>(entities.size())));
			result.SetField("count", ScriptValue::Number(static_cast<double>(entities.size())));

			return result.ToValue();
		}

		ScriptValue PhysicsMoveAndSlideImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[5];
			CheckArgumentCount("Physics", method, count, 5);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.MoveAndSlide requires an active scene");

			entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const float dispX = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float dispY = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float dispZ = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			const float dt = static_cast<float>(RequireNumber("Physics", method, args, count, 4));

			glm::vec3 actualDisplacement = CharacterControllerSystem::MoveAndSlide(*scene, ent, glm::vec3(dispX, dispY, dispZ), dt);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("x", ScriptValue::Number(static_cast<double>(actualDisplacement.x)));
			result.SetField("y", ScriptValue::Number(static_cast<double>(actualDisplacement.y)));
			result.SetField("z", ScriptValue::Number(static_cast<double>(actualDisplacement.z)));
			result.SetArrayElement(1, ScriptValue::Number(static_cast<double>(actualDisplacement.x)));
			result.SetArrayElement(2, ScriptValue::Number(static_cast<double>(actualDisplacement.y)));
			result.SetArrayElement(3, ScriptValue::Number(static_cast<double>(actualDisplacement.z)));

			return result.ToValue();
		}

		ScriptValue PhysicsCanJumpImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[6];
			CheckArgumentCount("Physics", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.CanJump requires an active scene");

			entt::entity ent = RequireEntityId("Physics", method, args, count, 0);

			const auto* kcc = static_cast<const Scene*>(scene)->GetRegistry().try_get<CharacterControllerComponent>(ent);
			if (!kcc)
				return ScriptValue::Boolean(false);

			return ScriptValue::Boolean(CharacterControllerSystem::CanJump(*kcc));
		}

		ScriptValue PhysicsTryJumpImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[7];
			CheckArgumentCount("Physics", method, count, 2);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.TryJump requires an active scene");

			entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const float jumpSpeed = static_cast<float>(RequireNumber("Physics", method, args, count, 1));

			auto* kcc = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry()).try_get<CharacterControllerComponent>(ent);
			if (!kcc)
				return ScriptValue::Boolean(false);

			return ScriptValue::Boolean(CharacterControllerSystem::TryJump(*kcc, jumpSpeed));
		}

		ScriptValue PhysicsGetChannelMaskImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[8];
			CheckArgumentCount("Physics", method, count, 1);

			const std::string channelName = RequireString("Physics", method, args, count, 0);
			const int idx = PhysicsSettings::FindChannelIndex(channelName);
			if (idx < 0 || idx >= 64)
			{
				return ScriptValue::Number(static_cast<double>(0xFFFFFFFFu));
			}
			const uint32_t mask = PhysicsSettings::GetMaskForChannel(static_cast<uint8_t>(idx));
			return ScriptValue::Number(static_cast<double>(mask));
		}

		ScriptValue PhysicsSetChannelCollisionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[9];
			CheckArgumentCount("Physics", method, count, 3);

			const double a = RequireNumber("Physics", method, args, count, 0);
			const double b = RequireNumber("Physics", method, args, count, 1);
			const bool collide = RequireBool("Physics", method, args, count, 2);

			if (a >= 0.0 && a < 64.0 && b >= 0.0 && b < 64.0)
			{
				PhysicsSettings::SetChannelCollision(
					static_cast<uint8_t>(static_cast<int>(a)),
					static_cast<uint8_t>(static_cast<int>(b)),
					collide);
			}
			return ScriptValue::Nil();
		}

		ScriptValue PhysicsGetChannelCollisionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[10];
			CheckArgumentCount("Physics", method, count, 2);

			const double a = RequireNumber("Physics", method, args, count, 0);
			const double b = RequireNumber("Physics", method, args, count, 1);
			if (a < 0.0 || a >= 64.0 || b < 0.0 || b >= 64.0)
			{
				return ScriptValue::Boolean(false);
			}
			const bool result = PhysicsSettings::GetChannelCollision(
				static_cast<uint8_t>(static_cast<int>(a)),
				static_cast<uint8_t>(static_cast<int>(b)));
			return ScriptValue::Boolean(result);
		}

		ScriptValue PhysicsGetChannelNameImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[11];
			CheckArgumentCount("Physics", method, count, 1);

			const double index = RequireNumber("Physics", method, args, count, 0);
			if (index < 0.0 || index >= 64.0)
			{
				return ScriptValue::String("");
			}
			const std::string_view name = PhysicsSettings::GetChannelName(
				static_cast<uint8_t>(static_cast<int>(index)));
			return ScriptValue::String(std::string(name));
		}

		ScriptValue PhysicsFindChannelImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[12];
			CheckArgumentCount("Physics", method, count, 1);

			const std::string name = RequireString("Physics", method, args, count, 0);
			const int index = PhysicsSettings::FindChannelIndex(name);
			return ScriptValue::Number(static_cast<double>(index));
		}

		ScriptValue PhysicsGetCollisionResponseImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[13];
			CheckArgumentCount("Physics", method, count, 2);

			const double a = RequireNumber("Physics", method, args, count, 0);
			const double b = RequireNumber("Physics", method, args, count, 1);
			if (a < 0.0 || a >= 64.0 || b < 0.0 || b >= 64.0)
			{
				return ScriptValue::Number(0.0);
			}
			const Asset::CollisionResponse resp = PhysicsSettings::GetCollisionResponse(
				static_cast<uint8_t>(static_cast<int>(a)),
				static_cast<uint8_t>(static_cast<int>(b)));
			return ScriptValue::Number(static_cast<double>(static_cast<uint8_t>(resp)));
		}

		ScriptValue PhysicsSetCollisionResponseImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[14];
			CheckArgumentCount("Physics", method, count, 3);

			const double a = RequireNumber("Physics", method, args, count, 0);
			const double b = RequireNumber("Physics", method, args, count, 1);
			const double resp = RequireNumber("Physics", method, args, count, 2);

			if (a >= 0.0 && a < 64.0 && b >= 0.0 && b < 64.0)
			{
				const uint8_t respVal = static_cast<uint8_t>(std::clamp(static_cast<int>(resp), 0, 2));
				PhysicsSettings::SetCollisionResponse(
					static_cast<uint8_t>(static_cast<int>(a)),
					static_cast<uint8_t>(static_cast<int>(b)),
					static_cast<Asset::CollisionResponse>(respVal));
			}
			return ScriptValue::Nil();
		}

		ScriptValue PhysicsEvaluateInteractionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[15];
			CheckArgumentCount("Physics", method, count, 2);

			const double a = RequireNumber("Physics", method, args, count, 0);
			const double b = RequireNumber("Physics", method, args, count, 1);
			if (a < 0.0 || a >= 64.0 || b < 0.0 || b >= 64.0)
			{
				return ScriptValue::Number(0.0);
			}
			const Asset::CollisionResponse resp = PhysicsSettings::EvaluateInteraction(
				static_cast<uint8_t>(static_cast<int>(a)),
				static_cast<uint8_t>(static_cast<int>(b)));
			return ScriptValue::Number(static_cast<double>(static_cast<uint8_t>(resp)));
		}

		ScriptValue PhysicsGetProfileImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[16];
			CheckArgumentCount("Physics", method, count, 1);

			const std::string name = RequireString("Physics", method, args, count, 0);
			const Asset::CollisionProfile* profile = PhysicsSettings::FindProfile(name);
			if (!profile)
			{
				return ScriptValue::Nil();
			}

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("Name", ScriptValue::String(profile->Name));
			result.SetField("name", ScriptValue::String(profile->Name));
			result.SetField("ObjectType", ScriptValue::Number(static_cast<double>(profile->ObjectType)));
			result.SetField("objectType", ScriptValue::Number(static_cast<double>(profile->ObjectType)));
			const std::string_view objTypeName = PhysicsSettings::GetChannelName(profile->ObjectType);
			result.SetField("ObjectTypeName", ScriptValue::String(std::string(objTypeName)));
			result.SetField("objectTypeName", ScriptValue::String(std::string(objTypeName)));

			return result.ToValue();
		}

		ScriptValue PhysicsRaycastTraceImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[17];
			CheckArgumentCount("Physics", method, count, 7);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.RaycastTrace requires an active scene");

			const float ox = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float oy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float oz = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float dx = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			const float dy = static_cast<float>(RequireNumber("Physics", method, args, count, 4));
			const float dz = static_cast<float>(RequireNumber("Physics", method, args, count, 5));
			const std::string traceChannel = RequireString("Physics", method, args, count, 6);
			const float maxDist = static_cast<float>(OptionalNumber("Physics", method, args, count, 7, 1000.0));

			Physics::TraceHit hit = Physics::PhysicsQuerySystem::RaycastTrace(*scene, glm::vec3(ox, oy, oz), glm::vec3(dx, dy, dz), traceChannel, maxDist);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("Hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("hit", ScriptValue::Boolean(hit.Hit));
			result.SetField("Distance", ScriptValue::Number(static_cast<double>(hit.Distance)));
			result.SetField("distance", ScriptValue::Number(static_cast<double>(hit.Distance)));

			ScriptTableRef pt = ScriptEngine::GetState().CreateTable();
			pt.SetField("x", ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetField("y", ScriptValue::Number(static_cast<double>(hit.Point.y)));
			pt.SetField("z", ScriptValue::Number(static_cast<double>(hit.Point.z)));
			pt.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Point.x)));
			pt.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Point.y)));
			pt.SetArrayElement(3, ScriptValue::Number(static_cast<double>(hit.Point.z)));
			result.SetField("Point", pt.ToValue());
			result.SetField("point", pt.ToValue());

			ScriptTableRef norm = ScriptEngine::GetState().CreateTable();
			norm.SetField("x", ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetField("y", ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			norm.SetField("z", ScriptValue::Number(static_cast<double>(hit.Normal.z)));
			norm.SetArrayElement(1, ScriptValue::Number(static_cast<double>(hit.Normal.x)));
			norm.SetArrayElement(2, ScriptValue::Number(static_cast<double>(hit.Normal.y)));
			norm.SetArrayElement(3, ScriptValue::Number(static_cast<double>(hit.Normal.z)));
			result.SetField("Normal", norm.ToValue());
			result.SetField("normal", norm.ToValue());

			const double entId = (hit.Hit && hit.Entity != entt::null) ? static_cast<double>(static_cast<uint32_t>(hit.Entity)) : 0.0;
			result.SetField("Entity", ScriptValue::Number(entId));
			result.SetField("entity", ScriptValue::Number(entId));

			result.SetField("Response", ScriptValue::Number(static_cast<double>(static_cast<uint8_t>(hit.Response))));
			result.SetField("response", ScriptValue::Number(static_cast<double>(static_cast<uint8_t>(hit.Response))));

			return result.ToValue();
		}

		ScriptValue PhysicsLoadMaterialImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[18];
			CheckArgumentCount("Physics", method, count, 1);

			const std::string path = RequireString("Physics", method, args, count, 0);
			std::filesystem::path p(path);
			if (!p.is_absolute() && !std::filesystem::exists(p))
			{
				std::filesystem::path assetPath = World::Paths::AssetRoot() / p;
				if (std::filesystem::exists(assetPath))
					p = assetPath;
				else if (path.rfind("assets/", 0) == 0 || path.rfind("assets\\", 0) == 0)
				{
					std::filesystem::path stripped = World::Paths::AssetRoot() / path.substr(7);
					if (std::filesystem::exists(stripped))
						p = stripped;
				}
			}

			PhysicsMaterial mat;
			if (!PhysicsMaterial::LoadFromFile(p.string(), mat))
				return ScriptValue::Nil();

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("Friction", ScriptValue::Number(static_cast<double>(mat.Friction)));
			result.SetField("Restitution", ScriptValue::Number(static_cast<double>(mat.Restitution)));
			result.SetField("FrictionCombine", ScriptValue::Number(static_cast<double>(static_cast<uint8_t>(mat.FrictionCombine))));
			result.SetField("RestitutionCombine", ScriptValue::Number(static_cast<double>(static_cast<uint8_t>(mat.RestitutionCombine))));
			return result.ToValue();
		}

		ScriptValue PhysicsApplyMaterialImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[19];
			CheckArgumentCount("Physics", method, count, 2);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.ApplyMaterial requires an active scene");

			entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(ent))
				return ScriptValue::Boolean(false);

			PhysicsMaterial mat;
			std::string path;
			ScriptTableRef tbl;
			if (args[1].AsString(&path))
			{
				std::filesystem::path p(path);
				if (!p.is_absolute() && !std::filesystem::exists(p))
				{
					std::filesystem::path assetPath = World::Paths::AssetRoot() / p;
					if (std::filesystem::exists(assetPath))
						p = assetPath;
					else if (path.rfind("assets/", 0) == 0 || path.rfind("assets\\", 0) == 0)
					{
						std::filesystem::path stripped = World::Paths::AssetRoot() / path.substr(7);
						if (std::filesystem::exists(stripped))
							p = stripped;
					}
				}
				if (!PhysicsMaterial::LoadFromFile(p.string(), mat))
					return ScriptValue::Boolean(false);
			}
			else if (args[1].AsTable(&tbl))
			{
				ScriptValue vF = tbl.GetField("Friction");
				double dF = 0.0;
				if (vF.AsNumber(&dF)) mat.Friction = static_cast<float>(dF);

				ScriptValue vR = tbl.GetField("Restitution");
				double dR = 0.0;
				if (vR.AsNumber(&dR)) mat.Restitution = static_cast<float>(dR);

				ScriptValue vFC = tbl.GetField("FrictionCombine");
				double dFC = 0.0;
				if (vFC.AsNumber(&dFC)) mat.FrictionCombine = static_cast<PhysMatCombineMode>(static_cast<uint8_t>(dFC));

				ScriptValue vRC = tbl.GetField("RestitutionCombine");
				double dRC = 0.0;
				if (vRC.AsNumber(&dRC)) mat.RestitutionCombine = static_cast<PhysMatCombineMode>(static_cast<uint8_t>(dRC));
			}
			else
			{
				return ScriptValue::Boolean(false);
			}

			auto* comp = reg.try_get<PhysicsMaterialComponent>(ent);
			if (!comp)
			{
				comp = &reg.emplace<PhysicsMaterialComponent>(ent);
			}
			comp->Friction = mat.Friction;
			comp->Restitution = mat.Restitution;
			comp->FrictionCombine = mat.FrictionCombine;
			comp->RestitutionCombine = mat.RestitutionCombine;

			return ScriptValue::Boolean(true);
		}

		ScriptValue PhysicsMoveAndSlide2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[20];
			CheckArgumentCount("Physics", method, count, 4);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.MoveAndSlide2D requires an active scene");

			entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const float vx = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float vy = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float dt = static_cast<float>(RequireNumber("Physics", method, args, count, 3));

			Physics::PhysicsQuerySystem::MoveAndSlide2DResult r = Physics::PhysicsQuerySystem::MoveAndSlide2D(*scene, ent, glm::vec2(vx, vy), dt);

			bool onFloor = false;
			bool onCeiling = false;
			bool onWall = false;
			float normalX = 0.0f;
			float normalY = 0.0f;
			if (r.Collided)
			{
				if (vy < -0.001f && std::abs(r.FinalVelocity.y) < std::abs(vy) * 0.5f)
				{
					onFloor = true;
					normalY = 1.0f;
				}
				else if (vy > 0.001f && std::abs(r.FinalVelocity.y) < std::abs(vy) * 0.5f)
				{
					onCeiling = true;
					normalY = -1.0f;
				}
				if (std::abs(vx) > 0.001f && std::abs(r.FinalVelocity.x) < std::abs(vx) * 0.5f)
				{
					onWall = true;
					normalX = (vx > 0.0f) ? -1.0f : 1.0f;
				}
			}

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("x", ScriptValue::Number(static_cast<double>(r.FinalPosition.x)));
			result.SetField("y", ScriptValue::Number(static_cast<double>(r.FinalPosition.y)));
			result.SetField("vx", ScriptValue::Number(static_cast<double>(r.FinalVelocity.x)));
			result.SetField("vy", ScriptValue::Number(static_cast<double>(r.FinalVelocity.y)));
			result.SetField("collided", ScriptValue::Boolean(r.Collided));
			result.SetField("onFloor", ScriptValue::Boolean(onFloor));
			result.SetField("onWall", ScriptValue::Boolean(onWall));
			result.SetField("onCeiling", ScriptValue::Boolean(onCeiling));
			result.SetField("normalX", ScriptValue::Number(static_cast<double>(normalX)));
			result.SetField("normalY", ScriptValue::Number(static_cast<double>(normalY)));
			result.SetArrayElement(1, ScriptValue::Number(static_cast<double>(r.FinalPosition.x)));
			result.SetArrayElement(2, ScriptValue::Number(static_cast<double>(r.FinalPosition.y)));
			return result.ToValue();
		}

		struct Platformer2DRuntimeState
		{
			float VelocityY = 0.0f;
			float CoyoteTimer = 0.0f;
			float JumpBufferTimer = 0.0f;
		};

		std::unordered_map<uint32_t, Platformer2DRuntimeState>& GetPlatformer2DStates()
		{
			static std::unordered_map<uint32_t, Platformer2DRuntimeState> s_States;
			return s_States;
		}

		ScriptValue PhysicsMovePlatformer2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[21];
			CheckArgumentCount("Physics", method, count, 3);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.MovePlatformer2D requires an active scene");

			entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const float inputX = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			bool jumpPressed = false;
			if (count >= 3 && args[2].IsBoolean())
				args[2].AsBool(&jumpPressed);
			const float moveSpeed = static_cast<float>(OptionalNumber("Physics", method, args, count, 3, 7.5));
			const float jumpSpeed = static_cast<float>(OptionalNumber("Physics", method, args, count, 4, 12.0));
			const float gravity = static_cast<float>(OptionalNumber("Physics", method, args, count, 5, 28.0));
			const float dt = std::max(0.0001f, static_cast<float>(OptionalNumber("Physics", method, args, count, 6, 0.016)));

			auto& state = GetPlatformer2DStates()[static_cast<uint32_t>(ent)];
			state.CoyoteTimer = std::max(0.0f, state.CoyoteTimer - dt);
			state.JumpBufferTimer = std::max(0.0f, state.JumpBufferTimer - dt);
			if (jumpPressed)
				state.JumpBufferTimer = 0.12f;

			state.VelocityY = std::max(-38.0f, state.VelocityY - gravity * dt);

			bool jumped = false;
			if (state.JumpBufferTimer > 0.0f && state.CoyoteTimer > 0.0f)
			{
				state.VelocityY = jumpSpeed;
				state.CoyoteTimer = 0.0f;
				state.JumpBufferTimer = 0.0f;
				jumped = true;
			}

			const float vx = inputX * moveSpeed;
			const float preMoveVy = state.VelocityY;
			Physics::PhysicsQuerySystem::MoveAndSlide2DResult r =
				Physics::PhysicsQuerySystem::MoveAndSlide2D(*scene, ent, glm::vec2(vx, preMoveVy), dt);

			bool onFloor = false;
			bool onCeiling = false;
			bool onWall = false;
			if (r.Collided)
			{
				if (preMoveVy <= 0.0f && std::abs(r.FinalVelocity.y) < std::abs(preMoveVy) * 0.5f)
				{
					onFloor = true;
					state.VelocityY = 0.0f;
					state.CoyoteTimer = 0.12f;
				}
				else if (preMoveVy > 0.0f && std::abs(r.FinalVelocity.y) < std::abs(preMoveVy) * 0.5f)
				{
					onCeiling = true;
					state.VelocityY = 0.0f;
				}
				if (std::abs(vx) > 0.001f && std::abs(r.FinalVelocity.x) < std::abs(vx) * 0.5f)
				{
					onWall = true;
				}
			}

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("x", ScriptValue::Number(static_cast<double>(r.FinalPosition.x)));
			result.SetField("y", ScriptValue::Number(static_cast<double>(r.FinalPosition.y)));
			result.SetField("vx", ScriptValue::Number(static_cast<double>(r.FinalVelocity.x)));
			result.SetField("vy", ScriptValue::Number(static_cast<double>(state.VelocityY)));
			result.SetField("onFloor", ScriptValue::Boolean(onFloor));
			result.SetField("onWall", ScriptValue::Boolean(onWall));
			result.SetField("onCeiling", ScriptValue::Boolean(onCeiling));
			result.SetField("jumped", ScriptValue::Boolean(jumped));
			result.SetField("collided", ScriptValue::Boolean(r.Collided));
			return result.ToValue();
		}

		ScriptValue PhysicsOverlapCircleByTagImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[22];
			CheckArgumentCount("Physics", method, count, 3);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.OverlapCircleByTag requires an active scene");

			const float cx = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float cy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float radius = std::max(0.0f, static_cast<float>(RequireNumber("Physics", method, args, count, 2)));
			std::string tagFilter;
			if (count >= 4 && args[3].IsString())
				args[3].AsString(&tagFilter);

			const float radSq = radius * radius;
			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			ScriptBindingContext& context = ScriptEngine::GetBindingContext();
			ScriptTableRef arr = ScriptEngine::GetState().CreateTable();
			std::size_t idx = 1;

			for (const entt::entity handle : reg.view<TransformComponent>())
			{
				if (!scene->IsVisibleToCurrentScriptUpdate(handle))
					continue;
				if (!tagFilter.empty())
				{
					const auto* tagComp = reg.try_get<TagComponent>(handle);
					if (!tagComp) continue;
					const std::string& name = StringPool::Get().NameOf(tagComp->Tag);
					if (name != tagFilter && name.find(tagFilter) == std::string::npos)
						continue;
				}
				const auto& tr = reg.get<TransformComponent>(handle);
				const float dx = tr.Location.x - cx;
				const float dy = tr.Location.y - cy;
				if (dx * dx + dy * dy <= radSq)
				{
					ScriptValue entVal = context.NewUserdata("Entity");
					Entity* target = nullptr;
					if (context.Unwrap<Entity>("Entity", entVal, &target) && target)
					{
						new (target) Entity(scene, handle);
						arr.SetArrayElement(idx++, entVal);
					}
				}
			}
			arr.SetField("Count", ScriptValue::Number(static_cast<double>(idx - 1)));
			return arr.ToValue();
		}

		ScriptValue PhysicsApplyImpulseImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[24];
			CheckArgumentCount("Physics", method, count, 4);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.ApplyImpulse requires an active scene");

			const entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const float ix = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float iy = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float iz = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			if (!std::isfinite(ix) || !std::isfinite(iy) || !std::isfinite(iz))
				return ScriptValue::Boolean(false);

			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			if (!reg.valid(ent))
				return ScriptValue::Boolean(false);

			Physics3DWorld* phys = scene->GetPhysics3DWorld();
			if (!phys || !phys->IsStarted())
				return ScriptValue::Boolean(false);

			if (!phys->TryGetBodyTransform(ent, nullptr, nullptr))
			{
				if (!reg.all_of<RigidBody3DComponent>(ent) || !phys->EnsureBody(ent))
					return ScriptValue::Boolean(false);
			}

			return ScriptValue::Boolean(phys->ApplyLinearImpulse(ent, glm::vec3(ix, iy, iz)));
		}

		ScriptValue PhysicsSetLinearVelocityImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[25];
			CheckArgumentCount("Physics", method, count, 4);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.SetLinearVelocity requires an active scene");

			const entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const float vx = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float vy = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float vz = static_cast<float>(RequireNumber("Physics", method, args, count, 3));
			if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz))
				return ScriptValue::Boolean(false);

			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			if (!reg.valid(ent))
				return ScriptValue::Boolean(false);

			Physics3DWorld* phys = scene->GetPhysics3DWorld();
			if (!phys || !phys->IsStarted())
				return ScriptValue::Boolean(false);

			if (!phys->TryGetBodyTransform(ent, nullptr, nullptr))
			{
				if (!reg.all_of<RigidBody3DComponent>(ent) || !phys->EnsureBody(ent))
					return ScriptValue::Boolean(false);
			}

			return ScriptValue::Boolean(phys->SetLinearVelocity(ent, glm::vec3(vx, vy, vz)));
		}

		ScriptValue PhysicsGetLinearVelocityImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[26];
			CheckArgumentCount("Physics", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.GetLinearVelocity requires an active scene");

			const entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			glm::vec3 velocity { 0.0f, 0.0f, 0.0f };

			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			const Physics3DWorld* phys = scene->GetPhysics3DWorld();
			if (reg.valid(ent) && phys && phys->IsStarted())
				velocity = phys->GetLinearVelocity(ent);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("x", ScriptValue::Number(static_cast<double>(velocity.x)));
			result.SetField("y", ScriptValue::Number(static_cast<double>(velocity.y)));
			result.SetField("z", ScriptValue::Number(static_cast<double>(velocity.z)));
			result.SetArrayElement(1, ScriptValue::Number(static_cast<double>(velocity.x)));
			result.SetArrayElement(2, ScriptValue::Number(static_cast<double>(velocity.y)));
			result.SetArrayElement(3, ScriptValue::Number(static_cast<double>(velocity.z)));
			return result.ToValue();
		}

		ScriptValue PhysicsSetVehicleInputImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[27];
			CheckArgumentCount("Physics", method, count, 3);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.SetVehicleInput requires an active scene");

			const entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const float throttle = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float steer = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float brake = static_cast<float>(OptionalNumber("Physics", method, args, count, 3, 0.0));
			if (!std::isfinite(throttle) || !std::isfinite(steer) || !std::isfinite(brake))
				return ScriptValue::Boolean(false);

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(ent))
				return ScriptValue::Boolean(false);

			auto* vehicle = reg.try_get<VehicleComponent>(ent);
			if (!vehicle)
				return ScriptValue::Boolean(false);

			vehicle->ThrottleInput = std::clamp(throttle, -1.0f, 1.0f);
			vehicle->SteerInput = std::clamp(steer, -1.0f, 1.0f);
			vehicle->BrakeInput = std::clamp(brake, 0.0f, 1.0f);
			return ScriptValue::Boolean(true);
		}

		ScriptValue PhysicsActivateRagdollImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[28];
			CheckArgumentCount("Physics", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.ActivateRagdoll requires an active scene");

			const entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			const bool hasExplicitImpulse = (count >= 2 && !args[1].IsNil()) ||
				(count >= 3 && !args[2].IsNil()) ||
				(count >= 4 && !args[3].IsNil());
			const float ix = static_cast<float>(OptionalNumber("Physics", method, args, count, 1, 0.0));
			const float iy = static_cast<float>(OptionalNumber("Physics", method, args, count, 2, 0.0));
			const float iz = static_cast<float>(OptionalNumber("Physics", method, args, count, 3, 0.0));
			if (!std::isfinite(ix) || !std::isfinite(iy) || !std::isfinite(iz))
				return ScriptValue::Boolean(false);

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(ent))
				return ScriptValue::Boolean(false);

			auto* ragdoll = reg.try_get<RagdollComponent>(ent);
			if (!ragdoll)
				return ScriptValue::Boolean(false);

			if (ragdoll->State == 0u)
				ragdoll->State = 1u;

			glm::vec3 effectiveImpulse = ragdoll->PelvisImpulse;
			if (hasExplicitImpulse)
			{
				effectiveImpulse = glm::vec3(ix, iy, iz);
				ragdoll->PelvisImpulse = effectiveImpulse;
			}

			Physics3DWorld* phys = scene->GetPhysics3DWorld();
			if (phys && phys->IsStarted())
				return ScriptValue::Boolean(phys->ActivateRagdoll(ent, effectiveImpulse));

			return ScriptValue::Boolean(true);
		}

		ScriptValue PhysicsTriggerFractureImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[29];
			CheckArgumentCount("Physics", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.TriggerFracture requires an active scene");

			const entt::entity ent = RequireEntityId("Physics", method, args, count, 0);
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(ent))
				return ScriptValue::Boolean(false);

			auto* destructible = reg.try_get<DestructibleComponent>(ent);
			if (!destructible)
				return ScriptValue::Boolean(false);

			const float defaultImpulse = std::max(destructible->DamageThreshold, 1.0f);
			const float rawImpulse = static_cast<float>(OptionalNumber("Physics", method, args, count, 1, static_cast<double>(defaultImpulse)));
			if (!std::isfinite(rawImpulse))
				return ScriptValue::Boolean(false);
			const float impulseMagnitude = std::max(0.0f, rawImpulse);

			glm::vec3 impactPoint { 0.0f, 0.0f, 0.0f };
			if (const auto* tr = reg.try_get<TransformComponent>(ent))
				impactPoint = tr->Location;

			glm::vec3 impactNormal = destructible->LastImpactNormal;
			const float normalLenSq = impactNormal.x * impactNormal.x + impactNormal.y * impactNormal.y + impactNormal.z * impactNormal.z;
			if (normalLenSq > 1e-6f)
			{
				const float invLen = 1.0f / std::sqrt(normalLenSq);
				impactNormal *= invLen;
			}
			else
			{
				impactNormal = glm::vec3(0.0f, 1.0f, 0.0f);
			}

			Physics3DWorld* phys = scene->GetPhysics3DWorld();
			if (phys && phys->IsStarted())
			{
				glm::vec3 bodyPos { 0.0f };
				if (phys->TryGetBodyTransform(ent, &bodyPos, nullptr))
					impactPoint = bodyPos;
				return ScriptValue::Boolean(phys->TriggerFracture(ent, impactPoint, impactNormal, impulseMagnitude));
			}

			if (destructible->IsFractured != 0u)
				return ScriptValue::Boolean(false);

			destructible->IsFractured = 1u;
			destructible->AccumulatedDamage = std::max(destructible->AccumulatedDamage, impulseMagnitude);
			destructible->LastImpactNormal = impactNormal;
			return ScriptValue::Boolean(true);
		}

		ScriptValue PhysicsGetActiveBodyCountImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[30];
			CheckArgumentCount("Physics", method, count, 0);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.GetActiveBodyCount requires an active scene");

			const Physics3DWorld* phys = scene->GetPhysics3DWorld();
			const uint32_t activeCount = (phys && phys->IsStarted()) ? phys->GetActiveBodyCount() : 0u;
			return ScriptValue::Number(static_cast<double>(activeCount));
		}

		ScriptValue PhysicsOverlapSphereByTagImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = PhysicsServiceBindings(nullptr)[0].Methods[23];
			CheckArgumentCount("Physics", method, count, 4);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Physics.OverlapSphereByTag requires an active scene");

			const float cx = static_cast<float>(RequireNumber("Physics", method, args, count, 0));
			const float cy = static_cast<float>(RequireNumber("Physics", method, args, count, 1));
			const float cz = static_cast<float>(RequireNumber("Physics", method, args, count, 2));
			const float radius = std::max(0.0f, static_cast<float>(RequireNumber("Physics", method, args, count, 3)));
			std::string tagFilter;
			if (count >= 5 && args[4].IsString())
				args[4].AsString(&tagFilter);

			const float radSq = radius * radius;
			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			ScriptBindingContext& context = ScriptEngine::GetBindingContext();
			ScriptTableRef arr = ScriptEngine::GetState().CreateTable();
			std::size_t idx = 1;

			for (const entt::entity handle : reg.view<TransformComponent>())
			{
				if (!scene->IsVisibleToCurrentScriptUpdate(handle))
					continue;
				if (!tagFilter.empty())
				{
					const auto* tagComp = reg.try_get<TagComponent>(handle);
					if (!tagComp) continue;
					const std::string& name = StringPool::Get().NameOf(tagComp->Tag);
					if (name != tagFilter && name.find(tagFilter) == std::string::npos)
						continue;
				}
				const auto& tr = reg.get<TransformComponent>(handle);
				const float dx = tr.Location.x - cx;
				const float dy = tr.Location.y - cy;
				const float dz = tr.Location.z - cz;
				if (dx * dx + dy * dy + dz * dz <= radSq)
				{
					ScriptValue entVal = context.NewUserdata("Entity");
					Entity* target = nullptr;
					if (context.Unwrap<Entity>("Entity", entVal, &target) && target)
					{
						new (target) Entity(scene, handle);
						arr.SetArrayElement(idx++, entVal);
					}
				}
			}
			arr.SetField("Count", ScriptValue::Number(static_cast<double>(idx - 1)));
			return arr.ToValue();
		}


		uint32_t ClothIndex(const ScriptValue& value, const char* name)
		{
			double n = 0;
			if (!value.AsNumber(&n) || !std::isfinite(n) || n < 0 || n > UINT32_MAX || n != std::floor(n))
				throw std::logic_error(std::string(name) + " must be a non-negative 32-bit integer");
			return static_cast<uint32_t>(n);
		}

		ScriptValue ClothPoint(const glm::vec3& v)
		{
			auto point = ScriptEngine::GetState().CreateTable();
			point.SetField("x", ScriptValue::Number(v.x));
			point.SetField("y", ScriptValue::Number(v.y));
			point.SetField("z", ScriptValue::Number(v.z));
			for (int i = 0; i < 3; ++i)
				point.SetArrayElement(i + 1, ScriptValue::Number(v[i]));
			return point.ToValue();
		}

		struct ClothCall
		{
			Scene& World;
			entt::entity Owner;
			const ClothFrame* Frame;
			const ScriptValue* Args;
			std::size_t Count;

			bool Ready() const { return Frame && Frame->Error.empty() && !Frame->Positions.empty(); }

			glm::vec3 Vector(std::size_t first) const { return ReadVector(Args + first); }

			static glm::vec3 ReadVector(const ScriptValue* xyz)
			{
				glm::vec3 v;
				for (int i = 0; i < 3; ++i)
				{
					double value = 0;
					if (!xyz[i].AsNumber(&value) || !std::isfinite(value) ||
						std::abs(value) > std::numeric_limits<float>::max())
						throw std::logic_error("cloth coordinates must be finite numbers");
					v[i] = static_cast<float>(value);
				}
				if (!std::isfinite(glm::dot(v, v)))
					throw std::logic_error("cloth vector length is out of range");
				return v;
			}

			std::vector<ScriptValue> StrokeSamples(const char* method, float& radius) const
			{
				double value = 0;
				if (!Args[2].AsNumber(&value) || !(value >= 0.0 && value <= 1.0))
					throw std::logic_error(std::string(method) + " radius must be in [0,1] metres");
				radius = static_cast<float>(value);
				ScriptTableRef path;
				Args[1].AsTable(&path);
				const auto size = path.Length();
				if (size < 2 || size > 65)
					throw std::logic_error(std::string(method) + " needs 2 to 65 samples");
				auto array = path.GetArray();
				if (array.size() != size) throw std::logic_error("A cloth stroke cannot contain gaps");
				return array;
			}
		};

		// Build the runtime entry and its stub from the same parameters. A numeric
		// handle carries the EnTT generation, a userdata also carries its scene.
		template<std::size_t N>
		ScriptServiceMethod ClothMethod(const char* name, const ScriptServiceParam (&params)[N],
			const char* result, const char* description, ScriptValue (*invoke)(const ClothCall&))
		{
			const ScriptServiceMethod signature { name, {}, params, N, N, result, description };
			auto method = signature;
			method.Function = [signature, invoke](const ScriptValue* args, std::size_t count)
			{
				NormalizeArgs(args, count);
				CheckArgumentCount("Physics", signature, count, signature.Params[N - 1].Required ? N : N - 1);
				Scene* scene = ScriptEngine::GetActiveScene();
				if (!scene)
					throw std::logic_error(MethodSignature("Physics", signature) + " requires an active scene");
				entt::entity owner = entt::null;
				if (args[0].IsNumber())
					owner = static_cast<entt::entity>(ClothIndex(args[0], "entity"));
				else
				{
					Entity* entity = nullptr;
					if (!ScriptEngine::GetBindingContext().Unwrap<Entity>("Entity", args[0], &entity) ||
						!entity || !entity->IsValid() || entity->GetScene() != scene)
						throw std::logic_error(MethodSignature("Physics", signature) + " requires an Entity in the active scene or its numeric handle");
					owner = static_cast<entt::entity>(*entity);
				}
				const auto& registry = static_cast<const Scene&>(*scene).GetRegistry();
				const auto* cloth = registry.valid(owner) ? registry.try_get<ClothComponent>(owner) : nullptr;
				if (!cloth || scene->IsPendingDestroy(owner))
					throw std::logic_error(MethodSignature("Physics", signature) + " requires a live entity with ClothComponent");
				for (std::size_t i = 1; i < count; ++i)
					if (signature.Params[i].Required || !args[i].IsNil())
						RequireArg("Physics", signature, args, count, i);
				const auto* frame = cloth->Enabled && scene->IsEntityInActiveDataLayers(owner)
					? ClothSystem::GetFrame(*scene, owner) : nullptr;
				return invoke({ *scene, owner, frame, args, count });
			};
			return method;
		}

		double ClothBodyDistance(const ClothCall& call, const glm::vec3& origin, const glm::vec3& direction)
		{
			if (!call.Ready() || call.Frame->Capsules.empty()) return -1.0;
			const auto& registry = static_cast<const Scene&>(call.World).GetRegistry();
			if (const auto* options = registry.try_get<ClothInteractionComponent>(call.Owner);
				options && (!options->Enabled || !options->CollideSkeleton)) return -1.0;
			using glm::dvec3;
			const dvec3 ray = glm::normalize(dvec3(direction));
			double nearest = std::numeric_limits<double>::infinity();
			for (const auto& capsule : call.Frame->Capsules)
			{
				if (!(capsule.Radius > 0.0f) || !std::isfinite(capsule.Radius)) continue;
				const dvec3 axis = dvec3(capsule.PointB) - dvec3(capsule.PointA);
				const dvec3 offset = dvec3(origin) - dvec3(capsule.PointA);
				const double radius2 = double(capsule.Radius) * capsule.Radius;
				const double length2 = glm::dot(axis, axis);
				if (!std::isfinite(length2) || !std::isfinite(glm::dot(offset, offset))) continue;
				const double axial = length2 > 0.0 ? glm::dot(offset, axis) / length2 : 0.0;
				const dvec3 closest = offset - axis * std::clamp(axial, 0.0, 1.0);
				if (glm::dot(closest, closest) <= radius2) return 0.0;
				// The union of the finite cylinder and both endpoint spheres
				// also covers parallel rays and zero-length bone segments.
				auto sphere = [&](const dvec3& relative)
				{
					const dvec3 perpendicular = glm::cross(relative, ray);
					const double disc = radius2 - glm::dot(perpendicular, perpendicular);
					if (disc < 0.0) return;
					const double t = -glm::dot(relative, ray) - std::sqrt(disc);
					if (t >= 0.0) nearest = std::min(nearest, t);
				};
				sphere(offset);
				if (length2 == 0.0) continue;
				sphere(offset - axis);
				const double rate = glm::dot(ray, axis) / length2;
				const dvec3 radial = offset - axis * axial, slope = ray - axis * rate;
				const double a = glm::dot(slope, slope);
				if (a <= 1e-24) continue;
				const double b = glm::dot(radial, slope);
				const double c = glm::dot(radial, radial) - radius2;
				const double disc = b * b - a * c;
				if (disc < 0.0) continue;
				const double t = (-b - std::sqrt(disc)) / a;
				const double along = axial + rate * t;
				if (t >= 0.0 && along >= 0.0 && along <= 1.0) nearest = std::min(nearest, t);
			}
			return std::isfinite(nearest) ? nearest : -1.0;
		}

		size_t ContactCount(const ClothFrame& frame)
		{
			// A stroke can query dozens of vertices of the same published frame.
			// TopologyRevision is globally unique on creation and on every reset.
			// Don't retain pointers to scenes or frames across script calls.
			struct CountCache
			{
				uint64_t Topology = 0, Revision = 0;
				size_t Count = 0;
			};
			static thread_local CountCache last;
			if (!frame.TopologyRevision || last.Topology != frame.TopologyRevision || last.Revision != frame.Revision)
			{
				last.Topology = frame.TopologyRevision;
				last.Revision = frame.Revision;
				last.Count = static_cast<size_t>(std::count_if(frame.Contact.begin(), frame.Contact.end(),
					[](float c) { return c > 0.f; }));
			}
			return last.Count;
		}

		ScriptValue ClothStats(const ClothCall& call)
		{
			const bool sample = call.Count > 1 && !call.Args[1].IsNil();
			const uint32_t i = sample ? ClothIndex(call.Args[1], "vertex") : 0;
			auto stats = ScriptEngine::GetState().CreateTable();
			const auto* frame = call.Frame;
			stats.SetField("Ready", ScriptValue::Boolean(call.Ready()));
			stats.SetField("Paused", ScriptValue::Boolean(ClothSystem::IsPaused(call.World, call.Owner)));
			stats.SetField("Error", ScriptValue::String(frame ? frame->Error : "Cloth frame unavailable"));
			if (!call.Ready()) return stats.ToValue();
			stats.SetField("Sleeping", ScriptValue::Boolean(frame->Sleeping));
			stats.SetField("Revision", ScriptValue::Number(static_cast<double>(frame->Revision)));
			stats.SetField("TopologyRevision", ScriptValue::Number(static_cast<double>(frame->TopologyRevision)));
			stats.SetField("Vertices", ScriptValue::Number(static_cast<double>(frame->Positions.size())));
			stats.SetField("Triangles", ScriptValue::Number(static_cast<double>(frame->Indices.size() / 3)));
			stats.SetField("Contacts", ScriptValue::Number(static_cast<double>(ContactCount(*frame))));
			stats.SetField("MaxPenetration", ScriptValue::Number(frame->MaxPenetration));
			stats.SetField("MaxSpeed", ScriptValue::Number(frame->MaxSpeed));
			stats.SetField("SolverMs", ScriptValue::Number(frame->SolverMs));
			stats.SetField("ActiveFragments", ScriptValue::Number(frame->ActiveFragments));
			stats.SetField("SleepingFragments", ScriptValue::Number(frame->SleepingFragments));
			stats.SetField("ActiveVertices", ScriptValue::Number(frame->ActiveVertices));
			stats.SetField("ContactConstraints", ScriptValue::Number(frame->ContactConstraints));
			stats.SetField("RecycledFragments", ScriptValue::Number(frame->RecycledFragments));
			stats.SetField("SolveMs", ScriptValue::Number(frame->SolveMs));
			stats.SetField("CollisionMs", ScriptValue::Number(frame->CollisionMs));
			stats.SetField("TopologyMs", ScriptValue::Number(frame->TopologyMs));
			stats.SetField("PublishMs", ScriptValue::Number(frame->PublishMs));
			stats.SetField("GpuMs", ScriptValue::Number(frame->GpuMs));
			stats.SetField("PerformancePressure", ScriptValue::Number(frame->PerformancePressure));
			stats.SetField("QualityMode", ScriptValue::String(ClothQualityName(frame->Quality.Mode)));
			stats.SetField("BudgetMs", ScriptValue::Number(frame->Quality.BudgetMs));
			stats.SetField("TargetMs", ScriptValue::Number(frame->Quality.TargetMs()));
			stats.SetField("EffectiveSubsteps", ScriptValue::Number(frame->EffectiveSubsteps));
			stats.SetField("EffectiveIterations", ScriptValue::Number(frame->EffectiveIterations));
			stats.SetField("QualityReasons", ScriptValue::Number(frame->QualityReasons));
			stats.SetField("RenderDetail", ScriptValue::Number(frame->RenderDetail));
			stats.SetField("CutMs", ScriptValue::Number(frame->CutMs));
			stats.SetField("TornEdges", ScriptValue::Number(frame->TornEdges));
			stats.SetField("TornLength", ScriptValue::Number(frame->TornLength));
			stats.SetField("GripSlipped", ScriptValue::Boolean(frame->GripSlipped));
			stats.SetField("LayerContacts", ScriptValue::Number(frame->LayerContacts));
			stats.SetField("CutSegments", ScriptValue::Number(frame->CutSegments));
			if (sample)
			{
				if (i >= frame->Positions.size()) throw std::logic_error("Physics.ClothStats vertex is out of range");
				stats.SetField("Vertex", ScriptValue::Number(i));
				stats.SetField("Position", ClothPoint(frame->Positions[i]));
				stats.SetField("Previous", ClothPoint(frame->PrevPositions[i]));
				stats.SetField("Normal", ClothPoint(frame->Normals[i]));
				stats.SetField("Pin", ScriptValue::Number(frame->Weights[i].Pin));
				stats.SetField("Contact", ScriptValue::Number(frame->Contact[i]));
				stats.SetField("Stress", ScriptValue::Number(frame->Stress[i]));
				stats.SetField("Resting", ScriptValue::Boolean(i < frame->Resting.size() && frame->Resting[i] != 0));
			}
			return stats.ToValue();
		}

		glm::vec3 LocalVolumePoint(const ScriptValue& value)
		{
			glm::vec3 point;
			if (!value.AsVector(&point))
			{
				ScriptTableRef table;
				if (!value.AsTable(&table))
					throw std::logic_error("Physics.LocalVolumeStats expects a vec3 or {x,y,z} bind point");
				const char* names[] = { "x", "y", "z" };
				for (int i = 0; i < 3; ++i)
				{
					double n = 0;
					if (!table.GetField(names[i]).AsNumber(&n) || !std::isfinite(n) ||
						std::abs(n) > std::numeric_limits<float>::max())
						throw std::logic_error("Physics.LocalVolumeStats requires finite x, y and z coordinates");
					point[i] = static_cast<float>(n);
				}
			}
			if (!std::isfinite(glm::dot(point, point)))
				throw std::logic_error("Physics.LocalVolumeStats bind point is non-finite or out of range");
			return point;
		}

		ScriptServiceMethod LocalVolumeStatsMethod()
		{
			static constexpr ScriptServiceParam params[] = {
				{ "entity", "Entity|number", ScriptServiceArgType::Number, true, "Owner or generation-bearing handle in the active scene." },
				{ "point", "vec3|table", ScriptServiceArgType::Table, false, "Optional bind-space position in metres (vec3 or numeric x, y, z fields)." }
			};
			const ScriptServiceMethod signature { "LocalVolumeStats", {}, params, 2, 2, "table",
				"Read the last fixed step without loading assets. Returns Ready and Error. When ready, adds VolumeRatio, PeakDisplacementM, Revision and, for a point, bind-space Offset (vec3, metres)." };
			auto method = signature;
			method.Function = [signature](const ScriptValue* args, std::size_t count)
			{
				NormalizeArgs(args, count);
				CheckArgumentCount("Physics", signature, count, 1);
				const bool sample = count == 2 && !args[1].IsNil();
				// Finish any table lookups before borrowing scene or frame data.
				const glm::vec3 point = sample ? LocalVolumePoint(args[1]) : glm::vec3(0.0f);
				const Scene* scene = ScriptEngine::GetActiveScene();
				if (!scene)
					throw std::logic_error("Physics.LocalVolumeStats requires an active scene");

				entt::entity owner;
				if (args[0].IsNumber())
					owner = static_cast<entt::entity>(ClothIndex(args[0], "Physics.LocalVolumeStats entity"));
				else
				{
					Entity* entity = nullptr;
					if (!ScriptEngine::GetBindingContext().Unwrap<Entity>("Entity", args[0], &entity) ||
						!entity || !entity->IsValid() || entity->GetScene() != scene)
						throw std::logic_error("Physics.LocalVolumeStats requires an Entity in the active scene or its numeric handle");
					owner = static_cast<entt::entity>(*entity);
				}
				const auto& registry = scene->GetRegistry();
				if (!registry.valid(owner) || scene->IsPendingDestroy(owner))
					throw std::logic_error("Physics.LocalVolumeStats requires a live entity");

				const auto* volume = registry.try_get<DeformableComponent>(owner);
				const LocalVolumeFrame* frame = nullptr;
				const char* error = "";
				if (!volume) error = "Missing DeformableComponent";
				else if (!volume->Enabled) error = "DeformableComponent disabled";
				else if (!scene->IsEntityInActiveDataLayers(owner)) error = "Inactive data layer";
				else
				{
					frame = LocalVolumeSystem::GetFrame(*scene, owner);
					if (!frame) error = "Local volume frame unavailable";
				}

				auto stats = ScriptEngine::GetState().CreateTable();
				stats.SetField("Ready", ScriptValue::Boolean(frame != nullptr));
				stats.SetField("Error", ScriptValue::String(error));
				if (!frame) return stats.ToValue();
				stats.SetField("VolumeRatio", ScriptValue::Number(frame->VolumeRatio));
				stats.SetField("PeakDisplacementM", ScriptValue::Number(frame->PeakDisplacementM));
				stats.SetField("Revision", ScriptValue::Number(static_cast<double>(frame->Revision)));
				if (sample)
					stats.SetField("Offset", ScriptValue::Vector(LocalVolumeSystem::SampleOffset(*frame, point)));
				return stats.ToValue();
			};
			return method;
		}

		static const ScriptServiceParam physicsRaycastParams[] = {
			{ "originX", "number", ScriptServiceArgType::Number, true, "Ray origin X in world units." },
			{ "originY", "number", ScriptServiceArgType::Number, true, "Ray origin Y in world units." },
			{ "originZ", "number", ScriptServiceArgType::Number, true, "Ray origin Z in world units." },
			{ "dirX", "number", ScriptServiceArgType::Number, true, "Ray direction X." },
			{ "dirY", "number", ScriptServiceArgType::Number, true, "Ray direction Y." },
			{ "dirZ", "number", ScriptServiceArgType::Number, true, "Ray direction Z." },
			{ "maxDist", "number", ScriptServiceArgType::Number, false, "Maximum ray distance (default 1000.0)." },
			{ "mask", "number", ScriptServiceArgType::Number, false, "Collision layer bitmask (default 0xFFFFFFFF)." },
		};

		static const ScriptServiceParam physicsRaycast2DParams[] = {
			{ "originX", "number", ScriptServiceArgType::Number, true, "Ray origin X in world units." },
			{ "originY", "number", ScriptServiceArgType::Number, true, "Ray origin Y in world units." },
			{ "dirX", "number", ScriptServiceArgType::Number, true, "Ray direction X." },
			{ "dirY", "number", ScriptServiceArgType::Number, true, "Ray direction Y." },
			{ "maxDist", "number", ScriptServiceArgType::Number, false, "Maximum ray distance (default 1000.0)." },
			{ "mask", "number", ScriptServiceArgType::Number, false, "Collision layer bitmask (default 0xFFFFFFFF)." },
		};

		static const ScriptServiceParam physicsSphereCastParams[] = {
			{ "originX", "number", ScriptServiceArgType::Number, true, "Sphere origin X in world units." },
			{ "originY", "number", ScriptServiceArgType::Number, true, "Sphere origin Y in world units." },
			{ "originZ", "number", ScriptServiceArgType::Number, true, "Sphere origin Z in world units." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Sphere radius in world units." },
			{ "dirX", "number", ScriptServiceArgType::Number, true, "Cast direction X." },
			{ "dirY", "number", ScriptServiceArgType::Number, true, "Cast direction Y." },
			{ "dirZ", "number", ScriptServiceArgType::Number, true, "Cast direction Z." },
			{ "maxDist", "number", ScriptServiceArgType::Number, false, "Maximum cast distance (default 1000.0)." },
			{ "mask", "number", ScriptServiceArgType::Number, false, "Collision layer bitmask (default 0xFFFFFFFF)." },
		};

		static const ScriptServiceParam physicsOverlapSphereParams[] = {
			{ "centerX", "number", ScriptServiceArgType::Number, true, "Sphere center X in world units." },
			{ "centerY", "number", ScriptServiceArgType::Number, true, "Sphere center Y in world units." },
			{ "centerZ", "number", ScriptServiceArgType::Number, true, "Sphere center Z in world units." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Sphere radius in world units." },
			{ "mask", "number", ScriptServiceArgType::Number, false, "Collision layer bitmask (default 0xFFFFFFFF)." },
		};

		static const ScriptServiceParam physicsOverlapCircleParams[] = {
			{ "centerX", "number", ScriptServiceArgType::Number, true, "Circle center X in world units." },
			{ "centerY", "number", ScriptServiceArgType::Number, true, "Circle center Y in world units." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Circle radius in world units." },
			{ "mask", "number", ScriptServiceArgType::Number, false, "Collision layer bitmask (default 0xFFFFFFFF)." },
		};

		static const ScriptServiceParam physicsMoveAndSlideParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Character controller entity ID or Entity object." },
			{ "dispX", "number", ScriptServiceArgType::Number, true, "Desired displacement X." },
			{ "dispY", "number", ScriptServiceArgType::Number, true, "Desired displacement Y." },
			{ "dispZ", "number", ScriptServiceArgType::Number, true, "Desired displacement Z." },
			{ "dt", "number", ScriptServiceArgType::Number, true, "Delta time in seconds." },
		};

		static const ScriptServiceParam physicsCanJumpParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Character controller entity ID or Entity object." },
		};

		static const ScriptServiceParam physicsTryJumpParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Character controller entity ID or Entity object." },
			{ "jumpSpeed", "number", ScriptServiceArgType::Number, true, "Vertical jump speed." },
		};

		static const ScriptServiceParam physicsGetChannelMaskParams[] = {
			{ "channelName", "string", ScriptServiceArgType::String, true, "Collision channel name." },
		};

		static const ScriptServiceParam physicsSetChannelCollisionParams[] = {
			{ "channelA", "number", ScriptServiceArgType::Number, true, "First collision channel index (0..63)." },
			{ "channelB", "number", ScriptServiceArgType::Number, true, "Second collision channel index (0..63)." },
			{ "collide", "boolean", ScriptServiceArgType::Boolean, true, "Whether the two channels should collide." },
		};

		static const ScriptServiceParam physicsGetChannelCollisionParams[] = {
			{ "channelA", "number", ScriptServiceArgType::Number, true, "First collision channel index (0..63)." },
			{ "channelB", "number", ScriptServiceArgType::Number, true, "Second collision channel index (0..63)." },
		};

		static const ScriptServiceParam physicsGetChannelNameParams[] = {
			{ "index", "number", ScriptServiceArgType::Number, true, "Collision channel index (0..63)." },
		};

		static const ScriptServiceParam physicsFindChannelParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "Collision channel name." },
		};

		static const ScriptServiceParam physicsGetCollisionResponseParams[] = {
			{ "channelA", "number", ScriptServiceArgType::Number, true, "First collision channel index (0..63)." },
			{ "channelB", "number", ScriptServiceArgType::Number, true, "Second collision channel index (0..63)." },
		};

		static const ScriptServiceParam physicsSetCollisionResponseParams[] = {
			{ "channelA", "number", ScriptServiceArgType::Number, true, "First collision channel index (0..63)." },
			{ "channelB", "number", ScriptServiceArgType::Number, true, "Second collision channel index (0..63)." },
			{ "response", "number", ScriptServiceArgType::Number, true, "Collision response: 0 (Ignore), 1 (Overlap), 2 (Block)." },
		};

		static const ScriptServiceParam physicsEvaluateInteractionParams[] = {
			{ "channelA", "number", ScriptServiceArgType::Number, true, "First collision channel index (0..63)." },
			{ "channelB", "number", ScriptServiceArgType::Number, true, "Second collision channel index (0..63)." },
		};

		static const ScriptServiceParam physicsGetProfileParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "Collision profile name." },
		};

		static const ScriptServiceParam physicsRaycastTraceParams[] = {
			{ "originX", "number", ScriptServiceArgType::Number, true, "Ray origin X in world units." },
			{ "originY", "number", ScriptServiceArgType::Number, true, "Ray origin Y in world units." },
			{ "originZ", "number", ScriptServiceArgType::Number, true, "Ray origin Z in world units." },
			{ "dirX", "number", ScriptServiceArgType::Number, true, "Ray direction X." },
			{ "dirY", "number", ScriptServiceArgType::Number, true, "Ray direction Y." },
			{ "dirZ", "number", ScriptServiceArgType::Number, true, "Ray direction Z." },
			{ "traceChannel", "string", ScriptServiceArgType::String, true, "Trace channel name (e.g. Visibility, Camera, WeaponBullet)." },
			{ "maxDist", "number", ScriptServiceArgType::Number, false, "Maximum ray distance (default 1000.0)." },
		};

		static const ScriptServiceParam physicsLoadMaterialParams[] = {
			{ "path", "string", ScriptServiceArgType::String, true, "Path to .wphysmat file." },
		};

		static const ScriptServiceParam physicsApplyMaterialParams[] = {
			{ "entity", "number", ScriptServiceArgType::Number, true, "Target entity ID." },
			{ "material", "string|table", ScriptServiceArgType::String | ScriptServiceArgType::Table, true, "Path to .wphysmat file or table { Friction, Restitution, ... }." },
		};

		static const ScriptServiceParam physicsMoveAndSlide2DParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Target 2D entity ID or handle." },
			{ "vx", "number", ScriptServiceArgType::Number, true, "Velocity X in units/sec." },
			{ "vy", "number", ScriptServiceArgType::Number, true, "Velocity Y in units/sec." },
			{ "dt", "number", ScriptServiceArgType::Number, true, "Delta time in seconds." },
		};

		static const ScriptServiceParam physicsMovePlatformer2DParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Target 2D platformer character entity." },
			{ "inputX", "number", ScriptServiceArgType::Number, true, "Horizontal input direction [-1, 1]." },
			{ "jumpPressed", "boolean", ScriptServiceArgType::Boolean, true, "Whether the jump input was pressed." },
			{ "moveSpeed", "number", ScriptServiceArgType::Number, false, "Horizontal move speed (default 7.5)." },
			{ "jumpSpeed", "number", ScriptServiceArgType::Number, false, "Initial upward jump speed (default 12.0)." },
			{ "gravity", "number", ScriptServiceArgType::Number, false, "Downward gravity acceleration (default 28.0)." },
			{ "dt", "number", ScriptServiceArgType::Number, false, "Frame delta time in seconds (default 0.016)." },
		};

		static const ScriptServiceParam physicsOverlapCircleByTagParams[] = {
			{ "centerX", "number", ScriptServiceArgType::Number, true, "Circle center X." },
			{ "centerY", "number", ScriptServiceArgType::Number, true, "Circle center Y." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Search radius in world units." },
			{ "tag", "string", ScriptServiceArgType::String, false, "Optional tag name or substring filter." },
		};

		static const ScriptServiceParam physicsOverlapSphereByTagParams[] = {
			{ "centerX", "number", ScriptServiceArgType::Number, true, "Sphere center X." },
			{ "centerY", "number", ScriptServiceArgType::Number, true, "Sphere center Y." },
			{ "centerZ", "number", ScriptServiceArgType::Number, true, "Sphere center Z." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Search radius in world units." },
			{ "tag", "string", ScriptServiceArgType::String, false, "Optional tag name or substring filter." },
		};

		static const ScriptServiceParam physicsApplyImpulseParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target 3D rigid body entity ID or Entity object." },
			{ "ix", "number", ScriptServiceArgType::Number, true, "Linear impulse X component (N*s)." },
			{ "iy", "number", ScriptServiceArgType::Number, true, "Linear impulse Y component (N*s)." },
			{ "iz", "number", ScriptServiceArgType::Number, true, "Linear impulse Z component (N*s)." },
		};

		static const ScriptServiceParam physicsSetLinearVelocityParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target 3D rigid body entity ID or Entity object." },
			{ "vx", "number", ScriptServiceArgType::Number, true, "Linear velocity X component (m/s)." },
			{ "vy", "number", ScriptServiceArgType::Number, true, "Linear velocity Y component (m/s)." },
			{ "vz", "number", ScriptServiceArgType::Number, true, "Linear velocity Z component (m/s)." },
		};

		static const ScriptServiceParam physicsGetLinearVelocityParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target 3D rigid body entity ID or Entity object." },
		};

		static const ScriptServiceParam physicsSetVehicleInputParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target vehicle entity ID or Entity object." },
			{ "throttle", "number", ScriptServiceArgType::Number, true, "Normalized throttle input [-1..1]." },
			{ "steer", "number", ScriptServiceArgType::Number, true, "Normalized steering input [-1..1]." },
			{ "brake", "number", ScriptServiceArgType::Number, false, "Normalized brake input [0..1] (default 0.0)." },
		};

		static const ScriptServiceParam physicsActivateRagdollParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target ragdoll entity ID or Entity object." },
			{ "ix", "number", ScriptServiceArgType::Number, false, "Optional pelvis impulse X component (N*s)." },
			{ "iy", "number", ScriptServiceArgType::Number, false, "Optional pelvis impulse Y component (N*s)." },
			{ "iz", "number", ScriptServiceArgType::Number, false, "Optional pelvis impulse Z component (N*s)." },
		};

		static const ScriptServiceParam physicsTriggerFractureParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target destructible entity ID or Entity object." },
			{ "impulse", "number", ScriptServiceArgType::Number, false, "Optional fracture impulse magnitude (defaults to DamageThreshold)." },
		};

		constexpr ScriptServiceParam clothEntity { "entity", "Entity|number", ScriptServiceArgType::Number, true, "Cloth owner or numeric handle in the active scene." };
		constexpr ScriptServiceParam clothVertex { "vertex", "number", ScriptServiceArgType::Number, true, "Zero-based simulation vertex." };
		constexpr ScriptServiceParam clothOwnerParams[] = { clothEntity };
		constexpr ScriptServiceParam clothStrokeParams[] = {
			clothEntity,
			{ "points", "table", ScriptServiceArgType::Table, true, "Ordered array of 2–65 world-space points with numeric x, y and z." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Blade radius in metres [0,1]." },
		};
		constexpr ScriptServiceParam clothSurfaceStrokeParams[] = {
			clothEntity,
			{ "rays", "table", ScriptServiceArgType::Table, true, "2–65 ordered rays with originX, originY, originZ, dirX, dirY, dirZ and limit (nearest non-target blocker in metres, 0 blocked, 1e30 clear)." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Blade radius in metres [0,1]." },
			{ "resume", "boolean", ScriptServiceArgType::Boolean, true, "Continue the previous blade tip on this moving cloth. Use false to begin a new stroke." },
		};
		constexpr ScriptServiceParam resetBodyParams[] = {
			{ "entity", "Entity|number", ScriptServiceArgType::Number, true, "Dynamic 3D body or its handle in the active scene." }
		};
		constexpr ScriptServiceParam clothStatsParams[] = {
			clothEntity, { "vertex", "number", ScriptServiceArgType::Number, false, "Optional zero-based simulation vertex." }
		};
		constexpr ScriptServiceParam clothPauseParams[] = {
			clothEntity, { "paused", "boolean", ScriptServiceArgType::Boolean, true, "Freeze this cloth only." }
		};
		constexpr ScriptServiceParam clothRayParams[] = {
			clothEntity,
			{ "ox", "number", ScriptServiceArgType::Number, true }, { "oy", "number", ScriptServiceArgType::Number, true },
			{ "oz", "number", ScriptServiceArgType::Number, true }, { "dx", "number", ScriptServiceArgType::Number, true },
			{ "dy", "number", ScriptServiceArgType::Number, true }, { "dz", "number", ScriptServiceArgType::Number, true },
		};
		constexpr ScriptServiceParam clothGrabParams[] = {
			clothEntity, clothVertex, { "x", "number", ScriptServiceArgType::Number, true },
			{ "y", "number", ScriptServiceArgType::Number, true }, { "z", "number", ScriptServiceArgType::Number, true },
		};
		constexpr ScriptServiceParam clothCutParams[] = {
			clothEntity,
			{ "ax", "number", ScriptServiceArgType::Number, true }, { "ay", "number", ScriptServiceArgType::Number, true },
			{ "az", "number", ScriptServiceArgType::Number, true }, { "bx", "number", ScriptServiceArgType::Number, true },
			{ "by", "number", ScriptServiceArgType::Number, true }, { "bz", "number", ScriptServiceArgType::Number, true },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Stroke radius in metres [0,1]." },
		};

		static const ScriptServiceMethod physicsMethods[] = {
			{ "Raycast", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsRaycastImpl(args, count);
			}, physicsRaycastParams, 8, 8, "table",
				"Perform a 3D raycast against scene colliders. Returns { Hit, Distance, Point, Normal, Entity }." },

			{ "Raycast2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsRaycast2DImpl(args, count);
			}, physicsRaycast2DParams, 6, 6, "table",
				"Perform a 2D raycast in XY plane against scene colliders. Returns { Hit, Distance, Point, Normal, Entity }." },

			{ "SphereCast", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsSphereCastImpl(args, count);
			}, physicsSphereCastParams, 9, 9, "table",
				"Perform a 3D sphere sweep cast against scene colliders. Returns { Hit, Distance, Point, Normal, Entity, PenetrationDepth }." },

			{ "OverlapSphere", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsOverlapSphereImpl(args, count);
			}, physicsOverlapSphereParams, 5, 5, "table",
				"Query overlapping entities within a 3D sphere. Returns array of entity IDs with .Count." },

			{ "OverlapCircle", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsOverlapCircleImpl(args, count);
			}, physicsOverlapCircleParams, 4, 4, "table",
				"Query overlapping entities within a 2D circle in XY plane. Returns array of entity IDs with .Count." },

			{ "MoveAndSlide", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsMoveAndSlideImpl(args, count);
			}, physicsMoveAndSlideParams, 5, 5, "table",
				"Execute kinematic move-and-slide projection for character controller. Returns { x, y, z }." },

			{ "CanJump", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsCanJumpImpl(args, count);
			}, physicsCanJumpParams, 1, 1, "boolean",
				"Check if character controller entity is grounded or within coyote time window." },

			{ "TryJump", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsTryJumpImpl(args, count);
			}, physicsTryJumpParams, 2, 2, "boolean",
				"Attempt jump with jump buffer and coyote time evaluation. Returns true if jump executed." },

			{ "GetChannelMask", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsGetChannelMaskImpl(args, count);
			}, physicsGetChannelMaskParams, 1, 1, "number",
				"Get the 32-bit collision mask for a channel by name. Returns 0xFFFFFFFF if not found." },

			{ "SetChannelCollision", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsSetChannelCollisionImpl(args, count);
			}, physicsSetChannelCollisionParams, 3, 3, "",
				"Set whether two collision channels collide." },

			{ "GetChannelCollision", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsGetChannelCollisionImpl(args, count);
			}, physicsGetChannelCollisionParams, 2, 2, "boolean",
				"Check whether two collision channels collide." },

			{ "GetChannelName", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsGetChannelNameImpl(args, count);
			}, physicsGetChannelNameParams, 1, 1, "string",
				"Get the display name of a collision channel index." },

			{ "FindChannel", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsFindChannelImpl(args, count);
			}, physicsFindChannelParams, 1, 1, "number",
				"Find the index (0..63) of a collision channel by name. Returns -1 if not found." },

			{ "GetCollisionResponse", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsGetCollisionResponseImpl(args, count);
			}, physicsGetCollisionResponseParams, 2, 2, "number",
				"Get the collision response between two channels (0=Ignore, 1=Overlap, 2=Block)." },

			{ "SetCollisionResponse", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsSetCollisionResponseImpl(args, count);
			}, physicsSetCollisionResponseParams, 3, 3, "",
				"Set the collision response between two channels (0=Ignore, 1=Overlap, 2=Block) symmetrically." },

			{ "EvaluateInteraction", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsEvaluateInteractionImpl(args, count);
			}, physicsEvaluateInteractionParams, 2, 2, "number",
				"Evaluate the arbitration interaction response between two channels min(A->B, B->A)." },

			{ "GetProfile", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsGetProfileImpl(args, count);
			}, physicsGetProfileParams, 1, 1, "table",
				"Get profile information { Name, ObjectType, ObjectTypeName } or nil if not found." },

			{ "RaycastTrace", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsRaycastTraceImpl(args, count);
			}, physicsRaycastTraceParams, 8, 8, "table",
				"Perform a 3D raycast trace against scene colliders evaluating trace channel response. Returns { Hit, Distance, Point, Normal, Entity, Response }." },

			{ "LoadMaterial", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsLoadMaterialImpl(args, count);
			}, physicsLoadMaterialParams, 1, 1, "table",
				"Load a physical material asset (.wphysmat). Returns { Id, Friction, Restitution, FrictionCombine, RestitutionCombine } or nil." },

			{ "ApplyMaterial", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsApplyMaterialImpl(args, count);
			}, physicsApplyMaterialParams, 2, 2, "boolean",
				"Apply physical material (.wphysmat path or table) to entity's PhysicsMaterialComponent. Returns boolean success." },

			{ "MoveAndSlide2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsMoveAndSlide2DImpl(args, count);
			}, physicsMoveAndSlide2DParams, 4, 4, "table",
				"Execute 2D kinematic move-and-slide projection with wall sliding and collision resolution. Returns { x, y, vx, vy, collided, onFloor, onWall, onCeiling, normalX, normalY }." },

			{ "MovePlatformer2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsMovePlatformer2DImpl(args, count);
			}, physicsMovePlatformer2DParams, 7, 7, "table",
				"Full 2D platformer character controller with gravity, Coyote Time, Jump Buffer, and floor/wall detection. Returns { x, y, vx, vy, onFloor, onWall, onCeiling, jumped, collided }." },

			{ "OverlapCircleByTag", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsOverlapCircleByTagImpl(args, count);
			}, physicsOverlapCircleByTagParams, 4, 4, "table",
				"Return an array of 2D Entity handles within radius of (centerX, centerY) matching the optional tag." },

			{ "OverlapSphereByTag", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsOverlapSphereByTagImpl(args, count);
			}, physicsOverlapSphereByTagParams, 5, 5, "table",
				"Return an array of 3D Entity handles within radius of (centerX, centerY, centerZ) matching the optional tag." },

			{ "ApplyImpulse", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsApplyImpulseImpl(args, count);
			}, physicsApplyImpulseParams, 4, 4, "boolean",
				"Apply a world-space linear impulse (ix, iy, iz) to a 3D rigid body. Returns boolean success." },

			{ "SetLinearVelocity", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsSetLinearVelocityImpl(args, count);
			}, physicsSetLinearVelocityParams, 4, 4, "boolean",
				"Set the world-space linear velocity (vx, vy, vz) of a 3D rigid body. Returns boolean success." },

			{ "GetLinearVelocity", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsGetLinearVelocityImpl(args, count);
			}, physicsGetLinearVelocityParams, 1, 1, "table",
				"Get the world-space linear velocity of a 3D rigid body. Returns { x, y, z }." },

			{ "SetVehicleInput", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsSetVehicleInputImpl(args, count);
			}, physicsSetVehicleInputParams, 4, 4, "boolean",
				"Update throttle, steering, and optional brake inputs on an entity's VehicleComponent. Returns boolean success." },

			{ "ActivateRagdoll", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsActivateRagdollImpl(args, count);
			}, physicsActivateRagdollParams, 4, 4, "boolean",
				"Activate an entity's RagdollComponent with an optional pelvis impulse. Returns boolean success." },

			{ "TriggerFracture", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsTriggerFractureImpl(args, count);
			}, physicsTriggerFractureParams, 2, 2, "boolean",
				"Trigger real-time fracture on an entity's DestructibleComponent. Returns boolean success." },

			{ "GetActiveBodyCount", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PhysicsGetActiveBodyCountImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Return the number of active simulated 3D rigid bodies in the current scene." },

			ClothMethod("ClothRaycast", clothRayParams, "table",
				"Cast a world-space ray at the visible cloth. Returns Hit, Point, Distance in metres, zero-based Vertex and Triangle. BodyDistance is the nearest active skeletal capsule in metres, or -1, even on a cloth miss.",
				[](const ClothCall& call)
				{
					const auto origin = call.Vector(1), direction = call.Vector(4);
					if (!(glm::dot(direction, direction) > 0.f)) throw std::logic_error("Physics.ClothRaycast needs a nonzero direction");
					ClothHit hit;
					const bool found = call.Ready() && ClothSystem::Raycast(call.World, call.Owner, origin, direction, hit);
					auto result = ScriptEngine::GetState().CreateTable();
					result.SetField("Hit", ScriptValue::Boolean(found));
					result.SetField("Point", ClothPoint(hit.Point));
					result.SetField("Distance", ScriptValue::Number(hit.Distance));
					result.SetField("BodyDistance", ScriptValue::Number(ClothBodyDistance(call, origin, direction)));
					if (found)
					{
						result.SetField("Vertex", ScriptValue::Number(hit.Vertex));
						result.SetField("Triangle", ScriptValue::Number(hit.Triangle));
					}
					return result.ToValue();
				}),
			ClothMethod("ClothGrab", clothGrabParams, "boolean",
				"Grab or move a free vertex to a world-space target in metres. Returns false for pinned or unavailable vertices.",
				[](const ClothCall& call)
				{
					const uint32_t vertex = ClothIndex(call.Args[1], "vertex");
					const auto target = call.Vector(2);
					return ScriptValue::Boolean(call.Ready() && ClothSystem::Grab(call.World, call.Owner, vertex, target));
				}),
			ClothMethod("ClothRelease", clothOwnerParams, "boolean", "Release this cloth's transient grab.",
				[](const ClothCall& call) { return ScriptValue::Boolean(call.Ready() && ClothSystem::Release(call.World, call.Owner)); }),
			ClothMethod("ClothCut", clothCutParams, "number",
				"Cut between world-space endpoints A and B. Returns the number of separated segments, zero if disabled or missed.",
				[](const ClothCall& call)
				{
					const auto a = call.Vector(1), b = call.Vector(4);
					double radius = 0;
					if (!call.Args[7].AsNumber(&radius) || !(radius >= 0 && radius <= 1))
						throw std::logic_error("Physics.ClothCut radius must be in [0,1] metres");
					return ScriptValue::Number(call.Ready() ? ClothSystem::Cut(call.World, call.Owner, a, b, static_cast<float>(radius)) : 0);
				}),
			ClothMethod("ClothReset", clothOwnerParams, "boolean", "Restore rest topology and release grabs on the next cloth update.",
				[](const ClothCall& call)
				{
					if (!call.Frame) return ScriptValue::Boolean(false);
					ClothSystem::Reset(call.World, call.Owner);
					return ScriptValue::Boolean(true);
				}),
			ClothMethod("ClothSetPaused", clothPauseParams, "boolean", "Pause or resume this cloth independently of the scene.",
				[](const ClothCall& call)
				{
					if (!call.Ready()) return ScriptValue::Boolean(false);
					bool paused = false;
					call.Args[1].AsBool(&paused);
					ClothSystem::SetPaused(call.World, call.Owner, paused);
					return ScriptValue::Boolean(true);
				}),
			ClothMethod("ClothStep", clothOwnerParams, "boolean", "Queue one fixed tick and leave this cloth paused.",
				[](const ClothCall& call)
				{
					if (!call.Ready()) return ScriptValue::Boolean(false);
					ClothSystem::SingleStep(call.World, call.Owner);
					return ScriptValue::Boolean(true);
				}),
			ClothMethod("ClothStats", clothStatsParams, "table",
				"Returns Ready, Error, Paused, Sleeping, Revision, TopologyRevision, Vertices, Triangles, Contacts, LayerContacts, MaxPenetration (m), MaxSpeed (m/s), TornEdges, TornLength (m), GripSlipped, CutSegments, ActiveFragments, SleepingFragments, ActiveVertices, ContactConstraints and RecycledFragments. "
				"QualityMode is adaptive, full or budget. BudgetMs is the stored custom budget. TargetMs is the active target (0 in full mode). EffectiveSubsteps, EffectiveIterations, RenderDetail and PerformancePressure (0 to 1) report applied quality. QualityReasons flags are distance 1, pressure 2, interaction 4, safety 8, sleeping 16 and hardware 32. "
				"Timings in ms include SolverMs (scene), SolveMs and CollisionMs (shared batch), CutMs, TopologyMs, PublishMs and GpuMs (-1 if unavailable). A vertex adds Position, Previous, Normal, Pin, Contact, Stress and Resting (boolean).",
				ClothStats),
			LocalVolumeStatsMethod(),
			{ "ResetRigidBody3D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				NormalizeArgs(args, count);
				auto* scene = ScriptEngine::GetActiveScene();
				auto* world = scene ? scene->GetPhysics3DWorld() : nullptr;
				if (!world || !world->IsStarted() || count != 1) return ScriptValue::Boolean(false);
				entt::entity id = entt::null;
				if (args[0].IsNumber())
				{
					double value = 0;
					if (!args[0].AsNumber(&value) || !std::isfinite(value) || value < 0.0 || value > UINT32_MAX
						|| value != std::floor(value)) return ScriptValue::Boolean(false);
					id = static_cast<entt::entity>(static_cast<uint32_t>(value));
				}
				else
				{
					Entity* entity = nullptr;
					if (!ScriptEngine::GetBindingContext().Unwrap<Entity>("Entity", args[0], &entity)
						|| !entity || !entity->IsValid() || entity->GetScene() != scene) return ScriptValue::Boolean(false);
					id = static_cast<entt::entity>(*entity);
				}
				return ScriptValue::Boolean(world->ResetRigidBody3D(id));
			}, resetBodyParams, 1, 1, "boolean",
				"Reset a participating dynamic body to its starting world pose, clear velocity and wake it. Returns false when unavailable." },
			ClothMethod("ClothCutStroke", clothStrokeParams, "number",
				"Cut a continuous surface stroke as a batch. Returns the number of separated segments.",
				[](const ClothCall& call)
				{
					float radius = 0.f;
					const auto array = call.StrokeSamples("Physics.ClothCutStroke", radius);
					std::vector<glm::vec3> points;
					points.reserve(array.size());
					for (const auto& value : array)
					{
						ScriptTableRef point;
						if (!value.AsTable(&point)) throw std::logic_error("A cloth stroke needs {x,y,z} point tables");
						const ScriptValue xyz[] = {point.GetField("x"),point.GetField("y"),point.GetField("z")};
						points.push_back(ClothCall::ReadVector(xyz));
					}
					return ScriptValue::Number(call.Ready() ? ClothSystem::CutStroke(call.World,call.Owner,points,radius) : 0);
				}),
			ClothMethod("ClothCutSurfaceStroke", clothSurfaceStrokeParams, "number",
				"Sweep a blade between pointer rays on one cloth. Returns the number of separated segments.",
				[](const ClothCall& call)
				{
					float radius = 0.f;
					const auto array = call.StrokeSamples("Physics.ClothCutSurfaceStroke", radius);
					bool resume = false;
					call.Args[3].AsBool(&resume);
					std::vector<ClothBladeRay> rays;
					rays.reserve(array.size());
					for (const auto& value : array)
					{
						ScriptTableRef sample;
						if (!value.AsTable(&sample)) throw std::logic_error("A surface stroke needs ray tables");
						const ScriptValue origin[] = { sample.GetField("originX"), sample.GetField("originY"), sample.GetField("originZ") };
						const ScriptValue direction[] = { sample.GetField("dirX"), sample.GetField("dirY"), sample.GetField("dirZ") };
						const auto dir = ClothCall::ReadVector(direction);
						if (!(glm::dot(dir, dir) > 0.f)) throw std::logic_error("A blade ray needs a nonzero direction");
						double limit = 0;
						if (!sample.GetField("limit").AsNumber(&limit) || !(limit >= 0.0 && limit <= std::numeric_limits<float>::max()))
							throw std::logic_error("A blade ray needs a finite, non-negative limit in metres");
						rays.push_back({ ClothCall::ReadVector(origin), dir, static_cast<float>(limit) });
					}
					return ScriptValue::Number(call.Ready() ? ClothSystem::CutSurfaceStroke(call.World, call.Owner, rays, radius, resume) : 0);
				}),
		};

		static const ScriptServiceBinding physicsServiceBindingsTable[] = {
			{
				"Physics",
				"Read-only physics service table for scene queries, rigid bodies, character control and interactive cloth.",
				physicsMethods,
				sizeof(physicsMethods) / sizeof(physicsMethods[0]),
			},
		};

		bool RegisterServiceTable(ScriptBindingContext& bindings, const ScriptServiceBinding& service,
			std::string* error)
		{
			LuauVm* vm = bindings.Vm();
			if (!vm || !service.Name || !service.Name[0] || !service.Methods || service.MethodCount == 0)
			{
				if (error) *error = "invalid service binding descriptor";
				return false;
			}
			if (vm->GetGlobal(service.Name).Type() != ScriptValueType::Nil)
			{
				if (error) *error = std::string("global name is already in use: ") + service.Name;
				return false;
			}
			ScriptTableRef table = vm->CreateTable();
			if (!table.IsValid())
			{
				if (error) *error = std::string("failed to create the service table: ") + service.Name;
				return false;
			}
			for (std::size_t index = 0; index < service.MethodCount; ++index)
			{
				const ScriptServiceMethod& method = service.Methods[index];
				if (!method.Name || !method.Name[0] || !method.Function)
				{
					if (error) *error = std::string("service '") + service.Name + "' has an invalid method entry";
					return false;
				}
				std::size_t required = 0;
				for (std::size_t param = 0; param < method.ParamCount; ++param)
					if (method.Params[param].Required) ++required;
				if (required > method.ExpectedArgs || method.ExpectedArgs > method.ParamCount)
				{
					if (error) *error = std::string("service '") + service.Name + "." + method.Name +
						"' has an inconsistent parameter descriptor";
					return false;
				}
				if (!table.SetField(method.Name, bindings.CreateFunction(method.Name, method.Function)))
				{
					if (error) *error = std::string("failed to bind ") + service.Name + "." + method.Name;
					return false;
				}
			}
			if (!table.SetMetaField("__newindex", bindings.CreateFunction(service.Name,
				[](const ScriptValue*, std::size_t) -> ScriptValue
				{
					throw std::logic_error("service tables are read-only; use the documented methods");
				})))
			{
				if (error) *error = std::string("failed to lock the service table: ") + service.Name;
				return false;
			}
			if (!vm->SetGlobal(service.Name, table.ToValue()))
			{
				if (error) *error = std::string("failed to publish the service table: ") + service.Name;
				return false;
			}
			return true;
		}
	}

	bool RegisterPhysicsBindings(ScriptBindingContext& bindings, std::string* error)
	{
		std::size_t count = 0;
		const ScriptServiceBinding* services = PhysicsServiceBindings(&count);
		for (std::size_t index = 0; index < count; ++index)
		{
			if (!RegisterServiceTable(bindings, services[index], error))
				return false;
		}
		if (error) error->clear();
		return true;
	}

	const ScriptServiceBinding* PhysicsServiceBindings(std::size_t* count)
	{
		if (count)
			*count = sizeof(physicsServiceBindingsTable) / sizeof(physicsServiceBindingsTable[0]);
		return physicsServiceBindingsTable;
	}
}
