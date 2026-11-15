struct VS_INPUT
{
    [[vk::location(0)]] float2 a_Position : POSITION;
    [[vk::location(1)]] float4 a_Color : COLOR;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 v_Color : COLOR;
    [[vk::location(1)]] float2 v_TexCoord : TEXCOORD0;
};

struct PS_OUTPUT
{
    float4 Color : SV_Target0;
};

[[vk::binding(0, 0)]] cbuffer Uniforms
{
    float4x4 u_ViewProjection;
};

[[vk::binding(1, 1)]] Sampler2D u_Texture;

VS_OUTPUT VSMain(VS_INPUT input)
{
    VS_OUTPUT output;
    output.Position = mul(u_ViewProjection, float4(input.a_Position, 0.0f, 1.0f));
    output.v_Color = input.a_Color;
    output.v_TexCoord = input.a_TexCoord;
    return output;
}

PS_OUTPUT PSMain(VS_OUTPUT input)
{
    PS_OUTPUT output;
    if (input.v_TexCoord.x < -0.5f)
        output.Color = input.v_Color;
    else
        output.Color = u_Texture.Sample(input.v_TexCoord) * input.v_Color;
    return output;
}
