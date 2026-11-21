// WorldEngine Real-Time Raymarched Volumetric Fog & Sun/Spot God Rays Shader
// Marches jittered view rays through height-exponential aerosol fog, sampling 4-cascade CSM shadows
// and local SpotLight shadow atlas tiles with Henyey-Greenstein anisotropic phase scattering
// and Beer-Lambert optical transmittance.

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

[[vk::binding(0, 0)]] cbuffer VolumetricFogUniforms
{
    float4x4 u_InvProjection;
    float4x4 u_InvView;
    float4x4 u_ShadowVPs[4];
    float4x4 u_LocalShadowVPs[4];
    float4 u_LocalShadowParams[4];
    float4 u_SunDirIntensity;       // xyz=worldDirToSun, w=sunIntensity
    float4 u_SunColorShaft;         // rgb=sunColor, w=sunShaftIntensity
    float4 u_FogScatterDensity;     // rgb=scatteringColor, w=baseDensity
    float4 u_FogAmbientFalloff;     // rgb=emissiveAmbient, w=heightFalloff
    float4 u_FogRangeParams;        // x=baseHeight, y=anisotropy, z=startDist, w=maxDist
    float4 u_FogQualityParams;      // x=extinctionScale, y=localLightScattering, z=raySteps, w=flags
    float4 u_CameraPosFrame;        // xyz=cameraWorldPos, w=glDepthConvention(1=GL,0=VK)
    float4 u_ScreenParams;          // xy=volSize, zw=1/volSize
    float4 u_SpotPosRange[2];       // xyz=spotPos, w=range
    float4 u_SpotDirOuter[2];       // xyz=spotDir, w=cosOuter
    float4 u_SpotColorInner[2];     // rgb=color*intensity, w=cosInner (negative if unused)
    float4 u_TemporalParams;
};

[[vk::binding(1, 0)]] Sampler2D u_DepthTexture;
[[vk::binding(2, 0)]] Sampler2D u_ShadowMap;
[[vk::binding(3, 0)]] Sampler2D u_LocalShadowAtlas;

static const float kPi = 3.14159265f;

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

