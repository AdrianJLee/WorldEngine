#include "World/Renderer/MaterialSurface.h"

#include "World/Core/Log.h"
#include "World/Renderer/ShaderUtils.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>
#include <sstream>
#include <string>
#include <unordered_map>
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

		constexpr uint32_t kSurfaceCacheVersion = 6;
		constexpr const char* kSurfaceEntryPoint = "PSMain";
		constexpr const char* kUserSourceFileName = "surface_user.slang";
		constexpr const char* kReflectionFileName = "surface.reflection.json";

		struct SurfaceVertexEntry
		{
			const char* EntryPoint;
			const char* FileStem;
		};

		constexpr SurfaceVertexEntry kSurfaceVertexEntries[] = {
			{ "VSMain", "vs_VSMain" },
			{ "VSMainInstanced", "vs_VSMainInstanced" },
			{ "VSMainSkinned", "vs_VSMainSkinned" },
		};

		std::atomic<size_t> s_CacheHits { 0 };
		std::atomic<size_t> s_CacheMisses { 0 };
		std::atomic<size_t> s_ToolInvocations { 0 };

		std::mutex s_CompileMutex;
		std::mutex s_LastGoodMutex;
		std::unordered_map<std::string, SurfaceArtifact> s_LastGood;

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

		std::string Trim(const std::string& text)
		{
			const size_t begin = text.find_first_not_of(" \t\r\n");
			if (begin == std::string::npos)
				return {};
			const size_t end = text.find_last_not_of(" \t\r\n");
			return text.substr(begin, end - begin + 1);
		}

		std::string SanitizeComment(const std::string& text)
		{
			std::string out = text;
			for (char& ch : out)
			{
				if (ch == '\r' || ch == '\n')
					ch = ' ';
			}
			return out;
		}

		std::string NormalizeSlashes(std::string text)
		{
			for (char& ch : text)
			{
				if (ch == '\\')
					ch = '/';
			}
			return text;
		}

		std::string LowerAscii(std::string text)
		{
			for (char& ch : text)
			{
				if (ch >= 'A' && ch <= 'Z')
					ch = static_cast<char>(ch - 'A' + 'a');
			}
			return text;
		}

		bool EndsWith(const std::string& text, const std::string& suffix)
		{
			return text.size() >= suffix.size() &&
				text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
		}

		bool ReadAllText(const fs::path& path, std::string& out)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
				return false;
			std::ostringstream buffer;
			buffer << stream.rdbuf();
			out = buffer.str();
			return true;
		}

		bool ReadAllBytes(const fs::path& path, std::vector<uint8_t>& out)
		{
			std::ifstream stream(path, std::ios::ate | std::ios::binary);
			if (!stream)
				return false;
			const std::streamsize size = stream.tellg();
			if (size <= 0)
				return false;
			out.resize(static_cast<size_t>(size));
			stream.seekg(0);
			stream.read(reinterpret_cast<char*>(out.data()), size);
			return static_cast<bool>(stream);
		}

		bool WriteAllText(const fs::path& path, const std::string& text)
		{
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
				return false;
			stream.write(text.data(), static_cast<std::streamsize>(text.size()));
			return static_cast<bool>(stream);
		}

		uint64_t FileSize(const std::string& toolPath)
		{
			std::error_code ec;
			const uint64_t size = static_cast<uint64_t>(fs::file_size(toolPath, ec));
			return ec ? 0 : size;
		}

		//
		const std::string& SlangcPath()
		{
			return ShaderCompiler::SlangcPath();
		}

		uint64_t HashFileBytes(const std::string& path)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
				return 0;
			uint64_t hash = 14695981039346656037ULL;
			std::vector<char> buffer(1u << 16);
			while (stream)
			{
				stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
				const std::streamsize read = stream.gcount();
				for (std::streamsize index = 0; index < read; ++index)
				{
					hash ^= static_cast<uint8_t>(buffer[static_cast<size_t>(index)]);
					hash *= 1099511628211ULL;
				}
			}
			return hash;
		}

		uint64_t SlangToolIdentity()
		{
			static const uint64_t identity = []
			{
				const std::string tool = SlangcPath();
				if (tool.empty())
					return uint64_t(0);
				const fs::path toolPath(tool);
				uint64_t hash = FileSize(tool);
				hash = Mix(hash, std::to_string(FileSize(tool)));
				hash = Mix(hash, Hex(HashFileBytes(tool)));
				const fs::path compilerDll = toolPath.parent_path() / "slang-compiler.dll";
				std::error_code ec;
				if (fs::is_regular_file(compilerDll, ec))
				{
					const std::string dll = compilerDll.string();
					hash = Mix(hash, std::to_string(FileSize(dll)));
					hash = Mix(hash, Hex(HashFileBytes(dll)));
				}
				return hash;
			}();
			return identity;
		}

		std::string BackendKey(SurfaceShaderBackend backend)
		{
			switch (backend)
			{
				case SurfaceShaderBackend::VulkanSpirV: return "vulkan-spirv";
				case SurfaceShaderBackend::OpenGLSpirV: return "opengl-spirv";
			}
			return "unknown";
		}

		std::string ProfileForTarget(SurfaceShaderBackend backend, const std::string& d3dProfile)
		{
			if (backend != SurfaceShaderBackend::OpenGLSpirV)
				return d3dProfile;
			const size_t underscore = d3dProfile.find('_');
			const std::string stage = underscore == std::string::npos
				? d3dProfile : d3dProfile.substr(0, underscore);
			return stage + "_5_0+spirv_1_0";
		}

		//
		//
		std::string NormalizeSurfacePath(const fs::path& path)
		{
			std::error_code ec;
			fs::path absolute = fs::absolute(path, ec);
			if (ec)
				absolute = path;
			return NormalizeSlashes(absolute.lexically_normal().string());
		}

		void CollectSurfaceImportRequests(const std::string& text, std::vector<std::string>& out)
		{
			static const std::regex includeDirective(R"(^[ \t]*#[ \t]*include[ \t]*[<"]([^">]+)[>"])",
				std::regex::ECMAScript);
			static const std::regex importPathDirective(R"(^[ \t]*import[ \t]*[<"]([^">]+)[>"])",
				std::regex::ECMAScript);
			static const std::regex importModuleDirective(
				R"(^[ \t]*import[ \t]+([A-Za-z_][A-Za-z0-9_]*(?:[ \t]*\.[ \t]*[A-Za-z_][A-Za-z0-9_]*)*))",
				std::regex::ECMAScript);

			std::istringstream stream(text);
			std::string line;
			while (std::getline(stream, line))
			{
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				std::smatch match;
				if (std::regex_search(line, match, includeDirective)
					|| std::regex_search(line, match, importPathDirective))
				{
					out.push_back(match[1].str());
					continue;
				}
				if (std::regex_search(line, match, importModuleDirective))
				{
					std::string path;
					for (const char ch : match[1].str())
					{
						if (ch == '.')
						{
							if (!path.empty() && path.back() != '/')
								path += '/';
						}
						else if (ch != ' ' && ch != '\t')
						{
							path += ch;
						}
					}
					path += ".slang";
					out.push_back(path);
				}
			}
		}

		bool ResolveSurfaceImport(const std::string& request, const fs::path& includingDir,
			const std::vector<fs::path>& includeRoots, fs::path& out)
		{
			std::error_code ec;
			const fs::path requested(request);
			if (requested.is_absolute())
			{
				if (fs::is_regular_file(requested, ec))
				{
					out = requested;
					return true;
				}
				return false;
			}
			if (!includingDir.empty())
			{
				const fs::path candidate = includingDir / requested;
				if (fs::is_regular_file(candidate, ec))
				{
					out = candidate.lexically_normal();
					return true;
				}
			}
			for (const fs::path& root : includeRoots)
			{
				const fs::path candidate = root / requested;
				if (fs::is_regular_file(candidate, ec))
				{
					out = candidate.lexically_normal();
					return true;
				}
			}
			return false;
		}

		struct SurfaceDependencyScan
		{
			std::string KeyMaterial;
			std::vector<fs::path> Paths;
		};

		SurfaceDependencyScan CollectSurfaceDependencies(const std::string& source,
			const std::vector<fs::path>& includeRoots)
		{
			SurfaceDependencyScan scan;
			std::unordered_map<std::string, bool> visited;
			std::vector<std::pair<fs::path, std::string>> pending;
			pending.emplace_back(fs::path(), source);

			std::vector<std::string> requests;
			while (!pending.empty())
			{
				const fs::path includingDir = pending.back().first;
				std::string text = std::move(pending.back().second);
				pending.pop_back();
				requests.clear();
				CollectSurfaceImportRequests(text, requests);
				for (const std::string& request : requests)
				{
					fs::path resolved;
					if (!ResolveSurfaceImport(request, includingDir, includeRoots, resolved))
					{
						scan.KeyMaterial += "missing\t" + request + "\n";
						continue;
					}
					const std::string path = NormalizeSurfacePath(resolved);
					if (visited.count(path) != 0)
						continue;
					visited.emplace(path, true);
					scan.KeyMaterial += path + "\t" + Hex(HashFileBytes(path)) + "\n";
					scan.Paths.emplace_back(fs::path(path));
					std::string librarySource;
					if (ReadAllText(fs::path(path), librarySource))
						pending.emplace_back(fs::path(path).parent_path(), std::move(librarySource));
				}
			}

			return scan;
		}

		std::string SurfaceDependencyKeyMaterial(const std::string& source,
			const std::vector<fs::path>& includeRoots)
		{
			return CollectSurfaceDependencies(source, includeRoots).KeyMaterial;
		}

		std::string BuildSlangArguments(SurfaceShaderBackend backend, const std::string& d3dProfile,
			const std::string& entryPoint, const std::string& sourcePath, const std::string& outputPath,
			const std::string& reflectionPath, const std::vector<fs::path>& includeRoots)
		{
			std::string arguments = "-target spirv -profile \""
				+ ProfileForTarget(backend, d3dProfile) + "\" ";
			arguments += backend == SurfaceShaderBackend::OpenGLSpirV
				? "-fvk-use-gl-layout " : "-fvk-use-entrypoint-name ";
			arguments += "-entry \"" + entryPoint + "\" \"" + sourcePath + "\" -o \"" + outputPath + "\"";
			if (!reflectionPath.empty())
				arguments += " -reflection-json \"" + reflectionPath + "\"";
			for (const fs::path& root : includeRoots)
				arguments += " -I \"" + NormalizeSurfacePath(root) + "\"";
			return arguments;
		}

		bool NormalTextureIsBc5(const std::string& permutationKey)
		{
			const char* overrideValue = std::getenv("WLD_SURFACE_NORMAL_BC5");
			if (overrideValue && overrideValue[0] != '\0' && std::strcmp(overrideValue, "0") != 0)
				return true;
			return LowerAscii(permutationKey).find("normal-bc5") != std::string::npos;
		}

		std::string LastGoodKey(const std::string& permutationKey, SurfaceShaderBackend backend)
		{
			return BackendKey(backend) + "\n"
				+ (NormalTextureIsBc5(permutationKey) ? std::string("normal-bc5\n") : std::string())
				+ permutationKey;
		}

		void StoreLastGood(const std::string& permutationKey, SurfaceShaderBackend backend,
			const SurfaceArtifact& artifact)
		{
			std::lock_guard<std::mutex> lock(s_LastGoodMutex);
			s_LastGood[LastGoodKey(permutationKey, backend)] = artifact;
		}

