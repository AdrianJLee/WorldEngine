// WorldEngine Real-Time Screen-Space Reflections (SSR) Shader
// Traces view-space reflected rays with GGX microfacet perturbation, adaptive exponential marching,
// 6-step binary intersection refinement, thickness rejection, and smooth screen-edge fallback fading.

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

static const float kTwoPi = 6.28318530f;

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

float3 ReconstructViewPos(float2 uv, float depth)
{
    float ndcZ = (u_IndirectParams.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    float4 clip = float4(uv * 2.0f - 1.0f, ndcZ, 1.0f);
    float4 vp = mul(u_InvProjection, clip);
    return vp.xyz / max(abs(vp.w), 1e-6f);
}

float InterleavedGradientNoise(float2 p)
{
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

float3 PerturbNormalGGX(float3 N, float roughness, float2 xi)
{
    if (roughness < 0.055f)
        return N;
    // Clamp GGX lobe slightly to suppress grazing self-intersection noise
    const float a = roughness * roughness * 0.22f;
    const float phi = kTwoPi * xi.x;
    const float cosTheta = sqrt(saturate((1.0f - xi.y) / max(1.0f + (a * a - 1.0f) * xi.y, 1e-5f)));
    const float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    float3 up = abs(N.z) < 0.999f ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    float3 T = normalize(cross(up, N));
    float3 B = cross(N, T);
    return normalize(T * (cos(phi) * sinTheta) + B * (sin(phi) * sinTheta) + N * cosTheta);
}

[shader("fragment")]
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 gbuf = u_GBufferTexture.Sample(uv);
    const float depth = u_DepthTexture.Sample(uv).r;

    if (gbuf.w < -0.5f || depth >= 0.99999f || (u_ModeFlags.z & 1u) == 0u)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    const float roughness = clamp(gbuf.z, 0.04f, 1.0f);
    const float metallic = saturate(gbuf.w);
    // Early-out for very matte non-metals to save GPU bandwidth
    if (roughness > 0.58f && metallic < 0.15f)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    const float3 worldN = OctDecodeNormal(gbuf.xy);
    const float3 rawViewN = mul((float3x3)u_View, worldN);
    const float3 viewN = dot(rawViewN, rawViewN) > 1e-10f ? normalize(rawViewN) : float3(0.0f, 0.0f, 1.0f);
    const float3 viewPos = ReconstructViewPos(uv, depth);
    const float viewDepth = max(-viewPos.z, 0.05f);
    const float3 viewDir = normalize(viewPos); // From camera to surface

    const float2 pixelCoord = uv * u_ScreenParams.xy;
    const float2 xi = float2(
        InterleavedGradientNoise(pixelCoord),
        InterleavedGradientNoise(pixelCoord + float2(29.1f, 53.7f)));

    const float3 microN = PerturbNormalGGX(viewN, roughness, xi);
    const float3 reflDir = normalize(reflect(viewDir, microN));

    // Skip rays pointing sharply behind camera plane where screen-space depth cannot exist
    if (reflDir.z > 0.85f)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    const int maxSteps = (u_ModeFlags.y >= 3u) ? 44 : ((u_ModeFlags.y >= 2u) ? 34 : 24);
    const float maxRayDist = 22.0f;
    const float3 rayOrigin = viewPos + viewN * (0.025f + 0.003f * viewDepth);

    float prevT = 0.02f;
    float hitT = -1.0f;
    float2 hitUV = float2(0.0f, 0.0f);
    bool foundHit = false;

    for (int i = 1; i <= maxSteps; ++i)
    {
        const float f = (float(i) - 0.35f + xi.x * 0.35f) / float(maxSteps);
        const float curT = 0.04f + f * f * maxRayDist;
        const float3 curPos = rayOrigin + reflDir * curT;
        if (curPos.z >= -0.05f)
            break;

        const float4 proj = mul(u_Projection, float4(curPos, 1.0f));
        if (proj.w <= 1e-4f)
            break;
        const float2 curUV = (proj.xy / proj.w) * 0.5f + 0.5f;
        if (curUV.x < 0.0f || curUV.x > 1.0f || curUV.y < 0.0f || curUV.y > 1.0f)
            break;

        const float sampleDepth = u_DepthTexture.Sample(curUV).r;
        if (sampleDepth >= 0.99999f)
        {
            prevT = curT;
            continue;
        }

        const float3 scenePos = ReconstructViewPos(curUV, sampleDepth);
        const float depthDiff = scenePos.z - curPos.z;
        const float stepLen = max(curT - prevT, 0.05f);
        const float thickness = max(0.18f, stepLen * 1.85f + 0.02f * abs(curPos.z));

        if (depthDiff > 0.008f && depthDiff < thickness)
        {
            // 6-step binary search refinement between prevT and curT for crisp mirror edges
            float lo = prevT;
            float hi = curT;
            float2 bestUV = curUV;
            for (int b = 0; b < 6; ++b)
            {
                const float mid = 0.5f * (lo + hi);
                const float3 midPos = rayOrigin + reflDir * mid;
                const float4 midProj = mul(u_Projection, float4(midPos, 1.0f));
                const float2 midUV = (midProj.xy / max(midProj.w, 1e-5f)) * 0.5f + 0.5f;
                const float midDepth = u_DepthTexture.Sample(clamp(midUV, 0.0f, 1.0f)).r;
                const float3 midScene = ReconstructViewPos(clamp(midUV, 0.0f, 1.0f), midDepth);
                if (midScene.z - midPos.z > 0.004f)
                {
                    hi = mid;
                    bestUV = midUV;
                }
                else
                {
                    lo = mid;
                }
            }

            hitT = hi;
            hitUV = clamp(bestUV, 0.0f, 1.0f);
            foundHit = true;
            break;
        }

        prevT = curT;
    }

    if (!foundHit)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    const float4 hitGbuf = u_GBufferTexture.Sample(hitUV);
    const float3 hitColor = clamp(u_SourceColor.Sample(hitUV).rgb, float3(0.0f, 0.0f, 0.0f), float3(24.0f, 24.0f, 24.0f));

    // Smoothly fade near screen edges, max distance, and backward-facing grazing rays
    const float edgeDist = min(min(hitUV.x, 1.0f - hitUV.x), min(hitUV.y, 1.0f - hitUV.y));
    const float edgeFade = saturate(edgeDist * 10.0f);
    const float distFade = saturate(1.0f - (hitT / maxRayDist));
    const float facingFade = saturate(1.0f - max(reflDir.z, 0.0f) * 1.15f);
    const float roughFade = saturate(1.0f - smoothstep(0.32f, 0.62f, roughness));
    const float confidence = edgeFade * distFade * facingFade * roughFade * (hitGbuf.w < -0.5f ? 0.85f : 1.0f);

    return float4(hitColor, confidence);
}
