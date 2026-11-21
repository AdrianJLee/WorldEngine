// WorldEngine Dual-Stage HDR Lighting Resolve & Filmic Post-Process Composite Shader
// Stage 1 (PSResolveHdr): Combines 3D Linear HDR + Multi-Bounce GTAO + Contact Shadows +
//   Temporal SSGI + True Captured 6-Face GGX PMREM Reflection Probe (OBB Parallax Box Projection)
//   + Temporal Hi-Z SSR + Fdez-Aguera Multi-Scattering GGX Energy Compensation + Lagarde Specular AO
//   + Temporal Volumetric Fog -> RGBA16F.
// Stage 2 (PSMain): Consumes TAA-stabilized Linear HDR + TAA-stabilized Dual-Kawase Bloom +
//   GPU Auto-Exposure (1x1 eye adaptation) -> Filmic Tonemap (AgX/ACES/PBR Neutral/Reinhard),
//   White Balance, Color Grading, Lens FX, exact IEC sRGB, and 13 Viewport Debug Views.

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
    float4 u_ScreenParams;
    float4 u_AoParams;
    float4 u_BloomParams;
    float4 u_GradingParams;
    float4 u_LensParams;
    float4 u_SunDirView;
    float4 u_IndirectParams;
    uint4 u_ModeFlags;
    float4 u_ProbeTintIntensity;
    float4 u_ProbeSkyParams;
    float4x4 u_PrevViewProj;
    float4x4 u_UnjitteredViewProj;
    float4 u_TemporalParams;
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
[[vk::binding(11, 0)]] Sampler2D u_AuxTexture0;   // PSResolveHdr & DebugView 12: PMREM Octahedral Atlas; DebugView 9: Hi-Z
[[vk::binding(12, 0)]] Sampler2D u_AuxTexture1;   // 1x1 Auto-Exposure (adaptedLogLuma, exposureMultiplier)

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

float3 OctDecodeNormal(float2 f)
{
    float3 n = float3(f.x, f.y, 1.0f - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0f) ? -t : t;
    n.y += (n.y >= 0.0f) ? -t : t;
    return normalize(n);
}

float2 OctEncodeDir(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6f);
    if (n.z < 0.0f)
    {
        float2 wrapped = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
        n.xy = wrapped;
    }
    return n.xy * 0.5f + 0.5f;
}

// Samples one roughness band (0..5) of the 384x256 seamless 2-texel-padded Octahedral PMREM Atlas
float3 SamplePmremBand(float2 octUV, int band)
{
    float2 origin;
    float tileSize;
    if (band <= 0)      { origin = float2(0.0f,   0.0f);   tileSize = 256.0f; }
    else if (band == 1) { origin = float2(256.0f, 0.0f);   tileSize = 128.0f; }
    else if (band == 2) { origin = float2(256.0f, 128.0f); tileSize = 64.0f;  }
    else if (band == 3) { origin = float2(320.0f, 128.0f); tileSize = 32.0f;  }
    else if (band == 4) { origin = float2(352.0f, 128.0f); tileSize = 32.0f;  }
    else                { origin = float2(256.0f, 192.0f); tileSize = 32.0f;  }

    const float border = 2.0f;
    const float innerSize = tileSize - border * 2.0f;
    const float2 px = origin + float2(border, border) + saturate(octUV) * innerSize;
    const float2 atlasUV = px / float2(384.0f, 256.0f);
    return max(u_AuxTexture0.Sample(atlasUV).rgb, float3(0.0f, 0.0f, 0.0f));
}

float3 SamplePmremOctAtlas(float3 worldDir, float roughness)
{
    const float3 d = dot(worldDir, worldDir) > 1e-10f ? normalize(worldDir) : float3(0.0f, 1.0f, 0.0f);
    const float2 octUV = OctEncodeDir(d);
    const float bandF = clamp(roughness, 0.0f, 1.0f) * 5.0f;
    const int band0 = clamp((int)floor(bandF), 0, 5);
    const int band1 = min(band0 + 1, 5);
    const float t = frac(bandF);
    const float3 c0 = SamplePmremBand(octUV, band0);
    const float3 c1 = (band1 == band0) ? c0 : SamplePmremBand(octUV, band1);
    return lerp(c0, c1, t);
}

