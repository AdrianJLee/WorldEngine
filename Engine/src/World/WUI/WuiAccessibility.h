#pragma once

#include "World/Core/Export.h"
#include "World/WUI/WuiCore.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace World::Wui
{
	class WuiContext;

	struct WuiAccessNode
	{
		WuiId Id = 0;
		std::string Window;
		std::string Panel;
		std::string Kind;         // button/slider/combo/text-field/menu-item/...
		std::string Label;
		std::string Value;
		std::string Tooltip;
		WuiRect Rect;
		bool Enabled = true;
		bool Focused = false;
		bool Interactive = true;
		bool Visible = true;
		bool Localized = false;


		std::string Role;
		std::string States;
		std::string Actions;
		std::string Path;
		std::string Page;
		int Layer = 0;
		uint64_t Mount = 0;
		uint64_t Generation = 0;
		uint64_t Frame = 0;
		WuiRect HitRect {};
		std::array<uint64_t, 3> Edit {};
	};

	class WLD_API WuiAccessibility
	{
	public:
		static WuiAccessibility& Get();

		void SetEnabled(bool enabled) { m_Enabled = enabled; if (!enabled) Clear(); }
		bool Enabled() const { return m_Enabled; }
		void BeginFrame(const std::string& windowKey, glm::vec2 clientSize = { 0.0f, 0.0f });
		void SetPanel(const std::string& panelId);
		void ClearWindow(const std::string& windowKey);
		void ClearPanel(const std::string& windowKey, const std::string& panelId);
		void Register(const WuiAccessNode& node);
		// Scope registrations to an input surface in the current candidate.
		// Restore the returned generation after painting its children.
		uint64_t SetInputParent(uint64_t generation);
		// Offsets node rects registered from here on (e.g. script UI drawn inside the editor viewport).
		void SetRegistrationOffset(glm::vec2 offset) { m_Offset = offset; }
		glm::vec2 RegistrationOffset() const { return m_Offset; }

		const std::vector<WuiAccessNode>& Nodes() const { return m_Nodes; }
		const WuiAccessNode* Find(WuiId id) const;
		const WuiAccessNode* FindByLabel(const std::string& label, const std::string& kind = std::string()) const;
		void Clear();
		bool CanInvoke(const WuiAccessNode& node, glm::vec2 point, int button) const;

		std::string Serialize() const;

		const std::string& CurrentWindow() const { return m_Window; }
		const std::string& CurrentPanel() const { return m_Panel; }

	private:
		friend class WuiContext;
		void BeginCandidate(WuiContext& context);
		void EndCandidate(const WuiContext& context);
		void Publish(const WuiContext& context);
		void Detach(const WuiContext& context);
		struct Registration
		{
			WuiContext* Context = nullptr;
			std::string Window, Panel;
			glm::vec2 ClientSize {}, Offset {};
		};
		std::vector<Registration> m_Parents;
		WuiContext* m_Building = nullptr;
		std::unordered_map<uint64_t, const WuiContext*> m_Published;
		void RebuildLookup();
		std::vector<WuiAccessNode> m_Nodes;
		std::unordered_multimap<WuiId, size_t> m_Lookup;
		std::string m_Window;
		std::string m_Panel;
		glm::vec2 m_ClientSize { 0.0f, 0.0f };
		glm::vec2 m_Offset { 0.0f, 0.0f };
		bool m_Enabled = false;
	};
}
