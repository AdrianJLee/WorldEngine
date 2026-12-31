// WorldEngine 3D Solid Mesh PBR + Global Illumination + M3 256-Light SSBO + PCSS Soft Shadows
// + Real-Time SpotLight Shadow Atlas + Physically-Based Area Lights (Rect/Disk/Tube) + Linear HDR + 4-MRT GBuffer.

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
    [[vk::location(4)]] nointerpolation int v_EntityId : ENTITYID;
    [[vk::location(5)]] float4 v_Tangent : TANGENT;
    [[vk::location(6)]] float4 v_Color : COLOR0;
    [[vk::location(7)]] float2 v_TexCoord1 : TEXCOORD1;
};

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
    [[vk::location(2)]] float4 GBuffer : SV_Target2;
    [[vk::location(3)]] float4 Albedo : SV_Target3;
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
    uint4 u_LightCounts; // z[28:29] = full/base/emission, z[30] = material preview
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

[[vk::binding(1, 1)]] cbuffer ObjectUniforms
{
    float4x4 u_Model;
    float4 u_BaseColor;
    float4 u_MetallicRoughness;
    float4 u_Emissive;           // rgb=emissive sRGB, w=Sheen
    float4 u_Flags;              // x=albedoTex, y=normalTex, z=doubleSided, w=isBC5Normal
    int4   u_EntityId;           // z=meshFlags: b0=ext,b1=dqs,b2=skin8,b3=masked,b4..5+16=model,b6..7=wrinkle,b8..15=LOD,b17=cloth,b18=weave,b19=translucent,b20=shadow
    float4 u_MaterialEx0;        // x=ClearCoat, y=ClearCoatRoughness, z=HeightScale, w=AlphaCutoff
    float4 u_SubsurfaceColor;    // rgb=subsurfaceTint sRGB, a=OcclusionStrength
    float4 u_TexFlagsEx;         // x=hasMRTex, y=hasOccTex, z=hasEmissiveTex, w=hasHeightTex
    float4x4 u_PrevModel;
    float4 u_MaterialEx1;        // skin radius, iris depth, limbus, wrinkle. b18 only: warp/weft repeats, relief, twill.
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
[[vk::binding(2, 2)]] Sampler2D u_NormalTexture;
[[vk::binding(5, 2)]] Sampler2D u_MetallicRoughnessTexture;
[[vk::binding(6, 2)]] Sampler2D u_OcclusionTexture;
[[vk::binding(7, 2)]] Sampler2D u_EmissiveTexture;
[[vk::binding(8, 2)]] Sampler2D u_HeightTexture;
[[vk::binding(9, 2)]] Sampler2D u_WrinkleNormalTexture;

float ReadMorphWeight(uint targetIndex)
{
    const float4 packed = u_MorphWeights[targetIndex >> 2u];
    const uint lane = targetIndex & 3u;
    if (lane == 0u) return packed.x;
    if (lane == 1u) return packed.y;
    if (lane == 2u) return packed.z;
    return packed.w;
}

GpuVertexExt FetchVertexExt(uint vertexId, float2 uv0)
{
    if ((u_EntityId.z & 1) != 0 && u_EntityId.w > 0 && vertexId < (uint)u_EntityId.w)
        return u_VertexExt[vertexId];
    GpuVertexExt fallback;
    fallback.Tangent = float4(0.0f, 0.0f, 0.0f, 0.0f);
    fallback.Color = float4(1.0f, 1.0f, 1.0f, 1.0f);
    fallback.Joints1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    fallback.Weights1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    fallback.TexCoord1AndPad = float4(uv0.x, uv0.y, 0.0f, 0.0f);
    return fallback;
}

void ApplyMorphTargets(uint vertexId, inout float3 pos, inout float3 normal, inout float4 tangent)
{
    const uint targetCount = min(u_MorphInfo.x, 64u);
    const uint vertexCount = u_MorphInfo.y;
    if (targetCount == 0u || vertexCount == 0u || vertexId >= vertexCount)
        return;
    for (uint t = 0u; t < targetCount; ++t)
    {
        const float w = ReadMorphWeight(t);
        if (abs(w) <= 1e-5f)
            continue;
        const GpuMorphDelta delta = u_MorphDeltas[t * vertexCount + vertexId];
        pos += delta.DeltaPos.xyz * w;
        normal += delta.DeltaNormal.xyz * w;
        if (abs(tangent.w) > 0.5f)
            tangent.xyz += delta.DeltaTangent.xyz * w;
    }
    if (dot(normal, normal) > 1e-12f)
        normal = normalize(normal);
    if (abs(tangent.w) > 0.5f && dot(tangent.xyz, tangent.xyz) > 1e-12f)
        tangent.xyz = normalize(tangent.xyz);
}

float3 TransformNormalByModel(float4x4 m, float3 n, out float outDetSign)
{
    const float3 c0 = float3(m[0][0], m[1][0], m[2][0]);
    const float3 c1 = float3(m[0][1], m[1][1], m[2][1]);
    const float3 c2 = float3(m[0][2], m[1][2], m[2][2]);
    const float3 adj0 = cross(c1, c2);
    const float3 adj1 = cross(c2, c0);
    const float3 adj2 = cross(c0, c1);
    const float det = dot(c0, adj0);
    outDetSign = (det < 0.0f) ? -1.0f : 1.0f;
    const float3 transformed = (adj0 * n.x + adj1 * n.y + adj2 * n.z) * outDetSign;
    return dot(transformed, transformed) > 1e-12f ? normalize(transformed) : float3(0.0f, 1.0f, 0.0f);
}

float4 TransformTangentByModel(float4x4 m, float4 t, float detSign)
{
    if (abs(t.w) < 0.5f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float3 wt = mul((float3x3)m, t.xyz);
    if (dot(wt, wt) <= 1e-12f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    return float4(normalize(wt), t.w * detSign);
}

VS_OUTPUT VSMain(VS_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    const GpuVertexExt ext = FetchVertexExt(vertexId, input.a_TexCoord);
    float3 localPos = input.a_Position;
    float3 localNormal = input.a_Normal;
    float4 localTangent = ext.Tangent;
    ApplyMorphTargets(vertexId, localPos, localNormal, localTangent);
    const float4 worldPosition = mul(u_Model, float4(localPos, 1.0f));
    float detSign = 1.0f;
    output.Position = mul(u_ViewProjection, worldPosition);
    output.v_Normal = TransformNormalByModel(u_Model, localNormal, detSign);
    output.v_Tangent = TransformTangentByModel(u_Model, localTangent, detSign);
    output.v_WorldPosition = worldPosition.xyz;
    output.v_TexCoord = input.a_TexCoord;
    // Only the built-in woven material consumes the cloth stream's thickness
    // and signed lip mask. Authored UV1 and all other meshes keep their data.
    output.v_TexCoord1 = (u_EntityId.z & (1 << 18)) != 0
        ? ext.TexCoord1AndPad.zw : ext.TexCoord1AndPad.xy;
    output.v_Color = ext.Color;
    output.v_BaseColor = u_BaseColor;
    output.v_EntityId = u_EntityId.x;
    return output;
}

VS_OUTPUT VSMainInstanced(VS_INSTANCED_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    const GpuVertexExt ext = FetchVertexExt(vertexId, input.a_TexCoord);
    const float4x4 model = float4x4(input.i_Row0, input.i_Row1, input.i_Row2, input.i_Row3);
    const float4 worldPosition = mul(model, float4(input.a_Position, 1.0f));
    float detSign = 1.0f;
    output.Position = mul(u_ViewProjection, worldPosition);
    output.v_Normal = TransformNormalByModel(model, input.a_Normal, detSign);
    output.v_Tangent = TransformTangentByModel(model, ext.Tangent, detSign);
    output.v_WorldPosition = worldPosition.xyz;
    output.v_TexCoord = input.a_TexCoord;
    output.v_TexCoord1 = ext.TexCoord1AndPad.xy;
    output.v_Color = ext.Color;
    output.v_BaseColor = input.i_Color * u_BaseColor;
    output.v_EntityId = (int)((uint)input.i_EntityId.x | ((uint)input.i_EntityId.y << 16u));
    return output;
}

float4x4 ComputeSkinPaletteLBS(float4 j0, float4 w0, float4 j1, float4 w1, bool hasSkin8)
{
    const int4 joints0 = (int4)round(j0);
    float4x4 blended = (float4x4)0;
    [unroll] for (int index = 0; index < 4; ++index)
        blended += u_Bones[(uint)clamp(joints0[index], 0, 255)].CurrentMatrix * w0[index];
    if (hasSkin8)
    {
        const int4 joints1 = (int4)round(j1);
        [unroll] for (int index = 0; index < 4; ++index)
            blended += u_Bones[(uint)clamp(joints1[index], 0, 255)].CurrentMatrix * w1[index];
    }
    return blended;
}

void AccumulateDqBone(uint boneIndex, float weight, inout bool hasRef, inout float4 refReal,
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

void ApplyDualQuaternionSkinning(float4 j0, float4 w0, float4 j1, float4 w1, bool hasSkin8,
    inout float3 pos, inout float3 normal, inout float4 tangent)
{
    bool hasRef = false;
    float4 refReal = float4(0.0f, 0.0f, 0.0f, 1.0f);
    float4 bReal = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 bDual = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float3 bScale = float3(0.0f, 0.0f, 0.0f);
    float totalW = 0.0f;
    const int4 joints0 = (int4)round(j0);
    [unroll] for (int i = 0; i < 4; ++i)
        AccumulateDqBone((uint)clamp(joints0[i], 0, 255), w0[i], hasRef, refReal, bReal, bDual, bScale, totalW);
    if (hasSkin8)
    {
        const int4 joints1 = (int4)round(j1);
        [unroll] for (int i = 0; i < 4; ++i)
            AccumulateDqBone((uint)clamp(joints1[i], 0, 255), w1[i], hasRef, refReal, bReal, bDual, bScale, totalW);
    }
    const float normLen = length(bReal);
    if (totalW <= 1e-6f || normLen <= 1e-6f) return;
    const float4 qr = bReal / normLen;
    const float4 qd = bDual / normLen;
    const float3 rVec = qr.xyz;
    const float3 dVec = qd.xyz;
    const float3 avgScale = bScale / totalW;
    const float3 scaledPos = pos * avgScale;
    const float3 rotatedPos = scaledPos + 2.0f * cross(rVec, cross(rVec, scaledPos) + qr.w * scaledPos);
    const float3 translation = 2.0f * (qr.w * dVec - qd.w * rVec + cross(rVec, dVec));
    pos = rotatedPos + translation;
    const float3 invScale = float3(
        abs(avgScale.x) > 1e-5f ? (1.0f / avgScale.x) : 1.0f,
        abs(avgScale.y) > 1e-5f ? (1.0f / avgScale.y) : 1.0f,
        abs(avgScale.z) > 1e-5f ? (1.0f / avgScale.z) : 1.0f);
    const float3 sn = normal * invScale;
    const float3 rotN = sn + 2.0f * cross(rVec, cross(rVec, sn) + qr.w * sn);
    if (dot(rotN, rotN) > 1e-12f) normal = normalize(rotN);
    if (abs(tangent.w) > 0.5f)
    {
        const float3 st = tangent.xyz * avgScale;
        const float3 rotT = st + 2.0f * cross(rVec, cross(rVec, st) + qr.w * st);
        if (dot(rotT, rotT) > 1e-12f) tangent.xyz = normalize(rotT);
    }
}

VS_OUTPUT VSMainSkinned(VS_SKINNED_INPUT input, uint vertexId : SV_VertexID)
{
    VS_OUTPUT output;
    const GpuVertexExt ext = FetchVertexExt(vertexId, input.a_TexCoord);
    float3 localPos = input.a_Position;
    float3 localNormal = input.a_Normal;
    float4 localTangent = ext.Tangent;
    ApplyMorphTargets(vertexId, localPos, localNormal, localTangent);
    const bool useDqs = (u_EntityId.z & 2) != 0;
    const bool hasSkin8 = (u_EntityId.z & 4) != 0;
    if (useDqs)
    {
        ApplyDualQuaternionSkinning(input.a_Joints, input.a_Weights, ext.Joints1, ext.Weights1,
            hasSkin8, localPos, localNormal, localTangent);
    }
    else
    {
        const float4x4 palette = ComputeSkinPaletteLBS(
            input.a_Joints, input.a_Weights, ext.Joints1, ext.Weights1, hasSkin8);
        const float4 skinnedPos = mul(palette, float4(localPos, 1.0f));
        float skinDetSign = 1.0f;
        if (all(isfinite(skinnedPos)))
        {
            localPos = skinnedPos.xyz;
            localNormal = TransformNormalByModel(palette, localNormal, skinDetSign);
            localTangent = TransformTangentByModel(palette, localTangent, skinDetSign);
        }
    }
    const float4 worldPosition = mul(u_Model, float4(localPos, 1.0f));
    float detSign = 1.0f;
    output.Position = mul(u_ViewProjection, worldPosition);
    output.v_Normal = TransformNormalByModel(u_Model, localNormal, detSign);
    output.v_Tangent = TransformTangentByModel(u_Model, localTangent, detSign);
    output.v_WorldPosition = worldPosition.xyz;
    output.v_TexCoord = input.a_TexCoord;
    output.v_TexCoord1 = ext.TexCoord1AndPad.xy;
    output.v_Color = ext.Color;
    output.v_BaseColor = u_BaseColor;
    output.v_EntityId = u_EntityId.x;
    return output;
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

// Quadratic B-spline PCF on the nearest-filtered atlas. The support follows
// sub-texel motion continuously, including when a fold crosses a texel edge.
// Screen-fixed stochastic PCSS rotates the pattern over moving fibres.
float FabricShadow(float2 atlasUV, float2 minUV, float2 maxUV, float receiverDepth)
{
    const float resolution = max(u_ShadowParams.z, 1.0f);
    const float2 grid = atlasUV * resolution;
    const float2 d = frac(grid) - 0.5f;
    const float2 left = 0.5f * (0.5f - d) * (0.5f - d);
    const float2 right = 0.5f * (0.5f + d) * (0.5f + d);
    const float2 middle = 0.75f - d * d;
    const float3 wx = float3(left.x, middle.x, right.x);
    const float3 wy = float3(left.y, middle.y, right.y);
    const float2 first = floor(grid) - 0.5f;
    float visibility = 0.0f;
    [unroll] for (int y = 0; y < 3; ++y)
    {
        [unroll] for (int x = 0; x < 3; ++x)
        {
            const float2 uv = (first + float2(float(x), float(y))) / resolution;
            const float sampleDepth = u_ShadowMap.SampleLevel(clamp(uv, minUV, maxUV), 0.0f).r;
            visibility += (sampleDepth >= receiverDepth ? wx[x] * wy[y] : 0.0f);
        }
    }
    return visibility;
}

float SampleCascadePCSS<let opaqueWeave : bool>(int cascade, float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos)
{
    const float4x4 shadowVP = u_ShadowViewProjections[cascade];
    const float clipScaleX = length(shadowVP[0].xyz);
    const float clipScaleY = length(shadowVP[1].xyz);
    const float avgClipScale = max(0.5f * (clipScaleX + clipScaleY), 1e-4f);
    const float cascadeRes = max(u_ShadowParams.z * 0.5f, 1.0f);
    const float worldTexelSize = clamp(2.0f / (avgClipScale * cascadeRes), 0.001f, 2.0f);

    const float cosTheta = saturate(dot(normal, toLightDirection));
    const float sinTheta = sqrt(max(0.0f, 1.0f - cosTheta * cosTheta));
    // Holbert normal-offset shadow bias: eliminates curved-surface acne across spheres and cylinders.
    const bool clothReceiver = opaqueWeave || (u_EntityId.z & (1 << 17)) != 0;
    const float normalOffsetScale = worldTexelSize *
        (clothReceiver ? 0.65f + 1.15f * sinTheta : 1.35f + 1.85f * sinTheta);
    const float3 normalOffsetPos = worldPosition + normal * normalOffsetScale;

    const float4 shadowPosition = mul(shadowVP, float4(normalOffsetPos, 1.0f));
    const float3 projected = shadowPosition.xyz / max(shadowPosition.w, 1e-5f);
    const float2 localUV = projected.xy * 0.5f + 0.5f;
    const bool isOpenGLDepth = ((u_LightCounts.z & 1u) > 0u);
    const float depth = isOpenGLDepth ? (projected.z * 0.5f + 0.5f) : projected.z;
    if (localUV.x < 0.0f || localUV.x > 1.0f || localUV.y < 0.0f || localUV.y > 1.0f || depth <= 0.0f || depth >= 1.0f)
        return 1.0f;

    const float2 quadOffset = float2(float(cascade % 2) * 0.5f, float(cascade / 2) * 0.5f);
    const float2 atlasUV = quadOffset + localUV * 0.5f;
    const float texelStep = u_ShadowParams.w / max(u_ShadowParams.z, 1.0f);
    const float2 texel = float2(texelStep, texelStep);
    const float2 minUV = quadOffset + texel * 1.5f;
    const float2 maxUV = quadOffset + float2(0.5f, 0.5f) - texel * 1.5f;

    const float biasBase = max(u_ShadowParams.y, 0.0010f) * (0.45f + float(cascade) * 0.20f);
    const float bias = max(biasBase * (1.0f - cosTheta), biasBase * 0.18f);
    if (clothReceiver)
    {
        // A world-space tolerance follows the cascade scale. A fixed clip
        // bias can detach close folds and erase the contact shadow entirely.
        const float depthPerMetre = length(shadowVP[2].xyz) * (isOpenGLDepth ? 0.5f : 1.0f);
        const float clothBias = worldTexelSize * (0.32f + 0.60f * sinTheta) * depthPerMetre;
        return FabricShadow(atlasUV, minUV, maxUV, depth - min(bias, clothBias));
    }

    const float rotAngle = ShadowIGN(screenPos) * 6.2831853f;
    // Cross-cascade world-space search and penumbra normalization.
    const float searchRadiusTexels = clamp(0.32f / worldTexelSize, 1.75f, 5.5f);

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
    const float zNormFactor = isOpenGLDepth ? 0.5f : 1.0f;
    const float depthPerMeter = max(length(shadowVP[2].xyz) * zNormFactor, 1e-5f);
    const float worldBlockerDist = max(depth - avgBlockerDepth, 0.0f) / depthPerMeter;
    const float penumbraWorld = 0.018f + worldBlockerDist * 0.035f;
    const float penumbraTexels = clamp(penumbraWorld / worldTexelSize, 0.75f, 4.5f);

    float visible = 0.0f;
    [unroll] for (int i = 0; i < 16; ++i)
    {
        const float2 offset = VogelDiskSample(i, 16, rotAngle) * texel * penumbraTexels;
        const float sd = u_ShadowMap.Sample(clamp(atlasUV + offset, minUV, maxUV)).r;
        visible += (depth - bias <= sd) ? 1.0f : 0.0f;
    }
    return visible * (1.0f / 16.0f);
}

float SampleDirectionalShadow<let opaqueWeave : bool>(float3 worldPosition, float3 normal, float3 toLightDirection, float2 screenPos, out int outCascadeIndex)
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
    float shadow = SampleCascadePCSS<opaqueWeave>(matchedCascade, worldPosition, normal, toLightDirection, screenPos);

    if (matchedCascade < 3)
    {
        const float edgeDist = min(min(matchedUV.x, 1.0f - matchedUV.x), min(matchedUV.y, 1.0f - matchedUV.y));
        if (edgeDist < 0.12f)
        {
            const float nextShadow = SampleCascadePCSS<opaqueWeave>(matchedCascade + 1, worldPosition, normal, toLightDirection, screenPos);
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

    const float4 sp = mul(u_LocalShadowVPs[slotIndex], float4(worldPosition, 1.0f));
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

    const float cosTheta = saturate(dot(normal, toLightDirection));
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

struct SurfaceBSDF
{
    float3 Albedo;
    float3 SheenColor;
    float  Metallic;
    float  Roughness;
    float3 F0;
    float3 SubsurfaceColor;
    float  Subsurface;
    float  Anisotropy;
    float  Sheen;
    float  ClearCoat;
    float  ClearCoatRoughness;
    uint   ShadingModel; // 0=DefaultLit, 1=SubsurfaceSkin, 2=Eye, 3=Hair
};

float Bayer4x4Threshold(float2 screenPos)
{
    const uint x = ((uint)floor(screenPos.x)) & 3u;
    const uint y = ((uint)floor(screenPos.y)) & 3u;
    const uint idx = (y << 2u) | x;
    const float kBayer[16] = {
         0.5f / 16.0f,  8.5f / 16.0f,  2.5f / 16.0f, 10.5f / 16.0f,
        12.5f / 16.0f,  4.5f / 16.0f, 14.5f / 16.0f,  6.5f / 16.0f,
         3.5f / 16.0f, 11.5f / 16.0f,  1.5f / 16.0f,  9.5f / 16.0f,
        15.5f / 16.0f,  7.5f / 16.0f, 13.5f / 16.0f,  5.5f / 16.0f
    };
    return kBayer[idx];
}

float KajiyaKayStrandSpec(float3 T, float3 V, float3 L, float exponent)
{
    const float3 H = normalize(V + L);
    const float TdotH = dot(T, H);
    const float sinTH = sqrt(max(0.0f, 1.0f - TdotH * TdotH));
    const float dirAtten = smoothstep(-1.0f, 0.0f, TdotH);
    return dirAtten * pow(sinTH, exponent);
}

float SheenDirectionalAlbedo(float NdotX, float sheenRoughness)
{
    const float t = 1.0f - saturate(NdotX);
    const float grazing = t * t * t;
    const float r = saturate(sheenRoughness);
    const float base = lerp(0.08f, 0.24f, r);
    return saturate(base + (0.68f - 0.28f * r) * grazing);
}

float ResolveEffectiveClearCoat(float clearCoat, float clearCoatRoughness, float metallic, float roughness, float sheen, out float outCoatRoughness)
{
    float coat = saturate(clearCoat);
    outCoatRoughness = clamp(clearCoatRoughness, 0.04f, 1.0f);
    if (coat <= 1e-3f && sheen <= 1e-3f && metallic < 0.25f && roughness < 0.38f)
    {
        coat = saturate((0.38f - roughness) / 0.25f) * (1.0f - metallic * 4.0f) * 0.45f;
        outCoatRoughness = 0.07f;
    }
    return coat;
}

float3 EvaluateDirectBSDF<let opaqueWeave : bool>(float3 N, float3 T, float3 B, float3 V, float3 L, SurfaceBSDF bsdf, float3 radiance)
{
    const float kPi = 3.14159265f;
    const float NdotV = max(dot(N, V), 1e-4f);
    const float rawNdotL = dot(N, L);
    const float NdotL = max(rawNdotL, 0.0f);
    const bool hasSubsurface = (bsdf.Subsurface > 1e-3f);
    if (NdotL <= 0.0f && !hasSubsurface)
        return float3(0.0f, 0.0f, 0.0f);

    const float3 halfRaw = V + L;
    const float3 H = dot(halfRaw, halfRaw) > 1e-10f ? normalize(halfRaw) : N;
    const float NdotH = max(dot(N, H), 0.0f);
    const float HdotV = max(dot(H, V), 0.0f);
    const float3 F = bsdf.F0 + (float3(1.0f, 1.0f, 1.0f) - bsdf.F0) * Pow5(1.0f - HdotV);

    float3 baseSpecular = float3(0.0f, 0.0f, 0.0f);
    float3 sheenBrdf = float3(0.0f, 0.0f, 0.0f);
    float sheenBaseAtten = 1.0f;
    float clearcoatSpec = 0.0f;

    float effectiveCoatRoughness = 0.08f;
    const float effectiveCoat = ResolveEffectiveClearCoat(
        bsdf.ClearCoat, bsdf.ClearCoatRoughness, bsdf.Metallic, bsdf.Roughness, bsdf.Sheen, effectiveCoatRoughness);
    const float Fc = 0.04f + 0.96f * Pow5(1.0f - HdotV);
    const float coatAtten = saturate(1.0f - Fc * effectiveCoat);

    if (NdotL > 0.0f)
    {
        // 1. Anisotropic or Isotropic GGX Microfacet Specular (Heitz 2014)
        const float alpha = bsdf.Roughness * bsdf.Roughness;
        if (abs(bsdf.Anisotropy) > 1e-3f)
        {
            const float alphaT = max(alpha * (1.0f + bsdf.Anisotropy), 0.002f);
            const float alphaB = max(alpha * (1.0f - bsdf.Anisotropy), 0.002f);
            const float TdotH = dot(T, H);
            const float BdotH = dot(B, H);
            const float a2 = alphaT * alphaB;
            const float3 vVec = float3(alphaB * TdotH, alphaT * BdotH, a2 * NdotH);
            const float v2 = max(dot(vVec, vVec), 1e-12f);
            const float w2 = a2 / v2;
            const float dAniso = a2 * w2 * w2 / kPi;

            const float TdotV = dot(T, V);
            const float BdotV = dot(B, V);
            const float TdotL = dot(T, L);
            const float BdotL = dot(B, L);
            const float lambdaV = NdotL * length(float3(alphaT * TdotV, alphaB * BdotV, NdotV));
            const float lambdaL = NdotV * length(float3(alphaT * TdotL, alphaB * BdotL, NdotL));
            const float vAniso = 0.5f / max(lambdaV + lambdaL, 1e-5f);
            baseSpecular = (dAniso * vAniso) * F;
        }
        else
        {
            const float alpha2 = alpha * alpha;
            const float denomD = NdotH * NdotH * (alpha2 - 1.0f) + 1.0f;
            const float D = alpha2 / max(kPi * denomD * denomD, 1e-12f);

            const float rPlusOne = bsdf.Roughness + 1.0f;
            const float kGeom = (rPlusOne * rPlusOne) / 8.0f;
            const float g1V = NdotV / max(NdotV * (1.0f - kGeom) + kGeom, 1e-5f);
            const float g1L = NdotL / max(NdotL * (1.0f - kGeom) + kGeom, 1e-5f);
            baseSpecular = (D * g1V * g1L * F) / max(4.0f * NdotV * NdotL, 1e-4f);
        }

        // 2. Estevez/Conty Charlie Cloth Sheen BRDF with Ashikhmin grazing visibility
        if (bsdf.Sheen > 1e-3f)
        {
            const float sheenR = clamp(bsdf.Roughness, 0.08f, 1.0f);
            const float invR = 1.0f / sheenR;
            const float sin2H = max(1.0f - NdotH * NdotH, 0.0f);
            const float dCharlie = (2.0f + invR) * pow(max(sin2H, 1e-6f), invR * 0.5f) / (2.0f * kPi);
            const float vSheen = 1.0f / max(4.0f * (NdotL + NdotV - NdotL * NdotV), 1e-4f);
            const float3 sheenColor = bsdf.SheenColor;
            sheenBrdf = sheenColor * (dCharlie * vSheen * bsdf.Sheen);
            const float sheenMax = max(sheenColor.r, max(sheenColor.g, sheenColor.b)) * bsdf.Sheen;
            const float sheenE = max(SheenDirectionalAlbedo(NdotV, sheenR), SheenDirectionalAlbedo(NdotL, sheenR));
            sheenBaseAtten = saturate(1.0f - sheenMax * sheenE);
        }

        // 4. Energy-Conserving Physical Clearcoat (IOR 1.5, Smith GGX visibility)
        if (effectiveCoat > 1e-3f)
        {
            const float coatAlpha = effectiveCoatRoughness * effectiveCoatRoughness;
            const float coatA2 = coatAlpha * coatAlpha;
            const float cDenom = NdotH * NdotH * (coatA2 - 1.0f) + 1.0f;
            const float Dc = coatA2 / max(kPi * cDenom * cDenom, 1e-12f);
            const float coatVisV = NdotL * sqrt(NdotV * NdotV * (1.0f - coatA2) + coatA2);
            const float coatVisL = NdotV * sqrt(NdotL * NdotL * (1.0f - coatA2) + coatA2);
            const float Vc = 0.5f / max(coatVisV + coatVisL, 1e-5f);
            clearcoatSpec = Dc * Vc * Fc * effectiveCoat;
        }
    }

    // 3. Diffuse + Burley Subsurface Scattering & View-Dependent Back-Lit Transmission
    const float3 kD = (float3(1.0f, 1.0f, 1.0f) - F) * (1.0f - bsdf.Metallic) * sheenBaseAtten;
    float3 diffuseTerm = kD * bsdf.Albedo * (NdotL / kPi);
    float3 transmission = float3(0.0f, 0.0f, 0.0f);
    if (hasSubsurface)
    {
        const float wrap = 0.5f * bsdf.Subsurface;
        const float wrapFactor = saturate((rawNdotL + wrap) / (1.0f + wrap));
        const float wrapNorm = wrapFactor / (kPi * (1.0f + wrap));
        const float scatterBand = saturate(1.0f - abs(rawNdotL)) * wrapFactor;
        const float3 sssTint = lerp(float3(1.0f, 1.0f, 1.0f), bsdf.SubsurfaceColor, saturate(0.35f + 0.65f * scatterBand));
        const float3 sssDiffuse = kD * bsdf.Albedo * sssTint * wrapNorm;
        diffuseTerm = lerp(diffuseTerm, sssDiffuse, bsdf.Subsurface);

        if (opaqueWeave || (u_EntityId.z & (1 << 18)) != 0)
        {
            // A dyed, scattering sheet. A broad diffuse lobe survives away
            // from the light axis, but neither lobe lights the front twice.
            const float through = saturate(-rawNdotL);
            const float alignment = saturate(dot(V, -L));
            const float scatter = through * (0.48f + 0.36f * alignment * alignment);
            const float3 dye = bsdf.SubsurfaceColor * (0.16f + 0.84f * bsdf.Albedo);
            transmission = dye * ((1.0f - bsdf.Metallic) * bsdf.Subsurface * (scatter / kPi));
            diffuseTerm *= 1.0f - 0.28f * bsdf.Subsurface;
        }
        else
        {
            const float3 backVec = L + N * 0.4f;
            const float backLenSq = dot(backVec, backVec);
            const float3 backDir = backLenSq > 1e-8f ? -normalize(backVec) : -L;
            const float backLit = pow(saturate(dot(V, backDir)), 3.0f);
            const float3 transColor = bsdf.SubsurfaceColor * (0.35f + 0.65f * bsdf.Albedo);
            transmission = transColor * ((1.0f - bsdf.Metallic) * bsdf.Subsurface * (backLit * 0.45f / kPi));
        }
    }

    // Specialized AAA Character Shading Models (SubsurfaceSkin, Realistic Eye, Hair Strands)
    if (!opaqueWeave && bsdf.ShadingModel == 1u)
    {
        // Dual-lobe human skin specular (85% narrow epidermis + 15% broad oily dermis lobe) + red blood-hemoglobin terminator shift
        const float broadR = clamp(bsdf.Roughness * 1.85f + 0.15f, 0.20f, 1.0f);
        const float bA = broadR * broadR;
        const float bA2 = bA * bA;
        const float bDen = NdotH * NdotH * (bA2 - 1.0f) + 1.0f;
        const float bD = bA2 / max(kPi * bDen * bDen, 1e-12f);
        const float bVis = 0.25f / max(NdotL * NdotV, 0.05f);
        baseSpecular = baseSpecular * 0.85f + F * (bD * bVis * 0.15f);

        const float skinWrap = 0.45f;
        const float skinNdotL = saturate((rawNdotL + skinWrap) / (1.0f + skinWrap));
        const float terminator = pow(saturate(1.0f - abs(rawNdotL)), 2.2f);
        const float3 hemoglobinTint = lerp(float3(1.0f, 1.0f, 1.0f),
            bsdf.SubsurfaceColor * float3(1.15f, 0.58f, 0.45f), terminator * 0.65f);
        diffuseTerm = kD * bsdf.Albedo * hemoglobinTint * (skinNdotL / (kPi * (1.0f + skinWrap)));
    }
    else if (!opaqueWeave && bsdf.ShadingModel == 2u)
    {
        // Realistic Eye: wet tear-film crisp Fresnel specular (Smith GGX) + opposite-side iris caustic scattering
        const float tearR = clamp(min(bsdf.Roughness * 0.45f, 0.032f), 0.02f, 0.05f);
        const float tAlpha = tearR * tearR;
        const float tA2 = tAlpha * tAlpha;
        const float tDen = NdotH * NdotH * (tA2 - 1.0f) + 1.0f;
        const float tD = tA2 / max(kPi * tDen * tDen, 1e-12f);
        const float tVisV = NdotL * sqrt(NdotV * NdotV * (1.0f - tA2) + tA2);
        const float tVisL = NdotV * sqrt(NdotL * NdotL * (1.0f - tA2) + tA2);
        const float tV = 0.5f / max(tVisV + tVisL, 1e-5f);
        const float cF = 0.025f + 0.975f * Pow5(1.0f - HdotV); // IOR ~1.376 cornea / tear film
        clearcoatSpec = max(clearcoatSpec, tD * tV * cF * 1.15f);
        // Iris caustic: light entering one side of cornea focuses on opposite side of iris bowl
        const float caustic = saturate(dot(-N, L) * 0.35f + 0.65f) * saturate(1.0f - NdotL * 0.5f);
        diffuseTerm += bsdf.Albedo * (caustic * 0.22f / kPi);
    }
    else if (!opaqueWeave && bsdf.ShadingModel == 3u)
    {
        // Energy-Conserving Marschner 3-Lobe Hair BSDF:
        // R (colorless primary cuticle specular) + TRT (colored internal secondary specular) + TT (backlight transmission)
        const float3 U = B;
        const float sinThetaI = clamp(dot(U, L), -0.9999f, 0.9999f);
        const float sinThetaO = clamp(dot(U, V), -0.9999f, 0.9999f);
        const float cosThetaI = sqrt(max(1.0f - sinThetaI * sinThetaI, 1e-4f));
        const float thetaI = asin(sinThetaI);
        const float thetaO = asin(sinThetaO);
        const float thetaH = 0.5f * (thetaI + thetaO);
        const float cosThetaD = cos(0.5f * (thetaO - thetaI));

        // Azimuthal projection onto normal plane orthogonal to strand tangent U
        const float3 Lperp = L - U * sinThetaI;
        const float3 Vperp = V - U * sinThetaO;
        const float perpLen = length(Lperp) * length(Vperp);
        const float cosPhi = perpLen > 1e-5f ? clamp(dot(Lperp, Vperp) / perpLen, -0.9999f, 0.9999f) : 0.0f;
        const float phi = acos(cosPhi);
        const float cosHalfPhi = sqrt(max(0.5f + 0.5f * cosPhi, 0.0f));

        // Normalized longitudinal Gaussian lobes M_R, M_TT, M_TRT with cuticle tilt shifts
        const float betaR = clamp(0.06f + 0.50f * bsdf.Roughness, 0.06f, 0.60f);
        const float betaTT = 0.5f * betaR;
        const float betaTRT = 2.0f * betaR;
        const float alphaTilt = 0.044f;
        const float dR = thetaH + 2.0f * alphaTilt;
        const float dTT = thetaH - alphaTilt;
        const float dTRT = thetaH - 4.0f * alphaTilt;
        const float invSqrt2Pi = 0.39894228f;
        const float mR = (invSqrt2Pi / betaR) * exp(-(dR * dR) / (2.0f * betaR * betaR));
        const float mTT = (invSqrt2Pi / betaTT) * exp(-(dTT * dTT) / (2.0f * betaTT * betaTT));
        const float mTRT = (invSqrt2Pi / betaTRT) * exp(-(dTRT * dTRT) / (2.0f * betaTRT * betaTRT));

        // Normalized azimuthal distributions N_R, N_TT, N_TRT
        const float nR = 0.25f * cosHalfPhi;
        const float gammaTT = 0.32f + 0.40f * bsdf.Roughness;
        const float dPhiTT = kPi - phi;
        const float nTT = (invSqrt2Pi / gammaTT) * exp(-(dPhiTT * dPhiTT) / (2.0f * gammaTT * gammaTT));
        const float gammaTRT = 0.55f + 0.55f * bsdf.Roughness;
        const float nTRT = (invSqrt2Pi / gammaTRT) * exp(-(phi * phi) / (2.0f * gammaTRT * gammaTRT));

        // Energy-conserving Fresnel partition & Beer-Lambert fiber absorption
        const float f0Hair = 0.0465f;
        const float fR = f0Hair + (1.0f - f0Hair) * Pow5(1.0f - saturate(cosThetaD * cosHalfPhi));
        const float fInt = clamp(0.18f + 0.62f * Pow5(1.0f - saturate(cosThetaD)), 0.18f, 0.85f);
        const float3 hairColor = max(bsdf.Albedo, float3(0.01f, 0.01f, 0.01f));
        const float pathLen = 0.85f + 0.35f * (1.0f - cosThetaD);
        const float3 tAbs = pow(hairColor, pathLen);
        const float3 tAbs2 = tAbs * tAbs;

        const float invCosD2 = 1.0f / max(cosThetaD * cosThetaD, 0.25f);
        const float3 lobeR = float3(1.0f, 1.0f, 1.0f) * (fR * mR * nR * invCosD2);
        const float3 lobeTT = tAbs * ((1.0f - fR) * (1.0f - fInt) * mTT * nTT * invCosD2);
        const float3 lobeTRT = tAbs2 * ((1.0f - fR) * fInt * (1.0f - fInt) * mTRT * nTRT * invCosD2);

        const float hairWrap = saturate(rawNdotL * 0.72f + 0.28f);
        const float3 multiScatter = tAbs2 * ((1.0f - fR) * fInt * fInt * (hairWrap / kPi));
        const float directVis = saturate(rawNdotL * 0.75f + 0.25f);
        const float backVis = saturate(0.35f + 0.65f * saturate(-rawNdotL * 0.5f + 0.5f));
        return max((multiScatter + (lobeR + lobeTRT) * (directVis * cosThetaI) + lobeTT * (backVis * cosThetaI)) * radiance, float3(0.0f, 0.0f, 0.0f));
    }

    const float coatExitAtten = saturate(1.0f - (0.04f + 0.96f * Pow5(1.0f - NdotV)) * effectiveCoat);
    const float3 baseSurface = (diffuseTerm + (baseSpecular * sheenBaseAtten + sheenBrdf) * NdotL) * coatAtten + transmission * coatExitAtten;
    const float3 directColor = baseSurface + float3(clearcoatSpec, clearcoatSpec, clearcoatSpec) * NdotL;
    return max(directColor * radiance, float3(0.0f, 0.0f, 0.0f));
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

// Analytical Hill/Heitz GGX LTC inverse transform matrix M^-1(aX, aY, NdotV)
float3x3 BuildGgxLtcInvMatrix(float aX, float aY, float NdotV)
{
    const float theta = acos(clamp(NdotV, 0.01f, 1.0f));
    const float sinT = sin(theta);
    const float cosT = cos(theta);
    const float invScaleX = 1.0f / max(aX + 0.045f * (1.0f - cosT), 0.025f);
    const float invScaleY = 1.0f / max(aY * (0.92f + 0.08f * cosT), 0.025f);
    const float shearXZ = -sinT * (1.0f - aX) * 0.68f / max(aX + 0.25f, 0.1f);
    return float3x3(
        invScaleX, 0.0f, shearXZ,
        0.0f, invScaleY, 0.0f,
        0.0f, 0.0f, 1.0f);
}

float3 EvaluateAreaLight(GpuLightEx light, float3 worldPos, float3 N, float3 T, float3 B, float3 V, SurfaceBSDF bsdf)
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

    float effectiveCoatRoughness = 0.08f;
    const float effectiveCoat = ResolveEffectiveClearCoat(
        bsdf.ClearCoat, bsdf.ClearCoatRoughness, bsdf.Metallic, bsdf.Roughness, bsdf.Sheen, effectiveCoatRoughness);
    const float Fc_area = 0.04f + 0.96f * Pow5(1.0f - NdotV);
    const float coatAtten = saturate(1.0f - Fc_area * effectiveCoat);

    const float diffFactor = LtcEvaluateClippedQuad(lp0, lp1, lp2, lp3, true);
    float sheenBaseAtten = 1.0f;
    float3 sheenArea = float3(0.0f, 0.0f, 0.0f);
    if (bsdf.Sheen > 1e-3f)
    {
        const float sheenR = clamp(bsdf.Roughness, 0.08f, 1.0f);
        const float sheenE = SheenDirectionalAlbedo(NdotV, sheenR);
        const float3 sheenColor = bsdf.SheenColor;
        sheenArea = sheenColor * emission * (diffFactor * bsdf.Sheen * sheenE * 0.75f);
        const float sheenMax = max(sheenColor.r, max(sheenColor.g, sheenColor.b)) * bsdf.Sheen;
        sheenBaseAtten = saturate(1.0f - sheenMax * sheenE);
    }
    const float3 diffuse = ((1.0f - bsdf.Metallic) * sheenBaseAtten * bsdf.Albedo) * emission * diffFactor;

    float3 specular = float3(0.0f, 0.0f, 0.0f);
    float3 clearcoatArea = float3(0.0f, 0.0f, 0.0f);
    if (specScale > 0.001f)
    {
        const float r = clamp(bsdf.Roughness, 0.045f, 1.0f);
        const float a = r * r;
        float aX = a;
        float aY = a;
        if (abs(bsdf.Anisotropy) > 1e-3f)
        {
            const float alphaT = max(a * (1.0f + bsdf.Anisotropy), 0.004f);
            const float alphaB = max(a * (1.0f - bsdf.Anisotropy), 0.004f);
            const float cosPhi = dot(T, T1);
            const float cos2Phi = cosPhi * cosPhi;
            const float sin2Phi = saturate(1.0f - cos2Phi);
            aX = alphaT * cos2Phi + alphaB * sin2Phi;
            aY = alphaB * cos2Phi + alphaT * sin2Phi;
        }
        const float3x3 minv = BuildGgxLtcInvMatrix(aX, aY, NdotV);
        const float specFactor = LtcEvaluateClippedQuad(mul(minv, lp0), mul(minv, lp1), mul(minv, lp2), mul(minv, lp3), true);
        const float3 F_ltc = bsdf.F0 + (float3(1.0f, 1.0f, 1.0f) - bsdf.F0) * Pow5(1.0f - NdotV) * (1.0f - bsdf.Roughness * 0.55f);
        specular = F_ltc * emission * (specFactor * specScale * 1.15f);

        if (effectiveCoat > 1e-3f)
        {
            const float coatR = clamp(effectiveCoatRoughness, 0.045f, 1.0f);
            const float coatA = coatR * coatR;
            const float3x3 coatMinv = BuildGgxLtcInvMatrix(coatA, coatA, NdotV);
            const float coatFactor = LtcEvaluateClippedQuad(mul(coatMinv, lp0), mul(coatMinv, lp1), mul(coatMinv, lp2), mul(coatMinv, lp3), true);
            clearcoatArea = emission * (Fc_area * effectiveCoat * coatFactor * specScale * 1.15f);
        }
    }

    float3 sssArea = float3(0.0f, 0.0f, 0.0f);
    if (bsdf.Subsurface > 1e-3f)
    {
        const float3 toCenter = distCenter > 1e-5f ? (lightPos - worldPos) / distCenter : float3(0.0f, 1.0f, 0.0f);
        const float3 backVec = toCenter + N * 0.4f;
        const float backLenSq = dot(backVec, backVec);
        const float3 backDir = backLenSq > 1e-8f ? -normalize(backVec) : -toCenter;
        const float backLit = pow(saturate(dot(V, backDir)), 3.0f);
        const float3 transColor = bsdf.SubsurfaceColor * (0.35f + 0.65f * bsdf.Albedo);
        sssArea = transColor * emission * ((1.0f - bsdf.Metallic) * bsdf.Subsurface * backLit * 0.16f);
    }

    return max((diffuse + specular * sheenBaseAtten + sheenArea + sssArea) * coatAtten + clearcoatArea, float3(0.0f, 0.0f, 0.0f));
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

float3 EvaluateEngineGIIrradiance<let emptyProbeGrid : bool>(float3 worldPos, float3 worldNormal)
{
    const float3 N = dot(worldNormal, worldNormal) > 1e-10f ? normalize(worldNormal) : float3(0.0f, 1.0f, 0.0f);
    const float upHemisphere = saturate(N.y * 0.5f + 0.5f);
    const float horizonWeight = 1.0f - abs(N.y);
    float3 skyIrr = lerp(u_SkyIrradianceSH[2].rgb, u_SkyIrradianceSH[0].rgb, upHemisphere)
        + u_SkyIrradianceSH[1].rgb * (horizonWeight * 0.45f);

    if (u_LightCounts.x > 0u)
    {
        const float3 rawSunDir = u_Lights[0].DirectionRange.xyz;
        const float3 sunDir = dot(rawSunDir, rawSunDir) > 1e-10f ? normalize(rawSunDir) : float3(0.0f, -1.0f, 0.0f);
        const float3 toSun = -sunDir;
        const float forwardScatter = saturate(dot(N, toSun) * 0.5f + 0.5f);
        const float bounceLobe = saturate(dot(N, float3(-toSun.x, abs(toSun.y), -toSun.z)));
        const float3 sunCol = u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f);
        skyIrr += sunCol * (forwardScatter * 0.06f + bounceLobe * 0.04f) * u_SkyIrradianceSH[1].w;
    }

    // M4: Multi-Volume OBB-Rotated Trilinear 6-Face Directional Ambient Cube GI + Sky Occlusion
    const uint volCount = emptyProbeGrid ? 0u : min((uint)round(max(u_GIProbeVolumes[0].Meta.x, 0.0f)), 16u);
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

                // Blend artistic tint gently with raytraced physical irradiance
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
            // Real indoor sky occlusion: roofs & walls naturally block unoccluded sky light leaking!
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
        const float outsideDist = length(max(abs(localOffset) - halfExt, float3(0.0f, 0.0f, 0.0f)));
        if (outsideDist < blendDist)
        {
            const float t = saturate(outsideDist / blendDist);
            const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));
            const float normY = saturate(localOffset.y / halfExt.y * 0.5f + 0.5f);
            const float3 probeIrr = lerp(u_GIProbeBounceColor[1].rgb, u_GIProbeBounceColor[0].rgb, saturate(lerp(upHemisphere, normY, 0.35f))) * bounceIntensity;
            skyIrr = lerp(skyIrr, skyIrr * 0.35f + probeIrr, w);
        }
    }
    return max(skyIrr, float3(0.0f, 0.0f, 0.0f));
}

float3 ApplyAcesTonemap(float3 color)
{
    const float3 x = max(color, float3(0.0f, 0.0f, 0.0f));
    return saturate((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f));
}

float2 ComputeParallaxOcclusionUV(float2 uv, float2 duvdx, float2 duvdy, float3 viewDirTS, float heightScale)
{
    const float vz = max(abs(viewDirTS.z), 0.15f);
    const float numLayers = lerp(24.0f, 8.0f, saturate(vz));
    const float layerDepth = 1.0f / numLayers;
    const float2 deltaUV = (viewDirTS.xy / vz) * heightScale * layerDepth;
    float2 currentUV = uv;
    float currentLayerDepth = 0.0f;
    float currentMapDepth = 1.0f - u_HeightTexture.SampleGrad(currentUV, duvdx, duvdy).r;
    for (int step = 0; step < 24; ++step)
    {
        if (currentLayerDepth >= currentMapDepth)
            break;
        currentUV -= deltaUV;
        currentMapDepth = 1.0f - u_HeightTexture.SampleGrad(currentUV, duvdx, duvdy).r;
        currentLayerDepth += layerDepth;
    }
    const float2 prevUV = currentUV + deltaUV;
    const float afterDepth = currentMapDepth - currentLayerDepth;
    const float beforeDepth = (1.0f - u_HeightTexture.SampleGrad(prevUV, duvdx, duvdy).r) - (currentLayerDepth - layerDepth);
    const float denom = afterDepth - beforeDepth;
    const float weight = (abs(denom) > 1e-5f) ? saturate(afterDepth / denom) : 0.0f;
    return lerp(currentUV, prevUV, weight);
}

// A slub is a short, irregular thickening in one yarn. Its correlation length
// along the yarn is much greater than across it, but it never spans the bolt.
float SlubNoise(float2 p)
{
    const uint2 cell = asuint(int2(floor(p)));
    const float2 t = frac(p);
    const float2 f = t * t * (3.0f - 2.0f * t);
    const uint4 x = cell.x + uint4(0u, 1u, 0u, 1u);
    const uint4 y = cell.y + uint4(0u, 0u, 1u, 1u);
    uint4 hash = (x * 0x8da6b343u) ^ (y * 0xd8163841u);
    hash = (hash ^ (hash >> 16u)) * 0x7feb352du;
    hash ^= hash >> 15u;
    const float4 h = float4(hash >> 8u) * (2.0f / 16777216.0f) - 1.0f;
    const float2 rows = lerp(h.xz, h.yw, f.x);
    return lerp(rows.x, rows.y, f.y);
}

// Return tangent-plane slopes, a change in dye and signed yarn orientation. Yarn
// bundles follow material space, so their phase remains fixed during stretches,
// wind, temporal jitter and cuts. Fade each frequency *before* Nyquist. In the
// distance unresolved filaments are represented by the anisotropic BRDF alone.
float4 FabricWeave(float2 uv, float2 duvdx, float2 duvdy)
{
    const float2 repeats = u_MaterialEx1.xy;
    const float2 thread = uv * repeats;
    const float2 dx = duvdx * repeats;
    const float2 dy = duvdy * repeats;
    const float2 footprint = sqrt(dx * dx + dy * dy);
    const float relief = u_MaterialEx1.z;
    const float twill = u_MaterialEx1.w;
    const float2 warp = float2(0.296f, 0.034f);
    const float2 weft = float2(0.047f, 0.311f);
    const float2 slubWidth = float2(length(footprint * warp), length(footprint * weft));
    if (min(slubWidth.x, slubWidth.y) >= 0.85f) return float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float2 slub = float2(SlubNoise(thread * warp), SlubNoise(thread * weft + 7.37f)) *
        (1.0f - smoothstep(0.38f, 0.85f, slubWidth));
    const float2 phase = (thread + 0.14f * slub.yx) * 3.14159265f;
    const float2 yarnSin = sin(phase);
    const float2 yarnCos = cos(phase);
    // cos(x)cos(y) contains *both* diagonals. Use the wider projected
    // footprint so an oblique film of cloth cannot shimmer at grazing angles.
    const float2 diag = float2(dx.x - dx.y, dy.x - dy.y);
    const float2 antiDiag = float2(dx.x + dx.y, dy.x + dy.y);
    const float crossWidth = 0.5f * sqrt(max(dot(diag, diag), dot(antiDiag, antiDiag)));
    const float crossFade = 1.0f - smoothstep(0.18f, 0.44f, crossWidth);
    const float plain = yarnCos.x * yarnCos.y * crossFade;
    // A repeating four-pick float ridge on twill, filtered along its diagonal.
    const float ridge = sin(0.5f * (phase.x - phase.y) + 0.65f * (slub.y - slub.x)) *
        (1.0f - smoothstep(0.17f, 0.42f, 0.25f * length(diag))) * twill;
    const float over = plain * (1.0f - twill) + ridge;
    const float2 visible = 1.0f - smoothstep(0.19f, 0.45f, footprint);
    // A product of frequencies has an extra sideband. Filter the alternating
    // over/under term separately from the round undulations of the yarns.
    const float2 alternation = 1.0f - smoothstep(0.19f, 0.45f, footprint + crossWidth);
    const float2 weights = 0.5f * (visible + float2(over, -over) * alternation);
    float2 slope = 2.0f * yarnSin * yarnCos * weights * (0.25f + 0.055f * slub);
    // Unbleached, high-relief bundles retain variation in dye uptake even
    // when the much finer over/under pattern has fallen below pixel size.
    // Reuse the filtered material-space signal so the grain follows a fold.
    const float coarse = smoothstep(0.60f, 1.0f, relief) * (1.0f - twill);
    float dye = dot(slub, float2(0.046f, 0.037f)) * (1.0f + 0.92f * coarse) + 0.016f * ridge
        + (0.079f + 0.045f * coarse) * dot(yarnCos * yarnCos - 0.5f, weights);
    // Close up, resolve a few fine, slightly twisted fibres inside each
    // bundle. Their own bandwidth cuts them out well before the yarns fade.
    if (min(footprint.x, footprint.y) < 0.15f)
    {
        const float2 twist = float2(0.064f, -0.081f);
        const float2 fineWidth = 3.0f * footprint + abs(twist) * footprint.yx;
        const float2 fine = sin(6.2831853f * (3.0f * thread + twist * thread.yx + 0.28f * slub)) *
            (1.0f - smoothstep(0.16f, 0.42f, fineWidth));
        slope += 0.041f * fine;
        dye += 0.013f * (fine.x + fine.y);
    }
    slope += (0.034f + 0.034f * coarse) * slub + float2(0.018f, -0.018f) * ridge;
    return float4(slope, dye, over) * relief;
}

float3 ResolveSurfaceEmission(float2 uv, float2 duvdx, float2 duvdy)
{
    float3 emission = pow(max(u_Emissive.rgb, float3(0.0f, 0.0f, 0.0f)), 2.2f);
    if (u_TexFlagsEx.z > 0.5f)
        emission *= u_EmissiveTexture.SampleGrad(uv, duvdx, duvdy).rgb;
    return emission;
}

PS_OUTPUT ShadeSurface<let opaqueWeave : bool>(VS_OUTPUT input)
{
    PS_OUTPUT output;

    // Bayer 4x4 Dithered LOD Cross-Fade (1..127 = fading out old LOD, 128..255 = fading in new LOD, complementary)
    const int lodFadeByte = (u_EntityId.z >> 8) & 255;
    if (!opaqueWeave && lodFadeByte != 0)
    {
        const float bayer = Bayer4x4Threshold(input.Position.xy);
        if (lodFadeByte < 128)
        {
            const float keepRatio = float(lodFadeByte) / 127.0f;
            if (bayer > keepRatio) discard;
        }
        else
        {
            const float fadeInRatio = float(lodFadeByte - 128) / 127.0f;
            if (bayer <= (1.0f - fadeInRatio)) discard;
        }
    }

    const float3 worldPos = input.v_WorldPosition;
    float3 geomNormal = dot(input.v_Normal, input.v_Normal) > 1e-10f
        ? normalize(input.v_Normal) : float3(0.0f, 1.0f, 0.0f);
    const float3 toCam = u_CameraPositionAO.xyz - worldPos;
    const float3 viewDirection = dot(toCam, toCam) > 1e-8f ? normalize(toCam) : float3(0.0f, 0.0f, 1.0f);
    float doubleSidedFlip = 1.0f;
    if (u_Flags.z > 0.5f && dot(geomNormal, viewDirection) < 0.0f)
    {
        geomNormal = -geomNormal;
        doubleSidedFlip = -1.0f;
    }

    const float3 dpdx = ddx(worldPos);
    const float3 dpdy = ddy(worldPos);
    const float2 duvdx = ddx(input.v_TexCoord);
    const float2 duvdy = ddy(input.v_TexCoord);

    float3 geomTangent;
    float tangentHandedness = 1.0f;
    if (abs(input.v_Tangent.w) > 0.5f && dot(input.v_Tangent.xyz, input.v_Tangent.xyz) > 1e-8f)
    {
        float3 orthoT = input.v_Tangent.xyz - geomNormal * dot(input.v_Tangent.xyz, geomNormal);
        if (dot(orthoT, orthoT) > 1e-8f)
        {
            geomTangent = normalize(orthoT);
            tangentHandedness = input.v_Tangent.w < 0.0f ? -1.0f : 1.0f;
        }
        else
        {
            const float3 axis = abs(geomNormal.y) < 0.99f
                ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
            geomTangent = normalize(cross(axis, geomNormal));
        }
    }
    else
    {
        float3 rawTangent = dpdx * duvdy.y - dpdy * duvdx.y;
        rawTangent = rawTangent - geomNormal * dot(rawTangent, geomNormal);
        if (dot(rawTangent, rawTangent) < 1e-12f)
        {
            const float3 axis = abs(geomNormal.y) < 0.99f
                ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
            rawTangent = cross(axis, geomNormal);
        }
        geomTangent = normalize(rawTangent);
    }
    tangentHandedness *= doubleSidedFlip;
    const float3 geomBitangent = normalize(cross(geomNormal, geomTangent)) * tangentHandedness;

    const uint shadingModel = opaqueWeave ? 0u : (uint)(((u_EntityId.z >> 4) & 3) | (((u_EntityId.z >> 16) & 1) << 2));
    const bool clothReceiver = opaqueWeave || (u_EntityId.z & (1 << 17)) != 0;
    const bool fabric = clothReceiver && shadingModel == 0u;
    const float3 viewTS = float3(
        dot(viewDirection, geomTangent),
        dot(viewDirection, geomBitangent),
        dot(viewDirection, geomNormal));

    float2 sampleUV = input.v_TexCoord;
    if (shadingModel == 2u)
    {
        const float irisDepth = clamp(u_MaterialEx1.y, 0.0f, 0.5f);
        if (irisDepth > 1e-4f)
        {
            const float irisRadial = length(sampleUV - float2(0.5f, 0.5f)) * 2.0f;
            const float irisMask = (1.0f - smoothstep(0.20f, 0.95f, irisRadial)) * saturate(viewTS.z * 2.5f);
            const float eta = 1.0f / 1.376f;
            const float cosI = clamp(viewTS.z, 0.15f, 1.0f);
            const float cosT = sqrt(max(1.0f - eta * eta * (1.0f - cosI * cosI), 0.0625f));
            const float2 refractOffset = (viewTS.xy * (eta / cosT)) * (irisDepth * 0.25f * irisMask);
            sampleUV -= refractOffset;
        }
    }
    if (!opaqueWeave && u_TexFlagsEx.w > 0.5f && u_MaterialEx0.z > 1e-4f)
    {
        sampleUV = ComputeParallaxOcclusionUV(sampleUV, duvdx, duvdy, viewTS, clamp(u_MaterialEx0.z, 0.0f, 0.25f));
    }

    const float3 baseColorLinear = pow(saturate(input.v_BaseColor.rgb), 2.2f);
    float3 albedo = baseColorLinear * saturate(input.v_Color.rgb);
    float alpha = saturate(input.v_BaseColor.a) * saturate(input.v_Color.a);
    if (u_Flags.x > 0.5f)
    {
        const float4 texAlbedo = u_AlbedoTexture.SampleGrad(sampleUV, duvdx, duvdy);
        albedo *= texAlbedo.rgb;
        alpha *= texAlbedo.a;
    }
    if (shadingModel == 2u)
    {
        const float limbusStrength = saturate(u_MaterialEx1.z);
        if (limbusStrength > 1e-4f)
        {
            const float limbusRadial = length(sampleUV - float2(0.5f, 0.5f)) * 2.0f;
            const float limbusBand = smoothstep(0.52f, 0.74f, limbusRadial) * (1.0f - smoothstep(0.76f, 0.96f, limbusRadial));
            albedo *= (1.0f - limbusStrength * 0.72f * limbusBand);
        }
    }
    const bool translucent = (u_EntityId.z & (1 << 19)) != 0;
    if (!opaqueWeave && (((u_EntityId.z & 8) != 0 && alpha < u_MaterialEx0.w) ||
        (translucent && alpha <= 0.0f)))
        discard;

    // The preview already contains its backdrop. Opaque and surviving masked
    // fragments cover it fully. Transparent and additive pipelines use SrcAlpha.
    if ((u_LightCounts.z & (1u << 30u)) != 0u && !translucent)
        alpha = 1.0f;

    // Woven dye is part of the base colour, independent of the lighting model.
    const bool woven = opaqueWeave || (u_EntityId.z & (1 << 18)) != 0;
    float4 weave = float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float lip = woven ? input.v_TexCoord1.y : 0.0f;
    const float fray = saturate(lip);
    if (woven)
    {
        weave = FabricWeave(sampleUV, duvdx, duvdy);
        // The clean cross-section is denser and slightly darker. Pulled-out
        // fibres scatter more and expose the lighter interior of the yarn.
        albedo *= 1.0f + weave.z - 0.11f * abs(lip) + 0.26f * fray;
    }

    const uint previewMode = (u_LightCounts.z >> 28u) & 3u;
    if (shadingModel == 4u || previewMode == 1u || previewMode == 2u)
    {
        const float3 unlitAlbedo = max(albedo, float3(0.0f, 0.0f, 0.0f));
        float3 unlitColor = unlitAlbedo;
        if (previewMode != 1u)
        {
            const float3 emission = ResolveSurfaceEmission(sampleUV, duvdx, duvdy);
            unlitColor = previewMode == 2u ? emission : unlitAlbedo + emission;
        }
        if (u_SkyIrradianceSH[2].w > 1.5f)
        {
            output.Color = float4(max(unlitColor, float3(0.0f, 0.0f, 0.0f)), alpha);
        }
        else
        {
            if (u_SkyIrradianceSH[2].w > 0.5f)
                unlitColor = ApplyAcesTonemap(unlitColor);
            output.Color = float4(pow(saturate(unlitColor), 1.0f / 2.2f), alpha);
        }
        output.EntityID = input.v_EntityId;
        output.GBuffer = float4(0.0f, 0.0f, 0.0f, -1.0f);
        output.Albedo = float4(sqrt(saturate(unlitAlbedo)), 0.0f);
        return output;
    }

    const bool hasWrinkleTex = (u_EntityId.z & 64) != 0 && (shadingModel == 1u) && (u_MaterialEx1.w > 1e-4f);
    float3 normal = geomNormal;
    if (!opaqueWeave && (u_Flags.y > 0.5f || hasWrinkleTex))
    {
        float3 tangentNormal = float3(0.0f, 0.0f, 1.0f);
        if (u_Flags.y > 0.5f)
        {
            const float3 sampled = u_NormalTexture.SampleGrad(sampleUV, duvdx, duvdy).xyz * 2.0f - 1.0f;
            tangentNormal = u_Flags.w > 0.5f
                ? float3(sampled.xy, sqrt(saturate(1.0f - dot(sampled.xy, sampled.xy))))
                : sampled;
        }
        if (hasWrinkleTex)
        {
            const float3 wSampled = u_WrinkleNormalTexture.SampleGrad(sampleUV, duvdx, duvdy).xyz * 2.0f - 1.0f;
            const float3 wrinkleTS = ((u_EntityId.z & 128) != 0)
                ? float3(wSampled.xy, sqrt(saturate(1.0f - dot(wSampled.xy, wSampled.xy))))
                : wSampled;
            const float wrinkleWeight = clamp(u_MaterialEx1.w, 0.0f, 2.0f);
            tangentNormal = normalize(float3(
                tangentNormal.xy + wrinkleTS.xy * wrinkleWeight,
                max(tangentNormal.z, 1e-4f)));
        }
        normal = geomTangent * tangentNormal.x + geomBitangent * tangentNormal.y + geomNormal * tangentNormal.z;
    }

    if (woven)
        normal += geomTangent * weave.x + geomBitangent * weave.y;
    const float3 N = dot(normal, normal) > 1e-10f ? normalize(normal) : float3(0.0f, 1.0f, 0.0f);
    float3 T = geomTangent - N * dot(geomTangent, N);
    if (dot(T, T) < 1e-8f)
    {
        const float3 axis = abs(N.y) < 0.99f
            ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
        T = cross(axis, N);
    }
    T = normalize(T);
    const float3 B = normalize(cross(N, T)) * tangentHandedness;

    float metallic = saturate(u_MetallicRoughness.x);
    float roughness = clamp(u_MetallicRoughness.y, 0.04f, 1.0f);
    if (u_TexFlagsEx.x > 0.5f)
    {
        const float4 mrSample = u_MetallicRoughnessTexture.SampleGrad(sampleUV, duvdx, duvdy);
        roughness = clamp(roughness * mrSample.g, 0.04f, 1.0f);
        metallic = saturate(metallic * mrSample.b);
    }
    if (woven)
        roughness = clamp(roughness - 0.80f * weave.z + 0.085f * abs(lip), 0.04f, 1.0f);
    float materialAO = 1.0f;
    if (u_TexFlagsEx.y > 0.5f)
    {
        const float occ = u_OcclusionTexture.SampleGrad(sampleUV, duvdx, duvdy).r;
        materialAO = lerp(1.0f, occ, saturate(u_SubsurfaceColor.a));
    }

    const float3 cleanAlbedo = max(albedo, float3(0.0f, 0.0f, 0.0f));
    const float3 F0 = lerp(float3(0.04f, 0.04f, 0.04f), cleanAlbedo, metallic);

    SurfaceBSDF bsdf;
    bsdf.Albedo = cleanAlbedo;
    // Multiple scattering through dyed fibres colours the fuzz. The generic
    // nearly-white sheen washes out dark fabrics even at normal incidence.
    bsdf.SheenColor = fabric
        ? 0.14f + 0.86f * sqrt(saturate(cleanAlbedo))
        : lerp(float3(1.0f, 1.0f, 1.0f), saturate(cleanAlbedo * 1.15f + 0.08f), 0.35f);
    bsdf.Metallic = metallic;
    bsdf.Roughness = roughness;
    bsdf.F0 = F0;
    bsdf.SubsurfaceColor = pow(saturate(u_SubsurfaceColor.rgb), 2.2f);
    bsdf.Subsurface = saturate(u_MetallicRoughness.z);
    bsdf.Anisotropy = clamp(u_MetallicRoughness.w, -0.95f, 0.95f);
    bsdf.Sheen = saturate(u_Emissive.w);
    if (woven)
    {
        // Resolved warp and weft exchange the broad and narrow GGX axes.
        // As the weave fades, the authored average lobe takes over again.
        const float orientation = 1.0f - abs(weave.w) + 1.45f * weave.w;
        bsdf.Anisotropy = clamp(bsdf.Anisotropy * orientation, -0.95f, 0.95f);
        bsdf.Sheen = saturate(bsdf.Sheen * (1.0f + 1.8f * weave.z + 0.45f * fray));
        // Approximate optical depth relative to a 3 mm reference sheet,
        // retaining the artist's transmission, including a true zero.
        const float opticalDepth = 1.555f / (1.0f + 185.0f * max(input.v_TexCoord1.x, 0.0f));
        bsdf.Subsurface = saturate(bsdf.Subsurface * opticalDepth * (1.0f - weave.z + 0.25f * fray));
    }
    bsdf.ClearCoat = saturate(u_MaterialEx0.x);
    bsdf.ClearCoatRoughness = clamp(u_MaterialEx0.y, 0.04f, 1.0f);
    bsdf.ShadingModel = shadingModel;
    if (!opaqueWeave && bsdf.ShadingModel == 1u && bsdf.Subsurface < 0.25f)
        bsdf.Subsurface = 0.55f;

    const float NdotV = max(dot(N, viewDirection), 1e-4f);

    const float3 diffuseIrradiance = EvaluateEngineGIIrradiance<opaqueWeave>(worldPos, N);
    float3 sssDiffuseIrr = diffuseIrradiance;
    if (bsdf.Subsurface > 1e-3f)
    {
        const float3 backIrradiance = EvaluateEngineGIIrradiance<opaqueWeave>(worldPos, -N);
        sssDiffuseIrr = lerp(diffuseIrradiance,
            diffuseIrradiance * 0.65f + backIrradiance * bsdf.SubsurfaceColor * 0.35f,
            bsdf.Subsurface * (1.0f - metallic));
    }

    const float3 oneMinusRough = float3(1.0f - roughness, 1.0f - roughness, 1.0f - roughness);
    const float3 F_ibl = F0 + (max(oneMinusRough, F0) - F0) * Pow5(1.0f - NdotV);
    const float3 kD_ibl = (float3(1.0f, 1.0f, 1.0f) - F_ibl) * (1.0f - metallic);

    const float aoStrength = saturate(u_CameraPositionAO.w);
    const float hemiCavityAO = clamp(N.y * 0.35f + 0.65f, 0.25f, 1.0f);
    const float3 dNdx = ddx(N);
    const float3 dNdy = ddy(N);
    const float curvature = saturate((length(dNdx) + length(dNdy)) * 0.75f);
    const float rawAO = clamp(lerp(1.0f, hemiCavityAO * (1.0f - curvature * 0.30f), aoStrength * 0.65f) * materialAO, 0.05f, 1.0f);
    const float3 multiBounceAO = float3(rawAO, rawAO, rawAO) + (1.0f - rawAO) * rawAO * cleanAlbedo * 0.45f;

    // With prefiltered environment reflections, the post pass already owns
    // specular IBL. Avoid a redundant irradiance lookup for each fabric pixel.
    float3 specularIBL = float3(0.0f, 0.0f, 0.0f);
    if (u_SkyIrradianceSH[2].w <= 2.5f)
    {
        float3 reflN = N;
        if (abs(bsdf.Anisotropy) > 1e-3f)
        {
            const float3 anisoDir = bsdf.Anisotropy >= 0.0f ? B : T;
            const float3 anisoTangent = cross(anisoDir, viewDirection);
            const float3 anisoNormal = cross(anisoTangent, anisoDir);
            const float anisoLenSq = dot(anisoNormal, anisoNormal);
            if (anisoLenSq > 1e-8f)
            {
                const float bendFactor = abs(bsdf.Anisotropy) * saturate(5.0f * roughness);
                reflN = normalize(lerp(N, anisoNormal * rsqrt(anisoLenSq), bendFactor * 0.55f));
            }
        }
        const float3 R = reflect(-viewDirection, reflN);
        float3 reflEnvIrr = EvaluateEngineGIIrradiance<opaqueWeave>(worldPos, R);
        const float horizonBand = pow(saturate(1.0f - abs(R.y)), lerp(6.0f, 1.5f, roughness));
        reflEnvIrr += u_SkyIrradianceSH[1].rgb * (horizonBand * (1.0f - roughness) * 0.45f);
        if (u_LightCounts.x > 0u)
        {
            const float3 sunDirRefl = dot(u_Lights[0].DirectionRange.xyz, u_Lights[0].DirectionRange.xyz) > 1e-10f
                ? -normalize(u_Lights[0].DirectionRange.xyz) : float3(0.0f, 1.0f, 0.0f);
            const float sunLobeExp = lerp(96.0f, 4.0f, roughness * roughness);
            const float sunGlint = pow(saturate(dot(R, sunDirRefl)), sunLobeExp) * (1.0f - roughness * 0.85f);
            reflEnvIrr += u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f) * (sunGlint * 0.65f);
        }
        const float specOcclusion = saturate(pow(max(NdotV + rawAO, 1e-4f), roughness * roughness) - 1.0f + rawAO);
        const float envMipAtten = 1.0f - roughness * 0.65f;
        specularIBL = reflEnvIrr * F_ibl * envMipAtten * specOcclusion * max(0.0f, u_SkyIrradianceSH[0].w);
    }

    float sheenBaseAttenIBL = 1.0f;
    float3 sheenIBL = float3(0.0f, 0.0f, 0.0f);
    if (bsdf.Sheen > 1e-3f)
    {
        const float sheenR = clamp(roughness, 0.08f, 1.0f);
        const float grazing = 1.0f - saturate(NdotV);
        const float sheenE = SheenDirectionalAlbedo(NdotV, sheenR) *
            (fabric ? 0.24f + 0.76f * grazing * grazing : 1.0f);
        const float3 sheenColor = bsdf.SheenColor;
        sheenIBL = diffuseIrradiance * sheenColor * (bsdf.Sheen * sheenE * 0.85f) * multiBounceAO;
        const float sheenMax = max(sheenColor.r, max(sheenColor.g, sheenColor.b)) * bsdf.Sheen;
        sheenBaseAttenIBL = saturate(1.0f - sheenMax * sheenE);
    }

    float effectiveCoatRoughness = 0.08f;
    float effectiveCoat = ResolveEffectiveClearCoat(
        bsdf.ClearCoat, bsdf.ClearCoatRoughness, metallic, roughness, bsdf.Sheen, effectiveCoatRoughness);
    if (!opaqueWeave && bsdf.ShadingModel == 2u)
    {
        effectiveCoat = max(effectiveCoat, 0.92f);
        effectiveCoatRoughness = min(effectiveCoatRoughness, 0.028f);
    }
    const float Fc_ibl = 0.04f + 0.96f * Pow5(1.0f - NdotV);
    const float coatAttenIBL = saturate(1.0f - Fc_ibl * effectiveCoat);
    float3 clearcoatIBL = float3(0.0f, 0.0f, 0.0f);
    if (effectiveCoat > 1e-3f && u_SkyIrradianceSH[2].w <= 2.5f)
    {
        const float3 R_coat = reflect(-viewDirection, N);
        float3 coatEnvIrr = EvaluateEngineGIIrradiance<opaqueWeave>(worldPos, R_coat);
        const float coatHorizon = pow(saturate(1.0f - abs(R_coat.y)), lerp(6.0f, 1.5f, effectiveCoatRoughness));
        coatEnvIrr += u_SkyIrradianceSH[1].rgb * (coatHorizon * (1.0f - effectiveCoatRoughness) * 0.45f);
        if (u_LightCounts.x > 0u)
        {
            const float3 sunDirCoat = dot(u_Lights[0].DirectionRange.xyz, u_Lights[0].DirectionRange.xyz) > 1e-10f
                ? -normalize(u_Lights[0].DirectionRange.xyz) : float3(0.0f, 1.0f, 0.0f);
            const float coatSunExp = lerp(128.0f, 8.0f, effectiveCoatRoughness * effectiveCoatRoughness);
            const float coatSunGlint = pow(saturate(dot(R_coat, sunDirCoat)), coatSunExp) * (1.0f - effectiveCoatRoughness * 0.85f);
            coatEnvIrr += u_Lights[0].ColorIntensity.rgb * min(u_Lights[0].ColorIntensity.a, 4.0f) * (coatSunGlint * 0.65f);
        }
        const float coatEnvAtten = 1.0f - effectiveCoatRoughness * 0.65f;
        const float coatSpecOcc = saturate(pow(max(NdotV + rawAO, 1e-4f), effectiveCoatRoughness * effectiveCoatRoughness) - 1.0f + rawAO);
        clearcoatIBL = coatEnvIrr * (Fc_ibl * effectiveCoat * coatEnvAtten * coatSpecOcc * max(0.0f, u_SkyIrradianceSH[0].w));
    }

    float3 litColor = (kD_ibl * sheenBaseAttenIBL * cleanAlbedo * sssDiffuseIrr * multiBounceAO
        + specularIBL * sheenBaseAttenIBL
        + sheenIBL) * coatAttenIBL + clearcoatIBL;

    int cascadeIndex = -1;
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
                litColor += EvaluateAreaLight(light, worldPos, N, T, B, viewDirection, bsdf);
                continue;
            }

            float3 toLight = float3(0.0f, 1.0f, 0.0f);
            float attenuation = 1.0f;
            float visibility = 1.0f;

            if (lightType > 0.5f && lightType < 1.5f)
            {
                const float3 rawDir = light.DirectionRange.xyz;
                toLight = dot(rawDir, rawDir) > 1e-10f ? -normalize(rawDir) : float3(0.0f, 1.0f, 0.0f);
                if (light.Extra0.z >= -0.5f && (u_ShadowParams.x > 0.5f || (u_LightCounts.z & 0x100u) != 0u))
                {
                    int cIndex = -1;
                    // Bias thin receivers towards the light, even when viewing
                    // the transmitted side. The fibre normal is shading only.
                    const float3 receiverN = fabric ? (dot(geomNormal, toLight) < 0.0f ? -geomNormal : geomNormal) : N;
                    const float shadowVis = SampleDirectionalShadow<opaqueWeave>(worldPos, receiverN, toLight, screenPos, cIndex);
                    if (u_ShadowParams.x > 0.5f)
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
                if (shadowSlot >= 0 && u_ShadowParams.x > 0.5f)
                    visibility = SampleLocalSpotShadow(shadowSlot, worldPos, fabric ? geomNormal : N, toLight, screenPos);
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
                if (pointShadowSlot >= 0 && u_ShadowParams.x > 0.5f)
                    visibility = SampleLocalPointShadow(pointShadowSlot, light.PositionType.xyz, worldPos, fabric ? geomNormal : N, toLight, screenPos);
            }

            const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
            litColor += EvaluateDirectBSDF<opaqueWeave>(N, T, B, viewDirection, toLight, bsdf, radiance);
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
                if (u_ShadowParams.x > 0.5f || (u_LightCounts.z & 0x100u) != 0u)
                {
                    int cIndex = -1;
                    const float3 receiverN = fabric ? (dot(geomNormal, toLight) < 0.0f ? -geomNormal : geomNormal) : N;
                    const float shadowVis = SampleDirectionalShadow<opaqueWeave>(worldPos, receiverN, toLight, screenPos, cIndex);
                    if (u_ShadowParams.x > 0.5f)
                        visibility = shadowVis;
                    if (cIndex >= 0)
                        cascadeIndex = cIndex;
                }
            }
            else if (lightType > 1.5f)
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float dist = length(offset);
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - dist / max(light.DirectionRange.w, 1e-4f));
                attenuation = falloff * falloff;
                const float3 spotDir = normalize(light.DirectionRange.xyz);
                const float cosAngle = dot(spotDir, -toLight);
                const float sf = saturate((cosAngle - light.SpotAngles.y) / max(light.SpotAngles.x - light.SpotAngles.y, 1e-4f));
                attenuation *= sf * sf;
            }
            else
            {
                const float3 offset = light.PositionType.xyz - worldPos;
                const float dist = length(offset);
                toLight = dist > 1e-5f ? offset / dist : float3(0.0f, 1.0f, 0.0f);
                const float falloff = saturate(1.0f - dist / max(light.DirectionRange.x, 1e-4f));
                attenuation = falloff * falloff;
            }

            const float3 radiance = light.ColorIntensity.rgb * light.ColorIntensity.a * attenuation * visibility;
            litColor += EvaluateDirectBSDF<opaqueWeave>(N, T, B, viewDirection, toLight, bsdf, radiance);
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

    litColor += ResolveSurfaceEmission(sampleUV, duvdx, duvdy);

    if (u_SkyIrradianceSH[2].w > 1.5f)
    {
        output.Color = float4(max(litColor, float3(0.0f, 0.0f, 0.0f)), alpha);
    }
    else
    {
        if (u_SkyIrradianceSH[2].w > 0.5f)
            litColor = ApplyAcesTonemap(litColor);
        output.Color = float4(pow(saturate(litColor), 1.0f / 2.2f), alpha);
    }

    output.EntityID = input.v_EntityId;
    output.GBuffer = float4(OctEncodeNormal(N), roughness, metallic);
    const float albedoAlpha = (bsdf.ShadingModel == 1u)
        ? (0.5f + 0.5f * clamp(u_MaterialEx1.x, 0.02f, 1.0f))
        : 0.25f;
    output.Albedo = float4(sqrt(saturate(cleanAlbedo)), albedoAlpha);
    return output;
}

PS_OUTPUT PSMain(VS_OUTPUT input)
{
    return ShadeSurface<false>(input);
}

// SubmitObject selects this entry only for opaque, default-lit woven cloth
// with no normal/height override, no dither transition and no grid volumes.
// Keep the full lighting, analytic GI, texture and four-target output path.
[earlydepthstencil]
PS_OUTPUT PSCloth(VS_OUTPUT input)
{
    return ShadeSurface<true>(input);
}

