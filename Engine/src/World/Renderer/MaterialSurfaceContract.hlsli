// WorldEngine M4-S1: material surface function contract (shared field table for Slang and C++).
//
// Naming (Slang-B1): the .hlsli extension is kept because this is a shared header fragment, not a
// standalone Slang translation unit. The engine embeds it as text in generated wrapper source;
// slangc does not include it by path.
//
// This file is intentionally dual-language:
//   - When slangc compiles generated wrapper source, the HLSL branch declares MaterialInputs / Surface.
//   - When a C++ translation unit includes it, the C++ branch exposes the same field metadata
//     (name, type, semantic and default expression).
// The X-macro list is the single source of truth: struct members, the default surface function and
// C++ metadata all expand from it. Add new fields only to the list; do not hand-write members elsewhere.
//
// Contract:
//   - MaterialInputs only exposes values the engine can currently supply (vertex/pixel stages of
//     Renderer3D_Solid.slang). There is no camera-position uniform, no vertex color and no per-vertex
//     tangent, so those fields are not present here.
//   - Surface.BaseColor / Surface.Emissive / Surface.SubsurfaceColor are linear RGB; display-space
//     encoding is handled by the engine wrapper layer.
//   - Surface.Normal is a tangent-space perturbation. The default (0,0,1) preserves the normal sampled
//     by the engine (the geometric normal when no normal map is present).
//   - Scalar Surface fields use [0,1] except Anisotropy ([-1,1], clamped to [-0.95,0.95]) and
//     ClearCoatRoughness ([0.04,1]); the wrapper clamps all shading inputs before lighting.
#ifndef WORLD_MATERIAL_SURFACE_CONTRACT_HLSLI
#define WORLD_MATERIAL_SURFACE_CONTRACT_HLSLI

// Name, HLSL type, semantic (stringified on the C++ side; ignored on the HLSL side)
#define WE_MATERIAL_INPUT_FIELDS(X) \
    X(UV, float2, mesh UV0 from the vertex stream) \
    X(UV1, float2, secondary mesh UV1 from the extended vertex stream) \
    X(VertexColor, float4, linear RGBA per-vertex color from the extended vertex stream) \
    X(WorldPosition, float3, interpolated world-space position) \
    X(WorldNormal, float3, normalized world-space geometric normal) \
    X(WorldTangent, float3, world-space MikkTSpace tangent with screen-derivative fallback) \
    X(WorldBitangent, float3, world-space bitangent respecting tangent handedness)

// Name, HLSL type, semantic, default expression (used only by the generated MakeDefaultSurface()).
// Note: default expressions must not contain commas. MSVC's traditional preprocessor re-splits
// unguarded commas into macro arguments during the second X-macro expansion (C4002). Use the
// comma-free helper templates for multi-argument construction.
#define WE_SURFACE_FIELDS(X) \
    X(BaseColor, float3, linear RGB base color, WeLinearizeColor(u_BaseColor.rgb)) \
    X(Metallic, float, metallic in 0..1, saturate(u_MetallicRoughness.x)) \
    X(Roughness, float, roughness in 0..1, saturate(u_MetallicRoughness.y)) \
    X(Emissive, float3, linear RGB emissive, WeLinearizeColor(u_Emissive.rgb)) \
    X(Normal, float3, tangent-space normal perturbation, WeDefaultNormal()) \
    X(Opacity, float, opacity in 0..1, saturate(u_BaseColor.a)) \
    X(AmbientOcclusion, float, ambient occlusion in 0..1, 1.0f) \
    X(SubsurfaceColor, float3, linear RGB subsurface transmission tint, WeLinearizeColor(u_SubsurfaceColor.rgb)) \
    X(Subsurface, float, subsurface scattering and transmission in 0..1, saturate(u_MetallicRoughness.z)) \
    X(Anisotropy, float, tangent-frame specular anisotropy in -1..1, clamp(u_MetallicRoughness.w, -0.95f, 0.95f)) \
    X(Sheen, float, cloth microfiber grazing sheen in 0..1, saturate(u_Emissive.w)) \
    X(ClearCoat, float, dielectric clearcoat layer weight in 0..1, saturate(u_MaterialEx0.x)) \
    X(ClearCoatRoughness, float, dielectric clearcoat roughness in 0.04..1, clamp(u_MaterialEx0.y, 0.04f, 1.0f))

#ifdef __cplusplus
namespace World::MaterialSurfaceContract
{
    struct FieldInfo
    {
        const char* Name;
        const char* HlslType;
        const char* Semantic;
        const char* DefaultExpression; // Empty string for MaterialInputs fields.
    };

#define WE_FIELD_META3(name, hlslType, semantic) { #name, #hlslType, #semantic, "" },
#define WE_FIELD_META4(name, hlslType, semantic, defaultExpression) { #name, #hlslType, #semantic, #defaultExpression },

    inline constexpr FieldInfo MaterialInputFields[] = { WE_MATERIAL_INPUT_FIELDS(WE_FIELD_META3) };
    inline constexpr FieldInfo SurfaceFields[] = { WE_SURFACE_FIELDS(WE_FIELD_META4) };

#undef WE_FIELD_META3
#undef WE_FIELD_META4
}
#else
#define WE_FIELD_DECL2(name, hlslType, semantic) hlslType name;
#define WE_FIELD_DECL4(name, hlslType, semantic, defaultExpression) hlslType name;

struct MaterialInputs
{
    WE_MATERIAL_INPUT_FIELDS(WE_FIELD_DECL2)
};

struct Surface
{
    WE_SURFACE_FIELDS(WE_FIELD_DECL4)
};

#undef WE_FIELD_DECL2
#undef WE_FIELD_DECL4
#endif

#endif
