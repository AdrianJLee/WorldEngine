#pragma once
#include "World/Renderer/Legacy/Gfx/UniformBufferSet.h"

#include <map>

namespace World
{
	/*
	Binding layout:
	  Pass / Global     : b0..b7
	  Material          : b8..b15
	  Object            : b16..b23
	Texture slots follow the same grouping:
	  Global textures   : t0..t7
	  Material textures : t8..t23
*/
	namespace DescriptorBindings
	{
		// ==========================================
		// ==========================================
		namespace UniformBuffers
		{
			namespace Pass
			{
				static constexpr uint32_t Camera = 0;           // b0: Camera (View/Projection)
				static constexpr uint32_t TextureIndices = 1;
				static constexpr uint32_t GlobalLighting = 2;   // b2: Global Lights / Environment Params
			}

			namespace Material
			{
				static constexpr uint32_t Properties = 8;
			}

			namespace Object
			{
				static constexpr uint32_t Transform = 16;
				static constexpr uint32_t EntityData = 17;
			}
		}

		// ==========================================
		// ==========================================
		namespace Textures
		{
			namespace Global
			{
				static constexpr uint32_t Environment = 0;
				static constexpr uint32_t ShadowMap = 1;
			}

			namespace Material
			{
				static constexpr uint32_t Albedo = 8;
				static constexpr uint32_t Normal = 9;
				static constexpr uint32_t MetallicRoughness = 10;
			}

			namespace Batching2D
			{
				static constexpr uint32_t BaseSlot = 0;
			}
		}
	}

	struct u_TextureData
	{
		uint32_t Index;
		uint32_t Padding[3];
	};

	class DescriptorSet
	{
	public:
		void AddUniformBufferSet(uint32_t binding, uint32_t size, uint32_t maxFrames = 3);

		Ref<UniformBufferSet> GetUniformBufferSet(uint32_t binding);

		void Bind(uint32_t frameIndex);
	private:
		// <binding, UniformBufferSet>
		std::map<uint32_t, Ref<UniformBufferSet>> m_UniformBuffers;

	};
}
