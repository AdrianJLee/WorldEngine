#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Scene/Components.h"

#include <charconv>
#include <string_view>

namespace World::Editor::EntityDrop
{
	inline uint64_t SceneKey(const Scene& scene)
	{
		return (uint64_t(scene.GetSceneGeneration()) << 16) | scene.GetSceneSlot();
	}

	inline std::string Address(Entity entity)
	{
		return std::to_string(static_cast<uint32_t>(entity)) + ":" +
			std::to_string(static_cast<uint64_t>(entity.GetComponent<UUIDComponent>().ID));
	}

	// The source compares the entire payload again at release. The receiver
	// resolves the original handle and UUID in the original scene generation.
	inline std::string Payload(const Wui::WuiContext& ctx, Entity entity, uint64_t generation)
	{
		return "entity:" + std::to_string(SceneKey(*entity.GetScene())) + ":" + Address(entity) + ":"
			+ std::to_string(ctx.Mount()) + ":" + std::to_string(ctx.BindingScope()) + ":"
			+ std::to_string(generation) + ":" + ctx.PanelId() + ":" + ctx.WindowKey();
	}

	inline Entity Resolve(Scene& scene, std::string_view payload)
	{
		if (payload.substr(0, 7) != "entity:") return {};
		payload.remove_prefix(7);
		const auto read = [&](auto& value) {
			const auto end = payload.find(':');
			if (!end || end == std::string_view::npos) return false;
			const auto parsed = std::from_chars(payload.data(), payload.data() + end, value);
			if (parsed.ec != std::errc{} || parsed.ptr != payload.data() + end) return false;
			payload.remove_prefix(end + 1);
			return true;
		};
		uint64_t key, uuid, mount, scope, generation;
		uint32_t handle;
		if (!read(key) || key != SceneKey(scene) || !read(handle) || !read(uuid) || !uuid
			|| !read(mount) || !read(scope) || !read(generation) || !generation || payload.empty())
			return {};
		Entity entity(&scene, static_cast<entt::entity>(handle));
		if (!entity.IsValid() || scene.IsPendingDestroy(entity) || !entity.HasComponent<UUIDComponent>()
			|| static_cast<uint64_t>(entity.GetComponent<UUIDComponent>().ID) != uuid) return {};
		return entity;
	}

	// One conversion from design units to physical screen pixels at each end.
	// Re-check the native window on consumption in case a popup or move intervened.
	class Surface
	{
	public:
		Surface(Wui::WuiContext& ctx, PanelHost& host, const Scene& scene)
			: m_Context(ctx), m_Host(host), m_Scale(Wui::UiScale())
		{
			m_Ready = m_Scale > 0 && !ctx.WindowKey().empty() && !ctx.PanelId().empty()
				&& host.PanelWindowScreenOrigin(ctx, &m_Origin.x, &m_Origin.y);
			m_Prefix = std::to_string(ctx.Mount()) + ":" + std::to_string(ctx.BindingScope())
				+ ":" + std::to_string(SceneKey(scene)) + ":";
		}

		bool Ready() const { return m_Ready; }

		bool Deliver(glm::vec2 release, const std::string& payload) const
		{
			if (!m_Ready || m_Context.Modal() || m_Context.HasOpenPopup()) return false;
			const auto screen = m_Origin + release * m_Scale;
			const auto window = m_Host.PanelWindowAtScreen(screen.x, screen.y);
			return AssetDropBridge::Get().DeliverFromScreen(window, screen.x, screen.y, payload);
		}

		bool Take(const Wui::WuiRect& bounds, const char* sink, const std::string& key,
			const char* type, AssetDropBridge::Drop& drop) const
		{
			if (!m_Ready || m_Context.Modal() || m_Context.HasOpenPopup() || m_Host.IsReadOnlyMode()) return false;
			const auto hit = m_Context.ClippedRect(bounds);
			if (hit.W <= 0 || hit.H <= 0) return false;
			auto& bridge = AssetDropBridge::Get();
			const auto address = m_Prefix + key;
			bridge.Register(m_Context.WindowKey(), { m_Context.PanelId(), sink, address, type,
				m_Origin.x + hit.X * m_Scale, m_Origin.y + hit.Y * m_Scale, hit.W * m_Scale, hit.H * m_Scale });
			if (!bridge.PendingCount() || !bridge.TakeDrop(m_Context.PanelId(), sink, address, &drop)
				|| drop.Window != m_Context.WindowKey() || drop.Payload.rfind(type, 0) != 0
				|| m_Host.PanelWindowAtScreen(drop.X, drop.Y) != drop.Window) return false;
			drop.X = (drop.X - m_Origin.x) / m_Scale;
			drop.Y = (drop.Y - m_Origin.y) / m_Scale;
			return m_Context.IsHoveredAt(hit, { drop.X, drop.Y });
		}

	private:
		Wui::WuiContext& m_Context;
		PanelHost& m_Host;
		glm::vec2 m_Origin {};
		float m_Scale;
		std::string m_Prefix;
		bool m_Ready = false;
	};
}
