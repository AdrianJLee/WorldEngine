#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/MaterialSurfaceRuntimeInternal.h"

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

		constexpr uint32_t kSurfaceCacheVersion = 20;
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
			const std::regex detail(R"(^\s*\|\s*[\^~]+\s+(.+)$)", std::regex::ECMAScript);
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
					// Slang emits its explanation on the preceding line and only the
					// location after the arrow. Keep both for the UI and build logs.
					diagnostic.Message = pendingMessage.empty() ? trimmed : pendingMessage + " " + trimmed;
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
				if (!diagnostics.empty() && pendingMessage.empty() && std::regex_match(line, match, detail))
				{
					// The marked source span carries context such as the offending
					// identifier. Keep it ahead of the long absolute path.
					auto& message = diagnostics.back().Message;
					const auto marker = message.find(" --> ");
					if (marker != std::string::npos)
					{
						const auto note = Trim(match[1].str());
						const auto colon = message.find(": ");
						if (colon < marker && note.rfind(message.substr(colon + 2, marker - colon - 2), 0) == 0)
							message.replace(colon + 2, marker - colon - 2, note);
						else if (!note.empty())
							message.insert(marker, " (" + note + ")");
					}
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
    [[vk::location(3)]] nointerpolation int EntityId : ENTITYID;
    [[vk::location(4)]] float4 WorldTangent : TANGENT;
    [[vk::location(5)]] float4 VertexColor : COLOR0;
    [[vk::location(6)]] float2 UV1 : TEXCOORD1;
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
    [[vk::location(2)]] float4 GBuffer : SV_Target2;
    [[vk::location(3)]] float4 Albedo : SV_Target3;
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
    uint4 u_LightCounts; // z[28:29] = full/base/emission, z[30] = material preview
    GpuLight u_Lights[8];
    float4 u_CameraPositionAO;
    float4 u_SkyIrradianceSH[3];
    float4 u_GIProbeVolumeBounds[2];
    float4 u_GIProbeBounceColor[2];
};

struct GpuLightEx
{
    float4 PositionType;
    float4 ColorIntensity;
    float4 DirectionRange;
    float4 Extra0;
    float4 Extra1;
};

[[vk::binding(3, 0)]] Sampler2D u_ShadowMap;

[[vk::binding(6, 0)]] cbuffer LocalShadowUniforms
{
    float4x4 u_LocalShadowVPs[16];
    float4 u_LocalShadowParams[16];
};

struct GpuGIProbeVolume
{
    float4 CenterBlend;      // xyz=center, w=blendDistance
    float4 HalfExtentsInt;   // xyz=halfExtents, w=bounceIntensity
    float4 InvRotRow0;       // xyz=worldToLocal row0, w=gridX
    float4 InvRotRow1;       // xyz=worldToLocal row1, w=gridY
    float4 InvRotRow2;       // xyz=worldToLocal row2, w=gridZ
    float4 SkyTintOffset;    // rgb=skyBounceTint, w=probeBaseIndex
    float4 GroundFlags;      // rgb=groundBounceColor, w=hasBakedGrid
    float4 Meta;             // x=activeVolumeCount (slot 0)
};

struct GpuGIProbeIrradiance
{
    float4 Faces[6];
    float4 DepthPos;
    float4 DepthNeg;
    float4 DepthVar;
};

[[vk::binding(7, 0)]] StructuredBuffer<uint4> u_ClusterLightGrid;
[[vk::binding(12, 0)]] StructuredBuffer<GpuLightEx> u_DynamicLights;
[[vk::binding(13, 0)]] Sampler2D u_LocalShadowAtlas;
[[vk::binding(14, 0)]] StructuredBuffer<GpuGIProbeVolume> u_GIProbeVolumes;
[[vk::binding(15, 0)]] StructuredBuffer<GpuGIProbeIrradiance> u_GIProbeGrid;

[[vk::binding(1, 1)]] cbuffer ObjectUniforms
{
    float4x4 u_Model;
    float4 u_BaseColor;
    float4 u_MetallicRoughness;
    float4 u_Emissive;
    float4 u_Flags;
    int4   u_EntityId;
    float4 u_MaterialEx0;
    float4 u_SubsurfaceColor;
    float4 u_TexFlagsEx;
    float4x4 u_PrevModel;
    float4 u_MaterialEx1;
};

struct WeGpuSkinBone
{
    float4x4 CurrentMatrix;
    float4   DqReal;
    float4   DqDual;
    float4   ScaleAndValid;
    float4x4 PrevMatrix;
};

struct WeGpuVertexExt
{
    float4 Tangent;
    float4 Color;
    float4 Joints1;
    float4 Weights1;
    float4 TexCoord1AndPad;
};

struct WeGpuMorphDelta
{
    float4 DeltaPos;
    float4 DeltaNormal;
    float4 DeltaTangent;
};