// Parallax-Corrected OBB Box Projection for finite interior Reflection Probes
float3 ApplyParallaxBoxProjection(float3 worldPos, float3 reflDir)
{
    const float boxWeight = saturate(u_ProbeBoxExtents.w);
    if (boxWeight <= 0.001f)
        return reflDir;

    const float3 axisX = u_ProbeBoxAxisX.xyz;
    const float3 axisY = u_ProbeBoxAxisY.xyz;
    const float3 axisZ = u_ProbeBoxAxisZ.xyz;
    const float3 halfExt = max(u_ProbeBoxExtents.xyz, float3(0.1f, 0.1f, 0.1f));
    const float3 rel = worldPos - u_ProbePosAndFlags.xyz;

    const float3 localPos = float3(dot(rel, axisX), dot(rel, axisY), dot(rel, axisZ));
    const float3 localDir = float3(dot(reflDir, axisX), dot(reflDir, axisY), dot(reflDir, axisZ));

    // Only apply box projection smoothly when shading point is inside/near the probe OBB
    const float3 safeDir = float3(
        abs(localDir.x) > 1e-5f ? localDir.x : (localDir.x >= 0.0f ? 1e-5f : -1e-5f),
        abs(localDir.y) > 1e-5f ? localDir.y : (localDir.y >= 0.0f ? 1e-5f : -1e-5f),
        abs(localDir.z) > 1e-5f ? localDir.z : (localDir.z >= 0.0f ? 1e-5f : -1e-5f));
    const float3 tPos = ( halfExt - localPos) / safeDir;
    const float3 tNeg = (-halfExt - localPos) / safeDir;
    const float3 tMax = max(tPos, tNeg);
    const float tHit = min(min(tMax.x, tMax.y), tMax.z);
    if (tHit <= 0.0f)
        return reflDir;

    const float3 localHit = localPos + localDir * tHit;
    const float3 corrWorld = axisX * localHit.x + axisY * localHit.y + axisZ * localHit.z;
    const float corrLenSq = dot(corrWorld, corrWorld);
    if (corrLenSq <= 1e-8f)
        return reflDir;

    const float3 corrDir = corrWorld * rsqrt(corrLenSq);
    const float3 blended = lerp(reflDir, corrDir, boxWeight);
    return dot(blended, blended) > 1e-8f ? normalize(blended) : corrDir;
}

// Physical hemispherical sky reflection fallback for smooth indoor-to-outdoor probe transitions
float3 EvaluateSkyReflectionFallback(float3 reflDir, float roughness, float3 skyEnvTint, float probeInt)
{
    const float upT = saturate(reflDir.y);
    const float downT = saturate(-reflDir.y);
    const float horizonBand = pow(1.0f - abs(reflDir.y), 3.0f);

    const float skyLuma = dot(skyEnvTint, float3(0.2126f, 0.7152f, 0.0722f));
    const float3 groundBounce = skyEnvTint * float3(0.24f, 0.22f, 0.19f);
    const float3 horizonScatter = lerp(skyEnvTint, float3(skyLuma, skyLuma, skyLuma) * float3(1.04f, 1.02f, 0.98f), 0.38f) * 0.92f;
    const float3 zenithSky = skyEnvTint * 1.15f;

    const float3 upperHemi = lerp(horizonScatter, zenithSky, pow(upT, 0.65f));
    const float3 lowerHemi = lerp(horizonScatter, groundBounce, smoothstep(0.0f, 0.65f, downT));
    const float3 sharpEnv = ((reflDir.y >= 0.0f) ? upperHemi : lowerHemi) + horizonScatter * (horizonBand * 0.18f);

    const float3 roughEnv = groundBounce * 0.32f + horizonScatter * 0.38f + zenithSky * 0.30f;
    const float roughSq = roughness * roughness;
    const float roughAtten = saturate(1.0f - roughSq * 0.45f);
    return max(lerp(sharpEnv, roughEnv, roughSq) * roughAtten * probeInt, float3(0.0f, 0.0f, 0.0f));
}

