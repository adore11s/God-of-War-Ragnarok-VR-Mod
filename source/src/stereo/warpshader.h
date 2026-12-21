#pragma once
// The native space warp's two shaders (stereo/warpmath.h has what it is for), shared by the mod (stereo/warp12.cpp the capture,
// vr/blit12.cpp the warp) and the offline test tools/warptest (the same text on a scene whose right answer is known).
//
// Conventions (STATIC, mvfix12.cpp): NDC x right, y up; depth reverse-Z with an infinite far plane (near / distance, 0 = the
// sky); row vectors: clip of one camera -> clip of another = (x, y, depth, 1) * M; the game's motion vectors are
// curNDC - prevNDC, the camera's motion in them.
namespace gowvr::stereo::warp {

// cs_capture, at each eye's DLSS evaluate (where the game's depth and motion vectors of that eye are at hand): per render
// pixel, of the NEAREST pixel of its 3 x 3 neighbourhood (an edge moves with what is in front): z the depth, w the layer (0 the
// world, 1 what moves with the player: the hands, the arms, the held weapon), xy its OWN motion over the last step (NDC) - the
// game's motion minus what a point resting in that layer would have had. The layer is the one that explains the pixel's motion
// better: within arm's and weapon's reach (2.2 m) the player's, unless the world's leaves less than half the rest; further away
// the world's, unless the player's leaves less than half (a rest carried on as a straight line in the picture is off by its
// square: a hand pushed forward while walking 20 pixels in the world's layer, 0.1 in the player's - tools/warptest). Where all
// rests are under 1.5 pixels, and while the player's base stands still, the two are the same.
// b0: mWorld[4] (this eye's clip -> the clip of the camera the game's motion vectors are from, for a point resting in the
// world), mBase[4] (... for a point resting on the player's base), info (motion-vector width, height, depth width, height), opt
// (1 = mBase is there; the device depth of 2.2 m, a float's bits)
inline const char* CaptureShader() {
    return R"(
Texture2D<float> g_depth : register(t0);
Texture2D<float2> g_mv : register(t1);
RWTexture2D<float4> g_out : register(u0);
cbuffer C : register(b0) {
    float4 mWorld[4];
    float4 mBase[4];
    uint4 info;
    uint4 opt;
};
float4 XfW(float4 p) { return p.x * mWorld[0] + p.y * mWorld[1] + p.z * mWorld[2] + p.w * mWorld[3]; }
float4 XfB(float4 p) { return p.x * mBase[0] + p.y * mBase[1] + p.z * mBase[2] + p.w * mBase[3]; }
float DepthAt(int2 q) {
    q = clamp(q, int2(0, 0), int2(info.xy) - 1);
    return g_depth[min(uint2((uint(q.x) * info.z) / info.x, (uint(q.y) * info.w) / info.y), info.zw - 1)];
}
[numthreads(8, 8, 1)]
void cs_capture(uint3 id : SV_DispatchThreadID) {
    if (id.x >= info.x || id.y >= info.y) return;
    int2 best = int2(id.xy);
    float d = DepthAt(best);
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            const int2 q = int2(id.xy) + int2(x, y);
            if (q.x < 0 || q.y < 0 || q.x >= int(info.x) || q.y >= int(info.y)) continue;
            const float e = DepthAt(q);
            if (e > d) { d = e; best = q; }
        }
    const float2 mv = g_mv[best];
    const float2 ndc = float2((best.x + 0.5) / info.x * 2.0 - 1.0, 1.0 - (best.y + 0.5) / info.y * 2.0);
    const float2 half2 = 0.5 * float2(info.xy);  // NDC -> render pixels
    float2 own = float2(0.0, 0.0);
    float layer = 0.0;
    if (d > 0.0 && abs(mv.x) < 2.0 && abs(mv.y) < 2.0) {
        // (x the distance then / now: the motion is measured where the point WAS - native's second eye is compared with the first
        // eye's camera of this very frame, which the player has already walked on with)
        const float4 w = XfW(float4(ndc, d, 1.0));
        if (w.w > 1e-6) own = (mv - (ndc - w.xy / w.w)) * min(w.w, 4.0);
        if (opt.x != 0) {
            const float4 b = XfB(float4(ndc, d, 1.0));
            if (b.w > 1e-6) {
                const float2 rest = (mv - (ndc - b.xy / b.w)) * min(b.w, 4.0);
                const float lw = length(own * half2), lb = length(rest * half2);
                const bool nearBy = d >= asfloat(opt.y);
                if (nearBy ? max(lw, lb) > 1.5 && !(lw < 0.5 * lb) : lw > 1.5 && lb < 0.5 * lw) { own = rest; layer = 1.0; }
            }
        }
    }
    // (less than 0.35 render pixels: the rounding of the motion vectors; more than a quarter of the picture in one step: a
    // cut, a teleport, an object without a history)
    const float2 px = abs(own) * half2;
    if (max(px.x, px.y) < 0.35 || max(abs(own.x), abs(own.y)) > 0.5) own = float2(0.0, 0.0);
    g_out[id.xy] = float4(own, d, layer);
}
)";
}

