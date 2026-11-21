// ==========================================
// WorldEngine Next-Gen Commercial Landscape PBR Shader
// ==========================================
//  - Set 0: Global Camera / Light / Shadow (matches Renderer::GetGlobalDescriptorSetLayout)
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

// ==========================================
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

float SampleDirectionalShadow(float3 worldPosition, float3 normal, float3 toLightDirection, out int outCascadeIndex)
{
    outCascadeIndex = -1;
    float4 shadowPosition = float4(0, 0, 0, 1);
    float3 projected = float3(0, 0, 0);
    float2 localUV = float2(-1, -1);
    int matchedCascade = -1;

    [unroll] for (int c = 0; c < 4; ++c)
    {
        shadowPosition = mul(u_ShadowViewProjections[c], float4(worldPosition, 1.0f));
        projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
        localUV = projected.xy * 0.5f + 0.5f;
        if (localUV.x >= 0.0f && localUV.x <= 1.0f && localUV.y >= 0.0f && localUV.y <= 1.0f
            && (((u_LightCounts.z & 1u) > 0u) ? (projected.z * 0.5f + 0.5f) : projected.z) >= 0.0f && (((u_LightCounts.z & 1u) > 0u) ? (projected.z * 0.5f + 0.5f) : projected.z) <= 1.0f)
        {
            matchedCascade = c;
            break;
        }
    }

    if (matchedCascade < 0)
        return 1.0f;

    outCascadeIndex = matchedCascade;

    const float2 quadOffset = float2(float(matchedCascade % 2) * 0.5f, float(matchedCascade / 2) * 0.5f);
    const float2 atlasUV = quadOffset + localUV * 0.5f;

    const float depth = (u_LightCounts.z & 1u) > 0u ? (projected.z * 0.5f + 0.5f) : projected.z;
    const float cosTheta = saturate(dot(normal, toLightDirection));
    const float biasBase = max(u_ShadowParams.y, 0.002f);
    const float bias = max(biasBase * (1.0f - cosTheta), biasBase * 0.25f);
    const float2 texel = (u_ShadowParams.w / max(u_ShadowParams.z, 1.0f)) * 0.5f;

    float visible = 0.0f;
    [unroll] for (int offsetY = -1; offsetY <= 1; ++offsetY)
    {
        [unroll] for (int offsetX = -1; offsetX <= 1; ++offsetX)
        {
            float2 sampleUV = atlasUV + float2(offsetX, offsetY) * texel;
            sampleUV = clamp(sampleUV, quadOffset + texel * 0.5f, quadOffset + float2(0.5f, 0.5f) - texel * 0.5f);
            const float sampledDepth = u_ShadowMap.Sample(sampleUV).r;
            visible += (depth - bias <= sampledDepth) ? 1.0f : 0.0f;
        }
    }
    return visible / 9.0f;
}

