// WorldEngine Spatio-Temporal Accumulation, Reprojection & Filmic Linear-HDR TAA Shader
// Entry points:
//   - PSTemporalIndirect : Temporal reprojection + variance clamping for SSGI, SSR & Volumetric Fog
//   - PSTaaResolve       : Catmull-Rom 5-tap bicubic + Karis YCoCg 3x3 variance clipping + CAS TAA
//   - PSCopyDepth        : Snapshots current depth + linear view depth for next-frame disocclusion checks

struct VS_INPUT
{
    [[vk::location(0)]] float2 a_Position : POSITION;
    [[vk::location(1)]] float2 a_TexCoord : TEXCOORD0;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 v_TexCoord : TEXCOORD0;
};

[[vk::binding(0, 0)]] cbuffer PostLightingUniforms
{
    float4x4 u_InvProjection;
    float4x4 u_Projection;
    float4x4 u_View;
    float4x4 u_InvView;
    float4 u_ScreenParams;          // x=W, y=H, z=1/W, w=1/H
    float4 u_AoParams;
    float4 u_BloomParams;
    float4 u_GradingParams;
    float4 u_LensParams;
    float4 u_SunDirView;
    float4 u_IndirectParams;        // x=ssgiInt, y=ssrInt, z=frameIndex, w=glDepthConvention(1=GL,0=VK)
    uint4 u_ModeFlags;              // x=tonemapMode, y=qualityPreset, z=flags, w=debugView
    float4 u_ProbeTintIntensity;
    float4 u_ProbeSkyParams;
    float4x4 u_PrevViewProj;        // Previous frame unjittered Projection * View
    float4x4 u_UnjitteredViewProj;  // Current frame unjittered Projection * View
    float4 u_TemporalParams;        // xy=currJitterNDC, zw=prevJitterNDC
    float4 u_ExposureTemporalCtrl;
    float4 u_ProbePosAndFlags;      // xyz=probeWorldPos, w=hasCapturedPmrem(1/0)
    float4 u_ProbeBoxExtents;       // xyz=probeHalfExtents, w=boxProjectionWeight
    float4 u_ProbeBoxAxisX;         // xyz=obbAxisX, w=probeSpatialBlendWeight
    float4 u_ProbeBoxAxisY;         // xyz=obbAxisY, w=skyIblScale
    float4 u_ProbeBoxAxisZ;         // xyz=obbAxisZ, w=0
};

[[vk::binding(1, 0)]] Sampler2D u_SourceColor;
[[vk::binding(2, 0)]] Sampler2D u_DepthTexture;
[[vk::binding(3, 0)]] Sampler2D u_GBufferTexture;
[[vk::binding(4, 0)]] Sampler2D u_AoTexture;
[[vk::binding(5, 0)]] Sampler2D u_BloomTexture;
[[vk::binding(6, 0)]] Sampler2D u_IndirectTexture;
[[vk::binding(7, 0)]] Sampler2D u_SsrTexture;
[[vk::binding(8, 0)]] Sampler2D u_AlbedoTexture;
[[vk::binding(9, 0)]] Sampler2D u_BrdfLutTexture;
[[vk::binding(10, 0)]] Sampler2D u_VolumetricTexture;
[[vk::binding(11, 0)]] Sampler2D u_AuxTexture0;   // History color
[[vk::binding(12, 0)]] Sampler2D u_AuxTexture1;   // Previous depth (raw, linearZ)
[[vk::binding(13, 0)]] Sampler2D u_VelocityTexture; // Dynamic/skinned per-pixel UV velocity (sentinel < -5 = static)

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

