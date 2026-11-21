// WorldEngine Edge-Preserving Indirect Lighting Denoisers (SSGI Cross-Bilateral Upsample + SSR Roughness Cone Filter)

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

[[vk::binding(0, 0)]] cbuffer PostLightingUniforms
{
    float4x4 u_InvProjection;
    float4x4 u_Projection;
    float4x4 u_View;
    float4x4 u_InvView;
    float4 u_ScreenParams;
    float4 u_AoParams;
    float4 u_BloomParams;
    float4 u_GradingParams;
    float4 u_LensParams;
    float4 u_SunDirView;
    float4 u_IndirectParams;
    uint4 u_ModeFlags;
        float4 u_ProbeTintIntensity;
    float4 u_ProbeSkyParams;
    float4x4 u_PrevViewProj;
    float4x4 u_UnjitteredViewProj;
    float4 u_TemporalParams;
    float4 u_ExposureTemporalCtrl;
    float4 u_ProbePosAndFlags;      // xyz=probeWorldPos, w=hasCapturedPmrem(1/0)
    float4 u_ProbeBoxExtents;       // xyz=probeHalfExtents, w=boxProjectionWeight
    float4 u_ProbeBoxAxisX;         // xyz=obbAxisX, w=probeSpatialBlendWeight
    float4 u_ProbeBoxAxisY;         // xyz=obbAxisY, w=skyIblScale
    float4 u_ProbeBoxAxisZ;         // xyz=obbAxisZ, w=0
};

[[vk::binding(1, 0)]] Sampler2D u_SourceColor;
[[vk::binding(2, 0)]] Sampler2D u_DepthTexture;
[[vk::binding(3, 0)]] Sampler2D u_GBufferTexture;
[[vk::binding(4, 0)]] Sampler2D u_AoTexture;
[[vk::binding(5, 0)]] Sampler2D u_BloomTexture;
[[vk::binding(6, 0)]] Sampler2D u_IndirectTexture;
[[vk::binding(7, 0)]] Sampler2D u_SsrTexture;
[[vk::binding(8, 0)]] Sampler2D u_AlbedoTexture;
[[vk::binding(9, 0)]] Sampler2D u_BrdfLutTexture;
[[vk::binding(10, 0)]] Sampler2D u_VolumetricTexture;
[[vk::binding(11, 0)]] Sampler2D u_AuxTexture0;
[[vk::binding(12, 0)]] Sampler2D u_AuxTexture1;

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

float3 OctDecodeNormal(float2 f)
{
    float3 n = float3(f.x, f.y, 1.0f - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0f) ? -t : t;
    n.y += (n.y >= 0.0f) ? -t : t;
    return normalize(n);
}