float3 ReconstructViewPos(float2 uv, float depth)
{
    const float ndcZ = (u_IndirectParams.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    const float4 clip = float4(uv * 2.0f - 1.0f, ndcZ, 1.0f);
    const float4 vp = mul(u_InvProjection, clip);
    return vp.xyz / max(abs(vp.w), 1e-6f);
}

float3 MultiBounceGTAO(float visibility, float3 albedo)
{
    float3 a =  2.0404f * albedo - 0.3324f;
    float3 b = -4.7951f * albedo + 0.6417f;
    float3 c =  2.7552f * albedo + 0.6903f;
    float x = saturate(visibility);
    return max(float3(x, x, x), ((x * a + b) * x + c) * x);
}

// Lagarde & de Rousiers (2014) Microfacet Specular Occlusion
// Jimenez Bent-Normal Reflection-Cone Specular Occlusion
float ComputeBentNormalSpecAO(float3 reflDir, float3 bentNormal, float aoVis, float roughness)
{
    const float specConeCos = clamp(1.0f - roughness * roughness * 0.85f, 0.05f, 0.995f);
    const float aoConeCos = clamp(1.0f - aoVis, 0.0f, 0.995f);
    const float align = saturate(dot(reflDir, bentNormal));
    const float coneOverlap = smoothstep(aoConeCos - (1.0f - specConeCos), aoConeCos + (1.0f - specConeCos) + 0.15f, align);
    return lerp(aoVis, saturate(coneOverlap), saturate(1.0f - roughness * 0.7f));
}

float ComputeSpecularOcclusion(float NdotV, float ao, float roughness)
{
    return saturate(pow(max(NdotV + ao, 1e-4f), exp2(-16.0f * roughness - 1.0f)) - 1.0f + ao);
}

float3 AgXDefaultContrastApprox(float3 x)
{
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return + 15.5f     * x4 * x2
           - 40.14f    * x4 * x
           + 31.96f    * x4
           - 6.868f    * x2 * x
           + 0.4298f   * x2
           + 0.1191f   * x
           - 0.00232f;
}

float3 EvaluateAgX(float3 linearColor)
{
    static const float3x3 agxMat = float3x3(
        0.842479062253094f, 0.0784335999999992f, 0.0792237451477643f,
        0.0423282422610123f, 0.878468636469772f, 0.0791661274605434f,
        0.0423756549057051f, 0.0784336f, 0.879142973793104f
    );
    static const float3x3 agxMatInv = float3x3(
         1.19687900512017f,   -0.0980208811401368f, -0.0990297440797205f,
        -0.0528968517574562f,  1.15190312990417f,   -0.0989611768448433f,
        -0.0529716355144438f, -0.0980434501171241f,  1.15107367264116f
    );
    const float minEv = -12.47393f;
    const float maxEv = 4.026069f;

    float3 val = mul(agxMat, max(linearColor, float3(1e-6f, 1e-6f, 1e-6f)));
    val = clamp(log2(max(val, float3(1e-6f, 1e-6f, 1e-6f))), minEv, maxEv);
    val = (val - minEv) / (maxEv - minEv);
    val = AgXDefaultContrastApprox(val);
    val = mul(agxMatInv, val);
    val = saturate(val);

    float luma = dot(val, float3(0.2126f, 0.7152f, 0.0722f));
    val = pow(max(val, float3(1e-5f, 1e-5f, 1e-5f)), 1.08f);
    val = lerp(float3(luma, luma, luma), val, 1.12f);
    return saturate(val);
}

float3 EvaluateAcesFilmic(float3 x)
{
    x = max(x, float3(0.0f, 0.0f, 0.0f));
    return saturate((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f));
}

float3 EvaluatePbrNeutral(float3 color)
{
    const float startCompression = 0.8f - 0.04f;
    const float desaturation = 0.15f;
    color = max(color, float3(0.0f, 0.0f, 0.0f));

    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08f ? x - 6.25f * x * x : 0.04f;
    color -= offset;

    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression)
        return saturate(color);

    const float d = 1.0f - startCompression;
    float newPeak = 1.0f - d * d / (peak + d - startCompression);
    color *= newPeak / max(peak, 1e-5f);

    float g = 1.0f - 1.0f / (desaturation * (peak - newPeak) + 1.0f);
    return saturate(lerp(color, float3(newPeak, newPeak, newPeak), g));
}

