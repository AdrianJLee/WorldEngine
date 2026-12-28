#include "wldpch.h"
#include "World/Renderer/UiMaterialCompiler.h"

#include "World/Renderer/Renderer.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiResources.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Bytes = std::vector<uint8_t>;
		using Program = std::shared_ptr<const UiMaterialProgram>;

		constexpr const char* Prefix = R"slang(
struct UiVertex
{
    [[vk::location(0)]] float2 a_Position : POSITION;
    [[vk::location(1)]] float4 a_Color : COLOR;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 a_Params : TEXCOORD1;
    [[vk::location(4)]] float4 a_Local : TEXCOORD2;
};
struct UiPixel
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 v_Color : COLOR;
    [[vk::location(1)]] float2 v_TexCoord : TEXCOORD0;
    [[vk::location(2)]] float4 v_Params : TEXCOORD1;
    [[vk::location(3)]] float4 v_Local : TEXCOORD2;
};
[[vk::binding(0, 0)]] cbuffer Uniforms { float4x4 u_ViewProjection; };
[[vk::binding(1, 1)]] Sampler2D u_Texture;
UiPixel VSMain(UiVertex input)
{
    UiPixel output;
    output.Position = mul(u_ViewProjection, float4(input.a_Position, 0.0f, 1.0f));
    output.v_Color = input.a_Color;
    output.v_TexCoord = input.a_TexCoord;
    output.v_Params = input.a_Params;
    output.v_Local = input.a_Local;
    return output;
}
#line 1 "UiEffect.slang"
)slang";

		constexpr const char* Suffix = R"slang(
