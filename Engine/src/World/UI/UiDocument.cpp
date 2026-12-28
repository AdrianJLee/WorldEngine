#include "wldpch.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiNodeRemap.h"
#include "World/UI/UiBehavior.h"

#include <algorithm>
#include <random>
#include <unordered_set>

namespace World::UI
{
	namespace
	{
		std::string NodePath(const std::string& parentPath, const std::string& id)
		{
			return parentPath.empty() ? id : parentPath + "." + id;
		}
	}

	const UiProp* UiNode::FindProp(std::string_view name) const
	{
		for (const UiProp& prop : Props)
		{
			if (prop.Name == name)
				return &prop;
		}
		return nullptr;
	}

	void UiDocument::ApplyTokenOverrides(const std::map<std::string, std::string>& values)
	{
		for (const auto& kv : values)
		{
			if (kv.first.empty())
				continue;

			UiStyleDef* target = nullptr;
			for (UiStyleDef& def : Tokens)
			{
				if (def.Id == kv.first)
				{
					target = &def;
					break;
				}
			}

			if (target == nullptr)
			{
				UiStyleDef def;
				def.Id = kv.first;
				def.Props.push_back(UiProp { "value", kv.second });
				Tokens.push_back(std::move(def));
				continue;
			}

			target->Props.clear();
			target->Props.push_back(UiProp { "value", kv.second });
		}
	}


	void UiDocument::ForEachNode(const std::function<void(UiNode&, const std::string&)>& fn)
	{
		const std::function<void(UiNode&, const std::string&)> visit =
			[&](UiNode& node, const std::string& parentPath)
			{
				const std::string path = NodePath(parentPath, node.Id);
				fn(node, path);
				for (UiNode& child : node.Children)
					visit(child, path);
			};
		for (UiNode& node : Nodes)
			visit(node, std::string());
	}

	void UiDocument::ForEachNode(const std::function<void(const UiNode&, const std::string&)>& fn) const
	{
		const std::function<void(const UiNode&, const std::string&)> visit =
			[&](const UiNode& node, const std::string& parentPath)
			{
				const std::string path = NodePath(parentPath, node.Id);
				fn(node, path);
				for (const UiNode& child : node.Children)
					visit(child, path);
			};
		for (const UiNode& node : Nodes)
			visit(node, std::string());
	}

	const UiNode* UiDocument::FindNode(std::string_view id) const
	{
		const UiNode* found = nullptr;
		ForEachNode([&](const UiNode& node, const std::string&)
		{
			if (!found && node.Id == id)
				found = &node;
		});
		return found;
	}

	std::size_t UiDocument::NodeCount() const
	{
		std::size_t count = 0;
		ForEachNode([&](const UiNode&, const std::string&) { ++count; });
		return count;
	}


	std::string NewUiKey()
	{
		thread_local std::mt19937_64 random{std::random_device{}()};
		std::string key(32, '0');
		constexpr char hex[] = "0123456789abcdef";
		for (size_t i = 0; i < key.size(); i += 16)
		{
			auto word = random();
			for (size_t j = 0; j < 16; ++j, word >>= 4)
				key[i + j] = hex[word & 15];
		}
		key[12] = '4';
		key[16] = hex[8 + (random() & 3)];
		return key;
	}

	void UiNodeRemap::Bind(const std::string& oldKey, const std::string& oldId, const UiNode& target)
	{
		if (!oldKey.empty()) Keys.emplace(oldKey, target.NodeKey);
		if (!oldId.empty() && oldId != target.Id) Aliases.emplace(oldId, target.Id);
		LayoutKeys.emplace(oldKey.empty() ? oldId : oldKey, target.NodeKey.empty() ? target.Id : target.NodeKey);
	}

	std::string UiNodeRemap::PropertyName(const std::string& name) const
	{
		for (const std::string_view prefix : { "responsive.order.", "responsive.hidden.",
			"responsive.compact.order.", "responsive.compact.hidden." })
		{
			if (name.rfind(prefix, 0) != 0) continue;
			const auto it = LayoutKeys.find(name.substr(prefix.size()));
			if (it != LayoutKeys.end()) return std::string(prefix) + it->second;
			break;
		}
		return name;
	}

