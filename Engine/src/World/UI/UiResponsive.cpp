#include "wldpch.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextLayout.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <sstream>
#include <unordered_set>

namespace World::UI
{
	namespace
	{
		using Rect = Wui::WuiRect;
		constexpr float Unbounded = 1.0e7f;

		std::string Key(std::string_view name, bool compact)
		{
			return (compact ? "responsive.compact." : "responsive.") + std::string(name);
		}

		std::string Number(float value)
		{
			std::ostringstream out;
			out.precision(std::numeric_limits<float>::max_digits10);
			out << value;
			return out.str();
		}

		float Parse(const std::string& value, float fallback)
		{
			char* end = nullptr;
			const float n = std::strtof(value.c_str(), &end);
			return end != value.c_str() && !*end && std::isfinite(n) ? n : fallback;
		}

		float Value(const UiNode& node, std::string_view field, bool compact, float fallback = 0)
		{
			return Parse(UiResponsiveValue(node, field, compact), fallback);
		}

		bool Flag(const UiNode& node, std::string_view field, bool compact)
		{
			return IsUiPropertyTruthy(UiResponsiveValue(node, field, compact));
		}

		std::string ChildField(const UiNode& node, const char* field)
		{
			return std::string(field) + "." + (node.NodeKey.empty() ? node.Id : node.NodeKey);
		}

		const char* const Insets[] = { "left", "top", "right", "bottom" };
		bool Failure(std::string* error, std::string message)
		{
			if (error) *error = std::move(message);
			return false;
		}

		std::string Localize(std::string text)
		{
			if (text.empty() || text.front() != '@') return text;
			const auto bar = text.find('|');
			const auto key = text.substr(1, bar == std::string::npos ? bar : bar - 1);
			return Wui::Tr(key, bar == std::string::npos ? key : text.substr(bar + 1));
		}

		Rect Inset(Rect rect, float margin)
		{
			const float dx = std::min(margin, rect.W * 0.5f), dy = std::min(margin, rect.H * 0.5f);
			return { rect.X + dx, rect.Y + dy, rect.W - 2 * dx, rect.H - 2 * dy };
		}

		float Align(std::string_view align)
		{
			return align == "End" ? 1.0f : (align == "Center" ? 0.5f : 0.0f);
		}

		struct Axis
		{
			float Min = 0, Max = Unbounded, Basis = 0, Grow = 0, Shrink = 0;
		};

		// Freeze items at their bounds and distribute the remaining signed
		// difference again. Fixed items do not shrink unless explicitly enabled.
		void Distribute(std::vector<Axis>& items, float span)
		{
			for (auto& item : items) item.Basis = std::clamp(item.Basis, item.Min, item.Max);
			for (size_t pass = 0; pass <= items.size(); ++pass)
			{
				float remaining = span;
				for (const auto& item : items) remaining -= item.Basis;
				if (std::abs(remaining) <= 0.0001f) break;
				const auto weight = [&](const Axis& item)
				{
					if (remaining > 0) return item.Basis < item.Max ? item.Grow : 0.0f;
					return item.Basis > item.Min ? item.Shrink * item.Basis : 0.0f;
				};
				float total = 0;
				for (const auto& item : items) total += weight(item);
				if (total <= 0) break;
				bool clamped = false;
				for (auto& item : items)
				{
					const float requested = item.Basis + remaining * weight(item) / total;
					item.Basis = std::clamp(requested, item.Min, item.Max);
					clamped |= requested != item.Basis;
				}
				if (!clamped) break;
			}
		}
	}

	bool IsUiResponsiveMetadata(std::string_view name)
	{
		return name.substr(0, 11) == "responsive.";
	}

	bool HasUiResponsiveRules(const UiDocument& page)
	{
		if (page.Design.ScaleMode == UiScaleMode::Responsive) return true;
		bool found = false;
		page.ForEachNode([&](const UiNode& node, const std::string&)
		{
			for (const auto& prop : node.Props) found |= IsUiResponsiveMetadata(prop.Name);
		});
		return found;
	}

