#pragma once

#include "World/RHI/RhiCore.h"

namespace World::Rhi
{
	struct TextureDesc
	{
		TextureType Type = TextureType::Texture2D;
		Format Format = Format::R8G8B8A8_UNORM;
		Extent3D Extent {};
		uint32_t MipLevels = 1;
		uint32_t ArrayLayers = 1;
		SampleCount Samples = SampleCount::Count1;
		uint32_t Usage = TextureUsageSampled;
		bool SynchronousUpload = false;
		std::string DebugName;
	};

	WLD_API uint64_t EstimateTextureBytes(const TextureDesc& desc);
	WLD_API uint64_t UnaccountedTextureCount();
	WLD_API uint64_t AccountedTextureCount();

	struct TextureViewDesc
	{
		Format Format = Format::Undefined;
		uint32_t BaseMipLevel = 0;
		uint32_t MipLevelCount = 1;
		uint32_t BaseArrayLayer = 0;
		uint32_t ArrayLayerCount = 1;
	};

	struct TextureMipUpload
	{
		uint32_t Mip = 0;
		const void* Data = nullptr;
		uint64_t Size = 0;
	};

	class WLD_API Texture
	{
	public:
		virtual ~Texture() = default;
		virtual const TextureDesc& GetDesc() const = 0;
		virtual void SetData(const void* data, uint64_t size, uint32_t layer = 0, uint32_t mip = 0) = 0;
		virtual void SetDataMips(const TextureMipUpload* mips, std::size_t count)
		{
			if (!mips)
				return;
			for (std::size_t index = 0; index < count; ++index)
				if (mips[index].Data && mips[index].Size > 0)
					SetData(mips[index].Data, mips[index].Size, 0, mips[index].Mip);
		}
	};
}
