// WorldEngine Edge-Preserving Cross-Bilateral Spatial Denoise for GTAO & Contact Shadows
// Removes high-frequency hemisphere sampling noise while preserving crisp silhouette and crease edges.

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

float2 OctEncodeNormal(float3 n)
{
    float3 v = dot(n, n) > 1e-10f ? normalize(n) : float3(0.0f, 1.0f, 0.0f);
    v /= max(abs(v.x) + abs(v.y) + abs(v.z), 1e-6f);
    if (v.z < 0.0f)
        v.xy = (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
    return v.xy;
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

[shader("fragment")]
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 centerGbuf = u_GBufferTexture.Sample(uv);
    const float centerDepth = u_DepthTexture.Sample(uv).r;
    if (centerGbuf.w < -0.5f || centerDepth >= 0.99999f)
    {
        return float4(1.0f, 1.0f, 0.0f, 1.0f);
    }

    const float3 centerN = OctDecodeNormal(centerGbuf.xy);
    const float centerZ = ReconstructLinearViewDepth(uv, centerDepth);
    const float depthSigma = max(0.04f, centerZ * 0.035f);
    const float2 texel = u_ScreenParams.zw;

    static const float kGauss[5] = { 0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f };

    float2 accum = float2(0.0f, 0.0f);
    float3 bentAccum = float3(0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;

    [unroll] for (int dy = -2; dy <= 2; ++dy)
    {
        [unroll] for (int dx = -2; dx <= 2; ++dx)
        {
            const float2 sampleUV = clamp(uv + float2(float(dx), float(dy)) * texel, float2(0.0f, 0.0f), float2(1.0f, 1.0f));
            const float4 sGbuf = u_GBufferTexture.Sample(sampleUV);
            if (sGbuf.w < -0.5f)
                continue;

            const float sDepth = u_DepthTexture.Sample(sampleUV).r;
            const float sZ = ReconstructLinearViewDepth(sampleUV, sDepth);
            const float3 sN = OctDecodeNormal(sGbuf.xy);

            const float spatialW = kGauss[dx + 2] * kGauss[dy + 2];
            const float depthW = exp(-abs(centerZ - sZ) / depthSigma);
            const float normalW = pow(saturate(dot(centerN, sN)), 8.0f);
            const float w = spatialW * depthW * normalW;

            const float4 aoS = u_AoTexture.Sample(sampleUV);
            accum += aoS.rg * w;
            bentAccum += OctDecodeNormal(aoS.ba) * w;
            weightSum += w;
        }
    }

    const float2 result = weightSum > 1e-5f ? (accum / weightSum) : u_AoTexture.Sample(uv).rg;
    const float3 bentOut = dot(bentAccum, bentAccum) > 1e-6f ? normalize(bentAccum) : centerN;
    const float2 bentOct = OctEncodeNormal(bentOut);
    return float4(saturate(result.x), saturate(result.y), bentOct.x, bentOct.y);
}