#line 1 "UiEffectWrapper.slang"
float4 PSMain(UiPixel input) : SV_Target0
{
    float4 sampleValue = u_Texture.Sample(saturate(input.v_TexCoord));
    float alpha = saturate(sampleValue.a);
    float4 color = float4(alpha > 0.00001f ? sampleValue.rgb / max(alpha, 0.00001f) : float3(0.0f), alpha);
    // Match the palette conversion used by the built-in UI passes. Alpha is coverage.
    float3 encoded = saturate(input.v_Color.rgb);
    float3 linearTint = lerp(encoded / 12.92f, pow((encoded + 0.055f) / 1.055f, float3(2.4f)),
        step(float3(0.04045f), encoded));
    float4 result = UiEffect(color, saturate(input.v_Local.xy), float4(linearTint, saturate(input.v_Color.a)), input.v_Params);
    float4 blended = lerp(color, result, saturate(input.v_Params.x));
    float a = saturate(blended.a);
    return float4(blended.rgb * a, a);
}
)slang";

		void Require(bool condition, const std::string& message)
		{
			if (!condition) throw std::runtime_error(message);
		}

		std::string Digest(std::string_view bytes)
		{
			uint64_t first = 14695981039346656037ull, second = 1099511628211ull;
			for (unsigned char c : bytes)
			{
				first = (first ^ c) * 1099511628211ull;
				second = (second ^ (c + 1u)) * 0x9e3779b185ebca87ull;
			}
			char buf[33] {};
			std::snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(first),
				static_cast<unsigned long long>(second));
			return buf;
		}

		std::string Wrapped(std::string_view source)
		{
			return std::string(Prefix) + std::string(source) + Suffix;
		}

		// A UI material is a color function, not a module. Resource declarations,
		// external dependencies and alternate entry points belong to the wrapper.
		void CheckSource(std::string_view source)
		{
			Require(!source.empty() && source.size() <= 32768 && source.find('\0') == std::string_view::npos,
				"UiEffect.slang: expected a function of at most 32 KiB");
			// Checking just the call in PSMain allows Slang to convert a scalar
			// result to four channels or silently narrow an input. Validate the
			// public signature, leaving the function body to Slang.
			constexpr std::string_view signature[] = {
				"float4", "UiEffect", "(", "float4", "", ",", "float2", "", ",",
				"float4", "", ",", "float4", "", ")", "{"
			};
			constexpr auto expected = "expected float4 UiEffect(float4, float2, float4, float4) { ... }";
			size_t braces = 0, line = 1, lineStart = 0, token = 0;
			bool body = false, complete = false;
			for (size_t i = 0; i < source.size();)
			{
				const auto message = [&, column = i - lineStart + 1] {
					return "UiEffect.slang:" + std::to_string(line) + ":" + std::to_string(column) + ": ";
				};
				const unsigned char c = source[i];
				if (c == '\n') { ++line; lineStart = i + 1; }
				if (std::isspace(c)) { ++i; continue; }
				if (source.substr(i, 2) == "//")
				{
					i = source.find('\n', i);
					continue;
				}
				if (source.substr(i, 2) == "/*")
				{
					const auto end = source.find("*/", i + 2);
					Require(end != std::string_view::npos, message() + "unfinished comment");
					const auto text = source.substr(i, end + 2 - i);
					line += std::count(text.begin(), text.end(), '\n');
					if (const auto newline = text.rfind('\n'); newline != std::string_view::npos)
						lineStart = i + newline + 1;
					i = end + 2;
					continue;
				}
				Require(!complete && c != '#' && c != '"' && c != '\'' && c != '\\',
					message() + "only one self-contained UiEffect function is allowed");
				const bool identifier = std::isalpha(c) || c == '_';
				if (identifier)
				{
					const auto start = i++;
					while (i < source.size() && (std::isalnum(static_cast<unsigned char>(source[i])) || source[i] == '_')) ++i;
					const auto word = source.substr(start, i - start);
					if (!body)
					{
						if (token >= 3 && (signature[token] == "float4" || signature[token] == "float2") &&
							(word == "const" || word == "in")) continue;
						Require(signature[token].empty() || word == signature[token], message() + expected);
						++token;
					}
					Require(word != "import" && word != "module" && word != "using" && word != "cbuffer" &&
						word != "u_Texture" && word != "u_ViewProjection" && word != "discard" && word != "clip" &&
						word != "VSMain" && word != "PSMain" && word.substr(0, 2) != "RW" &&
						word.find("Texture") == std::string_view::npos && word.find("Sampler") == std::string_view::npos,
						message() + "unsupported UI resource or operation: " + std::string(word));
					continue;
				}
				if (!body)
				{
					Require(source.substr(i, 1) == signature[token], message() + expected);
					++token;
				}
				if (c == '{') { ++braces; body = true; }
				if (c == '}')
				{
					Require(braces != 0, message() + "unexpected closing brace");
					complete = --braces == 0;
				}
				++i;
			}
			Require(body && complete, "UiEffect.slang:" + std::to_string(line) + ":" +
				std::to_string(source.size() - lineStart + 1) + ": " + expected);
		}

		std::string Stem(const std::string& key) { return "ui_fx_" + key; }

		std::string Logical(const std::string& key, bool gl, bool vertex)
		{
			return ShaderCompiler::ArtifactLogicalPath(Stem(key) + ".slang", vertex ? "VSMain" : "PSMain", !gl);
		}

		// Reflect the exact SPIR-V being installed, including the GL-adapted
		// distribution module. Reject truncated instructions and incompatible
		// descriptor sets before any RHI object is created.
		void CheckModule(const Bytes& data, bool gl, bool vertex)
		{
			Require(data.size() >= 20 && data.size() % 4 == 0, "Truncated UI SPIR-V module");
			std::vector<uint32_t> words(data.size() / 4);
			std::memcpy(words.data(), data.data(), data.size());
			Require(words[0] == 0x07230203 && (!gl || words[1] == 0x00010000), "Incompatible UI SPIR-V version");
			struct Resource
			{
				uint32_t Set = UINT32_MAX, Binding = UINT32_MAX, Storage = UINT32_MAX, Location = UINT32_MAX;
				uint32_t Type = 0;
			};
			std::map<uint32_t, Resource> variables;
			std::map<uint32_t, uint32_t> pointers, sampledImages;
			std::set<uint32_t> images2D;
			bool entry = false, expectedResource = false;
			for (size_t i = 5; i < words.size();)
			{
				const auto count = words[i] >> 16, op = words[i] & 0xffffu;
				Require(count && count <= words.size() - i, "Malformed UI SPIR-V instruction");
				if (op == 15 && count >= 4) // OpEntryPoint
				{
					Require(!entry && words[i + 1] == (vertex ? 0u : 4u), "Wrong UI execution model or duplicate entry");
					const auto* name = reinterpret_cast<const char*>(&words[i + 3]);
					const size_t extent = (count - 3) * 4;
					const auto* end = static_cast<const char*>(std::memchr(name, 0, extent));
					Require(end && std::string_view(name, end - name) == (gl ? "main" : vertex ? "VSMain" : "PSMain"),
						"Unexpected UI shader entry point");
					entry = true;
				}
				else if (op == 71 && count == 4) // OpDecorate
				{
					auto& item = variables[words[i + 1]];
					const auto decoration = words[i + 2], value = words[i + 3];
					if (decoration == 34) item.Set = value;
					else if (decoration == 33) item.Binding = value;
					else if (decoration == 30) item.Location = value;
				}
				else if (op == 59 && count >= 4) // OpVariable
				{
					auto& item = variables[words[i + 2]];
					item.Type = words[i + 1];
					item.Storage = words[i + 3];
				}
				else if (op == 32 && count == 4) pointers[words[i + 1]] = words[i + 3]; // OpTypePointer
				else if (op == 27 && count == 3) sampledImages[words[i + 1]] = words[i + 2]; // OpTypeSampledImage
				else if (op == 25 && count >= 9 && words[i + 3] == 1 && words[i + 5] == 0 &&
					words[i + 6] == 0 && words[i + 7] == 1) images2D.insert(words[i + 1]); // OpTypeImage
				else if (op == 26 || op == 99) throw std::runtime_error("Separate samplers or image writes are not valid UI resources");
				i += count;
			}
			for (const auto& [id, item] : variables)
			{
				(void)id;
				Require(item.Storage != 9 && item.Storage != 12, "Unexpected UI push constant or storage buffer");
				if (item.Storage == 1 && item.Location != UINT32_MAX)
					Require(item.Location <= (vertex ? 4u : 3u), "Unexpected UI input location");
				if (item.Storage != 0 && item.Storage != 2) continue;
				const bool matrix = item.Storage == 2 && item.Set == 0 && item.Binding == 0;
				const bool texture = item.Storage == 0 && item.Set == 1 && item.Binding == 1;
				Require(!expectedResource && (vertex ? matrix : texture), "Unexpected UI shader binding");
				if (texture)
				{
					const auto pointer = pointers.find(item.Type);
					Require(pointer != pointers.end() && sampledImages.count(pointer->second) &&
						images2D.count(sampledImages.at(pointer->second)), "Expected a combined UI Sampler2D");
				}
				expectedResource = true;
			}
			Require(entry && expectedResource, "UI shader is missing its transform or input sampler");
		}

		Bytes Read(const fs::path& file)
		{
			std::ifstream in(file, std::ios::binary | std::ios::ate);
			const std::streamoff size = in.tellg();
			Require(size >= 0, "Cannot read UI shader input: " + file.u8string());
			Bytes bytes(static_cast<size_t>(size));
			in.seekg(0);
			if (size) in.read(reinterpret_cast<char*>(bytes.data()), size);
			Require(static_cast<bool>(in), "Incomplete UI shader input: " + file.u8string());
			return bytes;
		}

		// SourceKey is the portable layout reference. The development cache
		// must also distinguish tool builds, including a same-size DLL update.
		// Stamp the wrapper so the shared on-disk stage cache sees this too.
		const std::string& CompilerStamp()
		{
			static const std::string stamp = [] {
				const fs::path tool(ShaderCompiler::SlangcPath());
				Require(!tool.empty(), "UI material compilation requires slangc.exe");
				std::string identity = "// UI material v1 VSMain+PSMain gl:5_0+spirv_1_0 vk:6_0";
				for (const auto& file : { tool, tool.parent_path() / "slang-compiler.dll" })
				{
					const auto bytes = Read(file);
					Require(!bytes.empty(), "Empty Slang compiler input: " + file.u8string());
					identity += " " + std::to_string(bytes.size()) + "/" +
						Digest({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
				}
				return identity + "\n";
			}();
			return stamp;
		}

		void Write(const fs::path& file, const void* bytes, size_t size)
		{
			fs::create_directories(file.parent_path());
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out.write(static_cast<const char*>(bytes), static_cast<std::streamsize>(size));
			out.close();
			Require(static_cast<bool>(out), "Cannot write UI shader: " + file.u8string());
		}

		Program BuildProgram(const std::string& key, bool gl, Bytes vertex, Bytes fragment)
		{
			CheckModule(vertex, gl, true);
			CheckModule(fragment, gl, false);
			const auto bytesKey = [](const Bytes& data)
			{
				return Digest(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
			};
			auto program = std::make_shared<UiMaterialProgram>();
			program->Key = key + (gl ? ".gl." : ".vk.") + bytesKey(vertex) + bytesKey(fragment);
			program->Vertex = { Rhi::ShaderStage::Vertex, "VSMain", std::move(vertex) };
			program->Fragment = { Rhi::ShaderStage::Fragment, "PSMain", std::move(fragment) };
			return program;
		}

		std::string ToolDiagnostic(const fs::path& wrapper, const fs::path& scratch, const std::string& failure)
		{
#ifdef _WIN32
			// EnsureModule returns only an exit status. Re-run the failed stage
			// against the same wrapper with stderr captured for the inspector.
			const auto exe = fs::path(ShaderCompiler::SlangcPath());
			if (exe.empty()) return failure;
			const auto log = scratch / "diagnostic.txt";
			SECURITY_ATTRIBUTES security { sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
			const auto output = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security,
				CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (output == INVALID_HANDLE_VALUE) return failure;
			STARTUPINFOW startup {};
			startup.cb = sizeof(startup);
			startup.dwFlags = STARTF_USESTDHANDLES;
			startup.hStdOutput = startup.hStdError = output;
			startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
			PROCESS_INFORMATION process {};
			const bool gl = failure.find("opengl") != std::string::npos;
			const bool vs = failure.find("VSMain") != std::string::npos;
			auto args = L"\"" + exe.wstring() + L"\" -target spirv -profile " + (vs ? L"vs" : L"ps") +
				(gl ? L"_5_0+spirv_1_0 -fvk-use-gl-layout" : L"_6_0 -fvk-use-entrypoint-name") +
				L" -entry " + (vs ? L"VSMain" : L"PSMain") + L" \"" + wrapper.wstring() +
				L"\" -o \"" + (scratch / "diagnostic.spv").wstring() + L"\"";
			const bool started = CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
				CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != 0;
			CloseHandle(output);
			if (!started) return failure;
			WaitForSingleObject(process.hProcess, INFINITE);
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
			const auto bytes = Read(log);
			if (!bytes.empty()) return std::string(bytes.begin(), bytes.end());
#endif
			return failure;
		}

		struct PairedPrograms { std::string Source; Program Gl, Vk; };

		PairedPrograms CompileBoth(const std::string& source, const std::string& key)
		{
			Require(!UI::UiPackageOnly(), "Packaged UI materials must use compiled artifacts");
			CheckSource(source);
			const auto cacheKey = key + CompilerStamp();
			static std::mutex mutex;
			static std::map<std::string, PairedPrograms> cache;
			std::lock_guard<std::mutex> lock(mutex);
			if (auto existing = cache.find(cacheKey); existing != cache.end())
			{
				Require(existing->second.Source == source, "UI shader cache key collision");
				return existing->second;
			}

			struct Workspace
			{
				fs::path Dir;
				~Workspace() { std::error_code ec; fs::remove_all(Dir, ec); }
			};
			const auto dir = fs::path(WLD_INTERMEDIATE_DIR) / "UiMaterials" / UI::NewUiKey();
			fs::create_directories(dir.parent_path());
			Require(fs::create_directory(dir), "Cannot create isolated UI shader workspace");
			Workspace cleanup { dir };
			const auto wrapper = dir / (Stem(key) + ".slang");
			const auto code = CompilerStamp() + Wrapped(source);
			Write(wrapper, code.data(), code.size());
			const auto bake = ShaderCompiler::BakeDistributionTargets(dir, dir / "output");
			if (bake.Failed) throw std::runtime_error(ToolDiagnostic(wrapper, dir, bake.Error));
			Require(bake.Shaders == 1 && bake.Artifacts == 4, "Expected both stages for Vulkan and OpenGL");
			const auto pair = [&](bool gl)
			{
				return BuildProgram(key, gl, Read(dir / "output" / Logical(key, gl, true)),
					Read(dir / "output" / Logical(key, gl, false)));
			};
			PairedPrograms result { source, pair(true), pair(false) };
			if (cache.size() >= 64) cache.erase(cache.begin());
			cache.emplace(cacheKey, result);
			return result;
		}

		bool IsGl() { return Renderer::GetAPI() != RendererAPI::API::Vulkan; }
	}

	std::string UiMaterialCompiler::Starter()
	{
		return R"slang(float4 UiEffect(float4 color, float2 uv, float4 tint, float4 parameters)
{
    float wave = 0.5f + 0.5f * sin(6.283185f * (uv.x - parameters.y * parameters.z));
    return float4(lerp(color.rgb, tint.rgb, wave * tint.a), color.a);
})slang";
	}

	std::string UiMaterialCompiler::SourceKey(std::string_view source) { return Digest(Wrapped(source)); }

	bool UiMaterialCompiler::Compile(const std::string& source, Program& out, std::string* error)
	{
		try
		{
			const auto programs = CompileBoth(source, SourceKey(source));
			out = IsGl() ? programs.Gl : programs.Vk;
			if (error) error->clear();
			return true;
		}
		catch (const std::exception& ex) { if (error) *error = ex.what(); return false; }
	}

	bool UiMaterialCompiler::Load(const std::string& artifact, Program& out, std::string* error)
	{
		try
		{
			Require(artifact.size() == 32 && artifact.find_first_not_of("0123456789abcdef") == std::string::npos,
				"Invalid UI shader artifact key");
			const bool gl = IsGl();
			const auto read = [&](bool vertex)
			{
				const auto path = Logical(artifact, gl, vertex);
				Bytes bytes;
				Require(UI::ReadUiBytes(Paths::AssetRoot() / fs::u8path(path), bytes), "Missing UI shader artifact " + path);
				return bytes;
			};
			out = BuildProgram(artifact, gl, read(true), read(false));
			if (error) error->clear();
			return true;
		}
		catch (const std::exception& ex) { if (error) *error = ex.what(); return false; }
	}

	bool UiMaterialCompiler::Bake(const std::string& source, const fs::path& archive,
		std::string& artifact, std::string* error)
	{
		try
		{
			const auto key = SourceKey(source);
			const auto programs = CompileBoth(source, key);
			for (const bool gl : { false, true })
			{
				const auto& program = gl ? programs.Gl : programs.Vk;
				for (const bool vertex : { false, true })
				{
					const auto file = archive / Logical(key, gl, vertex);
					const auto& bytes = vertex ? program->Vertex.SpirV : program->Fragment.SpirV;
					if (!fs::exists(file)) Write(file, bytes.data(), bytes.size());
					Require(Read(file) == bytes, "Conflicting UI shader artifact " + file.u8string());
				}
			}
			artifact = key;
			if (error) error->clear();
			return true;
		}
		catch (const std::exception& ex) { if (error) *error = ex.what(); return false; }
	}
}