[[vk::binding(3, 1)]] StructuredBuffer<WeGpuSkinBone> u_Bones;
[[vk::binding(8, 1)]] StructuredBuffer<WeGpuVertexExt> u_VertexExt;
[[vk::binding(9, 1)]] StructuredBuffer<WeGpuMorphDelta> u_MorphDeltas;
[[vk::binding(10, 1)]] cbuffer MorphUniforms
{
    uint4  u_MorphInfo;
    float4 u_MorphWeights[16];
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

float3 WeDefaultSubsurfaceColor()
{
    return float3(1.0f, 0.86f, 0.72f);
}

float WeReadMorphWeight(uint targetIndex)
{
    const float4 packed = u_MorphWeights[targetIndex >> 2u];
    const uint lane = targetIndex & 3u;
    if (lane == 0u) return packed.x;
    if (lane == 1u) return packed.y;
    if (lane == 2u) return packed.z;
    return packed.w;
}

WeGpuVertexExt WeFetchVertexExt(uint vertexId, float2 uv0)
{
    if ((u_EntityId.z & 1) != 0 && u_EntityId.w > 0 && vertexId < (uint)u_EntityId.w)
        return u_VertexExt[vertexId];
    WeGpuVertexExt fallback;
    fallback.Tangent = float4(0.0f, 0.0f, 0.0f, 0.0f);
    fallback.Color = float4(1.0f, 1.0f, 1.0f, 1.0f);
    fallback.Joints1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    fallback.Weights1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    fallback.TexCoord1AndPad = float4(uv0.x, uv0.y, 0.0f, 0.0f);
    return fallback;
}

void WeApplyMorphTargets(uint vertexId, inout float3 pos, inout float3 normal, inout float4 tangent)
{
    const uint targetCount = min(u_MorphInfo.x, 64u);
    const uint vertexCount = u_MorphInfo.y;
    if (targetCount == 0u || vertexCount == 0u || vertexId >= vertexCount)
        return;
    for (uint t = 0u; t < targetCount; ++t)
    {
        const float w = WeReadMorphWeight(t);
        if (abs(w) <= 1e-5f) continue;
        const WeGpuMorphDelta delta = u_MorphDeltas[t * vertexCount + vertexId];
        pos += delta.DeltaPos.xyz * w;
        normal += delta.DeltaNormal.xyz * w;
        if (abs(tangent.w) > 0.5f)
            tangent.xyz += delta.DeltaTangent.xyz * w;
    }
    if (dot(normal, normal) > 1e-12f) normal = normalize(normal);
    if (abs(tangent.w) > 0.5f && dot(tangent.xyz, tangent.xyz) > 1e-12f)
        tangent.xyz = normalize(tangent.xyz);
}

float3 WeTransformNormal(float4x4 m, float3 n, out float outDetSign)
{
    const float3 c0 = float3(m[0][0], m[1][0], m[2][0]);
    const float3 c1 = float3(m[0][1], m[1][1], m[2][1]);
    const float3 c2 = float3(m[0][2], m[1][2], m[2][2]);
    const float3 adj0 = cross(c1, c2);
    const float3 adj1 = cross(c2, c0);
    const float3 adj2 = cross(c0, c1);
    const float det = dot(c0, adj0);
    outDetSign = (det < 0.0f) ? -1.0f : 1.0f;
    const float3 transformed = (adj0 * n.x + adj1 * n.y + adj2 * n.z) * outDetSign;
    return dot(transformed, transformed) > 1e-12f ? normalize(transformed) : float3(0.0f, 1.0f, 0.0f);
}

float4 WeTransformTangent(float4x4 m, float4 t, float detSign)
{
    if (abs(t.w) < 0.5f) return float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float3 wt = mul((float3x3)m, t.xyz);
    if (dot(wt, wt) <= 1e-12f) return float4(0.0f, 0.0f, 0.0f, 0.0f);
    return float4(normalize(wt), t.w * detSign);
}

float4x4 ComputeSkinPalette(SurfaceSkinnedInput input, float4 j1, float4 w1, bool hasSkin8)
{
    const int4 joints = (int4)round(input.Joints);
    float4x4 blended = (float4x4)0;
    [unroll] for (int index = 0; index < 4; ++index)
        blended += u_Bones[(uint)clamp(joints[index], 0, 255)].CurrentMatrix * input.Weights[index];
    if (hasSkin8)
    {
        const int4 joints1 = (int4)round(j1);
        [unroll] for (int index = 0; index < 4; ++index)
            blended += u_Bones[(uint)clamp(joints1[index], 0, 255)].CurrentMatrix * w1[index];
    }
    return blended;
}

void WeAccumulateDq(uint boneIndex, float weight, inout bool hasRef, inout float4 refReal,
    inout float4 bReal, inout float4 bDual, inout float3 bScale, inout float totalW)
{
    if (weight <= 0.0f) return;
    const WeGpuSkinBone b = u_Bones[boneIndex];
    float sign = 1.0f;
    if (!hasRef) { refReal = b.DqReal; hasRef = true; }
    else if (dot(refReal, b.DqReal) < 0.0f) { sign = -1.0f; }
    bReal += b.DqReal * (weight * sign);
    bDual += b.DqDual * (weight * sign);
    bScale += b.ScaleAndValid.xyz * weight;
    totalW += weight;
}

void WeApplyDqs(float4 j0, float4 w0, float4 j1, float4 w1, bool hasSkin8,
    inout float3 pos, inout float3 normal, inout float4 tangent)
{
    bool hasRef = false;
    float4 refReal = float4(0.0f, 0.0f, 0.0f, 1.0f);
    float4 bReal = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 bDual = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float3 bScale = float3(0.0f, 0.0f, 0.0f);
    float totalW = 0.0f;
    const int4 joints0 = (int4)round(j0);
    [unroll] for (int i = 0; i < 4; ++i)
        WeAccumulateDq((uint)clamp(joints0[i], 0, 255), w0[i], hasRef, refReal, bReal, bDual, bScale, totalW);
    if (hasSkin8)
    {
        const int4 joints1 = (int4)round(j1);
        [unroll] for (int i = 0; i < 4; ++i)
            WeAccumulateDq((uint)clamp(joints1[i], 0, 255), w1[i], hasRef, refReal, bReal, bDual, bScale, totalW);
    }
    const float normLen = length(bReal);
    if (totalW <= 1e-6f || normLen <= 1e-6f) return;
    const float4 qr = bReal / normLen;
    const float4 qd = bDual / normLen;
    const float3 avgScale = bScale / totalW;
    const float3 scaledPos = pos * avgScale;
    const float3 rotPos = scaledPos + 2.0f * cross(qr.xyz, cross(qr.xyz, scaledPos) + qr.w * scaledPos);
    const float3 trans = 2.0f * (qr.w * qd.xyz - qd.w * qr.xyz + cross(qr.xyz, qd.xyz));
    pos = rotPos + trans;
    const float3 invScale = float3(
        abs(avgScale.x) > 1e-5f ? (1.0f / avgScale.x) : 1.0f,
        abs(avgScale.y) > 1e-5f ? (1.0f / avgScale.y) : 1.0f,
        abs(avgScale.z) > 1e-5f ? (1.0f / avgScale.z) : 1.0f);
    const float3 sn = normal * invScale;
    const float3 rotN = sn + 2.0f * cross(qr.xyz, cross(qr.xyz, sn) + qr.w * sn);
    if (dot(rotN, rotN) > 1e-12f) normal = normalize(rotN);
    if (abs(tangent.w) > 0.5f)
    {
        const float3 st = tangent.xyz * avgScale;
        const float3 rotT = st + 2.0f * cross(qr.xyz, cross(qr.xyz, st) + qr.w * st);
        if (dot(rotT, rotT) > 1e-12f) tangent.xyz = normalize(rotT);
    }
}

float WeShadowIGN(float2 p)
{
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

float2 WeVogelDisk(int idx, int count, float rot)
{
    const float r = sqrt((float(idx) + 0.5f) / float(count));
    const float a = float(idx) * 2.39996323f + rot;
    return float2(cos(a), sin(a)) * r;
}

float WeSampleCascadePCSS(int cascade, float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos)
{
    const float4x4 shadowVP = u_ShadowViewProjections[cascade];
    const float clipScaleX = length(shadowVP[0].xyz);
    const float clipScaleY = length(shadowVP[1].xyz);
    const float avgClipScale = max(0.5f * (clipScaleX + clipScaleY), 1e-4f);
    const float cascadeRes = max(u_ShadowParams.z * 0.5f, 1.0f);
    const float worldTexelSize = clamp(2.0f / (avgClipScale * cascadeRes), 0.001f, 2.0f);

    const float cosTheta = saturate(dot(normal, toLightDirection));
    const float sinTheta = sqrt(max(0.0f, 1.0f - cosTheta * cosTheta));
    // Holbert normal-offset shadow bias: pushes receiver out along normal proportional to texel size and sin(theta).
    const float normalOffsetScale = worldTexelSize * (1.35f + 1.85f * sinTheta);
    const float3 normalOffsetPos = worldPosition + normal * normalOffsetScale;

    const float4 shadowPosition = mul(shadowVP, float4(normalOffsetPos, 1.0f));
    const float3 projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
    const float2 localUV = projected.xy * 0.5f + 0.5f;
    const bool isOpenGLDepth = ((u_LightCounts.z & 1u) > 0u);
    const float depth = isOpenGLDepth ? (projected.z * 0.5f + 0.5f) : projected.z;
    if (localUV.x < 0.0f || localUV.x > 1.0f || localUV.y < 0.0f || localUV.y > 1.0f || depth <= 0.0f || depth >= 1.0f)
        return 1.0f;

    // 2x2 cascade quadrant atlas mapping.
    const float2 quadOffset = float2(float(cascade % 2) * 0.5f, float(cascade / 2) * 0.5f);
    const float2 atlasUV = quadOffset + localUV * 0.5f;
    const float texelStep = u_ShadowParams.w / max(u_ShadowParams.z, 1.0f);
    const float2 texel = float2(texelStep, texelStep);
    const float2 minUV = quadOffset + texel * 1.5f;
    const float2 maxUV = quadOffset + float2(0.5f, 0.5f) - texel * 1.5f;

    const float biasBase = max(u_ShadowParams.y, 0.0010f) * (0.45f + float(cascade) * 0.20f);
    const float bias = max(biasBase * (1.0f - cosTheta), biasBase * 0.18f);

    const float rotAngle = WeShadowIGN(screenPos) * 6.2831853f;
    const float searchRadiusTexels = clamp(0.32f / worldTexelSize, 1.75f, 5.5f);

    float blockerDepthSum = 0.0f;
    float blockerCount = 0.0f;
    [unroll] for (int b = 0; b < 8; ++b)
    {
        const float2 offset = WeVogelDisk(b, 8, rotAngle) * texel * searchRadiusTexels;
        const float sd = u_ShadowMap.Sample(clamp(atlasUV + offset, minUV, maxUV)).r;
        if (sd < depth - bias)
        {
            blockerDepthSum += sd;
            blockerCount += 1.0f;
        }
    }

    if (blockerCount < 0.5f)
        return 1.0f;

    const float avgBlockerDepth = blockerDepthSum / blockerCount;
    const float zNormFactor = isOpenGLDepth ? 0.5f : 1.0f;
    const float depthPerMeter = max(length(shadowVP[2].xyz) * zNormFactor, 1e-5f);
    const float worldBlockerDist = max(depth - avgBlockerDepth, 0.0f) / depthPerMeter;
    const float penumbraWorld = 0.018f + worldBlockerDist * 0.035f;
    const float penumbraTexels = clamp(penumbraWorld / worldTexelSize, 0.75f, 4.5f);

    float visible = 0.0f;
    [unroll] for (int i = 0; i < 16; ++i)
    {
        const float2 offset = WeVogelDisk(i, 16, rotAngle) * texel * penumbraTexels;
        const float sd = u_ShadowMap.Sample(clamp(atlasUV + offset, minUV, maxUV)).r;
        visible += (depth - bias <= sd) ? 1.0f : 0.0f;
    }
    return visible * (1.0f / 16.0f);
}

float SampleDirectionalShadow(float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos)
{
    int matchedCascade = -1;
    float2 matchedUV = float2(0.0f, 0.0f);
    const bool isOpenGLDepth = ((u_LightCounts.z & 1u) > 0u);

    [unroll] for (int c = 0; c < 4; ++c)
    {
        const float4 sp = mul(u_ShadowViewProjections[c], float4(worldPosition, 1.0f));
        const float3 pr = sp.xyz / max(sp.w, 1e-5f);
        const float2 uv = pr.xy * 0.5f + 0.5f;
        const float d = isOpenGLDepth ? (pr.z * 0.5f + 0.5f) : pr.z;
        if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f && d >= 0.0f && d <= 1.0f)
        {
            matchedCascade = c;
            matchedUV = uv;
            break;
        }
    }

    if (matchedCascade < 0)
        return 1.0f;

    float shadow = WeSampleCascadePCSS(matchedCascade, worldPosition, normal, toLightDirection, screenPos);

    if (matchedCascade < 3)
    {
        const float edgeDist = min(min(matchedUV.x, 1.0f - matchedUV.x), min(matchedUV.y, 1.0f - matchedUV.y));
        if (edgeDist < 0.12f)
        {
            const float nextShadow = WeSampleCascadePCSS(matchedCascade + 1, worldPosition, normal, toLightDirection, screenPos);
            shadow = lerp(nextShadow, shadow, smoothstep(0.0f, 0.12f, edgeDist));
        }
    }
    return shadow;
}

float SampleDirectionalShadow(float3 worldPosition, float3 normal, float3 toLightDirection)
{
    return SampleDirectionalShadow(worldPosition, normal, toLightDirection, float2(0.0f, 0.0f));
}

SurfaceVSOutput BuildVSOutput(float4 worldPosition, float3 worldNormal, float4 worldTangent,
    float2 uv, float2 uv1, float4 vertexColor, int entityId)
{
    SurfaceVSOutput output;
    if ((u_EntityId.z & (1 << 20)) != 0)
    {
        const int tile = u_EntityId.y;
        if (tile >= 4)
            output.Position = mul(u_LocalShadowVPs[(uint)clamp(tile - 4, 0, 15)], worldPosition);
        else
            output.Position = mul(u_ShadowViewProjections[(uint)clamp(tile, 0, 3)], worldPosition);
    }
    else
        output.Position = mul(u_ViewProjection, worldPosition);
    output.WorldNormal = worldNormal;
    output.WorldPosition = worldPosition.xyz;
    output.UV = uv;
    output.EntityId = entityId;
    output.WorldTangent = worldTangent;
    output.VertexColor = vertexColor;
    output.UV1 = uv1;
    return output;
}

[shader("vertex")]
SurfaceVSOutput VSMain(SurfaceVSInput input, uint vertexId : SV_VertexID)
{
    const WeGpuVertexExt ext = WeFetchVertexExt(vertexId, input.UV);
    float3 localPos = input.Position;
    float3 localNormal = input.Normal;
    float4 localTangent = ext.Tangent;
    WeApplyMorphTargets(vertexId, localPos, localNormal, localTangent);
    const float4 worldPosition = mul(u_Model, float4(localPos, 1.0f));
    float detSign = 1.0f;
    const float3 worldNormal = WeTransformNormal(u_Model, localNormal, detSign);
    const float4 worldTangent = WeTransformTangent(u_Model, localTangent, detSign);
    return BuildVSOutput(worldPosition, worldNormal, worldTangent, input.UV, ext.TexCoord1AndPad.xy, ext.Color, u_EntityId.x);
}

[shader("vertex")]
SurfaceVSOutput VSMainInstanced(SurfaceInstancedInput input, uint vertexId : SV_VertexID)
{
    const WeGpuVertexExt ext = WeFetchVertexExt(vertexId, input.UV);
    const float4x4 model = float4x4(input.Row0, input.Row1, input.Row2, input.Row3);
    const float4 worldPosition = mul(model, float4(input.Position, 1.0f));
    float detSign = 1.0f;
    const float3 worldNormal = WeTransformNormal(model, input.Normal, detSign);
    const float4 worldTangent = WeTransformTangent(model, ext.Tangent, detSign);
    return BuildVSOutput(worldPosition, worldNormal, worldTangent, input.UV, ext.TexCoord1AndPad.xy, ext.Color * input.Color,
        (int)((uint)input.EntityId.x | ((uint)input.EntityId.y << 16u)));
}

[shader("vertex")]
SurfaceVSOutput VSMainSkinned(SurfaceSkinnedInput input, uint vertexId : SV_VertexID)
{
    const WeGpuVertexExt ext = WeFetchVertexExt(vertexId, input.UV);
    float3 localPos = input.Position;
    float3 localNormal = input.Normal;
    float4 localTangent = ext.Tangent;
    WeApplyMorphTargets(vertexId, localPos, localNormal, localTangent);
    const bool useDqs = (u_EntityId.z & 2) != 0;
    const bool hasSkin8 = (u_EntityId.z & 4) != 0;
    if (useDqs)
    {
        WeApplyDqs(input.Joints, input.Weights, ext.Joints1, ext.Weights1, hasSkin8, localPos, localNormal, localTangent);
    }
    else if (any(input.Weights != 0.0f) || (hasSkin8 && any(ext.Weights1 != 0.0f)))
    {
        const float4x4 palette = ComputeSkinPalette(input, ext.Joints1, ext.Weights1, hasSkin8);
        const float4 skinnedPos = mul(palette, float4(localPos, 1.0f));
        if (all(isfinite(skinnedPos)))
        {
            float skinDetSign = 1.0f;
            localPos = skinnedPos.xyz;
            localNormal = WeTransformNormal(palette, localNormal, skinDetSign);
            localTangent = WeTransformTangent(palette, localTangent, skinDetSign);
        }
    }
    const float4 worldPosition = mul(u_Model, float4(localPos, 1.0f));
    float detSign = 1.0f;
    const float3 worldNormal = WeTransformNormal(u_Model, localNormal, detSign);
    const float4 worldTangent = WeTransformTangent(u_Model, localTangent, detSign);
    return BuildVSOutput(worldPosition, worldNormal, worldTangent, input.UV, ext.TexCoord1AndPad.xy, ext.Color, u_EntityId.x);
}

MaterialInputs BuildMaterialInputs(SurfaceVSOutput input)
{
    MaterialInputs materialInputs;
    materialInputs.UV = input.UV;
    materialInputs.UV1 = input.UV1;
    materialInputs.VertexColor = input.VertexColor;
    materialInputs.WorldPosition = input.WorldPosition;
    materialInputs.WorldNormal = dot(input.WorldNormal, input.WorldNormal) > 1e-10f
        ? normalize(input.WorldNormal) : float3(0.0f, 1.0f, 0.0f);
    float handedness = 1.0f;
    if (abs(input.WorldTangent.w) > 0.5f && dot(input.WorldTangent.xyz, input.WorldTangent.xyz) > 1e-8f)
    {
        float3 orthoT = input.WorldTangent.xyz - materialInputs.WorldNormal * dot(input.WorldTangent.xyz, materialInputs.WorldNormal);
        if (dot(orthoT, orthoT) > 1e-8f)
        {
            materialInputs.WorldTangent = normalize(orthoT);
            handedness = input.WorldTangent.w < 0.0f ? -1.0f : 1.0f;
        }
        else
        {
            const float3 axis = abs(materialInputs.WorldNormal.y) < 0.99f
                ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
            materialInputs.WorldTangent = normalize(cross(axis, materialInputs.WorldNormal));
        }
    }
    else
    {
        const float3 dpdx = ddx(input.WorldPosition);
        const float3 dpdy = ddy(input.WorldPosition);
        const float2 duvdx = ddx(input.UV);
        const float2 duvdy = ddy(input.UV);
        float3 tangent = dpdx * duvdy.y - dpdy * duvdx.y;
        tangent = tangent - materialInputs.WorldNormal * dot(tangent, materialInputs.WorldNormal);
        if (dot(tangent, tangent) < 1e-12f)
        {
            const float3 axis = abs(materialInputs.WorldNormal.y) < 0.99f
                ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
            tangent = cross(axis, materialInputs.WorldNormal);
        }
        materialInputs.WorldTangent = normalize(tangent);
    }
    const float3 bitangent = cross(materialInputs.WorldNormal, materialInputs.WorldTangent) * handedness;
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

float WePow5(float value)
{
    const float clamped = saturate(value);
    const float sq = clamped * clamped;
    return sq * sq * clamped;
}

float WeEvaluateChebyshevWeight(GpuGIProbeIrradiance pr, float3 dirFromProbe, float distToProbe)
{
    if (pr.DepthVar.w < 0.5f) return 1.0f;
    float3 dSq = dirFromProbe * dirFromProbe;
    float muX = (dirFromProbe.x >= 0.0f) ? pr.DepthPos.x : pr.DepthNeg.x;
    float muY = (dirFromProbe.y >= 0.0f) ? pr.DepthPos.y : pr.DepthNeg.y;
    float muZ = (dirFromProbe.z >= 0.0f) ? pr.DepthPos.z : pr.DepthNeg.z;
    float meanDist = muX * dSq.x + muY * dSq.y + muZ * dSq.z;
    if (distToProbe <= meanDist) return 1.0f;
    float variance = max(dot(dSq, pr.DepthVar.xyz), 0.025f);
    float delta = distToProbe - meanDist;
    float cheb = variance / (variance + delta * delta);
    return max(cheb * cheb * cheb, 0.004f);
}

float3 WeSampleAmbientCubeProbe(uint probeIdx, float3 N, out float outSkyVis)
{
    GpuGIProbeIrradiance pr = u_GIProbeGrid[probeIdx];
    float3 nSq = N * N;
    int ix = N.x >= 0.0f ? 0 : 1;
    int iy = N.y >= 0.0f ? 2 : 3;
    int iz = N.z >= 0.0f ? 4 : 5;
    outSkyVis = saturate(nSq.x * pr.Faces[ix].a + nSq.y * pr.Faces[iy].a + nSq.z * pr.Faces[iz].a);
    return nSq.x * pr.Faces[ix].rgb + nSq.y * pr.Faces[iy].rgb + nSq.z * pr.Faces[iz].rgb;
}

float3 EvaluateEngineGIIrradiance(float3 worldPos, float3 worldNormal)
{
    const float3 N = dot(worldNormal, worldNormal) > 1e-10f ? normalize(worldNormal) : float3(0.0f, 1.0f, 0.0f);
    const float upHemisphere = saturate(N.y * 0.5f + 0.5f);
    const float horizonWeight = 1.0f - abs(N.y);
    float3 skyIrr = lerp(u_SkyIrradianceSH[2].rgb, u_SkyIrradianceSH[0].rgb, upHemisphere)
        + u_SkyIrradianceSH[1].rgb * (horizonWeight * 0.45f);

    if (u_LightCounts.x > 0u)
    {
        const float3 rawSunDir = u_Lights[0].DirectionRange.xyz;
        const float3 sunDir = dot(rawSunDir, rawSunDir) > 1e-10f ? normalize(rawSunDir) : float3(0.0f, -1.0f, 0.0f);
        const float3 toSun = -sunDir;
        const float forwardScatter = saturate(dot(N, toSun) * 0.5f + 0.5f);
        const float bounceLobe = saturate(dot(N, float3(-toSun.x, abs(toSun.y), -toSun.z)));
        const float3 sunCol = u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f);
        skyIrr += sunCol * (forwardScatter * 0.06f + bounceLobe * 0.04f) * u_SkyIrradianceSH[1].w;
    }

    const uint volCount = min((uint)round(max(u_GIProbeVolumes[0].Meta.x, 0.0f)), 16u);
    if (volCount > 0u)
    {
        float3 bakedAccum = float3(0.0f, 0.0f, 0.0f);
        float skyVisAccum = 0.0f;
        float weightSum = 0.0f;
        const float3 biasedPos = worldPos + N * 0.12f;

        for (uint v = 0u; v < volCount; ++v)
        {
            const GpuGIProbeVolume vol = u_GIProbeVolumes[v];
            const float intensity = vol.HalfExtentsInt.w;
            if (intensity <= 0.0f) continue;

            const float3 rel = biasedPos - vol.CenterBlend.xyz;
            const float3 localPos = float3(dot(vol.InvRotRow0.xyz, rel), dot(vol.InvRotRow1.xyz, rel), dot(vol.InvRotRow2.xyz, rel));
            const float3 halfExt = max(vol.HalfExtentsInt.xyz, float3(0.1f, 0.1f, 0.1f));
            const float blendDist = max(vol.CenterBlend.w, 0.05f);
            const float outsideDist = length(max(abs(localPos) - halfExt, float3(0.0f, 0.0f, 0.0f)));
            if (outsideDist >= blendDist) continue;

            const float t = saturate(outsideDist / blendDist);
            const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));

            if (vol.GroundFlags.w > 0.5f)
            {
                const uint gx = max(1u, (uint)round(vol.InvRotRow0.w));
                const uint gy = max(1u, (uint)round(vol.InvRotRow1.w));
                const uint gz = max(1u, (uint)round(vol.InvRotRow2.w));
                const uint baseIdx = (uint)round(max(vol.SkyTintOffset.w, 0.0f));
                const float3 usableHalf = halfExt * 0.90f;
                const float3 uvw = saturate((localPos / usableHalf) * 0.5f + 0.5f);
                const float fx = uvw.x * float(gx - 1u);
                const float fy = uvw.y * float(gy - 1u);
                const float fz = uvw.z * float(gz - 1u);
                const uint x0 = min((uint)fx, gx - 1u);
                const uint y0 = min((uint)fy, gy - 1u);
                const uint z0 = min((uint)fz, gz - 1u);
                const uint x1 = min(x0 + 1u, gx - 1u);
                const uint y1 = min(y0 + 1u, gy - 1u);
                const uint z1 = min(z0 + 1u, gz - 1u);
                const float tx = fx - float(x0);
                const float ty = fy - float(y0);
                const float tz = fz - float(z0);

                const float3 rotCol0 = float3(vol.InvRotRow0.x, vol.InvRotRow1.x, vol.InvRotRow2.x);
                const float3 rotCol1 = float3(vol.InvRotRow0.y, vol.InvRotRow1.y, vol.InvRotRow2.y);
                const float3 rotCol2 = float3(vol.InvRotRow0.z, vol.InvRotRow1.z, vol.InvRotRow2.z);

                float3 cellIrr = float3(0.0f, 0.0f, 0.0f);
                float cellSky = 0.0f;
                float cellW = 0.0f;
                [unroll] for (int dz = 0; dz <= 1; ++dz)
                {
                    const uint iz = (dz != 0) ? z1 : z0;
                    const float wz = (dz != 0) ? tz : (1.0f - tz);
                    const float pzL = (gz > 1u) ? ((float(iz) / float(gz - 1u) * 2.0f - 1.0f) * usableHalf.z) : 0.0f;
                    [unroll] for (int dy = 0; dy <= 1; ++dy)
                    {
                        const uint iy = (dy != 0) ? y1 : y0;
                        const float wy = (dy != 0) ? ty : (1.0f - ty);
                        const float pyL = (gy > 1u) ? ((float(iy) / float(gy - 1u) * 2.0f - 1.0f) * usableHalf.y) : 0.0f;
                        [unroll] for (int dx = 0; dx <= 1; ++dx)
                        {
                            const uint ix = (dx != 0) ? x1 : x0;
                            const float wx = (dx != 0) ? tx : (1.0f - tx);
                            const float pxL = (gx > 1u) ? ((float(ix) / float(gx - 1u) * 2.0f - 1.0f) * usableHalf.x) : 0.0f;
                            const uint pIdx = baseIdx + (iz * gy + iy) * gx + ix;
                            const GpuGIProbeIrradiance pr = u_GIProbeGrid[pIdx];
                            const float3 probeWorld = vol.CenterBlend.xyz + rotCol0 * pxL + rotCol1 * pyL + rotCol2 * pzL;
                            const float3 toProbe = probeWorld - biasedPos;
                            const float dist = length(toProbe);
                            const float3 dirToProbe = (dist > 1e-4f) ? (toProbe / dist) : N;
                            const float backDot = saturate(dot(dirToProbe, N) * 0.5f + 0.5f);
                            const float pw = max(max(wx * wy * wz, 1e-4f) * (backDot * backDot + 0.06f) * WeEvaluateChebyshevWeight(pr, -dirToProbe, dist) * ((pr.DepthPos.w > 0.42f) ? 0.02f : 1.0f), 1e-6f);
                            float sv;
                            cellIrr += WeSampleAmbientCubeProbe(pIdx, N, sv) * pw;
                            cellSky += sv * pw;
                            cellW += pw;
                        }
                    }
                }
                float3 volIrr = (cellW > 1e-6f ? (cellIrr / cellW) : float3(0.0f, 0.0f, 0.0f)) * intensity;
                float volSky = cellW > 1e-6f ? (cellSky / cellW) : 1.0f;
                float3 artTint = lerp(vol.GroundFlags.rgb, vol.SkyTintOffset.rgb, upHemisphere);
                volIrr *= lerp(float3(1.0f, 1.0f, 1.0f), clamp(artTint * 1.4f, 0.5f, 1.5f), 0.25f);
                bakedAccum += volIrr * w;
                skyVisAccum += volSky * w;
                weightSum += w;
            }
            else
            {
                const float normY = saturate(localPos.y / halfExt.y * 0.5f + 0.5f);
                const float3 probeIrr = lerp(vol.GroundFlags.rgb, vol.SkyTintOffset.rgb, saturate(lerp(upHemisphere, normY, 0.35f))) * intensity;
                bakedAccum += probeIrr * w;
                skyVisAccum += 0.65f * w;
                weightSum += w;
            }
        }
        if (weightSum > 1e-4f)
        {
            const float volWeight = saturate(weightSum);
            const float3 occludedSky = skyIrr * lerp(0.18f, 1.0f, saturate(skyVisAccum / weightSum));
            skyIrr = lerp(skyIrr, occludedSky * 0.30f + (bakedAccum / weightSum) * 0.85f, volWeight);
            return max(skyIrr, float3(0.0f, 0.0f, 0.0f));
        }
    }

    if (u_GIProbeBounceColor[1].w > 0.5f && u_GIProbeVolumeBounds[1].w > 0.0f)
    {
        const float3 localOffset = worldPos - u_GIProbeVolumeBounds[0].xyz;
        const float3 halfExt = max(u_GIProbeVolumeBounds[1].xyz, float3(1e-4f, 1e-4f, 1e-4f));
        const float outsideDist = length(max(abs(localOffset) - halfExt, float3(0.0f, 0.0f, 0.0f)));
        const float blendDist = max(u_GIProbeVolumeBounds[0].w, 1e-4f);
        if (outsideDist < blendDist)
        {
            const float t = saturate(outsideDist / blendDist);
            const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));
            const float3 probeIrr = lerp(u_GIProbeBounceColor[1].rgb, u_GIProbeBounceColor[0].rgb, saturate(lerp(upHemisphere, saturate(localOffset.y / halfExt.y * 0.5f + 0.5f), 0.35f))) * u_GIProbeVolumeBounds[1].w;
            skyIrr = lerp(skyIrr, skyIrr * 0.35f + probeIrr, w);
        }
    }
    return max(skyIrr, float3(0.0f, 0.0f, 0.0f));
}

