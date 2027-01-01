#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "World/UI/UiNodeRemap.h"
#include "World/Core/Utf8.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/UiAssetOperations.h"
#include "World/Utils/PlatformUtils.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiTimeline.h"
#include "World/UI/UiEffectStack.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiTypes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiResetField.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <system_error>
#include <utility>

namespace World
{
	namespace
	{
// ----------------------------------------------------------------------------
		struct DesignerToolbar
		{
			Wui::WuiRect Document, Undo, Redo, Open, Reload, Save, SaveAs, Fit, New, Delete, Duplicate;
			float Height;

			explicit DesignerToolbar(const Wui::WuiRect& panel)
			{
				const float left = panel.X + 8, right = panel.X + panel.W - 8;
				float x = left, y = panel.Y + 4;
				const auto slot = [&](float width) {
					if (x > left && x + width > right) { x = left; y += 28; }
					const Wui::WuiRect result {x, y, std::min(width, std::max(0.0f, right - x)), 24};
					x += width + 4;
					return result;
				};
				Document = slot(104);
				Undo = slot(52); Redo = slot(52);
				Open = slot(60); Reload = slot(68); Save = slot(64); SaveAs = slot(76);
				Fit = slot(48); New = slot(64); Delete = slot(68); Duplicate = slot(88);
				Height = y + 28 - panel.Y;
			}
		};

		constexpr float kSplitterWidth = 5.0f;
		constexpr float kColumnPad = 8.0f;
		constexpr float kStatusHeight = 20.0f;
		constexpr float kTreeRowHeight = 24.0f;
		constexpr float kMinColumnWidth = 176.0f;
		constexpr float kMinInspectorWidth = 256.0f;
		constexpr float kMinCanvasWidth = 140.0f;
		constexpr float kLocalizationPreviewHeight = 16.0f;

		enum class FloatField
		{
			AnchorMinX, AnchorMinY, AnchorMaxX, AnchorMaxY,
			AnchorPivotX, AnchorPivotY, AnchorOffsetX, AnchorOffsetY,
			AnchorSizeW, AnchorSizeH,
			WorldOffsetX, WorldOffsetY, WorldOffsetZ,
		};

		struct FloatRowDef
		{
			const char* Key;
			const char* Label;
			const char* Term;
			FloatField Field;
			const char* Doc;
		};

		const FloatRowDef kAnchorFloatRows[] =
		{
			{ "panel.ui_designer.anchor.min_x", "Min X", "Min.X", FloatField::AnchorMinX,
				"Anchor left edge: horizontal fraction of the parent rect (0 = left, 1 = right). "
				"Equal to Max X means a point anchor, and Size W is then the real width." },
			{ "panel.ui_designer.anchor.min_y", "Min Y", "Min.Y", FloatField::AnchorMinY,
				"Anchor top edge: vertical fraction of the parent rect (0 = top, 1 = bottom). "
				"Equal to Max Y means a point anchor, and Size H is then the real height." },
			{ "panel.ui_designer.anchor.max_x", "Max X", "Max.X", FloatField::AnchorMaxX,
				"Anchor right edge: horizontal fraction of the parent rect (0 = left, 1 = right). "
				"Different from Min X means the node stretches horizontally." },
			{ "panel.ui_designer.anchor.max_y", "Max Y", "Max.Y", FloatField::AnchorMaxY,
				"Anchor bottom edge: vertical fraction of the parent rect (0 = top, 1 = bottom). "
				"Different from Min Y means the node stretches vertically." },
			{ "panel.ui_designer.anchor.pivot_x", "Pivot X", "Pivot.X", FloatField::AnchorPivotX,
				"Horizontal pivot of the node rect (0 = left edge, 0.5 = centre, 1 = right edge). "
				"Only a point anchor uses it." },
			{ "panel.ui_designer.anchor.pivot_y", "Pivot Y", "Pivot.Y", FloatField::AnchorPivotY,
				"Vertical pivot of the node rect (0 = top, 0.5 = centre, 1 = bottom). "
				"Only a point anchor uses it." },
			{ "panel.ui_designer.anchor.offset_x", "Offset X", "Offset.X", FloatField::AnchorOffsetX,
				"Horizontal offset in design units. Point anchor: pivot position measured from the "
				"anchor. Stretch anchor: left inset from the anchor rect." },
			{ "panel.ui_designer.anchor.offset_y", "Offset Y", "Offset.Y", FloatField::AnchorOffsetY,
				"Vertical offset in design units (down is positive). Same point/stretch rule as Offset X." },
			{ "panel.ui_designer.anchor.size_w", "Size W", "Size.W", FloatField::AnchorSizeW,
				"Width in design units. Point anchor: the real width. Stretch anchor: a delta added "
				"to the anchored horizontal span." },
			{ "panel.ui_designer.anchor.size_h", "Size H", "Size.H", FloatField::AnchorSizeH,
				"Height in design units. Point anchor: the real height. Stretch anchor: a delta added "
				"to the anchored vertical span." },
		};

		const FloatRowDef kWorldFloatRows[] =
		{
			{ "panel.ui_designer.world.offset_x", "Offset X", "Offset.X", FloatField::WorldOffsetX,
				"World-space X offset in metres added to the projected target position." },
			{ "panel.ui_designer.world.offset_y", "Offset Y", "Offset.Y", FloatField::WorldOffsetY,
				"World-space Y offset in metres added to the projected target position." },
			{ "panel.ui_designer.world.offset_z", "Offset Z", "Offset.Z", FloatField::WorldOffsetZ,
				"World-space Z offset in metres added to the projected target position." },
		};



		float* FloatFieldPtr(UI::UiNode& node, FloatField field)
		{
			switch (field)
			{
			case FloatField::AnchorMinX: return &node.Anchor.Min.x;
			case FloatField::AnchorMinY: return &node.Anchor.Min.y;
			case FloatField::AnchorMaxX: return &node.Anchor.Max.x;
			case FloatField::AnchorMaxY: return &node.Anchor.Max.y;
			case FloatField::AnchorPivotX: return &node.Anchor.Pivot.x;
			case FloatField::AnchorPivotY: return &node.Anchor.Pivot.y;
			case FloatField::AnchorOffsetX: return &node.Anchor.Offset.x;
			case FloatField::AnchorOffsetY: return &node.Anchor.Offset.y;
			case FloatField::AnchorSizeW: return &node.Anchor.Size.x;
			case FloatField::AnchorSizeH: return &node.Anchor.Size.y;
			case FloatField::WorldOffsetX: return &node.World.Offset.x;
			case FloatField::WorldOffsetY: return &node.World.Offset.y;
			case FloatField::WorldOffsetZ: return &node.World.Offset.z;
			}
			return nullptr;
		}

		std::string TrimCopy(const std::string& text)
		{
			std::size_t begin = 0;
			while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])) != 0)
				++begin;
			std::size_t end = text.size();
			while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0)
				--end;
			return text.substr(begin, end - begin);
		}

		std::string FormatFloat(float value)
		{
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.2f", static_cast<double>(value));
			return buffer;
		}

// ----------------------------------------------------------------------------
		constexpr float kRowActionWidth = 24.0f;
		constexpr float kRowActionSize = 20.0f;

		bool BindingRowIncomplete(const UI::UiBindingDecl& binding)
		{
			return binding.Target.empty() || binding.Source.empty();
		}

		bool CommandRowIncomplete(const UI::UiCommandDecl& command)
		{
			return command.Event.empty() || command.Command.empty();
		}

		bool BindingSourceMissesScheme(const UI::UiBindingDecl& binding)
		{
			return !binding.Source.empty() && binding.Source.find(':') == std::string::npos;
		}

		std::vector<std::string> BindRowHints(const UI::UiNode& node)
		{
			std::vector<std::string> hints;
			if (node.Bind.empty())
				return hints;
			bool incomplete = false;
			bool missesScheme = false;
			for (const UI::UiBindingDecl& binding : node.Bind)
			{
				incomplete = incomplete || BindingRowIncomplete(binding);
				missesScheme = missesScheme || BindingSourceMissesScheme(binding);
			}
			if (incomplete)
			{
				hints.push_back(Wui::Tr("panel.ui_designer.bind.incomplete",
					"Complete or remove each binding before saving."));
			}
			if (missesScheme)
			{
				hints.push_back(Wui::Tr("panel.ui_designer.bind.scheme",
					"Source needs a protocol prefix (e.g. ecs: / service:)."));
			}
			return hints;
		}

		std::vector<std::string> CommandRowHints(const UI::UiNode& node)
		{
			std::vector<std::string> hints;
			if (node.On.empty())
				return hints;
			bool incomplete = false;
			for (const UI::UiCommandDecl& command : node.On)
				incomplete = incomplete || CommandRowIncomplete(command);
			if (incomplete)
			{
				hints.push_back(Wui::Tr("panel.ui_designer.on.incomplete",
					"Complete or remove each command before saving."));
			}
			return hints;
		}

		void DashedSegment(Wui::WuiContext& ctx, const glm::vec2& from, const glm::vec2& to,
			const Wui::WuiColor& color, float thickness)
		{
			const glm::vec2 delta = to - from;
			const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y);
			if (!(length > 0.5f))
				return;
			const glm::vec2 direction = delta / length;
			constexpr float dash = 6.0f;
			constexpr float gap = 4.0f;
			for (float offset = 0.0f; offset < length; offset += dash + gap)
			{
				const float end = std::min(offset + dash, length);
				Wui::LineSegment(ctx, from + direction * offset, from + direction * end, color, thickness);
			}
		}

		void DashedRectOutline(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
			const Wui::WuiColor& color, float thickness)
		{
			if (!(rect.W > 0.0f) || !(rect.H > 0.0f))
				return;
			const glm::vec2 topLeft { rect.X, rect.Y };
			const glm::vec2 topRight { rect.X + rect.W, rect.Y };
			const glm::vec2 bottomRight { rect.X + rect.W, rect.Y + rect.H };
			const glm::vec2 bottomLeft { rect.X, rect.Y + rect.H };
			DashedSegment(ctx, topLeft, topRight, color, thickness);
			DashedSegment(ctx, topRight, bottomRight, color, thickness);
			DashedSegment(ctx, bottomRight, bottomLeft, color, thickness);
			DashedSegment(ctx, bottomLeft, topLeft, color, thickness);
		}

		void MarkerCross(Wui::WuiContext& ctx, const glm::vec2& center, const Wui::WuiColor& color,
			float half = 5.0f)
		{
			Wui::LineSegment(ctx, glm::vec2 { center.x - half, center.y },
				glm::vec2 { center.x + half, center.y }, color, 1.0f);
			Wui::LineSegment(ctx, glm::vec2 { center.x, center.y - half },
				glm::vec2 { center.x, center.y + half }, color, 1.0f);
		}

// ----------------------------------------------------------------------------
		struct AnchorPresetDef
		{
			const char* Id;
			const char* Key;
			const char* Label;
			const char* Tip;
			glm::vec2 Min;
			glm::vec2 Max;
			bool KeepMinX;
			bool KeepMinY;
			bool KeepMaxX;
			bool KeepMaxY;
		};

		const AnchorPresetDef kAnchorPresets[] =
		{
			{ "top_left", "panel.ui_designer.anchor.preset.top_left", "Top Left",
				"Anchor to the top-left corner (Min = Max = 0, 0).",
				{ 0.0f, 0.0f }, { 0.0f, 0.0f }, false, false, false, false },
			{ "top_center", "panel.ui_designer.anchor.preset.top_center", "Top Center",
				"Anchor to the top-centre edge (Min = Max = 0.5, 0).",
				{ 0.5f, 0.0f }, { 0.5f, 0.0f }, false, false, false, false },
			{ "top_right", "panel.ui_designer.anchor.preset.top_right", "Top Right",
				"Anchor to the top-right corner (Min = Max = 1, 0).",
				{ 1.0f, 0.0f }, { 1.0f, 0.0f }, false, false, false, false },
			{ "middle_left", "panel.ui_designer.anchor.preset.middle_left", "Middle Left",
				"Anchor to the left-centre edge (Min = Max = 0, 0.5).",
				{ 0.0f, 0.5f }, { 0.0f, 0.5f }, false, false, false, false },
			{ "center", "panel.ui_designer.anchor.preset.center", "Center",
				"Anchor to the parent centre (Min = Max = 0.5, 0.5).",
				{ 0.5f, 0.5f }, { 0.5f, 0.5f }, false, false, false, false },
			{ "middle_right", "panel.ui_designer.anchor.preset.middle_right", "Middle Right",
				"Anchor to the right-centre edge (Min = Max = 1, 0.5).",
				{ 1.0f, 0.5f }, { 1.0f, 0.5f }, false, false, false, false },
			{ "bottom_left", "panel.ui_designer.anchor.preset.bottom_left", "Bottom Left",
				"Anchor to the bottom-left corner (Min = Max = 0, 1).",
				{ 0.0f, 1.0f }, { 0.0f, 1.0f }, false, false, false, false },
			{ "bottom_center", "panel.ui_designer.anchor.preset.bottom_center", "Bottom Center",
				"Anchor to the bottom-centre edge (Min = Max = 0.5, 1).",
				{ 0.5f, 1.0f }, { 0.5f, 1.0f }, false, false, false, false },
			{ "bottom_right", "panel.ui_designer.anchor.preset.bottom_right", "Bottom Right",
				"Anchor to the bottom-right corner (Min = Max = 1, 1).",
				{ 1.0f, 1.0f }, { 1.0f, 1.0f }, false, false, false, false },
			{ "stretch_horizontal", "panel.ui_designer.anchor.preset.stretch_horizontal",
				"Stretch Horizontal",
				"Stretch horizontally: Min X = 0, Max X = 1; the vertical anchor is kept.",
				{ 0.0f, 0.0f }, { 1.0f, 0.0f }, false, true, false, true },
			{ "stretch_vertical", "panel.ui_designer.anchor.preset.stretch_vertical",
				"Stretch Vertical",
				"Stretch vertically: Min Y = 0, Max Y = 1; the horizontal anchor is kept.",
				{ 0.0f, 0.0f }, { 0.0f, 1.0f }, true, false, true, false },
		};

		constexpr std::size_t kAnchorPresetCount = sizeof(kAnchorPresets) / sizeof(kAnchorPresets[0]);

		void ApplyAnchorPreset(UI::UiAnchor& anchor, const AnchorPresetDef& preset)
		{
			if (!preset.KeepMinX) anchor.Min.x = preset.Min.x;
			if (!preset.KeepMinY) anchor.Min.y = preset.Min.y;
			if (!preset.KeepMaxX) anchor.Max.x = preset.Max.x;
			if (!preset.KeepMaxY) anchor.Max.y = preset.Max.y;
		}

		std::array<Wui::WuiRect, kAnchorPresetCount> LayoutAnchorPresets(
			const Wui::WuiRect& nodeBox, const Wui::WuiRect& canvasRect)
		{
			std::array<Wui::WuiRect, kAnchorPresetCount> out {};
			constexpr float cell = 8.0f;
			constexpr float gap = 1.0f;
			constexpr float gridSpan = cell * 3.0f + gap * 2.0f;      // 26
			constexpr float cellSpan = cell;
			constexpr float blockW = gridSpan;                        // 26
			constexpr float rowGap = 2.0f;
			const float rowW = cell * static_cast<float>(kAnchorPresetCount)
				+ rowGap * static_cast<float>(kAnchorPresetCount - 1);
			const float originX = std::max(canvasRect.X + 2.0f,
				canvasRect.X + canvasRect.W - rowW - 6.0f);
			const float originY = canvasRect.Y + 6.0f;
			for (std::size_t i = 0; i < kAnchorPresetCount; ++i)
				out[i] = Wui::WuiRect { originX + static_cast<float>(i) * (cell + rowGap),
					originY, cell, cellSpan };
			return out;
		}

// ----------------------------------------------------------------------------
		enum HandleBits
		{
			HandleNone = 0,
			HandleLeft = 1,
			HandleRight = 2,
			HandleTop = 4,
			HandleBottom = 8,
			HandleAnchorMin = 16,
			HandleAnchorMax = 32,
		};

		struct HandleDef
		{
			int Bits;
			float AnchorX;
			float AnchorY;
		};

		constexpr float kHandleSize = 8.0f;

		const HandleDef kHandles[] =
		{
			{ HandleLeft | HandleTop,     0.0f, 0.0f },
			{ HandleRight | HandleTop,    1.0f, 0.0f },
			{ HandleRight | HandleBottom, 1.0f, 1.0f },
			{ HandleLeft | HandleBottom,  0.0f, 1.0f },
			{ HandleLeft,                 0.0f, 0.5f },
			{ HandleRight,                1.0f, 0.5f },
			{ HandleTop,                  0.5f, 0.0f },
			{ HandleBottom,               0.5f, 1.0f },
		};

		Wui::WuiRect NodeBoxPhysical(const UI::UiViewport& viewport, const Wui::WuiRect& rect)
		{
			Wui::WuiRect box = viewport.DesignRectToPhysical(rect);
			if (box.W < 3.0f || box.H < 3.0f)
				box = Wui::WuiRect { box.X, box.Y, 6.0f, 6.0f };
			return box;
		}

		Wui::WuiRect HandlePhysicalRect(const Wui::WuiRect& box, const HandleDef& handle)
		{
			const float half = kHandleSize * 0.5f;
			return Wui::WuiRect { box.X + handle.AnchorX * box.W - half,
				box.Y + handle.AnchorY * box.H - half, kHandleSize, kHandleSize };
		}

		bool LocateSibling(std::vector<UI::UiNode>& nodes, const std::string& id,
			std::vector<UI::UiNode>** outList, std::size_t* outIndex)
		{
			for (std::size_t index = 0; index < nodes.size(); ++index)
			{
				if (nodes[index].Id == id)
				{
					*outList = &nodes;
					*outIndex = index;
					return true;
				}
				if (LocateSibling(nodes[index].Children, id, outList, outIndex))
					return true;
			}
			return false;
		}

		bool LocateSiblingIndex(const std::vector<UI::UiNode>& nodes, const std::string& id,
			std::size_t* outIndex, std::size_t* outCount)
		{
			for (std::size_t index = 0; index < nodes.size(); ++index)
			{
				if (nodes[index].Id == id)
				{
					*outIndex = index;
					*outCount = nodes.size();
					return true;
				}
				if (LocateSiblingIndex(nodes[index].Children, id, outIndex, outCount))
					return true;
			}
			return false;
		}

		UI::UiNode* FindNodeMutable(std::vector<UI::UiNode>& nodes, const std::string& id)
		{
			for (UI::UiNode& node : nodes)
			{
				if (node.Id == id)
					return &node;
				if (UI::UiNode* found = FindNodeMutable(node.Children, id))
					return found;
			}
			return nullptr;
		}

// ----------------------------------------------------------------------------

		struct NodeLocation
		{
			std::vector<UI::UiNode>* List = nullptr;
			std::size_t Index = 0;
			std::string ParentPath;
		};

		bool LocateNode(std::vector<UI::UiNode>& nodes, const std::string& id,
			const std::string& parentPath, NodeLocation& out)
		{
			for (std::size_t index = 0; index < nodes.size(); ++index)
			{
				if (nodes[index].Id == id)
				{
					out.List = &nodes;
					out.Index = index;
					out.ParentPath = parentPath;
					return true;
				}
				const std::string path = parentPath.empty()
					? nodes[index].Id : (parentPath + "." + nodes[index].Id);
				if (LocateNode(nodes[index].Children, id, path, out))
					return true;
			}
			return false;
		}

		bool LocateRootIndex(const std::vector<UI::UiNode>& nodes, const std::string& id,
			std::size_t* outIndex)
		{
			for (std::size_t index = 0; index < nodes.size(); ++index)
			{
				if (nodes[index].Id == id)
				{
					if (outIndex != nullptr)
						*outIndex = index;
					return true;
				}
			}
			return false;
		}

		std::string MakeUniqueNodeId(const UI::UiDocument& document,
			const std::set<std::string>& reserved, const std::string& parentPath,
			const std::string& type, std::size_t index)
		{
			//
			(void)parentPath;
			std::size_t probe = index;
			std::string id = UI::MakeStableId(std::string(), type, probe);
			while (document.FindNode(id) != nullptr || reserved.find(id) != reserved.end())
			{
				++probe;
				id = UI::MakeStableId(std::string(), type, probe);
			}
			return id;
		}

		void RegenerateSubtreeIds(const UI::UiDocument& document, std::set<std::string>& reserved,
			UI::UiNode& node, const std::string& parentPath, std::size_t index, UI::UiNodeRemap& remap)
		{
			const auto oldId = node.Id, oldKey = node.NodeKey;
			node.Id = MakeUniqueNodeId(document, reserved, parentPath, node.Type, index);
			node.IdWasGenerated = false;
			node.NodeKey = document.FormatVersion >= 2 ? UI::NewUiKey() : std::string();
			remap.Bind(oldKey, oldId, node);
			reserved.insert(node.Id);
			const std::string path = parentPath.empty() ? node.Id : (parentPath + "." + node.Id);
			for (std::size_t child = 0; child < node.Children.size(); ++child)
				RegenerateSubtreeIds(document, reserved, node.Children[child], path, child, remap);
		}

		std::string FindNodePath(const UI::UiDocument& document, const std::string& id)
		{
			std::string path;
			document.ForEachNode([&](const UI::UiNode& node, const std::string& nodePath)
				{
					if (path.empty() && node.Id == id)
						path = nodePath;
				});
			return path;
		}

		std::string& PendingOpenPath()
		{
			static std::string pending;
			return pending;
		}

		std::string ToLowerAscii(std::string text)
		{
			for (char& c : text)
			{
				if (c >= 'A' && c <= 'Z')
					c = static_cast<char>(c - 'A' + 'a');
			}
			return text;
		}

		bool ContainsNoCase(std::string_view haystack, const std::string& lowerNeedle)
		{
			if (lowerNeedle.empty())
				return true;
			return ToLowerAscii(std::string(haystack)).find(lowerNeedle) != std::string::npos;
		}

		std::string JoinTooltipParts(const std::string& first, const std::string& second,
			const std::string& third)
		{
			std::string text = first;
			const auto append = [&text](const std::string& part)
			{
				if (part.empty())
					return;
				if (!text.empty())
					text += " \xC2\xB7 ";
				text += part;
			};
			append(second);
			append(third);
			return text;
		}

		UI::UiProp* FindPropMutable(UI::UiNode& node, std::string_view name)
		{
			for (UI::UiProp& prop : node.Props)
			{
				if (prop.Name == name)
					return &prop;
			}
			return nullptr;
		}

		void WritePropOverride(UI::UiNode& node, const std::string& name, const std::string& value)
		{
			if (UI::UiProp* existing = FindPropMutable(node, name))
			{
				existing->Value = value;
				return;
			}
			node.Props.push_back(UI::UiProp { name, value });
		}

		bool ClearPropOverride(UI::UiNode& node, const std::string& name)
		{
			const auto before = node.Props.size();
			node.Props.erase(std::remove_if(node.Props.begin(), node.Props.end(),
				[&name](const UI::UiProp& prop) { return prop.Name == name; }), node.Props.end());
			return node.Props.size() != before;
		}

		std::string PropertyDefaultText(const Wui::WuiComponentProperty& meta)
		{
			switch (meta.Type)
			{
			case Wui::WuiComponentProperty::Kind::Bool:
				return "false";
			case Wui::WuiComponentProperty::Kind::Float:
			case Wui::WuiComponentProperty::Kind::Int:
				return FormatFloat(meta.DefaultNumber);
			case Wui::WuiComponentProperty::Kind::Color:
				return Wui::FormatComponentColor(meta.DefaultColor);
			case Wui::WuiComponentProperty::Kind::Size2:
				return Wui::FormatComponentSize(meta.DefaultSize.x, meta.DefaultSize.y);
			default:
				return meta.DefaultText;
			}
		}

		std::string PropertyGroupLabel(Wui::WuiComponentPropertyGroup group)
		{
			switch (group)
			{
			case Wui::WuiComponentPropertyGroup::Style:
				return Wui::Tr("panel.ui_designer.props.group.style", "Style");
			case Wui::WuiComponentPropertyGroup::Layout:
				return Wui::Tr("panel.ui_designer.props.group.layout", "Layout");
			case Wui::WuiComponentPropertyGroup::Behavior:
				return Wui::Tr("panel.ui_designer.props.group.behavior", "Behavior");
			default:
				return Wui::Tr("panel.ui_designer.props.group.content", "Content");
			}
		}

// ----------------------------------------------------------------------------
		bool IsLocalizableProperty(const Wui::WuiComponentProperty* meta, const std::string& name)
		{
			if (meta != nullptr && meta->Type == Wui::WuiComponentProperty::Kind::Text)
				return true;
			return name == "label" || name == "title" || name == "text"
				|| name == "placeholder" || name == "rowPrefix";
		}

		struct LocalizationRef
		{
			bool Valid = false;
			bool HasInlineFallback = false;
			std::string Key;
			std::string Fallback;
		};

		LocalizationRef ParseLocalizationRef(const std::string& value)
		{
			LocalizationRef ref;
			if (value.size() < 2 || value.front() != '@')
				return ref;
			const std::size_t separator = value.find('|');
			if (separator == std::string::npos)
			{
				ref.Key = value.substr(1);
				ref.Valid = !ref.Key.empty();
				return ref;
			}
			ref.Key = value.substr(1, separator - 1);
			ref.Fallback = value.substr(separator + 1);
			ref.Valid = !ref.Key.empty() && !ref.Fallback.empty();
			ref.HasInlineFallback = ref.Valid;
			return ref;
		}

		std::string LocalizationPreview(const LocalizationRef& ref, bool& missing)
		{
			missing = false;
			if (!ref.Valid)
				return std::string();
			const bool hasTranslation = Wui::HasLocalizationKey(ref.Key);
			if (hasTranslation)
				return "= " + Wui::Tr(ref.Key, ref.Key);
			if (ref.HasInlineFallback)
				return "= " + ref.Fallback;
			missing = true;
			return "missing key: " + ref.Key;
		}

		std::string LocalizationLanguageList()
		{
			const std::vector<std::string> languages = Wui::LocalizationLanguages();
			std::string joined;
			for (const std::string& language : languages)
			{
				if (!joined.empty())
					joined += ", ";
				joined += language;
			}
			return joined;
		}