#ifdef _WIN32
		bool RunToolCapture(const std::string& exe, const std::string& arguments, const std::string& logPath,
			int& exitCode, std::string& output)
		{
			SECURITY_ATTRIBUTES attributes {};
			attributes.nLength = sizeof(attributes);
			attributes.bInheritHandle = TRUE;

			HANDLE logHandle = CreateFileA(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &attributes,
				CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (logHandle == INVALID_HANDLE_VALUE)
			{
				exitCode = -1;
				return false;
			}
			HANDLE nulHandle = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
				&attributes, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

			STARTUPINFOA startup {};
			startup.cb = sizeof(startup);
			startup.dwFlags = STARTF_USESTDHANDLES;
			startup.hStdOutput = logHandle;
			startup.hStdError = logHandle;
			startup.hStdInput = (nulHandle == INVALID_HANDLE_VALUE) ? GetStdHandle(STD_INPUT_HANDLE) : nulHandle;

			PROCESS_INFORMATION process {};
			std::string commandLine = "\"" + exe + "\" " + arguments;
			const BOOL launched = CreateProcessA(exe.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
				0, nullptr, nullptr, &startup, &process);
			if (nulHandle != INVALID_HANDLE_VALUE)
				CloseHandle(nulHandle);
			if (!launched)
			{
				CloseHandle(logHandle);
				exitCode = -1;
				return false;
			}

			WaitForSingleObject(process.hProcess, INFINITE);
			DWORD code = 0;
			GetExitCodeProcess(process.hProcess, &code);
			CloseHandle(process.hProcess);
			CloseHandle(process.hThread);
			CloseHandle(logHandle);

			exitCode = static_cast<int>(code);
			return ReadAllText(fs::path(logPath), output);
		}
#else
		bool RunToolCapture(const std::string& exe, const std::string& arguments, const std::string& logPath,
			int& exitCode, std::string& output)
		{
			const std::string commandLine = "\"" + exe + "\" " + arguments + " > \"" + logPath + "\" 2>&1";
			exitCode = std::system(commandLine.c_str());
			return ReadAllText(fs::path(logPath), output);
		}
#endif

		std::vector<SurfaceDiagnostic> ParseDiagnostics(const std::string& toolOutput)
		{
			std::vector<SurfaceDiagnostic> diagnostics;
			//   error[E20002]: syntax error
			//    --> <file>:<line>:<col>
			const std::regex header(R"(^\s*(error|warning)\s*(?:\[[A-Za-z0-9]+\])?\s*:\s*(.*)$)",
				std::regex::ECMAScript);
			const std::regex arrow(R"(^\s*-->\s*(.+?):(\d+):(\d+)\s*$)", std::regex::ECMAScript);
			const std::regex parenthesized(
				R"(^\s*(.+?)\((\d+),(\d+)\)\s*:\s*(error|warning)\s*:?\s*(.*)$)",
				std::regex::ECMAScript);
			const std::regex colonized(
				R"(^\s*(.+?):(\d+):(\d+)\s*:\s*(error|warning)\s*:?\s*(.*)$)",
				std::regex::ECMAScript);
			const std::regex snippet(R"(^(\s*[|^-].*|\s*\d+\s*\|.*)$)", std::regex::ECMAScript);

			const std::string userFile = LowerAscii(NormalizeSlashes(kUserSourceFileName));
			const auto markUserSource = [&userFile](SurfaceDiagnostic& diagnostic)
			{
				const std::string reported = LowerAscii(NormalizeSlashes(diagnostic.File));
				if (reported == userFile || EndsWith(reported, "/" + userFile))
				{
					diagnostic.InUserSource = true;
					diagnostic.UserLine = diagnostic.Line;
					diagnostic.UserColumn = diagnostic.Column;
				}
			};

			std::string pendingSeverity;
			std::string pendingMessage;
			std::istringstream stream(toolOutput);
			std::string line;
			while (std::getline(stream, line))
			{
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				const std::string trimmed = Trim(line);
				if (trimmed.empty())
					continue;

				std::smatch match;
				if (std::regex_match(line, match, header))
				{
					if (!pendingMessage.empty())
					{
						SurfaceDiagnostic diagnostic;
						diagnostic.Severity = pendingSeverity;
						diagnostic.Message = pendingMessage;
						diagnostics.push_back(std::move(diagnostic));
					}
					pendingSeverity = match[1].str();
					pendingMessage = trimmed;
					continue;
				}
				if (std::regex_match(line, match, arrow))
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Severity = pendingSeverity.empty() ? "error" : pendingSeverity;
					diagnostic.Message = trimmed;
					diagnostic.File = match[1].str();
					diagnostic.Line = static_cast<uint32_t>(std::stoul(match[2].str()));
					diagnostic.Column = static_cast<uint32_t>(std::stoul(match[3].str()));
					markUserSource(diagnostic);
					diagnostics.push_back(std::move(diagnostic));
					pendingSeverity.clear();
					pendingMessage.clear();
					continue;
				}
				if (std::regex_match(line, match, parenthesized) ||
					std::regex_match(line, match, colonized))
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Severity = match[4].str();
					diagnostic.Message = line;
					diagnostic.File = match[1].str();
					diagnostic.Line = static_cast<uint32_t>(std::stoul(match[2].str()));
					diagnostic.Column = static_cast<uint32_t>(std::stoul(match[3].str()));
					markUserSource(diagnostic);
					diagnostics.push_back(std::move(diagnostic));
					pendingSeverity.clear();
					pendingMessage.clear();
					continue;
				}
				if (std::regex_match(line, snippet))
					continue;
				if (pendingMessage.empty())
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Message = trimmed;
					diagnostic.Severity = (trimmed.find("error") != std::string::npos) ? "error" : "";
					diagnostics.push_back(std::move(diagnostic));
				}
			}
			if (!pendingMessage.empty())
			{
				SurfaceDiagnostic diagnostic;
				diagnostic.Severity = pendingSeverity;
				diagnostic.Message = pendingMessage;
				diagnostics.push_back(std::move(diagnostic));
			}
			return diagnostics;
		}

		const std::string& SlangVersionText()
		{
			static const std::string version = []() -> std::string
			{
				const std::string tool = SlangcPath();
				if (tool.empty())
					return {};
				std::error_code ec;
				const fs::path logPath = fs::temp_directory_path(ec) / "we-slangc-version.log";
				if (ec)
					return {};
				int exitCode = -1;
				std::string output;
				if (!RunToolCapture(tool, "-v", logPath.string(), exitCode, output))
					return {};
				std::error_code removeEc;
				fs::remove(logPath, removeEc);
				return Trim(output);
			}();
			return version;
		}

		bool HasErrorDiagnostic(const std::vector<SurfaceDiagnostic>& diagnostics)
		{
			for (const SurfaceDiagnostic& diagnostic : diagnostics)
			{
				if (diagnostic.Severity == "error")
					return true;
			}
			return false;
		}

		std::string BuildDefaultSurfaceFunction()
		{
			std::string text;
			text += "// Engine standard surface: every Surface field gets a default assignment.\n";
			text += "// User code only changes the fields it cares about.\n";
			text += "Surface MakeDefaultSurface()\n{\n";
			text += "    Surface surface;\n";
			for (const MaterialSurfaceContract::FieldInfo& field : MaterialSurfaceContract::SurfaceFields)
			{
				text += "    surface.";
				text += field.Name;
				text += " = ";
				text += field.DefaultExpression;
				text += ";\n";
			}
			text += "    return surface;\n}\n";
			return text;
		}

		const char* ParamHlslType(ParamType type)
		{
			switch (type)
			{
				case ParamType::Float: return "float";
				case ParamType::Vec2: return "float2";
				case ParamType::Vec3: return "float3";
				case ParamType::Vec4: return "float4";
				case ParamType::Color: return "float4";
				case ParamType::Int: return "int";
				case ParamType::Bool: return "bool";
				case ParamType::Texture2D: return "Texture2D";
			}
			return "float";
		}

		std::string BuildParamBlockText(const std::vector<MaterialParamDecl>& params)
		{
			std::string members;
			std::string textures;
			uint32_t textureIndex = 0;
			for (const MaterialParamDecl& param : params)
			{
				if (IsTextureParamType(param.Type))
				{
					const uint32_t binding = ParamTextureBaseBinding() + textureIndex;
					++textureIndex;
					textures += "[[vk::binding(";
					textures += std::to_string(binding);
					textures += ", 2)]] Sampler2D ";
					textures += param.Name;
					textures += ";\n";
					continue;
				}
				members += "    ";
				members += ParamHlslType(param.Type);
				members += " ";
				members += param.Name;
				members += ";\n";
			}

			std::string text;
			text += "\n// ---- M4-S2 material parameters (generated from //! param annotations) ----\n";
			if (!members.empty())
			{
				text += "// Parameter values are written by the editor/runtime using reflected offsets; this only declares the cbuffer.\n";
				text += "[[vk::binding(";
				text += std::to_string(ParamCbufferBinding());
				text += ", ";
				text += std::to_string(ParamCbufferSet());
				text += ")]] cbuffer ";
				text += ParamCbufferName();
				text += "\n{\n";
				text += members;
				text += "};\n";
			}
			if (!textures.empty())
			{
				text += "// Texture parameters (sampler shares the texture name with a Sampler suffix):\n";
				text += textures;
			}
			return text;
		}

	const char* kSurfaceTemplatePrefix = R"WESURFACE(