float Pow5(float value)
{
    const float clamped = saturate(value);
    const float sq = clamped * clamped;
    return sq * sq * clamped;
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

    const float kPi = 3.14159265f;
    const float3 worldPos = input.v_WorldPosition;
    const float3 N = dot(worldNormal, worldNormal) > 1e-10f ? normalize(worldNormal) : float3(0.0f, 1.0f, 0.0f);
    const float3 camPos = (u_CameraPosition.w > 0.5f) ? u_CameraPosition.xyz : u_CameraPositionAO.xyz;
    const float3 toCam = camPos - worldPos;
    const float3 viewDirection = dot(toCam, toCam) > 1e-8f ? normalize(toCam) : float3(0.0f, 1.0f, 0.0f);

    const float clampedRoughness = clamp(roughness, 0.04f, 1.0f);
    const float3 cleanAlbedo = max(albedo, float3(0.0f, 0.0f, 0.0f));
    const float3 F0 = lerp(float3(0.04f, 0.04f, 0.04f), cleanAlbedo, metallic);
    const float NdotV = max(dot(N, viewDirection), 1e-4f);

    const float3 diffuseIrradiance = EvaluateEngineGIIrradiance(worldPos, N);
    const float3 oneMinusRough = float3(1.0f - clampedRoughness, 1.0f - clampedRoughness, 1.0f - clampedRoughness);
    const float3 F_ibl = F0 + (max(oneMinusRough, F0) - F0) * Pow5(1.0f - NdotV);
    const float3 kD_ibl = (float3(1.0f, 1.0f, 1.0f) - F_ibl) * (1.0f - metallic);

    const float aoStrength = saturate(u_CameraPositionAO.w);
    const float hemiCavityAO = clamp(N.y * 0.35f + 0.65f, 0.25f, 1.0f);
    const float3 dNdx = ddx(N);
    const float3 dNdy = ddy(N);
    const float curvature = saturate((length(dNdx) + length(dNdy)) * 0.60f);
    const float curvatureAO = 1.0f - curvature * 0.25f;
    const float rawAO = clamp(lerp(1.0f, hemiCavityAO * curvatureAO, aoStrength * 0.65f), 0.05f, 1.0f);
    const float3 multiBounceAO = float3(rawAO, rawAO, rawAO) + (1.0f - rawAO) * rawAO * cleanAlbedo * 0.45f;

    const float3 R = reflect(-viewDirection, N);
    const float3 reflEnvIrr = EvaluateEngineGIIrradiance(worldPos, R);
    const float specOcclusion = saturate(pow(max(NdotV + rawAO, 1e-4f), clampedRoughness * clampedRoughness) - 1.0f + rawAO);
    const float envMipAtten = 1.0f - clampedRoughness * 0.72f;
    const float3 specularIBL = (u_SkyIrradianceSH[2].w > 2.5f) ? float3(0.0f, 0.0f, 0.0f) : (reflEnvIrr * F_ibl * envMipAtten * specOcclusion * max(0.0f, u_SkyIrradianceSH[0].w));

    float3 litColor = kD_ibl * cleanAlbedo * diffuseIrradiance * multiBounceAO + specularIBL;

    int cascadeIndex = -1;
    const uint lightCount = min(u_LightCounts.x + u_LightCounts.y + u_LightCounts.w, 8u);
    for (uint lightIndex = 0u; lightIndex < lightCount; ++lightIndex)
    {
        const GpuLight light = u_Lights[lightIndex];
        const float lightType = light.PositionType.w;
        float3 toLight = float3(0.0f, 1.0f, 0.0f);
        float attenuation = 1.0f;
        if (lightType > 0.5f && lightType < 1.5f)
        {
            const float3 rawDir = light.DirectionRange.xyz;
            toLight = dot(rawDir, rawDir) > 1e-10f ? -normalize(rawDir) : float3(0.0f, 1.0f, 0.0f);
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

        const float NdotL = max(dot(N, toLight), 0.0f);
        float visibility = 1.0f;
        if (lightType > 0.5f && lightType < 1.5f && ((u_ShadowParams.x > 0.5f && u_TerrainParams.x > 0.5f) || (u_LightCounts.z & 0x100u) != 0u))
        {
            int cIndex = -1;
            const float shadowVis = SampleDirectionalShadow(worldPos, N, toLight, cIndex);
            if (u_ShadowParams.x > 0.5f && u_TerrainParams.x > 0.5f)
                visibility = shadowVis;
            if (cIndex >= 0)
                cascadeIndex = cIndex;
        }

        if (NdotL > 0.0f && attenuation > 0.0f)
        {
            const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
            const float3 halfRaw = viewDirection + toLight;
            const float3 H = dot(halfRaw, halfRaw) > 1e-10f ? normalize(halfRaw) : N;
            const float NdotH = max(dot(N, H), 0.0f);
            const float HdotV = max(dot(H, viewDirection), 0.0f);

            const float alpha = clampedRoughness * clampedRoughness;
            const float alpha2 = alpha * alpha;
            const float denomD = NdotH * NdotH * (alpha2 - 1.0f) + 1.0f;
            const float D = alpha2 / max(kPi * denomD * denomD, 1e-6f);

            const float rPlusOne = clampedRoughness + 1.0f;
            const float kGeom = (rPlusOne * rPlusOne) / 8.0f;
            const float g1V = NdotV / max(NdotV * (1.0f - kGeom) + kGeom, 1e-5f);
            const float g1L = NdotL / max(NdotL * (1.0f - kGeom) + kGeom, 1e-5f);
            const float G = g1V * g1L;

            const float3 F = F0 + (float3(1.0f, 1.0f, 1.0f) - F0) * Pow5(1.0f - HdotV);

            const float3 specular = (D * G * F) / max(4.0f * NdotV * NdotL, 1e-4f);
            const float3 kD = (float3(1.0f, 1.0f, 1.0f) - F) * (1.0f - metallic);
            const float3 diffuse = kD * cleanAlbedo / kPi;

            litColor += (diffuse + specular) * radiance * NdotL;
        }
    }

    if ((u_LightCounts.z & 0x100u) != 0u && cascadeIndex < 0)
    {
        [unroll] for (int c = 0; c < 4; ++c)
        {
            float4 sp = mul(u_ShadowViewProjections[c], float4(worldPos, 1.0f));
            float3 pr = sp.xyz / max(sp.w, 1e-5f);
            float2 uv = pr.xy * 0.5f + 0.5f;
            if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f
                && (((u_LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z) >= 0.0f && (((u_LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z) <= 1.0f)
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