// ----------------------------------------------------------------------------
		//
		std::string LocalizedCanvasText(std::string_view text)
		{
			if (!text.empty() && text.front() == '@')
			{
				const std::size_t separator = text.find('|');
				if (separator == std::string_view::npos)
				{
					const std::string key(text.substr(1));
					return Wui::Tr(key, key);
				}
				const std::string key(text.substr(1, separator - 1));
				const std::string fallback(text.substr(separator + 1));
				if (key.empty() || fallback.empty())
					return std::string(text);
				return Wui::Tr(key, fallback);
			}
			return std::string(text);
		}

		const std::string* NodePropValue(const UI::UiNodeInstance& node, std::string_view name)
		{
			if (node.Source == nullptr)
				return nullptr;
			const UI::UiProp* prop = node.Source->FindProp(name);
			return prop != nullptr ? &prop->Value : nullptr;
		}

		std::string CanvasNodeText(const UI::UiNodeInstance& node)
		{
			static constexpr std::string_view kTextProps[] = { "text", "label", "title" };
			for (std::string_view name : kTextProps)
			{
				const std::string* value = NodePropValue(node, name);
				if (value != nullptr && !value->empty())
					return LocalizedCanvasText(*value);
			}
			return std::string();
		}

		bool TryParseNodeColor(const UI::UiNodeInstance& node, std::string_view name, Wui::WuiColor& out)
		{
			const std::string* value = NodePropValue(node, name);
			return value != nullptr && !value->empty() && Wui::ParseComponentColor(*value, out);
		}

		bool CanvasNodeColor(const UI::UiNodeInstance& node, std::string_view primary,
			std::string_view secondary, Wui::WuiColor& out)
		{
			if (TryParseNodeColor(node, primary, out))
				return true;
			return !secondary.empty() && TryParseNodeColor(node, secondary, out);
		}

		float CanvasNodeFontSize(const UI::UiNodeInstance& node, float fallback)
		{
			const std::string* value = NodePropValue(node, "fontSize");
			if (value == nullptr || value->empty())
				return fallback;
			char* end = nullptr;
			const float parsed = std::strtof(value->c_str(), &end);
			if (end == value->c_str())
				return fallback;
			return std::clamp(parsed, 8.0f, 48.0f);
		}

// ----------------------------------------------------------------------------
		std::string_view StateScopeSuffix(std::string_view name)
		{
			const std::size_t dot = name.rfind('.');
			return dot == std::string_view::npos ? name : name.substr(dot + 1);
		}

		const std::vector<Wui::WuiComponentState>* PropStateOptions(const UI::UiNode& node)
		{
			const Wui::WuiComponentDesc* component = UI::UiNodeRegistry::Component(node.Type);
			if (component == nullptr || component->States.size() < 2)
				return nullptr;
			return &component->States;
		}

		std::string DefaultPropState(const std::vector<Wui::WuiComponentState>& states)
		{
			for (const Wui::WuiComponentState& state : states)
			{
				if (state.Id == "default")
					return state.Id;
			}
			return states.empty() ? std::string() : states.front().Id;
		}

		std::string ComponentDisplayName(std::string_view type)
		{
			const UI::UiNodeTypeDesc* desc = UI::UiNodeRegistry::Find(type);
			const std::string componentId = desc != nullptr ? desc->ComponentId : std::string(type);
			const std::string typeName = desc != nullptr ? desc->Type : std::string(type);
			const std::string componentName = Wui::Tr("wui.component." + componentId + ".name", typeName);
			return Wui::Tr("wui.node." + typeName + ".name", componentName);
		}

		std::string ComponentDisplayDoc(std::string_view type)
		{
			const UI::UiNodeTypeDesc* desc = UI::UiNodeRegistry::Find(type);
			const std::string componentId = desc != nullptr ? desc->ComponentId : std::string(type);
			const std::string typeName = desc != nullptr ? desc->Type : std::string(type);
			const Wui::WuiComponentDesc* component = UI::UiNodeRegistry::Find(type) != nullptr
				? UI::UiNodeRegistry::Component(type) : nullptr;
			const std::string typeDoc = desc != nullptr ? desc->Doc : std::string();
			const std::string componentDoc = !typeDoc.empty()
				? typeDoc : (component != nullptr ? component->SizeNotes : std::string());
			const std::string shared = Wui::Tr("wui.component." + componentId + ".doc", componentDoc);
			return Wui::Tr("wui.node." + typeName + ".doc", shared);
		}

		const char* StateDocFallback(std::string_view id)
		{
			if (id == "default")
				return "Base look when no other state is active; other states fall back to it.";
			if (id == "hover")
				return "Shown while the pointer is over the control.";
			if (id == "pressed")
				return "Shown while the control is being pressed down.";
			if (id == "focus")
				return "Shown while the control owns keyboard focus.";
			if (id == "disabled")
				return "Shown when the control is disabled and cannot be interacted with.";
			if (id == "checked")
				return "Shown when the option is on (checkbox / toggle).";
			if (id == "on")
				return "Shown when the switch is on.";
			if (id == "off")
				return "Shown when the switch is off.";
			if (id == "selected")
				return "Shown when this item is the selected one.";
			if (id == "open")
				return "Shown while the popup / list is open.";
			return "Visual state of this control; pick one to edit only the properties scoped to it.";
		}
	}

// ----------------------------------------------------------------------------

	void UiDesignerPanel::RequestOpenPath(const std::string& logicalPath)
	{
		std::string normalized = logicalPath;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		PendingOpenPath() = normalized;
	}

	void UiDesignerPanel::ConsumeOpenRequest()
	{
		std::string pending = PendingOpenPath();
		if (pending.empty())
			return;
		PendingOpenPath().clear();
		const auto target = ResolveInputPath(pending);
		// Reactivating the same editor must preserve selection, canvas, drafts
		// and simulation. The session's normal refresh path handles disk edits.
		if (m_Session && m_Session == UiDocumentSession::Find(target)) return;
		LoadFrom(target);
	}

	const std::filesystem::path& UiDesignerPanel::ContentRoot()
	{
		if (!m_ContentRootResolved)
		{
			m_ContentRootResolved = true;
			//
			m_ContentRoot = World::Paths::AssetRoot();
			if (m_ContentRoot.empty())
			{
				std::error_code error;
				m_ContentRoot = std::filesystem::current_path(error);
			}
		}
		return m_ContentRoot;
	}

	std::filesystem::path UiDesignerPanel::ResolveInputPath(const std::string& text)
	{
		const std::string trimmed = TrimCopy(text);
		if (trimmed.empty())
			return {};
		if (trimmed.rfind("engine/", 0) == 0 || trimmed.rfind("Engine/", 0) == 0)
			return World::Paths::EngineContentRoot() / std::filesystem::u8path(trimmed.substr(7));
		std::filesystem::path path = std::filesystem::u8path(trimmed);
		if (path.is_relative())
		{
			const std::filesystem::path& root = ContentRoot();
			std::error_code error;
			path = (root.empty() ? std::filesystem::current_path(error) : root) / path;
		}
		return path;
	}

	bool UiDesignerPanel::OpenDocumentPath(const std::string& logicalPath)
	{
		const auto target = ResolveInputPath(logicalPath);
		if (target.empty()) return false;
		if (m_Session && m_Session == UiDocumentSession::Find(target)) return true;
		return LoadFrom(target);
	}

	std::string UiDesignerPanel::DocumentAssetPath() const
	{
		const auto& file = m_Session ? m_Session->File() : m_Path;
		if (file.empty()) return {};
		const auto relative = file.lexically_relative(Paths::AssetRoot());
		if (!relative.empty() && *relative.begin() != "..") return relative.generic_u8string();
		const auto engine = file.lexically_relative(Paths::EngineContentRoot());
		if (!engine.empty() && *engine.begin() != "..") return "engine/" + engine.generic_u8string();
		return file.generic_u8string();
	}

	bool UiDesignerPanel::LoadFrom(const std::filesystem::path& path)
	{
		CommitNodeEdit();
		std::string error;
		auto session = UiDocumentSession::Open(path, &error);
		if (!session)
		{
			m_Status = Wui::Tr("panel.ui_designer.load_failed", "Load failed: ") + error;
			return false;
		}
		session->Refresh(&error);
		if (session->TextInvalid() && !UiDocumentSession::IsLuau(path))
		{
			m_Status = Wui::Tr("panel.ui_designer.load_failed", "Load failed: ") + session->Diagnostic();
			return false;
		}
		m_SaveWarningRevision = 0;
		m_Session = std::move(session);
		// Never reuse hit geometry, scroll state or a gesture from another file.
		m_Screen = {};
		m_CanvasError.clear();
		m_CanvasPanning = false;
		m_OutlineDragActive = false;
		m_OutlineDragId.clear();
		m_ChoosingTemplate = false;
		m_PendingNumbers = false;
		m_SessionRevision = 0;
		m_GameMotion.Reset();
		m_Simulation.reset();
		m_SimulationTab = false;
		m_GameSampleActive = false;
		m_GameSampleId.clear();
		m_GamePreviewState = 0;
		m_ShowDocumentInfo = false;
		m_Path = path;

		ClearSelection();
		CancelDrag();
		CancelNodeEdit();
		CancelOutlineRename();
		m_Collapsed.clear();
		m_OutlineScroll = m_PropertyScroll = m_RecentScroll = 0.0f;
		m_ConfirmUpgrade = m_RequestUpgrade = false;
		m_Status = error.empty() ? Wui::Tr("panel.ui_designer.loaded", "Loaded ") : error;
		SyncSession();
		if (!m_Document.Nodes.empty()) m_SelectedId = m_Document.Nodes.front().Id;
		return true;
	}

	std::string UiDesignerPanel::LayoutIdentity() const
	{
		return (m_Document.DocumentKey.empty() ? m_Path.generic_u8string() : m_Document.DocumentKey) + "\n";
	}

	bool UiDesignerPanel::SaveTo(const std::filesystem::path& path)
	{
		if (!m_Session || path != m_Path || m_ReadOnly) return false;
		CommitNodeEdit();
		const auto prefix = LayoutIdentity();
		const bool unfinished = m_PendingNumbers || std::any_of(m_FieldDrafts.begin(), m_FieldDrafts.end(), [&](const auto& pair) {
			return pair.first.compare(0, prefix.size(), prefix) == 0;
		});
		if (unfinished && m_SaveWarningRevision != m_Session->Revision())
		{
			m_SaveWarningRevision = m_Session->Revision();
			m_Status = Wui::Tr("panel.ui_designer.save.partial", "Some fields are incomplete. Save again to write only applied changes. Draft fields will be kept.");
			return false;
		}
		m_SaveWarningRevision = 0;
		std::string error;
		const bool ok = m_Session->Save(&error);
		SyncSession();
		m_ReviewConflicts = m_Session->HasConflicts();
		m_Status = ok ? Wui::Tr("panel.ui_designer.saved", "Saved ")
			: Wui::Tr("panel.ui_designer.save_failed", "Save failed: ") + error;
		return ok;
	}

	void UiDesignerPanel::RebuildScreen()
	{
		m_ScreenDirty = false;
		std::string error;
		// Preview transient data on a private copy. Half-entered inspector rows
		// remain in the editor draft and still block Save until complete.
		auto preview = m_Document;
		preview.ForEachNode([&](UI::UiNode& node, const std::string&)
		{
			node.Bind.erase(std::remove_if(node.Bind.begin(), node.Bind.end(), BindingRowIncomplete), node.Bind.end());
			node.On.erase(std::remove_if(node.On.begin(), node.On.end(), CommandRowIncomplete), node.On.end());
			if (m_GameSampleActive && node.Id == m_GameSampleId)
			{
				if (node.Type == "Label") WritePropOverride(node, "text", m_GameSampleText);
				else if (node.Type == "Button") WritePropOverride(node, "label", m_GameSampleText);
				else if (node.Type == "ProgressBar" || node.Type == "Slider")
					WritePropOverride(node, "value", FormatFloat(m_GameSampleValue));
			}
		});
		const bool expanded = ExpandComponentPreview(preview, &error);
		if (expanded) ApplyTimelinePreview(preview);
		if (!m_CanvasError.empty() && m_Status == m_CanvasError) m_Status.clear();
		m_CanvasError.clear();
		if (!expanded || !m_Screen.Build(preview, &error))
		{
			m_Screen = {};
			CancelDrag();
			m_CanvasPanning = false;
			m_CanvasError = Wui::Tr("panel.ui_designer.build_failed", "Cannot build screen: ") + error;
			m_Status = m_CanvasError;
		}
	}

	UI::UiNode* UiDesignerPanel::MutableSelectedNode()
	{
		if (m_SelectedId.empty())
			return nullptr;
		UI::UiNode* found = nullptr;
		m_Document.ForEachNode([&](UI::UiNode& node, const std::string&)
		{
			if (found == nullptr && node.Id == m_SelectedId)
				found = &node;
		});
		return found;
	}

	const UI::UiNode* UiDesignerPanel::SelectedNode() const
	{
		return m_SelectedId.empty() ? nullptr : m_Document.FindNode(m_SelectedId);
	}

	bool UiDesignerPanel::IsCollapsed(const std::string& nodeId) const
	{
		const auto found = m_Collapsed.find(nodeId);
		return found != m_Collapsed.end() && found->second;
	}

// ----------------------------------------------------------------------------

	void UiDesignerPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = Wui::Tr("panel.ui_designer", "UI Designer");
		if (!(rect.W > 1.0f) || !(rect.H > 1.0f))
			return;

		if (ctx.PanelId().empty() || ctx.PanelId() == Id()) ConsumeOpenRequest();
		if (m_Session && !m_PendingEditValid && m_Drag == CanvasDrag::None)
		{
			if (ctx.Frame() >= m_LastDiskCheck + 60 && !m_TextFocusLatched)
			{
				m_LastDiskCheck = ctx.Frame();
				std::string error;
				if (!m_Session->Refresh(&error) && !m_Session->HasConflicts()) m_Status = error;
			}
			SyncSession();
		}
		m_ReadOnly = host.IsReadOnlyMode() || (m_Session && m_Session->TextInvalid());
		if (m_ReadOnly && m_Drag != CanvasDrag::None)
		{
			if (m_DragBeforeValid) RestoreDocument(m_DragBefore);
			CancelDrag();
		}
		if (m_ChoosingTemplate && (host.IsReadOnlyMode() || ctx.WasKeyTriggered(KeyCodes::Escape)))
			m_ChoosingTemplate = false;
		if (!m_ChoosingTemplate && !m_ReadOnly && !m_ReviewConflicts &&
			!ctx.IsPopupOpen(Wui::HashId("ui_designer.document.menu")) &&
			!ctx.IsPopupOpen(Wui::HashId("ui_designer.props.state.field")) &&
			!ctx.IsPopupOpen(Wui::HashId("ui_designer.jump")) && host.PanelHasEditingFocus(ctx.PanelId().c_str()) &&
			!(m_SimulationTab && m_Simulation && m_Simulation->Keyboard)) HandleShortcuts(ctx);

		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.WindowBg, 0.0f);

		const DesignerToolbar toolbar(rect);
		const float toolbarHeight = std::min(toolbar.Height, rect.H);
		const float statusHeight = rect.H > 120.0f ? kStatusHeight : 0.0f;
		RenderToolbar(ctx, Wui::WuiRect { rect.X, rect.Y, rect.W, toolbarHeight }, host);
		m_ReadOnly = host.IsReadOnlyMode() || (m_Session && m_Session->TextInvalid());

		RenderDocumentMenu(ctx, toolbar.Document, host);
		const float barHeight = RenderSourceBar(ctx, { rect.X, rect.Y + toolbarHeight, rect.W,
			std::max(0.0f, rect.H - toolbarHeight - statusHeight) }, host);
		const Wui::WuiRect body { rect.X, rect.Y + toolbarHeight + barHeight, rect.W,
			std::max(0.0f, rect.H - toolbarHeight - statusHeight - barHeight) };

		const float innerWidth = std::max(0.0f, body.W - kColumnPad * 2.0f - kSplitterWidth * 2.0f);
		if (m_ReviewConflicts && m_Session && m_Session->HasConflicts())
			RenderConflicts(ctx, body, host);
		else if (body.W < 160 || body.H < 48 || !m_HasDocument)
			RenderCanvas(ctx, body, host);
		else
		{
			// In a narrow dock the tree and canvas share the top row. Keep the
			// inspector full width below them so its value fields remain usable.
			const bool stacked = innerWidth < kMinColumnWidth + kMinInspectorWidth + kMinCanvasWidth;
			const float columnTop = body.Y + kColumnPad;
			const float columnHeight = std::max(0.0f, body.H - kColumnPad * 2.0f);
			const float available = body.W - 2 * kColumnPad;
			const float maxLeft = std::max(kMinColumnWidth, innerWidth - kMinCanvasWidth - kMinInspectorWidth);
			const float leftWidth = stacked ? std::min(kMinColumnWidth, std::floor(available * 0.40f))
				: std::clamp(m_LeftWidth, kMinColumnWidth, maxLeft);
			const float maxRight = std::max(kMinInspectorWidth, innerWidth - kMinCanvasWidth - leftWidth);
			const float rightWidth = stacked ? available : std::clamp(m_RightWidth, kMinInspectorWidth, maxRight);
			const float canvasWidth = stacked ? available - leftWidth - kSplitterWidth : innerWidth - leftWidth - rightWidth;
			const float topHeight = stacked ? std::floor(columnHeight * 0.48f) : columnHeight;
			const float paletteHeight = !m_ReadOnly && topHeight > 260.0f
				? std::clamp(topHeight * 0.42f, 140.0f, 320.0f) : 0.0f;
			const float left = body.X + kColumnPad;
			const Wui::WuiRect outlineRect {left, columnTop, leftWidth, topHeight - paletteHeight};
			const Wui::WuiRect paletteRect {left, columnTop + outlineRect.H + 4, leftWidth, paletteHeight - 4};
			const Wui::WuiRect leftSplitter {left + leftWidth, columnTop, kSplitterWidth, topHeight};
			const Wui::WuiRect canvasRect {leftSplitter.X + kSplitterWidth, columnTop, canvasWidth, topHeight};
			const Wui::WuiRect rightSplitter {canvasRect.X + canvasWidth, columnTop, kSplitterWidth, topHeight};
			const Wui::WuiRect propertiesRect = stacked
				? Wui::WuiRect {left, columnTop + topHeight + 4, rightWidth, columnHeight - topHeight - 4}
				: Wui::WuiRect {rightSplitter.X + kSplitterWidth, columnTop, rightWidth, columnHeight};

			RenderOutline(ctx, outlineRect, host);
			if (paletteRect.H > 0.0f) RenderNodePalette(ctx, paletteRect, host);
			RenderCanvas(ctx, canvasRect, host);
			std::vector<std::string> keys;
			for (const auto& id : EffectiveSelection())
				if (const auto* selected = m_Document.FindNode(id))
					keys.push_back(selected->NodeKey.empty() ? selected->Id : selected->NodeKey);
			std::sort(keys.begin(), keys.end());
			std::string selection;
			for (const auto& key : keys) selection += std::to_string(key.size()) + ":" + key;
			const auto document = 0x5755490000000000ull | Wui::HashId(LayoutIdentity().c_str());
			const auto binding = ctx.SetEditBinding(document, Wui::HashId(selection.c_str()), m_EditCompact ? 2 : 1);
			RenderProperties(ctx, propertiesRect, host);
			m_PendingNumbers = ctx.PendingNumericDrafts(document) != 0;
			ctx.SetEditBinding(binding);

			if (!stacked)
			{
				Wui::Splitter(ctx, Wui::HashId("ui_designer.split.left"), leftSplitter, true,
					m_LeftWidth, kMinColumnWidth, maxLeft, theme);
				Wui::Splitter(ctx, Wui::HashId("ui_designer.split.right"), rightSplitter, true,
					m_RightWidth, kMinInspectorWidth, maxRight, theme, /*reverse=*/true);
			}
		}

		if (statusHeight > 0.0f)
		{
			const Wui::WuiRect status { rect.X, rect.Y + rect.H - statusHeight, rect.W, statusHeight };
			Wui::PanelBackground(ctx, status, theme.PanelHeader, 0.0f);
			std::string message = m_Status;
			if (m_Simulation && !m_Simulation->Error.empty()) message = m_Simulation->Error;
			if (m_Session && !m_Session->Valid()) message = m_Session->Diagnostic();
			if (!m_Session && message.empty()) message = Wui::Tr("panel.ui_designer.status_idle", "No document open");
			const std::string version = m_Session ? (UiDocumentSession::IsLuau(m_Path) ? "Luau  v" : ".wui  v")
				+ std::to_string(m_Document.FormatVersion) + "  r" + std::to_string(m_SessionRevision)
				+ (m_Session->Dirty() ? "  *" : "") : std::string();
			const std::string file = m_Session ? m_Path.filename().u8string() : std::string();
			const float width = std::max(0.0f, status.W - 16);
			const float font = theme.FontSizeSmall;
			const float versionW = std::min(width, ctx.MeasureTextWidth(version, font));
			const float rest = std::max(0.0f, width - versionW - (versionW > 0 ? 12 : 0));
			const float fileW = file.empty() ? 0 : std::min(ctx.MeasureTextWidth(file, font),
				message.empty() ? rest : std::floor(rest * 0.52f));
			const float msgX = fileW > 0 ? fileW + 12 : 0;
			Wui::ClipScope statusClip(ctx, status);
			if (fileW > 0) Wui::Label(ctx, {status.X + 8, status.Y + 4},
				Wui::EllipsizeMiddleToWidth(ctx, file, fileW, font), theme.Text, font);
			if (rest > msgX) Wui::Label(ctx, {status.X + 8 + msgX, status.Y + 4},
				Wui::EllipsizeMiddleToWidth(ctx, message, rest - msgX, font),
				m_Session && !m_Session->Valid() ? theme.Warning : theme.TextMuted, font);
			if (versionW > 0) Wui::Label(ctx, {status.X + 8 + width - versionW, status.Y + 4}, version, theme.TextMuted, font);
			Wui::WuiAccessNode item;
			item.Id = Wui::HashId("ui_designer.status");
			item.Kind = "label";
			if (m_Session) item.Path = m_Path.lexically_relative(ContentRoot()).generic_u8string();
			item.Rect = status;
			item.Interactive = false;
			item.Label = Wui::Tr("panel.ui_designer.path", "Layout file");
			item.Value = file + "  " + version + "  " + message;
			item.Tooltip = item.Value;
			Wui::WuiAccessibility::Get().Register(item);
			Wui::Tooltip(ctx, status, item.Tooltip);
		}

		if (m_PendingEditValid && !ctx.Input().MouseDown[0])
			CommitNodeEdit();
		if (m_Session && !m_ReadOnly && !m_PendingEditValid && m_Drag == CanvasDrag::None &&
			m_SessionRevision == m_Session->Revision() && !UI::UiDocumentsEquivalent(m_Document, m_Session->Document()))
			PushDocumentUndo(Wui::Tr("panel.ui_designer.edit", "Edit"), m_Session->Document());
		m_TextFocusLatched = ctx.IsTextInputActive() || Wui::WuiTextFocus::Get().Active();

		if (m_PendingSave)
		{
			m_PendingSave = false;
			SaveTo(m_Path);
		}
		PublishArtSelection();
	}

	void UiDesignerPanel::RenderToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelHeader, 0.0f);

		Wui::ClipScope clip(ctx, rect);
		const DesignerToolbar slots(rect);
		const auto menu = Wui::HashId("ui_designer.document.menu");
		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.document"), slots.Document,
			Wui::Tr("panel.ui_designer.document", "Document"), theme, m_Session != nullptr,
			ctx.IsPopupOpen(menu), Wui::Tr("panel.ui_designer.document.tip", "Source, document information and format options")))
		{
			if (ctx.IsPopupOpen(menu)) ctx.ClosePopup(menu);
			else
			{
				ctx.CloseAllPopups();
				m_ShowDocumentInfo = m_Session && !m_Session->Valid();
				m_ConfirmUpgrade = false;
				m_ConversionPath.clear();
				m_DocumentMenuScroll = 0;
				ctx.OpenPopup(menu);
			}
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.undo"), slots.Undo,
			Wui::Tr("panel.ui_designer.undo", "Undo"), theme, !m_ReadOnly && m_Session && m_Session->CanUndo(), false,
			Wui::Tr("panel.ui_designer.undo.tip", "Undo the last designer edit (Ctrl+Z)")))
		{
			UndoDocument();
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.redo"), slots.Redo,
			Wui::Tr("panel.ui_designer.redo", "Redo"), theme, !m_ReadOnly && m_Session && m_Session->CanRedo(), false,
			Wui::Tr("panel.ui_designer.redo.tip", "Redo the last undone edit (Ctrl+Y)")))
		{
			RedoDocument();
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.open"), slots.Open,
			Wui::Tr("panel.ui_designer.open", "Open"), theme, true, false,
			Wui::Tr("panel.ui_designer.open.tip", "Open a .wui or declarative .ui.luau layout")))
		{
			const auto selected = FileDialogs::OpenFile("UI (*.wui;*.ui.luau)\0*.wui;*.ui.luau\0");
			if (!selected.empty())
			{
				std::filesystem::path logical;
				if (UI::UiDocumentLogicalPath(ContentRoot(), std::filesystem::path(selected), logical, &m_Status))
					host.OpenAsset(logical.generic_u8string());
			}
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.reload"), slots.Reload,
			Wui::Tr("panel.ui_designer.reload", "Reload"), theme, true, false,
			Wui::Tr("panel.ui_designer.reload.tip", "Check the file for changes and merge with the shared draft")))
		{
			if (m_Path.empty())
				m_Status = Wui::Tr("panel.ui_designer.need_path", "Enter a .wui or .ui.luau path first");
			else
				LoadFrom(m_Path);
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.save"), slots.Save,
			m_Session && m_Session->LastSaveState() == UiDocumentSession::SaveState::AwaitingVerification
				? Wui::Tr("panel.ui_designer.verify", "Verify") : Wui::Tr("panel.ui_designer.save", "Save"),
			theme, !m_ReadOnly && m_HasDocument, true,
			Wui::Tr("panel.ui_designer.save.tip", "Write the document back to disk (atomic)")))
		{
			m_PendingSave = true;
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.save_as"), slots.SaveAs,
			Wui::Tr("panel.ui_designer.save_as", "Save as"), theme, m_Session && !m_ReadOnly && m_Session->Valid()
				&& !m_Session->HasConflicts(), false, Wui::Tr("panel.ui_designer.save_as.tip", "Create a new layout with independent identities. Existing files are never replaced.")))
		{
			CommitNodeEdit();
			const bool luau = UiDocumentSession::IsLuau(m_Path);
			const auto selected = FileDialogs::SaveFile(luau ? "UI Luau (*.ui.luau)\0*.ui.luau\0" : "UI (*.wui)\0*.wui\0",
				UiAssetOperations::CopyDestination(m_Path, m_Path.parent_path()).generic_u8string(), luau ? "ui.luau" : "wui");
			if (!selected.empty())
			{
				const auto chosen = std::filesystem::u8path(selected);
				const auto path = chosen.parent_path() / UiAssetOperations::RenamedFile(m_Path, chosen.filename());
				std::filesystem::path logical;
				if (UI::UiDocumentLogicalPath(ContentRoot(), path, logical, &m_Status) &&
					UiAssetOperations::Copy(m_Path, path, &m_Status))
					host.OpenAsset(logical.generic_u8string());
			}
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.fit"), slots.Fit,
			Wui::Tr("panel.ui_designer.fit", "Fit"), theme, m_HasDocument, false,
			Wui::Tr("panel.ui_designer.fit.tip",
				"Fit the whole design into the canvas (F); wheel zooms, middle/space drag pans")))
		{
			m_CanvasZoom = 1.0f;
			m_CanvasPan = glm::vec2 { 0.0f, 0.0f };
			m_Status = Wui::Tr("panel.ui_designer.view_reset", "Canvas view reset");
		}

