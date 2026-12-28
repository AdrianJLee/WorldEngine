#pragma once

#include "World/Core/Export.h"
#include "World/RHI/RhiShader.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace World
{
	struct UiMaterialProgram
	{
		std::string Key;
		Rhi::ShaderStageSource Vertex, Fragment;
	};

	// Dedicated UI surface function. Never passes through the 3D surface contract.
	class WLD_API UiMaterialCompiler
	{
	public:
		static std::string Starter();
		static std::string SourceKey(std::string_view source);
		static bool Compile(const std::string& source, std::shared_ptr<const UiMaterialProgram>& out,
			std::string* error = nullptr);
		static bool Load(const std::string& artifact, std::shared_ptr<const UiMaterialProgram>& out,
			std::string* error = nullptr);
		static bool Bake(const std::string& source, const std::filesystem::path& archive,
			std::string& artifact, std::string* error = nullptr);
	};
}
