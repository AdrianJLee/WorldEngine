// ==========================================
// WorldEngine Next-Gen Commercial Landscape PBR Shader
// ==========================================
//  - Set 0: Global Camera / Light / CSM / Clustered Forward+ / Local Shadows / DDGI Probes
//           (matches Renderer::GetGlobalDescriptorSetLayout)
//  - Set 1: Per-Terrain Object Uniforms (binding 1: TerrainUniforms 160B std140)
//  - Set 2: 4-Layer PBR Surface Textures (bindings 4..7: Albedo, bindings 8..11: Normal)

struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 a_SplatWeights : SPLATWEIGHTS;
    [[vk::location(4)]] float a_Hole : HOLE;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 v_Normal : NORMAL;
    [[vk::location(1)]] float3 v_WorldPosition : POSITION1;
    [[vk::location(2)]] float2 v_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 v_SplatWeights : SPLATWEIGHTS;
    [[vk::location(4)]] nointerpolation float v_Hole : HOLE;
    [[vk::location(5)]] nointerpolation float v_EntityId : ENTITYID;
};

struct PS_OUTPUT
{
    [[vk::location(0)]] float4 Color : SV_Target0;
    [[vk::location(1)]] int EntityID : SV_Target1;
    [[vk::location(2)]] float4 GBuffer : SV_Target2;
    [[vk::location(3)]] float4 Albedo : SV_Target3;
};

// ==========================================
// Set 0: Global Descriptors
// ==========================================
[[vk::binding(0, 0)]] cbuffer CameraUniforms
{
    float4x4 u_ViewProjection;
};

struct GpuLight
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

[[vk::binding(2, 0)]] cbuffer LightUniforms
{
    float4x4 u_ShadowViewProjections[4];
    float4 u_CascadeSplits;
    float4 u_ShadowParams;
    float4 u_Ambient;
    uint4 u_LightCounts;
    GpuLight u_Lights[8];
    float4 u_CameraPositionAO;
    float4 u_SkyIrradianceSH[3];
    float4 u_GIProbeVolumeBounds[2];
    float4 u_GIProbeBounceColor[2];
};

[[vk::binding(3, 0)]] Sampler2D u_ShadowMap;

