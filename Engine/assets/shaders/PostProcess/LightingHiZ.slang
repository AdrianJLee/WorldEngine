// WorldEngine Hierarchical Depth (Hi-Z) Min/Max Pyramid Builder
// Generates R32G32_SFLOAT (minDepth, maxDepth) mip chain for accelerated SSR/SSGI tracing
// and depth visualization, compatible with both OpenGL [-1,1] and Vulkan [0,1] conventions.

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

// Level 0: Full-Res Depth -> Half-Res (minDepth, maxDepth)
[shader("fragment")]
float4 PSHiZInit(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 halfTexel = u_ScreenParams.zw * 0.5f;
    const float d0 = u_DepthTexture.Sample(clamp(uv + float2(-halfTexel.x, -halfTexel.y), 0.0f, 1.0f)).r;
    const float d1 = u_DepthTexture.Sample(clamp(uv + float2( halfTexel.x, -halfTexel.y), 0.0f, 1.0f)).r;
    const float d2 = u_DepthTexture.Sample(clamp(uv + float2(-halfTexel.x,  halfTexel.y), 0.0f, 1.0f)).r;
    const float d3 = u_DepthTexture.Sample(clamp(uv + float2( halfTexel.x,  halfTexel.y), 0.0f, 1.0f)).r;

    const float minD = min(min(d0, d1), min(d2, d3));
    const float maxD = max(max(d0, d1), max(d2, d3));
    return float4(minD, maxD, 0.0f, 1.0f);
}

// Level N: Previous Hi-Z Level -> Next 2x2 Reduced (minDepth, maxDepth)
[shader("fragment")]
float4 PSHiZDownsample(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 halfTexel = u_ScreenParams.zw * 0.5f;
    const float2 h0 = u_SourceColor.Sample(clamp(uv + float2(-halfTexel.x, -halfTexel.y), 0.0f, 1.0f)).rg;
    const float2 h1 = u_SourceColor.Sample(clamp(uv + float2( halfTexel.x, -halfTexel.y), 0.0f, 1.0f)).rg;
    const float2 h2 = u_SourceColor.Sample(clamp(uv + float2(-halfTexel.x,  halfTexel.y), 0.0f, 1.0f)).rg;
    const float2 h3 = u_SourceColor.Sample(clamp(uv + float2( halfTexel.x,  halfTexel.y), 0.0f, 1.0f)).rg;

    const float minD = min(min(h0.x, h1.x), min(h2.x, h3.x));
    const float maxD = max(max(h0.y, h1.y), max(h2.y, h3.y));
    return float4(minD, maxD, 0.0f, 1.0f);
}