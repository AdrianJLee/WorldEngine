#include "wldpch.h"
#include "World/Script/Bindings/BindCamera.h"

#include "World/Renderer/PostProcess/PostProcessPasses.h"
#include "World/Renderer/VirtualCameraSystem.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Core/Application.h"
#include "World/Scene/Systems/CameraSystem.h"
#include "World/Physics/PhysicsQuery.h"
#include <glm/gtc/matrix_transform.hpp>
#include <GLFW/glfw3.h>
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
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

		VirtualCameraComponent* FindActiveVirtualCamera(Scene& scene)
		{
			VirtualCameraComponent* bestCam = nullptr;
			int32_t maxPriority = std::numeric_limits<int32_t>::min();

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene&>(scene).GetRegistry());
			auto view = reg.view<VirtualCameraComponent>();
			for (auto entity : view)
			{
				auto& vcam = view.get<VirtualCameraComponent>(entity);
				if ((vcam.Flags & VirtualCameraFlags::Active) != 0)
				{
					if (!bestCam || vcam.Priority > maxPriority)
					{
						bestCam = &vcam;
						maxPriority = vcam.Priority;
					}
				}
			}

			if (!bestCam)
			{
				for (auto entity : view)
				{
					auto& vcam = view.get<VirtualCameraComponent>(entity);
					if (!bestCam || vcam.Priority > maxPriority)
					{
						bestCam = &vcam;
						maxPriority = vcam.Priority;
					}
				}
			}

			return bestCam;
		}

		PostProcessComponent& GetOrCreatePostProcess(Scene& scene)
		{
			const auto& reg = static_cast<const Scene&>(scene).GetRegistry();
			auto view = reg.view<PostProcessComponent>();
			for (auto entity : view)
			{
				return const_cast<PostProcessComponent&>(view.get<PostProcessComponent>(entity));
			}
			Entity entity = Entity::CreateEntity(&scene, "PostProcessVolume");
			return entity.AddComponent<PostProcessComponent>();
		}

		void ForEachPostProcess(Scene& scene, const std::function<void(PostProcessComponent&)>& fn)
		{
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene&>(scene).GetRegistry());
			auto view = reg.view<PostProcessComponent>();
			for (auto entity : view)
			{
				fn(view.get<PostProcessComponent>(entity));
			}
		}

		// ---- Camera 方法实现 ----

		ScriptValue CameraShakeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[0];
			CheckArgumentCount("Camera", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.Shake requires an active scene");

			const float trauma = static_cast<float>(RequireNumber("Camera", method, args, count, 0));
			if (auto* vcam = FindActiveVirtualCamera(*scene))
			{
				VirtualCameraSystem::AddTrauma(*vcam, trauma);
			}
			return ScriptValue::Nil();
		}

		ScriptValue CameraSetTargetImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[1];
			CheckArgumentCount("Camera", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.SetTarget requires an active scene");

			entt::entity ent = RequireEntityId("Camera", method, args, count, 0);
			if (auto* vcam = FindActiveVirtualCamera(*scene))
			{
				vcam->FollowTarget = static_cast<uint32_t>(ent);
			}
			return ScriptValue::Nil();
		}

		ScriptValue CameraSetDampingImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[2];
			CheckArgumentCount("Camera", method, count, 3);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.SetDamping requires an active scene");

			const float dx = static_cast<float>(RequireNumber("Camera", method, args, count, 0));
			const float dy = static_cast<float>(RequireNumber("Camera", method, args, count, 1));
			const float dz = static_cast<float>(RequireNumber("Camera", method, args, count, 2));

			if (auto* vcam = FindActiveVirtualCamera(*scene))
			{
				vcam->Damping = glm::vec3(dx, dy, dz);
			}
			return ScriptValue::Nil();
		}

		ScriptValue CameraSetDeadZoneImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[3];
			CheckArgumentCount("Camera", method, count, 2);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.SetDeadZone requires an active scene");

			const float w = static_cast<float>(RequireNumber("Camera", method, args, count, 0));
			const float h = static_cast<float>(RequireNumber("Camera", method, args, count, 1));

			if (auto* vcam = FindActiveVirtualCamera(*scene))
			{
				vcam->DeadZone = glm::vec2(w, h);
			}
			return ScriptValue::Nil();
		}

		ScriptValue CameraGetPositionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[4];
			CheckArgumentCount("Camera", method, count, 0);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.GetPosition requires an active scene");

			glm::vec3 pos(0.0f);
			bool found = false;

			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			auto primaryCamView = reg.view<CameraComponent, TransformComponent>();
			for (auto ent : primaryCamView)
			{
				const auto& cam = primaryCamView.get<CameraComponent>(ent);
				if (cam.Primary)
				{
					pos = primaryCamView.get<TransformComponent>(ent).Location;
					found = true;
					break;
				}
			}

			if (!found)
			{
				for (auto ent : primaryCamView)
				{
					pos = primaryCamView.get<TransformComponent>(ent).Location;
					found = true;
					break;
				}
			}

			if (!found)
			{
				auto vcamView = reg.view<VirtualCameraComponent, TransformComponent>();
				for (auto ent : vcamView)
				{
					const auto& vcam = vcamView.get<VirtualCameraComponent>(ent);
					if ((vcam.Flags & VirtualCameraFlags::Active) != 0)
					{
						pos = vcamView.get<TransformComponent>(ent).Location;
						found = true;
						break;
					}
				}
			}

			ScriptTableRef table = ScriptEngine::GetState().CreateTable();
			table.SetField("x", ScriptValue::Number(static_cast<double>(pos.x)));
			table.SetField("y", ScriptValue::Number(static_cast<double>(pos.y)));
			table.SetField("z", ScriptValue::Number(static_cast<double>(pos.z)));
			return table.ToValue();
		}

		static void GetCameraViewportDimensions(Scene& scene, float& outW, float& outH)
		{
			outW = 1280.0f;
			outH = 720.0f;
			if (Application::HasInstance())
			{
				if (void* nativeWin = Application::Get().GetWindow().GetNativeWindow())
				{
					int w = 0, h = 0;
					glfwGetWindowSize(static_cast<GLFWwindow*>(nativeWin), &w, &h);
					if (w > 0 && h > 0)
					{
						outW = static_cast<float>(w);
						outH = static_cast<float>(h);
						return;
					}
				}
				outW = static_cast<float>(Application::Get().GetWindow().GetWidth());
				outH = static_cast<float>(Application::Get().GetWindow().GetHeight());
			}
		}

		static bool FindPrimary2DCameraInfo(Scene& scene, float vpW, float vpH, glm::vec2& outCamPos, float& outZoom, float& outAspect)
		{
			const auto& reg = static_cast<const Scene&>(scene).GetRegistry();
			auto view = reg.view<CameraComponent, TransformComponent>();
			for (auto ent : view)
			{
				const auto& cc = view.get<CameraComponent>(ent);
				if (cc.Primary)
				{
					const auto& tc = view.get<TransformComponent>(ent);
					outCamPos = glm::vec2(tc.Location.x, tc.Location.y);
					outZoom = cc.Camera.m_OrthographicZoom > 0.001f ? cc.Camera.m_OrthographicZoom : 5.0f;
					outAspect = cc.Camera.m_AspectRatio > 0.001f ? cc.Camera.m_AspectRatio : (vpW / std::max(1.0f, vpH));
					return true;
				}
			}
			for (auto ent : view)
			{
				const auto& cc = view.get<CameraComponent>(ent);
				const auto& tc = view.get<TransformComponent>(ent);
				outCamPos = glm::vec2(tc.Location.x, tc.Location.y);
				outZoom = cc.Camera.m_OrthographicZoom > 0.001f ? cc.Camera.m_OrthographicZoom : 5.0f;
				outAspect = cc.Camera.m_AspectRatio > 0.001f ? cc.Camera.m_AspectRatio : (vpW / std::max(1.0f, vpH));
				return true;
			}
			outCamPos = glm::vec2(0.0f);
			outZoom = 5.0f;
			outAspect = vpW / std::max(1.0f, vpH);
			return false;
		}

		ScriptValue CameraScreenToWorld2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[5];
			CheckArgumentCount("Camera", method, count, 2);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.ScreenToWorld2D requires an active scene");

			const float screenX = static_cast<float>(RequireNumber("Camera", method, args, count, 0));
			const float screenY = static_cast<float>(RequireNumber("Camera", method, args, count, 1));

			float vpW = 1280.0f, vpH = 720.0f;
			GetCameraViewportDimensions(*scene, vpW, vpH);

			glm::vec2 camPos(0.0f);
			float zoom = 5.0f;
			float aspect = 16.0f / 9.0f;
			FindPrimary2DCameraInfo(*scene, vpW, vpH, camPos, zoom, aspect);

			const float ndcX = (screenX / vpW) * 2.0f - 1.0f;
			const float ndcY = 1.0f - (screenY / vpH) * 2.0f;

			const float worldX = camPos.x + ndcX * (aspect * zoom);
			const float worldY = camPos.y + ndcY * zoom;

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("x", ScriptValue::Number(static_cast<double>(worldX)));
			result.SetField("y", ScriptValue::Number(static_cast<double>(worldY)));
			result.SetArrayElement(1, ScriptValue::Number(static_cast<double>(worldX)));
			result.SetArrayElement(2, ScriptValue::Number(static_cast<double>(worldY)));
			return result.ToValue();
		}

		ScriptValue CameraWorldToScreen2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[6];
			CheckArgumentCount("Camera", method, count, 2);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.WorldToScreen2D requires an active scene");

			const float worldX = static_cast<float>(RequireNumber("Camera", method, args, count, 0));
			const float worldY = static_cast<float>(RequireNumber("Camera", method, args, count, 1));

			float vpW = 1280.0f, vpH = 720.0f;
			GetCameraViewportDimensions(*scene, vpW, vpH);

			glm::vec2 camPos(0.0f);
			float zoom = 5.0f;
			float aspect = 16.0f / 9.0f;
			FindPrimary2DCameraInfo(*scene, vpW, vpH, camPos, zoom, aspect);

			const float ndcX = (worldX - camPos.x) / (aspect * zoom);
			const float ndcY = (worldY - camPos.y) / zoom;

			const float screenX = (ndcX + 1.0f) * 0.5f * vpW;
			const float screenY = (1.0f - ndcY) * 0.5f * vpH;

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("x", ScriptValue::Number(static_cast<double>(screenX)));
			result.SetField("y", ScriptValue::Number(static_cast<double>(screenY)));
			result.SetArrayElement(1, ScriptValue::Number(static_cast<double>(screenX)));
			result.SetArrayElement(2, ScriptValue::Number(static_cast<double>(screenY)));
			return result.ToValue();
		}

		ScriptValue CameraGetMouseWorld2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[7];
			CheckArgumentCount("Camera", method, count, 0);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("Camera.GetMouseWorld2D requires an active scene");

			glm::vec2 mousePos = scene->GetInputSnapshot().MousePosition;

			float vpW = 1280.0f, vpH = 720.0f;
			GetCameraViewportDimensions(*scene, vpW, vpH);

			glm::vec2 camPos(0.0f);
			float zoom = 5.0f;
			float aspect = 16.0f / 9.0f;
			FindPrimary2DCameraInfo(*scene, vpW, vpH, camPos, zoom, aspect);

			const float ndcX = (mousePos.x / vpW) * 2.0f - 1.0f;
			const float ndcY = 1.0f - (mousePos.y / vpH) * 2.0f;

			const float worldX = camPos.x + ndcX * (aspect * zoom);
			const float worldY = camPos.y + ndcY * zoom;

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			result.SetField("x", ScriptValue::Number(static_cast<double>(worldX)));
			result.SetField("y", ScriptValue::Number(static_cast<double>(worldY)));
			result.SetArrayElement(1, ScriptValue::Number(static_cast<double>(worldX)));
			result.SetArrayElement(2, ScriptValue::Number(static_cast<double>(worldY)));
			return result.ToValue();
		}

		struct Camera2DBoundsState
		{
			bool Enabled = false;
			glm::vec2 Min { -1000.0f, -1000.0f };
			glm::vec2 Max {  1000.0f,  1000.0f };
		};

		Camera2DBoundsState& GetCamera2DBoundsState()
		{
			static Camera2DBoundsState s_Bounds;
			return s_Bounds;
		}

		static entt::entity FindPrimaryCameraEntity(Scene& scene)
		{
			const auto& reg = static_cast<const Scene&>(scene).GetRegistry();
			auto view = reg.view<CameraComponent, TransformComponent>();
			for (auto ent : view)
			{
				if (view.get<CameraComponent>(ent).Primary)
					return ent;
			}
			for (auto ent : view)
				return ent;
			return entt::null;
		}

		static bool BuildActive3DCameraMatrices(Scene& scene, float vpW, float vpH, glm::vec3& outCamPos, glm::mat4& outView, glm::mat4& outProj)
		{
			const auto& reg = static_cast<const Scene&>(scene).GetRegistry();
			entt::entity camEnt = FindPrimaryCameraEntity(scene);
			const float aspect = vpW / std::max(1.0f, vpH);
			if (camEnt != entt::null && reg.valid(camEnt))
			{
				const auto& cc = reg.get<CameraComponent>(camEnt);
				const auto& tc = reg.get<TransformComponent>(camEnt);
				outCamPos = tc.Location;
				const glm::mat4 worldMat = tc.GetLocalMatrix();
				outView = glm::inverse(worldMat);
				if (cc.Camera.m_ProjectionType == CameraSettings::ProjectionType::Perspective)
				{
					const float fovRad = glm::radians(std::clamp(cc.Camera.m_PerspectiveFOV, 5.0f, 170.0f));
					outProj = glm::perspective(fovRad, aspect,
						std::max(0.01f, cc.Camera.m_PerspectiveNearClip),
						std::max(1.0f, cc.Camera.m_PerspectiveFarClip));
				}
				else
				{
					const float z = cc.Camera.m_OrthographicZoom > 0.001f ? cc.Camera.m_OrthographicZoom : 5.0f;
					outProj = glm::ortho(-aspect * z, aspect * z, -z, z,
						cc.Camera.m_OrthographicNearClip, cc.Camera.m_OrthographicFarClip);
				}
				return true;
			}
			outCamPos = glm::vec3(0.0f, 5.0f, 10.0f);
			outView = glm::lookAt(outCamPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			outProj = glm::perspective(glm::radians(45.0f), aspect, 0.1f, 200.0f);
			return false;
		}

		ScriptValue CameraSetBounds2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[8];
			CheckArgumentCount("Camera", method, count, 4);
			const float minX = static_cast<float>(RequireNumber("Camera", method, args, count, 0));
			const float minY = static_cast<float>(RequireNumber("Camera", method, args, count, 1));
			const float maxX = static_cast<float>(RequireNumber("Camera", method, args, count, 2));
			const float maxY = static_cast<float>(RequireNumber("Camera", method, args, count, 3));
			auto& b = GetCamera2DBoundsState();
			b.Enabled = true;
			b.Min = glm::vec2(std::min(minX, maxX), std::min(minY, maxY));
			b.Max = glm::vec2(std::max(minX, maxX), std::max(minY, maxY));
			return ScriptValue::Boolean(true);
		}

		ScriptValue CameraClearBounds2DImpl(const ScriptValue* args, std::size_t count)
		{
			(void)args; (void)count;
			GetCamera2DBoundsState().Enabled = false;
			return ScriptValue::Boolean(true);
		}

		ScriptValue CameraSetZoom2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[10];
			CheckArgumentCount("Camera", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Camera.SetZoom2D requires an active scene");
			const float zoom = std::max(0.05f, static_cast<float>(RequireNumber("Camera", method, args, count, 0)));
			entt::entity camEnt = FindPrimaryCameraEntity(*scene);
			if (camEnt != entt::null)
			{
				auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
				reg.get<CameraComponent>(camEnt).Camera.m_OrthographicZoom = zoom;
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue CameraGetZoom2DImpl(const ScriptValue* args, std::size_t count)
		{
			(void)args; (void)count;
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) return ScriptValue::Number(5.0);
			float vpW = 1280.0f, vpH = 720.0f;
			GetCameraViewportDimensions(*scene, vpW, vpH);
			glm::vec2 camPos(0.0f);
			float zoom = 5.0f, aspect = 1.777f;
			FindPrimary2DCameraInfo(*scene, vpW, vpH, camPos, zoom, aspect);
			return ScriptValue::Number(static_cast<double>(zoom));
		}

		ScriptValue CameraFollow2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[12];
			CheckArgumentCount("Camera", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Camera.Follow2D requires an active scene");
			entt::entity targetEnt = RequireEntityId("Camera", method, args, count, 0);
			const float smoothSpeed = static_cast<float>(OptionalNumber("Camera", method, args, count, 1, 8.0));
			const float dt = static_cast<float>(OptionalNumber("Camera", method, args, count, 2, 0.016));
			const float offX = static_cast<float>(OptionalNumber("Camera", method, args, count, 3, 0.0));
			const float offY = static_cast<float>(OptionalNumber("Camera", method, args, count, 4, 0.0));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(targetEnt) || !reg.all_of<TransformComponent>(targetEnt))
				return ScriptValue::Nil();
			entt::entity camEnt = FindPrimaryCameraEntity(*scene);
			if (camEnt == entt::null)
				return ScriptValue::Nil();

			const glm::vec3 targetLoc = reg.get<TransformComponent>(targetEnt).Location;
			auto& camTr = reg.get<TransformComponent>(camEnt);
			const float alpha = std::clamp(smoothSpeed * std::max(0.0f, dt), 0.0f, 1.0f);
			glm::vec2 desired(targetLoc.x + offX, targetLoc.y + offY);
			glm::vec2 nextPos = glm::mix(glm::vec2(camTr.Location.x, camTr.Location.y), desired, alpha);

			const auto& bounds = GetCamera2DBoundsState();
			if (bounds.Enabled)
			{
				nextPos.x = std::clamp(nextPos.x, bounds.Min.x, bounds.Max.x);
				nextPos.y = std::clamp(nextPos.y, bounds.Min.y, bounds.Max.y);
			}
			camTr.Location.x = nextPos.x;
			camTr.Location.y = nextPos.y;
			camTr.Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("x", ScriptValue::Number(camTr.Location.x));
			res.SetField("y", ScriptValue::Number(camTr.Location.y));
			return res.ToValue();
		}

		ScriptValue CameraWorldToScreen3DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[13];
			CheckArgumentCount("Camera", method, count, 3);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Camera.WorldToScreen3D requires an active scene");

			const glm::vec3 worldPos(
				static_cast<float>(RequireNumber("Camera", method, args, count, 0)),
				static_cast<float>(RequireNumber("Camera", method, args, count, 1)),
				static_cast<float>(RequireNumber("Camera", method, args, count, 2)));

			float vpW = 1280.0f, vpH = 720.0f;
			GetCameraViewportDimensions(*scene, vpW, vpH);
			glm::vec3 camPos(0.0f);
			glm::mat4 view(1.0f), proj(1.0f);
			BuildActive3DCameraMatrices(*scene, vpW, vpH, camPos, view, proj);

			const glm::vec4 clip = proj * view * glm::vec4(worldPos, 1.0f);
			bool visible = (clip.w > 1e-4f);
			float screenX = 0.0f, screenY = 0.0f;
			if (std::abs(clip.w) > 1e-5f)
			{
				const glm::vec3 ndc = glm::vec3(clip) / clip.w;
				screenX = (ndc.x + 1.0f) * 0.5f * vpW;
				screenY = (1.0f - ndc.y) * 0.5f * vpH;
				visible = visible && (ndc.x >= -1.2f && ndc.x <= 1.2f && ndc.y >= -1.2f && ndc.y <= 1.2f);
			}

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("x", ScriptValue::Number(screenX));
			res.SetField("y", ScriptValue::Number(screenY));
			res.SetField("visible", ScriptValue::Boolean(visible));
			return res.ToValue();
		}

		static void Compute3DRayFromScreen(Scene& scene, float screenX, float screenY, glm::vec3& outOrigin, glm::vec3& outDir)
		{
			float vpW = 1280.0f, vpH = 720.0f;
			GetCameraViewportDimensions(scene, vpW, vpH);
			glm::vec3 camPos(0.0f);
			glm::mat4 view(1.0f), proj(1.0f);
			BuildActive3DCameraMatrices(scene, vpW, vpH, camPos, view, proj);

			const float ndcX = (screenX / std::max(1.0f, vpW)) * 2.0f - 1.0f;
			const float ndcY = 1.0f - (screenY / std::max(1.0f, vpH)) * 2.0f;
			const glm::mat4 invVP = glm::inverse(proj * view);
			glm::vec4 nearPt = invVP * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
			glm::vec4 farPt = invVP * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
			if (std::abs(nearPt.w) > 1e-6f) nearPt /= nearPt.w;
			if (std::abs(farPt.w) > 1e-6f) farPt /= farPt.w;
			outOrigin = glm::vec3(nearPt);
			const glm::vec3 delta = glm::vec3(farPt) - outOrigin;
			outDir = glm::dot(delta, delta) > 1e-8f ? glm::normalize(delta) : glm::vec3(0.0f, 0.0f, -1.0f);
		}

		ScriptValue CameraScreenPointToRayImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[14];
			CheckArgumentCount("Camera", method, count, 2);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Camera.ScreenPointToRay requires an active scene");
			const float sx = static_cast<float>(RequireNumber("Camera", method, args, count, 0));
			const float sy = static_cast<float>(RequireNumber("Camera", method, args, count, 1));

			glm::vec3 origin(0.0f), dir(0.0f, 0.0f, -1.0f);
			Compute3DRayFromScreen(*scene, sx, sy, origin, dir);

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("originX", ScriptValue::Number(origin.x));
			res.SetField("originY", ScriptValue::Number(origin.y));
			res.SetField("originZ", ScriptValue::Number(origin.z));
			res.SetField("dirX", ScriptValue::Number(dir.x));
			res.SetField("dirY", ScriptValue::Number(dir.y));
			res.SetField("dirZ", ScriptValue::Number(dir.z));
			return res.ToValue();
		}

		ScriptValue CameraGetMouseRay3DImpl(const ScriptValue* args, std::size_t count)
		{
			(void)args; (void)count;
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Camera.GetMouseRay3D requires an active scene");
			const glm::vec2 mousePos = scene->GetInputSnapshot().MousePosition;
			glm::vec3 origin(0.0f), dir(0.0f, 0.0f, -1.0f);
			Compute3DRayFromScreen(*scene, mousePos.x, mousePos.y, origin, dir);

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("originX", ScriptValue::Number(origin.x));
			res.SetField("originY", ScriptValue::Number(origin.y));
			res.SetField("originZ", ScriptValue::Number(origin.z));
			res.SetField("dirX", ScriptValue::Number(dir.x));
			res.SetField("dirY", ScriptValue::Number(dir.y));
			res.SetField("dirZ", ScriptValue::Number(dir.z));
			return res.ToValue();
		}

		ScriptValue CameraGetMouseHit3DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[16];
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Camera.GetMouseHit3D requires an active scene");
			const float maxDist = static_cast<float>(OptionalNumber("Camera", method, args, count, 0, 500.0));
			const uint32_t mask = static_cast<uint32_t>(OptionalNumber("Camera", method, args, count, 1, static_cast<double>(0xFFFFFFFFu)));

			const glm::vec2 mousePos = scene->GetInputSnapshot().MousePosition;
			glm::vec3 origin(0.0f), dir(0.0f, 0.0f, -1.0f);
			Compute3DRayFromScreen(*scene, mousePos.x, mousePos.y, origin, dir);

			Physics::RaycastHit hit = Physics::PhysicsQuerySystem::Raycast(*scene, origin, dir, maxDist, mask);
			if (!hit.Hit && std::abs(dir.y) > 1e-5f)
			{
				const float tPlane = -origin.y / dir.y;
				if (tPlane > 0.0f && tPlane <= maxDist)
				{
					hit.Hit = true;
					hit.Distance = tPlane;
					hit.Point = origin + dir * tPlane;
					hit.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
				}
			}

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("hit", ScriptValue::Boolean(hit.Hit));
			res.SetField("x", ScriptValue::Number(hit.Point.x));
			res.SetField("y", ScriptValue::Number(hit.Point.y));
			res.SetField("z", ScriptValue::Number(hit.Point.z));
			res.SetField("normalX", ScriptValue::Number(hit.Normal.x));
			res.SetField("normalY", ScriptValue::Number(hit.Normal.y));
			res.SetField("normalZ", ScriptValue::Number(hit.Normal.z));
			res.SetField("distance", ScriptValue::Number(hit.Distance));
			res.SetField("entityId", ScriptValue::Number(hit.Entity != entt::null ? static_cast<double>(static_cast<uint32_t>(hit.Entity)) : 0.0));
			return res.ToValue();
		}

		ScriptValue CameraOrbitFollow3DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[0].Methods[17];
			CheckArgumentCount("Camera", method, count, 4);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Camera.OrbitFollow3D requires an active scene");

			entt::entity targetEnt = RequireEntityId("Camera", method, args, count, 0);
			const float yawDeg = static_cast<float>(RequireNumber("Camera", method, args, count, 1));
			const float pitchDeg = std::clamp(static_cast<float>(RequireNumber("Camera", method, args, count, 2)), -85.0f, 85.0f);
			const float distance = std::max(0.2f, static_cast<float>(RequireNumber("Camera", method, args, count, 3)));
			const float heightOffset = static_cast<float>(OptionalNumber("Camera", method, args, count, 4, 1.6));
			const float dt = static_cast<float>(OptionalNumber("Camera", method, args, count, 5, 0.016));
			bool checkCollision = true;
			if (count >= 7 && args[6].IsBoolean())
				args[6].AsBool(&checkCollision);

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(targetEnt) || !reg.all_of<TransformComponent>(targetEnt))
				return ScriptValue::Nil();
			entt::entity camEnt = FindPrimaryCameraEntity(*scene);
			if (camEnt == entt::null)
				return ScriptValue::Nil();

			const glm::vec3 pivot = reg.get<TransformComponent>(targetEnt).Location + glm::vec3(0.0f, heightOffset, 0.0f);
			const float yawRad = glm::radians(yawDeg);
			const float pitchRad = glm::radians(pitchDeg);
			const glm::vec3 armDir(
				std::sin(yawRad) * std::cos(pitchRad),
				std::sin(pitchRad),
				std::cos(yawRad) * std::cos(pitchRad));

			float actualDist = distance;
			if (checkCollision)
			{
				const Physics::RaycastHit hit = Physics::PhysicsQuerySystem::Raycast(*scene, pivot, armDir, distance);
				if (hit.Hit && hit.Entity != targetEnt && hit.Distance > 0.1f)
				{
					actualDist = std::max(0.25f, hit.Distance - 0.2f);
				}
			}

			const glm::vec3 desiredCamPos = pivot + armDir * actualDist;
			auto& camTr = reg.get<TransformComponent>(camEnt);
			const float alpha = std::clamp(14.0f * std::max(0.0f, dt), 0.0f, 1.0f);
			camTr.Location = (dt > 0.0f) ? glm::mix(camTr.Location, desiredCamPos, alpha) : desiredCamPos;

			const glm::vec3 lookDir = pivot - camTr.Location;
			if (glm::dot(lookDir, lookDir) > 1e-6f)
			{
				TransformSystem::SetRotation(camTr, glm::quatLookAt(glm::normalize(lookDir), glm::vec3(0.0f, 1.0f, 0.0f)));
			}
			camTr.Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("x", ScriptValue::Number(camTr.Location.x));
			res.SetField("y", ScriptValue::Number(camTr.Location.y));
			res.SetField("z", ScriptValue::Number(camTr.Location.z));
			res.SetField("distance", ScriptValue::Number(actualDist));
			return res.ToValue();
		}

		// ---- PostProcess 方法实现 ----

		ScriptValue PostProcessFlashWhiteImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[1].Methods[0];
			CheckArgumentCount("PostProcess", method, count, 0);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("PostProcess.FlashWhite requires an active scene");

			const float intensity = static_cast<float>(OptionalNumber("PostProcess", method, args, count, 0, 1.0));
			const float decay = static_cast<float>(OptionalNumber("PostProcess", method, args, count, 1, 5.0));

			PostProcessPipeline::FlashWhite(*scene, intensity, decay);
			return ScriptValue::Nil();
		}

		ScriptValue PostProcessSetOutlineImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[1].Methods[1];
			CheckArgumentCount("PostProcess", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("PostProcess.SetOutline requires an active scene");

			const float width = static_cast<float>(RequireNumber("PostProcess", method, args, count, 0));
			const float r = static_cast<float>(OptionalNumber("PostProcess", method, args, count, 1, 1.0));
			const float g = static_cast<float>(OptionalNumber("PostProcess", method, args, count, 2, 1.0));
			const float b = static_cast<float>(OptionalNumber("PostProcess", method, args, count, 3, 0.0));
			const float a = static_cast<float>(OptionalNumber("PostProcess", method, args, count, 4, 1.0));

			ForEachPostProcess(*scene, [=](PostProcessComponent& pp) {
				pp.OutlineWidth = width;
				pp.OutlineColor = glm::vec4(r, g, b, a);
			});
			return ScriptValue::Nil();
		}

		ScriptValue PostProcessSetDissolveImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[1].Methods[2];
			CheckArgumentCount("PostProcess", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("PostProcess.SetDissolve requires an active scene");

			const float progress = static_cast<float>(RequireNumber("PostProcess", method, args, count, 0));
			ForEachPostProcess(*scene, [=](PostProcessComponent& pp) {
				pp.DissolveProgress = progress;
			});
			return ScriptValue::Nil();
		}

		ScriptValue PostProcessSetVignetteImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[1].Methods[3];
			CheckArgumentCount("PostProcess", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("PostProcess.SetVignette requires an active scene");

			const float intensity = static_cast<float>(RequireNumber("PostProcess", method, args, count, 0));
			ForEachPostProcess(*scene, [=](PostProcessComponent& pp) {
				pp.VignetteIntensity = intensity;
			});
			return ScriptValue::Nil();
		}

		ScriptValue PostProcessSetBloomImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[1].Methods[4];
			CheckArgumentCount("PostProcess", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("PostProcess.SetBloom requires an active scene");

			const float intensity = static_cast<float>(RequireNumber("PostProcess", method, args, count, 0));
			const float threshold = static_cast<float>(OptionalNumber("PostProcess", method, args, count, 1, 1.0));

			ForEachPostProcess(*scene, [=](PostProcessComponent& pp) {
				pp.BloomIntensity = intensity;
				pp.BloomThreshold = threshold;
			});
			return ScriptValue::Nil();
		}

		ScriptValue PostProcessSetChromaticAberrationImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = CameraServiceBindings(nullptr)[1].Methods[5];
			CheckArgumentCount("PostProcess", method, count, 1);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				throw std::logic_error("PostProcess.SetChromaticAberration requires an active scene");

			const float amount = static_cast<float>(RequireNumber("PostProcess", method, args, count, 0));
			ForEachPostProcess(*scene, [=](PostProcessComponent& pp) {
				pp.ChromaticAberration = amount;
			});
			return ScriptValue::Nil();
		}

		// ---- 参数描述表 ----

		// Camera
		static const ScriptServiceParam cameraShakeParams[] = {
			{ "trauma", "number", ScriptServiceArgType::Number, true, "Camera trauma value in range [0, 1]." },
		};

		static const ScriptServiceParam cameraSetTargetParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target entity ID or Entity object to follow." },
		};

		static const ScriptServiceParam cameraSetDampingParams[] = {
			{ "dx", "number", ScriptServiceArgType::Number, true, "Smooth damping factor along X axis." },
			{ "dy", "number", ScriptServiceArgType::Number, true, "Smooth damping factor along Y axis." },
			{ "dz", "number", ScriptServiceArgType::Number, true, "Smooth damping factor along Z axis." },
		};

		static const ScriptServiceParam cameraSetDeadZoneParams[] = {
			{ "w", "number", ScriptServiceArgType::Number, true, "Normalized dead zone half-width [0, 1]." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Normalized dead zone half-height [0, 1]." },
		};

		static const ScriptServiceParam cameraScreenToWorld2DParams[] = {
			{ "screenX", "number", ScriptServiceArgType::Number, true, "X pixel coordinate on screen or viewport." },
			{ "screenY", "number", ScriptServiceArgType::Number, true, "Y pixel coordinate on screen or viewport." },
		};

		static const ScriptServiceParam cameraWorldToScreen2DParams[] = {
			{ "worldX", "number", ScriptServiceArgType::Number, true, "X coordinate in 2D world units." },
			{ "worldY", "number", ScriptServiceArgType::Number, true, "Y coordinate in 2D world units." },
		};

		static const ScriptServiceParam cameraBounds2DParams[] = {
			{ "minX", "number", ScriptServiceArgType::Number, true, "Minimum world X." },
			{ "minY", "number", ScriptServiceArgType::Number, true, "Minimum world Y." },
			{ "maxX", "number", ScriptServiceArgType::Number, true, "Maximum world X." },
			{ "maxY", "number", ScriptServiceArgType::Number, true, "Maximum world Y." },
		};

		static const ScriptServiceParam cameraZoom2DParams[] = {
			{ "zoom", "number", ScriptServiceArgType::Number, true, "Orthographic zoom size (> 0.05)." },
		};

		static const ScriptServiceParam cameraFollow2DParams[] = {
			{ "targetEntity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID to follow." },
			{ "smoothSpeed", "number", ScriptServiceArgType::Number, false, "Follow smoothing speed (default 8.0)." },
			{ "dt", "number", ScriptServiceArgType::Number, false, "Frame delta time (default 0.016)." },
			{ "offsetX", "number", ScriptServiceArgType::Number, false, "Optional world X offset (default 0)." },
			{ "offsetY", "number", ScriptServiceArgType::Number, false, "Optional world Y offset (default 0)." },
		};

		static const ScriptServiceParam cameraWorldToScreen3DParams[] = {
			{ "worldX", "number", ScriptServiceArgType::Number, true, "World X." },
			{ "worldY", "number", ScriptServiceArgType::Number, true, "World Y." },
			{ "worldZ", "number", ScriptServiceArgType::Number, true, "World Z." },
		};

		static const ScriptServiceParam cameraMouseHit3DParams[] = {
			{ "maxDist", "number", ScriptServiceArgType::Number, false, "Maximum ray distance (default 500.0)." },
			{ "mask", "number", ScriptServiceArgType::Number, false, "Collision channel mask (default 0xFFFFFFFF)." },
		};

		static const ScriptServiceParam cameraOrbitFollow3DParams[] = {
			{ "targetEntity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID to orbit." },
			{ "yawDeg", "number", ScriptServiceArgType::Number, true, "Horizontal orbit yaw angle in degrees." },
			{ "pitchDeg", "number", ScriptServiceArgType::Number, true, "Vertical orbit pitch angle in degrees [-85, 85]." },
			{ "distance", "number", ScriptServiceArgType::Number, true, "Spring-arm camera distance in meters." },
			{ "heightOffset", "number", ScriptServiceArgType::Number, false, "Pivot height offset above target (default 1.6)." },
			{ "dt", "number", ScriptServiceArgType::Number, false, "Frame delta time (default 0.016)." },
			{ "checkCollision", "boolean", ScriptServiceArgType::Boolean, false, "Enable spring-arm raycast wall anti-clipping (default true)." },
		};

		static const ScriptServiceMethod cameraMethods[] = {
			{ "Shake", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraShakeImpl(args, count);
			}, cameraShakeParams, 1, 1, "",
				"Apply screen shake trauma to the active virtual camera." },

			{ "SetTarget", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraSetTargetImpl(args, count);
			}, cameraSetTargetParams, 1, 1, "",
				"Set follow target entity on the active virtual camera." },

			{ "SetDamping", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraSetDampingImpl(args, count);
			}, cameraSetDampingParams, 3, 3, "",
				"Set smooth damping factors on the active virtual camera." },

			{ "SetDeadZone", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraSetDeadZoneImpl(args, count);
			}, cameraSetDeadZoneParams, 2, 2, "",
				"Set screen-space deadzone half extents on the active virtual camera." },

			{ "GetPosition", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraGetPositionImpl(args, count);
			}, nullptr, 0, 0, "table",
				"Get current primary camera world position as a { x, y, z } table." },

			{ "ScreenToWorld2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraScreenToWorld2DImpl(args, count);
			}, cameraScreenToWorld2DParams, 2, 2, "table",
				"Transform screen/viewport pixel coordinates into 2D world coordinates. Returns { x, y }." },

			{ "WorldToScreen2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraWorldToScreen2DImpl(args, count);
			}, cameraWorldToScreen2DParams, 2, 2, "table",
				"Transform 2D world coordinates into screen/viewport pixel coordinates. Returns { x, y }." },

			{ "GetMouseWorld2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraGetMouseWorld2DImpl(args, count);
			}, nullptr, 0, 0, "table",
				"Get the current mouse pointer location projected onto the 2D world plane. Returns { x, y }." },

			{ "SetBounds2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraSetBounds2DImpl(args, count);
			}, cameraBounds2DParams, 4, 4, "boolean",
				"Set 2D camera world-space clamping rectangle [minX, minY, maxX, maxY]." },

			{ "ClearBounds2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraClearBounds2DImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Disable 2D camera world-space bounds clamping." },

			{ "SetZoom2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraSetZoom2DImpl(args, count);
			}, cameraZoom2DParams, 1, 1, "boolean",
				"Set the primary 2D camera orthographic zoom level." },

			{ "GetZoom2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraGetZoom2DImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Get the primary 2D camera orthographic zoom level." },

			{ "Follow2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraFollow2DImpl(args, count);
			}, cameraFollow2DParams, 5, 5, "table",
				"Smoothly follow a 2D target entity with automatic bounds clamping; returns { x, y }." },

			{ "WorldToScreen3D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraWorldToScreen3DImpl(args, count);
			}, cameraWorldToScreen3DParams, 3, 3, "table",
				"Project 3D world coordinates onto screen pixels; returns { x, y, visible }." },

			{ "ScreenPointToRay", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraScreenPointToRayImpl(args, count);
			}, cameraScreenToWorld2DParams, 2, 2, "table",
				"Convert screen pixel coordinates into a 3D world ray { originX, originY, originZ, dirX, dirY, dirZ }." },

			{ "GetMouseRay3D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraGetMouseRay3DImpl(args, count);
			}, nullptr, 0, 0, "table",
				"Return the 3D world ray under the current mouse cursor { originX, originY, originZ, dirX, dirY, dirZ }." },

			{ "GetMouseHit3D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraGetMouseHit3DImpl(args, count);
			}, cameraMouseHit3DParams, 2, 2, "table",
				"Cast a 3D ray from the mouse cursor against scene colliders and ground plane; returns { hit, x, y, z, normalX, normalY, normalZ, distance, entityId }." },

			{ "OrbitFollow3D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return CameraOrbitFollow3DImpl(args, count);
			}, cameraOrbitFollow3DParams, 7, 7, "table",
				"Update a 3D third-person spring-arm orbit camera around targetEntity with raycast wall anti-clipping; returns { x, y, z, distance }." },
		};

		// PostProcess
		static const ScriptServiceParam postProcessFlashWhiteParams[] = {
			{ "intensity", "number", ScriptServiceArgType::Number, false, "Flash intensity [0, 1] (default 1.0)." },
			{ "decay", "number", ScriptServiceArgType::Number, false, "Decay speed per second (default 5.0)." },
		};

		static const ScriptServiceParam postProcessSetOutlineParams[] = {
			{ "width", "number", ScriptServiceArgType::Number, true, "Outline width in pixels." },
			{ "r", "number", ScriptServiceArgType::Number, false, "Outline color Red component [0, 1] (default 1.0)." },
			{ "g", "number", ScriptServiceArgType::Number, false, "Outline color Green component [0, 1] (default 1.0)." },
			{ "b", "number", ScriptServiceArgType::Number, false, "Outline color Blue component [0, 1] (default 0.0)." },
			{ "a", "number", ScriptServiceArgType::Number, false, "Outline color Alpha component [0, 1] (default 1.0)." },
		};

		static const ScriptServiceParam postProcessSetDissolveParams[] = {
			{ "progress", "number", ScriptServiceArgType::Number, true, "Dissolve cutoff progress [0, 1]." },
		};

		static const ScriptServiceParam postProcessSetVignetteParams[] = {
			{ "intensity", "number", ScriptServiceArgType::Number, true, "Vignette border darkening intensity [0, 1]." },
		};

		static const ScriptServiceParam postProcessSetBloomParams[] = {
			{ "intensity", "number", ScriptServiceArgType::Number, true, "Bloom glow intensity." },
			{ "threshold", "number", ScriptServiceArgType::Number, false, "Luminance extraction threshold (default 1.0)." },
		};

		static const ScriptServiceParam postProcessSetChromaticAberrationParams[] = {
			{ "amount", "number", ScriptServiceArgType::Number, true, "Radial chromatic aberration fringing amount." },
		};

		static const ScriptServiceMethod postProcessMethods[] = {
			{ "FlashWhite", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PostProcessFlashWhiteImpl(args, count);
			}, postProcessFlashWhiteParams, 2, 2, "",
				"Trigger fullscreen white hit reaction flash." },

			{ "SetOutline", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PostProcessSetOutlineImpl(args, count);
			}, postProcessSetOutlineParams, 5, 5, "",
				"Configure fullscreen outline silhouette width and RGBA color." },

			{ "SetDissolve", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PostProcessSetDissolveImpl(args, count);
			}, postProcessSetDissolveParams, 1, 1, "",
				"Set dissolve effect transition cutoff progress." },

			{ "SetVignette", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PostProcessSetVignetteImpl(args, count);
			}, postProcessSetVignetteParams, 1, 1, "",
				"Set vignette darkening intensity." },

			{ "SetBloom", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PostProcessSetBloomImpl(args, count);
			}, postProcessSetBloomParams, 2, 2, "",
				"Configure bloom glow intensity and luminance threshold." },

			{ "SetChromaticAberration", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return PostProcessSetChromaticAberrationImpl(args, count);
			}, postProcessSetChromaticAberrationParams, 1, 1, "",
				"Set radial chromatic aberration fringing intensity." },
		};

		static const ScriptServiceBinding cameraServiceBindingsTable[] = {
			{
				"Camera",
				"Read-only camera service table for virtual camera tracking, damping, deadzone, screen shake, and position queries.",
				cameraMethods,
				sizeof(cameraMethods) / sizeof(cameraMethods[0]),
			},
			{
				"PostProcess",
				"Read-only post-process service table for fullscreen effects: flash-white, outline, dissolve, vignette, bloom, and chromatic aberration.",
				postProcessMethods,
				sizeof(postProcessMethods) / sizeof(postProcessMethods[0]),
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

	bool RegisterCameraBindings(ScriptBindingContext& bindings, std::string* error)
	{
		std::size_t count = 0;
		const ScriptServiceBinding* services = CameraServiceBindings(&count);
		for (std::size_t index = 0; index < count; ++index)
		{
			if (!RegisterServiceTable(bindings, services[index], error))
				return false;
		}
		if (error) error->clear();
		return true;
	}

	const ScriptServiceBinding* CameraServiceBindings(std::size_t* count)
	{
		if (count)
			*count = sizeof(cameraServiceBindingsTable) / sizeof(cameraServiceBindingsTable[0]);
		return cameraServiceBindingsTable;
	}

	bool ProjectWorldToScreen(Scene& scene, const glm::vec3& worldPos, bool is2D, glm::vec2& outScreenPx)
	{
		float vpW = 1280.0f, vpH = 720.0f;
		GetCameraViewportDimensions(scene, vpW, vpH);
		if (is2D)
		{
			glm::vec2 camPos(0.0f);
			float zoom = 5.0f, aspect = 1.777f;
			FindPrimary2DCameraInfo(scene, vpW, vpH, camPos, zoom, aspect);
			const float ndcX = (worldPos.x - camPos.x) / (aspect * zoom);
			const float ndcY = (worldPos.y - camPos.y) / zoom;
			outScreenPx.x = (ndcX + 1.0f) * 0.5f * vpW;
			outScreenPx.y = (1.0f - ndcY) * 0.5f * vpH;
			return true;
		}
		glm::vec3 camPos(0.0f);
		glm::mat4 view(1.0f), proj(1.0f);
		BuildActive3DCameraMatrices(scene, vpW, vpH, camPos, view, proj);
		const glm::vec4 clip = proj * view * glm::vec4(worldPos, 1.0f);
		if (clip.w <= 1e-4f)
			return false;
		const glm::vec3 ndc = glm::vec3(clip) / clip.w;
		outScreenPx.x = (ndc.x + 1.0f) * 0.5f * vpW;
		outScreenPx.y = (1.0f - ndc.y) * 0.5f * vpH;
		return true;
	}
}
