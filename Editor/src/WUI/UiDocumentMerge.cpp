#include "WUI/UiDocumentMerge.h"
#include "World/UI/UiBinding.h"
#include "World/UI/UiNodeRegistry.h"

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <sstream>
#include <type_traits>

namespace World
{
	namespace
	{
		using namespace UI;
		using Order = std::vector<std::string>;
		using Values = std::map<std::string, std::string>;

		std::string Describe(const std::string& s) { return s.empty() ? "\"\"" : s; }
		std::string Describe(const std::optional<std::string>& s) { return s ? Describe(*s) : "<unset>"; }
		std::string Describe(const Order& order)
		{
			std::string text;
			for (const auto& id : order) text += (text.empty() ? "" : " → ") + id;
			return text.empty() ? "[]" : text;
		}
		std::string Describe(const Values& values)
		{
			std::string text;
			for (const auto& [name, value] : values)
				text += (text.empty() ? "" : "\n") + name + " = " + Describe(value);
			return text.empty() ? "<unset>" : text;
		}
		template<class T> std::string Describe(T v)
		{
			if constexpr (std::is_enum_v<T>) return std::to_string(static_cast<int>(v));
			else if constexpr (std::is_same_v<T, bool>) return v ? "true" : "false";
			else { std::ostringstream out; out.precision(9); out << v; return out.str(); }
		}

		std::string NodeId(const UiNode& node) { return node.NodeKey.empty() ? node.Id : node.NodeKey; }

		struct Tree
		{
			std::map<std::string, const UiNode*> Nodes;
			std::map<std::string, std::string> Parents;
			std::map<std::string, Order> Children;
			Order Keys;
			bool Unique = true;

			void Index(const std::vector<UiNode>& list, const std::string& parent)
			{
				for (const auto& node : list)
				{
					const auto key = NodeId(node);
					if (key.empty() || !Nodes.emplace(key, &node).second) { Unique = false; continue; }
					Keys.push_back(key);
					Parents[key] = parent;
					Children[parent].push_back(key);
					Index(node.Children, key);
				}
			}

			const UiNode* Get(const std::string& id) const
			{
				const auto found = Nodes.find(id);
				return found == Nodes.end() ? nullptr : found->second;
			}
		};

		Order Union(const Order& a, const Order& b, const Order& c)
		{
			Order all;
			std::set<std::string> seen;
			for (auto* keys : { &a, &b, &c })
				for (const auto& key : *keys)
					if (seen.insert(key).second) all.push_back(key);
			return all;
		}

		bool EqualNode(const UiNode* a, const UiNode* b)
		{
			if (!a || !b) return a == b;
			UiDocument x, y;
			x.Nodes.push_back(*a);
			y.Nodes.push_back(*b);
			return UiDocumentsEquivalent(x, y);
		}

		std::string Summary(const UiNode* n)
		{
			if (!n) return "<deleted>";
			std::string label = n->Type + " " + n->Id;
			for (const auto& b : n->Bind) label += "  " + b.Target + " ← " + b.Source;
			for (const auto& p : n->Props) label += "  " + p.Name + " = " + Describe(p.Value);
			for (const auto& on : n->On) label += "  " + on.Event + " → " + on.Command;
			label += "  (" + Describe(n->Anchor.Offset.x) + ", " + Describe(n->Anchor.Offset.y) + ")";
			return label;
		}

		bool SameBehavior(const UiNode& a, const UiNode& b)
		{
			const auto same = [](const auto& left, const auto& right, auto key, auto value)
			{
				return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
					[&](const auto& l, const auto& r) { return l.*key == r.*key && l.*value == r.*value; });
			};
			return same(a.Props, b.Props, &UiProp::Name, &UiProp::Value)
				&& same(a.Bind, b.Bind, &UiBindingDecl::Target, &UiBindingDecl::Source)
				&& same(a.On, b.On, &UiCommandDecl::Event, &UiCommandDecl::Command);
		}

		struct Merger
		{
			UiMergeResult Result;
			const UiMergeChoices& Choices;
			explicit Merger(const UiMergeChoices& choices) : Choices(choices) {}

			bool Candidate(const std::string& path, const std::string& base,
				const std::string& current, const std::string& candidate)
			{
				auto choice = Choices.find(path);
				if (choice != Choices.end()) return choice->second == UiMergeChoice::Candidate;
				Result.Conflicts.push_back({ path, base, current, candidate });
				return false;
			}

