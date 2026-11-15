#include "wldpch.h"
#include "World/WUI/WuiTextureRegistry.h"

#include "World/Renderer/Renderer.h"

namespace World::Wui
{
	WuiTextureRegistry& WuiTextureRegistry::Get()
	{
		static WuiTextureRegistry registry;
		return registry;
	}

	WuiTextureRegistry::WuiTextureRegistry()
	{
		Renderer::RegisterDeviceReleaseHook(this, [this] { Clear(); });
	}

	WuiTextureRegistry::~WuiTextureRegistry()
	{
		Renderer::UnregisterDeviceReleaseHook(this);
	}

	uint64_t WuiTextureRegistry::Register(const Rhi::Handle<Rhi::Texture>& texture)
	{
		if (!texture)
			return 0;
		const auto existing = m_TextureIds.find(texture.get());
		if (existing != m_TextureIds.end())
			return existing->second;
		const uint64_t id = m_NextId++;
		m_Textures[id] = { texture };
		m_TextureIds[texture.get()] = id;
		++m_ContentRevision;
		return id;
	}

	void WuiTextureRegistry::Update(uint64_t id, const Rhi::Handle<Rhi::Texture>& texture)
	{
		if (id == 0)
			return;
		const auto it = m_Textures.find(id);
		if (it == m_Textures.end())
			return;
		if (texture && it->second.Texture.get() == texture.get())
			return;
		if (it->second.Texture)
			m_TextureIds.erase(it->second.Texture.get());
		it->second.Texture = texture;
		if (texture)
			m_TextureIds[texture.get()] = id;
		++m_ContentRevision;
	}

	Rhi::Handle<Rhi::Texture> WuiTextureRegistry::Resolve(uint64_t id)
	{
		if (id == 0)
			return nullptr;
		const auto it = m_Textures.find(id);
		if (it == m_Textures.end())
			return nullptr;
		return it->second.Texture;
	}

	void WuiTextureRegistry::Clear()
	{
		m_Textures.clear();
		m_TextureIds.clear();
		++m_Generation;
		++m_ContentRevision;
	}
}
