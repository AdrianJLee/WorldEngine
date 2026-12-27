#include "wldpch.h"

#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiFrameState.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/Script/Bindings/BindUI.h"
#include "World/Core/Application.h"

#include "World/Renderer/Renderer.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Bindings/BindCamera.h"
#include "World/Scene/Scene.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{

		struct UiScopeFrame
		{
			Wui::WuiContext* Context = nullptr;
			std::string IdPrefix;
		};

		std::vector<UiScopeFrame>& UiScopeStack()
		{
			static std::vector<UiScopeFrame> stack;
			return stack;
		}

		const UiScopeFrame& CurrentUiScope()
		{
			const auto& stack = UiScopeStack();
			if (stack.empty())
				throw std::logic_error("ui.* can only be called during the UI phase (ScriptEngine::DrawScriptUi)");
			return stack.back();
		}

		Wui::WuiContext& CurrentUiContext()
		{
			return *CurrentUiScope().Context;
		}

		Wui::WuiId HashUiId(const std::string& id)
		{
			const std::string key = CurrentUiScope().IdPrefix + "/" + id;
			return Wui::HashId(key.c_str());
		}

		std::unordered_map<Wui::WuiId, float>& UiScrollOffsets()
		{
			static std::unordered_map<Wui::WuiId, float> offsets;
			return offsets;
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

		bool TryParseHexColor(const std::string& text, Wui::WuiColor& out)
		{
			std::string hex = text;
			if (!hex.empty() && hex.front() == '#') hex.erase(0, 1);
			if (hex.size() == 6 || hex.size() == 8)
			{
				unsigned int r = 0, g = 0, b = 0, a = 255;
				if (std::sscanf(hex.substr(0, 2).c_str(), "%x", &r) == 1 &&
				    std::sscanf(hex.substr(2, 2).c_str(), "%x", &g) == 1 &&
				    std::sscanf(hex.substr(4, 2).c_str(), "%x", &b) == 1)
				{
					if (hex.size() == 8) std::sscanf(hex.substr(6, 2).c_str(), "%x", &a);
					out = Wui::WuiColor {
						static_cast<float>(r) / 255.0f,
						static_cast<float>(g) / 255.0f,
						static_cast<float>(b) / 255.0f,
						static_cast<float>(a) / 255.0f
					};
					return true;
				}
			}
			return false;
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
					", got " + args[index].TypeName());
			return args[index];
		}

		double RequireNumber(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const ScriptValue& value = RequireArg(table, method, args, argCount, index);
			double number = 0.0;
			if (!value.AsNumber(&number) || !std::isfinite(number))
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be a finite number");
			return number;
		}

		double OptionalNumber(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index, double fallback)
		{
			if (index >= argCount || args[index].IsNil())
				return fallback;
			return RequireNumber(table, method, args, argCount, index);
		}

		int64_t RequireInteger(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const ScriptValue& value = RequireArg(table, method, args, argCount, index);
			double number = 0.0;
			constexpr double kInt64Min = -9223372036854775808.0; // -2^63
			constexpr double kInt64MaxExclusive = 9223372036854775808.0; // 2^63
			if (!value.AsNumber(&number) || !std::isfinite(number) || number != std::floor(number) ||
				number < kInt64Min || number >= kInt64MaxExclusive)
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be an integer");
			return static_cast<int64_t>(number);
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

		std::string RequireId(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const std::string id = RequireString(table, method, args, argCount, index);
			if (id.empty())
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be a non-empty string");
			return id;
		}

		Wui::WuiRect RequireRect(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t first)
		{
			const Wui::WuiRect local {
				static_cast<float>(RequireNumber(table, method, args, argCount, first + 0)),
				static_cast<float>(RequireNumber(table, method, args, argCount, first + 1)),
				static_cast<float>(RequireNumber(table, method, args, argCount, first + 2)),
				static_cast<float>(RequireNumber(table, method, args, argCount, first + 3)),
			};
			const glm::vec2 offset = CurrentUiContext().ScriptUiOrigin();
			return { local.X + offset.x, local.Y + offset.y, local.W, local.H };
		}

		std::vector<std::string> ReadStringArray(const std::string& table, const ScriptServiceMethod& method,
			const ScriptValue* args, std::size_t argCount, std::size_t index)
		{
			const ScriptValue& value = RequireArg(table, method, args, argCount, index);
			ScriptTableRef items;
			if (!value.AsTable(&items) || !items.IsValid())
				throw std::logic_error(MethodSignature(table, method) + ": argument " + std::to_string(index + 1) +
					" ('" + method.Params[index].Name + "') must be an array of strings");
			const std::vector<ScriptValue> values = items.GetArray();
			std::vector<std::string> result;
			result.reserve(values.size());
			for (std::size_t i = 0; i < values.size(); ++i)
			{
				std::string text;
				if (!values[i].AsString(&text))
					throw std::logic_error(MethodSignature(table, method) + ": " + method.Params[index].Name + "[" +
						std::to_string(i + 1) + "] must be a string, got " + values[i].TypeName());
				result.push_back(std::move(text));
			}
			return result;
		}

		int64_t ClampSelection(int64_t selected, std::size_t itemCount)
		{
			if (itemCount == 0)
				return 0;
			return std::clamp<int64_t>(selected, 1, static_cast<int64_t>(itemCount));
		}


		struct UiTextureEntry
		{
			uint64_t Id = 0;
			uint32_t Generation = 0;
		};

		std::unordered_map<std::string, UiTextureEntry>& UiTextureCache()
		{
			static std::unordered_map<std::string, UiTextureEntry> cache;
			return cache;
		}

		uint64_t ResolveUiTexture(const std::string& path)
		{
			if (!Renderer::GetDevice())
				throw std::logic_error("ui.image requires an initialized renderer device; "
					"the UI phase cannot create textures in a headless process");

			Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
			UiTextureEntry& entry = UiTextureCache()[path];
			if (entry.Generation != registry.Generation())
				entry.Id = 0;
			if (entry.Id == 0)
			{
				const Rhi::Handle<Rhi::Texture> texture =
					TextureLibrary::Get().Get(path, /*srgb*/ true);
				if (!texture)
					throw std::logic_error("ui.image could not create a texture for '" + path + "'");
				entry.Id = registry.Register(texture);
				entry.Generation = registry.Generation();
			}
			return entry.Id;
		}


		ScriptValue UiPanelImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[0];
			CheckArgumentCount("ui", method, count, 5);
			const std::string title = RequireString("ui", method, args, count, 4);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 0);
			Wui::Panel(CurrentUiContext(), rect, title, Wui::WuiDefaultTheme());
			return ScriptValue::Nil();
		}

		ScriptValue UiTextImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[1];
			CheckArgumentCount("ui", method, count, 3);
			const glm::vec2 position {
				static_cast<float>(RequireNumber("ui", method, args, count, 0)),
				static_cast<float>(RequireNumber("ui", method, args, count, 1)),
			};
			const std::string text = RequireString("ui", method, args, count, 2);
			const float fontSize = static_cast<float>(OptionalNumber("ui", method, args, count, 3, 15.0));
			Wui::WuiColor textColor = Wui::WuiDefaultTheme().Text;
			if (count >= 5 && args[4].IsString())
			{
				std::string colorHex;
				args[4].AsString(&colorHex);
				TryParseHexColor(colorHex, textColor);
			}
			Wui::Label(CurrentUiContext(), position + CurrentUiContext().ScriptUiOrigin(), text, textColor, fontSize);
			if (!CurrentUiContext().Commands().empty() && CurrentUiContext().Commands().back().Kind == Wui::WuiDrawKind::Text)
			{
				auto& cmd = CurrentUiContext().Commands().back();
				cmd.Family = Wui::WuiFontFamily::Game;
				cmd.TextShadowOffset = { 1.0f, 1.0f };
				cmd.TextShadowColor = { 0.0f, 0.0f, 0.0f, 0.50f * textColor.A };
			}
			return ScriptValue::Nil();
		}

		ScriptValue UiButtonImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 5)
				throw std::logic_error("ui.button expects at least (label, x, y, w, h) or (id, x, y, w, h, label)");

			std::string id;
			Wui::WuiRect rect{};
			std::string label;
			const ScriptValue* optionsTable = nullptr;

			// The six-argument form uses a stable id followed by a visible label.
			// Only a missing label or an options table selects the shorthand.
			if ((count == 5 || args[5].IsTable()) && args[0].IsString() &&
				args[1].IsNumber() && args[2].IsNumber() && args[3].IsNumber() && args[4].IsNumber())
			{
				args[0].AsString(&label);
				double x = 0, y = 0, w = 100, h = 30;
				args[1].AsNumber(&x);
				args[2].AsNumber(&y);
				args[3].AsNumber(&w);
				args[4].AsNumber(&h);
				const glm::vec2 uiOrigin = CurrentUiContext().ScriptUiOrigin();
				rect = { static_cast<float>(x) + uiOrigin.x, static_cast<float>(y) + uiOrigin.y, static_cast<float>(w), static_cast<float>(h) };
				id = label + "@" + std::to_string(static_cast<int>(rect.X)) + "," + std::to_string(static_cast<int>(rect.Y));
				if (count >= 6 && args[5].IsTable())
				{
					optionsTable = &args[5];
				}
			}
			else
			{
				args[0].AsString(&id);
				double x = 0, y = 0, w = 100, h = 30;
				if (count >= 2 && args[1].IsNumber()) args[1].AsNumber(&x);
				if (count >= 3 && args[2].IsNumber()) args[2].AsNumber(&y);
				if (count >= 4 && args[3].IsNumber()) args[3].AsNumber(&w);
				if (count >= 5 && args[4].IsNumber()) args[4].AsNumber(&h);
				const glm::vec2 uiOrigin = CurrentUiContext().ScriptUiOrigin();
				rect = { static_cast<float>(x) + uiOrigin.x, static_cast<float>(y) + uiOrigin.y, static_cast<float>(w), static_cast<float>(h) };
				if (count >= 6 && args[5].IsString()) args[5].AsString(&label);
				if (count >= 7 && args[6].IsTable()) optionsTable = &args[6];
			}

			auto& ctx = CurrentUiContext();
			const Wui::WuiId widgetId = HashUiId(id);
			const bool hovered = ctx.IsHovered(rect);
			const bool clicked = hovered && ctx.Input().MouseClicked[0];
			const bool pressed = hovered && ctx.Input().MouseDown[0];

			ScriptTableRef optTable;
			if (optionsTable && optionsTable->AsTable(&optTable) && optTable.IsValid())
			{
				Wui::WuiColor bgCol{ 0.18f, 0.22f, 0.28f, 0.95f };
				Wui::WuiColor hoverCol{ 0.25f, 0.35f, 0.50f, 1.0f };
				Wui::WuiColor pressCol{ 0.12f, 0.18f, 0.25f, 1.0f };
				Wui::WuiColor textCol{ 1.0f, 1.0f, 1.0f, 1.0f };
				Wui::WuiColor borderCol{ 0.35f, 0.45f, 0.60f, 0.8f };
				float radius = 4.0f;
				float borderThick = 1.0f;
				float fontSize = 13.0f;

				auto readStr = [&](const char* f1, const char* f2 = nullptr, const char* f3 = nullptr) -> std::string {
					ScriptValue v = optTable.GetField(f1);
					std::string res;
					if (v.AsString(&res)) return res;
					if (f2) { v = optTable.GetField(f2); if (v.AsString(&res)) return res; }
					if (f3) { v = optTable.GetField(f3); if (v.AsString(&res)) return res; }
					return "";
				};
				auto readNum = [&](const char* f1, const char* f2 = nullptr) -> double {
					ScriptValue v = optTable.GetField(f1);
					double res = 0;
					if (v.AsNumber(&res)) return res;
					if (f2) { v = optTable.GetField(f2); if (v.AsNumber(&res)) return res; }
					return -1e9;
				};

				std::string bgStr = readStr("bgColor", "bg_color", "color");
				if (!bgStr.empty()) TryParseHexColor(bgStr, bgCol);

				std::string hoverStr = readStr("hoverColor", "hover_color");
				if (!hoverStr.empty()) TryParseHexColor(hoverStr, hoverCol);
				else hoverCol = { std::min(1.0f, bgCol.R * 1.25f), std::min(1.0f, bgCol.G * 1.25f), std::min(1.0f, bgCol.B * 1.25f), 1.0f };

				std::string pressStr = readStr("pressColor", "press_color");
				if (!pressStr.empty()) TryParseHexColor(pressStr, pressCol);
				else pressCol = { bgCol.R * 0.8f, bgCol.G * 0.8f, bgCol.B * 0.8f, 1.0f };

				std::string textStr = readStr("textColor", "text_color");
				if (!textStr.empty()) TryParseHexColor(textStr, textCol);

				std::string borderStr = readStr("borderColor", "border_color");
				if (!borderStr.empty()) TryParseHexColor(borderStr, borderCol);

				double r = readNum("borderRadius", "radius");
				if (r > -1e8) radius = static_cast<float>(r);
				double bw = readNum("borderWidth", "border_width");
				if (bw > -1e8) borderThick = static_cast<float>(bw);
				double fs = readNum("fontSize", "font_size");
				if (fs > -1e8) fontSize = static_cast<float>(fs);

				const Wui::WuiColor currentBg = pressed ? pressCol : (hovered ? hoverCol : bgCol);
				auto& cmds = ctx.Commands();
				Wui::WuiDrawCommand bgCmd { Wui::WuiDrawKind::Rect, rect, currentBg, radius };
				bgCmd.BevelStrength = pressed ? 0.20f : (hovered ? 0.65f : 0.55f);
				bgCmd.ShadowSize = pressed ? 2.0f : (hovered ? 6.0f : 5.0f);
				bgCmd.ShadowOffset = { 0.0f, pressed ? 1.0f : 2.0f };
				bgCmd.ShadowColor = { 0.0f, 0.0f, 0.0f, 0.40f };
				cmds.push_back(std::move(bgCmd));
				if (borderThick > 0.0f)
				{
					cmds.push_back({ Wui::WuiDrawKind::RectOutline, rect, borderCol, radius, borderThick });
				}
				const float measuredTextWidth = Wui::MeasureTextWithHook(label, fontSize, Wui::WuiFontFamily::Game, true);
				const float textX = std::max(rect.X + 4.0f, rect.X + (rect.W - measuredTextWidth) * 0.5f);
				const float textY = rect.Y + (rect.H - fontSize) * 0.5f + (pressed ? 1.0f : 0.0f);
				Wui::WuiDrawCommand textCmd { Wui::WuiDrawKind::Text, { textX, textY, 0, 0 }, textCol, 0, 1.0f, label, fontSize, true };
				textCmd.Family = Wui::WuiFontFamily::Game;
				textCmd.TextShadowOffset = { 1.0f, 1.0f };
				textCmd.TextShadowColor = { 0.0f, 0.0f, 0.0f, 0.50f * textCol.A };
				cmds.push_back(std::move(textCmd));
				return ScriptValue::Boolean(clicked);
			}

			const bool res = Wui::Button(ctx, widgetId, rect, label, Wui::WuiDefaultTheme());
			return ScriptValue::Boolean(res);
		}

		ScriptValue UiCheckboxImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[3];
			CheckArgumentCount("ui", method, count, 7);
			const std::string id = RequireId("ui", method, args, count, 0);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 1);
			const std::string label = RequireString("ui", method, args, count, 5);
			bool value = RequireBool("ui", method, args, count, 6);
			Wui::Checkbox(CurrentUiContext(), HashUiId(id), rect, label, value, Wui::WuiDefaultTheme());
			return ScriptValue::Boolean(value);
		}

		ScriptValue UiSliderImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[4];
			CheckArgumentCount("ui", method, count, 8);
			const std::string id = RequireId("ui", method, args, count, 0);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 1);
			float value = static_cast<float>(RequireNumber("ui", method, args, count, 5));
			const float min = static_cast<float>(RequireNumber("ui", method, args, count, 6));
			const float max = static_cast<float>(RequireNumber("ui", method, args, count, 7));
			Wui::SliderFloat(CurrentUiContext(), HashUiId(id), rect, value, min, max, Wui::WuiDefaultTheme());
			return ScriptValue::Number(static_cast<double>(value));
		}

		ScriptValue UiImageImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[5];
			CheckArgumentCount("ui", method, count, 5);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 0);
			const std::string path = RequireString("ui", method, args, count, 4);
			const Wui::WuiRect uv {
				static_cast<float>(OptionalNumber("ui", method, args, count, 5, 0.0)),
				static_cast<float>(OptionalNumber("ui", method, args, count, 6, 0.0)),
				static_cast<float>(OptionalNumber("ui", method, args, count, 7, 1.0)),
				static_cast<float>(OptionalNumber("ui", method, args, count, 8, 1.0)),
			};
			Wui::Image(CurrentUiContext(), rect, ResolveUiTexture(path), uv, Wui::WuiDefaultTheme());
			return ScriptValue::Nil();
		}

		ScriptValue UiListImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[6];
			CheckArgumentCount("ui", method, count, 8);
			const std::string id = RequireId("ui", method, args, count, 0);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 1);
			const std::vector<std::string> labels = ReadStringArray("ui", method, args, count, 5);
			const double rowHeight = RequireNumber("ui", method, args, count, 6);
			if (rowHeight <= 0.0)
				throw std::logic_error(MethodSignature("ui", method) +
					": argument 7 ('rowHeight') must be greater than zero");
			const int64_t selected = RequireInteger("ui", method, args, count, 7);
			if (labels.empty())
				return ScriptValue::Nil();

			const int64_t clamped = ClampSelection(selected, labels.size());
			const Wui::WuiId widgetId = HashUiId(id);
			std::vector<Wui::ListViewItem> items;
			items.reserve(labels.size());
			for (std::size_t i = 0; i < labels.size(); ++i)
			{
				Wui::ListViewItem item;
				item.Id = HashUiId(id + "#" + std::to_string(i + 1));
				item.Label = labels[i];
				item.Selected = static_cast<int64_t>(i + 1) == clamped;
				items.push_back(std::move(item));
			}

			float& scroll = UiScrollOffsets()[widgetId];
			const Wui::ListViewResult result = Wui::ListView(CurrentUiContext(), rect, items,
				static_cast<float>(rowHeight), scroll, Wui::WuiDefaultTheme());
			if (result.Clicked >= 0)
				return ScriptValue::Number(static_cast<double>(result.Clicked + 1));
			if (clamped != selected)
				return ScriptValue::Number(static_cast<double>(clamped));
			return ScriptValue::Nil();
		}

		ScriptValue UiGridImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[7];
			CheckArgumentCount("ui", method, count, 9);
			const std::string id = RequireId("ui", method, args, count, 0);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 1);
			const std::vector<std::string> labels = ReadStringArray("ui", method, args, count, 5);
			const double cellWidth = RequireNumber("ui", method, args, count, 6);
			const double cellHeight = RequireNumber("ui", method, args, count, 7);
			if (cellWidth <= 0.0 || cellHeight <= 0.0)
				throw std::logic_error(MethodSignature("ui", method) +
					": arguments 7 ('cellW') and 8 ('cellH') must be greater than zero");
			const int64_t selected = RequireInteger("ui", method, args, count, 8);
			if (labels.empty())
				return ScriptValue::Nil();

			const int64_t clamped = ClampSelection(selected, labels.size());
			const Wui::WuiId widgetId = HashUiId(id);
			std::vector<Wui::GridViewItem> items;
			items.reserve(labels.size());
			for (std::size_t i = 0; i < labels.size(); ++i)
			{
				Wui::GridViewItem item;
				item.Id = HashUiId(id + "#" + std::to_string(i + 1));
				item.Label = labels[i];
				item.Selected = static_cast<int64_t>(i + 1) == clamped;
				items.push_back(std::move(item));
			}

			float& scroll = UiScrollOffsets()[widgetId];
			const Wui::GridViewResult result = Wui::GridView(CurrentUiContext(), rect, items,
				static_cast<float>(cellWidth), static_cast<float>(cellHeight), scroll, Wui::WuiDefaultTheme());
			if (result.Clicked >= 0)
				return ScriptValue::Number(static_cast<double>(result.Clicked + 1));
			if (clamped != selected)
				return ScriptValue::Number(static_cast<double>(clamped));
			return ScriptValue::Nil();
		}

		ScriptValue UiRectImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[14];
			CheckArgumentCount("ui", method, count, 5);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 0);
			const std::string colorHex = RequireString("ui", method, args, count, 4);
			Wui::WuiColor fillColor { 1.0f, 1.0f, 1.0f, 1.0f };
			TryParseHexColor(colorHex, fillColor);
			const float radius = static_cast<float>(OptionalNumber("ui", method, args, count, 5, 0.0));
			CurrentUiContext().Commands().push_back({ Wui::WuiDrawKind::Rect, rect, fillColor, radius });
			if (count >= 7 && args[6].IsString())
			{
				std::string borderHex;
				args[6].AsString(&borderHex);
				Wui::WuiColor borderColor { 0.0f, 0.0f, 0.0f, 1.0f };
				if (TryParseHexColor(borderHex, borderColor))
				{
					const float borderThick = static_cast<float>(OptionalNumber("ui", method, args, count, 7, 1.0));
					CurrentUiContext().Commands().push_back({ Wui::WuiDrawKind::RectOutline, rect, borderColor, radius, borderThick });
				}
			}
			return ScriptValue::Nil();
		}

		ScriptValue UiLineImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[15];
			CheckArgumentCount("ui", method, count, 5);
			const glm::vec2 from {
				static_cast<float>(RequireNumber("ui", method, args, count, 0)),
				static_cast<float>(RequireNumber("ui", method, args, count, 1)),
			};
			const glm::vec2 to {
				static_cast<float>(RequireNumber("ui", method, args, count, 2)),
				static_cast<float>(RequireNumber("ui", method, args, count, 3)),
			};
			const std::string colorHex = RequireString("ui", method, args, count, 4);
			Wui::WuiColor color { 1.0f, 1.0f, 1.0f, 1.0f };
			TryParseHexColor(colorHex, color);
			const float thickness = static_cast<float>(OptionalNumber("ui", method, args, count, 5, 1.0));
			const glm::vec2 delta = to - from;
			const float len = glm::length(delta);
			if (len > 0.0001f)
			{
				const glm::vec2 normal { -delta.y / len * thickness * 0.5f, delta.x / len * thickness * 0.5f };
				Wui::WuiDrawCommand command;
				command.Kind = Wui::WuiDrawKind::Quad;
				command.Color = color;
				const auto offset = CurrentUiContext().ScriptUiOrigin();
				command.Vertices = { offset + from + normal, offset + to + normal, offset + to - normal, offset + from - normal };
				CurrentUiContext().Commands().push_back(std::move(command));
			}
			return ScriptValue::Nil();
		}

		ScriptValue UiProgressBarImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[16];
			CheckArgumentCount("ui", method, count, 6);
			const Wui::WuiRect rect = RequireRect("ui", method, args, count, 0);
			const double progressVal = RequireNumber("ui", method, args, count, 4);
			const float progress = static_cast<float>(std::clamp(progressVal, 0.0, 1.0));
			const std::string fillHex = RequireString("ui", method, args, count, 5);
			Wui::WuiColor fillColor { 0.3f, 0.75f, 0.5f, 1.0f };
			TryParseHexColor(fillHex, fillColor);
			Wui::WuiColor trackColor { 0.12f, 0.14f, 0.18f, 0.9f };
			if (count >= 7 && args[6].IsString())
			{
				std::string trackHex;
				args[6].AsString(&trackHex);
				TryParseHexColor(trackHex, trackColor);
			}
			const float radius = static_cast<float>(OptionalNumber("ui", method, args, count, 7, 4.0));
			auto& cmds = CurrentUiContext().Commands();
			Wui::WuiDrawCommand trackCmd { Wui::WuiDrawKind::Rect, rect, trackColor, radius };
			trackCmd.BevelStrength = 0.25f;
			trackCmd.ShadowSize = 3.5f;
			trackCmd.ShadowOffset = { 0.0f, 1.5f };
			trackCmd.ShadowColor = { 0.0f, 0.0f, 0.0f, 0.35f };
			cmds.push_back(std::move(trackCmd));
			if (progress > 0.001f)
			{
				const float fillW = rect.W * progress;
				const Wui::WuiRect fillRect { rect.X, rect.Y, fillW, rect.H };
				Wui::WuiDrawCommand fillCmd { Wui::WuiDrawKind::Rect, fillRect, fillColor, radius };
				fillCmd.BevelStrength = 0.65f;
				cmds.push_back(std::move(fillCmd));
				if (progress > 0.02f && progress < 0.99f && fillW > 3.0f)
				{
					const float edgeW = std::min(2.0f, fillW);
					cmds.push_back({ Wui::WuiDrawKind::Rect,
						{ rect.X + fillW - edgeW, rect.Y + 1.0f, edgeW, std::max(0.0f, rect.H - 2.0f) },
						{ 1.0f, 1.0f, 1.0f, 0.38f * fillColor.A }, radius * 0.5f });
				}
			}
			cmds.push_back({ Wui::WuiDrawKind::RectOutline, rect, { 0.25f, 0.30f, 0.38f, 0.75f }, radius, 1.0f });
			return ScriptValue::Nil();
		}

		bool ParseUiNumber(const std::string& text, float& number)
		{
			const auto end = text.data() + text.size();
			const auto parsed = std::from_chars(text.data(), end, number);
			return parsed.ec == std::errc() && parsed.ptr == end && std::isfinite(number);
		}

		bool ValidUiProperty(const UI::UiNodeTypeDesc& type, const std::string& prop,
			const std::string* value, const UiHost& host, uint64_t page, const std::string& nodeKey)
		{
			const bool commonFlag = prop == "visible" || prop == "enabled" || prop == "disabled";
			if (!commonFlag && !UI::UiNodeRegistry::DeclaresProperty(type, prop))
				return false;
			if (!value)
				return true;

			using Kind = Wui::WuiComponentProperty::Kind;
			const auto* component = Wui::WuiComponentRegistry::Find(type.ComponentId);
			const Wui::WuiComponentProperty* descriptor = nullptr;
			if (component)
				for (const auto& property : component->Properties)
					if (property.Name == prop)
					{
						descriptor = &property;
						break;
					}

			// UI node types can extend their WUI component with document-only slots.
			Kind kind = Kind::Text;
			if (descriptor)
				kind = descriptor->Type;
			else if (commonFlag || prop == "scrollable" || prop == "scroll" || prop == "rowMajor")
				kind = Kind::Bool;
			else if (prop == "bg" || prop == "border" || prop == "color" ||
				(prop.size() > 5 && prop.compare(prop.size() - 5, 5, "Color") == 0))
				kind = Kind::Color;
			else if (prop == "rowCount" || prop == "columns")
				kind = Kind::Int;
			else if (prop == "radius" || prop == "fontSize" || prop == "padding" ||
				prop == "gap" || prop == "cellW" || prop == "cellH" || prop == "rowHeight" ||
				prop == "trackHeight" || prop == "knobSize" || prop == "boxSize" || prop == "thickness")
				kind = Kind::Float;

			switch (kind)
			{
			case Kind::Bool:
				return *value == "true" || *value == "True" || *value == "1" || *value == "yes" ||
					*value == "on" || *value == "false" || *value == "False" || *value == "0" ||
					*value == "no" || *value == "off";
			case Kind::Float:
			case Kind::Int:
			{
				float number = 0.0f;
				if (!ParseUiNumber(*value, number) || (kind == Kind::Int && std::trunc(number) != number))
					return false;
				if (type.Type == "Slider" && (prop == "value" || prop == "min" || prop == "max"))
				{
					float minimum = 0.0f, maximum = 1.0f;
					std::string bound;
					if (host.GetPageProperty(page, nodeKey, "min", bound) && !ParseUiNumber(bound, minimum))
						return false;
					if (host.GetPageProperty(page, nodeKey, "max", bound) && !ParseUiNumber(bound, maximum))
						return false;
					if (prop == "value")
						return number >= minimum && number <= maximum;
					if ((prop == "min" && number >= maximum) || (prop == "max" && number <= minimum))
						return false;
				}
				if (descriptor)
					return number >= descriptor->Min && number <= descriptor->Max;
				return number >= (prop == "columns" ? 1.0f : 0.0f) &&
					(kind != Kind::Int || number < static_cast<float>(std::numeric_limits<int>::max()));
			}
			case Kind::Color:
			{
				Wui::WuiColor color;
				return value->find('#', 1) == std::string::npos && Wui::ParseComponentColor(*value, color);
			}
			case Kind::Size2:
			{
				float width = 0, height = 0;
				return Wui::ParseComponentSize(*value, width, height) && width >= 0 && height >= 0;
			}
			case Kind::Enum:
				return descriptor && std::find(descriptor->Options.begin(), descriptor->Options.end(), *value)
					!= descriptor->Options.end();
			case Kind::Text:
				if (prop == "overflow")
					return *value == "scroll" || *value == "Scroll" || *value == "auto" ||
						*value == "visible" || *value == "hidden" || *value == "clip";
				return true;
			}
			return false;
		}

		ScriptValue AccessUiProperty(const ScriptValue* args, std::size_t count, bool byPage, bool write)
		{
			NormalizeArgs(args, count);
			const auto failure = write ? ScriptValue::Boolean(false) : ScriptValue::Nil();
			const std::size_t first = byPage ? 1 : 0;
			UiHost* host = UiHost::GetActive();
			if (!host || !host->Enabled() || count != first + (write ? 3 : 2))
				return failure;
			uint64_t page = host->PageInstance(host->Screen());
			if (byPage)
			{
				std::string id;
				if (!args[0].AsString(&id) || id.empty() || id.front() == '0')
					return failure;
				const auto parsed = std::from_chars(id.data(), id.data() + id.size(), page);
				if (parsed.ec != std::errc() || parsed.ptr != id.data() + id.size())
					return failure;
			}
			const auto* screen = host->FindPage(page);
			std::string id, prop, value;
			if (!screen || !args[first].AsString(&id) || id.empty() || id.find('\0') != std::string::npos ||
				!args[first + 1].AsString(&prop) || prop.empty() || prop.find('\0') != std::string::npos ||
				(write && (!args[first + 2].AsString(&value) || value.find('\0') != std::string::npos)))
				return failure;
			const auto* node = byPage ? UI::FindUiNodeByKey(*screen, id) : screen->Find(id);
			if (!node || !node->Source)
				return failure;
			const auto& key = node->Source->NodeKey.empty() ? node->Id : node->Source->NodeKey;
			const auto* type = UI::UiNodeRegistry::Find(node->Type);
			if (!type)
				return failure;
			if (write && UI::IsUiTokenRef(value))
			{
				auto resolved = UI::ResolveUiToken(screen->Document(), prop, value);
				if (!resolved.Ok)
					return failure;
				value = std::move(resolved.Value);
			}
			if (!ValidUiProperty(*type, prop, write ? &value : nullptr, *host, page, key))
				return failure;
			if (write)
				return ScriptValue::Boolean(host->SetPageProperty(page, key, prop, value));
			if (!host->GetPageProperty(page, key, prop, value))
				return failure;
			if (UI::IsUiTokenRef(value))
			{
				auto resolved = UI::ResolveUiToken(screen->Document(), prop, value);
				if (!resolved.Ok)
					return failure;
				value = std::move(resolved.Value);
			}
			return ScriptValue::String(value);
		}

		ScriptValue UiAnchorImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			std::string anchor = "center";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&anchor);
			for (char& c : anchor) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

			float w = 0.0f;
			float h = 0.0f;
			if (count >= 2 && args[1].IsNumber()) { double v; args[1].AsNumber(&v); w = static_cast<float>(v); }
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); h = static_cast<float>(v); }

			float vw = 1280.0f;
			float vh = 720.0f;
			if (Application::HasInstance())
			{
				vw = static_cast<float>(Application::Get().GetWindow().GetWidth());
				vh = static_cast<float>(Application::Get().GetWindow().GetHeight());
			}
			float scale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
			vw /= scale;
			vh /= scale;
			float margin = 16.0f;

			float x = 0.0f;
			float y = 0.0f;
			if (anchor == "top_left") { x = margin; y = margin; }
			else if (anchor == "top_center") { x = (vw - w) * 0.5f; y = margin; }
			else if (anchor == "top_right") { x = vw - w - margin; y = margin; }
			else if (anchor == "center_left") { x = margin; y = (vh - h) * 0.5f; }
			else if (anchor == "center") { x = (vw - w) * 0.5f; y = (vh - h) * 0.5f; }
			else if (anchor == "center_right") { x = vw - w - margin; y = (vh - h) * 0.5f; }
			else if (anchor == "bottom_left") { x = margin; y = vh - h - margin; }
			else if (anchor == "bottom_center") { x = (vw - w) * 0.5f; y = vh - h - margin; }
			else if (anchor == "bottom_right") { x = vw - w - margin; y = vh - h - margin; }
			else { x = (vw - w) * 0.5f; y = (vh - h) * 0.5f; }

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("x", ScriptValue::Number(static_cast<double>(x)));
			res.SetField("y", ScriptValue::Number(static_cast<double>(y)));
			res.SetField("w", ScriptValue::Number(static_cast<double>(w)));
			res.SetField("h", ScriptValue::Number(static_cast<double>(h)));
			return res.ToValue();
		}

		ScriptValue UiBadgeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 3 || !args[0].IsString()) return ScriptValue::Nil();
			std::string text;
			args[0].AsString(&text);
			double x = 0.0, y = 0.0;
			args[1].AsNumber(&x);
			args[2].AsNumber(&y);

			Wui::WuiColor bgCol{ 0.15f, 0.20f, 0.28f, 0.85f };
			Wui::WuiColor textCol{ 0.95f, 0.95f, 0.95f, 1.0f };
			float fontSize = 12.0f;
			float padX = 8.0f;
			float padY = 4.0f;
			float radius = 999.0f;

			ScriptTableRef badgeTable;
			if (count >= 4 && args[3].IsTable() && args[3].AsTable(&badgeTable) && badgeTable.IsValid())
			{
				ScriptValue bgVal = badgeTable.GetField("bgColor");
				std::string s;
				if (bgVal.AsString(&s)) TryParseHexColor(s, bgCol);
				else {
					bgVal = badgeTable.GetField("color");
					if (bgVal.AsString(&s)) TryParseHexColor(s, bgCol);
				}
				ScriptValue textVal = badgeTable.GetField("textColor");
				if (textVal.AsString(&s)) TryParseHexColor(s, textCol);
				double n = 0;
				ScriptValue fsVal = badgeTable.GetField("fontSize");
				if (fsVal.AsNumber(&n)) fontSize = static_cast<float>(n);
				ScriptValue radVal = badgeTable.GetField("radius");
				if (radVal.AsNumber(&n)) radius = static_cast<float>(n);
			}

			float textW = Wui::MeasureTextWithHook(text, fontSize, Wui::WuiFontFamily::Game, true);
			float totalW = textW + padX * 2.0f;
			float totalH = fontSize + padY * 2.0f;
			const auto offset = CurrentUiContext().ScriptUiOrigin();
			Wui::WuiRect rect{ static_cast<float>(x) + offset.x, static_cast<float>(y) + offset.y, totalW, totalH };

			auto& cmds = CurrentUiContext().Commands();
			Wui::WuiDrawCommand bgCmd { Wui::WuiDrawKind::Rect, rect, bgCol, radius };
			bgCmd.BevelStrength = 0.45f;
			bgCmd.ShadowSize = 3.5f;
			bgCmd.ShadowOffset = { 0.0f, 1.5f };
			bgCmd.ShadowColor = { 0.0f, 0.0f, 0.0f, 0.35f };
			cmds.push_back(std::move(bgCmd));
			cmds.push_back({ Wui::WuiDrawKind::RectOutline, rect, { 1.0f, 1.0f, 1.0f, 0.14f }, radius, 1.0f });
			Wui::WuiDrawCommand textCmd { Wui::WuiDrawKind::Text, { rect.X + padX, rect.Y + padY, 0, 0 }, textCol, 0, 1.0f, text, fontSize, true };
			textCmd.Family = Wui::WuiFontFamily::Game;
			textCmd.TextShadowOffset = { 1.0f, 1.0f };
			textCmd.TextShadowColor = { 0.0f, 0.0f, 0.0f, 0.45f * textCol.A };
			cmds.push_back(std::move(textCmd));

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("w", ScriptValue::Number(static_cast<double>(totalW)));
			res.SetField("h", ScriptValue::Number(static_cast<double>(totalH)));
			return res.ToValue();
		}

		ScriptValue UiCircleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[21];
			CheckArgumentCount("ui", method, count, 3);
			const double cx = RequireNumber("ui", method, args, count, 0);
			const double cy = RequireNumber("ui", method, args, count, 1);
			const double r = RequireNumber("ui", method, args, count, 2);
			std::string colorHex = "#FFFFFFFF";
			if (count >= 4 && args[3].IsString()) args[3].AsString(&colorHex);

			Wui::WuiColor fillColor{ 1.0f, 1.0f, 1.0f, 1.0f };
			TryParseHexColor(colorHex, fillColor);

			const float radius = static_cast<float>(r);
			const Wui::WuiRect rect{
				static_cast<float>(cx - radius) + CurrentUiContext().ScriptUiOrigin().x,
				static_cast<float>(cy - radius) + CurrentUiContext().ScriptUiOrigin().y,
				radius * 2.0f,
				radius * 2.0f
			};

			auto& cmds = CurrentUiContext().Commands();
			cmds.push_back({ Wui::WuiDrawKind::Rect, rect, fillColor, radius });

			if (count >= 5 && args[4].IsString())
			{
				std::string borderHex;
				args[4].AsString(&borderHex);
				Wui::WuiColor borderCol{ 0.0f, 0.0f, 0.0f, 1.0f };
				if (TryParseHexColor(borderHex, borderCol))
				{
					const float borderThick = static_cast<float>(OptionalNumber("ui", method, args, count, 5, 1.0));
					cmds.push_back({ Wui::WuiDrawKind::RectOutline, rect, borderCol, radius, borderThick });
				}
			}
			return ScriptValue::Nil();
		}

		struct QueuedFloatingText
		{
			glm::vec3 WorldPos { 0.0f };
			bool Is2D = false;
			std::string Text;
			Wui::WuiColor Color { 1.0f, 0.85f, 0.2f, 1.0f };
			float FontSize = 18.0f;
			float Elapsed = 0.0f;
			float Duration = 1.0f;
		};

		struct QueuedTrail2D
		{
			std::vector<glm::vec2> WorldPoints;
			float Width = 3.0f;
			Wui::WuiColor Color { 0.35f, 0.85f, 1.0f, 0.9f };
		};

		std::vector<QueuedFloatingText>& GetQueuedFloatingTexts()
		{
			static std::vector<QueuedFloatingText> s_List;
			return s_List;
		}

		std::vector<QueuedTrail2D>& GetQueuedTrails2D()
		{
			static std::vector<QueuedTrail2D> s_Trails;
			return s_Trails;
		}

		ScriptValue UiFloatingTextImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 4)
				throw std::logic_error("ui.floatingText expects (worldX, worldY, worldZ, text, colorHex?, duration?, fontSize?)");
			double wx = 0.0, wy = 0.0, wz = 0.0;
			args[0].AsNumber(&wx);
			args[1].AsNumber(&wy);
			args[2].AsNumber(&wz);
			std::string text;
			args[3].AsString(&text);

			QueuedFloatingText item;
			item.WorldPos = glm::vec3(static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz));
			item.Is2D = false;
			item.Text = std::move(text);
			if (count >= 5 && args[4].IsString())
			{
				std::string hex;
				args[4].AsString(&hex);
				TryParseHexColor(hex, item.Color);
			}
			if (count >= 6 && args[5].IsNumber())
			{
				double dur = 1.0;
				args[5].AsNumber(&dur);
				item.Duration = std::max(0.1f, static_cast<float>(dur));
			}
			if (count >= 7 && args[6].IsNumber())
			{
				double fs = 18.0;
				args[6].AsNumber(&fs);
				item.FontSize = std::clamp(static_cast<float>(fs), 8.0f, 72.0f);
			}
			GetQueuedFloatingTexts().push_back(std::move(item));
			return ScriptValue::Boolean(true);
		}

		ScriptValue UiFloatingText2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 3)
				throw std::logic_error("ui.floatingText2D expects (worldX, worldY, text, colorHex?, duration?, fontSize?)");
			double wx = 0.0, wy = 0.0;
			args[0].AsNumber(&wx);
			args[1].AsNumber(&wy);
			std::string text;
			args[2].AsString(&text);

			QueuedFloatingText item;
			item.WorldPos = glm::vec3(static_cast<float>(wx), static_cast<float>(wy), 0.0f);
			item.Is2D = true;
			item.Text = std::move(text);
			if (count >= 4 && args[3].IsString())
			{
				std::string hex;
				args[3].AsString(&hex);
				TryParseHexColor(hex, item.Color);
			}
			if (count >= 5 && args[4].IsNumber())
			{
				double dur = 1.0;
				args[4].AsNumber(&dur);
				item.Duration = std::max(0.1f, static_cast<float>(dur));
			}
			if (count >= 6 && args[5].IsNumber())
			{
				double fs = 18.0;
				args[5].AsNumber(&fs);
				item.FontSize = std::clamp(static_cast<float>(fs), 8.0f, 72.0f);
			}
			GetQueuedFloatingTexts().push_back(std::move(item));
			return ScriptValue::Boolean(true);
		}

		ScriptValue UiTrail2DImpl(const ScriptValue* args, std::size_t count)
		{
			if (count >= 2 && args[0].IsTable() && args[1].IsTable())
			{
				++args;
				--count;
			}
			if (count < 1 || !args[0].IsTable())
				return ScriptValue::Boolean(false);
			ScriptTableRef ptsTable;
			if (!args[0].AsTable(&ptsTable) || !ptsTable.IsValid())
				return ScriptValue::Boolean(false);

			QueuedTrail2D trail;
			if (count >= 2 && args[1].IsNumber())
			{
				double w = 3.0;
				args[1].AsNumber(&w);
				trail.Width = std::max(1.0f, static_cast<float>(w));
			}
			if (count >= 3 && args[2].IsString())
			{
				std::string hex;
				args[2].AsString(&hex);
				TryParseHexColor(hex, trail.Color);
			}

			const auto elements = ptsTable.GetArray();
			for (const ScriptValue& elem : elements)
			{
				ScriptTableRef pt;
				if (elem.AsTable(&pt) && pt.IsValid())
				{
					double px = 0.0, py = 0.0;
					const auto ptArr = pt.GetArray();
					if (!pt.GetField("x").AsNumber(&px) && ptArr.size() >= 1) ptArr[0].AsNumber(&px);
					if (!pt.GetField("y").AsNumber(&py) && ptArr.size() >= 2) ptArr[1].AsNumber(&py);
					trail.WorldPoints.emplace_back(static_cast<float>(px), static_cast<float>(py));
				}
			}
			if (trail.WorldPoints.size() >= 2)
			{
				GetQueuedTrails2D().push_back(std::move(trail));
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue UiAxisSplitImpl(const ScriptValue* args, std::size_t count, bool rows)
		{
			NormalizeArgs(args, count);
			const ScriptServiceMethod& method = ScriptUiBindings(nullptr)[0].Methods[rows ? 8 : 9];
			CheckArgumentCount("ui", method, count, 5);
			const double x = RequireNumber("ui", method, args, count, 0);
			const double y = RequireNumber("ui", method, args, count, 1);
			const double width = RequireNumber("ui", method, args, count, 2);
			const double height = RequireNumber("ui", method, args, count, 3);
			const int64_t cellCount = RequireInteger("ui", method, args, count, 4);
			if (cellCount < 0)
				throw std::logic_error(MethodSignature("ui", method) +
					": argument 5 ('count') must be a non-negative integer");
			const double gap = OptionalNumber("ui", method, args, count, 5, 0.0);

			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			if (cellCount == 0)
				return result.ToValue();
			const double totalGap = gap * static_cast<double>(cellCount - 1);
			const double cell = std::max(0.0, ((rows ? width : height) - totalGap) / static_cast<double>(cellCount));
			for (int64_t index = 0; index < cellCount; ++index)
			{
				const double offset = (rows ? x : y) + static_cast<double>(index) * (cell + gap);
				ScriptTableRef entry = ScriptEngine::GetState().CreateTable();
				entry.SetField("x", ScriptValue::Number(rows ? offset : x));
				entry.SetField("y", ScriptValue::Number(rows ? y : offset));
				entry.SetField("w", ScriptValue::Number(rows ? cell : width));
				entry.SetField("h", ScriptValue::Number(rows ? height : cell));
				result.SetArrayElement(static_cast<std::size_t>(index + 1), entry.ToValue());
			}
			return result.ToValue();
		}

		ScriptValue UiRowsImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			return UiAxisSplitImpl(args, count, true);
		}

		ScriptValue UiColumnsImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			return UiAxisSplitImpl(args, count, false);
		}

		//
		
		ScriptValue UiOpenImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1 || !args[0].IsString())
				return ScriptValue::Boolean(false);
			std::string path;
			args[0].AsString(&path);
			if (UiHost* host = UiHost::GetActive())
				return ScriptValue::Boolean(host->OpenDocument(path));
			return ScriptValue::Boolean(false);
		}

		ScriptValue UiCloseImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args; (void)count;
			if (UiHost* host = UiHost::GetActive())
			{
				host->CloseDocument();
				return ScriptValue::Boolean(true);
			}
			return ScriptValue::Boolean(false);
		}

		ScriptValue UiIsOpenImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			(void)args; (void)count;
			if (UiHost* host = UiHost::GetActive())
				return ScriptValue::Boolean(host->Enabled());
			return ScriptValue::Boolean(false);
		}

		ScriptValue UiOnDrawImpl(const ScriptValue* args, std::size_t count)
		{
			const ScriptValue* callbackArg = nullptr;
			if (count == 1 && args[0].IsFunction())
			{
				callbackArg = &args[0];
			}
			else if (count >= 2 && args[0].IsTable() && args[1].IsFunction())
			{
				callbackArg = &args[1];
			}
			else
			{
				throw std::logic_error("ui.onDraw expects a single function argument");
			}
			std::string error;
			ScriptEngine::RegisterScriptUiDraw(*callbackArg, &error);
			if (!error.empty())
				throw std::logic_error(error);
			return ScriptValue();
		}

		ScriptValue UiOnActionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			std::string action;
			ScriptFunctionRef handler;
			if (count != 2 || !args[0].AsString(&action) || !args[1].AsFunction(&handler) || !handler.IsValid())
				throw std::logic_error("ui.onAction expects (action: string, handler: function)");
			if (!UI::UiCommandRouter::CanBindAction(action))
				throw std::logic_error("ui.onAction requires a non-empty action other than built-in navigation");
			std::string error;
			if (!ScriptScopeManager::NoteUiAction(action, handler, error))
				throw std::logic_error(error);
			return ScriptValue::Nil();
		}

		bool RegisterUiTable(ScriptBindingContext& bindings, const ScriptServiceBinding& table, std::string* error)
		{
			LuauVm* vm = bindings.Vm();
			if (!vm || !table.Name || !table.Name[0] || !table.Methods || table.MethodCount == 0)
			{
				if (error) *error = "invalid script UI binding descriptor";
				return false;
			}
			if (vm->GetGlobal(table.Name).Type() != ScriptValueType::Nil)
			{
				if (error) *error = std::string("global name is already in use: ") + table.Name;
				return false;
			}
			ScriptTableRef scriptTable = vm->CreateTable();
			if (!scriptTable.IsValid())
			{
				if (error) *error = std::string("failed to create the script UI table: ") + table.Name;
				return false;
			}
			for (std::size_t index = 0; index < table.MethodCount; ++index)
			{
				const ScriptServiceMethod& method = table.Methods[index];
				if (!method.Name || !method.Name[0] || !method.Function)
				{
					if (error) *error = std::string("script UI table '") + table.Name + "' has an invalid method entry";
					return false;
				}
				std::size_t required = 0;
				for (std::size_t param = 0; param < method.ParamCount; ++param)
					if (method.Params[param].Required) ++required;
				if (required > method.ExpectedArgs || method.ExpectedArgs > method.ParamCount)
				{
					if (error) *error = std::string("script UI table '") + table.Name + "." + method.Name +
						"' has an inconsistent parameter descriptor";
					return false;
				}
				if (!scriptTable.SetField(method.Name, bindings.CreateFunction(method.Name, method.Function)))
				{
					if (error) *error = std::string("failed to bind ") + table.Name + "." + method.Name;
					return false;
				}
			}
			if (!scriptTable.SetMetaField("__newindex", bindings.CreateFunction(table.Name,
				[](const ScriptValue*, std::size_t) -> ScriptValue
				{
					throw std::logic_error("the ui table is read-only; use the documented ui functions");
				})))
			{
				if (error) *error = std::string("failed to lock the script UI table: ") + table.Name;
				return false;
			}
			if (!vm->SetGlobal(table.Name, scriptTable.ToValue()))
			{
				if (error) *error = std::string("failed to publish the script UI table: ") + table.Name;
				return false;
			}
			return true;
		}
	}

	bool RegisterUiBindings(ScriptBindingContext& bindings, std::string* error)
	{
		std::size_t count = 0;
		const ScriptServiceBinding* tables = ScriptUiBindings(&count);
		for (std::size_t index = 0; index < count; ++index)
		{
			if (!RegisterUiTable(bindings, tables[index], error))
				return false;
		}
		if (error) error->clear();
		return true;
	}

	void PushScriptUiContext(Wui::WuiContext& context, const char* idPrefix)
	{
		UiScopeStack().push_back({ &context, idPrefix ? std::string(idPrefix) : std::string() });
	}

	void PopScriptUiContext()
	{
		auto& stack = UiScopeStack();
		if (!stack.empty())
			stack.pop_back();
	}

	void DrawScriptFloatingTextsAndTrails(Scene& scene, Wui::WuiContext& context)
	{
		const float dt = std::max(0.001f, scene.GetTime().UnscaledDeltaSeconds > 0.0f ? scene.GetTime().UnscaledDeltaSeconds : 0.016f);
		const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		auto& cmds = context.Commands();

		// 1. Render and clear one-frame 2D world trails
		auto& trails = GetQueuedTrails2D();
		for (const QueuedTrail2D& tr : trails)
		{
			if (tr.WorldPoints.size() < 2) continue;
			const std::size_t n = tr.WorldPoints.size();
			for (std::size_t i = 0; i + 1 < n; ++i)
			{
				glm::vec2 p0(0.0f), p1(0.0f);
				if (ProjectWorldToScreen(scene, glm::vec3(tr.WorldPoints[i], 0.0f), true, p0) &&
				    ProjectWorldToScreen(scene, glm::vec3(tr.WorldPoints[i + 1], 0.0f), true, p1))
				{
					p0 = p0 / uiScale + context.ScriptUiOrigin();
					p1 = p1 / uiScale + context.ScriptUiOrigin();
					const float alphaFactor = static_cast<float>(i + 1) / static_cast<float>(n);
					Wui::WuiColor segCol = tr.Color;
					segCol.A *= alphaFactor;
					const glm::vec2 delta = p1 - p0;
					const float len = glm::length(delta);
					if (len > 0.001f)
					{
						const float thick = tr.Width * (0.4f + 0.6f * alphaFactor);
						const glm::vec2 normal { -delta.y / len * thick * 0.5f, delta.x / len * thick * 0.5f };
						Wui::WuiDrawCommand cmd;
						cmd.Kind = Wui::WuiDrawKind::Quad;
						cmd.Color = segCol;
						cmd.Vertices = { p0 + normal, p1 + normal, p1 - normal, p0 - normal };
						cmds.push_back(std::move(cmd));
					}
				}
			}
		}
		trails.clear();

		// 2. Advance and render world-space floating texts
		auto& texts = GetQueuedFloatingTexts();
		for (std::size_t i = 0; i < texts.size(); )
		{
			QueuedFloatingText& ft = texts[i];
			ft.Elapsed += dt;
			if (ft.Elapsed >= ft.Duration)
			{
				texts.erase(texts.begin() + static_cast<std::ptrdiff_t>(i));
				continue;
			}
			const float t = std::clamp(ft.Elapsed / std::max(0.01f, ft.Duration), 0.0f, 1.0f);
			glm::vec2 screenPx(0.0f);
			if (ProjectWorldToScreen(scene, ft.WorldPos, ft.Is2D, screenPx))
			{
				screenPx = screenPx / uiScale + context.ScriptUiOrigin();
				const float driftY = -36.0f * (1.0f - (1.0f - t) * (1.0f - t));
				const float alpha = (t > 0.65f) ? std::clamp((1.0f - t) / 0.35f, 0.0f, 1.0f) : 1.0f;
				Wui::WuiColor col = ft.Color;
				col.A *= alpha;
				const float textW = Wui::MeasureTextWithHook(ft.Text, ft.FontSize, Wui::WuiFontFamily::Game, true);
				Wui::WuiDrawCommand textCmd {
					Wui::WuiDrawKind::Text,
					{ screenPx.x - textW * 0.5f, screenPx.y + driftY - ft.FontSize * 0.5f, 0.0f, 0.0f },
					col, 0.0f, 1.0f, ft.Text, ft.FontSize, true
				};
				textCmd.Family = Wui::WuiFontFamily::Game;
				textCmd.TextShadowOffset = { 1.5f, 1.5f };
				textCmd.TextShadowColor = { 0.0f, 0.0f, 0.0f, 0.75f * col.A };
				textCmd.TextOutlineSize = 1.0f;
				textCmd.TextOutlineColor = { 0.0f, 0.0f, 0.0f, 0.65f * col.A };
				cmds.push_back(std::move(textCmd));
			}
			++i;
		}
	}

	const ScriptServiceBinding* ScriptUiBindings(std::size_t* count)
	{
		static const ScriptServiceParam panelParams[] = {
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "title", "string", ScriptServiceArgType::String, true, "Panel title." },
		};
		static const ScriptServiceParam textParams[] = {
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "text", "string", ScriptServiceArgType::String, true, "Single-line text." },
			{ "fontSize", "number", ScriptServiceArgType::Number, false, "Font size in pixels; defaults to 15." },
			{ "color", "string", ScriptServiceArgType::String, false, "Text color hex (e.g. '#FFCC00' or '#FFCC00FF'); defaults to theme text color." },
		};
		static const ScriptServiceParam buttonParams[] = {
			{ "id", "string", ScriptServiceArgType::String, true, "Non-empty widget id; the script path is prepended before hashing." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "label", "string", ScriptServiceArgType::String, true, "Button label." },
		};
		static const ScriptServiceParam checkboxParams[] = {
			{ "id", "string", ScriptServiceArgType::String, true, "Non-empty widget id; the script path is prepended before hashing." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "label", "string", ScriptServiceArgType::String, true, "Checkbox label." },
			{ "value", "boolean", ScriptServiceArgType::Boolean, true, "Current value supplied by the script." },
		};
		static const ScriptServiceParam sliderParams[] = {
			{ "id", "string", ScriptServiceArgType::String, true, "Non-empty widget id; the script path is prepended before hashing." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "value", "number", ScriptServiceArgType::Number, true, "Current value supplied by the script." },
			{ "min", "number", ScriptServiceArgType::Number, true, "Minimum value." },
			{ "max", "number", ScriptServiceArgType::Number, true, "Maximum value." },
		};
		static const ScriptServiceParam imageParams[] = {
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "path", "string", ScriptServiceArgType::String, true, "Logical asset path resolved through the VFS." },
			{ "u0", "number", ScriptServiceArgType::Number, false, "Left UV; defaults to 0." },
			{ "v0", "number", ScriptServiceArgType::Number, false, "Top UV; defaults to 0." },
			{ "u1", "number", ScriptServiceArgType::Number, false, "Right UV; defaults to 1." },
			{ "v1", "number", ScriptServiceArgType::Number, false, "Bottom UV; defaults to 1." },
		};
		static const ScriptServiceParam listParams[] = {
			{ "id", "string", ScriptServiceArgType::String, true, "Non-empty widget id; the script path is prepended before hashing." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "items", "string[]", ScriptServiceArgType::Table, true, "Array of row labels." },
			{ "rowHeight", "number", ScriptServiceArgType::Number, true, "Row height in pixels; must be positive." },
			{ "selectedIndex", "integer", ScriptServiceArgType::Number, true, "1-based selected row used for highlighting." },
		};
		static const ScriptServiceParam gridParams[] = {
			{ "id", "string", ScriptServiceArgType::String, true, "Non-empty widget id; the script path is prepended before hashing." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "items", "string[]", ScriptServiceArgType::Table, true, "Array of cell labels." },
			{ "cellW", "number", ScriptServiceArgType::Number, true, "Cell width in pixels; must be positive." },
			{ "cellH", "number", ScriptServiceArgType::Number, true, "Cell height in pixels; must be positive." },
			{ "selectedIndex", "integer", ScriptServiceArgType::Number, true, "1-based selected cell used for highlighting." },
		};
		static const ScriptServiceParam onDrawParams[] = {
			{ "draw", "function", ScriptServiceArgType::Function, true,
				"UI draw callback; it runs every frame during the UI phase, after script systems have updated." },
		};
		static const ScriptServiceParam onActionParams[] = {
			{ "action", "string", ScriptServiceArgType::String, true, "Exact action name from the node's On entry." },
			{ "handler", "UiActionHandler", ScriptServiceArgType::Function, true,
				"Receives one UiActionEvent with the full action and page identity." },
		};
				static const ScriptServiceParam openParams[] = {
			{ "path", "string", ScriptServiceArgType::String, true, "Relative or absolute path to the .wui document." },
		};
		static const ScriptServiceParam splitParams[] = {
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "count", "integer", ScriptServiceArgType::Number, true, "Number of cells; zero yields an empty table." },
			{ "gap", "number", ScriptServiceArgType::Number, false, "Gap between cells in pixels; defaults to 0." },
		};
		static const ScriptServiceParam rectParams[] = {
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "color", "string", ScriptServiceArgType::String, true, "Fill color in hex format (#RRGGBB or #RRGGBBAA)." },
			{ "radius", "number", ScriptServiceArgType::Number, false, "Corner radius in pixels; defaults to 0." },
			{ "borderColor", "string", ScriptServiceArgType::String, false, "Optional border outline color in hex format." },
			{ "borderThickness", "number", ScriptServiceArgType::Number, false, "Border outline thickness; defaults to 1." },
		};
		static const ScriptServiceParam lineParams[] = {
			{ "x1", "number", ScriptServiceArgType::Number, true, "Start X in UI pixels." },
			{ "y1", "number", ScriptServiceArgType::Number, true, "Start Y in UI pixels." },
			{ "x2", "number", ScriptServiceArgType::Number, true, "End X in UI pixels." },
			{ "y2", "number", ScriptServiceArgType::Number, true, "End Y in UI pixels." },
			{ "color", "string", ScriptServiceArgType::String, true, "Line color in hex format (#RRGGBB or #RRGGBBAA)." },
			{ "thickness", "number", ScriptServiceArgType::Number, false, "Line thickness; defaults to 1." },
		};
		static const ScriptServiceParam progressParams[] = {
			{ "x", "number", ScriptServiceArgType::Number, true, "Left edge in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Top edge in UI pixels." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Height in UI pixels." },
			{ "progress", "number", ScriptServiceArgType::Number, true, "Progress fraction [0.0, 1.0]." },
			{ "fillColor", "string", ScriptServiceArgType::String, true, "Progress fill color in hex format." },
			{ "trackColor", "string", ScriptServiceArgType::String, false, "Track background color in hex format; defaults to dark." },
			{ "radius", "number", ScriptServiceArgType::Number, false, "Corner radius in pixels; defaults to 3." },
		};
		static const ScriptServiceParam setPropParams[] = {
			{ "nodeId", "string", ScriptServiceArgType::String, true, "Node ID in active .wui document." },
			{ "prop", "string", ScriptServiceArgType::String, true, "Property name (text, value, color, bg, border, radius)." },
			{ "value", "string", ScriptServiceArgType::String, true, "New string value." },
		};
		static const ScriptServiceParam getPropParams[] = {
			{ "nodeId", "string", ScriptServiceArgType::String, true, "Node ID in active .wui document." },
			{ "prop", "string", ScriptServiceArgType::String, true, "Property name to query." },
		};
		static const ScriptServiceParam pagePropParams[] = {
			{ "pageInstance", "string", ScriptServiceArgType::String, true, "Decimal page ID from UiActionEvent." },
			{ "nodeKey", "string", ScriptServiceArgType::String, true, "Stable node key, or the Id for a v1 document." },
			{ "prop", "string", ScriptServiceArgType::String, true, "Registered control property name." },
			{ "value", "string", ScriptServiceArgType::String, true, "New value in the property's document format." },
		};
		static const ScriptServiceParam anchorParams[] = {
			{ "anchor", "string", ScriptServiceArgType::String, false, "Screen anchor name ('top_center', 'center', 'bottom_right', etc.)." },
			{ "w", "number", ScriptServiceArgType::Number, false, "Element width in UI pixels." },
			{ "h", "number", ScriptServiceArgType::Number, false, "Element height in UI pixels." },
		};
		static const ScriptServiceParam badgeParams[] = {
			{ "text", "string", ScriptServiceArgType::String, true, "Badge label text." },
			{ "x", "number", ScriptServiceArgType::Number, true, "X position in UI pixels." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Y position in UI pixels." },
			{ "options", "table", ScriptServiceArgType::Table, false, "Styling options {bgColor, textColor, fontSize, radius}." },
		};
		static const ScriptServiceParam circleParams[] = {
			{ "cx", "number", ScriptServiceArgType::Number, true, "Center X in UI pixels." },
			{ "cy", "number", ScriptServiceArgType::Number, true, "Center Y in UI pixels." },
			{ "radius", "number", ScriptServiceArgType::Number, true, "Circle radius in UI pixels." },
			{ "color", "string", ScriptServiceArgType::String, false, "Fill color in hex format (default '#FFFFFFFF')." },
			{ "borderColor", "string", ScriptServiceArgType::String, false, "Optional border outline color." },
			{ "borderThickness", "number", ScriptServiceArgType::Number, false, "Border thickness (default 1)." },
		};

		static const ScriptServiceParam floatingTextParams[] = {
			{ "worldX", "number", ScriptServiceArgType::Number, true, "3D World X coordinate." },
			{ "worldY", "number", ScriptServiceArgType::Number, true, "3D World Y coordinate." },
			{ "worldZ", "number", ScriptServiceArgType::Number, true, "3D World Z coordinate." },
			{ "text", "string", ScriptServiceArgType::String, true, "Popup text string." },
			{ "colorHex", "string", ScriptServiceArgType::String, false, "RGBA hex color (default '#FFD933FF')." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Lifetime in seconds (default 1.0)." },
			{ "fontSize", "number", ScriptServiceArgType::Number, false, "Font size in pixels (default 18)." },
		};
		static const ScriptServiceParam floatingText2DParams[] = {
			{ "worldX", "number", ScriptServiceArgType::Number, true, "2D World X coordinate." },
			{ "worldY", "number", ScriptServiceArgType::Number, true, "2D World Y coordinate." },
			{ "text", "string", ScriptServiceArgType::String, true, "Popup text string." },
			{ "colorHex", "string", ScriptServiceArgType::String, false, "RGBA hex color (default '#FFD933FF')." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Lifetime in seconds (default 1.0)." },
			{ "fontSize", "number", ScriptServiceArgType::Number, false, "Font size in pixels (default 18)." },
		};
		static const ScriptServiceParam trail2DParams[] = {
			{ "pointsTable", "table", ScriptServiceArgType::Table, true, "Array of 2D world point tables {x, y}." },
			{ "width", "number", ScriptServiceArgType::Number, false, "Trail width in pixels (default 3.0)." },
			{ "colorHex", "string", ScriptServiceArgType::String, false, "Trail RGBA hex color." },
		};

		static const ScriptServiceMethod uiMethods[] = {
			{ "panel", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiPanelImpl(args, count);
			}, panelParams, 5, 5, "",
				"Draw a panel background with a title." },
			{ "text", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiTextImpl(args, count);
			}, textParams, 5, 5, "",
				"Draw a single line of text with optional font size and hex color." },
			{ "button", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiButtonImpl(args, count);
			}, buttonParams, 6, 6, "boolean",
				"Draw a button and return whether it was clicked this frame." },
			{ "checkbox", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiCheckboxImpl(args, count);
			}, checkboxParams, 7, 7, "boolean",
				"Draw a checkbox; the script owns the value and stores the returned state." },
			{ "slider", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiSliderImpl(args, count);
			}, sliderParams, 8, 8, "number",
				"Draw a slider and return the value after this frame's input." },
			{ "image", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiImageImpl(args, count);
			}, imageParams, 9, 9, "",
				"Draw a texture from an asset path; the UV rectangle defaults to the full texture." },
			{ "list", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiListImpl(args, count);
			}, listParams, 8, 8, "integer|nil",
				"Draw a scrollable list; returns the clicked 1-based row, or the clamped selection when selectedIndex is out of range." },
			{ "grid", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiGridImpl(args, count);
			}, gridParams, 9, 9, "integer|nil",
				"Draw a scrollable grid; returns the clicked 1-based cell, or the clamped selection when selectedIndex is out of range." },
			{ "rows", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiRowsImpl(args, count);
			}, splitParams, 6, 6, "table",
				"Split a rectangle into a row of cells; returns {x, y, w, h} tables." },
			{ "columns", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiColumnsImpl(args, count);
			}, splitParams, 6, 6, "table",
				"Split a rectangle into a column of cells; returns {x, y, w, h} tables." },
			{ "onDraw", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiOnDrawImpl(args, count);
			}, onDrawParams, 1, 1, "",
				"Register a function that draws this script's UI every frame. Both ui.onDraw(draw) and ui:onDraw(draw) are supported." },
			{ "open", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiOpenImpl(args, count);
			}, openParams, 1, 1, "boolean",
				"Actively open and display a declarative .wui document." },
			{ "close", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiCloseImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Close the currently active .wui document." },
			{ "isOpen", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiIsOpenImpl(args, count);
			}, nullptr, 0, 0, "boolean",
				"Check if a .wui document is currently open." },
			{ "rect", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiRectImpl(args, count);
			}, rectParams, 8, 8, "",
				"Draw a filled rounded rectangle with optional border outline." },
			{ "line", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiLineImpl(args, count);
			}, lineParams, 6, 6, "",
				"Draw an antialiased line between two UI points." },
			{ "progressBar", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiProgressBarImpl(args, count);
			}, progressParams, 8, 8, "",
				"Draw a smooth health/mana/progress bar." },
			{ "set", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AccessUiProperty(args, count, false, true);
			}, setPropParams, 3, 3, "boolean",
				"Dynamically override a property on an active .wui document node." },
			{ "get", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AccessUiProperty(args, count, false, false);
			}, getPropParams, 2, 2, "string|nil",
				"Get the effective property value of an active .wui document node." },
			{ "anchor", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiAnchorImpl(args, count);
			}, anchorParams, 3, 3, "table",
				"Calculate auto-anchored screen coordinates for a HUD element (e.g. 'top_center', 'bottom_right')." },
			{ "badge", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiBadgeImpl(args, count);
			}, badgeParams, 4, 4, "table",
				"Draw a styled pill tag / badge for scores, streaks and combos; returns {w, h}." },
			{ "circle", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiCircleImpl(args, count);
			}, circleParams, 6, 6, "",
				"Draw an antialiased filled/outlined circle; perfect for radar dots, gauges, aiming reticles." },
			{ "floatingText", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiFloatingTextImpl(args, count);
			}, floatingTextParams, 7, 4, "boolean",
				"Spawn a 3D world-space floating combat text popup that automatically projects to screen, drifts upward, and fades out." },
			{ "floatingText2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiFloatingText2DImpl(args, count);
			}, floatingText2DParams, 6, 3, "boolean",
				"Spawn a 2D world-space floating combat text popup that automatically projects to screen, drifts upward, and fades out." },
			{ "trail2D", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return UiTrail2DImpl(args, count);
			}, trail2DParams, 3, 1, "boolean",
				"Queue and render a 2D world-space glowing ribbon trail across an array of {x, y} world points." },
			{ "onAction", UiOnActionImpl, onActionParams, 2, 2, "",
				"Claim a document action at script load. The owner is removed on reload or unload." },
			{ "pageInstance", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				NormalizeArgs(args, count);
				const auto* host = UiHost::GetActive();
				const uint64_t id = host && !count ? host->PageInstance(host->Screen()) : 0;
				return id ? ScriptValue::String(std::to_string(id)) : ScriptValue::Nil();
			}, nullptr, 0, 0, "string|nil",
				"Return the main document's decimal page ID, or nil when no document is open." },
			{ "getPage", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AccessUiProperty(args, count, true, false);
			}, pagePropParams, 3, 3, "string|nil",
				"Read the active page's effective property. Missing or expired targets return nil." },
			{ "setPage", [](const ScriptValue* args, std::size_t count) -> ScriptValue
			{
				return AccessUiProperty(args, count, true, true);
			}, pagePropParams, 4, 4, "boolean",
				"Set an override on one live page. Invalid properties, values or expired targets return false." },
		};
		static const ScriptServiceBinding uiTables[] = {
			{ "ui", "Immediate-mode script UI table and declarative .wui document control.",
				uiMethods, sizeof(uiMethods) / sizeof(uiMethods[0]) },
		};
		if (count)
			*count = sizeof(uiTables) / sizeof(uiTables[0]);
		return uiTables;
	}
}
