#include "wldpch.h"
#include "World/UI/UiFrameState.h"
#include "World/UI/UiResponsive.h"

#include <algorithm>

namespace World::UI
{
	const UiNodeInstance* FindUiNodeByKey(const UiScreen& screen, std::string_view key)
	{
		if (key.empty())
			return nullptr;
		for (const auto& node : screen.Nodes())
		{
			const std::string& stable = node.Source && !node.Source->NodeKey.empty()
				? node.Source->NodeKey : node.Id;
			if (stable == key)
				return &node;
		}
		return nullptr;
	}

	void UiFrameState::Attach(UiScreen& screen, uint64_t instance)
	{
		Instance = instance;
		Responsive = HasUiResponsiveRules(screen.Document());
		Motion.Reset();
		Timeline.Attach(screen.Document());
		Bindings.Attach(screen);
		ScriptOverrides.Clear();
		Overrides.Clear();
		m_Nodes.clear();
		m_Authored.clear();
		m_LayoutBase.clear();
		screen.m_Document.ForEachNode([this](UiNode& node, const std::string&) {
			m_Nodes.emplace(node.Id, &node);
		});
	}

	void UiFrameState::Resolve(const UiBindingDataSource* runtime, const UiPropertyOverrideTable* animation)
	{
		// Restore disappearing overrides, including props absent from the source.
		const auto set = [this](const UiPropertyOverride& entry, bool restore) {
			const auto found = m_Nodes.find(entry.NodeId);
			if (found == m_Nodes.end())
				return;
			if (entry.Property.rfind("layout.", 0) == 0)
			{
				const auto key = std::make_pair(entry.NodeId, entry.Property);
				auto original = m_LayoutBase.find(key);
				if (!restore && original == m_LayoutBase.end())
				{
					UiTimelineField field;
					if (DescribeUiTimelineField(*found->second, entry.Property, field) && field.Layout)
						original = m_LayoutBase.emplace(key, field.Value).first;
				}
				if (original != m_LayoutBase.end())
				{
					ApplyUiTimelineLayout(*found->second, entry.Property, restore ? original->second : entry.Value);
					return;
				}
			}
			auto& props = found->second->Props;
			const auto original = m_Authored.try_emplace(entry.NodeId, props).first;
			const auto matches = [&](const UiProp& prop) { return prop.Name == entry.Property; };
			const auto live = std::find_if(props.begin(), props.end(), matches);
			if (restore)
			{
				const auto& authored = original->second;
				const auto source = std::find_if(authored.begin(), authored.end(), matches);
				if (live != props.end())
				{
					if (source != authored.end())
						live->Value = source->Value;
					else
						props.erase(live);
				}
			}
			else if (live != props.end())
				live->Value = entry.Value;
			else
				props.push_back({ entry.Property, entry.Value });
		};

		// An unchanged script-only HUD already has the exact input table for
		// Compose. Keep advancing transitions and tracks, but avoid rebuilding
		// that table and doing two full rounds of linear property lookups.
		const bool hasBindings = runtime && Bindings.Count() > 0;
		const auto& script = ScriptOverrides.Entries();
		const auto& live = Overrides.Entries();
		if (!hasBindings && (!animation || animation->Empty()) && script.size() == live.size()
			&& std::equal(script.begin(), script.end(), live.begin(), [](const auto& a, const auto& b) {
				return a.NodeId == b.NodeId && a.Property == b.Property && a.Value == b.Value;
			}))
		{
			Timeline.Compose(Overrides);
			// Compose uses Set, which updates in place or appends a new field.
			for (size_t i = 0; i < live.size(); ++i)
				if (i >= script.size() || live[i].Value != script[i].Value)
					set(live[i], false);
			return;
		}

		UiPropertyOverrideTable next;
		if (hasBindings)
		{
			Bindings.Refresh(*runtime);
			for (const UiBinding& binding : Bindings.Entries())
			{
				std::string value;
				if (Bindings.Value(binding.NodeId, binding.Target, value))
					next.Set(binding.NodeId, binding.Target, std::move(value));
			}
		}
		if (next.Empty())
			next = ScriptOverrides;
		else
			for (const auto& entry : script)
				next.Set(entry.NodeId, entry.Property, entry.Value);
		if (animation)
			for (const auto& entry : animation->Entries())
				next.Set(entry.NodeId, entry.Property, entry.Value);
		Timeline.Compose(next);

		for (const auto& entry : Overrides.Entries())
			if (!next.Find(entry.NodeId, entry.Property))
				set(entry, true);
		for (const auto& entry : next.Entries())
		{
			const auto* previous = Overrides.Find(entry.NodeId, entry.Property);
			if (!previous || *previous != entry.Value)
				set(entry, false);
		}
		Overrides = std::move(next);
	}
}
