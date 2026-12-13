#include "wldpch.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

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

	void WuiAccessibility::BeginFrame(const std::string& windowKey, glm::vec2 clientSize)
	{
		if (!m_Enabled)
			return;
		m_Window = windowKey;
		m_Panel.clear();
		m_ClientSize = clientSize;
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const WuiAccessNode& node) { return node.Window == windowKey; }), m_Nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::SetPanel(const std::string& panelId)
	{
		m_Panel = panelId;
	}

	void WuiAccessibility::ClearWindow(const std::string& windowKey)
	{
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const WuiAccessNode& node) { return node.Window == windowKey; }), m_Nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::ClearPanel(const std::string& windowKey, const std::string& panelId)
	{
		m_Nodes.erase(std::remove_if(m_Nodes.begin(), m_Nodes.end(),
			[&](const WuiAccessNode& node)
			{ return node.Window == windowKey && node.Panel == panelId; }), m_Nodes.end());
		RebuildLookup();
	}

	void WuiAccessibility::RebuildLookup()
	{
		m_Lookup.clear();
		for (size_t i = 0; i < m_Nodes.size(); ++i)
			m_Lookup[m_Nodes[i].Window][m_Nodes[i].Id] = i;
	}

	void WuiAccessibility::Register(const WuiAccessNode& node)
	{
		if (!m_Enabled || node.Id == 0)
			return;
		WuiAccessNode entry = node;
		if (m_Offset.x != 0.0f || m_Offset.y != 0.0f)
		{
			entry.Rect.X += m_Offset.x;
			entry.Rect.Y += m_Offset.y;
		}
		if (!entry.Localized)
		{
			entry.Label = LocalizeLiteral(entry.Label);
			entry.Value = LocalizeLiteral(entry.Value);
			entry.Tooltip = LocalizeLiteral(entry.Tooltip);
			entry.Localized = true;
		}
		if (m_ClientSize.x > 0.0f && m_ClientSize.y > 0.0f)
		{
			const float centerX = entry.Rect.X + entry.Rect.W * 0.5f;
			const float centerY = entry.Rect.Y + entry.Rect.H * 0.5f;
			entry.Visible = centerX >= 0.0f && centerY >= 0.0f
				&& centerX <= m_ClientSize.x && centerY <= m_ClientSize.y;
		}
		if (!entry.Visible)
			entry.Interactive = false;
		auto& winMap = m_Lookup[entry.Window];
		const auto found = winMap.find(entry.Id);
		if (found != winMap.end() && found->second < m_Nodes.size())
		{
			m_Nodes[found->second] = std::move(entry);
		}
		else
		{
			winMap[entry.Id] = m_Nodes.size();
			m_Nodes.push_back(std::move(entry));
		}
	}

	const WuiAccessNode* WuiAccessibility::Find(WuiId id) const
	{
		for (const WuiAccessNode& node : m_Nodes)
			if (node.Id == id)
				return &node;
		return nullptr;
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
		for (const WuiAccessNode& node : m_Nodes)
		{
			if (!wantedKind.empty() && node.Kind != wantedKind)
				continue;
			if (node.Label == wantedLabel)
				return &node;
		}
		return nullptr;
	}

	void WuiAccessibility::Clear()
	{
		m_Nodes.clear();
		m_Lookup.clear();
		m_Panel.clear();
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
