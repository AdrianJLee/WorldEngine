// WorldEngine True 3D Froxel Volumetric Fog Compute Shader (160 x 90 x 64)
// Entry points:
//   - CSInjectAndReproject : Height-exponential fog + CSM sun god rays + ALL dynamic Spot, Point,
//     and directional Area lights (with 16-tile unified shadows incl. 6-face PointLight shadows)
//     + decoupled voxel-center 3D temporal history reprojection with sub-voxel jitter supersampling.
//   - CSIntegrateSlices    : Front-to-back analytical Beer-Lambert optical integration along Z slices 0..63.

struct GpuLightEx
{
    float4 PositionType;
    float4 ColorIntensity;
    float4 DirectionRange;
    float4 Extra0;
    float4 Extra1;
};

[[vk::binding(0, 0)]] cbuffer FroxelVolumetricUniforms
{
    float4x4 u_InvProjection;
    float4x4 u_InvView;
    float4x4 u_PrevViewProj;
    float4x4 u_ShadowVPs[4];
    float4x4 u_LocalShadowVPs[16];
    float4 u_LocalShadowParams[16];
    float4 u_SunDirIntensity;
    float4 u_SunColorShaft;
    float4 u_FogScatterDensity;
    float4 u_FogAmbientFalloff;
    float4 u_FogRangeParams;
    float4 u_FogQualityParams;
    float4 u_CameraPosFrame;
    float4 u_TemporalParams;
};

[[vk::binding(1, 0)]] RWTexture3D<float4> u_OutVolume;
[[vk::binding(2, 0)]] Sampler3D u_PrevScatterVolume;
[[vk::binding(3, 0)]] Sampler2D u_ShadowMap;
[[vk::binding(4, 0)]] Sampler2D u_LocalShadowAtlas;
[[vk::binding(5, 0)]] StructuredBuffer<GpuLightEx> u_DynamicLights;

static const uint kFroxelX = 160u;
static const uint kFroxelY = 90u;
static const uint kFroxelZ = 64u;
static const float kPi = 3.14159265f;

float HenyeyGreenstein(float cosTheta, float g)
{
    const float gc = clamp(g, -0.85f, 0.94f);
    const float g2 = gc * gc;
    const float denom = max(1.0f + g2 - 2.0f * gc * cosTheta, 0.02f);
    return (1.0f - g2) / (4.0f * kPi * denom * sqrt(denom));
}

float FroxelSliceToDepth(float sliceFrac, float startDist, float maxDist)
{
    const float s = max(startDist, 0.1f);
    const float m = max(maxDist, s + 1.0f);
    return s * pow(m / s, saturate(sliceFrac));
}

float DepthToFroxelSlice(float dist, float startDist, float maxDist)
{
    const float s = max(startDist, 0.1f);
    const float m = max(maxDist, s + 1.0f);
    return saturate(log(max(dist, s) / s) / max(log(m / s), 1e-4f));
}

float FroxelIGN(uint3 tid, float temporalPhase)
{
    const float ignXY = frac(52.9829189f * frac(dot(float2(tid.xy), float2(0.06711056f, 0.00583715f))));
    return frac(ignXY + float(tid.z) * 0.38196601f + temporalPhase);
}

float SampleCsmVis(float3 worldPos)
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
            const float sd = u_ShadowMap.SampleLevel(qOff + uv * 0.5f, 0.0f).r;
            return (d - 0.0035f <= sd) ? 1.0f : 0.0f;
        }
    }
    return 1.0f;
}

