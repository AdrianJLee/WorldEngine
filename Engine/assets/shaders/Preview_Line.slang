[[vk::binding(0, 0)]] cbuffer Camera
{
    float4x4 u_ViewProjection;
};

struct VertexInput
{
    [[vk::location(0)]] float3 a_Position : POSITION;
    [[vk::location(1)]] float4 a_Color : COLOR;
};

struct VertexOutput
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 v_Color : COLOR;
};

VertexOutput VSMain(VertexInput input)
{
    VertexOutput output;
    output.Position = mul(u_ViewProjection, float4(input.a_Position, 1.0));
    output.v_Color = input.a_Color;
    return output;
}

struct PixelOutput
{
    [[vk::location(0)]] float4 Color : SV_Target0;
};

PixelOutput PSMain(VertexOutput input)
{
    PixelOutput output;
    output.Color = input.v_Color;
    return output;
}