// ----------------------------------------------------------------------------
		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.new"), slots.New,
			Wui::Tr("panel.ui_designer.new", "New…"), theme, !host.IsReadOnlyMode(), m_ChoosingTemplate,
			Wui::Tr("panel.ui_designer.new.tip",
				"Choose a template and file format before creating a layout")))
		{
			m_ChoosingTemplate = !m_ChoosingTemplate;
		}


		const bool canDelete = !m_ReadOnly && CanDeleteSelected();
		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.delete"), slots.Delete,
			Wui::Tr("panel.ui_designer.delete", "Delete"), theme, canDelete, false,
			canDelete
				? Wui::Tr("panel.ui_designer.delete.tip", "Remove the selected node (and its children)")
				: Wui::Tr("panel.ui_designer.delete.disabled",
					"Select a node first; the last root node cannot be deleted")))
		{
			DeleteSelectedNode();
		}

		const bool canDuplicate = !m_ReadOnly && CanDuplicateSelected();
		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.duplicate"), slots.Duplicate,
			Wui::Tr("panel.ui_designer.duplicate", "Duplicate"), theme, canDuplicate, false,
			canDuplicate
				? Wui::Tr("panel.ui_designer.duplicate.tip", "Deep-copy the selected subtree and select the copy")
				: Wui::Tr("panel.ui_designer.duplicate.disabled", "Select a node first")))
		{
			DuplicateSelectedNode();
		}
	}

	void UiDesignerPanel::RenderOutline(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 2.0f);
		Wui::Label(ctx, glm::vec2 { rect.X + 6.0f, rect.Y + 4.0f },
			Wui::Tr("panel.ui_designer.outline", "Outline"), theme.TextMuted, theme.FontSizeCaption);

		if (!m_ReadOnly && rect.W >= kMinColumnWidth)
		{
			constexpr float headerHeight = 20.0f;
			constexpr float moveWidth = 20.0f;
			const float headerY = rect.Y + 1.0f;
			float buttonX = rect.X + rect.W - 4.0f - moveWidth;
			if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.outline.outdent"),
				Wui::WuiRect { buttonX, headerY, moveWidth, headerHeight },
				"\xE2\x86\x90", theme, CanOutdentSelected(), false,
				Wui::Tr("panel.ui_designer.outline.outdent.tip",
					"Outdent: become the next sibling of the parent (move up one level)")))
			{
				OutdentSelectedNode();
			}
			buttonX -= moveWidth + 3.0f;
			if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.outline.indent"),
				Wui::WuiRect { buttonX, headerY, moveWidth, headerHeight },
				"\xE2\x86\x92", theme, CanIndentSelected(), false,
				Wui::Tr("panel.ui_designer.outline.indent.tip",
					"Indent: become a child of the previous sibling (move down one level)")))
			{
				IndentSelectedNode();
			}
			buttonX -= moveWidth + 3.0f;
			if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.outline.down"),
				Wui::WuiRect { buttonX, headerY, moveWidth, headerHeight },
				"\xE2\x86\x93", theme, CanMoveSelected(1), false,
				Wui::Tr("panel.ui_designer.outline.down.tip", "Move node down (later in draw order)")))
			{
				MoveSelectedNode(1);
			}
			buttonX -= moveWidth + 3.0f;
			if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.outline.up"),
				Wui::WuiRect { buttonX, headerY, moveWidth, headerHeight },
				"\xE2\x86\x91", theme, CanMoveSelected(-1), false,
				Wui::Tr("panel.ui_designer.outline.up.tip", "Move node up (earlier in draw order)")))
			{
				MoveSelectedNode(-1);
			}
			buttonX -= moveWidth + 3.0f;
			if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.outline.rename"),
				Wui::WuiRect { buttonX, headerY, moveWidth, headerHeight },
				Wui::Tr("panel.ui_designer.outline.rename", "R"), theme, !m_SelectedId.empty(), false,
				Wui::Tr("panel.ui_designer.outline.rename.tip",
					"Rename the selected node (double-clicking its row does the same)")))
			{
				BeginOutlineRename(m_SelectedId);
			}
		}

		const Wui::WuiRect area { rect.X + 4.0f, rect.Y + 24.0f,
			std::max(0.0f, rect.W - 8.0f), std::max(0.0f, rect.H - 28.0f) };

		m_OutlineIds.clear();
		std::vector<Wui::TreeViewItem> items;
		if (m_HasDocument)
			AppendOutlineItems(m_Document.Nodes, 0, items);

		const Wui::TreeViewResult result = Wui::TreeView(ctx, area, items, kTreeRowHeight,
			m_OutlineScroll, theme, Wui::HashId("ui_designer.outline.tree"));

		const std::string selectionBefore = m_SelectedId;
		const auto nodeIdAt = [&](int index) -> const std::string*
		{
			if (index < 0 || static_cast<std::size_t>(index) >= m_OutlineIds.size())
				return nullptr;
			return &m_OutlineIds[static_cast<std::size_t>(index)];
		};
		if (const std::string* id = nodeIdAt(result.ClickedArrow))
			m_Collapsed[*id] = !IsCollapsed(*id);
		if (const std::string* id = nodeIdAt(result.KeyToggleExpand))
			m_Collapsed[*id] = !IsCollapsed(*id);
		if (const std::string* id = nodeIdAt(result.Clicked))
		{
			if (!m_ReadOnly && ctx.Input().Ctrl)
				ToggleSelected(*id);
			else
			{
				m_SelectedId = *id;
				m_SelectedIds.clear();
			}
			if (!m_ReadOnly && !m_OutlineRenameActive)
			{
				m_OutlineDragActive = false;
				m_OutlineDragId = *id;
				m_OutlineDragStart = ctx.Input().MousePos;
			}
		}
		if (const std::string* id = nodeIdAt(result.DoubleClicked))
		{
			m_SelectedId = *id;
			m_SelectedIds.clear();
			if (!m_ReadOnly) BeginOutlineRename(*id);
		}
		if (const std::string* id = nodeIdAt(result.KeyActivate))
		{
			m_SelectedId = *id;
			m_SelectedIds.clear();
		}
		if (const std::string* id = nodeIdAt(result.KeyMoveTo))
		{
			m_SelectedId = *id;
			m_SelectedIds.clear();
		}
		if (m_ReadOnly)
		{
			if (m_OutlineRenameActive) CancelOutlineRename();
			m_OutlineDragActive = false;
			m_OutlineDragId.clear();
			return;
		}
		if (m_SelectedId != selectionBefore)
			CommitNodeEdit();

// ----------------------------------------------------------------------------
		if (m_OutlineRenameActive)
		{
			std::size_t renameIndex = m_OutlineIds.size();
			for (std::size_t i = 0; i < m_OutlineIds.size(); ++i)
			{
				if (m_OutlineIds[i] == m_OutlineRenameNodeId)
				{
					renameIndex = i;
					break;
				}
			}
			const bool rowUsable = renameIndex < m_OutlineIds.size()
				&& renameIndex < result.ItemRects.size()
				&& result.ItemRects[renameIndex].Y + kTreeRowHeight * 0.5f >= area.Y
				&& result.ItemRects[renameIndex].Y + kTreeRowHeight * 0.5f <= area.Y + area.H;
			if (!rowUsable)
			{
				CancelOutlineRename();
			}
			else
			{
				const Wui::WuiRect row = result.ItemRects[renameIndex];
				const Wui::WuiRect field { row.X + 18.0f, row.Y + 1.0f,
					std::max(40.0f, row.W - 22.0f), std::max(10.0f, row.H - 2.0f) };
				const Wui::WuiId renameId = Wui::HashId("ui_designer.outline.rename.field");
				bool focusRequestedThisFrame = false;
				if (ctx.Focus() == renameId)
					m_OutlineRenameHadFocus = true;
				if (m_OutlineRenameFocusPending || (!m_OutlineRenameHadFocus && m_OutlineRenameFocusTries < 4))
				{
					ctx.SetFocus(renameId);
					ctx.SetTextInputActive(true);
					m_OutlineRenameFocusPending = false;
					focusRequestedThisFrame = true;
					++m_OutlineRenameFocusTries;
				}
				const bool cancelRequested = ctx.Focus() == renameId
					&& ctx.IsKeyPressed(KeyCodes::Escape);
				if (ctx.Focus() == renameId) ctx.SetTextInputActive(true);
				const std::string error = TrimCopy(m_OutlineRenameBuffer).empty()
					? Wui::Tr("panel.ui_designer.rename.error.empty", "Name cannot be empty") : std::string();
				const bool submitted = Wui::TextFieldEx(ctx, renameId, field,
					m_OutlineRenameBuffer, theme, error);
				if (cancelRequested)
				{
					CancelOutlineRename();
				}
				else if (submitted)
				{
					if (!CommitOutlineRename(m_OutlineRenameBuffer))
					{
						ctx.SetFocus(renameId);
						ctx.SetTextInputActive(true);
					}
				}
				else if (m_OutlineRenameHadFocus && ctx.Focus() != renameId)
				{
					if (!CommitOutlineRename(m_OutlineRenameBuffer))
						CancelOutlineRename();
				}
			}
		}

// ----------------------------------------------------------------------------
		const Wui::WuiInputState& input = ctx.Input();
		if (!m_OutlineDragId.empty() && input.MouseDown[0])
		{
			if (!m_OutlineDragActive &&
				glm::distance(input.MousePos, m_OutlineDragStart) > 4.0f)
				m_OutlineDragActive = true;
		}
		if (!m_OutlineDragId.empty() && !input.MouseDown[0])
		{
			if (m_OutlineDragActive)
			{
				const int hoveredRow = static_cast<int>(
					std::floor((input.MousePos.y - (area.Y - m_OutlineScroll)) / kTreeRowHeight));
				const std::string* dropTarget = nodeIdAt(hoveredRow);
				const bool inside = input.MousePos.x >= area.X && input.MousePos.x <= area.X + area.W &&
					input.MousePos.y >= area.Y && input.MousePos.y <= area.Y + area.H;
				const std::string dragId = m_OutlineDragId;
				m_OutlineDragActive = false;
				m_OutlineDragId.clear();
				if (inside && dropTarget != nullptr && *dropTarget != dragId)
				{
					const std::string parent = *dropTarget;
					m_SelectedId = dragId;
					ReparentSelected(parent);
				}
			}
			else
			{
				m_OutlineDragActive = false;
				m_OutlineDragId.clear();
			}
		}
	}

// ----------------------------------------------------------------------------
	//
	void UiDesignerPanel::RenderNodePalette(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 2.0f);

		constexpr float pad = 6.0f;
		Wui::Label(ctx, glm::vec2 { rect.X + pad, rect.Y + 3.0f },
			Wui::Tr("panel.ui_designer.palette", "Add node"), theme.TextMuted, theme.FontSizeCaption);

		const float searchY = rect.Y + 18.0f;
		const Wui::WuiRect searchRect { rect.X + pad, searchY,
			std::max(40.0f, rect.W - pad * 2.0f), 20.0f };
		Wui::TextFieldA11y searchA11y;
		searchA11y.Label = Wui::Tr("panel.ui_designer.palette.search", "Search node types");
		searchA11y.Placeholder = Wui::Tr("panel.ui_designer.palette.hint", "Search types\u2026");
		Wui::TextField(ctx, Wui::HashId("ui_designer.palette.search"), searchRect, m_PaletteSearch,
			theme, nullptr, &searchA11y);

		const std::string needle = ToLowerAscii(m_PaletteSearch);
		struct PaletteEntry
		{
			std::string Category;
			std::string Type;
			std::string Label;
			std::string CategoryLabel;
			std::string Doc;
		};
		std::vector<PaletteEntry> allEntries;
		for (const UI::UiNodeTypeDesc& desc : UI::UiNodeRegistry::All())
		{
			const Wui::WuiComponentDesc* component = UI::UiNodeRegistry::Component(desc.Type);
			PaletteEntry entry;
			entry.Type = desc.Type;
			if (component != nullptr)
				entry.Category = component->Category;
			entry.Label = ComponentDisplayName(desc.Type);
			entry.CategoryLabel = entry.Category.empty()
				? Wui::Tr("panel.ui_designer.palette.other", "Other")
				: Wui::Tr("wui.category." + entry.Category, entry.Category);
			const std::string docSource = !desc.Doc.empty()
				? desc.Doc
				: (component != nullptr ? component->SizeNotes : std::string());
			entry.Doc = ComponentDisplayDoc(desc.Type);
			allEntries.push_back(std::move(entry));
		}
		std::unordered_map<std::string, int> labelCounts;
		for (const PaletteEntry& entry : allEntries)
			++labelCounts[entry.Label];
		for (PaletteEntry& entry : allEntries)
		{
			if (labelCounts[entry.Label] > 1)
				entry.Label = entry.Type;
		}
		std::vector<PaletteEntry> entries;
		for (PaletteEntry& entry : allEntries)
		{
			if (!ContainsNoCase(entry.Type, needle) && !ContainsNoCase(entry.Category, needle)
				&& !ContainsNoCase(entry.Label, needle)
				&& !ContainsNoCase(entry.CategoryLabel, needle))
				continue;
			entries.push_back(std::move(entry));
		}
		std::stable_sort(entries.begin(), entries.end(),
			[](const PaletteEntry& a, const PaletteEntry& b) { return a.Category < b.Category; });

		const Wui::WuiRect listRect { rect.X + pad, searchY + 24.0f,
			std::max(40.0f, rect.W - pad * 2.0f),
			std::max(0.0f, rect.Y + rect.H - (searchY + 24.0f) - pad) };
		if (listRect.H < 12.0f)
			return;

		constexpr float rowHeight = 28.0f;
		constexpr float columnGap = 4.0f;
		const std::size_t columns = listRect.W >= 184.0f ? 2 : 1;
		const float cellWidth = std::floor((listRect.W - (columns - 1) * columnGap) / columns);
		const std::size_t rows = (entries.size() + columns - 1) / columns;
		const float contentHeight = entries.empty()
			? 20.0f : (static_cast<float>(rows) * (rowHeight + columnGap) - columnGap);

		Wui::BeginScrollArea(ctx, listRect, contentHeight, m_PaletteScroll, theme,
			Wui::HashId("ui_designer.palette.scroll"));
		float y = listRect.Y - m_PaletteScroll;
		std::string addType;
		for (std::size_t i = 0; i < entries.size(); ++i)
		{
			const std::size_t column = i % columns;
			const float cellX = listRect.X + static_cast<float>(column) * (cellWidth + columnGap);
			const Wui::WuiRect cell { cellX, y, cellWidth, rowHeight };
			if (column + 1 == columns)
				y += rowHeight + columnGap;
			if (!ctx.ClipAllows(cell))
				continue;
			if (Wui::ButtonEx(ctx,
				Wui::HashId(("ui_designer.palette.add." + entries[i].Type).c_str()),
				cell, Wui::EllipsizeMiddleToWidth(ctx, entries[i].Label, cell.W - 12, theme.FontSizeBody),
				theme, !m_ReadOnly && m_HasDocument, false,
				JoinTooltipParts(entries[i].CategoryLabel == entries[i].Label
					? std::string() : entries[i].CategoryLabel,
					entries[i].Label + " (" + entries[i].Type + ")", entries[i].Doc)))
			{
				addType = entries[i].Type;
			}
		}
		if (entries.empty())
		{
			Wui::Label(ctx, glm::vec2 { listRect.X + 2.0f, y + 2.0f },
				Wui::Tr("panel.ui_designer.palette.none", "No matching type"),
				theme.TextDisabled, theme.FontSizeCaption);
		}
		Wui::EndScrollArea(ctx);

		if (!addType.empty())
			AddNode(addType);
	}

	void UiDesignerPanel::AppendOutlineItems(const std::vector<UI::UiNode>& nodes, int depth,
		std::vector<Wui::TreeViewItem>& out)
	{
		for (const UI::UiNode& node : nodes)
		{
			const bool hasChildren = !node.Children.empty();
			const bool collapsed = IsCollapsed(node.Id);
			Wui::TreeViewItem item;
			item.Id = Wui::HashId(("ui_designer.tree." + node.Id).c_str());
			item.Label = ComponentDisplayName(node.Type) + "  " + (node.DisplayName.empty() ? node.Id : node.DisplayName);
			item.Depth = depth;
			item.HasChildren = hasChildren;
			item.Expanded = hasChildren && !collapsed;
			item.Selected = IsSelected(node.Id);
			out.push_back(item);
			m_OutlineIds.push_back(node.Id);
			if (hasChildren && !collapsed)
				AppendOutlineItems(node.Children, depth + 1, out);
		}
	}

