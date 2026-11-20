// WorldEngine Final HDR Lighting Composite & Cinematic Tonemapping Shader (M2)
// Composites Exact-Albedo Multi-Bounce GTAO, Screen-Space Contact Shadows,
// Real-Time SSGI Geometric Color Bleeding, Real-Time SSR Mirror/Glossy Reflections
// with Exact Karis Split-Sum BRDF LUT & Local Reflection Probe Modulation,
// 5-Mip Dual-Kawase HDR Bloom, Exposure EV, White Balance, AgX Punchy / ACES / PBR Neutral,
// Color Grading, Lens FX, exact IEC 61966-2-1 sRGB encoding, and 8 Buffer Debug Views.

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
    float4 u_AoParams;       // x=aoIntensity, y=aoRadius, z=contactLen, w=contactIntensity
    float4 u_BloomParams;    // x=bloomIntensity, y=bloomThreshold, z=bloomKnee, w=mipFilterRadius
    float4 u_GradingParams;  // x=exposureEV, y=saturation, z=contrast, w=temperature
    float4 u_LensParams;     // x=tint, y=vignette, z=chromaticAberration, w=flashWhite
    float4 u_SunDirView;
    float4 u_IndirectParams; // x=ssgiIntensity, y=ssrIntensity, z=frameIndex, w=glDepthConvention
    uint4 u_ModeFlags;       // x=tonemapMode, y=qualityPreset, z=flags, w=debugView
    float4 u_ProbeTintIntensity;
    float4 u_ProbeSkyParams;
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

float3 ReconstructViewPos(float2 uv, float depth)
{
    float ndcZ = (u_IndirectParams.w > 0.5f) ? (depth * 2.0f - 1.0f) : depth;
    float4 clip = float4(uv * 2.0f - 1.0f, ndcZ, 1.0f);
    float4 vp = mul(u_InvProjection, clip);
    return vp.xyz / max(abs(vp.w), 1e-6f);
}

float3 MultiBounceGTAO(float visibility, float3 albedo)
{
    float x = saturate(visibility);
    float3 a = 2.0404f * albedo - 0.3324f;
    float3 b = -4.7951f * albedo + 0.6417f;
    float3 c = 2.7552f * albedo + 0.6903f;
    return saturate(x * (x * (a * x + b) + c));
}

float3 AgXDefaultContrastApprox(float3 x)
{
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return +15.5f * x4 * x2
        - 40.14f * x4 * x
        + 31.96f * x4
        - 6.868f * x2 * x
        + 0.4298f * x2
        + 0.1191f * x
        - 0.00232f;
}

float3 EvaluateAgX(float3 linearHdr)
{
    const float3 safe = max(linearHdr, float3(0.0f, 0.0f, 0.0f));
    const float3x3 inset = float3x3(
        0.842479062253094f,  0.0784335999999992f, 0.0792237451477643f,
        0.0423282422610123f, 0.878468636469772f,  0.0791661274605434f,
        0.0423756549057051f, 0.0784336f,          0.879142973793104f);
    const float3x3 outset = float3x3(
        1.19687900512017f,   -0.0980208811401368f, -0.0990297440797205f,
        -0.0528968517574562f, 1.15190312990417f,   -0.0989611768448433f,
        -0.0529716355144438f, -0.0980434501171241f, 1.15107367264116f);

    const float minEv = -12.47393f;
    const float maxEv = 4.026069f;

    float3 val = mul(inset, safe);
    val = max(val, float3(1e-10f, 1e-10f, 1e-10f));
    val = log2(val);
    val = saturate((val - minEv) / (maxEv - minEv));
    val = AgXDefaultContrastApprox(val);
    val = saturate(mul(outset, val));
    float luma = dot(val, float3(0.2126f, 0.7152f, 0.0722f));
    val = pow(max(val, float3(1e-6f, 1e-6f, 1e-6f)), float3(1.16f, 1.16f, 1.16f));
    val = saturate(lerp(float3(luma, luma, luma), val, 1.20f));
    return pow(val, 2.2f);
}

float3 EvaluateAcesFilmic(float3 linearHdr)
{
    const float3 x = max(linearHdr, float3(0.0f, 0.0f, 0.0f));
    return saturate((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f));
}