[[vk::binding(6, 0)]] cbuffer LocalShadowUniforms
{
    float4x4 u_LocalShadowVPs[16];
    float4 u_LocalShadowParams[16];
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

[[vk::binding(7, 0)]] StructuredBuffer<uint4> u_ClusterLightGrid;
[[vk::binding(12, 0)]] StructuredBuffer<GpuLightEx> u_DynamicLights;
[[vk::binding(13, 0)]] Sampler2D u_LocalShadowAtlas;
[[vk::binding(14, 0)]] StructuredBuffer<GpuGIProbeVolume> u_GIProbeVolumes;
[[vk::binding(15, 0)]] StructuredBuffer<GpuGIProbeIrradiance> u_GIProbeGrid;

// ==========================================
// Set 1: Per-Terrain Object Uniforms
// ==========================================
[[vk::binding(1, 1)]] cbuffer TerrainUniforms
{
    float4x4 u_Model;
    float4 u_LayerTiling01;         // xy = Layer 0 tiling, zw = Layer 1 tiling
    float4 u_LayerTiling23;         // xy = Layer 2 tiling, zw = Layer 3 tiling
    float4 u_LayerRoughnessMetallic;// x,y,z,w = Roughness for layers 0..3
    float4 u_SlopeParams;           // x = slopeThreshold (0.707), y = slopeBlendRange (0.15), z = rockLayerIndex (2.0), w = holeCutoutEnabled (1.0)
    float4 u_TerrainParams;         // x = receiveShadow, y = entityId, zw = reserved
    float4 u_CameraPosition;        // xyz = camera world position, w = 1.0
};

// ==========================================
// Set 2: 4-Layer Terrain PBR Surface Textures
// ==========================================
[[vk::binding(4, 2)]] Sampler2D u_Layer0Texture;
[[vk::binding(5, 2)]] Sampler2D u_Layer1Texture;
[[vk::binding(6, 2)]] Sampler2D u_Layer2Texture;
[[vk::binding(7, 2)]] Sampler2D u_Layer3Texture;

[[vk::binding(8, 2)]] Sampler2D u_Layer0Normal;
[[vk::binding(9, 2)]] Sampler2D u_Layer1Normal;
[[vk::binding(10, 2)]] Sampler2D u_Layer2Normal;
[[vk::binding(11, 2)]] Sampler2D u_Layer3Normal;

float3 UnpackNormal(float4 rawNormal)
{
    float3 n = rawNormal.xyz * 2.0f - 1.0f;
    n.z = sqrt(max(0.0f, 1.0f - dot(n.xy, n.xy)));
    return normalize(n);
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

float SampleCascadePCSS(int cascade, float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos)
{
    const float cosTheta = saturate(dot(normal, toLightDirection));
    const float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    const float3 normalOffsetPos = worldPosition + normal * (sinTheta * 0.018f * (1.0f + float(cascade) * 0.85f));

    const float4 shadowPosition = mul(u_ShadowViewProjections[cascade], float4(normalOffsetPos, 1.0f));
    const float3 projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
    const float2 localUV = projected.xy * 0.5f + 0.5f;
    const float depth = ((u_LightCounts.z & 1u) > 0u) ? (projected.z * 0.5f + 0.5f) : projected.z;
    if (localUV.x < 0.0f || localUV.x > 1.0f || localUV.y < 0.0f || localUV.y > 1.0f || depth <= 0.0f || depth >= 1.0f)
        return 1.0f;

    const float2 quadOffset = float2(float(cascade % 2) * 0.5f, float(cascade / 2) * 0.5f);
    const float2 atlasUV = quadOffset + localUV * 0.5f;
    const float texelStep = u_ShadowParams.w / max(u_ShadowParams.z, 1.0f);
    const float2 texel = float2(texelStep, texelStep);
    const float2 minUV = quadOffset + texel * 1.5f;
    const float2 maxUV = quadOffset + float2(0.5f, 0.5f) - texel * 1.5f;

    const float cascadeBiasScale = 1.0f + float(cascade) * 0.45f;
    const float biasBase = max(u_ShadowParams.y, 0.0018f) * cascadeBiasScale;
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

float SampleDirectionalShadow(float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos, out int outCascadeIndex)
{
    outCascadeIndex = -1;
    int matchedCascade = -1;
    float2 matchedUV = float2(0.0f, 0.0f);

    [unroll] for (int c = 0; c < 4; ++c)
    {
        const float4 sp = mul(u_ShadowViewProjections[c], float4(worldPosition, 1.0f));
        const float3 pr = sp.xyz / max(sp.w, 1e-5f);
        const float2 uv = pr.xy * 0.5f + 0.5f;
        const float d = ((u_LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
        if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f && d >= 0.0f && d <= 1.0f)
        {
            matchedCascade = c;
            matchedUV = uv;
            break;
        }
    }

    if (matchedCascade < 0)
        return 1.0f;

    outCascadeIndex = matchedCascade;
    float shadow = SampleCascadePCSS(matchedCascade, worldPosition, normal, toLightDirection, screenPos);

    if (matchedCascade < 3)
    {
        const float edgeDist = min(min(matchedUV.x, 1.0f - matchedUV.x), min(matchedUV.y, 1.0f - matchedUV.y));
        if (edgeDist < 0.12f)
        {
            const float nextShadow = SampleCascadePCSS(matchedCascade + 1, worldPosition, normal, toLightDirection, screenPos);
            shadow = lerp(nextShadow, shadow, smoothstep(0.0f, 0.12f, edgeDist));
        }
    }
    return shadow;
}

float SampleLocalSpotShadow(int slotIndex, float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos)
{
    if (slotIndex < 0 || slotIndex > 15)
        return 1.0f;
    const float4 params = u_LocalShadowParams[slotIndex];
    if (params.w < 0.5f)
        return 1.0f;

    const float cosTheta = saturate(dot(normal, toLightDirection));
    const float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    const float3 normalOffsetPos = worldPosition + normal * (sinTheta * 0.010f);

    const float4 sp = mul(u_LocalShadowVPs[slotIndex], float4(normalOffsetPos, 1.0f));
    if (sp.w <= 1e-5f)
        return 1.0f;
    const float3 pr = sp.xyz / sp.w;
    const float2 localUV = pr.xy * 0.5f + 0.5f;
    const float depth = ((u_LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
    if (localUV.x <= 0.0f || localUV.x >= 1.0f || localUV.y <= 0.0f || localUV.y >= 1.0f || depth <= 0.0f || depth >= 1.0f)
        return 1.0f;

    const float tileScale = (params.z > 0.05f) ? params.z : 0.25f;
    const float2 quadOffset = params.xy;
    const float2 atlasUV = quadOffset + localUV * tileScale;
    const float2 texel = float2(1.0f / max(u_ShadowParams.z, 1.0f), 1.0f / max(u_ShadowParams.z, 1.0f));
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
float SampleLocalPointShadow(int baseSlot, float3 lightPos, float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos)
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
    return SampleLocalSpotShadow(baseSlot + face, worldPosition, normal, toLightDirection, screenPos);
}

float Pow5(float value)
{
    const float clamped = saturate(value);
    const float sq = clamped * clamped;
    return sq * sq * clamped;
}

// Analytical GGX split-sum directional albedo approximation (Lazarov 2013)
float2 ApproxGgxEnvBrdf(float NdotV, float roughness)
{
    const float4 c0 = float4(-1.0f, -0.0275f, -0.572f, 0.022f);
    const float4 c1 = float4( 1.0f,  0.0425f,  1.04f, -0.04f);
    const float4 r = roughness * c0 + c1;
    const float a004 = min(r.x * r.x, exp2(-9.28f * NdotV)) * r.x + r.y;
    return max(float2(-1.04f, 1.04f) * a004 + r.zw, float2(0.0f, 0.0f));
}

// Fdez-Aguera (2019) / Turquin Multi-Scattering GGX Direct PBR BRDF
float3 EvaluateMultiScatterGGX(float3 N, float3 V, float3 L, float3 albedo, float metallic, float roughness, float3 F0, float3 radiance)
{
    const float kPi = 3.14159265f;
    const float NdotV = max(dot(N, V), 1e-4f);
    const float NdotL = max(dot(N, L), 0.0f);
    if (NdotL <= 0.0f)
        return float3(0.0f, 0.0f, 0.0f);

    const float3 halfRaw = V + L;
    const float3 H = dot(halfRaw, halfRaw) > 1e-10f ? normalize(halfRaw) : N;
    const float NdotH = max(dot(N, H), 0.0f);
    const float HdotV = max(dot(H, V), 0.0f);

    const float alpha = roughness * roughness;
    const float alpha2 = alpha * alpha;
    const float denomD = NdotH * NdotH * (alpha2 - 1.0f) + 1.0f;
    const float D = alpha2 / max(kPi * denomD * denomD, 1e-12f);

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

    const float3 kD = saturate(float3(1.0f, 1.0f, 1.0f) - F * energyComp) * (1.0f - metallic);
    const float3 diffuse = kD * albedo / kPi;

    return (diffuse + specular) * radiance * NdotL;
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

// Analytical Hill/Heitz GGX LTC inverse transform matrix M^-1(roughness, NdotV)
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

float3 EvaluateAreaLight(GpuLightEx light, float3 worldPos, float3 N, float3 V, float3 albedo, float metallic, float roughness, float3 F0)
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
    const float3 diffuse = ((1.0f - metallic) * albedo) * emission * diffFactor;

    float3 specular = float3(0.0f, 0.0f, 0.0f);
    if (specScale > 0.001f)
    {
        const float3x3 minv = BuildGgxLtcInvMatrix(roughness, NdotV);
        const float specFactor = LtcEvaluateClippedQuad(mul(minv, lp0), mul(minv, lp1), mul(minv, lp2), mul(minv, lp3), true);
        const float2 brdfV = ApproxGgxEnvBrdf(NdotV, roughness);
        const float Ess = clamp(brdfV.x + brdfV.y, 0.05f, 1.0f);
        const float3 energyComp = float3(1.0f, 1.0f, 1.0f) + F0 * (1.0f / Ess - 1.0f);
        const float3 F_ltc = (F0 + (float3(1.0f, 1.0f, 1.0f) - F0) * Pow5(1.0f - NdotV) * (1.0f - roughness * 0.55f)) * energyComp;
        specular = F_ltc * emission * (specFactor * specScale * 1.15f);
    }

    return max(diffuse + specular, float3(0.0f, 0.0f, 0.0f));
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
    float3 skyIrr = lerp(u_SkyIrradianceSH[2].rgb, u_SkyIrradianceSH[0].rgb, upHemisphere)
        + u_SkyIrradianceSH[1].rgb * (horizonWeight * 0.45f);

    if (u_LightCounts.x > 0u)
    {
        const float3 rawSunDir = u_Lights[0].DirectionRange.xyz;
        const float3 sunDir = dot(rawSunDir, rawSunDir) > 1e-10f
            ? normalize(rawSunDir)
            : float3(0.0f, -1.0f, 0.0f);
        const float3 toSun = -sunDir;
        const float forwardScatter = saturate(dot(N, toSun) * 0.5f + 0.5f);
        const float bounceLobe = saturate(dot(N, float3(-toSun.x, abs(toSun.y), -toSun.z)));
        const float3 sunCol = u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f);
        skyIrr += sunCol * (forwardScatter * 0.06f + bounceLobe * 0.04f) * u_SkyIrradianceSH[1].w;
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

    if (u_GIProbeBounceColor[1].w > 0.5f && u_GIProbeVolumeBounds[1].w > 0.0f)
    {
        const float3 center = u_GIProbeVolumeBounds[0].xyz;
        const float blendDist = max(u_GIProbeVolumeBounds[0].w, 1e-4f);
        const float3 halfExt = max(u_GIProbeVolumeBounds[1].xyz, float3(1e-4f, 1e-4f, 1e-4f));
        const float bounceIntensity = u_GIProbeVolumeBounds[1].w;

        const float3 localOffset = worldPos - center;
        const float3 excess = max(abs(localOffset) - halfExt, float3(0.0f, 0.0f, 0.0f));
        const float outsideDist = length(excess);
        if (outsideDist < blendDist)
        {
            const float t = saturate(outsideDist / blendDist);
            const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));
            const float normY = saturate(localOffset.y / halfExt.y * 0.5f + 0.5f);
            const float verticalBlend = saturate(lerp(upHemisphere, normY, 0.35f));
            const float3 probeIrr = lerp(u_GIProbeBounceColor[1].rgb, u_GIProbeBounceColor[0].rgb, verticalBlend) * bounceIntensity;
            skyIrr = lerp(skyIrr, skyIrr * 0.35f + probeIrr, w);
        }
    }

    return max(skyIrr, float3(0.0f, 0.0f, 0.0f));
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

float3 ApplyAcesTonemap(float3 color)
{
    const float3 x = max(color, float3(0.0f, 0.0f, 0.0f));
    return saturate((x * (2.51f * x + float3(0.03f, 0.03f, 0.03f)))
        / (x * (2.43f * x + float3(0.59f, 0.59f, 0.59f)) + float3(0.14f, 0.14f, 0.14f)));
}
// ==========================================
// Main Landscape Pass
// ==========================================

VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    float4 worldPos = mul(u_Model, float4(input.a_Position, 1.0f));
    output.v_WorldPosition = worldPos.xyz;
    output.Position = mul(u_ViewProjection, worldPos);

    output.v_Normal = normalize(mul((float3x3)u_Model, input.a_Normal));
    output.v_TexCoord = input.a_TexCoord;
    output.v_SplatWeights = input.a_SplatWeights;
    output.v_Hole = input.a_Hole;
    output.v_EntityId = u_TerrainParams.y;
    return output;
}

PS_OUTPUT PSMain(VS_OUTPUT input)
{
    PS_OUTPUT output;

    if (u_SlopeParams.w > 0.5f && input.v_Hole > 0.5f)
        discard;

    float2 wp = input.v_WorldPosition.xz;
    float organicWarp1 = sin(wp.x * 0.35f + wp.y * 0.22f) * cos(wp.y * 0.31f - wp.x * 0.18f);
    float organicWarp2 = cos(wp.x * 0.85f - wp.y * 0.65f) * sin(wp.y * 0.75f + wp.x * 0.45f);
    float organicJitter = (organicWarp1 * 0.6f + organicWarp2 * 0.4f) * 0.08f;

    float2 uv0 = input.v_TexCoord * u_LayerTiling01.xy;
    float2 uv1 = input.v_TexCoord * u_LayerTiling01.zw;
    float2 uv2 = input.v_TexCoord * u_LayerTiling23.xy;
    float2 uv3 = input.v_TexCoord * u_LayerTiling23.zw;

    float4 col0 = u_Layer0Texture.Sample(uv0);
    float4 macro0 = u_Layer0Texture.Sample(uv0 * 0.23f + float2(0.41f, 0.63f));
    float3 c0 = lerp(pow(saturate(col0.rgb), 2.2f), pow(saturate(macro0.rgb), 2.2f), 0.30f);

    float3 c1 = pow(saturate(u_Layer1Texture.Sample(uv1).rgb), 2.2f);
    float3 c2 = pow(saturate(u_Layer2Texture.Sample(uv2).rgb), 2.2f);

    float4 col3 = u_Layer3Texture.Sample(uv3);
    float4 macro3 = u_Layer3Texture.Sample(uv3 * 0.19f + float2(0.28f, 0.74f));
    float3 c3 = lerp(pow(saturate(col3.rgb), 2.2f), pow(saturate(macro3.rgb), 2.2f), 0.25f);

    float3 n0 = UnpackNormal(u_Layer0Normal.Sample(uv0));
    float3 n1 = UnpackNormal(u_Layer1Normal.Sample(uv1));
    float3 n2 = UnpackNormal(u_Layer2Normal.Sample(uv2));
    float3 n3 = UnpackNormal(u_Layer3Normal.Sample(uv3));

    float4 rawWeights = saturate(input.v_SplatWeights);
    rawWeights.x = saturate(rawWeights.x + organicJitter);
    rawWeights.y = saturate(rawWeights.y - organicJitter * 0.5f);
    float sumRaw = rawWeights.x + rawWeights.y + rawWeights.z + rawWeights.w;
    if (sumRaw > 0.0001f)
        rawWeights /= sumRaw;
    else
        rawWeights = float4(1.0f, 0.0f, 0.0f, 0.0f);

    float h0 = dot(c0, float3(0.299f, 0.587f, 0.114f));
    float h1 = dot(c1, float3(0.299f, 0.587f, 0.114f));
    float h2 = dot(c2, float3(0.299f, 0.587f, 0.114f));
    float h3 = dot(c3, float3(0.299f, 0.587f, 0.114f));

    float4 heightBlend = rawWeights * (float4(h0, h1, h2, h3) * 0.40f + 0.60f);
    heightBlend = pow(heightBlend, 2.5f);
    float sumBlend = heightBlend.x + heightBlend.y + heightBlend.z + heightBlend.w;
    float4 weights = (sumBlend > 0.0001f) ? (heightBlend / sumBlend) : rawWeights;

    float3 geomNormal = normalize(input.v_Normal);
    float upDot = saturate(dot(geomNormal, float3(0.0f, 1.0f, 0.0f)));
    float slopeThreshold = u_SlopeParams.x;
    float slopeBlendRange = max(u_SlopeParams.y, 0.001f);
    float rockFactor = saturate((slopeThreshold - upDot) / slopeBlendRange);

    if (rockFactor > 0.01f)
    {
        float3 triWeight = pow(abs(geomNormal), 5.0f);
        triWeight /= max(triWeight.x + triWeight.y + triWeight.z, 1e-4f);

        float2 uvX = input.v_WorldPosition.zy * 0.07f;
        float2 uvY = input.v_WorldPosition.xz * 0.07f;
        float2 uvZ = input.v_WorldPosition.xy * 0.07f;

        float3 rockColX = pow(saturate(u_Layer2Texture.Sample(uvX).rgb), 2.2f);
        float3 rockColY = pow(saturate(u_Layer2Texture.Sample(uvY).rgb), 2.2f);
        float3 rockColZ = pow(saturate(u_Layer2Texture.Sample(uvZ).rgb), 2.2f);
        float3 rockTriAlbedo = rockColX * triWeight.x + rockColY * triWeight.y + rockColZ * triWeight.z;

        float3 rockNormX = UnpackNormal(u_Layer2Normal.Sample(uvX));
        float3 rockNormY = UnpackNormal(u_Layer2Normal.Sample(uvY));
        float3 rockNormZ = UnpackNormal(u_Layer2Normal.Sample(uvZ));
        float3 rockTriNormal = normalize(rockNormX * triWeight.x + rockNormY * triWeight.y + rockNormZ * triWeight.z);

        c2 = lerp(c2, rockTriAlbedo, rockFactor);
        n2 = lerp(n2, rockTriNormal, rockFactor);

        weights.x *= (1.0f - rockFactor);
        weights.y *= (1.0f - rockFactor);
        weights.w *= (1.0f - rockFactor);
        weights.z = weights.z * (1.0f - rockFactor) + rockFactor;

        float finalSum = weights.x + weights.y + weights.z + weights.w;
        if (finalSum > 1e-4f)
            weights /= finalSum;
    }

    float3 albedo = c0 * weights.x + c1 * weights.y + c2 * weights.z + c3 * weights.w;

    float macroLuma = 1.0f + (sin(input.v_WorldPosition.x * 0.012f) * cos(input.v_WorldPosition.z * 0.012f)) * 0.08f;
    albedo *= macroLuma;

    float roughness = dot(u_LayerRoughnessMetallic, weights);
    float metallic = 0.0f;

    float3 tangent = normalize(float3(1.0f, 0.0f, 0.0f) - geomNormal * geomNormal.x);
    if (dot(tangent, tangent) < 1e-4f)
        tangent = float3(1.0f, 0.0f, 0.0f);
    float3 bitangent = normalize(cross(geomNormal, tangent));
    float3x3 TBN = float3x3(tangent, bitangent, geomNormal);

    float3 blendedTangentNormal = normalize(n0 * weights.x + n1 * weights.y + n2 * weights.z + n3 * weights.w);
    float3 worldNormal = normalize(mul(blendedTangentNormal, TBN));

    const float3 worldPos = input.v_WorldPosition;
    const float3 N = dot(worldNormal, worldNormal) > 1e-10f ? normalize(worldNormal) : float3(0.0f, 1.0f, 0.0f);
    const float3 camPos = (u_CameraPosition.w > 0.5f) ? u_CameraPosition.xyz : u_CameraPositionAO.xyz;
    const float3 toCam = camPos - worldPos;
    const float3 viewDirection = dot(toCam, toCam) > 1e-8f ? normalize(toCam) : float3(0.0f, 1.0f, 0.0f);

    const float clampedRoughness = clamp(roughness, 0.04f, 1.0f);
    const float3 cleanAlbedo = max(albedo, float3(0.0f, 0.0f, 0.0f));
    const float3 F0 = lerp(float3(0.04f, 0.04f, 0.04f), cleanAlbedo, metallic);
    const float NdotV = max(dot(N, viewDirection), 1e-4f);

    // Fdez-Aguera Multi-Scattering GGX Energy Compensation for Indirect IBL
    const float2 brdfIbl = ApproxGgxEnvBrdf(NdotV, clampedRoughness);
    const float3 FssEss = F0 * brdfIbl.x + float3(brdfIbl.y, brdfIbl.y, brdfIbl.y);
    const float EssIbl = saturate(brdfIbl.x + brdfIbl.y);
    const float EmsIbl = saturate(1.0f - EssIbl);
    const float3 FavgIbl = F0 + (float3(1.0f, 1.0f, 1.0f) - F0) * (1.0f / 21.0f);
    const float3 FmsEms = FssEss * FavgIbl * EmsIbl / max(float3(1.0f, 1.0f, 1.0f) - FavgIbl * EmsIbl, float3(1e-4f, 1e-4f, 1e-4f));
    const float3 totalSpecWeight = saturate(FssEss + FmsEms);
    const float3 kD_ibl = saturate(float3(1.0f, 1.0f, 1.0f) - totalSpecWeight) * (1.0f - metallic);

    const float3 diffuseIrradiance = EvaluateEngineGIIrradiance(worldPos, N);

    const float aoStrength = saturate(u_CameraPositionAO.w);
    const float hemiCavityAO = clamp(N.y * 0.35f + 0.65f, 0.25f, 1.0f);
    const float3 dNdx = ddx(N);
    const float3 dNdy = ddy(N);
    const float curvature = saturate((length(dNdx) + length(dNdy)) * 0.60f);
    const float curvatureAO = 1.0f - curvature * 0.25f;
    const float rawAO = clamp(lerp(1.0f, hemiCavityAO * curvatureAO, aoStrength * 0.65f), 0.05f, 1.0f);
    const float3 multiBounceAO = float3(rawAO, rawAO, rawAO) + (1.0f - rawAO) * rawAO * cleanAlbedo * 0.45f;

    const float3 R = reflect(-viewDirection, N);
    float3 reflEnvIrr = EvaluateEngineGIIrradiance(worldPos, R);
    const float horizonBand = pow(saturate(1.0f - abs(R.y)), lerp(6.0f, 1.5f, clampedRoughness));
    reflEnvIrr += u_SkyIrradianceSH[1].rgb * (horizonBand * (1.0f - clampedRoughness) * 0.45f);
    if (u_LightCounts.x > 0u)
    {
        const float3 sunDirRefl = dot(u_Lights[0].DirectionRange.xyz, u_Lights[0].DirectionRange.xyz) > 1e-10f
            ? -normalize(u_Lights[0].DirectionRange.xyz) : float3(0.0f, 1.0f, 0.0f);
        const float sunLobeExp = lerp(96.0f, 4.0f, clampedRoughness * clampedRoughness);
        const float sunGlint = pow(saturate(dot(R, sunDirRefl)), sunLobeExp) * (1.0f - clampedRoughness * 0.85f);
        reflEnvIrr += u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f) * (sunGlint * 0.65f);
    }
    const float specOcclusion = saturate(pow(max(NdotV + rawAO, 1e-4f), clampedRoughness * clampedRoughness) - 1.0f + rawAO);
    const float envMipAtten = 1.0f - clampedRoughness * 0.72f;
    const float3 specularIBL = (u_SkyIrradianceSH[2].w > 2.5f)
        ? float3(0.0f, 0.0f, 0.0f)
        : (reflEnvIrr * totalSpecWeight * envMipAtten * specOcclusion * max(0.0f, u_SkyIrradianceSH[0].w));

    float3 litColor = kD_ibl * cleanAlbedo * diffuseIrradiance * multiBounceAO + specularIBL;

    int cascadeIndex = -1;
    const bool receiveShadow = (u_ShadowParams.x > 0.5f && u_TerrainParams.x > 0.5f);
    const uint ssboLightCount = min((u_LightCounts.z >> 16u) & 0x1FFu, 256u);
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
            const float linZ = max(dot(worldPos - u_CameraPositionAO.xyz, camFwd), nearZ);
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
                litColor += EvaluateAreaLight(light, worldPos, N, viewDirection, cleanAlbedo, metallic, clampedRoughness, F0);
                continue;
            }

            float3 toLight = float3(0.0f, 1.0f, 0.0f);
            float attenuation = 1.0f;
            float visibility = 1.0f;

            if (lightType > 0.5f && lightType < 1.5f)
            {
                const float3 rawDir = light.DirectionRange.xyz;
                toLight = dot(rawDir, rawDir) > 1e-10f ? -normalize(rawDir) : float3(0.0f, 1.0f, 0.0f);
                if (light.Extra0.z >= -0.5f && (receiveShadow || (u_LightCounts.z & 0x100u) != 0u))
                {
                    int cIndex = -1;
                    const float shadowVis = SampleDirectionalShadow(worldPos, N, toLight, screenPos, cIndex);
                    if (receiveShadow)
                        visibility = shadowVis;
                    if (cIndex >= 0)
                        cascadeIndex = cIndex;
                }
            }
            else if (lightType > 1.5f)
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float dist = length(offset);
                const float range = max(light.DirectionRange.w, 1e-4f);
                if (dist >= range)
                    continue;
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - dist / range);
                attenuation = falloff * falloff;

                const float3 spotDir = dot(light.DirectionRange.xyz, light.DirectionRange.xyz) > 1e-10f
                    ? normalize(light.DirectionRange.xyz) : float3(0.0f, -1.0f, 0.0f);
                const float cosAngle = dot(spotDir, -toLight);
                const float sf = saturate((cosAngle - light.Extra0.y) / max(light.Extra0.x - light.Extra0.y, 1e-4f));
                attenuation *= sf * sf;
                if (attenuation <= 1e-5f)
                    continue;

                const int shadowSlot = (int)round(light.Extra0.z);
                if (shadowSlot >= 0 && receiveShadow)
                    visibility = SampleLocalSpotShadow(shadowSlot, worldPos, N, toLight, screenPos);
            }
            else
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float dist = length(offset);
                const float range = max(light.DirectionRange.w, 1e-4f);
                if (dist >= range)
                    continue;
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - dist / range);
                attenuation = falloff * falloff;

                const int pointShadowSlot = (int)round(light.Extra0.z);
                if (pointShadowSlot >= 0 && receiveShadow)
                    visibility = SampleLocalPointShadow(pointShadowSlot, light.PositionType.xyz, worldPos, N, toLight, screenPos);
            }

            const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
            litColor += EvaluateMultiScatterGGX(N, viewDirection, toLight, cleanAlbedo, metallic, clampedRoughness, F0, radiance);
        }
    }
    else
    {
        const uint lightCount = min(u_LightCounts.x + u_LightCounts.y + u_LightCounts.w, 8u);
        for (uint lightIndex = 0u; lightIndex < lightCount; ++lightIndex)
        {
            const GpuLight light = u_Lights[lightIndex];
            const float lightType = light.PositionType.w;
            float3 toLight = float3(0.0f, 1.0f, 0.0f);
            float attenuation = 1.0f;
            float visibility = 1.0f;

            if (lightType > 0.5f && lightType < 1.5f)
            {
                const float3 rawDir = light.DirectionRange.xyz;
                toLight = dot(rawDir, rawDir) > 1e-10f ? -normalize(rawDir) : float3(0.0f, 1.0f, 0.0f);
                if (receiveShadow || (u_LightCounts.z & 0x100u) != 0u)
                {
                    int cIndex = -1;
                    const float shadowVis = SampleDirectionalShadow(worldPos, N, toLight, screenPos, cIndex);
                    if (receiveShadow)
                        visibility = shadowVis;
                    if (cIndex >= 0)
                        cascadeIndex = cIndex;
                }
            }
            else if (lightType > 1.5f)
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float distanceToLight = length(offset);
                toLight = distanceToLight > 1e-5f ? offset / distanceToLight : float3(0.0f, 0.0f, 0.0f);
                const float range = max(light.DirectionRange.w, 1e-4f);
                const float falloff = saturate(1.0f - distanceToLight / range);
                attenuation = falloff * falloff;

                const float3 rawSpotDir = light.DirectionRange.xyz;
                const float3 spotDir = dot(rawSpotDir, rawSpotDir) > 1e-10f
                    ? normalize(rawSpotDir) : float3(0.0f, -1.0f, 0.0f);
                const float cosAngle = dot(spotDir, -toLight);
                const float cosInner = light.SpotAngles.x;
                const float cosOuter = light.SpotAngles.y;
                const float spotFalloff = saturate((cosAngle - cosOuter) / max(cosInner - cosOuter, 1e-4f));
                attenuation *= spotFalloff * spotFalloff;
            }
            else
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float distanceToLight = length(offset);
                toLight = distanceToLight > 1e-5f ? offset / distanceToLight : float3(0.0f, 0.0f, 0.0f);
                const float falloff = saturate(1.0f - distanceToLight / max(light.DirectionRange.x, 1e-4f));
                attenuation = falloff * falloff;
            }

            if (attenuation > 0.0f)
            {
                const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
                litColor += EvaluateMultiScatterGGX(N, viewDirection, toLight, cleanAlbedo, metallic, clampedRoughness, F0, radiance);
            }
        }
    }

    if ((u_LightCounts.z & 0x100u) != 0u && cascadeIndex < 0)
    {
        [unroll] for (int c = 0; c < 4; ++c)
        {
            float4 sp = mul(u_ShadowViewProjections[c], float4(worldPos, 1.0f));
            float3 pr = sp.xyz / max(sp.w, 1e-5f);
            float2 uv = pr.xy * 0.5f + 0.5f;
            float d = ((u_LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
            if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f && d >= 0.0f && d <= 1.0f)
            {
                cascadeIndex = c;
                break;
            }
        }
    }

    if ((u_LightCounts.z & 0x100u) != 0u && cascadeIndex >= 0)
    {
        float3 cascadeTints[4] = {
            float3(1.0f, 0.25f, 0.25f),
            float3(0.25f, 1.0f, 0.25f),
            float3(0.25f, 0.5f, 1.0f),
            float3(1.0f, 1.0f, 0.25f)
        };
        litColor *= cascadeTints[clamp(cascadeIndex, 0, 3)];
    }

    if (u_SkyIrradianceSH[2].w > 1.5f)
    {
        output.Color = float4(max(litColor, float3(0.0f, 0.0f, 0.0f)), 1.0f);
    }
    else
    {
        if (u_SkyIrradianceSH[2].w > 0.5f)
            litColor = ApplyAcesTonemap(litColor);
        output.Color = float4(pow(saturate(litColor), 1.0f / 2.2f), 1.0f);
    }
    output.EntityID = (int)round(input.v_EntityId);
    output.GBuffer = float4(OctEncodeNormal(N), clampedRoughness, metallic);
    output.Albedo = float4(sqrt(saturate(cleanAlbedo)), 1.0f);
    return output;
}

// ==========================================
// Shadow Depth Pass
// ==========================================

struct VS_SHADOW_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float v_Hole : HOLE;
};

VS_SHADOW_OUTPUT VSShadowMain(VS_INPUT input)
{
    VS_SHADOW_OUTPUT output;
    float4 worldPos = mul(u_Model, float4(input.a_Position, 1.0f));
    uint cascade = (uint)clamp(u_TerrainParams.z, 0.0f, 3.0f);
    output.Position = mul(u_ShadowViewProjections[cascade], worldPos);
    output.v_Hole = input.a_Hole;
    return output;
}

void PSShadowMain(VS_SHADOW_OUTPUT input)
{
    if (u_SlopeParams.w > 0.5f && input.v_Hole > 0.5f)
        discard;
}