#ifndef WE_NORMAL_TEXTURE_BC5
#define WE_NORMAL_TEXTURE_BC5 0
#endif

// ============================================================================
// Engine wrapper below: vertex stage / lighting / shadows / instancing /
// skinning are provided by WorldEngine. Only Evaluate() comes from the user.
// ============================================================================

struct SurfaceVSInput
{
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Normal : NORMAL;
    [[vk::location(2)]] float2 UV : TEXCOORD0;
};

struct SurfaceVSOutput
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 WorldNormal : NORMAL;
    [[vk::location(1)]] float3 WorldPosition : POSITION1;
    [[vk::location(2)]] float2 UV : TEXCOORD0;
    [[vk::location(3)]] nointerpolation float EntityId : ENTITYID;
};

struct SurfaceInstancedInput
{
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Normal : NORMAL;
    [[vk::location(2)]] float2 UV : TEXCOORD0;
    [[vk::location(3)]] float4 Row0 : INSTANCE0;
    [[vk::location(4)]] float4 Row1 : INSTANCE1;
    [[vk::location(5)]] float4 Row2 : INSTANCE2;
    [[vk::location(6)]] float4 Row3 : INSTANCE3;
    [[vk::location(7)]] float4 Color : INSTANCE4;
    [[vk::location(8)]] float4 EntityId : INSTANCE5;
};