// ----------------------------------------------------------------------------
	//
	void UiDesignerPanel::BeginOutlineRename(const std::string& nodeId)
	{
		const UI::UiNode* node = m_Document.FindNode(nodeId);
		if (node == nullptr)
			return;
		m_OutlineRenameActive = true;
		m_OutlineRenameNodeId = nodeId;
		m_OutlineRenameBuffer = node->DisplayName.empty() ? node->Id : node->DisplayName;
		m_OutlineRenameFocusPending = true;
		m_OutlineRenameHadFocus = false;
		m_OutlineRenameFocusTries = 0;
	}

	void UiDesignerPanel::CancelOutlineRename()
	{
		m_OutlineRenameActive = false;
		m_OutlineRenameNodeId.clear();
		m_OutlineRenameBuffer.clear();
		m_OutlineRenameFocusPending = false;
	}

	std::string UiDesignerPanel::OutlineRenameError(const std::string& oldId, const std::string& newId) const
	{
		if (newId.empty())
			return Wui::Tr("panel.ui_designer.rename.error.empty", "Name cannot be empty");
		if (!UI::IsValidUiNodeId(newId))
			return Wui::Tr("panel.ui_designer.rename.error.illegal",
				"Use letters, digits, '_', '-', '.' or '#'; no spaces or '/'");
		if (newId == oldId)
			return std::string();
		if (m_Document.FindNode(newId) != nullptr)
			return Wui::Tr("panel.ui_designer.rename.error.duplicate",
				"Another node already uses this name");
		return std::string();
	}

	bool UiDesignerPanel::RenameNode(const std::string& oldId, const std::string& newId, std::string* error)
	{
		const std::string trimmed = TrimCopy(newId);
		const auto fail = [error](const std::string& message) {
			if (error)
				*error = message;
			return false;
		};
		if (trimmed == oldId)
			return true;
		const std::string reason = OutlineRenameError(oldId, trimmed);
		if (!reason.empty())
		{
			m_Status = reason;
			return fail(reason);
		}
		CommitNodeEdit();
		const UI::UiDocument before = m_Document;
		UI::UiNode* node = FindNodeMutable(m_Document.Nodes, oldId);
		if (node == nullptr)
			return fail("the node no longer exists");
		node->Id = trimmed;
		node->IdWasGenerated = false;
		if (m_SelectedId == oldId)
			m_SelectedId = trimmed;
		for (std::string& selected : m_SelectedIds)
		{
			if (selected == oldId)
				selected = trimmed;
		}
		if (m_DragNodeId == oldId)
			m_DragNodeId = trimmed;
		if (m_OutlineDragId == oldId)
			m_OutlineDragId = trimmed;
		if (m_BufferNodeId == oldId)
			m_BufferNodeId.clear();
		const auto collapsed = m_Collapsed.find(oldId);
		if (collapsed != m_Collapsed.end())
		{
			m_Collapsed[trimmed] = collapsed->second;
			m_Collapsed.erase(collapsed);
		}
		++m_RowBufferGen;
		PushDocumentUndo(Wui::Tr("panel.ui_designer.rename", "Rename node"), before);
		m_ScreenDirty = true;
		m_Dirty = true;
		m_Status = Wui::Tr("panel.ui_designer.renamed", "Renamed to ") + trimmed;
		if (error)
			error->clear();
		return true;
	}

	bool UiDesignerPanel::CommitOutlineRename(const std::string& newId)
	{
		if (!m_OutlineRenameActive)
			return false;
		if (m_Document.FormatVersion < 2)
		{
			m_RequestUpgrade = true;
			m_Status = Wui::Tr("panel.ui_designer.upgrade.required", "Upgrade to v2 to rename without changing the script alias");
			CancelOutlineRename();
			return true;
		}
		const auto name = TrimCopy(newId);
		auto* node = FindNodeMutable(m_Document.Nodes, m_OutlineRenameNodeId);
		if (!node || name.empty()) return false;
		if (name != node->DisplayName)
		{
			const auto before = m_Document;
			node->DisplayName = name;
			m_ScreenDirty = true;
			PushDocumentUndo(Wui::Tr("panel.ui_designer.rename", "Rename node"), before);
		}
		CancelOutlineRename();
		return true;
	}

	float UiDesignerPanel::PropertyContentHeight(const UI::UiNode* node) const
	{
		const float rowHeight = Wui::PropertyRowHeight();
		float propertyRows = 1.0f;
		float previewRows = 0.0f;
		if (node != nullptr)
		{
			const std::vector<PropertyRowRef> rows = CollectPropertyRows(*node);
			propertyRows = rows.empty() ? 1.0f : static_cast<float>(rows.size());
			std::string lastGroup;
			for (const PropertyRowRef& ref : rows)
			{
				if (ref.Meta != nullptr)
				{
					const std::string groupName = PropertyGroupLabel(ref.Meta->Group);
					if (groupName != lastGroup)
					{
						lastGroup = groupName;
						propertyRows += 1.0f;
					}
				}
				const UI::UiProp* current = node->FindProp(ref.Name);
				const std::string value = current != nullptr
					? current->Value
					: (ref.Meta != nullptr ? PropertyDefaultText(*ref.Meta) : std::string());
				if (IsLocalizableProperty(ref.Meta, ref.Name) && ParseLocalizationRef(value).Valid)
					previewRows += 1.0f;
			}
		}
		float rows = 9.0f;
		if (m_ShowNodeSection) rows += 2.0f;                // Id / Type
		rows += propertyRows;
		if (node != nullptr)
		{
			if (PropStateOptions(*node) != nullptr)
				rows += 2.0f;
			if (SelectionMixedTypes())
				rows += 1.0f;
		}
		if (m_ShowAnchorSection) rows += 11.0f;
		if (m_ShowWorldSection)
		{
			rows += 6.0f;                                   // Enabled + Target + 3×Offset + KeepOnScreen
			if (node != nullptr && node->World.Enabled && node->World.Target.empty())
				rows += 1.0f;
		}
		if (m_ShowBindSection)
		{
			rows += 1.0f;                                   // + Add binding
			if (node != nullptr)
			{
				rows += 2.0f * static_cast<float>(node->Bind.size());
				rows += node->Bind.empty() ? 1.0f : static_cast<float>(BindRowHints(*node).size());
			}
		}
		if (m_ShowOnSection)
		{
			rows += 1.0f;                                   // + Add command
			if (node != nullptr)
			{
				rows += 2.0f * static_cast<float>(node->On.size());
				rows += node->On.empty() ? 1.0f : static_cast<float>(CommandRowHints(*node).size());
			}
		}
		if (m_ShowLayoutSection) rows += 8.0f;              // Kind + Gap + 4×Padding + Columns + RowMajor
		return rowHeight * rows + kLocalizationPreviewHeight * previewRows + 8.0f;
	}

	std::vector<UiDesignerPanel::PropertyRowRef> UiDesignerPanel::CollectPropertyRows(
		const UI::UiNode& node) const
	{
		std::vector<PropertyRowRef> rows;
		if (UI::IsUiComponentInstance(node)) return rows;
		// The artwork field owns the mutually exclusive file references and
		// their sprite. A second text editor here would bypass paired validation.
		const auto artwork = [&](const std::string& name) {
			if (node.Type == "Image") return name == "texture" || name == "atlas" || name == "sprite";
			return (node.Type == "Panel" || node.Type == "Button") && (name == "skin" || name == "sprite");
		};
		const Wui::WuiComponentDesc* component = UI::UiNodeRegistry::Component(node.Type);
		if (component != nullptr)
		{
			const bool filterByState = PropStateOptions(node) != nullptr;
			rows.reserve(component->Properties.size());
			for (const Wui::WuiComponentProperty& meta : component->Properties)
			{
				if (filterByState && meta.StateScoped && StateScopeSuffix(meta.Name) != m_PropState)
					continue;
				if (meta.EditorHidden || artwork(meta.Name))
					continue;
				if (meta.Name == "label" && node.Type == "Label")
					continue;
				rows.push_back(PropertyRowRef { meta.Name, &meta });
			}
		}
		for (const UI::UiProp& prop : node.Props)
		{
			if (artwork(prop.Name) || prop.Name == "uiScript" || UI::IsUiComponentMetadata(prop.Name) || UI::IsUiResponsiveMetadata(prop.Name) ||
				UI::IsUiTimelineMetadata(prop.Name) || UI::IsUiEffectProperty(prop.Name)) continue;
			const bool declared = (component != nullptr && std::any_of(component->Properties.begin(),
				component->Properties.end(),
				[&prop](const Wui::WuiComponentProperty& meta) { return meta.Name == prop.Name; }))
				|| std::any_of(rows.begin(), rows.end(), [&prop](const PropertyRowRef& ref)
					{ return ref.Name == prop.Name; });
			if (!declared)
				rows.push_back(PropertyRowRef { prop.Name, nullptr });
		}
		return rows;
	}

	void UiDesignerPanel::RenderProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 2.0f);

		UI::UiNode* node = MutableSelectedNode();
		if (node == nullptr)
		{
			m_BufferNodeId.clear();
		}
		else if (node->Id != m_BufferNodeId)
		{
			m_BufferNodeId = node->Id;
			m_PropertyScroll = 0;
			++m_RowBufferGen;
			m_PropState = "default";
		}

		if (node != nullptr)
		{
			if (const std::vector<Wui::WuiComponentState>* states = PropStateOptions(*node))
			{
				const bool known = std::any_of(states->begin(), states->end(),
					[this](const Wui::WuiComponentState& state) { return state.Id == m_PropState; });
				if (!known)
					m_PropState = DefaultPropState(*states);
			}
		}

		if (node != nullptr && !m_PendingEditValid)
			m_FrameNodeBefore = *node;

		const float rowHeight = Wui::PropertyRowHeight();
		const float innerWidth = std::max(0.0f, rect.W - 16.0f);
		const bool navigate = rect.H >= 144 && m_HasDocument && !m_ReadOnly;
		const float navHeight = navigate ? 32.0f : 0.0f;
		const Wui::WuiRect inner {rect.X + 8, rect.Y + 8 + navHeight, innerWidth,
			std::max(0.0f, rect.H - 16 - navHeight)};
		const float labelWidth = Wui::PropertyRowLabelWidth(Wui::WuiRect { 0.0f, 0.0f, innerWidth, rowHeight });

		const float totalScrollContentHeight = m_ReadOnly ? m_ActualPropertyContentHeight + 12
			: std::max(PropertyContentHeight(node) + 60.0f, m_ActualPropertyContentHeight + 35.0f);
		Wui::BeginScrollArea(ctx, inner, totalScrollContentHeight, m_PropertyScroll, theme,
			Wui::HashId("ui_designer.props.scroll"));

		float y = inner.Y - m_PropertyScroll;
		if (m_ReadOnly)
		{
			DrawSelectionDetails(ctx, inner, host, y, true);
			m_ActualPropertyContentHeight = y - inner.Y + m_PropertyScroll;
			Wui::EndScrollArea(ctx);
			return;
		}
		// Measure the real headings while laying out this selection. A link is
		// omitted if that section has no editable content for this selection.
		struct Jump { const char* Key; const char* Label; float Offset; };
		std::vector<Jump> jumps {{ "properties", "Properties", 0 }};
		const auto section = [&](const char* key, const char* label, auto draw) {
			const float start = y;
			draw();
			if (y > start) jumps.push_back({key, label, start - inner.Y + m_PropertyScroll});
		};
		const auto finish = [&] {
			m_ActualPropertyContentHeight = y - inner.Y + m_PropertyScroll;
			Wui::EndScrollArea(ctx);
			if (!navigate) return;
			const auto navLabel = [](const Jump& item) {
				return Wui::Tr(std::string("panel.ui_designer.jump.") + item.Key, item.Label);
			};
			const Wui::WuiRect strip {inner.X, rect.Y + 4, inner.W, 24};
			int active = 0;
			std::vector<std::string> names;
			float widest = 0;
			for (const auto& item : jumps)
			{
				if (m_PropertyScroll + 1 >= item.Offset) active = static_cast<int>(names.size());
				names.push_back(navLabel(item));
				widest = std::max(widest, ctx.MeasureTextWidth(names.back(), theme.FontSizeBody) + 12);
			}
			const float cell = std::floor((strip.W + 4) / static_cast<float>(jumps.size())) - 4;
			if (cell < widest)
			{
				if (Wui::Combo(ctx, Wui::HashId("ui_designer.jump"), strip,
					Wui::Tr("panel.ui_designer.jump", "Go to section"), names, active, theme) &&
					active >= 0 && active < static_cast<int>(jumps.size()))
					m_PropertyScroll = jumps[active].Offset;
				return;
			}
			for (size_t i = 0; i < jumps.size(); ++i)
			{
				const auto id = Wui::HashId((std::string("ui_designer.jump.") + jumps[i].Key).c_str());
				if (Wui::ButtonEx(ctx, id, {strip.X + i * (cell + 4), strip.Y, cell, strip.H}, names[i], theme,
					true, i == static_cast<size_t>(active), Wui::Tr("panel.ui_designer.jump", "Go to section") + " " + names[i]))
					m_PropertyScroll = jumps[i].Offset;
			}
		};
		const auto nextRow = [&](float height) -> Wui::WuiRect
		{
			const Wui::WuiRect row { inner.X, y, inner.W, height };
			y += height;
			return row;
		};
		const auto groupHeader = [&](const char* key, const char* fallback, const std::string& trailing, bool& open)
		{
			Wui::PropertyGroupHeaderDesc desc;
			desc.Label = Wui::Tr(key, fallback);
			desc.A11yLabel = desc.Label;
			desc.Trailing = trailing;
			desc.Open = open;
			const Wui::PropertyGroupHeaderResult result =
				Wui::PropertyGroupHeader(ctx, Wui::HashId(key), nextRow(rowHeight), desc, theme);
			if (result.Toggled)
				open = !open;
		};
		const auto floatRow = [&](const FloatRowDef& def, UI::UiNode& target, bool enabled = true)
		{
			float* value = FloatFieldPtr(target, def.Field);
			if (value == nullptr)
				return;
			Wui::PropertyRowDesc desc;
			desc.Label = Wui::Tr(def.Key, def.Label);
			desc.Term = def.Term;
			desc.A11yLabel = desc.Label;
			desc.A11yValue = FormatFloat(*value);
			desc.LabelWidth = labelWidth;
			desc.Enabled = enabled;
			desc.A11yEnabled = enabled;
			desc.Tooltip = Wui::Tr(std::string(def.Key) + ".doc", def.Doc);
			if (!enabled)
			{
				desc.FieldPlaceholder = Wui::Tr("panel.ui_designer.world.inactive", "\u2014");
				desc.Tooltip = Wui::Tr("panel.ui_designer.world.enabled_required",
					"Turn on World anchor to edit.");
			}
			const Wui::PropertyRowResult result =
				Wui::PropertyRow(ctx, Wui::HashId(def.Key), nextRow(rowHeight), desc, theme);
			if (!enabled)
				return;
			if (Wui::DragFloat(ctx, Wui::HashId((std::string(def.Key) + ".field").c_str()),
				result.FieldRect, *value, 0.25f, -1000000.0f, 1000000.0f, theme))
			{
				m_ScreenDirty = true;
				NoteNodeEdit(def.Label);
			}
		};

		// The live document is the only text buffer. Persist only enough state
		// for Escape to undo the current focus session. A reset, reload or switch
		// to a different document can reuse the same widget id and node alias.
		const auto editText = [&](const std::string& key, Wui::WuiId fieldId, const Wui::WuiRect& field,
			const std::string& value, const Wui::TextFieldA11y& a11y)
		{
			struct FocusEdit
			{
				uint64_t Generation = 0;
				bool Active = false;
				std::string Original, Last;
			};
			auto& edit = ctx.Persist<FocusEdit>(Wui::HashId((key + ".focusEdit").c_str()), {});
			if (!edit.Active || edit.Generation != m_RowBufferGen || edit.Last != value)
			{
				if (edit.Active) ctx.ErasePersist(fieldId);
				edit.Generation = m_RowBufferGen;
				edit.Original = value;
			}
			std::string buffer = value;
			bool cancelled = false;
			Wui::TextField(ctx, fieldId, field, buffer, theme, &cancelled, &a11y);
			if (cancelled) buffer = edit.Original;
			edit.Active = ctx.Focus() == fieldId;
			edit.Last = buffer;
			return buffer;
		};

		const auto textRow = [&](const std::string& idBase,
			const std::string& label, const std::string& a11yLabel, const std::string& placeholder,
			const std::string& tooltip, const Wui::WuiRect& rowRect, std::string& value)
		{
			Wui::PropertyRowDesc desc;
			desc.Label = label;
			desc.A11yLabel = label;
			desc.A11yValue = value;
			desc.A11yEnabled = false;
			desc.LabelWidth = labelWidth;
			desc.Tooltip = tooltip;
			const Wui::PropertyRowResult row = Wui::PropertyRow(ctx,
				Wui::HashId((idBase + ".row").c_str()), rowRect, desc, theme);
			Wui::TextFieldA11y a11y;
			a11y.Label = a11yLabel;
			a11y.Placeholder = placeholder;
			const Wui::WuiId fieldId = Wui::HashId((idBase + ".field").c_str());
			const auto buffer = editText(idBase, fieldId, row.FieldRect, value, a11y);
			// Publish the actual partial value, even when the user switches panels
			// without first pressing Enter. Validation blocks any incomplete write.
			if (buffer != value)
			{
				NoteNodeEdit(label);
				value = buffer;
				m_ScreenDirty = true;
			}
			if (buffer.empty() && ctx.Focus() != fieldId)
			{
				Wui::Label(ctx,
					glm::vec2 { row.FieldRect.X + 6.0f, row.FieldRect.Y + (row.FieldRect.H - 15.0f) * 0.5f },
					placeholder, theme.TextMuted, 15.0f);
			}
		};

		if (node == nullptr)
		{
			Wui::Label(ctx, glm::vec2 { inner.X + 2.0f, y + 2.0f },
				Wui::Tr("panel.ui_designer.no_selection", "Select a node in the outline to edit it."),
				theme.TextMuted, theme.FontSizeSmall);
			y += 28;
			if (m_HasDocument)
			{
				section("appearance", "Style", [&] { DrawGameTools(ctx, inner, host, y); });
				DrawImageProperties(ctx, inner, host, y);
				section("component", "Component", [&] { DrawComponentProperties(ctx, inner, host, y); });
			}
			finish();
			return;
		}

// ----------------------------------------------------------------------------
		auto propRows = CollectPropertyRows(*node);
		const bool batchEdit = BatchEditActive();
		std::vector<UI::UiNode*> editTargets;
		if (batchEdit)
			editTargets = SelectedNodesMutable();
		if (editTargets.empty())
			editTargets.push_back(node);
		const UI::UiNodeTypeDesc* typeDesc = UI::UiNodeRegistry::Find(node->Type);
		const Wui::WuiComponentDesc* typeMeta = UI::UiNodeRegistry::Component(node->Type);
		const std::string componentId = typeDesc != nullptr ? typeDesc->ComponentId : node->Type;
		std::string selectionKey;
		if (batchEdit)
		{
			std::vector<std::string> keys;
			for (const auto* target : editTargets)
			{
				keys.push_back(target->NodeKey.empty() ? target->Id : target->NodeKey);
				const auto available = CollectPropertyRows(*target);
				propRows.erase(std::remove_if(propRows.begin(), propRows.end(), [&](const auto& row) {
					return !row.Meta || std::none_of(available.begin(), available.end(), [&](const auto& other) {
						return other.Meta && row.Name == other.Name && row.Meta->Type == other.Meta->Type &&
							row.Meta->Unit == other.Meta->Unit && row.Meta->StateScoped == other.Meta->StateScoped &&
							row.Meta->Options == other.Meta->Options && row.Meta->Min == other.Meta->Min &&
							row.Meta->Max == other.Meta->Max && row.Meta->Step == other.Meta->Step;
					});
				}), propRows.end());
			}
			std::sort(keys.begin(), keys.end());
			selectionKey = LayoutIdentity();
			for (const auto& key : keys) selectionKey += std::to_string(key.size()) + ":" + key;
			Wui::SectionHeader(ctx, nextRow(rowHeight), Wui::Tr("panel.ui_designer.props.shared", "Shared properties") +
				" (" + std::to_string(keys.size()) + ")", theme.Accent, theme, theme.FontSizeTitle);
		}
		else
		{
		{
			const Wui::WuiRect typeHeaderRow = nextRow(rowHeight);
			const std::string typeTitle = "Type: " + node->Type;
			Wui::SectionHeader(ctx, typeHeaderRow, Wui::Tr("panel.ui_designer.type_header", "Type: ")
				+ Wui::Tr("wui.component." + componentId + ".name",
					typeMeta != nullptr && !typeMeta->DisplayName.empty()
					? typeMeta->DisplayName : node->Type),
			theme.Accent, theme, theme.FontSizeTitle);
			const std::string typeCount = "(" + std::to_string(propRows.size()) + ")";
			const float countWidth = ctx.MeasureTextWidth(typeCount, theme.FontSizeSmall);
			Wui::Label(ctx, glm::vec2 { typeHeaderRow.X + std::max(0.0f, typeHeaderRow.W - countWidth - 2.0f),
				typeHeaderRow.Y + 4.0f }, typeCount, theme.TextMuted, theme.FontSizeSmall);
			Wui::WuiAccessNode typeNode;
			typeNode.Id = Wui::HashId("ui_designer.type.header");
			typeNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			typeNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			typeNode.Kind = "heading";
			typeNode.Label = typeTitle;
			typeNode.Value = typeCount;
			typeNode.Rect = typeHeaderRow;
			typeNode.Enabled = true;
			typeNode.Interactive = false;
			typeNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(typeNode);
		}
		{
			const std::string docSource = typeDesc != nullptr && !typeDesc->Doc.empty()
				? typeDesc->Doc
				: (typeMeta != nullptr ? typeMeta->SizeNotes : std::string());
			const std::string docText = Wui::Tr("wui.component." + componentId + ".doc", docSource);
			const float availableW = std::max(60.0f, inner.W - 12.0f);
			const std::vector<std::string> docLines = Wui::WrapTextLines(docText, theme.FontSizeCaption, availableW, Wui::WuiFontFamily::Ui, false);
			const float lineH = 15.0f;
			const float totalDocH = std::max(rowHeight, static_cast<float>(docLines.size()) * lineH + 6.0f);
			const Wui::WuiRect typeDocRow = nextRow(totalDocH);

			float curY = typeDocRow.Y + 3.0f;
			for (const auto& line : docLines)
			{
				Wui::Label(ctx, glm::vec2 { typeDocRow.X + 2.0f, curY }, line,
					theme.TextMuted, theme.FontSizeCaption);
				curY += lineH;
			}
			Wui::WuiAccessNode docNode;
			docNode.Id = Wui::HashId("ui_designer.type.doc");
			docNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			docNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			docNode.Kind = "label";
			docNode.Label = docText;
			docNode.Value = typeDesc != nullptr ? typeDesc->Doc : std::string();
			docNode.Rect = typeDocRow;
			docNode.Enabled = true;
			docNode.Interactive = false;
			docNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(docNode);
		}
		}
		std::string pendingPropState = m_PropState;
		const bool linked = UI::IsUiComponentInstance(*node);
		if (const auto* states = batchEdit || linked ? nullptr : PropStateOptions(*node))
		{
			std::vector<std::string> stateOptions;
			stateOptions.reserve(states->size());
			int stateSelected = -1;
			for (std::size_t i = 0; i < states->size(); ++i)
			{
				const Wui::WuiComponentState& state = (*states)[i];
				stateOptions.push_back(state.Label.empty() ? state.Id : state.Label);
				if (state.Id == m_PropState)
					stateSelected = static_cast<int>(i);
			}
			if (stateSelected < 0)
				stateSelected = 0;

			Wui::PropertyRowDesc stateDesc;
			stateDesc.Label = Wui::Tr("panel.ui_designer.props.state", "State");
			stateDesc.Term = "State";
			stateDesc.A11yLabel = stateDesc.Label;
			stateDesc.A11yValue = stateOptions[static_cast<std::size_t>(stateSelected)];
			stateDesc.A11yEnabled = false;
			stateDesc.LabelWidth = labelWidth;
			stateDesc.Tooltip = Wui::Tr("panel.ui_designer.props.state.doc",
				"Which visual states this type declares. Picking one narrows the property list "
				"below to that state's own properties (such as bg.hover); switching never edits "
				"the document.");
			const Wui::PropertyRowResult stateRow = Wui::PropertyRow(ctx,
				Wui::HashId("ui_designer.props.state.row"), nextRow(rowHeight), stateDesc, theme);
			if (Wui::Combo(ctx, Wui::HashId("ui_designer.props.state.field"), stateRow.FieldRect,
				stateDesc.Label, stateOptions, stateSelected, theme))
			{
				pendingPropState = (*states)[static_cast<std::size_t>(stateSelected)].Id;
			}
			const std::string stateDoc = Wui::Tr("wui.state." + m_PropState + ".doc",
				StateDocFallback(m_PropState));
			const Wui::WuiRect stateDocRow = nextRow(rowHeight);
			Wui::Label(ctx, glm::vec2 { stateDocRow.X + 2.0f, stateDocRow.Y + 4.0f }, stateDoc,
				theme.TextMuted, theme.FontSizeCaption);
			Wui::WuiAccessNode stateDocNode;
			stateDocNode.Id = Wui::HashId("ui_designer.props.state.doc");
			stateDocNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			stateDocNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			stateDocNode.Kind = "label";
			stateDocNode.Label = stateDoc;
			stateDocNode.Value = m_PropState;
			stateDocNode.Rect = stateDocRow;
			stateDocNode.Enabled = true;
			stateDocNode.Interactive = false;
			stateDocNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(stateDocNode);
		}
		{
			const bool hasArtwork = std::all_of(editTargets.begin(), editTargets.end(), [](const auto* target) {
				return !UI::IsUiComponentInstance(*target) &&
					(target->Type == "Image" || target->Type == "Panel" || target->Type == "Button");
			});
			if (hasArtwork) DrawArtworkField(ctx, nextRow(28), host, editTargets, selectionKey);
			if (propRows.empty() && !linked && !hasArtwork)
			{
				Wui::Label(ctx, glm::vec2 { inner.X + 2.0f, y + 2.0f },
					Wui::Tr("panel.ui_designer.no_props", "No properties are declared for this type."),
					theme.TextMuted, theme.FontSizeSmall);
				y += rowHeight;
			}
			//
			std::string lastGroup;
			for (const PropertyRowRef& ref : propRows)
			{
				const Wui::WuiComponentProperty* meta = ref.Meta;
				if (meta != nullptr)
				{
					const std::string groupName = PropertyGroupLabel(meta->Group);
					if (groupName != lastGroup)
					{
						lastGroup = groupName;
						Wui::Label(ctx, glm::vec2 { inner.X + 2.0f, y + 4.0f }, groupName,
							theme.TextMuted, theme.FontSizeCaption);
						y += rowHeight;
					}
				}

				const UI::UiProp* current = node->FindProp(ref.Name);
				const std::string value = current != nullptr
					? current->Value
					: (meta != nullptr ? PropertyDefaultText(*meta) : std::string());
				const bool overridden = current != nullptr;
				bool overriddenAny = overridden;
				if (batchEdit)
				{
					overriddenAny = std::any_of(editTargets.begin(), editTargets.end(),
						[&](const UI::UiNode* target) { return target->FindProp(ref.Name) != nullptr; });
				}
				const std::string base = (batchEdit ? selectionKey : "ui_designer.prop." + node->Id) + "." + ref.Name;
				const bool mixed = batchEdit && std::any_of(editTargets.begin(), editTargets.end(), [&](auto* target) {
					if (const auto* prop = target->FindProp(ref.Name)) return prop->Value != value;
					const auto* c = UI::UiNodeRegistry::Component(target->Type);
					if (c) for (const auto& declaration : c->Properties)
						if (declaration.Name == ref.Name) return PropertyDefaultText(declaration) != value;
					return true;
				});

				Wui::PropertyRowDesc desc;
				const std::string propNameKey = "wui.node." + node->Type + ".prop." + ref.Name + ".name";
				const std::string propDocKey = "wui.node." + node->Type + ".prop." + ref.Name + ".doc";
				desc.Label = Wui::Tr(propNameKey,
					Wui::Tr("wui.prop." + ref.Name + ".name", ref.Name));
				desc.Term = ref.Name;
				desc.A11yLabel = ref.Name;
				desc.A11yValue = mixed ? Wui::Tr("panel.ui_designer.props.mixed", "Multiple values") : value;
				desc.LabelWidth = labelWidth;
				desc.Enabled = true;
				desc.Tooltip = Wui::Tr(propDocKey,
					Wui::Tr("wui.prop." + ref.Name + ".doc", meta != nullptr ? meta->Doc : std::string()));
				if (meta != nullptr && !meta->Unit.empty())
					desc.Tooltip += (desc.Tooltip.empty() ? "" : "\n") + meta->Unit;
				desc.ResetId = Wui::HashId((base + ".reset").c_str());
				desc.ShowReset = meta != nullptr;
				desc.ResetModified = false; // Reserve the tail, then frame it after drawing the value.
				desc.ResetEnabled = overriddenAny && !m_ReadOnly;
				desc.ResetTooltip = Wui::Tr("panel.ui_designer.prop.reset",
					"Remove this override and inherit the page, theme or control preset");
				bool previewMissing = false;
				std::string previewText;
				const LocalizationRef localization = ParseLocalizationRef(value);
				if (!mixed && IsLocalizableProperty(meta, ref.Name) && localization.Valid)
				{
					previewText = LocalizationPreview(localization, previewMissing);
					const std::string languages = LocalizationLanguageList();
					if (!languages.empty())
						desc.Tooltip += (desc.Tooltip.empty() ? "" : "\n")
						+ Wui::Tr("panel.ui_designer.l10n.languages", "Languages") + ": " + languages;
					if (previewMissing)
						desc.Tooltip += (desc.Tooltip.empty() ? "" : "\n")
						+ Wui::Tr("panel.ui_designer.l10n.missing_hint",
						"No translation for this key - the runtime falls back to the inline text.");
				}
				auto fieldRow = nextRow(rowHeight);
				if (!batchEdit) DrawTimelineShortcut(ctx, fieldRow, host, ref.Name, value);
				const auto rowResult = Wui::PropertyRow(ctx, Wui::HashId((base + ".row").c_str()), fieldRow, desc, theme);
				Wui::WuiRect previewRow {};
				if (!previewText.empty())
				{
					previewRow = nextRow(kLocalizationPreviewHeight);
					Wui::Label(ctx, glm::vec2 { rowResult.FieldRect.X + 2.0f, previewRow.Y + 1.0f },
						previewText, previewMissing ? theme.Danger : theme.TextMuted, theme.FontSizeCaption);
					Wui::WuiAccessNode previewNode;
					previewNode.Id = Wui::HashId((base + ".l10n").c_str());
					previewNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					previewNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					previewNode.Kind = "label";
					previewNode.Label = previewText;
					previewNode.Value = value;
					previewNode.Rect = previewRow;
					previewNode.Enabled = true;
					previewNode.Interactive = false;
					previewNode.Visible = true;
					Wui::WuiAccessibility::Get().Register(previewNode);
				}
				const Wui::WuiId fieldId = Wui::HashId((base + ".field").c_str());
				const auto finishField = [&](bool framed)
				{
					if (!meta || !Wui::ResetFieldEnd(ctx, desc.ResetId, rowResult.ResetRect, overriddenAny,
						desc.ResetEnabled, theme, Wui::Tr("wui.prop.reset.name", "Reset") + "  " + desc.Label,
						desc.ResetTooltip, framed)) return;
					m_FieldDrafts.erase(base);
					Wui::DiscardResetDraft(ctx, fieldId);
					if (meta->Type == Wui::WuiComponentProperty::Kind::Size2)
					{
						Wui::DiscardResetDraft(ctx, Wui::HashId((base + ".w").c_str()));
						Wui::DiscardResetDraft(ctx, Wui::HashId((base + ".h").c_str()));
					}
					NoteNodeEdit(ref.Name, batchEdit);
					for (UI::UiNode* target : editTargets)
						ClearPropOverride(*target, ref.Name);
					m_ScreenDirty = true;
				};
// ----------------------------------------------------------------------------
				const auto effectiveValue = [&](const UI::UiNode& target) -> std::string
				{
					const UI::UiProp* prop = target.FindProp(ref.Name);
					if (prop != nullptr)
						return prop->Value;
					return meta != nullptr ? PropertyDefaultText(*meta) : std::string();
				};
				const auto apply = [&](const std::string& text)
				{
					const bool anyChange = mixed || std::any_of(editTargets.begin(), editTargets.end(),
						[&](const UI::UiNode* target) { return effectiveValue(*target) != text; });
					if (!anyChange)
						return;
					NoteNodeEdit(ref.Name, batchEdit);
					for (UI::UiNode* target : editTargets)
						WritePropOverride(*target, ref.Name, text);
					m_ScreenDirty = true;
				};
				const Wui::WuiComponentProperty::Kind kind = meta != nullptr
					? meta->Type : Wui::WuiComponentProperty::Kind::Text;
				if (batchEdit && (mixed || m_FieldDrafts.count(base)))
				{
					using Kind = Wui::WuiComponentProperty::Kind;
					const auto placeholder = Wui::Tr("panel.ui_designer.props.mixed", "Multiple values");
					if (kind == Kind::Enum || kind == Kind::Bool)
					{
						const auto options = kind == Kind::Bool ? std::vector<std::string>{"false", "true"} : meta->Options;
						int selected = -1;
						if (Wui::Combo(ctx, fieldId, rowResult.FieldRect, ref.Name, options, selected, theme, placeholder) &&
							selected >= 0 && static_cast<size_t>(selected) < options.size()) apply(options[selected]);
						finishField(true);
						continue;
					}
					auto& draft = m_FieldDrafts[base];
					const auto readCurrent = [&] {
						std::vector<std::pair<std::string, std::string>> result;
						for (const auto* target : editTargets)
							result.emplace_back(target->NodeKey.empty() ? target->Id : target->NodeKey, effectiveValue(*target));
						std::sort(result.begin(), result.end());
						return result;
					};
					if (draft.Baseline.empty()) draft.Baseline = readCurrent();
					const auto previous = draft.Text;
					const bool hadFocus = ctx.Focus() == fieldId;
					Wui::TextFieldA11y info { ref.Name, placeholder };
					bool cancel = false;
					const bool submit = Wui::TextField(ctx, fieldId, rowResult.FieldRect, draft.Text, theme, &cancel, &info);
					if (draft.Text != previous) { m_SaveWarningRevision = 0; draft.Invalid = false; }
					const bool focused = ctx.Focus() == fieldId;
					if (draft.Text.empty() && !focused)
						Wui::Label(ctx, {rowResult.FieldRect.X + 4, rowResult.FieldRect.Y + 4}, placeholder, theme.TextMuted, theme.FontSizeSmall);
					if (cancel || (draft.Text.empty() && !focused && !submit)) m_FieldDrafts.erase(base);
					else if (submit || (hadFocus && !focused && !draft.NeedsConfirmation))
					{
						auto text = draft.Text;
						bool valid = true;
						if (kind == Kind::Int || kind == Kind::Float)
						{
							char* end = nullptr;
							const float number = std::strtof(text.c_str(), &end);
							valid = end != text.c_str() && end == text.c_str() + text.size() && std::isfinite(number)
								&& number >= meta->Min && number <= meta->Max && (kind != Kind::Int || number == std::floor(number));
							if (valid) text = FormatFloat(number);
						}
						else if (kind == Kind::Color) { Wui::WuiColor color; valid = Wui::ParseComponentColor(text, color); }
						else if (kind == Kind::Size2)
						{
							float w = 0, h = 0;
							valid = Wui::ParseComponentSize(text, w, h) && std::isfinite(w) && std::isfinite(h) && w >= 0 && h >= 0;
						}
						if (valid && draft.Baseline != readCurrent())
						{
							draft.Baseline = readCurrent();
							draft.NeedsConfirmation = true;
							draft.Invalid = true;
							m_Status = Wui::Tr("panel.ui_designer.props.concurrent",
								"Selection values changed elsewhere. Enter again to replace them, or Esc to cancel.");
							ctx.SetFocus(fieldId);
						}
						else if (valid) { apply(text); m_FieldDrafts.erase(base); }
						else { draft.Invalid = true; m_Status = Wui::Tr("panel.ui_designer.props.bad_value", "Check the field type and limits."); }
					}
					if (const auto pending = m_FieldDrafts.find(base); pending != m_FieldDrafts.end() && pending->second.Invalid)
						Wui::HighlightOutline(ctx, rowResult.FieldRect, theme.Danger, theme.Radius, 1.0f);
					finishField(true);
					continue;
				}
				switch (kind)
				{
				case Wui::WuiComponentProperty::Kind::Bool:
				{
					bool checked = value == "1" || value == "true" || value == "True"
						|| value == "yes" || value == "on";
					if (Wui::Checkbox(ctx, fieldId, rowResult.FieldRect, std::string(), checked, theme))
						apply(checked ? "true" : "false");
					break;
				}
				case Wui::WuiComponentProperty::Kind::Float:
				case Wui::WuiComponentProperty::Kind::Int:
				{
					float number = 0.0f;
					if (!value.empty())
					{
						try { number = std::stof(value); } catch (...) { number = 0.0f; }
					}
					const float minValue = meta != nullptr ? meta->Min : -1000000.0f;
					const float maxValue = meta != nullptr ? meta->Max : 1000000.0f;
					const float speed = meta != nullptr ? std::max(meta->Step, 0.001f) : 0.25f;
					const float step = meta != nullptr ? meta->Step : 1.0f;
					if (Wui::DragFloat(ctx, fieldId, rowResult.FieldRect, number, speed,
						minValue, maxValue, theme))
					{
						const float snapped = step > 0.0f ? std::round(number / step) * step : number;
						apply(kind == Wui::WuiComponentProperty::Kind::Int
							? std::to_string(static_cast<long long>(std::llround(snapped)))
							: FormatFloat(snapped));
					}
					break;
				}
				case Wui::WuiComponentProperty::Kind::Color:
				{
					Wui::WuiColor parsed;
					glm::vec4 rgba { 0.0f, 0.0f, 0.0f, 1.0f };
					if (Wui::ParseComponentColor(value, parsed))
						rgba = glm::vec4 { parsed.R, parsed.G, parsed.B, parsed.A };
					if (Wui::ColorField(ctx, fieldId, rowResult.FieldRect, rgba, theme))
					{
						Wui::WuiColor out { rgba.r, rgba.g, rgba.b, rgba.a };
						apply(Wui::FormatComponentColor(out));
					}
					break;
				}
				case Wui::WuiComponentProperty::Kind::Size2:
				{
					float width = 0.0f;
					float height = 0.0f;
					if (!Wui::ParseComponentSize(value, width, height))
					{
						width = 0.0f;
						height = 0.0f;
					}
					const float half = std::max(0.0f, (rowResult.FieldRect.W - 4.0f) * 0.5f);
					const Wui::WuiRect leftRect { rowResult.FieldRect.X, rowResult.FieldRect.Y,
						half, rowResult.FieldRect.H };
					const Wui::WuiRect rightRect { rowResult.FieldRect.X + half + 4.0f,
						rowResult.FieldRect.Y, half, rowResult.FieldRect.H };
					const bool changedWidth = Wui::DragFloat(ctx,
						Wui::HashId((base + ".w").c_str()), leftRect, width, 0.5f, 0.0f, 100000.0f, theme);
					const bool changedHeight = Wui::DragFloat(ctx,
						Wui::HashId((base + ".h").c_str()), rightRect, height, 0.5f, 0.0f, 100000.0f, theme);
					if (changedWidth || changedHeight)
						apply(Wui::FormatComponentSize(width, height));
					break;
				}
				case Wui::WuiComponentProperty::Kind::Enum:
				{
					if (meta != nullptr && !meta->Options.empty())
					{
						int selected = -1;
						for (std::size_t i = 0; i < meta->Options.size(); ++i)
						{
							if (meta->Options[i] == value)
							{
								selected = static_cast<int>(i);
								break;
							}
						}
						if (Wui::Combo(ctx, fieldId, rowResult.FieldRect, ref.Name,
							meta->Options, selected, theme, value.empty() ? std::string() : value))
						{
							if (selected >= 0 && selected < static_cast<int>(meta->Options.size()))
								apply(meta->Options[static_cast<std::size_t>(selected)]);
						}
					}
					break;
				}
				default:
				{
					Wui::TextFieldA11y a11y;
					a11y.Label = ref.Name;
					const auto buffer = editText(base, fieldId, rowResult.FieldRect, value, a11y);
					if (buffer != value) apply(buffer);
					break;
				}
				}
				finishField(kind != Wui::WuiComponentProperty::Kind::Bool);
			}
		}

