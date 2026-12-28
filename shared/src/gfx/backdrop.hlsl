// Compiled by shared\shaders.bat when the client is built.
cbuffer P : register(b0)
{
    float4 p0; // texel x, texel y (of the source), strength, unused
    float4 p1; // blur direction (texels), unused
};
Texture2D src : register(t0);
Texture2D blurred : register(t1);
SamplerState linearClamp : register(s0);

struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID)
{
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

// 2x2 box of bilinear taps = 4x4 texels: a clean downsample.
float4 psDown(V i) : SV_Target
{
    float2 t = p0.xy;
    return 0.25 * (src.Sample(linearClamp, i.uv + t * float2(-1, -1)) + src.Sample(linearClamp, i.uv + t * float2(1, -1)) +
                   src.Sample(linearClamp, i.uv + t * float2(-1, 1)) + src.Sample(linearClamp, i.uv + t * float2(1, 1)));
}

// 9-tap gaussian folded into 5 bilinear samples.
float4 psBlur(V i) : SV_Target
{
    float2 d = p1.xy;
    float4 c = src.Sample(linearClamp, i.uv) * 0.2270270270;
    c += (src.Sample(linearClamp, i.uv + d * 1.3846153846) + src.Sample(linearClamp, i.uv - d * 1.3846153846)) * 0.3162162162;
    c += (src.Sample(linearClamp, i.uv + d * 3.2307692308) + src.Sample(linearClamp, i.uv - d * 3.2307692308)) * 0.0702702703;
    return c;
}

// Blurred image, slightly desaturated-then-boosted ("saturate(1.1)"), alpha = strength.
float4 psComposite(V i) : SV_Target
{
    float3 b = blurred.Sample(linearClamp, i.uv).rgb;
    float l = dot(b, float3(0.2126, 0.7152, 0.0722));
    b = saturate(lerp(l.xxx, b, 1.1));
    return float4(b, p0.z);
}
