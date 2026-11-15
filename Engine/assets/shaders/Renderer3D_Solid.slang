// WorldEngine 3D solid mesh shader (Slang).
//  - set 0: global camera UBO (u_ViewProjection)
//  - set 1: per-object UBO (u_Model, material scalars, u_EntityId)
//           binding 3: bone palette UBO (u_Bones[128], GPU skinning)
//  - set 2: material textures (Albedo sRGB, Normal linear)
// Base color and entity id are interpolated so instanced and per-object paths share PSMain.
struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 v_Normal : NORMAL;
    [[vk::location(1)]] float3 v_WorldPosition : POSITION1;
    [[vk::location(2)]] float2 v_TexCoord : TEXCOORD0;
    [[vk::location(3)]] nointerpolation float4 v_BaseColor : BASECOLOR;
    [[vk::location(4)]] nointerpolation float v_EntityId : ENTITYID;
};

//
struct VS_INSTANCED_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 i_Row0 : INSTANCE0;
    [[vk::location(4)]] float4 i_Row1 : INSTANCE1;
    [[vk::location(5)]] float4 i_Row2 : INSTANCE2;
    [[vk::location(6)]] float4 i_Row3 : INSTANCE3;
    [[vk::location(7)]] float4 i_Color : INSTANCE4;
    [[vk::location(8)]] float4 i_EntityId : INSTANCE5;
};

struct VS_SKINNED_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 a_Joints : JOINTS;
    [[vk::location(4)]] float4 a_Weights : WEIGHTS;
};

struct PS_OUTPUT
{
    [[vk::location(0)]] float4 Color : SV_Target0;
    [[vk::location(1)]] int EntityID : SV_Target1;
};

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
};

[[vk::binding(3, 0)]] Sampler2D u_ShadowMap;

[[vk::binding(1, 1)]] cbuffer ObjectUniforms
{
    float4x4 u_Model;
    float4 u_BaseColor;
    float4 u_MetallicRoughness;   // x = metallic, y = roughness
    float4 u_Emissive;            // rgb = emissive
    float4 u_Flags;
    int4 u_EntityId;
};

[[vk::binding(3, 1)]] cbuffer BoneUniforms
{
    float4x4 u_Bones[128];
};

[[vk::binding(1, 2)]] Sampler2D u_AlbedoTexture;
[[vk::binding(2, 2)]] Sampler2D u_NormalTexture;

VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    const float4 worldPosition = mul(u_Model, float4(input.a_Position, 1.0f));
    output.Position = mul(u_ViewProjection, worldPosition);
    const float3x3 normalMatrix = (float3x3)transpose((float3x3)u_Model);
    output.v_Normal = normalize(mul(normalMatrix, input.a_Normal));
    output.v_WorldPosition = worldPosition.xyz;
    output.v_TexCoord = input.a_TexCoord;
    output.v_BaseColor = u_BaseColor;
    output.v_EntityId = (float)u_EntityId.x;
    return output;
}

VS_OUTPUT VSMainInstanced(VS_INSTANCED_INPUT input)
{
    VS_OUTPUT output;
    const float4x4 model = float4x4(input.i_Row0, input.i_Row1,
        input.i_Row2, input.i_Row3);
    const float4 worldPosition = mul(model, float4(input.a_Position, 1.0f));
    output.Position = mul(u_ViewProjection, worldPosition);
    const float3x3 normalMatrix = (float3x3)transpose((float3x3)model);
    output.v_Normal = normalize(mul(normalMatrix, input.a_Normal));
    output.v_WorldPosition = worldPosition.xyz;
    output.v_TexCoord = input.a_TexCoord;
    output.v_BaseColor = input.i_Color;
    output.v_EntityId = input.i_EntityId.x;
    return output;
}

float4x4 ComputeSkinPalette(VS_SKINNED_INPUT input)
{
    const int4 joints = (int4)round(input.a_Joints);
    float4x4 blended = (float4x4)0;
    [unroll] for (int index = 0; index < 4; ++index)
    {
        const uint boneIndex = (uint)clamp(joints[index], 0, 127);
        blended += u_Bones[boneIndex] * input.a_Weights[index];
    }
    return blended;
}