// ----------------------------------------------------------------------------
		if (batchEdit)
		{
			if (std::none_of(editTargets.begin(), editTargets.end(), [](const auto* selected) {
				return UI::IsUiComponentInstance(*selected);
			})) DrawImageProperties(ctx, inner, host, y);
			section("layout", "Layout", [&] { DrawResponsiveProperties(ctx, inner, host, y); });
			finish();
			return;
		}
		{
			const Wui::WuiRect commonHeaderRow = nextRow(rowHeight);
			const std::string commonTitle = Wui::Tr("panel.ui_designer.section.common", "Common");
			Wui::SectionHeader(ctx, commonHeaderRow, commonTitle, theme.Text, theme, theme.FontSizeBody);
			Wui::WuiAccessNode commonNode;
			commonNode.Id = Wui::HashId("ui_designer.section.common");
			commonNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			commonNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			commonNode.Kind = "heading";
			commonNode.Label = commonTitle;
			commonNode.Rect = commonHeaderRow;
			commonNode.Enabled = true;
			commonNode.Interactive = false;
			commonNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(commonNode);
		}

		// ---- Node ----
		groupHeader("panel.ui_designer.section.node", "Node", std::string(), m_ShowNodeSection);
		if (m_ShowNodeSection)
		{
			const auto inlineRow = [&](const char* key, const char* a11yLabel, const char* fallback,
				const std::string& value)
			{
				Wui::PropertyRowDesc desc;
				desc.Label = Wui::Tr(key, fallback);
				desc.A11yLabel = a11yLabel;
				desc.InlineValue = true;
				desc.InlineValueText = value;
				desc.LabelWidth = labelWidth;
				Wui::PropertyRow(ctx, Wui::HashId(key), nextRow(rowHeight), desc, theme);
			};
// ----------------------------------------------------------------------------
			if (m_IdRowNodeId != node->Id)
			{
				m_IdRowNodeId = node->Id;
				m_IdRowBuffer = node->Id;
			}
			{
				const std::string idRowError = OutlineRenameError(m_IdRowNodeId, TrimCopy(m_IdRowBuffer));
				Wui::PropertyRowDesc desc;
				desc.Label = Wui::Tr("panel.ui_designer.node.id", "Id");
				desc.Term = "Id";
				desc.A11yLabel = "Id";
				desc.A11yValue = node->Id;
				desc.LabelWidth = labelWidth;
				desc.Tooltip = Wui::Tr("panel.ui_designer.node.id.doc",
					"Script alias. Update references if changed. Double-click in the hierarchy to edit the display name.");
				const Wui::PropertyRowResult idRow = Wui::PropertyRow(ctx,
					Wui::HashId("panel.ui_designer.node.id.row"), nextRow(rowHeight), desc, theme);
				Wui::TextFieldA11y idA11y;
				idA11y.Label = "Id";
				if (Wui::TextFieldEx(ctx, Wui::HashId("panel.ui_designer.node.id.field"),
					idRow.FieldRect, m_IdRowBuffer, theme, idRowError, &idA11y))
				{
					std::string renameError;
					if (RenameNode(node->Id, TrimCopy(m_IdRowBuffer), &renameError))
					{
						m_IdRowNodeId = TrimCopy(m_IdRowBuffer);
					}
					else
					{
						m_Status = renameError;
					}
				}
			}
			if (!node->NodeKey.empty())
			{
				inlineRow("panel.ui_designer.display_name", "Display name", "Display name", node->DisplayName);
				inlineRow("panel.ui_designer.node_key", "Node key", "Node key", node->NodeKey);
			}
			inlineRow("panel.ui_designer.node.type", "Type", "Type", ComponentDisplayName(node->Type));
		}

		// ---- Anchor ----
		const auto* selectedInstance = m_Screen.Find(node->Id);
		const bool anchored = !selectedInstance || selectedInstance->Parent < 0 ||
			m_Screen.Nodes()[selectedInstance->Parent].EffectiveLayout.Kind == UI::UiLayoutKind::Absolute;
		if (anchored) groupHeader("panel.ui_designer.section.anchor", "Anchor", std::string(), m_ShowAnchorSection);
		if (anchored && m_ShowAnchorSection)
		{
// ----------------------------------------------------------------------------
			{
				const auto& anchor = node->Anchor;
				std::string modeDesc;
				if (anchor.Min == anchor.Max)
				{
					modeDesc = Wui::Tr("panel.ui_designer.anchor.custom_point", "Custom Point");
					for (const auto& preset : kAnchorPresets)
						if (preset.Min == anchor.Min && preset.Max == anchor.Max)
						{
							modeDesc = Wui::Tr(preset.Key, preset.Label);
							break;
						}
				}
				else if (anchor.Min == glm::vec2(0) && anchor.Max == glm::vec2(1))
					modeDesc = Wui::Tr("panel.ui_designer.anchor.full", "Stretch All");
				else if (anchor.Min.x == 0 && anchor.Max.x == 1)
					modeDesc = Wui::Tr("panel.ui_designer.anchor.preset.stretch_horizontal", "Stretch Horizontal");
				else if (anchor.Min.y == 0 && anchor.Max.y == 1)
					modeDesc = Wui::Tr("panel.ui_designer.anchor.preset.stretch_vertical", "Stretch Vertical");
				else
					modeDesc = Wui::Tr("panel.ui_designer.anchor.custom_stretch", "Custom Stretch");

				Wui::LiteralLabel(ctx, nextRow(20), Wui::TrFormat("panel.ui_designer.anchor.mode", "Anchor mode: {mode}",
					{{"mode", modeDesc}}), theme.Accent, theme.FontSizeSmall);

				const std::array<std::string, 4> labels {{
					Wui::Tr("panel.ui_designer.anchor.preset.top_left", "Top Left"),
					Wui::Tr("panel.ui_designer.anchor.preset.center", "Center"),
					Wui::Tr("panel.ui_designer.anchor.quick_horizontal", "Stretch X"),
					Wui::Tr("panel.ui_designer.anchor.full", "Stretch All")
				}};
				float widest = 0;
				for (const auto& text : labels)
					widest = std::max(widest, ctx.MeasureTextWidth(text, theme.FontSizeTitle) + 2 * theme.Pad);
				const float gap = theme.PadSmall;
				const int columns = inner.W >= 4 * widest + 3 * gap ? 4 : inner.W >= 2 * widest + gap ? 2 : 1;
				const float btnW = (inner.W - (columns - 1) * gap) / columns;
				const auto presetBar = nextRow((4 / columns) * (theme.ControlHeight + gap));
				auto drawPresetBtn = [&](int idx, glm::vec2 minA, glm::vec2 maxA) {
					const Wui::WuiRect bRect {presetBar.X + (idx % columns) * (btnW + gap),
						presetBar.Y + (idx / columns) * (theme.ControlHeight + gap), btnW, theme.ControlHeight};
					const bool isActive = anchor.Min == minA && anchor.Max == maxA;
					const auto key = "ui_designer.anchor.quick." + std::to_string(idx);
					const auto tip = Wui::Tr("panel.ui_designer.anchor.preset.label_prefix", "Anchor preset: ") + labels[idx];
					if (Wui::ButtonEx(ctx, Wui::HashId(key.c_str()), bRect, labels[idx], theme, !m_ReadOnly, isActive, tip))
					{
						NoteNodeEdit(Wui::Tr("panel.ui_designer.anchor.preset", "Set anchor preset"));
						node->Anchor.Min = minA;
						node->Anchor.Max = maxA;
						m_ScreenDirty = true;
						m_Dirty = true;
					}
				};
				drawPresetBtn(0, {0, 0}, {0, 0});
				drawPresetBtn(1, {0.5f, 0.5f}, {0.5f, 0.5f});
				drawPresetBtn(2, {0, anchor.Min.y}, {1, anchor.Max.y});
				drawPresetBtn(3, {0, 0}, {1, 1});
			}

			for (const FloatRowDef& def : kAnchorFloatRows)
				floatRow(def, *node);

			Wui::PropertyRowDesc desc;
			desc.Label = Wui::Tr("panel.ui_designer.anchor.relative_safe", "Relative To Safe Area");
			desc.Term = "RelativeToSafeArea";
			desc.A11yLabel = desc.Label;
			desc.LabelWidth = labelWidth;
			desc.Tooltip = Wui::Tr("panel.ui_designer.anchor.relative_safe.doc",
				"Anchor against the viewport content rect (safe area already removed) instead of the "
				"parent rect. Use it for HUD elements that must dodge screen notches.");
			const Wui::PropertyRowResult result = Wui::PropertyRow(ctx,
				Wui::HashId("ui_designer.anchor.relative_safe"), nextRow(rowHeight), desc, theme);
			if (Wui::Checkbox(ctx, Wui::HashId("ui_designer.anchor.relative_safe.field"), result.FieldRect,
				std::string(), node->Anchor.RelativeToSafeArea, theme))
			{
				m_ScreenDirty = true;
				NoteNodeEdit(desc.Label);
			}
		}

		if (linked)
		{
			section("bindings", "Bindings and events", [&] { DrawSelectionDetails(ctx, inner, host, y, true); });
			section("component", "Component", [&] { DrawComponentProperties(ctx, inner, host, y); });
			finish();
			return;
		}

		section("layout", "Layout", [&] { DrawResponsiveProperties(ctx, inner, host, y); });
		// Grouping or restoring a layout may replace the document.
		if (node != MutableSelectedNode())
		{
			Wui::EndScrollArea(ctx);
			return;
		}

		groupHeader("panel.ui_designer.section.world", "World",
			node->World.Enabled ? Wui::Tr("panel.ui_designer.world.on", "On") : std::string(),
			m_ShowWorldSection);
		if (m_ShowWorldSection)
		{
			Wui::PropertyRowDesc enabledDesc;
			enabledDesc.Label = Wui::Tr("panel.ui_designer.world.enabled", "Enabled");
			enabledDesc.Term = "Enabled";
			enabledDesc.A11yLabel = enabledDesc.Label;
			enabledDesc.A11yValue = node->World.Enabled ? "true" : "false";
			enabledDesc.LabelWidth = labelWidth;
			enabledDesc.Tooltip = Wui::Tr("panel.ui_designer.world.enabled.doc",
				"Pin this node to a world position projected onto the screen instead of the parent "
				"rect. Off = a plain screen-space node (the whole World block is not written on save).");
			const Wui::PropertyRowResult enabledRow = Wui::PropertyRow(ctx,
				Wui::HashId("ui_designer.world.enabled.row"), nextRow(rowHeight), enabledDesc, theme);
			if (Wui::Checkbox(ctx, Wui::HashId("ui_designer.world.enabled.field"), enabledRow.FieldRect,
				std::string(), node->World.Enabled, theme))
			{
				if (!node->World.Enabled) node->World = {};
				m_ScreenDirty = true;
				NoteNodeEdit(enabledDesc.Label);
			}

			const bool targetMissing = node->World.Enabled && node->World.Target.empty();
			const std::string targetWarning = targetMissing
				? Wui::Tr("panel.ui_designer.world.target_required",
					"World anchor needs a non-empty Target.")
				: std::string();

			{
				const std::string base = "ui_designer.world.target." + node->Id;
				Wui::PropertyRowDesc targetDesc;
				targetDesc.Label = Wui::Tr("panel.ui_designer.world.target", "Target");
				targetDesc.Term = "Target";
				targetDesc.A11yLabel = targetDesc.Label;
				targetDesc.A11yValue = targetMissing ? targetWarning : node->World.Target;
				targetDesc.LabelWidth = labelWidth;
				targetDesc.Enabled = node->World.Enabled;
				targetDesc.A11yEnabled = node->World.Enabled;
				if (node->World.Enabled)
				{
					targetDesc.Tooltip = targetWarning.empty()
						? Wui::Tr("panel.ui_designer.world.target.doc",
							"Name the host resolves to a world position (an entity tag such as "
							"'Mesh:Cube Green'), not a UI node id.")
						: targetWarning;
				}
				else
				{
					targetDesc.FieldPlaceholder = Wui::Tr("panel.ui_designer.world.inactive", "\u2014");
					targetDesc.Tooltip = Wui::Tr("panel.ui_designer.world.enabled_required",
						"Turn on World anchor to edit.");
				}
				const Wui::PropertyRowResult targetRow = Wui::PropertyRow(ctx,
					Wui::HashId((base + ".row").c_str()), nextRow(rowHeight), targetDesc, theme);
				if (node->World.Enabled)
				{
					Wui::TextFieldA11y a11y;
					a11y.Label = targetDesc.Label;
					const Wui::WuiId fieldId = Wui::HashId((base + ".field").c_str());
					const auto buffer = editText(base, fieldId, targetRow.FieldRect, node->World.Target, a11y);
					if (buffer != node->World.Target)
					{
						NoteNodeEdit(targetDesc.Label);
						node->World.Target = buffer;
						m_ScreenDirty = true;
					}
				}
			}

			if (targetMissing)
			{
				const Wui::WuiRect hintRow = nextRow(rowHeight);
				Wui::Label(ctx, glm::vec2 { hintRow.X + 2.0f, hintRow.Y + 4.0f }, targetWarning,
					theme.Danger, theme.FontSizeSmall);
			}

			for (const FloatRowDef& def : kWorldFloatRows)
				floatRow(def, *node, node->World.Enabled);

			Wui::PropertyRowDesc keepDesc;
			keepDesc.Label = Wui::Tr("panel.ui_designer.world.keep_on_screen", "Keep On Screen");
			keepDesc.Term = "KeepOnScreen";
			keepDesc.A11yLabel = keepDesc.Label;
			keepDesc.A11yValue = node->World.KeepOnScreen ? "true" : "false";
			keepDesc.LabelWidth = labelWidth;
			keepDesc.Enabled = node->World.Enabled;
			keepDesc.A11yEnabled = node->World.Enabled;
			if (node->World.Enabled)
			{
				keepDesc.Tooltip = Wui::Tr("panel.ui_designer.world.keep_on_screen.doc",
					"Clamp the projected point into the content rect when it leaves the screen.");
			}
			else
			{
				keepDesc.FieldPlaceholder = Wui::Tr("panel.ui_designer.world.inactive", "\u2014");
				keepDesc.Tooltip = Wui::Tr("panel.ui_designer.world.enabled_required",
					"Turn on World anchor to edit.");
			}
			const Wui::PropertyRowResult keepRow = Wui::PropertyRow(ctx,
				Wui::HashId("ui_designer.world.keep_on_screen.row"), nextRow(rowHeight), keepDesc, theme);
			if (node->World.Enabled && Wui::Checkbox(ctx,
				Wui::HashId("ui_designer.world.keep_on_screen.field"), keepRow.FieldRect,
				std::string(), node->World.KeepOnScreen, theme))
			{
				m_ScreenDirty = true;
				NoteNodeEdit(keepDesc.Label);
			}
		}

