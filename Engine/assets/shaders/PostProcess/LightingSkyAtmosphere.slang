// WorldEngine Hillaire (2020) Physically-Based Multi-Scattering Sky Atmosphere LUT Shader
// Entry points:
//   - PSTransmittanceLut   (256x64 RGBA16F) : Optical transmittance through Rayleigh + Mie + Ozone shell
//   - PSMultiScatteringLut (32x32  RGBA16F) : Infinite isotropic multi-scattering Psi_ms factor
//   - PSSkyViewLut         (192x108 RGBA16F): Per-frame physical sky radiance dome with horizon non-linear mapping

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

[[vk::binding(0, 0)]] cbuffer SkyAtmosphereUniforms
{
    float4 u_SunDirIntensity;  // xyz=worldDirToSun (normalized), w=sunIlluminance
    float4 u_SunColor;         // rgb=sunColor, w=cameraAltitudeKm (clamped >= 0.01)
    float4 u_GroundAlbedoMie;  // rgb=groundAlbedo, w=mieAnisotropyG (0.80)
    float4 u_AtmosphereScale;  // x=rayleighScale(1), y=mieScale(1), z=ozoneScale(1), w=0
};

[[vk::binding(1, 0)]] Sampler2D u_TransmittanceLut;
[[vk::binding(2, 0)]] Sampler2D u_MultiScatteringLut;

static const float kPi = 3.14159265f;
static const float kPlanetRadiusKm = 6360.0f;
static const float kAtmosphereRadiusKm = 6460.0f;
static const float3 kRayleighScatteringBase = float3(0.005802f, 0.013558f, 0.033100f);
static const float kRayleighScaleHeightKm = 8.0f;
static const float kMieScatteringBase = 0.003996f;
static const float kMieAbsorptionBase = 0.000440f;
static const float kMieScaleHeightKm = 1.2f;
static const float3 kOzoneAbsorptionBase = float3(0.000650f, 0.001881f, 0.000085f);

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

float2 RaySphereIntersect(float3 ro, float3 rd, float rad)
{
    const float b = dot(ro, rd);
    const float c = dot(ro, ro) - rad * rad;
    const float d = b * b - c;
    if (d < 0.0f) return float2(-1.0f, -1.0f);
    const float sd = sqrt(d);
    return float2(-b - sd, -b + sd);
}

void SampleMedium(float altitudeKm, out float3 outRayleighS, out float3 outMieS, out float3 outExtinction)
{
    const float h = max(altitudeKm, 0.0f);
    const float rayleighDensity = exp(-h / kRayleighScaleHeightKm) * max(u_AtmosphereScale.x, 0.05f);
    const float mieDensity = exp(-h / kMieScaleHeightKm) * max(u_AtmosphereScale.y, 0.05f);
    const float ozoneDensity = max(0.0f, 1.0f - abs(h - 25.0f) / 15.0f) * max(u_AtmosphereScale.z, 0.0f);

    outRayleighS = kRayleighScatteringBase * rayleighDensity;
    outMieS = float3(kMieScatteringBase, kMieScatteringBase, kMieScatteringBase) * mieDensity;
    const float3 mieExt = float3(kMieScatteringBase + kMieAbsorptionBase, kMieScatteringBase + kMieAbsorptionBase, kMieScatteringBase + kMieAbsorptionBase) * mieDensity;
    outExtinction = outRayleighS + mieExt + kOzoneAbsorptionBase * ozoneDensity;
}

float RayleighPhase(float cosTheta) { return (3.0f / (16.0f * kPi)) * (1.0f + cosTheta * cosTheta); }

float MiePhase(float cosTheta, float g)
{
    const float g2 = g * g;
    const float num = 3.0f * (1.0f - g2) * (1.0f + cosTheta * cosTheta);
    const float denom = 8.0f * kPi * (2.0f + g2) * pow(max(1.0f + g2 - 2.0f * g * cosTheta, 1e-3f), 1.5f);
    return num / max(denom, 1e-5f);
}

float2 TransmittanceParamsToUV(float r, float cosTheta)
{
    const float H = sqrt(max(kAtmosphereRadiusKm * kAtmosphereRadiusKm - kPlanetRadiusKm * kPlanetRadiusKm, 1e-4f));
    const float rho = sqrt(max(r * r - kPlanetRadiusKm * kPlanetRadiusKm, 0.0f));
    const float disc = r * r * (cosTheta * cosTheta - 1.0f) + kAtmosphereRadiusKm * kAtmosphereRadiusKm;
    const float d = max(0.0f, (-r * cosTheta + sqrt(max(disc, 0.0f))));
    const float dMin = kAtmosphereRadiusKm - r;
    const float dMax = rho + H;
    return float2(saturate((d - dMin) / max(dMax - dMin, 1e-4f)), saturate(rho / max(H, 1e-4f)));
}