float3 EvaluatePbrNeutral(float3 linearHdr)
{
    float3 color = max(linearHdr, float3(0.0f, 0.0f, 0.0f));
    const float startCompression = 0.8f - 0.04f;
    const float desaturation = 0.15f;

    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08f ? x - 6.25f * x * x : 0.04f;
    color -= offset;

    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression)
        return saturate(color);

    const float d = 1.0f - startCompression;
    float newPeak = 1.0f - d * d / (peak + d - startCompression);
    color *= newPeak / max(peak, 1e-6f);

    float g = 1.0f - 1.0f / (desaturation * (peak - newPeak) + 1.0f);
    return saturate(lerp(color, float3(newPeak, newPeak, newPeak), g));
}

float3 EvaluateReinhardExtended(float3 linearHdr)
{
    const float3 x = max(linearHdr, float3(0.0f, 0.0f, 0.0f));
    return saturate((x * (1.0f + x / 16.0f)) / (1.0f + x));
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
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float4 gbuf = u_GBufferTexture.Sample(uv);
    const bool isSky = (gbuf.w < -0.5f);
    const float2 aoSample = u_AoTexture.Sample(uv).rg;
    const float3 bloom = u_BloomTexture.Sample(uv).rgb;
    const float4 ssgiSample = u_IndirectTexture.Sample(uv);
    const float4 ssrSample = u_SsrTexture.Sample(uv);

    // Viewport Buffer Visualization Modes (DebugView 1..7)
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

    // Sample linear HDR scene radiance (with optional chromatic aberration)
    float4 hdrSample = u_SourceColor.Sample(uv);
    float3 hdr = max(hdrSample.rgb, float3(0.0f, 0.0f, 0.0f));
    if (u_LensParams.z > 0.001f)
    {
        const float2 dir = uv - float2(0.5f, 0.5f);
        const float offset = length(dir) * u_LensParams.z * 0.035f;
        hdr.r = max(u_SourceColor.Sample(clamp(uv + dir * offset, 0.0f, 1.0f)).r, 0.0f);
        hdr.b = max(u_SourceColor.Sample(clamp(uv - dir * offset, 0.0f, 1.0f)).b, 0.0f);
    }

    const bool masterEnabled = (u_ModeFlags.z & 1u) != 0u;
    if (masterEnabled && !isSky)
    {
        // Decode exact linear Albedo from gamma-2.0 encoded SV_Target3
        const float4 albedoRaw = u_AlbedoTexture.Sample(uv);
        const float3 albedo = (albedoRaw.a > 0.1f) ? (albedoRaw.rgb * albedoRaw.rgb) : saturate(hdr / (hdr + 0.5f));
        const float roughness = clamp(gbuf.z, 0.04f, 1.0f);
        const float metallic = saturate(gbuf.w);

        const float depth = u_DepthTexture.Sample(uv).r;
        const float3 viewPos = ReconstructViewPos(uv, depth);
        const float3 viewDir = normalize(-viewPos);
        const float3 worldN = OctDecodeNormal(gbuf.xy);
        const float3 rawViewN = mul((float3x3)u_View, worldN);
        const float3 viewN = dot(rawViewN, rawViewN) > 1e-10f ? normalize(rawViewN) : float3(0.0f, 0.0f, 1.0f);
        const float NdotV = clamp(dot(viewN, viewDir), 0.005f, 1.0f);

        // Exact Karis Split-Sum GGX BRDF lookup (F0 * scale + bias)
        const float3 F0 = lerp(float3(0.04f, 0.04f, 0.04f), albedo, metallic);
        const float2 brdf = u_BrdfLutTexture.Sample(float2(NdotV, roughness)).rg;
        const float3 specEnvWeight = saturate(F0 * brdf.x + float3(brdf.y, brdf.y, brdf.y));
        const float3 kD_gi = saturate(float3(1.0f, 1.0f, 1.0f) - specEnvWeight) * (1.0f - metallic);

        // 1. Multi-Bounce GTAO using exact Albedo
        float3 mbAo = float3(1.0f, 1.0f, 1.0f);
        const float luma = dot(hdr, float3(0.2126f, 0.7152f, 0.0722f));
        if ((u_ModeFlags.z & 2u) != 0u && u_AoParams.x > 0.001f)
        {
            const float aoVis = saturate(pow(saturate(aoSample.r), max(u_AoParams.x, 0.01f)));
            mbAo = MultiBounceGTAO(aoVis, albedo);
            const float aoProtect = lerp(1.0f, 0.35f, saturate(luma * 0.25f));
            hdr *= lerp(float3(1.0f, 1.0f, 1.0f), mbAo, aoProtect);
        }

        // 2. Screen-Space Contact Shadows
        if ((u_ModeFlags.z & 4u) != 0u && u_AoParams.w > 0.001f)
        {
            const float csVis = lerp(1.0f, saturate(aoSample.g), saturate(u_AoParams.w));
            hdr *= lerp(1.0f, csVis, 0.72f);
        }

        // 3. Real-Time SSGI Geometric Diffuse Color Bleeding (red/green wall bounce!)
        if ((u_ModeFlags.z & 16u) != 0u && u_IndirectParams.x > 0.001f)
        {
            const float3 ssgiIrr = max(ssgiSample.rgb, float3(0.0f, 0.0f, 0.0f));
            hdr += kD_gi * albedo * ssgiIrr * mbAo * u_IndirectParams.x;
        }

        // 4. Real-Time SSR Mirror/Glossy Reflections + Local Reflection Probe Tint/Intensity
        if ((u_ModeFlags.z & 32u) != 0u && u_IndirectParams.y > 0.001f)
        {
            const float hitConf = saturate(ssrSample.a);
            if (hitConf > 0.001f)
            {
                const float3 probeTint = max(u_ProbeTintIntensity.rgb, float3(0.0f, 0.0f, 0.0f));
                const float probeInt = clamp(u_ProbeTintIntensity.w, 0.0f, 4.0f);
                const float3 ssrRad = max(ssrSample.rgb, float3(0.0f, 0.0f, 0.0f)) * probeTint * probeInt;
                const float specAO = saturate(lerp(1.0f, aoSample.r, 0.45f));
                const float blendFactor = hitConf * saturate(u_IndirectParams.y) * saturate(1.0f - roughness * 0.65f);
                // Smoothly replace analytical sky reflection portion with real traced scene reflection
                const float replaceWeight = blendFactor * (0.78f * metallic + 0.22f * (1.0f - roughness));
                hdr = hdr * (1.0f - replaceWeight) + ssrRad * specEnvWeight * specAO * blendFactor * 1.25f;
            }
        }
    }

    // 4.5. Physically-Based Raymarched Volumetric Fog & Sun/Spot God Rays (in Linear HDR)
    if (masterEnabled)
    {
        const float4 vol = u_VolumetricTexture.Sample(uv);
        hdr = hdr * saturate(vol.a) + max(vol.rgb, float3(0.0f, 0.0f, 0.0f));
    }

    // 5. Physically-Based 5-Mip Dual-Kawase HDR Bloom
    if (masterEnabled && (u_ModeFlags.z & 8u) != 0u && u_BloomParams.x > 0.0001f)
    {
        hdr += max(bloom, float3(0.0f, 0.0f, 0.0f)) * u_BloomParams.x;
    }

    // 6. Exposure EV & White Balance
    hdr *= exp2(clamp(u_GradingParams.x, -8.0f, 8.0f));
    if (abs(u_GradingParams.w) > 0.001f || abs(u_LensParams.x) > 0.001f)
    {
        hdr = ApplyWhiteBalance(hdr, u_GradingParams.w, u_LensParams.x);
    }

    // 7. Filmic Tonemapping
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

    // 8. Contrast, Saturation, Vignette, FlashWhite, Exact sRGB
    if (masterEnabled)
    {
        const float contrast = clamp(u_GradingParams.z, 0.5f, 2.0f);
        mapped = saturate((mapped - 0.18f) * contrast + 0.18f);

        const float sat = clamp(u_GradingParams.y, 0.0f, 2.0f);
        const float mappedLuma = dot(mapped, float3(0.2126f, 0.7152f, 0.0722f));
        mapped = saturate(lerp(float3(mappedLuma, mappedLuma, mappedLuma), mapped, sat));
    }

    if (u_LensParams.y > 0.001f)
    {
        const float aspect = u_ScreenParams.x * u_ScreenParams.w;
        const float2 d = (uv - float2(0.5f, 0.5f)) * float2(aspect, 1.0f);
        const float vig = smoothstep(0.85f, max(0.05f, 0.85f - u_LensParams.y * 0.55f), length(d));
        mapped *= vig;
    }

    if (u_LensParams.w > 0.001f)
    {
        mapped = lerp(mapped, float3(1.0f, 1.0f, 1.0f), saturate(u_LensParams.w));
    }

    return float4(LinearToSrgbExact(mapped), hdrSample.a);
}
