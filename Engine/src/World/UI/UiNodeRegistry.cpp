#include "wldpch.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiResponsive.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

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

	const Wui::WuiComponentProperty* UiNodeRegistry::FindProperty(std::string_view type, std::string_view property)
	{
		const auto* component = Component(type);
		if (component)
			for (const auto& field : component->Properties)
				if (field.Name == property) return &field;
		return nullptr;
	}

	bool UiNodeRegistry::ValidatePropertyValue(std::string_view type, std::string_view property,
		const std::string& value, std::string* error)
	{
		const auto* node = Find(type);
		const auto reject = [&](const std::string& reason)
		{
			if (error) *error = std::string(type) + "." + std::string(property) + ": " + reason;
			return false;
		};
		if (!node || IsUiComponentMetadata(property) || IsUiResponsiveMetadata(property) || !DeclaresProperty(*node, property))
			return reject("property is not declared by the control");
		const auto* field = FindProperty(type, property);
		if (!field || IsUiTokenRef(value)) return true;
		using Kind = Wui::WuiComponentProperty::Kind;
		switch (field->Type)
		{
		case Kind::Bool:
			if (value == "1" || value == "0" || value == "true" || value == "false") return true;
			return reject("expected true or false");
		case Kind::Int:
		case Kind::Float:
		{
			char* end = nullptr;
			const double number = std::strtod(value.c_str(), &end);
			if (end == value.c_str() || end != value.c_str() + value.size() || !std::isfinite(number) ||
				(field->Type == Kind::Int && std::trunc(number) != number)) return reject("invalid number");
			if (field->Max > field->Min && (number < field->Min || number > field->Max))
				return reject("outside " + std::to_string(field->Min) + " .. " + std::to_string(field->Max) + field->Unit);
			return true;
		}
		case Kind::Enum:
			if (std::find(field->Options.begin(), field->Options.end(), value) != field->Options.end()) return true;
			return reject("unknown option");
		case Kind::Color:
		{
			Wui::WuiColor parsed;
			if (Wui::ParseComponentColor(value, parsed)) return true;
			return reject("invalid color");
		}
		case Kind::Size2:
		{
			float width = 0, height = 0;
			if (Wui::ParseComponentSize(value, width, height) && std::isfinite(width) && std::isfinite(height)
				&& width >= 0 && height >= 0) return true;
			return reject("invalid size");
		}
		case Kind::Text: return true;
		}
		return reject("unsupported property kind");
	}

	bool UiNodeRegistry::DeclaresProperty(const UiNodeTypeDesc& type, std::string_view property)
	{
		if (IsUiComponentMetadata(property) || IsUiResponsiveMetadata(property)) return true;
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
