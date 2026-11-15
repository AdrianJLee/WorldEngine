#include "wldpch.h"
#include "World/UI/UiNodeRegistry.h"

#include <mutex>
#include <utility>

namespace World::UI
{
	namespace
	{
		bool MatchesName(const UiNodeTypeDesc& type, std::string_view name)
		{
			if (std::string_view(type.Type) == name || std::string_view(type.ComponentId) == name)
				return true;
			for (const std::string& alias : type.Aliases)
			{
				if (std::string_view(alias) == name)
					return true;
			}
			const Wui::WuiComponentDesc* component = Wui::WuiComponentRegistry::Find(type.ComponentId);
			return component != nullptr && std::string_view(component->TypeName) == name;
		}
	}

	std::vector<UiNodeTypeDesc>& UiNodeRegistry::Types()
	{
		static std::vector<UiNodeTypeDesc> types;
		return types;
	}

	namespace
	{
		std::once_flag& BuiltinsOnce()
		{
			static std::once_flag flag;
			return flag;
		}
	}

	void UiNodeRegistry::EnsureBuiltins()
	{
		std::call_once(BuiltinsOnce(), RegisterBuiltinUiNodeTypes);
	}

	bool UiNodeRegistry::RegisterType(UiNodeTypeDesc desc, std::string* error)
	{
		auto fail = [error](std::string message) {
			if (error)
				*error = std::move(message);
			return false;
		};

		if (desc.Type.empty())
			return fail("UI node type name must not be empty");
		if (desc.ComponentId.empty())
			return fail("UI node type '" + desc.Type + "' must reference an existing WuiComponentRegistry id");
		if (Wui::WuiComponentRegistry::Find(desc.ComponentId) == nullptr)
		{
			return fail("UI node type '" + desc.Type + "' references unregistered component id '" +
				desc.ComponentId + "': register the component in WuiComponentRegistry first "
				"(do not invent a parallel control naming)");
		}
		if (desc.Paint == nullptr)
			return fail("UI node type '" + desc.Type + "' must provide a Paint entry point");

		std::vector<UiNodeTypeDesc>& types = Types();
		for (UiNodeTypeDesc& existing : types)
		{
			if (existing.Type == desc.Type)
			{
				existing = std::move(desc);
				return true;
			}
		}
		types.push_back(std::move(desc));
		return true;
	}

	const UiNodeTypeDesc* UiNodeRegistry::Find(std::string_view type)
	{
		EnsureBuiltins();
		for (const UiNodeTypeDesc& candidate : Types())
		{
			if (MatchesName(candidate, type))
				return &candidate;
		}
		return nullptr;
	}

	const std::vector<UiNodeTypeDesc>& UiNodeRegistry::All()
	{
		EnsureBuiltins();
		return Types();
	}

	const Wui::WuiComponentDesc* UiNodeRegistry::Component(std::string_view type)
	{
		const UiNodeTypeDesc* nodeType = Find(type);
		return nodeType != nullptr ? Wui::WuiComponentRegistry::Find(nodeType->ComponentId) : nullptr;
	}

	bool UiNodeRegistry::DeclaresProperty(const UiNodeTypeDesc& type, std::string_view property)
	{
		for (const std::string& extra : type.ExtraProps)
		{
			if (std::string_view(extra) == property)
				return true;
		}
		const Wui::WuiComponentDesc* component = Wui::WuiComponentRegistry::Find(type.ComponentId);
		if (component == nullptr)
			return false;
		for (const Wui::WuiComponentProperty& declared : component->Properties)
		{
			if (std::string_view(declared.Name) == property)
				return true;
		}
		return false;
	}
}
