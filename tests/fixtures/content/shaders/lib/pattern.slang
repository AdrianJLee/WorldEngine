// ===========================================================================
//
//
//   #include "lib/pattern.slang"
//   Surface Evaluate(MaterialInputs input)
//   {
//       Surface surface = MakeDefaultSurface();
//       surface.BaseColor = CheckerBlend(surface.BaseColor, float3(0.1, 0.1, 0.12), input.UV, 8.0);
//       return surface;
//   }
// ===========================================================================

float3 ApplyTint(float3 baseColor, float3 tint, float amount = 1.0)
{
    return lerp(baseColor, baseColor * tint, saturate(amount));
}

float CheckerPattern(float2 uv, float scale = 8.0)
{
    float2 cell = floor(uv * scale);
    float parity = fmod(abs(cell.x + cell.y), 2.0);
    return step(0.5, parity);
}

float3 CheckerBlend(float3 colorA, float3 colorB, float2 uv, float scale = 8.0)
{
    return lerp(colorA, colorB, CheckerPattern(uv, scale));
}

float RadialMask(float2 uv, float2 center = float2(0.5, 0.5), float radius = 0.5,
    float softness = 0.25)
{
    float radialDistance = distance(uv, center);
    return saturate(1.0 - smoothstep(radius, radius + max(softness, 0.001), radialDistance));
}
