// WorldEngine Unified Shadow Depth Pass Shader (CSM Cascades 0..3 + Local Shadow Atlas 4..19)
// Supports 256-bone SSBO (LBS & Dual Quaternion Skinning + 8-bone weights), GPU Morph Targets, and Alpha-Masked Shadows.

struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 v_TexCoord : TEXCOORD0;
    [[vk::location(1)]] float v_VertexAlpha : COLOR0;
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

[[vk::binding(1, 2)]] Sampler2D u_AlbedoTexture;

float ShadowVertexAlpha(uint vertexId)
{
    if ((u_EntityId.z & 1) != 0 && vertexId < (uint)u_EntityId.w)
        return saturate(u_VertexExt[vertexId].Color.a);
    return 1.0f;
}

float4x4 ResolveShadowVP(int slotIndex)
{
    if (slotIndex >= 4)
        return u_LocalShadowVPs[(uint)clamp(slotIndex - 4, 0, 15)];
    return u_ShadowViewProjections[(uint)clamp(slotIndex, 0, 3)];
}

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
        if (abs(w) <= 1e-5f)
            continue;
        pos += u_MorphDeltas[t * vertexCount + vertexId].DeltaPos.xyz * w;
    }
    return pos;
}

VS_OUTPUT VSMain(VS_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    const float3 localPos = ApplyMorphPos(vertexId, input.a_Position);
    const float4 worldPosition = mul(u_Model, float4(localPos, 1.0f));
    output.Position = mul(ResolveShadowVP(u_EntityId.y), worldPosition);
    output.v_TexCoord = input.a_TexCoord;
    output.v_VertexAlpha = ShadowVertexAlpha(vertexId);
    return output;
}

struct VS_INSTANCED_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 i_Row0 : INSTANCE0;
    [[vk::location(4)]] float4 i_Row1 : INSTANCE1;
    [[vk::location(5)]] float4 i_Row2 : INSTANCE2;
    [[vk::location(6)]] float4 i_Row3 : INSTANCE3;
};

VS_OUTPUT VSMainInstanced(VS_INSTANCED_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    const float4x4 model = float4x4(input.i_Row0, input.i_Row1, input.i_Row2, input.i_Row3);
    const float4 worldPosition = mul(model, float4(input.a_Position, 1.0f));
    output.Position = mul(ResolveShadowVP(u_EntityId.y), worldPosition);
    output.v_TexCoord = input.a_TexCoord;
    output.v_VertexAlpha = ShadowVertexAlpha(vertexId);
    return output;
}

struct VS_SKINNED_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 a_Joints : JOINTS;
    [[vk::location(4)]] float4 a_Weights : WEIGHTS;
};

void AccumulateDqBoneShadow(uint boneIndex, float weight, inout bool hasRef, inout float4 refReal,
    inout float4 bReal, inout float4 bDual, inout float3 bScale, inout float totalW)
{
    if (weight <= 0.0f) return;
    const GpuSkinBone b = u_Bones[boneIndex];
    float sign = 1.0f;
    if (!hasRef) { refReal = b.DqReal; hasRef = true; }
    else if (dot(refReal, b.DqReal) < 0.0f) { sign = -1.0f; }
    bReal += b.DqReal * (weight * sign);
    bDual += b.DqDual * (weight * sign);
    bScale += b.ScaleAndValid.xyz * weight;
    totalW += weight;
}

VS_OUTPUT VSMainSkinned(VS_SKINNED_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    float3 localPos = ApplyMorphPos(vertexId, input.a_Position);
    const bool hasExt = (u_EntityId.z & 1) != 0 && u_EntityId.w > 0 && vertexId < (uint)u_EntityId.w;
    const bool useDqs = (u_EntityId.z & 2) != 0;
    const bool hasSkin8 = (u_EntityId.z & 4) != 0 && hasExt;
    const float4 j1 = hasSkin8 ? u_VertexExt[vertexId].Joints1 : float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float4 w1 = hasSkin8 ? u_VertexExt[vertexId].Weights1 : float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (useDqs)
    {
        bool hasRef = false;
        float4 refReal = float4(0.0f, 0.0f, 0.0f, 1.0f);
        float4 bReal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float4 bDual = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float3 bScale = float3(0.0f, 0.0f, 0.0f);
        float totalW = 0.0f;
        const int4 joints0 = (int4)round(input.a_Joints);
        [unroll] for (int i = 0; i < 4; ++i)
            AccumulateDqBoneShadow((uint)clamp(joints0[i], 0, 255), input.a_Weights[i], hasRef, refReal, bReal, bDual, bScale, totalW);
        if (hasSkin8)
        {
            const int4 joints1 = (int4)round(j1);
            [unroll] for (int i = 0; i < 4; ++i)
                AccumulateDqBoneShadow((uint)clamp(joints1[i], 0, 255), w1[i], hasRef, refReal, bReal, bDual, bScale, totalW);
        }
        const float normLen = length(bReal);
        if (totalW > 1e-6f && normLen > 1e-6f)
        {
            const float4 qr = bReal / normLen;
            const float4 qd = bDual / normLen;
            const float3 scaledPos = localPos * (bScale / totalW);
            const float3 rotated = scaledPos + 2.0f * cross(qr.xyz, cross(qr.xyz, scaledPos) + qr.w * scaledPos);
            const float3 trans = 2.0f * (qr.w * qd.xyz - qd.w * qr.xyz + cross(qr.xyz, qd.xyz));
            localPos = rotated + trans;
        }
    }
    else
    {
        const int4 joints0 = (int4)round(input.a_Joints);
        float4x4 blended = (float4x4)0;
        [unroll] for (int i = 0; i < 4; ++i)
            blended += u_Bones[(uint)clamp(joints0[i], 0, 255)].CurrentMatrix * input.a_Weights[i];
        if (hasSkin8)
        {
            const int4 joints1 = (int4)round(j1);
            [unroll] for (int i = 0; i < 4; ++i)
                blended += u_Bones[(uint)clamp(joints1[i], 0, 255)].CurrentMatrix * w1[i];
        }
        const float4 skinnedPosition = mul(blended, float4(localPos, 1.0f));
        const bool hasWeights = (any(input.a_Weights != 0.0f) || any(w1 != 0.0f)) && all(isfinite(skinnedPosition));
        if (hasWeights)
            localPos = skinnedPosition.xyz;
    }

    output.Position = mul(ResolveShadowVP(u_EntityId.y), mul(u_Model, float4(localPos, 1.0f)));
    output.v_TexCoord = input.a_TexCoord;
    output.v_VertexAlpha = ShadowVertexAlpha(vertexId);
    return output;
}

void PSMain(VS_OUTPUT input)
{
    if ((u_EntityId.z & 8) != 0)
    {
        float alpha = saturate(u_BaseColor.a) * saturate(input.v_VertexAlpha);
        if (u_Flags.x > 0.5f)
            alpha *= u_AlbedoTexture.Sample(input.v_TexCoord).a;
        if (alpha < u_MaterialEx0.w)
            discard;
    }
}