float VolumetricIGN(float2 p)
{
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

float HenyeyGreenstein(float cosTheta, float g)
{
    const float gc = clamp(g, -0.85f, 0.94f);
    const float g2 = gc * gc;
    const float denom = max(1.0f + g2 - 2.0f * gc * cosTheta, 0.02f);
    return (1.0f - g2) / (4.0f * kPi * denom * sqrt(denom));
}

float SampleCsmVisibilityFast(float3 worldPos)
{
    const bool glDepth = (u_CameraPosFrame.w > 0.5f);
    [unroll] for (int c = 0; c < 4; ++c)
    {
        const float4 sp = mul(u_ShadowVPs[c], float4(worldPos, 1.0f));
        const float3 pr = sp.xyz / max(sp.w, 1e-5f);
        const float2 uv = pr.xy * 0.5f + 0.5f;
        const float d = glDepth ? (pr.z * 0.5f + 0.5f) : pr.z;
        if (uv.x >= 0.01f && uv.x <= 0.99f && uv.y >= 0.01f && uv.y <= 0.99f && d >= 0.0f && d <= 1.0f)
        {
            const float2 qOff = float2(float(c % 2) * 0.5f, float(c / 2) * 0.5f);
            const float sd = u_ShadowMap.Sample(qOff + uv * 0.5f).r;
            return (d - 0.0035f <= sd) ? 1.0f : 0.0f;
        }
    }
    return 1.0f;
}

float SampleSpotShadowFast(int slotIndex, float3 worldPos)
{
    if (slotIndex < 0 || slotIndex > 3) return 1.0f;
    const float4 params = u_LocalShadowParams[slotIndex];
    if (params.w < 0.5f) return 1.0f;
    const float4 sp = mul(u_LocalShadowVPs[slotIndex], float4(worldPos, 1.0f));
    if (sp.w <= 1e-5f) return 1.0f;
    const float3 pr = sp.xyz / sp.w;
    const float2 uv = pr.xy * 0.5f + 0.5f;
    const float d = (u_CameraPosFrame.w > 0.5f) ? (pr.z * 0.5f + 0.5f) : pr.z;
    if (uv.x <= 0.01f || uv.x >= 0.99f || uv.y <= 0.01f || uv.y >= 0.99f || d <= 0.0f || d >= 1.0f) return 1.0f;
    const float tileScale = (params.z > 0.05f) ? params.z : 0.25f; const float sd = u_LocalShadowAtlas.Sample(params.xy + uv * tileScale).r;
    return (d - 0.003f <= sd) ? 1.0f : 0.0f;
}

[shader("fragment")]
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    const uint flags = (uint)round(u_FogQualityParams.w);
    const float baseDensity = max(u_FogScatterDensity.w, 0.0f);
    if ((flags & 1u) == 0u || baseDensity <= 1e-5f)
    {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }

    const float2 uv = input.v_TexCoord;
    const float depth = u_DepthTexture.Sample(uv).r;
    const float ndcZ = (u_CameraPosFrame.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    const float4 clipEnd = float4(uv * 2.0f - 1.0f, min(ndcZ, 0.9999f), 1.0f);
    const float4 viewEnd = mul(u_InvProjection, clipEnd);
    const float3 viewPosEnd = viewEnd.xyz / max(abs(viewEnd.w), 1e-5f);
    const float4 worldEnd = mul(u_InvView, float4(viewPosEnd, 1.0f));

    const float3 camPos = u_CameraPosFrame.xyz;
    const float3 rayVec = worldEnd.xyz - camPos;
    const float sceneDist = (depth >= 0.99999f) ? u_FogRangeParams.w : length(rayVec);
    const float3 rayDir = (length(rayVec) > 1e-5f) ? normalize(rayVec) : float3(0.0f, 0.0f, -1.0f);

    const float startDist = max(u_FogRangeParams.z, 0.1f);
    const float maxDist = min(sceneDist, max(u_FogRangeParams.w, startDist + 1.0f));
    if (maxDist <= startDist + 0.05f)
    {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }

    const int steps = clamp((int)round(u_FogQualityParams.z), 12, 64);
    const float marchLen = maxDist - startDist;
    const float stepLen = marchLen / float(steps);
    const float volPhase = (u_TemporalParams.y > 0.5f) ? frac(fmod(u_TemporalParams.x, 64.0f) * 0.61803399f) : 0.0f;
    const float jitter = frac(VolumetricIGN(uv * u_ScreenParams.xy) + volPhase);

    const float3 toSun = dot(u_SunDirIntensity.xyz, u_SunDirIntensity.xyz) > 1e-6f
        ? normalize(u_SunDirIntensity.xyz) : float3(0.0f, 1.0f, 0.0f);
    const float sunPhase = HenyeyGreenstein(dot(rayDir, toSun), u_FogRangeParams.y);
    const float3 sunCol = max(u_SunColorShaft.rgb, float3(0.0f, 0.0f, 0.0f)) * max(u_SunDirIntensity.w, 0.0f);
    const float sunShaftMult = max(u_SunColorShaft.w, 0.0f);
    const float3 scatterTint = max(u_FogScatterDensity.rgb, float3(0.0f, 0.0f, 0.0f));
    const float3 ambientFog = max(u_FogAmbientFalloff.rgb, float3(0.0f, 0.0f, 0.0f));
    const float heightFalloff = max(u_FogAmbientFalloff.w, 0.0f);
    const float baseHeight = u_FogRangeParams.x;
    const float extinctionScale = max(u_FogQualityParams.x, 0.0f);
    const float localScatterMult = max(u_FogQualityParams.y, 0.0f);
    const bool useSunRays = (flags & 2u) != 0u;
    const bool useLocalShafts = (flags & 4u) != 0u;
    const bool useHeightFog = (flags & 8u) != 0u;

    float3 accumScatter = float3(0.0f, 0.0f, 0.0f);
    float transmittance = 1.0f;

    for (int i = 0; i < steps; ++i)
    {
        const float dist = startDist + (float(i) + jitter) * stepLen;
        const float3 samplePos = camPos + rayDir * dist;

        float localDensity = baseDensity;
        if (useHeightFog)
        {
            const float hAbove = max(samplePos.y - baseHeight, 0.0f);
            localDensity *= exp(-hAbove * heightFalloff);
        }

        if (localDensity > 1e-5f)
        {
            float3 stepLight = ambientFog;

            // Directional Sun Volumetric God Rays (carved by 4-Cascade CSM Shadow Map!)
            if (useSunRays && sunShaftMult > 0.001f)
            {
                const float sunVis = SampleCsmVisibilityFast(samplePos);
                stepLight += sunCol * (sunVis * sunPhase * sunShaftMult * 4.0f);
            }

            // Volumetric SpotLight Cones (carved by Local Shadow Atlas!)
            if (useLocalShafts && localScatterMult > 0.001f)
            {
                [unroll] for (int s = 0; s < 2; ++s)
                {
                    if (u_SpotColorInner[s].w < -0.5f)
                        continue;
                    const float3 toSpot = u_SpotPosRange[s].xyz - samplePos;
                    const float sDist = length(toSpot);
                    const float sRange = max(u_SpotPosRange[s].w, 0.1f);
                    if (sDist >= sRange || sDist < 0.05f)
                        continue;
                    const float3 L = toSpot / sDist;
                    const float3 sDir = normalize(u_SpotDirOuter[s].xyz);
                    const float cosA = dot(sDir, -L);
                    const float cone = saturate((cosA - u_SpotDirOuter[s].w) / max(u_SpotColorInner[s].w - u_SpotDirOuter[s].w, 1e-4f));
                    if (cone <= 1e-4f)
                        continue;
                    const float falloff = saturate(1.0f - sDist / sRange);
                    const float spotVis = SampleSpotShadowFast(s, samplePos);
                    const float spotPhase = HenyeyGreenstein(dot(rayDir, L), u_FogRangeParams.y * 0.65f);
                    stepLight += u_SpotColorInner[s].rgb * (cone * cone * falloff * falloff * spotVis * spotPhase * localScatterMult * 3.5f);
                }
            }

            const float sigmaS = localDensity;
            const float sigmaT = localDensity * extinctionScale;
            const float stepTrans = exp(-sigmaT * stepLen);
            const float3 stepInScatter = stepLight * scatterTint * sigmaS;
            // Energy-conserving analytical integration over the step segment
            const float3 integ = (sigmaT > 1e-5f)
                ? (stepInScatter * (1.0f - stepTrans) / sigmaT)
                : (stepInScatter * stepLen);

            accumScatter += transmittance * integ;
            transmittance *= stepTrans;
            if (transmittance < 0.02f)
                break;
        }
    }

    return float4(max(accumScatter, float3(0.0f, 0.0f, 0.0f)), saturate(transmittance));
}