			template<class T> T Pick(const std::string& path, const T& a, const T& b, const T& c)
			{
				if (b == c || a == c) return b;
				if (a == b) return c;
				return Candidate(path, Describe(a), Describe(b), Describe(c)) ? c : b;
			}

			// Sampling a sprite changes the meaning of its texture/skin path.
			// Compare the entire source, including missing fields, for each visual state.
			std::map<std::string, size_t> Resources(const std::string& path,
				const Values (&maps)[3], bool image)
			{
				std::map<std::string, std::array<Values, 3>> states;
				for (size_t side = 0; side != 3; ++side)
				{
					for (const auto& [key, value] : maps[side])
					{
						const auto name = key.substr(0, key.find('.'));
						if (name == "sprite" || name == "atlas" ||
							(image ? name == "texture" || name == "textureId" : name == "skin"))
							states[key.substr(name.size())][side].emplace(key, value);
					}
				}
				std::map<std::string, size_t> selected;
				for (const auto& [state, group] : states)
				{
					size_t side = 1;
					if (group[1] != group[2] && group[0] != group[2] &&
						(group[0] == group[1] || Candidate(path + "Resource" + state,
							Describe(group[0]), Describe(group[1]), Describe(group[2]))))
						side = 2;
					for (const auto& fields : group)
						for (const auto& entry : fields) selected[entry.first] = side;
				}
				return selected;
			}

			template<class T> std::vector<T> Fields(const std::string& path, const std::vector<T>& a,
				const std::vector<T>& b, const std::vector<T>& c, std::string T::*name, std::string T::*value,
				const UiNode* owner = nullptr)
			{
				std::map<std::string, std::string> maps[3];
				Order order;
				std::set<std::string> seen;
				int side = 0;
				for (auto* data : { &a, &b, &c })
				{
					for (const auto& entry : *data)
					{
						const auto& key = entry.*name;
						if (!maps[side].emplace(key, entry.*value).second) Result.Error = "Duplicate field: " + path + key;
						if (seen.insert(key).second) order.push_back(key);
					}
					++side;
				}
				// A producer may remove and reinsert the resource properties in a
				// different order. Keep the author's ordering for a one-sided edit.
				if (owner && (maps[0] == maps[2] || maps[1] == maps[2])) return b;
				if (owner && maps[0] == maps[1]) return c;
				const auto selected = owner ? Resources(path, maps, owner->Type == "Image")
					: std::map<std::string, size_t>();
				std::vector<T> merged;
				for (const auto& key : order)
				{
					auto get = [&](size_t i) -> std::optional<std::string>
					{
						const auto found = maps[i].find(key);
						if (found == maps[i].end()) return std::nullopt;
						return found->second;
					};
					const auto original = get(0), current = get(1), candidate = get(2);
					const auto resource = selected.find(key);
					auto v = resource == selected.end() ? Pick(path + key, original, current, candidate)
						: get(resource->second);
					if constexpr (std::is_same_v<T, UiBindingDecl>)
					{
						UiBindingSource parsed;
						if (v && v != original && !UiBinding::Parse(*v, parsed))
						{
							const std::string issue = path + key + " (invalid binding)";
							v = Candidate(issue, Describe(original), Describe(current), Describe(candidate)) ? candidate : current;
							if (v && !UiBinding::Parse(*v, parsed)) Result.Error = issue;
						}
					}
					if (v) merged.push_back(T { key, *v });
				}
				return merged;
			}

