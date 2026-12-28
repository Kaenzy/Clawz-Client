// Compiled by shared\shaders.bat when the client is built.
Texture2D skin : register(t0);
Texture2DMS<float4> drawn : register(t1);
SamplerState nearest : register(s0);
struct V { float4 pos : SV_Position; float2 uv : UV; float light : LIGHT; float4 tint : TINT; };
V vs(float3 pos : POSITION, float2 uv : UV, float light : LIGHT, float4 tint : TINT)
{
    V o;
    o.pos = float4(pos, 1), o.uv = uv, o.light = light, o.tint = tint;
    return o;
}
float4 ps(V i) : SV_Target
{
    float4 c = skin.Sample(nearest, i.uv);
    clip(c.a - 0.1); // see-through texels, like the game's alpha test
    return float4(lerp(c.rgb * i.light, i.tint.rgb, i.tint.a), 1);
}
float4 vsFull(uint id : SV_VertexID) : SV_Position { return float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0, 1); }
// 4 samples -> color + coverage. Empty pixels next to the model take its color (alpha 0), so scaling the
// image leaves no dark edge.
float4 psResolve(float4 pos : SV_Position) : SV_Target
{
    float4 sum = 0;
    for (int s = 0; s < 4; ++s) sum += drawn.Load(int2(pos.xy), s);
    if (sum.a > 0) return float4(sum.rgb / sum.a, sum.a * 0.25);
    [loop] for (int i = 0; i < 9; ++i) sum += drawn.Load(int2(pos.xy) + int2(i % 3 - 1, i / 3 - 1), 0);
    return float4(sum.rgb / max(sum.a, 1), 0);
}