float3 ReconstructViewPos(float2 uv, float depth)
{
    const float ndcZ = (u_IndirectParams.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    const float4 clip = float4(uv * 2.0f - 1.0f, ndcZ, 1.0f);
    const float4 vp = mul(u_InvProjection, clip);
    return vp.xyz / max(abs(vp.w), 1e-6f);
}

float3 ReconstructWorldPos(float2 uv, float depth)
{
    const float3 viewPos = ReconstructViewPos(uv, depth);
    return mul(u_InvView, float4(viewPos, 1.0f)).xyz;
}

float ComputePrevUVAndLinearZ(float2 uv, float depth, out float outCurrLinearZ, out float outPrevExpectedZ)
{
    const float3 viewPos = ReconstructViewPos(uv, depth);
    outCurrLinearZ = abs(viewPos.z);
    const float3 worldPos = mul(u_InvView, float4(viewPos, 1.0f)).xyz;
    const float4 prevClip = mul(u_PrevViewProj, float4(worldPos, 1.0f));
    outPrevExpectedZ = max(abs(prevClip.w), 1e-4f);
    return prevClip.w;
}

float2 ReprojectToPrevUV(float2 uv, float depth, out float outExpectedLinearZ)
{
    const float3 viewPos = ReconstructViewPos(uv, depth);
    const float3 worldPos = mul(u_InvView, float4(viewPos, 1.0f)).xyz;
    const float4 prevClip = mul(u_PrevViewProj, float4(worldPos, 1.0f));
    outExpectedLinearZ = max(abs(prevClip.w), 1e-4f);
    if (prevClip.w <= 1e-4f)
        return float2(-10.0f, -10.0f);
    return (prevClip.xy / prevClip.w) * 0.5f + 0.5f;
}

float LuminanceRec709(float3 c)
{
    return dot(max(c, float3(0.0f, 0.0f, 0.0f)), float3(0.2126f, 0.7152f, 0.0722f));
}

float3 ToneCompress(float3 hdr)
{
    const float3 safeHdr = max(hdr, float3(0.0f, 0.0f, 0.0f));
    return safeHdr / (1.0f + LuminanceRec709(safeHdr));
}

float3 ToneDecompress(float3 compressed)
{
    const float3 safeC = clamp(compressed, float3(0.0f, 0.0f, 0.0f), float3(0.9995f, 0.9995f, 0.9995f));
    return safeC / max(1.0f - LuminanceRec709(safeC), 0.0005f);
}

float3 RgbToYCoCg(float3 rgb)
{
    return float3(
        0.25f * rgb.r + 0.50f * rgb.g + 0.25f * rgb.b,
        0.50f * rgb.r - 0.50f * rgb.b,
       -0.25f * rgb.r + 0.50f * rgb.g - 0.25f * rgb.b);
}

float3 YCoCgToRgb(float3 ycocg)
{
    const float tmp = ycocg.x - ycocg.z;
    return float3(tmp + ycocg.y, ycocg.x + ycocg.z, tmp - ycocg.y);
}

// Jimenez / Karis 5-tap optimized Catmull-Rom bicubic history filter (preserves razor sharpness)
float4 SampleHistoryCatmullRom(float2 uv, float2 texSize)
{
    const float2 samplePos = uv * texSize;
    const float2 texPos1 = floor(samplePos - 0.5f) + 0.5f;
    const float2 f = samplePos - texPos1;
    const float2 f2 = f * f;
    const float2 f3 = f2 * f;

    const float2 w0 = f2 - 0.5f * (f3 + f);
    const float2 w1 = 1.5f * f3 - 2.5f * f2 + 1.0f;
    const float2 w3 = 0.5f * (f3 - f2);
    const float2 w2 = 1.0f - w0 - w1 - w3;

    const float2 w12 = w1 + w2;
    const float2 offset12 = w2 / max(w12, float2(1e-5f, 1e-5f));

    const float2 invSize = 1.0f / max(texSize, float2(1.0f, 1.0f));
    const float2 tc0 = clamp((texPos1 - 1.0f) * invSize, 0.0f, 1.0f);
    const float2 tc3 = clamp((texPos1 + 2.0f) * invSize, 0.0f, 1.0f);
    const float2 tc12 = clamp((texPos1 + offset12) * invSize, 0.0f, 1.0f);

    float4 result = float4(0.0f, 0.0f, 0.0f, 0.0f);
    result += u_AuxTexture0.Sample(float2(tc12.x, tc0.y))  * (w12.x * w0.y);
    result += u_AuxTexture0.Sample(float2(tc0.x,  tc12.y)) * (w0.x  * w12.y);
    result += u_AuxTexture0.Sample(float2(tc12.x, tc12.y)) * (w12.x * w12.y);
    result += u_AuxTexture0.Sample(float2(tc3.x,  tc12.y)) * (w3.x  * w12.y);
    result += u_AuxTexture0.Sample(float2(tc12.x, tc3.y))  * (w12.x * w3.y);
    const float weightSum = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
    return max(result / max(weightSum, 1e-5f), float4(0.0f, 0.0f, 0.0f, 0.0f));
}

// 1. Temporal Reprojection & Variance-Clamped Accumulation for SSGI, SSR & Volumetric Fog
[shader("fragment")]
float4 PSTemporalIndirect(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 curr = max(u_SourceColor.Sample(uv), float4(0.0f, 0.0f, 0.0f, 0.0f));

    if (u_ExposureTemporalCtrl.w < 0.5f)
        return curr;

    const float depth = u_DepthTexture.Sample(uv).r;
    // Allow volumetric sky pixels (depth >= 0.99999) to reproject using far direction
    const float reprojectDepth = min(depth, 0.9999f);
    float expectedPrevZ = 1.0f;
    const float2 staticPrevUV = ReprojectToPrevUV(uv, reprojectDepth, expectedPrevZ);
    const float2 dynVel = u_VelocityTexture.Sample(uv).rg;
    const bool hasDynVel = (dynVel.x > -5.0f && dynVel.y > -5.0f);
    const float2 prevUV = hasDynVel ? (uv - dynVel) : staticPrevUV;

    if (prevUV.x < 0.0f || prevUV.x > 1.0f || prevUV.y < 0.0f || prevUV.y > 1.0f)
        return curr;

    // 3x3 neighborhood mean & variance box to suppress ghosting while keeping multi-frame convergence
    const float2 texel = u_ScreenParams.zw;
    float4 m1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 m2 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [unroll] for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll] for (int dx = -1; dx <= 1; ++dx)
        {
            const float2 sUV = clamp(uv + float2(float(dx), float(dy)) * texel, 0.0f, 1.0f);
            const float4 s = max(u_SourceColor.Sample(sUV), float4(0.0f, 0.0f, 0.0f, 0.0f));
            m1 += s;
            m2 += s * s;
        }
    }
    const float4 mean = m1 * (1.0f / 9.0f);
    const float4 stddev = sqrt(max(m2 * (1.0f / 9.0f) - mean * mean, float4(0.0f, 0.0f, 0.0f, 0.0f)));
    const float gamma = 1.85f;
    const float4 boxMin = max(mean - stddev * gamma, float4(0.0f, 0.0f, 0.0f, 0.0f));
    const float4 boxMax = mean + stddev * gamma;

    // Depth disocclusion rejection against previous frame linear depth snapshot
    float disocclusion = 0.0f;
    if (depth < 0.99995f)
    {
        const float2 prevDepthInfo = u_AuxTexture1.Sample(prevUV).rg;
        const float prevLinearZ = prevDepthInfo.g;
        const float relDepthDiff = abs(prevLinearZ - expectedPrevZ) / max(expectedPrevZ, 0.35f);
        disocclusion = smoothstep(0.05f, 0.16f, relDepthDiff);
    }

    const float4 histRaw = max(u_AuxTexture0.Sample(prevUV), float4(0.0f, 0.0f, 0.0f, 0.0f));
    const float4 histClamped = clamp(histRaw, boxMin, boxMax);

    const float motionPx = length((uv - prevUV) * u_ScreenParams.xy);
    const float motionBoost = saturate(motionPx * 0.025f);
    const float baseAlpha = clamp(u_ExposureTemporalCtrl.z, 0.06f, 0.50f);
    const float alpha = saturate(max(baseAlpha + motionBoost * 0.28f, disocclusion));

    return max(lerp(histClamped, curr, alpha), float4(0.0f, 0.0f, 0.0f, 0.0f));
}