			UiNode MergeNode(const std::string& p, const UiNode& a, const UiNode& b, const UiNode& c)
			{
				UiNode node = b;
				node.Children.clear();
#define UI_PICK(field) node.field = Pick(p + #field, a.field, b.field, c.field)
				// Id also participates in a document-wide uniqueness constraint.
				// Resolve competing aliases together once we know the surviving nodes.
				node.Id = b.Id == a.Id ? c.Id : b.Id;
				UI_PICK(DisplayName);
				UI_PICK(Anchor.Min.x); UI_PICK(Anchor.Min.y);
				UI_PICK(Anchor.Max.x); UI_PICK(Anchor.Max.y);
				UI_PICK(Anchor.Pivot.x); UI_PICK(Anchor.Pivot.y);
				UI_PICK(Anchor.Offset.x); UI_PICK(Anchor.Offset.y);
				UI_PICK(Anchor.Size.x); UI_PICK(Anchor.Size.y);
				UI_PICK(Anchor.RelativeToSafeArea);
				UI_PICK(Layout.Kind); UI_PICK(Layout.Gap); UI_PICK(Layout.Columns);
				UI_PICK(Layout.RowMajor); UI_PICK(Layout.AutoSize);
				UI_PICK(Layout.Padding[0]); UI_PICK(Layout.Padding[1]);
				UI_PICK(Layout.Padding[2]); UI_PICK(Layout.Padding[3]);
				UI_PICK(World.Enabled); UI_PICK(World.Target); UI_PICK(World.KeepOnScreen);
				UI_PICK(World.Offset.x); UI_PICK(World.Offset.y); UI_PICK(World.Offset.z);
#undef UI_PICK
				// A type change and an edit to its actions, bindings or properties
				// are not independent, even when their serialized keys differ.
				if (b.Type != c.Type && ((a.Type != b.Type && a.Type != c.Type) ||
					(a.Type != b.Type && !SameBehavior(a, c)) || (a.Type != c.Type && !SameBehavior(a, b))))
				{
					const auto& selected = Candidate(p + "Type / Props / Bind / On", Summary(&a),
						Summary(&b), Summary(&c)) ? c : b;
					node.Type = selected.Type;
					node.Props = selected.Props;
					node.Bind = selected.Bind;
					node.On = selected.On;
				}
				else
				{
					node.Type = Pick(p + "Type", a.Type, b.Type, c.Type);
					node.Props = Fields(p + "Props.", a.Props, b.Props, c.Props, &UiProp::Name, &UiProp::Value, &node);
					node.Bind = Fields(p + "Bind.", a.Bind, b.Bind, c.Bind, &UiBindingDecl::Target, &UiBindingDecl::Source);
					node.On = Fields(p + "On.", a.On, b.On, c.On, &UiCommandDecl::Event, &UiCommandDecl::Command);
				}
				if (node.Type != a.Type || !SameBehavior(node, a))
				{
					const auto* type = UiNodeRegistry::Find(node.Type);
					if (type && !type->Interactive && std::any_of(node.On.begin(), node.On.end(),
						[](const UiCommandDecl& binding) { return binding.Event == "Click"; }))
						Result.Error = p + "On.Click is incompatible with " + node.Type;
				}
				return node;
			}

			template<class T> std::vector<T> Definitions(const std::string& path, const std::vector<T>& a,
				const std::vector<T>& b, const std::vector<T>& c, std::string T::*name)
			{
				std::map<std::string, const T*> index[3];
				Order keys[3];
				size_t side = 0;
				for (auto* values : { &a, &b, &c })
				{
					for (const auto& entry : *values)
					{
						if (!index[side].emplace(entry.*name, &entry).second) Result.Error = "Duplicate " + path + entry.*name;
						keys[side].push_back(entry.*name);
					}
					++side;
				}
				auto summary = [](const T* value)
				{
					if (!value) return std::string("<unset>");
					UiDocument item;
					if constexpr (std::is_same_v<T, UiParamDecl>) item.Parameters.push_back(*value);
					else item.Styles.push_back(*value);
					return UiDocumentIO::Serialize(item);
				};
				std::vector<T> merged;
				for (const auto& key : Union(keys[0], keys[1], keys[2]))
				{
					auto* x = index[0][key], *y = index[1][key], *z = index[2][key];
					if (!x || !y || !z)
					{
						const auto chosen = Pick(path + key, summary(x), summary(y), summary(z));
						if (chosen != "<unset>") merged.push_back(chosen == summary(y) ? *y : *z);
						continue;
					}
					T entry = *y;
					if constexpr (std::is_same_v<T, UiParamDecl>)
					{
						entry.Type = Pick(path + key + ".Type", x->Type, y->Type, z->Type);
						entry.Default = Pick(path + key + ".Default", x->Default, y->Default, z->Default);
					}
					else entry.Props = Fields(path + key + ".Props.", x->Props, y->Props, z->Props, &UiProp::Name, &UiProp::Value);
					merged.push_back(std::move(entry));
				}
				return merged;
			}