	bool ValidateUiResponsiveRules(const UiDocument& page, std::string* error)
	{
		if (!HasUiResponsiveRules(page)) return true;
		static const std::unordered_set<std::string> numbers {
			"breakpoint", "gap", "columns", "left", "top", "right", "bottom", "margin", "grow", "shrink",
			"minWidth", "maxWidth", "minHeight", "maxHeight", "fixedWidth", "fixedHeight", "percentWidth",
			"percentHeight", "referenceWidth", "referenceHeight", "minScale", "maxScale", "cellAspect", "minCellWidth"
		};
		std::string diagnostic;
		page.ForEachNode([&](const UiNode& node, const std::string&)
		{
			if (!diagnostic.empty()) return;
			const auto reject = [&](const std::string& field) {
				diagnostic = node.Id + ": invalid layout constraint " + field;
			};
			std::unordered_set<std::string> seen;
			for (const auto& prop : node.Props)
			{
				if (!IsUiResponsiveMetadata(prop.Name)) continue;
				if (!seen.emplace(prop.Name).second) { reject(prop.Name); return; }
				const auto key = prop.Name.substr(prop.Name.rfind("responsive.compact.", 0) == 0 ? 19 : 11);
				if (numbers.count(key) || key.rfind("order.", 0) == 0)
				{
					const float v = Parse(prop.Value, -1);
					if (v < 0 || v > Unbounded || ((key == "breakpoint" || key == "referenceWidth" ||
						key == "referenceHeight" || key == "minScale" || key == "maxScale") && v <= 0)
						|| (key == "columns" && (v < 1 || v > 1024 || std::floor(v) != v))
						|| ((key == "percentWidth" || key == "percentHeight") && v > 100))
					{ reject(prop.Name); return; }
				}
				if (key == "kind")
				{
					UiLayoutKind parsed;
					if (!ParseUiLayoutKind(prop.Value, parsed)) { reject(prop.Name); return; }
				}
			}
			for (const std::string axis : { "Width", "Height", "Scale" })
				if (Value(node, "min" + axis, false) > Value(node, "max" + axis, false, Unbounded))
				{ reject("min" + axis + " > max" + axis); return; }
		});
		return diagnostic.empty() || Failure(error, diagnostic);
	}

	UiViewport ComputeUiViewport(const UiDocument& page, const UiSurface& surface)
	{
		auto settings = surface;
		if (!page.Nodes.empty() && page.Design.ScaleMode == UiScaleMode::Responsive)
		{
			const auto& root = page.Nodes.front();
			settings.MinScale = Value(root, "minScale", false, settings.MinScale);
			settings.MaxScale = Value(root, "maxScale", false, settings.MaxScale);
		}
		return ComputeUiViewport(page.Design, page.SafeArea, settings);
	}

	std::string UiResponsiveValue(const UiNode& node, std::string_view field, bool compact, std::string_view fallback)
	{
		if (compact)
			if (const auto* prop = node.FindProp(Key(field, true))) return prop->Value;
		const auto& layout = node.Layout;
		if (field == "kind") return UiLayoutKindName(layout.Kind);
		if (field == "columns") return std::to_string(layout.Columns);
		if (field == "gap") return Number(layout.Gap);
		if (field == "rowMajor") return layout.RowMajor ? "true" : "false";
		if (field == "autoSize") return layout.AutoSize ? "true" : "false";
		for (size_t i = 0; i < 4; ++i) if (field == Insets[i]) return Number(layout.Padding[i]);
		if (const auto* prop = node.FindProp(Key(field, false))) return prop->Value;
		return std::string(fallback);
	}

	void SetUiResponsiveValue(UiNode& node, std::string_view field, bool compact, const std::string& value)
	{
		if (!compact)
		{
			auto& layout = node.Layout;
			if (field == "kind") { ParseUiLayoutKind(value, layout.Kind); return; }
			if (field == "columns") { layout.Columns = int(std::clamp(Parse(value, 1), 1.0f, 1024.0f)); return; }
			if (field == "gap") { layout.Gap = std::max(0.0f, Parse(value, layout.Gap)); return; }
			if (field == "rowMajor") { layout.RowMajor = IsUiPropertyTruthy(value); return; }
			if (field == "autoSize") { layout.AutoSize = IsUiPropertyTruthy(value); return; }
			for (size_t i = 0; i < 4; ++i)
				if (field == Insets[i]) { layout.Padding[i] = std::max(0.0f, Parse(value, layout.Padding[i])); return; }
		}
		const auto key = Key(field, compact);
		for (auto& prop : node.Props)
			if (prop.Name == key) { prop.Value = value; return; }
		node.Props.push_back({ key, value });
	}

	bool ResetUiResponsiveValue(UiNode& node, std::string_view field, bool compact)
	{
		const auto key = Key(field, compact);
		const auto size = node.Props.size();
		node.Props.erase(std::remove_if(node.Props.begin(), node.Props.end(),
			[&](const UiProp& p) { return p.Name == key; }), node.Props.end());
		return size != node.Props.size();
	}

