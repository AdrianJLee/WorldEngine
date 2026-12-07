[[vk::binding(0, 0)]] cbuffer Uniforms
{
    float4x4 u_ViewProjection;
};

struct VS_INPUT
{
    [[vk::location(0)]] float3 a_Pos0 : POSITION;
    [[vk::location(1)]] float3 a_Pos1 : TEXCOORD0;
    [[vk::location(2)]] float4 a_Color : COLOR;
    [[vk::location(3)]] float4 a_Params : TEXCOORD1;
    [[vk::location(4)]] float2 a_Viewport : TEXCOORD2;
    [[vk::location(5)]] int a_EntityID : TEXCOORD3;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 v_Color : COLOR;
    [[vk::location(1)]] float v_EdgeDist : TEXCOORD0;
    [[vk::location(2)]] nointerpolation float v_HalfWidth : TEXCOORD1;
    [[vk::location(3)]] nointerpolation float v_Feather : TEXCOORD2;
    [[vk::location(4)]] nointerpolation int v_EntityID : TEXCOORD3;
};

struct PS_OUTPUT
{
    [[vk::location(0)]] float4 Color : SV_Target0;
    [[vk::location(1)]] int EntityID : SV_Target1;
};

VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;

    float4 clip0 = mul(u_ViewProjection, float4(input.a_Pos0, 1.0));
    float4 clip1 = mul(u_ViewProjection, float4(input.a_Pos1, 1.0));

    const float kMinW = 0.05;
    if (clip0.w < kMinW && clip1.w < kMinW)
    {
        output.Position = float4(0.0, 0.0, -2.0, 1.0);
        output.v_Color = float4(0.0, 0.0, 0.0, 0.0);
        output.v_EdgeDist = 0.0;
        output.v_HalfWidth = 0.0;
        output.v_Feather = 0.65;
        output.v_EntityID = -1;
        return output;
    }
    if (clip0.w < kMinW)
    {
        float t = (kMinW - clip0.w) / max(1e-5, clip1.w - clip0.w);
        clip0 = lerp(clip0, clip1, saturate(t));
    }
    else if (clip1.w < kMinW)
    {
        float t = (kMinW - clip1.w) / max(1e-5, clip0.w - clip1.w);
        clip1 = lerp(clip1, clip0, saturate(t));
    }

    float2 ndc0 = clip0.xy / clip0.w;
    float2 ndc1 = clip1.xy / clip1.w;

    float2 vp = max(input.a_Viewport, float2(1.0, 1.0));
    float2 screen0 = ndc0 * (vp * 0.5);
    float2 screen1 = ndc1 * (vp * 0.5);

    float2 seg = screen1 - screen0;
    float segLen = length(seg);
    float2 dir = (segLen > 1e-4) ? (seg / segLen) : float2(1.0, 0.0);
    float2 normalPx = float2(-dir.y, dir.x);

    float halfW = max(0.45, input.a_Params.z);
    float feather = 0.65;
    float padPx = halfW + feather;
    float capExt = (input.a_Params.x * 2.0 - 1.0) * input.a_Params.w;

    float4 baseClip = lerp(clip0, clip1, input.a_Params.x);
    float2 offsetPx = dir * capExt + normalPx * (input.a_Params.y * padPx);
    baseClip.xy += (offsetPx * 2.0 / vp) * baseClip.w;

    output.Position = baseClip;
    output.v_Color = input.a_Color;
    output.v_EdgeDist = input.a_Params.y * padPx;
    output.v_HalfWidth = halfW;
    output.v_Feather = feather;
    output.v_EntityID = input.a_EntityID;
    return output;
}

PS_OUTPUT PSMain(VS_OUTPUT input)
{
    float dist = abs(input.v_EdgeDist);
    float edgeInner = max(0.0, input.v_HalfWidth - input.v_Feather);
    float edgeOuter = input.v_HalfWidth + input.v_Feather;
    float aa = 1.0 - smoothstep(edgeInner, edgeOuter, dist);
    if (aa <= 0.004)
        discard;

    PS_OUTPUT output;
    output.Color = float4(input.v_Color.rgb, input.v_Color.a * aa);
    output.EntityID = input.v_EntityID;
    return output;
}
