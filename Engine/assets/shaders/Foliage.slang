// Foliage.slang - WorldEngine 3D GPU Instanced Foliage & Vegetation Shader
//  - Set 0: Global Camera / Light / CSM / Clustered Forward+ / Local Shadows / DDGI Probes
//  - Set 1: Per-Foliage Wind & Culling Uniforms (binding 1)
//  - Set 2: Foliage Albedo Texture (binding 4)

struct CameraUniforms
{
    float4x4 ViewProjection;
};

struct Light
{
    float4 PositionType;
    float4 ColorIntensity;
    float4 DirectionRange;
    float4 SpotAngles;
};

struct GpuLightEx
{
    float4 PositionType;    // xyz=worldPos, w=type (0=Point,1=Dir,2=Spot,3=AreaRect,4=AreaDisk,5=AreaTube)
    float4 ColorIntensity;  // rgb=linearColor, a=intensity
    float4 DirectionRange;  // xyz=worldForwardDir, w=range
    float4 Extra0;          // Spot:(cosInner,cosOuter,shadowSlot,bias) | Area:(halfW,halfH,twoSided,softness)
    float4 Extra1;          // Area:(rightAxis.xyz, specScale)
};

struct LightUniforms
{
    float4x4 ShadowViewProjections[4];
    float4 CascadeSplits;
    float4 ShadowParams;
    float4 Ambient;
    uint4 LightCounts;
    Light Lights[8];
    float4 CameraPositionAO;
    float4 SkyIrradianceSH[3];
    float4 GIProbeVolumeBounds[2];
    float4 GIProbeBounceColor[2];
};

struct GpuGIProbeVolume
{
    float4 CenterBlend;      // xyz=center, w=blendDistance
    float4 HalfExtentsInt;   // xyz=halfExtents, w=bounceIntensity
    float4 InvRotRow0;       // xyz=worldToLocal row0, w=gridX
    float4 InvRotRow1;       // xyz=worldToLocal row1, w=gridY
    float4 InvRotRow2;       // xyz=worldToLocal row2, w=gridZ
    float4 SkyTintOffset;    // rgb=skyBounceTint, w=probeBaseIndex
    float4 GroundFlags;      // rgb=groundBounceColor, w=hasBakedGrid
    float4 Meta;             // x=activeVolumeCount (slot 0)
};

struct GpuGIProbeIrradiance
{
    float4 Faces[6];
    float4 DepthPos;
    float4 DepthNeg;
    float4 DepthVar;
};

struct LocalWindSource
{
    float4 PositionRadius;     // xyz = world center, w = radius
    float4 DirectionStrength;  // xyz = direction / axis, w = strength
    float4 Params;             // x = speed, y = decay, z = type (0=Directional, 1=Radial, 2=Vortex), w = unused
};

struct FoliageUniforms
{
    float4 WindParams;     // x = windSpeed, y = windStrength, z = time, w = trunkStiffness
    float4 WindDirection;  // xyz = windDir (normalized), w = unused
    float4 CullParams;     // x = maxCullDist, y = fadeRange, z = localWindCount, w = reserved
    LocalWindSource LocalWinds[8];
};

[[vk::binding(0, 0)]] ConstantBuffer<CameraUniforms> u_Camera;
[[vk::binding(2, 0)]] ConstantBuffer<LightUniforms> u_Light;
[[vk::binding(3, 0)]] Sampler2D u_ShadowMap;

[[vk::binding(6, 0)]] cbuffer LocalShadowUniforms
{
    float4x4 u_LocalShadowVPs[16];
    float4 u_LocalShadowParams[16];
};

[[vk::binding(7, 0)]] StructuredBuffer<uint4> u_ClusterLightGrid;
[[vk::binding(12, 0)]] StructuredBuffer<GpuLightEx> u_DynamicLights;
[[vk::binding(13, 0)]] Sampler2D u_LocalShadowAtlas;
[[vk::binding(14, 0)]] StructuredBuffer<GpuGIProbeVolume> u_GIProbeVolumes;
[[vk::binding(15, 0)]] StructuredBuffer<GpuGIProbeIrradiance> u_GIProbeGrid;

[[vk::binding(1, 1)]] ConstantBuffer<FoliageUniforms> u_Foliage;

[[vk::binding(4, 2)]] Sampler2D u_AlbedoTexture;
[[vk::binding(5, 2)]] Sampler2D u_NormalTexture;

struct VSInput
{
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Normal   : NORMAL;
    [[vk::location(2)]] float2 TexCoord : TEXCOORD0;

    // Per-instance attributes
    [[vk::location(4)]] float4 InstanceTransform0 : INSTANCE_XFORM0;
    [[vk::location(5)]] float4 InstanceTransform1 : INSTANCE_XFORM1;
    [[vk::location(6)]] float4 InstanceTransform2 : INSTANCE_XFORM2;
    [[vk::location(7)]] float4 InstanceTransform3 : INSTANCE_XFORM3;
    [[vk::location(8)]] float4 InstanceParams     : INSTANCE_PARAMS; // x=windPhase, y=ditherOffset, z=scale, w=typeIndex
};

struct PSInput
{
    float4 Position : SV_Position;
    float3 WorldPos : POSITION0;
    float3 Normal   : NORMAL;
    float2 TexCoord : TEXCOORD0;
    float4 Params   : TEXCOORD1; // x=distanceToCamera, y=ditherOffset, z=windPhase, w=typeIndex
};

static const float BayerMatrix4x4[16] = {
     0.0f / 16.0f,  8.0f / 16.0f,  2.0f / 16.0f, 10.0f / 16.0f,
    12.0f / 16.0f,  4.0f / 16.0f, 14.0f / 16.0f,  6.0f / 16.0f,
     3.0f / 16.0f, 11.0f / 16.0f,  1.0f / 16.0f,  9.0f / 16.0f,
    15.0f / 16.0f,  7.0f / 16.0f, 13.0f / 16.0f,  5.0f / 16.0f
};

