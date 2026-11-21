// WorldEngine GPU Compute Clustered Forward+ 3D Frustum Light Culling Shader
// Builds view-space AABBs for a 16x9x16 (2,304 cells) exponential-Z frustum grid and assigns
// up to 31 intersecting dynamic lights (packed uint8 indices) per cluster in a single 72KB SSBO.

struct GpuLightEx
{
    float4 PositionType;      // xyz=worldPos, w=type (0=Point, 1=Dir, 2=Spot, 3=Rect, 4=Disk, 5=Tube)
    float4 ColorIntensity;    // rgb=color, a=intensity
    float4 DirectionRange;    // xyz=worldDir, w=range
    float4 Extra0;            // spot: cosInner, cosOuter, shadowSlot, 0; area: halfW, halfH, twoSided, specScale
    float4 Extra1;            // area right axis (xyz) + softness (w)
};

[[vk::binding(0, 0)]] cbuffer ClusterCullUniforms
{
    float4x4 u_InvProjection;
    float4x4 u_View;
    float4 u_DepthParams;     // x=nearZ, y=farZ, z=1.0/log(farZ/nearZ), w=lightCount
    float4 u_ScreenParams;    // x=width, y=height, z=1/width, w=1/height
    uint4 u_GridParams;       // x=16, y=9, z=16, w=enabled(1)
    float4 u_CamForward;      // xyz=world camera forward vector, w=0
};

[[vk::binding(1, 0)]] StructuredBuffer<GpuLightEx> u_DynamicLights;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint4> u_ClusterLightGrid;

static const uint kGridX = 16u;
static const uint kGridY = 9u;
static const uint kGridZ = 16u;
static const uint kHeaderStrideU4 = 4u;

float3 ScreenToViewNear(float2 uv)
{
    const float4 clip = float4(uv * 2.0f - 1.0f, 0.0f, 1.0f);
    const float4 vp = mul(u_InvProjection, clip);
    return vp.xyz / max(abs(vp.w), 1e-5f);
}

float3 IntersectZPlane(float3 rayDir, float zNeg)
{
    const float t = zNeg / min(rayDir.z, -1e-5f);
    return rayDir * t;
}

bool SphereIntersectsAABB(float3 center, float radius, float3 boxMin, float3 boxMax)
{
    const float3 closest = clamp(center, boxMin, boxMax);
    const float3 d = center - closest;
    return dot(d, d) <= (radius * radius);
}

[shader("compute")]
[numthreads(4, 3, 4)]
void CSMain(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint cx = dispatchThreadID.x;
    const uint cy = dispatchThreadID.y;
    const uint cz = dispatchThreadID.z;
    if (cx >= kGridX || cy >= kGridY || cz >= kGridZ)
        return;

    const float nearZ = max(u_DepthParams.x, 0.05f);
    const float farZ = max(u_DepthParams.y, nearZ + 1.0f);
    const uint totalLights = min((uint)round(max(u_DepthParams.w, 0.0f)), 256u);

    if (cx == 0u && cy == 0u && cz == 0u)
    {
        u_ClusterLightGrid[0] = u_GridParams;
        u_ClusterLightGrid[1] = uint4(asuint(nearZ), asuint(farZ), asuint(u_DepthParams.z), totalLights);
        u_ClusterLightGrid[2] = uint4(asuint(u_ScreenParams.x), asuint(u_ScreenParams.y), asuint(u_ScreenParams.z), asuint(u_ScreenParams.w));
        u_ClusterLightGrid[3] = uint4(asuint(u_CamForward.x), asuint(u_CamForward.y), asuint(u_CamForward.z), 0u);
    }

    const float zNearSlice = -nearZ * pow(farZ / nearZ, float(cz) / float(kGridZ));
    const float zFarSlice  = -nearZ * pow(farZ / nearZ, float(cz + 1u) / float(kGridZ));

    const float2 uvMin = float2(float(cx) / float(kGridX), float(cy) / float(kGridY));
    const float2 uvMax = float2(float(cx + 1u) / float(kGridX), float(cy + 1u) / float(kGridY));

    const float3 ray00 = ScreenToViewNear(float2(uvMin.x, uvMin.y));
    const float3 ray10 = ScreenToViewNear(float2(uvMax.x, uvMin.y));
    const float3 ray01 = ScreenToViewNear(float2(uvMin.x, uvMax.y));
    const float3 ray11 = ScreenToViewNear(float2(uvMax.x, uvMax.y));

    const float3 c0 = IntersectZPlane(ray00, zNearSlice);
    const float3 c1 = IntersectZPlane(ray10, zNearSlice);
    const float3 c2 = IntersectZPlane(ray01, zNearSlice);
    const float3 c3 = IntersectZPlane(ray11, zNearSlice);
    const float3 c4 = IntersectZPlane(ray00, zFarSlice);
    const float3 c5 = IntersectZPlane(ray10, zFarSlice);
    const float3 c6 = IntersectZPlane(ray01, zFarSlice);
    const float3 c7 = IntersectZPlane(ray11, zFarSlice);

    const float3 aabbMin = min(min(min(c0, c1), min(c2, c3)), min(min(c4, c5), min(c6, c7)));
    const float3 aabbMax = max(max(max(c0, c1), max(c2, c3)), max(max(c4, c5), max(c6, c7)));

    uint words[8];
    [unroll] for (int w = 0; w < 8; ++w)
        words[w] = 0u;

    uint hitCount = 0u;
    for (uint li = 0u; li < totalLights; ++li)
    {
        if (hitCount >= 31u)
            break;

        const GpuLightEx light = u_DynamicLights[li];
        const float lType = light.PositionType.w;
        bool intersects = false;

        if (lType > 0.5f && lType < 1.5f)
        {
            intersects = true;
        }
        else
        {
            const float3 viewPos = mul(u_View, float4(light.PositionType.xyz, 1.0f)).xyz;
            float range = max(light.DirectionRange.w, 0.25f);
            if (lType > 2.5f)
                range += length(light.Extra0.xy);
            intersects = SphereIntersectsAABB(viewPos, range, aabbMin, aabbMax);
        }

        if (intersects)
        {
            const uint byteSlot = 1u + hitCount;
            const uint wordIdx = byteSlot >> 2u;
            const uint shift = (byteSlot & 3u) * 8u;
            words[wordIdx] |= ((li & 0xFFu) << shift);
            hitCount++;
        }
    }

    words[0] |= (hitCount & 0xFFu);

    const uint clusterIdx = (cz * kGridY + cy) * kGridX + cx;
    const uint baseU4 = kHeaderStrideU4 + clusterIdx * 2u;
    u_ClusterLightGrid[baseU4 + 0u] = uint4(words[0], words[1], words[2], words[3]);
    u_ClusterLightGrid[baseU4 + 1u] = uint4(words[4], words[5], words[6], words[7]);
}