VS_OUTPUT VSMainSkinned(VS_SKINNED_INPUT input)
{
    VS_OUTPUT output;
    const float4x4 palette = ComputeSkinPalette(input);
    const float4 skinnedPosition = mul(palette, float4(input.a_Position, 1.0f));
    const float3 skinnedNormal = mul((float3x3)palette, input.a_Normal);
    const float3 localNormal = dot(skinnedNormal, skinnedNormal) > 1e-12f
        ? normalize(skinnedNormal) : input.a_Normal;
    const bool hasWeights = any(input.a_Weights != 0.0f) && all(isfinite(skinnedPosition));
    const float4 localPosition = hasWeights ? skinnedPosition : float4(input.a_Position, 1.0f);

    const float4 worldPosition = mul(u_Model, localPosition);
    output.Position = mul(u_ViewProjection, worldPosition);
    const float3x3 normalMatrix = (float3x3)transpose((float3x3)u_Model);
    output.v_Normal = normalize(mul(normalMatrix, localNormal));
    output.v_WorldPosition = worldPosition.xyz;
    output.v_TexCoord = input.a_TexCoord;
    output.v_BaseColor = u_BaseColor;
    output.v_EntityId = (float)u_EntityId.x;
    return output;
}

float SampleDirectionalShadow(float3 worldPosition, float3 normal, float3 toLightDirection, out int outCascadeIndex)
{
    outCascadeIndex = -1;
    float4 shadowPosition = float4(0, 0, 0, 1);
    float3 projected = float3(0, 0, 0);
    float2 localUV = float2(-1, -1);
    int matchedCascade = -1;

    float matchedDepth = 0.0f;
    [unroll] for (int c = 0; c < 4; ++c)
    {
        shadowPosition = mul(u_ShadowViewProjections[c], float4(worldPosition, 1.0f));
        projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
        localUV = projected.xy * 0.5f + 0.5f;
        const float d = ((u_LightCounts.z & 1u) > 0u) ? (projected.z * 0.5f + 0.5f) : projected.z;
        if (localUV.x >= 0.0f && localUV.x <= 1.0f && localUV.y >= 0.0f && localUV.y <= 1.0f
            && d >= 0.0f && d <= 1.0f)
        {
            matchedCascade = c;
            matchedDepth = d;
            break;
        }
    }

    if (matchedCascade < 0)
        return 1.0f;

    outCascadeIndex = matchedCascade;

    const float2 quadOffset = float2(float(matchedCascade % 2) * 0.5f, float(matchedCascade / 2) * 0.5f);
    const float2 atlasUV = quadOffset + localUV * 0.5f;

    const float depth = matchedDepth;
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

PS_OUTPUT PSMain(VS_OUTPUT input)
{
    PS_OUTPUT output;

    const float3 baseColorLinear = pow(saturate(input.v_BaseColor.rgb), 2.2f);
    float3 albedo = baseColorLinear;
    if (u_Flags.x > 0.5f)
        albedo *= u_AlbedoTexture.Sample(input.v_TexCoord).rgb;

    float3 normal = normalize(input.v_Normal);
    if (u_Flags.y > 0.5f)
    {
        const float3 dpdx = ddx(input.v_WorldPosition);
        const float3 dpdy = ddy(input.v_WorldPosition);
        const float2 duvdx = ddx(input.v_TexCoord);
        const float2 duvdy = ddy(input.v_TexCoord);
        const float3 tangent = normalize(dpdx * duvdy.y - dpdy * duvdx.y + 1e-6f);
        const float3 bitangent = normalize(cross(normal, tangent));
        const float3 sampled = u_NormalTexture.Sample(input.v_TexCoord).xyz * 2.0f - 1.0f;
        const float3 tangentNormal = u_Flags.w > 0.5f
            ? float3(sampled.xy, sqrt(saturate(1.0f - dot(sampled.xy, sampled.xy))))
            : sampled;
        normal = normalize(tangent * tangentNormal.x + bitangent * tangentNormal.y
            + normal * tangentNormal.z);
    }

    //
    const float3 viewDirection = float3(0.0f, 0.0f, 1.0f);
    float3 litColor = albedo * u_Ambient.rgb * u_Ambient.a;

    int cascadeIndex = -1;
    const uint lightCount = u_LightCounts.x + u_LightCounts.y + u_LightCounts.w;
    for (uint lightIndex = 0; lightIndex < lightCount && lightIndex < 8; ++lightIndex)
    {
        const GpuLight light = u_Lights[lightIndex];
        const float lightType = light.PositionType.w;
        float3 toLight;
        float attenuation = 1.0f;
        if (lightType > 0.5f && lightType < 1.5f)
        {
            toLight = -normalize(light.DirectionRange.xyz);
        }
        else if (lightType > 1.5f)
        {
            const float3 offset = light.PositionType.xyz - input.v_WorldPosition;
            const float distanceToLight = length(offset);
            toLight = distanceToLight > 1e-5f ? offset / distanceToLight : float3(0.0f, 0.0f, 0.0f);
            const float range = max(light.DirectionRange.w, 1e-4f);
            const float falloff = saturate(1.0f - distanceToLight / range);
            attenuation = falloff * falloff;

            const float3 spotDir = normalize(light.DirectionRange.xyz);
            const float cosAngle = dot(spotDir, -toLight);
            const float cosInner = light.SpotAngles.x;
            const float cosOuter = light.SpotAngles.y;
            const float spotFalloff = saturate((cosAngle - cosOuter) / max(cosInner - cosOuter, 1e-4f));
            attenuation *= spotFalloff * spotFalloff;
        }
        else
        {
            const float3 offset = light.PositionType.xyz - input.v_WorldPosition;
            const float distanceToLight = length(offset);
            toLight = distanceToLight > 1e-5f ? offset / distanceToLight : float3(0.0f, 0.0f, 0.0f);
            const float falloff = saturate(1.0f - distanceToLight / max(light.DirectionRange.x, 1e-4f));
            attenuation = falloff * falloff;
        }

        const float lambert = saturate(dot(normal, toLight));
        float visibility = 1.0f;
        if (lightType > 0.5f && lightType < 1.5f && (u_ShadowParams.x > 0.5f || (u_LightCounts.z & 0x100u) != 0u))
        {
            int cIndex = -1;
            const float shadowVis = SampleDirectionalShadow(input.v_WorldPosition, normal, toLight, cIndex);
            if (u_ShadowParams.x > 0.5f)
                visibility = shadowVis;
            if (cIndex >= 0)
                cascadeIndex = cIndex;
        }

        const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
        const float diffuse = lambert * lerp(1.0f, 0.35f, saturate(u_MetallicRoughness.x));
        const float3 halfVector = normalize(toLight + viewDirection + 1e-5f);
        const float specularPower = lerp(8.0f, 128.0f, saturate(1.0f - u_MetallicRoughness.y));
        const float specular = lambert > 0.0f
            ? pow(saturate(dot(normal, halfVector)), specularPower)
                * lerp(0.04f, 1.0f, saturate(u_MetallicRoughness.x))
            : 0.0f;
        litColor += albedo * radiance * diffuse + radiance * specular;
    }

    if ((u_LightCounts.z & 0x100u) != 0u && cascadeIndex < 0)
    {
        [unroll] for (int c = 0; c < 4; ++c)
        {
            float4 sp = mul(u_ShadowViewProjections[c], float4(input.v_WorldPosition, 1.0f));
            float3 pr = sp.xyz / max(sp.w, 1e-5f);
            float2 uv = pr.xy * 0.5f + 0.5f;
            const float d = ((u_LightCounts.z & 1u) > 0u) ? (pr.z * 0.5f + 0.5f) : pr.z;
            if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f
                && d >= 0.0f && d <= 1.0f)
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

    const float3 emissive = pow(saturate(u_Emissive.rgb), 2.2f);
    litColor += emissive;

    output.Color = float4(pow(saturate(litColor), 1.0f / 2.2f), input.v_BaseColor.a);
    output.EntityID = (int)round(input.v_EntityId);
    return output;
}