	UiLayoutSpec UiResponsiveLayout(const UiNode& node, bool compact)
	{
		auto layout = node.Layout;
		if (!compact) return layout;
		ParseUiLayoutKind(UiResponsiveValue(node, "kind", true), layout.Kind);
		layout.Gap = std::max(0.0f, Value(node, "gap", true, layout.Gap));
		layout.Columns = int(std::clamp(Value(node, "columns", true, float(layout.Columns)), 1.0f, 1024.0f));
		layout.AutoSize = Flag(node, "autoSize", true);
		layout.RowMajor = Flag(node, "rowMajor", true);
		for (size_t i = 0; i < 4; ++i)
			layout.Padding[i] = std::max(0.0f, Value(node, Insets[i], true, layout.Padding[i]));
		return layout;
	}

	bool MoveUiResponsiveItem(UiNode& parent, std::string_view movingId, std::string_view beforeId,
		bool compact, std::string* error)
	{
		if (IsUiComponentInstance(parent) || movingId.empty() || beforeId == movingId)
			return Failure(error, "Select two distinct children of an editable container");
		std::vector<const UiNode*> children;
		const UiNode* moving = nullptr;
		for (const auto& child : parent.Children)
		{
			if (child.NodeKey.empty()) return Failure(error, "Upgrade to stable node identities before reordering");
			if (child.Id == movingId) moving = &child;
			else children.push_back(&child);
		}
		if (!moving) return Failure(error, "The dragged item is no longer a child of this container");
		std::stable_sort(children.begin(), children.end(), [&](const UiNode* a, const UiNode* b)
		{
			return Value(parent, ChildField(*a, "order"), compact, float(a - parent.Children.data())) <
				Value(parent, ChildField(*b, "order"), compact, float(b - parent.Children.data()));
		});
		const auto before = std::find_if(children.begin(), children.end(),
			[&](const UiNode* n) { return n->Id == beforeId; });
		if (!beforeId.empty() && before == children.end()) return Failure(error, "The insertion target was removed");
		children.insert(before, moving);
		for (size_t i = 0; i < children.size(); ++i)
			SetUiResponsiveValue(parent, ChildField(*children[i], "order"), compact, std::to_string(i));
		return true;
	}

	bool WrapUiResponsiveItems(UiDocument& page, const std::vector<std::string>& selected,
		const UiScreen& screen, UiLayoutKind kind, std::string& groupId, std::string* error)
	{
		std::unordered_set<std::string> wanted(selected.begin(), selected.end());
		if (wanted.empty()) return Failure(error, "Select sibling controls to group");
		const auto* first = screen.Find(selected.front());
		if (!first) return Failure(error, "Selection has no current layout");
		const auto* parent = first->Parent < 0 ? nullptr : &screen.Nodes().at(first->Parent);
		std::vector<UiNode>* siblings = parent ? nullptr : &page.Nodes;
		if (parent)
			page.ForEachNode([&](UiNode& node, const std::string&) {
				if (node.Id == parent->Id && !IsUiComponentInstance(node)) siblings = &node.Children;
			});
		if (!siblings) return Failure(error, "Edit private layout in the source component");
		UiNode group;
		group.NodeKey = NewUiKey();
		group.Id = "group_" + group.NodeKey.substr(0, 12);
		group.Type = "Panel";
		group.Layout.Kind = kind;
		group.Props = { { "bg", "#00000000" }, { "border", "#00000000" }, { "skin", "" },
			{ "bevel", "0" }, { "shadowSize", "0" } };
		size_t at = siblings->size();
		float x = Unbounded, y = Unbounded, right = -Unbounded, bottom = -Unbounded;
		for (size_t i = 0; i < siblings->size(); ++i)
		{
			const auto& child = (*siblings)[i];
			if (!wanted.count(child.Id)) continue;
			const auto* live = screen.Find(child.Id);
			if (!live || !live->LayoutVisible || child.World.Enabled || child.FindProp("componentFill"))
				return Failure(error, "A hidden item, world anchor or linked slot cannot be moved into a group");
			at = std::min(at, i);
			const auto box = live->Rect;
			x = std::min(x, box.X); y = std::min(y, box.Y);
			right = std::max(right, box.X + box.W); bottom = std::max(bottom, box.Y + box.H);
			auto item = child;
			item.Anchor = {};
			group.Children.push_back(std::move(item));
		}
		if (group.Children.size() != wanted.size()) return Failure(error, "Select controls under the same parent");
		const auto reference = parent ? parent->Rect : screen.Viewport().ContentRect;
		const float scale = parent ? parent->LocalScale : 1;
		if (!parent || parent->EffectiveLayout.Kind == UiLayoutKind::Absolute)
		{
			group.Anchor.Pivot = { 0, 0 };
			group.Anchor.Offset = glm::vec2(x - reference.X, y - reference.Y) / scale;
			group.Anchor.Size = glm::vec2(right - x, bottom - y) / scale;
		}
		siblings->erase(std::remove_if(siblings->begin(), siblings->end(),
			[&](const UiNode& n) { return wanted.count(n.Id) != 0; }), siblings->end());
		groupId = group.Id;
		siblings->insert(siblings->begin() + at, std::move(group));
		return true;
	}

