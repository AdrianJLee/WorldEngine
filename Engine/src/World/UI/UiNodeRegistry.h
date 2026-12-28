#pragma once

//
//

#include "World/Core/Export.h"
#include "World/WUI/WuiComponentRegistry.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace World::UI
{
	struct UiNodePaintContext;
	struct UiNodeInstance;

	using UiNodePaintFn = void (*)(UiNodePaintContext& context);

	using UiNodeContentSizeFn = bool (*)(const UiNodeInstance& node, glm::vec2& outSize);

	struct UiNodeTypeDesc
	{
		std::string Type;
		std::string ComponentId;
		std::string Role;
		std::vector<std::string> Aliases;
		bool Interactive = false;
		UiNodePaintFn Paint = nullptr;
		std::vector<std::string> ExtraProps;
		UiNodeContentSizeFn ContentSize = nullptr;
		std::string Doc;
		glm::vec2 DefaultSize { 0.0f, 0.0f };
	};

	class WLD_API UiNodeRegistry
	{
	public:
		static bool RegisterType(UiNodeTypeDesc desc, std::string* error = nullptr);

		static const UiNodeTypeDesc* Find(std::string_view type);

		static const std::vector<UiNodeTypeDesc>& All();

		static const Wui::WuiComponentDesc* Component(std::string_view type);

		// Read the existing WUI schema without adding fields to the plugin descriptor.
		static const Wui::WuiComponentProperty* FindProperty(std::string_view type, std::string_view property);
		static bool ValidatePropertyValue(std::string_view type, std::string_view property,
			const std::string& value, std::string* error = nullptr);

		static bool DeclaresProperty(const UiNodeTypeDesc& type, std::string_view property);

		static void EnsureBuiltins();

	private:
		friend struct NativeControlRegistry;
		static std::vector<UiNodeTypeDesc>& Types();
	};

	WLD_API void RegisterBuiltinUiNodeTypes();
}
