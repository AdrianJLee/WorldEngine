#include "wldpch.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTree.h"

#include <algorithm>
#include <sstream>

namespace World::Wui
{
	namespace
	{
		std::string EscapeJson(const std::string& text)
		{
			std::string escaped;
			escaped.reserve(text.size() + 8);
			for (char c : text)
			{
				switch (c)
				{
					case '"': escaped += "\\\""; break;
					case '\\': escaped += "\\\\"; break;
					case '\n': escaped += "\\n"; break;
					case '\r': escaped += "\\r"; break;
					case '\t': escaped += "\\t"; break;
					default:
						if (static_cast<unsigned char>(c) < 0x20)
						{
							char buffer[8] = {};
							std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(c));
							escaped += buffer;
						}
						else
							escaped += c;
						break;
				}
			}
			return escaped;
		}

		std::string Number(float value)
		{
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.2f", value);
			return buffer;
		}
	}

	WuiAccessibility& WuiAccessibility::Get()
	{
		static WuiAccessibility instance;
		return instance;
	}

	void WuiAccessibility::BeginCandidate(WuiContext& context)
	{
		if (m_Building && m_Building != &context)
			m_Parents.push_back({ m_Building, m_Window, m_Panel, m_ClientSize, m_Offset });
		m_Building = &context;
		m_Window = context.WindowKey();
		m_Panel = context.PanelId();
		m_ClientSize = context.ViewportSize();
		m_Offset = {};
	}

	void WuiAccessibility::EndCandidate(const WuiContext& context)
	{
		if (m_Building != &context)
			return;
		m_Building = nullptr;
		if (!m_Parents.empty())
		{
			auto& parent = m_Parents.back();
			m_Building = parent.Context;
			m_Window = std::move(parent.Window);
			m_Panel = std::move(parent.Panel);
			m_ClientSize = parent.ClientSize;
			m_Offset = parent.Offset;
			m_Parents.pop_back();
		}
	}

	void WuiAccessibility::Publish(const WuiContext& context)
	{
		if (!m_Enabled)
			return;
		m_Published[context.Mount()] = &context;
		const auto& nodes = context.m_Tree->Presented.Access;
		// The lookup maps ID to index only. Preserve it and reuse string storage
		// when the single published window kept its node order. All other fields
		// (including generation, hit geometry and ambiguity) still come from this frame.
		if (m_Published.size() == 1 && nodes.size() == m_Nodes.size() &&
			std::equal(nodes.begin(), nodes.end(), m_Nodes.begin(), [](const auto& next, const auto& previous) {
				return next.Mount == previous.Mount && next.Window == previous.Window && next.Id == previous.Id;
			}))
		{
			std::copy(nodes.begin(), nodes.end(), m_Nodes.begin());
			return;
		}
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const auto& node) { return node.Window == context.WindowKey(); }), m_Nodes.end());
		m_Nodes.insert(m_Nodes.end(), nodes.begin(), nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::Detach(const WuiContext& context)
	{
		EndCandidate(context);
		m_Published.erase(context.Mount());
		m_Parents.erase(std::remove_if(m_Parents.begin(), m_Parents.end(),
			[&](const auto& parent) { return parent.Context == &context; }), m_Parents.end());
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const auto& node) { return node.Mount == context.Mount(); }), m_Nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::BeginFrame(const std::string& windowKey, glm::vec2 clientSize)
	{
		if (!m_Enabled)
			return;
		m_Window = windowKey;
		m_Panel.clear();
		m_ClientSize = clientSize;
		m_Offset = {};
		if (m_Building && m_Building->WindowKey() == windowKey)
			return;
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const WuiAccessNode& node) { return node.Window == windowKey; }), m_Nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::SetPanel(const std::string& panelId)
	{
		m_Panel = panelId;
	}

	uint64_t WuiAccessibility::SetInputParent(uint64_t generation)
	{
		if (!m_Building) return 0;
		auto& frame = m_Building->m_Tree->Candidate;
		const uint64_t previous = frame.InputParent;
		frame.InputParent = generation;
		if (generation)
		{
			const auto parent = std::find_if(frame.Nodes.begin(), frame.Nodes.end(),
				[&](const auto& node) { return node.Generation == generation && node.Routed; });
			frame.InputParentIndex = static_cast<size_t>(parent - frame.Nodes.begin());
		}
		return previous;
	}

	void WuiAccessibility::ClearWindow(const std::string& windowKey)
	{
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const WuiAccessNode& node) { return node.Window == windowKey; }), m_Nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::ClearPanel(const std::string& windowKey, const std::string& panelId)
	{
		if (m_Building && m_Building->WindowKey() == windowKey)
		{
			auto& staged = m_Building->m_Tree->Candidate;
			if (staged.AccessBindings.empty()) return;
			staged.AccessIndex.clear();
			size_t kept = 0;
			for (size_t i = 0; i < staged.AccessBindings.size(); ++i)
			{
				if (staged.Access[i].Panel == panelId) continue;
				if (i != kept)
				{
					staged.Access[kept] = std::move(staged.Access[i]);
					staged.AccessBindings[kept] = staged.AccessBindings[i];
				}
				staged.AccessIndex.emplace(staged.Access[kept].Id, kept);
				++kept;
			}
			staged.Access.resize(kept);
			staged.AccessBindings.resize(kept);
			return;
		}
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const WuiAccessNode& node)
			{ return node.Window == windowKey && node.Panel == panelId; }), m_Nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::RebuildLookup()
	{
		m_Lookup.clear();
		for (size_t i = 0; i < m_Nodes.size(); ++i)
			m_Lookup.emplace(m_Nodes[i].Id, i);
	}

	void WuiAccessibility::Register(const WuiAccessNode& node)
	{
		if (!m_Enabled || node.Id == 0)
			return;
		auto* frame = m_Building ? &m_Building->m_Tree->Candidate : nullptr;
		auto& nodes = frame ? frame->Access : m_Nodes;
		auto& index = frame ? frame->AccessIndex : m_Lookup;
		const auto& window = frame ? m_Building->WindowKey() : (node.Window.empty() ? m_Window : node.Window);
		const auto& panel = node.Panel.empty() ? m_Panel : node.Panel;
		const auto edit = frame ? m_Building->CurrentEditBinding() : node.Edit;
		WuiRect rect = node.Rect;
		rect.X += m_Offset.x;
		rect.Y += m_Offset.y;
		WuiTreeFrame::AccessBinding binding {};
		if (frame)
			binding = { m_Building->BindingScope(), m_Building->m_ActivePanel, frame->InputParent, frame->InputParentIndex };

		// A painter may refine a registered control in the same frame. Only
		// current bindings take part in this lookup, never the recycled tail.
		const size_t count = frame ? frame->AccessBindings.size() : nodes.size();
		size_t slot = count;
		const auto range = index.equal_range(node.Id);
		for (auto it = range.first; it != range.second; ++it)
		{
			const auto& old = nodes[it->second];
			if (old.Window == window && old.Panel == panel
				&& (!frame || (frame->AccessBindings[it->second].Scope == binding.Scope
					&& frame->AccessBindings[it->second].Owner == binding.Owner && frame->AccessBindings[it->second].Parent == binding.Parent
					&& old.Edit == edit && old.Rect.X == rect.X && old.Rect.Y == rect.Y
					&& old.Rect.W == rect.W && old.Rect.H == rect.H)))
			{
				slot = it->second;
				break;
			}
		}
		if (slot == count)
		{
			index.emplace(node.Id, slot);
			if (frame) frame->AccessBindings.push_back(binding);
		}
		if (slot == nodes.size()) nodes.emplace_back(node);
		else nodes[slot] = node;
		auto& entry = nodes[slot];
		if (frame) entry.Window = m_Building->WindowKey();
		else if (entry.Window.empty()) entry.Window = m_Window;
		if (entry.Panel.empty()) entry.Panel = m_Panel;
		entry.Rect = rect;
		if (!entry.Localized)
		{
			entry.Label = LocalizeLiteral(entry.Label);
			entry.Value = LocalizeLiteral(entry.Value);
			entry.Tooltip = LocalizeLiteral(entry.Tooltip);
			entry.Localized = true;
		}
		entry.HitRect = entry.Rect;
		if (frame)
		{
			entry.Layer = std::max(entry.Layer, m_Building->m_OverlayDepth);
			entry.HitRect = m_Building->ClippedRect(entry.Rect);
			entry.Frame = entry.Mount = entry.Generation = 0;
			entry.Edit = edit;
			if (binding.Parent)
			{
				const auto* parent = binding.ParentIndex < frame->Nodes.size() ? &frame->Nodes[binding.ParentIndex] : nullptr;
				// The embedded page may use its own panel label and layer numbers.
				// Validate the actual WUI owner and overlay at registration time.
				if (!parent || parent->Generation != binding.Parent || !parent->Routed || !parent->Enabled
					|| parent->Ambiguous || parent->Owner != binding.Owner || parent->Scope != binding.Scope
					|| parent->Edit != entry.Edit || parent->Panel != m_Building->PanelId()
					|| parent->Layer != m_Building->m_OverlayDepth || parent->Modal != m_Building->m_Modal)
					entry.Interactive = false;
				else
					entry.HitRect = IntersectRect(entry.HitRect, parent->HitRect);
			}
		}
		else if (m_ClientSize.x > 0.0f && m_ClientSize.y > 0.0f)
			entry.HitRect = IntersectRect(entry.Rect, { 0, 0, m_ClientSize.x, m_ClientSize.y });
		entry.Visible = entry.Visible && entry.HitRect.W > 0.0f && entry.HitRect.H > 0.0f;
		if (!entry.Visible)
			entry.Interactive = false;
	}

	const WuiAccessNode* WuiAccessibility::Find(WuiId id) const
	{
		// In-paint decorators enrich the node just registered. External
		// readers (including Nodes and Serialize) see the published frame.
		const auto* frame = m_Building ? &m_Building->m_Tree->Candidate : nullptr;
		const auto& nodes = frame ? frame->Access : m_Nodes;
		const auto& index = frame ? frame->AccessIndex : m_Lookup;
		const auto range = index.equal_range(id);
		const WuiAccessNode* result = nullptr;
		for (auto it = range.first; it != range.second; ++it)
		{
			const auto& candidate = nodes[it->second];
			if (frame && ((!m_Panel.empty() && candidate.Panel != m_Panel)
				|| candidate.Edit != m_Building->CurrentEditBinding()))
				continue;
			if (result)
				return nullptr;
			result = &candidate;
		}
		return result;
	}

	const WuiAccessNode* WuiAccessibility::FindByLabel(const std::string& label, const std::string& kind) const
	{
		std::string wantedKind = kind;
		std::string wantedLabel = label;
		if (wantedKind.empty())
		{
			const size_t colon = label.find(':');
			if (colon != std::string::npos)
			{
				wantedKind = label.substr(0, colon);
				wantedLabel = label.substr(colon + 1);
			}
		}
		const WuiAccessNode* result = nullptr;
		for (const WuiAccessNode& node : m_Nodes)
		{
			if (!wantedKind.empty() && node.Kind != wantedKind)
				continue;
			if (node.Label == wantedLabel)
			{
				if (result)
					return nullptr;
				result = &node;
			}
		}
		return result;
	}

	bool WuiAccessibility::CanInvoke(const WuiAccessNode& node, glm::vec2 point, int button) const
	{
		if (!node.Enabled || !node.Visible || !node.Interactive || !node.HitRect.Contains(point)
			|| button < 0 || button >= 3)
			return false;
		const auto published = m_Published.find(node.Mount);
		if (published == m_Published.end()) return false;
		const auto& frame = published->second->m_Tree->Presented;
		if (frame.Frame != node.Frame || published->second->WindowKey() != node.Window)
			return false;
		const auto* top = frame.Pick(point, button);
		const auto range = frame.Index.equal_range(node.Id);
		for (auto it = range.first; it != range.second; ++it)
		{
			const auto& target = frame.Nodes[it->second];
			if (target.Generation != node.Generation || target.Panel != node.Panel) continue;
			if (!target.Enabled || target.Ambiguous || target.Modal != frame.Modal
				|| !target.HitRect.Contains(point)
				|| (target.Owner && target.Owner != frame.PanelAt(point))
				|| (frame.Popup && !target.Layer && target.Id != frame.Popup))
				return false;
			if (target.Parent)
			{
				// Only the exact surface that will receive this pointer edge
				// may proxy a child. Pick already applies WUI modal/overlay rules.
				if (!top || top->Generation != target.Parent || !top->Enabled || top->Ambiguous
					|| top->Owner != target.Owner || top->Scope != target.Scope || top->Edit != target.Edit)
					return false;
				const WuiAccessNode* front = nullptr;
				for (size_t i = 0; i < frame.Access.size(); ++i)
				{
					const auto& child = frame.Access[i];
					if (frame.AccessBindings[i].Parent != target.Parent || !child.Visible
						|| !child.HitRect.Contains(point) || (front && child.Layer < front->Layer))
						continue;
					// Passive decorations inside a control route to that control.
					// Disabled controls still occlude the controls behind them.
					if (child.Enabled && !child.Interactive) continue;
					front = &child;
				}
				return front && front->Interactive && front->Enabled && front->Generation == target.Generation
					&& front->Id == node.Id && front->Kind == node.Kind && front->Panel == node.Panel;
			}
			if (target.Routed && target.Button == button)
				return top == &target;
			// Content rows expose one accessible item with a separate right-press
			// target. An overlapping row or a different binding cannot stand in for it.
			if (button == 1 && target.Routed && target.Button == 0 && top)
				return top->Enabled && !top->Ambiguous && top->Routed && top->Button == button
					&& ((top->Kind == "context-press" && top->Intent == WuiTargetIntent::Press)
						|| (top->Kind == "context-release" && top->Intent == WuiTargetIntent::Activate))
					&& top->Id == target.Id && top->Panel == target.Panel && top->Scope == target.Scope
					&& top->Owner == target.Owner && top->Edit == target.Edit && top->Binding == target.Binding
					&& top->Layer == target.Layer && top->Parent == target.Parent;
			if (top) return false;
			for (const auto& overlay : frame.Overlays)
				if (overlay.Rect.Contains(point) && target.Layer < std::max(overlay.Depth, 1))
					return false;
			return true;
		}
		return false;
	}

	void WuiAccessibility::Clear()
	{
		m_Nodes.clear();
		m_Published.clear();
		m_Lookup.clear();
		m_Panel.clear();
		if (m_Building)
		{
			m_Building->m_Tree->Candidate.Access.clear();
			m_Building->m_Tree->Candidate.AccessBindings.clear();
			m_Building->m_Tree->Candidate.AccessIndex.clear();
		}
	}

	std::string WuiAccessibility::Serialize() const
	{
		std::ostringstream out;
		out << "[";
		for (size_t i = 0; i < m_Nodes.size(); ++i)
		{
			const WuiAccessNode& node = m_Nodes[i];
			if (i)
				out << ",";
			out << "{\"id\":" << node.Id
				<< ",\"mount\":" << node.Mount << ",\"generation\":" << node.Generation
				<< ",\"frame\":" << node.Frame
				<< ",\"hitRect\":[" << Number(node.HitRect.X) << "," << Number(node.HitRect.Y) << ","
				<< Number(node.HitRect.W) << "," << Number(node.HitRect.H) << "]"
				<< ",\"window\":\"" << EscapeJson(node.Window) << "\""
				<< ",\"panel\":\"" << EscapeJson(node.Panel) << "\""
				<< ",\"kind\":\"" << EscapeJson(node.Kind) << "\""
				<< ",\"label\":\"" << EscapeJson(node.Label) << "\""
				<< ",\"value\":\"" << EscapeJson(node.Value) << "\""
				<< ",\"rect\":[" << Number(node.Rect.X) << "," << Number(node.Rect.Y) << ","
				<< Number(node.Rect.W) << "," << Number(node.Rect.H) << "]"
				<< ",\"enabled\":" << (node.Enabled ? "true" : "false")
				<< ",\"focused\":" << (node.Focused ? "true" : "false")
				<< ",\"visible\":" << (node.Visible ? "true" : "false")
				<< ",\"interactive\":" << (node.Interactive ? "true" : "false")
				<< ",\"tooltip\":\"" << EscapeJson(node.Tooltip) << "\""
				<< ",\"role\":\"" << EscapeJson(node.Role) << "\""
				<< ",\"states\":\"" << EscapeJson(node.States) << "\""
				<< ",\"actions\":\"" << EscapeJson(node.Actions) << "\""
				<< ",\"path\":\"" << EscapeJson(node.Path) << "\""
				<< ",\"page\":\"" << EscapeJson(node.Page) << "\""
				<< ",\"layer\":" << node.Layer
				<< "}";
		}
		out << "]";
		return out.str();
	}
}
