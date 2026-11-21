// ============================================================================
// WorldEngine Sky Dome & Celestial Atmosphere Shader (SkyDome.slang)
// High-Fidelity Celestial Atmosphere, Physically-Proportioned Sun Disc & Focused Corona,
// Dual-Layer Multi-Octave Fluffy Cumulus & Cirrus Clouds with Silver-Lining & Optical Scattering.
// ============================================================================

struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float3 a_Normal : NORMAL;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 v_ScreenPos : SCREENPOS;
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

[[vk::binding(6, 1)]] Sampler2D u_SkyViewLut;
[[vk::binding(5, 1)]] cbuffer SkyUniforms
{
    float4x4 u_InvViewProjection;
    float4 u_SkyZenithColor;
    float4 u_SkyHorizonColor;
    float4 u_SkyGroundColor;
    float4 u_SunDirectionIntensity;
    float4 u_SunColorDisc;
    float4 u_MoonDirectionIntensity;
    float4 u_MoonColorDisc;
    float4 u_CloudParams;
    float4 u_CloudColor;
    float4 u_WindDriftTime;
    float4 u_CameraPosition;
    float4 u_PhysicalSkyParams;
};

// ----------------------------------------------------------------------------
// ----------------------------------------------------------------------------
[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position.xy, 1.0f, 1.0f);
    output.v_ScreenPos = input.a_Position.xy;
    return output;
}

// ----------------------------------------------------------------------------
// ----------------------------------------------------------------------------
float Hash21(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031f);
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.x + p3.y) * p3.z);
}

