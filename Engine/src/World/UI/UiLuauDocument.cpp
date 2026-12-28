#include "wldpch.h"
#include "World/UI/UiNodeRemap.h"
#include "World/UI/UiLuauDocument.h"

#include <Luau/Allocator.h>
#include <Luau/Ast.h>
#include <Luau/Parser.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <map>
#include <stdexcept>
#include <unordered_set>

namespace World::UI
{
	namespace
	{
		using Expr = Luau::AstExpr;
		using Table = Luau::AstExprTable;
		using Value = YAML::Node;

		std::string StringOf(Expr* expr)
		{
			if (auto* value = expr ? expr->as<Luau::AstExprConstantString>() : nullptr)
				return std::string(value->value.data, value->value.size);
			throw std::runtime_error("UI declarations require literal string keys");
		}

		bool Sequence(std::string_view key)
		{
			return key == "Nodes" || key == "Children" || key == "Parameters" || key == "Styles"
				|| key == "Tokens" || key == "Resolution" || key == "Insets" || key == "Padding"
				|| key == "Min" || key == "Max" || key == "Pivot" || key == "Offset" || key == "Size";
		}

		std::string Quote(std::string_view value)
		{
			std::string result = "\"";
			for (unsigned char ch : value)
			{
				if (ch == '\\' || ch == '"') result += '\\';
				if (ch < 32 || ch == 127)
				{
					result += '\\';
					result += char('0' + ch / 100);
					result += char('0' + ch / 10 % 10);
					result += char('0' + ch % 10);
				}
				else result += static_cast<char>(ch);
			}
			return result + '"';
		}

		std::string Key(const std::string& name)
		{
			static const std::unordered_set<std::string> keywords { "and", "break", "do", "else", "elseif",
				"end", "false", "for", "function", "if", "in", "local", "nil", "not", "or", "repeat",
				"return", "then", "true", "until", "while" };
			if (!name.empty() && name.front() != '_' && !(name.front() >= '0' && name.front() <= '9')
				&& name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789") == std::string::npos
				&& !keywords.count(name))
				return name;
			return "[" + Quote(name) + "]";
		}

		bool Same(const Value& a, const Value& b)
		{
			if (!a || !b) return !a && !b;
			if (a.Type() != b.Type() || a.size() != b.size()) return false;
			if (a.IsScalar()) return a.Scalar() == b.Scalar();
			if (a.IsSequence())
			{
				for (size_t i = 0; i < a.size(); ++i) if (!Same(a[i], b[i])) return false;
			}
			else if (a.IsMap())
			{
				for (const auto& field : a)
					if (!Same(field.second, b[field.first.Scalar()])) return false;
			}
			return true;
		}

		std::string Identity(const Value& node)
		{
			if (!node.IsMap()) return {};
			for (const char* key : { "NodeKey", "Id", "Name" })
				if (const Value value = node[key]) return value.Scalar();
			return {};
		}

		// In v1 an alias is the only persistent identifier. A single missing
		// alias and a single new one can be treated as a rename only when the
		// complete subtree otherwise matches, including bindings and actions.
		bool IsLegacyRename(const UiNode& original, const UiNode& edited, bool upgrading)
		{
			UiDocument before, after;
			before.Nodes.push_back(original);
			after.Nodes.push_back(edited);
			after.Nodes.front().Id = original.Id;
			if (upgrading)
			{
				const auto clearKey = [](UiNode& node, const std::string&) { node.NodeKey.clear(); };
				before.ForEachNode(clearKey);
				after.ForEachNode(clearKey);
			}
			return UiDocumentsEquivalent(before, after);
		}

		struct Source
		{
			std::string_view Text;
			std::vector<size_t> Lines;
			std::map<size_t, size_t> Comments;
			Luau::Allocator Allocator;
			Luau::AstNameTable Names { Allocator };
			Table* Root = nullptr;
			std::map<std::string, std::pair<Expr*, Value>> Nodes;
			UiNodeRemap Remap;
			std::string Eol;