// ----------------------------------------------------------------------------
		jumps.push_back({"bindings", "Bindings and events", y - inner.Y + m_PropertyScroll});
		groupHeader("panel.ui_designer.section.bind", "Bind",
			"(" + std::to_string(node->Bind.size()) + ")", m_ShowBindSection);
		if (m_ShowBindSection)
		{
			const std::string bindPrefix = Wui::Tr("panel.ui_designer.bind.a11y", "Bind");
			const std::string targetLabel = Wui::Tr("panel.ui_designer.bind.target", "Target");
			const std::string sourceLabel = Wui::Tr("panel.ui_designer.bind.source", "Source");
			int removeBind = -1;
			for (std::size_t i = 0; i < node->Bind.size(); ++i)
			{
				UI::UiBindingDecl& binding = node->Bind[i];
				const std::string ordinal = std::to_string(i + 1);
				const std::string idBase = "ui_designer.bind." + node->Id + "." + std::to_string(i);
				const Wui::WuiRect targetRow = nextRow(rowHeight);
				const Wui::WuiRect sourceRow = nextRow(rowHeight);
				const Wui::WuiRect targetField { targetRow.X, targetRow.Y,
					std::max(0.0f, targetRow.W - kRowActionWidth - 2.0f), targetRow.H };
				const Wui::WuiRect sourceField { sourceRow.X, sourceRow.Y,
					std::max(0.0f, sourceRow.W - kRowActionWidth - 2.0f), sourceRow.H };
				textRow(idBase + ".target", targetLabel,
					bindPrefix + " " + ordinal + " " + targetLabel,
					Wui::Tr("panel.ui_designer.bind.target.hint", "Value"),
					Wui::Tr("panel.ui_designer.bind.target.tip",
						"Node property driven by the data source (Bind)."),
					targetField, binding.Target);
				textRow(idBase + ".source", sourceLabel,
					bindPrefix + " " + ordinal + " " + sourceLabel,
					Wui::Tr("panel.ui_designer.bind.source.hint", "service:player.hp"),
					Wui::Tr("panel.ui_designer.bind.source.tip",
						"Protocols: const: 1 / ecs: 0/Health/Current / script:player.hp / service:level"),
					sourceField, binding.Source);
				const Wui::WuiRect removeRect { sourceRow.X + sourceRow.W - kRowActionSize,
					sourceRow.Y + (sourceRow.H - kRowActionSize) * 0.5f, kRowActionSize, kRowActionSize };
				if (Wui::ButtonEx(ctx, Wui::HashId((idBase + ".remove").c_str()), removeRect, "-", theme,
					true, false,
					Wui::Tr("panel.ui_designer.bind.remove_tip", "Remove binding") + " " + ordinal))
				{
					removeBind = static_cast<int>(i);
				}
			}
			if (node->Bind.empty())
			{
				Wui::Label(ctx, glm::vec2 { inner.X + 2.0f, y + 2.0f },
					Wui::Tr("panel.ui_designer.bind.empty", "No bindings."),
					theme.TextMuted, theme.FontSizeSmall);
				y += rowHeight;
			}
			for (const std::string& hint : BindRowHints(*node))
			{
				const Wui::WuiRect hintRow = nextRow(rowHeight);
				Wui::Label(ctx, glm::vec2 { hintRow.X + 2.0f, hintRow.Y + 4.0f }, hint,
					theme.Warning, theme.FontSizeSmall);
			}
			const bool addBind = Wui::ButtonEx(ctx, Wui::HashId("ui_designer.bind.add"),
				nextRow(rowHeight), Wui::Tr("panel.ui_designer.bind.add", "+ Add binding"), theme,
				true, false, Wui::Tr("panel.ui_designer.bind.add_tip",
					"Append an empty binding row; complete or remove it before saving"));
			if (removeBind >= 0)
			{
				UI::UiBindingDecl& victim = node->Bind[static_cast<std::size_t>(removeBind)];
				if (victim.Target.empty() && victim.Source.empty())
				{
					node->Bind.erase(node->Bind.begin() + removeBind);
					m_ScreenDirty = true;
					m_Dirty = true;
					++m_RowBufferGen;
					m_Status = Wui::Tr("panel.ui_designer.bind.dropped_empty",
						"Removed an empty binding row");
				}
				else
				{
					CommitNodeEdit();
					m_FrameNodeBefore = *node;
					node->Bind.erase(node->Bind.begin() + removeBind);
					m_ScreenDirty = true;
					++m_RowBufferGen;
					NoteNodeEdit(Wui::Tr("panel.ui_designer.bind.remove", "Remove Binding"));
					m_Status = Wui::Tr("panel.ui_designer.bind.removed", "Removed binding ")
						+ std::to_string(removeBind + 1);
				}
			}
			if (addBind)
			{
				CommitNodeEdit();
				m_FrameNodeBefore = *node;
				node->Bind.push_back(UI::UiBindingDecl {});
				m_ScreenDirty = true;
				++m_RowBufferGen;
				NoteNodeEdit(Wui::Tr("panel.ui_designer.bind.add", "+ Add binding"));
				m_Status = Wui::Tr("panel.ui_designer.bind.added", "Added an empty binding row");
			}
		}

// ----------------------------------------------------------------------------
		groupHeader("panel.ui_designer.section.on", "On",
			"(" + std::to_string(node->On.size()) + ")", m_ShowOnSection);
		if (m_ShowOnSection)
		{
			const std::string onPrefix = Wui::Tr("panel.ui_designer.on.a11y", "On");
			const std::string eventLabel = Wui::Tr("panel.ui_designer.on.event", "Event");
			const std::string commandLabel = Wui::Tr("panel.ui_designer.on.command", "Command");
			int removeOn = -1;
			for (std::size_t i = 0; i < node->On.size(); ++i)
			{
				UI::UiCommandDecl& command = node->On[i];
				const std::string ordinal = std::to_string(i + 1);
				const std::string idBase = "ui_designer.on." + node->Id + "." + std::to_string(i);
				const Wui::WuiRect eventRow = nextRow(rowHeight);
				const Wui::WuiRect commandRow = nextRow(rowHeight);
				const Wui::WuiRect eventField { eventRow.X, eventRow.Y,
					std::max(0.0f, eventRow.W - kRowActionWidth - 2.0f), eventRow.H };
				const Wui::WuiRect commandField { commandRow.X, commandRow.Y,
					std::max(0.0f, commandRow.W - kRowActionWidth - 2.0f), commandRow.H };
				textRow(idBase + ".event", eventLabel,
					onPrefix + " " + ordinal + " " + eventLabel,
					Wui::Tr("panel.ui_designer.on.event.hint", "Click"),
					Wui::Tr("panel.ui_designer.on.event.tip",
						"UI event that triggers the command (e.g. Click)."),
					eventField, command.Event);
				textRow(idBase + ".command", commandLabel,
					onPrefix + " " + ordinal + " " + commandLabel,
					Wui::Tr("panel.ui_designer.on.command.hint", "ui.close"),
					Wui::Tr("panel.ui_designer.on.command.tip",
						"Command emitted when the event fires (ui.* runs through the host)."),
					commandField, command.Command);
				const Wui::WuiRect removeRect { commandRow.X + commandRow.W - kRowActionSize,
					commandRow.Y + (commandRow.H - kRowActionSize) * 0.5f, kRowActionSize, kRowActionSize };
				if (Wui::ButtonEx(ctx, Wui::HashId((idBase + ".remove").c_str()), removeRect, "-", theme,
					true, false,
					Wui::Tr("panel.ui_designer.on.remove_tip", "Remove command") + " " + ordinal))
				{
					removeOn = static_cast<int>(i);
				}
			}
			if (node->On.empty())
			{
				Wui::Label(ctx, glm::vec2 { inner.X + 2.0f, y + 2.0f },
					Wui::Tr("panel.ui_designer.on.empty", "No commands."),
					theme.TextMuted, theme.FontSizeSmall);
				y += rowHeight;
			}
			for (const std::string& hint : CommandRowHints(*node))
			{
				const Wui::WuiRect hintRow = nextRow(rowHeight);
				Wui::Label(ctx, glm::vec2 { hintRow.X + 2.0f, hintRow.Y + 4.0f }, hint,
					theme.Warning, theme.FontSizeSmall);
			}
			const bool addOn = Wui::ButtonEx(ctx, Wui::HashId("ui_designer.on.add"),
				nextRow(rowHeight), Wui::Tr("panel.ui_designer.on.add", "+ Add command"), theme,
				true, false, Wui::Tr("panel.ui_designer.on.add_tip",
					"Append an empty command row; complete or remove it before saving"));
			if (removeOn >= 0)
			{
				UI::UiCommandDecl& victim = node->On[static_cast<std::size_t>(removeOn)];
				if (victim.Event.empty() && victim.Command.empty())
				{
					node->On.erase(node->On.begin() + removeOn);
					m_ScreenDirty = true;
					m_Dirty = true;
					++m_RowBufferGen;
					m_Status = Wui::Tr("panel.ui_designer.on.dropped_empty",
						"Removed an empty On row");
				}
				else
				{
					CommitNodeEdit();
					m_FrameNodeBefore = *node;
					node->On.erase(node->On.begin() + removeOn);
					m_ScreenDirty = true;
					++m_RowBufferGen;
					NoteNodeEdit(Wui::Tr("panel.ui_designer.on.remove", "Remove Command"));
					m_Status = Wui::Tr("panel.ui_designer.on.removed", "Removed command ")
						+ std::to_string(removeOn + 1);
				}
			}
			if (addOn)
			{
				CommitNodeEdit();
				m_FrameNodeBefore = *node;
				node->On.push_back(UI::UiCommandDecl {});
				m_ScreenDirty = true;
				++m_RowBufferGen;
				NoteNodeEdit(Wui::Tr("panel.ui_designer.on.add", "+ Add command"));
				m_Status = Wui::Tr("panel.ui_designer.on.added", "Added an empty command row");
			}
		}

		DrawSelectionDetails(ctx, inner, host, y, false);
		m_PropState = pendingPropState;
		section("behavior", "Actions", [&] { DrawBehaviorProperties(ctx, inner, host, y); });
		section("animation", "Animation", [&] { DrawTimelineProperties(ctx, inner, host, y); });
		section("effects", "Effects", [&] { DrawEffectProperties(ctx, inner, host, y); });
		section("appearance", "Style", [&] { DrawGameTools(ctx, inner, host, y); });
		DrawImageProperties(ctx, inner, host, y);
		section("component", "Component", [&] { DrawComponentProperties(ctx, inner, host, y); });
		finish();
	}

// ----------------------------------------------------------------------------

	void UiDesignerPanel::RenderCanvas(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.WindowBg, 2.0f);

		if (!m_HasDocument && m_Session && m_Session->TextInvalid())
		{
			Wui::ClipScope clip(ctx, rect);
			Wui::LabelWrapped(ctx, {rect.X + 12, rect.Y + 12}, m_Session->Diagnostic(),
				std::max(8.0f, rect.W - 24), theme.Warning, theme.FontSizeBody, theme);
			return;
		}
		if (!m_HasDocument)
		{
			RenderDocumentBrowser(ctx, rect, host);
			return;
		}

		RefreshComponentPreview();
		if (m_Simulation) UpdateSimulation();
		if (m_SimulationTab && m_Simulation)
		{
			RenderSimulation(ctx, rect, host);
			return;
		}
		auto canvas = rect;
		canvas.H = std::max(0.0f, rect.H - DrawTimeline(ctx, rect, host));
		if (canvas.H < 1.0f) return;
		if (m_ScreenDirty)
			RebuildScreen();

		if (m_CanvasError.empty())
		{
			LayoutCanvas(canvas);
			HandleCanvasInput(ctx, canvas);
			if (m_ScreenDirty)
			{
				RebuildScreen();
				if (m_CanvasError.empty()) LayoutCanvas(canvas);
			}
		}
		{
			Wui::ClipScope clip(ctx, canvas);
			if (!m_CanvasError.empty())
			{
				const Wui::WuiRect message { canvas.X + 12.0f, canvas.Y + 12.0f,
					std::max(0.0f, canvas.W - 24.0f), 24.0f };
				Wui::Label(ctx, { message.X, message.Y }, Wui::EllipsizeMiddleToWidth(ctx,
					m_CanvasError, message.W, theme.FontSizeBody), theme.Warning, theme.FontSizeBody);
				Wui::WuiAccessNode notice;
				notice.Id = Wui::HashId("ui_designer.canvas.error");
				notice.Kind = "label";
				notice.Interactive = false;
				notice.Rect = message;
				notice.Label = Wui::Tr("panel.ui_designer.build_failed", "Cannot build screen: ");
				notice.Value = notice.Tooltip = m_CanvasError;
				Wui::WuiAccessibility::Get().Register(notice);
				Wui::Tooltip(ctx, message, m_CanvasError);
				return;
			}
			DrawCanvas(ctx, canvas, host);
		}
	}

	glm::vec2 UiDesignerPanel::PreviewResolution() const
	{
		return m_PreviewPixels.x > 0 && m_PreviewPixels.y > 0 ? m_PreviewPixels
			: glm::max(m_Document.Design.Resolution, glm::vec2(1));
	}

	void UiDesignerPanel::LayoutCanvas(const Wui::WuiRect& rect)
	{
		const auto pixels = PreviewResolution();
		const float projection = CanvasFitScale(rect) * m_CanvasZoom;
		auto viewport = UI::ComputeUiViewport(m_Document, UI::UiSurface { pixels, m_DeviceDpi, m_PreviewTextScale, projection });
		viewport.PhysicalOrigin = glm::vec2 {
			rect.X + (rect.W - viewport.PhysicalSize.x) * 0.5f,
			rect.Y + (rect.H - viewport.PhysicalSize.y) * 0.5f } + m_CanvasPan;
		m_DeviceBox = { viewport.PhysicalOrigin.x, viewport.PhysicalOrigin.y,
			viewport.PhysicalSize.x, viewport.PhysicalSize.y };
		m_Viewport = viewport;
		m_Screen.Layout(viewport);
	}

	float UiDesignerPanel::CanvasFitScale(const Wui::WuiRect& rect) const
	{
		const auto pixels = PreviewResolution();
		return std::min(std::max(1.0f, rect.W - 32.0f) / pixels.x,
			std::max(1.0f, rect.H - 32.0f) / pixels.y);
	}

	void UiDesignerPanel::HandleCanvasInput(Wui::WuiContext& ctx, const Wui::WuiRect& rect)
	{
		const Wui::WuiInputState& input = ctx.Input();

// ----------------------------------------------------------------------------
		if (ctx.IsHovered(rect) && input.Wheel != 0.0f)
		{
			const float previous = m_CanvasZoom;
			m_CanvasZoom = std::clamp(previous * (input.Wheel > 0.0f ? 1.1f : (1.0f / 1.1f)), 0.25f, 8.0f);
			const glm::vec2 center { rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f };
			m_CanvasPan += (input.MousePos - center - m_CanvasPan) * (1.0f - m_CanvasZoom / previous);
			LayoutCanvas(rect);
			m_Status = Wui::Tr("panel.ui_designer.zoom", "Zoom ")
				+ std::to_string(static_cast<int>(m_CanvasZoom * 100.0f)) + "%";
			ctx.ConsumePointerClick();
		}

		const auto document = LayoutIdentity();
		const auto stamp = Wui::HashId(document.c_str());
		const auto pan = ctx.RouteDragTarget(Wui::HashId("ui_designer.canvas.pan"), rect, "canvas-pan", true, stamp, 2);
		auto gesture = ctx.RouteDragTarget(Wui::HashId("ui_designer.canvas.surface"), rect, "canvas", true, stamp);
		const UI::UiNodeInstance* pressed = nullptr;
		int pressedHandle = HandleNone;
		m_HoverHandle = HandleNone;
		const auto target = [&](const UI::UiNodeInstance& instance, int handle, Wui::WuiRect box) {
			box = Wui::IntersectRect(box, rect);
			if (box.W <= 0 || box.H <= 0) return;
			const auto& key = instance.Source && !instance.Source->NodeKey.empty() ?
				instance.Source->NodeKey : instance.Id;
			const auto targetId = Wui::HashId(("ui_designer.canvas." + instance.Id + "/" + std::to_string(handle)).c_str());
			const auto kind = handle ? "resize-handle" : "canvas-node";
			const auto child = ctx.RouteDragTarget(targetId, box, kind, true, Wui::HashId((document + key).c_str()));
			if (child.Pressed || child.Held || child.Released || child.Cancelled)
			{
				gesture = child;
				pressed = &instance;
				pressedHandle = handle;
			}
			if (handle && ctx.IsHovered(box)) m_HoverHandle = handle;
			Wui::WuiAccessNode access;
			access.Id = targetId;
			access.Kind = kind;
			access.Path = instance.Id;
			access.Label = instance.Source && !instance.Source->DisplayName.empty() ? instance.Source->DisplayName : instance.Id;
			access.Value = handle ? std::to_string(handle) : instance.Type;
			access.Rect = box;
			access.States = IsSelected(instance.Id) ? "selected" : "";
			access.Actions = m_ReadOnly ? "select" : handle ? "drag" : "select,drag";
			Wui::WuiAccessibility::Get().Register(access);
		};
		// Match UiScreen::HitTest, including nested scroll viewports. Declare
		// children after parents so a foreground item owns its full gesture.
		for (const auto& child : m_Screen.Nodes())
		{
			if (!child.LayoutVisible) continue;
			auto box = Wui::IntersectRect(m_DeviceBox, m_Viewport.DesignRectToPhysical(child.Rect));
			if (child.HasLayoutClip)
				box = Wui::IntersectRect(box, m_Viewport.DesignRectToPhysical(child.LayoutClip));
			for (int parent = child.Parent; parent >= 0; parent = m_Screen.Nodes()[parent].Parent)
			{
				const auto& ancestor = m_Screen.Nodes()[parent];
				if (m_Screen.IsScrollContainer(ancestor))
					box = Wui::IntersectRect(box, m_Viewport.DesignRectToPhysical(ancestor.Rect));
			}
			target(child, HandleNone, box);
		}
		if (m_ReadOnly)
		{
			// Read-only inspection uses the same clipped foreground hit target,
			// without creating resize handles or entering a document gesture.
			if (gesture.Pressed)
			{
				while (pressed && !m_Document.FindNode(pressed->Id))
					pressed = pressed->Parent < 0 ? nullptr : &m_Screen.Nodes()[pressed->Parent];
				ClearSelection();
				if (pressed) m_SelectedId = pressed->Id;
			}
			return;
		}
		Wui::WuiRect selectedBox;
		if (const auto* selected = m_Screen.Find(m_SelectedId); selected && selected->Source &&
			SelectedNodeBox(selectedBox) && (selected->Parent < 0 ||
				m_Screen.Nodes()[selected->Parent].EffectiveLayout.Kind == UI::UiLayoutKind::Absolute))
		{
			for (const auto& handle : kHandles)
				target(*selected, handle.Bits, HandlePhysicalRect(selectedBox, handle));
			const auto& anchor = selected->Source->Anchor;
			const auto& parent = selected->Parent >= 0 && !anchor.RelativeToSafeArea ?
				m_Screen.Nodes()[selected->Parent].Rect : m_Viewport.ContentRect;
			const auto marker = [&](glm::vec2 location, int handle) {
				const auto center = m_Viewport.DesignToPhysical(glm::vec2(parent.X, parent.Y) +
					location * glm::vec2(parent.W, parent.H));
				target(*selected, handle, {center.x - 8, center.y - 8, 16, 16});
			};
			if (anchor.Max != anchor.Min) marker(anchor.Max, HandleAnchorMax);
			marker(anchor.Min, HandleAnchorMin);
		}

		const bool spacePan = !m_TextFocusLatched && !ctx.IsTextInputActive() && gesture.Pressed &&
			std::find(input.KeyDown.begin(), input.KeyDown.end(), static_cast<uint32_t>(KeyCodes::Space)) != input.KeyDown.end();
		if (!m_CanvasPanning && m_Drag == CanvasDrag::None && (pan.Pressed || spacePan))
		{
			m_CanvasPanning = true;
			m_CanvasPanStart = m_CanvasPan;
			m_CanvasPanMouse = pan.Pressed ? pan.PressPosition : gesture.PressPosition;
		}
		if (m_CanvasPanning)
		{
			if (pan.Cancelled || gesture.Cancelled) m_CanvasPan = m_CanvasPanStart;
			else m_CanvasPan = m_CanvasPanStart + (input.MousePos - m_CanvasPanMouse);
			m_CanvasPanning = pan.Held || gesture.Held;
			return;
		}
		if (m_Drag != CanvasDrag::None && (gesture.Cancelled || (!gesture.Held && !gesture.Released) ||
			ctx.WasKeyTriggered(KeyCodes::Escape)))
		{
			if (m_DragBeforeValid) RestoreDocument(m_DragBefore);
			CancelDrag();
			return;
		}
		if (m_Drag == CanvasDrag::None && gesture.Pressed)
		{
			m_HoverHandle = pressedHandle;
			UI::UiNode* node = m_HoverHandle != HandleNone ? MutableSelectedNode() : nullptr;
			if (node != nullptr)
			{
				if (m_HoverHandle == HandleAnchorMin)
					m_Drag = CanvasDrag::DragAnchorMin;
				else if (m_HoverHandle == HandleAnchorMax)
					m_Drag = CanvasDrag::DragAnchorMax;
				else
					m_Drag = CanvasDrag::Resize;

				m_DragHandle = m_HoverHandle;
				m_DragNodeId = node->Id;
				m_DragStartDesign = m_Viewport.PhysicalToDesign(gesture.PressPosition);
				m_DragStartOffset = node->Anchor.Offset;
				m_DragStartSize = node->Anchor.Size;
				m_DragBefore = m_Document;
				m_DragBeforeValid = true;
			}
			else
			{
				const UI::UiNodeInstance* hit = pressed;
				while (hit && !m_Document.FindNode(hit->Id))
					hit = hit->Parent < 0 ? nullptr : &m_Screen.Nodes()[hit->Parent];
				if (hit != nullptr)
				{
					CommitNodeEdit();
					if (input.Ctrl)
					{
						ToggleSelected(hit->Id);
						return;
					}
					m_SelectedIds.clear();
					m_SelectedId = hit->Id;
					if (const UI::UiNode* source = m_Document.FindNode(hit->Id))
					{
						const auto* parent = hit->Parent < 0 ? nullptr : &m_Screen.Nodes()[hit->Parent];
						const bool flow = parent && parent->EffectiveLayout.Kind != UI::UiLayoutKind::Absolute;
						m_Drag = flow ? CanvasDrag::Reorder : CanvasDrag::Move;
						m_ReorderCompact = flow && m_EditCompact && parent->Source && m_ResponsiveOwner == parent->Source->NodeKey;
						m_DragHandle = HandleNone;
						m_DragNodeId = hit->Id;
						m_DragStartDesign = m_Viewport.PhysicalToDesign(gesture.PressPosition);
						m_DragStartOffset = source->Anchor.Offset;
						m_DragStartSize = source->Anchor.Size;
						m_DragBefore = m_Document;
						m_DragBeforeValid = true;
					}
				}
				else
				{
					CommitNodeEdit();
					ClearSelection();
					CancelDrag();
				}
			}
		}

		if (m_Drag != CanvasDrag::None && gesture.Held && !m_DragNodeId.empty())
		{
			UI::UiNode* node = FindNodeMutable(m_Document.Nodes, m_DragNodeId);
			if (node != nullptr)
			{
				const glm::vec2 design = m_Viewport.PhysicalToDesign(input.MousePos);
				const glm::vec2 delta = design - m_DragStartDesign;
				if (m_Drag == CanvasDrag::Reorder)
				{
					const auto* moving = m_Screen.Find(m_DragNodeId);
					if (!moving || moving->Parent < 0 || !ctx.IsHovered(rect)) return;
					const auto& container = m_Screen.Nodes()[moving->Parent];
					const auto* over = m_Screen.HitTest(input.MousePos);
					while (over && over->Parent >= 0 && over->Parent != moving->Parent)
						over = &m_Screen.Nodes()[over->Parent];
					if (!over || over == moving || over->Parent != moving->Parent) return;
					const auto& r = over->Rect;
					const auto& layout = container.EffectiveLayout;
					const bool horizontal = layout.Kind == UI::UiLayoutKind::Row || layout.Kind == UI::UiLayoutKind::Grid ||
						(layout.Kind == UI::UiLayoutKind::Flex && layout.RowMajor);
					const bool after = horizontal ? design.x > r.X + r.W * .5f : design.y > r.Y + r.H * .5f;
					auto* parent = FindNodeMutable(m_Document.Nodes, container.Id);
					if (!parent || UI::IsUiComponentInstance(*parent)) return;
					std::string before = over->Id;
					if (after)
					{
						before.clear();
						const UI::UiNodeInstance* nearest = nullptr;
						for (const auto index : container.Children)
						{
							const auto& next = m_Screen.Nodes()[index];
							if (!next.LayoutVisible || &next == moving || &next == over) continue;
							const bool grid = layout.Kind == UI::UiLayoutKind::Grid;
							auto order = [&](const Wui::WuiRect& box) {
								return std::make_pair(horizontal && !grid ? box.X : box.Y, grid ? box.X : 0.0f);
							};
							if (order(next.Rect) > order(r) && (!nearest || order(next.Rect) < order(nearest->Rect))) nearest = &next;
						}
						if (nearest) before = nearest->Id;
					}
					std::string diagnostic;
					if (UI::MoveUiResponsiveItem(*parent, moving->Id, before, m_ReorderCompact, &diagnostic))
						m_ScreenDirty = true;
					else if (!diagnostic.empty()) m_Status = diagnostic;
				}
				else if (m_Drag == CanvasDrag::DragAnchorMin || m_Drag == CanvasDrag::DragAnchorMax)
				{
					const auto* instance = m_Screen.Find(m_DragNodeId);
					const auto* original = m_DragBefore.FindNode(m_DragNodeId);
					if (!instance || !original) return;
					const auto& start = original->Anchor;
					const auto parent = instance->Parent < 0 || start.RelativeToSafeArea ? m_Viewport.ContentRect
						: m_Screen.Nodes()[static_cast<size_t>(instance->Parent)].Rect;
					if (parent.W <= 0 || parent.H <= 0) return;
					const glm::vec2 span { parent.W, parent.H };
					const glm::vec2 origin { parent.X, parent.Y };
					const auto originalBox = UI::ResolveAnchor(start, parent);
					const glm::vec2 size { originalBox.W, originalBox.H };
					const glm::vec2 pos { originalBox.X, originalBox.Y };
					auto& anchor = node->Anchor;
					if (m_Drag == CanvasDrag::DragAnchorMin)
						anchor.Min = glm::clamp(start.Min + delta / span, glm::vec2(0), start.Max);
					else anchor.Max = glm::clamp(start.Max + delta / span, start.Min, glm::vec2(1));
					anchor.Size = size - (anchor.Max - anchor.Min) * span;
					anchor.Offset = pos - origin - anchor.Min * span;
					if (anchor.Min.x == anchor.Max.x) anchor.Offset.x += size.x * anchor.Pivot.x;
					if (anchor.Min.y == anchor.Max.y) anchor.Offset.y += size.y * anchor.Pivot.y;
					m_ScreenDirty = true;
				}
				else if (m_Drag == CanvasDrag::Move)
				{
					glm::vec2 next { m_DragStartOffset.x + delta.x, m_DragStartOffset.y + delta.y };
					if (!input.Alt)
						next = SnapDesign(next);
					if (next.x != node->Anchor.Offset.x || next.y != node->Anchor.Offset.y)
					{
						node->Anchor.Offset = next;
						m_ScreenDirty = true;
						m_Status = Wui::Tr("panel.ui_designer.drag_offset", "Offset ")
							+ FormatFloat(next.x) + ", " + FormatFloat(next.y);
					}
				}
				else
				{
					//
					//
					//
					//
					const bool pointX = node->Anchor.Min.x == node->Anchor.Max.x;
					const bool pointY = node->Anchor.Min.y == node->Anchor.Max.y;
					glm::vec2 size = m_DragStartSize;
					glm::vec2 offset = m_DragStartOffset;
					if ((m_DragHandle & HandleRight) != 0)
						size.x = m_DragStartSize.x + delta.x;
					if ((m_DragHandle & HandleLeft) != 0)
						size.x = m_DragStartSize.x - delta.x;
					if ((m_DragHandle & HandleBottom) != 0)
						size.y = m_DragStartSize.y + delta.y;
					if ((m_DragHandle & HandleTop) != 0)
						size.y = m_DragStartSize.y - delta.y;

					const bool corner = (m_DragHandle & (HandleLeft | HandleRight)) != 0
						&& (m_DragHandle & (HandleTop | HandleBottom)) != 0;
					if (corner && input.Shift && m_DragStartSize.x != 0.0f && m_DragStartSize.y != 0.0f)
					{
						const float sx = size.x / m_DragStartSize.x;
						const float sy = size.y / m_DragStartSize.y;
						const float scale = std::abs(sx) > std::abs(sy) ? sx : sy;
						size.x = m_DragStartSize.x * scale;
						size.y = m_DragStartSize.y * scale;
					}
					if (pointX && size.x < 0.0f)
						size.x = 0.0f;
					if (pointY && size.y < 0.0f)
						size.y = 0.0f;

					if (!input.Alt)
						size = SnapDesign(size);

					if ((m_DragHandle & HandleLeft) != 0)
					{
						const float edgeHigh0 = pointX
							? m_DragStartOffset.x + (1.0f - node->Anchor.Pivot.x) * m_DragStartSize.x
							: m_DragStartOffset.x + m_DragStartSize.x;
						offset.x = pointX
							? edgeHigh0 - (1.0f - node->Anchor.Pivot.x) * size.x
							: edgeHigh0 - size.x;
					}
					if ((m_DragHandle & HandleRight) != 0 && pointX)
					{
						const float edgeLow0 =
							m_DragStartOffset.x - node->Anchor.Pivot.x * m_DragStartSize.x;
						offset.x = edgeLow0 + node->Anchor.Pivot.x * size.x;
					}
					if ((m_DragHandle & HandleTop) != 0)
					{
						const float edgeHigh0 = pointY
							? m_DragStartOffset.y + (1.0f - node->Anchor.Pivot.y) * m_DragStartSize.y
							: m_DragStartOffset.y + m_DragStartSize.y;
						offset.y = pointY
							? edgeHigh0 - (1.0f - node->Anchor.Pivot.y) * size.y
							: edgeHigh0 - size.y;
					}
					if ((m_DragHandle & HandleBottom) != 0 && pointY)
					{
						const float edgeLow0 =
							m_DragStartOffset.y - node->Anchor.Pivot.y * m_DragStartSize.y;
						offset.y = edgeLow0 + node->Anchor.Pivot.y * size.y;
					}

					if (size.x != node->Anchor.Size.x || size.y != node->Anchor.Size.y ||
						offset.x != node->Anchor.Offset.x || offset.y != node->Anchor.Offset.y)
					{
						node->Anchor.Size = size;
						node->Anchor.Offset = offset;
						m_ScreenDirty = true;
						m_Status = Wui::Tr("panel.ui_designer.drag_size", "Size ")
							+ FormatFloat(size.x) + ", " + FormatFloat(size.y);
					}
				}
			}
		}

		if (m_Drag != CanvasDrag::None && gesture.Released)
		{
			if (m_DragBeforeValid && !UI::UiDocumentsEquivalent(m_DragBefore, m_Document))
			{
				const bool resize = m_Drag == CanvasDrag::Resize;
				PushDocumentUndo(resize
					? Wui::Tr("panel.ui_designer.resize", "Resize")
					: Wui::Tr("panel.ui_designer.move", "Move"),
					m_DragBefore);
				m_Dirty = true;
			}
			CancelDrag();
		}
	}

	void UiDesignerPanel::DrawCanvas(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, m_DeviceBox, theme.ContentBg);
		Wui::HighlightOutline(ctx, m_DeviceBox, theme.Border, 0.0f, 1.0f);
		const auto now = std::chrono::steady_clock::now();
		const float elapsed = std::chrono::duration<float>(now - m_LastPreviewTime).count();
		m_LastPreviewTime = now;
		m_GameMotion.Advance(std::clamp(elapsed, 0.0f, 0.25f));

		UI::UiPaintOptions paintOptions;
		paintOptions.RegisterAccessibility = false;
		paintOptions.Motion = &m_GameMotion;
		paintOptions.ReducedMotion = m_PreviewReducedMotion;
		UI::UiPropertyOverrideTable previewOverrides;
		if (m_GamePreviewState >= 1 && m_GamePreviewState <= 4 && !m_SelectedId.empty())
		{
			previewOverrides.Set(m_SelectedId, "disabled", m_GamePreviewState == 4 ? "true" : "false");
			paintOptions.Overrides = &previewOverrides;
		}
		if (m_GamePreviewState == 1) paintOptions.HoveredNodeId = m_SelectedId;
		if (m_GamePreviewState == 2) paintOptions.PressedNodeId = m_SelectedId;
		if (m_GamePreviewState == 3) paintOptions.FocusedNodeId = m_SelectedId;
		UI::UiPaintResult paint;
		{
			Wui::ClipScope deviceClip(ctx, m_DeviceBox);
			const auto editorFocus = ctx.Focus();
			paint = UI::UiPainter::Paint(ctx, m_Screen, paintOptions);
			// A simulated focus ring must not take focus from the editor itself.
			ctx.SetFocus(editorFocus);
		}
		DrawGameDiagnostics(ctx, rect, host, paint);

		const bool dragging = m_Drag != CanvasDrag::None;

		if (!paint.Ok())
		{
			for (const UI::UiNodeInstance& node : m_Screen.Nodes())
			{
				if (UI::UiNodeRegistry::Find(node.Type) != nullptr)
					continue;
				const Wui::WuiRect box = NodeBoxPhysical(m_Viewport, node.Rect);
				Wui::WuiColor fill;
				if (CanvasNodeColor(node, "bg", "bg.default", fill))
					Wui::PanelBackground(ctx, box, fill, 0.0f);
				else
					Wui::PanelBackground(ctx, box, theme.Selection, 0.0f);
				Wui::HighlightOutline(ctx, box, theme.Danger, 0.0f, 2.0f);
				Wui::WuiColor textColor;
				if (!CanvasNodeColor(node, "color", "text.default", textColor))
					textColor = theme.Danger;
				std::string caption = CanvasNodeText(node);
				if (caption.empty())
					caption = node.Type + "  " + node.Id;
				Wui::Label(ctx, glm::vec2 { box.X + 3.0f, box.Y + 2.0f }, caption,
					textColor, CanvasNodeFontSize(node, theme.FontSizeCaption));
			}
		}

		for (const UI::UiNodeInstance& node : m_Screen.Nodes())
		{
			if (!node.LayoutVisible || !IsSelected(node.Id))
				continue;
			const bool primary = node.Id == m_SelectedId;
			const Wui::WuiColor outline = primary
				? (dragging ? theme.Warning : theme.Accent) : theme.Accent;
			Wui::HighlightOutline(ctx, NodeBoxPhysical(m_Viewport, node.Rect), outline,
				0.0f, primary ? 2.0f : 1.0f);
		}

		Wui::WuiRect selectedBox;
		if (SelectedNodeBox(selectedBox))
			DrawResizeHandles(ctx, theme, selectedBox);

		if (dragging && SelectedNodeBox(selectedBox))
			DrawAlignmentGuides(ctx, theme, selectedBox);

		if (m_ShowSafeArea)
		{
			const auto safeRect = m_Viewport.DesignRectToPhysical(m_Viewport.ContentRect);
			DashedRectOutline(ctx, safeRect, theme.Warning, 1.0f);
			Wui::Label(ctx, glm::vec2 { safeRect.X + 4.0f, safeRect.Y + 3.0f },
				Wui::Tr("panel.ui_designer.safe_area", "Safe Area"), theme.Warning, theme.FontSizeCaption);
		}

		if (const UI::UiNodeInstance* selected = m_Screen.Find(m_SelectedId))
		{
			if (selected->LayoutVisible && (selected->Parent < 0 || m_Screen.Nodes()[selected->Parent].EffectiveLayout.Kind == UI::UiLayoutKind::Absolute))
				DrawAnchorMarkers(ctx, theme, rect, *selected, true);
		}
		else
		{
			for (const UI::UiNodeInstance& node : m_Screen.Nodes())
			{
				if (node.Parent == -1)
					DrawAnchorMarkers(ctx, theme, rect, node, false);
			}
		}

		Wui::HighlightOutline(ctx, rect, theme.Border, 2.0f, 1.0f);
	}

	void UiDesignerPanel::DrawAnchorMarkers(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
		const Wui::WuiRect& canvasRect, const UI::UiNodeInstance& node, bool allowPresets)
	{
		if (node.Source == nullptr)
			return;

		const Wui::WuiRect parentRect = node.Parent >= 0 && !node.Source->Anchor.RelativeToSafeArea
			? m_Screen.Nodes()[static_cast<std::size_t>(node.Parent)].Rect
			: m_Viewport.ContentRect;
		const UI::UiAnchor& anchor = node.Source->Anchor;
		const glm::vec2 parentMin { parentRect.X, parentRect.Y };
		const glm::vec2 parentSize { parentRect.W, parentRect.H };

		const glm::vec2 minCanvas = m_Viewport.DesignToPhysical(parentMin + anchor.Min * parentSize);
		const glm::vec2 maxCanvas = m_Viewport.DesignToPhysical(parentMin + anchor.Max * parentSize);

		Wui::LineSegment(ctx, minCanvas, maxCanvas, theme.BorderStrong, 1.0f);
		const bool stretchX = anchor.Min.x != anchor.Max.x;
		const bool stretchY = anchor.Min.y != anchor.Max.y;
		if (stretchX || stretchY)
		{
			DashedRectOutline(ctx,
				Wui::WuiRect { std::min(minCanvas.x, maxCanvas.x), std::min(minCanvas.y, maxCanvas.y),
					std::abs(maxCanvas.x - minCanvas.x), std::abs(maxCanvas.y - minCanvas.y) },
				theme.BorderStrong, 1.0f);
		}
		const Wui::WuiRect nodePhysical = m_Viewport.DesignRectToPhysical(node.Rect);
		Wui::LineSegment(ctx, minCanvas, glm::vec2 { nodePhysical.X, nodePhysical.Y }, theme.Accent, 1.0f);
		Wui::LineSegment(ctx, maxCanvas, glm::vec2 { nodePhysical.X + nodePhysical.W, nodePhysical.Y + nodePhysical.H }, theme.Accent, 1.0f);

		Wui::PanelBackground(ctx, Wui::WuiRect { minCanvas.x - 6.0f, minCanvas.y - 6.0f, 12.0f, 12.0f }, theme.PanelBg, 6.0f);
		Wui::HighlightOutline(ctx, Wui::WuiRect { minCanvas.x - 6.0f, minCanvas.y - 6.0f, 12.0f, 12.0f }, theme.Success, 6.0f, 2.0f);
		MarkerCross(ctx, minCanvas, theme.Success);

		Wui::PanelBackground(ctx, Wui::WuiRect { maxCanvas.x - 6.0f, maxCanvas.y - 6.0f, 12.0f, 12.0f }, theme.PanelBg, 6.0f);
		Wui::HighlightOutline(ctx, Wui::WuiRect { maxCanvas.x - 6.0f, maxCanvas.y - 6.0f, 12.0f, 12.0f }, theme.Warning, 6.0f, 2.0f);
		MarkerCross(ctx, maxCanvas, theme.Warning);

		const float markerFont = theme.FontSizeCaption;
		const auto markerLabel = [&](glm::vec2 point, const std::string& text, const Wui::WuiColor& color, bool below = false) {
			const float w = std::min(canvasRect.W, std::ceil(ctx.MeasureTextWidth(text, markerFont)) + theme.PadSmall);
			const float h = markerFont + theme.PadSmall;
			const float x = point.x + theme.Pad + w <= canvasRect.X + canvasRect.W
				? point.x + theme.Pad : std::max(canvasRect.X, point.x - theme.Pad - w);
			const float y = below ? point.y + theme.PadSmall : point.y - h;
			Wui::LiteralLabel(ctx, {x, y, w, h}, text, color, markerFont);
		};
		if (anchor.Min == anchor.Max)
			markerLabel(minCanvas, Wui::Tr("panel.ui_designer.section.anchor", "Anchor"), theme.Accent);
		else
		{
			markerLabel(minCanvas, Wui::Tr("panel.ui_designer.anchor.marker_min", "Min"), theme.Success);
			markerLabel(maxCanvas, Wui::Tr("panel.ui_designer.anchor.marker_max", "Max"), theme.Warning);
		}
		if (anchor.RelativeToSafeArea)
			markerLabel(minCanvas, Wui::Tr("panel.ui_designer.anchor.marker_safe", "Safe Area"), theme.Warning, true);

		if (!allowPresets)
			return;

		const std::array<Wui::WuiRect, kAnchorPresetCount> presetRects =
			LayoutAnchorPresets(NodeBoxPhysical(m_Viewport, node.Rect), canvasRect);
		UI::UiNode* target = nullptr;
		const std::string undoName = Wui::Tr("panel.ui_designer.anchor.preset", "Set anchor preset");
		for (std::size_t i = 0; i < kAnchorPresetCount; ++i)
		{
			const AnchorPresetDef& preset = kAnchorPresets[i];
			const Wui::WuiRect& presetRect = presetRects[i];
			if (presetRect.W <= 2.0f || presetRect.H <= 2.0f || !ctx.ClipAllows(presetRect))
				continue;
			const std::string idKey = std::string("ui_designer.anchor.preset.") + preset.Id;
			const std::string label = Wui::Tr(preset.Key, preset.Label);
			const std::string tooltip = Wui::Tr(std::string(preset.Key) + ".tip", preset.Tip);
			const bool xFixed = !preset.KeepMinX || !preset.KeepMaxX;
			const bool yFixed = !preset.KeepMinY || !preset.KeepMaxY;
			const bool active = (!xFixed
					|| (anchor.Min.x == preset.Min.x && anchor.Max.x == preset.Max.x))
				&& (!yFixed
					|| (anchor.Min.y == preset.Min.y && anchor.Max.y == preset.Max.y));
			const bool hovered = ctx.IsHovered(presetRect);
			Wui::PanelBackground(ctx, presetRect,
				active ? theme.Accent : (hovered ? theme.ButtonHover : theme.ButtonBg), 1.0f);
			Wui::HighlightOutline(ctx, presetRect, active ? theme.Accent : theme.Border, 1.0f, 1.0f);
			Wui::WuiAccessNode presetNode;
			presetNode.Id = Wui::HashId(idKey.c_str());
			presetNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			presetNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			presetNode.Kind = "button";
			presetNode.Label = Wui::Tr("panel.ui_designer.anchor.preset.label_prefix", "Anchor preset: ") + label;
			presetNode.Value = active ? std::string("active") : std::string();
			presetNode.Tooltip = tooltip;
			presetNode.Rect = presetRect;
			presetNode.Enabled = !m_ReadOnly;
			presetNode.Interactive = true;
			presetNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(presetNode);
			if (hovered && !tooltip.empty())
				Wui::Tooltip(ctx, presetRect, tooltip);
			if (ctx.RouteActionTarget(presetNode.Id, presetRect, "button", !m_ReadOnly,
				Wui::HashId((LayoutIdentity() + node.Id).c_str())).Activated)
			{
				if (target == nullptr)
					target = FindNodeMutable(m_Document.Nodes, node.Id);
				if (target != nullptr)
				{
					CommitNodeEdit();
					m_FrameNodeBefore = *target;
					NoteNodeEdit(undoName);
					ApplyAnchorPreset(target->Anchor, preset);
					m_ScreenDirty = true;
					m_Dirty = true;
					CommitNodeEdit();
					m_Status = Wui::Tr("panel.ui_designer.anchor.preset_applied", "Anchor preset: ")
						+ label;
				}
			}
		}
	}

