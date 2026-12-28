#pragma once

#include "World/UI/UiBinding.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiTimeline.h"

#include <map>
#include <unordered_map>
#include <utility>

namespace World::UI
{
	WLD_API const UiNodeInstance* FindUiNodeByKey(const UiScreen& screen, std::string_view key);

	// A page's live property values are applied to its own UiScreen. No other page,
	// source document or designer draft shares this storage.
	class UiFrameState
	{
	public:
		void Attach(UiScreen& screen, uint64_t instance);
		void Resolve(const UiBindingDataSource* runtime, const UiPropertyOverrideTable* animation = nullptr);

		uint64_t Instance = 0;
		bool Responsive = false;
		UiBindingTable Bindings;
		UiMotionState Motion;
		UiTimeline Timeline;
		UiPropertyOverrideTable ScriptOverrides;
		UiPropertyOverrideTable Overrides;

	private:
		// Rebuilt only on Attach. Resolve mutates Props, never the node vectors.
		std::unordered_map<std::string, UiNode*> m_Nodes;
		std::unordered_map<std::string, std::vector<UiProp>> m_Authored;
		std::map<std::pair<std::string, std::string>, std::string> m_LayoutBase;
	};
}
