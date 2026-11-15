#pragma once

// ============================================================================
// WorldEngine Plugin ABI (v1) - Single source of truth for plugin interfaces.
//
//
//
//
//
//
//
//
// ============================================================================

#include <cstdint>

namespace World
{
	class WorldContext;
}

namespace World::Plugins
{
	// Plugin ABI version (independent from WE_MODULE_ABI_VERSION).
	constexpr uint32_t WE_PLUGIN_ABI_VERSION = 1;

	// Export entry symbol name (default query function).
	constexpr const char* WE_PLUGIN_QUERY_SYMBOL = "WePluginQuery";

	// Host log severity level (WeHostApi::Log).
	enum WePluginLogLevel : int
	{
		WePluginLogInfo = 0,
		WePluginLogWarn = 1,
		WePluginLogError = 2,
	};

	struct WePluginExport
	{
		const char* Name = nullptr;
		uint32_t Version = 0;
		void* Function = nullptr;
	};

// ----------------------------------------------------------------------------
	//

	using WeAssetTypeCreateFn = bool (*)(void* userData, const char* directoryUtf8,
		char* errorBuffer, uint32_t errorCapacity);

	struct WeAssetTypeDesc
	{
		uint32_t StructSize = sizeof(WeAssetTypeDesc);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		const char* Id = nullptr;         // Stable identifier (required)
		const char* Label = nullptr;      // Display label (optional; defaults to Id)
		const char* Term = nullptr;       // Term/alias (optional; defaults to Label)
		const char* Extension = nullptr;  // File extension (e.g. ".wasset"; optional)
		uint64_t Icon = 0;                // Icon texture ID (0 = none)
		int32_t SortOrder = 100;          // Menu sorting order
		int32_t IsFolder = 0;
		WeAssetTypeCreateFn Create = nullptr;
		void* UserData = nullptr;
	};

	struct WeImportSink
	{
		uint32_t StructSize = sizeof(WeImportSink);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;
		void* UserData = nullptr;
		bool (*Write)(void* userData, const char* logicalPathUtf8, const void* bytes,
			uint64_t size) = nullptr;
	};

	using WeAssetImporterMatchesFn = bool (*)(void* userData, const char* sourceUtf8);
	using WeAssetImportFn = bool (*)(void* userData, const char* logicalPathUtf8,
		const char* sourceUtf8, const WeImportSink* sink, char* errorBuffer, uint32_t errorCapacity);
	using WeAssetImporterFingerprintFn = uint64_t (*)(void* userData, const char* sourceUtf8);

	struct WeAssetImporterDesc
	{
		uint32_t StructSize = sizeof(WeAssetImporterDesc);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		const char* Id = nullptr;
		const char* DisplayName = nullptr;
		const char* const* Extensions = nullptr;
		uint32_t ExtensionCount = 0;
		uint32_t Version = 1;
		WeAssetImporterMatchesFn Matches = nullptr;
		WeAssetImportFn Import = nullptr;
		WeAssetImporterFingerprintFn SettingsFingerprint = nullptr;
		void* UserData = nullptr;
	};

// ----------------------------------------------------------------------------
	//
	//

	enum WeComponentFieldKind : uint32_t
	{
		WeComponentKindNone = 0,
		WeComponentKindBool,
		WeComponentKindInt8, WeComponentKindInt16, WeComponentKindInt32, WeComponentKindInt64,
		WeComponentKindUInt8, WeComponentKindUInt16, WeComponentKindUInt32, WeComponentKindUInt64,
		WeComponentKindFloat, WeComponentKindDouble,
		WeComponentKindVec2, WeComponentKindVec3, WeComponentKindVec4,
		WeComponentKindIVec2, WeComponentKindIVec3, WeComponentKindIVec4,
		WeComponentKindUVec2, WeComponentKindUVec3, WeComponentKindUVec4,
		WeComponentKindQuat, WeComponentKindMat3, WeComponentKindMat4,
		WeComponentKindString, WeComponentKindEnum, WeComponentKindAsset, WeComponentKindObject,
		WeComponentKindName, WeComponentKindText,
	};

	enum WeComponentFieldFlags : uint32_t
	{
		WeComponentFieldFlagNone = 0,
		WeComponentFieldFlagColor = 1u << 0,
		WeComponentFieldFlagReadOnly = 1u << 1,
	};

	struct WeComponentFieldDesc
	{
		uint32_t StructSize = sizeof(WeComponentFieldDesc);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		const char* Name = nullptr;
		uint32_t Kind = WeComponentKindNone;        // WeComponentFieldKind
		uint32_t Offset = 0;
		uint32_t Size = 0;
		uint32_t Flags = WeComponentFieldFlagNone;
		const char* const* Choices = nullptr;
		uint32_t ChoicesCount = 0;
		const char* Doc = nullptr;
	};

	struct WeComponentDesc
	{
		uint32_t StructSize = sizeof(WeComponentDesc);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		const char* Id = nullptr;
		const char* DisplayName = nullptr;
		uint32_t ComponentId = 0;
		const WeComponentFieldDesc* Fields = nullptr;
		uint32_t FieldCount = 0;

// ----------------------------------------------------------------------------
		uint32_t Size = 0;
		uint32_t Alignment = 0;
	};

// ----------------------------------------------------------------------------
	//
	//

	using WeEditorUiLabelFn = void (*)(void* uiContext, const char* text);
	using WeEditorUiButtonFn = bool (*)(void* uiContext, const char* id, const char* label);
	using WeEditorUiSeparatorFn = void (*)(void* uiContext);
	using WeEditorUiCheckboxFn = bool (*)(void* uiContext, const char* id, const char* label, bool* value);
	using WeEditorUiInvokeCommandFn = bool (*)(void* uiContext, const char* commandId);
	using WeEditorUiLabelColoredFn = void (*)(void* uiContext, const char* text, int tone);
	using WeEditorUiTextInputFn = bool (*)(void* uiContext, const char* id, char* buffer, uint32_t capacity);
	using WeEditorUiTabBarFn = bool (*)(void* uiContext, const char* id, const char* const* tabs, uint32_t count, int* active);