float ValueNoise2D(float2 uv)
{
    float2 i = floor(uv);
    float2 f = frac(uv);
    
    float2 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    
    float a = Hash21(i + float2(0.0f, 0.0f));
    float b = Hash21(i + float2(1.0f, 0.0f));
    float c = Hash21(i + float2(0.0f, 1.0f));
    float d = Hash21(i + float2(1.0f, 1.0f));
    
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float CloudFractalNoise(float2 uv)
{
    float val = 0.0f;
    val += ValueNoise2D(uv) * 0.50f;
    
    float2 m = float2(0.80f * uv.x - 0.60f * uv.y, 0.60f * uv.x + 0.80f * uv.y) * 2.03f + float2(1.7f, 9.2f);
    val += ValueNoise2D(m) * 0.28f;
    
    float2 m2 = float2(0.80f * m.x - 0.60f * m.y, 0.60f * m.x + 0.80f * m.y) * 2.11f + float2(8.3f, 2.8f);
    val += ValueNoise2D(m2) * 0.15f;
    
    float2 m3 = float2(0.80f * m2.x - 0.60f * m2.y, 0.60f * m2.x + 0.80f * m2.y) * 2.35f + float2(3.5f, 5.1f);
    val += ValueNoise2D(m3) * 0.07f;
    
    return val;
}

float CirrusFractalNoise(float2 uv)
{
    float2 stretchUV = float2(uv.x * 2.5f + uv.y * 0.8f, uv.y * 0.6f);
    float n1 = ValueNoise2D(stretchUV * 1.5f);
    float n2 = ValueNoise2D(stretchUV * 3.2f + float2(5.1f, 2.3f));
    return n1 * 0.65f + n2 * 0.35f;
}

// ----------------------------------------------------------------------------
// ----------------------------------------------------------------------------
[shader("fragment")]
PS_OUTPUT PSMain(VS_OUTPUT input)
{
    PS_OUTPUT output;
    
    float4 clipPos = float4(input.v_ScreenPos.x, input.v_ScreenPos.y, 1.0f, 1.0f);
    float4 worldPoint = mul(u_InvViewProjection, clipPos);
    float3 worldPos = worldPoint.xyz / max(abs(worldPoint.w), 1e-6f);
    float3 dir = normalize(worldPos - u_CameraPosition.xyz);
    
    float elev = dir.y;
    
    float3 skyColor;
    if (elev >= 0.0f)
    {
        float t = pow(saturate(elev), 0.55f);
        skyColor = lerp(u_SkyHorizonColor.rgb, u_SkyZenithColor.rgb, t);
    }
    else
    {
        float t = pow(saturate(-elev * 4.0f), 0.50f);
        skyColor = lerp(u_SkyHorizonColor.rgb, u_SkyGroundColor.rgb, t);
    }
    
    float3 sunDir = normalize(u_SunDirectionIntensity.xyz);
    float3 moonDir = normalize(u_MoonDirectionIntensity.xyz);
    float sunIntensity = u_SunDirectionIntensity.w;
    float moonIntensity = u_MoonDirectionIntensity.w;
    
    float sunDot = saturate(dot(dir, -sunDir));
    if (abs(sunDir.y) < 0.40f)
    {
        float sunsetFactor = pow(sunDot, 3.5f) * saturate(1.0f - abs(sunDir.y) * 2.8f);
        float3 sunsetColor = float3(1.0f, 0.45f, 0.15f);
        skyColor += sunsetColor * sunsetFactor * 1.5f;
    }
    
    if (u_PhysicalSkyParams.x > 0.01f)
    {
        const float kSkyPi = 3.14159265f;
        const float az = atan2(dir.z, dir.x);
        const float uLut = az / (2.0f * kSkyPi) + 0.5f;
        const float el = asin(clamp(dir.y, -1.0f, 1.0f));
        const float vLut = (el >= 0.0f)
            ? (0.5f + 0.5f * sqrt(saturate(el / (kSkyPi * 0.5f))))
            : (0.5f - 0.5f * sqrt(saturate(-el / (kSkyPi * 0.5f))));
        const float3 physLin = max(u_SkyViewLut.Sample(float2(uLut, vLut)).rgb, float3(0.0f, 0.0f, 0.0f));
        const float3 physExposed = physLin * 0.85f;
        const float3 physMapped = physExposed / (1.0f + physExposed * 0.55f);
        const float3 physSrgb = pow(saturate(physMapped), 1.0f / 2.2f);
        skyColor = lerp(skyColor, physSrgb, saturate(u_PhysicalSkyParams.x) * saturate((elev + 0.08f) * 5.0f));
    }

    if (sunDir.y < 0.15f)
    {
        float cosSun = dot(dir, -sunDir);
        
        float sunRadius = 0.99986f;
        float sunDisc = smoothstep(sunRadius - 0.00008f, sunRadius + 0.00002f, cosSun);
        float3 sunCore = u_SunColorDisc.rgb * (3.8f + sunIntensity * 3.5f);
        
        float coronaInner = pow(saturate(cosSun), 2400.0f) * 1.5f;
        float coronaMid = pow(saturate(cosSun), 380.0f) * 0.22f;
        float coronaOuter = pow(saturate(cosSun), 54.0f) * 0.04f;
        float3 corona = u_SunColorDisc.rgb * (coronaInner + coronaMid + coronaOuter) * (0.8f + sunIntensity * 1.5f);
        
        float sunFade = saturate((elev + 0.08f) * 8.0f) * saturate((-sunDir.y + 0.06f) * 8.0f);
        skyColor += (sunDisc * sunCore + corona) * sunFade;
    }
    
    if (moonIntensity > 0.001f && moonDir.y < 0.15f)
    {
        float cosMoon = dot(dir, -moonDir);
        float moonRadius = 0.99990f;
        float moonDisc = smoothstep(moonRadius - 0.00006f, moonRadius + 0.00002f, cosMoon);
        float moonHalo = pow(saturate(cosMoon), 180.0f) * 0.40f;
        
        float moonFade = saturate((elev + 0.05f) * 8.0f) * saturate((-moonDir.y + 0.05f) * 8.0f);
        float3 moonColor = u_MoonColorDisc.rgb * (moonDisc * 2.2f + moonHalo * 0.8f) * moonFade;
        skyColor += moonColor;
    }
    
    float starVisibility = u_WindDriftTime.w;
    if (starVisibility > 0.02f && elev > 0.04f)
    {
        float2 starCoord = float2(atan2(dir.z, dir.x) * 35.0f, elev * 70.0f);
        float2 starCell = floor(starCoord);
        float starHash = Hash21(starCell);
        
        if (starHash > 0.965f)
        {
            float2 starFrac = frac(starCoord) - 0.5f;
            float starDist = length(starFrac);
            float twinkle = 0.75f + 0.25f * sin(u_WindDriftTime.z * 4.0f + starHash * 30.0f);
            float starBrightness = saturate(1.0f - starDist * 6.0f) * twinkle;
            float starIntensity = starVisibility * starBrightness * (starHash - 0.965f) * 28.0f;
            skyColor += float3(0.92f, 0.95f, 1.0f) * starIntensity;
        }
    }
    
    float coverage = u_CloudParams.x;
    if (coverage > 0.02f && elev > 0.015f)
    {
        float horizonFade = saturate(elev * 4.5f);
        
        float2 cirrusUV = (dir.xz / (elev + 0.28f)) * (0.45f * u_CloudParams.z);
        cirrusUV += u_WindDriftTime.xy * 0.65f;
        float cirrusNoise = CirrusFractalNoise(cirrusUV);
        float cirrusAlpha = smoothstep(0.48f, 0.72f, cirrusNoise) * 0.35f * horizonFade;
        float3 cirrusColor = lerp(u_CloudColor.rgb * 0.85f, float3(1.0f, 1.0f, 1.0f), 0.5f);
        skyColor = lerp(skyColor, cirrusColor, cirrusAlpha);
        
        float2 cloudUV = (dir.xz / (elev + 0.16f)) * (0.75f * u_CloudParams.z);
        cloudUV += u_WindDriftTime.xy;
        
        float noise = CloudFractalNoise(cloudUV);
        
        float cloudThreshold = 0.82f - coverage * 0.60f;
        float density = smoothstep(cloudThreshold - 0.16f, cloudThreshold + 0.20f, noise);
        float cloudAlpha = saturate(density * (0.88f + u_CloudParams.y * 0.50f));
        
        if (cloudAlpha > 0.005f)
        {
            float cosSunView = dot(dir, -sunDir);
            float forwardScatter = pow(saturate(cosSunView), 2.5f);
            float silverLining = pow(saturate(cosSunView), 6.0f) * 1.5f;
            
            float powderSugar = 1.0f - exp(-density * 2.5f);
            float opticalDepth = saturate(density * 1.2f);
            
            float3 cloudAmbient = u_CloudColor.rgb * float3(0.65f, 0.72f, 0.85f);
            float3 cloudHighlight = u_CloudColor.rgb * (1.20f + sunIntensity * 0.70f) + u_SunColorDisc.rgb * (silverLining * 0.5f);
            
            float lightFactor = saturate(forwardScatter * 0.65f + (1.0f - opticalDepth * 0.55f));
            float3 cloudLitColor = lerp(cloudAmbient, cloudHighlight, lightFactor * powderSugar);
            
            skyColor = lerp(skyColor, cloudLitColor, cloudAlpha * horizonFade * 0.94f);
        }
    }
    
    if (u_CameraPosition.w > 1.5f)
    {
        // Convert sRGB-authored atmospheric palette to linear HDR radiance while preserving bright sun disc bloom energy
        float3 safeSky = max(skyColor, float3(0.0f, 0.0f, 0.0f));
        float3 linearSky = pow(min(safeSky, float3(1.0f, 1.0f, 1.0f)), 2.2f) + max(safeSky - float3(1.0f, 1.0f, 1.0f), float3(0.0f, 0.0f, 0.0f)) * 2.2f;
        output.Color = float4(linearSky, 1.0f);
    }
    else
    {
        output.Color = float4(skyColor, 1.0f);
    }
    output.EntityID = -1;
    output.GBuffer = float4(0.0f, 0.0f, 0.0f, -1.0f);
    output.Albedo = float4(0.0f, 0.0f, 0.0f, 0.0f);
    return output;
}
