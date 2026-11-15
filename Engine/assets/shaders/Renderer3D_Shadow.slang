//
//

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
};

[[vk::binding(1, 1)]] cbuffer ObjectUniforms
{
    float4x4 u_Model;
    float4 u_BaseColor;
    float4 u_MetallicRoughness;
    float4 u_Emissive;
    float4 u_Flags;
    int4 u_EntityId; // x = EntityId, y = CascadeIndex
};

[[vk::binding(3, 1)]] cbuffer BoneUniforms
{
    float4x4 u_Bones[128];
};

VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    const float4 worldPosition = mul(u_Model, float4(input.a_Position, 1.0f));
    const uint cascade = (uint)clamp(u_EntityId.y, 0, 3);
    output.Position = mul(u_ShadowViewProjections[cascade], worldPosition);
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
    const float4x4 model = float4x4(input.i_Row0, input.i_Row1,
        input.i_Row2, input.i_Row3);
    const float4 worldPosition = mul(model, float4(input.a_Position, 1.0f));
    const uint cascade = (uint)clamp(u_EntityId.y, 0, 3);
    output.Position = mul(u_ShadowViewProjections[cascade], worldPosition);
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
    const uint cascade = (uint)clamp(u_EntityId.y, 0, 3);
    output.Position = mul(u_ShadowViewProjections[cascade], mul(u_Model, localPosition));
    return output;
}

void PSMain(VS_OUTPUT input)
{
}