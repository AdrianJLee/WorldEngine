#pragma once

//
//

#include "World/Renderer/MaterialSurfaceContract.hlsli"
#include "World/WUI/WuiCodeEditor.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace World
{
	namespace SlangText
	{
		inline char LowerAscii(char c)
		{
			return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}

		inline bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix)
		{
			if (prefix.size() > text.size())
				return false;
			for (std::size_t i = 0; i < prefix.size(); ++i)
				if (LowerAscii(text[i]) != LowerAscii(prefix[i]))
					return false;
			return true;
		}

		inline bool ContainsIgnoreCase(std::string_view text, std::string_view needle)
		{
			if (needle.empty())
				return true;
			if (needle.size() > text.size())
				return false;
			for (std::size_t start = 0; start + needle.size() <= text.size(); ++start)
				if (StartsWithIgnoreCase(text.substr(start), needle))
					return true;
			return false;
		}

		inline bool NameLess(std::string_view a, std::string_view b)
		{
			const std::size_t shared = std::min(a.size(), b.size());
			for (std::size_t i = 0; i < shared; ++i)
			{
				const char left = LowerAscii(a[i]);
				const char right = LowerAscii(b[i]);
				if (left != right)
					return left < right;
			}
			return a.size() < b.size();
		}
	}

	namespace SlangSymbols
	{
		enum class Class : unsigned char
		{
			Keyword,
			Type,
			EngineType,
			Intrinsic,
			EngineFunction,
			AnnotationKey,    // `//! param`
			AnnotationType,
			AnnotationAttr,
			AnnotationSyntax,
		};

		enum class Context : unsigned char
		{
			Code,
			Annotation,
			Both,
		};

		using TokenKind = Wui::WuiCodeTokenKind;

		struct Symbol
		{
			std::string_view Name;
			std::string_view Category;
			std::string_view Doc;
			Class Kind = Class::Keyword;
			TokenKind Highlight = TokenKind::Default;
			Context Where = Context::Code;
			std::string_view Insert;
		};

		inline constexpr Symbol kSymbols[] = {
			{ "bool", "scalar", "Boolean scalar (true / false).", Class::Type, TokenKind::Type },
			{ "int", "scalar", "32-bit signed integer scalar.", Class::Type, TokenKind::Type },
			{ "uint", "scalar", "32-bit unsigned integer scalar.", Class::Type, TokenKind::Type },
			{ "dword", "scalar", "32-bit unsigned integer alias (HLSL).", Class::Type, TokenKind::Type },
			{ "half", "scalar", "16-bit float scalar (no implicit conversions).", Class::Type, TokenKind::Type },
			{ "min16float", "scalar", "16-bit minimum-precision float (HLSL).", Class::Type, TokenKind::Type },
			{ "float", "scalar", "32-bit float scalar. Slang does not convert widths implicitly.", Class::Type, TokenKind::Type },
			{ "double", "scalar", "64-bit float scalar (no implicit narrowing to float).", Class::Type, TokenKind::Type },
			{ "float2", "vector", "2-component float vector. Construct explicitly: float2(a, b).", Class::Type, TokenKind::Type },
			{ "float3", "vector", "3-component float vector. Truncate with .xyz/.rgb — implicit width conversion is an error.", Class::Type, TokenKind::Type },
			{ "float4", "vector", "4-component float vector (colour literals are usually float4: r, g, b, a).", Class::Type, TokenKind::Type },
			{ "int2", "vector", "2-component signed integer vector.", Class::Type, TokenKind::Type },
			{ "int3", "vector", "3-component signed integer vector.", Class::Type, TokenKind::Type },
			{ "int4", "vector", "4-component signed integer vector.", Class::Type, TokenKind::Type },
			{ "uint2", "vector", "2-component unsigned integer vector.", Class::Type, TokenKind::Type },
			{ "uint3", "vector", "3-component unsigned integer vector.", Class::Type, TokenKind::Type },
			{ "uint4", "vector", "4-component unsigned integer vector.", Class::Type, TokenKind::Type },
			{ "matrix", "matrix", "Generic matrix type.", Class::Type, TokenKind::Type },
			{ "float2x2", "matrix", "2x2 float matrix.", Class::Type, TokenKind::Type },
			{ "float3x3", "matrix", "3x3 float matrix.", Class::Type, TokenKind::Type },
			{ "float4x4", "matrix", "4x4 float matrix (skin/bone transforms).", Class::Type, TokenKind::Type },
			{ "void", "keyword", "No-return type (helpers that only write their out parameters).", Class::Keyword, TokenKind::Type },

			{ "Texture1D", "resource", "1D texture resource type.", Class::Keyword, TokenKind::Type },
			{ "Texture2D", "resource",
				"Texture resource. As a `//! param` type it means a content-root relative path (\"\" = white 1x1 "
				"fallback); slots t4..t11 by annotation order, max 8, sampled as `name.Sample(uv)`.", Class::Keyword, TokenKind::Type,
				Context::Both },
			{ "Texture3D", "resource", "3D texture resource type.", Class::Keyword, TokenKind::Type },
			{ "TextureCube", "resource", "Cube texture resource type.", Class::Keyword, TokenKind::Type },
			{ "Texture2DArray", "resource", "Arrayed 2D texture resource type.", Class::Keyword, TokenKind::Type },
			{ "TextureCubeArray", "resource", "Arrayed cube texture resource type.", Class::Keyword, TokenKind::Type },
			{ "RWTexture2D", "resource", "Read-write 2D texture resource type (compute).", Class::Keyword, TokenKind::Type },
			{ "ByteAddressBuffer", "resource", "Raw byte-address buffer resource type.", Class::Keyword, TokenKind::Type },
			{ "SamplerState", "resource", "Sampler state resource type.", Class::Keyword, TokenKind::Type },
			{ "SamplerComparisonState", "resource", "Comparison sampler state resource type.", Class::Keyword, TokenKind::Type },
			{ "Sampler1D", "resource", "Combined 1D sampler (engine binds this for Texture1D parameters).", Class::Keyword, TokenKind::Type },
			{ "Sampler2D", "resource", "Combined 2D sampler (engine binds this for Texture2D parameters).", Class::Keyword, TokenKind::Type },
			{ "Sampler3D", "resource", "Combined 3D sampler.", Class::Keyword, TokenKind::Type },
			{ "SamplerCube", "resource", "Combined cube sampler.", Class::Keyword, TokenKind::Type },
			{ "Sampler2DArray", "resource", "Combined arrayed 2D sampler.", Class::Keyword, TokenKind::Type },
			{ "SamplerCubeArray", "resource", "Combined arrayed cube sampler.", Class::Keyword, TokenKind::Type },

			{ "static", "keyword", "File-scope static declaration.", Class::Keyword, TokenKind::Keyword },
			{ "const", "keyword", "Read-only value (usual for helper constants).", Class::Keyword, TokenKind::Keyword },
			{ "inline", "keyword", "Inline function (helpers are inlined by the compiler anyway).", Class::Keyword, TokenKind::Keyword },
			{ "uniform", "keyword", "Uniform value (read-only per draw).", Class::Keyword, TokenKind::Keyword },
			{ "in", "keyword", "Input parameter / input-stage qualifier.", Class::Keyword, TokenKind::Keyword },
			{ "out", "keyword", "Output parameter / output-stage qualifier.", Class::Keyword, TokenKind::Keyword },
			{ "inout", "keyword", "Read-write parameter.", Class::Keyword, TokenKind::Keyword },
			{ "volatile", "keyword", "Volatile value (no optimisation across accesses).", Class::Keyword, TokenKind::Keyword },
			{ "cbuffer", "keyword", "Constant buffer block (engine generates the real ones from annotations).", Class::Keyword, TokenKind::Keyword },
			{ "tbuffer", "keyword", "Texture/sampler buffer block.", Class::Keyword, TokenKind::Keyword },
			{ "register", "keyword", "Explicit register binding — engine binds resources from annotations, so user sources do not write it.", Class::Keyword, TokenKind::Keyword },
			{ "packoffset", "keyword", "Packing offset inside a constant buffer.", Class::Keyword, TokenKind::Keyword },
			{ "row_major", "keyword", "Row-major matrix layout.", Class::Keyword, TokenKind::Keyword },
			{ "column_major", "keyword", "Column-major matrix layout (Slang default).", Class::Keyword, TokenKind::Keyword },
			{ "groupshared", "keyword", "Compute group-shared storage.", Class::Keyword, TokenKind::Keyword },
			{ "nointerpolation", "keyword", "Do not interpolate this varying.", Class::Keyword, TokenKind::Keyword },
			{ "noperspective", "keyword", "Interpolate without perspective correction.", Class::Keyword, TokenKind::Keyword },
			{ "linear", "keyword", "Linear interpolation modifier.", Class::Keyword, TokenKind::Keyword },
			{ "centroid", "keyword", "Centroid sampling modifier.", Class::Keyword, TokenKind::Keyword },
			{ "sample", "keyword", "Sample-frequency interpolation modifier.", Class::Keyword, TokenKind::Keyword },
			{ "snorm", "keyword", "Signed normalised value qualifier.", Class::Keyword, TokenKind::Keyword },
			{ "unorm", "keyword", "Unsigned normalised value qualifier.", Class::Keyword, TokenKind::Keyword },

			{ "if", "keyword", "Conditional branch — parameter-driven shading lives here.", Class::Keyword, TokenKind::Keyword },
			{ "else", "keyword", "Alternative branch.", Class::Keyword, TokenKind::Keyword },
			{ "for", "keyword", "Loop (keep it bounded: this runs per pixel).", Class::Keyword, TokenKind::Keyword },
			{ "while", "keyword", "Loop with a condition.", Class::Keyword, TokenKind::Keyword },
			{ "do", "keyword", "Do/while loop body.", Class::Keyword, TokenKind::Keyword },
			{ "switch", "keyword", "Switch statement (must be exhaustive for scalars).", Class::Keyword, TokenKind::Keyword },
			{ "case", "keyword", "Switch case label.", Class::Keyword, TokenKind::Keyword },
			{ "default", "keyword", "Default branch / default switch label.", Class::Keyword, TokenKind::Keyword },
			{ "break", "keyword", "Break out of the innermost loop or switch.", Class::Keyword, TokenKind::Keyword },
			{ "continue", "keyword", "Continue the innermost loop.", Class::Keyword, TokenKind::Keyword },
			{ "return", "keyword", "Return the Surface from Evaluate.", Class::Keyword, TokenKind::Keyword },
			{ "discard", "keyword", "Discard the fragment (alpha-cutout style effects).", Class::Keyword, TokenKind::Keyword },
			{ "true", "literal", "Boolean true.", Class::Keyword, TokenKind::Keyword },
			{ "false", "literal", "Boolean false.", Class::Keyword, TokenKind::Keyword },
			{ "this", "keyword", "Current instance inside a method.", Class::Keyword, TokenKind::Keyword },
			{ "new", "keyword", "Allocate a reference-type instance.", Class::Keyword, TokenKind::Keyword },

			{ "struct", "keyword", "Struct definition (helper data for Evaluate).", Class::Keyword, TokenKind::Keyword },
			{ "class", "keyword", "Reference type with methods (Slang).", Class::Keyword, TokenKind::Keyword },
			{ "enum", "keyword", "Enumeration definition (Slang).", Class::Keyword, TokenKind::Keyword },
			{ "namespace", "keyword", "Namespace declaration (Slang module scoping).", Class::Keyword, TokenKind::Keyword },
			{ "module", "keyword", "Slang module (compiled separately and imported).", Class::Keyword, TokenKind::Keyword },
			{ "import", "keyword", "Import a Slang module into this file.", Class::Keyword, TokenKind::Keyword },
			{ "using", "keyword", "Type alias / using declaration.", Class::Keyword, TokenKind::Keyword },
			{ "typedef", "keyword", "C-style type alias.", Class::Keyword, TokenKind::Keyword },
			{ "interface", "keyword",
				"Slang interface: a set of required members that a concrete type implements (generic constraint `T : I`).",
				Class::Keyword, TokenKind::Keyword },
			{ "associatedtype", "keyword", "Interface member type that implementers bind.", Class::Keyword, TokenKind::Keyword },
			{ "extension", "keyword", "Extend an existing type with new members (Slang).", Class::Keyword, TokenKind::Keyword },
			{ "property", "keyword", "Property accessor block (Slang).", Class::Keyword, TokenKind::Keyword },
			{ "get", "keyword", "Property getter.", Class::Keyword, TokenKind::Keyword },
			{ "set", "keyword", "Property setter.", Class::Keyword, TokenKind::Keyword },
			{ "public", "keyword", "Public visibility.", Class::Keyword, TokenKind::Keyword },
			{ "internal", "keyword", "Module-internal visibility.", Class::Keyword, TokenKind::Keyword },
			{ "private", "keyword", "Private visibility.", Class::Keyword, TokenKind::Keyword },
			{ "extern", "keyword", "Externally defined declaration.", Class::Keyword, TokenKind::Keyword },
			{ "where", "keyword", "Generic constraint clause (`<T> where T : IUVTransform`).", Class::Keyword, TokenKind::Keyword },
			{ "each", "keyword", "Slang `each` generic expansion.", Class::Keyword, TokenKind::Keyword },
			{ "expand", "keyword", "Slang `expand` generic expansion.", Class::Keyword, TokenKind::Keyword },
			{ "func", "keyword", "Function type declarator (Slang).", Class::Keyword, TokenKind::Keyword },
			{ "let", "keyword", "Immutable local binding.", Class::Keyword, TokenKind::Keyword },
			{ "var", "keyword", "Mutable local binding.", Class::Keyword, TokenKind::Keyword },
			{ "__subscript", "keyword", "Slang subscript operator member.", Class::Keyword, TokenKind::Keyword },
			{ "__init", "keyword", "Slang initialiser member.", Class::Keyword, TokenKind::Keyword },
			{ "__generic", "keyword", "Slang generic type parameter list.", Class::Keyword, TokenKind::Keyword },

			{ "MaterialInputs", "struct",
				"Per-pixel inputs handed to Evaluate: input.UV / input.WorldPosition / input.WorldNormal / "
				"input.WorldTangent / input.WorldBitangent (contract §2).", Class::EngineType, TokenKind::Type },
			{ "Surface", "struct",
				"What Evaluate returns: surface.BaseColor / Metallic / Roughness / Emissive / Normal / Opacity / "
				"AmbientOcclusion (contract §2).", Class::EngineType, TokenKind::Type },
			{ "input", "MaterialInputs",
				"The MaterialInputs parameter of Evaluate — the engine fixes its name "
				"(Surface Evaluate(MaterialInputs input)), so it is always in scope (contract §2).",
				Class::EngineType, TokenKind::Default },

			{ "MakeDefaultSurface", "Surface",
				"Engine default surface. Take it first, then set only the fields this material needs.",
				Class::EngineFunction, TokenKind::Function },
			{ "WeLinearizeColor", "float3(float3)",
				"Convert an sRGB colour to linear RGB. Surface colours are linear; display encoding is handled by the engine.",
				Class::EngineFunction, TokenKind::Function },
			{ "WeDefaultNormal", "float3",
				"Default tangent-space normal (0,0,1) — keeps the normal the engine sampled.", Class::EngineFunction, TokenKind::Function },
			{ "WeIdentityMatrix", "float4x4",
				"Identity matrix helper from the wrapper (skinning fallback).", Class::EngineFunction, TokenKind::Function },
			{ "Evaluate", "Surface(MaterialInputs)",
				"The entry point the engine wraps. Signature is fixed: Surface Evaluate(MaterialInputs input).",
				Class::EngineFunction, TokenKind::Function },

			{ "abs", "x", "Absolute value.", Class::Intrinsic, TokenKind::Function },
			{ "acos", "x", "Arc cosine (radians).", Class::Intrinsic, TokenKind::Function },
			{ "all", "x", "True when every component is non-zero.", Class::Intrinsic, TokenKind::Function },
			{ "any", "x", "True when any component is non-zero.", Class::Intrinsic, TokenKind::Function },
			{ "asin", "x", "Arc sine (radians).", Class::Intrinsic, TokenKind::Function },
			{ "atan", "x", "Arc tangent (radians).", Class::Intrinsic, TokenKind::Function },
			{ "atan2", "y, x", "Four-quadrant arc tangent (radians).", Class::Intrinsic, TokenKind::Function },
			{ "ceil", "x", "Round up to the nearest integer value.", Class::Intrinsic, TokenKind::Function },
			{ "clamp", "x, min, max", "Clamp x into [min, max].", Class::Intrinsic, TokenKind::Function },
			{ "cos", "x", "Cosine (radians).", Class::Intrinsic, TokenKind::Function },
			{ "cosh", "x", "Hyperbolic cosine.", Class::Intrinsic, TokenKind::Function },
			{ "cross", "a, b", "Cross product of two float3 vectors.", Class::Intrinsic, TokenKind::Function },
			{ "ddx", "x", "Screen-space derivative along x (per 2x2 quad).", Class::Intrinsic, TokenKind::Function },
			{ "ddy", "x", "Screen-space derivative along y (per 2x2 quad).", Class::Intrinsic, TokenKind::Function },
			{ "ddx_coarse", "x", "Coarse screen-space derivative along x.", Class::Intrinsic, TokenKind::Function },
			{ "ddy_coarse", "x", "Coarse screen-space derivative along y.", Class::Intrinsic, TokenKind::Function },
			{ "degrees", "x", "Radians to degrees.", Class::Intrinsic, TokenKind::Function },
			{ "determinant", "m", "Matrix determinant.", Class::Intrinsic, TokenKind::Function },
			{ "distance", "a, b", "Distance between two points.", Class::Intrinsic, TokenKind::Function },
			{ "dot", "a, b", "Dot product.", Class::Intrinsic, TokenKind::Function },
			{ "exp", "x", "e^x.", Class::Intrinsic, TokenKind::Function },
			{ "exp2", "x", "2^x.", Class::Intrinsic, TokenKind::Function },
			{ "faceforward", "n, i, ng", "Flip n so that it faces away from i.", Class::Intrinsic, TokenKind::Function },
			{ "floor", "x", "Round down to the nearest integer value.", Class::Intrinsic, TokenKind::Function },
			{ "fmod", "x, y", "Floating-point remainder of x / y.", Class::Intrinsic, TokenKind::Function },
			{ "frac", "x", "Fractional part.", Class::Intrinsic, TokenKind::Function },
			{ "length", "v", "Vector length.", Class::Intrinsic, TokenKind::Function },
			{ "lerp", "a, b, t", "Linear interpolation: a + (b - a) * t.", Class::Intrinsic, TokenKind::Function },
			{ "log", "x", "Natural logarithm.", Class::Intrinsic, TokenKind::Function },
			{ "log2", "x", "Base-2 logarithm.", Class::Intrinsic, TokenKind::Function },
			{ "mad", "a, b, c", "a * b + c.", Class::Intrinsic, TokenKind::Function },
			{ "max", "a, b", "Component-wise maximum.", Class::Intrinsic, TokenKind::Function },
			{ "min", "a, b", "Component-wise minimum.", Class::Intrinsic, TokenKind::Function },
			{ "modf", "x, out ip", "Split x into fractional and integer parts.", Class::Intrinsic, TokenKind::Function },
			{ "mul", "a, b", "Matrix/vector multiply.", Class::Intrinsic, TokenKind::Function },
			{ "normalize", "v", "Unit vector (zero-length input stays zero).", Class::Intrinsic, TokenKind::Function },
			{ "pow", "x, y", "x^y. Wrap negative bases in saturate() yourself.", Class::Intrinsic, TokenKind::Function },
			{ "radians", "x", "Degrees to radians.", Class::Intrinsic, TokenKind::Function },
			{ "reflect", "i, n", "Reflect vector i about normal n.", Class::Intrinsic, TokenKind::Function },
			{ "refract", "i, n, eta", "Refract vector i through normal n.", Class::Intrinsic, TokenKind::Function },
			{ "round", "x", "Round to the nearest integer value.", Class::Intrinsic, TokenKind::Function },
			{ "rsqrt", "x", "1 / sqrt(x).", Class::Intrinsic, TokenKind::Function },
			{ "saturate", "x", "Clamp to [0,1] (works on scalars and vectors).", Class::Intrinsic, TokenKind::Function },
			{ "sign", "x", "-1, 0 or 1.", Class::Intrinsic, TokenKind::Function },
			{ "sin", "x", "Sine (radians).", Class::Intrinsic, TokenKind::Function },
			{ "sincos", "x, out s, out c", "Sine and cosine in one call.", Class::Intrinsic, TokenKind::Function },
			{ "sinh", "x", "Hyperbolic sine.", Class::Intrinsic, TokenKind::Function },
			{ "smoothstep", "min, max, x", "Smooth Hermite interpolation between min and max.", Class::Intrinsic, TokenKind::Function },
			{ "sqrt", "x", "Square root.", Class::Intrinsic, TokenKind::Function },
			{ "step", "edge, x", "0 when x < edge, 1 otherwise.", Class::Intrinsic, TokenKind::Function },
			{ "tan", "x", "Tangent (radians).", Class::Intrinsic, TokenKind::Function },
			{ "tanh", "x", "Hyperbolic tangent.", Class::Intrinsic, TokenKind::Function },
			{ "transpose", "m", "Matrix transpose.", Class::Intrinsic, TokenKind::Function },
			{ "trunc", "x", "Truncate toward zero.", Class::Intrinsic, TokenKind::Function },
			{ "Sample", "uv", "Sample the combined sampler at uv (no separate sampler parameter).", Class::Intrinsic, TokenKind::Function },
			{ "SampleLevel", "uv, lod", "Sample at an explicit mip level.", Class::Intrinsic, TokenKind::Function },
			{ "SampleCmp", "uv, compare", "Comparison sample (shadow-style lookups).", Class::Intrinsic, TokenKind::Function },
			{ "GetDimensions", "out w, out h", "Query the resource size.", Class::Intrinsic, TokenKind::Function },

			{ "param", "annotation",
				"//! param <type> <name> = <default> [min,max] unit(\"\") group(\"\") label(\"\") — the annotation is "
				"the single source of truth for editor rows, cbuffer layout and slots.",
				Class::AnnotationKey, TokenKind::Annotation, Context::Annotation },
			{ "group", "\"Group\"", "group(\"Appearance\") — row group in the material editor (empty = Parameters).",
				Class::AnnotationAttr, TokenKind::Annotation, Context::Annotation, "group(\"\")" },
			{ "label", "\"Label\"", "label(\"Tint\") — display name for the row (empty = the parameter name).",
				Class::AnnotationAttr, TokenKind::Annotation, Context::Annotation, "label(\"\")" },
			{ "unit", "\"%\"", "unit(\"%\") — unit suffix shown next to the value.",
				Class::AnnotationAttr, TokenKind::Annotation, Context::Annotation, "unit(\"\")" },
			{ "doc", "\"Text\"", "doc(\"Base tint color\") — the parameter's description (row hover + screen reader).",
				Class::AnnotationAttr, TokenKind::Annotation, Context::Annotation, "doc(\"\")" },
			{ "[min,max]", "range", "[0,1] — value range; Float/Int only, default [0,1], the default must fall inside.",
				Class::AnnotationSyntax, TokenKind::Annotation, Context::Annotation },
			{ "Float", "annotation type", "Float — number; [min,max] applies.", Class::AnnotationType, TokenKind::Annotation, Context::Annotation },
			{ "Int", "annotation type", "Int — integer; [min,max] applies.", Class::AnnotationType, TokenKind::Annotation, Context::Annotation },
			{ "Bool", "annotation type", "Bool — true / false.", Class::AnnotationType, TokenKind::Annotation, Context::Annotation },
			{ "Vec2", "annotation type", "Vec2 — two comma-separated literals (no [min,max]).",
				Class::AnnotationType, TokenKind::Annotation, Context::Annotation },
			{ "Vec3", "annotation type", "Vec3 — three comma-separated literals (no [min,max]).",
				Class::AnnotationType, TokenKind::Annotation, Context::Annotation },
			{ "Vec4", "annotation type", "Vec4 — four comma-separated literals (no [min,max]).",
				Class::AnnotationType, TokenKind::Annotation, Context::Annotation },
			{ "Color", "annotation type", "Color — r, g, b, a literals (linear; no [min,max]).",
				Class::AnnotationType, TokenKind::Annotation, Context::Annotation },
		};

		inline constexpr std::size_t Count() { return sizeof(kSymbols) / sizeof(kSymbols[0]); }

		inline const std::unordered_map<std::string_view, const Symbol*>& Index()
		{
			static const std::unordered_map<std::string_view, const Symbol*> index = []()
			{
				std::unordered_map<std::string_view, const Symbol*> built;
				built.reserve(Count() * 2);
				for (std::size_t i = 0; i < Count(); ++i)
					built.emplace(kSymbols[i].Name, &kSymbols[i]);
				return built;
			}();
			return index;
		}

		inline const Symbol* Find(std::string_view word)
		{
			const auto found = Index().find(word);
			return found == Index().end() ? nullptr : found->second;
		}

		inline bool HighlightKind(std::string_view word, Wui::WuiCodeTokenKind& out)
		{
			const Symbol* symbol = Find(word);
			if (symbol == nullptr || symbol->Highlight == Wui::WuiCodeTokenKind::Default)
				return false;
			out = symbol->Highlight;
			return true;
		}

		inline bool IsContractField(std::string_view word)
		{
			for (const MaterialSurfaceContract::FieldInfo& field :
				MaterialSurfaceContract::MaterialInputFields)
				if (word == field.Name)
					return true;
			for (const MaterialSurfaceContract::FieldInfo& field : MaterialSurfaceContract::SurfaceFields)
				if (word == field.Name)
					return true;
			return false;
		}
	}

	namespace SlangAnnotations
	{
		struct ParamDecl
		{
			std::string Name;
			std::string Type;
			std::string Default;
		};

		inline bool IsSpace(char c)
		{
			return c == ' ' || c == '\t' || c == '\r';
		}

		inline bool IsAnnotationLine(std::string_view line)
		{
			std::size_t index = 0;
			while (index < line.size() && IsSpace(line[index]))
				++index;
			if (line.size() - index < 3)
				return false;
			return line[index] == '/' && line[index + 1] == '/' && line[index + 2] == '!';
		}

		inline std::size_t BodyStart(std::string_view line)
		{
			if (!IsAnnotationLine(line))
				return 0;
			std::size_t index = 0;
			while (index < line.size() && IsSpace(line[index]))
				++index;
			index += 3;
			if (index < line.size() && line[index] == ' ')
				++index;
			return index;
		}

		inline bool ParseParamDecl(std::string_view line, ParamDecl& out)
		{
			if (!IsAnnotationLine(line))
				return false;
			const std::string_view body = line.substr(BodyStart(line));
			if (body.size() < 5 || !SlangText::StartsWithIgnoreCase(body, "param"))
				return false;
			std::size_t index = 5;
			auto skipSpace = [&]()
			{
				while (index < body.size() && (body[index] == ' ' || body[index] == '\t'))
					++index;
			};
			auto readWord = [&]() -> std::string_view
			{
				const std::size_t start = index;
				while (index < body.size())
				{
					const char c = body[index];
					const bool ident = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
						|| (c >= '0' && c <= '9') || c == '_';
					if (!ident)
						break;
					++index;
				}
				return body.substr(start, index - start);
			};
			skipSpace();
			const std::string_view type = readWord();
			skipSpace();
			const std::string_view name = readWord();
			if (type.empty() || name.empty())
				return false;
			out.Type.assign(type);
			out.Name.assign(name);
			out.Default.clear();
			skipSpace();
			if (index >= body.size() || body[index] != '=')
				return true;
			++index;
			while (index < body.size() && (body[index] == ' ' || body[index] == '\t'))
				++index;
			std::size_t end = body.size();
			for (std::size_t probe = index; probe < body.size(); ++probe)
			{
				const bool attribute = body[probe] == '['
					|| (body[probe] == ' ' && (SlangText::StartsWithIgnoreCase(body.substr(probe + 1), "group(")
						|| SlangText::StartsWithIgnoreCase(body.substr(probe + 1), "label(")
						|| SlangText::StartsWithIgnoreCase(body.substr(probe + 1), "unit(")));
				if (attribute)
				{
					end = probe;
					break;
				}
			}
			while (end > index && (body[end - 1] == ' ' || body[end - 1] == '\t'))
				--end;
			out.Default.assign(body.substr(index, end - index));
			return true;
		}

		inline void ScanParamDecls(std::string_view fileText, std::vector<ParamDecl>& out)
		{
			out.clear();
			std::size_t start = 0;
			for (;;)
			{
				const std::size_t end = fileText.find('\n', start);
				const std::size_t lineEnd = end == std::string_view::npos ? fileText.size() : end;
				std::string_view line = fileText.substr(start, lineEnd - start);
				if (!line.empty() && line.back() == '\r')
					line.remove_suffix(1);
				ParamDecl decl;
				if (ParseParamDecl(line, decl))
					out.push_back(std::move(decl));
				if (end == std::string_view::npos)
					break;
				start = end + 1;
			}
		}

		inline void CollectDeclaredNames(std::string_view fileText, std::vector<std::string>& out)
		{
			std::vector<ParamDecl> decls;
			ScanParamDecls(fileText, decls);
			out.clear();
			for (const ParamDecl& decl : decls)
			{
				bool seen = false;
				for (const std::string& name : out)
					if (name == decl.Name)
					{
						seen = true;
						break;
					}
				if (!seen)
					out.push_back(decl.Name);
			}
		}
	}
}
