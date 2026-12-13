#pragma once

#include "World/Core/Export.h"
#include "World/Schema/Schema.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace World
{
	class WorldContext;

	inline constexpr const char* kScriptEntityRefAssetType = "EntityUUID";
	inline constexpr std::size_t kMaxScriptComponentSlots = 64;
	inline constexpr std::size_t kMaxScriptComponentFields = 16;

	struct alignas(16) ScriptComponentPod
	{
		std::uint8_t Bytes[64] {};
	};
	static_assert(sizeof(ScriptComponentPod) == 64, "ScriptComponentPod must fit one 64B cache line");
	static_assert(std::is_trivially_copyable_v<ScriptComponentPod>, "ScriptComponentPod must be trivially copyable");

	struct ScriptComponentFieldDecl
	{
		std::string Name;
		Schema::Kind Kind = Schema::Kind::None;
		bool IsEntityRef = false;
		std::size_t Offset = 0;
		std::size_t ByteSize = 0;
		Schema::Value Default;
		Schema::FieldMetadata Meta;
	};

	struct ScriptComponentDecl
	{
		std::string Name;
		std::string QualifiedName;
		std::string LogicalPath;
		std::string CategoryPath;
		std::string Doc;
		std::uint32_t SlotIndex = 0;
		std::uint32_t ComponentId = 0;
		std::size_t UsedBytes = 0;
		std::vector<ScriptComponentFieldDecl> Fields;
	};

	class WLD_API ScriptComponentRegistry
	{
	public:
		static bool ParseComponentDeclaration(std::string_view source, const std::string& logicalPath,
			ScriptComponentDecl* outDecl, std::vector<std::string>* outDiagnostics = nullptr);

		static std::size_t SyncProjectComponents(WorldContext& context, const std::filesystem::path& componentsDir,
			std::vector<std::string>* outDiagnostics = nullptr);
		static std::size_t SyncProjectComponents(WorldContext& context,
			std::vector<std::string>* outDiagnostics = nullptr);

		static void UnregisterAll(WorldContext& context);

		static bool IsScriptComponent(const Schema::TypeSchema& schema);
		static bool IsEntityReferenceField(const Schema::FieldSchema& field);

		static const std::vector<ScriptComponentDecl>& ActiveDeclarations();
	};
}