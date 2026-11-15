#pragma once

#include "World/Core/Export.h"


#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>


namespace World::Schema
{
	constexpr uint32_t WE_SCHEMA_ABI_VERSION = 3;

	constexpr uint64_t Fnv1a64(const char* text)
	{
		uint64_t hash = 14695981039346656037ull;
		while (*text)
		{
			hash ^= static_cast<unsigned char>(*text++);
			hash *= 1099511628211ull;
		}
		return hash;
	}

	inline uint64_t Fnv1a64(const std::string& text)
	{
		uint64_t hash = 14695981039346656037ull;
		for (unsigned char c : text)
		{
			hash ^= c;
			hash *= 1099511628211ull;
		}
		return hash;
	}

	struct ModuleId
	{
		std::string Name;
		uint32_t Version = 0;
	};

	struct TypeId
	{
		std::string Name;
		uint64_t Hash = 0;

		TypeId() = default;
		explicit TypeId(std::string name) : Name(std::move(name)), Hash(Fnv1a64(Name)) {}

		bool operator==(const TypeId& other) const { return Hash == other.Hash && Name == other.Name; }
	};

	struct FieldId
	{
		uint64_t Value = 0;
		bool operator==(const FieldId& other) const { return Value == other.Value; }
	};

	enum class Kind : uint8_t
	{
		None = 0,
		Bool,
		Int8, Int16, Int32, Int64,
		UInt8, UInt16, UInt32, UInt64,
		Float, Double,
		Vec2, Vec3, Vec4,
		IVec2, IVec3, IVec4,
		UVec2, UVec3, UVec4,
		Quat, Mat3, Mat4,
		String,
		Enum,
		Asset,
		Object,
		//
		//
		Name,
		Text,
	};

	enum class TypeCategory : uint8_t
	{
		Struct,
		Component,
		Enum,
	};

	enum class CollectionKind : uint8_t
	{
		None = 0,
		Array,
		Map,
	};

	WLD_API const char* CollectionKindName(CollectionKind collection);

	//
	//
	struct Value;
	using ValueList = std::vector<Value>;
	using ValueMap = std::map<std::string, Value>;
	using ValueAlternatives = std::variant<
		std::monostate,
		bool,
		int8_t, int16_t, int32_t, int64_t,
		uint8_t, uint16_t, uint32_t, uint64_t,
		float, double,
		glm::vec2, glm::vec3, glm::vec4,
		glm::ivec2, glm::ivec3, glm::ivec4,
		glm::uvec2, glm::uvec3, glm::uvec4,
		glm::quat,
		glm::mat3, glm::mat4,
		std::string,
		ValueList, ValueMap>;

	struct Value : ValueAlternatives
	{
		using Base = ValueAlternatives;
		using Base::Base;
		using Base::operator=;
		Value() = default;
		bool operator==(const Value& other) const { return static_cast<const Base&>(*this) == static_cast<const Base&>(other); }
		bool operator!=(const Value& other) const { return !(*this == other); }
	};

	template <typename T, typename Pack>
	Value PackSequence(const std::vector<T>& items, Pack&& pack)
	{
		ValueList out;
		out.reserve(items.size());
		for (const T& item : items)
			out.push_back(pack(item));
		return Value(std::move(out));
	}

	template <typename T, typename Pack>
	Value PackMap(const std::map<std::string, T>& items, Pack&& pack)
	{
		ValueMap out;
		for (const auto& [key, item] : items)
			out.emplace(key, pack(item));
		return Value(std::move(out));
	}

	template <typename T, typename Unpack>
	bool UnpackSequence(const Value& value, std::vector<T>* out, Unpack&& unpack)
	{
		if (!out)
			return false;
		const ValueList* items = std::get_if<ValueList>(&value);
		if (!items)
			return false;
		out->clear();
		out->reserve(items->size());
		for (const Value& item : *items)
			out->push_back(unpack(item));
		return true;
	}

	template <typename T, typename Unpack>
	bool UnpackMap(const Value& value, std::map<std::string, T>* out, Unpack&& unpack)
	{
		if (!out)
			return false;
		const ValueMap* items = std::get_if<ValueMap>(&value);
		if (!items)
			return false;
		out->clear();
		for (const auto& [key, item] : *items)
			out->emplace(key, unpack(item));
		return true;
	}