	bool UiNodeRemap::Rewrite(UiNode& subtree, std::string* error) const
	{
		for (auto& prop : subtree.Props) prop.Name = PropertyName(prop.Name);
		for (auto& event : subtree.On)
		{
			if (event.Command.rfind(kUiStepsPrefix, 0) != 0) continue;
			UiBehaviorSteps steps;
			std::string issue;
			if (!DecodeUiSteps(event.Command, steps, issue))
			{
				if (error) *error = subtree.Id + ": " + issue;
				return false;
			}
			bool changed = false;
			for (auto& step : steps)
			{
				if (step.size() != 4 || step[0] != "set") continue;
				auto& key = step[1];
				if (const auto it = Keys.find(key); it != Keys.end()) key = it->second;
				else if (const auto alias = Aliases.find(key); alias != Aliases.end()) key = alias->second;
				else continue;
				changed = true;
			}
			if (changed) event.Command = EncodeUiSteps(steps);
		}
		for (auto& child : subtree.Children)
			if (!Rewrite(child, error)) return false;
		return true;
	}

	bool UiNodeRemap::Rewrite(UiDocument& document, std::string* error) const
	{
		for (auto& style : document.Styles)
			for (auto& prop : style.Props) prop.Name = PropertyName(prop.Name);
		for (auto& root : document.Nodes)
			if (!Rewrite(root, error)) return false;
		return true;
	}

	bool RekeyUiDocument(UiDocument& copy, std::string* error)
	{
		UiNodeRemap remap;
		copy.DocumentKey = NewUiKey();
		copy.FormatVersion = kUiDocumentIdentityVersion;
		copy.ForEachNode([&](UiNode& node, const std::string&) {
			const auto old = node.NodeKey;
			node.NodeKey = NewUiKey();
			remap.Bind(old, node.Id, node);
		});
		return remap.Rewrite(copy, error);
	}

	void EnsureUiDocumentIdentity(UiDocument& doc)
	{
		if (doc.FormatVersion != 1 && doc.FormatVersion != kUiDocumentIdentityVersion)
			return;
		doc.FormatVersion = kUiDocumentIdentityVersion;
		if (doc.DocumentKey.empty())
			doc.DocumentKey = NewUiKey();
		doc.ForEachNode([](UiNode& node, const std::string&)
		{
			if (node.NodeKey.empty())
				node.NodeKey = NewUiKey();
		});
	}

	bool ValidateUiDocument(const UiDocument& doc, std::vector<UiValidationIssue>* issues)
	{
		bool ok = true;
		std::unordered_set<std::string> seen;

		const auto report = [&](const std::string& path, const std::string& message)
		{
			ok = false;
			if (issues)
				issues->push_back({ path, message });
		};

		std::unordered_set<std::string> keys;
		if (doc.FormatVersion != kUiDocumentFormatVersion && doc.FormatVersion != kUiDocumentIdentityVersion)
			report("", "unsupported UI document version");
		if (doc.FormatVersion == kUiDocumentIdentityVersion && doc.DocumentKey.empty())
			report("", "version 2 requires DocumentKey");
		if (doc.Screen.empty())
			report("", "'Screen' must not be empty");
		if (!std::isfinite(doc.Design.Resolution.x) || !std::isfinite(doc.Design.Resolution.y) ||
			!std::isfinite(doc.Design.Match) || doc.Design.Resolution.x <= 0.0f || doc.Design.Resolution.y <= 0.0f)
			report("", "Design.Resolution must be positive");

		doc.ForEachNode([&](const UiNode& node, const std::string& path)
		{
			if (!IsValidUiNodeId(node.Id))
				report(path, "invalid node Id");
			if (doc.FormatVersion == kUiDocumentIdentityVersion && (node.NodeKey.empty() || !keys.emplace(node.NodeKey).second))
				report(path, "version 2 requires a unique nonempty NodeKey");
			for (auto v : {node.Anchor.Min, node.Anchor.Max, node.Anchor.Pivot, node.Anchor.Size, node.Anchor.Offset})
				if (!std::isfinite(v.x) || !std::isfinite(v.y))
					report(path, "anchor must be finite");
			if (!seen.insert(node.Id).second)
				report(path, "duplicate node Id '" + node.Id + "'");
			if (node.Type.empty())
				report(path, "node Type must not be empty");
			for (const UiProp& prop : node.Props)
			{
				if (prop.Name.empty())
					report(path, "property name must not be empty");
			}
			for (const UiBindingDecl& binding : node.Bind)
			{
				if (binding.Target.empty() || binding.Source.empty())
					report(path, "binding needs both a target and a source");
			}
			for (const UiCommandDecl& command : node.On)
			{
				if (command.Event.empty() || command.Command.empty())
					report(path, "command needs both an event and a command");
			}
			if (node.Layout.Columns < 1)
				report(path, "Layout.Columns must be >= 1");
			if (node.World.Enabled && node.World.Target.empty())
				report(path, "World anchor needs a non-empty Target");
		});

		return ok;
	}