float2 WeOctWrap(float2 v)
{
    return (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
}

float2 WeOctEncodeNormal(float3 n)
{
    float3 v = dot(n, n) > 1e-10f ? normalize(n) : float3(0.0f, 1.0f, 0.0f);
    float invL1 = 1.0f / max(abs(v.x) + abs(v.y) + abs(v.z), 1e-6f);
    v *= invL1;
    if (v.z < 0.0f)
        v.xy = WeOctWrap(v.xy);
    return v.xy;
}

float3 WeApplyAcesTonemap(float3 color)
{
    const float3 x = max(color, float3(0.0f, 0.0f, 0.0f));
    return saturate((x * (2.51f * x + float3(0.03f, 0.03f, 0.03f)))
        / (x * (2.43f * x + float3(0.59f, 0.59f, 0.59f)) + float3(0.14f, 0.14f, 0.14f)));
}

float WeSampleLocalSpotShadow(int slotIndex, float3 worldPos, float3 normal, float3 toLight, float2 screenPos)
{
    if (slotIndex < 0 || slotIndex > 15) return 1.0f;
    float4 params = u_LocalShadowParams[slotIndex];
    if (params.w < 0.5f) return 1.0f;
    float4 sp = mul(u_LocalShadowVPs[slotIndex], float4(worldPos, 1.0f));
    if (sp.w <= 1e-5f) return 1.0f;
    float3 pr = sp.xyz / sp.w;
    float2 uv = pr.xy * 0.5f + 0.5f;
    float depth = ((u_LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
    if (uv.x <= 0.0f || uv.x >= 1.0f || uv.y <= 0.0f || uv.y >= 1.0f || depth <= 0.0f || depth >= 1.0f) return 1.0f;
    float2 qOff = params.xy;
    float tileScale = (params.z > 0.05f) ? params.z : 0.25f;
    float2 atlasUV = qOff + uv * tileScale;
    float2 texel = float2(1.0f / max(u_ShadowParams.z, 1.0f), 1.0f / max(u_ShadowParams.z, 1.0f));
    float2 minUV = qOff + texel * 1.5f;
    float2 maxUV = qOff + float2(tileScale, tileScale) - texel * 1.5f;
    float bias = max(0.0022f * (1.0f - saturate(dot(normal, toLight))), 0.00077f);
    float rot = WeShadowIGN(screenPos + float2(13.7f, 29.1f)) * 6.2831853f;
    float vis = 0.0f;
    [unroll] for (int i = 0; i < 9; ++i)
    {
        float sd = u_LocalShadowAtlas.Sample(clamp(atlasUV + WeVogelDisk(i, 9, rot) * texel * 2.25f, minUV, maxUV)).r;
        vis += (depth - bias <= sd) ? 1.0f : 0.0f;
    }
    return vis * (1.0f / 9.0f);
}

float WeSampleLocalPointShadow(int baseSlot, float3 lightPos, float3 worldPos, float3 normal, float3 toLight, float2 screenPos)
{
    if (baseSlot < 0 || baseSlot > 10) return 1.0f;
    float3 d = worldPos - lightPos;
    float3 ad = abs(d);
    int face = 0;
    if (ad.x >= ad.y && ad.x >= ad.z)      face = (d.x >= 0.0f) ? 0 : 1;
    else if (ad.y >= ad.x && ad.y >= ad.z) face = (d.y >= 0.0f) ? 2 : 3;
    else                                   face = (d.z >= 0.0f) ? 4 : 5;
    return WeSampleLocalSpotShadow(baseSlot + face, worldPos, normal, toLight, screenPos);
}

struct WeSurfaceBSDF
{
    float3 Albedo;
    float  Metallic;
    float  Roughness;
    float3 F0;
    float3 SubsurfaceColor;
    float  Subsurface;
    float  Anisotropy;
    float  Sheen;
    float  ClearCoat;
    float  ClearCoatRoughness;
};

float WeSheenDirectionalAlbedo(float NdotX, float sheenRoughness)
{
    const float t = 1.0f - saturate(NdotX);
    const float grazing = t * t * t;
    const float r = saturate(sheenRoughness);
    const float base = lerp(0.08f, 0.24f, r);
    return saturate(base + (0.68f - 0.28f * r) * grazing);
}

float WeResolveEffectiveClearCoat(float clearCoat, float clearCoatRoughness, float metallic, float roughness, float sheen, out float outCoatRoughness)
{
    float coat = saturate(clearCoat);
    outCoatRoughness = clamp(clearCoatRoughness, 0.04f, 1.0f);
    if (coat <= 1e-3f && sheen <= 1e-3f && metallic < 0.25f && roughness < 0.38f)
    {
        coat = saturate((0.38f - roughness) / 0.25f) * (1.0f - metallic * 4.0f) * 0.45f;
        outCoatRoughness = 0.07f;
    }
    return coat;
}

float3 WeEvaluateDirectBSDF(float3 N, float3 T, float3 B, float3 V, float3 L, WeSurfaceBSDF bsdf, float3 radiance)
{
    const float kPi = 3.14159265f;
    const float NdotV = max(dot(N, V), 1e-4f);
    const float rawNdotL = dot(N, L);
    const float NdotL = max(rawNdotL, 0.0f);
    const bool hasSubsurface = (bsdf.Subsurface > 1e-3f);
    if (NdotL <= 0.0f && !hasSubsurface)
        return float3(0.0f, 0.0f, 0.0f);

    const float3 halfRaw = V + L;
    const float3 H = dot(halfRaw, halfRaw) > 1e-10f ? normalize(halfRaw) : N;
    const float NdotH = max(dot(N, H), 0.0f);
    const float HdotV = max(dot(H, V), 0.0f);
    const float3 F = bsdf.F0 + (float3(1.0f, 1.0f, 1.0f) - bsdf.F0) * WePow5(1.0f - HdotV);

    float3 baseSpecular = float3(0.0f, 0.0f, 0.0f);
    float3 sheenBrdf = float3(0.0f, 0.0f, 0.0f);
    float sheenBaseAtten = 1.0f;
    float clearcoatSpec = 0.0f;

    float effectiveCoatRoughness = 0.08f;
    const float effectiveCoat = WeResolveEffectiveClearCoat(
        bsdf.ClearCoat, bsdf.ClearCoatRoughness, bsdf.Metallic, bsdf.Roughness, bsdf.Sheen, effectiveCoatRoughness);
    const float Fc = 0.04f + 0.96f * WePow5(1.0f - HdotV);
    const float coatAtten = saturate(1.0f - Fc * effectiveCoat);

    if (NdotL > 0.0f)
    {
        // 1. Anisotropic or Isotropic GGX Microfacet Specular (Heitz 2014)
        const float alpha = bsdf.Roughness * bsdf.Roughness;
        if (abs(bsdf.Anisotropy) > 1e-3f)
        {
            const float alphaT = max(alpha * (1.0f + bsdf.Anisotropy), 0.002f);
            const float alphaB = max(alpha * (1.0f - bsdf.Anisotropy), 0.002f);
            const float TdotH = dot(T, H);
            const float BdotH = dot(B, H);
            const float a2 = alphaT * alphaB;
            const float3 vVec = float3(alphaB * TdotH, alphaT * BdotH, a2 * NdotH);
            const float v2 = max(dot(vVec, vVec), 1e-12f);
            const float w2 = a2 / v2;
            const float dAniso = a2 * w2 * w2 / kPi;

            const float TdotV = dot(T, V);
            const float BdotV = dot(B, V);
            const float TdotL = dot(T, L);
            const float BdotL = dot(B, L);
            const float lambdaV = NdotL * length(float3(alphaT * TdotV, alphaB * BdotV, NdotV));
            const float lambdaL = NdotV * length(float3(alphaT * TdotL, alphaB * BdotL, NdotL));
            const float vAniso = 0.5f / max(lambdaV + lambdaL, 1e-5f);
            baseSpecular = (dAniso * vAniso) * F;
        }
        else
        {
            const float a2 = alpha * alpha;
            const float denomD = NdotH * NdotH * (a2 - 1.0f) + 1.0f;
            const float D = a2 / max(kPi * denomD * denomD, 1e-12f);
            const float rp1 = bsdf.Roughness + 1.0f;
            const float kG = (rp1 * rp1) / 8.0f;
            const float G = (NdotV / max(NdotV * (1.0f - kG) + kG, 1e-5f))
                * (NdotL / max(NdotL * (1.0f - kG) + kG, 1e-5f));
            baseSpecular = (D * G * F) / max(4.0f * NdotV * NdotL, 1e-4f);
        }

        // 2. Estevez/Conty Charlie Cloth Sheen BRDF with Ashikhmin grazing visibility
        if (bsdf.Sheen > 1e-3f)
        {
            const float sheenR = clamp(bsdf.Roughness, 0.08f, 1.0f);
            const float invR = 1.0f / sheenR;
            const float sin2H = max(1.0f - NdotH * NdotH, 0.0f);
            const float dCharlie = (2.0f + invR) * pow(max(sin2H, 1e-6f), invR * 0.5f) / (2.0f * kPi);
            const float vSheen = 1.0f / max(4.0f * (NdotL + NdotV - NdotL * NdotV), 1e-4f);
            const float3 sheenColor = lerp(float3(1.0f, 1.0f, 1.0f),
                saturate(bsdf.Albedo * 1.15f + float3(0.08f, 0.08f, 0.08f)), 0.35f);
            sheenBrdf = sheenColor * (dCharlie * vSheen * bsdf.Sheen);
            const float sheenMax = max(sheenColor.r, max(sheenColor.g, sheenColor.b)) * bsdf.Sheen;
            const float sheenE = max(WeSheenDirectionalAlbedo(NdotV, sheenR), WeSheenDirectionalAlbedo(NdotL, sheenR));
            sheenBaseAtten = saturate(1.0f - sheenMax * sheenE);
        }

        // 4. Energy-Conserving Physical Clearcoat (IOR 1.5, Smith GGX visibility)
        if (effectiveCoat > 1e-3f)
        {
            const float coatAlpha = effectiveCoatRoughness * effectiveCoatRoughness;
            const float coatA2 = coatAlpha * coatAlpha;
            const float cDenom = NdotH * NdotH * (coatA2 - 1.0f) + 1.0f;
            const float Dc = coatA2 / max(kPi * cDenom * cDenom, 1e-12f);
            const float coatVisV = NdotL * sqrt(NdotV * NdotV * (1.0f - coatA2) + coatA2);
            const float coatVisL = NdotV * sqrt(NdotL * NdotL * (1.0f - coatA2) + coatA2);
            const float Vc = 0.5f / max(coatVisV + coatVisL, 1e-5f);
            clearcoatSpec = Dc * Vc * Fc * effectiveCoat;
        }
    }

    // 3. Diffuse + Burley Subsurface Scattering & View-Dependent Back-Lit Transmission
    const float3 kD = (float3(1.0f, 1.0f, 1.0f) - F) * (1.0f - bsdf.Metallic) * sheenBaseAtten;
    float3 diffuseTerm = kD * bsdf.Albedo * (NdotL / kPi);
    float3 transmission = float3(0.0f, 0.0f, 0.0f);
    if (hasSubsurface)
    {
        const float wrap = 0.5f * bsdf.Subsurface;
        const float wrapFactor = saturate((rawNdotL + wrap) / (1.0f + wrap));
        const float wrapNorm = wrapFactor / (kPi * (1.0f + wrap));
        const float scatterBand = saturate(1.0f - abs(rawNdotL)) * wrapFactor;
        const float3 sssTint = lerp(float3(1.0f, 1.0f, 1.0f), bsdf.SubsurfaceColor, saturate(0.35f + 0.65f * scatterBand));
        const float3 sssDiffuse = kD * bsdf.Albedo * sssTint * wrapNorm;
        diffuseTerm = lerp(diffuseTerm, sssDiffuse, bsdf.Subsurface);

        const float3 backVec = L + N * 0.4f;
        const float backLenSq = dot(backVec, backVec);
        const float3 backDir = backLenSq > 1e-8f ? -normalize(backVec) : -L;
        const float backLit = pow(saturate(dot(V, backDir)), 3.0f);
        const float3 transColor = bsdf.SubsurfaceColor * (0.35f + 0.65f * bsdf.Albedo);
        transmission = transColor * ((1.0f - bsdf.Metallic) * bsdf.Subsurface * (backLit * 0.45f / kPi));
    }

    const float coatExitAtten = saturate(1.0f - (0.04f + 0.96f * WePow5(1.0f - NdotV)) * effectiveCoat);
    const float3 baseSurface = (diffuseTerm + (baseSpecular * sheenBaseAtten + sheenBrdf) * NdotL) * coatAtten + transmission * coatExitAtten;
    const float3 directColor = baseSurface + float3(clearcoatSpec, clearcoatSpec, clearcoatSpec) * NdotL;
    return max(directColor * radiance, float3(0.0f, 0.0f, 0.0f));
}

float3 WeLtcEdgeVec(float3 v1, float3 v2)
{
    float x = clamp(dot(v1, v2), -0.9999f, 0.9999f);
    float y = abs(x);
    float v = (0.8543985f + (0.4965155f + 0.0145206f * y) * y) / max(3.4175940f + (4.1616724f + y) * y, 1e-5f);
    return cross(v1, v2) * ((x > 0.0f) ? v : (0.5f * rsqrt(max(1.0f - x * x, 1e-7f)) - v));
}

float WeLtcClipQuad(float3 p0, float3 p1, float3 p2, float3 p3)
{
    int cfg = (p0.z > 0.0f ? 1 : 0) + (p1.z > 0.0f ? 2 : 0) + (p2.z > 0.0f ? 4 : 0) + (p3.z > 0.0f ? 8 : 0);
    if (cfg == 0 || cfg == 5 || cfg == 10) return 0.0f;
    float3 L[5] = { p0, p1, p2, p3, p0 };
    int n = 4;
    if (cfg == 1)       { n = 3; L[1] = -p1.z * p0 + p0.z * p1; L[2] = -p3.z * p0 + p0.z * p3; }
    else if (cfg == 2)  { n = 3; L[0] = -p0.z * p1 + p1.z * p0; L[2] = -p2.z * p1 + p1.z * p2; }
    else if (cfg == 3)  { n = 4; L[2] = -p2.z * p1 + p1.z * p2; L[3] = -p3.z * p0 + p0.z * p3; }
    else if (cfg == 4)  { n = 3; L[0] = -p3.z * p2 + p2.z * p3; L[1] = -p1.z * p2 + p2.z * p1; L[2] = p2; }
    else if (cfg == 6)  { n = 4; L[0] = -p0.z * p1 + p1.z * p0; L[3] = -p3.z * p2 + p2.z * p3; }
    else if (cfg == 7)  { n = 5; L[4] = -p3.z * p0 + p0.z * p3; L[3] = -p3.z * p2 + p2.z * p3; }
    else if (cfg == 8)  { n = 3; L[0] = -p0.z * p3 + p3.z * p0; L[1] = -p2.z * p3 + p3.z * p2; L[2] = p3; }
    else if (cfg == 9)  { n = 4; L[1] = -p1.z * p0 + p0.z * p1; L[2] = -p2.z * p3 + p3.z * p2; }
    else if (cfg == 11) { n = 5; L[4] = L[3]; L[3] = -p2.z * p3 + p3.z * p2; L[2] = -p2.z * p1 + p1.z * p2; }
    else if (cfg == 12) { n = 4; L[0] = -p0.z * p3 + p3.z * p0; L[1] = -p1.z * p2 + p2.z * p1; }
    else if (cfg == 13) { n = 5; L[4] = L[3]; L[3] = L[2]; L[2] = -p1.z * p2 + p2.z * p1; L[1] = -p1.z * p0 + p0.z * p1; }
    else if (cfg == 14) { n = 5; L[4] = -p0.z * p3 + p3.z * p0; L[0] = -p0.z * p1 + p1.z * p0; }
    L[0] = normalize(L[0]); L[1] = normalize(L[1]); L[2] = normalize(L[2]);
    if (n >= 4) L[3] = normalize(L[3]);
    if (n >= 5) L[4] = normalize(L[4]);
    float3 vsum = WeLtcEdgeVec(L[0], L[1]) + WeLtcEdgeVec(L[1], L[2]);
    if (n == 3) vsum += WeLtcEdgeVec(L[2], L[0]);
    else if (n == 4) vsum += WeLtcEdgeVec(L[2], L[3]) + WeLtcEdgeVec(L[3], L[0]);
    else vsum += WeLtcEdgeVec(L[2], L[3]) + WeLtcEdgeVec(L[3], L[4]) + WeLtcEdgeVec(L[4], L[0]);
    return saturate(abs(vsum.z) / 6.2831853f);
}

float3x3 WeBuildGgxLtcInvMatrix(float aX, float aY, float NdotV)
{
    const float theta = acos(clamp(NdotV, 0.01f, 1.0f));
    const float cosT = cos(theta);
    const float sinT = sin(theta);
    const float invScaleX = 1.0f / max(aX + 0.045f * (1.0f - cosT), 0.025f);
    const float invScaleY = 1.0f / max(aY * (0.92f + 0.08f * cosT), 0.025f);
    const float shearXZ = -sinT * (1.0f - aX) * 0.68f / max(aX + 0.25f, 0.1f);
    return float3x3(
        invScaleX, 0.0f, shearXZ,
        0.0f, invScaleY, 0.0f,
        0.0f, 0.0f, 1.0f);
}

float3 WeEvaluateAreaLight(GpuLightEx light, float3 worldPos, float3 N, float3 T, float3 B, float3 V, WeSurfaceBSDF bsdf)
{
    float3 lPos = light.PositionType.xyz;
    float3 lFwd = dot(light.DirectionRange.xyz, light.DirectionRange.xyz) > 1e-10f ? normalize(light.DirectionRange.xyz) : float3(0.0f, -1.0f, 0.0f);
    float range = max(light.DirectionRange.w, 0.1f);
    float halfW = max(light.Extra0.x, 0.025f);
    float halfH = max(light.Extra0.y, 0.025f);
    bool twoSided = (light.Extra0.z > 0.5f);
    float3 lRight = dot(light.Extra1.xyz, light.Extra1.xyz) > 1e-10f ? normalize(light.Extra1.xyz) : float3(1.0f, 0.0f, 0.0f);
    float3 lUp = normalize(cross(lRight, lFwd));
    float specScale = max(light.Extra1.w, 0.0f);
    float shapeType = light.PositionType.w;
    float distCenter = length(lPos - worldPos);
    if (distCenter > range + max(halfW, halfH)) return float3(0.0f, 0.0f, 0.0f);
    if (!twoSided && shapeType < 4.5f && dot(worldPos - lPos, lFwd) <= -0.001f) return float3(0.0f, 0.0f, 0.0f);

    float3 ex = lRight * halfW;
    float3 ey = lUp * halfH;
    if (shapeType > 4.5f) { float3 perp = cross(lRight, normalize(lPos - worldPos)); ey = (dot(perp, perp) > 1e-6f ? normalize(perp) : lUp) * halfH; }
    else if (shapeType > 3.5f) { ex = lRight * (halfW * 0.886227f); ey = lUp * (halfW * 0.886227f); }

    float NdotV = clamp(dot(N, V), 0.01f, 1.0f);
    float3 T1 = V - N * dot(V, N);
    T1 = dot(T1, T1) > 1e-6f ? normalize(T1) : normalize(cross(abs(N.y) < 0.99f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f), N));
    float3x3 toLocal = float3x3(T1, cross(N, T1), N);
    float3 lp0 = mul(toLocal, (lPos - ex - ey) - worldPos);
    float3 lp1 = mul(toLocal, (lPos + ex - ey) - worldPos);
    float3 lp2 = mul(toLocal, (lPos + ex + ey) - worldPos);
    float3 lp3 = mul(toLocal, (lPos - ex + ey) - worldPos);

    float rf = saturate(1.0f - max(distCenter - max(halfW, halfH), 0.0f) / range);
    float3 emission = light.ColorIntensity.rgb * light.ColorIntensity.a * (rf * rf * 2.4f);

    float effectiveCoatRoughness = 0.08f;
    const float effectiveCoat = WeResolveEffectiveClearCoat(
        bsdf.ClearCoat, bsdf.ClearCoatRoughness, bsdf.Metallic, bsdf.Roughness, bsdf.Sheen, effectiveCoatRoughness);
    const float Fc_area = 0.04f + 0.96f * WePow5(1.0f - NdotV);
    const float coatAtten = saturate(1.0f - Fc_area * effectiveCoat);

    const float diffFactor = WeLtcClipQuad(lp0, lp1, lp2, lp3);
    float sheenBaseAtten = 1.0f;
    float3 sheenArea = float3(0.0f, 0.0f, 0.0f);
    if (bsdf.Sheen > 1e-3f)
    {
        const float sheenR = clamp(bsdf.Roughness, 0.08f, 1.0f);
        const float sheenE = WeSheenDirectionalAlbedo(NdotV, sheenR);
        const float3 sheenColor = lerp(float3(1.0f, 1.0f, 1.0f),
            saturate(bsdf.Albedo * 1.15f + float3(0.08f, 0.08f, 0.08f)), 0.35f);
        sheenArea = sheenColor * emission * (diffFactor * bsdf.Sheen * sheenE * 0.75f);
        const float sheenMax = max(sheenColor.r, max(sheenColor.g, sheenColor.b)) * bsdf.Sheen;
        sheenBaseAtten = saturate(1.0f - sheenMax * sheenE);
    }
    const float3 diffuse = ((1.0f - bsdf.Metallic) * sheenBaseAtten * bsdf.Albedo) * emission * diffFactor;

    float3 specular = float3(0.0f, 0.0f, 0.0f);
    float3 clearcoatArea = float3(0.0f, 0.0f, 0.0f);
    if (specScale > 0.001f)
    {
        const float r = clamp(bsdf.Roughness, 0.045f, 1.0f);
        const float a = r * r;
        float aX = a;
        float aY = a;
        if (abs(bsdf.Anisotropy) > 1e-3f)
        {
            const float alphaT = max(a * (1.0f + bsdf.Anisotropy), 0.004f);
            const float alphaB = max(a * (1.0f - bsdf.Anisotropy), 0.004f);
            const float cosPhi = dot(T, T1);
            const float cos2Phi = cosPhi * cosPhi;
            const float sin2Phi = saturate(1.0f - cos2Phi);
            aX = alphaT * cos2Phi + alphaB * sin2Phi;
            aY = alphaB * cos2Phi + alphaT * sin2Phi;
        }
        const float3x3 minv = WeBuildGgxLtcInvMatrix(aX, aY, NdotV);
        const float3 F_ltc = bsdf.F0 + (float3(1.0f, 1.0f, 1.0f) - bsdf.F0) * WePow5(1.0f - NdotV) * (1.0f - bsdf.Roughness * 0.55f);
        specular = F_ltc * emission * (WeLtcClipQuad(mul(minv, lp0), mul(minv, lp1), mul(minv, lp2), mul(minv, lp3)) * specScale * 1.15f);

        if (effectiveCoat > 1e-3f)
        {
            const float coatR = clamp(effectiveCoatRoughness, 0.045f, 1.0f);
            const float coatA = coatR * coatR;
            const float3x3 coatMinv = WeBuildGgxLtcInvMatrix(coatA, coatA, NdotV);
            const float coatFactor = WeLtcClipQuad(mul(coatMinv, lp0), mul(coatMinv, lp1), mul(coatMinv, lp2), mul(coatMinv, lp3));
            clearcoatArea = emission * (Fc_area * effectiveCoat * coatFactor * specScale * 1.15f);
        }
    }

    float3 sssArea = float3(0.0f, 0.0f, 0.0f);
    if (bsdf.Subsurface > 1e-3f)
    {
        const float3 toCenter = distCenter > 1e-5f ? (lPos - worldPos) / distCenter : float3(0.0f, 1.0f, 0.0f);
        const float3 backVec = toCenter + N * 0.4f;
        const float backLenSq = dot(backVec, backVec);
        const float3 backDir = backLenSq > 1e-8f ? -normalize(backVec) : -toCenter;
        const float backLit = pow(saturate(dot(V, backDir)), 3.0f);
        const float3 transColor = bsdf.SubsurfaceColor * (0.35f + 0.65f * bsdf.Albedo);
        sssArea = transColor * emission * ((1.0f - bsdf.Metallic) * bsdf.Subsurface * backLit * 0.16f);
    }

    return max((diffuse + specular * sheenBaseAtten + sheenArea + sssArea) * coatAtten + clearcoatArea, float3(0.0f, 0.0f, 0.0f));
}

float3 WeResolveSurfaceAlbedo(float3 baseColor, float2 uv)
{
    float3 albedo = max(baseColor, float3(0.0f, 0.0f, 0.0f));
    if (u_Flags.x > 0.5f)
        albedo *= u_AlbedoTexture.Sample(uv).rgb;
    return albedo;
}

float3 EvaluateEngineLighting(MaterialInputs materialInputs, Surface surface, float3 shadingNormal, float2 fragScreenPos)
{
    const float3 albedo = WeResolveSurfaceAlbedo(surface.BaseColor, materialInputs.UV);
    const float3 worldPos = materialInputs.WorldPosition;
    const float3 N = dot(shadingNormal, shadingNormal) > 1e-10f
        ? normalize(shadingNormal) : float3(0.0f, 1.0f, 0.0f);
    const float3 toCam = u_CameraPositionAO.xyz - worldPos;
    const float3 viewDirection = dot(toCam, toCam) > 1e-8f
        ? normalize(toCam) : float3(0.0f, 0.0f, 1.0f);

    // Orthonormal tangent frame aligned to final shading normal N for anisotropic BSDF evaluation.
    float3 T = materialInputs.WorldTangent - N * dot(materialInputs.WorldTangent, N);
    if (dot(T, T) < 1e-8f)
    {
        const float3 fallbackAxis = abs(N.y) < 0.99f
            ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
        T = cross(fallbackAxis, N);
    }
    T = normalize(T);
    const float3 B = normalize(cross(N, T));

    WeSurfaceBSDF bsdf;
    bsdf.Albedo = albedo;
    bsdf.Metallic = saturate(surface.Metallic);
    bsdf.Roughness = clamp(surface.Roughness, 0.04f, 1.0f);
    bsdf.F0 = lerp(float3(0.04f, 0.04f, 0.04f), albedo, bsdf.Metallic);
    bsdf.SubsurfaceColor = max(surface.SubsurfaceColor, float3(0.0f, 0.0f, 0.0f));
    bsdf.Subsurface = saturate(surface.Subsurface);
    bsdf.Anisotropy = clamp(surface.Anisotropy, -0.95f, 0.95f);
    bsdf.Sheen = saturate(surface.Sheen);
    bsdf.ClearCoat = saturate(surface.ClearCoat);
    bsdf.ClearCoatRoughness = clamp(surface.ClearCoatRoughness, 0.04f, 1.0f);

    const float surfaceAO = saturate(surface.AmbientOcclusion);
    const float NdotV = max(dot(N, viewDirection), 1e-4f);

    const float3 diffuseIrradiance = EvaluateEngineGIIrradiance(worldPos, N);
    float3 sssDiffuseIrr = diffuseIrradiance;
    if (bsdf.Subsurface > 1e-3f)
    {
        const float3 backIrradiance = EvaluateEngineGIIrradiance(worldPos, -N);
        sssDiffuseIrr = lerp(diffuseIrradiance,
            diffuseIrradiance * 0.65f + backIrradiance * bsdf.SubsurfaceColor * 0.35f,
            bsdf.Subsurface * (1.0f - bsdf.Metallic));
    }

    const float3 oneMinusRough = float3(1.0f - bsdf.Roughness, 1.0f - bsdf.Roughness, 1.0f - bsdf.Roughness);
    const float3 F_ibl = bsdf.F0 + (max(oneMinusRough, bsdf.F0) - bsdf.F0) * WePow5(1.0f - NdotV);
    const float3 kD_ibl = (float3(1.0f, 1.0f, 1.0f) - F_ibl) * (1.0f - bsdf.Metallic);

    const float aoStrength = saturate(u_CameraPositionAO.w);
    const float hemiCavityAO = clamp(N.y * 0.35f + 0.65f, 0.25f, 1.0f);
    const float3 dNdx = ddx(N);
    const float3 dNdy = ddy(N);
    const float curvature = saturate((length(dNdx) + length(dNdy)) * 0.75f);
    const float curvatureAO = 1.0f - curvature * 0.30f;
    const float rawAO = clamp(surfaceAO * lerp(1.0f, hemiCavityAO * curvatureAO, aoStrength * 0.65f), 0.05f, 1.0f);
    const float3 multiBounceAO = float3(rawAO, rawAO, rawAO) + (1.0f - rawAO) * rawAO * albedo * 0.45f;

    float3 reflN = N;
    if (abs(bsdf.Anisotropy) > 1e-3f)
    {
        const float3 anisoDir = bsdf.Anisotropy >= 0.0f ? B : T;
        const float3 anisoTangent = cross(anisoDir, viewDirection);
        const float3 anisoNormal = cross(anisoTangent, anisoDir);
        const float anisoLenSq = dot(anisoNormal, anisoNormal);
        if (anisoLenSq > 1e-8f)
        {
            const float bendFactor = abs(bsdf.Anisotropy) * saturate(5.0f * bsdf.Roughness);
            reflN = normalize(lerp(N, anisoNormal * rsqrt(anisoLenSq), bendFactor * 0.55f));
        }
    }
    const float3 R = reflect(-viewDirection, reflN);
    float3 reflEnvIrr = EvaluateEngineGIIrradiance(worldPos, R);
    const float horizonBand = pow(saturate(1.0f - abs(R.y)), lerp(6.0f, 1.5f, bsdf.Roughness));
    reflEnvIrr += u_SkyIrradianceSH[1].rgb * (horizonBand * (1.0f - bsdf.Roughness) * 0.45f);
    if (u_LightCounts.x > 0u)
    {
        const float3 sunDirRefl = dot(u_Lights[0].DirectionRange.xyz, u_Lights[0].DirectionRange.xyz) > 1e-10f
            ? -normalize(u_Lights[0].DirectionRange.xyz) : float3(0.0f, 1.0f, 0.0f);
        const float sunLobeExp = lerp(96.0f, 4.0f, bsdf.Roughness * bsdf.Roughness);
        const float sunGlint = pow(saturate(dot(R, sunDirRefl)), sunLobeExp) * (1.0f - bsdf.Roughness * 0.85f);
        reflEnvIrr += u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f) * (sunGlint * 0.65f);
    }
    const float specOcclusion = saturate(pow(max(NdotV + rawAO, 1e-4f), bsdf.Roughness * bsdf.Roughness) - 1.0f + rawAO);
    const float envMipAtten = 1.0f - bsdf.Roughness * 0.65f;
    const float3 specularIBL = (u_SkyIrradianceSH[2].w > 2.5f)
        ? float3(0.0f, 0.0f, 0.0f)
        : (reflEnvIrr * F_ibl * envMipAtten * specOcclusion * max(0.0f, u_SkyIrradianceSH[0].w));

    float sheenBaseAttenIBL = 1.0f;
    float3 sheenIBL = float3(0.0f, 0.0f, 0.0f);
    if (bsdf.Sheen > 1e-3f)
    {
        const float sheenR = clamp(bsdf.Roughness, 0.08f, 1.0f);
        const float sheenE = WeSheenDirectionalAlbedo(NdotV, sheenR);
        const float3 sheenColor = lerp(float3(1.0f, 1.0f, 1.0f),
            saturate(albedo * 1.15f + float3(0.08f, 0.08f, 0.08f)), 0.35f);
        sheenIBL = diffuseIrradiance * sheenColor * (bsdf.Sheen * sheenE * 0.85f) * multiBounceAO;
        const float sheenMax = max(sheenColor.r, max(sheenColor.g, sheenColor.b)) * bsdf.Sheen;
        sheenBaseAttenIBL = saturate(1.0f - sheenMax * sheenE);
    }

    float effectiveCoatRoughness = 0.08f;
    const float effectiveCoat = WeResolveEffectiveClearCoat(
        bsdf.ClearCoat, bsdf.ClearCoatRoughness, bsdf.Metallic, bsdf.Roughness, bsdf.Sheen, effectiveCoatRoughness);
    const float Fc_ibl = 0.04f + 0.96f * WePow5(1.0f - NdotV);
    const float coatAttenIBL = saturate(1.0f - Fc_ibl * effectiveCoat);
    float3 clearcoatIBL = float3(0.0f, 0.0f, 0.0f);
    if (effectiveCoat > 1e-3f && u_SkyIrradianceSH[2].w <= 2.5f)
    {
        const float3 R_coat = reflect(-viewDirection, N);
        float3 coatEnvIrr = EvaluateEngineGIIrradiance(worldPos, R_coat);
        const float coatHorizon = pow(saturate(1.0f - abs(R_coat.y)), lerp(6.0f, 1.5f, effectiveCoatRoughness));
        coatEnvIrr += u_SkyIrradianceSH[1].rgb * (coatHorizon * (1.0f - effectiveCoatRoughness) * 0.45f);
        if (u_LightCounts.x > 0u)
        {
            const float3 sunDirCoat = dot(u_Lights[0].DirectionRange.xyz, u_Lights[0].DirectionRange.xyz) > 1e-10f
                ? -normalize(u_Lights[0].DirectionRange.xyz) : float3(0.0f, 1.0f, 0.0f);
            const float coatSunExp = lerp(128.0f, 8.0f, effectiveCoatRoughness * effectiveCoatRoughness);
            const float coatSunGlint = pow(saturate(dot(R_coat, sunDirCoat)), coatSunExp) * (1.0f - effectiveCoatRoughness * 0.85f);
            coatEnvIrr += u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f) * (coatSunGlint * 0.65f);
        }
        const float coatEnvAtten = 1.0f - effectiveCoatRoughness * 0.65f;
        const float coatSpecOcc = saturate(pow(max(NdotV + rawAO, 1e-4f), effectiveCoatRoughness * effectiveCoatRoughness) - 1.0f + rawAO);
        clearcoatIBL = coatEnvIrr * (Fc_ibl * effectiveCoat * coatEnvAtten * coatSpecOcc * max(0.0f, u_SkyIrradianceSH[0].w));
    }

    float3 litColor = (kD_ibl * sheenBaseAttenIBL * albedo * sssDiffuseIrr * multiBounceAO
        + specularIBL * sheenBaseAttenIBL
        + sheenIBL) * coatAttenIBL + clearcoatIBL;

    const float2 screenPos = fragScreenPos;
    const uint ssboLightCount = min((u_LightCounts.z >> 16u) & 0x1FFu, 256u);
    if (ssboLightCount > 0u)
    {
        const uint4 clGridHdr = u_ClusterLightGrid[0];
        const bool useClustered = (clGridHdr.w != 0u) && (clGridHdr.x == 16u) && (clGridHdr.y == 9u) && (clGridHdr.z == 16u);
        uint4 clWord0 = uint4(0u, 0u, 0u, 0u);
        uint4 clWord1 = uint4(0u, 0u, 0u, 0u);
        uint iterCount = ssboLightCount;
        if (useClustered)
        {
            const uint4 clDepth = u_ClusterLightGrid[1];
            const uint4 clScreen = u_ClusterLightGrid[2];
            const uint4 clFwd = u_ClusterLightGrid[3];
            const float nearZ = max(asfloat(clDepth.x), 0.05f);
            const float invLogRange = asfloat(clDepth.z);
            const float invW = asfloat(clScreen.z);
            const float invH = asfloat(clScreen.w);
            const float3 camFwd = float3(asfloat(clFwd.x), asfloat(clFwd.y), asfloat(clFwd.z));
            const uint cx = min((uint)max(floor(screenPos.x * invW * 16.0f), 0.0f), 15u);
            const uint cy = min((uint)max(floor(screenPos.y * invH * 9.0f), 0.0f), 8u);
            const float linZ = max(dot(worldPos - u_CameraPositionAO.xyz, camFwd), nearZ);
            const uint cz = min((uint)max(floor(log(max(linZ / nearZ, 1.0f)) * invLogRange * 16.0f), 0.0f), 15u);
            const uint cellBase = 4u + ((cz * 9u + cy) * 16u + cx) * 2u;
            clWord0 = u_ClusterLightGrid[cellBase + 0u];
            clWord1 = u_ClusterLightGrid[cellBase + 1u];
            iterCount = min(clWord0.x & 0xFFu, 31u);
        }

        for (uint slotIter = 0u; slotIter < iterCount; ++slotIter)
        {
            uint lightIndex = slotIter;
            if (useClustered)
            {
                const uint byteSlot = 1u + slotIter;
                const uint wIdx = byteSlot >> 2u;
                const uint shift = (byteSlot & 3u) * 8u;
                uint packedWord = 0u;
                if (wIdx == 0u)      packedWord = clWord0.x;
                else if (wIdx == 1u) packedWord = clWord0.y;
                else if (wIdx == 2u) packedWord = clWord0.z;
                else if (wIdx == 3u) packedWord = clWord0.w;
                else if (wIdx == 4u) packedWord = clWord1.x;
                else if (wIdx == 5u) packedWord = clWord1.y;
                else if (wIdx == 6u) packedWord = clWord1.z;
                else                 packedWord = clWord1.w;
                lightIndex = min((packedWord >> shift) & 0xFFu, ssboLightCount - 1u);
            }
            const GpuLightEx light = u_DynamicLights[lightIndex];
            const float lightType = light.PositionType.w;
            if (lightType > 2.5f)
            {
                litColor += WeEvaluateAreaLight(light, worldPos, N, T, B, viewDirection, bsdf);
                continue;
            }
            float3 toLight = float3(0.0f, 1.0f, 0.0f);
            float attenuation = 1.0f;
            float visibility = 1.0f;
            if (lightType > 0.5f && lightType < 1.5f)
            {
                toLight = dot(light.DirectionRange.xyz, light.DirectionRange.xyz) > 1e-10f ? -normalize(light.DirectionRange.xyz) : float3(0.0f, 1.0f, 0.0f);
                if (light.Extra0.z >= -0.5f && u_ShadowParams.x > 0.5f)
                    visibility = SampleDirectionalShadow(worldPos, N, toLight, screenPos);
            }
            else if (lightType > 1.5f)
            {
                float3 offset = light.PositionType.xyz - worldPos;
                float dist = length(offset);
                float range = max(light.DirectionRange.w, 1e-4f);
                if (dist >= range) continue;
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                float falloff = saturate(1.0f - dist / range);
                attenuation = falloff * falloff;
                float3 spotDir = dot(light.DirectionRange.xyz, light.DirectionRange.xyz) > 1e-10f ? normalize(light.DirectionRange.xyz) : float3(0.0f, -1.0f, 0.0f);
                float sf = saturate((dot(spotDir, -toLight) - light.Extra0.y) / max(light.Extra0.x - light.Extra0.y, 1e-4f));
                attenuation *= sf * sf;
                if (attenuation <= 1e-5f) continue;
                int sSlot = (int)round(light.Extra0.z);
                if (sSlot >= 0 && u_ShadowParams.x > 0.5f)
                    visibility = WeSampleLocalSpotShadow(sSlot, worldPos, N, toLight, screenPos);
            }
            else
            {
                float3 offset = light.PositionType.xyz - worldPos;
                float dist = length(offset);
                float range = max(light.DirectionRange.w, 1e-4f);
                if (dist >= range) continue;
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                float falloff = saturate(1.0f - dist / range);
                attenuation = falloff * falloff;
                int ptSlot = (int)round(light.Extra0.z);
                if (ptSlot >= 0 && u_ShadowParams.x > 0.5f)
                    visibility = WeSampleLocalPointShadow(ptSlot, light.PositionType.xyz, worldPos, N, toLight, screenPos);
            }
            float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
            litColor += WeEvaluateDirectBSDF(N, T, B, viewDirection, toLight, bsdf, radiance);
        }
    }
    else
    {
        const uint lightCount = min(u_LightCounts.x + u_LightCounts.y + u_LightCounts.w, 8u);
        for (uint lightIndex = 0u; lightIndex < lightCount; ++lightIndex)
        {
            const GpuLight light = u_Lights[lightIndex];
            const float lightType = light.PositionType.w;
            float3 toLight = float3(0.0f, 1.0f, 0.0f);
            float attenuation = 1.0f;
            float visibility = 1.0f;
            if (lightType > 0.5f && lightType < 1.5f)
            {
                toLight = dot(light.DirectionRange.xyz, light.DirectionRange.xyz) > 1e-10f ? -normalize(light.DirectionRange.xyz) : float3(0.0f, 1.0f, 0.0f);
                if (u_ShadowParams.x > 0.5f)
                    visibility = SampleDirectionalShadow(worldPos, N, toLight, screenPos);
            }
            else if (lightType > 1.5f)
            {
                float3 offset = light.PositionType.xyz - worldPos;
                float dist = length(offset);
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                float falloff = saturate(1.0f - dist / max(light.DirectionRange.w, 1e-4f));
                attenuation = falloff * falloff;
                float3 spotDir = normalize(light.DirectionRange.xyz);
                float sf = saturate((dot(spotDir, -toLight) - light.SpotAngles.y) / max(light.SpotAngles.x - light.SpotAngles.y, 1e-4f));
                attenuation *= sf * sf;
            }
            else
            {
                float3 offset = light.PositionType.xyz - worldPos;
                float dist = length(offset);
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                float falloff = saturate(1.0f - dist / max(light.DirectionRange.x, 1e-4f));
                attenuation = falloff * falloff;
            }
            float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
            litColor += WeEvaluateDirectBSDF(N, T, B, viewDirection, toLight, bsdf, radiance);
        }
    }

    litColor += max(surface.Emissive, float3(0.0f, 0.0f, 0.0f));
    return litColor;
}