struct SurfaceSkinnedInput
{
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Normal : NORMAL;
    [[vk::location(2)]] float2 UV : TEXCOORD0;
    [[vk::location(3)]] float4 Joints : JOINTS;
    [[vk::location(4)]] float4 Weights : WEIGHTS;
};

struct SurfacePSOutput
{
    [[vk::location(0)]] float4 Color : SV_Target0;
    [[vk::location(1)]] int EntityID : SV_Target1;
};

[[vk::binding(0, 0)]] cbuffer CameraUniforms
{
    float4x4 u_ViewProjection;
};

struct GpuLight
{
    float4 PositionType;
    float4 ColorIntensity;
    float4 DirectionRange;
    float4 SpotAngles;
};

[[vk::binding(2, 0)]] cbuffer LightUniforms
{
    float4x4 u_ShadowViewProjections[4];
    float4 u_CascadeSplits;
    float4 u_ShadowParams;
    float4 u_Ambient;
    uint4 u_LightCounts;
    GpuLight u_Lights[8];
};

[[vk::binding(3, 0)]] Sampler2D u_ShadowMap;

[[vk::binding(1, 1)]] cbuffer ObjectUniforms
{
    float4x4 u_Model;
    float4 u_BaseColor;
    float4 u_MetallicRoughness;
    float4 u_Emissive;
    float4 u_Flags;
    int4 u_EntityId;
};

[[vk::binding(3, 1)]] cbuffer BoneUniforms
{
    float4x4 u_Bones[128];
};

[[vk::binding(1, 2)]] Sampler2D u_AlbedoTexture;
[[vk::binding(2, 2)]] Sampler2D u_NormalTexture;

float3 WeLinearizeColor(float3 srgb)
{
    return pow(saturate(srgb), 2.2f);
}

float3 WeDefaultNormal()
{
    return float3(0.0f, 0.0f, 1.0f);
}

float4x4 ComputeSkinPalette(SurfaceSkinnedInput input)
{
    const int4 joints = (int4)round(input.Joints);
    float4x4 blended = (float4x4)0;
    [unroll] for (int index = 0; index < 4; ++index)
    {
        const uint boneIndex = (uint)clamp(joints[index], 0, 127);
        blended += u_Bones[boneIndex] * input.Weights[index];
    }
    return blended;
}

float SampleDirectionalShadow(float3 worldPosition, float3 normal, float3 toLightDirection)
{
    float4 shadowPosition = mul(u_ShadowViewProjections[0], float4(worldPosition, 1.0f));
    float3 projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
    float2 uv = projected.xy * 0.5f + 0.5f;

    for (int c = 0; c < 4; ++c)
    {
        shadowPosition = mul(u_ShadowViewProjections[c], float4(worldPosition, 1.0f));
        projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
        uv = projected.xy * 0.5f + 0.5f;
        if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f)
            break;
    }

    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f)
        return 1.0f;
    const float depth = (u_LightCounts.z > 0u) ? (projected.z * 0.5f + 0.5f) : projected.z;
    const float cosTheta = saturate(dot(normal, toLightDirection));
    const float bias = max(u_ShadowParams.y * (1.0f - cosTheta), u_ShadowParams.y * 0.25f);
    const float2 texel = u_ShadowParams.w / max(u_ShadowParams.z, 1.0f);
    float visible = 0.0f;
    [unroll] for (int offsetY = -1; offsetY <= 1; ++offsetY)
    {
        [unroll] for (int offsetX = -1; offsetX <= 1; ++offsetX)
        {
            const float sampledDepth = u_ShadowMap.Sample(
                uv + float2(offsetX, offsetY) * texel).r;
            visible += (depth - bias <= sampledDepth) ? 1.0f : 0.0f;
        }
    }
    return visible / 9.0f;
}

SurfaceVSOutput BuildVSOutput(float4 worldPosition, float3 worldNormal, float2 uv, float entityId)
{
    SurfaceVSOutput output;
    output.Position = mul(u_ViewProjection, worldPosition);
    output.WorldNormal = worldNormal;
    output.WorldPosition = worldPosition.xyz;
    output.UV = uv;
    output.EntityId = entityId;
    return output;
}

interface IVertexSource
{
    float3 Position();
    float3 Normal();
    float2 UV();
    float4x4 LocalPalette();
};

float4x4 WeIdentityMatrix()
{
    return float4x4(1.0f, 0.0f, 0.0f, 0.0f,
                    0.0f, 1.0f, 0.0f, 0.0f,
                    0.0f, 0.0f, 1.0f, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f);
}

struct PlainVertexSource : IVertexSource
{
    SurfaceVSInput Attributes;
    float3 Position() { return Attributes.Position; }
    float3 Normal() { return Attributes.Normal; }
    float2 UV() { return Attributes.UV; }
    float4x4 LocalPalette() { return WeIdentityMatrix(); }
};

struct SkinnedVertexSource : IVertexSource
{
    SurfaceSkinnedInput Attributes;
    float3 Position() { return Attributes.Position; }
    float3 Normal() { return Attributes.Normal; }
    float2 UV() { return Attributes.UV; }
    float4x4 LocalPalette()
    {
        if (!any(Attributes.Weights != 0.0f))
            return WeIdentityMatrix();
        const float4x4 blended = ComputeSkinPalette(Attributes);
        const float4 skinnedPosition = mul(blended, float4(Attributes.Position, 1.0f));
        return all(isfinite(skinnedPosition)) ? blended : WeIdentityMatrix();
    }
};

SurfaceVSOutput TransformVertex<T : IVertexSource>(T source, float4x4 model, float entityId)
{
    const float4x4 palette = source.LocalPalette();
    const float4 localPosition = mul(palette, float4(source.Position(), 1.0f));
    const float3 localNormal = mul((float3x3)palette, source.Normal());
    const float4 worldPosition = mul(model, localPosition);
    const float3x3 normalMatrix = (float3x3)transpose((float3x3)model);
    return BuildVSOutput(worldPosition, mul(normalMatrix, localNormal), source.UV(), entityId);
}

[shader("vertex")]
SurfaceVSOutput VSMain(SurfaceVSInput input)
{
    PlainVertexSource source;
    source.Attributes = input;
    return TransformVertex(source, u_Model, (float)u_EntityId.x);
}

[shader("vertex")]
SurfaceVSOutput VSMainInstanced(SurfaceInstancedInput input)
{
    PlainVertexSource source;
    source.Attributes.Position = input.Position;
    source.Attributes.Normal = input.Normal;
    source.Attributes.UV = input.UV;
    const float4x4 model = float4x4(input.Row0, input.Row1, input.Row2, input.Row3);
    return TransformVertex(source, model, input.EntityId.x);
}

[shader("vertex")]
SurfaceVSOutput VSMainSkinned(SurfaceSkinnedInput input)
{
    SkinnedVertexSource source;
    source.Attributes = input;
    return TransformVertex(source, u_Model, (float)u_EntityId.x);
}

