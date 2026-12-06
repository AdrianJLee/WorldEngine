// WorldEngine GPU-Driven Meshlet Frustum + Backface Normal Cone + Hi-Z Occlusion Culling Compute Shader
// Emits 20-byte DrawIndexedIndirect commands (indexCount, instanceCount, firstIndex, vertexOffset, firstInstance).
// Dual-backend SPIR-V (OpenGL 4.6 & Vulkan 1.4).

struct GpuMeshlet
{
    float4 BoundingSphere; // xyz = local center, w = local radius
    float4 NormalCone;     // xyz = local cone axis, w = sin(halfAngle) (>= 1.0 disables cone cull)
    uint4  Ranges;         // x = indexOffset, y = indexCount, z = vertexOffset, w = vertexCount
};

[[vk::binding(0, 0)]] cbuffer MeshletCullUniforms
{
    float4x4 u_Model;
    float4   u_FrustumPlanes[6]; // world-space inward unit planes (xyz=normal, w=d)
    float4   u_CameraPosScale;   // xyz = camera world pos, w = maxScale
    uint4    u_CountsFlags;      // x = meshletCount, y = enableFrustum(1), z = enableCone(1), w = reserved
    float4x4 u_ViewProj;
    float4   u_HiZParams;        // x = hiZW, y = hiZH, z = enableHiZ(0/1), w = isOpenGLDepth(0/1)
};

[[vk::binding(1, 0)]] StructuredBuffer<GpuMeshlet> u_Meshlets;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> u_VisibleMeshletIndices;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> u_Stats; // [0]=visible, [1]=frustumCulled, [2]=coneCulled, [3]=hiZCulled
[[vk::binding(4, 0)]] Sampler2D u_HiZTexture;
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> u_IndirectArgs; // 5 uints/cluster (20B): indexCount, instanceCount, firstIndex, vertexOffset, firstInstance