	const std::string* FindUiToken(const UiDocument& doc, std::string_view tokenId, std::string_view propName)
	{
		if (tokenId.empty())
			return nullptr;

		const auto lookup = [&](const std::vector<UiStyleDef>& table) -> const std::string*
		{
			for (const UiStyleDef& def : table)
			{
				if (def.Id != tokenId)
					continue;
				for (const UiProp& prop : def.Props)
				{
					if (prop.Name == propName)
						return &prop.Value;
				}
				if (def.Props.size() == 1)
					return &def.Props.front().Value;
				return nullptr;
			}
			return nullptr;
		};

		if (const std::string* value = lookup(doc.Tokens))
			return value;
		return lookup(doc.Styles);
	}

	UiTokenResult ResolveUiToken(const UiDocument& doc, std::string_view propName, std::string_view value)
	{
		return ResolveUiTokenValue(value, propName,
			[&doc](std::string_view tokenId, std::string_view name)
			{
				return FindUiToken(doc, tokenId, name);
			});
	}

	bool ValidateUiTokens(const UiDocument& doc, std::vector<UiValidationIssue>* issues)
	{
		bool ok = true;
		std::unordered_set<std::string> seen;

		const auto report = [&](const std::string& path, const std::string& message)
		{
			ok = false;
			if (issues)
				issues->push_back({ path, message });
		};

		for (const UiStyleDef& def : doc.Tokens)
		{
			const std::string path = "Tokens[" + (def.Id.empty() ? std::string("?") : def.Id) + "]";
			if (def.Id.empty())
				report(path, "token Id must not be empty");
			else if (!seen.insert(def.Id).second)
				report(path, "duplicate token Id '" + def.Id + "'");
			if (def.Props.empty())
				report(path, "token must declare at least one property");
			for (const UiProp& prop : def.Props)
			{
				if (prop.Name.empty())
					report(path, "token property name must not be empty");
			}
		}

		for (const UiStyleDef& start : doc.Tokens)
		{
			for (const UiProp& prop : start.Props)
			{
				std::vector<std::string> chain;
				if (!start.Id.empty())
					chain.push_back(start.Id);
				std::string current = prop.Value;
				for (int depth = 0; depth < 64; ++depth)
				{
					const std::string_view id = UiTokenRefId(current);
					if (id.empty())
						break;
					if (std::find(chain.begin(), chain.end(), std::string(id)) != chain.end())
					{
						chain.emplace_back(id);
						report("Tokens[" + start.Id + "]", "token cycle: " + FormatUiTokenChain(chain));
						break;
					}
					chain.emplace_back(id);
					const std::string* next = FindUiToken(doc, id, prop.Name);
					if (next == nullptr)
						break;
					current = *next;
				}
			}
		}

		return ok;
	}


	namespace
	{
		bool VecEq(const glm::vec2& a, const glm::vec2& b) { return a.x == b.x && a.y == b.y; }

		bool AnchorEq(const UiAnchor& a, const UiAnchor& b)
		{
			return VecEq(a.Min, b.Min) && VecEq(a.Max, b.Max) && VecEq(a.Pivot, b.Pivot) &&
				VecEq(a.Offset, b.Offset) && VecEq(a.Size, b.Size) &&
				a.RelativeToSafeArea == b.RelativeToSafeArea;
		}

