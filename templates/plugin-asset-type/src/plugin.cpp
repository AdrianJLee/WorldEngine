// {{PluginName}} - asset type plugin (Asset Type Plugin template, {{PluginScope}} scope).
//
// Registers a custom asset type and importer through WeHostApi::RegisterAssetType and
// RegisterAssetImporter. Unregister removes both entries in reverse order. Depends only on the
// public plugin ABI.
#include "World/Plugins/WePluginApi.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#if defined(_WIN32)
#  define WE_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#  define WE_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace
{
	using namespace World::Plugins;

	constexpr const char* kPluginId = "{{PluginId}}";
	constexpr const char* kPluginName = "{{PluginName}}";
	constexpr const char* kAssetTypeId = "{{PluginDir}}";
	constexpr const char* kImporterId = "{{PluginDir}}.asset";
	constexpr const char* kExtension = ".{{PluginDir}}";

	char kPluginTag[] = "{{PluginId}}";

	WeHostApi g_Host;

	bool HostHasRegistrationSurface(const WeHostApi& host)
	{
		return host.StructSize >= offsetof(WeHostApi, LookupExport) + sizeof(host.LookupExport)
			&& host.RegisterAssetType && host.UnregisterAssetType
			&& host.RegisterAssetImporter && host.UnregisterAssetImporter;
	}

	void SetError(char* buffer, uint32_t capacity, const std::string& text)
	{
		if (!buffer || capacity == 0)
			return;
		const size_t count = text.size() < capacity - 1 ? text.size() : capacity - 1;
		std::memcpy(buffer, text.data(), count);
		buffer[count] = '\0';
	}

	bool CreateAsset(void* userData, const char* directoryUtf8, char* errorBuffer,
		uint32_t errorCapacity)
	{
		const auto* pluginTag = static_cast<const char*>(userData);
		if (!directoryUtf8 || !directoryUtf8[0])
		{
			SetError(errorBuffer, errorCapacity, "missing target directory");
			return false;
		}

		const std::filesystem::path directory = std::filesystem::u8path(directoryUtf8);
		for (int index = 0; index < 1000; ++index)
		{
			const std::string name = index == 0
				? std::string("new") + kExtension
				: ("new-" + std::to_string(index) + kExtension);
			const std::filesystem::path target = directory / name;

			std::error_code existsError;
			if (std::filesystem::exists(target, existsError))
				continue;

			std::ofstream out(target, std::ios::binary | std::ios::trunc);
			if (!out)
			{
				SetError(errorBuffer, errorCapacity, "cannot write " + target.string());
				return false;
			}
			out << "# created by " << (pluginTag ? pluginTag : "plugin") << "\n";
			if (!out.good())
			{
				SetError(errorBuffer, errorCapacity, "failed to write " + target.string());
				return false;
			}
			return true;
		}
		SetError(errorBuffer, errorCapacity, "too many existing assets in the target directory");
		return false;
	}

	bool MatchesSource(void* userData, const char* sourceUtf8)
	{
		(void)userData;
		if (!sourceUtf8)
			return false;
		const std::string_view path(sourceUtf8);
		const std::string_view suffix(kExtension);
		return path.size() > suffix.size()
			&& path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0;
	}

	uint64_t SettingsFingerprint(void* userData, const char* sourceUtf8)
	{
		(void)userData;
		(void)sourceUtf8;
		return 0;
	}

	bool ImportSource(void* userData, const char* logicalPathUtf8, const char* sourceUtf8,
		const WeImportSink* sink, char* errorBuffer, uint32_t errorCapacity)
	{
		(void)userData;
		(void)logicalPathUtf8;
		if (!sink || !sink->Write || !sink->UserData)
		{
			SetError(errorBuffer, errorCapacity, "host provided no import sink");
			return false;
		}
		if (!sourceUtf8 || !sourceUtf8[0])
		{
			SetError(errorBuffer, errorCapacity, "missing source path");
			return false;
		}

		std::ifstream in(std::filesystem::u8path(sourceUtf8), std::ios::binary);
		if (!in)
		{
			SetError(errorBuffer, errorCapacity, std::string("cannot open source: ") + sourceUtf8);
			return false;
		}
		const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		std::string product = "WEASSET1\n";
		product += bytes;
		if (!sink->Write(sink->UserData, nullptr, product.data(),
			static_cast<uint64_t>(product.size())))
		{
			SetError(errorBuffer, errorCapacity, "host rejected the imported product");
			return false;
		}
		return true;
	}

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (!HostHasRegistrationSurface(host))
		{
			if (host.Log && host.UserData)
				host.Log(host.UserData, WePluginLogError,
					"host does not expose the plugin registration surface; rejected");
			return false;
		}
		g_Host = host;

		WeAssetTypeDesc type;
		type.Id = kAssetTypeId;
		type.Label = "{{PluginName}} Asset";
		type.Extension = kExtension;
		type.SortOrder = 120;
		type.Create = &CreateAsset;
		type.UserData = kPluginTag;
		const bool typeOk = host.RegisterAssetType(host.UserData, &type);

		static const char* const kExtensions[] = { kExtension };
		WeAssetImporterDesc importer;
		importer.Id = kImporterId;
		importer.DisplayName = "{{PluginName}} Source";
		importer.Extensions = kExtensions;
		importer.ExtensionCount = 1;
		importer.Version = 1;
		importer.Matches = &MatchesSource;
		importer.Import = &ImportSource;
		importer.SettingsFingerprint = &SettingsFingerprint;
		importer.UserData = kPluginTag;
		const bool importerOk = host.RegisterAssetImporter(host.UserData, &importer);

		if (!typeOk || !importerOk)
		{
			if (importerOk)
				host.UnregisterAssetImporter(host.UserData, kImporterId);
			if (typeOk)
				host.UnregisterAssetType(host.UserData, kAssetTypeId);
			if (host.Log && host.UserData)
				host.Log(host.UserData, WePluginLogError,
					"registration failed; partial registrations rolled back");
			return false;
		}

		if (host.Log && host.UserData)
			host.Log(host.UserData, WePluginLogInfo, "registered asset type + importer");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
		if (g_Host.UnregisterAssetImporter && g_Host.UserData)
			g_Host.UnregisterAssetImporter(g_Host.UserData, kImporterId);
		if (g_Host.UnregisterAssetType && g_Host.UserData)
			g_Host.UnregisterAssetType(g_Host.UserData, kAssetTypeId);
	}

	const char* const kProvides[] = { "asset.type", "asset.importer" };

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = kPluginId;
		plugin.Name = kPluginName;
		plugin.Version = "1.0.0";
		plugin.MinEngineVersion = ">=2.0";
		plugin.Provides = kProvides;
		plugin.ProvidesCount = 2;
		plugin.Register = &Register;
		plugin.Unregister = &Unregister;
		return plugin;
	}
}

WE_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	if (hostAbiVersion != WE_PLUGIN_ABI_VERSION)
		return nullptr;
	static const WePlugin plugin = MakePlugin();
	return &plugin;
}