// ----------------------------------------------------------------------------

	void UiDesignerPanel::HandleShortcuts(Wui::WuiContext& ctx)
	{
		if (!m_HasDocument || m_TextFocusLatched || ctx.IsTextInputActive() || Wui::WuiTextFocus::Get().Active())
			return;
		const Wui::WuiInputState& input = ctx.Input();
		if (!input.Ctrl)
		{
// ----------------------------------------------------------------------------
			if (!m_SelectedId.empty() && m_Drag == CanvasDrag::None)
			{
				const float step = input.Shift ? 10.0f : 1.0f;
				if (ctx.WasKeyTriggered(KeyCodes::Left)) NudgeSelected(0, -step);
				else if (ctx.WasKeyTriggered(KeyCodes::Right)) NudgeSelected(0, step);
				else if (ctx.WasKeyTriggered(KeyCodes::Up)) NudgeSelected(1, -step);
				else if (ctx.WasKeyTriggered(KeyCodes::Down)) NudgeSelected(1, step);
			}
			if (ctx.WasKeyTriggered(KeyCodes::Delete) || ctx.WasKeyTriggered(KeyCodes::Backspace))
				DeleteSelectedNode();
			if (ctx.WasKeyTriggered(KeyCodes::F))
			{
				m_CanvasZoom = 1.0f;
				m_CanvasPan = glm::vec2 { 0.0f, 0.0f };
				m_Status = Wui::Tr("panel.ui_designer.view_reset", "Canvas view reset");
			}
			return;
		}
		if (!input.Shift && ctx.WasKeyTriggered(KeyCodes::Z))
			UndoDocument();
		else if (ctx.WasKeyTriggered(KeyCodes::Y) || (input.Shift && ctx.WasKeyTriggered(KeyCodes::Z)))
			RedoDocument();
		else if (ctx.WasKeyTriggered(KeyCodes::D))
			DuplicateSelectedNode();
		else if (ctx.WasKeyTriggered(KeyCodes::S))
			m_PendingSave = true;
	}

	void UiDesignerPanel::NudgeSelected(int axis, float amount)
	{
		UI::UiNode* node = MutableSelectedNode();
		if (node == nullptr)
			return;
		glm::vec2 next = node->Anchor.Offset;
		(axis == 0 ? next.x : next.y) += amount;
		if (next == node->Anchor.Offset)
			return;
		NoteNodeEdit(Wui::Tr("panel.ui_designer.nudge", "Nudge"));
		node->Anchor.Offset = next;
		m_ScreenDirty = true;
		m_Status = Wui::Tr("panel.ui_designer.drag_offset", "Offset ")
			+ FormatFloat(next.x) + ", " + FormatFloat(next.y);
	}

	glm::vec2 UiDesignerPanel::SnapDesign(glm::vec2 value) const
	{
		if (m_CanvasZoom < 0.6f)
			return value;
		return glm::vec2 { std::round(value.x), std::round(value.y) };
	}

	void UiDesignerPanel::UndoDocument()
	{
		CommitNodeEdit();
		std::string error;
		if (m_Session && m_Session->Undo(&error)) m_Status = Wui::Tr("panel.ui_designer.undo", "Undo");
		else m_Status = error;
		SyncSession();
	}

	void UiDesignerPanel::RedoDocument()
	{
		std::string error;
		if (m_Session && m_Session->Redo(&error)) m_Status = Wui::Tr("panel.ui_designer.redo", "Redo");
		else m_Status = error;
		SyncSession();
	}

	void UiDesignerPanel::PushDocumentUndo(const std::string& name, const UI::UiDocument& before)
	{
		if (!m_Session || m_ReadOnly) return;
		if (m_Document.FormatVersion >= 2) UI::EnsureUiDocumentIdentity(m_Document);
		std::string error;
		const bool current = m_SessionRevision == m_Session->Revision();
		const bool editingDuringReview = current && m_Session->HasConflicts() && !m_ReviewConflicts;
		const bool ok = current
			? m_Session->Edit(m_Document, name, m_SessionRevision, &error)
			: m_Session->EditDelta(before, m_Document, name, &error);
		if (!ok) m_Status = error;
		m_Dirty = m_Session->Dirty();
		// A user who dismissed the comparison can keep typing while it is
		// recomputed. Never carry an old selection into that new comparison.
		if ((editingDuringReview || !m_Session->HasConflicts()) &&
			UI::UiDocumentsEquivalent(m_Document, m_Session->Document()))
		{
			m_Choices.clear();
			m_SessionRevision = m_Session->Revision();
		}
	}

	void UiDesignerPanel::RestoreDocument(const UI::UiDocument& document)
	{
		CancelDrag();
		CancelNodeEdit();
		CancelOutlineRename();
		m_Document = document;
		m_ScreenDirty = true;
		m_Dirty = true;
		m_BufferNodeId.clear();
		if (!m_SelectedId.empty() && m_Document.FindNode(m_SelectedId) == nullptr)
			m_SelectedId.clear();
	}

	void UiDesignerPanel::NoteNodeEdit(const std::string& name, bool batchEdit)
	{
		if (m_PendingEditValid)
			return;
		if (m_FrameNodeBefore.Id != m_SelectedId)
			return;
		m_PendingEditValid = true;
		m_PendingEditNodeId = m_SelectedId;
		m_PendingEditBefore = m_FrameNodeBefore;
		m_PendingEditName = name;
		m_PendingEditBatch = batchEdit;
		if (batchEdit)
			m_PendingEditBeforeDoc = m_Document;
	}

	void UiDesignerPanel::CommitNodeEdit()
	{
		if (!m_PendingEditValid)
			return;
		const std::string nodeId = m_PendingEditNodeId;
		const std::string name = m_PendingEditName;
		const UI::UiNode before = m_PendingEditBefore;
		const bool batchEdit = m_PendingEditBatch;
		UI::UiDocument batchBefore;
		if (batchEdit)
			batchBefore = m_PendingEditBeforeDoc;
		CancelNodeEdit();
		if (!batchEdit && (nodeId.empty() || !m_Document.FindNode(nodeId)))
			return;
		const UI::UiDocument after = m_Document;
		UI::UiDocument beforeDoc;
		if (batchEdit)
		{
			beforeDoc = batchBefore;
		}
		else
		{
			beforeDoc = m_Document;
			if (UI::UiNode* slot = FindNodeMutable(beforeDoc.Nodes, nodeId))
				*slot = before;
		}
		if (UI::UiDocumentsEquivalent(beforeDoc, after))
			return;
		PushDocumentUndo(name.empty() ? Wui::Tr("panel.ui_designer.edit", "Edit") : name, beforeDoc);
		m_Dirty = true;
	}

	void UiDesignerPanel::CancelNodeEdit()
	{
		m_PendingEditValid = false;
		m_PendingEditNodeId.clear();
		m_PendingEditName.clear();
		m_PendingEditBatch = false;
		m_PendingEditBeforeDoc = UI::UiDocument {};
	}

	void UiDesignerPanel::CancelDrag()
	{
		m_Drag = CanvasDrag::None;
		m_DragHandle = HandleNone;
		m_HoverHandle = HandleNone;
		m_DragNodeId.clear();
		m_DragBeforeValid = false;
	}

// ----------------------------------------------------------------------------