[shader("vertex")]
PSInput VSMain(VSInput input)
{
    PSInput output;

    float3 localPos = input.Position;

    float typeIdx = input.InstanceParams.w;
    bool isRock = (typeIdx > 2.5f && typeIdx < 3.5f);
    bool isBush = (typeIdx > 1.5f && typeIdx < 2.5f);

    float heightFactor = pow(clamp(localPos.y * 0.7f, 0.0f, 2.0f), 1.5f);
    if (isRock)
    {
        heightFactor = 0.0f;
    }
    else if (isBush)
    {
        heightFactor *= 0.35f;
    }
    float time = u_Foliage.WindParams.z;
    float speed = u_Foliage.WindParams.x;
    float strength = u_Foliage.WindParams.y;
    float phase = input.InstanceParams.x;

    float3 instancePos = input.InstanceTransform3.xyz;
    float spatialWave = dot(instancePos.xz, u_Foliage.WindDirection.xz) * 0.15f;
    float sway = sin(spatialWave + time * speed + phase) * strength * 0.35f;
    float microFlutter = cos(time * speed * 3.1f + phase * 2.0f) * 0.08f * strength;

    float3 windOffset = u_Foliage.WindDirection.xyz * (sway + microFlutter) * heightFactor;

    int localWindCount = min(int(u_Foliage.CullParams.z + 0.5f), 8);
    for (int wi = 0; wi < localWindCount; ++wi)
    {
        float3 center = u_Foliage.LocalWinds[wi].PositionRadius.xyz;
        float radius = u_Foliage.LocalWinds[wi].PositionRadius.w;
        float3 toInstance = instancePos - center;
        float dist = length(toInstance);
        if (dist < radius && radius > 0.001f)
        {
            float normDist = dist / radius;
            float decay = max(0.1f, u_Foliage.LocalWinds[wi].Params.y);
            float falloff = pow(saturate(1.0f - normDist), decay);

            float localStrength = u_Foliage.LocalWinds[wi].DirectionStrength.w;
            float localSpeed = u_Foliage.LocalWinds[wi].Params.x;
            float windType = u_Foliage.LocalWinds[wi].Params.z;
            float3 axisDir = u_Foliage.LocalWinds[wi].DirectionStrength.xyz;

            float3 localDir = float3(0.0f, 0.0f, 0.0f);
            if (windType > 1.5f)
            {
                float3 upAxis = (length(axisDir) > 0.1f) ? normalize(axisDir) : float3(0.0f, 1.0f, 0.0f);
                float3 radial = (dist > 0.001f) ? (toInstance / dist) : float3(1.0f, 0.0f, 0.0f);
                localDir = cross(upAxis, radial);
            }
            else if (windType > 0.5f)
            {
                localDir = (dist > 0.001f) ? (toInstance / dist) : float3(0.0f, 0.0f, 1.0f);
                localDir.y = max(localDir.y * 0.35f, -0.2f);
                localDir = normalize(localDir);
            }
            else
            {
                localDir = (length(axisDir) > 0.1f) ? normalize(axisDir) : float3(1.0f, 0.0f, 0.0f);
            }

            float localWave = sin(time * localSpeed * 2.8f + normDist * 6.28f + phase) * 0.25f + 0.75f;
            float3 localDisplacement = localDir * (localStrength * falloff * localWave * heightFactor);
            windOffset += localDisplacement;
        }
    }

    localPos += windOffset;

    float3 worldPos = input.InstanceTransform0.xyz * localPos.x +
                      input.InstanceTransform1.xyz * localPos.y +
                      input.InstanceTransform2.xyz * localPos.z +
                      input.InstanceTransform3.xyz;
    float3 worldNormal = normalize(
        input.InstanceTransform0.xyz * input.Normal.x +
        input.InstanceTransform1.xyz * input.Normal.y +
        input.InstanceTransform2.xyz * input.Normal.z
    );

    output.WorldPos = worldPos;
    output.Normal = worldNormal;
    output.TexCoord = input.TexCoord;
    output.Position = mul(u_Camera.ViewProjection, float4(worldPos, 1.0f));

    float dist = distance(worldPos, u_Light.CameraPositionAO.xyz);
    output.Params = float4(dist, input.InstanceParams.y, input.InstanceParams.x, input.InstanceParams.w);

    return output;
}

float ShadowIGN(float2 screenPos)
{
    return frac(52.9829189f * frac(dot(screenPos, float2(0.06711056f, 0.00583715f))));
}

float2 VogelDiskSample(int index, int count, float angleOffset)
{
    const float r = sqrt((float(index) + 0.5f) / float(count));
    const float theta = float(index) * 2.39996323f + angleOffset;
    return float2(cos(theta), sin(theta)) * r;
}

float SampleCascadePCSS(int cascade, float3 worldPosition, float3 biasNormal, float3 toLightDirection, float2 screenPos)
{
    const float cosTheta = saturate(dot(biasNormal, toLightDirection));
    const float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    const float3 normalOffsetPos = worldPosition + biasNormal * (sinTheta * 0.018f * (1.0f + float(cascade) * 0.85f));

    const float4 shadowPosition = mul(u_Light.ShadowViewProjections[cascade], float4(normalOffsetPos, 1.0f));
    const float3 projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
    const float2 localUV = projected.xy * 0.5f + 0.5f;
    const float depth = ((u_Light.LightCounts.z & 1u) > 0u) ? (projected.z * 0.5f + 0.5f) : projected.z;
    if (localUV.x < 0.0f || localUV.x > 1.0f || localUV.y < 0.0f || localUV.y > 1.0f || depth <= 0.0f || depth >= 1.0f)
        return 1.0f;

    const float2 quadOffset = float2(float(cascade % 2) * 0.5f, float(cascade / 2) * 0.5f);
    const float2 atlasUV = quadOffset + localUV * 0.5f;
    const float texelStep = u_Light.ShadowParams.w / max(u_Light.ShadowParams.z, 1.0f);
    const float2 texel = float2(texelStep, texelStep);
    const float2 minUV = quadOffset + texel * 1.5f;
    const float2 maxUV = quadOffset + float2(0.5f, 0.5f) - texel * 1.5f;

    const float cascadeBiasScale = 1.0f + float(cascade) * 0.45f;
    const float biasBase = max(u_Light.ShadowParams.y, 0.0018f) * cascadeBiasScale;
    const float bias = max(biasBase * (1.0f - cosTheta), biasBase * 0.25f);

    const float rotAngle = ShadowIGN(screenPos) * 6.2831853f;
    const float searchRadiusTexels = lerp(5.5f, 2.2f, float(cascade) / 3.0f);

    float blockerDepthSum = 0.0f;
    float blockerCount = 0.0f;
    [unroll] for (int b = 0; b < 8; ++b)
    {
        const float2 offset = VogelDiskSample(b, 8, rotAngle) * texel * searchRadiusTexels;
        const float sd = u_ShadowMap.Sample(clamp(atlasUV + offset, minUV, maxUV)).r;
        if (sd < depth - bias)
        {
            blockerDepthSum += sd;
            blockerCount += 1.0f;
        }
    }

    if (blockerCount < 0.5f)
        return 1.0f;

    const float avgBlockerDepth = blockerDepthSum / blockerCount;
    const float blockerDist = saturate(depth - avgBlockerDepth);
    const float penumbraTexels = clamp(0.85f + blockerDist * 95.0f / (1.0f + float(cascade) * 0.65f), 0.85f, 5.5f);

    float visible = 0.0f;
    [unroll] for (int i = 0; i < 16; ++i)
    {
        const float2 offset = VogelDiskSample(i, 16, rotAngle) * texel * penumbraTexels;
        const float sd = u_ShadowMap.Sample(clamp(atlasUV + offset, minUV, maxUV)).r;
        visible += (depth - bias <= sd) ? 1.0f : 0.0f;
    }
    return visible * (1.0f / 16.0f);
}