	class UiResponsiveSolver
	{
		UiScreen& Screen;
		const UiViewport& View;
		std::vector<UiNodeInstance>& Nodes;
		std::vector<uint64_t> Signature;

		template<class T> static void Add(uint64_t& h, const T& v)
		{
			h ^= std::hash<T>{}(v) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
		}

		static bool Same(const Rect& a, const Rect& b)
		{
			return a.X == b.X && a.Y == b.Y && a.W == b.W && a.H == b.H;
		}

		std::string Property(const UiNode& node, const char* key) const
		{
			const auto* p = node.FindProp(key);
			if (!p) return {};
			if (!IsUiTokenRef(p->Value)) return p->Value;
			return ResolveUiToken(Screen.m_Document, key, p->Value).Value;
		}

		void ComputeSignatures()
		{
			uint64_t environment = 0;
			Add(environment, View.LayoutScale);
			Add(environment, View.TextScale);
			Add(environment, Wui::GetLanguage());
			Add(environment, Wui::TextLayout::Revision());
			for (size_t i = Nodes.size(); i-- > 0;)
			{
				const auto& node = Nodes[i];
				uint64_t hash = environment;
				// Bindings and motion can update the private working copy in place.
				const auto& anchor = node.Source->Anchor;
				for (const auto pair : { anchor.Min, anchor.Max, anchor.Offset, anchor.Size, anchor.Pivot })
				{ Add(hash, pair.x); Add(hash, pair.y); }
				Add(hash, anchor.RelativeToSafeArea);
				if (anchor.RelativeToSafeArea)
					for (const auto n : { View.ContentRect.X, View.ContentRect.Y, View.ContentRect.W, View.ContentRect.H })
						Add(hash, n);
				const auto& layout = node.Source->Layout;
				Add(hash, int(layout.Kind)); Add(hash, layout.Columns); Add(hash, layout.Gap);
				Add(hash, layout.RowMajor); Add(hash, layout.AutoSize);
				for (const auto n : layout.Padding) Add(hash, n);
				for (const auto& prop : node.Source->Props)
				{
					const auto& key = prop.Name;
					if (key != "text" && key != "label" && key != "fontSize" && key != "bold" && key != "wrap"
						&& key != "lineHeight" && key != "placeholder" && key != "padding" && key != "grow"
						&& key != "basis" && key != "boxSize" && key != "rowCount" && key != "rowHeight"
						&& !(node.Type == "TextField" && key == "value") && !IsUiResponsiveMetadata(key)) continue;
					Add(hash, key);
					// Mixing a temporary and an lvalue in ?: would copy even
					// ordinary text into a new string on every cache check.
					if (!prop.Value.empty() && prop.Value.front() == '@')
						Add(hash, Localize(prop.Value));
					else
						Add(hash, prop.Value);
				}
				for (const int child : node.Children) Add(hash, Signature[child]);
				Signature[i] = hash;
			}
		}

