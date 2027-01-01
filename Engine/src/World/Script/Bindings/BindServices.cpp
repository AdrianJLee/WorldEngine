#include "World/Core/EngineHostMode.h"
#include "wldpch.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Core/Input.h"
#include "World/Core/Application.h"
#include "World/Core/KeyCodes.h"
#include <GLFW/glfw3.h>
#include "World/WUI/WuiContext.h"
#include "World/UI/UiHost.h"
#include <cctype>

#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Gameplay/Framework/LevelService.h"
#include "World/Gameplay/Framework/SaveService.h"
#include "World/Gameplay/Framework/TimerSystem.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/LuaType/LuaTypeHelpers.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		using Gameplay::GameApp;
		using Gameplay::InputService;
		using Gameplay::LevelLoadStateName;
		using Gameplay::LevelService;
		using Gameplay::SaveService;
		using Gameplay::SaveSlotInfo;
		using GlobalValue = SaveService::GlobalValue;


		GameApp& RequireGameApp()
		{
			GameApp* app = GameApp::TryGet();
			if (!app)
				throw std::logic_error("no GameApp session is active; script service calls require a running game session");
			return *app;
		}

		SaveService& RequireSaveService()
		{
			SaveService* saves = RequireGameApp().Saves();
			if (!saves)
				throw std::logic_error("no save service is available; the host must call GameApp::CreateSaveService first");
			return *saves;
		}

		ScriptTableRef MakeScriptTable()
		{
			return ScriptEngine::GetState().CreateTable();
		}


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
				value.IsNumber())
				return true;
			if ((static_cast<uint32_t>(accepted) & static_cast<uint32_t>(ScriptServiceArgType::String)) &&
				value.IsString())
				return true;
			if ((static_cast<uint32_t>(accepted) & static_cast<uint32_t>(ScriptServiceArgType::Table)) &&
				value.IsTable())
				return true;
			if ((static_cast<uint32_t>(accepted) & static_cast<uint32_t>(ScriptServiceArgType::Function)) &&
				value.IsFunction())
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

		bool OptionalBool(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index, bool fallback)
		{
			if (index >= argCount || args[index].IsNil())
				return fallback;
			CheckArgumentCount(table, method, argCount, 0);
			if (!MatchesType(method.Params[index].Accepted, args[index]))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be " + method.Params[index].LuaType +
					", got " + TypeNameOf(args[index]));
			bool result = fallback;
			args[index].AsBool(&result);
			return result;
		}

		std::string OptionalString(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index, const std::string& fallback)
		{
			if (index >= argCount || args[index].IsNil())
				return fallback;
			CheckArgumentCount(table, method, argCount, 0);
			if (!MatchesType(method.Params[index].Accepted, args[index]))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be " + method.Params[index].LuaType +
					", got " + TypeNameOf(args[index]));
			std::string result = fallback;
			args[index].AsString(&result);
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

		uint32_t RequireSlot(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const ScriptValue& value = RequireArg(table, method, args, argCount, index);
			double number = 0.0;
			if (!value.AsNumber(&number) || number < 0.0 || number > 4294967295.0 ||
				number != static_cast<double>(static_cast<uint64_t>(number)))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be an integer in [0, 4294967295]");
			return static_cast<uint32_t>(number);
		}

		uint32_t RequirePlayer(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			if (index >= argCount || args[index].IsNil())
				return 0;
			const ScriptValue& value = args[index];
			double number = 0.0;
			if (!MatchesType(method.Params[index].Accepted, value) || !value.AsNumber(&number) ||
				number < 0.0 || number > 4294967295.0 || number != static_cast<double>(static_cast<uint64_t>(number)))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be a non-negative integer player slot");
			return static_cast<uint32_t>(number);
		}

		double ToLuaNumber(uint64_t value)
		{
			return static_cast<double>(value);
		}


		bool GameplayActionsBlocked()
		{
			const UiHost* host = UiHost::GetActive();
			return !Input::AcceptsKeyboard() || Wui::WuiTextFocus::Get().BlocksShortcuts() ||
				(host && (host->InputRouter().IsEditing() || host->Navigator().ModalCount() != 0));
		}

		bool GameplayKeyBlocked(int keyCode)
		{
			const UiHost* host = UiHost::GetActive();
			return keyCode < 0 || !Input::AcceptsKeyboard() || Wui::WuiTextFocus::Get().BlocksKey(static_cast<uint32_t>(keyCode)) ||
				(host && host->BlocksGameplayKey(static_cast<uint32_t>(keyCode)));
		}

		ScriptValue InputDownImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[0];
			const std::string action = RequireString("Input", method, args, count, 0);
			const uint32_t player = RequirePlayer("Input", method, args, count, 1);
			bool down = false;
			GameApp* session = GameApp::TryGet();
			if (session && !GameplayActionsBlocked())
				down = session->Input().ActionDown(action, player);
			return ScriptValue::Boolean(down);
		}

		ScriptValue InputPressedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[1];
			const std::string action = RequireString("Input", method, args, count, 0);
			const uint32_t player = RequirePlayer("Input", method, args, count, 1);
			bool pressed = false;
			if (GameApp* app = GameApp::TryGet(); app && !GameplayActionsBlocked())
				pressed = app->Input().ActionPressed(action, player);
			return ScriptValue::Boolean(pressed);
		}

		ScriptValue InputReleasedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[2];
			const std::string action = RequireString("Input", method, args, count, 0);
			const uint32_t player = RequirePlayer("Input", method, args, count, 1);
			bool released = false;
			if (GameApp* app = GameApp::TryGet(); app && !GameplayActionsBlocked())
				released = app->Input().ActionReleased(action, player);
			return ScriptValue::Boolean(released);
		}

		ScriptValue InputAxisImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[3];
			const std::string axis = RequireString("Input", method, args, count, 0);
			const uint32_t player = RequirePlayer("Input", method, args, count, 1);
			float value = 0.0f;
			if (GameApp* app = GameApp::TryGet(); app && !GameplayActionsBlocked())
				value = app->Input().Axis(axis, player);
			return ScriptValue::Number(static_cast<double>(value));
		}

		ScriptValue InputPlayerCountImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[4], count, 0);
			uint32_t players = 0;
			if (GameApp* app = GameApp::TryGet())
				players = app->Input().GetPlayerCount();
			return ScriptValue::Number(static_cast<double>(players));
		}

		ScriptValue InputScrollImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[5], count, 0);
			float scroll = 0.0f;
			if (Scene* scene = ScriptEngine::GetActiveScene())
				scroll = scene->GetInputSnapshot().ScrollDelta;
			return ScriptValue::Number(static_cast<double>(scroll));
		}

		ScriptValue InputMouseDeltaImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[11], count, 0);
			glm::vec2 delta { 0.0f };
			if (Scene* scene = ScriptEngine::GetActiveScene())
				delta = scene->GetInputSnapshot().MouseDelta;
			return LuaTypeDetail::NewUserdataOf(ScriptEngine::GetBindingContext(), "vec2", delta);
		}

		enum class MouseButtonQueryMode
		{
			Held,
			JustPressed,
			JustReleased
		};

		ScriptValue QueryMouseButtonImpl(const ScriptValue* args, std::size_t count,
			std::size_t methodIndex, MouseButtonQueryMode mode)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[methodIndex], count, 1);
			double number = 0.0;
			if (!args[0].AsNumber(&number) || !std::isfinite(number) || number != std::round(number) ||
				number < 0.0 || number > 4.0)
				return ScriptValue::Boolean(false);
			const int button = static_cast<int>(number);
			const uint16_t mask = static_cast<uint16_t>(1U << static_cast<uint32_t>(button));
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene || !Input::AcceptsPointer())
				return ScriptValue::Boolean(false);
			const Scene::InputSnapshot& snap = scene->GetInputSnapshot();
			switch (mode)
			{
			case MouseButtonQueryMode::Held:
				return ScriptValue::Boolean((snap.MouseButtons & mask) != 0);
			case MouseButtonQueryMode::JustPressed:
				if (snap.Valid || snap.HasMouseButtonEdges)
					return ScriptValue::Boolean((snap.MouseButtonsPressed & mask) != 0);
				return ScriptValue::Boolean(World::Input::IsMouseButtonJustPressed(button));
			case MouseButtonQueryMode::JustReleased:
				if (snap.Valid || snap.HasMouseButtonEdges)
					return ScriptValue::Boolean((snap.MouseButtonsReleased & mask) != 0);
				return ScriptValue::Boolean(World::Input::IsMouseButtonJustReleased(button));
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue InputMouseButtonImpl(const ScriptValue* args, std::size_t count)
		{
			return QueryMouseButtonImpl(args, count, 12, MouseButtonQueryMode::Held);
		}

		ScriptValue InputMouseButtonJustPressedImpl(const ScriptValue* args, std::size_t count)
		{
			return QueryMouseButtonImpl(args, count, 27, MouseButtonQueryMode::JustPressed);
		}

		ScriptValue InputMouseButtonJustReleasedImpl(const ScriptValue* args, std::size_t count)
		{
			return QueryMouseButtonImpl(args, count, 29, MouseButtonQueryMode::JustReleased);
		}

		ScriptValue InputMousePositionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[13], count, 0);
			glm::vec2 position { 0.0f };
			if (Scene* scene = ScriptEngine::GetActiveScene())
				position = scene->GetInputSnapshot().MousePosition;
			return LuaTypeDetail::NewUserdataOf(ScriptEngine::GetBindingContext(), "vec2", position);
		}

		ScriptValue InputContentScaleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args; (void)count;
			float scale = 1.0f;
			if (auto* window = Input::InputWindow())
			{
				if (void* nativeWin = window->GetNativeWindow())
				{
					float sx = 0.0f, sy = 0.0f;
					glfwGetWindowContentScale(static_cast<GLFWwindow*>(nativeWin), &sx, &sy);
					if (sx > 0.0f)
						scale = sx;
				}
			}
			return ScriptValue::Number(static_cast<double>(scale));
		}

		ScriptValue InputWindowPixels(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args; (void)count;
			glm::vec2 size { 1280.0f, 720.0f };
			if (auto* window = Input::InputWindow())
			{
				if (void* nativeWin = window->GetNativeWindow())
				{
					int w = 0, h = 0;
					glfwGetWindowSize(static_cast<GLFWwindow*>(nativeWin), &w, &h);
					if (w > 0 && h > 0)
					{
						size.x = static_cast<float>(w);
						size.y = static_cast<float>(h);
						return LuaTypeDetail::NewUserdataOf(ScriptEngine::GetBindingContext(), "vec2", size);
					}
				}
				size.x = static_cast<float>(window->GetWidth());
				size.y = static_cast<float>(window->GetHeight());
			}
			return LuaTypeDetail::NewUserdataOf(ScriptEngine::GetBindingContext(), "vec2", size);
		}

		ScriptValue InputWindowSizeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			return InputWindowPixels(args,count);
		}

		ScriptValue InputViewportSizeImpl(const ScriptValue* args, std::size_t count)
		{
			auto* scene = ScriptEngine::GetActiveScene();
			if (!scene) return InputWindowPixels(args,count);
			glm::vec2 point, extent;
			Gameplay::InputSystem::ViewportPointer(*scene,point,extent);
			return LuaTypeDetail::NewUserdataOf(ScriptEngine::GetBindingContext(), "vec2", extent);
		}

		ScriptValue InputViewportPointerImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args,count);
			if (count != 0) throw std::logic_error("Input.ViewportPointer takes no arguments");
			auto* scene = ScriptEngine::GetActiveScene();
			glm::vec2 point(0.f), extent(0.f);
			const bool active = scene && Gameplay::InputSystem::ViewportPointer(*scene,point,extent) &&
				!Wui::WuiTextFocus::Get().BlocksShortcuts();
			auto result = ScriptEngine::GetState().CreateTable();
			result.SetField("x",ScriptValue::Number(point.x));
			result.SetField("y",ScriptValue::Number(point.y));
			result.SetField("width",ScriptValue::Number(extent.x));
			result.SetField("height",ScriptValue::Number(extent.y));
			result.SetField("active",ScriptValue::Boolean(active));
			return result.ToValue();
		}

		ScriptValue InputSetCursorVisibleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[14], count, 1);
			bool visible = true;
			if (!args[0].AsBool(&visible))
				return ScriptValue::Boolean(false);
			auto* target = Input::InputWindow();
			if (!target || !Input::AcceptsKeyboard()) return ScriptValue::Boolean(false);
			target->SetCursorVisible(visible);
			return ScriptValue::Boolean(true);
		}

		ScriptValue InputCursorVisibleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[15], count, 0);
			const auto* target = Input::InputWindow();
			return ScriptValue::Boolean(target && target->IsCursorVisible());
		}

		ScriptValue InputSetCursorLockedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[16], count, 1);
			bool locked = true;
			if (!args[0].AsBool(&locked))
				return ScriptValue::Boolean(false);
			auto* target = Input::InputWindow();
			if (!target || !Input::AcceptsKeyboard()) return ScriptValue::Boolean(false);
			auto& window = *target;
			window.SetCursorLocked(locked);
			window.SetCursorVisible(!locked);
			return ScriptValue::Boolean(true);
		}

		ScriptValue InputCursorLockedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Input", GameplayServiceBindings(nullptr)[0].Methods[17], count, 0);
			const auto* target = Input::InputWindow();
			return ScriptValue::Boolean(target && target->IsCursorLocked());
		}

		const Gameplay::InputMappingContext* FindContextByName(const Gameplay::InputMap& map, const std::string& name)
		{
			for (const Gameplay::InputMappingContext& context : map.Contexts())
				if (context.GetName() == name)
					return &context;
			return nullptr;
		}

		ScriptValue InputPushContextImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[7];
			const std::string name = RequireString("Input", method, args, count, 0);
			GameApp* app = GameApp::TryGet();
			if (!app)
				return ScriptValue::Boolean(false);
			const Gameplay::InputMappingContext* context = FindContextByName(app->Input().GetMap(), name);
			if (!context)
				return ScriptValue::Boolean(false);
			if (app->Input().HasContext(context->GetId()))
				return ScriptValue::Boolean(true);
			app->Input().PushContext(*context, context->GetPriority());
			return ScriptValue::Boolean(true);
		}

		ScriptValue InputPopContextImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[8];
			const std::string name = RequireString("Input", method, args, count, 0);
			GameApp* app = GameApp::TryGet();
			if (!app)
				return ScriptValue::Boolean(false);
			const Gameplay::InputMappingContext* context = FindContextByName(app->Input().GetMap(), name);
			if (!context || !app->Input().HasContext(context->GetId()))
				return ScriptValue::Boolean(false);
			app->Input().PopContext(context->GetId());
			return ScriptValue::Boolean(true);
		}

		ScriptValue InputHasContextImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[9];
			const std::string name = RequireString("Input", method, args, count, 0);
			GameApp* app = GameApp::TryGet();
			if (!app)
				return ScriptValue::Boolean(false);
			const Gameplay::InputMappingContext* context = FindContextByName(app->Input().GetMap(), name);
			return ScriptValue::Boolean(context != nullptr && app->Input().HasContext(context->GetId()));
		}

		ScriptValue InputRumbleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[0].Methods[6];
			CheckArgumentCount("Input", method, count, 2);
			const ScriptValue& argLeft = RequireArg("Input", method, args, count, 0);
			const ScriptValue& argRight = RequireArg("Input", method, args, count, 1);
			double left = 0.0, right = 0.0, duration = 0.0;
			argLeft.AsNumber(&left);
			argRight.AsNumber(&right);
			if (count >= 3 && !args[2].IsNil())
				args[2].AsNumber(&duration);
			const uint32_t player = RequirePlayer("Input", method, args, count, 3);

			if (GameApp* app = GameApp::TryGet())
			{
				app->Input().SetVibration(player, static_cast<float>(left), static_cast<float>(right), static_cast<float>(duration));
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}


		const Scene::FrameTimeService* ActiveTimeService()
		{
			Scene* scene = ScriptEngine::GetActiveScene();
			return scene ? &scene->GetTime() : nullptr;
		}

		ScriptValue TimeElapsedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Time", GameplayServiceBindings(nullptr)[3].Methods[0], count, 0);
			const Scene::FrameTimeService* time = ActiveTimeService();
			return ScriptValue::Number(time ? time->ElapsedSeconds : 0.0);
		}

		ScriptValue TimeDeltaImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Time", GameplayServiceBindings(nullptr)[3].Methods[1], count, 0);
			const Scene::FrameTimeService* time = ActiveTimeService();
			return ScriptValue::Number(time ? static_cast<double>(time->DeltaSeconds) : 0.0);
		}

		ScriptValue TimeFixedDeltaImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Time", GameplayServiceBindings(nullptr)[3].Methods[2], count, 0);
			const Scene::FrameTimeService* time = ActiveTimeService();
			return ScriptValue::Number(time ? static_cast<double>(time->FixedDeltaSeconds) : 0.0);
		}

		ScriptValue TimeFrameCountImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Time", GameplayServiceBindings(nullptr)[3].Methods[3], count, 0);
			const Scene::FrameTimeService* time = ActiveTimeService();
			return ScriptValue::Number(time ? ToLuaNumber(time->FrameCount) : 0.0);
		}

		ScriptValue TimeFixedStepCountImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Time", GameplayServiceBindings(nullptr)[3].Methods[4], count, 0);
			const Scene::FrameTimeService* time = ActiveTimeService();
			return ScriptValue::Number(time ? ToLuaNumber(time->FixedStepCount) : 0.0);
		}

		ScriptValue TimeScaleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			CheckArgumentCount("Time", GameplayServiceBindings(nullptr)[3].Methods[5], count, 0);
			const Scene::FrameTimeService* time = ActiveTimeService();
			return ScriptValue::Number(time ? static_cast<double>(time->TimeScale) : 0.0);
		}

		ScriptValue TimeSetTimeScaleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[3].Methods[6];
			CheckArgumentCount("Time", method, count, 1);
			const ScriptValue& val = RequireArg("Time", method, args, count, 0);
			double scale = 1.0;
			if (!val.AsNumber(&scale) || !std::isfinite(scale))
				throw std::logic_error("Time.SetTimeScale: scale must be a finite number");
			if (Scene* scene = ScriptEngine::GetActiveScene())
			{
				Gameplay::TimerSystem::SetTimeScale(*scene, static_cast<float>(scale));
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue TimeHitStopImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[3].Methods[7];
			CheckArgumentCount("Time", method, count, 1);
			const ScriptValue& durVal = RequireArg("Time", method, args, count, 0);
			double dur = 0.05;
			if (!durVal.AsNumber(&dur) || !std::isfinite(dur))
				throw std::logic_error("Time.HitStop: durationSeconds must be a finite number");
			double slowScale = 0.05;
			if (count >= 2 && !args[1].IsNil())
			{
				if (!args[1].AsNumber(&slowScale) || !std::isfinite(slowScale))
					throw std::logic_error("Time.HitStop: slowScale must be a finite number");
			}
			if (Scene* scene = ScriptEngine::GetActiveScene())
			{
				Gameplay::TimerSystem::TriggerHitStop(*scene, static_cast<float>(dur), static_cast<float>(slowScale));
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue LevelRequestImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[1].Methods[0];
			const std::string id = RequireString("Level", method, args, count, 0);
			const bool additive = OptionalBool("Level", method, args, count, 1, false);
			return ScriptValue::Boolean(RequireGameApp().Levels().RequestLoad(id, additive));
		}

		ScriptValue LevelIsLoadingImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[1], count, 0);
			return ScriptValue::Boolean(RequireGameApp().Levels().IsLoading());
		}

		ScriptValue LevelStateImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[2], count, 0);
			return ScriptValue::String(LevelLoadStateName(RequireGameApp().Levels().GetState()));
		}

		ScriptValue LevelLastErrorImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[3], count, 0);
			return ScriptValue::String(RequireGameApp().Levels().GetLastError());
		}

		ScriptValue LevelPrimaryImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[4], count, 0);
			return ScriptValue::String(RequireGameApp().Levels().GetPrimaryLevel());
		}

		ScriptValue LevelActiveLevelsImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[5], count, 0);
			const std::vector<std::string>& levels = RequireGameApp().Levels().GetActiveLevels();
			ScriptTableRef result = MakeScriptTable();
			for (std::size_t index = 0; index < levels.size(); ++index)
				result.SetArrayElement(index + 1, ScriptValue::String(levels[index]));
			return result.ToValue();
		}

		ScriptValue LevelUnloadImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[1].Methods[6];
			const std::string id = RequireString("Level", method, args, count, 0);
			RequireGameApp().Levels().Unload(id);
			return ScriptValue::Nil();
		}

		ScriptValue LevelUnloadAllImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[7], count, 0);
			RequireGameApp().Levels().UnloadAll();
			return ScriptValue::Nil();
		}

		ScriptValue LevelEntriesImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[8], count, 0);
			const std::vector<Level::LevelInfo>& levels = RequireGameApp().Levels().GetLevels();
			ScriptTableRef result = MakeScriptTable();
			for (std::size_t index = 0; index < levels.size(); ++index)
			{
				ScriptTableRef entry = MakeScriptTable();
				entry.SetField("Id", ScriptValue::String(levels[index].Id));
				entry.SetField("Name", ScriptValue::String(levels[index].DisplayName));
				entry.SetField("Path", ScriptValue::String(levels[index].EntryPath.u8string()));
				result.SetArrayElement(index + 1, entry.ToValue());
			}
			return result.ToValue();
		}

		ScriptValue LevelGetDataLayersImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[9], count, 0);
			const std::vector<Level::LevelInfo>& levels = RequireGameApp().Levels().GetLevels();
			const std::string primaryId = RequireGameApp().Levels().GetPrimaryLevel();
			ScriptTableRef result = MakeScriptTable();
			for (const auto& info : levels)
			{
				if (info.Id == primaryId)
				{
					for (std::size_t i = 0; i < info.DataLayers.size(); ++i)
					{
						ScriptTableRef entry = MakeScriptTable();
						entry.SetField("Mask", ScriptValue::Number(static_cast<double>(info.DataLayers[i].LayerMask)));
						entry.SetField("Name", ScriptValue::String(info.DataLayers[i].Name));
						entry.SetField("DefaultActive", ScriptValue::Boolean(info.DataLayers[i].DefaultActive));
						result.SetArrayElement(i + 1, entry.ToValue());
					}
					break;
				}
			}
			return result.ToValue();
		}

		ScriptValue LevelGetActiveDataLayersImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Level", GameplayServiceBindings(nullptr)[1].Methods[10], count, 0);
			if (Scene* scene = ScriptEngine::GetActiveScene())
				return ScriptValue::Number(static_cast<double>(scene->GetActiveDataLayers()));
			return ScriptValue::Number(static_cast<double>(0xFFFFFFFFu));
		}

		ScriptValue LevelSetActiveDataLayersImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[1].Methods[11];
			CheckArgumentCount("Level", method, count, 1);
			if (!args[0].IsNumber())
				throw std::logic_error("Level.SetActiveDataLayers: mask must be a number");
			double num = 0.0;
			args[0].AsNumber(&num);
			const uint32_t mask = static_cast<uint32_t>(num);
			if (Scene* scene = ScriptEngine::GetActiveScene())
				scene->SetActiveDataLayers(mask);
			return ScriptValue::Nil();
		}

		ScriptValue LevelSetDataLayerActiveImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[1].Methods[12];
			CheckArgumentCount("Level", method, count, 2);
			if (!args[1].IsBoolean())
				throw std::logic_error("Level.SetDataLayerActive: active must be a boolean");
			bool active = false;
			args[1].AsBool(&active);
			uint32_t mask = 0;
			if (args[0].IsNumber())
			{
				double num = 0.0;
				args[0].AsNumber(&num);
				mask = static_cast<uint32_t>(num);
			}
			else if (args[0].IsString())
			{
				std::string name;
				args[0].AsString(&name);
				const std::vector<Level::LevelInfo>& levels = RequireGameApp().Levels().GetLevels();
				const std::string primaryId = RequireGameApp().Levels().GetPrimaryLevel();
				for (const auto& info : levels)
				{
					if (info.Id == primaryId)
					{
						for (const auto& layer : info.DataLayers)
						{
							if (layer.Name == name)
							{
								mask = layer.LayerMask;
								break;
							}
						}
						break;
					}
				}
				if (mask == 0)
					return ScriptValue::Boolean(false);
			}
			else
			{
				throw std::logic_error("Level.SetDataLayerActive: layer must be a mask number or layer name string");
			}

			if (Scene* scene = ScriptEngine::GetActiveScene())
			{
				uint32_t current = scene->GetActiveDataLayers();
				if (active) current |= mask;
				else current &= ~mask;
				scene->SetActiveDataLayers(current);
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue LevelIsDataLayerActiveImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[1].Methods[13];
			CheckArgumentCount("Level", method, count, 1);
			uint32_t mask = 0;
			if (args[0].IsNumber())
			{
				double num = 0.0;
				args[0].AsNumber(&num);
				mask = static_cast<uint32_t>(num);
			}
			else if (args[0].IsString())
			{
				std::string name;
				args[0].AsString(&name);
				const std::vector<Level::LevelInfo>& levels = RequireGameApp().Levels().GetLevels();
				const std::string primaryId = RequireGameApp().Levels().GetPrimaryLevel();
				for (const auto& info : levels)
				{
					if (info.Id == primaryId)
					{
						for (const auto& layer : info.DataLayers)
						{
							if (layer.Name == name)
							{
								mask = layer.LayerMask;
								break;
							}
						}
						break;
					}
				}
				if (mask == 0)
					return ScriptValue::Boolean(false);
			}
			else
			{
				throw std::logic_error("Level.IsDataLayerActive: layer must be a mask number or layer name string");
			}

			if (Scene* scene = ScriptEngine::GetActiveScene())
				return ScriptValue::Boolean((scene->GetActiveDataLayers() & mask) != 0);
			return ScriptValue::Boolean(false);
		}

		ScriptValue SaveToSlot(const ScriptServiceMethod& method, const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const uint32_t slot = RequireSlot("Save", method, args, count, 0);
			const std::string fallback = RequireGameApp().Levels().GetPrimaryLevel();
			const std::string levelId = OptionalString("Save", method, args, count, 1, fallback);
			SaveService& saves = RequireSaveService();
			return ScriptValue::Boolean(saves.Save(slot, levelId));
		}

		ScriptValue SaveLoadImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[2].Methods[1];
			const uint32_t slot = RequireSlot("Save", method, args, count, 0);
			SaveService& saves = RequireSaveService();
			return ScriptValue::Boolean(saves.Load(slot));
		}

		ScriptValue SaveDeleteImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[2].Methods[2];
			const uint32_t slot = RequireSlot("Save", method, args, count, 0);
			SaveService& saves = RequireSaveService();
			return ScriptValue::Boolean(saves.Delete(slot));
		}

		ScriptValue SaveListImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Save", GameplayServiceBindings(nullptr)[2].Methods[3], count, 0);
			const std::vector<SaveSlotInfo> slots = RequireSaveService().ListSaves();
			ScriptTableRef result = MakeScriptTable();
			for (std::size_t index = 0; index < slots.size(); ++index)
			{
				const SaveSlotInfo& info = slots[index];
				ScriptTableRef entry = MakeScriptTable();
				entry.SetField("slot", ScriptValue::Number(static_cast<double>(info.Slot)));
				entry.SetField("level_id", ScriptValue::String(info.Header.LevelId));
				entry.SetField("version", ScriptValue::Number(static_cast<double>(info.Header.Version)));
				entry.SetField("timestamp", ScriptValue::Number(ToLuaNumber(info.Header.Timestamp)));
				entry.SetField("valid", ScriptValue::Boolean(info.Valid));
				entry.SetField("error", ScriptValue::String(info.Error));
				result.SetArrayElement(index + 1, entry.ToValue());
			}
			return result.ToValue();
		}

		ScriptValue SaveSetGlobalImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[2].Methods[4];
			const std::string key = RequireString("Save", method, args, count, 0);
			const ScriptValue& value = RequireArg("Save", method, args, count, 1);
			GlobalValue global;
			if (value.IsBoolean())
			{
				bool boolean = false;
				value.AsBool(&boolean);
				global.Type = GlobalValue::Kind::Bool;
				global.Bool = boolean;
			}
			else if (value.IsNumber())
			{
				double number = 0.0;
				value.AsNumber(&number);
				if (number == static_cast<double>(static_cast<int64_t>(number)))
				{
					global.Type = GlobalValue::Kind::Int;
					global.Int = static_cast<int64_t>(number);
				}
				else
				{
					global.Type = GlobalValue::Kind::Float;
					global.Float = number;
				}
			}
			else if (value.IsString())
			{
				std::string text;
				value.AsString(&text);
				global.Type = GlobalValue::Kind::String;
				global.String = std::move(text);
			}
			else
			{
				throw std::logic_error(MethodSignature("Save", method) +
					": argument 2 ('value') must be number, boolean or string, got " + TypeNameOf(value));
			}
			RequireSaveService().SetGlobal(key, std::move(global));
			return ScriptValue::Boolean(true);
		}

		ScriptValue SaveGetGlobalImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = GameplayServiceBindings(nullptr)[2].Methods[5];
			const std::string key = RequireString("Save", method, args, count, 0);
			GlobalValue stored;
			if (!RequireSaveService().TryGetGlobal(key, &stored))
				return ScriptValue::Nil();
			switch (stored.Type)
			{
				case GlobalValue::Kind::Int:    return ScriptValue::Number(static_cast<double>(stored.Int));
				case GlobalValue::Kind::Float:  return ScriptValue::Number(stored.Float);
				case GlobalValue::Kind::Bool:   return ScriptValue::Boolean(stored.Bool);
				case GlobalValue::Kind::String: return ScriptValue::String(stored.String);
			}
			return ScriptValue::Nil();
		}

		ScriptValue SaveLastErrorImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			CheckArgumentCount("Save", GameplayServiceBindings(nullptr)[2].Methods[6], count, 0);
			return ScriptValue::String(RequireSaveService().GetLastError());
		}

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

	bool RegisterGameplayServiceBindings(ScriptBindingContext& bindings, std::string* error)
	{
		std::size_t count = 0;
		const ScriptServiceBinding* services = GameplayServiceBindings(&count);
		for (std::size_t index = 0; index < count; ++index)
		{
			if (!RegisterServiceTable(bindings, services[index], error))
				return false;
		}
		if (error) error->clear();
		return true;
	}

			static int ParseKeyCodeArgument(const ScriptValue* args, std::size_t count, std::size_t startIndex = 0)
		{
			if (count <= startIndex || args[startIndex].IsNil())
				return -1;

			if (startIndex == 0 && count >= 2 && args[0].IsTable())
				return ParseKeyCodeArgument(args, count, 1);

			const ScriptValue& arg = args[startIndex];
			if (arg.IsNumber())
			{
				double num = 0.0;
				arg.AsNumber(&num);
				if (!std::isfinite(num) || num < 0 || num > GLFW_KEY_LAST || std::trunc(num) != num)
					return -1;
				return static_cast<int>(num);
			}
			if (arg.IsString())
			{
				std::string str;
				arg.AsString(&str);
				for (char& c : str) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
				if (str == "SPACE") return KeyCodes::Space;
				if (str == "TAB") return KeyCodes::Tab;
				if (str == "ESCAPE" || str == "ESC") return KeyCodes::Escape;
				if (str == "ENTER" || str == "RETURN") return KeyCodes::Enter;
				if (str == "SHIFT" || str == "LSHIFT" || str == "LEFTSHIFT") return KeyCodes::LeftShift;
				if (str == "RSHIFT" || str == "RIGHTSHIFT") return KeyCodes::RightShift;
				if (str == "CTRL" || str == "LCTRL" || str == "CONTROL") return KeyCodes::LeftControl;
				if (str == "ALT" || str == "LALT") return KeyCodes::LeftAlt;
				if (str == "BACKSPACE") return KeyCodes::Backspace;
				if (str == "DELETE" || str == "DEL") return KeyCodes::Delete;
				if (str == "LEFT") return KeyCodes::Left;
				if (str == "RIGHT") return KeyCodes::Right;
				if (str == "UP") return KeyCodes::Up;
				if (str == "DOWN") return KeyCodes::Down;
				if (str == "W") return KeyCodes::W;
				if (str == "A") return KeyCodes::A;
				if (str == "S") return KeyCodes::S;
				if (str == "D") return KeyCodes::D;
				if (str == "F") return KeyCodes::F;
				if (str.length() == 1)
				{
					if (str[0] >= 'A' && str[0] <= 'Z')
						return KeyCodes::A + (str[0] - 'A');
					if (str[0] >= '0' && str[0] <= '9')
						return KeyCodes::D0 + (str[0] - '0');
				}
			}
			return -1;
		}

		ScriptValue InputIsKeyPressedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const int keyCode = ParseKeyCodeArgument(args, count);
			return ScriptValue::Boolean(!GameplayKeyBlocked(keyCode) && World::Input::IsKeyPressed(keyCode));
		}

		ScriptValue InputIsKeyJustPressedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const int keyCode = ParseKeyCodeArgument(args, count);
			return ScriptValue::Boolean(!GameplayKeyBlocked(keyCode) && World::Input::IsKeyJustPressed(keyCode));
		}

		ScriptValue InputIsKeyJustReleasedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const int keyCode = ParseKeyCodeArgument(args, count);
			return ScriptValue::Boolean(!GameplayKeyBlocked(keyCode) && World::Input::IsKeyJustReleased(keyCode));
		}

		ScriptValue InputUiMousePositionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			glm::vec2 position { 0.0f };
			if (Scene* scene = ScriptEngine::GetActiveScene())
				position = scene->GetInputSnapshot().MousePosition;
			const float scale = Input::InputScale() > 0.001f ? Input::InputScale() : 1.0f;
			position.x /= scale;
			position.y /= scale;
			return LuaTypeDetail::NewUserdataOf(ScriptEngine::GetBindingContext(), "vec2", position);
		}

		ScriptValue InputUiViewportSizeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			glm::vec2 size { 1280.0f, 720.0f };
			if (auto* window = Input::InputWindow())
			{
				if (void* nativeWin = window->GetNativeWindow())
				{
					int w = 0, h = 0;
					glfwGetWindowSize(static_cast<GLFWwindow*>(nativeWin), &w, &h);
					if (w > 0 && h > 0)
					{
						size.x = static_cast<float>(w);
						size.y = static_cast<float>(h);
					}
				}
				else
				{
					size.x = static_cast<float>(window->GetWidth());
					size.y = static_cast<float>(window->GetHeight());
				}
			}
			const float scale = Input::InputScale() > 0.001f ? Input::InputScale() : 1.0f;
			size.x /= scale;
			size.y /= scale;
			return LuaTypeDetail::NewUserdataOf(ScriptEngine::GetBindingContext(), "vec2", size);
		}

		ScriptValue InputUiScaleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			return ScriptValue::Number(static_cast<double>(Input::InputScale() > 0.001f ? Input::InputScale() : 1.0f));
		}

		ScriptValue AppQuitImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			(void)count;
			if (Application::HasInstance())
			{
				Application::Get().Close();
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue AppIsEditorImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			(void)count;
			return ScriptValue::Boolean(EngineEnvironment::IsEditor());
		}

		ScriptValue AppIsRuntimeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			(void)count;
			return ScriptValue::Boolean(EngineEnvironment::IsRuntime());
		}

		ScriptValue AppIsPackagedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			(void)count;
			return ScriptValue::Boolean(EngineEnvironment::IsPackaged());
		}

		ScriptValue AppHostModeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args;
			(void)count;
			return ScriptValue::String(std::string(EngineEnvironment::GetHostModeName()));
		}

		double ReadNumber(const ScriptValue* args, std::size_t count, std::size_t index, double fallback = 0.0)
		{
			if (index < count && args[index].IsNumber())
			{
				double v = 0.0;
				if (args[index].AsNumber(&v)) return v;
			}
			return fallback;
		}

		ScriptValue MathLerpImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			double a = ReadNumber(args, count, 0, 0.0);
			double b = ReadNumber(args, count, 1, 0.0);
			double t = ReadNumber(args, count, 2, 0.0);
			return ScriptValue::Number(a + (b - a) * t);
		}

		ScriptValue MathClampImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			double v = ReadNumber(args, count, 0, 0.0);
			double minVal = ReadNumber(args, count, 1, 0.0);
			double maxVal = ReadNumber(args, count, 2, 1.0);
			return ScriptValue::Number(std::clamp(v, minVal, maxVal));
		}

		ScriptValue MathApproachImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			double current = ReadNumber(args, count, 0, 0.0);
			double target = ReadNumber(args, count, 1, 0.0);
			double maxDelta = ReadNumber(args, count, 2, 0.0);
			if (current < target) return ScriptValue::Number(std::min(current + maxDelta, target));
			return ScriptValue::Number(std::max(current - maxDelta, target));
		}

		ScriptValue MathSmoothDampImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			float current = static_cast<float>(ReadNumber(args, count, 0, 0.0));
			float target = static_cast<float>(ReadNumber(args, count, 1, 0.0));
			float currentVelocity = static_cast<float>(ReadNumber(args, count, 2, 0.0));
			float smoothTime = static_cast<float>(ReadNumber(args, count, 3, 0.1));
			float maxSpeed = static_cast<float>(ReadNumber(args, count, 4, 1e9));
			float dt = static_cast<float>(ReadNumber(args, count, 5, 0.0166667));

			smoothTime = std::max(0.0001f, smoothTime);
			float omega = 2.0f / smoothTime;
			float x = omega * dt;
			float expVal = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
			float change = current - target;
			float originalTo = target;
			float maxChange = maxSpeed * smoothTime;
			change = std::clamp(change, -maxChange, maxChange);
			target = current - change;
			float temp = (currentVelocity + omega * change) * dt;
			currentVelocity = (currentVelocity - omega * temp) * expVal;
			float output = target + (change + temp) * expVal;
			if ((originalTo - current > 0.0f) == (output > originalTo))
			{
				output = originalTo;
				currentVelocity = (output - originalTo) / (dt > 1e-6f ? dt : 1e-6f);
			}

			ScriptTableRef res = MakeScriptTable();
			if (res.IsValid())
			{
				res.SetField("value", ScriptValue::Number(static_cast<double>(output)));
				res.SetField("velocity", ScriptValue::Number(static_cast<double>(currentVelocity)));
				return res.ToValue();
			}
			return ScriptValue::Number(static_cast<double>(output));
		}

		ScriptValue MathEaseInImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			double t = std::clamp(ReadNumber(args, count, 0, 0.0), 0.0, 1.0);
			return ScriptValue::Number(t * t);
		}

		ScriptValue MathEaseOutImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			double t = std::clamp(ReadNumber(args, count, 0, 0.0), 0.0, 1.0);
			return ScriptValue::Number(t * (2.0 - t));
		}

		ScriptValue MathEaseInOutImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			double t = std::clamp(ReadNumber(args, count, 0, 0.0), 0.0, 1.0);
			return ScriptValue::Number(t < 0.5 ? 2.0 * t * t : -1.0 + (4.0 - 2.0 * t) * t);
		}

		ScriptValue MathBounceOutImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			float t = static_cast<float>(std::clamp(ReadNumber(args, count, 0, 0.0), 0.0, 1.0));
			if (t < (1.0f / 2.75f))
				return ScriptValue::Number(7.5625 * t * t);
			if (t < (2.0f / 2.75f))
			{
				t -= (1.5f / 2.75f);
				return ScriptValue::Number(7.5625 * t * t + 0.75);
			}
			if (t < (2.5f / 2.75f))
			{
				t -= (2.25f / 2.75f);
				return ScriptValue::Number(7.5625 * t * t + 0.9375);
			}
			t -= (2.625f / 2.75f);
			return ScriptValue::Number(7.5625 * t * t + 0.984375);
		}


