#pragma once
#include "World/Renderer/Legacy/Gfx/UniformBuffer.h"

namespace World
{
	class UniformBufferSet
	{
	public:
		static Ref<UniformBufferSet> Create(uint32_t binding, int32_t size, uint32_t framesInFlight = 3);
	public:
		virtual ~UniformBufferSet() = default;

		virtual Ref<UniformBuffer> Get(uint32_t frame) = 0;

		virtual void SetData(const void* data, uint32_t size, uint32_t offset = 0) = 0;
	};
}