			explicit Source(std::string_view source) : Text(source),
				Eol(source.find("\r\n") == std::string_view::npos ? "\n" : "\r\n")
			{
				const size_t bom = source.substr(0, 3) == "\xef\xbb\xbf" ? 3 : 0;
				Lines.push_back(bom);
				for (size_t i = bom; i < source.size(); ++i)
					if (source[i] == '\n') Lines.push_back(i + 1);
				if (source.size() == bom || source.find('\0') != std::string_view::npos)
					throw std::runtime_error("Empty layout or embedded NUL in source");
				Luau::ParseOptions options;
				options.captureComments = true;
				const auto parsed = Luau::Parser::parse(source.data() + bom, source.size() - bom, Names, Allocator, options);
				if (!parsed.errors.empty())
				{
					const auto& first = parsed.errors.front();
					throw std::runtime_error("Luau line " + std::to_string(first.getLocation().begin.line + 1)
						+ ": " + first.getMessage());
				}
				for (const auto& comment : parsed.commentLocations)
					Comments.emplace(Offset(comment.location.begin), Offset(comment.location.end));
				if (parsed.root && parsed.root->body.size)
				{
					auto* ret = parsed.root->body.data[parsed.root->body.size - 1]->as<Luau::AstStatReturn>();
					if (ret && ret->list.size == 1) Root = ret->list.data[0]->as<Table>();
				}
				if (!Root) throw std::runtime_error("Expected a final return of one literal UI table");
			}

			size_t Offset(Luau::Position p) const
			{
				const size_t result = Lines.at(p.line) + p.column;
				if (result > Text.size()) throw std::runtime_error("Invalid Luau source range");
				return result;
			}

			size_t Begin(Expr* e) const { return Offset(e->location.begin); }
			size_t End(Expr* e) const { return Offset(e->location.end); }
			std::string Slice(Expr* e) const { return std::string(Text.substr(Begin(e), End(e) - Begin(e))); }

			Value Read(Expr* expr, std::string_view key = {}, unsigned depth = 0)
			{
				if (depth > 128) throw std::runtime_error("UI declaration nesting exceeds 128 levels");
				if (auto* table = expr->as<Table>())
				{
					const bool list = Sequence(key);
					Value node(list ? YAML::NodeType::Sequence : YAML::NodeType::Map);
					std::unordered_set<std::string> keys;
					for (const auto& item : table->items)
					{
						if (list != (item.key == nullptr))
							throw std::runtime_error("Expected " + std::string(list ? "a list" : "named fields")
								+ " at line " + std::to_string(item.value->location.begin.line + 1));
						if (list) node.push_back(Read(item.value, {}, depth + 1));
						else
						{
							const std::string name = StringOf(item.key);
							if (!keys.insert(name).second)
								throw std::runtime_error("Duplicate UI declaration field: " + name);
							node[name] = Read(item.value, name, depth + 1);
						}
					}
					return node;
				}
				if (expr->is<Luau::AstExprConstantString>()) return Value(StringOf(expr));
				if (auto* boolean = expr->as<Luau::AstExprConstantBool>()) return Value(boolean->value);
				bool minus = false;
				if (auto* unary = expr->as<Luau::AstExprUnary>(); unary && unary->op == Luau::AstExprUnary::Op::Minus)
				{
					minus = true;
					expr = unary->expr;
				}
				if (auto* number = expr->as<Luau::AstExprConstantNumber>(); number && std::isfinite(number->value))
				{
					char buffer[64];
					const auto result = std::to_chars(buffer, buffer + sizeof(buffer), minus ? -number->value : number->value);
					if (result.ec == std::errc()) return Value(std::string(buffer, result.ptr));
				}
				throw std::runtime_error("Non-literal UI field " + std::string(key) + " at line "
					+ std::to_string(expr->location.begin.line + 1) + ". Keep computations in the script and use Bind.");
			}

			UiDocument Document()
			{
				UiDocument result;
				std::string error;
				if (!UiDocumentIO::Parse(YAML::Dump(Read(Root)), result, &error)) throw std::runtime_error(error);
				return result;
			}

