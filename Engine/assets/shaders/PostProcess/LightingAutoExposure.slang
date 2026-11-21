// WorldEngine GPU Multi-Pass Log-Luminance Auto-Exposure & Physical Eye Adaptation Shader
// Entry points:
//   - PSLumaDownsample : Linear HDR -> 64x36 center-weighted log2 luminance
//   - PSLumaReduce     : 64x36 -> 8x4 average log2 luminance
//   - PSLumaAdapt      : 8x4 + previous 1x1 history -> 1x1 (adaptedLogLuma, exposureMultiplier)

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
[[vk::binding(11, 0)]] Sampler2D u_AuxTexture0;   // Previous 1x1 adapted exposure
[[vk::binding(12, 0)]] Sampler2D u_AuxTexture1;

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

// Pass 1: Full-Res HDR -> 64x36 center-weighted log2 luminance
[shader("fragment")]
float4 PSLumaDownsample(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 cellStep = float2(1.0f / 64.0f, 1.0f / 36.0f);

    float logSum = 0.0f;
    float weightSum = 0.0f;
    [unroll] for (int dy = 0; dy < 4; ++dy)
    {
        [unroll] for (int dx = 0; dx < 4; ++dx)
        {
            const float2 offset = (float2(float(dx) + 0.5f, float(dy) + 0.5f) * 0.25f - 0.5f) * cellStep;
            const float2 sUV = clamp(uv + offset, 0.001f, 0.999f);
            const float3 hdr = max(u_SourceColor.Sample(sUV).rgb, float3(0.0f, 0.0f, 0.0f));
            const float luma = clamp(dot(hdr, float3(0.2126f, 0.7152f, 0.0722f)), 0.004f, 64.0f);

            // Center-weighted photographic metering kernel prevents sky corners from crushing interior detail
            const float2 centered = sUV * 2.0f - 1.0f;
            const float r2 = dot(centered, centered);
            const float meterW = lerp(1.0f, 0.28f, saturate(r2 * 0.55f));

            logSum += log2(luma) * meterW;
            weightSum += meterW;
        }
    }

    return float4(logSum / max(weightSum, 1e-5f), weightSum, 0.0f, 1.0f);
}

// Pass 2: 64x36 -> 8x4 weighted average log2 luminance
[shader("fragment")]
float4 PSLumaReduce(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 cellStep = float2(1.0f / 8.0f, 1.0f / 4.0f);

    float logSum = 0.0f;
    float weightSum = 0.0f;
    [unroll] for (int dy = 0; dy < 4; ++dy)
    {
        [unroll] for (int dx = 0; dx < 4; ++dx)
        {
            const float2 offset = (float2(float(dx) + 0.5f, float(dy) + 0.5f) * 0.25f - 0.5f) * cellStep;
            const float2 sUV = clamp(uv + offset, 0.001f, 0.999f);
            const float2 s = u_SourceColor.Sample(sUV).rg;
            const float w = max(s.y, 1e-4f);
            logSum += s.x * w;
            weightSum += w;
        }
    }

    return float4(logSum / max(weightSum, 1e-5f), weightSum, 0.0f, 1.0f);
}

// Pass 3: 8x4 -> 1x1 Temporal Eye Adaptation (stores adaptedLogLuma in R, exposureMultiplier in G)
[shader("fragment")]
float4 PSLumaAdapt(VS_OUTPUT input) : SV_Target0
{
    float logSum = 0.0f;
    float weightSum = 0.0f;
    [unroll] for (int y = 0; y < 4; ++y)
    {
        [unroll] for (int x = 0; x < 8; ++x)
        {
            const float2 sUV = float2((float(x) + 0.5f) / 8.0f, (float(y) + 0.5f) / 4.0f);
            const float2 s = u_SourceColor.Sample(sUV).rg;
            const float w = max(s.y, 1e-4f);
            logSum += s.x * w;
            weightSum += w;
        }
    }

    const float targetLogLuma = clamp(logSum / max(weightSum, 1e-5f), -8.0f, 6.0f);
    const float speed = clamp(u_ExposureTemporalCtrl.x, 0.0f, 10.0f);
    const float dt = clamp(u_ExposureTemporalCtrl.y, 0.001f, 0.25f);

    float adaptedLogLuma = targetLogLuma;
    if (u_ExposureTemporalCtrl.w > 0.5f && speed > 0.001f)
    {
        const float prevLogLuma = u_AuxTexture0.Sample(float2(0.5f, 0.5f)).r;
        // Asymmetric human eye adaptation: brighter transitions adapt faster than dark transitions
        const float rate = (targetLogLuma > prevLogLuma) ? (speed * 1.55f) : (speed * 0.72f);
        const float factor = 1.0f - exp(-dt * rate);
        adaptedLogLuma = prevLogLuma + (targetLogLuma - prevLogLuma) * saturate(factor);
    }

    const float adaptedLuma = max(exp2(adaptedLogLuma), 0.012f);
    const float keyValue = 0.18f;
    const float exposureMult = clamp(keyValue / adaptedLuma, exp2(-4.0f), exp2(4.0f));
    return float4(adaptedLogLuma, exposureMult, 0.0f, 1.0f);
}