// ps_warp: the eye's picture redrawn from another camera, its moving objects moved on by `alpha` of their own step. For each
// output pixel the place in the old picture that lands on it: found by going backwards - first as if everything were infinitely
// far (exact for a turn of the head), then corrected by where the pixel found there really lands. What is near or moves may
// cover a place whose old pixel is something else: the pixels around it (two rings) and the player's own layer are asked too,
// and of all that land on the pixel the nearest is the one seen. Nothing lands there (uncovered): the background next to what
// covered it - from the background's own place under that, OUT of it, against its way over the background. (GoWR owner 2026-12-01, "while
// walking I can see ghosting on my motion controlled arms": the first rule stepped back by the motion of whatever was seen at the first guess
// - right for a thing that moved away over a resting background; walking, it is the background that moves past the resting arm, and
// the step went INTO the arm: a copy of its edge beside it in every in-between frame, ~900 pixels an eye jogging, ~9300 strafing,
// none standing - tools/armghosttest)
// t0 the picture (gamma-encoded SDR), t1 the capture; b0 (60 values): T[4] (the picture's clip -> the wanted camera's, for the
// world), B[4] (... for what moves with the player), H[3] / K[3] (their far inverses, warpmath FarInverse), the w's of H and K:
// alpha, linearize, dither, sharp (Catmull-Rom), layers, search (the rings); size (picture width, height, capture width, height)
inline const char* WarpShader() {
    return R"(
Texture2D g_col : register(t0);
Texture2D g_w : register(t1);
SamplerState g_lin : register(s0);
cbuffer C : register(b0) {
    float4 T[4];
    float4 B[4];
    float4 H[3];
    float4 K[3];
    float4 size;
};
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs_warp(uint id : SV_VertexID) {
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 lin(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float2 Uv(float2 ndc) { return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5); }
float4 DataAt(float2 ndc) {
    const int2 q = clamp(int2(Uv(ndc) * size.zw), int2(0, 0), int2(size.zw) - 1);
    return g_w.Load(int3(q, 0));
}
// where the picture's point s lands, with the data w
float2 Land(float2 s, float4 w) {
    const float4 c = w.w > 0.5 ? s.x * B[0] + s.y * B[1] + w.z * B[2] + B[3] : s.x * T[0] + s.y * T[1] + w.z * T[2] + T[3];
    return c.xy / max(c.w, 1e-4) + H[0].w * w.xy;
}
float2 Far(float4 m[3], float2 p) {
    const float3 h = p.x * m[0].xyz + p.y * m[1].xyz + m[2].xyz;
    return h.xy / (abs(h.z) < 1e-5 ? 1e-5 : h.z);
}
// from a first guess to the point that lands on `want`; true: found
bool Find(float2 want, inout float2 s, out float4 w) {
    [unroll] for (int k = 0; k < 3; ++k) {
        w = DataAt(s);
        s += clamp(want - Land(s, w), -0.25, 0.25);
    }
    w = DataAt(s);
    const float2 e = abs(want - Land(s, w)) * size.zw;  // (2 = one capture pixel)
    return max(e.x, e.y) < 2.0;
}
// Catmull-Rom by five bilinear taps (the four corners dropped): sharp, and exact where nothing moved
float3 Sharp(float2 uv) {
    const float2 sz = size.xy, p = uv * sz;
    const float2 c = floor(p - 0.5) + 0.5, f = p - c;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2;
    const float2 t0 = (c - 1.0) / sz, t3 = (c + 2.0) / sz, t12 = (c + w2 / w12) / sz;
    float3 r = g_col.SampleLevel(g_lin, float2(t12.x, t0.y), 0).rgb * (w12.x * w0.y);
    r += g_col.SampleLevel(g_lin, float2(t0.x, t12.y), 0).rgb * (w0.x * w12.y);
    r += g_col.SampleLevel(g_lin, float2(t12.x, t12.y), 0).rgb * (w12.x * w12.y);
    r += g_col.SampleLevel(g_lin, float2(t3.x, t12.y), 0).rgb * (w3.x * w12.y);
    r += g_col.SampleLevel(g_lin, float2(t12.x, t3.y), 0).rgb * (w12.x * w3.y);
    const float k = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return r / k;
}
static const float2 kRing[16] = {
    float2(2.5, 0.0), float2(1.8, 1.8), float2(0.0, 2.5), float2(-1.8, 1.8), float2(-2.5, 0.0), float2(-1.8, -1.8), float2(0.0, -2.5), float2(1.8, -1.8),
    float2(6.5, 2.7), float2(2.7, 6.5), float2(-2.7, 6.5), float2(-6.5, 2.7), float2(-6.5, -2.7), float2(-2.7, -6.5), float2(2.7, -6.5), float2(6.5, -2.7)};
float4 ps_warp(V i) : SV_Target {
    const float2 want = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
    float2 first = Far(H, want), s = first;
    float4 w;
    bool got = Find(want, s, w);
    float2 best = s;
    float z = got ? w.z : -1.0;
    if (K[1].w > 0.5) {  // the player's own layer (its turn differs from the world's while the stick turns the player)
        float2 b = Far(K, want);
        float4 wb;
        if (Find(want, b, wb) && wb.w > 0.5 && wb.z > z) { best = b; z = wb.z; got = true; }
    }
    // what is near or moves beside it and may land here. (Asked around the found place and around the first guess alike)
    const float2 px = float2(2.0, -2.0) / size.zw;
    float2 from = want, last = float2(9.0, 9.0);
    const int rings = K[2].w > 0.5 ? 16 : 0;
    [loop] for (int k = 0; k < rings; ++k) {
        const float2 q = s + kRing[k] * px;
        const float4 wq = DataAt(q);
        if (wq.z <= z * 1.02) continue;  // (not in front of what is found)
        const float2 move = Land(q, wq) - q;
        float2 g = want - move;
        if (max(abs(g.x - last.x) * size.z, abs(g.y - last.y) * size.w) < 1.0) continue;  // (the same guess again)
        last = g;
        float4 wg;
        if (Find(want, g, wg) && wg.z > z) { best = g; z = wg.z; got = true; }
    }
    if (!got) {
        // nothing lands here: a place just uncovered. The way from the first guess goes to and fro between what is seen there (the
        // farther one: the background) and what hid it in the old picture (the nearer one: an arm, an enemy, a pillar)
        float4 nearW = DataAt(first), farW = nearW;
        float2 p = first;
        [unroll] for (int j = 0; j < 4; ++j) {
            const float4 d = DataAt(p);
            if (d.z > nearW.z) nearW = d;
            if (d.z < farW.z) farW = d;
            p += clamp(want - Land(p, d), -0.25, 0.25);
        }
        // the background's place in the old picture lies under what hid it; from there out of it, against its way over the background:
        // the first point that is not it any more
        float2 s0 = first + want - Land(first, farW);
        s0 += want - Land(s0, farW);
        const float2 over = Land(s0, nearW) - Land(s0, farW);
        const float l = length(over * size.zw * 0.5), middle = 0.5 * (nearW.z + farW.z);
        best = s0;
        if (l > 0.01) {
            [loop] for (int n = 1; n <= 8 && DataAt(best).z > middle; ++n) best = s0 - over * ((l * n * 0.16 + 0.75) / l);
        }
    }
    const float2 uv = Uv(best);
    float3 c = saturate(K[0].w > 0.5 ? Sharp(uv) : g_col.SampleLevel(g_lin, uv, 0).rgb);
    if (H[2].w > 0.5) {  // (as the plain blit: interleaved gradient noise, +-0.5 of an 8-bit step)
        const float n = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715))));
        c = saturate(c + (n - 0.5) / 255.0);
    }
    return float4(H[1].w > 0.5 ? lin(c) : c, 1);
}
)";
}

// the warp's 60 root values
struct WarpConsts {
    float T[16], B[16], H[12], K[12], size[4];
};
inline void SetWarpConsts(WarpConsts* k, const float T[16], const float B[16], const float H[9], const float Kf[9], float alpha, bool linearize,
                          bool dither, bool sharp, bool layers, int w, int h, int cw, int ch, bool search) {
    for (int i = 0; i < 16; ++i) { k->T[i] = T[i]; k->B[i] = B[i]; }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) { k->H[r * 4 + c] = H[r * 3 + c]; k->K[r * 4 + c] = Kf[r * 3 + c]; }
    k->H[3] = alpha;
    k->H[7] = linearize ? 1.f : 0.f;
    k->H[11] = dither ? 1.f : 0.f;
    k->K[3] = sharp ? 1.f : 0.f;
    k->K[7] = layers ? 1.f : 0.f;
    k->K[11] = search ? 1.f : 0.f;
    k->size[0] = (float)w;
    k->size[1] = (float)h;
    k->size[2] = (float)cw;
    k->size[3] = (float)ch;
}
struct CaptureConsts {
    float mWorld[16], mBase[16];
    unsigned info[4], opt[4];
};

}  // namespace gowvr::stereo::warp
