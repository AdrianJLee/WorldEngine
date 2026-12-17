// Indexed, world-space cloth proxy. All graphics passes consume the same two
// outputs. Two float4s encode WModelVertex (P.xyz, N.xyz, UV.xy), no float3
// storage-buffer padding. VertexExt matches the existing 80-byte std430 ABI.
struct Control
{
    float4 positionStress;
    float4 normalContact;
    float4 tangent;
    float4 uvPinThickness;
    float4 color;
};

struct VertexExt
{
    float4 tangent;
    float4 color;
    float4 previousPosition;
    float4 weights1;
    float4 texCoord1AndPad;
};

[[vk::binding(0, 0)]] cbuffer ClothParameters
{
    uint4 u_Counts; // samples, subdivision, valid history, thickness in micrometres
};
[[vk::binding(1, 0)]] StructuredBuffer<Control> u_Control;
[[vk::binding(2, 0)]] StructuredBuffer<uint4> u_Samples;
[[vk::binding(3, 0)]] StructuredBuffer<float4> u_LastRendered;
[[vk::binding(4, 0)]] RWStructuredBuffer<float4> u_Vertices;
[[vk::binding(5, 0)]] RWStructuredBuffer<VertexExt> u_Ext;

float3 UnitOr(float3 v, float3 fallback)
{
    const float l2 = dot(v, v);
    return l2 > 1e-12f ? v * rsqrt(l2) : fallback;
}

// Difference between the cubic Hermite end tangent and the chord. Normalize
// the incoming edge to this segment's length before averaging, so cutting a
// short segment beside a long one cannot pull its silhouette past the corner.
float3 HemTangentDelta(uint at, uint toward, float3 position, float3 chord, bool periodicU)
{
    const uint2 pair = u_Samples[at].yz;
    const uint previous = pair.x == toward ? pair.y : pair.x;
    const float3 incoming = position - u_Control[previous].positionStress.xyz;
    const float len2 = dot(chord, chord);
    const float3 incomingUnit = UnitOr(incoming, float3(0.0f, 0.0f, 0.0f));
    const float cosine = dot(incomingUnit, chord) * rsqrt(max(len2, 1e-12f));
    // A continuous selvage may turn sharply in space when it folds. Test
    // corners on the pattern, so a pleat can round off without also rounding
    // a right-angle blade notch. Degenerate charts retain the spatial test.
    const float2 uv = u_Control[at].uvPinThickness.xy;
    float2 left = uv - u_Control[previous].uvPinThickness.xy;
    float2 right = u_Control[toward].uvPinThickness.xy - uv;
    if (periodicU)
    {
        left.x -= round(left.x);
        right.x -= round(right.x);
    }
    const float area2 = dot(left,left) * dot(right,right);
    const float straight = area2 > 1.e-18f ? smoothstep(0.45f, 0.96f,
        dot(left,right) * rsqrt(max(area2, 1.e-18f))) : 0.0f;
    const float roundness = lerp(smoothstep(0.04f, 0.55f, cosine),
        smoothstep(-0.84f, -0.15f, cosine), straight);
    return (incomingUnit * sqrt(len2) - chord) * (0.5f * roundness);
}