float SampleDirectionalShadow(float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos, bool isRock, out int outCascadeIndex)
{
    outCascadeIndex = -1;
    int matchedCascade = -1;
    float2 matchedUV = float2(0.0f, 0.0f);

    [unroll] for (int c = 0; c < 4; ++c)
    {
        const float4 sp = mul(u_Light.ShadowViewProjections[c], float4(worldPosition, 1.0f));
        const float3 pr = sp.xyz / max(sp.w, 1e-5f);
        const float2 uv = pr.xy * 0.5f + 0.5f;
        const float d = ((u_Light.LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
        if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f && d >= 0.0f && d <= 1.0f)
        {
            matchedCascade = c;
            matchedUV = uv;
            break;
        }
    }

    if (matchedCascade < 0)
        return 1.0f;

    // Orient double-sided leaf bias normal toward the light so backlit leaves never self-shadow
    const float3 biasN = (!isRock && dot(normal, toLightDirection) < 0.0f) ? -normal : normal;

    outCascadeIndex = matchedCascade;
    float shadow = SampleCascadePCSS(matchedCascade, worldPosition, biasN, toLightDirection, screenPos);

    if (matchedCascade < 3)
    {
        const float edgeDist = min(min(matchedUV.x, 1.0f - matchedUV.x), min(matchedUV.y, 1.0f - matchedUV.y));
        if (edgeDist < 0.12f)
        {
            const float nextShadow = SampleCascadePCSS(matchedCascade + 1, worldPosition, biasN, toLightDirection, screenPos);
            shadow = lerp(nextShadow, shadow, smoothstep(0.0f, 0.12f, edgeDist));
        }
    }
    return shadow;
}
float SampleLocalSpotShadow(int slotIndex, float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos, bool isRock)
{
    if (slotIndex < 0 || slotIndex > 15)
        return 1.0f;
    const float4 params = u_LocalShadowParams[slotIndex];
    if (params.w < 0.5f)
        return 1.0f;

    const float3 biasN = (!isRock && dot(normal, toLightDirection) < 0.0f) ? -normal : normal;
    const float cosTheta = saturate(dot(biasN, toLightDirection));
    const float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    const float3 normalOffsetPos = worldPosition + biasN * (sinTheta * 0.010f);

    const float4 sp = mul(u_LocalShadowVPs[slotIndex], float4(normalOffsetPos, 1.0f));
    if (sp.w <= 1e-5f)
        return 1.0f;
    const float3 pr = sp.xyz / sp.w;
    const float2 localUV = pr.xy * 0.5f + 0.5f;
    const float depth = ((u_Light.LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
    if (localUV.x <= 0.0f || localUV.x >= 1.0f || localUV.y <= 0.0f || localUV.y >= 1.0f || depth <= 0.0f || depth >= 1.0f)
        return 1.0f;

    const float tileScale = (params.z > 0.05f) ? params.z : 0.25f;
    const float2 quadOffset = params.xy;
    const float2 atlasUV = quadOffset + localUV * tileScale;
    const float2 texel = float2(1.0f / max(u_Light.ShadowParams.z, 1.0f), 1.0f / max(u_Light.ShadowParams.z, 1.0f));
    const float2 minUV = quadOffset + texel * 1.5f;
    const float2 maxUV = quadOffset + float2(tileScale, tileScale) - texel * 1.5f;

    const float baseBias = 0.0022f;
    const float bias = max(baseBias * (1.0f - cosTheta), baseBias * 0.35f);
    const float rotAngle = ShadowIGN(screenPos + float2(13.7f, 29.1f)) * 6.2831853f;

    float visible = 0.0f;
    [unroll] for (int i = 0; i < 9; ++i)
    {
        const float2 offset = VogelDiskSample(i, 9, rotAngle) * texel * 1.65f;
        const float sd = u_LocalShadowAtlas.Sample(clamp(atlasUV + offset, minUV, maxUV)).r;
        visible += (depth - bias <= sd) ? 1.0f : 0.0f;
    }
    return visible * (1.0f / 9.0f);
}

// Omnidirectional 6-Face PointLight Shadow Lookup from Unified 16-Tile Atlas
float SampleLocalPointShadow(int baseSlot, float3 lightPos, float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos, bool isRock)
{
    if (baseSlot < 0 || baseSlot > 10)
        return 1.0f;
    const float3 d = worldPosition - lightPos;
    const float3 ad = abs(d);
    int face = 0;
    if (ad.x >= ad.y && ad.x >= ad.z)
        face = (d.x >= 0.0f) ? 0 : 1;
    else if (ad.y >= ad.x && ad.y >= ad.z)
        face = (d.y >= 0.0f) ? 2 : 3;
    else
        face = (d.z >= 0.0f) ? 4 : 5;
    return SampleLocalSpotShadow(baseSlot + face, worldPosition, normal, toLightDirection, screenPos, isRock);
}

float Pow5(float value)
{
    const float clamped = saturate(value);
    const float sq = clamped * clamped;
    return sq * sq * clamped;
}

float2 ApproxGgxEnvBrdf(float NdotV, float roughness)
{
    const float4 c0 = float4(-1.0f, -0.0275f, -0.572f, 0.022f);
    const float4 c1 = float4( 1.0f,  0.0425f,  1.04f, -0.04f);
    const float4 r = roughness * c0 + c1;
    const float a004 = min(r.x * r.x, exp2(-9.28f * NdotV)) * r.x + r.y;
    return max(float2(-1.04f, 1.04f) * a004 + r.zw, float2(0.0f, 0.0f));
}

// Dual-Lobe Physically Normalized Foliage BRDF:
//   - Rocks: Multi-Scattering GGX dielectric PBR
//   - Leaves/Grass/Bushes: Energy-Normalized Wrap Diffuse
//     + View-Dependent Subsurface Back-Transmission
//     + Waxy Cuticle Micro-Specular
float3 EvaluateFoliageDirect(float3 N, float3 V, float3 L, float3 albedo, float3 radiance, float leafThinness, bool isRock)
{
    const float kPi = 3.14159265f;
    const float NdotV = max(dot(N, V), 1e-4f);
    const float rawNdotL = dot(N, L);

    if (isRock)
    {
        const float NdotL = max(rawNdotL, 0.0f);
        if (NdotL <= 0.0f)
            return float3(0.0f, 0.0f, 0.0f);

        const float roughness = 0.85f;
        const float3 F0 = float3(0.04f, 0.04f, 0.04f);
        const float3 halfRaw = V + L;
        const float3 H = dot(halfRaw, halfRaw) > 1e-10f ? normalize(halfRaw) : N;
        const float NdotH = max(dot(N, H), 0.0f);
        const float HdotV = max(dot(H, V), 0.0f);

        const float alpha = roughness * roughness;
        const float alpha2 = alpha * alpha;
        const float denomD = NdotH * NdotH * (alpha2 - 1.0f) + 1.0f;
        const float D = alpha2 / max(kPi * denomD * denomD, 1e-6f);

        const float rPlusOne = roughness + 1.0f;
        const float kGeom = (rPlusOne * rPlusOne) / 8.0f;
        const float g1V = NdotV / max(NdotV * (1.0f - kGeom) + kGeom, 1e-5f);
        const float g1L = NdotL / max(NdotL * (1.0f - kGeom) + kGeom, 1e-5f);
        const float G = g1V * g1L;

        const float3 F = F0 + (float3(1.0f, 1.0f, 1.0f) - F0) * Pow5(1.0f - HdotV);
        const float3 specularSS = (D * G * F) / max(4.0f * NdotV * NdotL, 1e-4f);
        const float2 brdfV = ApproxGgxEnvBrdf(NdotV, roughness);
        const float Ess = clamp(brdfV.x + brdfV.y, 0.05f, 1.0f);
        const float3 energyComp = float3(1.0f, 1.0f, 1.0f) + F0 * (1.0f / Ess - 1.0f);
        const float3 specular = specularSS * energyComp;
        const float3 diffuse = saturate(float3(1.0f, 1.0f, 1.0f) - F * energyComp) * albedo / kPi;
        return (diffuse + specular) * radiance * NdotL;
    }

    // 1. Cuticle Micro-Specular (thin waxy dielectric epidermis on front-lit leaf face)
    const float frontNdotL = max(rawNdotL, 0.0f);
    const float3 cuticleF0 = float3(0.035f, 0.035f, 0.035f);
    const float cuticleRoughness = 0.45f;
    float3 cuticleSpec = float3(0.0f, 0.0f, 0.0f);
    float3 F_cuticle = cuticleF0 + (float3(1.0f, 1.0f, 1.0f) - cuticleF0) * Pow5(1.0f - NdotV);
    if (frontNdotL > 0.0f)
    {
        const float3 halfRaw = V + L;
        const float3 H = dot(halfRaw, halfRaw) > 1e-10f ? normalize(halfRaw) : N;
        const float NdotH = max(dot(N, H), 0.0f);
        const float HdotV = max(dot(H, V), 0.0f);
        const float alpha = cuticleRoughness * cuticleRoughness;
        const float alpha2 = alpha * alpha;
        const float denomD = NdotH * NdotH * (alpha2 - 1.0f) + 1.0f;
        const float D = alpha2 / max(kPi * denomD * denomD, 1e-6f);
        const float rPlusOne = cuticleRoughness + 1.0f;
        const float kGeom = (rPlusOne * rPlusOne) / 8.0f;
        const float g1V = NdotV / max(NdotV * (1.0f - kGeom) + kGeom, 1e-5f);
        const float g1L = frontNdotL / max(frontNdotL * (1.0f - kGeom) + kGeom, 1e-5f);
        const float G = g1V * g1L;
        F_cuticle = cuticleF0 + (float3(1.0f, 1.0f, 1.0f) - cuticleF0) * Pow5(1.0f - HdotV);
        const float cuticleWeight = lerp(0.35f, 0.85f, leafThinness);
        cuticleSpec = ((D * G * F_cuticle) / max(4.0f * NdotV * frontNdotL, 1e-4f)) * frontNdotL * cuticleWeight;
    }

    // 2. Energy-Normalized Wrap Diffuse (integrates to 1.0 over the sphere)
    const float wrap = 0.25f;
    const float wrapFactor = saturate((rawNdotL + wrap) / (1.0f + wrap)) / (kPi * (1.0f + wrap));
    const float3 frontDiffuse = (float3(1.0f, 1.0f, 1.0f) - F_cuticle) * albedo * wrapFactor;

    // 3. View-Dependent Subsurface Back-Transmission with chlorophyll vein spectral shift
    const float backWrap = 0.25f;
    const float backDiffuseFactor = saturate((-rawNdotL + backWrap) / (1.0f + backWrap)) / (kPi * (1.0f + backWrap));
    const float3 sssRawDir = L + N * 0.42f;
    const float3 sssDir = dot(sssRawDir, sssRawDir) > 1e-10f ? normalize(sssRawDir) : L;
    const float viewTransLobe = pow(saturate(dot(V, -sssDir)), 3.5f) * 0.48f;
    const float backMask = saturate(-rawNdotL * 0.65f + 0.45f);
    const float3 sssAlbedo = albedo * float3(1.15f, 1.08f, 0.48f);
    const float3 subsurfaceTransmission = sssAlbedo * leafThinness * (backDiffuseFactor * 0.55f + (viewTransLobe * backMask) / kPi);

    return max(frontDiffuse + cuticleSpec + subsurfaceTransmission, float3(0.0f, 0.0f, 0.0f)) * radiance;
}

// Heitz (2016) Exact Spherical Polygon Edge Solid-Angle Vector
float3 LtcIntegrateEdgeVec(float3 v1, float3 v2)
{
    const float x = clamp(dot(v1, v2), -0.9999f, 0.9999f);
    const float y = abs(x);
    const float a = 0.8543985f + (0.4965155f + 0.0145206f * y) * y;
    const float b = 3.4175940f + (4.1616724f + y) * y;
    const float v = a / max(b, 1e-5f);
    const float thetaSinTheta = (x > 0.0f) ? v : (0.5f * rsqrt(max(1.0f - x * x, 1e-7f)) - v);
    return cross(v1, v2) * thetaSinTheta;
}

// Clips a 4-vertex polygon in local tangent frame against the horizon plane z >= 0 (Heitz 2016)
float LtcEvaluateClippedQuad(float3 p0, float3 p1, float3 p2, float3 p3, bool twoSided)
{
    int config = 0;
    if (p0.z > 0.0f) config += 1;
    if (p1.z > 0.0f) config += 2;
    if (p2.z > 0.0f) config += 4;
    if (p3.z > 0.0f) config += 8;
    if (config == 0)
        return 0.0f;

    float3 L[5];
    L[0] = p0; L[1] = p1; L[2] = p2; L[3] = p3; L[4] = p0;
    int n = 4;

    if (config == 1)      { n = 3; L[1] = -p1.z * p0 + p0.z * p1; L[2] = -p3.z * p0 + p0.z * p3; }
    else if (config == 2) { n = 3; L[0] = -p0.z * p1 + p1.z * p0; L[2] = -p2.z * p1 + p1.z * p2; }
    else if (config == 3) { n = 4; L[2] = -p2.z * p1 + p1.z * p2; L[3] = -p3.z * p0 + p0.z * p3; }
    else if (config == 4) { n = 3; L[0] = -p3.z * p2 + p2.z * p3; L[1] = -p1.z * p2 + p2.z * p1; L[2] = p2; }
    else if (config == 6) { n = 4; L[0] = -p0.z * p1 + p1.z * p0; L[3] = -p3.z * p2 + p2.z * p3; }
    else if (config == 7) { n = 5; L[4] = -p3.z * p0 + p0.z * p3; L[3] = -p3.z * p2 + p2.z * p3; }
    else if (config == 8) { n = 3; L[0] = -p0.z * p3 + p3.z * p0; L[1] = -p2.z * p3 + p3.z * p2; L[2] = p3; }
    else if (config == 9) { n = 4; L[1] = -p1.z * p0 + p0.z * p1; L[2] = -p2.z * p3 + p3.z * p2; }
    else if (config == 11){ n = 5; L[4] = L[3]; L[3] = -p2.z * p3 + p3.z * p2; L[2] = -p2.z * p1 + p1.z * p2; }
    else if (config == 12){ n = 4; L[0] = -p0.z * p3 + p3.z * p0; L[1] = -p1.z * p2 + p2.z * p1; }
    else if (config == 13){ n = 5; L[4] = L[3]; L[3] = L[2]; L[2] = -p1.z * p2 + p2.z * p1; L[1] = -p1.z * p0 + p0.z * p1; }
    else if (config == 14){ n = 5; L[4] = -p0.z * p3 + p3.z * p0; L[0] = -p0.z * p1 + p1.z * p0; }
    else if (config == 5 || config == 10) { return 0.0f; }

    L[0] = normalize(L[0]);
    L[1] = normalize(L[1]);
    L[2] = normalize(L[2]);
    if (n >= 4) L[3] = normalize(L[3]);
    if (n >= 5) L[4] = normalize(L[4]);

    float3 vsum = LtcIntegrateEdgeVec(L[0], L[1]) + LtcIntegrateEdgeVec(L[1], L[2]);
    if (n == 3)
        vsum += LtcIntegrateEdgeVec(L[2], L[0]);
    else if (n == 4)
        vsum += LtcIntegrateEdgeVec(L[2], L[3]) + LtcIntegrateEdgeVec(L[3], L[0]);
    else
        vsum += LtcIntegrateEdgeVec(L[2], L[3]) + LtcIntegrateEdgeVec(L[3], L[4]) + LtcIntegrateEdgeVec(L[4], L[0]);

    const float formFactor = twoSided ? abs(vsum.z) : max(vsum.z, 0.0f);
    return saturate(formFactor / 6.2831853f);
}

float3x3 BuildGgxLtcInvMatrix(float roughness, float NdotV)
{
    const float r = clamp(roughness, 0.045f, 1.0f);
    const float a = r * r;
    const float theta = acos(clamp(NdotV, 0.01f, 1.0f));
    const float sinT = sin(theta);
    const float cosT = cos(theta);
    const float invScaleX = 1.0f / max(a + 0.045f * (1.0f - cosT), 0.025f);
    const float invScaleY = 1.0f / max(a * (0.92f + 0.08f * cosT), 0.025f);
    const float shearXZ = -sinT * (1.0f - a) * 0.68f / max(a + 0.25f, 0.1f);
    return float3x3(
        invScaleX, 0.0f, shearXZ,
        0.0f, invScaleY, 0.0f,
        0.0f, 0.0f, 1.0f);
}

// Heitz LTC Area Light with Dual-Hemisphere Foliage Diffuse, Cuticle Specular, and Subsurface Transmission
float3 EvaluateFoliageAreaLight(GpuLightEx light, float3 worldPos, float3 N, float3 V, float3 albedo, float leafThinness, bool isRock)
{
    const float3 lightPos = light.PositionType.xyz;
    const float3 lightFwd = dot(light.DirectionRange.xyz, light.DirectionRange.xyz) > 1e-10f
        ? normalize(light.DirectionRange.xyz) : float3(0.0f, -1.0f, 0.0f);
    const float range = max(light.DirectionRange.w, 0.1f);
    const float halfW = max(light.Extra0.x, 0.025f);
    const float halfH = max(light.Extra0.y, 0.025f);
    const bool twoSided = (light.Extra0.z > 0.5f);
    const float3 lightRight = dot(light.Extra1.xyz, light.Extra1.xyz) > 1e-10f
        ? normalize(light.Extra1.xyz) : float3(1.0f, 0.0f, 0.0f);
    const float3 lightUp = normalize(cross(lightRight, lightFwd));
    const float specScale = max(light.Extra1.w, 0.0f);
    const float shapeType = light.PositionType.w;

    const float distCenter = length(lightPos - worldPos);
    if (distCenter > range + max(halfW, halfH))
        return float3(0.0f, 0.0f, 0.0f);

    if (!twoSided && shapeType < 4.5f && dot(worldPos - lightPos, lightFwd) <= -0.001f)
        return float3(0.0f, 0.0f, 0.0f);

    float3 ex = lightRight * halfW;
    float3 ey = lightUp * halfH;
    if (shapeType > 4.5f)
    {
        const float3 toTube = normalize(lightPos - worldPos);
        const float3 perp = cross(lightRight, toTube);
        ey = (dot(perp, perp) > 1e-6f ? normalize(perp) : lightUp) * halfH;
    }
    else if (shapeType > 3.5f)
    {
        ex = lightRight * (halfW * 0.886227f);
        ey = lightUp * (halfW * 0.886227f);
    }

    const float3 c0 = (lightPos - ex - ey) - worldPos;
    const float3 c1 = (lightPos + ex - ey) - worldPos;
    const float3 c2 = (lightPos + ex + ey) - worldPos;
    const float3 c3 = (lightPos - ex + ey) - worldPos;

    const float NdotV = clamp(dot(N, V), 0.01f, 1.0f);
    float3 T1 = V - N * dot(V, N);
    T1 = dot(T1, T1) > 1e-6f ? normalize(T1) : normalize(cross(abs(N.y) < 0.99f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f), N));
    const float3 T2 = cross(N, T1);
    const float3x3 toLocal = float3x3(T1, T2, N);

    const float3 lp0 = mul(toLocal, c0);
    const float3 lp1 = mul(toLocal, c1);
    const float3 lp2 = mul(toLocal, c2);
    const float3 lp3 = mul(toLocal, c3);

    const float rangeFalloff = saturate(1.0f - max(distCenter - max(halfW, halfH), 0.0f) / range);
    const float rangeAtten = rangeFalloff * rangeFalloff;
    const float3 emission = light.ColorIntensity.rgb * light.ColorIntensity.a * rangeAtten * 2.4f;

    const float diffFactor = LtcEvaluateClippedQuad(lp0, lp1, lp2, lp3, true);
    const float3 diffuse = albedo * emission * diffFactor;

    float3 specular = float3(0.0f, 0.0f, 0.0f);
    if (specScale > 0.001f)
    {
        const float roughness = isRock ? 0.85f : 0.45f;
        const float3 F0 = isRock ? float3(0.04f, 0.04f, 0.04f) : float3(0.035f, 0.035f, 0.035f);
        const float3x3 minv = BuildGgxLtcInvMatrix(roughness, NdotV);
        const float specFactor = LtcEvaluateClippedQuad(mul(minv, lp0), mul(minv, lp1), mul(minv, lp2), mul(minv, lp3), true);
        const float3 F_ltc = F0 + (float3(1.0f, 1.0f, 1.0f) - F0) * Pow5(1.0f - NdotV) * (1.0f - roughness * 0.55f);
        const float cuticleScale = isRock ? 1.0f : lerp(0.35f, 0.85f, leafThinness);
        specular = F_ltc * emission * (specFactor * specScale * 1.15f * cuticleScale);
    }

    float3 transmission = float3(0.0f, 0.0f, 0.0f);
    if (!isRock)
    {
        // Exact polygonal irradiance on the leaf back hemisphere (-N)
        const float backFactor = LtcEvaluateClippedQuad(
            float3(lp0.xy, -lp0.z),
            float3(lp1.xy, -lp1.z),
            float3(lp2.xy, -lp2.z),
            float3(lp3.xy, -lp3.z),
            true);
        if (backFactor > 1e-5f)
        {
            const float3 toCenter = (distCenter > 1e-4f) ? ((lightPos - worldPos) / distCenter) : -N;
            const float3 sssRawDir = toCenter + N * 0.42f;
            const float3 sssDir = dot(sssRawDir, sssRawDir) > 1e-10f ? normalize(sssRawDir) : toCenter;
            const float viewTrans = pow(saturate(dot(V, -sssDir)), 3.0f) * 0.45f;
            const float3 sssAlbedo = albedo * float3(1.15f, 1.08f, 0.48f);
            transmission = sssAlbedo * emission * (backFactor * leafThinness * (0.45f + viewTrans));
        }
    }

    return max(diffuse + specular + transmission, float3(0.0f, 0.0f, 0.0f));
}
float EvaluateChebyshevWeight(GpuGIProbeIrradiance pr, float3 dirFromProbe, float distToProbe)
{
    if (pr.DepthVar.w < 0.5f)
        return 1.0f;
    const float3 dSq = dirFromProbe * dirFromProbe;
    const float muX = (dirFromProbe.x >= 0.0f) ? pr.DepthPos.x : pr.DepthNeg.x;
    const float muY = (dirFromProbe.y >= 0.0f) ? pr.DepthPos.y : pr.DepthNeg.y;
    const float muZ = (dirFromProbe.z >= 0.0f) ? pr.DepthPos.z : pr.DepthNeg.z;
    const float meanDist = muX * dSq.x + muY * dSq.y + muZ * dSq.z;
    if (distToProbe <= meanDist)
        return 1.0f;
    const float variance = max(dot(dSq, pr.DepthVar.xyz), 0.025f);
    const float delta = distToProbe - meanDist;
    const float cheb = variance / (variance + delta * delta);
    return max(cheb * cheb * cheb, 0.004f);
}

float3 SampleAmbientCubeProbe(uint probeIdx, float3 N, out float outSkyVis)
{
    const GpuGIProbeIrradiance pr = u_GIProbeGrid[probeIdx];
    const float3 nSq = N * N;
    const uint ix = (N.x >= 0.0f) ? 0u : 1u;
    const uint iy = (N.y >= 0.0f) ? 2u : 3u;
    const uint iz = (N.z >= 0.0f) ? 4u : 5u;
    outSkyVis = nSq.x * pr.Faces[ix].a + nSq.y * pr.Faces[iy].a + nSq.z * pr.Faces[iz].a;
    return nSq.x * pr.Faces[ix].rgb + nSq.y * pr.Faces[iy].rgb + nSq.z * pr.Faces[iz].rgb;
}

float3 EvaluateEngineGIIrradiance(float3 worldPos, float3 worldNormal)
{
    const float3 N = dot(worldNormal, worldNormal) > 1e-10f
        ? normalize(worldNormal)
        : float3(0.0f, 1.0f, 0.0f);

    const float upHemisphere = saturate(N.y * 0.5f + 0.5f);
    const float horizonWeight = 1.0f - abs(N.y);
    float3 skyIrr = lerp(u_Light.SkyIrradianceSH[2].rgb, u_Light.SkyIrradianceSH[0].rgb, upHemisphere)
        + u_Light.SkyIrradianceSH[1].rgb * (horizonWeight * 0.45f);

    if (u_Light.LightCounts.x > 0u)
    {
        const float3 rawSunDir = u_Light.Lights[0].DirectionRange.xyz;
        const float3 sunDir = dot(rawSunDir, rawSunDir) > 1e-10f
            ? normalize(rawSunDir)
            : float3(0.0f, -1.0f, 0.0f);
        const float3 toSun = -sunDir;
        const float forwardScatter = saturate(dot(N, toSun) * 0.5f + 0.5f);
        const float bounceLobe = saturate(dot(N, float3(-toSun.x, abs(toSun.y), -toSun.z)));
        const float3 sunCol = u_Light.Lights[0].ColorIntensity.rgb * min(u_Light.Lights[0].ColorIntensity.a, 4.0f);
        skyIrr += sunCol * (forwardScatter * 0.06f + bounceLobe * 0.04f) * u_Light.SkyIrradianceSH[1].w;
    }

    // 16-Volume OBB-Rotated Trilinear Chebyshev DDGI Probe Grid + Sky Occlusion
    const uint volCount = min((uint)round(max(u_GIProbeVolumes[0].Meta.x, 0.0f)), 16u);
    if (volCount > 0u)
    {
        float3 bakedAccum = float3(0.0f, 0.0f, 0.0f);
        float skyVisAccum = 0.0f;
        float weightSum = 0.0f;

        for (uint v = 0u; v < volCount; ++v)
        {
            const GpuGIProbeVolume vol = u_GIProbeVolumes[v];
            const float intensity = vol.HalfExtentsInt.w;
            if (intensity <= 0.0f) continue;

            const float3 rel = worldPos - vol.CenterBlend.xyz;
            const float3 localPos = float3(
                dot(vol.InvRotRow0.xyz, rel),
                dot(vol.InvRotRow1.xyz, rel),
                dot(vol.InvRotRow2.xyz, rel));
            const float3 halfExt = max(vol.HalfExtentsInt.xyz, float3(0.1f, 0.1f, 0.1f));
            const float blendDist = max(vol.CenterBlend.w, 0.05f);
            const float outsideDist = length(max(abs(localPos) - halfExt, float3(0.0f, 0.0f, 0.0f)));
            if (outsideDist >= blendDist) continue;

            const float t = saturate(outsideDist / blendDist);
            const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));

            if (vol.GroundFlags.w > 0.5f)
            {
                const uint gx = max(1u, (uint)round(vol.InvRotRow0.w));
                const uint gy = max(1u, (uint)round(vol.InvRotRow1.w));
                const uint gz = max(1u, (uint)round(vol.InvRotRow2.w));
                const uint baseIdx = (uint)round(max(vol.SkyTintOffset.w, 0.0f));

                const float3 uvw = saturate((localPos / (halfExt * 0.90f)) * 0.5f + 0.5f);
                const float fx = uvw.x * float(gx - 1u);
                const float fy = uvw.y * float(gy - 1u);
                const float fz = uvw.z * float(gz - 1u);
                const uint x0 = min((uint)fx, gx - 1u);
                const uint y0 = min((uint)fy, gy - 1u);
                const uint z0 = min((uint)fz, gz - 1u);
                const uint x1 = min(x0 + 1u, gx - 1u);
                const uint y1 = min(y0 + 1u, gy - 1u);
                const uint z1 = min(z0 + 1u, gz - 1u);
                const float tx = fx - float(x0);
                const float ty = fy - float(y0);
                const float tz = fz - float(z0);

                const float3 biasedPos = worldPos + N * 0.12f;
                const float3 usableHalf = halfExt * 0.90f;
                const float3 rotCol0 = float3(vol.InvRotRow0.x, vol.InvRotRow1.x, vol.InvRotRow2.x);
                const float3 rotCol1 = float3(vol.InvRotRow0.y, vol.InvRotRow1.y, vol.InvRotRow2.y);
                const float3 rotCol2 = float3(vol.InvRotRow0.z, vol.InvRotRow1.z, vol.InvRotRow2.z);

                float3 cellIrr = float3(0.0f, 0.0f, 0.0f);
                float cellSky = 0.0f;
                float cellW = 0.0f;

                [unroll] for (int dz = 0; dz <= 1; ++dz)
                {
                    const uint iz = (dz != 0) ? z1 : z0;
                    const float wz = (dz != 0) ? tz : (1.0f - tz);
                    const float pzL = (gz > 1u) ? ((float(iz) / float(gz - 1u) * 2.0f - 1.0f) * usableHalf.z) : 0.0f;
                    [unroll] for (int dy = 0; dy <= 1; ++dy)
                    {
                        const uint iy = (dy != 0) ? y1 : y0;
                        const float wy = (dy != 0) ? ty : (1.0f - ty);
                        const float pyL = (gy > 1u) ? ((float(iy) / float(gy - 1u) * 2.0f - 1.0f) * usableHalf.y) : 0.0f;
                        [unroll] for (int dx = 0; dx <= 1; ++dx)
                        {
                            const uint ix = (dx != 0) ? x1 : x0;
                            const float wx = (dx != 0) ? tx : (1.0f - tx);
                            const float pxL = (gx > 1u) ? ((float(ix) / float(gx - 1u) * 2.0f - 1.0f) * usableHalf.x) : 0.0f;

                            const uint pIdx = baseIdx + (iz * gy + iy) * gx + ix;
                            const GpuGIProbeIrradiance pr = u_GIProbeGrid[pIdx];
                            const float3 probeWorld = vol.CenterBlend.xyz + rotCol0 * pxL + rotCol1 * pyL + rotCol2 * pzL;
                            const float3 toProbe = probeWorld - biasedPos;
                            const float dist = length(toProbe);
                            const float3 dirToProbe = (dist > 1e-4f) ? (toProbe / dist) : N;

                            const float wTri = max(wx * wy * wz, 1e-4f);
                            const float backDot = saturate(dot(dirToProbe, N) * 0.5f + 0.5f);
                            const float wBack = backDot * backDot + 0.06f;
                            const float wCheb = EvaluateChebyshevWeight(pr, -dirToProbe, dist);
                            const float wValid = (pr.DepthPos.w > 0.42f) ? 0.02f : 1.0f;
                            const float pw = max(wTri * wBack * wCheb * wValid, 1e-6f);

                            float sv;
                            const float3 irr = SampleAmbientCubeProbe(pIdx, N, sv);
                            cellIrr += irr * pw;
                            cellSky += sv * pw;
                            cellW += pw;
                        }
                    }
                }
                float3 volIrr = (cellW > 1e-6f ? (cellIrr / cellW) : float3(0.0f, 0.0f, 0.0f)) * intensity;
                float volSky = cellW > 1e-6f ? (cellSky / cellW) : 1.0f;

                float3 artTint = lerp(vol.GroundFlags.rgb, vol.SkyTintOffset.rgb, upHemisphere);
                volIrr = volIrr * lerp(float3(1.0f, 1.0f, 1.0f), clamp(artTint * 1.4f, 0.5f, 1.5f), 0.25f);

                bakedAccum += volIrr * w;
                skyVisAccum += volSky * w;
                weightSum += w;
            }
            else
            {
                const float normY = saturate(localPos.y / halfExt.y * 0.5f + 0.5f);
                const float verticalBlend = saturate(lerp(upHemisphere, normY, 0.35f));
                const float3 probeIrr = lerp(vol.GroundFlags.rgb, vol.SkyTintOffset.rgb, verticalBlend) * intensity;
                bakedAccum += probeIrr * w;
                skyVisAccum += 0.65f * w;
                weightSum += w;
            }
        }

        if (weightSum > 1e-4f)
        {
            const float volWeight = saturate(weightSum);
            const float3 avgBaked = bakedAccum / weightSum;
            const float avgSkyVis = saturate(skyVisAccum / weightSum);
            const float3 occludedSky = skyIrr * lerp(0.18f, 1.0f, avgSkyVis);
            skyIrr = lerp(skyIrr, occludedSky * 0.30f + avgBaked * 0.85f, volWeight);
            return max(skyIrr, float3(0.0f, 0.0f, 0.0f));
        }
    }

    if (u_Light.GIProbeBounceColor[1].w > 0.5f && u_Light.GIProbeVolumeBounds[1].w > 0.0f)
    {
        const float3 center = u_Light.GIProbeVolumeBounds[0].xyz;
        const float blendDist = max(u_Light.GIProbeVolumeBounds[0].w, 1e-4f);
        const float3 halfExt = max(u_Light.GIProbeVolumeBounds[1].xyz, float3(1e-4f, 1e-4f, 1e-4f));
        const float bounceIntensity = u_Light.GIProbeVolumeBounds[1].w;

        const float3 localOffset = worldPos - center;
        const float3 excess = max(abs(localOffset) - halfExt, float3(0.0f, 0.0f, 0.0f));
        const float outsideDist = length(excess);
        if (outsideDist < blendDist)
        {
            const float t = saturate(outsideDist / blendDist);
            const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));
            const float normY = saturate(localOffset.y / halfExt.y * 0.5f + 0.5f);
            const float verticalBlend = saturate(lerp(upHemisphere, normY, 0.35f));
            const float3 probeIrr = lerp(u_Light.GIProbeBounceColor[1].rgb, u_Light.GIProbeBounceColor[0].rgb, verticalBlend) * bounceIntensity;
            skyIrr = lerp(skyIrr, skyIrr * 0.35f + probeIrr, w);
        }
    }

    return max(skyIrr, float3(0.0f, 0.0f, 0.0f));
}

