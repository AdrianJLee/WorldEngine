// WorldEngine Screen-Space Ground-Truth Ambient Occlusion (GTAO) & Contact Shadows Shader
// Implements Jimenez et al. (2016) analytical horizon-based hemisphere integration
// with interleaved gradient noise rotation, thickness heuristic, and sun contact shadow raymarching.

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
    float4 u_ScreenParams;   // x=W, y=H, z=1/W, w=1/H
    float4 u_AoParams;       // x=aoIntensity, y=aoRadius, z=contactLen, w=contactIntensity
    float4 u_BloomParams;    // x=bloomIntensity, y=bloomThreshold, z=bloomKnee, w=mipFilterRadius
    float4 u_GradingParams;  // x=exposureEV, y=saturation, z=contrast, w=temperature
    float4 u_LensParams;     // x=tint, y=vignette, z=chromaticAberration, w=flashWhite
    float4 u_SunDirView;     // xyz=view-space dir TO primary sun, w=hasDirectionalSun
    float4 u_IndirectParams; // x=ssgiIntensity, y=ssrIntensity, z=frameIndex, w=glDepthConvention(1=GL,0=VK)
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

static const float kPi = 3.14159265f;
static const float kHalfPi = 1.57079633f;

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

float3 ReconstructViewPos(float2 uv, float depth)
{
    float ndcZ = (u_IndirectParams.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    float4 clip = float4(uv * 2.0f - 1.0f, ndcZ, 1.0f);
    float4 vp = mul(u_InvProjection, clip);
    return vp.xyz / max(abs(vp.w), 1e-6f);
}

float InterleavedGradientNoise(float2 pixelCoord)
{
    return frac(52.9829189f * frac(dot(pixelCoord, float2(0.06711056f, 0.00583715f))));
}

float IntegrateHorizonArc(float h1, float h2, float nAngle)
{
    float cosN = cos(nAngle);
    float sinN = sin(nAngle);
    float arc1 = -cos(2.0f * h1 - nAngle) + cosN + 2.0f * h1 * sinN;
    float arc2 = -cos(2.0f * h2 - nAngle) + cosN + 2.0f * h2 * sinN;
    return 0.25f * (arc1 + arc2);
}

[shader("fragment")]
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    // Quantize on the compact grid first. At even sizes the interpolated
    // full-res coordinate lies on an integer boundary, so flooring it directly
    // can disagree with the denoiser by a texel on either side of a silhouette.
    const bool compact = (u_ModeFlags.z & 256u) != 0u;
    const float2 cell = floor(input.v_TexCoord * ceil(u_ScreenParams.xy * 0.5f));
    const float2 uv = compact ? (2.0f * cell + 0.5f) * u_ScreenParams.zw : input.v_TexCoord;
    const float4 gbuf = u_GBufferTexture.Sample(uv);
    const float depth = u_DepthTexture.Sample(uv).r;

    if (gbuf.w < -0.5f || depth >= 0.99999f || (u_ModeFlags.z & 1u) == 0u)
    {
        return float4(1.0f, 1.0f, 0.0f, 1.0f);
    }

    const float3 worldN = OctDecodeNormal(gbuf.xy);
    const float3 rawViewN = mul((float3x3)u_View, worldN);
    const float3 viewN = dot(rawViewN, rawViewN) > 1e-10f ? normalize(rawViewN) : float3(0.0f, 0.0f, 1.0f);
    const float3 viewPos = ReconstructViewPos(uv, depth);
    const float viewDepth = max(-viewPos.z, 0.05f);
    const float3 viewDir = normalize(-viewPos);

    const float2 pixelCoord = compact ? cell + 0.5f : uv * u_ScreenParams.xy;
    const float temporalPhase = ((u_ModeFlags.z & 128u) != 0u) ? frac(fmod(u_IndirectParams.z, 64.0f) * 0.61803399f) : 0.0f;
    const float noiseAngle = frac(InterleavedGradientNoise(pixelCoord) + temporalPhase);
    const float noiseStep = frac(InterleavedGradientNoise(pixelCoord + float2(17.3f, 31.7f)) + frac(temporalPhase * 1.61803399f));

    // 1. Ground-Truth Ambient Occlusion (GTAO)
    float visibility = 1.0f;
    float3 bentNormalView = viewN;
    if ((u_ModeFlags.z & 2u) != 0u && (u_AoParams.x > 0.001f || u_ModeFlags.w == 1u))
    {
        const float worldRadius = clamp(u_AoParams.y, 0.1f, 5.0f);
        const float projScaleY = abs(u_Projection[1][1]) * u_ScreenParams.y * 0.5f;
        const float screenRadiusPx = clamp((worldRadius * projScaleY) / viewDepth, 3.0f, 96.0f);

        const int sliceCount = (u_ModeFlags.y >= 3u) ? 4 : ((u_ModeFlags.y >= 2u) ? 3 : 2);
        const int stepsPerSide = (u_ModeFlags.y >= 2u) ? 4 : 3;
        const float invRadiusSq = 1.0f / max(worldRadius * worldRadius, 1e-4f);

        float visibilitySum = 0.0f;
        float3 bentSum = float3(0.0f, 0.0f, 0.0f);
        for (int slice = 0; slice < sliceCount; ++slice)
        {
            const float phi = (kPi / float(sliceCount)) * (float(slice) + noiseAngle);
            const float2 omega = float2(cos(phi), sin(phi));
            const float2 stepDirUV = omega * u_ScreenParams.zw;

            // Project normal onto the slice plane spanned by viewDir and slice direction
            const float3 sliceDirView = float3(omega.x, omega.y, 0.0f);
            const float3 orthoSliceDir = sliceDirView - dot(sliceDirView, viewDir) * viewDir;
            const float3 axisVec = normalize(cross(orthoSliceDir, viewDir));
            const float3 projN = viewN - axisVec * dot(viewN, axisVec);
            const float projNLen = max(length(projN), 1e-5f);
            const float signN = sign(dot(orthoSliceDir, projN));
            const float cosN = clamp(dot(projN, viewDir) / projNLen, -1.0f, 1.0f);
            const float nAngle = signN * acos(cosN);

            float lowH1 = cos(nAngle - kHalfPi);
            float lowH2 = cos(nAngle + kHalfPi);
            float maxCos1 = -1.0f;
            float maxCos2 = -1.0f;

            for (int stepIdx = 1; stepIdx <= stepsPerSide; ++stepIdx)
            {
                float fracDist = (float(stepIdx) - 0.5f + (noiseStep - 0.5f) * 0.65f) / float(stepsPerSide);
                fracDist = clamp(fracDist, 0.05f, 1.0f);
                // Quadratic radial distribution concentrates samples near fine contact crevices
                const float pixelDist = max(1.0f, fracDist * fracDist * screenRadiusPx);
                const float2 uvOffset = stepDirUV * pixelDist;

                // Positive direction (+omega)
                const float2 uvPos = uv + uvOffset;
                if (uvPos.x >= 0.0f && uvPos.x <= 1.0f && uvPos.y >= 0.0f && uvPos.y <= 1.0f)
                {
                    const float dPos = u_DepthTexture.Sample(uvPos).r;
                    if (dPos < 0.99999f)
                    {
                        const float3 samplePos = ReconstructViewPos(uvPos, dPos);
                        const float3 horizonVec = samplePos - viewPos;
                        const float distSq = dot(horizonVec, horizonVec);
                        if (distSq > 1e-6f)
                        {
                            const float invDist = rsqrt(distSq);
                            const float horizonCos = dot(horizonVec, viewDir) * invDist;
                            const float falloff = saturate(1.0f - distSq * invRadiusSq);
                            // Thickness attenuation avoids dark halos around thin foreground silhouettes
                            const float weightedCos = lerp(lowH2, horizonCos, falloff * falloff);
                            maxCos2 = max(maxCos2, weightedCos);
                        }
                    }
                }

                // Negative direction (-omega)
                const float2 uvNeg = uv - uvOffset;
                if (uvNeg.x >= 0.0f && uvNeg.x <= 1.0f && uvNeg.y >= 0.0f && uvNeg.y <= 1.0f)
                {
                    const float dNeg = u_DepthTexture.Sample(uvNeg).r;
                    if (dNeg < 0.99999f)
                    {
                        const float3 samplePos = ReconstructViewPos(uvNeg, dNeg);
                        const float3 horizonVec = samplePos - viewPos;
                        const float distSq = dot(horizonVec, horizonVec);
                        if (distSq > 1e-6f)
                        {
                            const float invDist = rsqrt(distSq);
                            const float horizonCos = dot(horizonVec, viewDir) * invDist;
                            const float falloff = saturate(1.0f - distSq * invRadiusSq);
                            const float weightedCos = lerp(lowH1, horizonCos, falloff * falloff);
                            maxCos1 = max(maxCos1, weightedCos);
                        }
                    }
                }
            }

            float h1 = -acos(clamp(maxCos1, -1.0f, 1.0f));
            float h2 =  acos(clamp(maxCos2, -1.0f, 1.0f));
            h1 = nAngle + max(h1 - nAngle, -kHalfPi);
            h2 = nAngle + min(h2 - nAngle,  kHalfPi);

            visibilitySum += projNLen * IntegrateHorizonArc(h1, h2, nAngle);
            const float bentAngle = 0.5f * (h1 + h2);
            const float3 orthoDirN = dot(orthoSliceDir, orthoSliceDir) > 1e-8f ? normalize(orthoSliceDir) : float3(1.0f, 0.0f, 0.0f);
            bentSum += projNLen * (orthoDirN * sin(bentAngle) + viewDir * cos(bentAngle));
        }

        visibility = saturate(visibilitySum / float(sliceCount));
        bentNormalView = dot(bentSum, bentSum) > 1e-6f ? normalize(bentSum) : viewN;
    }

    // 2. Screen-Space Contact Shadows (16-step adaptive depth-gradient grounding toward primary sun)
    float contactShadow = 1.0f;
    if ((u_ModeFlags.z & 4u) != 0u && u_SunDirView.w > 0.5f &&
        u_AoParams.z > 0.001f && (u_AoParams.w > 0.001f || u_ModeFlags.w == 2u))
    {
        const float3 sunDirV = normalize(u_SunDirView.xyz);
        const float ndotl = dot(viewN, sunDirV);
        if (ndotl > 0.02f)
        {
            const int kContactSteps = 16;
            const float rayLen = clamp(u_AoParams.z, 0.05f, 2.0f);
            const float stepLen = rayLen / float(kContactSteps);
            const float3 rayOrigin = viewPos + viewN * (0.010f + 0.0018f * viewDepth);
            const float ndotlFade = smoothstep(0.02f, 0.12f, ndotl);

            float occluded = 0.0f;
            for (int i = 1; i <= kContactSteps; ++i)
            {
                const float s = float(i) / float(kContactSteps);
                const float t = (float(i) - 0.5f + (noiseStep - 0.5f) * 0.5f) * stepLen;
                const float3 rayPos = rayOrigin + sunDirV * t;
                const float4 proj = mul(u_Projection, float4(rayPos, 1.0f));
                if (proj.w <= 1e-4f)
                    break;
                const float2 rayUV = (proj.xy / proj.w) * 0.5f + 0.5f;
                if (rayUV.x < 0.0f || rayUV.x > 1.0f || rayUV.y < 0.0f || rayUV.y > 1.0f)
                    break;

                const float sampleDepth = u_DepthTexture.Sample(rayUV).r;
                if (sampleDepth >= 0.99999f)
                    continue;

                const float3 samplePos = ReconstructViewPos(rayUV, sampleDepth);
                // Camera looks along -Z, so an occluder closer to camera has samplePos.z > rayPos.z
                const float depthDiff = samplePos.z - rayPos.z;
                const float stepThickness = (0.045f + 0.025f * viewDepth) * lerp(0.55f, 1.25f, s);
                const float minBias = (0.008f + 0.0015f * viewDepth) * lerp(0.75f, 1.35f, s);
                if (depthDiff > minBias && depthDiff < stepThickness)
                {
                    const float nearEnvelope = smoothstep(minBias, minBias + stepThickness * 0.22f, depthDiff);
                    const float farEnvelope = 1.0f - smoothstep(stepThickness * 0.65f, stepThickness, depthDiff);
                    const float contactEnvelope = nearEnvelope * farEnvelope;
                    const float fadeDist = 1.0f - s * 0.90f;
                    const float edgeFade = saturate(min(min(rayUV.x, 1.0f - rayUV.x), min(rayUV.y, 1.0f - rayUV.y)) * 12.0f);
                    occluded = max(occluded, contactEnvelope * fadeDist * edgeFade);
                    if (occluded > 0.95f)
                        break;
                }
            }
            contactShadow = 1.0f - occluded * ndotlFade;
        }
    }

    const float3 rawBentW = mul((float3x3)u_InvView, bentNormalView);
    const float3 worldBentN = dot(rawBentW, rawBentW) > 1e-8f ? normalize(rawBentW) : worldN;
    const float2 bentOct = OctEncodeNormal(worldBentN);
    return float4(visibility, contactShadow, bentOct.x, bentOct.y);
}
