// WorldEngine O(1) Full-Res 3D Froxel Volumetric Fog & Dual-Exponential Rayleigh/Mie Aerial Perspective Resolve Shader

struct VS_INPUT
{
    [[vk::location(0)]] float2 a_Position : POSITION;
    [[vk::location(1)]] float2 a_TexCoord : TEXCOORD0;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 v_TexCoord : TEXCOORD0;
};

[[vk::binding(0, 0)]] cbuffer FroxelResolveUniforms
{
    float4x4 u_InvProjection;
    float4 u_RangeFlags;    // x=startDist, y=maxDist, z=glDepthConvention(1=GL,0=VK), w=volumetricActive(1/0)
    float4 u_AerialColor;   // rgb=horizonAerialTint, w=aerialPerspectiveStrength(0..1)
};

[[vk::binding(1, 0)]] Sampler2D u_DepthTexture;
[[vk::binding(2, 0)]] Sampler3D u_IntegratedFroxels;

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

[shader("fragment")]
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    if (u_RangeFlags.w < 0.5f)
        return float4(0.0f, 0.0f, 0.0f, 1.0f);

    const float2 uv = input.v_TexCoord;
    const float depth = u_DepthTexture.Sample(uv).r;
    const float startDist = max(u_RangeFlags.x, 0.1f);
    const float maxDist = max(u_RangeFlags.y, startDist + 1.0f);

    float linearDist = maxDist;
    float rayDist = maxDist;
    if (depth < 0.99998f)
    {
        const float ndcZ = (u_RangeFlags.z > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
        const float4 vp = mul(u_InvProjection, float4(uv * 2.0f - 1.0f, ndcZ, 1.0f));
        const float3 viewPos = vp.xyz / max(abs(vp.w), 1e-5f);
        linearDist = max(-viewPos.z, 0.05f);
        rayDist = max(length(viewPos), linearDist);
    }

    if (linearDist <= startDist)
        return float4(0.0f, 0.0f, 0.0f, 1.0f);

    const float sliceW = saturate(log(min(linearDist, maxDist) / startDist) / max(log(maxDist / startDist), 1e-4f));
    float4 vol = u_IntegratedFroxels.SampleLevel(float3(uv, sliceW), 0.0f);
    vol.rgb = max(vol.rgb, float3(0.0f, 0.0f, 0.0f));
    vol.a = saturate(vol.a);

    // Smooth near-plane entry across the first froxel slice to eliminate hard start-distance popping
    const float firstSliceDepth = startDist * pow(maxDist / startDist, 1.0f / 64.0f);
    const float nearFade = smoothstep(startDist, max(firstSliceDepth, startDist + 1e-3f), linearDist);
    vol.rgb *= nearFade;
    vol.a = lerp(1.0f, vol.a, nearFade);

    // Seamless Rayleigh + Mie dual-exponential Aerial Perspective bridging the Froxel far boundary
    const float aerialStrength = saturate(u_AerialColor.w);
    if (depth < 0.99998f && aerialStrength > 0.001f)
    {
        const float aerialCap = max(startDist, min(25.0f, maxDist * 0.85f));
        const float aerialStart = clamp(maxDist * 0.25f, startDist, aerialCap);
        if (rayDist > aerialStart)
        {
            const float dMid = rayDist - aerialStart;
            const float dFar = max(rayDist - maxDist, 0.0f);
            const float froxelHandoff = smoothstep(aerialStart, max(maxDist, aerialStart + 1e-3f), rayDist);

            // Dual-exponential optical paths:
            //   Rayleigh (broad clear-air blue scattering, long mean free path)
            //   Mie      (lower-altitude forward aerosol haze, tighter extinction)
            const float rayleighPath = dMid * lerp(0.25f, 0.65f, froxelHandoff) + dFar * 0.85f;
            const float miePath = dMid * lerp(0.15f, 0.45f, froxelHandoff) + dFar * 1.15f;

            const float tauRayleigh = rayleighPath * 0.0011f * aerialStrength;
            const float tauMie = miePath * 0.0028f * aerialStrength;

            const float rayleighWeight = 1.0f - exp(-tauRayleigh);
            const float mieWeight = 1.0f - exp(-tauMie);
            const float aerialTrans = exp(-(tauRayleigh + tauMie));
            const float totalBlend = saturate(1.0f - aerialTrans);

            const float3 baseAerial = max(u_AerialColor.rgb, float3(0.0f, 0.0f, 0.0f));
            const float3 rayleighTint = baseAerial * float3(0.84f, 0.96f, 1.18f);
            const float3 mieTint = baseAerial * float3(1.08f, 1.02f, 0.92f);
            const float weightSum = max(rayleighWeight + mieWeight, 1e-5f);
            const float3 aerialInscatter = (rayleighTint * rayleighWeight + mieTint * mieWeight) / weightSum;

            // Radiative two-layer composition behind the near Froxel volumetric layer
            vol.rgb = vol.rgb + vol.a * aerialInscatter * totalBlend;
            vol.a = saturate(vol.a * aerialTrans);
        }
    }

    return vol;
}
