// WorldEngine O(1) Full-Res 3D Froxel Volumetric Fog & Physical Aerial Perspective Resolve Shader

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
    if (depth < 0.99998f)
    {
        const float ndcZ = (u_RangeFlags.z > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
        const float4 vp = mul(u_InvProjection, float4(uv * 2.0f - 1.0f, ndcZ, 1.0f));
        const float3 viewPos = vp.xyz / max(abs(vp.w), 1e-5f);
        linearDist = max(-viewPos.z, 0.05f);
    }

    if (linearDist <= startDist)
        return float4(0.0f, 0.0f, 0.0f, 1.0f);

    const float sliceW = saturate(log(min(linearDist, maxDist) / startDist) / max(log(maxDist / startDist), 1e-4f));
    float4 vol = u_IntegratedFroxels.SampleLevel(float3(uv, sliceW), 0.0f);
    vol.rgb = max(vol.rgb, float3(0.0f, 0.0f, 0.0f));
    vol.a = saturate(vol.a);

    if (depth < 0.99998f && u_AerialColor.w > 0.001f && linearDist > 25.0f)
    {
        const float aerialFactor = (1.0f - exp(-(linearDist - 25.0f) * 0.0018f)) * saturate(u_AerialColor.w);
        vol.rgb = vol.rgb + vol.a * max(u_AerialColor.rgb, float3(0.0f, 0.0f, 0.0f)) * aerialFactor;
        vol.a *= (1.0f - aerialFactor * 0.85f);
    }

    return vol;
}