void UVToTransmittanceParams(float2 uv, out float outR, out float outCosTheta)
{
    const float H = sqrt(max(kAtmosphereRadiusKm * kAtmosphereRadiusKm - kPlanetRadiusKm * kPlanetRadiusKm, 1e-4f));
    const float rho = H * uv.y;
    outR = sqrt(rho * rho + kPlanetRadiusKm * kPlanetRadiusKm);
    const float dMin = kAtmosphereRadiusKm - outR;
    const float dMax = rho + H;
    const float d = dMin + uv.x * (dMax - dMin);
    outCosTheta = (d <= 1e-4f) ? 1.0f : clamp((H * H - rho * rho - d * d) / max(2.0f * outR * d, 1e-4f), -1.0f, 1.0f);
}

[shader("fragment")]
float4 PSTransmittanceLut(VS_OUTPUT input) : SV_Target0
{
    float r, cosTheta;
    UVToTransmittanceParams(input.v_TexCoord, r, cosTheta);
    const float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    const float3 ro = float3(0.0f, r, 0.0f);
    const float3 rd = float3(sinTheta, cosTheta, 0.0f);
    const float2 hitAtmo = RaySphereIntersect(ro, rd, kAtmosphereRadiusKm);
    const float tMax = max(hitAtmo.y, 0.0f);
    if (tMax <= 1e-4f) return float4(1.0f, 1.0f, 1.0f, 1.0f);

    const int kSteps = 40;
    const float dt = tMax / float(kSteps);
    float3 opticalDepth = float3(0.0f, 0.0f, 0.0f);
    for (int i = 0; i < kSteps; ++i)
    {
        const float3 p = ro + rd * ((float(i) + 0.5f) * dt);
        float3 rS, mS, ext;
        SampleMedium(length(p) - kPlanetRadiusKm, rS, mS, ext);
        opticalDepth += ext * dt;
    }
    return float4(exp(-opticalDepth), 1.0f);
}

[shader("fragment")]
float4 PSMultiScatteringLut(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float cosSunZenith = uv.x * 2.0f - 1.0f;
    const float altKm = uv.y * (kAtmosphereRadiusKm - kPlanetRadiusKm);
    const float r = clamp(kPlanetRadiusKm + altKm, kPlanetRadiusKm + 0.01f, kAtmosphereRadiusKm - 0.01f);
    const float3 ro = float3(0.0f, r, 0.0f);
    const float3 sunDir = normalize(float3(sqrt(saturate(1.0f - cosSunZenith * cosSunZenith)), cosSunZenith, 0.0f));
    const float3 groundAlbedo = clamp(u_GroundAlbedoMie.rgb, float3(0.02f, 0.02f, 0.02f), float3(0.9f, 0.9f, 0.9f));

    const int kDirs = 32;
    const int kSteps = 16;
    float3 lumSum = float3(0.0f, 0.0f, 0.0f);
    float3 fmsSum = float3(0.0f, 0.0f, 0.0f);

    for (int d = 0; d < kDirs; ++d)
    {
        const float y = 1.0f - (float(d) + 0.5f) * (2.0f / float(kDirs));
        const float rad = sqrt(saturate(1.0f - y * y));
        const float phi = 2.39996323f * float(d);
        const float3 rd = normalize(float3(cos(phi) * rad, y, sin(phi) * rad));

        const float2 hitAtmo = RaySphereIntersect(ro, rd, kAtmosphereRadiusKm);
        const float2 hitGround = RaySphereIntersect(ro, rd, kPlanetRadiusKm);
        const bool hitsGround = (hitGround.x > 0.0f);
        const float tMax = hitsGround ? hitGround.x : max(hitAtmo.y, 0.0f);
        const float dt = tMax / float(kSteps);

        float3 throughput = float3(1.0f, 1.0f, 1.0f);
        float3 L2 = float3(0.0f, 0.0f, 0.0f);
        float3 fms = float3(0.0f, 0.0f, 0.0f);

        for (int s = 0; s < kSteps; ++s)
        {
            const float3 p = ro + rd * ((float(s) + 0.5f) * dt);
            const float pr = length(p);
            float3 rS, mS, ext;
            SampleMedium(pr - kPlanetRadiusKm, rS, mS, ext);
            const float3 scatter = rS + mS;
            const float3 stepTrans = exp(-ext * dt);

            const float cosSun = dot(p / max(pr, 1e-4f), sunDir);
            const float sunVis = (RaySphereIntersect(p, sunDir, kPlanetRadiusKm).x > 0.0f) ? 0.0f : 1.0f;
            const float3 sunTrans = u_TransmittanceLut.Sample(TransmittanceParamsToUV(pr, cosSun)).rgb * sunVis;
            const float3 sInt = (1.0f - stepTrans) / max(ext, float3(1e-6f, 1e-6f, 1e-6f));

            L2 += throughput * scatter * sunTrans * (1.0f / (4.0f * kPi)) * sInt;
            fms += throughput * scatter * (1.0f / (4.0f * kPi)) * sInt;
            throughput *= stepTrans;
        }
        if (hitsGround)
        {
            const float3 gUp = normalize(ro + rd * hitGround.x);
            const float nDotL = saturate(dot(gUp, sunDir));
            const float3 sunTrans = u_TransmittanceLut.Sample(TransmittanceParamsToUV(kPlanetRadiusKm + 0.01f, nDotL)).rgb;
            L2 += throughput * sunTrans * (groundAlbedo / kPi) * nDotL;
        }
        lumSum += L2;
        fmsSum += fms;
    }

    const float invDirs = 1.0f / float(kDirs);
    const float3 L2Avg = lumSum * invDirs;
    const float3 fmsAvg = clamp(fmsSum * invDirs * 4.0f * kPi, float3(0.0f, 0.0f, 0.0f), float3(0.95f, 0.95f, 0.95f));
    return float4(max(L2Avg / max(float3(1.0f, 1.0f, 1.0f) - fmsAvg, float3(0.05f, 0.05f, 0.05f)), float3(0.0f, 0.0f, 0.0f)), 1.0f);
}

