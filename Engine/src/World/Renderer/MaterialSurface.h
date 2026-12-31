#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/MaterialParams.h"
#include "World/Renderer/MaterialSurfaceContract.hlsli"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	enum class SurfaceShaderBackend : uint8_t
	{
		VulkanSpirV = 0,
		OpenGLSpirV = 1,
	};

	inline constexpr char kSurfaceShadowEntryPoint[] = "PSShadow";

	struct WLD_API SurfaceDiagnostic
	{
		std::string Severity;   // "error" | "warning"
		std::string Message;
		std::string File;
		uint32_t Line = 0;
		uint32_t Column = 0;
		bool InUserSource = false;
		uint32_t UserLine = 0;
		uint32_t UserColumn = 0;
	};

	//
	struct WLD_API SurfaceVertexStage
	{
		std::string EntryPoint;   // "VSMain" | "VSMainInstanced" | "VSMainSkinned"
		std::vector<uint8_t> Bytecode;
	};

	struct WLD_API SurfaceArtifact
	{
		std::vector<uint8_t> Bytecode;
		std::string CacheKey;
		std::string Backend;         // BackendName(backend)
		std::string EntryPoint;
		uint64_t SourceHash = 0;
		std::vector<SurfaceVertexStage> VertexStages;
		// Shares the author's Evaluate() and descriptor layout with PSMain,
		// but the shadow pass has just one colour attachment plus depth.
		std::vector<uint8_t> ShadowBytecode;

		const SurfaceVertexStage* FindVertexStage(const char* entryPoint) const
		{
			if (!entryPoint)
				return nullptr;
			for (const SurfaceVertexStage& stage : VertexStages)
			{
				if (stage.EntryPoint == entryPoint)
					return &stage;
			}
			return nullptr;
		}

		size_t ByteSize() const { return Bytecode.size(); }
	};

	static_assert(offsetof(SurfaceArtifact, Bytecode) == 0);
	static_assert(offsetof(SurfaceArtifact, CacheKey) == sizeof(SurfaceArtifact::Bytecode));
	static_assert(offsetof(SurfaceArtifact, Backend) == offsetof(SurfaceArtifact, CacheKey) + sizeof(std::string));
	static_assert(offsetof(SurfaceArtifact, EntryPoint) == offsetof(SurfaceArtifact, Backend) + sizeof(std::string));
	static_assert(offsetof(SurfaceArtifact, SourceHash) == offsetof(SurfaceArtifact, EntryPoint) + sizeof(std::string));
	static_assert(offsetof(SurfaceArtifact, VertexStages) == offsetof(SurfaceArtifact, SourceHash) + sizeof(uint64_t));
	static_assert(offsetof(SurfaceArtifact, ShadowBytecode) == offsetof(SurfaceArtifact, VertexStages) + sizeof(SurfaceArtifact::VertexStages));
	static_assert(sizeof(SurfaceArtifact) == offsetof(SurfaceArtifact, ShadowBytecode) + sizeof(SurfaceArtifact::ShadowBytecode));

	struct WLD_API SurfaceCompileResult
	{
		bool Success = false;
		bool CacheHit = false;
		SurfaceArtifact Artifact;
		std::vector<SurfaceDiagnostic> Diagnostics;
		std::string RawToolOutput;
		double ElapsedMilliseconds = 0.0;
		bool LastGoodAvailable = false;
	};

	//
	//
	class WLD_API MaterialSurfaceCompiler
	{
	public:
		static SurfaceCompileResult CompileSurface(const std::string& source, const std::string& permutationKey,
			SurfaceShaderBackend backend = SurfaceShaderBackend::VulkanSpirV,
			const std::vector<std::filesystem::path>& includeRoots = {});

		static SurfaceCompileResult CompileSurfaceWithParams(const std::string& source,
			const std::vector<MaterialParamDecl>& params, const std::string& permutationKey,
			SurfaceShaderBackend backend = SurfaceShaderBackend::VulkanSpirV,
			const std::vector<std::filesystem::path>& includeRoots = {});

		static std::vector<std::filesystem::path> ResolveDependencies(
			const std::string& source,
			const std::vector<std::filesystem::path>& includeRoots);

		static std::string DefaultSurfaceFunctionSource();
		static std::string WrapSurfaceSource(const std::string& userSource,
			SurfaceShaderBackend backend = SurfaceShaderBackend::VulkanSpirV);
		static std::string WrapSurfaceSourceWithParams(const std::string& userSource,
			const std::vector<MaterialParamDecl>& params,
			SurfaceShaderBackend backend = SurfaceShaderBackend::VulkanSpirV);
		static std::string BuildParamBlockSource(const std::vector<MaterialParamDecl>& params);
		static std::string ContractHeaderPath();

		static std::string ReflectionPath(const SurfaceArtifact& artifact);

		static bool LastGood(const std::string& permutationKey, SurfaceShaderBackend backend, SurfaceArtifact& out);
		static void ClearLastGood();

		static const char* BackendName(SurfaceShaderBackend backend);

		static size_t CacheHitCount();
		static size_t CacheMissCount();
		static size_t ToolInvocationCount();
		static void ResetCounters();
	};
}
