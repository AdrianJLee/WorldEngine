#include "wldpch.h"
#include "World/UI/UiFrameState.h"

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
		Motion.Reset();
		Bindings.Attach(screen);
		ScriptOverrides.Clear();
		Overrides.Clear();
		m_Nodes.clear();
		m_Authored.clear();
		screen.m_Document.ForEachNode([this](UiNode& node, const std::string&) {
			m_Nodes.emplace(node.Id, &node);
		});
	}

	void UiFrameState::Resolve(const UiBindingDataSource* runtime, const UiPropertyOverrideTable* animation)
	{
		UiPropertyOverrideTable next;
		if (runtime && Bindings.Count() > 0)
		{
			Bindings.Refresh(*runtime);
			for (const UiBinding& binding : Bindings.Entries())
			{
				std::string value;
				if (Bindings.Value(binding.NodeId, binding.Target, value))
					next.Set(binding.NodeId, binding.Target, std::move(value));
			}
		}
		for (const auto& entry : ScriptOverrides.Entries())
			next.Set(entry.NodeId, entry.Property, entry.Value);
		if (animation)
			for (const auto& entry : animation->Entries())
				next.Set(entry.NodeId, entry.Property, entry.Value);

		// Restore disappearing overrides, including props absent from the source.
		const auto set = [this](const UiPropertyOverride& entry, bool restore) {
			const auto found = m_Nodes.find(entry.NodeId);
			if (found == m_Nodes.end())
				return;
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
