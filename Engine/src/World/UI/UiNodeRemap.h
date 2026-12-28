#pragma once

#include "World/UI/UiDocument.h"

namespace World::UI
{
	// Build the entire map before rewriting forward references. Component fields
	// and fills address a separate source document and are deliberately untouched.
	struct WLD_API UiNodeRemap
	{
		std::map<std::string, std::string> Keys, Aliases, LayoutKeys;

		void Bind(const std::string& oldKey, const std::string& oldId, const UiNode& target);
		std::string PropertyName(const std::string& name) const;
		bool Rewrite(UiNode& subtree, std::string* error) const;
		bool Rewrite(UiDocument& document, std::string* error) const;
	};

	WLD_API bool RekeyUiDocument(UiDocument& copy, std::string* error);
}