float ReconstructLinearViewDepth(float2 uv, float depth)
{
    float ndcZ = (u_IndirectParams.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    float4 clip = float4(uv * 2.0f - 1.0f, ndcZ, 1.0f);
    float4 vp = mul(u_InvProjection, clip);
    return abs(vp.z / max(abs(vp.w), 1e-6f));
}

// 1. SSGI Edge-Preserving Cross-Bilateral 7x7 Upsample & Spatial Denoise (silky smooth color bleeding)
[shader("fragment")]
float4 PSSsgiDenoise(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 centerGbuf = u_GBufferTexture.Sample(uv);
    const float centerDepth = u_DepthTexture.Sample(uv).r;
    if (centerGbuf.w < -0.5f || centerDepth >= 0.99999f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float3 centerN = OctDecodeNormal(centerGbuf.xy);
    const float centerZ = ReconstructLinearViewDepth(uv, centerDepth);
    const float depthSigma = max(0.10f, centerZ * 0.07f);
    const float2 stepUV = u_ScreenParams.zw * 2.0f;

    static const float kGauss7[7] = { 0.03f, 0.11f, 0.22f, 0.28f, 0.22f, 0.11f, 0.03f };

    float4 accum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;

    [unroll] for (int dy = -3; dy <= 3; ++dy)
    {
        [unroll] for (int dx = -3; dx <= 3; ++dx)
        {
            const float2 sUV = clamp(uv + float2(float(dx), float(dy)) * stepUV, float2(0.0f, 0.0f), float2(1.0f, 1.0f));
            const float4 sGbuf = u_GBufferTexture.Sample(sUV);
            if (sGbuf.w < -0.5f)
                continue;

            const float sZ = ReconstructLinearViewDepth(sUV, u_DepthTexture.Sample(sUV).r);
            const float3 sN = OctDecodeNormal(sGbuf.xy);

            const float spatialW = kGauss7[dx + 3] * kGauss7[dy + 3];
            const float depthW = exp(-abs(centerZ - sZ) / depthSigma);
            const float normalW = pow(saturate(dot(centerN, sN)), 5.0f);
            const float w = spatialW * depthW * normalW;

            accum += u_IndirectTexture.Sample(sUV) * w;
            weightSum += w;
        }
    }

    return weightSum > 1e-5f ? (accum / weightSum) : u_IndirectTexture.Sample(uv);
}

// 2. SSR Roughness-Adaptive 5x5 Cone Filter (mirror crisp at low roughness, glossy silky at mid roughness)
[shader("fragment")]
float4 PSSsrFilter(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 centerGbuf = u_GBufferTexture.Sample(uv);
    const float centerDepth = u_DepthTexture.Sample(uv).r;
    if (centerGbuf.w < -0.5f || centerDepth >= 0.99999f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float4 centerSsr = u_SsrTexture.Sample(uv);
    const float roughness = clamp(centerGbuf.z, 0.04f, 1.0f);
    const float metallic = saturate(centerGbuf.w);
    if (roughness > 0.60f && metallic < 0.15f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float filterRadiusPx = (roughness <= 0.08f) ? 0.60f : lerp(0.85f, 3.2f, saturate((roughness - 0.08f) / 0.45f));
    const float3 centerN = OctDecodeNormal(centerGbuf.xy);
    const float centerZ = ReconstructLinearViewDepth(uv, centerDepth);
    const float depthSigma = max(0.05f, centerZ * 0.04f);
    const float2 stepUV = u_ScreenParams.zw * filterRadiusPx;

    static const float kGauss5[5] = { 0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f };
    float3 colorAccum = float3(0.0f, 0.0f, 0.0f);
    float confAccum = 0.0f;
    float weightSum = 0.0f;
    float hitWeightSum = 0.0f;

    [unroll] for (int dy = -2; dy <= 2; ++dy)
    {
        [unroll] for (int dx = -2; dx <= 2; ++dx)
        {
            const float2 sUV = clamp(uv + float2(float(dx), float(dy)) * stepUV, float2(0.0f, 0.0f), float2(1.0f, 1.0f));
            const float4 sGbuf = u_GBufferTexture.Sample(sUV);
            if (sGbuf.w < -0.5f)
                continue;

            const float sZ = ReconstructLinearViewDepth(sUV, u_DepthTexture.Sample(sUV).r);
            const float3 sN = OctDecodeNormal(sGbuf.xy);
            const float spatialW = kGauss5[dx + 2] * kGauss5[dy + 2];
            const float depthW = exp(-abs(centerZ - sZ) / depthSigma);
            const float normalW = pow(saturate(dot(centerN, sN)), 10.0f);
            const float w = spatialW * depthW * normalW;

            const float4 sSsr = u_SsrTexture.Sample(sUV);
            confAccum += sSsr.a * w;
            weightSum += w;
            if (sSsr.a > 0.01f)
            {
                const float hw = w * sSsr.a;
                colorAccum += sSsr.rgb * hw;
                hitWeightSum += hw;
            }
        }
    }

    const float finalConf = weightSum > 1e-5f ? (confAccum / weightSum) : centerSsr.a;
    const float3 finalCol = hitWeightSum > 1e-5f ? (colorAccum / hitWeightSum) : centerSsr.rgb;
    return float4(max(finalCol, float3(0.0f, 0.0f, 0.0f)), saturate(finalConf));
}
