#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <string>

namespace World
{
	class Scene;
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	namespace Wui { class WuiContext; }

	WLD_API bool RegisterUiBindings(ScriptBindingContext& bindings, std::string* error = nullptr);
	WLD_API const ScriptServiceBinding* ScriptUiBindings(std::size_t* count);

	WLD_API void PushScriptUiContext(Wui::WuiContext& context, const char* idPrefix);
	WLD_API void PopScriptUiContext();
	WLD_API void DrawScriptFloatingTextsAndTrails(Scene& scene, Wui::WuiContext& context);

	class ScriptUiScope
	{
	public:
		ScriptUiScope(Wui::WuiContext& context, const std::string& idPrefix)
		{
			PushScriptUiContext(context, idPrefix.c_str());
		}
		~ScriptUiScope() { PopScriptUiContext(); }

		ScriptUiScope(const ScriptUiScope&) = delete;
		ScriptUiScope& operator=(const ScriptUiScope&) = delete;
		ScriptUiScope(ScriptUiScope&&) = delete;
		ScriptUiScope& operator=(ScriptUiScope&&) = delete;
	};
}