			// Match the canonical model to the AST of the *same* source once. A move to
			// another parent can then reuse the original subtree, including comments.
			void Index(Table* table, const Value& model)
			{
				for (const auto& item : table->items)
				{
					const std::string key = StringOf(item.key);
					if (key != "Nodes" && key != "Children") continue;
					auto* list = item.value->as<Table>();
					if (!list || !list->items.size) continue;
					const Value sequence = model[key];
					if (!sequence || list->items.size != sequence.size()) throw std::runtime_error("Ambiguous node list");
					for (size_t i = 0; i < sequence.size(); ++i)
					{
						Expr* child = list->items.data[i].value;
						auto* entry = child->as<Table>();
						if (!entry || !Nodes.emplace(Identity(sequence[i]), std::make_pair(child, sequence[i])).second)
							throw std::runtime_error("Ambiguous UI node identity");
						Index(entry, sequence[i]);
					}
				}
			}

			void MatchLegacyNodes(const UiDocument& original, const UiDocument& edited)
			{
				// Re-key into a separate index: new keys must never accidentally
				// select another node whose v1 alias happens to be the same string.
				std::map<std::string, const UiNode*> remaining;
				original.ForEachNode([&](const UiNode& node, const std::string&) {
					remaining.emplace(node.Id, &node);
				});
				decltype(Nodes) matched;
				const auto retain = [&](const UiNode& from, const UiNode& to) {
					const auto& source = Nodes.at(from.NodeKey.empty() ? from.Id : from.NodeKey);
					if (!matched.emplace(to.NodeKey.empty() ? to.Id : to.NodeKey, source).second)
						throw std::runtime_error("Ambiguous edited UI identity: " + to.Id);
				};
				std::vector<const UiNode*> added;
				edited.ForEachNode([&](const UiNode& node, const std::string&) {
					const auto found = remaining.find(node.Id);
					if (found == remaining.end())
						added.push_back(&node);
					else
					{
						retain(*found->second, node);
						remaining.erase(found);
					}
				});
				if (!remaining.empty() && !added.empty())
				{
					const auto& old = *remaining.begin()->second;
					if (remaining.size() != 1 || added.size() != 1 ||
						!IsLegacyRename(old, *added.front(), edited.FormatVersion == kUiDocumentIdentityVersion))
						throw std::runtime_error("Cannot safely match v1 UI nodes. Upgrade the original layout to v2 "
							"before combining renames with other changes.");
					retain(old, *added.front());
				}
				Nodes.swap(matched);
			}

			std::string Emit(const Value& value, const std::string& key, size_t depth)
			{
				if (value.IsScalar())
				{
					const auto& text = value.Scalar();
					if (key == "FormatVersion" || key == "Match" || key == "Gap" || key == "Columns" ||
						key == "Enabled" || key == "AutoSize" || key == "RelativeToSafeArea" ||
						key == "RowMajor" || key == "KeepOnScreen" || Sequence(key))
					{
						double number;
						const auto end = text.data() + text.size();
						const auto parsed = std::from_chars(text.data(), end, number);
						if (text == "true" || text == "false" || (parsed.ec == std::errc() &&
							parsed.ptr == end && std::isfinite(number))) return text;
					}
					return Quote(text);
				}
				if (!value.IsSequence() && !value.IsMap()) throw std::runtime_error("Invalid declaration field: " + key);
				const bool multiline = value.IsMap() || key == "Nodes" || key == "Children" || key == "Styles"
					|| key == "Parameters" || key == "Tokens";
				const std::string pad = multiline ? Eol + std::string(4 * (depth + 1), ' ') : " ";
				std::string out = "{";
				size_t index = 0;
				for (const auto& field : value)
				{
					if (index++) out += ',';
					out += pad;
					if (value.IsMap())
					{
						const std::string name = field.first.Scalar();
						out += Key(name) + " = " + Emit(field.second, name, depth + 1);
					}
					else out += Element(field, key, depth + 1);
				}
				if (index) out += multiline ? Eol + std::string(4 * depth, ' ') : " ";
				return out + "}";
			}