		// Measure in the local design coordinates of the parent. Use the
		// device font scale, never the projected size of the editor canvas.
		glm::vec2 Measure(int index, float width, float scale, bool publish = false)
		{
			auto& instance = Nodes[index];
			const auto& node = *instance.Source;
			auto& cache = Screen.m_ResponsiveCache[index];
			if (!publish && cache.MeasureSignature == Signature[index] && cache.LastWidth == width && cache.LastScale == scale)
				return cache.Intrinsic;
			const auto number = [&](const char* key, float fallback) { return Parse(Property(node, key), fallback); };
			const float font = std::max(1.0f, number("fontSize", 15) * View.TextScale);
			const float pixels = std::max(0.001f, View.LayoutScale * scale);
			const bool bold = IsUiPropertyTruthy(Property(node, "bold"));
			const bool label = node.Type == "Label", button = node.Type == "Button";
			const bool field = node.Type == "TextField";
			const float padding = button || field ? std::max(0.0f, number("padding", 8)) : 0;
			auto text = Localize(Property(node, label ? "text" : "label"));
			if (label && text.empty()) text = Localize(Property(node, "label"));
			if (field)
			{
				const auto value = Property(node, "value");
				text += value.empty() ? Localize(Property(node, "placeholder")) : value;
			}
			glm::vec2 result = glm::max(node.Anchor.Size, glm::vec2(0));
			if (!text.empty() && (label || button || field || node.Type == "Checkbox" || node.Type == "Toggle"))
			{
				const auto wrap = IsUiPropertyTruthy(Property(node, "wrap")) || (button && Flag(node, "wrapText", false));
				const auto available = std::max(1.0f, width - padding * 2);
				auto lines = Wui::WrapTextLines(text, font * pixels, wrap ? available * pixels : 0.0f,
					Wui::WuiFontFamily::Game, true, bold);
				float widest = 0;
				for (const auto& line : lines)
					widest = std::max(widest, Wui::MeasureTextWithHook(line, font * pixels, Wui::WuiFontFamily::Game, bold) / pixels);
				const float lineHeight = std::max(1.0f, number("lineHeight", 1.25f));
				result = { widest + padding * 2, (wrap || lines.size() > 1 ? font * lineHeight * lines.size() : font) + padding * 2 };
				if (node.Type == "Checkbox" || node.Type == "Toggle")
				{
					const auto box = number("boxSize", 16);
					result.x += (node.Type == "Toggle" ? 1.85f : 1.0f) * box + 8;
					result.y = std::max(result.y, box);
				}
				if (publish && (label || button) && (wrap || lines.size() > 1)) instance.TextLines = std::move(lines);
			}
			else if (!instance.Children.empty() && !publish)
			{
				const bool compact = width < Value(node, "breakpoint", false);
				const auto spec = UiResponsiveLayout(node, compact);
				const bool row = spec.Kind == UiLayoutKind::Row || (spec.Kind == UiLayoutKind::Flex && spec.RowMajor);
				const bool column = spec.Kind == UiLayoutKind::Column || (spec.Kind == UiLayoutKind::Flex && !spec.RowMajor);
				const float inner = std::max(0.0f, width - spec.Padding[0] - spec.Padding[2]);
				glm::vec2 measured(0);
				size_t count = 0;
				for (const auto child : instance.Children)
				{
					const auto& source = *Nodes[child].Source;
					if (Flag(node, ChildField(source, "hidden"), compact)) continue;
					auto item = Measure(child, inner, scale);
					item.x = std::max(item.x, Value(source, "minWidth", false));
					item.y = std::max(item.y, Value(source, "minHeight", false));
					if (row) { measured.x += item.x; measured.y = std::max(measured.y, item.y); }
					else if (column) { measured.y += item.y; measured.x = std::max(measured.x, item.x); }
					else measured = glm::max(measured, item + glm::max(source.Anchor.Offset, glm::vec2(0)));
					++count;
				}
				if (count > 1 && (row || column)) measured[row ? 0 : 1] += float(count - 1) * spec.Gap;
				result = measured + glm::vec2(spec.Padding[0] + spec.Padding[2], spec.Padding[1] + spec.Padding[3]);
			}
			else if (const auto* type = UiNodeRegistry::Find(node.Type); type && type->ContentSize)
			{
				glm::vec2 size {};
				if (type->ContentSize(instance, size)) result = size;
			}
			cache.MeasureSignature = Signature[index];
			cache.LastWidth = width;
			cache.LastScale = scale;
			cache.Intrinsic = result;
			return result;
		}

		Axis Request(int index, bool horizontal, float span, float width, float scale, bool cross = false)
		{
			const auto& node = *Nodes[index].Source;
			const auto axis = horizontal ? 0 : 1;
			const auto mode = UiResponsiveValue(node, horizontal ? "width" : "height", false, "Auto");
			const auto basis = cross ? std::string() : Property(node, "basis");
			Axis item;
			item.Min = std::max(0.0f, Value(node, horizontal ? "minWidth" : "minHeight", false));
			item.Max = std::max(item.Min, Value(node, horizontal ? "maxWidth" : "maxHeight", false, Unbounded));
			const bool intrinsic = mode == "Content" || (mode == "Auto" && (node.Layout.AutoSize ||
				basis == "content" || (!horizontal && node.Type == "Label" && IsUiPropertyTruthy(Property(node, "wrap")))));
			if (mode == "Fixed")
				item.Basis = Value(node, horizontal ? "fixedWidth" : "fixedHeight", false, node.Anchor.Size[axis]);
			else if (mode == "Percent")
				item.Basis = span * std::clamp(Value(node, horizontal ? "percentWidth" : "percentHeight", false, 100), 0.0f, 100.0f) / 100;
			else if (intrinsic) item.Basis = Measure(index, width, scale)[axis];
			else if (cross) item.Basis = span;
			else if (mode == "Auto") item.Basis = Parse(basis, 0);
			const bool flexible = mode == "Fill" || (mode == "Auto" && !intrinsic && basis.empty());
			const float inheritedGrow = mode == "Auto" ? Parse(Property(node, "grow"), flexible ? 1.0f : 0.0f)
				: (flexible ? 1.0f : 0.0f);
			item.Grow = std::max(0.0f, Value(node, "grow", false, inheritedGrow));
			item.Shrink = std::max(0.0f, Value(node, "shrink", false));
			item.Basis = std::clamp(item.Basis, item.Min, item.Max);
			return item;
		}

