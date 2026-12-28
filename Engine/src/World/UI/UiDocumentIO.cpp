#include "wldpch.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiResources.h"

#include <yaml-cpp/yaml.h>

#include <fstream>
#include <map>
#include <set>
#include <system_error>
#ifdef _WIN32
#include <Windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace World::UI
{
	namespace
	{

		struct ParseCtx
		{
			std::string* Error = nullptr;

			bool Fail(const std::string& message)
			{
				if (Error)
					*Error = message;
				return false;
			}
		};

		// The editable model intentionally ignores extension fields. Compare
		// those fields by owner, including after a sibling reorder, before a
		// structural rewrite can discard or transfer them to the wrong node.
		using Extensions = std::map<std::vector<std::string>, std::string>;
		void CollectExtensions(const YAML::Node& map, const std::string& kind,
			const std::vector<std::string>& owner, Extensions& result)
		{
			static const std::map<std::string, std::set<std::string>> known {
				{ "Root", { "FormatVersion", "DocumentKey", "Screen", "Design", "SafeArea", "Theme",
					"Parameters", "Styles", "Tokens", "Nodes" } },
				{ "Node", { "Id", "NodeKey", "Type", "DisplayName", "Props", "Bind", "On", "Anchor",
					"Layout", "World", "Children" } },
				{ "Design", { "Resolution", "ScaleMode", "Match" } }, { "SafeArea", { "Enabled", "Insets" } },
				{ "Anchor", { "Min", "Max", "Pivot", "Offset", "Size", "RelativeToSafeArea" } },
				{ "Layout", { "Kind", "Gap", "Padding", "Columns", "RowMajor", "AutoSize" } },
				{ "World", { "Target", "Offset", "KeepOnScreen" } },
				{ "Parameters", { "Name", "Type", "Default" } },
				{ "Styles", { "Id", "Props" } }, { "Tokens", { "Id", "Props" } }
			};
			if (!map.IsMap()) return;
			std::set<std::string> seen;
			for (const auto& item : map)
			{
				if (!item.first.IsScalar()) throw std::runtime_error("Unsupported non-scalar UI key");
				const auto name = item.first.Scalar();
				if (!seen.insert(name).second) throw std::runtime_error("Duplicate UI field: " + name);
				auto path = owner;
				path.push_back(name);
				const auto& value = item.second;
				if (!known.at(kind).count(name) || (name == "Default" && !value.IsScalar()))
					result.emplace(std::move(path), YAML::Dump(value));
				else if (value.IsMap() && known.count(name))
					CollectExtensions(value, name, path, result);
				else if (value.IsSequence() && (name == "Nodes" || name == "Children" ||
					name == "Parameters" || name == "Styles" || name == "Tokens"))
				{
					size_t index = 0;
					for (const YAML::Node& entry : value)
					{
						const bool node = name == "Nodes" || name == "Children";
						std::vector<std::string> id { node ? "Node" : name };
						if (node && entry["NodeKey"]) id.push_back(entry["NodeKey"].as<std::string>());
						else if (entry["Id"]) id.push_back(entry["Id"].as<std::string>());
						else if (entry["Name"]) id.push_back(entry["Name"].as<std::string>());
						else { id = path; id.push_back(std::to_string(index)); }
						CollectExtensions(entry, node ? "Node" : name, id, result);
						++index;
					}
				}
			}
		}

		std::string NodePath(const std::string& parentPath, const std::string& id)
		{
			return parentPath.empty() ? id : parentPath + "." + id;
		}

		bool ReadVec2(const YAML::Node& map, const char* key, glm::vec2& out, const std::string& path, ParseCtx& ctx)
		{
			const YAML::Node node = map[key];
			if (!node)
				return true;
			if (!node.IsSequence() || node.size() != 2)
				return ctx.Fail(path + ": '" + key + "' must be a 2-number sequence");
			out.x = node[0].as<float>();
			out.y = node[1].as<float>();
			return true;
		}

		bool ReadPadding(const YAML::Node& map, const char* key, float (&out)[4], const std::string& path, ParseCtx& ctx)
		{
			const YAML::Node node = map[key];
			if (!node)
				return true;
			if (!node.IsSequence() || node.size() != 4)
				return ctx.Fail(path + ": '" + key + "' must be a 4-number sequence [left, top, right, bottom]");
			for (std::size_t i = 0; i < 4; ++i)
				out[i] = node[i].as<float>();
			return true;
		}

		bool ReadVec3(const YAML::Node& map, const char* key, glm::vec3& out, const std::string& path, ParseCtx& ctx)
		{
			const YAML::Node node = map[key];
			if (!node)
				return true;
			if (!node.IsSequence() || node.size() != 3)
				return ctx.Fail(path + ": '" + key + "' must be a 3-number sequence");
			out.x = node[0].as<float>();
			out.y = node[1].as<float>();
			out.z = node[2].as<float>();
			return true;
		}

		bool ReadScalarMap(const YAML::Node& map, const char* key,
			std::vector<UiProp>& out, const std::string& path, ParseCtx& ctx)
		{
			const YAML::Node node = map[key];
			if (!node)
				return true;
			if (!node.IsMap())
				return ctx.Fail(path + ": '" + key + "' must be a map of scalar values");
			for (const auto& kv : node)
			{
				UiProp prop;
				prop.Name = kv.first.as<std::string>();
				if (prop.Name.empty())
					return ctx.Fail(path + ": '" + key + "' contains an empty key");
				if (!kv.second.IsScalar())
					return ctx.Fail(path + ": property '" + prop.Name +
						"' must be a scalar (text-encoded, e.g. \"#RRGGBB\" or \"WxH\"); nested structures are not allowed");
				prop.Value = kv.second.Scalar();
				out.push_back(std::move(prop));
			}
			return true;
		}

		bool ReadStringMap(const YAML::Node& map, const char* key,
			std::vector<UiBindingDecl>& out, const std::string& path, ParseCtx& ctx)
		{
			const YAML::Node node = map[key];
			if (!node)
				return true;
			if (!node.IsMap())
				return ctx.Fail(path + ": '" + key + "' must be a map of strings");
			for (const auto& kv : node)
			{
				UiBindingDecl binding;
				binding.Target = kv.first.as<std::string>();
				if (!kv.second.IsScalar())
					return ctx.Fail(path + ": binding '" + binding.Target + "' must be a string source path");
				binding.Source = kv.second.Scalar();
				out.push_back(std::move(binding));
			}
			return true;
		}

		bool ReadCommandMap(const YAML::Node& map, const char* key,
			std::vector<UiCommandDecl>& out, const std::string& path, ParseCtx& ctx)
		{
			const YAML::Node node = map[key];
			if (!node)
				return true;
			if (!node.IsMap())
				return ctx.Fail(path + ": '" + key + "' must be a map of strings");
			for (const auto& kv : node)
			{
				UiCommandDecl command;
				command.Event = kv.first.as<std::string>();
				if (!kv.second.IsScalar())
					return ctx.Fail(path + ": command for event '" + command.Event + "' must be a string");
				command.Command = kv.second.Scalar();
				out.push_back(std::move(command));
			}
			return true;
		}

		bool ParseNode(const YAML::Node& node, const std::string& parentPath, std::size_t index,
			UiNode& out, ParseCtx& ctx);

		bool ParseChildren(const YAML::Node& node, const std::string& selfPath, std::vector<UiNode>& out, ParseCtx& ctx)
		{
			const YAML::Node children = node["Children"];
			if (!children)
				return true;
			if (!children.IsSequence())
				return ctx.Fail(selfPath + ": 'Children' must be a sequence");
			std::size_t index = 0;
			for (const YAML::Node& child : children)
			{
				UiNode parsed;
				if (!ParseNode(child, selfPath, index, parsed, ctx))
					return false;
				out.push_back(std::move(parsed));
				++index;
			}
			return true;
		}

		bool ParseNode(const YAML::Node& node, const std::string& parentPath, std::size_t index,
			UiNode& out, ParseCtx& ctx)
		{
			if (!node.IsMap())
				return ctx.Fail(parentPath + ": each node must be a map");

			const YAML::Node typeNode = node["Type"];
			if (!typeNode)
				return ctx.Fail(parentPath + ": node #" + std::to_string(index) + " is missing 'Type'");
			if (!typeNode.IsScalar())
				return ctx.Fail(parentPath + ": 'Type' must be a string");
			out.Type = typeNode.Scalar();
			if (out.Type.empty())
				return ctx.Fail(parentPath + ": 'Type' must not be empty");

			if (const auto key = node["NodeKey"]) out.NodeKey = key.as<std::string>();
			if (const auto name = node["DisplayName"]) out.DisplayName = name.as<std::string>();
			if (const YAML::Node idNode = node["Id"])
			{
				if (!idNode.IsScalar())
					return ctx.Fail(parentPath + ": 'Id' must be a string");
				out.Id = idNode.Scalar();
				if (!IsValidUiNodeId(out.Id))
					return ctx.Fail(parentPath + ": '" + out.Id +
						"' is not a valid node Id (allowed: letters, digits, '_', '-', '.', '#')");
			}
			else
			{
				out.Id = MakeStableId(parentPath, out.Type, index);
				out.IdWasGenerated = true;
			}

			const std::string path = NodePath(parentPath, out.Id);

			if (!ReadScalarMap(node, "Props", out.Props, path, ctx)) return false;
			if (!ReadStringMap(node, "Bind", out.Bind, path, ctx)) return false;
			if (!ReadCommandMap(node, "On", out.On, path, ctx)) return false;

			if (const YAML::Node anchor = node["Anchor"])
			{
				if (!anchor.IsMap())
					return ctx.Fail(path + ": 'Anchor' must be a map");
				if (!ReadVec2(anchor, "Min", out.Anchor.Min, path, ctx)) return false;
				if (!ReadVec2(anchor, "Max", out.Anchor.Max, path, ctx)) return false;
				if (!ReadVec2(anchor, "Pivot", out.Anchor.Pivot, path, ctx)) return false;
				if (!ReadVec2(anchor, "Offset", out.Anchor.Offset, path, ctx)) return false;
				if (!ReadVec2(anchor, "Size", out.Anchor.Size, path, ctx)) return false;
				if (const YAML::Node safe = anchor["RelativeToSafeArea"])
					out.Anchor.RelativeToSafeArea = safe.as<bool>();
			}

			if (const YAML::Node layout = node["Layout"])
			{
				if (!layout.IsMap())
					return ctx.Fail(path + ": 'Layout' must be a map");
				if (const YAML::Node kind = layout["Kind"])
				{
					const std::string text = kind.IsScalar() ? kind.Scalar() : std::string("<non-scalar>");
					if (!kind.IsScalar() || !ParseUiLayoutKind(kind.Scalar(), out.Layout.Kind))
						return ctx.Fail(path + ": unknown Layout Kind '" + text +
							"' (expected Absolute/Column/Row/Overlay/Grid/Flex)");
				}
				if (const YAML::Node gap = layout["Gap"])
					out.Layout.Gap = gap.as<float>();
				if (!ReadPadding(layout, "Padding", out.Layout.Padding, path, ctx)) return false;
				if (const YAML::Node columns = layout["Columns"])
					out.Layout.Columns = columns.as<int>();
				if (const YAML::Node rowMajor = layout["RowMajor"])
					out.Layout.RowMajor = rowMajor.as<bool>();
				if (const YAML::Node autoSize = layout["AutoSize"])
					out.Layout.AutoSize = autoSize.as<bool>();
			}

			if (const YAML::Node world = node["World"])
			{
				if (!world.IsMap())
					return ctx.Fail(path + ": 'World' must be a map");
				out.World.Enabled = true;
				if (const YAML::Node target = world["Target"])
				{
					if (!target.IsScalar())
						return ctx.Fail(path + ": World.Target must be a string");
					out.World.Target = target.Scalar();
				}
				if (out.World.Target.empty())
					return ctx.Fail(path + ": World anchor needs a non-empty 'Target'");
				if (!ReadVec3(world, "Offset", out.World.Offset, path, ctx)) return false;
				if (const YAML::Node keep = world["KeepOnScreen"])
					out.World.KeepOnScreen = keep.as<bool>();
			}

			return ParseChildren(node, path, out.Children, ctx);
		}


		bool AnchorIsDefault(const UiAnchor& a) { return IsDefaultAnchor(a); }

		bool LayoutIsDefault(const UiLayoutSpec& l) { return IsDefaultLayout(l); }

		void EmitVec2(YAML::Emitter& out, const char* key, const glm::vec2& v)
		{
			out << YAML::Key << key << YAML::Value
				<< YAML::Flow << YAML::BeginSeq << v.x << v.y << YAML::EndSeq;
		}

		void EmitVec3(YAML::Emitter& out, const char* key, const glm::vec3& v)
		{
			out << YAML::Key << key << YAML::Value
				<< YAML::Flow << YAML::BeginSeq << v.x << v.y << v.z << YAML::EndSeq;
		}

		void EmitNode(YAML::Emitter& out, const UiNode& node)
		{
			out << YAML::BeginMap;
			out << YAML::Key << "Id" << YAML::Value << node.Id;
			if (!node.NodeKey.empty()) out << YAML::Key << "NodeKey" << YAML::Value << node.NodeKey;
			if (!node.DisplayName.empty()) out << YAML::Key << "DisplayName" << YAML::Value << node.DisplayName;
			out << YAML::Key << "Type" << YAML::Value << node.Type;

			if (!node.Props.empty())
			{
				out << YAML::Key << "Props" << YAML::Value << YAML::BeginMap;
				for (const UiProp& prop : node.Props)
					out << YAML::Key << prop.Name << YAML::Value << prop.Value;
				out << YAML::EndMap;
			}

			if (!AnchorIsDefault(node.Anchor))
			{
				out << YAML::Key << "Anchor" << YAML::Value << YAML::BeginMap;
				EmitVec2(out, "Min", node.Anchor.Min);
				EmitVec2(out, "Max", node.Anchor.Max);
				EmitVec2(out, "Pivot", node.Anchor.Pivot);
				EmitVec2(out, "Offset", node.Anchor.Offset);
				EmitVec2(out, "Size", node.Anchor.Size);
				if (node.Anchor.RelativeToSafeArea)
					out << YAML::Key << "RelativeToSafeArea" << YAML::Value << true;
				out << YAML::EndMap;
			}

			if (!LayoutIsDefault(node.Layout))
			{
				out << YAML::Key << "Layout" << YAML::Value << YAML::BeginMap;
				out << YAML::Key << "Kind" << YAML::Value << UiLayoutKindName(node.Layout.Kind);
				out << YAML::Key << "Gap" << YAML::Value << node.Layout.Gap;
				out << YAML::Key << "Padding" << YAML::Value << YAML::Flow << YAML::BeginSeq
					<< node.Layout.Padding[0] << node.Layout.Padding[1]
					<< node.Layout.Padding[2] << node.Layout.Padding[3] << YAML::EndSeq;
				if (node.Layout.Columns != 2 || node.Layout.Kind == UiLayoutKind::Grid)
					out << YAML::Key << "Columns" << YAML::Value << node.Layout.Columns;
				if (node.Layout.RowMajor || node.Layout.Kind == UiLayoutKind::Flex)
					out << YAML::Key << "RowMajor" << YAML::Value << node.Layout.RowMajor;
				if (node.Layout.AutoSize)
					out << YAML::Key << "AutoSize" << YAML::Value << true;
				out << YAML::EndMap;
			}

			if (node.World.Enabled)
			{
				out << YAML::Key << "World" << YAML::Value << YAML::BeginMap;
				out << YAML::Key << "Target" << YAML::Value << node.World.Target;
				EmitVec3(out, "Offset", node.World.Offset);
				if (node.World.KeepOnScreen)
					out << YAML::Key << "KeepOnScreen" << YAML::Value << true;
				out << YAML::EndMap;
			}

			if (!node.Bind.empty())
			{
				out << YAML::Key << "Bind" << YAML::Value << YAML::BeginMap;
				for (const UiBindingDecl& binding : node.Bind)
					out << YAML::Key << binding.Target << YAML::Value << binding.Source;
				out << YAML::EndMap;
			}

			if (!node.On.empty())
			{
				out << YAML::Key << "On" << YAML::Value << YAML::BeginMap;
				for (const UiCommandDecl& command : node.On)
					out << YAML::Key << command.Event << YAML::Value << command.Command;
				out << YAML::EndMap;
			}

			if (!node.Children.empty())
			{
				out << YAML::Key << "Children" << YAML::Value << YAML::BeginSeq;
				for (const UiNode& child : node.Children)
					EmitNode(out, child);
				out << YAML::EndSeq;
			}

			out << YAML::EndMap;
		}
	}


	bool UiDocumentIO::Parse(std::string_view text, UiDocument& result, std::string* error)
	{
		UiDocument out;
		ParseCtx ctx { error };
		try
		{
			const YAML::Node root = YAML::Load(std::string(text));
			if (!root || !root.IsMap())
				return ctx.Fail("UI document root must be a map");

			if (const YAML::Node version = root["FormatVersion"])
				out.FormatVersion = version.as<int>();
			else
				out.FormatVersion = 0;

			if (out.FormatVersion != kUiDocumentFormatVersion && out.FormatVersion != kUiDocumentIdentityVersion)
				return ctx.Fail("Unsupported UI document format version " + std::to_string(out.FormatVersion));
			if (const auto key = root["DocumentKey"]) out.DocumentKey = key.as<std::string>();

			const YAML::Node screen = root["Screen"];
			if (!screen || !screen.IsScalar() || screen.Scalar().empty())
				return ctx.Fail("'Screen' is required and must be a non-empty string");
			out.Screen = screen.Scalar();

			if (const YAML::Node design = root["Design"])
			{
				if (!design.IsMap())
					return ctx.Fail("'Design' must be a map");
				if (!ReadVec2(design, "Resolution", out.Design.Resolution, "Design", ctx)) return false;
				if (const YAML::Node mode = design["ScaleMode"])
				{
					const std::string text2 = mode.IsScalar() ? mode.Scalar() : std::string("<non-scalar>");
					if (!mode.IsScalar() || !ParseUiScaleMode(mode.Scalar(), out.Design.ScaleMode))
						return ctx.Fail("Design: unknown ScaleMode '" + text2 +
							"' (expected ConstantPixelSize/ScaleWithScreenSize/Expand/Shrink/Responsive)");
				}
				if (const YAML::Node match = design["Match"])
					out.Design.Match = match.as<float>();
			}

			if (const YAML::Node safe = root["SafeArea"])
			{
				if (!safe.IsMap())
					return ctx.Fail("'SafeArea' must be a map");
				if (const YAML::Node enabled = safe["Enabled"])
					out.SafeArea.Enabled = enabled.as<bool>();
				if (const YAML::Node insets = safe["Insets"])
				{
					if (!insets.IsSequence() || insets.size() != 4)
						return ctx.Fail("SafeArea: 'Insets' must be [left, top, right, bottom]");
					out.SafeArea.Left = insets[0].as<float>();
					out.SafeArea.Top = insets[1].as<float>();
					out.SafeArea.Right = insets[2].as<float>();
					out.SafeArea.Bottom = insets[3].as<float>();
				}
			}

			if (const YAML::Node theme = root["Theme"])
			{
				if (!theme.IsScalar())
					return ctx.Fail("'Theme' must be a string");
				out.Theme = theme.Scalar();
			}

			if (const YAML::Node params = root["Parameters"])
			{
				if (!params.IsSequence())
					return ctx.Fail("'Parameters' must be a sequence");
				for (const YAML::Node& item : params)
				{
					if (!item.IsMap())
						return ctx.Fail("Parameters: each entry must be a map");
					UiParamDecl decl;
					if (const YAML::Node n = item["Name"]) decl.Name = n.as<std::string>();
					if (const YAML::Node t = item["Type"]) decl.Type = t.as<std::string>();
					if (const YAML::Node d = item["Default"]) decl.Default = d.IsScalar() ? d.Scalar() : std::string();
					out.Parameters.push_back(std::move(decl));
				}
			}

			if (const YAML::Node styles = root["Styles"])
			{
				if (!styles.IsSequence())
					return ctx.Fail("'Styles' must be a sequence");
				std::size_t index = 0;
				for (const YAML::Node& item : styles)
				{
					UiStyleDef def;
					const std::string path = "Styles[" + std::to_string(index) + "]";
					if (!item.IsMap())
						return ctx.Fail(path + ": each style must be a map");
					if (const YAML::Node id = item["Id"])
						def.Id = id.as<std::string>();
					if (!ReadScalarMap(item, "Props", def.Props, path, ctx))
						return false;
					out.Styles.push_back(std::move(def));
					++index;
				}
			}

			if (const YAML::Node tokens = root["Tokens"])
			{
				if (!tokens.IsSequence())
					return ctx.Fail("'Tokens' must be a sequence");
				std::size_t index = 0;
				for (const YAML::Node& item : tokens)
				{
					UiStyleDef def;
					const std::string path = "Tokens[" + std::to_string(index) + "]";
					if (!item.IsMap())
						return ctx.Fail(path + ": each token must be a map");
					if (const YAML::Node id = item["Id"])
						def.Id = id.as<std::string>();
					if (!ReadScalarMap(item, "Props", def.Props, path, ctx))
						return false;
					out.Tokens.push_back(std::move(def));
					++index;
				}
			}

			const YAML::Node nodes = root["Nodes"];
			if (!nodes)
				return ctx.Fail("'Nodes' is required (may be an empty sequence)");
			if (!nodes.IsSequence())
				return ctx.Fail("'Nodes' must be a sequence");
			std::size_t index = 0;
			for (const YAML::Node& item : nodes)
			{
				UiNode node;
				if (!ParseNode(item, std::string(), index, node, ctx))
					return false;
				out.Nodes.push_back(std::move(node));
				++index;
			}

			std::vector<UiValidationIssue> issues;
			if (!ValidateUiDocument(out, &issues))
			{
				std::string message = "UI document validation failed: ";
				for (std::size_t i = 0; i < issues.size() && i < 3; ++i)
				{
					if (i)
						message += "; ";
					message += (issues[i].Path.empty() ? std::string("<root>") : issues[i].Path) + ": " + issues[i].Message;
				}
				if (issues.size() > 3)
					message += "; ... (" + std::to_string(issues.size() - 3) + " more)";
				return ctx.Fail(message);
			}

			result = std::move(out);
			return true;
		}
		catch (const std::exception& e)
		{
			return ctx.Fail(std::string("UI document parse error: ") + e.what());
		}
	}

	bool UiDocumentIO::LoadFile(const std::filesystem::path& path, UiDocument& out, std::string* error)
	{
		std::vector<uint8_t> bytes;
		if (!ReadUiBytes(path, bytes))
		{
			if (error) *error = "cannot read UI layout: " + path.u8string();
			return false;
		}
		const std::string_view source(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		if (IsUiLayoutModule(path) && source.rfind("# WLD-UI-COOKED-1\n", 0) != 0)
			return UiLuauDocument::Parse(source, out, error);
		return Parse(source, out, error);
	}

	std::string UiDocumentIO::Serialize(const UiDocument& doc)
	{
		YAML::Emitter out;
		out.SetIndent(2);

		out << YAML::BeginMap;
		out << YAML::Key << "FormatVersion" << YAML::Value << doc.FormatVersion;
		if (!doc.DocumentKey.empty()) out << YAML::Key << "DocumentKey" << YAML::Value << doc.DocumentKey;
		out << YAML::Key << "Screen" << YAML::Value << doc.Screen;

		out << YAML::Key << "Design" << YAML::Value << YAML::BeginMap;
		EmitVec2(out, "Resolution", doc.Design.Resolution);
		out << YAML::Key << "ScaleMode" << YAML::Value << UiScaleModeName(doc.Design.ScaleMode);
		out << YAML::Key << "Match" << YAML::Value << doc.Design.Match;
		out << YAML::EndMap;

		if (doc.SafeArea.Enabled || doc.SafeArea.Top != 0.0f || doc.SafeArea.Bottom != 0.0f ||
			doc.SafeArea.Left != 0.0f || doc.SafeArea.Right != 0.0f)
		{
			out << YAML::Key << "SafeArea" << YAML::Value << YAML::BeginMap;
			out << YAML::Key << "Enabled" << YAML::Value << doc.SafeArea.Enabled;
			out << YAML::Key << "Insets" << YAML::Value << YAML::Flow << YAML::BeginSeq
				<< doc.SafeArea.Left << doc.SafeArea.Top << doc.SafeArea.Right << doc.SafeArea.Bottom
				<< YAML::EndSeq;
			out << YAML::EndMap;
		}

		if (!doc.Theme.empty())
			out << YAML::Key << "Theme" << YAML::Value << doc.Theme;

		if (!doc.Parameters.empty())
		{
			out << YAML::Key << "Parameters" << YAML::Value << YAML::BeginSeq;
			for (const UiParamDecl& decl : doc.Parameters)
			{
				out << YAML::BeginMap;
				out << YAML::Key << "Name" << YAML::Value << decl.Name;
				out << YAML::Key << "Type" << YAML::Value << decl.Type;
				if (!decl.Default.empty())
					out << YAML::Key << "Default" << YAML::Value << decl.Default;
				out << YAML::EndMap;
			}
			out << YAML::EndSeq;
		}

		if (!doc.Styles.empty())
		{
			out << YAML::Key << "Styles" << YAML::Value << YAML::BeginSeq;
			for (const UiStyleDef& def : doc.Styles)
			{
				out << YAML::BeginMap;
				out << YAML::Key << "Id" << YAML::Value << def.Id;
				if (!def.Props.empty())
				{
					out << YAML::Key << "Props" << YAML::Value << YAML::BeginMap;
					for (const UiProp& prop : def.Props)
						out << YAML::Key << prop.Name << YAML::Value << prop.Value;
					out << YAML::EndMap;
				}
				out << YAML::EndMap;
			}
			out << YAML::EndSeq;
		}

		if (!doc.Tokens.empty())
		{
			out << YAML::Key << "Tokens" << YAML::Value << YAML::BeginSeq;
			for (const UiStyleDef& def : doc.Tokens)
			{
				out << YAML::BeginMap;
				out << YAML::Key << "Id" << YAML::Value << def.Id;
				if (!def.Props.empty())
				{
					out << YAML::Key << "Props" << YAML::Value << YAML::BeginMap;
					for (const UiProp& prop : def.Props)
						out << YAML::Key << prop.Name << YAML::Value << prop.Value;
					out << YAML::EndMap;
				}
				out << YAML::EndMap;
			}
			out << YAML::EndSeq;
		}

		out << YAML::Key << "Nodes" << YAML::Value << YAML::BeginSeq;
		for (const UiNode& node : doc.Nodes)
			EmitNode(out, node);
		out << YAML::EndSeq;

		out << YAML::EndMap;

		std::string text = out.c_str();
		text.push_back('\n');
		return text;
	}

	bool UiDocumentIO::SaveFile(const std::filesystem::path& path, const UiDocument& doc, std::string* error)
	{
		if (path.extension() == ".luau")
		{
			if (error) *error = "Save Luau layouts with their source";
			return false;
		}
		std::string previous;
		std::error_code ec;
		const bool exists = std::filesystem::exists(path, ec);
		if (ec) { if (error) *error = ec.message(); return false; }
		if (exists)
		{
			std::ifstream file(path, std::ios::binary);
			previous.assign(std::istreambuf_iterator<char>(file), {});
			UiDocument old;
			if (!file || !Parse(previous, old, error)) return false;
		}
		std::vector<UiValidationIssue> issues;
		if (!ValidateUiDocument(doc, &issues))
		{
			if (error) *error = issues.front().Message;
			return false;
		}
		const auto source = Serialize(doc);
		UiDocument check;
		if (!Parse(source, check, error) || !UiDocumentsEquivalent(doc, check))
		{
			if (error) *error = "Document cannot round-trip without changes";
			return false;
		}
		return WriteSource(path, source, exists ? &previous : nullptr, error);
	}

	bool UiDocumentIO::WriteSource(const std::filesystem::path& path, const std::string& text,
		const std::string* expected, std::string* error)
	{
		if (WriteSourceChecked(path, text, expected, error) != UiWriteResult::Written) return false;
		std::ifstream check(path, std::ios::binary);
		if (check && std::string(std::istreambuf_iterator<char>(check), {}) == text && !check.bad()) return true;
		if (error) *error = "UI source written but not verified. Reopen and compare before retrying.";
		return false;
	}

	UiWriteResult UiDocumentIO::WriteSourceChecked(const std::filesystem::path& path, const std::string& text,
		const std::string* expected, std::string* error, std::filesystem::path* recovery)
	{
		namespace fs = std::filesystem;
		if (recovery) recovery->clear();
		const fs::path temp = path.wstring() + L"." + fs::path(NewUiKey()).wstring() + L".tmp";
		const auto fail = [&](std::string message)
		{
			std::error_code ignored;
			fs::remove(temp, ignored);
			if (error) *error = std::move(message);
			return UiWriteResult::NotWritten;
		};

		const auto parse = [&](std::string_view input, UiDocument& doc, std::string* detail) {
			return IsUiLayoutModule(path) ? UiLuauDocument::Parse(input, doc, detail) : Parse(input, doc, detail);
		};
		UiDocument doc;
		if (!parse(text, doc, error)) return UiWriteResult::NotWritten;
		std::error_code ec;
		const bool existed = fs::exists(path, ec);
		if (ec) return fail(ec.message());
		std::string previous;
		const auto read = [](const fs::path& file, std::string& value)
		{
			std::ifstream in(file, std::ios::binary);
			if (!in) return false;
			value.assign(std::istreambuf_iterator<char>(in), {});
			return !in.bad();
		};
		if (existed)
		{
			if (!expected || !read(path, previous) || *expected != previous)
				return fail("UI source changed since it was opened");
			if (!IsUiLayoutModule(path))
			{
				try
				{
					Extensions before, after;
					CollectExtensions(YAML::Load(previous), "Root", {}, before);
					if (!before.empty())
					{
						CollectExtensions(YAML::Load(text), "Root", {}, after);
						if (before != after)
							return fail("This edit would discard or reassign unknown UI fields. The original was preserved.");
					}
				}
				catch (const std::exception& ex) { return fail(ex.what()); }
			}
		}
		else if (expected) return fail("UI source was removed");
		{
			std::ofstream file(temp, std::ios::binary | std::ios::trunc);
			if (!file) return fail("Cannot create temporary UI document");
			file.write(text.data(), static_cast<std::streamsize>(text.size()));
			file.close();
			if (!file) return fail("Failed to flush UI document");
		}
		UiDocument check;
		std::string detail;
		std::string reloaded;
		{
			std::ifstream in(temp, std::ios::binary);
			reloaded.assign(std::istreambuf_iterator<char>(in), {});
		}
		if (text != reloaded || !parse(reloaded, check, &detail) || !UiDocumentsEquivalent(doc, check))
			return fail("UI round-trip verification failed: " + detail);
		if (existed)
		{
			std::string latest;
			if (!read(path, latest) || latest != previous) return fail("UI source changed during save");
			auto backup = path;
			backup += ".bak";
			if (fs::is_directory(backup)) return fail("Backup path is a directory: " + backup.u8string());
			// Capture the file actually displaced by the atomic replacement. A
			// separate pre-save copy cannot capture a racing external rename.
			auto displaced = temp;
			displaced += ".recovery";
			const auto review = [&](const std::string& reason)
			{
				if (recovery) *recovery = displaced;
				if (error) *error = reason + ". Review the retained file: " + displaced.u8string();
				return UiWriteResult::NeedsReview;
			};
#ifdef _WIN32
			if (!ReplaceFileW(path.c_str(), temp.c_str(), displaced.c_str(), 0, nullptr, nullptr))
			{
				const std::error_code cause(static_cast<int>(GetLastError()), std::system_category());
				// ReplaceFile may already have moved the previous file to its
				// backup even when it could not install the replacement.
				if (fs::exists(displaced, ec)) return review("UI replacement incomplete: " + cause.message());
				return fail("Cannot replace UI document: " + cause.message());
			}
#elif defined(__linux__) && defined(SYS_renameat2)
			if (::syscall(SYS_renameat2, AT_FDCWD, temp.c_str(), AT_FDCWD, path.c_str(), 2 /* RENAME_EXCHANGE */) != 0)
				return fail("Cannot exchange UI document: " + std::error_code(errno, std::generic_category()).message());
			displaced = temp;
#else
			return fail("This filesystem cannot safely replace a UI document");
#endif
			if (!read(displaced, latest) || latest != previous)
				return review("UI source changed during replacement");
			fs::rename(displaced, backup, ec);
			if (ec) return review("UI source written, backup not finalized: " + ec.message());
		}
		else
		{
			// A concurrent creator must win even if it appears after our final check.
			fs::create_hard_link(temp, path, ec);
			if (!ec) { std::error_code ignored; fs::remove(temp, ignored); }
		}
		if (ec) return fail("Cannot replace UI document: " + ec.message());
		return UiWriteResult::Written;
	}
}
