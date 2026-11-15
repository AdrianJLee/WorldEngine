#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/VfxModule.h"

#include <string>
#include <vector>
#include <unordered_map>
#include <memory>

namespace World
{
	struct WLD_API VfxComputeShaderPackage
	{
		std::string SlangSource;
		std::string EmitterName;
		uint64_t SourceHash = 0;
		bool HasCustomCode = false;
	};

	class WLD_API VfxComputeGenerator
	{
	public:
		static std::string GenerateComputeShaderSource(
			const std::string& emitterName,
			const std::vector<VfxModule>& modules,
			const std::unordered_map<std::string, float>& userParamsFloat = {},
			const std::unordered_map<std::string, glm::vec4>& userParamsVec4 = {}
		);

		static bool ValidateAndCompile(const std::string& slangSource, std::string* outError = nullptr);
	};
}
