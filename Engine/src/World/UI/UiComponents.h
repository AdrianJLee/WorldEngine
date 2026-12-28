#pragma once

#include "World/UI/UiDocument.h"

namespace World::UI
{
	// Source layouts and their instances are ordinary .wui or .ui.luau data.
	// Only the per-build working tree is flattened. The authoring tree never
	// gains copies of source internals or resolved values.
	using UiComponentLoader = std::function<bool(const std::string&, UiDocument&, std::string*)>;
	enum class UiComponentKind : uint8_t { Property, Action, Binding, Slot };

	struct UiComponentField
	{
		UiComponentKind Kind = UiComponentKind::Property;
		std::string NodeKey, NodeId, NodeType;
		std::string Name, Label, DefaultValue;
		std::string Override; // Includes stable member identity and the expected type.
	};

	WLD_API bool IsUiComponentInstance(const UiNode& node);
	WLD_API bool IsUiComponentMetadata(std::string_view name);
	WLD_API bool MakeUiComponentDefinition(const UiDocument& page, const UiNode& root,
		UiDocument& definition, std::string* error = nullptr);
	WLD_API bool SetUiComponentPublic(UiNode& node, UiComponentKind kind, const std::string& name,
		bool exposed, std::string* error = nullptr);
	WLD_API bool DescribeUiComponent(const UiDocument& definition, std::vector<UiComponentField>& fields,
		std::string* error = nullptr);
	WLD_API bool MakeUiComponentInstance(const UiDocument& definition, const std::string& logicalPath,
		UiNode& instance, std::string* error = nullptr);
	WLD_API bool SetUiComponentOverride(UiNode& instance, const UiDocument& definition,
		const std::string& field, const std::string& value, std::string* error = nullptr);
	// One independently authored subtree replaces the declared slot's default children.
	WLD_API bool FillUiComponentSlot(UiNode& instance, const UiDocument& definition,
		const std::string& field, UiNode content, std::string* error = nullptr);
	WLD_API bool ResetUiComponentOverride(UiNode& instance, const std::string& field);
	WLD_API bool ExpandUiComponents(UiDocument& workingCopy, std::string* error = nullptr,
		const UiComponentLoader& loader = {});
	WLD_API bool DetachUiComponent(UiDocument& page, const std::string& instanceId,
		std::string* error = nullptr, const UiComponentLoader& loader = {});
}