[shader("fragment")]
float4 PSSkyViewLut(VS_OUTPUT input) : SV_Target0
{
    const float2 uv = input.v_TexCoord;
    const float azimuth = (uv.x - 0.5f) * 2.0f * kPi;
    float elev;
    if (uv.y < 0.5f) { const float c = 1.0f - 2.0f * uv.y; elev = -c * c * (kPi * 0.5f); }
    else             { const float c = 2.0f * uv.y - 1.0f; elev =  c * c * (kPi * 0.5f); }

    const float cosE = cos(elev);
    const float3 rd = normalize(float3(cosE * cos(azimuth), sin(elev), cosE * sin(azimuth)));
    const float r0 = kPlanetRadiusKm + clamp(u_SunColor.w, 0.02f, 20.0f);
    const float3 ro = float3(0.0f, r0, 0.0f);

    const float3 sunDir = dot(u_SunDirIntensity.xyz, u_SunDirIntensity.xyz) > 1e-6f ? normalize(u_SunDirIntensity.xyz) : float3(0.0f, 1.0f, 0.0f);
    const float3 sunRad = max(u_SunColor.rgb, float3(0.0f, 0.0f, 0.0f)) * max(u_SunDirIntensity.w, 0.0f);
    const float g = clamp(u_GroundAlbedoMie.w, 0.1f, 0.92f);

    const float2 hitAtmo = RaySphereIntersect(ro, rd, kAtmosphereRadiusKm);
    const float2 hitGround = RaySphereIntersect(ro, rd, kPlanetRadiusKm);
    const float tMax = (hitGround.x > 0.0f) ? hitGround.x : max(hitAtmo.y, 0.0f);
    if (tMax <= 1e-4f) return float4(0.0f, 0.0f, 0.0f, 1.0f);

    const float cosTheta = dot(rd, sunDir);
    const float phaseR = RayleighPhase(cosTheta);
    const float phaseM = MiePhase(cosTheta, g);

    const int kSteps = 28;
    float3 accumL = float3(0.0f, 0.0f, 0.0f);
    float3 throughput = float3(1.0f, 1.0f, 1.0f);
    float prevT = 0.0f;

    for (int i = 1; i <= kSteps; ++i)
    {
        const float f = float(i) / float(kSteps);
        const float curT = f * f * tMax;
        const float dt = max(curT - prevT, 1e-4f);
        const float midT = 0.5f * (prevT + curT);
        prevT = curT;

        const float3 p = ro + rd * midT;
        const float pr = length(p);
        const float alt = pr - kPlanetRadiusKm;
        float3 rS, mS, ext;
        SampleMedium(alt, rS, mS, ext);
        const float3 stepTrans = exp(-ext * dt);

        const float cosSun = dot(p / max(pr, 1e-4f), sunDir);
        const float sunVis = (RaySphereIntersect(p, sunDir, kPlanetRadiusKm).x > 0.0f) ? 0.0f : 1.0f;
        const float3 sunTrans = u_TransmittanceLut.Sample(TransmittanceParamsToUV(pr, cosSun)).rgb * sunVis;
        const float2 msUV = float2(saturate(cosSun * 0.5f + 0.5f), saturate(alt / (kAtmosphereRadiusKm - kPlanetRadiusKm)));
        const float3 psiMs = u_MultiScatteringLut.Sample(msUV).rgb;

        const float3 sInt = ((rS * phaseR + mS * phaseM) * sunTrans + (rS + mS) * psiMs) * ((1.0f - stepTrans) / max(ext, float3(1e-6f, 1e-6f, 1e-6f)));
        accumL += throughput * sInt * sunRad;
        throughput *= stepTrans;
    }
    return float4(max(accumL, float3(0.0f, 0.0f, 0.0f)), 1.0f);
}