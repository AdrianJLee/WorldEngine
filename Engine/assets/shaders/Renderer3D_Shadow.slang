// WorldEngine Unified Shadow Depth Pass Shader (CSM Cascades 0..3 + Local SpotLight Shadow Atlas 4..7)

struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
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

[[vk::binding(6, 0)]] cbuffer LocalShadowUniforms
{
    float4x4 u_LocalShadowVPs[16];
    float4 u_LocalShadowParams[16];
};

[[vk::binding(1, 1)]] cbuffer ObjectUniforms
{
    float4x4 u_Model;
    float4 u_BaseColor;
    float4 u_MetallicRoughness;
    float4 u_Emissive;
    float4 u_Flags;
    int4 u_EntityId; // x = EntityId, y = CascadeIndex (0..3 CSM, 4..7 Local SpotLight Shadow Atlas)
};

[[vk::binding(3, 1)]] cbuffer BoneUniforms
{
    float4x4 u_Bones[128];
};

float4x4 ResolveShadowVP(int slotIndex)
{
    if (slotIndex >= 4)
        return u_LocalShadowVPs[(uint)clamp(slotIndex - 4, 0, 15)];
    return u_ShadowViewProjections[(uint)clamp(slotIndex, 0, 3)];
}

VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    const float4 worldPosition = mul(u_Model, float4(input.a_Position, 1.0f));
    output.Position = mul(ResolveShadowVP(u_EntityId.y), worldPosition);
    return output;
}

struct VS_INSTANCED_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(3)]] float4 i_Row0 : INSTANCE0;
    [[vk::location(4)]] float4 i_Row1 : INSTANCE1;
    [[vk::location(5)]] float4 i_Row2 : INSTANCE2;
    [[vk::location(6)]] float4 i_Row3 : INSTANCE3;
};

VS_OUTPUT VSMainInstanced(VS_INSTANCED_INPUT input)
{
    VS_OUTPUT output;
    const float4x4 model = float4x4(input.i_Row0, input.i_Row1, input.i_Row2, input.i_Row3);
    const float4 worldPosition = mul(model, float4(input.a_Position, 1.0f));
    output.Position = mul(ResolveShadowVP(u_EntityId.y), worldPosition);
    return output;
}

struct VS_SKINNED_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(3)]] float4 a_Joints : JOINTS;
    [[vk::location(4)]] float4 a_Weights : WEIGHTS;
};

VS_OUTPUT VSMainSkinned(VS_SKINNED_INPUT input)
{
    VS_OUTPUT output;
    const int4 joints = (int4)round(input.a_Joints);
    float4x4 blended = (float4x4)0;
    [unroll] for (int index = 0; index < 4; ++index)
    {
        const uint boneIndex = (uint)clamp(joints[index], 0, 127);
        blended += u_Bones[boneIndex] * input.a_Weights[index];
    }
    const float4 skinnedPosition = mul(blended, float4(input.a_Position, 1.0f));
    const bool hasWeights = any(input.a_Weights != 0.0f) && all(isfinite(skinnedPosition));
    const float4 localPosition = hasWeights ? skinnedPosition : float4(input.a_Position, 1.0f);
    output.Position = mul(ResolveShadowVP(u_EntityId.y), mul(u_Model, localPosition));
    return output;
}

void PSMain(VS_OUTPUT input)
{
}
