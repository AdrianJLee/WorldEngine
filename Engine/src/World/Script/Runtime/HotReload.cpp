#include "wldpch.h"
#include "World/Script/Runtime/HotReload.h"

#include "World/Core/Application.h"
#include "World/Script/Runtime/ComponentPropertyModel.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace World
{
	namespace
	{
		constexpr uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ull;
		constexpr uint64_t kFnvPrime = 0x100000001b3ull;

		uint64_t HashBytes(const void* data, std::size_t size)
		{
			uint64_t hash = kFnvOffsetBasis;
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (std::size_t index = 0; index < size; ++index)
			{
				hash ^= bytes[index];
				hash *= kFnvPrime;
			}
			return hash;
		}

		std::filesystem::path DiskPathFor(const std::string& logicalPath)
		{
			return World::Paths::AssetRoot() / logicalPath;
		}

		bool ReadDiskFile(const std::filesystem::path& path, std::string& out)
		{
			std::ifstream file(path, std::ios::binary);
			if (!file.is_open())
				return false;
			std::stringstream buffer;
			buffer << file.rdbuf();
			out = buffer.str();
			return true;
		}

		constexpr const char* kEditorVsCodeSettings =
			"{\n"
			"  \"luau-lsp.types.definitionFiles\": [\n"
			"    \"assets/scripts/intermediate/WorldEngineAPI.luau\"\n"
			"  ],\n"
			"  \"luau-lsp.types.ignoreGlobs\": [\n"
			"    \"assets/scripts/intermediate/**\"\n"
			"  ],\n"
			"  \"files.associations\": {\n"
			"    \"*.luau\": \"luau\"\n"
			"  }\n"
			"}\n";
		constexpr const char* kEditorLuauLspConfig =
			"{\n"
			"  \"definitions\": [\n"
			"    \"assets/scripts/intermediate/WorldEngineAPI.luau\"\n"
			"  ],\n"
			"  \"ignoreGlobs\": [\n"
			"    \"assets/scripts/intermediate/**\"\n"
			"  ]\n"
			"}\n";

		bool WriteFileIfMissing(const std::filesystem::path& path, const char* content, std::string* error)
		{
			std::error_code existsError;
			if (std::filesystem::exists(path, existsError))
				return true;
			std::error_code directoryError;
			if (!path.parent_path().empty())
				std::filesystem::create_directories(path.parent_path(), directoryError);
			std::ofstream file(path, std::ios::binary | std::ios::out | std::ios::trunc);
			if (!file.is_open())
			{
				if (error) *error = "cannot create " + path.string();
				return false;
			}
			file << content;
			file.flush();
			if (!file.good())
			{
				if (error) *error = "cannot write " + path.string();
				return false;
			}
			return true;
		}
	}

	uint64_t FingerprintScriptBytes(const void* data, std::size_t size)
	{
		if (!data || size == 0)
			return kFnvOffsetBasis;
		return HashBytes(data, size);
	}

	uint64_t FingerprintScriptText(const std::string& text)
	{
		return FingerprintScriptBytes(text.data(), text.size());
	}

	bool ResolveScriptSourceBytes(const std::string& logicalPath, std::vector<uint8_t>& out, std::string* error)
	{
		if (logicalPath.empty())
		{
			if (error) *error = "script path is empty";
			return false;
		}

		if (Application::HasInstance())
		{
			std::error_code ec;
			std::vector<uint8_t> bytes;
			if (Application::Get().GetContext().Vfs().Read(logicalPath, bytes, ec) && !bytes.empty())
			{
				out = std::move(bytes);
				if (error) error->clear();
				return true;
			}
		}

		std::string diskSource;
		if (!ReadDiskFile(DiskPathFor(logicalPath), diskSource))
		{
			if (error) *error = "script not found: " + logicalPath;
			return false;
		}
		out.assign(diskSource.begin(), diskSource.end());
		if (error) error->clear();
		return true;
	}

	bool ResolveScriptSource(const std::string& logicalPath, std::string& source, std::string* error)
	{
		std::vector<uint8_t> bytes;
		if (!ResolveScriptSourceBytes(logicalPath, bytes, error))
			return false;
		source.assign(bytes.begin(), bytes.end());
		return true;
	}


	bool EnsureScriptEditorScaffold(const std::filesystem::path& contentRoot, std::string* error)
	{
		if (contentRoot.empty())
		{
			if (error) *error = "content root is empty";
			return false;
		}
		if (!WriteFileIfMissing(contentRoot / ".vscode" / "settings.json", kEditorVsCodeSettings, error))
			return false;
		if (!WriteFileIfMissing(contentRoot / ".luau-lsp" / "config.json", kEditorLuauLspConfig, error))
			return false;
		if (error) error->clear();
		return true;
	}

	ScriptSourceFingerprint FingerprintScriptSource(const std::string& logicalPath, std::string* error)
	{
		ScriptSourceFingerprint result;
		if (logicalPath.empty())
		{
			if (error) *error = "script path is empty";
			return result;
		}

		std::vector<uint8_t> bytes;
		std::string readError;
		if (ResolveScriptSourceBytes(logicalPath, bytes, &readError))
		{
			result.Value = FingerprintScriptBytes(bytes.data(), bytes.size());
			result.FromContent = true;
			result.Exists = true;
			if (error) error->clear();
			return result;
		}

		std::error_code ec;
		const std::filesystem::path diskPath = DiskPathFor(logicalPath);
		const uintmax_t size = std::filesystem::file_size(diskPath, ec);
		if (ec)
		{
			if (error) *error = readError;
			return result;
		}
		const std::filesystem::file_time_type writeTime = std::filesystem::last_write_time(diskPath, ec);
		if (ec)
		{
			if (error) *error = readError;
			return result;
		}
		const std::string key = std::to_string(static_cast<unsigned long long>(size)) + "|" +
			std::to_string(static_cast<long long>(writeTime.time_since_epoch().count()));
		result.Value = FingerprintScriptText(key);
		result.FromContent = false;
		result.Exists = true;
		if (error) error->clear();
		return result;
	}
}