		void Hide(int index)
		{
			auto& node = Nodes[index];
			if (!node.LayoutVisible) return;
			node.LayoutVisible = false;
			node.Rect = node.AllocatedRect = {};
			node.TextLines.clear();
			node.HasLayoutClip = false;
			Screen.m_ResponsiveCache[index].Valid = false;
			++Screen.m_LayoutChanges;
			for (const auto child : node.Children) Hide(child);
		}

		Rect Anchored(int index, const Rect& parent, float scale)
		{
			const auto& node = *Nodes[index].Source;
			auto anchor = node.Anchor;
			const auto space = Inset(parent, std::max(0.0f, Value(node, "margin", false)));
			auto box = ResolveAnchor(anchor, space);
			for (int axis = 0; axis < 2; ++axis)
			{
				const bool x = axis == 0;
				auto& extent = x ? box.W : box.H;
				auto& start = x ? box.X : box.Y;
				const float available = x ? space.W : space.H;
				const float origin = x ? space.X : space.Y;
				const auto mode = UiResponsiveValue(node, x ? "width" : "height", false, "Auto");
				auto request = Request(index, x, available, box.W > 0 ? std::min(box.W, space.W) : space.W, scale, true);
				const auto old = extent;
				if (mode != "Auto" || node.Layout.AutoSize) extent = request.Basis;
				else if (IsDefaultAnchor(anchor)) extent = available;
				extent = std::clamp(extent, request.Min, request.Max);
				if (!node.World.Enabled && !Flag(node, "allowOverflow", false)) extent = std::min(extent, available);
				start += (old - extent) * (anchor.Min[axis] == anchor.Max[axis] ? anchor.Pivot[axis] : 0);
				if (!node.World.Enabled && !Flag(node, "allowOverflow", false))
					start = std::clamp(start, origin, origin + std::max(0.0f, available - extent));
			}
			return box;
		}

