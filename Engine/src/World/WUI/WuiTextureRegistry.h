#pragma once

#include "World/RHI/Rhi.h"
#include "World/RHI/Rhi.h"

#include <cstdint>
#include <unordered_map>

namespace World::Wui
{
	class WLD_API WuiTextureRegistry
	{
	public:
		static WuiTextureRegistry& Get();

		WuiTextureRegistry();
		~WuiTextureRegistry();

		uint64_t Register(const Rhi::Handle<Rhi::Texture>& texture);
		void Update(uint64_t id, const Rhi::Handle<Rhi::Texture>& texture);
		Rhi::Handle<Rhi::Texture> Resolve(uint64_t id);
		void Clear();
		uint32_t Generation() const { return m_Generation; }
		uint32_t ContentRevision() const { return m_ContentRevision; }

	private:
		struct Entry
		{
			Rhi::Handle<Rhi::Texture> Texture;
		};
		uint64_t m_NextId = 1;
		uint32_t m_Generation = 0;
		uint32_t m_ContentRevision = 0;
		std::unordered_map<uint64_t, Entry> m_Textures;
		std::unordered_map<const void*, uint64_t> m_TextureIds;
	};
}
