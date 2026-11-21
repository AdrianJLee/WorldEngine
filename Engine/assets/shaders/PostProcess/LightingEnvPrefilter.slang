// WorldEngine GPU GGX Importance-Sampled PMREM Prefilter Shader
// Convolves 6 captured linear HDR cubemap faces into a seamless 2-texel-padded
// 6-roughness-band 384x256 Octahedral Environment Atlas (roughness = 0.0, 0.2, 0.4, 0.6, 0.8, 1.0).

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

[[vk::binding(0, 0)]] cbuffer EnvPrefilterUniforms
{
    float4 u_AtlasParams; // x=atlasW(384), y=atlasH(256), z=faceRes(128), w=sampleCount(64)
};

[[vk::binding(1, 0)]] Sampler2D u_FacePosX;
[[vk::binding(2, 0)]] Sampler2D u_FaceNegX;
[[vk::binding(3, 0)]] Sampler2D u_FacePosY;
[[vk::binding(4, 0)]] Sampler2D u_FaceNegY;
[[vk::binding(5, 0)]] Sampler2D u_FacePosZ;
[[vk::binding(6, 0)]] Sampler2D u_FaceNegZ;

static const float kPi = 3.14159265f;
static const float kTwoPi = 6.28318530f;

[shader("vertex")]
VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = float4(input.a_Position, 0.0f, 1.0f);
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

// Wrap octahedral coordinates cleanly outside [0,1] for 100% seamless border padding
float2 OctWrapUV(float2 uv)
{
    float2 p = uv * 2.0f - 1.0f;
    // Mirror fold outside [-1, 1] preserves spherical continuity across octahedral edges
    if (p.x < -1.0f) { p.x = -2.0f - p.x; p.y = -p.y; }
    if (p.x >  1.0f) { p.x =  2.0f - p.x; p.y = -p.y; }
    if (p.y < -1.0f) { p.y = -2.0f - p.y; p.x = -p.x; }
    if (p.y >  1.0f) { p.y =  2.0f - p.y; p.x = -p.x; }
    return p;
}

float3 OctDecodeEnv(float2 p)
{
    float3 n = float3(p.x, p.y, 1.0f - abs(p.x) - abs(p.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0f) ? -t : t;
    n.y += (n.y >= 0.0f) ? -t : t;
    return normalize(n);
}

// Exact cubemap face sampling matching SceneRenderer's 6 glm::lookAt capture bases:
// Face 0 (+X): F=(+1,0,0), U=(0,+1,0), R=(0,0,+1) -> u=+z/+x, v=+y/+x
// Face 1 (-X): F=(-1,0,0), U=(0,+1,0), R=(0,0,-1) -> u=-z/-x, v=+y/-x
// Face 2 (+Y): F=(0,+1,0), U=(0,0,+1), R=(+1,0,0) -> u=+x/+y, v=+z/+y
// Face 3 (-Y): F=(0,-1,0), U=(0,0,-1), R=(+1,0,0) -> u=+x/-y, v=-z/-y
// Face 4 (+Z): F=(0,0,+1), U=(0,+1,0), R=(-1,0,0) -> u=-x/+z, v=+y/+z
// Face 5 (-Z): F=(0,0,-1), U=(0,+1,0), R=(+1,0,0) -> u=+x/-z, v=+y/-z
float3 SampleCapturedCube(float3 dir)
{
    const float3 a = abs(dir);
    float2 uv;
    float3 col;
    if (a.x >= a.y && a.x >= a.z)
    {
        const float inv = 1.0f / max(a.x, 1e-5f);
        if (dir.x >= 0.0f)
        {
            uv = clamp(float2(dir.z * inv, dir.y * inv) * 0.5f + 0.5f, 0.002f, 0.998f);
            col = u_FacePosX.Sample(uv).rgb;
        }
        else
        {
            uv = clamp(float2(-dir.z * inv, dir.y * inv) * 0.5f + 0.5f, 0.002f, 0.998f);
            col = u_FaceNegX.Sample(uv).rgb;
        }
    }
    else if (a.y >= a.x && a.y >= a.z)
    {
        const float inv = 1.0f / max(a.y, 1e-5f);
        if (dir.y >= 0.0f)
        {
            uv = clamp(float2(dir.x * inv, dir.z * inv) * 0.5f + 0.5f, 0.002f, 0.998f);
            col = u_FacePosY.Sample(uv).rgb;
        }
        else
        {
            uv = clamp(float2(dir.x * inv, -dir.z * inv) * 0.5f + 0.5f, 0.002f, 0.998f);
            col = u_FaceNegY.Sample(uv).rgb;
        }
    }
    else
    {
        const float inv = 1.0f / max(a.z, 1e-5f);
        if (dir.z >= 0.0f)
        {
            uv = clamp(float2(-dir.x * inv, dir.y * inv) * 0.5f + 0.5f, 0.002f, 0.998f);
            col = u_FacePosZ.Sample(uv).rgb;
        }
        else
        {
            uv = clamp(float2(dir.x * inv, dir.y * inv) * 0.5f + 0.5f, 0.002f, 0.998f);
            col = u_FaceNegZ.Sample(uv).rgb;
        }
    }
    return clamp(col, float3(0.0f, 0.0f, 0.0f), float3(32.0f, 32.0f, 32.0f));
}

float RadicalInverseVdC(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10f;
}

float2 Hammersley(uint i, uint n)
{
    return float2(float(i) / max(float(n), 1.0f), RadicalInverseVdC(i));
}

float3 ImportanceSampleGGX(float2 xi, float3 N, float roughness)
{
    const float a = roughness * roughness;
    const float phi = kTwoPi * xi.x;
    const float cosTheta = sqrt(saturate((1.0f - xi.y) / max(1.0f + (a * a - 1.0f) * xi.y, 1e-5f)));
    const float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));

    const float3 H = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
    const float3 up = abs(N.z) < 0.999f ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 T = normalize(cross(up, N));
    const float3 B = cross(N, T);
    return normalize(T * H.x + B * H.y + N * H.z);
}