float SampleLocalTileVis(int slotIndex, float3 worldPos)
{
    if (slotIndex < 0 || slotIndex > 15) return 1.0f;
    const float4 params = u_LocalShadowParams[slotIndex];
    if (params.w < 0.5f) return 1.0f;
    const float4 sp = mul(u_LocalShadowVPs[slotIndex], float4(worldPos, 1.0f));
    if (sp.w <= 1e-5f) return 1.0f;
    const float3 pr = sp.xyz / sp.w;
    const float2 uv = pr.xy * 0.5f + 0.5f;
    const float d = (u_CameraPosFrame.w > 0.5f) ? (pr.z * 0.5f + 0.5f) : pr.z;
    if (uv.x <= 0.01f || uv.x >= 0.99f || uv.y <= 0.01f || uv.y >= 0.99f || d <= 0.0f || d >= 1.0f) return 1.0f;
    const float tileScale = (params.z > 0.05f) ? params.z : 0.25f;
    const float sd = u_LocalShadowAtlas.SampleLevel(params.xy + uv * tileScale, 0.0f).r;
    return (d - 0.0032f <= sd) ? 1.0f : 0.0f;
}

float SamplePointShadowVis(int baseSlot, float3 lightPos, float3 worldPos)
{
    if (baseSlot < 0 || baseSlot > 10) return 1.0f;
    const float3 d = worldPos - lightPos;
    const float3 ad = abs(d);
    int face = 0;
    if (ad.x >= ad.y && ad.x >= ad.z)      face = (d.x >= 0.0f) ? 0 : 1;
    else if (ad.y >= ad.x && ad.y >= ad.z) face = (d.y >= 0.0f) ? 2 : 3;
    else                                   face = (d.z >= 0.0f) ? 4 : 5;
    return SampleLocalTileVis(baseSlot + face, worldPos);
}