			std::string Element(const Value& value, const std::string& key, size_t depth)
			{
				if (key == "Nodes" || key == "Children")
				{
					const auto old = Nodes.find(Identity(value));
					if (old != Nodes.end())
						return Patch(old->second.first, old->second.second, value, {}, depth);
				}
				return Emit(value, key, depth);
			}

			size_t SkipTrivia(size_t pos, size_t limit) const
			{
				while (pos < limit)
				{
					if (std::isspace(static_cast<unsigned char>(Text[pos]))) { ++pos; continue; }
					const auto it = Comments.find(pos);
					if (it == Comments.end()) break;
					pos = it->second;
				}
				return pos;
			}

			std::string Patch(Expr* expr, const Value& before, const Value& after, const std::string& key, size_t depth)
			{
				if (Same(before, after)) return Slice(expr);
				Table* table = expr->as<Table>();
				if (!table || (!after.IsSequence() && !after.IsMap())) return Emit(after, key, depth);
				const bool list = after.IsSequence();
				const bool nodes = key == "Nodes" || key == "Children";
				std::unordered_set<std::string> visited;
				size_t i = 0;
				size_t cursor = Begin(expr) + 1;
				const size_t close = End(expr) - 1;
				std::string out = "{";
				bool hasValue = false;
				for (const auto& item : table->items)
				{
					const size_t start = Begin(item.value);
					const size_t delimiter = SkipTrivia(cursor, start);
					const bool separated = delimiter < start && (Text[delimiter] == ',' || Text[delimiter] == ';');
					const size_t nameStart = SkipTrivia(delimiter + (separated ? 1 : 0), start);
					const std::string name = list ? std::string() : StringOf(item.key);
					// A copied responsive rule changes its key, not its position or its
					// inline comments. Only rewrite a declared field in a proven rekey.
					const auto dest = key == "Props" && before[name] ? Remap.PropertyName(name) : name;
					visited.insert(dest);
					const bool keep = list ? i < after.size() : (after[dest] || !before[name]);
					// Keep trivia on either side of a field separator, including line
					// comments. Never search for a comma inside an expression or a string.
					out.append(Text.substr(cursor, delimiter - cursor));
					if (separated && hasValue && keep) out += Text[delimiter];
					const size_t trivia = delimiter + (separated ? 1 : 0);
					out.append(Text.substr(trivia, nameStart - trivia));
					if (keep)
					{
						if (dest == name) out.append(Text.substr(nameStart, start - nameStart));
						else
						{
							out.append(Text.substr(nameStart, Begin(item.key) - nameStart));
							out += Quote(dest);
							out.append(Text.substr(End(item.key), start - End(item.key)));
						}
						if (list && nodes) out += Element(after[i], key, depth + 1);
						else if (list) out += Patch(item.value, before[i], after[i], key, depth + 1);
						else if (!after[dest]) out += Slice(item.value);
						else if (!before[name]) out += Emit(after[dest], dest, depth + 1);
						else out += Patch(item.value, before[name], after[dest], dest, depth + 1);
						hasValue = true;
					}
					cursor = End(item.value);
					++i;
				}
				bool appended = false;
				auto append = [&](const std::string& field)
				{
					// A final inline comment belongs to the last authored field.
					// Leave it there when appending NodeKey or other new fields.
					const auto comment = Comments.lower_bound(cursor);
					const bool preserveComment = !appended && hasValue && comment != Comments.end() && comment->first < close;
					if (preserveComment)
					{
						const auto delimiter = SkipTrivia(cursor, close);
						if (delimiter >= close || (Text[delimiter] != ',' && Text[delimiter] != ';')) out += ',';
						size_t end = close;
						// Split only at the closing brace's line break. Whitespace
						// inside the author's last comment is part of the source.
						while (end > cursor && (Text[end - 1] == ' ' || Text[end - 1] == '\t')) --end;
						if (end > cursor && Text[end - 1] == '\n') --end;
						if (end > cursor && Text[end - 1] == '\r') --end;
						out.append(Text.substr(cursor, end - cursor));
						cursor = end;
					}
					else if (hasValue) out += ',';
					out += (preserveComment || nodes || !list) ? Eol + std::string((depth + 1) * 4, ' ') : " ";
					out += field;
					appended = true;
					hasValue = true;
				};
				if (list)
				{
					for (; i < after.size(); ++i) append(Element(after[i], key, depth + 1));
				}
				else
				{
					for (const auto& field : after)
					{
						const std::string name = field.first.Scalar();
						if (!visited.count(name) && (!before[name] || !Same(before[name], field.second)))
							append(Key(name) + " = " + Emit(field.second, name, depth + 1));
					}
				}
				const size_t trailer = SkipTrivia(cursor, close);
				if (!hasValue && trailer < close && (Text[trailer] == ',' || Text[trailer] == ';'))
				{
					out.append(Text.substr(cursor, trailer - cursor));
					cursor = trailer + 1;
				}
				out.append(Text.substr(cursor, close + 1 - cursor));
				return out;
			}
		};
	}