	struct WeEditorUiApi
	{
		uint32_t StructSize = sizeof(WeEditorUiApi);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;
		void* UserData = nullptr;
		const char* PluginId = nullptr;
		WeEditorUiLabelFn Label = nullptr;
		WeEditorUiButtonFn Button = nullptr;
		WeEditorUiSeparatorFn Separator = nullptr;
		WeEditorUiCheckboxFn Checkbox = nullptr;
		WeEditorUiInvokeCommandFn InvokeCommand = nullptr;

		WeEditorUiLabelColoredFn LabelColored = nullptr;
		WeEditorUiTextInputFn TextInput = nullptr;
		WeEditorUiTabBarFn TabBar = nullptr;
	};

	using WeEditorCommandCallback = void (*)(void* userData);
	struct WeEditorCommandDesc
	{
		uint32_t StructSize = sizeof(WeEditorCommandDesc);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		const char* Id = nullptr;
		const char* Label = nullptr;
		const char* Tooltip = nullptr;
		WeEditorCommandCallback Callback = nullptr;
		void* UserData = nullptr;
	};

	using WeEditorPanelDrawFn = int (*)(void* userData, const WeEditorUiApi* ui, void* uiContext);
	struct WeEditorPanelDesc
	{
		uint32_t StructSize = sizeof(WeEditorPanelDesc);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		const char* Id = nullptr;
		const char* Title = nullptr;
		WeEditorPanelDrawFn Draw = nullptr;
		void* UserData = nullptr;
	};

// ----------------------------------------------------------------------------
	//

	struct WeScriptCallApi
	{
		uint32_t StructSize = sizeof(WeScriptCallApi);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;
		void* UserData = nullptr;
		uint32_t ArgCount = 0;
		bool (*GetArgNumber)(void* userData, uint32_t index, double* out) = nullptr;
		bool (*GetArgString)(void* userData, uint32_t index, const char** outUtf8) = nullptr;
		bool (*GetArgBool)(void* userData, uint32_t index, bool* out) = nullptr;
		bool (*PushNumber)(void* userData, double value) = nullptr;
		bool (*PushString)(void* userData, const char* utf8) = nullptr;
		bool (*PushBool)(void* userData, bool value) = nullptr;
		bool (*PushNil)(void* userData) = nullptr;
	};

	using WeScriptFunctionCallback = void (*)(void* userData, const WeScriptCallApi* call);

	struct WeScriptFunctionDesc
	{
		uint32_t StructSize = sizeof(WeScriptFunctionDesc);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		const char* Name = nullptr;
		const char* Signature = nullptr;
		const char* Doc = nullptr;
		WeScriptFunctionCallback Callback = nullptr;
		void* UserData = nullptr;
	};

	struct WeHostApi
	{
		uint32_t StructSize = sizeof(WeHostApi);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;
		void* UserData = nullptr;
		void (*Log)(void* userData, int level, const char* message) = nullptr;

// ----------------------------------------------------------------------------
		bool (*RegisterAssetType)(void* userData, const WeAssetTypeDesc* desc) = nullptr;
		bool (*UnregisterAssetType)(void* userData, const char* id) = nullptr;
		bool (*RegisterAssetImporter)(void* userData, const WeAssetImporterDesc* desc) = nullptr;
		bool (*UnregisterAssetImporter)(void* userData, const char* id) = nullptr;
		void* (*LookupExport)(void* userData, const char* pluginId, const char* name,
			uint32_t minVersion) = nullptr;

// ----------------------------------------------------------------------------
		bool (*RegisterComponent)(void* userData, const WeComponentDesc* desc) = nullptr;
		bool (*UnregisterComponent)(void* userData, const char* id) = nullptr;

// ----------------------------------------------------------------------------
		bool (*RegisterEditorCommand)(void* userData, const WeEditorCommandDesc* desc) = nullptr;
		bool (*UnregisterEditorCommand)(void* userData, const char* id) = nullptr;
		bool (*RegisterEditorPanel)(void* userData, const WeEditorPanelDesc* desc) = nullptr;
		bool (*UnregisterEditorPanel)(void* userData, const char* id) = nullptr;

// ----------------------------------------------------------------------------
		bool (*RegisterScriptFunction)(void* userData, const WeScriptFunctionDesc* desc) = nullptr;
		bool (*UnregisterScriptFunction)(void* userData, const char* name) = nullptr;
	};

	// Plugin description, lifecycle callbacks, and exports table.
	struct WePlugin
	{
		uint32_t StructSize = sizeof(WePlugin);
		uint32_t AbiVersion = WE_PLUGIN_ABI_VERSION;

		// Plugin identity (must match manifest id).
		const char* Id = nullptr;
		const char* Name = nullptr;
		const char* Version = nullptr;          // "1.0.0" (semver for diagnostics/dependencies)
		const char* Publisher = nullptr;        // Publisher (reserved)
		const char* MinEngineVersion = nullptr; // Minimum required engine version

		const char* const* Provides = nullptr;
		uint32_t ProvidesCount = 0;

		const WePluginExport* Exports = nullptr;
		uint32_t ExportCount = 0;

		bool (*Register)(WorldContext& context, const WeHostApi& host) = nullptr;
		void (*Unregister)(WorldContext& context) = nullptr;
	};

	using WePluginQueryFn = const WePlugin* (*)(uint32_t hostAbiVersion);
}