float3 EvaluateReinhardExtended(float3 x)
{
    x = max(x, float3(0.0f, 0.0f, 0.0f));
    const float whiteSq = 16.0f;
    return saturate((x * (1.0f + x / whiteSq)) / (1.0f + x));
}

float3 LinearToSrgbExact(float3 linearColor)
{
    float3 c = saturate(linearColor);
    float3 low = c * 12.92f;
    float3 high = 1.055f * pow(max(c, float3(1e-6f, 1e-6f, 1e-6f)), 1.0f / 2.4f) - 0.055f;
    return float3(
        c.r <= 0.0031308f ? low.r : high.r,
        c.g <= 0.0031308f ? low.g : high.g,
        c.b <= 0.0031308f ? low.b : high.b);
}

float3 ApplyWhiteBalance(float3 color, float temperature, float tint)
{
    float t1 = clamp(temperature, -1.0f, 1.0f) * 0.22f;
    float t2 = clamp(tint, -1.0f, 1.0f) * 0.18f;
    float3 balance = float3(1.0f + t1 + t2 * 0.5f, 1.0f - t2, 1.0f - t1 + t2 * 0.5f);
    return max(color * balance, float3(0.0f, 0.0f, 0.0f));
}

[shader("fragment")]
float4 PSResolveHdr(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 gbuf = u_GBufferTexture.Sample(uv);
    const bool isSky = (gbuf.w < -0.5f);
    const float4 aoSample = u_AoTexture.Sample(uv);
    const float4 ssgiSample = u_IndirectTexture.Sample(uv);
    const float4 ssrSample = u_SsrTexture.Sample(uv);

    float3 hdr = max(u_SourceColor.Sample(uv).rgb, float3(0.0f, 0.0f, 0.0f));
    const bool masterEnabled = (u_ModeFlags.z & 1u) != 0u;

    if (masterEnabled && !isSky)
    {
        const float4 albedoRaw = u_AlbedoTexture.Sample(uv);
        const float3 albedo = (albedoRaw.a > 0.1f) ? (albedoRaw.rgb * albedoRaw.rgb) : saturate(hdr / (hdr + 0.5f));
        const float roughness = clamp(gbuf.z, 0.04f, 1.0f);
        const float metallic = saturate(gbuf.w);

        const float depth = u_DepthTexture.Sample(uv).r;
        const float3 viewPos = ReconstructViewPos(uv, depth);
        const float3 worldPos = mul(u_InvView, float4(viewPos, 1.0f)).xyz;
        const float3 viewDir = normalize(-viewPos);
        const float3 worldN = OctDecodeNormal(gbuf.xy);
        const float3 rawViewN = mul((float3x3)u_View, worldN);
        const float3 viewN = dot(rawViewN, rawViewN) > 1e-10f ? normalize(rawViewN) : float3(0.0f, 0.0f, 1.0f);
        const float NdotV = clamp(dot(viewN, viewDir), 0.005f, 1.0f);

        const float3 camWorldPos = mul(u_InvView, float4(0.0f, 0.0f, 0.0f, 1.0f)).xyz;
        const float3 worldV = normalize(camWorldPos - worldPos);
        const float3 worldR = normalize(reflect(-worldV, worldN));

        // Fdez-Aguera (2019) / Kulla-Conty Multi-Scattering GGX BRDF Energy Compensation
        // Eliminates classic dark energy loss on rough metals (brushed steel, satin gold, copper)
        const float3 F0 = lerp(float3(0.04f, 0.04f, 0.04f), albedo, metallic);
        const float2 brdf = u_BrdfLutTexture.Sample(float2(NdotV, roughness)).rg;
        const float3 FssEss = F0 * brdf.x + float3(brdf.y, brdf.y, brdf.y);
        const float Ess = saturate(brdf.x + brdf.y);
        const float Ems = saturate(1.0f - Ess);
        const float3 Favg = F0 + (float3(1.0f, 1.0f, 1.0f) - F0) * (1.0f / 21.0f);
        const float3 FmsEms = FssEss * Favg * Ems / max(float3(1.0f, 1.0f, 1.0f) - Favg * Ems, float3(1e-4f, 1e-4f, 1e-4f));
        const float3 totalSpecWeight = saturate(FssEss + FmsEms);
        const float3 kD_gi = saturate(float3(1.0f, 1.0f, 1.0f) - totalSpecWeight) * (1.0f - metallic);

        // 1. Multi-Bounce GTAO using exact linear Albedo
        float aoVis = 1.0f;
        float3 mbAo = float3(1.0f, 1.0f, 1.0f);
        const float luma = dot(hdr, float3(0.2126f, 0.7152f, 0.0722f));
        if ((u_ModeFlags.z & 2u) != 0u && u_AoParams.x > 0.001f)
        {
            aoVis = saturate(pow(saturate(aoSample.r), max(u_AoParams.x, 0.01f)));
            mbAo = MultiBounceGTAO(aoVis, albedo);
            const float aoProtect = lerp(1.0f, 0.35f, saturate(luma * 0.25f));
            hdr *= lerp(float3(1.0f, 1.0f, 1.0f), mbAo, aoProtect);
        }

        // 2. Screen-Space Contact Shadows
        if ((u_ModeFlags.z & 4u) != 0u && u_AoParams.w > 0.001f)
        {
            const float csVis = lerp(1.0f, saturate(aoSample.g), saturate(u_AoParams.w));
            hdr *= lerp(float3(1.0f, 1.0f, 1.0f), csVis, 0.72f);
        }

        // 3. Temporal Real-Time SSGI Geometric Diffuse Color Bleeding
        if ((u_ModeFlags.z & 16u) != 0u && u_IndirectParams.x > 0.001f)
        {
            const float3 ssgiIrr = max(ssgiSample.rgb, float3(0.0f, 0.0f, 0.0f));
            hdr += kD_gi * albedo * ssgiIrr * mbAo * u_IndirectParams.x;
        }

        // 4. Energy-Conserving Specular IBL: True 6-Face Captured PMREM (OBB Parallax Box Projection)
        //    seamlessly fused with Real-Time Hi-Z Temporal SSR + Lagarde Microfacet Specular AO
        const float3 worldBentN = ((u_ModeFlags.z & 2u) != 0u && u_AoParams.x > 0.001f && dot(aoSample.ba, aoSample.ba) > 1e-5f) ? OctDecodeNormal(aoSample.ba) : worldN;
        const float lagardeSpecAO = ComputeSpecularOcclusion(NdotV, aoVis, roughness);
        const float bentSpecAO = ComputeBentNormalSpecAO(worldR, worldBentN, aoVis, roughness);
        const float specAO = saturate(lerp(lagardeSpecAO, min(lagardeSpecAO, bentSpecAO), 0.55f));
        const float3 probeTint = max(u_ProbeTintIntensity.rgb, float3(0.0f, 0.0f, 0.0f));
        const float probeInt = clamp(u_ProbeTintIntensity.w, 0.0f, 8.0f);
        const bool hasCapturedPmrem = (u_ProbePosAndFlags.w > 0.5f);
        const bool ssrEnabled = ((u_ModeFlags.z & 32u) != 0u && u_IndirectParams.y > 0.001f);
        const float ssrConf = ssrEnabled ? (saturate(ssrSample.a) * saturate(u_IndirectParams.y)) : 0.0f;
        const float3 ssrRad = max(ssrSample.rgb, float3(0.0f, 0.0f, 0.0f)) * probeTint * probeInt;

        const float probeSpatialWeight = (u_ProbeBoxAxisX.w > 0.001f) ? saturate(u_ProbeBoxAxisX.w) : 1.0f;
        const float3 skyEnvTint = max(u_ProbeSkyParams.rgb, float3(0.05f, 0.05f, 0.05f)) * max(u_ProbeBoxAxisY.w, 0.0f);
        const float3 skyFallbackRad = EvaluateSkyReflectionFallback(worldR, roughness, skyEnvTint, probeInt);

        if (hasCapturedPmrem)
        {
            const float3 parallaxR = ApplyParallaxBoxProjection(worldPos, worldR);
            const float3 pmremRad = SamplePmremOctAtlas(parallaxR, roughness) * probeTint * probeInt;
            const float3 envProbeRad = lerp(skyFallbackRad, pmremRad, probeSpatialWeight);
            const float3 finalEnvRad = lerp(envProbeRad, ssrRad, ssrConf);
            hdr += finalEnvRad * totalSpecWeight * specAO;
        }
        else if (ssrConf > 0.001f)
        {
            const float blendFactor = ssrConf * saturate(1.0f - roughness * 0.65f);
            const float replaceWeight = blendFactor * (0.78f * metallic + 0.22f * (1.0f - roughness));
            hdr = hdr * (1.0f - replaceWeight) + ssrRad * totalSpecWeight * specAO * blendFactor * 1.25f;
        }
    }

    // 5. Temporal Raymarched Volumetric Fog & Sun/Spot God Rays (Linear HDR)
    if (masterEnabled)
    {
        const float4 vol = u_VolumetricTexture.Sample(uv);
        hdr = hdr * saturate(vol.a) + max(vol.rgb, float3(0.0f, 0.0f, 0.0f));
    }

    return float4(max(hdr, float3(0.0f, 0.0f, 0.0f)), 1.0f);
}

