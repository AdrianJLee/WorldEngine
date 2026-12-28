#include "wldpch.h"
#include "World/WUI/WuiTree.h"

#include <atomic>

namespace World::Wui
{
	namespace
	{
		std::atomic<uint64_t> s_NextMount { 0 };
		// An input surface token must never alias one issued by another mount.
		std::atomic<uint64_t> s_NextGeneration { 0 };
	}

	WuiTreeNode* WuiTreeFrame::Find(WuiId id, const std::string& panel, const std::string& kind, uint64_t scope,
		const WuiContext::EditBinding& edit)
	{
		const auto range = Index.equal_range(id);
		for (auto it = range.first; it != range.second; ++it)
		{
			auto& node = Nodes[it->second];
			if (node.Panel == panel && node.Kind == kind && node.Scope == scope && node.Edit == edit)
				return &node;
		}
		return nullptr;
	}

	uint64_t WuiTreeFrame::PanelAt(glm::vec2 position) const
	{
		if (Modal) return ModalPanel;
		if (Popup) return PopupPanel; // Outside presses belong to popup dismissal.
		uint64_t owner = 0;
		int layer = -1;
		for (const auto& panel : Panels)
			if (panel.Layer >= layer && panel.Bounds.Contains(position))
			{
				owner = panel.Scope;
				layer = panel.Layer;
			}
		for (const auto& overlay : Overlays)
			if (overlay.Depth >= layer && overlay.Rect.Contains(position))
			{
				owner = overlay.Owner;
				layer = overlay.Depth;
			}
		return owner;
	}

	const WuiTreeNode* WuiTreeFrame::Pick(glm::vec2 position, int button) const
	{
		const uint64_t owner = PanelAt(position);
		int minLayer = 0;
		for (const auto& overlay : Overlays)
			if (overlay.Rect.Contains(position))
				minLayer = std::max(minLayer, std::max(1, overlay.Depth));
		const WuiTreeNode* result = nullptr;
		for (const auto& node : Nodes)
		{
			if (!node.Routed || node.Button != button || node.Modal != Modal || node.Layer < minLayer
				|| (node.Owner && owner != node.Owner)
				|| (Popup && (node.Owner != PopupPanel || (node.Layer < PopupLayer && node.Id != Popup)))
				|| node.HitRect.W <= 0 || node.HitRect.H <= 0 || !node.HitRect.Contains(position))
				continue;
			result = &node;
			minLayer = node.Layer;
		}
		// A disabled frontmost control still occludes the one behind it.
		return result;
	}

	WuiTree::WuiTree() : Mount(++s_NextMount) {}

	void WuiTree::Begin(uint64_t frame)
	{
		Ready = false;
		Building = true;
		MeasuringPopup = 0;
		Candidate.Frame = frame;
		for (auto it = Numbers.begin(); it != Numbers.end();)
			if (!it->second.Dirty && it->second.Frame + 1 < frame) it = Numbers.erase(it);
			else ++it;
		Candidate.Panels.clear();
		Candidate.FocusOwners.clear();
		Candidate.ModalPanel = Candidate.PopupPanel = ActivePanel = 0;
		Candidate.Popup = 0;
		Candidate.ContextMenu = 0;
		Candidate.PopupLayer = 1;
		Candidate.Nodes.clear();
		Candidate.Index.clear();
		Candidate.Overlays.clear();
		Candidate.Focusables.clear();
		Candidate.InputParent = 0;
		Candidate.AccessBindings.clear();
		Candidate.AccessIndex.clear();
	}

	const WuiTreeNode& WuiTree::Bind(WuiTreeNode node)
	{
		if (node.Routed) node.Owner = ActivePanel;
		if (auto* duplicate = Candidate.Find(node.Id, node.Panel, node.Kind, node.Scope, node.Edit))
		{
			// Repeated declarations cannot be distinguished by an event.
			duplicate->Ambiguous = true;
			return *duplicate;
		}
		AssignGeneration(node);
		Candidate.Nodes.push_back(std::move(node));
		Candidate.Index.emplace(Candidate.Nodes.back().Id, Candidate.Nodes.size() - 1);
		return Candidate.Nodes.back();
	}