			void ResolveAliases(const Tree& a, const Tree& b, const Tree& c, std::map<std::string, UiNode>& nodes)
			{
				// A rename on each side can collide even when neither field alone
				// conflicts. Follow the alternative aliases too so a choice cannot
				// introduce a second collision (for example, a chain of renames).
				std::map<std::string, std::set<std::string>> owners;
				std::set<std::string> used, conflicts;
				for (const auto& [key, node] : nodes)
				{
					const auto *x = a.Get(key), *y = b.Get(key), *z = c.Get(key);
					if (!used.insert(node.Id).second || (x && y && z && x->Id != y->Id &&
						x->Id != z->Id && y->Id != z->Id))
						conflicts.insert(key);
					for (const auto* side : { y, z })
						if (side) owners[side->Id].insert(key);
				}
				std::set<std::string> visited;
				for (const auto& start : conflicts)
				{
					if (!visited.insert(start).second) continue;
					Order group { start };
					for (size_t i = 0; i < group.size(); ++i)
					{
						for (const auto* side : { b.Get(group[i]), c.Get(group[i]) })
							if (side)
								for (const auto& other : owners.at(side->Id))
									if (visited.insert(other).second) group.push_back(other);
					}
					std::sort(group.begin(), group.end());
					Values original;
					for (const auto& key : group)
						original[key] = a.Get(key) ? a.Get(key)->Id : "<new>";
					auto alternatives = [&](const Tree& tree)
					{
						Values ids;
						std::set<std::string> taken;
						for (const auto& key : group)
							if (const auto* side = tree.Get(key))
							{
								ids[key] = side->Id;
								taken.insert(side->Id);
							}
						// Independently added nodes have no old Id to restore. Show a
						// unique alternative explicitly, retaining both nodes and edits.
						for (const auto& key : group)
						{
							if (ids.count(key)) continue;
							const auto& id = nodes.at(key).Id;
							std::string next = id;
							for (size_t suffix = 2; taken.count(next); ++suffix)
							{
								next = id + "_" + std::to_string(suffix);
								if (owners.count(next)) taken.insert(next);
							}
							ids[key] = next;
							taken.insert(next);
						}
						return ids;
					};
					const auto current = alternatives(b), candidate = alternatives(c);
					const auto path = "Id [" + Describe(group) + "]";
					const auto& selected = Candidate(path, Describe(original), Describe(current), Describe(candidate))
						? candidate : current;
					for (const auto& [key, id] : selected) nodes.at(key).Id = id;
				}
			}

			void MergeTree(const UiDocument& base, const UiDocument& ours, const UiDocument& theirs)
			{
				Tree a, b, c;
				a.Index(base.Nodes, {}); b.Index(ours.Nodes, {}); c.Index(theirs.Nodes, {});
				if (!a.Unique || !b.Unique || !c.Unique) { Result.Error = "Missing or duplicate UI keys"; return; }
				std::map<std::string, UiNode> nodes;
				std::map<std::string, std::string> parents;
				std::map<std::string, Tree*> resolvedSubtrees;
				const auto keys = Union(a.Keys, b.Keys, c.Keys);
				for (const auto& id : keys)
				{
					const auto *x = a.Get(id), *y = b.Get(id), *z = c.Get(id);
					const auto* label = y ? y : (z ? z : x);
					const std::string path = label->Id + " [" + id + "].";
					if (x && y && z)
					{
						nodes[id] = MergeNode(path, *x, *y, *z);
						parents[id] = Pick(path + "Parent", a.Parents[id], b.Parents[id], c.Parents[id]);
						continue;
					}
					Tree* winner = nullptr;
					for (auto* tree : { &a, &b, &c })
					{
						if (!tree->Get(id)) continue;
						auto it = resolvedSubtrees.find(tree->Parents[id]);
						if (it != resolvedSubtrees.end()) { winner = it->second; break; }
					}
					if (!winner)
					{
						const auto same = [&](Tree& u, Tree& v)
						{
							return EqualNode(u.Get(id), v.Get(id)) && u.Parents[id] == v.Parents[id];
						};
						if (same(b, c) || same(a, c)) winner = &b;
						else if (same(a, b)) winner = &c;
						else winner = Candidate(path + "Subtree", Summary(x), Summary(y), Summary(z)) ? &c : &b;
					}
					resolvedSubtrees[id] = winner;
					if (const auto* picked = winner->Get(id))
					{
						nodes[id] = *picked;
						nodes[id].Children.clear();
						parents[id] = winner->Parents[id];
					}
				}

				ResolveAliases(a, b, c, nodes);
				auto valid = [&]()
				{
					for (const auto& entry : parents)
					{
						std::set<std::string> visited;
						for (std::string key = entry.first; !key.empty(); key = parents.at(key))
							if (!parents.count(key) || !visited.insert(key).second) return false;
					}
					return true;
				};
				if (!valid())
				{
					const auto topology = [](const Tree& t)
					{
						std::string text;
						for (const auto& key : t.Keys)
							text += t.Get(key)->Id + " → " + (t.Parents.at(key).empty() ? "/" : t.Get(t.Parents.at(key))->Id) + "  ";
						return text;
					};
					Tree& winner = Candidate("Hierarchy (missing parent or cycle)", topology(a), topology(b), topology(c)) ? c : b;
					for (auto& entry : parents)
						if (winner.Get(entry.first)) entry.second = winner.Parents[entry.first];
					if (!valid()) { Result.Error = "Resolve the missing parent before applying the hierarchy"; return; }
				}

				// Reorder common siblings independently of insertion/deletion. Insert
				// a new sibling beside its nearest surviving predecessor from that side.
				std::map<std::string, Order> children;
				for (const auto& key : keys)
					if (nodes.count(key)) children[parents[key]].push_back(key);
				for (auto& [parent, list] : children)
				{
					auto common = [&](Tree& tree)
					{
						Order order;
						for (const auto& key : tree.Children[parent])
							if (nodes.count(key) && parents[key] == parent && a.Get(key) && b.Get(key) && c.Get(key)
								&& a.Parents[key] == parent && b.Parents[key] == parent && c.Parents[key] == parent)
								order.push_back(key);
						return order;
					};
					Order order = Pick("Children[" + parent + "]", common(a), common(b), common(c));
					std::set<std::string> placed(order.begin(), order.end());
					for (const Order* source : { &b.Children[parent], &c.Children[parent], &list })
					{
						std::string previous;
						for (const auto& key : *source)
						{
							if (!nodes.count(key) || parents[key] != parent) continue;
							if (placed.insert(key).second)
							{
								const auto at = previous.empty() ? order.begin() :
									std::next(std::find(order.begin(), order.end(), previous));
								order.insert(at, key);
							}
							previous = key;
						}
					}
					list = std::move(order);
				}

				std::function<void(const std::string&, std::vector<UiNode>&)> build =
					[&](const std::string& parent, std::vector<UiNode>& target)
					{
						for (const auto& key : children[parent])
						{
							target.emplace_back(std::move(nodes.at(key)));
							build(key, target.back().Children);
						}
					};
				build({}, Result.Document.Nodes);
			}

