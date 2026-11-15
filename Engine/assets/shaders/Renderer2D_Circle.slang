
[[vk::binding(0, 0)]] cbuffer Uniforms
{
    float4x4 u_ViewProjection;
};

struct VertexInput
{
    [[vk::location(0)]]float3 WorldPosition : POSITION;
    [[vk::location(1)]]float3 LocalPosition : TEXCOORD0;
    [[vk::location(2)]]float4 Color : COLOR;
    [[vk::location(3)]]float Thickness : TEXCOORD1;
    [[vk::location(4)]]float Fade : TEXCOORD2;
    [[vk::location(5)]]int EntityID : TEXCOORD3;
};

struct VertexOutput
{

    [[vk::location(0)]] float3 LocalPosition : TEXCOORD0;
    [[vk::location(1)]] float4 Color : COLOR;
    [[vk::location(2)]] float Thickness : TEXCOORD1;
    [[vk::location(3)]] float Fade : TEXCOORD2;
    [[vk::location(4)]] nointerpolation int EntityID : TEXCOORD3;
    
    float4 ClipPosition : SV_Position;
};

VertexOutput VSMain(VertexInput input)
{
    VertexOutput output;
    
    output.LocalPosition = input.LocalPosition;
    output.Color = input.Color;
    output.Thickness = input.Thickness;
    output.Fade = input.Fade;
    output.EntityID = input.EntityID;
    
    output.ClipPosition = mul(u_ViewProjection, float4(input.WorldPosition, 1.0));
    
    return output;
}

struct PixelOutput
{
    [[vk::location(0)]] float4 Color : SV_Target0;
    [[vk::location(1)]] int EntityID : SV_Target1;
};

PixelOutput PSMain(VertexOutput input)
{
    float distance = length(input.LocalPosition.xy);
    
    float fade = max(input.Fade, 0.0001);
    
    float circle = 1.0 - smoothstep(1.0 - fade, 1.0, distance);
    
    if (input.Thickness < 0.999)
    {
        float innerRadius = 1.0 - input.Thickness;
        circle *= smoothstep(innerRadius, innerRadius + fade, distance);
    }
    
    if (circle == 0.0)
        discard;

    PixelOutput output;
    
    output.Color = input.Color;
    output.Color.a *= circle;
    
    output.EntityID = input.EntityID;
    return output;
}
