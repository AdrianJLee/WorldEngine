// WorldEngine Dynamic & Skinned Motion Vector (Velocity Buffer) Pass Shader
// Outputs per-pixel unjittered screen-space UV velocity (currUV - prevUV) to R16G16_SFLOAT.
// Supports rigid moving objects (u_Model vs u_PrevModel), Morph Targets, and 256-bone SSBO (LBS/DQS + 8 weights).

struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
};

struct VS_SKINNED_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 a_Joints : JOINTS;
    [[vk::location(4)]] float4 a_Weights : WEIGHTS;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 v_CurrClip : TEXCOORD0;
    [[vk::location(1)]] float4 v_PrevClip : TEXCOORD1;
};

[[vk::binding(0, 0)]] cbuffer VelocityCameraUniforms
{
    float4x4 u_CurrJitteredVP;
    float4x4 u_CurrUnjitteredVP;
    float4x4 u_PrevUnjitteredVP;
};

[[vk::binding(1, 1)]] cbuffer ObjectUniforms
{
    float4x4 u_Model;
    float4 u_BaseColor;
    float4 u_MetallicRoughness;
    float4 u_Emissive;
    float4 u_Flags;
    int4   u_EntityId;
    float4 u_MaterialEx0;
    float4 u_SubsurfaceColor;
    float4 u_TexFlagsEx;
    float4x4 u_PrevModel;
    float4 u_MaterialEx1;
};

struct GpuSkinBone
{
    float4x4 CurrentMatrix;
    float4   DqReal;
    float4   DqDual;
    float4   ScaleAndValid;
    float4x4 PrevMatrix;
};

struct GpuVertexExt
{
    float4 Tangent;
    float4 Color;
    float4 Joints1;
    float4 Weights1;
    float4 TexCoord1AndPad;
};

struct GpuMorphDelta
{
    float4 DeltaPos;
    float4 DeltaNormal;
    float4 DeltaTangent;
};

[[vk::binding(3, 1)]] StructuredBuffer<GpuSkinBone> u_Bones;
[[vk::binding(8, 1)]] StructuredBuffer<GpuVertexExt> u_VertexExt;
[[vk::binding(9, 1)]] StructuredBuffer<GpuMorphDelta> u_MorphDeltas;
[[vk::binding(10, 1)]] cbuffer MorphUniforms
{
    uint4  u_MorphInfo;
    float4 u_MorphWeights[16];
};

float ReadMorphWeight(uint targetIndex)
{
    const float4 packed = u_MorphWeights[targetIndex >> 2u];
    const uint lane = targetIndex & 3u;
    if (lane == 0u) return packed.x;
    if (lane == 1u) return packed.y;
    if (lane == 2u) return packed.z;
    return packed.w;
}

float3 ApplyMorphPos(uint vertexId, float3 pos)
{
    const uint targetCount = min(u_MorphInfo.x, 64u);
    const uint vertexCount = u_MorphInfo.y;
    if (targetCount == 0u || vertexCount == 0u || vertexId >= vertexCount)
        return pos;
    for (uint t = 0u; t < targetCount; ++t)
    {
        const float w = ReadMorphWeight(t);
        if (abs(w) <= 1e-5f) continue;
        pos += u_MorphDeltas[t * vertexCount + vertexId].DeltaPos.xyz * w;
    }
    return pos;
}

VS_OUTPUT VSMain(VS_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    const float3 localPos = ApplyMorphPos(vertexId, input.a_Position);
    const float4 currWorld = mul(u_Model, float4(localPos, 1.0f));
    // ClothDeform stores the prior rendered vertex, including its wrinkle displacement.
    // Topology changes initialize this channel to the new position for one frame.
    float3 prevPos = localPos;
    if ((u_EntityId.z & (1 << 17)) != 0 && vertexId < (uint)u_EntityId.w)
        prevPos = u_VertexExt[vertexId].Joints1.xyz;
    const float4 prevWorld = mul(u_PrevModel, float4(prevPos, 1.0f));
    output.Position = mul(u_CurrJitteredVP, currWorld);
    output.v_CurrClip = mul(u_CurrUnjitteredVP, currWorld);
    output.v_PrevClip = mul(u_PrevUnjitteredVP, prevWorld);
    return output;
}

VS_OUTPUT VSMainSkinned(VS_SKINNED_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    const float3 morphedPos = ApplyMorphPos(vertexId, input.a_Position);
    const bool hasExt = (u_EntityId.z & 1) != 0 && u_EntityId.w > 0 && vertexId < (uint)u_EntityId.w;
    const bool hasSkin8 = (u_EntityId.z & 4) != 0 && hasExt;
    const float4 j1 = hasSkin8 ? u_VertexExt[vertexId].Joints1 : float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float4 w1 = hasSkin8 ? u_VertexExt[vertexId].Weights1 : float4(0.0f, 0.0f, 0.0f, 0.0f);

    const int4 joints0 = (int4)round(input.a_Joints);
    float4x4 currPal = (float4x4)0;
    float4x4 prevPal = (float4x4)0;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        const uint bi = (uint)clamp(joints0[i], 0, 255);
        currPal += u_Bones[bi].CurrentMatrix * input.a_Weights[i];
        prevPal += u_Bones[bi].PrevMatrix * input.a_Weights[i];
    }
    if (hasSkin8)
    {
        const int4 joints1 = (int4)round(j1);
        [unroll] for (int i = 0; i < 4; ++i)
        {
            const uint bi = (uint)clamp(joints1[i], 0, 255);
            currPal += u_Bones[bi].CurrentMatrix * w1[i];
            prevPal += u_Bones[bi].PrevMatrix * w1[i];
        }
    }

    const float4 currSkinned = mul(currPal, float4(morphedPos, 1.0f));
    const float4 prevSkinned = mul(prevPal, float4(morphedPos, 1.0f));
    const bool hasWeights = (any(input.a_Weights != 0.0f) || any(w1 != 0.0f)) && all(isfinite(currSkinned)) && all(isfinite(prevSkinned));
    const float4 currLocal = hasWeights ? currSkinned : float4(morphedPos, 1.0f);
    const float4 prevLocal = hasWeights ? prevSkinned : float4(morphedPos, 1.0f);

    const float4 currWorld = mul(u_Model, currLocal);
    const float4 prevWorld = mul(u_PrevModel, prevLocal);
    output.Position = mul(u_CurrJitteredVP, currWorld);
    output.v_CurrClip = mul(u_CurrUnjitteredVP, currWorld);
    output.v_PrevClip = mul(u_PrevUnjitteredVP, prevWorld);
    return output;
}

float2 PSMain(VS_OUTPUT input) : SV_Target0
{
    if (input.v_CurrClip.w <= 1e-5f || input.v_PrevClip.w <= 1e-5f)
        return float2(0.0f, 0.0f);
    const float2 currUV = (input.v_CurrClip.xy / input.v_CurrClip.w) * 0.5f + 0.5f;
    const float2 prevUV = (input.v_PrevClip.xy / input.v_PrevClip.w) * 0.5f + 0.5f;
    return currUV - prevUV;
}
