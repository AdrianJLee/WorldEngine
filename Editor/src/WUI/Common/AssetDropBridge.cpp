#include "WUI/Common/EditorPanel.h"
#include "World/Core/Log.h"
#include <algorithm>

namespace World::Editor
{
	AssetDropBridge& AssetDropBridge::Get()
	{
		static AssetDropBridge bridge;
		return bridge;
	}

	void AssetDropBridge::BeginFrame(uint64_t frame)
	{
		m_Frame = frame;
		const auto expired = [frame](const auto& item) {
			return item.Frame > frame || frame - item.Frame > kTargetLifetimeFrames;
		};
		m_Targets.erase(std::remove_if(m_Targets.begin(), m_Targets.end(), expired), m_Targets.end());
		m_Pending.erase(std::remove_if(m_Pending.begin(), m_Pending.end(), expired), m_Pending.end());
	}

	void AssetDropBridge::Register(const std::string& window, Target target)
	{
		if (window.empty() || target.Owner.empty() || target.W <= 0 || target.H <= 0)
			return;
		target.Window = window;
		target.Frame = m_Frame;
		for (Target& existing : m_Targets)
		{
			if (existing.Window == window && existing.Owner == target.Owner && existing.Sink == target.Sink
				&& existing.Key == target.Key && existing.PayloadPrefix == target.PayloadPrefix)
			{
				existing = std::move(target);
				return;
			}
		}
		m_Targets.push_back(std::move(target));
	}

	bool AssetDropBridge::DeliverFromScreen(const std::string& window, float x, float y, const std::string& payload)
	{
		if (window.empty()) return false;
		// The source may be drawn before the destination. Only use the previous
		// frame if there is no current hit in the actual destination window.
		const Target* hit = nullptr;
		for (const auto& target : m_Targets)
		{
			if (target.Window != window || !target.Contains(x, y) ||
				(!target.PayloadPrefix.empty() && payload.rfind(target.PayloadPrefix, 0) != 0))
				continue;
			if (!hit || target.Frame >= hit->Frame) hit = &target;
		}
		if (!hit) return false;
		m_Pending.push_back({hit->Owner, hit->Sink, hit->Key, payload, m_Frame, window, x, y});
		WLD_CORE_INFO("[wui-drop] bridge '{0}' -> panel '{1}' ({2}:{3})", payload, hit->Owner, hit->Sink, hit->Key);
		return true;
	}

	bool AssetDropBridge::TakeDrop(const std::string& owner, const std::string& sink,
		const std::string& key, Drop* out)
	{
		for (auto it = m_Pending.begin(); it != m_Pending.end(); )
		{
			if (it->Owner != owner || it->Sink != sink || (!key.empty() && it->Key != key))
			{
				++it;
				continue;
			}
			// A move, popup, scroll or detach may have invalidated the old
			// rectangle. Require the consumer to have registered it again.
			const bool valid = std::any_of(m_Targets.begin(), m_Targets.end(), [&](const Target& target) {
				return target.Frame == m_Frame && target.Window == it->Window &&
					target.Owner == owner && target.Sink == sink && target.Key == it->Key &&
					(target.PayloadPrefix.empty() || it->Payload.rfind(target.PayloadPrefix, 0) == 0) &&
					target.Contains(it->X, it->Y);
			});
			if (valid && out) *out = std::move(*it);
			it = m_Pending.erase(it);
			if (valid) return true;
		}
		return false;
	}
}
