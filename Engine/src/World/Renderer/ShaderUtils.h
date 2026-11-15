#pragma once
#include "World/Core/Export.h"
#include "World/RHI/RhiShader.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace World
{
	//
	//
	//
	class WLD_API ShaderCompiler
	{
	public:
		static std::vector<char> CompileOrLoad(const std::string& hlslPath, const std::string& entryPoint, const std::string& profile);
		static Rhi::ShaderStageSource CompileStage(Rhi::ShaderStage stage, const std::string& hlslPath,
			const std::string& entryPoint, const std::string& profile);

		static bool TryCompileOrLoad(const std::string& hlslPath, const std::string& entryPoint,
			const std::string& profile, std::vector<char>& out, std::string* error = nullptr);
		static bool TryCompileStage(Rhi::ShaderStage stage, const std::string& hlslPath,
			const std::string& entryPoint, const std::string& profile,
			Rhi::ShaderStageSource& out, std::string* error = nullptr);

		using ArtifactResolver = std::function<bool(const std::string& logicalPath, std::vector<uint8_t>& out)>;
		static void SetArtifactResolver(ArtifactResolver resolver);
		static void ClearArtifactResolver();
		static std::string ArtifactLogicalPath(const std::string& hlslPath, const std::string& entryPoint, bool vulkan);

		static const std::string& SlangcPath();

		static size_t CookedHitCount();
		static size_t CacheHitCount();
		static size_t ToolInvocationCount();
		static void ResetCounters();

		struct BakeResult
		{
			size_t Shaders = 0;
			size_t Artifacts = 0;
			size_t Failed = 0;
			std::string Error;
		};
		static BakeResult BakeDirectory(const std::filesystem::path& sourceDir,
			const std::filesystem::path& outputDir);

		static BakeResult BakeDistributionTargets(const std::filesystem::path& sourceDir,
			const std::filesystem::path& outputDir);

	private:
		enum class CompileFailure
		{
			None = 0,
			SourceMissing,
			ToolFailure,
			EmptyModule,
			GlUnavailable,
		};
		static bool CompileCore(const std::string& hlslPath, const std::string& entryPoint,
			const std::string& profile, std::vector<char>& out, CompileFailure& failure, std::string& error);
		static bool EnsureModule(const std::filesystem::path& sourceAbs, const std::string& entryPoint,
			const std::string& profile, bool glTarget, std::string& outPath, std::string& error);
		static bool TryLoadGlSpirVStage(const std::string& hlslPath, const std::string& entryPoint,
			const std::string& profile, std::vector<uint8_t>& out, std::string& reason);

		static std::vector<char> ReadBinaryFile(const std::string& filename);

		static const std::string cacheDirAbsPath;
	};
}
