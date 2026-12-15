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

    if ((u_ModeFlags.z & 256u) != 0u)
    {
        // Raw visibility is stored at the origin of the full-sized texture.
        // Reconstruct at output resolution using the same depth and normal
        // samples that generated it. Reject incompatible foreground/background
        // taps, especially along thin fabric edges and freshly opened cuts.
        const float2 grid = ceil(u_ScreenParams.xy * 0.5f);
        // Each raw cell was traced at full-res pixel (2*x, 2*y). This
        // mapping stays exact for 1-pixel targets and odd viewport sizes.
        const float2 pixel = (uv * u_ScreenParams.xy - 0.5f) * 0.5f;
        const float2 base = floor(pixel + 0.5f);
        [unroll] for (int y = -1; y <= 1; ++y)
        {
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                const float2 cell = clamp(base + float2(float(x), float(y)), float2(0.0f), grid - 1.0f);
                const float2 surfaceUv = (2.0f * cell + 0.5f) * texel;
                const float4 neighbour = u_GBufferTexture.SampleLevel(surfaceUv, 0.0f);
                const float depth = u_DepthTexture.SampleLevel(surfaceUv, 0.0f).r;
                const float z = ReconstructLinearViewDepth(surfaceUv, depth);
                const float n = saturate(dot(centerN, OctDecodeNormal(neighbour.xy)));
                const float n2 = n * n;
                const float n4 = n2 * n2;
                // Quadratic B-spline weights avoid locking the stochastic
                // contact pattern to the half-resolution pixel lattice.
                const float2 delta = abs(pixel - base - float2(float(x), float(y)));
                const float2 tail = max(1.5f - delta, 0.0f);
                const float2 kernel = lerp(0.75f - delta * delta, 0.5f * tail * tail, step(0.5f, delta));
                const float spatial = kernel.x * kernel.y;
                const float valid = (neighbour.w >= -0.5f && depth < 0.99999f) ? 1.0f : 0.0f;
                const float w = spatial * n4 * n4 * exp(-abs(centerZ - z) / depthSigma) * valid;
                const float4 ao = u_AoTexture.SampleLevel((cell + 0.5f) * texel, 0.0f);
                accum += ao.rg * w;
                bentAccum += OctDecodeNormal(ao.ba) * w;
                weightSum += w;
            }
        }
        const float2 visibility = weightSum > 1e-5f ? saturate(accum / weightSum) : float2(1.0f);
        const float3 bent = dot(bentAccum, bentAccum) > 1e-6f ? normalize(bentAccum) : centerN;
        return float4(visibility, OctEncodeNormal(bent));
    }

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