// 2. Filmic Linear-HDR Temporal Anti-Aliasing (TAA) with Catmull-Rom + Karis YCoCg Variance Clip + CAS
[shader("fragment")]
float4 PSTaaResolve(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float2 texel = u_ScreenParams.zw;
    const float3 currCenter = max(u_SourceColor.Sample(uv).rgb, float3(0.0f, 0.0f, 0.0f));

    if (u_ExposureTemporalCtrl.w < 0.5f)
        return float4(currCenter, 1.0f);

    // Closest-depth 3x3 dilation prevents foreground silhouettes from inheriting background velocity
    float closestDepth = 1.0f;
    float2 closestUV = uv;
    float3 m1 = float3(0.0f, 0.0f, 0.0f);
    float3 m2 = float3(0.0f, 0.0f, 0.0f);
    float3 minNeighbor = float3(1e9f, 1e9f, 1e9f);
    float3 maxNeighbor = float3(-1e9f, -1e9f, -1e9f);

    [unroll] for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll] for (int dx = -1; dx <= 1; ++dx)
        {
            const float2 sUV = clamp(uv + float2(float(dx), float(dy)) * texel, 0.0f, 1.0f);
            const float d = u_DepthTexture.Sample(sUV).r;
            if (d < closestDepth)
            {
                closestDepth = d;
                closestUV = sUV;
            }
            const float3 sTone = ToneCompress(u_SourceColor.Sample(sUV).rgb);
            const float3 sY = RgbToYCoCg(sTone);
            m1 += sY;
            m2 += sY * sY;
            minNeighbor = min(minNeighbor, sTone);
            maxNeighbor = max(maxNeighbor, sTone);
        }
    }

    // Evaluate dilated foreground velocity at closestUV and apply that velocity to center pixel uv!
    const float reprojectDepth = min(closestDepth, 0.9999f);
    float expectedPrevZ = 1.0f;
    const float2 prevClosestUV = ReprojectToPrevUV(closestUV, reprojectDepth, expectedPrevZ);
    if (prevClosestUV.x < -0.5f || prevClosestUV.x > 1.5f || prevClosestUV.y < -0.5f || prevClosestUV.y > 1.5f)
        return float4(currCenter, 1.0f);

    const float2 dynClosestVel = u_VelocityTexture.Sample(closestUV).rg;
    const bool hasDynVel = (dynClosestVel.x > -5.0f && dynClosestVel.y > -5.0f);
    const float2 velocityUV = hasDynVel ? dynClosestVel : (closestUV - prevClosestUV);
    const float2 prevUV = uv - velocityUV;

    if (prevUV.x < 0.0f || prevUV.x > 1.0f || prevUV.y < 0.0f || prevUV.y > 1.0f)
        return float4(currCenter, 1.0f);

    const float motionPx = length(velocityUV * u_ScreenParams.xy);

    // Adaptive depth disocclusion check
    float disocclusion = 0.0f;
    if (closestDepth < 0.99995f)
    {
        const float prevLinearZ = u_AuxTexture1.Sample(prevUV).g;
        const float relDiff = abs(prevLinearZ - expectedPrevZ) / max(expectedPrevZ, 0.35f);
        disocclusion = smoothstep(0.05f, 0.16f, relDiff);
    }

    // Sample sharp Catmull-Rom history and apply motion-adaptive Karis YCoCg variance clipping
    // Wider variance box at rest (2.15 sigma) prevents sub-pixel Halton jitter from shaking static edges
    const float3 histHdr = SampleHistoryCatmullRom(prevUV, u_ScreenParams.xy).rgb;
    const float3 histY = RgbToYCoCg(ToneCompress(histHdr));

    const float3 meanY = m1 * (1.0f / 9.0f);
    const float3 sigmaY = sqrt(max(m2 * (1.0f / 9.0f) - meanY * meanY, float3(0.0f, 0.0f, 0.0f)));
    const float motionGammaT = smoothstep(0.05f, 2.85f, motionPx);
    const float varianceGamma = lerp(2.15f, 1.20f, saturate(motionGammaT + disocclusion));
    const float3 aabbMin = meanY - sigmaY * varianceGamma;
    const float3 aabbMax = meanY + sigmaY * varianceGamma;

    // Ray-AABB clipping toward mean preserves color hue better than naive component clamping
    const float3 offset = histY - meanY;
    const float3 halfExt = max(0.5f * (aabbMax - aabbMin), float3(1e-4f, 1e-4f, 1e-4f));
    const float3 units = abs(offset / halfExt);
    const float maxUnit = max(units.x, max(units.y, units.z));
    const float3 clippedY = (maxUnit > 1.0f) ? (meanY + offset / maxUnit) : histY;

    const float3 currTone = ToneCompress(currCenter);
    const float3 clippedTone = saturate(YCoCgToRgb(clippedY));

    // Perceptual luma-difference anti-ghosting reactive mask for dynamic objects and rapid motion
    // Strictly preserves restAlpha and varianceGamma=2.15 when stationary (motionPx < 0.05)
    const float lumaDiff = abs(LuminanceRec709(currTone) - LuminanceRec709(clippedTone));
    const float motionMask = smoothstep(0.05f, 0.15f, motionPx);
    const float motionReact = smoothstep(0.15f, 2.50f, motionPx);
    const float lumaReact = smoothstep(0.25f, 0.65f, lumaDiff);

    // Apply Contrast-Adaptive Sharpening (CAS) inside the bounded current sample BEFORE temporal blending
    // so raw un-accumulated jittered high-frequency edges are never injected post-TAA!
    const float3 north = ToneCompress(u_SourceColor.Sample(clamp(uv + float2(0.0f,  texel.y), 0.0f, 1.0f)).rgb);
    const float3 south = ToneCompress(u_SourceColor.Sample(clamp(uv + float2(0.0f, -texel.y), 0.0f, 1.0f)).rgb);
    const float3 east  = ToneCompress(u_SourceColor.Sample(clamp(uv + float2( texel.x, 0.0f), 0.0f, 1.0f)).rgb);
    const float3 west  = ToneCompress(u_SourceColor.Sample(clamp(uv + float2(-texel.x, 0.0f), 0.0f, 1.0f)).rgb);
    const float3 crossAvg = 0.25f * (north + south + east + west);
    const float casWeight = 0.16f * (1.0f - saturate(motionPx * 0.05f)) * (1.0f - disocclusion) * (1.0f - lumaReact * 0.65f);
    const float3 sharpenedCurrTone = clamp(currTone + (currTone - crossAvg) * casWeight, minNeighbor, maxNeighbor);

    // Blackman-Harris sub-pixel jitter distance weight keeps stationary convergence rock-solid
    const float2 jitterPx = u_TemporalParams.xy * u_ScreenParams.xy * 0.5f;
    const float jitterWeight = exp(-2.29f * dot(jitterPx, jitterPx));
    const float restAlpha = 0.055f * jitterWeight;
    const float stationaryJitterGuard = (1.0f - motionMask) * saturate(length(jitterPx) * 2.5f);
    const float reactiveAlpha = max(motionReact * 0.45f, lumaReact * lerp(0.55f, 0.18f, stationaryJitterGuard));
    const float baseAlpha = restAlpha + motionMask * saturate(motionPx * 0.025f) * 0.24f;
    const float alpha = saturate(max(max(baseAlpha, reactiveAlpha), disocclusion * 0.85f));
    const float3 finalTone = saturate(lerp(clippedTone, sharpenedCurrTone, alpha));

    return float4(max(ToneDecompress(finalTone), float3(0.0f, 0.0f, 0.0f)), 1.0f);
}

// 3. Snapshot Current Depth + Linear View Depth into R32G32_SFLOAT for Next-Frame Reprojection
[shader("fragment")]
float4 PSCopyDepth(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float depth = u_DepthTexture.Sample(uv).r;
    const float3 viewPos = ReconstructViewPos(uv, min(depth, 0.99995f));
    const float linearZ = abs(viewPos.z);
    return float4(depth, linearZ, 0.0f, 1.0f);
}