// Smooth value noise with its analytic material-space gradient. Long narrow
// lobes mimic gathered cloth. Their phases are attached to the pattern and
// cannot drift when physics sleeps or when simulation rates change.
float3 CreaseLayer(float2 uv, float2 du, float2 dv, float2 across, float2 along)
{
    const float2 db = float2(dot(du, across), dot(du, along));
    const float2 dc = float2(dot(dv, across), dot(dv, along));
    const float density2 = max(max(dot(db, db), dot(dc, dc)), dot(db - dc, db - dc));
    const float density = sqrt(density2) / float(u_Counts.y);
    const float filter = 1.0f - smoothstep(0.42f, 0.94f, density);
    if (filter <= 0.0f) return float3(0.0f, 0.0f, 0.0f);
    const float2 coord = float2(dot(uv, across), dot(uv, along));
    const float2 cell = floor(coord);
    const float2 t = frac(coord);
    const float2 eased = t * t * (3.0f - 2.0f * t);
    const float2 slope = 6.0f * t * (1.0f - t);
    // Evaluate the same corner with the same arithmetic from either cell.
    const float4 x = cell.x + float4(0.0f, 1.0f, 0.0f, 1.0f);
    const float4 y = cell.y + float4(0.0f, 0.0f, 1.0f, 1.0f);
    float4 h = frac(x * 0.1031f + y * 0.13787f + 0.613f);
    h *= h + 33.33f;
    h = frac(h * h * 2.0f) * 2.0f - 1.0f;
    const float2 rows = lerp(h.xz, h.yw, eased.x);
    const float value = lerp(rows.x, rows.y, eased.y);
    const float2 grad = slope * float2(lerp(h.y - h.x, h.w - h.z, eased.y), rows.y - rows.x);
    return float3(value, grad.x * across + grad.y * along) * filter;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    const uint id = tid.x;
    if (id >= u_Counts.x) return;
    const uint4 src = u_Samples[id];
    const float2 bc = float2(float(src.w & 255u), float((src.w >> 8u) & 255u)) / float(u_Counts.y);
    const float3 w = float3(1.0f - bc.x - bc.y, bc);
    const Control a = u_Control[src.x];
    const bool interpolated = (src.w & 65535u) != 0u;
    const Control b = u_Control[interpolated ? src.y : src.x];
    const Control c = u_Control[interpolated ? src.z : src.x];
    const float4 p = a.positionStress * w.x + b.positionStress * w.y + c.positionStress * w.z;
    const float4 norm = a.normalContact * w.x + b.normalContact * w.y + c.normalContact * w.z;
    float4 uv = a.uvPinThickness * w.x + b.uvPinThickness * w.y + c.uvPinThickness * w.z;
    float2 du = b.uvPinThickness.xy - a.uvPinThickness.xy;
    float2 dv = c.uvPinThickness.xy - a.uvPinThickness.xy;
    if ((src.w & (1u << 17u)) != 0u)
    {
        du.x -= round(du.x);
        dv.x -= round(dv.x);
        uv.x = frac(a.uvPinThickness.x + du.x * bc.x + dv.x * bc.y);
    }
    const float4 tangent = a.tangent * w.x + b.tangent * w.y + c.tangent * w.z;
    float3 pos = p.xyz;
    float3 n = UnitOr(norm.xyz, UnitOr(a.normalContact.xyz, float3(0.0f, 0.0f, 1.0f)));

    // Keep anchors at the exact solver positions. On edges only the endpoints
    // contribute to the position, shared by both adjacent triangles.
    if (interpolated)
    {
        const float3 e1 = b.positionStress.xyz - a.positionStress.xyz;
        const float3 e2 = c.positionStress.xyz - a.positionStress.xyz;
        const float3 area = cross(e1, e2);
        const float longest2 = max(max(dot(e1, e1), dot(e2, e2)), dot(e1 - e2, e1 - e2));
        // Cuts can introduce very thin triangles. Scale both displacement
        // terms down continuously before the altitude reaches zero.
        const float altitude = sqrt(dot(area, area) / max(longest2, 1e-16f));
        const float3 na = a.normalContact.xyz;
        const float3 nb = b.normalContact.xyz;
        const float3 nc = c.normalContact.xyz;
        const float curvature = saturate(1.0f - dot(norm.xyz, norm.xyz));
        const float free = (1.0f - saturate(uv.z)) *
            (1.0f - smoothstep(0.0f, 0.12f, norm.w));
        // Project to the interpolated tangent planes. Suppress overshoot across
        // sharp folds and collisions. Match ClothDeformer::MaxOffset.
        const bool hem = (src.w & (1u << 16u)) != 0u;
        float3 lift;
        if (hem)
        {
            // The contour bends in the plane as well as along the normal.
            // Evaluate just the two tangent terms relative to the chord;
            // they vanish at the original simulation points.
            const bool periodicU = (src.w & (1u << 17u)) != 0u;
            const float3 da = HemTangentDelta(src.x, src.y, a.positionStress.xyz, e1, periodicU);
            const float3 db = HemTangentDelta(src.y, src.x, b.positionStress.xyz, -e1, periodicU);
            lift = (w.x * da + w.y * db) * (w.x * w.y);
        }
        else
        {
            lift = 0.65f * (
                na * (w.x * dot(na, a.positionStress.xyz - p.xyz)) +
                nb * (w.y * dot(nb, b.positionStress.xyz - p.xyz)) +
                nc * (w.z * dot(nc, c.positionStress.xyz - p.xyz)));
        }
        const float maxLift = min(0.006f, (hem ? 0.20f : 0.12f) * altitude);
        const float attenuation = hem ? 1.0f - 0.32f * curvature : 1.0f - curvature;
        pos += lift * min(1.0f, maxLift * rsqrt(max(dot(lift, lift), 1e-14f))) *
            free * attenuation;

        // Two oblique bands of different lengths avoid a periodic corrugation.
        // Bend and measured tensile strain activate detail nonlinearly; even
        // a 1% extension is significant in a stiff woven material.
        const float3 crease =
            0.64f * CreaseLayer(uv.xy, du, dv, float2(47.0f, 8.0f), float2(-1.5f, 6.0f)) +
            0.36f * CreaseLayer(uv.xy, du, dv, float2(27.0f, -14.0f), float2(4.0f, 9.0f));
        const float db = dot(crease.yz, du);
        const float dc = dot(crease.yz, dv);
        const float interior = saturate(1.5f * (1.0f - dot(w, w)));
        const float energy = saturate(3.0f * sqrt(max(0.0f, p.w)) + 4.5f * sqrt(curvature));
        const float amplitude = min(0.002f, 0.085f * altitude) * free * interior * energy * (hem ? 0.35f : 1.0f) /
            max(1.0f, uv.w);
        pos += n * (amplitude * crease.x);

        // World-space gradient of the same displacement, projected onto the
        // tangent plane. Degenerate UVs, torn slivers and nearly folded faces
        // retain their interpolated normal instead of producing an infinity.
        const float3 dualB = cross(e2, n);
        const float det = dot(e1, dualB);
        if (abs(det) > 1e-10f)
        {
            const float3 slope = (dualB * db + cross(n, e1) * dc) * (amplitude / det);
            n = UnitOr(n - slope * min(1.0f, 0.5f * rsqrt(max(dot(slope, slope), 1e-12f))), n);
        }
    }
    // Rim samples have just followed the identical surface evaluation as
    // their roots, including contact suppression, seam unwrap and hem lift.
    // Use the face winding to roll away from the fabric on *both* cut lips.
    const float thickness = float(u_Counts.w) * 1.e-6f * uv.w;
    const uint part = (src.w >> 19u) & 3u;
    float edgeMask = 0.0f;
    if (part != 0u)
    {
        float3 along;
        float span;
        const float3 zero = float3(0.0f, 0.0f, 0.0f);
        if (interpolated)
        {
            const float3 chord = b.positionStress.xyz - a.positionStress.xyz;
            along = UnitOr(chord, zero) * ((src.w & (1u << 22u)) == 0u ? 1.0f : -1.0f);
            span = length(chord);
        }
        else
        {
            // A shared corner has one profile even where the cut turns.
            const float3 incoming = pos - u_Control[src.y].positionStress.xyz;
            const float3 outgoing = u_Control[src.z].positionStress.xyz - pos;
            const float3 outgoingUnit = UnitOr(outgoing, zero);
            along = UnitOr(UnitOr(incoming, zero) + outgoingUnit, outgoingUnit);
            const float inLength = length(incoming);
            const float outLength = length(outgoing);
            span = src.y == src.x || src.z == src.x ? max(inLength, outLength) : min(inLength, outLength);
        }
        const float3 outward = UnitOr(cross(along, n), zero);
        // Mirror ShapeCoarseRim. Keep short slivers bounded and compress the
        // curl at contacts. Only ripped yarns have loose, uneven ends.
        const float width = min(min(thickness, 0.010f), 0.22f * span);
        const float free = (1.0f - saturate(uv.z)) * (1.0f - smoothstep(0.0f, 0.12f, norm.w));
        const bool torn = (src.w & (1u << 21u)) != 0u;
        const float variation = torn ? float(src.w >> 24u) / 255.0f - 0.5f : 0.0f;
        const bool bottom = part == 2u;
        if (part == 3u)
            pos += width * (outward * (1.55f + variation) + n * (1.3f * variation) + along * 0.56f);
        else
            pos += width * (outward * ((bottom ? 0.49f : 0.38f) + 0.54f * variation) +
                n * ((bottom ? -0.5f : 0.5f) + free * (0.22f + 0.62f * variation)));
        n = UnitOr(outward + n * (bottom ? -0.62f : 0.85f), n);
        edgeMask = torn ? 1.0f : -1.0f;
    }
    const float3 axis = abs(n.y) < 0.9f ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 t = UnitOr(tangent.xyz - n * dot(n, tangent.xyz), normalize(cross(axis, n)));
    float3 previous = pos;
    if (u_Counts.z != 0u)
        previous = u_LastRendered[id * 2u].xyz;
    u_Vertices[id * 2u] = float4(pos, n.x);
    // Offset the duplicate only after evaluating geometry so the seam stays watertight.
    if ((src.w & (1u << 18u)) != 0u) uv.x += 1.0f;
    u_Vertices[id * 2u + 1u] = float4(n.yz, uv.xy);
    VertexExt ext;
    ext.tangent = float4(t, tangent.w < 0.0f ? -1.0f : 1.0f);
    ext.color = a.color * w.x + b.color * w.y + c.color * w.z;
    ext.previousPosition = float4(previous, 1.0f);
    ext.weights1 = float4(0, 0, 0, 0);
    ext.texCoord1AndPad = float4(uv.xy, thickness, edgeMask);
    u_Ext[id] = ext;
}
