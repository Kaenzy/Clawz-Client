// Compiled by shared\shaders.bat when the client is built.
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID)
{
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

Texture2D frame : register(t0);
Texture2D depthTex : register(t1);
Texture2D mask : register(t2);
Texture2DMS<float> depthMs : register(t1); // the same with anti-aliasing
Texture2DMS<float> handMs : register(t2);  // the hand's own depth
SamplerState smp : register(s0);
SamplerState pointSmp : register(s1);

float4 psCopy(V i) : SV_Target { return frame.Sample(smp, i.uv); }

cbuffer Blur : register(b0)
{
    float4 m0, m1, m2;   // current view -> previous view rotation rows
    float4 trans;        // translation (xyz)
    float4 proj;         // xScale, yScale, depthA, depthB
    float4 flags;        // maxLen, useDepth, name tags, 1 = the first one is your own
    float4 lastProj;     // xScale, yScale of the last frame
    float4 natural;      // strength, third person, actors, step
    float4 axisX, axisY, axisZ; // the camera's axes in the world: right, up, forward
    float4 lo[48], hi[48];      // the actors' boxes, seen from the camera
    float4 tags[32];            // name tags that stay sharp, on the screen: two each, the corners clockwise from the top left
};

// The Saturation module: natural.x = how far from grey, 1 = as it is. A float image may be brighter than 1.
float4 psSaturate(V i) : SV_Target
{
    float4 c = frame.Load(int3(i.pos.xy, 0));
    return float4(max(lerp(dot(c.rgb, float3(0.2126, 0.7152, 0.0722)).xxx, c.rgb, natural.x), 0), c.a);
}

// Interleaved gradient noise (Jimenez 2014): per-pixel jitter that hides sample banding.
float Ign(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }

float Distance(float2 uv)
{
    float den = depthTex.SampleLevel(pointSmp, uv, 0).r - proj.z; // 0 = the sky
    float z = abs(den) > 1e-7 ? proj.w / den : 2048.0;
    return z > 0.0 ? clamp(z, 0.05, 2048.0) : 2048.0;
}
float World(float z) { return smoothstep(0.6, 1.4, z); } // 0 = the hand, which moves with the camera

// Reproject a pixel (distance z) into the previous camera; its screen motion is the blur vector.
float2 Motion(float2 uv, float z)
{
    float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
    float3 p = float3(ndc.x * z / proj.x, ndc.y * z / proj.y, z);
    float3 q = float3(dot(m0.xyz, p), dot(m1.xyz, p), dot(m2.xyz, p)) + trans.xyz * World(z);
    q.z = max(q.z, 0.05);
    float2 prev = float2(q.x * proj.x / q.z, q.y * proj.y / q.z);
    float2 vel = (ndc - prev) * float2(0.5, -0.5);
    float len = length(vel);
    return len > flags.x ? vel * (flags.x / len) : vel;
}

// World and hand in one plain image: where the hand is, 0 (as near as can be).
float psDepthMs(V i) : SV_Target
{
    uint w, h, n;
    handMs.GetDimensions(w, h, n);
    float hand = 1;
    [loop] for (uint k = 0; k < n && w > 0; ++k) hand = min(hand, handMs.Load(int2(i.uv * float2(w, h)), k));
    depthMs.GetDimensions(w, h, n);
    return hand < 0.999999 ? 0 : depthMs.Load(int2(i.uv * float2(w, h)), 0);
}
float psDepthOne(V i) : SV_Target
{
    uint w, h;
    mask.GetDimensions(w, h);
    return w > 0 && mask.SampleLevel(pointSmp, i.uv, 0).r < 0.999999 ? 0 : depthTex.SampleLevel(pointSmp, i.uv, 0).r;
}

bool InTag(float2 uv, int t)
{
    float2 c[4] = {tags[t * 2].xy, tags[t * 2].zw, tags[t * 2 + 1].xy, tags[t * 2 + 1].zw};
    bool inside = true;
    [unroll] for (int k = 0; k < 4; ++k)
    {
        float2 e = c[(k + 1) % 4] - c[k], p = uv - c[k];
        inside = inside && e.x * p.y - e.y * p.x >= 0;
    }
    return inside;
}

// Natural. x: the hand and, in third person, name tags, y: players, mobs and items (never the hand in third person).
float2 psMask(V i) : SV_Target
{
    float2 px = fwidth(i.uv), at = i.uv;
    float z = Distance(i.uv);
    for (int n = 0; n < 4; ++n) // the nearest neighbour counts, so edges belong to what is in front
    {
        float2 uv = i.uv + float2(n == 0 ? px.x : n == 1 ? -px.x : 0, n == 2 ? px.y : n == 3 ? -px.y : 0);
        float d = Distance(uv);
        if (d < z) z = d, at = uv;
    }
    float2 ndc = float2(at.x * 2 - 1, 1 - at.y * 2);
    float3 p = axisX.xyz * (ndc.x * z / proj.x) + axisY.xyz * (ndc.y * z / proj.y) + axisZ.xyz * z; // from the camera, along the world's axes
    float actor = 0;
    [loop] for (int k = 0; k < (int)natural.z; ++k)
    {
        // The box with room for swinging arms and legs ends above the ground (or the ground around would count too), the
        // actor's own box (lo.w narrower) reaches into it: feet on the ground leave no streaks.
        float3 own = float3(lo[k].w, -0.08, lo[k].w);
        if ((all(p >= lo[k].xyz) && all(p <= hi[k].xyz)) || (all(p >= lo[k].xyz + own) && all(p.xz <= hi[k].xz - own.xz) && p.y <= hi[k].y)) { actor = 1; break; }
    }
    float sharp = natural.y > 0.5 ? 0 : 1 - World(z);
    [loop] for (int t = 0; t < (int)flags.z; ++t) // they have no depth: what is behind them would say how they move
        if (InTag(i.uv, t)) { sharp = 1; break; }
    return float2(sharp, actor);
}

// Where a pixel came from since the last frame, on the screen.
float2 Way(float2 uv, float z, float moved)
{
    float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
    float3 p = float3(ndc.x * z / proj.x, ndc.y * z / proj.y, z);
    float3 q = float3(dot(m0.xyz, p), dot(m1.xyz, p), dot(m2.xyz, p)) + trans.xyz * moved;
    q.z = max(q.z, 0.05);
    return (ndc - float2(q.x * lastProj.x / q.z, q.y * lastProj.y / q.z)) * float2(0.5, -0.5);
}

// Every pixel along its way during one refresh of the monitor, all of it weighted the same, in linear light, with as many
// samples as the way is long. natural.w: 0 = the whole way, without actors (third person: they stay sharp);
// first person in two steps: 1 = what walking adds, without actors; 2 = turning, with them. The hand never takes part.
float Part(float2 uv) { float2 m = mask.SampleLevel(pointSmp, uv, 0).rg; return natural.w > 1.5 ? 1 - m.x : (1 - m.x) * (1 - m.y); }
float4 psNatural(V i) : SV_Target
{
    float4 own = frame.SampleLevel(pointSmp, i.uv, 0); // with its alpha: the game may put the image over another one
    float2 vel = Way(i.uv, 2048.0, 0);
    float part = 1;
    if (flags.y > 0.5)
    {
        part = Part(i.uv);
        if (part < 0.01) return own;
        float2 px = fwidth(i.uv);
        float z = min(Distance(i.uv), min(min(Distance(i.uv + float2(px.x, 0)), Distance(i.uv - float2(px.x, 0))),
                                          min(Distance(i.uv + float2(0, px.y)), Distance(i.uv - float2(0, px.y)))));
        float2 all_ = Way(i.uv, z, 1);
        float turn = dot(vel, vel);
        float2 turned = turn > 1e-12 ? vel * (clamp(dot(all_, vel), 0, turn) / turn) : 0;
        vel = natural.w < 0.5 ? all_ : natural.w < 1.5 ? all_ - turned : turned;
    }
    float len = length(vel);
    vel *= (len > flags.x ? flags.x / len : 1) * natural.x * part;
    len = length(vel);
    if (len < 3e-5) return own;
    int count = clamp((int)ceil(len * 250.0), 6, 100);
    float4 sum = 0;
    [loop] for (int k = 0; k < count; ++k)
    {
        float2 uv = i.uv + vel * ((k + Ign(i.pos.xy + float2(k, k * 1.4))) / count - 0.5);
        float3 c = frame.SampleLevel(smp, uv, 0).rgb;
        sum += float4(c * c, 1) * (flags.y > 0.5 ? Part(uv) : 1); // nothing of what stays sharp in the streaks
    }
    return sum.w > 0.01 ? float4(sqrt(sum.rgb / sum.w), own.a) : own;
}

// 1 = the hand (first person) or your own name tag (third person): they move with the camera, so they stay sharp and leave nothing
// in the streaks.
float Hand(float2 uv)
{
    if (flags.w > 0.5 && InTag(uv, 0)) return 1;
    return flags.y > 0.5 && natural.y < 0.5 ? 1 - World(Distance(uv)) : 0;
}

float4 psCamera(V i) : SV_Target
{
    float4 own = frame.SampleLevel(smp, i.uv, 0); // with its alpha: the game may put the image over another one
    float2 px = fwidth(i.uv);
    float hand = max(Hand(i.uv), max(max(Hand(i.uv + float2(px.x, 0)), Hand(i.uv - float2(px.x, 0))), max(Hand(i.uv + float2(0, px.y)), Hand(i.uv - float2(0, px.y)))));
    if (hand > 0.99) return own;
    float2 vel = Motion(i.uv, flags.y > 0.5 ? Distance(i.uv) : 1.0);
    if (dot(vel, vel) < 1e-9) return own;

    float jitter = (Ign(i.pos.xy) - 0.5) / 15.0;
    float3 sum = 0;
    float total = 0;
    [unroll] for (int k = 0; k < 16; ++k)
    {
        float t = k / 15.0 - 0.5 + jitter;
        float w = max(1.0 - abs(t) * 1.6, 0.05); // tent: the streak fades out softly
        w *= 1 - Hand(i.uv + vel * t);
        sum += frame.SampleLevel(smp, i.uv + vel * t, 0).rgb * w;
        total += w;
    }
    return total > 1e-3 ? float4(lerp(sum / total, own.rgb, hand), own.a) : own;
}
