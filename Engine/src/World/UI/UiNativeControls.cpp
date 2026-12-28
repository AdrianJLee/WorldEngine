#include "wldpch.h"
#include "World/UI/UiNativeControls.h"
#include "World/UI/UiPainter.h"
#include "World/Plugins/WeUiControls.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

namespace World::UI
{
	using namespace Plugins;

	struct NativeControlRegistry
	{
		struct Entry
		{
			const void* Owner;
			uint64_t Generation;
			UiNodePaintFn PaintBase;
			WeUiDecorateFn Decorate;
		};
		std::unordered_map<std::string, Entry> Entries;
		uint64_t Next = 1;
		static auto& Types() { return UiNodeRegistry::Types(); }
	};

	static NativeControlRegistry& Registry()
	{
		static NativeControlRegistry registry;
		return registry;
	}

	uint64_t NativeControlGeneration(const std::string& type)
	{
		const auto& entries = Registry().Entries;
		const auto it = entries.find(type);
		return it == entries.end() ? 0 : it->second.Generation;
	}

	static void PaintNative(UiNodePaintContext& paint)
	{
		const auto found = Registry().Entries.find(paint.Type.Type);
		if (found == Registry().Entries.end()) return;
		const auto entry = found->second;
		entry.PaintBase(paint);
		const auto& box = paint.Rect;
		WeUiControlFrame frame;
		frame.Id = paint.Node.Id.c_str();
		frame.Label = paint.Label.c_str();
		frame.Value = paint.Value.c_str();
		frame.State = paint.States.c_str();
		frame.Width = box.W;
		frame.Height = box.H;
		frame.Disabled = paint.Disabled;
		frame.Focused = paint.Options.FocusedNodeId == paint.Node.Id;
		std::array<WeUiControlRect, 64> overlay {};
		uint32_t count = 0;
		try { count = entry.Decorate(&frame, overlay.data(), static_cast<uint32_t>(overlay.size())); }
		catch (...) { paint.Warn("Native control callback raised an exception"); return; }
		const auto unit = [](float x) { return std::isfinite(x) && x >= 0 && x <= 1; };
		if (count > overlay.size() || !std::all_of(overlay.begin(), overlay.begin() + count,
			[&](const auto& r) {
				return unit(r.X) && unit(r.Y) && unit(r.W) && unit(r.H) &&
					r.X + r.W <= 1 && r.Y + r.H <= 1 && unit(r.Radius) &&
					unit(r.R) && unit(r.G) && unit(r.B) && unit(r.A);
			}))
		{
			paint.Warn("Invalid native control geometry or colour");
			return;
		}
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto& r = overlay[i];
			Wui::WuiDrawCommand draw;
			draw.Kind = Wui::WuiDrawKind::Rect;
			draw.Rect = {box.X + r.X * box.W, box.Y + r.Y * box.H, r.W * box.W, r.H * box.H};
			draw.Rounding = r.Radius * std::min(draw.Rect.W, draw.Rect.H) * 0.5f;
			draw.Color = {r.R, r.G, r.B, r.A};
			paint.Context.Commands().push_back(std::move(draw));
		}
	}

	bool RegisterNativeControls(const WePlugin& plugin, const void* owner, std::string& error)
	{
		const WePluginExport* capability = nullptr;
		for (uint32_t i = 0; plugin.Exports && i < plugin.ExportCount; ++i)
		{
			const auto& item = plugin.Exports[i];
			if (!item.Name || std::string_view(item.Name) != WE_UI_CONTROLS_EXPORT) continue;
			if (capability || item.Version != WE_UI_CONTROLS_VERSION || !item.Function)
			{
				error = "Duplicate or unsupported world.ui.controls capability";
				return false;
			}
			capability = &item;
		}
		if (!capability) return true;
		uint32_t count = 0;
		const auto* data = reinterpret_cast<WeUiControlsFn>(capability->Function)(WE_UI_CONTROLS_VERSION, &count);
		if (!data || !count || count > 256)
		{
			error = "Invalid world.ui.controls table";
			return false;
		}
		// Publish only after the entire table has passed validation. No pointer
		// into the plugin table is retained by the document or the frame.
		UiNodeRegistry::EnsureBuiltins();
		auto entries = Registry().Entries;
		auto types = NativeControlRegistry::Types();
		const std::string prefix = std::string(plugin.Id) + ".";
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto& desc = data[i];
			if (desc.Size != sizeof(desc) || desc.Version != WE_UI_CONTROLS_VERSION ||
				!desc.Type || !desc.Base || !desc.Decorate)
			{
				error = "Invalid native UI control descriptor #" + std::to_string(i);
				return false;
			}
			const std::string name(desc.Type), baseName(desc.Base);
			const auto* base = UiNodeRegistry::Find(baseName);
			if (name.size() <= prefix.size() || name.rfind(prefix, 0) != 0 ||
				name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_", prefix.size()) != std::string::npos ||
				UiNodeRegistry::Find(name) || entries.count(name) || !base ||
				(baseName != "Label" && baseName != "Panel" && baseName != "Button"))
			{
				error = "Invalid, duplicate or unsupported native UI control: " + name + " / " + baseName;
				return false;
			}
			auto type = *base;
			type.Type = name;
			type.Aliases.clear();
			type.Paint = &PaintNative;
			if (desc.Description) type.Doc = desc.Description;
			types.push_back(std::move(type));
			entries.emplace(name, NativeControlRegistry::Entry {owner, Registry().Next++, base->Paint, desc.Decorate});
		}
		Registry().Entries.swap(entries);
		NativeControlRegistry::Types().swap(types);
		return true;
	}

	void RemoveNativeControls(const void* owner)
	{
		if (!owner || Registry().Entries.empty()) return;
		auto& entries = Registry().Entries;
		auto& types = NativeControlRegistry::Types();
		types.erase(std::remove_if(types.begin(), types.end(), [&](const auto& type) {
			const auto found = entries.find(type.Type);
			if (found == entries.end() || found->second.Owner != owner) return false;
			entries.erase(found);
			return true;
		}), types.end());
	}
}
