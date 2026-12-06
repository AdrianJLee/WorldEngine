// WorldEngine Bilateral Separable Screen-Space Subsurface Scattering (SSSSS)
// Decodes skin scatter radius from Albedo.a (> 0.5 for MaterialShadingModel::SubsurfaceSkin),
// preserves non-skin & sky pixels 100% untouched, and applies depth-bilateral RGB diffusion
// (red widest, green medium, blue narrowest) across horizontal and vertical 7-tap passes.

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
    float4 u_ProbePosAndFlags;
    float4 u_ProbeBoxExtents;
    float4 u_ProbeBoxAxisX;
    float4 u_ProbeBoxAxisY;
    float4 u_ProbeBoxAxisZ;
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
[[vk::binding(13, 0)]] Sampler2D u_VelocityTexture;
[[vk::binding(14, 0)]] Texture2DMS<float> u_MsaaDepth;

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

float ReconstructLinearDepth(float2 uv, float depth)
{
    const float ndcZ = (u_IndirectParams.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    const float4 clip = float4(uv * 2.0f - 1.0f, ndcZ, 1.0f);
    const float4 vp = mul(u_InvProjection, clip);
    return max(abs(vp.z / max(abs(vp.w), 1e-6f)), 1e-4f);
}

float SssssLuminance(float3 rgb)
{
    return dot(max(rgb, float3(0.0f, 0.0f, 0.0f)), float3(0.2126f, 0.7152f, 0.0722f));
}

float4 EvaluateBilateralSssss(float2 uv, bool isHorizontal)
{
    const float4 centerHdr = u_SourceColor.Sample(uv);
    const float4 centerAlbedo = u_AlbedoTexture.Sample(uv);
    if (centerAlbedo.a <= 0.5f)
        return centerHdr;

    const float scatterRadius = saturate((centerAlbedo.a - 0.5f) * 2.0f);
    if (scatterRadius <= 1e-4f)
        return centerHdr;

    const float centerRawDepth = u_DepthTexture.Sample(uv).r;
    if (centerRawDepth >= 0.99999f)
        return centerHdr;

    const float centerDepth = ReconstructLinearDepth(uv, centerRawDepth);
    const float invAspect = (u_ScreenParams.x > 0.0f && u_ScreenParams.y > 0.0f)
        ? (u_ScreenParams.y * u_ScreenParams.z)
        : 1.0f;
    const float worldRadius = 0.018f * scatterRadius;
    const float projX = abs(u_Projection[0][0]);
    const float projY = abs(u_Projection[1][1]);
    const bool isOrtho = abs(u_Projection[3][3]) >= 0.5f;
    float uvPerMeter = 0.0f;
    if (projX > 1e-4f && projY > 1e-4f)
    {
        const float focal = isHorizontal ? projX : projY;
        uvPerMeter = isOrtho ? (0.5f * focal) : (0.5f * focal / max(centerDepth, 0.05f));
    }
    else
    {
        uvPerMeter = (isHorizontal ? invAspect : 1.0f) / max(centerDepth, 0.15f);
    }
    const float maxStepUv = isHorizontal ? (0.06f * invAspect) : 0.06f;
    const float stepUv = min(worldRadius * uvPerMeter, maxStepUv);
    const float effectiveWorldRadius = (uvPerMeter > 1e-6f) ? (stepUv / uvPerMeter) : worldRadius;
    const float2 dirStep = isHorizontal
        ? float2(stepUv, 0.0f)
        : float2(0.0f, stepUv);

    const float3 sigma = float3(0.018f, 0.010f, 0.005f) * max(scatterRadius, 1e-4f);
    const float3 centerRgb = max(centerHdr.rgb, float3(0.0f, 0.0f, 0.0f));
    const float centerLuma = SssssLuminance(centerRgb);
    const float centerLogL = log2(1.0f + centerLuma);
    float3 accum = centerRgb;
    float3 sumW = float3(1.0f, 1.0f, 1.0f);

    [unroll] for (int tapIndex = -3; tapIndex <= 3; ++tapIndex)
    {
        if (tapIndex == 0)
            continue;

        const float tapFrac = float(tapIndex) / 3.0f;
        const float2 sampleUv = uv + dirStep * tapFrac;
        if (sampleUv.x < 0.0f || sampleUv.x > 1.0f || sampleUv.y < 0.0f || sampleUv.y > 1.0f)
            continue;

        const float4 sampleAlbedo = u_AlbedoTexture.Sample(sampleUv);
        if (sampleAlbedo.a <= 0.5f)
            continue;

        const float sampleRawDepth = u_DepthTexture.Sample(sampleUv).r;
        if (sampleRawDepth >= 0.99999f)
            continue;

        const float sampleDepth = ReconstructLinearDepth(sampleUv, sampleRawDepth);
        const float depthWeight = exp(-abs(sampleDepth - centerDepth) * 45.0f);

        const float tapWorld = abs(tapFrac) * effectiveWorldRadius;
        const float3 u = float3(tapWorld, tapWorld, tapWorld) / sigma;
        const float3 spatialW = exp(-0.5f * u * u);

        const float3 sampleHdr = max(u_SourceColor.Sample(sampleUv).rgb, float3(0.0f, 0.0f, 0.0f));
        const float sampleLuma = SssssLuminance(sampleHdr);
        const float sampleLogL = log2(1.0f + sampleLuma);
        const float lumaDiff = abs(sampleLogL - centerLogL);
        const float lumaWeight = exp(-lumaDiff * lumaDiff * 0.85f);
        const float specularExcess = max(sampleLuma - max(centerLuma * 1.75f, 1.5f), 0.0f);
        const float highlightGuard = 1.0f / (1.0f + specularExcess * specularExcess * 2.0f);

        const float3 weight = spatialW * depthWeight * lumaWeight * highlightGuard;
        accum += sampleHdr * weight;
        sumW += weight;
    }

    const float3 outRgb = accum / max(sumW, float3(1e-5f, 1e-5f, 1e-5f));
    return float4(max(outRgb, float3(0.0f, 0.0f, 0.0f)), centerHdr.a);
}

[shader("fragment")]
float PSDepthResolve(VS_OUTPUT input) : SV_Depth
{
    uint width = 0u;
    uint height = 0u;
    uint samples = 1u;
    u_MsaaDepth.GetDimensions(width, height, samples);
    const int maxX = max(int(width) - 1, 0);
    const int maxY = max(int(height) - 1, 0);
    const int2 coord = clamp(int2(input.v_TexCoord * float2(float(width), float(height))), int2(0, 0), int2(maxX, maxY));
    const uint sampleCount = max(samples, 1u);
    float resolvedDepth = 1.0f;
    for (uint sampleIdx = 0u; sampleIdx < sampleCount; ++sampleIdx)
    {
        resolvedDepth = min(resolvedDepth, u_MsaaDepth.Load(coord, int(sampleIdx)));
    }
    return resolvedDepth;
}

[shader("fragment")]
float4 PSSssssHorizontal(VS_OUTPUT input) : SV_Target0
{
    return EvaluateBilateralSssss(input.v_TexCoord, true);
}

[shader("fragment")]
float4 PSSssssVertical(VS_OUTPUT input) : SV_Target0
{
    return EvaluateBilateralSssss(input.v_TexCoord, false);
}
