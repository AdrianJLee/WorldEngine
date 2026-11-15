#pragma once

#include "World/RHI/RhiCore.h"

namespace World::Rhi
{
	struct ShaderStageSource
	{
		ShaderStage Stage = ShaderStage::Vertex;
		std::string EntryPoint;
		std::vector<uint8_t> SpirV;
	};

	struct ShaderDesc
	{
		std::string DebugName;
		std::vector<ShaderStageSource> Stages;
	};

	class WLD_API Shader
	{
	public:
		virtual ~Shader() = default;
		virtual const ShaderDesc& GetDesc() const = 0;
	};
}