MaterialInputs BuildMaterialInputs(SurfaceVSOutput input)
{
    MaterialInputs materialInputs;
    materialInputs.UV = input.UV;
    materialInputs.WorldPosition = input.WorldPosition;
    materialInputs.WorldNormal = normalize(input.WorldNormal);
    const float3 dpdx = ddx(input.WorldPosition);
    const float3 dpdy = ddy(input.WorldPosition);
    const float2 duvdx = ddx(input.UV);
    const float2 duvdy = ddy(input.UV);
    float3 tangent = dpdx * duvdy.y - dpdy * duvdx.y;
    if (dot(tangent, tangent) < 1e-12f)
    {
        const float3 axis = abs(materialInputs.WorldNormal.y) < 0.99f
            ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
        tangent = cross(axis, materialInputs.WorldNormal);
    }
    materialInputs.WorldTangent = normalize(tangent);
    const float3 bitangent = cross(materialInputs.WorldNormal, materialInputs.WorldTangent);
    materialInputs.WorldBitangent = dot(bitangent, bitangent) > 1e-12f
        ? normalize(bitangent) : float3(0.0f, 0.0f, 0.0f);
    return materialInputs;
}

float3 ResolveShadingNormal(SurfaceVSOutput input, MaterialInputs materialInputs, Surface surface)
{
    float3 tangentNormal = float3(0.0f, 0.0f, 1.0f);
    if (u_Flags.y > 0.5f)
    {
        tangentNormal = u_NormalTexture.Sample(input.UV).xyz * 2.0f - 1.0f;
#if WE_NORMAL_TEXTURE_BC5
        tangentNormal.z = sqrt(saturate(1.0f - dot(tangentNormal.xy, tangentNormal.xy)));
#endif
    }
#if WE_NORMAL_TEXTURE_BC5
    float3 combined = float3(tangentNormal.xy + surface.Normal.xy, surface.Normal.z * tangentNormal.z);
#else
    float3 combined = float3(tangentNormal.xy + surface.Normal.xy, surface.Normal.z);
#endif
    if (dot(combined, combined) < 1e-12f)
        combined = float3(0.0f, 0.0f, 1.0f);
    tangentNormal = normalize(combined);
    const float3 shading = materialInputs.WorldTangent * tangentNormal.x
        + materialInputs.WorldBitangent * tangentNormal.y
        + materialInputs.WorldNormal * tangentNormal.z;
    const float shadingLengthSquared = dot(shading, shading);
    return shadingLengthSquared > 1e-12f ? shading * rsqrt(shadingLengthSquared)
        : materialInputs.WorldNormal;
}

float3 EvaluateEngineLighting(MaterialInputs materialInputs, Surface surface, float3 shadingNormal)
{
    float3 albedo = max(surface.BaseColor, 0.0f);
    if (u_Flags.x > 0.5f)
        albedo *= u_AlbedoTexture.Sample(materialInputs.UV).rgb;

    const float metallic = saturate(surface.Metallic);
    const float roughness = saturate(surface.Roughness);
    const float3 viewDirection = float3(0.0f, 0.0f, 1.0f);
    float3 litColor = albedo * u_Ambient.rgb * u_Ambient.a * saturate(surface.AmbientOcclusion);

    const uint lightCount = min(u_LightCounts.x + u_LightCounts.y + u_LightCounts.w, 8u);
    for (uint lightIndex = 0; lightIndex < lightCount; ++lightIndex)
    {
        const GpuLight light = u_Lights[lightIndex];
        const float lightType = light.PositionType.w;
        float3 toLight;
        float attenuation = 1.0f;
        if (lightType > 0.5f && lightType < 1.5f)
        {
            toLight = -normalize(light.DirectionRange.xyz);
        }
        else if (lightType > 1.5f)
        {
            const float3 offset = light.PositionType.xyz - materialInputs.WorldPosition;
            const float distanceToLight = length(offset);
            toLight = distanceToLight > 1e-5f ? offset / distanceToLight : float3(0.0f, 0.0f, 0.0f);
            const float range = max(light.DirectionRange.w, 1e-4f);
            const float falloff = saturate(1.0f - distanceToLight / range);
            attenuation = falloff * falloff;

            const float3 spotDir = normalize(light.DirectionRange.xyz);
            const float cosAngle = dot(spotDir, -toLight);
            const float cosInner = light.SpotAngles.x;
            const float cosOuter = light.SpotAngles.y;
            const float spotFalloff = saturate((cosAngle - cosOuter) / max(cosInner - cosOuter, 1e-4f));
            attenuation *= spotFalloff * spotFalloff;
        }
        else
        {
            const float3 offset = light.PositionType.xyz - materialInputs.WorldPosition;
            const float distanceToLight = length(offset);
            toLight = distanceToLight > 1e-5f ? offset / distanceToLight : float3(0.0f, 0.0f, 0.0f);
            const float falloff = saturate(1.0f - distanceToLight / max(light.DirectionRange.x, 1e-4f));
            attenuation = falloff * falloff;
        }

        const float lambert = saturate(dot(shadingNormal, toLight));
        float visibility = 1.0f;
        if (lightType > 0.5f && lightType < 1.5f && u_ShadowParams.x > 0.5f)
            visibility = SampleDirectionalShadow(materialInputs.WorldPosition, shadingNormal, toLight);

        const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
        const float diffuse = lambert * lerp(1.0f, 0.35f, metallic);
        const float3 halfVector = normalize(toLight + viewDirection + 1e-5f);
        const float specularPower = lerp(8.0f, 128.0f, saturate(1.0f - roughness));
        const float specular = lambert > 0.0f
            ? pow(saturate(dot(shadingNormal, halfVector)), specularPower) * lerp(0.04f, 1.0f, metallic)
            : 0.0f;
        litColor += albedo * radiance * diffuse + radiance * specular;
    }

    litColor += max(surface.Emissive, 0.0f);
    return litColor;
}

float3 ApplyEngineFog(float3 color, MaterialInputs materialInputs)
{
    return color;
}
)WESURFACE";

		const char* kSurfaceTemplateSuffix = R"WESURFACE(