		void Place(int index, Rect allocation, float inherited)
		{
			auto& node = Nodes[index];
			const auto& source = *node.Source;
			auto& cache = Screen.m_ResponsiveCache[index];
			auto hash = Signature[index];
			Add(hash, inherited);
			if (cache.Valid && cache.Signature == hash && Same(cache.Allocation, allocation)) return;
			++Screen.m_LayoutChanges;
			node.LayoutVisible = true;
			node.TextLines.clear();
			node.LayoutDiagnostic.clear();
			node.AllocatedRect = allocation;
			const float width = allocation.W / inherited;
			const auto threshold = Value(source, "breakpoint", false);
			node.Compact = threshold > 0 && width < threshold;
			node.EffectiveLayout = UiResponsiveLayout(source, node.Compact);
			node.LayoutScroll = Flag(source, "scroll", node.Compact);
			node.HasLayoutClip = Flag(source, "clip", node.Compact);
			node.LayoutClip = allocation;
			node.LocalScale = inherited;
			node.Rect = allocation;
			const auto fit = UiResponsiveValue(source, "fit", false);
			if ((fit == "Contain" || fit == "Cover") && allocation.W > 0 && allocation.H > 0)
			{
				const float w = Value(source, "referenceWidth", false, source.Anchor.Size.x);
				const float h = Value(source, "referenceHeight", false, source.Anchor.Size.y);
				if (w > 0 && h > 0)
				{
					node.LocalScale = fit == "Contain" ? std::min(allocation.W / w, allocation.H / h)
						: std::max(allocation.W / w, allocation.H / h);
					node.Rect.W = w * node.LocalScale; node.Rect.H = h * node.LocalScale;
					node.Rect.X += (allocation.W - node.Rect.W) * 0.5f;
					node.Rect.Y += (allocation.H - node.Rect.H) * 0.5f;
					node.HasLayoutClip |= fit == "Cover";
				}
				else node.LayoutDiagnostic = source.Id + ": specify the local reference width and height";
			}
			cache.Valid = true;
			cache.Signature = hash;
			cache.Rect = node.Rect;
			cache.Clip = node.LayoutClip;
			cache.Allocation = allocation;
			const float scale = node.LocalScale;
			const Rect local { 0, 0, node.Rect.W / scale, node.Rect.H / scale };
			if (source.Type == "Label" || source.Type == "Button" || source.Type == "TextField")
			{
				const auto measured = Measure(index, local.W, scale, true);
				if (measured.y > local.H + 0.01f || measured.x > local.W + 0.01f)
					node.LayoutDiagnostic = node.Id + ": text needs " + Number(measured.x) + " × " + Number(measured.y)
						+ ", allocated " + Number(local.W) + " × " + Number(local.H);
			}
			if (node.Children.empty()) return;
			const auto& spec = node.EffectiveLayout;
			const auto inner = ApplyPadding(spec, local);
			std::vector<int> children;
			std::vector<std::pair<float, int>> ordered;
			for (size_t i = 0; i < node.Children.size(); ++i)
			{
				const int child = node.Children[i];
				const auto& model = *Nodes[child].Source;
				for (const auto* field : { "width", "height" })
					if ((spec.AutoSize || UiResponsiveValue(source, field, false) == "Content")
						&& UiResponsiveValue(model, field, false) == "Percent"
						&& Measure(child, inner.W, scale)[field[0] == 'w' ? 0 : 1] <= 0)
						node.LayoutDiagnostic = source.Id + "." + field + " depends on " + model.Id +
							"." + field + " (%). Set an intrinsic or minimum size.";
				if (Flag(source, ChildField(model, "hidden"), node.Compact)) Hide(child);
				else ordered.emplace_back(Value(source, ChildField(model, "order"), node.Compact, float(i)), child);
			}
			std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
			for (const auto& entry : ordered) children.push_back(entry.second);
			if (children.empty()) return;
			const auto placeChild = [&](int child, Rect box)
			{
				if (box.X + box.W > local.W + 0.01f || box.Y + box.H > local.H + 0.01f)
					if (!node.LayoutScroll && !node.HasLayoutClip && !Screen.IsScrollContainer(node))
						node.LayoutDiagnostic = Nodes[child].Id + ": minimum size exceeds " + node.Id;
				Place(child, { node.Rect.X + box.X * scale, node.Rect.Y + box.Y * scale,
					box.W * scale, box.H * scale }, scale);
			};
			if (spec.Kind == UiLayoutKind::Absolute || spec.Kind == UiLayoutKind::Overlay)
			{
				for (int child : children)
				{
					const auto& model = *Nodes[child].Source;
					if (model.Anchor.RelativeToSafeArea)
						Place(child, Anchored(child, View.ContentRect, 1), 1);
					else placeChild(child, spec.Kind == UiLayoutKind::Overlay ? inner : Anchored(child, inner, scale));
				}
				return;
			}
			const float gap = std::max(0.0f, spec.Gap);
			if (spec.Kind == UiLayoutKind::Grid)
			{
				int columns = std::clamp(spec.Columns, 1, int(children.size()));
				const float minimum = Value(source, "minCellWidth", node.Compact);
				if (minimum > 0) columns = std::min(columns, int(std::clamp(std::floor((inner.W + gap) / (minimum + gap)), 1.0f, float(columns))));
				node.EffectiveLayout.Columns = columns;
				const int rows = (int(children.size()) + columns - 1) / columns;
				const float w = std::max(0.0f, (inner.W - (columns - 1) * gap) / columns);
				const float ratio = Value(source, "cellAspect", node.Compact);
				const float h = ratio > 0 ? w / ratio : std::max(0.0f, (inner.H - (rows - 1) * gap) / rows);
				for (size_t i = 0; i < children.size(); ++i)
					placeChild(children[i], { inner.X + (i % columns) * (w + gap), inner.Y + (i / columns) * (h + gap), w, h });
				return;
			}
			const bool row = spec.Kind == UiLayoutKind::Row || (spec.Kind == UiLayoutKind::Flex && spec.RowMajor);
			const bool wrap = Flag(source, "wrap", node.Compact);
			const auto align = UiResponsiveValue(source, "align", node.Compact, "Stretch");
			const float mainSpan = row ? inner.W : inner.H;
			const float crossSpan = row ? inner.H : inner.W;
			std::vector<Axis> requests;
			for (const auto child : children)
			{
				// Resolve a column child's constrained width before wrapping its
				// text; the column's full width may be much larger than this slot.
				const float width = row ? inner.W : Request(child, true, inner.W, inner.W, scale, true).Basis;
				requests.push_back(Request(child, row, mainSpan, width, scale));
			}
			float lineOrigin = row ? inner.Y : inner.X;
			for (size_t first = 0; first < children.size();)
			{
				size_t end = first;
				float occupied = 0;
				while (end < children.size())
				{
					const float projected = occupied + requests[end].Basis + (end == first ? 0 : gap);
					if (wrap && end > first && projected > mainSpan) break;
					occupied = projected;
					++end;
				}
				std::vector<Axis> items(requests.begin() + first, requests.begin() + end);
				Distribute(items, std::max(0.0f, mainSpan - gap * float(items.size() - 1)));
				float cross = wrap ? 0 : crossSpan;
				float baseline = 0;
				std::vector<float> crossSizes, baselines;
				for (size_t i = first; i < end; ++i)
				{
					const auto child = children[i];
					const float assignedWidth = row ? items[i - first].Basis : inner.W;
					const auto& model = *Nodes[child].Source;
					const auto constraint = Request(child, !row, crossSpan, assignedWidth, scale, true);
					float extent = constraint.Basis;
					const auto mode = UiResponsiveValue(model, row ? "height" : "width", false, "Auto");
					if ((wrap || align != "Stretch") && mode == "Auto")
					{
						const auto intrinsic = Measure(child, assignedWidth, scale);
						const float measured = row ? intrinsic.y : intrinsic.x;
						if (measured > 0) extent = std::clamp(measured, constraint.Min, constraint.Max);
					}
					const float font = std::max(1.0f, Parse(Property(model, "fontSize"), 15) * View.TextScale);
					const float base = std::max(0.0f, (extent - font) * 0.5f) + font * 0.8f;
					baselines.push_back(base);
					baseline = std::max(baseline, base);
					crossSizes.push_back(extent);
					if (wrap) cross = std::max(cross, extent);
				}
				float cursor = row ? inner.X : inner.Y;
				for (size_t i = first; i < end; ++i)
				{
					const auto child = children[i];
					const auto& model = *Nodes[child].Source;
					const auto self = UiResponsiveValue(model, "alignSelf", false, align);
					const auto main = items[i - first].Basis;
					const auto extent = self == "Stretch" && wrap ? cross : crossSizes[i - first];
					const auto start = lineOrigin + (self == "Baseline" && row ? baseline - baselines[i - first]
						: std::max(0.0f, cross - extent) * Align(self));
					Rect slot = row ? Rect { cursor, start, main, extent } : Rect { start, cursor, extent, main };
					placeChild(child, slot);
					cursor += main + gap;
				}
				lineOrigin += cross + gap;
				first = end;
			}
		}

