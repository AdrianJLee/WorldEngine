// WorldEngine Real-Time Screen-Space Global Illumination (SSGI) Shader
// Marches cosine-weighted hemisphere rays through the live Linear HDR scene buffer & depth buffer
// to compute authentic real-time geometric diffuse color bleeding (e.g. red/green Cornell bounce).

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
    float4 u_IndirectParams; // x=ssgiIntensity, y=ssrIntensity, z=frameIndex, w=glDepthConvention
    uint4 u_ModeFlags;       // x=tonemapMode, y=qualityPreset, z=flags, w=debugView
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

static const float kPi = 3.14159265f;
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

void BuildTangentBasis(float3 N, out float3 T, out float3 B)
{
    float3 up = abs(N.z) < 0.999f ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    T = normalize(cross(up, N));
    B = cross(N, T);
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

    const float3 worldN = OctDecodeNormal(gbuf.xy);
    const float3 rawViewN = mul((float3x3)u_View, worldN);
    const float3 viewN = dot(rawViewN, rawViewN) > 1e-10f ? normalize(rawViewN) : float3(0.0f, 0.0f, 1.0f);
    const float3 viewPos = ReconstructViewPos(uv, depth);
    const float viewDepth = max(-viewPos.z, 0.05f);

    float3 T, B;
    BuildTangentBasis(viewN, T, B);

    const float2 pixelCoord = uv * u_ScreenParams.xy;
    const float baseAngle = InterleavedGradientNoise(pixelCoord) * kTwoPi;
    const float baseJitter = InterleavedGradientNoise(pixelCoord + float2(43.7f, 19.3f));

    const int rayCount = (u_ModeFlags.y >= 3u) ? 10 : ((u_ModeFlags.y >= 2u) ? 8 : ((u_ModeFlags.y == 1u) ? 6 : 4));
    const int kSteps = 12;
    const float maxTraceDist = 7.5f;
    const float3 rayOrigin = viewPos + viewN * (0.04f + 0.004f * viewDepth);

    float3 bounceSum = float3(0.0f, 0.0f, 0.0f);
    float hitCount = 0.0f;

    for (int r = 0; r < rayCount; ++r)
    {
        // Fibonacci cosine-weighted hemisphere sampling rotated by per-pixel IGN
        const float u1 = (float(r) + 0.5f) / float(rayCount);
        const float phi = baseAngle + float(r) * 2.39996323f;
        const float sinTheta = sqrt(saturate(u1));
        const float cosTheta = sqrt(saturate(1.0f - u1));
        const float3 localDir = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
        const float3 rayDir = normalize(T * localDir.x + B * localDir.y + viewN * localDir.z);

        // Exponentially spaced steps capture both close wall/floor bounce and room-scale color bleeding
        for (int s = 1; s <= kSteps; ++s)
        {
            const float f = (float(s) - 0.5f + (baseJitter - 0.5f) * 0.7f) / float(kSteps);
            const float dist = max(0.10f, f * f * maxTraceDist);
            const float3 samplePos = rayOrigin + rayDir * dist;
            if (samplePos.z >= -0.05f)
                break;

            const float4 proj = mul(u_Projection, float4(samplePos, 1.0f));
            if (proj.w <= 1e-4f)
                break;
            const float2 hitUV = (proj.xy / proj.w) * 0.5f + 0.5f;
            if (hitUV.x <= 0.002f || hitUV.x >= 0.998f || hitUV.y <= 0.002f || hitUV.y >= 0.998f)
                break;

            const float hitDepth = u_DepthTexture.Sample(hitUV).r;
            if (hitDepth >= 0.99999f)
                continue;

            const float3 scenePos = ReconstructViewPos(hitUV, hitDepth);
            const float depthDiff = scenePos.z - samplePos.z;
            const float thickness = 0.28f + dist * 0.22f;

            if (depthDiff > 0.025f && depthDiff < thickness)
            {
                const float4 hitGbuf = u_GBufferTexture.Sample(hitUV);
                if (hitGbuf.w < -0.5f)
                    break; // Do not double-count sky

                const float3 hitWorldN = OctDecodeNormal(hitGbuf.xy);
                const float3 hitViewN = normalize(mul((float3x3)u_View, hitWorldN));
                // Favor surfaces facing toward the receiver; softly attenuate grazing backfaces
                const float facing = saturate(dot(hitViewN, -rayDir) * 0.65f + 0.35f);

                const float3 hitHdr = clamp(u_SourceColor.Sample(hitUV).rgb, float3(0.0f, 0.0f, 0.0f), float3(10.0f, 10.0f, 10.0f));
                const float distAtten = 1.0f / (1.0f + dist * dist * 0.14f);
                const float edgeFade = saturate(min(min(hitUV.x, 1.0f - hitUV.x), min(hitUV.y, 1.0f - hitUV.y)) * 10.0f);

                bounceSum += hitHdr * (facing * distAtten * edgeFade);
                hitCount += edgeFade;
                break;
            }
        }
    }

    const float invRays = 1.0f / float(rayCount);
    // Cosine-weighted PDF = cosTheta / pi, so Monte Carlo estimator averages hit radiance directly
    const float3 irradiance = bounceSum * invRays * 1.95f;
    return float4(max(irradiance, float3(0.0f, 0.0f, 0.0f)), saturate(hitCount * invRays));
}
