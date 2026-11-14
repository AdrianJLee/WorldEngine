#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <string>

namespace World
{
	class Scene;
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	// Luau 通用 Gameplay 全局服务绑定 (Health, SmartObject, Tween, Sprite, Nav, Spline)
	WLD_API bool RegisterGameplayBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	// 服务面 API 描述表, 供运行时注册与存根生成共用
	WLD_API const ScriptServiceBinding* GameplayCoreServiceBindings(std::size_t* count);

	// 每帧推进脚本侧 Tween 补间动画与 Sprite 网格序列帧动画
	WLD_API void TickGameplayScriptKits(Scene& scene, float dt);

	// 场景停止或重置时清理挂起的脚本补间与网格动画状态
	WLD_API void ClearGameplayScriptKits();
}
