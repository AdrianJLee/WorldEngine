// WorldEngine GPU-Driven Meshlet Frustum + Backface Normal Cone Culling Compute Shader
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
};

[[vk::binding(1, 0)]] StructuredBuffer<GpuMeshlet> u_Meshlets;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> u_VisibleMeshletIndices;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> u_Stats; // [0]=visible, [1]=frustumCulled, [2]=coneCulled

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

    if (u_CountsFlags.y != 0u)
    {
        [unroll] for (uint p = 0u; p < 6u; ++p)
        {
            const float4 plane = u_FrustumPlanes[p];
            if (dot(plane.xyz, worldCenter) + plane.w < -worldRadius)
            {
                InterlockedAdd(u_Stats[1], 1u);
                return;
            }
        }
    }

    if (u_CountsFlags.z != 0u && m.NormalCone.w < 0.999f)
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
                return;
            }
        }
    }

    uint outSlot = 0u;
    InterlockedAdd(u_Stats[0], 1u, outSlot);
    u_VisibleMeshletIndices[outSlot] = idx;
}