float3 ApplyEngineFog(float3 color, MaterialInputs materialInputs)
{
    return color;
}
)WESURFACE";

		const char* kSurfaceTemplateSuffix = R"WESURFACE(
float WeSurfaceBayerThreshold(float2 screenPos)
{
    const uint x = ((uint)floor(screenPos.x)) & 3u;
    const uint y = ((uint)floor(screenPos.y)) & 3u;
    const uint idx = (y << 2u) | x;
    const float kBayer[16] = {
         0.5f / 16.0f,  8.5f / 16.0f,  2.5f / 16.0f, 10.5f / 16.0f,
        12.5f / 16.0f,  4.5f / 16.0f, 14.5f / 16.0f,  6.5f / 16.0f,
         3.5f / 16.0f, 11.5f / 16.0f,  1.5f / 16.0f,  9.5f / 16.0f,
        15.5f / 16.0f,  7.5f / 16.0f, 13.5f / 16.0f,  5.5f / 16.0f
    };
    return kBayer[idx];
}

void WeApplySurfaceAlphaTest(float opacity)
{
    if (((u_EntityId.z & 8) != 0 && opacity < u_MaterialEx0.w) ||
        ((u_EntityId.z & (1 << 19)) != 0 && opacity <= 0.0f))
        discard;
}