[shader("fragment")]
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 gbuf = u_GBufferTexture.Sample(uv);
    const bool isSky = (gbuf.w < -0.5f);
    const float4 aoSample = u_AoTexture.Sample(uv);
    const float3 bloom = u_BloomTexture.Sample(uv).rgb;
    const float4 ssgiSample = u_IndirectTexture.Sample(uv);
    const float4 ssrSample = u_SsrTexture.Sample(uv);
    const float4 volSample = u_VolumetricTexture.Sample(uv);

    const uint debugView = u_ModeFlags.w;
    if (debugView == 1u)
    {
        const float aoVal = isSky ? 1.0f : saturate(aoSample.r);
        return float4(aoVal, aoVal, aoVal, 1.0f);
    }
    if (debugView == 2u)
    {
        const float csVal = isSky ? 1.0f : saturate(aoSample.g);
        return float4(csVal, csVal, csVal, 1.0f);
    }
    if (debugView == 3u)
    {
        const float3 nVis = isSky ? float3(0.04f, 0.04f, 0.06f) : (OctDecodeNormal(gbuf.xy) * 0.5f + 0.5f);
        return float4(nVis, 1.0f);
    }
    if (debugView == 4u)
    {
        const float rough = isSky ? 0.0f : saturate(gbuf.z);
        return float4(rough, rough, rough, 1.0f);
    }
    if (debugView == 5u)
    {
        const float3 bloomVis = LinearToSrgbExact(EvaluateAgX(bloom * max(u_BloomParams.x, 0.15f)));
        return float4(bloomVis, 1.0f);
    }
    if (debugView == 6u)
    {
        const float3 ssgiVis = isSky ? float3(0.02f, 0.02f, 0.03f)
            : LinearToSrgbExact(EvaluateAgX(max(ssgiSample.rgb, float3(0.0f, 0.0f, 0.0f)) * max(u_IndirectParams.x, 0.5f)));
        return float4(ssgiVis, 1.0f);
    }
    if (debugView == 7u)
    {
        const float3 ssrVis = isSky ? float3(0.02f, 0.02f, 0.03f)
            : LinearToSrgbExact(EvaluateAgX(max(ssrSample.rgb, float3(0.0f, 0.0f, 0.0f)) * saturate(ssrSample.a)));
        return float4(ssrVis, 1.0f);
    }
    if (debugView == 8u)
    {
        const float3 scatterVis = EvaluateAgX(max(volSample.rgb, float3(0.0f, 0.0f, 0.0f)) * 2.5f);
        const float densityVis = saturate(1.0f - volSample.a);
        const float3 col = scatterVis + float3(0.04f, 0.08f, 0.16f) * densityVis;
        return float4(LinearToSrgbExact(col), 1.0f);
    }
    if (debugView == 9u)
    {
        const float2 hiz = u_AuxTexture0.Sample(uv).rg;
        const float linMin = abs(ReconstructViewPos(uv, min(hiz.x, 0.9999f)).z);
        const float linMax = abs(ReconstructViewPos(uv, min(hiz.y, 0.9999f)).z);
        const float depthShade = exp(-linMin * 0.045f);
        const float edgeSpike = saturate((linMax - linMin) * 0.45f);
        const float3 col = lerp(float3(0.04f, 0.09f, 0.22f), float3(0.82f, 0.95f, 1.0f), depthShade)
            + float3(0.85f, 0.20f, 0.10f) * edgeSpike;
        return float4(saturate(col), 1.0f);
    }
    if (debugView == 10u)
    {
        const float depth = min(u_DepthTexture.Sample(uv).r, 0.9999f);
        const float3 viewPos = ReconstructViewPos(uv, depth);
        const float3 worldPos = mul(u_InvView, float4(viewPos, 1.0f)).xyz;
        const float4 prevClip = mul(u_PrevViewProj, float4(worldPos, 1.0f));
        const float2 prevUV = (prevClip.w > 1e-4f) ? ((prevClip.xy / prevClip.w) * 0.5f + 0.5f) : uv;
        const float2 vel = (uv - prevUV) * 35.0f;
        const float speed = length(vel);
        return float4(saturate(float3(abs(vel.x), abs(vel.y), 0.06f + saturate(speed) * 0.45f)), 1.0f);
    }
    if (debugView == 11u)
    {
        const float2 autoExpInfo = u_AuxTexture1.Sample(float2(0.5f, 0.5f)).rg;
        const float autoMult = ((u_ModeFlags.z & 64u) != 0u && u_ExposureTemporalCtrl.x > 0.001f) ? max(autoExpInfo.g, 0.05f) : 1.0f;
        const float3 rawHdr = max(u_SourceColor.Sample(uv).rgb, float3(0.0f, 0.0f, 0.0f)) * exp2(clamp(u_GradingParams.x, -8.0f, 8.0f)) * autoMult;
        const float luma = max(dot(rawHdr, float3(0.2126f, 0.7152f, 0.0722f)), 1e-4f);
        const float ev = log2(luma / 0.18f);
        float3 meter;
        if (ev < -2.5f)      meter = float3(0.08f, 0.16f, 0.65f);
        else if (ev < -0.5f) meter = lerp(float3(0.08f, 0.45f, 0.80f), float3(0.18f, 0.78f, 0.36f), (ev + 2.5f) * 0.5f);
        else if (ev < 1.5f)  meter = lerp(float3(0.18f, 0.78f, 0.36f), float3(0.95f, 0.80f, 0.16f), (ev + 0.5f) * 0.5f);
        else                 meter = lerp(float3(0.95f, 0.45f, 0.12f), float3(0.96f, 0.14f, 0.70f), saturate((ev - 1.5f) * 0.4f));
        return float4(meter, 1.0f);
    }
    if (debugView == 12u)
    {
        // Live Captured PMREM Reflection Probe IBL visualization (with parallax box projection)
        if (isSky || u_ProbePosAndFlags.w < 0.5f)
            return float4(0.03f, 0.04f, 0.07f, 1.0f);
        const float depth = u_DepthTexture.Sample(uv).r;
        const float3 viewPos = ReconstructViewPos(uv, depth);
        const float3 worldPos = mul(u_InvView, float4(viewPos, 1.0f)).xyz;
        const float3 camWorldPos = mul(u_InvView, float4(0.0f, 0.0f, 0.0f, 1.0f)).xyz;
        const float3 worldV = normalize(camWorldPos - worldPos);
        const float3 worldN = OctDecodeNormal(gbuf.xy);
        const float3 worldR = normalize(reflect(-worldV, worldN));
        const float3 parallaxR = ApplyParallaxBoxProjection(worldPos, worldR);
        const float3 pmrem = SamplePmremOctAtlas(parallaxR, clamp(gbuf.z, 0.04f, 1.0f)) * u_ProbeTintIntensity.rgb * u_ProbeTintIntensity.w;
        return float4(LinearToSrgbExact(EvaluateAgX(pmrem)), 1.0f);
    }

    float3 hdr = max(u_SourceColor.Sample(uv).rgb, float3(0.0f, 0.0f, 0.0f));
    if (u_LensParams.z > 0.001f)
    {
        const float2 dir = uv - float2(0.5f, 0.5f);
        const float offset = length(dir) * u_LensParams.z * 0.035f;
        hdr.r = max(u_SourceColor.Sample(clamp(uv + dir * offset, 0.0f, 1.0f)).r, 0.0f);
        hdr.b = max(u_SourceColor.Sample(clamp(uv - dir * offset, 0.0f, 1.0f)).b, 0.0f);
    }

    const bool masterEnabled = (u_ModeFlags.z & 1u) != 0u;

    if (masterEnabled && (u_ModeFlags.z & 8u) != 0u && u_BloomParams.x > 0.0001f)
    {
        hdr += max(bloom, float3(0.0f, 0.0f, 0.0f)) * u_BloomParams.x;
    }

    float exposureMult = exp2(clamp(u_GradingParams.x, -8.0f, 8.0f));
    if (masterEnabled && (u_ModeFlags.z & 64u) != 0u && u_ExposureTemporalCtrl.x > 0.001f)
    {
        const float adaptedMult = clamp(u_AuxTexture1.Sample(float2(0.5f, 0.5f)).g, exp2(-4.0f), exp2(4.0f));
        exposureMult *= adaptedMult;
    }
    hdr *= exposureMult;

    if (abs(u_GradingParams.w) > 0.001f || abs(u_LensParams.x) > 0.001f)
    {
        hdr = ApplyWhiteBalance(hdr, u_GradingParams.w, u_LensParams.x);
    }

    float3 mapped = hdr;
    const uint tmMode = masterEnabled ? u_ModeFlags.x : 1u;
    if (tmMode == 0u)
        mapped = EvaluateAgX(hdr);
    else if (tmMode == 1u)
        mapped = EvaluateAcesFilmic(hdr);
    else if (tmMode == 2u)
        mapped = EvaluatePbrNeutral(hdr);
    else if (tmMode == 3u)
        mapped = EvaluateReinhardExtended(hdr);
    else
        mapped = saturate(hdr);

    if (masterEnabled)
    {
        const float contrast = clamp(u_GradingParams.z, 0.5f, 2.0f);
        mapped = saturate((mapped - 0.5f) * contrast + 0.5f);

        const float sat = clamp(u_GradingParams.y, 0.0f, 2.0f);
        const float luma = dot(mapped, float3(0.2126f, 0.7152f, 0.0722f));
        mapped = saturate(lerp(float3(luma, luma, luma), mapped, sat));
    }

    if (u_LensParams.y > 0.001f)
    {
        const float2 centered = uv * 2.0f - 1.0f;
        const float vig = saturate(1.0f - dot(centered, centered) * u_LensParams.y * 0.55f);
        mapped *= vig;
    }

    if (u_LensParams.w > 0.001f)
    {
        mapped = lerp(mapped, float3(1.0f, 1.0f, 1.0f), saturate(u_LensParams.w));
    }

    return float4(LinearToSrgbExact(mapped), 1.0f);
}