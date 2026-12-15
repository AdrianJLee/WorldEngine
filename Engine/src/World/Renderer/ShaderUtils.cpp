#include "World/Renderer/ShaderUtils.h"

#include "World/Renderer/Renderer.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		constexpr uint32_t kCacheVersion = 2;

		//  - OpenGL:`<stage>_5_0+spirv_1_0` + `-fvk-use-gl-layout` —— ARB_gl_spirv
		enum class ShaderTarget
		{
			Vulkan = 0,
			OpenGL = 1,
		};

		const char* TargetName(ShaderTarget target)
		{
			return target == ShaderTarget::OpenGL ? "opengl" : "vulkan";
		}

		std::string StagePrefix(const std::string& d3dProfile)
		{
			const size_t underscore = d3dProfile.find('_');
			return underscore == std::string::npos ? d3dProfile : d3dProfile.substr(0, underscore);
		}

		std::string ProfileForTarget(ShaderTarget target, const std::string& d3dProfile)
		{
			if (target == ShaderTarget::Vulkan)
				return d3dProfile;
			return StagePrefix(d3dProfile) + "_5_0+spirv_1_0";
		}

		std::atomic<size_t> s_CookedHits { 0 };
		std::atomic<size_t> s_CacheHits { 0 };
		std::atomic<size_t> s_ToolInvocations { 0 };

		ShaderCompiler::ArtifactResolver s_Resolver;

		uint64_t Fnv1a64(const void* data, size_t size)
		{
			uint64_t hash = 14695981039346656037ULL;
			const auto* bytes = static_cast<const uint8_t*>(data);
			for (size_t i = 0; i < size; ++i)
			{
				hash ^= bytes[i];
				hash *= 1099511628211ULL;
			}
			return hash;
		}

		uint64_t Fnv1a64String(const std::string& text)
		{
			return Fnv1a64(text.data(), text.size());
		}

		std::string Hex(uint64_t value)
		{
			char buffer[24];
			std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
			return buffer;
		}

		uint64_t Mix(uint64_t hash, const std::string& text)
		{
			hash ^= Fnv1a64String(text);
			hash *= 1099511628211ULL;
			return hash;
		}

		uint64_t ToolIdentity(const std::string& toolPath)
		{
			std::error_code ec;
			const uint64_t size = static_cast<uint64_t>(fs::file_size(toolPath, ec));
			return ec ? 0 : size;
		}

		std::vector<char> ReadAllBytes(const std::string& filename)
		{
			std::ifstream file(filename, std::ios::ate | std::ios::binary);
			if (!file.is_open())
				return {};
			const size_t fileSize = static_cast<size_t>(file.tellg());
			if (fileSize == 0)
				return {};
			std::vector<char> buffer(fileSize);
			file.seekg(0);
			file.read(buffer.data(), static_cast<std::streamsize>(fileSize));
			return buffer;
		}

		std::string StemOf(const std::string& hlslPath)
		{
			return fs::path(hlslPath).stem().string();
		}

		bool RunTool(const std::string& exe, const std::string& arguments, int& exitCode)
		{
			if (exe.empty())
			{
				exitCode = -1;
				return false;
			}
#ifdef _WIN32
			std::string commandLine = "\"" + exe + "\" " + arguments;
			STARTUPINFOA startup {};
			startup.cb = sizeof(startup);
			PROCESS_INFORMATION process {};
			if (!CreateProcessA(exe.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
				0, nullptr, nullptr, &startup, &process))
			{
				exitCode = -1;
				return false;
			}
			WaitForSingleObject(process.hProcess, INFINITE);
			DWORD code = 0;
			GetExitCodeProcess(process.hProcess, &code);
			CloseHandle(process.hProcess);
			CloseHandle(process.hThread);
			exitCode = static_cast<int>(code);
			return true;
#else
			const std::string commandLine = "\"" + exe + "\" " + arguments;
			exitCode = std::system(commandLine.c_str());
			return true;
#endif
		}

		void LogCookedHit(const std::string& logical, size_t size)
		{
			static std::mutex mutex;
			static std::set<std::string> reported;
			std::lock_guard<std::mutex> lock(mutex);
			if (!reported.insert(logical).second)
				return;
			if (Log::GetCoreLogger())
				WLD_CORE_INFO("[Shader] cooked artifact hit: {0} ({1} bytes)", logical, size);
		}

		void LogOnce(const std::string& key, const char* level, const std::string& message)
		{
			static std::mutex mutex;
			static std::set<std::string> reported;
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (!reported.insert(key).second)
					return;
			}
			if (!Log::GetCoreLogger())
				return;
			if (std::strcmp(level, "error") == 0)
				WLD_CORE_ERROR("{0}", message);
			else if (std::strcmp(level, "warn") == 0)
				WLD_CORE_WARN("{0}", message);
			else
				WLD_CORE_INFO("{0}", message);
		}

		//
		std::string ResolveSlangc()
		{
#ifdef WLD_SLANG_DIR
			const fs::path toolDir(WLD_SLANG_DIR);
			const fs::path candidate = toolDir / "slangc.exe";
			std::error_code ec;
			if (fs::is_regular_file(candidate, ec))
				return candidate.string();
			if (Log::GetCoreLogger())
			{
				WLD_CORE_ERROR("[shader] slangc.exe not found at '{0}' (WLD_SLANG_DIR). "
					"Run tools/agents/update-slang-tool.ps1, or configure with -DWLD_SLANG_DIR=<dir>.",
					candidate.string());
			}
#else
			if (Log::GetCoreLogger())
			{
				WLD_CORE_ERROR("[shader] built without WLD_SLANG_DIR: no shader compiler directory is "
					"configured. Reconfigure with -DWLD_SLANG_DIR=<dir containing slangc.exe>.");
			}
#endif
			return {};
		}

		bool SpirvLooksValid(const std::vector<uint8_t>& bytes)
		{
			if (bytes.size() < 20 || (bytes.size() % 4) != 0)
				return false;
			uint32_t magic = 0;
			std::memcpy(&magic, bytes.data(), sizeof(magic));
			return magic == 0x07230203u;
		}

		bool SpirvHasSeparateSamplerType(const std::vector<uint8_t>& bytes)
		{
			if (!SpirvLooksValid(bytes))
				return false;
			const size_t words = bytes.size() / 4;
			for (size_t offset = 5; offset < words;)
			{
				uint32_t word = 0;
				std::memcpy(&word, bytes.data() + offset * 4, sizeof(word));
				const uint32_t wordCount = word >> 16;
				if (wordCount == 0)
					break;
				if ((word & 0xFFFFu) == 26u)
					return true;
				offset += wordCount;
			}
			return false;
		}

		// Slang's SPIR-V backend lowers SV_VertexID to Vulkan VertexIndex,
		// even for -fvk-use-gl-layout. ARB_gl_spirv requires VertexId. Some
		// drivers accept the wrong decoration but supply zero for every vertex,
		// collapsing per-vertex SSBO reads (motion, tangents, colour) to slot 0.
		// Adapt the in-memory GL module, leaving raw Slang cache files and
		// Vulkan untouched. Idempotent for packages already cooked this way.
		template<typename Byte>
		bool AdaptGlVertexId(std::vector<Byte>& module, const std::string& name, std::string& reason)
		{
			static_assert(sizeof(Byte) == 1);
			constexpr uint32_t opDecorate = 71, builtIn = 11, vertexIndex = 42, vertexId = 5;
			const size_t words = module.size() / sizeof(uint32_t);
			for (size_t i = 5; i < words; )
			{
				auto* op = module.data() + i * sizeof(uint32_t);
				uint32_t header;
				std::memcpy(&header, op, sizeof(header));
				const uint32_t count = header >> 16;
				if (count == 0 || count > words - i)
				{
					reason = "invalid SPIR-V instruction in GL vertex module: " + name;
					return false;
				}
				if ((header & 0xffffu) == opDecorate && count == 4)
				{
					uint32_t decoration[2];
					std::memcpy(decoration, op + 8, sizeof(decoration));
					if (decoration[0] == builtIn && decoration[1] == vertexIndex)
						std::memcpy(op + 12, &vertexId, sizeof(vertexId));
				}
				i += count;
			}
			return true;
		}

		bool SpirvIsGlIngestable(const std::vector<char>& bytes, std::string& reason)
		{
			if (bytes.size() < 20 || (bytes.size() % 4) != 0)
			{
				reason = "not a SPIR-V module (bad size)";
				return false;
			}
			uint32_t magic = 0;
			std::memcpy(&magic, bytes.data(), sizeof(magic));
			if (magic != 0x07230203u)
			{
				reason = "not a SPIR-V module (bad magic)";
				return false;
			}
			uint32_t version = 0;
			std::memcpy(&version, bytes.data() + 4, sizeof(version));
			if (version != 0x00010000u)
			{
				char text[96] = {};
				std::snprintf(text, sizeof(text), "SPIR-V version word 0x%08x is not 1.0 "
					"(ARB_gl_spirv needs 1.0)", version);
				reason = text;
				return false;
			}
			const std::vector<uint8_t> asBytes(bytes.begin(), bytes.end());
			if (SpirvHasSeparateSamplerType(asBytes))
			{
				reason = "module declares OpTypeSampler (GL needs the combined `Sampler2D` form)";
				return false;
			}
			return true;
		}

		// Both cook passes use the engine convention: top-level functions named
		// VS*, PS* or CS*. Multiple compute kernels and fullscreen passes need
		// not have a "Main" entry. Ignore stage names in comments and call sites.
		std::vector<std::string> DiscoverEntryPoints(std::string_view source)
		{
			std::vector<std::string> entries;
			std::string_view candidate;
			int depth = 0;
			bool previousIdentifier = false;
			for (size_t i = 0; i < source.size();)
			{
				const char c = source[i++];
				if (std::isspace(static_cast<unsigned char>(c))) continue;
				if (c == '#' || (c == '/' && i < source.size() && source[i] == '/'))
				{
					i = source.find('\n', i);
					continue;
				}
				if (c == '/' && i < source.size() && source[i] == '*')
				{
					const auto end = source.find("*/", i + 1);
					if (end == std::string_view::npos) break;
					i = end + 2;
					continue;
				}
				if (c == '"' || c == '\'')
				{
					while (i < source.size())
					{
						const char q = source[i++];
						if (q == c) break;
						if (q == '\\' && i < source.size()) ++i;
					}
				}
				if (depth == 0 && (std::isalpha(static_cast<unsigned char>(c)) || c == '_'))
				{
					const size_t start = i - 1;
					while (i < source.size() && (std::isalnum(static_cast<unsigned char>(source[i])) || source[i] == '_'))
						++i;
					const auto token = source.substr(start, i - start);
					candidate = previousIdentifier && token.size() > 2 && token[1] == 'S' &&
						(c == 'C' || c == 'V' || c == 'P') ? token : std::string_view{};
					previousIdentifier = true;
					continue;
				}
				if (c == '(' && !candidate.empty() && std::find(entries.begin(), entries.end(), candidate) == entries.end())
					entries.emplace_back(candidate);
				if (c == '(' || c == '{' || c == '[') ++depth;
				if (c == ')' || c == '}' || c == ']') depth = std::max(0, depth - 1);
				candidate = {};
				previousIdentifier = false;
			}
			return entries;
		}

		const char* ProfileForEntry(const std::string& entryPoint)
		{
			if (entryPoint.rfind("CS", 0) == 0) return "cs_6_0";
			return entryPoint.rfind("VS", 0) == 0 ? "vs_6_0" : "ps_6_0";
		}

		bool IsShaderSourceExtension(const std::filesystem::path& path)
		{
			return path.extension() == ".slang";
		}

		bool GlSpirVModulesAvailable()
		{
			if (Renderer::GetAPI() != RendererAPI::API::OpenGL)
				return false;
			const Rhi::Handle<Rhi::Device> device = Renderer::GetDevice();
			return device && device->GetCapabilities().SpirVShaderModules;
		}
	}

	const std::string ShaderCompiler::cacheDirAbsPath = WLD_INTERMEDIATE_DIR + std::string("ShaderCache/");

	std::string ShaderCompiler::ArtifactLogicalPath(const std::string& hlslPath, const std::string& entryPoint, bool vulkan)
	{
		return std::string("shaders/") + StemOf(hlslPath) + "." + entryPoint + (vulkan ? ".spv" : ".gl.spv");
	}

	const std::string& ShaderCompiler::SlangcPath()
	{
		static const std::string resolved = ResolveSlangc();
		return resolved;
	}

	void ShaderCompiler::SetArtifactResolver(ArtifactResolver resolver)
	{
		s_Resolver = std::move(resolver);
	}

	void ShaderCompiler::ClearArtifactResolver()
	{
		s_Resolver = nullptr;
	}

	size_t ShaderCompiler::CookedHitCount() { return s_CookedHits.load(std::memory_order_relaxed); }
	size_t ShaderCompiler::CacheHitCount() { return s_CacheHits.load(std::memory_order_relaxed); }
	size_t ShaderCompiler::ToolInvocationCount() { return s_ToolInvocations.load(std::memory_order_relaxed); }

	void ShaderCompiler::ResetCounters()
	{
		s_CookedHits.store(0, std::memory_order_relaxed);
		s_CacheHits.store(0, std::memory_order_relaxed);
		s_ToolInvocations.store(0, std::memory_order_relaxed);
	}

	bool ShaderCompiler::CompileCore(const std::string& hlslPath, const std::string& entryPoint,
		const std::string& profile, std::vector<char>& out, CompileFailure& failure, std::string& error)
	{
		failure = CompileFailure::None;
		error.clear();
		out.clear();

		if (Renderer::GetAPI() == RendererAPI::API::Vulkan)
		{
			const std::string logical = ArtifactLogicalPath(hlslPath, entryPoint, true);
			if (s_Resolver)
			{
				std::vector<uint8_t> bytes;
				if (s_Resolver(logical, bytes) && !bytes.empty())
				{
					s_CookedHits.fetch_add(1, std::memory_order_relaxed);
					LogCookedHit(logical, bytes.size());
					out.assign(bytes.begin(), bytes.end());
					return true;
				}
			}

			std::error_code ec;
			const fs::path sourceAbs = fs::absolute(fs::path(WLD_WORLD_DIR) / hlslPath, ec);
			if (ec || !fs::is_regular_file(sourceAbs, ec))
			{
				failure = CompileFailure::SourceMissing;
				error = "no cooked artifact '" + logical + "' and no source in the content tree: " + hlslPath;
				return false;
			}

			std::string modulePath;
			std::string moduleError;
			if (!EnsureModule(sourceAbs, entryPoint, profile, /*glTarget*/ false, modulePath, moduleError))
			{
				failure = CompileFailure::ToolFailure;
				error = moduleError;
				return false;
			}
			std::vector<char> bytes = ReadBinaryFile(modulePath);
			if (bytes.empty())
			{
				failure = CompileFailure::EmptyModule;
				error = "compiled module is empty: " + modulePath;
				return false;
			}
			out = std::move(bytes);
			return true;
		}

		std::vector<uint8_t> spirv;
		std::string reason;
		if (TryLoadGlSpirVStage(hlslPath, entryPoint, profile, spirv, reason))
		{
			out.assign(spirv.begin(), spirv.end());
			return true;
		}
		failure = CompileFailure::GlUnavailable;
		error = reason;
		return false;
	}

	std::vector<char> ShaderCompiler::CompileOrLoad(const std::string& hlslPath, const std::string& entryPoint,
		const std::string& profile)
	{
		std::vector<char> bytes;
		CompileFailure failure = CompileFailure::None;
		std::string error;
		if (CompileCore(hlslPath, entryPoint, profile, bytes, failure, error))
			return bytes;

		if (Renderer::GetAPI() == RendererAPI::API::Vulkan)
		{
			if (failure == CompileFailure::SourceMissing)
			{
				WLD_CORE_ERROR("Shader '{0}' has no cooked artifact ('{1}') and no source in the content tree.",
					hlslPath, ArtifactLogicalPath(hlslPath, entryPoint, true));
				WLD_CORE_ASSERT(false, "Shader source missing and no cooked artifact available");
				return {};
			}
			if (failure == CompileFailure::ToolFailure)
			{
				WLD_CORE_ERROR("Shader '{0}' ({1}) compile failed: {2}", hlslPath, entryPoint, error);
				WLD_CORE_ASSERT(false, "Shader compilation failed");
				return {};
			}
			return {};
		}

		WLD_CORE_ERROR("Shader '{0}' ({1}): no GL SPIR-V module available: {2}", hlslPath, entryPoint, error);
		WLD_CORE_ASSERT(false, "GL shader stage has no SPIR-V module");
		return {};
	}

	bool ShaderCompiler::TryCompileOrLoad(const std::string& hlslPath, const std::string& entryPoint,
		const std::string& profile, std::vector<char>& out, std::string* error)
	{
		CompileFailure failure = CompileFailure::None;
		std::string reason;
		if (CompileCore(hlslPath, entryPoint, profile, out, failure, reason))
			return true;
		if (error)
			*error = reason.empty() ? std::string("shader compilation failed") : reason;
		return false;
	}

	Rhi::ShaderStageSource ShaderCompiler::CompileStage(Rhi::ShaderStage stage, const std::string& hlslPath,
		const std::string& entryPoint, const std::string& profile)
	{
		Rhi::ShaderStageSource out;
		out.Stage = stage;
		out.EntryPoint = entryPoint;

		if (Renderer::GetAPI() == RendererAPI::API::Vulkan)
		{
			const std::vector<char> bytes = CompileOrLoad(hlslPath, entryPoint, profile);
			out.SpirV.assign(bytes.begin(), bytes.end());
			return out;
		}

		std::vector<uint8_t> spirv;
		std::string reason;
		if (TryLoadGlSpirVStage(hlslPath, entryPoint, profile, spirv, reason))
		{
			out.SpirV = std::move(spirv);
			return out;
		}

		WLD_CORE_ERROR("Shader '{0}' ({1}): GL SPIR-V unavailable — {2}", hlslPath, entryPoint, reason);
		return out;
	}

	bool ShaderCompiler::TryCompileStage(Rhi::ShaderStage stage, const std::string& hlslPath,
		const std::string& entryPoint, const std::string& profile,
		Rhi::ShaderStageSource& out, std::string* error)
	{
		std::vector<char> bytes;
		std::string reason;
		if (!TryCompileOrLoad(hlslPath, entryPoint, profile, bytes, &reason))
		{
			if (error)
				*error = reason;
			return false;
		}
		out.Stage = stage;
		out.EntryPoint = entryPoint;
		out.SpirV.assign(bytes.begin(), bytes.end());
		return true;
	}

	bool ShaderCompiler::TryLoadGlSpirVStage(const std::string& hlslPath, const std::string& entryPoint,
		const std::string& profile, std::vector<uint8_t>& out, std::string& reason)
	{
		if (!GlSpirVModulesAvailable())
		{
			reason = "GL_SPIRV capability missing (need GL 4.6 core + GL_ARB_gl_spirv and a live device)";
			return false;
		}

		if (s_Resolver)
		{
			const std::string logical = ArtifactLogicalPath(hlslPath, entryPoint, /*vulkan*/ false);
			std::vector<uint8_t> bytes;
			if (s_Resolver(logical, bytes) && !bytes.empty())
			{
				if (!SpirvLooksValid(bytes))
				{
					reason = "cooked GL module is not a SPIR-V module: " + logical;
					return false;
				}
				if (SpirvHasSeparateSamplerType(bytes))
				{
					reason = "cooked GL module declares OpTypeSampler (ARB_gl_spirv rejects it): " + logical;
					return false;
				}
				if (StagePrefix(profile) == "vs" && !AdaptGlVertexId(bytes, logical, reason))
					return false;
				s_CookedHits.fetch_add(1, std::memory_order_relaxed);
				LogCookedHit(logical, bytes.size());
				out = std::move(bytes);
				return true;
			}
		}

		std::error_code ec;
		const fs::path sourceAbs = fs::absolute(fs::path(WLD_WORLD_DIR) / hlslPath, ec);
		if (ec || !fs::is_regular_file(sourceAbs, ec))
		{
			reason = "shader source missing in the content tree: " + hlslPath;
			return false;
		}

		std::string modulePath;
		std::string error;
		if (!EnsureModule(sourceAbs, entryPoint, profile, /*glTarget*/ true, modulePath, error))
		{
			reason = error;
			return false;
		}

		const std::vector<char> bytes = ReadAllBytes(modulePath);
		std::vector<uint8_t> module(bytes.begin(), bytes.end());
		if (!SpirvLooksValid(module))
		{
			reason = "compiled GL module is not a SPIR-V module: " + modulePath;
			return false;
		}
		if (SpirvHasSeparateSamplerType(module))
		{
			reason = "source produced OpTypeSampler (use Slang combined samplers `Sampler2D`): " + hlslPath;
			return false;
		}

		if (StagePrefix(profile) == "vs" && !AdaptGlVertexId(module, hlslPath, reason))
			return false;
		out = std::move(module);
		return true;
	}

	bool ShaderCompiler::EnsureModule(const std::filesystem::path& sourceAbs, const std::string& entryPoint,
		const std::string& profile, bool glTarget, std::string& outPath, std::string& error)
	{
		const ShaderTarget target = glTarget ? ShaderTarget::OpenGL : ShaderTarget::Vulkan;
		const std::vector<char> source = ReadAllBytes(sourceAbs.string());
		if (source.empty())
		{
			error = "cannot read source: " + sourceAbs.string();
			return false;
		}

		const std::string targetProfile = ProfileForTarget(target, profile);
		uint64_t fingerprint = Fnv1a64(source.data(), source.size());
		fingerprint = Mix(fingerprint, entryPoint);
		fingerprint = Mix(fingerprint, targetProfile);
		fingerprint = Mix(fingerprint, TargetName(target));
		fingerprint = Mix(fingerprint, std::to_string(kCacheVersion));
		fingerprint = Mix(fingerprint, std::to_string(ToolIdentity(ShaderCompiler::SlangcPath())));

		const fs::path cacheDir(cacheDirAbsPath);
		std::error_code ec;
		fs::create_directories(cacheDir, ec);
		if (ec)
		{
			error = "cannot create cache dir: " + ec.message();
			return false;
		}

		const std::string base = Hex(fingerprint);
		outPath = (cacheDir / (base + (glTarget ? ".gl.spv" : ".vk.spv"))).string();
		if (fs::is_regular_file(outPath, ec))
		{
			s_CacheHits.fetch_add(1, std::memory_order_relaxed);
			return true;
		}

		if (ShaderCompiler::SlangcPath().empty())
		{
			error = "slangc.exe was not found in WLD_SLANG_DIR (run tools/agents/update-slang-tool.ps1)";
			return false;
		}

		std::string arguments = "-target spirv -profile \"" + targetProfile + "\" -entry \"" + entryPoint +
			"\" \"" + sourceAbs.string() + "\" -o \"" + outPath + "\"";
		if (glTarget)
		{
			arguments = "-target spirv -profile \"" + targetProfile + "\" -fvk-use-gl-layout -entry \"" +
				entryPoint + "\" \"" + sourceAbs.string() + "\" -o \"" + outPath + "\"";
		}
		else
		{
			arguments = "-target spirv -profile \"" + targetProfile + "\" -fvk-use-entrypoint-name -entry \"" +
				entryPoint + "\" \"" + sourceAbs.string() + "\" -o \"" + outPath + "\"";
		}

		s_ToolInvocations.fetch_add(1, std::memory_order_relaxed);
		int result = 0;
		if (!RunTool(ShaderCompiler::SlangcPath(), arguments, result))
		{
			error = "cannot launch slangc: " + ShaderCompiler::SlangcPath();
			return false;
		}
		if (result != 0)
		{
			std::error_code removeEc;
			fs::remove(outPath, removeEc);
			error = "slangc failed (" + std::to_string(result) + ") for " + sourceAbs.string() + " (" +
				entryPoint + ", " + TargetName(target) + ")";
			return false;
		}
		if (!fs::is_regular_file(outPath, ec))
		{
			error = "slangc produced no module: " + outPath;
			return false;
		}

		LogOnce("slang-module:" + outPath, "info",
			std::string("[shader] ") + TargetName(target) + " module compiled: " + outPath);
		return true;
	}

	ShaderCompiler::BakeResult ShaderCompiler::BakeDirectory(const std::filesystem::path& sourceDir,
		const std::filesystem::path& outputDir)
	{
		BakeResult result;
		std::error_code ec;
		if (!fs::is_directory(sourceDir, ec))
		{
			result.Error = "shader source directory missing: " + sourceDir.string();
			result.Failed = 1;
			return result;
		}

		const fs::path outShaders = outputDir / "shaders";
		fs::create_directories(outShaders, ec);
		if (ec)
		{
			result.Error = "cannot create shader output dir: " + ec.message();
			result.Failed = 1;
			return result;
		}

		for (const fs::directory_entry& entry : fs::recursive_directory_iterator(
			sourceDir, fs::directory_options::skip_permission_denied, ec))
		{
			if (!entry.is_regular_file(ec) || !IsShaderSourceExtension(entry.path()))
				continue;

			const auto source = ReadAllBytes(entry.path().string());
			if (source.empty())
			{
				++result.Failed;
				if (result.Error.empty())
					result.Error = "cannot read shader source: " + entry.path().string();
				continue;
			}
			const auto entries = DiscoverEntryPoints(std::string_view(source.data(), source.size()));
			if (entries.empty())
			{
				++result.Failed;
				if (result.Error.empty())
					result.Error = "no VS/PS/CS entry point in shader: " + entry.path().string();
				continue;
			}
			++result.Shaders;
			for (const std::string& stage : entries)
			{
				std::string cachedSpv;
				std::string error;
				if (!EnsureModule(entry.path(), stage, ProfileForEntry(stage), /*glTarget*/ false, cachedSpv, error))
				{
					++result.Failed;
					if (result.Error.empty())
						result.Error = error;
					continue;
				}

				const std::string stem = StemOf(entry.path().string());
				const fs::path spvOut = outShaders / (stem + "." + stage + ".spv");
				fs::copy_file(cachedSpv, spvOut, fs::copy_options::overwrite_existing, ec);
				if (ec)
				{
					++result.Failed;
					if (result.Error.empty())
						result.Error = "cannot write " + spvOut.string() + ": " + ec.message();
					continue;
				}
				++result.Artifacts;
			}
		}
		return result;
	}

	ShaderCompiler::BakeResult ShaderCompiler::BakeDistributionTargets(const std::filesystem::path& sourceDir,
		const std::filesystem::path& outputDir)
	{
		BakeResult result;
		std::error_code ec;
		if (!fs::is_directory(sourceDir, ec))
		{
			result.Error = "shader source directory missing: " + sourceDir.string();
			result.Failed = 1;
			return result;
		}

		const fs::path outShaders = outputDir / "shaders";
		fs::create_directories(outShaders, ec);
		if (ec)
		{
			result.Error = "cannot create shader output dir: " + ec.message();
			result.Failed = 1;
			return result;
		}

		for (const fs::directory_entry& entry : fs::recursive_directory_iterator(
			sourceDir, fs::directory_options::skip_permission_denied, ec))
		{
			if (!entry.is_regular_file(ec) || !IsShaderSourceExtension(entry.path()))
				continue;

			const std::vector<char> sourceBytes = ReadAllBytes(entry.path().string());
			if (sourceBytes.empty())
			{
				++result.Failed;
				if (result.Error.empty())
					result.Error = "cannot read shader source: " + entry.path().string();
				continue;
			}
			const auto entries = DiscoverEntryPoints(std::string_view(sourceBytes.data(), sourceBytes.size()));
			if (entries.empty())
			{
				++result.Failed;
				if (result.Error.empty())
					result.Error = "no VS/PS/CS entry point in shader: " + entry.path().string();
				continue;
			}
			const std::string stem = StemOf(entry.path().string());
			++result.Shaders;

			for (const std::string& entryPoint : entries)
			{
				for (const bool glTarget : { false, true })
				{
					std::string cachedPath;
					std::string error;
					if (!EnsureModule(entry.path(), entryPoint, ProfileForEntry(entryPoint), glTarget,
							cachedPath, error))
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = error;
						continue;
					}

					std::vector<char> module = ReadAllBytes(cachedPath);
					if (module.empty())
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = "empty module: " + cachedPath;
						continue;
					}
					if (glTarget)
					{
						std::string reason;
						if (!SpirvIsGlIngestable(module, reason) ||
							(StagePrefix(ProfileForEntry(entryPoint)) == "vs" &&
								!AdaptGlVertexId(module, entryPoint, reason)))
						{
							++result.Failed;
							if (result.Error.empty())
								result.Error = stem + "." + entryPoint + " GL module rejected: " + reason;
							continue;
						}
					}

					const fs::path artifact = outShaders
						/ (stem + "." + entryPoint + (glTarget ? ".gl.spv" : ".spv"));
					std::ofstream output(artifact, std::ios::binary | std::ios::trunc);
					output.write(module.data(), static_cast<std::streamsize>(module.size()));
					output.close();
					if (!output)
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = "cannot write shader module: " + artifact.string();
						continue;
					}
					++result.Artifacts;
				}
			}
		}
		return result;
	}

	std::vector<char> ShaderCompiler::ReadBinaryFile(const std::string& filename)
	{
		std::vector<char> buffer = ReadAllBytes(filename);
		if (buffer.empty())
			WLD_CORE_ERROR("Failed to read shader binary: {0}", filename);
		return buffer;
	}
}