// Both shadow atlases use a single colour attachment and a depth attachment.
// Evaluating the same surface keeps procedural and texture-driven masks in
// sync with the visible silhouette, without exporting ID or G-buffer data.
float4 PSShadow(SurfaceVSOutput input) : SV_Target0
{
    const Surface surface = Evaluate(BuildMaterialInputs(input));
    const float opacity = saturate(surface.Opacity);
    WeApplySurfaceAlphaTest(opacity);
    return float4(input.Position.z, input.Position.z, input.Position.z, opacity);
}

SurfacePSOutput PSMain(SurfaceVSOutput input)
{
    SurfacePSOutput output;
    const MaterialInputs materialInputs = BuildMaterialInputs(input);
    Surface surface = Evaluate(materialInputs);
    float alpha = saturate(surface.Opacity);
    WeApplySurfaceAlphaTest(alpha);
    const int fade = (u_EntityId.z >> 8) & 255;
    if (fade != 0)
    {
        const float bayer = WeSurfaceBayerThreshold(input.Position.xy);
        if (fade < 128 ? bayer > float(fade) / 127.0f
                       : bayer <= (1.0f - float(fade - 128) / 127.0f))
            discard;
    }
    // Keep authored coverage for clipping and for SrcAlpha blend pipelines.
    // The preview composites onto its own opaque backdrop before WUI samples it.
    if ((u_LightCounts.z & (1u << 30u)) != 0u && (u_EntityId.z & (1 << 19)) == 0)
        alpha = 1.0f;

    const uint shadingModel = (uint)(((u_EntityId.z >> 4) & 3) | (((u_EntityId.z >> 16) & 1) << 2));
    const uint previewMode = (u_LightCounts.z >> 28u) & 3u;
    if (shadingModel == 4u || previewMode == 1u || previewMode == 2u)
    {
        // Evaluate owns vertex colour, procedural masks and linear emission.
        // Apply the engine's base texture exactly as the lit path does.
        const float3 unlitAlbedo = WeResolveSurfaceAlbedo(surface.BaseColor, materialInputs.UV);
        const float3 emission = max(surface.Emissive, float3(0.0f, 0.0f, 0.0f));
        float3 unlitColor = previewMode == 1u ? unlitAlbedo
            : (previewMode == 2u ? emission : ApplyEngineFog(unlitAlbedo + emission, materialInputs));
        if (u_SkyIrradianceSH[2].w > 1.5f)
        {
            output.Color = float4(max(unlitColor, float3(0.0f, 0.0f, 0.0f)), alpha);
        }
        else
        {
            if (u_SkyIrradianceSH[2].w > 0.5f)
                unlitColor = WeApplyAcesTonemap(unlitColor);
            output.Color = float4(pow(saturate(unlitColor), 1.0f / 2.2f), alpha);
        }
        output.EntityID = input.EntityId;
        output.GBuffer = float4(0.0f, 0.0f, 0.0f, -1.0f);
        output.Albedo = float4(sqrt(saturate(unlitAlbedo)), 0.0f);
        return output;
    }
    const float3 shadingNormal = ResolveShadingNormal(input, materialInputs, surface);
    float3 litColor = EvaluateEngineLighting(materialInputs, surface, shadingNormal, input.Position.xy);
    litColor = ApplyEngineFog(litColor, materialInputs);
    if (u_SkyIrradianceSH[2].w > 1.5f)
    {
        output.Color = float4(max(litColor, float3(0.0f, 0.0f, 0.0f)), alpha);
    }
    else
    {
        if (u_SkyIrradianceSH[2].w > 0.5f)
            litColor = WeApplyAcesTonemap(litColor);
        output.Color = float4(pow(saturate(litColor), 1.0f / 2.2f), alpha);
    }
    output.EntityID = input.EntityId;
    output.GBuffer = float4(WeOctEncodeNormal(shadingNormal), clamp(surface.Roughness, 0.04f, 1.0f), saturate(surface.Metallic));
    const float albedoAlpha = (shadingModel == 1u)
        ? (0.5f + 0.5f * clamp(u_MaterialEx1.x, 0.02f, 1.0f))
        : 0.25f;
    output.Albedo = float4(sqrt(saturate(max(surface.BaseColor, float3(0.0f, 0.0f, 0.0f)))), albedoAlpha);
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
			const fs::path shadowPath = keyDir / "shadow.spv";
			const fs::path reflectionPath = keyDir / kReflectionFileName;
			const bool gl = backend == SurfaceShaderBackend::OpenGLSpirV;
			const auto readStage = [gl](const fs::path& file, bool shadow, std::vector<uint8_t>& bytes)
			{
				return ReadAllBytes(file, bytes) && MatchesSurfaceFragment(bytes, gl, shadow);
			};
			std::error_code ec;
			const bool cached = fs::is_regular_file(reflectionPath, ec) && fs::file_size(reflectionPath, ec) > 0
				&& readStage(spvPath, false, result.Artifact.Bytecode)
				&& readStage(shadowPath, true, result.Artifact.ShadowBytecode);
			if (!cached)
			{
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
				if (!WriteAllText(userPath, effectiveSource) || !WriteAllText(wrapperPath, wrapperSource))
				{
					SurfaceDiagnostic diagnostic;
					diagnostic.Severity = "error";
					diagnostic.Message = "cannot write generated surface source under " + keyDir.string();
					result.Diagnostics.push_back(std::move(diagnostic));
					return finish();
				}

				// Publish the two stages together. The shadow stage uses a subset
				// of PSMain's resources, with the same generated declarations.
				const std::string slangc = SlangcPath();
				const auto compilePixel = [&](bool shadow, const fs::path& output, std::vector<uint8_t>& bytes)
				{
					const char* entry = shadow ? kSurfaceShadowEntryPoint : kSurfaceEntryPoint;
					const fs::path logPath = keyDir / (shadow ? "shadow_compile.log" : "surface_compile.log");
					const auto arguments = BuildSlangArguments(backend, "ps_6_0", entry, wrapperPath.string(),
						output.string(), shadow ? std::string{} : reflectionPath.string(), includeRoots);
					int exitCode = -1;
					std::string toolOutput;
					s_ToolInvocations.fetch_add(1, std::memory_order_relaxed);
					const bool launched = !slangc.empty()
						&& RunToolCapture(slangc, arguments, logPath.string(), exitCode, toolOutput);
					result.RawToolOutput += toolOutput;
					if (!toolOutput.empty() && toolOutput.back() != '\n') result.RawToolOutput += '\n';
					const auto diagnostics = ParseDiagnostics(toolOutput);
					result.Diagnostics.insert(result.Diagnostics.end(), diagnostics.begin(), diagnostics.end());
					if (launched && exitCode == 0 && readStage(output, shadow, bytes) &&
						(shadow || (fs::is_regular_file(reflectionPath, ec) && fs::file_size(reflectionPath, ec) > 0)))
						return true;

					if (!HasErrorDiagnostic(diagnostics))
					{
						SurfaceDiagnostic diagnostic;
						diagnostic.Severity = "error";
						if (!launched)
							diagnostic.Message = "cannot launch slangc: " + (slangc.empty()
								? std::string("slangc.exe not found (set WLD_SLANG_DIR)") : slangc);
						else if (exitCode != 0)
							diagnostic.Message = "slangc failed with exit code " + std::to_string(exitCode) + " " + toolOutput;
						else
							diagnostic.Message = "missing reflection or incompatible SPIR-V output interface";
						diagnostic.Message = std::string(entry) + ": " + diagnostic.Message;
						result.RawToolOutput += diagnostic.Message + "\n";
						result.Diagnostics.push_back(std::move(diagnostic));
					}
					return false;
				};

				fs::remove(spvPath, ec);
				fs::remove(shadowPath, ec);
				fs::remove(reflectionPath, ec);
				if (!compilePixel(false, spvPath, result.Artifact.Bytecode)
					|| !compilePixel(true, shadowPath, result.Artifact.ShadowBytecode))
				{
					fs::remove(spvPath, ec);
					fs::remove(shadowPath, ec);
					fs::remove(reflectionPath, ec);
					result.Artifact = {};
					return finish();
				}
			}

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
			if (cached) s_CacheHits.fetch_add(1, std::memory_order_relaxed);
			result.CacheHit = cached;
			result.Success = true;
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