[shader("compute")]
[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;
    if (idx >= u_CountsFlags.x)
        return;

    const GpuMeshlet m = u_Meshlets[idx];
    const float3 worldCenter = mul(u_Model, float4(m.BoundingSphere.xyz, 1.0f)).xyz;
    const float worldRadius = m.BoundingSphere.w * max(u_CameraPosScale.w, 1e-4f);

    uint instanceCount = 1u;

    if (u_CountsFlags.y != 0u)
    {
        [unroll] for (uint p = 0u; p < 6u; ++p)
        {
            const float4 plane = u_FrustumPlanes[p];
            if (dot(plane.xyz, worldCenter) + plane.w < -worldRadius)
            {
                InterlockedAdd(u_Stats[1], 1u);
                instanceCount = 0u;
                break;
            }
        }
    }

    if (instanceCount != 0u && u_CountsFlags.z != 0u && m.NormalCone.w < 0.999f)
    {
        const float3 axisRaw = mul((float3x3)u_Model, m.NormalCone.xyz);
        const float axisLen = length(axisRaw);
        if (axisLen > 1e-6f)
        {
            const float3 worldAxis = axisRaw / axisLen;
            const float3 camToCenter = worldCenter - u_CameraPosScale.xyz;
            const float dist = length(camToCenter);
            if (dot(camToCenter, worldAxis) >= m.NormalCone.w * dist + worldRadius)
            {
                InterlockedAdd(u_Stats[2], 1u);
                instanceCount = 0u;
            }
        }
    }

    if (instanceCount != 0u && u_HiZParams.z > 0.5f && u_HiZParams.x > 1.0f && u_HiZParams.y > 1.0f)
    {
        const bool isOpenGLDepth = (u_HiZParams.w > 0.5f);
        bool allInFrontOfNear = true;
        float2 uvMin = float2(1e9f, 1e9f);
        float2 uvMax = float2(-1e9f, -1e9f);
        float sphereNearDepth = 1.0f;

        [unroll] for (uint c = 0u; c < 8u; ++c)
        {
            const float3 offset = float3(
                ((c & 1u) != 0u) ? worldRadius : -worldRadius,
                ((c & 2u) != 0u) ? worldRadius : -worldRadius,
                ((c & 4u) != 0u) ? worldRadius : -worldRadius);
            const float4 clip = mul(u_ViewProj, float4(worldCenter + offset, 1.0f));
            if (clip.w <= 1e-4f)
            {
                allInFrontOfNear = false;
                break;
            }
            const float3 ndc = clip.xyz / clip.w;
            const float depth01 = isOpenGLDepth ? (ndc.z * 0.5f + 0.5f) : ndc.z;
            if (depth01 <= 0.0f)
            {
                allInFrontOfNear = false;
                break;
            }
            const float2 cornerUv = ndc.xy * 0.5f + 0.5f;
            uvMin = min(uvMin, cornerUv);
            uvMax = max(uvMax, cornerUv);
            sphereNearDepth = min(sphereNearDepth, depth01);
        }

        if (allInFrontOfNear &&
            uvMin.x > 0.0f && uvMax.x < 1.0f &&
            uvMin.y > 0.0f && uvMax.y < 1.0f)
        {
            const float2 uvSpan = uvMax - uvMin;
            if (uvSpan.x <= 0.25f && uvSpan.y <= 0.25f)
            {
                const float2 texelPad = float2(1.0f / u_HiZParams.x, 1.0f / u_HiZParams.y);
                const float2 sMin = clamp(uvMin - texelPad, float2(0.0f, 0.0f), float2(1.0f, 1.0f));
                const float2 sMax = clamp(uvMax + texelPad, float2(0.0f, 0.0f), float2(1.0f, 1.0f));
                const float2 sMid = (sMin + sMax) * 0.5f;

                // Hi-Z R32G32_SFLOAT stores (minDepth, maxFarthestDepth); conservative test against 4 corners + midpoint
                const float d00 = u_HiZTexture.SampleLevel(float2(sMin.x, sMin.y), 0.0f).g;
                const float d10 = u_HiZTexture.SampleLevel(float2(sMax.x, sMin.y), 0.0f).g;
                const float d01 = u_HiZTexture.SampleLevel(float2(sMin.x, sMax.y), 0.0f).g;
                const float d11 = u_HiZTexture.SampleLevel(float2(sMax.x, sMax.y), 0.0f).g;
                const float d0m = u_HiZTexture.SampleLevel(float2(sMin.x, sMid.y), 0.0f).g;
                const float d1m = u_HiZTexture.SampleLevel(float2(sMax.x, sMid.y), 0.0f).g;
                const float dm0 = u_HiZTexture.SampleLevel(float2(sMid.x, sMin.y), 0.0f).g;
                const float dm1 = u_HiZTexture.SampleLevel(float2(sMid.x, sMax.y), 0.0f).g;
                const float dmm = u_HiZTexture.SampleLevel(sMid, 0.0f).g;
                const float occluderMaxDepth = max(
                    max(max(d00, d10), max(d01, d11)),
                    max(max(max(d0m, d1m), max(dm0, dm1)), dmm));

                if (occluderMaxDepth > 0.0f && sphereNearDepth > occluderMaxDepth + 1e-4f)
                {
                    InterlockedAdd(u_Stats[3], 1u);
                    instanceCount = 0u;
                }
            }
        }
    }

    const uint argBase = idx * 5u;
    u_IndirectArgs[argBase + 0u] = m.Ranges.y;
    u_IndirectArgs[argBase + 1u] = instanceCount;
    u_IndirectArgs[argBase + 2u] = m.Ranges.x;
    u_IndirectArgs[argBase + 3u] = 0u;
    u_IndirectArgs[argBase + 4u] = 0u;

    if (instanceCount != 0u)
    {
        uint outSlot = 0u;
        InterlockedAdd(u_Stats[0], 1u, outSlot);
        u_VisibleMeshletIndices[outSlot] = idx;
    }
}