	public:
		explicit UiResponsiveSolver(UiScreen& screen)
			: Screen(screen), View(screen.m_Viewport), Nodes(screen.m_Nodes), Signature(Nodes.size()) {}

		void Run()
		{
			Screen.m_LayoutChanges = 0;
			ComputeSignatures();
			// The last presentation may have applied scrolling or a world-space
			// projection. Reuse only the unprojected, unscrolled arrangement.
			for (size_t i = 0; i < Nodes.size(); ++i)
			{
				const auto& cache = Screen.m_ResponsiveCache[i];
				if (!cache.Valid) continue;
				Nodes[i].Rect = cache.Rect;
				Nodes[i].LayoutClip = cache.Clip;
			}
			for (size_t i = 0; i < Nodes.size(); ++i)
			{
				if (Nodes[i].Parent >= 0) continue;
				const auto& source = *Nodes[i].Source;
				const auto bounds = Flag(source, "fullBleed", false) ? View.FullRect : View.ContentRect;
				Place(int(i), Anchored(int(i), bounds, 1), 1);
			}
			// Snap each shared edge once in target device coordinates. Do not
			// round widths independently and do not include the editor camera.
			const float pixels = std::max(View.LayoutScale, 0.001f);
			const auto edge = [&](float p) { return std::round(p * pixels) / pixels; };
			const auto snap = [&](Rect& box)
			{
				const float right = edge(box.X + box.W), bottom = edge(box.Y + box.H);
				box.X = edge(box.X); box.Y = edge(box.Y);
				box.W = std::max(0.0f, right - box.X); box.H = std::max(0.0f, bottom - box.Y);
			};
			for (auto& node : Nodes)
			{
				snap(node.Rect);
				if (node.HasLayoutClip) snap(node.LayoutClip);
			}
		}
	};

	void ArrangeUiResponsive(UiScreen& screen)
	{
		UiResponsiveSolver(screen).Run();
	}
}
