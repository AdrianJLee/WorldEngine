#include "wldpch.h"
#include "World/Plugins/PluginManager.h"
#include "World/Asset/AssetTypeRegistry.h"
#include "World/Core/WorldContext.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/PluginScriptLibrary.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace World::Plugins
{
namespace PluginManagerDetail {}
using namespace PluginManagerDetail;
	namespace PluginManagerDetail
	{
std::string Hex32(uint32_t value);

std::string JoinIds(const std::set<std::string>& ids);

std::string ResolveComponentDisplayName(const std::string& pluginId, const std::string& typeId, const std::string& declared);


		struct PluginAssetTypeState
		{
			std::string PluginId;
			WeAssetTypeCreateFn Create = nullptr;
			void* UserData = nullptr;
		};

		class PluginImporterAdapter final : public World::Asset::IAssetImporter
		{
		public:
			PluginImporterAdapter(std::string pluginId, std::string id,
				const WeAssetImporterDesc& desc)
				: m_PluginId(std::move(pluginId))
				, m_Id(std::move(id))
				, m_DisplayName(desc.DisplayName ? desc.DisplayName : m_Id)
				, m_Version(desc.Version)
				, m_UserData(desc.UserData)
				, m_Matches(desc.Matches)
				, m_Import(desc.Import)
				, m_Fingerprint(desc.SettingsFingerprint)
			{
			}

			const std::string& Id() const { return m_Id; }
			const std::string& DisplayName() const { return m_DisplayName; }
			const std::string& PluginId() const { return m_PluginId; }

			std::string Name() const override { return m_Id; }
			uint32_t Version() const override { return m_Version; }

			bool Matches(const std::filesystem::path& source) const override
			{
				if (!m_Matches)
					return false;
				try
				{
					return m_Matches(m_UserData, source.u8string().c_str());
				}
				catch (...)
				{
					return false;
				}
			}

			uint64_t SettingsFingerprint(const std::filesystem::path& source) const override
			{
				if (!m_Fingerprint)
					return 0;
				try
				{
					return m_Fingerprint(m_UserData, source.u8string().c_str());
				}
				catch (...)
				{
					return 0;
				}
			}

			World::Asset::ImportResult Import(const World::Asset::ImportRequest& request,
				std::error_code& ec) const override
			{
				(void)ec;
				World::Asset::ImportResult result;
				if (!m_Import)
				{
					result.Error = "plugin importer '" + m_Id + "' has no Import callback";
					return result;
				}

				SinkState state;
				state.Result = &result;
				WeImportSink sink;
				sink.StructSize = sizeof(WeImportSink);
				sink.AbiVersion = WE_PLUGIN_ABI_VERSION;
				sink.UserData = &state;
				sink.Write = &PluginImporterAdapter::WriteSink;

				char errorBuffer[512] = {};
				bool ok = false;
				try
				{
					ok = m_Import(m_UserData, request.LogicalPath.c_str(),
						request.Source.u8string().c_str(), &sink, errorBuffer,
						static_cast<uint32_t>(sizeof(errorBuffer)));
				}
				catch (...)
				{
					ok = false;
				}
				errorBuffer[sizeof(errorBuffer) - 1] = '\0';

				if (!ok)
				{
					result.Data.clear();
					result.Outputs.clear();
					result.Error = errorBuffer[0] ? std::string(errorBuffer)
						: ("plugin importer '" + m_Id + "' failed");
					return result;
				}
				if (!state.SingleWritten && !state.MultiWritten)
				{
					result.Error = "plugin importer '" + m_Id
						+ "' reported success without writing a product";
					return result;
				}
				result.Ok = true;
				return result;
			}

		private:
			struct SinkState
			{
				World::Asset::ImportResult* Result = nullptr;
				bool SingleWritten = false;
				bool MultiWritten = false;
			};

			static bool WriteSink(void* userData, const char* logicalPathUtf8,
				const void* bytes, uint64_t size)
			{
				auto* state = static_cast<SinkState*>(userData);
				if (!state || !state->Result || (size > 0 && !bytes))
					return false;

				const bool multi = logicalPathUtf8 && logicalPathUtf8[0];
				if (multi && state->SingleWritten)
					return false;
				if (!multi && (state->SingleWritten || state->MultiWritten))
					return false;

				std::vector<uint8_t> data;
				if (size > 0)
					data.assign(static_cast<const uint8_t*>(bytes),
						static_cast<const uint8_t*>(bytes) + static_cast<size_t>(size));

				if (multi)
				{
					World::Asset::ImportOutput output;
					output.LogicalPath = logicalPathUtf8;
					output.Data = std::move(data);
					state->Result->Outputs.push_back(std::move(output));
					state->MultiWritten = true;
				}
				else
				{
					state->Result->Data = std::move(data);
					state->SingleWritten = true;
				}
				return true;
			}

			std::string m_PluginId;
			std::string m_Id;
			std::string m_DisplayName;
			uint32_t m_Version = 1;
			void* m_UserData = nullptr;
			WeAssetImporterMatchesFn m_Matches = nullptr;
			WeAssetImportFn m_Import = nullptr;
			WeAssetImporterFingerprintFn m_Fingerprint = nullptr;
		};

		//
		//
		constexpr uint32_t kMaxComponentFieldSlots = 256;

		struct ComponentFieldSlot
		{
			bool InUse = false;
			uint32_t Kind = WeComponentKindNone;
			uint32_t Offset = 0;
		};
extern ComponentFieldSlot g_ComponentFieldSlots[kMaxComponentFieldSlots];

uint32_t AllocateComponentFieldSlot(uint32_t kind, uint32_t offset);

void ReleaseComponentFieldSlot(uint32_t slot);

uint32_t ComponentFieldKindSize(uint32_t kind);


		template <typename T>
		bool ReadPodValue(const uint8_t* address, World::Schema::Value* out)
		{
			static_assert(std::is_trivially_copyable<T>::value, "组件字段必须是可平凡复制的 POD");
			T value {};
			std::memcpy(&value, address, sizeof(T));
			*out = World::Schema::Value(value);
			return true;
		}

		template <typename T>
		bool WritePodValue(uint8_t* address, const World::Schema::Value& value)
		{
			static_assert(std::is_trivially_copyable<T>::value, "组件字段必须是可平凡复制的 POD");
			const T* typed = std::get_if<T>(&value);
			if (!typed)
				return false;
			std::memcpy(address, typed, sizeof(T));
			return true;
		}
bool ReadComponentFieldValue(uint32_t kind, const uint8_t* address, World::Schema::Value* out);

bool WriteComponentFieldValue(uint32_t kind, uint8_t* address, const World::Schema::Value& value);


		template <size_t Slot>
		World::Schema::Value ComponentFieldSlotGet(const void* instance)
		{
			World::Schema::Value value;
			const ComponentFieldSlot& state = g_ComponentFieldSlots[Slot];
			if (!instance || !state.InUse)
				return value;
			ReadComponentFieldValue(state.Kind,
				static_cast<const uint8_t*>(instance) + state.Offset, &value);
			return value;
		}

		template <size_t Slot>
		void ComponentFieldSlotSet(void* instance, const World::Schema::Value& value)
		{
			const ComponentFieldSlot& state = g_ComponentFieldSlots[Slot];
			if (!instance || !state.InUse)
				return;
			WriteComponentFieldValue(state.Kind,
				static_cast<uint8_t*>(instance) + state.Offset, value);
		}

		template <size_t... Indices>
		constexpr std::array<World::Schema::Value (*)(const void*), sizeof...(Indices)>
			MakeComponentFieldGetters(std::index_sequence<Indices...>)
		{
			return { &ComponentFieldSlotGet<Indices>... };
		}

		template <size_t... Indices>
		constexpr std::array<void (*)(void*, const World::Schema::Value&), sizeof...(Indices)>
			MakeComponentFieldSetters(std::index_sequence<Indices...>)
		{
			return { &ComponentFieldSlotSet<Indices>... };
		}

		constexpr auto kComponentFieldGetters =
			MakeComponentFieldGetters(std::make_index_sequence<kMaxComponentFieldSlots>{});
		constexpr auto kComponentFieldSetters =
			MakeComponentFieldSetters(std::make_index_sequence<kMaxComponentFieldSlots>{});
World::Schema::ModuleId PluginSchemaModule(const std::string& pluginId);


#define WE_T2B_KIND_ASSERT(abiName, schemaName) \
		static_assert(static_cast<uint32_t>(World::Schema::Kind::schemaName) == abiName, \
			"WeComponentFieldKind must mirror World::Schema::Kind values")
		WE_T2B_KIND_ASSERT(WeComponentKindNone, None);
		WE_T2B_KIND_ASSERT(WeComponentKindBool, Bool);
		WE_T2B_KIND_ASSERT(WeComponentKindInt8, Int8);
		WE_T2B_KIND_ASSERT(WeComponentKindInt16, Int16);
		WE_T2B_KIND_ASSERT(WeComponentKindInt32, Int32);
		WE_T2B_KIND_ASSERT(WeComponentKindInt64, Int64);
		WE_T2B_KIND_ASSERT(WeComponentKindUInt8, UInt8);
		WE_T2B_KIND_ASSERT(WeComponentKindUInt16, UInt16);
		WE_T2B_KIND_ASSERT(WeComponentKindUInt32, UInt32);
		WE_T2B_KIND_ASSERT(WeComponentKindUInt64, UInt64);
		WE_T2B_KIND_ASSERT(WeComponentKindFloat, Float);
		WE_T2B_KIND_ASSERT(WeComponentKindDouble, Double);
		WE_T2B_KIND_ASSERT(WeComponentKindVec2, Vec2);
		WE_T2B_KIND_ASSERT(WeComponentKindVec3, Vec3);
		WE_T2B_KIND_ASSERT(WeComponentKindVec4, Vec4);
		WE_T2B_KIND_ASSERT(WeComponentKindIVec2, IVec2);
		WE_T2B_KIND_ASSERT(WeComponentKindIVec3, IVec3);
		WE_T2B_KIND_ASSERT(WeComponentKindIVec4, IVec4);
		WE_T2B_KIND_ASSERT(WeComponentKindUVec2, UVec2);
		WE_T2B_KIND_ASSERT(WeComponentKindUVec3, UVec3);
		WE_T2B_KIND_ASSERT(WeComponentKindUVec4, UVec4);
		WE_T2B_KIND_ASSERT(WeComponentKindQuat, Quat);
		WE_T2B_KIND_ASSERT(WeComponentKindMat3, Mat3);
		WE_T2B_KIND_ASSERT(WeComponentKindMat4, Mat4);
		WE_T2B_KIND_ASSERT(WeComponentKindString, String);
		WE_T2B_KIND_ASSERT(WeComponentKindEnum, Enum);
		WE_T2B_KIND_ASSERT(WeComponentKindAsset, Asset);
		WE_T2B_KIND_ASSERT(WeComponentKindObject, Object);
		WE_T2B_KIND_ASSERT(WeComponentKindName, Name);
		WE_T2B_KIND_ASSERT(WeComponentKindText, Text);
#undef WE_T2B_KIND_ASSERT
	}
}
