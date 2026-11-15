// ---------------------------------------------------------------------------
// ShowcaseMaterial - WorldEngine material shader (Slang) feature tour.
// Demonstrates the surface function contract, //! param annotations, strict
// types, combined samplers, engine-generated bindings, Slang generics and
// interfaces, and material function libraries under assets/shaders/lib/.
// ---------------------------------------------------------------------------

//! param Color     tint            = 0.85, 0.72, 0.55, 1 group("Surface") label("Tint") doc("Base surface color multiplied with the texture (linear space).")
//! param Float     roughness       = 0.35 [0.02, 1] group("Surface") label("Roughness") doc("Roughness: 0 = mirror, 1 = fully diffuse.")
//! param Float     metallic        = 0.10 [0, 1] group("Surface") label("Metallic") doc("Metallic: 0 = dielectric, 1 = metal.")
//! param Vec3      sheen           = 0.10, 0.20, 0.30 group("Surface") label("Sheen Tint") doc("Edge tint; also used as the checker pattern color.")
//! param Int       shadingMode     = 0 [0, 2] group("Surface") label("Shading Mode (0/1/2)") doc("Shading mode: 0 = PBR, 1 = flat debug, 2 = metallic.")
//! param Texture2D albedoMap       = "textures/Icon.wtex" group("Maps") label("Albedo") doc("Base color texture; empty = engine 1x1 white fallback.")
//! param Texture2D normalMap       = "textures/flat_normal.wtex" group("Maps") label("Normal") doc("Tangent-space normal map; point it at a real texture to avoid degenerate lighting.")
//! param Bool      useNormalMap    = true group("Maps") label("Use Normal Map") doc("When off, the normal map is ignored and the engine-sampled normal is kept.")
//! param Vec2      uvScale         = 1, 1 group("Maps") label("UV Scale") doc("UV tiling scale shared by all textures and patterns.")
//! param Float     emissivePower   = 0.0 [0, 8] unit("x") group("Emissive") label("Emissive Power") doc("Emissive multiplier; 0 = no emission.")
//! param Color     emissiveTint    = 0.2, 0.6, 1.0, 1 group("Emissive") label("Emissive Tint") doc("Emissive color in sRGB (linearized before writing to Surface).")
//! param Float     opacity         = 1.0 [0, 1] group("Blend") label("Opacity") doc("Opacity; 1 = fully opaque.")
//! param Float     ambientOcclusion = 1.0 [0, 1] group("Blend") label("Ambient Occlusion") doc("Ambient occlusion; 1 = unoccluded.")
//! param Float     patternScale    = 8.0 [1, 64] group("Pattern") label("Pattern Scale") doc("Checker density in UV space; higher = denser.")
//! param Float     patternAmount   = 0.35 [0, 1] group("Pattern") label("Pattern Amount") doc("How much checker detail blends into the base color; 0 = off.")

#include "lib/pattern.slang"

//! param Vec4      debugVector     = 0, 0, 0, 0 group("Advanced") label("Vec4 Demo")

interface IUVTransform
{
    float2 apply(float2 uv);
}

struct TiledUV : IUVTransform
{
    float2 scale;

    float2 apply(float2 uv)
    {
        return uv * scale;
    }
}

struct ScrolledUV : IUVTransform
{
    float2 offset;

    float2 apply(float2 uv)
    {
        return uv + offset;
    }
}

float2 ApplyUVTransform<T : IUVTransform>(T transform, float2 uv)
{
    return transform.apply(uv);
}

Surface Evaluate(MaterialInputs input)
{
    Surface surface = MakeDefaultSurface();

    TiledUV tiler = { uvScale };
    float2 uv = ApplyUVTransform(tiler, input.UV);

    float3 albedo = albedoMap.Sample(uv).rgb;

    if (useNormalMap)
    {
        float3 tangentNormal = normalMap.Sample(uv).xyz * 2.0 - 1.0;
        surface.Normal = normalize(tangentNormal);
    }

    if (shadingMode == 0)
    {
        surface.BaseColor = albedo * tint.rgb;
        surface.Metallic = metallic;
        surface.Roughness = roughness;
    }
    else if (shadingMode == 1)
    {
        surface.BaseColor = tint.rgb;
        surface.Metallic = 0.0;
        surface.Roughness = 1.0;
    }
    else
    {
        float luma = dot(albedo, float3(0.2126, 0.7152, 0.0722));
        float3 grey = float3(luma, luma, luma);
        surface.BaseColor = albedo * 0.2 + grey * 0.8;
        surface.BaseColor = surface.BaseColor * tint.rgb;
        surface.Metallic = 0.9;
        surface.Roughness = 0.15;
    }

    surface.BaseColor = surface.BaseColor * 0.85 + sheen * 0.15;

    float3 patternColor = ApplyTint(surface.BaseColor, sheen, 0.6);
    float3 patterned = CheckerBlend(surface.BaseColor, patternColor, uv, patternScale);
    surface.BaseColor = lerp(surface.BaseColor, patterned, patternAmount);

    surface.Emissive = WeLinearizeColor(emissiveTint.rgb) * emissivePower;

    surface.Opacity = opacity;
    surface.AmbientOcclusion = ambientOcclusion;

    return surface;
}