			void Merge(const UiDocument& a, const UiDocument& b, const UiDocument& c)
			{
				auto& doc = Result.Document;
				if (a.DocumentKey != b.DocumentKey || a.DocumentKey != c.DocumentKey ||
					a.FormatVersion != b.FormatVersion || a.FormatVersion != c.FormatVersion)
				{
					auto describe = [](const UiDocument& d)
					{
						return d.Screen + "  v" + std::to_string(d.FormatVersion) + "  " + d.DocumentKey;
					};
					doc = Candidate("DocumentIdentity", describe(a), describe(b), describe(c)) ? c : b;
					return;
				}
				doc.FormatVersion = b.FormatVersion;
				doc.DocumentKey = b.DocumentKey;
#define UI_PICK(field) doc.field = Pick(#field, a.field, b.field, c.field)
				UI_PICK(Screen); UI_PICK(Theme);
				UI_PICK(Design.Resolution.x); UI_PICK(Design.Resolution.y);
				UI_PICK(Design.Match); UI_PICK(Design.ScaleMode);
				UI_PICK(SafeArea.Enabled); UI_PICK(SafeArea.Left); UI_PICK(SafeArea.Top);
				UI_PICK(SafeArea.Right); UI_PICK(SafeArea.Bottom);
#undef UI_PICK
				doc.Parameters = Definitions("Parameters.", a.Parameters, b.Parameters, c.Parameters, &UiParamDecl::Name);
				doc.Styles = Definitions("Styles.", a.Styles, b.Styles, c.Styles, &UiStyleDef::Id);
				doc.Tokens = Definitions("Tokens.", a.Tokens, b.Tokens, c.Tokens, &UiStyleDef::Id);
				MergeTree(a, b, c);
				std::vector<UiValidationIssue> issues;
				if (Result.Error.empty() && (!ValidateUiDocument(doc, &issues) || !ValidateUiTokens(doc, &issues)))
				{
					Result.Error = issues.empty() ? "Invalid merged document" : issues.front().Path + " " + issues.front().Message;
				}
			}
		};
	}

	UiMergeResult MergeUiDocuments(const UI::UiDocument& base, const UI::UiDocument& current,
		const UI::UiDocument& candidate, const UiMergeChoices& choices)
	{
		Merger merger(choices);
		merger.Merge(base, current, candidate);
		return std::move(merger.Result);
	}
}