	void WuiTree::AssignGeneration(WuiTreeNode& node)
	{
		const auto* last = Presented.Find(node.Id, node.Panel, node.Kind, node.Scope, node.Edit);
		const bool reusable = last && !last->Ambiguous && last->Scope == node.Scope
			&& last->Binding == node.Binding && last->Modal == node.Modal && last->Routed == node.Routed
			&& last->Enabled == node.Enabled && last->Button == node.Button
			&& last->Owner == node.Owner && last->Intent == node.Intent && last->Parent == node.Parent
			&& last->Layer == node.Layer;
		node.Generation = reusable ? last->Generation : ++s_NextGeneration;
	}

	void WuiTree::Finish(WuiId modal)
	{
		Candidate.Modal = modal;
		Candidate.Access.resize(Candidate.AccessBindings.size());
		for (size_t index = 0; index < Candidate.Access.size(); ++index)
		{
			auto& access = Candidate.Access[index];
			const auto& binding = Candidate.AccessBindings[index];
			if (binding.Parent)
			{
				const auto* parent = binding.ParentIndex < Candidate.Nodes.size() ? &Candidate.Nodes[binding.ParentIndex] : nullptr;
				if (!parent || parent->Generation != binding.Parent || parent->Ambiguous || !parent->Enabled || parent->Modal != modal)
					access.Interactive = false;
			}
			// Look up the exact target and a possible routed decorator in one
			// pass. Exact identity wins even when several decorators match.
			WuiTreeNode* node = nullptr;
			WuiTreeNode* decorated = nullptr;
			bool ambiguous = false;
			const auto candidates = Candidate.Index.equal_range(access.Id);
			for (auto it = candidates.first; it != candidates.second; ++it)
			{
				auto& other = Candidate.Nodes[it->second];
				if (other.Panel != access.Panel || other.Scope != binding.Scope || other.Edit != access.Edit) continue;
				if (other.Kind == access.Kind) { node = &other; break; }
				if (binding.Parent || !other.Routed || other.Button != 0 || other.Owner != binding.Owner) continue;
				if (decorated) ambiguous = true;
				decorated = &other;
			}
			if (!node && !ambiguous) node = decorated;
			if (!node)
			{
				// Legacy controls still need a generation for automation, but
				// their edges are handled exclusively by their original owner.
				auto& legacy = Candidate.Nodes.emplace_back();
				legacy.Id = access.Id;
				legacy.Panel = access.Panel;
				legacy.Kind = access.Kind;
				legacy.Edit = access.Edit;
				legacy.Scope = binding.Scope;
				legacy.Owner = binding.Owner;
				legacy.Parent = binding.Parent;
				legacy.Layer = access.Layer;
				legacy.Modal = access.Layer > 0 ? modal : 0;
				legacy.Enabled = access.Enabled && access.Interactive && access.Visible;
				legacy.HitRect = access.HitRect;
				AssignGeneration(legacy);
				Candidate.Index.emplace(legacy.Id, Candidate.Nodes.size() - 1);
				node = &legacy;
			}
			const auto range = Candidate.AccessIndex.equal_range(access.Id);
			for (auto it = range.first; it != range.second; ++it)
			{
				const auto& other = Candidate.Access[it->second];
				if (&other == &access || other.Panel != access.Panel || other.Kind != access.Kind || other.Edit != access.Edit) continue;
				if (Candidate.AccessBindings[it->second].Scope == node->Scope)
					node->Ambiguous = true;
			}
			if (node->Parent != binding.Parent || node->Owner != binding.Owner) access.Interactive = false;
			if (node->Routed) access.HitRect = IntersectRect(access.HitRect, node->HitRect);
			access.Visible &= access.HitRect.W > 0 && access.HitRect.H > 0;
			access.Generation = node->Generation;
			access.Mount = Mount;
			access.Frame = Candidate.Frame;
			if (node->Ambiguous || (modal && access.Layer == 0) || !access.Enabled || !node->Enabled || !access.Visible)
				access.Interactive = false;
		}
		Building = false;
		Ready = true;
	}

	void WuiTree::Present()
	{
		std::swap(Candidate, Presented);
		Ready = false;
	}
}