SurfacePSOutput PSMain(SurfaceVSOutput input)
{
    SurfacePSOutput output;
    const MaterialInputs materialInputs = BuildMaterialInputs(input);
    Surface surface = Evaluate(materialInputs);
    const float3 shadingNormal = ResolveShadingNormal(input, materialInputs, surface);
    float3 litColor = EvaluateEngineLighting(materialInputs, surface, shadingNormal);
    litColor = ApplyEngineFog(litColor, materialInputs);
    output.Color = float4(pow(saturate(litColor), 1.0f / 2.2f), saturate(surface.Opacity));
    output.EntityID = (int)round(input.EntityId);
    return output;
}
)WESURFACE";

		std::string BuildWrapperSource(const std::string& contractText, const std::string& userSource,
			const std::string& permutationKey, SurfaceShaderBackend backend,
			const std::vector<MaterialParamDecl>& params)
		{
			std::string wrapper;
			wrapper.reserve(contractText.size() + userSource.size() + 16384);
			wrapper += "// WorldEngine M4-S1 generated material surface wrapper. Do not edit.\n";
			wrapper += "// backend: ";
			wrapper += BackendKey(backend);
			wrapper += "\n// permutation: ";
			wrapper += SanitizeComment(permutationKey);
			wrapper += "\n";
			if (NormalTextureIsBc5(permutationKey))
			{
				wrapper += "// normal texture is BC5 (RGTC2): the wrapper reconstructs tangent Z.\n";
				wrapper += "#define WE_NORMAL_TEXTURE_BC5 1\n";
				WLD_CORE_INFO("[surface] BC5 normal map: the wrapper reconstructs tangent Z "
					"(key='{0}')", permutationKey);
			}
			wrapper += "\n// ---- MaterialSurfaceContract.hlsli (embedded) ----\n";
			wrapper += contractText;
			if (wrapper.empty() || wrapper.back() != '\n')
				wrapper += '\n';
			wrapper += kSurfaceTemplatePrefix;
			wrapper += "\n// ---- generated default surface (from the shared field table) ----\n";
			wrapper += BuildDefaultSurfaceFunction();
			wrapper += BuildParamBlockText(params);
			wrapper += "\n// ---- user surface function ----\n#include \"";
			wrapper += kUserSourceFileName;
			wrapper += "\"\n";
			wrapper += kSurfaceTemplateSuffix;
			return wrapper;
		}

		//
		//
		std::string BuildVertexWrapperSource(const std::string& contractText, const std::string& permutationKey,
			SurfaceShaderBackend backend, const std::vector<MaterialParamDecl>& params)
		{
			return BuildWrapperSource(contractText, MaterialSurfaceCompiler::DefaultSurfaceFunctionSource(),
				permutationKey, backend, params);
		}

		bool ResolveVertexStages(const std::string& contractText,
			const std::vector<MaterialParamDecl>& params, const std::string& permutationKey,
			SurfaceShaderBackend backend, std::vector<SurfaceVertexStage>* out,
			std::vector<SurfaceDiagnostic>* diagnostics, std::string& rawToolOutput)
		{
			if (!out)
				return false;
			out->clear();

			const std::string wrapperSource = BuildVertexWrapperSource(contractText, permutationKey,
				backend, params);
			uint64_t keyHash = Fnv1a64String(wrapperSource);
			keyHash = Mix(keyHash, BackendKey(backend));
			keyHash = Mix(keyHash, permutationKey);
			keyHash = Mix(keyHash, std::to_string(kSurfaceCacheVersion));
			keyHash = Mix(keyHash, Hex(SlangToolIdentity()));
			keyHash = Mix(keyHash, SlangVersionText());
			const std::string keyHex = Hex(keyHash);

			const fs::path cacheRoot = fs::path(WLD_INTERMEDIATE_DIR) / "SurfaceShaderCache";
			const fs::path keyDir = cacheRoot / ("vs-" + keyHex);
			const std::string slangc = SlangcPath();

			std::error_code ec;
			fs::create_directories(keyDir, ec);
			if (ec)
			{
				if (diagnostics)
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Severity = "error";
					diagnostic.Message = "cannot create surface vertex cache dir: " + ec.message();
					diagnostics->push_back(std::move(diagnostic));
				}
				return false;
			}

			const fs::path wrapperPath = keyDir / "vs_wrapper.slang";
			const fs::path logPath = keyDir / "vs_compile.log";
			const fs::path userPath = keyDir / kUserSourceFileName;
			if (!WriteAllText(userPath, MaterialSurfaceCompiler::DefaultSurfaceFunctionSource())
				|| !WriteAllText(wrapperPath, wrapperSource))
			{
				if (diagnostics)
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Severity = "error";
					diagnostic.Message = "cannot write generated surface vertex source under "
						+ keyDir.string();
					diagnostics->push_back(std::move(diagnostic));
				}
				return false;
			}

			for (const SurfaceVertexEntry& entry : kSurfaceVertexEntries)
			{
				const fs::path spvPath = keyDir / (std::string(entry.FileStem) + ".spv");
				std::vector<uint8_t> bytecode;
				if (fs::is_regular_file(spvPath, ec) && fs::file_size(spvPath, ec) > 0
					&& ReadAllBytes(spvPath, bytecode) && !bytecode.empty())
				{
					SurfaceVertexStage stage;
					stage.EntryPoint = entry.EntryPoint;
					stage.Bytecode = std::move(bytecode);
					out->push_back(std::move(stage));
					continue;
				}

				fs::remove(spvPath, ec);
				const std::string arguments = BuildSlangArguments(backend, "vs_6_0",
					entry.EntryPoint, wrapperPath.string(), spvPath.string(), std::string(),
					std::vector<fs::path>());
				int exitCode = -1;
				std::string toolOutput;
				s_ToolInvocations.fetch_add(1, std::memory_order_relaxed);
				const bool launched = !slangc.empty()
					&& RunToolCapture(slangc, arguments, logPath.string(), exitCode,
					toolOutput);
				rawToolOutput += toolOutput;
				if (!toolOutput.empty() && toolOutput.back() != '\n')
					rawToolOutput += '\n';
				if (diagnostics)
				{
					const std::vector<SurfaceDiagnostic> parsed = ParseDiagnostics(toolOutput);
					diagnostics->insert(diagnostics->end(), parsed.begin(), parsed.end());
				}

				const bool ready = launched && exitCode == 0 && fs::is_regular_file(spvPath, ec)
					&& fs::file_size(spvPath, ec) > 0 && ReadAllBytes(spvPath, bytecode)
					&& !bytecode.empty();
				if (!ready)
				{
					fs::remove(spvPath, ec);
					if (diagnostics)
					{
						SurfaceDiagnostic diagnostic;
						diagnostic.Severity = "error";
						diagnostic.Message = !launched
							? ("cannot launch slangc for vertex entry " + std::string(entry.EntryPoint)
								+ ": " + (slangc.empty()
									? std::string("slangc.exe not found (set WLD_SLANG_DIR)")
									: slangc))
							: ("surface vertex entry " + std::string(entry.EntryPoint)
								+ " failed to compile (exit code " + std::to_string(exitCode) + ")");
						diagnostics->push_back(std::move(diagnostic));
					}
					out->clear();
					return false;
				}

				SurfaceVertexStage stage;
				stage.EntryPoint = entry.EntryPoint;
				stage.Bytecode = std::move(bytecode);
				out->push_back(std::move(stage));
			}
			return true;
		}
	}

	const char* MaterialSurfaceCompiler::BackendName(SurfaceShaderBackend backend)
	{
		switch (backend)
		{
			case SurfaceShaderBackend::VulkanSpirV: return "vulkan-spirv";
			case SurfaceShaderBackend::OpenGLSpirV: return "opengl-spirv";
		}
		return "unknown";
	}

	std::string MaterialSurfaceCompiler::ContractHeaderPath()
	{
		return std::string(WLD_WORLD_DIR) + "src/World/Renderer/MaterialSurfaceContract.hlsli";
	}

	std::string MaterialSurfaceCompiler::DefaultSurfaceFunctionSource()
	{
		return
			"// Engine standard surface. Change only the fields this material needs.\n"
			"// MaterialInputs is filled by the engine; Surface defaults come from the\n"
			"// engine's standard shader and stay complete even if you change nothing.\n"
			"Surface Evaluate(MaterialInputs input)\n"
			"{\n"
			"    Surface surface = MakeDefaultSurface();\n"
			"    // Examples:\n"
			"    // surface.BaseColor = float3(1.0f, 0.35f, 0.2f);\n"
			"    // surface.Roughness = 0.25f;\n"
			"    // surface.Normal = float3(0.0f, 0.0f, 1.0f);\n"
			"    return surface;\n"
			"}\n";
	}

	std::string MaterialSurfaceCompiler::WrapSurfaceSource(const std::string& userSource,
		SurfaceShaderBackend backend)
	{
		std::vector<MaterialParamDecl> params;
		std::string parseError;
		if (!ParseMaterialParams(userSource, &params, &parseError))
			params.clear();
		return WrapSurfaceSourceWithParams(userSource, params, backend);
	}

	std::string MaterialSurfaceCompiler::WrapSurfaceSourceWithParams(const std::string& userSource,
		const std::vector<MaterialParamDecl>& params, SurfaceShaderBackend backend)
	{
		std::string contractText;
		if (!ReadAllText(fs::path(ContractHeaderPath()), contractText))
			return {};
		const std::string effectiveSource = Trim(userSource).empty()
			? DefaultSurfaceFunctionSource() : userSource;
		return BuildWrapperSource(contractText, effectiveSource, "", backend, params);
	}

	std::string MaterialSurfaceCompiler::BuildParamBlockSource(const std::vector<MaterialParamDecl>& params)
	{
		return BuildParamBlockText(params);
	}

	std::string MaterialSurfaceCompiler::ReflectionPath(const SurfaceArtifact& artifact)
	{
		if (artifact.CacheKey.empty())
			return {};
		const fs::path path = fs::path(WLD_INTERMEDIATE_DIR) / "SurfaceShaderCache"
			/ artifact.CacheKey / kReflectionFileName;
		std::error_code ec;
		if (!fs::is_regular_file(path, ec))
			return {};
		const uintmax_t size = fs::file_size(path, ec);
		if (ec || size == 0)
			return {};
		return path.string();
	}

	size_t MaterialSurfaceCompiler::CacheHitCount()
	{
		return s_CacheHits.load(std::memory_order_relaxed);
	}

	size_t MaterialSurfaceCompiler::CacheMissCount()
	{
		return s_CacheMisses.load(std::memory_order_relaxed);
	}

	size_t MaterialSurfaceCompiler::ToolInvocationCount()
	{
		return s_ToolInvocations.load(std::memory_order_relaxed);
	}

	void MaterialSurfaceCompiler::ResetCounters()
	{
		s_CacheHits.store(0, std::memory_order_relaxed);
		s_CacheMisses.store(0, std::memory_order_relaxed);
		s_ToolInvocations.store(0, std::memory_order_relaxed);
	}

	void MaterialSurfaceCompiler::ClearLastGood()
	{
		std::lock_guard<std::mutex> lock(s_LastGoodMutex);
		s_LastGood.clear();
	}

	bool MaterialSurfaceCompiler::LastGood(const std::string& permutationKey, SurfaceShaderBackend backend,
		SurfaceArtifact& out)
	{
		std::lock_guard<std::mutex> lock(s_LastGoodMutex);
		const auto found = s_LastGood.find(LastGoodKey(permutationKey, backend));
		if (found == s_LastGood.end())
			return false;
		out = found->second;
		return true;
	}

	SurfaceCompileResult MaterialSurfaceCompiler::CompileSurface(const std::string& source,
		const std::string& permutationKey, SurfaceShaderBackend backend,
		const std::vector<fs::path>& includeRoots)
	{
		std::vector<MaterialParamDecl> params;
		std::string parseError;
		if (!ParseMaterialParams(source, &params, &parseError))
		{
			SurfaceCompileResult result;
			SurfaceDiagnostic diagnostic;
			diagnostic.Severity = "error";
			diagnostic.Message = "material param annotation: " + parseError;
			diagnostic.File = kUserSourceFileName;
			diagnostic.InUserSource = true;
			const size_t firstColon = parseError.find(':');
			const size_t secondColon = firstColon == std::string::npos ? std::string::npos
				: parseError.find(':', firstColon + 1);
			if (firstColon != std::string::npos && secondColon != std::string::npos)
			{
				try
				{
					diagnostic.UserLine = static_cast<uint32_t>(std::stoul(parseError.substr(0, firstColon)));
					diagnostic.UserColumn = static_cast<uint32_t>(
						std::stoul(parseError.substr(firstColon + 1, secondColon - firstColon - 1)));
					diagnostic.Line = diagnostic.UserLine;
					diagnostic.Column = diagnostic.UserColumn;
				}
				catch (const std::exception&)
				{
					diagnostic.UserLine = 0;
					diagnostic.UserColumn = 0;
				}
			}
			result.Diagnostics.push_back(std::move(diagnostic));
			SurfaceArtifact ignoredLastGood;
			result.LastGoodAvailable = LastGood(permutationKey, backend, ignoredLastGood);
			return result;
		}
		return CompileSurfaceWithParams(source, params, permutationKey, backend, includeRoots);
	}

	std::vector<fs::path> MaterialSurfaceCompiler::ResolveDependencies(const std::string& source,
		const std::vector<fs::path>& includeRoots)
	{
		const std::string effectiveSource = Trim(source).empty()
			? DefaultSurfaceFunctionSource() : source;
		return CollectSurfaceDependencies(effectiveSource, includeRoots).Paths;
	}

	SurfaceCompileResult MaterialSurfaceCompiler::CompileSurfaceWithParams(const std::string& source,
		const std::vector<MaterialParamDecl>& params, const std::string& permutationKey,
		SurfaceShaderBackend backend, const std::vector<fs::path>& includeRoots)
	{
		SurfaceCompileResult result;
		const auto started = std::chrono::steady_clock::now();
		const auto finish = [&result, started]()
		{
			result.ElapsedMilliseconds =
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
			return result;
		};

		try
		{
			SurfaceArtifact ignoredLastGood;
			result.LastGoodAvailable = LastGood(permutationKey, backend, ignoredLastGood);

			if (backend != SurfaceShaderBackend::VulkanSpirV
				&& backend != SurfaceShaderBackend::OpenGLSpirV)
			{
				SurfaceDiagnostic diagnostic;
				diagnostic.Severity = "error";
				diagnostic.Message = "surface shader backend '" + std::string(BackendName(backend)) +
					"' is not a known Slang target (expected vulkan-spirv or opengl-spirv)";
				result.Diagnostics.push_back(std::move(diagnostic));
				return finish();
			}

			{
				std::unordered_map<std::string, bool> seen;
				uint32_t textureCount = 0;
				for (const MaterialParamDecl& param : params)
				{
					const bool valid = IsUsableParamName(param.Name);
					if (!valid || seen.count(param.Name) != 0)
					{
						SurfaceDiagnostic diagnostic;
						diagnostic.Severity = "error";
						diagnostic.Message = valid
							? "material param '" + param.Name + "' is declared twice"
							: "material param name '" + param.Name + "' is not a usable HLSL identifier "
								"(reserved engine name or invalid characters)";
						result.Diagnostics.push_back(std::move(diagnostic));
						return finish();
					}
					seen.emplace(param.Name, true);
					if (IsTextureParamType(param.Type) && ++textureCount > kMaxMaterialTextureSlots)
					{
						SurfaceDiagnostic diagnostic;
						diagnostic.Severity = "error";
						diagnostic.Message = "material param '" + param.Name + "': too many Texture2D params ("
							+ std::to_string(textureCount) + "), the parameter block allows at most "
							+ std::to_string(kMaxMaterialTextureSlots) + " (t"
							+ std::to_string(ParamTextureBaseBinding()) + "..t"
							+ std::to_string(ParamTextureBaseBinding() + kMaxMaterialTextureSlots - 1)
							+ ", space2)";
						result.Diagnostics.push_back(std::move(diagnostic));
						return finish();
					}
				}
			}

			const std::string effectiveSource = Trim(source).empty()
				? DefaultSurfaceFunctionSource() : source;

			std::string contractText;
			if (!ReadAllText(fs::path(ContractHeaderPath()), contractText))
			{
				SurfaceDiagnostic diagnostic;
				diagnostic.Severity = "error";
				diagnostic.Message = "surface contract header missing: " + ContractHeaderPath();
				result.Diagnostics.push_back(std::move(diagnostic));
				return finish();
			}

			const std::string wrapperSource = BuildWrapperSource(contractText, effectiveSource,
				permutationKey, backend, params);
			const std::string paramBlockSource = BuildParamBlockText(params);
			const uint64_t sourceHash = Fnv1a64String(effectiveSource);
			uint64_t keyHash = Fnv1a64String(wrapperSource);
			keyHash = Mix(keyHash, Hex(sourceHash));
			keyHash = Mix(keyHash, Hex(Fnv1a64String(paramBlockSource)));
			keyHash = Mix(keyHash, Hex(Fnv1a64String(contractText)));
			const std::string dependencyKey = SurfaceDependencyKeyMaterial(effectiveSource, includeRoots);
			if (!dependencyKey.empty())
				keyHash = Mix(keyHash, dependencyKey);
			keyHash = Mix(keyHash, BackendKey(backend));
			keyHash = Mix(keyHash, permutationKey);
			keyHash = Mix(keyHash, std::to_string(kSurfaceCacheVersion));
			keyHash = Mix(keyHash, Hex(SlangToolIdentity()));
			keyHash = Mix(keyHash, SlangVersionText());
			const std::string keyHex = Hex(keyHash);

			std::lock_guard<std::mutex> lock(s_CompileMutex);

			const fs::path cacheRoot = fs::path(WLD_INTERMEDIATE_DIR) / "SurfaceShaderCache";
			const fs::path keyDir = cacheRoot / keyHex;
			const fs::path spvPath = keyDir / "surface.spv";
			const fs::path reflectionPath = keyDir / kReflectionFileName;

			std::error_code ec;
			if (fs::is_regular_file(spvPath, ec) && fs::file_size(spvPath, ec) > 0
				&& fs::is_regular_file(reflectionPath, ec) && fs::file_size(reflectionPath, ec) > 0)
			{
				std::vector<uint8_t> cached;
				if (ReadAllBytes(spvPath, cached) && !cached.empty())
				{
					result.Artifact.Bytecode = std::move(cached);
					result.Artifact.CacheKey = keyHex;
					result.Artifact.Backend = BackendName(backend);
					result.Artifact.EntryPoint = kSurfaceEntryPoint;
					result.Artifact.SourceHash = sourceHash;
					if (!ResolveVertexStages(contractText, params, permutationKey, backend,
						&result.Artifact.VertexStages, &result.Diagnostics, result.RawToolOutput))
					{
						result.Success = false;
						return finish();
					}
					s_CacheHits.fetch_add(1, std::memory_order_relaxed);
					result.Success = true;
					result.CacheHit = true;
					StoreLastGood(permutationKey, backend, result.Artifact);
					return finish();
				}
			}

			s_CacheMisses.fetch_add(1, std::memory_order_relaxed);
			fs::create_directories(keyDir, ec);
			if (ec)
			{
				SurfaceDiagnostic diagnostic;
				diagnostic.Severity = "error";
				diagnostic.Message = "cannot create surface cache dir: " + ec.message();
				result.Diagnostics.push_back(std::move(diagnostic));
				return finish();
			}

			const fs::path userPath = keyDir / kUserSourceFileName;
			const fs::path wrapperPath = keyDir / "surface_wrapper.slang";
			const fs::path logPath = keyDir / "surface_compile.log";
			if (!WriteAllText(userPath, effectiveSource) || !WriteAllText(wrapperPath, wrapperSource))
			{
				SurfaceDiagnostic diagnostic;
				diagnostic.Severity = "error";
				diagnostic.Message = "cannot write generated surface source under " + keyDir.string();
				result.Diagnostics.push_back(std::move(diagnostic));
				return finish();
			}

			fs::remove(spvPath, ec);
			fs::remove(reflectionPath, ec);
			const std::string slangc = SlangcPath();
			const std::string arguments = BuildSlangArguments(backend, "ps_6_0",
				kSurfaceEntryPoint, wrapperPath.string(), spvPath.string(), reflectionPath.string(),
				includeRoots);
			int exitCode = -1;
			std::string toolOutput;
			s_ToolInvocations.fetch_add(1, std::memory_order_relaxed);
			const bool launched = !slangc.empty()
				&& RunToolCapture(slangc, arguments, logPath.string(), exitCode, toolOutput);
			result.RawToolOutput = toolOutput;
			result.Diagnostics = ParseDiagnostics(toolOutput);

			std::vector<uint8_t> bytecode;
			const bool artifactReady = launched && exitCode == 0 &&
				fs::is_regular_file(spvPath, ec) && fs::file_size(spvPath, ec) > 0 &&
				ReadAllBytes(spvPath, bytecode) && !bytecode.empty();

			if (!artifactReady)
			{
				if (!launched)
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Severity = "error";
					diagnostic.Message = slangc.empty()
						? "cannot launch slangc: slangc.exe not found (set WLD_SLANG_DIR, or run "
							"tools/agents/update-slang-tool.ps1)"
						: "cannot launch slangc: " + slangc;
					result.Diagnostics.push_back(std::move(diagnostic));
					result.RawToolOutput += "\n" + result.Diagnostics.back().Message + "\n";
				}
				else if (!HasErrorDiagnostic(result.Diagnostics))
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Severity = "error";
					diagnostic.Message = toolOutput.empty()
						? "slangc failed with exit code " + std::to_string(exitCode)
						: toolOutput;
					result.Diagnostics.push_back(std::move(diagnostic));
				}
				fs::remove(spvPath, ec);
				return finish();
			}

			result.Success = true;
			result.Artifact.Bytecode = std::move(bytecode);
			result.Artifact.CacheKey = keyHex;
			result.Artifact.Backend = BackendName(backend);
			result.Artifact.EntryPoint = kSurfaceEntryPoint;
			result.Artifact.SourceHash = sourceHash;
			if (!ResolveVertexStages(contractText, params, permutationKey, backend,
				&result.Artifact.VertexStages, &result.Diagnostics, result.RawToolOutput))
			{
				result.Success = false;
				return finish();
			}
			StoreLastGood(permutationKey, backend, result.Artifact);
			return finish();
		}
		catch (const std::exception& error)
		{
			SurfaceDiagnostic diagnostic;
			diagnostic.Severity = "error";
			diagnostic.Message = std::string("surface compile threw: ") + error.what();
			result.Diagnostics.push_back(std::move(diagnostic));
			result.Success = false;
			return finish();
		}
		catch (...)
		{
			SurfaceDiagnostic diagnostic;
			diagnostic.Severity = "error";
			diagnostic.Message = "surface compile threw an unknown exception";
			result.Diagnostics.push_back(std::move(diagnostic));
			result.Success = false;
			return finish();
		}
	}
}