// ----------------------------------------------------------------------------
	bool UiDesignerPanel::IsSelected(const std::string& nodeId) const
	{
		if (nodeId == m_SelectedId)
			return true;
		return std::find(m_SelectedIds.begin(), m_SelectedIds.end(), nodeId) != m_SelectedIds.end();
	}

	void UiDesignerPanel::ToggleSelected(const std::string& nodeId)
	{
		if (m_SelectedId.empty()) { m_SelectedId = nodeId; return; }
		const auto found = std::find(m_SelectedIds.begin(), m_SelectedIds.end(), nodeId);
		if (found != m_SelectedIds.end())
		{
			m_SelectedIds.erase(found);
			return;
		}
		if (nodeId == m_SelectedId)
		{
			if (m_SelectedIds.empty()) m_SelectedId.clear();
			else { m_SelectedId = m_SelectedIds.back(); m_SelectedIds.pop_back(); }
			return;
		}
		m_SelectedIds.push_back(nodeId);
	}

	void UiDesignerPanel::ClearSelection()
	{
		m_SelectedId.clear();
		m_SelectedIds.clear();
	}

	std::vector<std::string> UiDesignerPanel::EffectiveSelection() const
	{
		std::vector<std::string> ids;
		if (!m_SelectedId.empty())
			ids.push_back(m_SelectedId);
		for (const std::string& id : m_SelectedIds)
		{
			if (m_Document.FindNode(id) != nullptr)
				ids.push_back(id);
		}
		return ids;
	}

	std::vector<UI::UiNode*> UiDesignerPanel::SelectedNodesMutable()
	{
		std::vector<UI::UiNode*> nodes;
		for (const std::string& id : EffectiveSelection())
		{
			if (UI::UiNode* node = FindNodeMutable(m_Document.Nodes, id))
				nodes.push_back(node);
		}
		return nodes;
	}

	bool UiDesignerPanel::SelectionMixedTypes() const
	{
		std::string firstType;
		bool haveFirst = false;
		for (const std::string& id : EffectiveSelection())
		{
			const UI::UiNode* node = m_Document.FindNode(id);
			if (node == nullptr)
				continue;
			if (!haveFirst)
			{
				firstType = node->Type;
				haveFirst = true;
				continue;
			}
			if (node->Type != firstType)
				return true;
		}
		return false;
	}

	bool UiDesignerPanel::BatchEditActive() const
	{
		return EffectiveSelection().size() > 1;
	}

	void UiDesignerPanel::ReparentSelected(const std::string& newParentId)
	{
		if (m_SelectedId.empty() || newParentId.empty() || m_SelectedId == newParentId)
			return;
		if (FindNodeMutable(m_Document.Nodes, newParentId) == nullptr)
			return;

		if (const UI::UiNode* dragged = m_Document.FindNode(m_SelectedId))
		{
			bool isDescendant = false;
			std::function<void(const UI::UiNode&)> scan = [&](const UI::UiNode& node)
			{
				for (const UI::UiNode& child : node.Children)
				{
					if (child.Id == newParentId)
						isDescendant = true;
					scan(child);
				}
			};
			scan(*dragged);
			if (isDescendant)
			{
				m_Status = Wui::Tr("panel.ui_designer.reparent_cycle",
					"Cannot drop a node onto its own descendant");
				return;
			}
		}

		if (const UI::UiNode* parent = m_Document.FindNode(newParentId))
		{
			const bool alreadyChild = std::any_of(parent->Children.begin(), parent->Children.end(),
				[this](const UI::UiNode& child) { return child.Id == m_SelectedId; });
			if (alreadyChild)
				return;
		}

		UI::UiNode copy;
		{
			const UI::UiNode* dragged = m_Document.FindNode(m_SelectedId);
			if (dragged == nullptr)
				return;
			copy = *dragged;
		}

		const UI::UiDocument before = m_Document;
		NodeLocation location;
		if (LocateNode(m_Document.Nodes, m_SelectedId, std::string(), location) && location.List != nullptr)
			location.List->erase(location.List->begin() + static_cast<std::ptrdiff_t>(location.Index));
		UI::UiNode* target = FindNodeMutable(m_Document.Nodes, newParentId);
		if (target == nullptr)
		{
			m_Document = before;
			return;
		}
		target->Children.push_back(std::move(copy));
		m_ScreenDirty = true;
		m_Dirty = true;
		PushDocumentUndo(Wui::Tr("panel.ui_designer.reparent", "Reparent"), before);
		m_Status = Wui::Tr("panel.ui_designer.reparented", "Moved under ") + newParentId;
	}

	bool UiDesignerPanel::CanMoveSelected(int direction) const
	{
		if (m_SelectedId.empty()) return false;
		std::function<bool(const std::vector<UI::UiNode>&)> movable = [&](const auto& siblings)
		{
			for (size_t i = 0; i < siblings.size(); ++i)
			{
				if (!IsSelected(siblings[i].Id))
				{
					if (movable(siblings[i].Children)) return true;
					continue;
				}
				if (direction < 0 && i > 0 && !IsSelected(siblings[i - 1].Id)) return true;
				if (direction > 0 && i + 1 < siblings.size() && !IsSelected(siblings[i + 1].Id)) return true;
			}
			return false;
		};
		return movable(m_Document.Nodes);
	}

	bool UiDesignerPanel::CanIndentSelected() const
	{
		std::size_t index = 0;
		std::size_t count = 0;
		if (m_SelectedId.empty() || !LocateSiblingIndex(m_Document.Nodes, m_SelectedId, &index, &count))
			return false;
		return index > 0;
	}

	bool UiDesignerPanel::CanOutdentSelected() const
	{
		if (m_SelectedId.empty() || !m_HasDocument)
			return false;
		std::size_t rootIndex = 0;
		if (LocateRootIndex(m_Document.Nodes, m_SelectedId, &rootIndex))
			return false;
		return m_Document.FindNode(m_SelectedId) != nullptr;
	}

	void UiDesignerPanel::IndentSelectedNode()
	{
		if (!CanIndentSelected())
		{
			m_Status = Wui::Tr("panel.ui_designer.indent_blocked",
				"Indent needs a previous sibling to become the new parent");
			return;
		}
		std::vector<UI::UiNode>* list = nullptr;
		NodeLocation location;
		if (!LocateNode(m_Document.Nodes, m_SelectedId, std::string(), location)
			|| location.List == nullptr || location.Index == 0)
			return;
		list = location.List;
		const std::size_t index = location.Index;
		const std::string newParent = (*list)[index - 1].Id;
		ReparentSelected(newParent);
	}

	void UiDesignerPanel::OutdentSelectedNode()
	{
		if (!CanOutdentSelected())
		{
			m_Status = Wui::Tr("panel.ui_designer.outdent_blocked",
				"Outdent needs a parent node (root nodes cannot be outdented)");
			return;
		}
		UI::UiNode* parent = nullptr;
		std::function<void(std::vector<UI::UiNode>&)> findParent = [&](std::vector<UI::UiNode>& nodes)
		{
			for (UI::UiNode& node : nodes)
			{
				if (parent != nullptr)
					return;
				const bool isParent = std::any_of(node.Children.begin(), node.Children.end(),
					[this](const UI::UiNode& child) { return child.Id == m_SelectedId; });
				if (isParent)
				{
					parent = &node;
					return;
				}
				findParent(node.Children);
			}
		};
		findParent(m_Document.Nodes);
		if (parent == nullptr)
			return;
		const std::string parentId = parent->Id;

		std::vector<UI::UiNode>* grandList = &m_Document.Nodes;
		std::size_t parentIndex = 0;
		{
			NodeLocation parentLocation;
			if (LocateNode(m_Document.Nodes, parentId, std::string(), parentLocation)
				&& parentLocation.List != nullptr)
			{
				grandList = parentLocation.List;
				parentIndex = parentLocation.Index;
			}
		}

		const UI::UiDocument before = m_Document;
		UI::UiNode moved;
		{
			const UI::UiNode* source = m_Document.FindNode(m_SelectedId);
			if (source == nullptr)
				return;
			moved = *source;
		}
		NodeLocation location;
		if (!LocateNode(m_Document.Nodes, m_SelectedId, std::string(), location)
			|| location.List == nullptr)
			return;
		location.List->erase(location.List->begin() + static_cast<std::ptrdiff_t>(location.Index));
		grandList->insert(grandList->begin() + static_cast<std::ptrdiff_t>(parentIndex + 1),
			std::move(moved));
		m_ScreenDirty = true;
		m_Dirty = true;
		PushDocumentUndo(Wui::Tr("panel.ui_designer.outdent", "Outdent"), before);
		m_Status = Wui::Tr("panel.ui_designer.outdented", "Outdented (moved up one level)");
	}

	void UiDesignerPanel::MoveSelectedNode(int direction)
	{
		if (!CanMoveSelected(direction)) return;
		CommitNodeEdit();
		const UI::UiDocument before = m_Document;
		std::function<void(std::vector<UI::UiNode>&)> reorder = [&](auto& siblings)
		{
			for (auto& child : siblings)
				if (!IsSelected(child.Id)) reorder(child.Children);
			// Walk in the movement direction so selected runs keep their order.
			for (size_t step = 1; step < siblings.size(); ++step)
			{
				const size_t i = direction < 0 ? step : siblings.size() - step - 1;
				const size_t j = direction < 0 ? i - 1 : i + 1;
				if (IsSelected(siblings[i].Id) && !IsSelected(siblings[j].Id))
					std::swap(siblings[i], siblings[j]);
			}
		};
		reorder(m_Document.Nodes);
		m_ScreenDirty = true;
		m_Dirty = true;
		PushDocumentUndo(direction < 0
			? Wui::Tr("panel.ui_designer.move_up", "Move Up")
			: Wui::Tr("panel.ui_designer.move_down", "Move Down"), before);
		m_Status = direction < 0
			? Wui::Tr("panel.ui_designer.moved_up", "Moved node up (earlier in draw order)")
			: Wui::Tr("panel.ui_designer.moved_down", "Moved node down (later in draw order)");
	}

// ----------------------------------------------------------------------------

	void UiDesignerPanel::ScanRecentDocuments()
	{
		m_RecentScanned = true;
		m_RecentDocuments.clear();
		m_RecentScroll = 0.0f;

		std::error_code error;
		std::filesystem::path root = ContentRoot();
		if (root.empty())
		{
			root = std::filesystem::current_path(error);
			error.clear();
		}
		if (root.empty())
			return;

		//
		const std::filesystem::path uiDirectory = root / "ui";
		const std::filesystem::path scanRoot =
			std::filesystem::is_directory(uiDirectory, error) && !error ? uiDirectory : root;

		constexpr std::size_t kRecentLimit = 50;
		constexpr std::size_t kCollectLimit = 200;
		constexpr std::size_t kVisitLimit = 20000;

		std::vector<std::filesystem::path> found;
		std::size_t visited = 0;
		std::filesystem::recursive_directory_iterator iterator(scanRoot,
			std::filesystem::directory_options::skip_permission_denied, error);
		const std::filesystem::recursive_directory_iterator finish;
		while (iterator != finish && visited < kVisitLimit && found.size() < kCollectLimit)
		{
			++visited;
			std::error_code fileError;
			if (iterator->is_regular_file(fileError) && !fileError)
			{
				std::string extension = iterator->path().extension().string();
				std::transform(extension.begin(), extension.end(), extension.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (extension == UI::kUiDocumentExtension || UiDocumentSession::IsLuau(iterator->path()))
					found.push_back(iterator->path());
			}
			iterator.increment(error);
			if (error)
				break;
		}

		std::sort(found.begin(), found.end());
		if (found.size() > kRecentLimit)
			found.resize(kRecentLimit);

		for (const std::filesystem::path& absolute : found)
		{
			std::error_code relativeError;
			const std::filesystem::path relative = std::filesystem::relative(absolute, root, relativeError);
			RecentDocument entry;
			entry.Path = absolute;
			entry.RelativePath = (relativeError ? absolute.filename() : relative).generic_string();
			m_RecentDocuments.push_back(std::move(entry));
		}
	}

	void UiDesignerPanel::RenderDocumentBrowser(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		if (!m_RecentScanned)
			ScanRecentDocuments();
		else if (ctx.Frame() >= m_RecentScanFrame + 120)
		{
			m_RecentScanFrame = ctx.Frame();
			ScanRecentDocuments();
		}

		const bool hasFiles = !m_RecentDocuments.empty();
		const std::string title = Wui::Tr("panel.ui_designer.no_document", "No UI document open");
		const std::string hint = hasFiles
			? Wui::Tr("panel.ui_designer.no_document_hint_browse",
				"Choose a .wui or .ui.luau layout below, or press New.")
			: Wui::Tr("panel.ui_designer.no_document_hint_none",
				"No UI layouts found. Press New to create one.");

		const float headerHeight = std::min(std::max(96.0f, rect.H * 0.38f), rect.H);
		Wui::EmptyState(ctx, Wui::WuiRect { rect.X, rect.Y, rect.W, headerHeight }, std::string(),
			title, hint, std::string(), 0, theme);

		if (!hasFiles)
			return;

		const Wui::WuiRect listRect { rect.X + 10.0f, rect.Y + headerHeight + 4.0f,
			std::max(0.0f, rect.W - 20.0f), std::max(0.0f, rect.H - headerHeight - 14.0f) };
		if (!(listRect.H > 8.0f) || !(listRect.W > 40.0f))
			return;

		constexpr float rowHeight = 24.0f;
		constexpr float rowGap = 2.0f;
		const float contentHeight = static_cast<float>(m_RecentDocuments.size()) * (rowHeight + rowGap);
		Wui::BeginScrollArea(ctx, listRect, contentHeight, m_RecentScroll, theme,
			Wui::HashId("ui_designer.recent.scroll"));
		float rowY = listRect.Y - m_RecentScroll;
		for (std::size_t index = 0; index < m_RecentDocuments.size(); ++index)
		{
			const RecentDocument& entry = m_RecentDocuments[index];
			const Wui::WuiRect row { listRect.X, rowY, listRect.W, rowHeight };
			const Wui::WuiId id = Wui::HashId(("ui_designer.recent." + std::to_string(index)).c_str());
			const std::string label = Wui::Tr("panel.ui_designer.open", "Open") + " " + entry.RelativePath;
			if (Wui::ActionButton(ctx, id, row, label, theme, true,
				Wui::Tr("panel.ui_designer.recent.tip", "Open this UI layout")))
			{
				host.OpenAsset(entry.RelativePath);
			}
			rowY += rowHeight + rowGap;
		}
		Wui::EndScrollArea(ctx);
	}

	bool UiDesignerPanel::CreateNewDocument(PanelHost& host, bool menu, bool luau)
	{
		std::error_code ec;
		if (ContentRoot().empty())
		{
			m_Status = Wui::Tr("panel.ui_designer.new_no_root", "Cannot resolve the project content directory");
			return false;
		}
		const std::string extension = luau ? ".ui.luau" : ".wui";
		const auto root = ContentRoot() / "ui";
		const std::string stem = menu ? "menu" : "hud";
		auto path = root / (stem + extension);
		for (int i = 1; i < 10000 && std::filesystem::exists(path, ec); ++i)
			path = root / (stem + "-" + std::to_string(i) + extension);
		std::string error;
		auto created = UiDocumentSession::Create(path, UiDocumentSession::Starter(menu), &error);
		if (!created)
		{
			const auto pending = UiDocumentSession::Find(path);
			if (pending && pending->LastSaveState() == UiDocumentSession::SaveState::AwaitingVerification)
				host.OpenAsset(path.lexically_relative(ContentRoot()).generic_u8string());
			m_Status = Wui::Tr("panel.ui_designer.save_failed", "Save failed: ") + error;
			return false;
		}
		m_RecentScanned = false;
		m_ChoosingTemplate = false;
		host.OpenAsset(path.lexically_relative(ContentRoot()).generic_u8string());
		return true;
	}

	bool UiDesignerPanel::AddNode(const std::string& type)
	{
		if (type.empty())
			return false;
		if (!m_HasDocument)
		{
			m_Status = Wui::Tr("panel.ui_designer.need_document",
				"Open or create a document first (New)");
			return false;
		}
		const UI::UiNodeTypeDesc* typeDesc = UI::UiNodeRegistry::Find(type);
		if (typeDesc == nullptr)
		{
			m_Status = Wui::Tr("panel.ui_designer.unknown_type", "Unknown node type: ") + type;
			return false;
		}
		CommitNodeEdit();

		//
		std::vector<UI::UiNode>* targetList = &m_Document.Nodes;
		std::string parentPath;
		std::string parentId;
		std::size_t insertIndex = m_Document.Nodes.size();
		if (!m_SelectedId.empty())
		{
			if (UI::UiNode* parent = FindNodeMutable(m_Document.Nodes, m_SelectedId))
			{
				const Wui::WuiComponentDesc* component = UI::UiNodeRegistry::Component(parent->Type);
				const bool isContainer = component != nullptr && component->Category == "Containers";
				if (isContainer)
				{
					targetList = &parent->Children;
					parentPath = FindNodePath(m_Document, m_SelectedId);
					parentId = parent->Id;
					insertIndex = targetList->size();
				}
				else
				{
					NodeLocation location;
					if (LocateNode(m_Document.Nodes, m_SelectedId, std::string(), location)
						&& location.List != nullptr)
					{
						targetList = location.List;
						insertIndex = location.Index + 1;
						const std::string leafPath = FindNodePath(m_Document, m_SelectedId);
						const std::size_t lastDot = leafPath.rfind('.');
						if (lastDot != std::string::npos)
						{
							parentId = leafPath.substr(lastDot + 1);
							parentPath = leafPath.substr(0, lastDot);
						}
					}
				}
			}
		}

		const UI::UiDocument before = m_Document;
		std::set<std::string> reserved;
		UI::UiNode node;
		node.Type = type;
		node.Id = MakeUniqueNodeId(m_Document, reserved, parentPath, type, targetList->size());
		node.IdWasGenerated = false;
		node.Anchor.Min = glm::vec2 { 0.0f, 0.0f };
		node.Anchor.Max = glm::vec2 { 0.0f, 0.0f };
		node.Anchor.Pivot = glm::vec2 { 0.0f, 0.0f };
		const glm::vec2 preferred = typeDesc->DefaultSize;
		const glm::vec2 size {
			preferred.x > 0.0f ? preferred.x : 240.0f,
			preferred.y > 0.0f ? preferred.y : 48.0f };
		glm::vec2 offset { 24.0f, 24.0f };
		if (!parentId.empty())
		{
			const Wui::WuiRect parentRect = m_Screen.RectOf(parentId);
			if (parentRect.W > 0.0f && parentRect.H > 0.0f)
			{
				offset.x = std::clamp(offset.x, 0.0f, std::max(0.0f, parentRect.W - size.x));
				offset.y = std::clamp(offset.y, 0.0f, std::max(0.0f, parentRect.H - size.y));
			}
		}
		node.Anchor.Offset = offset;
		node.Anchor.Size = size;
		const std::string newId = node.Id;
		insertIndex = std::min(insertIndex, targetList->size());
		targetList->insert(targetList->begin() + static_cast<std::ptrdiff_t>(insertIndex), std::move(node));

		m_SelectedId = newId;
		m_BufferNodeId.clear();
		m_ScreenDirty = true;
		m_Dirty = true;
		PushDocumentUndo(Wui::Tr("panel.ui_designer.add_node", "Add Node"), before);
		m_Status = Wui::Tr("panel.ui_designer.added", "Added ") + newId;
		return true;
	}

	void UiDesignerPanel::DeleteSelectedNode()
	{
		if (!CanDeleteSelected())
		{
			m_Status = Wui::Tr("panel.ui_designer.delete_blocked",
				"Select a node first; the last root node cannot be deleted");
			return;
		}
		CommitNodeEdit();

		const std::vector<std::string> victims = EffectiveSelection();
		if (victims.empty())
			return;
		const UI::UiDocument before = m_Document;
		std::size_t removed = 0;
		for (const std::string& id : victims)
		{
			NodeLocation location;
			if (!LocateNode(m_Document.Nodes, id, std::string(), location) || location.List == nullptr)
				continue;
			if (location.List == &m_Document.Nodes && m_Document.Nodes.size() <= 1)
				continue;
			location.List->erase(location.List->begin() + static_cast<std::ptrdiff_t>(location.Index));
			++removed;
		}
		CancelDrag();
		CancelNodeEdit();
		ClearSelection();
		m_ScreenDirty = true;
		m_Dirty = true;
		PushDocumentUndo(Wui::Tr("panel.ui_designer.delete_node", "Delete Node"), before);
		m_Status = Wui::Tr("panel.ui_designer.deleted", "Deleted ") +
			(removed == 1 ? victims.front() : (std::to_string(removed) + " nodes"));
	}

	void UiDesignerPanel::DrawAlignmentGuides(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
		const Wui::WuiRect& box)
	{
		const UI::UiNodeInstance* selected = m_Screen.Find(m_SelectedId);
		if (selected == nullptr)
			return;
		Wui::WuiRect reference = m_Viewport.ContentRect;
		if (selected->Parent >= 0 && selected->Parent < static_cast<int>(m_Screen.Nodes().size()))
			reference = m_Screen.Nodes()[static_cast<std::size_t>(selected->Parent)].Rect;

		constexpr float kTolerance = 1.0f;
		const float boxXs[3] = { box.X, box.X + box.W * 0.5f, box.X + box.W };
		const float boxYs[3] = { box.Y, box.Y + box.H * 0.5f, box.Y + box.H };
		const float refXs[3] = { reference.X, reference.X + reference.W * 0.5f, reference.X + reference.W };
		const float refYs[3] = { reference.Y, reference.Y + reference.H * 0.5f, reference.Y + reference.H };

		for (const float bx : boxXs)
		{
			for (const float rx : refXs)
			{
				if (std::abs(bx - rx) <= kTolerance)
				{
					Wui::LineSegment(ctx, glm::vec2 { rx, reference.Y }, glm::vec2 { rx, reference.Y + reference.H },
						theme.Accent, 1.0f);
					break;
				}
			}
		}
		for (const float by : boxYs)
		{
			for (const float ry : refYs)
			{
				if (std::abs(by - ry) <= kTolerance)
				{
					Wui::LineSegment(ctx, glm::vec2 { reference.X, ry }, glm::vec2 { reference.X + reference.W, ry },
						theme.Accent, 1.0f);
					break;
				}
			}
		}
	}

	void UiDesignerPanel::DuplicateSelectedNode()
	{
		if (!CanDuplicateSelected())
		{
			m_Status = Wui::Tr("panel.ui_designer.duplicate_blocked", "Select a node first");
			return;
		}
		CommitNodeEdit();

		NodeLocation location;
		if (!LocateNode(m_Document.Nodes, m_SelectedId, std::string(), location)
			|| location.List == nullptr)
			return;
		const UI::UiDocument before = m_Document;

		UI::UiNode copy = (*location.List)[location.Index];
		std::set<std::string> reserved;
		UI::UiNodeRemap remap;
		RegenerateSubtreeIds(m_Document, reserved, copy, location.ParentPath, location.Index + 1, remap);
		if (!remap.Rewrite(copy, &m_Status)) return;
		const std::string copyId = copy.Id;
		location.List->insert(
			location.List->begin() + static_cast<std::ptrdiff_t>(location.Index + 1), std::move(copy));

		m_SelectedId = copyId;
		m_BufferNodeId.clear();
		m_ScreenDirty = true;
		m_Dirty = true;
		PushDocumentUndo(Wui::Tr("panel.ui_designer.duplicate_node", "Duplicate Node"), before);
		m_Status = Wui::Tr("panel.ui_designer.duplicated", "Duplicated to ") + copyId;
	}

	bool UiDesignerPanel::CanDeleteSelected() const
	{
		if (!CanDuplicateSelected())
			return false;
		std::size_t rootIndex = 0;
		return !(LocateRootIndex(m_Document.Nodes, m_SelectedId, &rootIndex)
			&& m_Document.Nodes.size() <= 1);
	}

	bool UiDesignerPanel::CanDuplicateSelected() const
	{
		return m_HasDocument && !m_SelectedId.empty()
			&& m_Document.FindNode(m_SelectedId) != nullptr;
	}

// ----------------------------------------------------------------------------

	bool UiDesignerPanel::SelectedNodeBox(Wui::WuiRect& out) const
	{
		if (!m_HasDocument || m_SelectedId.empty())
			return false;
		const UI::UiNodeInstance* instance = m_Screen.Find(m_SelectedId);
		if (!instance || !instance->LayoutVisible || (instance->Parent >= 0 &&
			m_Screen.Nodes()[instance->Parent].EffectiveLayout.Kind != UI::UiLayoutKind::Absolute))
			return false;
		out = NodeBoxPhysical(m_Viewport, instance->Rect);
		return true;
	}

	void UiDesignerPanel::DrawResizeHandles(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
		const Wui::WuiRect& box)
	{
		for (const HandleDef& handle : kHandles)
		{
			const Wui::WuiRect rect = HandlePhysicalRect(box, handle);
			const bool active = m_Drag == CanvasDrag::Resize && m_DragHandle == handle.Bits;
			const bool hovered = active || m_HoverHandle == handle.Bits;
			const Wui::WuiColor fill = active
				? theme.Accent : (hovered ? theme.ActiveBg : theme.PanelHeader);
			const Wui::WuiColor border = active || hovered ? theme.Accent : theme.BorderStrong;
			Wui::PanelBackground(ctx, rect, fill, 0.0f);
			Wui::HighlightOutline(ctx, rect, border, 0.0f, 1.0f);
		}
	}
}

namespace World
{
	void UiDesignerPanel::BindDocumentView(EditorViewState& view)
	{
		// UiDocumentSession owns the authoritative source, revisions, history and
		// merge base. This view's working projection is rebuilt by SyncSession and
		// changes during a gesture are committed with EditDelta against its own base.
		view.Fresh(m_Document, m_Screen, m_Viewport, m_HasDocument, m_ScreenDirty,
			m_CanvasError, m_SessionRevision, m_Status, m_Components, m_Timeline);
		view.Copy(m_SelectedId, m_SelectedIds, m_PaletteSearch, m_PaletteScroll, m_Collapsed,
			m_OutlineScroll, m_ShowDocumentInfo, m_ShowRuntime, m_DocumentMenuScroll, m_PropState,
			m_ReorderCompact, m_CanvasZoom, m_CanvasPan, m_LeftWidth, m_RightWidth, m_PropertyScroll,
			m_ShowNodeSection, m_ShowAnchorSection, m_EditCompact, m_PreviewTextScale,
			m_ShowWorldSection, m_ShowBindSection, m_ShowOnSection, m_ShowLayoutSection, m_RecentScroll);
		view.Fresh(m_OutlineDragActive, m_OutlineDragId, m_OutlineDragStart, m_BufferNodeId,
			m_OutlineIds, m_OutlineRenameActive, m_OutlineRenameNodeId, m_OutlineRenameBuffer,
			m_OutlineRenameFocusPending, m_IdRowNodeId, m_IdRowBuffer, m_OutlineRenameHadFocus,
			m_OutlineRenameFocusTries, m_Choices, m_ConflictScroll, m_ReviewConflicts,
			m_ConfirmUpgrade, m_RequestUpgrade, m_ConversionPath, m_ChoosingTemplate);
		view.Fresh(m_GamePreviewState, m_GameMotion, m_Simulation, m_SimulationTab,
			m_LastPreviewTime, m_DeviceBox, m_PreviewPixels, m_GameDiagnostics, m_GameSampleText,
			m_GameSampleId, m_GameSampleActive, m_ArtJob, m_ArtMessage);
		view.Copy(m_DeviceDpi, m_ShowSafeArea, m_ShowClickAreas, m_ShowOverflow, m_PreviewReducedMotion,
			m_GameDeviceOpen, m_GameThemeOpen, m_GameMotionOpen, m_GameSkinOpen, m_GameSliceOpen,
			m_GameLayoutOpen, m_GameSampleValue, m_ShowImages);
		view.Fresh(m_TextFocusLatched, m_PendingEditValid, m_PendingEditNodeId, m_PendingEditName,
			m_PendingEditBefore, m_PendingEditBatch, m_PendingEditBeforeDoc, m_FrameNodeBefore, m_RowBufferGen,
			m_Drag, m_DragHandle, m_HoverHandle, m_DragNodeId, m_DragStartDesign, m_DragStartOffset,
			m_DragStartSize, m_CanvasPanning, m_CanvasPanStart, m_CanvasPanMouse, m_DragBefore,
			m_DragBeforeValid, m_ActualPropertyContentHeight, m_ResponsiveOwner, m_Dirty,
			m_PendingSave, m_PendingNumbers, m_FieldDrafts, m_SaveWarningRevision);
	}
}