const ScriptServiceBinding* GameplayServiceBindings(std::size_t* count)
	{
		static const ScriptServiceParam inputActionPlayer[] = {
			{ "action", "string", ScriptServiceArgType::String, true, "Registered action name." },
			{ "player", "integer", ScriptServiceArgType::Number, false, "Player slot; 0 is the primary player." },
		};
		static const ScriptServiceParam inputContextName[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "Context name as written under contexts: in the input map." },
		};
		static const ScriptServiceParam inputRumbleParams[] = {
			{ "left", "number", ScriptServiceArgType::Number, true, "Left motor vibration [0, 1]." },
			{ "right", "number", ScriptServiceArgType::Number, true, "Right motor vibration [0, 1]." },
			{ "seconds", "number", ScriptServiceArgType::Number, false, "Duration in seconds (0 = persistent)." },
			{ "player", "integer", ScriptServiceArgType::Number, false, "Player slot index, default 0." },
		};
		static const ScriptServiceParam inputAxis[] = {
			{ "axis", "string", ScriptServiceArgType::String, true, "Registered axis name." },
			{ "player", "integer", ScriptServiceArgType::Number, false, "Player slot; 0 is the primary player." },
		};
				static const ScriptServiceParam inputKeyParam[] = {
			{ "key", "string|number", ScriptServiceArgType::String | ScriptServiceArgType::Number, true, "Key name ('Space', 'F', 'A', 'D') or integer keycode." },
		};
		static const ScriptServiceParam inputMouseButtonParam[] = {
			{ "button", "integer", ScriptServiceArgType::Number, true, "Mouse button: 0 = left, 1 = right, 2 = middle." },
		};
		static const ScriptServiceParam inputSetCursorParam[] = {
			{ "enabled", "boolean", ScriptServiceArgType::Boolean, true, "true = visible / locked, false = hidden / unlocked." },
		};
		static const ScriptServiceMethod inputMethods[] = {
			{ "Down", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputDownImpl(args, count);
			}, inputActionPlayer, 2, 2, "boolean",
				"Whether any binding for the action is held; unknown actions and out-of-range players return false." },
			{ "Pressed", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputPressedImpl(args, count);
			}, inputActionPlayer, 2, 2, "boolean",
				"Whether the action went down this frame; requires the host's end-of-frame update." },
			{ "Released", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputReleasedImpl(args, count);
			}, inputActionPlayer, 2, 2, "boolean",
				"Whether the action went up this frame; requires the host's end-of-frame update." },
			{ "Axis", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputAxisImpl(args, count);
			}, inputAxis, 2, 2, "number",
				"Axis value in [-1, 1]; unknown axes and out-of-range players return 0." },
			{ "PlayerCount", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputPlayerCountImpl(args, count);
			}, nullptr, 0, 0, "integer",
				"Number of configured player slots." },
			{ "Scroll", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputScrollImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Vertical wheel delta for this frame; 0 when there is no wheel input." },
			{ "Rumble", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputRumbleImpl(args, count);
			}, inputRumbleParams, 4, 4, "boolean",
				"Trigger gamepad vibration (rumble) for player slot; returns true on success." },
			{ "PushContext", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputPushContextImpl(args, count);
			}, inputContextName, 1, 1, "boolean",
				"Activate a mapping context by name; idempotent, returns false when the name is unknown." },
			{ "PopContext", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputPopContextImpl(args, count);
			}, inputContextName, 1, 1, "boolean",
				"Deactivate a mapping context by name; returns false when it is not active." },
			{ "HasContext", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputHasContextImpl(args, count);
			}, inputContextName, 1, 1, "boolean",
				"Whether a mapping context is currently active." },
			{ "IsKeyPressed", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputIsKeyPressedImpl(args, count);
			}, inputKeyParam, 1, 1, "boolean",
				"Direct hardware key poll (key name like 'Space', 'F' or keycode number). Returns true while key is held." },
			{ "MouseDelta", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMouseDeltaImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Mouse movement since the previous frame (scene input snapshot)." },
			{ "MouseButton", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMouseButtonImpl(args, count);
			}, inputMouseButtonParam, 1, 1, "boolean",
				"Whether a mouse button is held: 0 = left, 1 = right, 2 = middle, 3/4 = extra; unknown buttons return false." },
			{ "MousePosition", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMousePositionImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Pointer position in window client pixels (same snapshot as MouseDelta)." },
			{ "SetCursorVisible", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputSetCursorVisibleImpl(args, count);
			}, inputSetCursorParam, 1, 1, "boolean",
				"Show or hide the system cursor; ignored while the cursor is locked." },
			{ "CursorVisible", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputCursorVisibleImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Whether the system cursor is currently visible." },
			{ "SetCursorLocked", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputSetCursorLockedImpl(args, count);
			}, inputSetCursorParam, 1, 1, "boolean",
				"Lock and hide the cursor for mouse-look (raw motion). Unlocking restores the previous visibility." },
			{ "CursorLocked", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputCursorLockedImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Whether the cursor is locked for mouse-look." },
			{ "Quit", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppQuitImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Request the application to close gracefully; returns true if the close request was issued." },
			{ "ViewportSize", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputViewportSizeImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Current active viewport or client size in physical pixels." },
			{ "WindowSize", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputWindowSizeImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Current physical window client size in pixels." },
			{ "ContentScale", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputContentScaleImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Window content DPI scale." },
			{ "IsKeyJustPressed", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputIsKeyJustPressedImpl(args, count);
			}, inputKeyParam, 1, 1, "boolean",
				"Whether the key was just pressed down this frame (rising-edge trigger; avoids repeat firing)." },
			{ "IsKeyJustReleased", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputIsKeyJustReleasedImpl(args, count);
			}, inputKeyParam, 1, 1, "boolean",
				"Whether the key was just released this frame (falling-edge trigger)." },
			{ "UiMousePosition", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputUiMousePositionImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Pointer position in WUI design coordinates (MousePosition / UiScale); perfectly aligns with ui.* and .wui." },
			{ "UiViewportSize", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputUiViewportSizeImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Active viewport size in WUI design coordinates (ViewportSize / UiScale)." },
			{ "UiScale", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputUiScaleImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Current WUI design scale factor (1.30 * dpi / 96)." },
			{ "MouseButtonJustPressed", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMouseButtonJustPressedImpl(args, count);
			}, inputMouseButtonParam, 1, 1, "boolean",
				"Whether a mouse button was just pressed this frame (rising-edge trigger): 0 = left, 1 = right, 2 = middle." },
			{ "IsMouseButtonPressed", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMouseButtonImpl(args, count);
			}, inputMouseButtonParam, 1, 1, "boolean",
				"Alias for MouseButton." },
			{ "MouseButtonJustReleased", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMouseButtonJustReleasedImpl(args, count);
			}, inputMouseButtonParam, 1, 1, "boolean",
				"Whether a mouse button was just released this frame (falling-edge trigger): 0 = left, 1 = right, 2 = middle." },
			{ "IsMouseButtonJustPressed", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMouseButtonJustPressedImpl(args, count);
			}, inputMouseButtonParam, 1, 1, "boolean",
				"Alias for MouseButtonJustPressed." },
			{ "IsMouseButtonJustReleased", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputMouseButtonJustReleasedImpl(args, count);
			}, inputMouseButtonParam, 1, 1, "boolean",
				"Alias for MouseButtonJustReleased." },
			{ "ViewportPointer", InputViewportPointerImpl, nullptr, 0, 0, "table",
				"Viewport-local pointer in physical pixels {x,y,width,height,active}. Use with Camera.ScreenPointToRay. Inactive outside the game view or during UI capture." },
		};

		static const ScriptServiceParam timeScaleParam[] = {
			{ "scale", "number", ScriptServiceArgType::Number, true, "Time scale multiplier [0, 100]." },
		};
		static const ScriptServiceParam timeHitStopParams[] = {
			{ "durationSeconds", "number", ScriptServiceArgType::Number, true, "Real-time freeze duration in seconds (e.g. 0.06)." },
			{ "slowScale", "number", ScriptServiceArgType::Number, false, "Temporary time scale during hit-stop (default 0.05)." },
		};
		static const ScriptServiceMethod timeMethods[] = {
			{ "Elapsed", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeElapsedImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Seconds elapsed in the running session; frozen while the session is paused." },
			{ "Delta", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeDeltaImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Variable-frame delta in seconds, already scaled by TimeScale." },
			{ "FixedDelta", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeFixedDeltaImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Fixed simulation step in seconds; never scaled by TimeScale." },
			{ "FrameCount", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeFrameCountImpl(args, count);
			}, nullptr, 0, 0, "integer",
				"Number of variable frames advanced so far." },
			{ "FixedStepCount", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeFixedStepCountImpl(args, count);
			}, nullptr, 0, 0, "integer",
				"Number of fixed simulation steps advanced so far." },
			{ "TimeScale", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeScaleImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Current time scale applied to Delta; 1 = real time." },
			{ "SetTimeScale", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeSetTimeScaleImpl(args, count);
			}, timeScaleParam, 1, 1, "boolean",
				"Set the active scene time scale multiplier (1.0 = normal, 0.0 = paused)." },
			{ "HitStop", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return TimeHitStopImpl(args, count);
			}, timeHitStopParams, 2, 2, "boolean",
				"Trigger a brief combat hit-stop / frame freeze for durationSeconds (unscaled real time) and automatically restore TimeScale." },
		};

		static const ScriptServiceParam levelRequest[] = {
			{ "id", "string", ScriptServiceArgType::String, true, "Level id from the level list." },
			{ "additive", "boolean", ScriptServiceArgType::Boolean, false, "Push the level on top of the current stack instead of replacing it." },
		};
		static const ScriptServiceParam levelActiveMask[] = {
			{ "mask", "number", ScriptServiceArgType::Number, true, "Bitwise active layer mask." },
		};
		static const ScriptServiceParam levelSetLayer[] = {
			{ "layer", "number|string", static_cast<ScriptServiceArgType>(static_cast<uint32_t>(ScriptServiceArgType::Number) | static_cast<uint32_t>(ScriptServiceArgType::String)), true, "Layer mask number or layer name string." },
			{ "active", "boolean", ScriptServiceArgType::Boolean, true, "Whether the layer should be active." },
		};
		static const ScriptServiceParam levelIsLayer[] = {
			{ "layer", "number|string", static_cast<ScriptServiceArgType>(static_cast<uint32_t>(ScriptServiceArgType::Number) | static_cast<uint32_t>(ScriptServiceArgType::String)), true, "Layer mask number or layer name string." },
		};
		static const ScriptServiceParam levelUnload[] = {
			{ "id", "string", ScriptServiceArgType::String, true, "Active level id to unload." },
		};
		static const ScriptServiceMethod levelMethods[] = {
			{ "Request", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelRequestImpl(args, count);
			}, levelRequest, 2, 2, "boolean",
				"Request a level load; the next host frame pumps it. Unknown ids return false and set LastError." },
			{ "IsLoading", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelIsLoadingImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Whether a level request is being processed." },
			{ "State", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelStateImpl(args, count);
			}, nullptr, 0, 0, "string",
				"Current load state: Idle/Reading/Deserializing/Activating/Failed." },
			{ "LastError", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelLastErrorImpl(args, count);
			}, nullptr, 0, 0, "string",
				"Last level-load error; empty when the last request succeeded." },
			{ "Primary", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelPrimaryImpl(args, count);
			}, nullptr, 0, 0, "string",
				"Id of the primary (index 0) active level; empty when nothing is active." },
			{ "ActiveLevels", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelActiveLevelsImpl(args, count);
			}, nullptr, 0, 0, "string[]",
				"Active level ids, primary level first." },
			{ "Unload", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelUnloadImpl(args, count);
			}, levelUnload, 1, 1, "",
				"Unload one active level; unknown ids are a no-op." },
			{ "UnloadAll", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelUnloadAllImpl(args, count);
			}, nullptr, 0, 0, "",
				"Unload every active level." },
			{ "Entries", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelEntriesImpl(args, count);
			}, nullptr, 0, 0, "table",
				"Discovered level packages as {Id, Name, Path} tables \u2014 one entry per folder under assets/levels/." },
			{ "GetDataLayers", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelGetDataLayersImpl(args, count);
			}, nullptr, 0, 0, "table",
				"List of data layers {Mask, Name, DefaultActive} declared in the active level manifest." },
			{ "GetActiveDataLayers", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelGetActiveDataLayersImpl(args, count);
			}, nullptr, 0, 0, "number",
				"Active data layer mask of the current scene." },
			{ "SetActiveDataLayers", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelSetActiveDataLayersImpl(args, count);
			}, levelActiveMask, 1, 1, "",
				"Set the active data layer mask of the current scene." },
			{ "SetDataLayerActive", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelSetDataLayerActiveImpl(args, count);
			}, levelSetLayer, 2, 2, "boolean",
				"Toggle a data layer on or off by mask number or name." },
			{ "IsDataLayerActive", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return LevelIsDataLayerActiveImpl(args, count);
			}, levelIsLayer, 1, 1, "boolean",
				"Check if a data layer is currently active by mask number or name." },
			{ "Quit", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppQuitImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Request the application to close gracefully; returns true if the close request was issued." },
		};

		static const ScriptServiceParam saveSlot[] = {
			{ "slot", "integer", ScriptServiceArgType::Number, true, "Save slot index." },
		};
		static const ScriptServiceParam saveSlotLevel[] = {
			{ "slot", "integer", ScriptServiceArgType::Number, true, "Save slot index." },
			{ "levelId", "string", ScriptServiceArgType::String, false, "Level id written into the save header; defaults to Level.Primary()." },
		};
		static const ScriptServiceParam saveGlobal[] = {
			{ "key", "string", ScriptServiceArgType::String, true, "Global value key." },
			{ "value", "number|boolean|string", ScriptServiceArgType::Number | ScriptServiceArgType::Boolean | ScriptServiceArgType::String, true, "Typed global value." },
		};
		static const ScriptServiceParam saveKey[] = {
			{ "key", "string", ScriptServiceArgType::String, true, "Global value key." },
		};
		static const ScriptServiceMethod saveMethods[] = {
			{ "Save", [](const ScriptValue* args, std::size_t count)
				{
					return SaveToSlot(GameplayServiceBindings(nullptr)[2].Methods[0], args, count);
				},
				saveSlotLevel, 2, 2, "boolean",
				"Write a save slot; the level id defaults to the current primary level. Failure returns false and sets LastError." },
			{ "Load", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return SaveLoadImpl(args, count);
			}, saveSlot, 1, 1, "boolean",
				"Load a save slot into the active scene. Failure returns false and sets LastError." },
			{ "Delete", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return SaveDeleteImpl(args, count);
			}, saveSlot, 1, 1, "boolean", "Delete one save slot." },
			{ "List", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return SaveListImpl(args, count);
			}, nullptr, 0, 0, "table",
				"Existing save slots as {slot, level_id, version, timestamp, valid, error} tables." },
			{ "SetGlobal", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return SaveSetGlobalImpl(args, count);
			}, saveGlobal, 2, 2, "boolean",
				"Store a typed global value; the type is preserved across save/load." },
			{ "GetGlobal", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return SaveGetGlobalImpl(args, count);
			}, saveKey, 1, 1, "number|boolean|string|nil",
				"Read a stored global value; missing keys return nil." },
			{ "LastError", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return SaveLastErrorImpl(args, count);
			}, nullptr, 0, 0, "string",
				"Last save/load error; empty when the last operation succeeded." },
		};
		static const ScriptServiceParam mathLerpParams[] = {
			{ "a", "number", ScriptServiceArgType::Number, true, "Start value." },
			{ "b", "number", ScriptServiceArgType::Number, true, "End value." },
			{ "t", "number", ScriptServiceArgType::Number, true, "Alpha factor [0, 1]." },
		};
		static const ScriptServiceParam mathClampParams[] = {
			{ "v", "number", ScriptServiceArgType::Number, true, "Input value." },
			{ "min", "number", ScriptServiceArgType::Number, true, "Minimum limit." },
			{ "max", "number", ScriptServiceArgType::Number, true, "Maximum limit." },
		};
		static const ScriptServiceParam mathApproachParams[] = {
			{ "current", "number", ScriptServiceArgType::Number, true, "Current value." },
			{ "target", "number", ScriptServiceArgType::Number, true, "Target value." },
			{ "maxDelta", "number", ScriptServiceArgType::Number, true, "Maximum step delta." },
		};
		static const ScriptServiceParam mathSmoothDampParams[] = {
			{ "current", "number", ScriptServiceArgType::Number, true, "Current position/value." },
			{ "target", "number", ScriptServiceArgType::Number, true, "Target position/value." },
			{ "currentVelocity", "number", ScriptServiceArgType::Number, true, "Current velocity (rate of change)." },
			{ "smoothTime", "number", ScriptServiceArgType::Number, true, "Approximate time to reach target." },
			{ "maxSpeed", "number", ScriptServiceArgType::Number, false, "Optionally clamp maximum speed." },
			{ "dt", "number", ScriptServiceArgType::Number, false, "Delta time in seconds (default ~0.0166s)." },
		};
		static const ScriptServiceParam mathTParam[] = {
			{ "t", "number", ScriptServiceArgType::Number, true, "Normalized progress [0, 1]." },
		};

		static const ScriptServiceMethod mathMethods[] = {
			{ "Lerp", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathLerpImpl(args, count); }, mathLerpParams, 3, 3, "number", "Linear interpolation between a and b by t." },
			{ "Clamp", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathClampImpl(args, count); }, mathClampParams, 3, 3, "number", "Clamp value between min and max." },
			{ "Approach", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathApproachImpl(args, count); }, mathApproachParams, 3, 3, "number", "Step current towards target by maxDelta without overshooting." },
			{ "SmoothDamp", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathSmoothDampImpl(args, count); }, mathSmoothDampParams, 6, 6, "table", "Critically damped spring-damper interpolation; returns {value, velocity} table." },
			{ "EaseIn", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathEaseInImpl(args, count); }, mathTParam, 1, 1, "number", "Quadratic Ease-In curve." },
			{ "EaseOut", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathEaseOutImpl(args, count); }, mathTParam, 1, 1, "number", "Quadratic Ease-Out curve." },
			{ "EaseInOut", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathEaseInOutImpl(args, count); }, mathTParam, 1, 1, "number", "Quadratic Ease-In-Out curve." },
			{ "BounceOut", [](const ScriptValue* args, std::size_t count) -> ScriptValue { return MathBounceOutImpl(args, count); }, mathTParam, 1, 1, "number", "Elastic bounce-out easing curve." },
		};

		static const ScriptServiceMethod appMethods[] = {
			{ "Quit", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppQuitImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Request the application to close gracefully; returns true if the close request was issued." },
			{ "Close", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppQuitImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Alias of App.Quit(); requests the application to close gracefully." },
			{ "ViewportSize", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputViewportSizeImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Current active viewport or client size in physical pixels." },
			{ "WindowSize", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return InputWindowSizeImpl(args, count);
			}, nullptr, 0, 0, "vec2",
				"Current physical window client size in pixels." },
			{ "IsEditor", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppIsEditorImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Whether the current process is running inside the editor host." },
			{ "IsRuntime", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppIsRuntimeImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Whether the current process is running in standalone development runtime mode." },
			{ "IsPackaged", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppIsPackagedImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Whether the current process is running as a packaged standalone game release." },
			{ "HostMode", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AppHostModeImpl(args, count);
			}, nullptr, 0, 0, "string",
				"Current engine host environment mode string ('Editor', 'Runtime', 'Packaged', 'Headless', 'Tool')." },
		};
		static const ScriptServiceBinding services[] = {
			{ "Input", "Read-only input service table; no raw key/device feed is exposed to scripts.", inputMethods, sizeof(inputMethods) / sizeof(inputMethods[0]) },
			{ "Level", "Read-only level/flow service table; scene handles and host callbacks are not exposed.", levelMethods, sizeof(levelMethods) / sizeof(levelMethods[0]) },
			{ "Save", "Read-only save service table; migrations, traits and paths are not exposed.", saveMethods, sizeof(saveMethods) / sizeof(saveMethods[0]) },
			{ "Time", "Read-only frame-time service table; advancement stays engine-side and scripts cannot write it.", timeMethods, sizeof(timeMethods) / sizeof(timeMethods[0]) },
			{ "App", "Application lifecycle service table; manages graceful shutdown and process lifecycle.", appMethods, sizeof(appMethods) / sizeof(appMethods[0]) },
			{ "Math", "Game math and tween interpolation service for smooth animations, easing, and damping.", mathMethods, sizeof(mathMethods) / sizeof(mathMethods[0]) },
		};
		if (count)
			*count = sizeof(services) / sizeof(services[0]);
		return services;
	}
}