	bool UiLuauDocument::Parse(std::string_view source, UiDocument& out, std::string* error)
	{
		try
		{
			out = Source(source).Document();
			return true;
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
			return false;
		}
	}

	std::string UiLuauDocument::Serialize(const UiDocument& document)
	{
		Source writer("return {}");
		return "return " + writer.Emit(YAML::Load(UiDocumentIO::Serialize(document)), {}, 0) + "\n";
	}

	bool UiLuauDocument::Rewrite(std::string_view source, const UiDocument& document, std::string& out, std::string* error)
	{
		try
		{
			Source writer(source);
			const auto original = writer.Document();
			const auto before = YAML::Load(UiDocumentIO::Serialize(original));
			const auto after = YAML::Load(UiDocumentIO::Serialize(document));
			writer.Index(writer.Root, before);
			// An independent copy rekeys every node but keeps the declaration
			// intact. Match by alias only after proving this is a pure rekey.
			bool copy = false;
			if (original.DocumentKey != document.DocumentKey && !document.DocumentKey.empty() &&
				original.FormatVersion == kUiDocumentIdentityVersion)
			{
				auto comparable = original;
				comparable.DocumentKey = document.DocumentKey;
				UiNodeRemap remap;
				std::map<std::string, const UiNode*> targets;
				document.ForEachNode([&](const UiNode& node, const std::string&) { targets.emplace(node.Id, &node); });
				comparable.ForEachNode([&](UiNode& node, const std::string&) {
					if (const auto target = targets.find(node.Id); target != targets.end())
					{
						remap.Bind(node.NodeKey, node.Id, *target->second);
						node.NodeKey = target->second->NodeKey;
					}
				});
				copy = remap.Rewrite(comparable, nullptr) && UiDocumentsEquivalent(comparable, document);
				if (copy) writer.Remap = std::move(remap);
			}
			if (original.FormatVersion == kUiDocumentFormatVersion || copy)
				writer.MatchLegacyNodes(original, document);
			std::string candidate(source.substr(0, writer.Begin(writer.Root)));
			candidate += writer.Patch(writer.Root, before, after, {}, 0);
			candidate.append(source.substr(writer.End(writer.Root)));
			const auto verified = Source(candidate).Document();
			if (!UiDocumentsEquivalent(verified, document))
				throw std::runtime_error("Rewritten declaration does not exactly represent the edited layout");
			out = std::move(candidate);
			return true;
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
			return false;
		}
	}

	size_t UiLuauDocument::NodeOffset(std::string_view source, std::string_view key)
	{
		try
		{
			Source reader(source);
			reader.Index(reader.Root, YAML::Load(UiDocumentIO::Serialize(reader.Document())));
			const auto found = reader.Nodes.find(std::string(key));
			if (found != reader.Nodes.end()) return reader.Begin(found->second.first);
		}
		catch (const std::exception&) {}
		return std::string_view::npos;
	}
}
