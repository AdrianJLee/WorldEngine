#include "wldpch.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace World::UI
{
	namespace
	{
		namespace fs = std::filesystem;
		constexpr std::string_view PublicPrefix = "componentPublic.";
		constexpr std::string_view OverridePrefix = "componentOverride.";

		bool Fail(std::string* error, const std::string& message)
		{
			if (error) *error = message;
			return false;
		}

		bool Starts(std::string_view name, std::string_view prefix)
		{
			return name.substr(0, prefix.size()) == prefix;
		}

		std::string Value(const UiNode& node, std::string_view name)
		{
			const auto* prop = node.FindProp(name);
			return prop ? prop->Value : std::string {};
		}

		void Set(UiNode& node, const std::string& name, const std::string& value)
		{
			for (auto& prop : node.Props)
				if (prop.Name == name) { prop.Value = value; return; }
			node.Props.push_back({ name, value });
		}

		void Erase(UiNode& node, const std::string& name)
		{
			node.Props.erase(std::remove_if(node.Props.begin(), node.Props.end(),
				[&](const auto& prop) { return prop.Name == name; }), node.Props.end());
		}

		// Escape delimiters rather than joining aliases or hashing truncated paths.
		std::string Segment(std::string_view input)
		{
			constexpr char digits[] = "0123456789abcdef";
			std::string result;
			for (unsigned char c : input)
			{
				if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
					result += static_cast<char>(c);
				else
				{
					result += '_';
					result += digits[c >> 4];
					result += digits[c & 15];
				}
			}
			return result;
		}

		// The legacy UiCommandEvent has a fixed 64-byte alias field. Keep the
		// full identity in NodeKey, and reject an alias collision at validation.
		std::string RuntimeAlias(std::string_view key)
		{
			uint64_t hash = 14695981039346656037ull;
			for (unsigned char c : key) hash = (hash ^ c) * 1099511628211ull;
			std::string alias = "component#";
			for (int shift = 60; shift >= 0; shift -= 4) alias += "0123456789abcdef"[(hash >> shift) & 15];
			return alias;
		}

		const char* KindName(UiComponentKind kind)
		{
			switch (kind)
			{
			case UiComponentKind::Action: return "action";
			case UiComponentKind::Binding: return "binding";
			case UiComponentKind::Slot: return "slot";
			default: return "property";
			}
		}

		std::string Declaration(UiComponentKind kind, const std::string& name)
		{
			return kind == UiComponentKind::Slot ? "componentSlot" :
				std::string(PublicPrefix) + KindName(kind) + "." + name;
		}

		bool Field(const UiNode& node, UiComponentKind kind, const std::string& name,
			UiComponentField& out, std::string* error)
		{
			if (node.NodeKey.empty() || name.empty() || IsUiComponentInstance(node))
				return Fail(error, node.Id + ": a public field needs a stable source node");
			out.Kind = kind;
			out.NodeId = node.Id;
			out.NodeKey = node.NodeKey;
			out.NodeType = node.Type;
			out.Name = name;
			out.Label = node.Id + " / " + name;
			std::string signature = KindName(kind);
			if (kind == UiComponentKind::Property)
			{
				const auto* prop = node.FindProp(name);
				const auto* type = UiNodeRegistry::Find(node.Type);
				if (!prop || !type || IsUiComponentMetadata(name) || IsUiResponsiveMetadata(name) || !UiNodeRegistry::DeclaresProperty(*type, name))
					return Fail(error, out.Label + ": public property is missing or its control is unavailable");
				out.DefaultValue = prop->Value;
				if (const auto* meta = UiNodeRegistry::FindProperty(node.Type, name))
					signature += std::to_string(static_cast<unsigned>(meta->Type));
			}
			else if (kind == UiComponentKind::Action)
			{
				for (const auto& event : node.On)
					if (event.Event == name) out.DefaultValue = event.Command;
				if (out.DefaultValue.empty()) return Fail(error, out.Label + ": public action no longer exists");
			}
			else if (kind == UiComponentKind::Binding)
			{
				for (const auto& binding : node.Bind)
					if (binding.Target == name) out.DefaultValue = binding.Source;
				if (out.DefaultValue.empty()) return Fail(error, out.Label + ": public binding no longer exists");
			}
			// A slot can be renamed without changing its identity. A different
			// source node or control type must never capture a stale override.
			out.Override = std::string(OverridePrefix) + Segment(node.NodeKey) + "." + Segment(node.Type) +
				"." + signature + (kind == UiComponentKind::Slot ? "" : "." + Segment(name));
			return true;
		}

		bool ValidDocument(const UiDocument& doc, std::string* error)
		{
			std::vector<UiValidationIssue> issues;
			if (ValidateUiDocument(doc, &issues)) return true;
			return Fail(error, issues.empty() ? "Invalid component document" : issues.front().Path + ": " + issues.front().Message);
		}

		bool Matches(const UiNode& instance, const UiDocument& source, std::string* error)
		{
			if (source.Nodes.size() != 1 || Value(instance, "componentKey") != source.DocumentKey ||
				Value(instance, "componentRoot") != source.Nodes.front().NodeKey || instance.Type != source.Nodes.front().Type)
				return Fail(error, instance.Id + ": component document, root key or control type has changed");
			return true;
		}

		bool ValidateOverride(const UiComponentField& field, const std::string& value, std::string* error)
		{
			if (field.Kind == UiComponentKind::Slot) return Fail(error, "A slot requires node content");
			if (field.Kind == UiComponentKind::Property)
				return UiNodeRegistry::ValidatePropertyValue(field.NodeType, field.Name, value, error);
			return value.find_first_not_of(" \r\n\t") != std::string::npos ||
				Fail(error, field.Label + ": command or binding must not be empty");
		}

		bool LogicalPath(const std::string& path, std::string& logical, std::string* error)
		{
			const auto decision = ResolveUiEntry(path, {});
			if (decision.Mode != UiEntryMode::Document || decision.Target.rfind("engine/", 0) == 0)
				return Fail(error, "Component source must be a project-relative .wui or .ui.luau path: " + path);
			logical = decision.Target;
			return true;
		}

		bool LoadSource(const std::string& path, UiDocument& out, std::string* error)
		{
			fs::path logical;
			const auto& root = Paths::AssetRoot();
			return UiDocumentLogicalPath(root, fs::u8path(path), logical, error) &&
				UiDocumentIO::LoadFile(root / logical, out, error);
		}

		struct Definition
		{
			UiDocument Source;
			std::vector<UiComponentField> Fields;
		};

		struct Expansion
		{
			const UiComponentLoader& Loader;
			std::string* Error;
			std::map<std::string, Definition> Definitions;
			std::map<std::string, std::string> Sources;
			std::set<std::string> Stack;
			size_t Remaining = 65536;

			bool Resolve(UiNode& instance, const std::string& scope, size_t depth)
			{
				if (depth > 128 || !Remaining) return Fail(Error, instance.Id + ": component expansion limit exceeded");
				--Remaining;
				if (!IsUiComponentInstance(instance))
				{
					for (const auto& prop : instance.Props)
						if (Starts(prop.Name, OverridePrefix) || prop.Name == "componentFill" ||
							prop.Name == "componentKey" || prop.Name == "componentRoot")
							return Fail(Error, instance.Id + ": orphaned component override or slot");
					instance.Props.erase(std::remove_if(instance.Props.begin(), instance.Props.end(),
						[](const UiProp& prop) { return IsUiComponentMetadata(prop.Name); }), instance.Props.end());
					for (auto& child : instance.Children)
						if (!Resolve(child, scope, depth + 1)) return false;
					return true;
				}

				std::string path;
				if (!LogicalPath(Value(instance, "componentSource"), path, Error)) return false;
				auto [it, inserted] = Definitions.try_emplace(path);
				auto& def = it->second;
				if (inserted)
				{
					const bool loaded = Loader ? Loader(path, def.Source, Error) : LoadSource(path, def.Source, Error);
					if (!loaded || !DescribeUiComponent(def.Source, def.Fields, Error))
						return Fail(Error, instance.Id + " -> " + path + ": " + (Error->empty() ? "load failed" : *Error));
					auto [known, fresh] = Sources.emplace(def.Source.DocumentKey, path);
					if (!fresh && known->second != path)
						return Fail(Error, path + ": duplicate component document key also used by " + known->second);
				}
				if (!Matches(instance, def.Source, Error)) return false;
				if (!Stack.insert(def.Source.DocumentKey).second)
					return Fail(Error, instance.Id + " -> " + path + ": cyclic component reference");
				if (instance.NodeKey.empty() || !instance.On.empty() || !instance.Bind.empty() || !IsDefaultLayout(instance.Layout))
					return Fail(Error, instance.Id + ": only explicitly public fields, slots and placement are editable");
				if (def.Source.NodeCount() > Remaining + 1)
					return Fail(Error, instance.Id + ": component expansion limit exceeded");

				UiNode root = def.Source.Nodes.front();
				std::map<std::string, UiNode*> members;
				const auto index = [&](const auto& self, UiNode& node) -> void
				{
					members.emplace(node.NodeKey, &node);
					for (auto& child : node.Children) self(self, child);
				};
				index(index, root);
				std::map<std::string, const UiComponentField*> fields;
				for (const auto& field : def.Fields) fields.emplace(field.Override, &field);
				std::set<std::string> used;
				for (const auto& prop : instance.Props)
				{
					if (!used.insert(prop.Name).second) return Fail(Error, instance.Id + ": duplicate property " + prop.Name);
					if (prop.Name == "componentSource" || prop.Name == "componentKey" || prop.Name == "componentRoot") continue;
					const auto field = fields.find(prop.Name);
					if (field == fields.end()) return Fail(Error, instance.Id + ": removed, private or incompatible field " + prop.Name);
					const auto& f = *field->second;
					if (!ValidateOverride(f, prop.Value, Error)) return false;
					auto& target = *members.at(f.NodeKey);
					if (f.Kind == UiComponentKind::Property) Set(target, f.Name, prop.Value);
					else if (f.Kind == UiComponentKind::Action)
					{
						for (auto& event : target.On) if (event.Event == f.Name) event.Command = prop.Value;
					}
					else if (f.Kind == UiComponentKind::Binding)
					{
						for (auto& binding : target.Bind) if (binding.Target == f.Name) binding.Source = prop.Value;
					}
				}

				// Validate all fills first. Applying a parent fill can destroy its
				// fallback children, so never use member pointers during replacement.
				std::map<std::string, UiNode> fills;
				for (const auto& child : instance.Children)
				{
					const auto key = Value(child, "componentFill");
					const auto field = fields.find(key);
					if (field == fields.end() || field->second->Kind != UiComponentKind::Slot ||
						!fills.emplace(field->second->NodeKey, child).second)
						return Fail(Error, instance.Id + "/" + child.Id + ": missing, changed or duplicate slot");
				}

				const auto prefix = scope.empty() ? Segment(instance.NodeKey) : scope + "." + Segment(instance.NodeKey);
				std::map<std::string, std::string> aliases, identities;
				const auto remap = [&](const auto& self, const UiNode& node, bool isRoot) -> void
				{
					const auto qualified = isRoot ? instance.NodeKey : prefix + "." + Segment(node.NodeKey);
					identities.emplace(node.NodeKey, qualified);
					aliases.emplace(node.Id, isRoot ? instance.Id : RuntimeAlias(qualified));
					if (!fills.count(node.NodeKey))
						for (const auto& child : node.Children) self(self, child, false);
				};
				remap(remap, root, true);
				const auto prepare = [&](const auto& self, UiNode& node, bool isRoot) -> bool
				{
					const auto key = node.NodeKey;
					if (!UiNodeRegistry::Find(node.Type)) return Fail(Error, path + ": unavailable control " + node.Type);
					if (!isRoot)
					{
						node.NodeKey = prefix + "." + Segment(key);
						node.Id = RuntimeAlias(node.NodeKey);
						node.IdWasGenerated = false;
					}
					for (auto& prop : node.Props)
					{
						for (const std::string_view head : { "responsive.order.", "responsive.hidden.",
							"responsive.compact.order.", "responsive.compact.hidden." })
						{
							if (!Starts(prop.Name, head)) continue;
							const auto member = identities.find(prop.Name.substr(head.size()));
							if (member != identities.end()) prop.Name = std::string(head) + member->second;
							break;
						}
					}
					for (auto& event : node.On)
					{
						if (event.Command.rfind(kUiStepsPrefix, 0) != 0) continue;
						UiBehaviorSteps steps;
						if (!DecodeUiSteps(event.Command, steps, *Error)) return false;
						for (auto& step : steps)
						{
							if (step.empty() || step.front() != "set") continue;
							if (step.size() != 4) return Fail(Error, path + ": invalid set step");
							auto& target = step[1];
							if (const auto found = identities.find(target); found != identities.end()) target = found->second;
							else if (const auto alias = aliases.find(target); alias != aliases.end()) target = alias->second;
							else return Fail(Error, path + ": missing component action target " + target);
						}
						event.Command = EncodeUiSteps(steps);
					}
					// Retain scoped source style and token values even after detaching.
					if (!IsUiComponentInstance(node))
					{
						const auto named = Value(node, "style");
						for (const auto& styleId : { named, node.Type })
							for (const auto& style : def.Source.Styles)
								if (!styleId.empty() && style.Id == styleId)
									for (const auto& prop : style.Props)
										if (!node.FindProp(prop.Name) && !IsUiComponentMetadata(prop.Name)) node.Props.push_back(prop);
						for (auto& prop : node.Props)
							if (!IsUiComponentMetadata(prop.Name) && IsUiTokenRef(prop.Value) &&
								FindUiToken(def.Source, UiTokenRefId(prop.Value), prop.Name))
							{
								const auto resolved = ResolveUiToken(def.Source, prop.Name, prop.Value);
								if (!resolved.Ok) return Fail(Error, path + ": " + resolved.Error);
								prop.Value = resolved.Value;
							}
					}
					if (auto fill = fills.find(key); fill != fills.end())
					{
						Erase(fill->second, "componentFill");
						node.Children.clear();
						node.Children.push_back(std::move(fill->second));
						fills.erase(fill);
					}
					else
						for (auto& child : node.Children) if (!self(self, child, false)) return false;
					return true;
				};
				if (!prepare(prepare, root, true)) return false;
				if (!fills.empty()) return Fail(Error, instance.Id + ": a parent slot hides another filled slot");
				root.Id = instance.Id;
				root.NodeKey = instance.NodeKey;
				root.DisplayName = instance.DisplayName;
				root.IdWasGenerated = instance.IdWasGenerated;
				root.Anchor = instance.Anchor;
				root.World = instance.World;
				// Internal identities have already been qualified once. Nested
				// instances derive their child namespace from that qualified key.
				if (!Resolve(root, {}, depth + 1)) return false;
				Stack.erase(def.Source.DocumentKey);
				instance = std::move(root);
				return true;
			}
		};
	}

	bool IsUiComponentInstance(const UiNode& node)
	{
		return node.FindProp("componentSource") != nullptr;
	}

	bool IsUiComponentMetadata(std::string_view name)
	{
		return name == "componentDefinition" || name == "componentSource" || name == "componentKey" ||
			name == "componentRoot" || name == "componentSlot" || name == "componentFill" ||
			Starts(name, PublicPrefix) || Starts(name, OverridePrefix);
	}

	bool MakeUiComponentDefinition(const UiDocument& page, const UiNode& root, UiDocument& definition, std::string* error)
	{
		if (IsUiComponentInstance(root) || root.FindProp("componentFill"))
			return Fail(error, "Detach this instance or slot content before creating a definition");
		UiDocument copy = page;
		copy.Screen = root.Id;
		copy.DocumentKey = NewUiKey();
		copy.Nodes = { root };
		EnsureUiDocumentIdentity(copy);
		Set(copy.Nodes.front(), "componentDefinition", "1");
		std::vector<UiComponentField> fields;
		if (!DescribeUiComponent(copy, fields, error)) return false;
		definition = std::move(copy);
		return true;
	}

	bool SetUiComponentPublic(UiNode& node, UiComponentKind kind, const std::string& name, bool exposed, std::string* error)
	{
		const auto key = Declaration(kind, name);
		if (!exposed) { Erase(node, key); return true; }
		UiComponentField field;
		if (!Field(node, kind, name, field, error)) return false;
		Set(node, key, kind == UiComponentKind::Slot ? name : "1");
		return true;
	}

	bool DescribeUiComponent(const UiDocument& definition, std::vector<UiComponentField>& fields, std::string* error)
	{
		if (definition.FormatVersion != kUiDocumentIdentityVersion || definition.Nodes.size() != 1 ||
			Value(definition.Nodes.front(), "componentDefinition") != "1" || IsUiComponentInstance(definition.Nodes.front()))
			return Fail(error, "Expected a version 2 component with one definition root");
		if (!ValidDocument(definition, error)) return false;
		std::vector<UiComponentField> result;
		std::set<std::string> contracts;
		bool ok = true;
		definition.ForEachNode([&](const UiNode& node, const std::string&)
		{
			if (!ok) return;
			for (const auto& prop : node.Props)
			{
				if (!Starts(prop.Name, PublicPrefix) && prop.Name != "componentSlot") continue;
				auto kind = UiComponentKind::Slot;
				std::string name = prop.Value;
				if (prop.Name != "componentSlot")
				{
					const auto tag = prop.Name.substr(PublicPrefix.size());
					if (Starts(tag, "property.")) kind = UiComponentKind::Property;
					else if (Starts(tag, "action.")) kind = UiComponentKind::Action;
					else if (Starts(tag, "binding.")) kind = UiComponentKind::Binding;
					else { ok = Fail(error, node.Id + ": unknown public declaration"); return; }
					name = tag.substr(tag.find('.') + 1);
				}
				UiComponentField field;
				if (!Field(node, kind, name, field, error)) { ok = false; return; }
				if (!contracts.insert(field.Override).second) { ok = Fail(error, node.Id + ": duplicate public declaration"); return; }
				result.push_back(std::move(field));
			}
		});
		if (ok) fields = std::move(result);
		return ok;
	}

	bool MakeUiComponentInstance(const UiDocument& definition, const std::string& logicalPath, UiNode& instance, std::string* error)
	{
		std::vector<UiComponentField> fields;
		std::string path;
		if (!LogicalPath(logicalPath, path, error) || !DescribeUiComponent(definition, fields, error)) return false;
		const auto& root = definition.Nodes.front();
		UiNode result;
		result.NodeKey = NewUiKey();
		result.Id = "instance_" + result.NodeKey.substr(0, 12);
		result.Type = root.Type;
		result.DisplayName = root.DisplayName;
		result.Anchor = root.Anchor;
		result.World = root.World;
		result.Props = { { "componentSource", path }, { "componentKey", definition.DocumentKey }, { "componentRoot", root.NodeKey } };
		instance = std::move(result);
		return true;
	}

	bool SetUiComponentOverride(UiNode& instance, const UiDocument& definition, const std::string& field,
		const std::string& value, std::string* error)
	{
		std::vector<UiComponentField> fields;
		if (!Matches(instance, definition, error) || !DescribeUiComponent(definition, fields, error)) return false;
		for (const auto& entry : fields)
			if (entry.Override == field)
			{
				if (!ValidateOverride(entry, value, error)) return false;
				Set(instance, field, value);
				return true;
			}
		return Fail(error, "No matching public component field");
	}

	bool FillUiComponentSlot(UiNode& instance, const UiDocument& definition, const std::string& field,
		UiNode content, std::string* error)
	{
		std::vector<UiComponentField> fields;
		if (!Matches(instance, definition, error) || !DescribeUiComponent(definition, fields, error)) return false;
		for (const auto& entry : fields)
			if (entry.Override == field && entry.Kind == UiComponentKind::Slot)
			{
				if (content.NodeKey.empty() || !IsValidUiNodeId(content.Id) || content.Type.empty())
					return Fail(error, "Slot content must have a stable node key, alias and type");
				Set(content, "componentFill", field);
				for (auto& child : instance.Children)
					if (Value(child, "componentFill") == field) { child = std::move(content); return true; }
				instance.Children.push_back(std::move(content));
				return true;
			}
		return Fail(error, "No matching public slot");
	}

	bool ResetUiComponentOverride(UiNode& instance, const std::string& field)
	{
		if (!Starts(field, OverridePrefix)) return false;
		const auto count = instance.Props.size() + instance.Children.size();
		Erase(instance, field);
		instance.Children.erase(std::remove_if(instance.Children.begin(), instance.Children.end(),
			[&](const auto& child) { return Value(child, "componentFill") == field; }), instance.Children.end());
		return count != instance.Props.size() + instance.Children.size();
	}

	bool ExpandUiComponents(UiDocument& workingCopy, std::string* error, const UiComponentLoader& loader)
	{
		std::string local;
		if (!error) error = &local;
		error->clear();
		bool hasMetadata = false;
		workingCopy.ForEachNode([&](const UiNode& node, const std::string&)
		{
			for (const auto& prop : node.Props) if (IsUiComponentMetadata(prop.Name)) hasMetadata = true;
		});
		if (!hasMetadata) return true;
		if (!ValidDocument(workingCopy, error)) return false;
		auto candidate = workingCopy;
		Expansion expansion { loader, error };
		if (!candidate.DocumentKey.empty()) expansion.Stack.insert(candidate.DocumentKey);
		for (auto& node : candidate.Nodes)
			if (!expansion.Resolve(node, Segment(candidate.DocumentKey), 0)) return false;
		if (!ValidDocument(candidate, error)) return false;
		workingCopy = std::move(candidate);
		return true;
	}

	bool DetachUiComponent(UiDocument& page, const std::string& instanceId, std::string* error, const UiComponentLoader& loader)
	{
		const auto* instance = page.FindNode(instanceId);
		if (!instance || !IsUiComponentInstance(*instance)) return Fail(error, "Select a linked instance to detach");
		UiDocument single = page;
		single.Nodes = { *instance };
		if (!ExpandUiComponents(single, error, loader)) return false;
		auto result = page;
		UiNode* target = nullptr;
		result.ForEachNode([&](UiNode& node, const std::string&) { if (node.Id == instanceId) target = &node; });
		*target = std::move(single.Nodes.front());
		if (!ValidDocument(result, error)) return false;
		page = std::move(result);
		return true;
	}
}