[shader("compute")]
[numthreads(8, 8, 4)]
void CSInjectAndReproject(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= kFroxelX || tid.y >= kFroxelY || tid.z >= kFroxelZ)
        return;

    const uint flags = (uint)round(u_FogQualityParams.w);
    const float baseDensity = max(u_FogScatterDensity.w, 0.0f);
    if ((flags & 1u) == 0u || baseDensity <= 1e-5f)
    {
        u_OutVolume[tid] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float2 uv = (float2(tid.xy) + 0.5f) / float2(float(kFroxelX), float(kFroxelY));
    const float startDist = max(u_FogRangeParams.z, 0.1f);
    const float maxDist = max(u_FogRangeParams.w, startDist + 1.0f);

    const float4 clipFar = float4(uv * 2.0f - 1.0f, 1.0f, 1.0f);
    const float4 viewFar = mul(u_InvProjection, clipFar);
    const float3 viewRay = normalize(viewFar.xyz / max(abs(viewFar.w), 1e-5f));
    const float invNegRayZ = 1.0f / max(-viewRay.z, 0.15f);

    // Unjittered geometric voxel center for drift-free temporal reprojection
    const float sliceFracCenter = (float(tid.z) + 0.5f) / float(kFroxelZ);
    const float viewDistCenter = FroxelSliceToDepth(sliceFracCenter, startDist, maxDist);
    const float3 viewPosCenter = viewRay * (viewDistCenter * invNegRayZ);
    const float3 worldPosCenter = mul(u_InvView, float4(viewPosCenter, 1.0f)).xyz;

    // Sub-voxel temporally jittered sample position for volumetric shadow supersampling
    const float phase = frac(fmod(u_TemporalParams.x, 64.0f) * 0.61803399f);
    const float jitter = FroxelIGN(tid, phase);
    const float sliceFrac = (float(tid.z) + jitter) / float(kFroxelZ);
    const float viewDist = FroxelSliceToDepth(sliceFrac, startDist, maxDist);
    const float3 viewPos = viewRay * (viewDist * invNegRayZ);
    const float3 worldPos = mul(u_InvView, float4(viewPos, 1.0f)).xyz;

    const float3 camPos = u_CameraPosFrame.xyz;
    const float3 rayVec = worldPos - camPos;
    const float3 rayDir = dot(rayVec, rayVec) > 1e-10f ? normalize(rayVec) : float3(0.0f, 0.0f, -1.0f);

    float density = baseDensity;
    if ((flags & 8u) != 0u)
    {
        const float hAbove = max(worldPos.y - u_FogRangeParams.x, 0.0f);
        density *= exp(-hAbove * max(u_FogAmbientFalloff.w, 0.0f));
    }

    float3 scatterRadiance = float3(0.0f, 0.0f, 0.0f);
    if (density > 1e-5f)
    {
        float3 totalLight = max(u_FogAmbientFalloff.rgb, float3(0.0f, 0.0f, 0.0f));
        const float g = u_FogRangeParams.y;

        if ((flags & 2u) != 0u && u_SunDirIntensity.w > 0.001f && u_SunColorShaft.w > 0.001f)
        {
            const float3 toSun = normalize(u_SunDirIntensity.xyz);
            const float sunPhase = HenyeyGreenstein(dot(rayDir, toSun), g);
            const float sunVis = SampleCsmVis(worldPos);
            const float3 sunCol = max(u_SunColorShaft.rgb, float3(0.0f, 0.0f, 0.0f)) * u_SunDirIntensity.w;
            totalLight += sunCol * (sunVis * sunPhase * u_SunColorShaft.w * 2.2f);
        }

        const float localMult = max(u_FogQualityParams.y, 0.0f);
        const uint lightCount = min((uint)round(max(u_FogQualityParams.z, 0.0f)), 64u);
        if ((flags & 4u) != 0u && localMult > 0.001f && lightCount > 0u)
        {
            for (uint li = 0u; li < lightCount; ++li)
            {
                const GpuLightEx l = u_DynamicLights[li];
                const float lType = l.PositionType.w;
                if (lType > 0.5f && lType < 1.5f)
                    continue;

                const float3 toL = l.PositionType.xyz - worldPos;
                const float dist = length(toL);
                const float range = max(l.DirectionRange.w, 0.25f);
                const float panelRadius = (lType > 2.5f) ? max(max(l.Extra0.x, l.Extra0.y), 0.05f) : 0.0f;
                if (dist >= range + panelRadius)
                    continue;

                const float3 lDir = (dist > 1e-4f) ? (toL / dist) : float3(0.0f, 1.0f, 0.0f);
                float atten = 1.0f;
                float vis = 1.0f;

                if (lType > 2.5f)
                {
                    // Area Light (Rect/Disk/Tube): directional half-space culling and panel-sized near-field smoothing
                    const float3 areaFwd = dot(l.DirectionRange.xyz, l.DirectionRange.xyz) > 1e-10f
                        ? normalize(l.DirectionRange.xyz) : float3(0.0f, -1.0f, 0.0f);
                    const float frontDot = dot(areaFwd, -lDir);
                    const bool twoSided = (l.Extra0.z >= 0.5f) || (lType > 4.5f);
                    if (!twoSided && frontDot <= 0.0f)
                        continue;

                    const float dirEmission = twoSided
                        ? ((lType > 4.5f) ? lerp(0.55f, 1.0f, abs(frontDot)) : max(abs(frontDot), 0.12f))
                        : saturate(frontDot);
                    const float smoothDist = max(sqrt(dist * dist + panelRadius * panelRadius) - panelRadius, 0.0f);
                    const float areaFalloff = saturate(1.0f - smoothDist / range);
                    atten = areaFalloff * areaFalloff * dirEmission * 0.72f;
                    if (atten <= 1e-4f)
                        continue;
                }
                else
                {
                    const float falloff = saturate(1.0f - dist / range);
                    atten = falloff * falloff;

                    if (lType > 1.5f)
                    {
                        const float3 spotFwd = dot(l.DirectionRange.xyz, l.DirectionRange.xyz) > 1e-10f
                            ? normalize(l.DirectionRange.xyz) : float3(0.0f, -1.0f, 0.0f);
                        const float cosA = dot(spotFwd, -lDir);
                        const float sf = saturate((cosA - l.Extra0.y) / max(l.Extra0.x - l.Extra0.y, 1e-4f));
                        atten *= sf * sf;
                        if (atten <= 1e-4f)
                            continue;
                        const int sSlot = (int)round(l.Extra0.z);
                        if (sSlot >= 0)
                            vis = SampleLocalTileVis(sSlot, worldPos);
                    }
                    else
                    {
                        const int pSlot = (int)round(l.Extra0.z);
                        if (pSlot >= 0)
                            vis = SamplePointShadowVis(pSlot, l.PositionType.xyz, worldPos);
                    }
                }

                const float phaseVal = HenyeyGreenstein(dot(rayDir, lDir), g * 0.72f);
                totalLight += l.ColorIntensity.rgb * l.ColorIntensity.a * (atten * vis * phaseVal * localMult * 1.45f);
            }
        }

        scatterRadiance = totalLight * max(u_FogScatterDensity.rgb, float3(0.0f, 0.0f, 0.0f)) * density;
    }

    const float extinction = density * max(u_FogQualityParams.x, 0.0f);
    float4 currVal = float4(max(scatterRadiance, float3(0.0f, 0.0f, 0.0f)), extinction);

    if (u_TemporalParams.y > 0.5f)
    {
        // Reproject unjittered geometric voxel center to eliminate longitudinal Z-jitter drift
        const float4 prevClip = mul(u_PrevViewProj, float4(worldPosCenter, 1.0f));
        if (prevClip.w > 0.05f)
        {
            const float2 prevUV = (prevClip.xy / prevClip.w) * 0.5f + 0.5f;
            const float prevSliceW = DepthToFroxelSlice(prevClip.w, u_TemporalParams.z, u_TemporalParams.w);
            if (prevUV.x > 0.0f && prevUV.x < 1.0f && prevUV.y > 0.0f && prevUV.y < 1.0f && prevSliceW > 0.0f && prevSliceW < 1.0f)
            {
                const float4 prevVal = max(u_PrevScatterVolume.SampleLevel(float3(prevUV, prevSliceW), 0.0f), float4(0.0f, 0.0f, 0.0f, 0.0f));
                currVal = lerp(prevVal, currVal, 0.12f);
            }
        }
    }

    u_OutVolume[tid] = currVal;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CSIntegrateSlices(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= kFroxelX || tid.y >= kFroxelY)
        return;

    const float startDist = max(u_FogRangeParams.z, 0.1f);
    const float maxDist = max(u_FogRangeParams.w, startDist + 1.0f);

    float3 accumScatter = float3(0.0f, 0.0f, 0.0f);
    float transmittance = 1.0f;
    float prevDepth = startDist;

    for (uint z = 0u; z < kFroxelZ; ++z)
    {
        const float curDepth = FroxelSliceToDepth(float(z + 1u) / float(kFroxelZ), startDist, maxDist);
        const float sliceThick = max(curDepth - prevDepth, 0.01f);
        prevDepth = curDepth;

        const float3 uvw = (float3(float(tid.x), float(tid.y), float(z)) + 0.5f) / float3(float(kFroxelX), float(kFroxelY), float(kFroxelZ));
        const float4 cell = max(u_PrevScatterVolume.SampleLevel(uvw, 0.0f), float4(0.0f, 0.0f, 0.0f, 0.0f));
        const float3 sliceScatter = cell.rgb;
        const float sigmaT = max(cell.a, 0.0f);

        const float stepTrans = exp(-sigmaT * sliceThick);
        const float3 integ = (sigmaT > 1e-5f)
            ? (sliceScatter * (1.0f - stepTrans) / sigmaT)
            : (sliceScatter * sliceThick);

        accumScatter += transmittance * integ;
        transmittance *= stepTrans;

        u_OutVolume[uint3(tid.x, tid.y, z)] = float4(max(accumScatter, float3(0.0f, 0.0f, 0.0f)), saturate(transmittance));
    }
}