	struct EnumSchema
	{
		std::string Name;
		bool IsSigned = true;
		uint8_t UnderlyingSize = 4;
		std::vector<std::pair<std::string, int64_t>> Values;

		const char* FindName(int64_t value) const
		{
			for (const auto& [name, v] : Values)
				if (v == value)
					return name.c_str();
			return nullptr;
		}
	};

	struct FieldMetadata
	{
		std::string DisplayName;
		std::string Group;
		std::optional<float> Min;
		std::optional<float> Max;
		bool ReadOnly = false;
		bool Transient = false;
		std::string Doc;
		bool Color = false;
		std::string AssetType;
		std::vector<std::string> Choices;
		std::string Unit;
		std::optional<float> Step;
	};

	struct TypeSchema;

	struct StorageBinding
	{
		uint32_t ComponentId = 0;
		void (*Add)(void* entity) = nullptr;
		void (*Copy)(void* dstEntity, void* srcEntity) = nullptr;
		void (*CopyAll)(void* dstRegistry, void* srcRegistry, const void* entityMap) = nullptr;
	};

	template <typename T>
	struct GeneratedAccess;
	template <typename T>
	struct GeneratedEnum;

	struct FieldSchema
	{
		FieldId Id;
		std::string Name;
		Kind K = Kind::None;
		Value (*Get)(const void*) = nullptr;
		void (*Set)(void*, const Value&) = nullptr;
		void* (*GetPtr)(void*) = nullptr;             // Kind==Object
		const void* (*GetPtrConst)(const void*) = nullptr;
		const TypeSchema* (*GetNested)() = nullptr;   // Kind==Object
		const EnumSchema* (*GetEnum)() = nullptr;     // Kind==Enum
		const char* AssetTypeName = nullptr;          // Kind==Asset
		FieldMetadata Meta;
		Value Default;

		CollectionKind Collection = CollectionKind::None;
		Kind ElementKind = Kind::None;
		Kind KeyKind = Kind::String;
		const char* ElementTypeName = nullptr;
		const TypeSchema* (*GetElementNested)() = nullptr;
		uint64_t (*GetAssetIdentity)(const void*) = nullptr;
		void (*SetAssetIdentity)(void*, uint64_t identity) = nullptr;
	};

	struct TypeSchema
	{
		TypeId Id;
		std::string DisplayName;
		uint32_t AbiVersion = WE_SCHEMA_ABI_VERSION;
		size_t Size = 0;
		TypeCategory Category = TypeCategory::Struct;
		std::vector<FieldSchema> Fields;
		const StorageBinding* Storage = nullptr; // Category==Component

		std::string CategoryPath;
		std::string Doc;
		bool Core = false;
		bool NotInPrefab = false;
	};

	template <typename AssetRef>
	struct AssetOps;

	template <typename NameRef>
	struct NameOps;

	template <typename TextRef>
	struct TextOps;

	WLD_API Value ReadSchemaField(const FieldSchema& field, const void* instance);
	WLD_API Value ReadStructValue(const TypeSchema& type, const void* instance);
	WLD_API bool WriteSchemaField(const FieldSchema& field, void* instance, const Value& value);
	WLD_API bool WriteStructValue(const TypeSchema& type, void* instance, const Value& value);
}

//     WE_FIELD(Scores, Array, Of(Float))        → std::vector<float>
//     WE_FIELD(Costs,  Map,   Of(Float))        → std::map<std::string, float>
//     WE_FIELD(Lookup, Map,   Of(MyStruct))     → std::map<std::string, MyStruct>

#define WE_SCHEMA_BODY(Module, TypeName, Category) \
	template <class> friend struct World::Schema::GeneratedAccess

#define WE_SCHEMA_END
#define WE_FIELD(...)
//   WE_SCHEMA_META(Category("Rendering/Light"), Doc("Point light with distance falloff."))
#define WE_SCHEMA_META(...)
#define WE_ENUM_SCHEMA(Module, TypeName, Underlying)
#define WE_ENUM_VALUE(...)
#define WE_ENUM_END


