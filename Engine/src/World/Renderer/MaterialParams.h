#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	//
	//
	//   //! param <type> <name> = <default> [min,max] unit("") group("") label("") doc("")
	//
	//
	//   - Float/Int : `0.25` / `3`
	//   - Bool      :`true` / `false`
	enum class ParamType : uint8_t
	{
		Float = 0,
		Vec2 = 1,
		Vec3 = 2,
		Vec4 = 3,
		Color = 4,
		Int = 5,
		Bool = 6,
		Texture2D = 7,
	};

	WLD_API const char* ParamTypeName(ParamType type);
	WLD_API bool ParseParamTypeName(const std::string& text, ParamType* out);
	WLD_API bool IsTextureParamType(ParamType type);
	WLD_API bool IsUsableParamName(const std::string& name);

	struct WLD_API MaterialParamDecl
	{
		std::string Name;
		ParamType Type = ParamType::Float;   // Float/Vec2/Vec3/Vec4/Color/Int/Bool/Texture2D
		std::string Default;
		float Min = 0.0f;
		float Max = 1.0f;
		std::string Unit;
		std::string Group;
		std::string Label;
		std::string Doc;
	};

	inline constexpr std::size_t kMaxMaterialParamDocBytes = 256;

	WLD_API bool ParseMaterialParams(const std::string& hlslSource,
		std::vector<MaterialParamDecl>* out, std::string* error);

	WLD_API bool ValidateParamsWithReflection(const std::string& hlslSource,
		const std::vector<MaterialParamDecl>& table,
		std::vector<std::string>* warnings, std::string* error);


	WLD_API std::string FormatParamFloatText(float value);
	WLD_API bool ParseParamFloat(const std::string& text, float* out);
	WLD_API bool ParseParamInt(const std::string& text, int* out);
	WLD_API bool ParseParamBool(const std::string& text, bool* out);
	WLD_API bool ParseParamFloatComponents(const std::string& text, ParamType type,
		float* out, int count);
	WLD_API bool NormalizeParamValue(ParamType type, const std::string& text,
		std::string* normalized, std::string* error);
	WLD_API bool IsParamValueCompatible(ParamType type, const std::string& text);
	WLD_API bool IsReflectedTypeCompatible(ParamType type, const std::string& reflectedType);
	WLD_API std::string FormatMaterialParamAnnotation(const MaterialParamDecl& decl);


	struct WLD_API MaterialParamLayoutField
	{
		std::string Name;
		ParamType Type = ParamType::Float;
		std::string ReflectedType;
		uint32_t Offset = 0;
		uint32_t Size = 0;
	};

	struct WLD_API MaterialParamTextureSlot
	{
		std::string Name;
		std::string ReflectedType;
		uint32_t Set = 0;
		uint32_t Binding = 0;
	};

	struct WLD_API MaterialParamLayout
	{
		uint32_t CbufferSize = 0;
		uint32_t CbufferSet = 1;
		uint32_t CbufferBinding = 4;
		std::vector<MaterialParamLayoutField> Fields;
		std::vector<MaterialParamTextureSlot> Textures;
		std::vector<std::string> UsedMembers;
	};

	WLD_API const char* ParamCbufferName();
	WLD_API uint32_t ParamCbufferSet();
	WLD_API uint32_t ParamCbufferBinding();
	WLD_API uint32_t ParamTextureBaseBinding();

	inline constexpr uint32_t kMaxMaterialTextureSlots = 8;

	WLD_API bool ReflectParamLayoutFromReflectionJson(const std::string& reflectionJson,
		const std::vector<uint8_t>& spirv, MaterialParamLayout* out, std::string* error);

	WLD_API bool BuildParamLayout(const std::string& hlslSource,
		const std::vector<MaterialParamDecl>& table,
		MaterialParamLayout* out, std::string* error,
		const std::vector<std::filesystem::path>& includeRoots = {});

	WLD_API std::string FormatParamLayout(const MaterialParamLayout& layout);

	struct WLD_API MaterialParamOverride
	{
		std::string Name;
		std::string Value;

		bool operator==(const MaterialParamOverride& other) const
		{
			return Name == other.Name && Value == other.Value;
		}
		bool operator!=(const MaterialParamOverride& other) const { return !(*this == other); }
	};

	WLD_API bool PackParamValues(const MaterialParamLayout& layout,
		const std::vector<MaterialParamDecl>& table,
		const std::vector<MaterialParamOverride>& overrides,
		std::vector<uint8_t>* out, std::string* error);

	enum class MaterialParamSource : uint8_t
	{
		ShaderDefault = 0,
		Parent = 1,
		Local = 2,
	};

	WLD_API std::vector<std::string> BuildParamWarnings(
		const std::vector<MaterialParamDecl>& table,
		const std::vector<MaterialParamOverride>& overrides,
		const std::string& shaderPath);

	WLD_API bool ParamOverridesEquivalent(const std::vector<MaterialParamOverride>& actual,
		const std::vector<MaterialParamOverride>& expected,
		const std::vector<MaterialParamDecl>& table);

	WLD_API const MaterialParamDecl* FindParamDecl(const std::vector<MaterialParamDecl>& table,
		const std::string& name);
}