[shader("fragment")]
float4 PSMain(VS_OUTPUT input) : SV_Target0
{
    const float2 px = input.v_TexCoord * float2(384.0f, 256.0f);

    float2 tileOrigin = float2(0.0f, 0.0f);
    float tileSize = 256.0f;
    float roughness = 0.0f;
    bool validTile = false;

    if (px.x < 256.0f)
    {
        tileOrigin = float2(0.0f, 0.0f);
        tileSize = 256.0f;
        roughness = 0.0f;
        validTile = true;
    }
    else if (px.y < 128.0f)
    {
        tileOrigin = float2(256.0f, 0.0f);
        tileSize = 128.0f;
        roughness = 0.20f;
        validTile = true;
    }
    else if (px.y < 192.0f && px.x < 320.0f)
    {
        tileOrigin = float2(256.0f, 128.0f);
        tileSize = 64.0f;
        roughness = 0.40f;
        validTile = true;
    }
    else if (px.y < 160.0f && px.x < 352.0f)
    {
        tileOrigin = float2(320.0f, 128.0f);
        tileSize = 32.0f;
        roughness = 0.60f;
        validTile = true;
    }
    else if (px.y < 160.0f && px.x < 384.0f)
    {
        tileOrigin = float2(352.0f, 128.0f);
        tileSize = 32.0f;
        roughness = 0.80f;
        validTile = true;
    }
    else if (px.y >= 192.0f && px.y < 224.0f && px.x < 288.0f)
    {
        tileOrigin = float2(256.0f, 192.0f);
        tileSize = 32.0f;
        roughness = 1.00f;
        validTile = true;
    }

    if (!validTile)
        return float4(0.0f, 0.0f, 0.0f, 1.0f);

    // 2-texel seamless border padding inside each tile
    const float border = 2.0f;
    const float innerSize = max(tileSize - border * 2.0f, 2.0f);
    const float2 localUV = (px - tileOrigin - float2(border, border)) / innerSize;
    const float3 N = OctDecodeEnv(OctWrapUV(localUV));

    // Mirror mip (roughness == 0): direct high-sharpness cubemap fetch
    if (roughness < 0.01f)
    {
        return float4(SampleCapturedCube(N), 1.0f);
    }

    // Karis GGX Importance Sampling (V = R = N)
    const uint sampleCount = (roughness < 0.35f) ? 32u : 64u;
    float3 prefilteredColor = float3(0.0f, 0.0f, 0.0f);
    float totalWeight = 0.0f;
    for (uint i = 0u; i < sampleCount; ++i)
    {
        const float2 xi = Hammersley(i, sampleCount);
        const float3 H = ImportanceSampleGGX(xi, N, roughness);
        const float3 L = normalize(2.0f * dot(N, H) * H - N);
        const float NdotL = max(dot(N, L), 0.0f);
        if (NdotL > 0.0f)
        {
            prefilteredColor += SampleCapturedCube(L) * NdotL;
            totalWeight += NdotL;
        }
    }

    const float3 result = prefilteredColor / max(totalWeight, 1e-4f);
    return float4(max(result, float3(0.0f, 0.0f, 0.0f)), 1.0f);
}