float3 ApplyAcesTonemap(float3 color)
{
    const float3 x = max(color, float3(0.0f, 0.0f, 0.0f));
    return saturate((x * (2.51f * x + float3(0.03f, 0.03f, 0.03f)))
        / (x * (2.43f * x + float3(0.59f, 0.59f, 0.59f)) + float3(0.14f, 0.14f, 0.14f)));
}

float2 OctWrap(float2 v)
{
    return (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
}

float2 OctEncodeNormal(float3 n)
{
    float3 v = dot(n, n) > 1e-10f ? normalize(n) : float3(0.0f, 1.0f, 0.0f);
    float invL1 = 1.0f / max(abs(v.x) + abs(v.y) + abs(v.z), 1e-6f);
    v *= invL1;
    if (v.z < 0.0f)
        v.xy = OctWrap(v.xy);
    return v.xy;
}

struct PS_OUTPUT
{
    [[vk::location(0)]] float4 Color : SV_Target0;
    [[vk::location(1)]] int EntityID : SV_Target1;
    [[vk::location(2)]] float4 GBuffer : SV_Target2;
    [[vk::location(3)]] float4 Albedo : SV_Target3;
};

[shader("fragment")]
PS_OUTPUT PSMain(PSInput input)
{
    float maxDist = u_Foliage.CullParams.x;
    float fadeRange = max(u_Foliage.CullParams.y, 1.0f);
    float dist = input.Params.x;

    if (dist > maxDist)
        discard;

    if (dist > (maxDist - fadeRange))
    {
        float fadeAlpha = 1.0f - (dist - (maxDist - fadeRange)) / fadeRange;
        if (fadeAlpha < input.Params.y)
            discard;
    }

    float typeIdx = input.Params.w;
    bool isRock = (typeIdx > 2.5f && typeIdx < 3.5f);

    float4 albedo = u_AlbedoTexture.Sample(input.TexCoord);
    if (!isRock && albedo.a < 0.20f)
        discard;

    const float3 worldPos = input.WorldPos;
    const float3 rawN = dot(input.Normal, input.Normal) > 1e-10f
        ? normalize(input.Normal) : float3(0.0f, 1.0f, 0.0f);
    const float3 toCam = u_Light.CameraPositionAO.xyz - worldPos;
    const float3 viewDirection = dot(toCam, toCam) > 1e-8f ? normalize(toCam) : float3(0.0f, 0.0f, 1.0f);

    // Orient double-sided vegetation normal toward viewer (backend-independent across GL/VK)
    const float3 geomN = (!isRock && dot(rawN, viewDirection) < 0.0f) ? -rawN : rawN;

    const float3 dpdx = ddx(worldPos);
    const float3 dpdy = ddy(worldPos);
    const float2 duvdx = ddx(input.TexCoord);
    const float2 duvdy = ddy(input.TexCoord);
    const float uvDet = duvdx.x * duvdy.y - duvdy.x * duvdx.y;
    const float uvSign = uvDet < 0.0f ? -1.0f : 1.0f;

    float3 rawTangent = (dpdx * duvdy.y - dpdy * duvdx.y) * uvSign;
    rawTangent = rawTangent - geomN * dot(rawTangent, geomN);
    if (dot(rawTangent, rawTangent) < 1e-12f)
    {
        const float3 axis = abs(geomN.y) < 0.99f
            ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
        rawTangent = cross(axis, geomN);
    }
    const float3 geomT = normalize(rawTangent);
    const float3 rawBitangent = (dpdy * duvdx.x - dpdx * duvdy.x) * uvSign;
    const float bitangentSign = dot(cross(geomN, geomT), rawBitangent) < 0.0f ? -1.0f : 1.0f;
    const float3 geomB = normalize(cross(geomN, geomT)) * bitangentSign;

    const float3 sampledNormal = u_NormalTexture.Sample(input.TexCoord).xyz * 2.0f - 1.0f;
    const float3 perturbedN = geomT * sampledNormal.x + geomB * sampledNormal.y + geomN * sampledNormal.z;
    float3 faceN = dot(perturbedN, perturbedN) > 1e-10f ? normalize(perturbedN) : geomN;
    if (!isRock && dot(faceN, viewDirection) < 0.0f)
        faceN = -faceN;

    const float rootAO = isRock ? 0.88f : lerp(0.40f, 1.0f, saturate(1.0f - input.TexCoord.y * 0.85f));
    const float leafThinness = isRock ? 0.0f : lerp(0.45f, 1.0f, saturate(1.0f - input.TexCoord.y * 0.80f));
    const float3 cleanAlbedo = max(albedo.rgb, float3(0.0f, 0.0f, 0.0f));

    const float3 frontGI = EvaluateEngineGIIrradiance(worldPos, faceN);
    const float3 diffuseIrradiance = isRock
        ? frontGI
        : (frontGI * 0.76f + EvaluateEngineGIIrradiance(worldPos, -faceN) * float3(0.24f, 0.24f, 0.14f));

    const float aoStrength = saturate(u_Light.CameraPositionAO.w);
    const float hemiCavityAO = clamp(faceN.y * 0.35f + 0.65f, 0.25f, 1.0f);
    const float rawAO = clamp(rootAO * lerp(1.0f, hemiCavityAO, aoStrength * 0.50f), 0.05f, 1.0f);
    const float3 multiBounceAO = float3(rawAO, rawAO, rawAO) + (1.0f - rawAO) * rawAO * cleanAlbedo * 0.45f;
    const float3 ambient = diffuseIrradiance * cleanAlbedo * multiBounceAO;

    float3 directLight = float3(0.0f, 0.0f, 0.0f);
    int cascadeIndex = -1;
    const uint ssboLightCount = min((u_Light.LightCounts.z >> 16u) & 0x1FFu, 256u);
    const float2 screenPos = input.Position.xy;

    if (ssboLightCount > 0u)
    {
        const uint4 clGridHdr = u_ClusterLightGrid[0];
        const bool useClustered = (clGridHdr.w != 0u) && (clGridHdr.x == 16u) && (clGridHdr.y == 9u) && (clGridHdr.z == 16u);
        uint4 clWord0 = uint4(0u, 0u, 0u, 0u);
        uint4 clWord1 = uint4(0u, 0u, 0u, 0u);
        uint iterCount = ssboLightCount;
        if (useClustered)
        {
            const uint4 clDepth = u_ClusterLightGrid[1];
            const uint4 clScreen = u_ClusterLightGrid[2];
            const uint4 clFwd = u_ClusterLightGrid[3];
            const float nearZ = max(asfloat(clDepth.x), 0.05f);
            const float invLogRange = asfloat(clDepth.z);
            const float invW = asfloat(clScreen.z);
            const float invH = asfloat(clScreen.w);
            const float3 camFwd = float3(asfloat(clFwd.x), asfloat(clFwd.y), asfloat(clFwd.z));
            const uint cx = min((uint)max(floor(screenPos.x * invW * 16.0f), 0.0f), 15u);
            const uint cy = min((uint)max(floor(screenPos.y * invH * 9.0f), 0.0f), 8u);
            const float linZ = max(dot(worldPos - u_Light.CameraPositionAO.xyz, camFwd), nearZ);
            const uint cz = min((uint)max(floor(log(max(linZ / nearZ, 1.0f)) * invLogRange * 16.0f), 0.0f), 15u);
            const uint cellBase = 4u + ((cz * 9u + cy) * 16u + cx) * 2u;
            clWord0 = u_ClusterLightGrid[cellBase + 0u];
            clWord1 = u_ClusterLightGrid[cellBase + 1u];
            iterCount = min(clWord0.x & 0xFFu, 31u);
        }

        for (uint slotIter = 0u; slotIter < iterCount; ++slotIter)
        {
            uint lightIndex = slotIter;
            if (useClustered)
            {
                const uint byteSlot = 1u + slotIter;
                const uint wIdx = byteSlot >> 2u;
                const uint shift = (byteSlot & 3u) * 8u;
                uint packedWord = 0u;
                if (wIdx == 0u)      packedWord = clWord0.x;
                else if (wIdx == 1u) packedWord = clWord0.y;
                else if (wIdx == 2u) packedWord = clWord0.z;
                else if (wIdx == 3u) packedWord = clWord0.w;
                else if (wIdx == 4u) packedWord = clWord1.x;
                else if (wIdx == 5u) packedWord = clWord1.y;
                else if (wIdx == 6u) packedWord = clWord1.z;
                else                 packedWord = clWord1.w;
                lightIndex = min((packedWord >> shift) & 0xFFu, ssboLightCount - 1u);
            }

            const GpuLightEx light = u_DynamicLights[lightIndex];
            const float lightType = light.PositionType.w;

            if (lightType > 2.5f)
            {
                directLight += EvaluateFoliageAreaLight(light, worldPos, faceN, viewDirection, cleanAlbedo, leafThinness, isRock) * rootAO;
                continue;
            }

            float3 toLight = float3(0.0f, 1.0f, 0.0f);
            float attenuation = 1.0f;
            float visibility = 1.0f;

            if (lightType > 0.5f && lightType < 1.5f)
            {
                const float3 rawDir = light.DirectionRange.xyz;
                toLight = dot(rawDir, rawDir) > 1e-10f ? -normalize(rawDir) : float3(0.0f, 1.0f, 0.0f);
                if (light.Extra0.z >= -0.5f && (u_Light.ShadowParams.x > 0.5f || (u_Light.LightCounts.z & 0x100u) != 0u))
                {
                    int cIndex = -1;
                    const float shadowVis = SampleDirectionalShadow(worldPos, faceN, toLight, screenPos, isRock, cIndex);
                    if (u_Light.ShadowParams.x > 0.5f)
                        visibility = shadowVis;
                    if (cIndex >= 0)
                        cascadeIndex = cIndex;
                }
            }
            else if (lightType > 1.5f)
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float lDist = length(offset);
                const float range = max(light.DirectionRange.w, 1e-4f);
                if (lDist >= range)
                    continue;
                toLight = lDist > 1e-5f ? offset / lDist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - lDist / range);
                attenuation = falloff * falloff;

                const float3 spotDir = dot(light.DirectionRange.xyz, light.DirectionRange.xyz) > 1e-10f
                    ? normalize(light.DirectionRange.xyz) : float3(0.0f, -1.0f, 0.0f);
                const float cosAngle = dot(spotDir, -toLight);
                const float sf = saturate((cosAngle - light.Extra0.y) / max(light.Extra0.x - light.Extra0.y, 1e-4f));
                attenuation *= sf * sf;
                if (attenuation <= 1e-5f)
                    continue;

                const int shadowSlot = (int)round(light.Extra0.z);
                if (shadowSlot >= 0 && u_Light.ShadowParams.x > 0.5f)
                    visibility = SampleLocalSpotShadow(shadowSlot, worldPos, faceN, toLight, screenPos, isRock);
            }
            else
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float lDist = length(offset);
                const float range = max(light.DirectionRange.w, 1e-4f);
                if (lDist >= range)
                    continue;
                toLight = lDist > 1e-5f ? offset / lDist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - lDist / range);
                attenuation = falloff * falloff;

                const int pointShadowSlot = (int)round(light.Extra0.z);
                if (pointShadowSlot >= 0 && u_Light.ShadowParams.x > 0.5f)
                    visibility = SampleLocalPointShadow(pointShadowSlot, light.PositionType.xyz, worldPos, faceN, toLight, screenPos, isRock);
            }

            const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
            directLight += EvaluateFoliageDirect(faceN, viewDirection, toLight, cleanAlbedo, radiance, leafThinness, isRock) * rootAO;
        }
    }
    else
    {
        const uint lightCount = min(u_Light.LightCounts.x + u_Light.LightCounts.y + u_Light.LightCounts.w, 8u);
        for (uint i = 0u; i < lightCount; ++i)
        {
            const Light light = u_Light.Lights[i];
            const float lightType = light.PositionType.w;
            float3 toLight = float3(0.0f, 1.0f, 0.0f);
            float attenuation = 1.0f;
            float visibility = 1.0f;

            if (lightType > 0.5f && lightType < 1.5f)
            {
                const float3 rawDir = light.DirectionRange.xyz;
                toLight = dot(rawDir, rawDir) > 1e-10f ? -normalize(rawDir) : float3(0.0f, 1.0f, 0.0f);
                if (u_Light.ShadowParams.x > 0.5f || (u_Light.LightCounts.z & 0x100u) != 0u)
                {
                    int cIndex = -1;
                    const float shadowVis = SampleDirectionalShadow(worldPos, faceN, toLight, screenPos, isRock, cIndex);
                    if (u_Light.ShadowParams.x > 0.5f)
                        visibility = shadowVis;
                    if (cIndex >= 0)
                        cascadeIndex = cIndex;
                }
            }
            else if (lightType > 1.5f)
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float lDist = length(offset);
                toLight = lDist > 1e-5f ? offset / lDist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - lDist / max(light.DirectionRange.w, 1e-4f));
                attenuation = falloff * falloff;
                const float3 rawSpotDir = light.DirectionRange.xyz;
                const float3 spotDir = dot(rawSpotDir, rawSpotDir) > 1e-10f
                    ? normalize(rawSpotDir) : float3(0.0f, -1.0f, 0.0f);
                const float cosAngle = dot(spotDir, -toLight);
                const float sf = saturate((cosAngle - light.SpotAngles.y) / max(light.SpotAngles.x - light.SpotAngles.y, 1e-4f));
                attenuation *= sf * sf;
            }
            else
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float lDist = length(offset);
                toLight = lDist > 1e-5f ? offset / lDist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - lDist / max(light.DirectionRange.x, 1e-4f));
                attenuation = falloff * falloff;
            }

            if (attenuation > 0.0f)
            {
                const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
                directLight += EvaluateFoliageDirect(faceN, viewDirection, toLight, cleanAlbedo, radiance, leafThinness, isRock) * rootAO;
            }
        }
    }

    if ((u_Light.LightCounts.z & 0x100u) != 0u && cascadeIndex < 0)
    {
        [unroll] for (int c = 0; c < 4; ++c)
        {
            float4 sp = mul(u_Light.ShadowViewProjections[c], float4(worldPos, 1.0f));
            float3 pr = sp.xyz / max(sp.w, 1e-5f);
            float2 uv = pr.xy * 0.5f + 0.5f;
            float d = ((u_Light.LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
            if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f && d >= 0.0f && d <= 1.0f)
            {
                cascadeIndex = c;
                break;
            }
        }
    }

    float3 finalColor = ambient + directLight;

    if ((u_Light.LightCounts.z & 0x100u) != 0u && cascadeIndex >= 0)
    {
        float3 cascadeTints[4] = {
            float3(1.0f, 0.25f, 0.25f),
            float3(0.25f, 1.0f, 0.25f),
            float3(0.25f, 0.5f, 1.0f),
            float3(1.0f, 1.0f, 0.25f)
        };
        finalColor *= cascadeTints[clamp(cascadeIndex, 0, 3)];
    }

    PS_OUTPUT output;
    if (u_Light.SkyIrradianceSH[2].w > 1.5f)
    {
        output.Color = float4(max(finalColor, float3(0.0f, 0.0f, 0.0f)), albedo.a);
    }
    else
    {
        if (u_Light.SkyIrradianceSH[2].w > 0.5f)
            finalColor = ApplyAcesTonemap(finalColor);
        finalColor = pow(saturate(finalColor), 1.0f / 2.2f);
        output.Color = float4(finalColor, albedo.a);
    }
    output.EntityID = -1;
    output.GBuffer = float4(OctEncodeNormal(faceN), isRock ? 0.85f : 0.70f, 0.0f);
    output.Albedo = float4(sqrt(saturate(cleanAlbedo)), 1.0f);
    return output;
}
