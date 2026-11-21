// WorldEngine Physically-Based 5-Mip Dual-Kawase / 13-Tap Jimenez HDR Bloom Suite
// Supports Karis Average anti-firefly prefilter downsample, 13-tap box-tent downsample,
// and 9-tap tent upsample (designed for hardware additive blending).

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
    float4 u_ScreenParams;   // x=srcW, y=srcH, z=1/srcW, w=1/srcH
    float4 u_AoParams;
    float4 u_BloomParams;    // x=intensity, y=threshold, z=knee, w=tentRadius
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

struct VS_INPUT
{
    [[vk::location(0)]] float2 a_Position : POSITION;
    [[vk::location(1)]] float2 a_TexCoord : TEXCOORD0;
};

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

float3 SanitizeHdr(float3 c)
{
    // Guard against NaN/Inf and extreme single-pixel specular spikes
    float3 clamped = clamp(c, float3(0.0f, 0.0f, 0.0f), float3(64.0f, 64.0f, 64.0f));
    return clamped;
}

float KarisWeight(float3 c)
{
    float luma = dot(max(c, float3(0.0f, 0.0f, 0.0f)), float3(0.2126f, 0.7152f, 0.0722f));
    return 1.0f / (1.0f + luma);
}

float3 ApplySoftKneeThreshold(float3 color, float threshold, float knee)
{
    float3 safe = SanitizeHdr(color);
    float brightness = max(safe.r, max(safe.g, safe.b));
    float safeKnee = max(threshold * saturate(knee), 1e-4f);
    float soft = clamp(brightness - threshold + safeKnee, 0.0f, 2.0f * safeKnee);
    soft = (soft * soft) / (4.0f * safeKnee + 1e-5f);
    float contribution = max(soft, brightness - threshold) / max(brightness, 1e-5f);
    return safe * max(contribution, 0.0f);
}

[shader("fragment")]
float4 PSPrefilterDownsample(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 t = u_ScreenParams.zw;
    const float thresh = max(u_BloomParams.y, 0.0f);
    const float knee = saturate(u_BloomParams.z);

    float3 a = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2(-2.0f,  2.0f) * t).rgb, thresh, knee);
    float3 b = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2( 0.0f,  2.0f) * t).rgb, thresh, knee);
    float3 c = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2( 2.0f,  2.0f) * t).rgb, thresh, knee);

    float3 d = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2(-2.0f,  0.0f) * t).rgb, thresh, knee);
    float3 e = ApplySoftKneeThreshold(u_SourceColor.Sample(uv).rgb, thresh, knee);
    float3 f = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2( 2.0f,  0.0f) * t).rgb, thresh, knee);

    float3 g = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2(-2.0f, -2.0f) * t).rgb, thresh, knee);
    float3 h = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2( 0.0f, -2.0f) * t).rgb, thresh, knee);
    float3 i = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2( 2.0f, -2.0f) * t).rgb, thresh, knee);

    float3 j = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2(-1.0f,  1.0f) * t).rgb, thresh, knee);
    float3 k = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2( 1.0f,  1.0f) * t).rgb, thresh, knee);
    float3 l = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2(-1.0f, -1.0f) * t).rgb, thresh, knee);
    float3 m = ApplySoftKneeThreshold(u_SourceColor.Sample(uv + float2( 1.0f, -1.0f) * t).rgb, thresh, knee);

    // 5 overlapping 2x2 groups weighted by Karis Average to suppress specular fireflies
    float3 g0 = (a + b + d + e) * 0.25f;
    float3 g1 = (b + c + e + f) * 0.25f;
    float3 g2 = (d + e + g + h) * 0.25f;
    float3 g3 = (e + f + h + i) * 0.25f;
    float3 g4 = (j + k + l + m) * 0.25f;

    float w0 = KarisWeight(g0) * 0.125f;
    float w1 = KarisWeight(g1) * 0.125f;
    float w2 = KarisWeight(g2) * 0.125f;
    float w3 = KarisWeight(g3) * 0.125f;
    float w4 = KarisWeight(g4) * 0.500f;
    float wSum = max(w0 + w1 + w2 + w3 + w4, 1e-5f);

    float3 filtered = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / wSum;
    return float4(max(filtered, float3(0.0f, 0.0f, 0.0f)), 1.0f);
}

[shader("fragment")]
float4 PSDownsample(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 t = u_ScreenParams.zw;

    float3 a = u_SourceColor.Sample(uv + float2(-2.0f,  2.0f) * t).rgb;
    float3 b = u_SourceColor.Sample(uv + float2( 0.0f,  2.0f) * t).rgb;
    float3 c = u_SourceColor.Sample(uv + float2( 2.0f,  2.0f) * t).rgb;

    float3 d = u_SourceColor.Sample(uv + float2(-2.0f,  0.0f) * t).rgb;
    float3 e = u_SourceColor.Sample(uv).rgb;
    float3 f = u_SourceColor.Sample(uv + float2( 2.0f,  0.0f) * t).rgb;

    float3 g = u_SourceColor.Sample(uv + float2(-2.0f, -2.0f) * t).rgb;
    float3 h = u_SourceColor.Sample(uv + float2( 0.0f, -2.0f) * t).rgb;
    float3 i = u_SourceColor.Sample(uv + float2( 2.0f, -2.0f) * t).rgb;

    float3 j = u_SourceColor.Sample(uv + float2(-1.0f,  1.0f) * t).rgb;
    float3 k = u_SourceColor.Sample(uv + float2( 1.0f,  1.0f) * t).rgb;
    float3 l = u_SourceColor.Sample(uv + float2(-1.0f, -1.0f) * t).rgb;
    float3 m = u_SourceColor.Sample(uv + float2( 1.0f, -1.0f) * t).rgb;

    float3 res = e * 0.125f;
    res += (a + c + g + i) * 0.03125f;
    res += (b + d + f + h) * 0.0625f;
    res += (j + k + l + m) * 0.125f;

    return float4(max(res, float3(0.0f, 0.0f, 0.0f)), 1.0f);
}

[shader("fragment")]
float4 PSUpsample(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 r = u_ScreenParams.zw * max(u_BloomParams.w, 0.5f);

    float3 a = u_SourceColor.Sample(uv + float2(-r.x,  r.y)).rgb;
    float3 b = u_SourceColor.Sample(uv + float2( 0.0f, r.y)).rgb;
    float3 c = u_SourceColor.Sample(uv + float2( r.x,  r.y)).rgb;

    float3 d = u_SourceColor.Sample(uv + float2(-r.x,  0.0f)).rgb;
    float3 e = u_SourceColor.Sample(uv).rgb;
    float3 f = u_SourceColor.Sample(uv + float2( r.x,  0.0f)).rgb;

    float3 g = u_SourceColor.Sample(uv + float2(-r.x, -r.y)).rgb;
    float3 h = u_SourceColor.Sample(uv + float2( 0.0f,-r.y)).rgb;
    float3 i = u_SourceColor.Sample(uv + float2( r.x, -r.y)).rgb;

    float3 tent = e * 4.0f + (b + d + f + h) * 2.0f + (a + c + g + i);
    tent *= (1.0f / 16.0f);
    return float4(max(tent, float3(0.0f, 0.0f, 0.0f)), 1.0f);
}
