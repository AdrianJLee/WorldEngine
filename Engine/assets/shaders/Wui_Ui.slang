struct VS_INPUT
{
    [[vk::location(0)]] float2 a_Position : POSITION;
    [[vk::location(1)]] float4 a_Color : COLOR;
    [[vk::location(2)]] float2 a_TexCoord : TEXCOORD0;
    [[vk::location(3)]] float4 a_Params : TEXCOORD1;
    [[vk::location(4)]] float4 a_Local : TEXCOORD2;
};

struct VS_OUTPUT
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 v_Color : COLOR;
    [[vk::location(1)]] float2 v_TexCoord : TEXCOORD0;
    [[vk::location(2)]] float4 v_Params : TEXCOORD1;
    [[vk::location(3)]] float4 v_Local : TEXCOORD2;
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
    output.v_Params = input.a_Params;
    output.v_Local = input.a_Local;
    return output;
}

// The UI palette and legacy UNORM images are encoded for display. The
// intermediate surface stores linear, premultiplied RGBA. Coverage stays linear.
float3 decodeUi(float3 c)
{
    c = saturate(c);
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, float3(2.4)), step(float3(0.04045), c));
}

float3 encodeUi(float3 c)
{
    c = max(c, float3(0.0));
    return lerp(12.92 * c, 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055, step(float3(0.0031308), c));
}

PS_OUTPUT PSMain(VS_OUTPUT input)
{
    PS_OUTPUT output;
    float2 uv = input.v_TexCoord;
    int mode = int(input.v_Local.z + 0.5);
    float4 p = input.v_Params;
    float4 tint = float4(decodeUi(input.v_Color.rgb), saturate(input.v_Color.a));
    float4 src = float4(1.0);
    if (uv.x >= -0.5)
        src = u_Texture.Sample(uv);
    if (mode == 0 || mode == 8 || mode == 7)
    {
        // Mode 8 is an sRGB texture already decoded by the sampler.
        float alpha = tint.a * src.a * (mode == 7 ? saturate(p.x) : 1.0);
        float3 rgb = (mode == 8 ? src.rgb : decodeUi(src.rgb)) * tint.rgb;
        output.Color = float4(rgb * alpha, alpha);
    }
    else if (mode == 2)
    {
        // Convert only at presentation. Do not gamma-correct alpha.
        output.Color = float4(encodeUi(src.rgb), src.a);
    }
    else if (mode == 3)
    {
        // Gaussian taps in physical pixels. Read only the finished input pass.
        float2 dx = ddx(uv) * input.v_Local.w * 0.5;
        float2 dy = ddy(uv) * input.v_Local.w * 0.5;
        float4 sum = float4(0.0);
        float total = 0.0;
        [unroll] for (int y = -2; y <= 2; ++y)
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            float w = exp(-0.5 * float(x*x + y*y));
            sum += u_Texture.SampleLevel(uv + dx * x + dy * y, 0.0) * w;
            total += w;
        }
        output.Color = lerp(src, sum / total, saturate(p.x));
    }
    else if (mode == 4)
    {
        float angle = input.v_Local.w * 0.01745329252;
        float coordinate = dot(input.v_Local.xy - 0.5, float2(cos(angle), sin(angle)));
        float center = p.z == 0.0 ? 0.0 : frac(p.y * p.z) * 2.0 - 1.0;
        float stripe = 1.0 - smoothstep(0.0, max(0.001, p.w), abs(coordinate - center));
        output.Color = float4(lerp(src.rgb, tint.rgb * src.a, saturate(stripe * p.x * tint.a)), src.a);
    }
    else if (mode == 5)
    {
        output.Color = float4(lerp(src.rgb, tint.rgb * src.a, saturate(p.x * tint.a)), src.a);
    }
    else if (mode == 6)
    {
        float gray = dot(src.rgb, float3(0.2126, 0.7152, 0.0722));
        output.Color = float4(lerp(src.rgb, float3(gray), saturate(p.x)), src.a);
    }
    else
        output.Color = src;
    return output;
}