		bool LayoutEq(const UiLayoutSpec& a, const UiLayoutSpec& b)
		{
			if (a.Kind != b.Kind || a.Gap != b.Gap || a.Columns != b.Columns || a.RowMajor != b.RowMajor || a.AutoSize != b.AutoSize)
				return false;
			for (int i = 0; i < 4; ++i)
			{
				if (a.Padding[i] != b.Padding[i])
					return false;
			}
			return true;
		}

		bool PropsEq(const std::vector<UiProp>& a, const std::vector<UiProp>& b)
		{
			if (a.size() != b.size())
				return false;
			for (std::size_t i = 0; i < a.size(); ++i)
			{
				if (a[i].Name != b[i].Name || a[i].Value != b[i].Value)
					return false;
			}
			return true;
		}

		bool NodeEq(const UiNode& a, const UiNode& b)
		{
			if (a.NodeKey != b.NodeKey || a.DisplayName != b.DisplayName ||
				a.Id != b.Id || a.Type != b.Type || !PropsEq(a.Props, b.Props) || !AnchorEq(a.Anchor, b.Anchor) ||
				!LayoutEq(a.Layout, b.Layout) || a.Bind.size() != b.Bind.size() || a.On.size() != b.On.size() ||
				a.Children.size() != b.Children.size())
				return false;
			if (a.World.Enabled != b.World.Enabled || a.World.Target != b.World.Target ||
				a.World.Offset != b.World.Offset || a.World.KeepOnScreen != b.World.KeepOnScreen)
				return false;
			for (std::size_t i = 0; i < a.Bind.size(); ++i)
			{
				if (a.Bind[i].Target != b.Bind[i].Target || a.Bind[i].Source != b.Bind[i].Source)
					return false;
			}
			for (std::size_t i = 0; i < a.On.size(); ++i)
			{
				if (a.On[i].Event != b.On[i].Event || a.On[i].Command != b.On[i].Command)
					return false;
			}
			for (std::size_t i = 0; i < a.Children.size(); ++i)
			{
				if (!NodeEq(a.Children[i], b.Children[i]))
					return false;
			}
			return true;
		}
	}

	bool UiDocumentsEquivalent(const UiDocument& a, const UiDocument& b)
	{
		if (a.FormatVersion != b.FormatVersion || a.DocumentKey != b.DocumentKey || a.Screen != b.Screen || a.Theme != b.Theme)
			return false;
		if (!VecEq(a.Design.Resolution, b.Design.Resolution) || a.Design.ScaleMode != b.Design.ScaleMode ||
			a.Design.Match != b.Design.Match)
			return false;
		if (a.SafeArea.Enabled != b.SafeArea.Enabled || a.SafeArea.Top != b.SafeArea.Top ||
			a.SafeArea.Bottom != b.SafeArea.Bottom || a.SafeArea.Left != b.SafeArea.Left ||
			a.SafeArea.Right != b.SafeArea.Right)
			return false;
		if (a.Parameters.size() != b.Parameters.size() || a.Styles.size() != b.Styles.size() ||
			a.Tokens.size() != b.Tokens.size() || a.Nodes.size() != b.Nodes.size())
			return false;
		for (std::size_t i = 0; i < a.Parameters.size(); ++i)
		{
			if (a.Parameters[i].Name != b.Parameters[i].Name || a.Parameters[i].Type != b.Parameters[i].Type ||
				a.Parameters[i].Default != b.Parameters[i].Default)
				return false;
		}
		for (std::size_t i = 0; i < a.Styles.size(); ++i)
		{
			if (a.Styles[i].Id != b.Styles[i].Id || !PropsEq(a.Styles[i].Props, b.Styles[i].Props))
				return false;
		}
		for (std::size_t i = 0; i < a.Tokens.size(); ++i)
		{
			if (a.Tokens[i].Id != b.Tokens[i].Id || !PropsEq(a.Tokens[i].Props, b.Tokens[i].Props))
				return false;
		}
		for (std::size_t i = 0; i < a.Nodes.size(); ++i)
		{
			if (!NodeEq(a.Nodes[i], b.Nodes[i]))
				return false;
		}
		return true;
	}
}
