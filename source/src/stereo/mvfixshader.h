#pragma once
// Each eye's own motion vectors (stereo/mvfix12.cpp, what it is for), the pure part, shared with the offline test tools/mvfixtest:
// the compute shader and its constants.
//
// GoWR owner 2026-12-01 ("in Native rendering with dlss while walking I can see ghosting on my motion controlled arms"). The game's
// vector of a pixel is  mv = ndc(where its surface is, this eye's camera) - ndc(where its surface WAS, previousViewProj)  (STATIC: the
// velocity pass's shaders depvl_vs / depvl_ps in exec\wad\pc_le\root.shaderpack - PREV_POSITION_PS = previousBones x
// previousViewProj; both view-projections are multiplied by the SAME jitter matrix, FUN_1404e6de0, so the jitter cancels and the
// vector is exact for the jittered sample). previousViewProj is the last BUILD's camera: for the left eye the right eye's of
// the last pair, for the right eye the left eye's of this very pair. The eye's DLSS needs it from this eye's own camera of the last
// pair. Until now the copy was  mv + ndcLast(p) - ndcOwn(p)  with p = where the surface is NOW: exact for what rests in the world, but
// the arms walk along with the player - they WERE a step further back, and the two cameras are 6 cm apart (the right eye's even a step
// apart): 7 .. 24 render pixels off in the left eye, 13 .. 280 in the right one while walking .. sprinting (tools/mvfixtest). DLSS could
// not hold the arms' history. (2026-11-03, round 29: the same ghost from the palette ring, fixed and confirmed; the copy came later that
// day, was off in the owner's sessions until the 2026-11-08 change, and has run ever since)
//
// Now:  at = ndc - mv  is where the surface was as the last build's camera saw it. Its distance from that camera is what is missing:
//  1 as what rests in the world, or as what rests on the player's base (the arms, the held weapon): the one that explains `at` better;
//    within arm's and weapon's reach (2.2 m) the base's, unless the world's leaves less than half the rest
//  2 close by and moving on its own as well (an arm swinging while walking): read from this eye's depth of its last evaluate, at the place
//    it had there - accepted when the point found there is, seen from the last build's camera, within 0.75 pixels of `at`, and at
//    most 0.2 m nearer / farther than 1 says (9 m/s). (1 alone is not enough: half a pixel off and DLSS takes the history and blurs the
//    arm with it - the real DLSS's picture got worse than with no history at all)
// and from (at, distance) it is projected into this eye's own last camera.
//
// GoWR owner 2026-12-01 ~13:00 ("the axe ghost only happens like the weapon but not the motion controlled hand, just the motion
// controlled axe has ghosting"): 2 fails on a held weapon. Its head is thin and moves far (the wrist turns, the head is 0.5 .. 0.7 m out):
// where it was is often background in the eye's last depth, and 1's distance is the one it would have had resting on the base - wrong
// by the swing's own step toward / away (tools/axeghosttest: the old rule's vectors many pixels off on the axe while it swings, and
// the real DLSS kept a trail of it). But the mod itself placed every held item: its root (the copy's joint 0, FUN_140542920's
// inst[3]) this frame and last frame are known exactly, and the item is rigid on it (the skinning palette is invBind x the copy's
// joint x the root, FUN_140542190 - with the item's own joints unchanged, every vertex moves by root_now^-1 x root_then). So each
// held item is a third candidate, tried FIRST: the pixel's point (its depth) carried back by the item's step must land, seen from
// the last build's camera, within half a pixel of `at` - then the item is what was there, and where it was is known exactly,
// in any camera. Anything the item's step does not explain (the arms, the world, an item's own animated joints) is not taken.
// The items come in a root constant buffer (b1): per item the x / y / w columns of (clip now -> the last build's clip) and of
// (clip now -> this eye's own last clip), each through the item's step.
#include "warpmath.h"
#include <cstdint>
#include <cstring>

namespace gowvr::stereo::mvfix {

inline const char* Shader() {
    return R"(
Texture2D<float> g_depth : register(t0);
Texture2D<float2> g_mv : register(t1);
Texture2D<float> g_prev : register(t2);      // this eye's depth of its last evaluate
RWTexture2D<float2> g_out : register(u0);
RWByteAddressBuffer g_stats : register(u1);
RWTexture2D<float> g_keep : register(u2);    // this evaluate's depth, kept for the next
cbuffer C : register(b0) {
    float4 mLast[3];  // (columns x, y, w) clip now -> the last build's camera's clip, for what rests in the world
    float4 mBase[3];  // ... for what rests on the player's base
    float4 mOwn[3];   // the last build's camera's clip -> this eye's own last camera's
    float4 mBack[3];  // ... and back
    uint4 info;       // the vectors' width | height << 16, the depth's, 1 apply | 2 mBase | 4 g_prev | 8 the plain rule, check slot + 1
    float4 par;       // the sample in the pixel, from its middle (NDC); the device depth of 2.2 m; the near plane (m)
};
cbuffer I : register(b1) {
    float4 it[24];    // per held item (4 at most): its step's (clip now -> last build's clip) x, y, w columns, then (-> own last clip)
    uint4 itn;        // x: how many
};
groupshared uint gs[32];
float3 Xf(float4 p, float4 m[3]) { return float3(dot(p, m[0]), dot(p, m[1]), dot(p, m[2])); }
bool Near(float2 a, float2 b, float2 tol) { return all(abs(a - b) <= tol); }
uint Fix(float v) { return asuint((int)round(clamp(v, -2.0, 2.0) * 100.0)); }
void Add(uint i, uint v) { uint o; InterlockedAdd(gs[i], v, o); }
[numthreads(8, 8, 1)]
void cs(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    const bool check = info.w != 0;
    if (gi < 32) gs[gi] = 0;
    GroupMemoryBarrierWithGroupSync();
    const uint2 sz = uint2(info.x & 0xffff, info.x >> 16), dz = uint2(info.y & 0xffff, info.y >> 16);
    if (id.x < sz.x && id.y < sz.y) {
        const float2 mv = g_mv[id.xy];
        const float d = g_depth[min(uint2((id.x * dz.x) / sz.x, (id.y * dz.y) / sz.y), dz - 1)];
        g_keep[id.xy] = d;
        const float2 px = 0.5 * float2(sz);  // NDC -> render pixels
        const float2 ndc = float2((id.x + 0.5) / sz.x * 2.0 - 1.0, 1.0 - (id.y + 0.5) / sz.y * 2.0) + par.xy;
        const float4 c = float4(ndc, d, 1.0);
        const float3 pl = Xf(c, mLast);
        float2 last = ndc, own = ndc, o = mv;
        bool ok = pl.z > 1e-6 && abs(mv.x) < 1e30 && abs(mv.y) < 1e30;
        if (ok) {
            last = pl.xy / pl.z;
            const float3 po = Xf(float4(pl.xy, d, pl.z), mOwn);
            ok = po.z > 1e-6;
            if (ok) own = po.xy / po.z;
        }
        bool player = false, tried = false, found = false, item = false;
        if (ok) {
            o = mv + last - own;  // the plain rule: what rests in the world
            if ((info.z & 8) == 0 && d > 0.0 && itn.x > 0) {  // a held item, carried back by its own step (above)
                const float2 at = ndc - mv;
                // ... only where it explains `at` at least twice as well as resting does - in the world, or on the player's base (an item
                // held still while walking: the rules below are exact for it). Else a far point of the world, a step of the item off,
                // was taken while walking: its vector off by that step (tools/axeghosttest, the world up to 1.1 px)
                float eRest = length((at - last) * px);
                if ((info.z & 2) != 0) {
                    const float3 pb0 = Xf(c, mBase);
                    if (pb0.z > 1e-6) eRest = min(eRest, length((at - pb0.xy / pb0.z) * px));
                }
                float bestE = min(0.5, 0.5 * eRest);  // render pixels
                [loop] for (uint i = 0; i < min(itn.x, 4u); ++i) {
                    const float3 a = float3(dot(c, it[i * 6]), dot(c, it[i * 6 + 1]), dot(c, it[i * 6 + 2]));
                    if (a.z <= 1e-6) continue;
                    const float2 e = abs(a.xy / a.z - at) * px;
                    if (max(e.x, e.y) >= bestE) continue;
                    const float3 q = float3(dot(c, it[i * 6 + 3]), dot(c, it[i * 6 + 4]), dot(c, it[i * 6 + 5]));
                    if (q.z <= 1e-6) continue;
                    bestE = max(e.x, e.y);
                    o = ndc - q.xy / q.z;
                    item = true;
                }
            }
            if ((info.z & 8) == 0 && !item) {
                const float2 at = ndc - mv;
                float w = pl.z;  // the surface's distance then, from the last build's camera (x 1 / its distance now)
                float rest = length((at - last) * px);
                const bool nearBy = d >= par.z;
                if (d > 0.0 && (info.z & 2) != 0) {
                    const float3 pb = Xf(c, mBase);
                    if (pb.z > 1e-6) {
                        const float lb = length((at - pb.xy / pb.z) * px);
                        if (nearBy ? max(rest, lb) > 0.75 && !(rest < 0.5 * lb) : rest > 0.75 && lb < 0.5 * rest) {
                            player = true;
                            w = pb.z;
                            rest = lb;
                        }
                    }
                }
                float3 q = Xf(float4(at * w, d, w), mOwn);
                if (q.z > 1e-6) {
                    float2 s = q.xy / q.z;
                    if (nearBy && rest > 0.5 && (info.z & 4) != 0) {
                        tried = true;
                        const float span = 0.2 * d / par.w;
                        float2 g = s;
                        [unroll] for (int k = 0; k < 4; ++k) {
                            const int2 t = int2(float2(g.x * 0.5 + 0.5, 0.5 - g.y * 0.5) * float2(sz));
                            if (t.x < 0 || t.y < 0 || t.x >= int(sz.x) || t.y >= int(sz.y)) break;
                            const float dp = g_prev[t];
                            if (dp <= 0.0) break;
                            const float3 b = Xf(float4(g, dp, 1.0), mBack);  // the point seen there, in the last build's camera
                            if (b.z <= 1e-6) break;
                            const float wb = b.z * (d / dp);
                            if (abs(wb - w) > span) break;
                            const float2 e = abs(b.xy / b.z - at) * px;
                            q = Xf(float4(at * wb, d, wb), mOwn);
                            if (q.z <= 1e-6) break;
                            g = q.xy / q.z;
                            if (max(e.x, e.y) < 0.75) { s = g; found = true; break; }
                        }
                    }
                    o = ndc - s;
                }
            }
        }
        g_out[id.xy] = (info.z & 1) != 0 && ok ? o : mv;
        if (check) {
            if (!ok) Add(5, 1);
            else if (d <= 0.0) Add(4, 1);
            else {
                const float2 tol = 2.0 / float2(sz);  // one pixel
                const float2 camOwn = ndc - own, camLast = ndc - last;
                Add(0, 1);
                if (Near(mv, camLast, tol)) Add(1, 1);
                if (Near(mv, camOwn, tol)) Add(2, 1);
                if (Near(mv, float2(0.0, 0.0), tol)) Add(3, 1);
                if (Near(mv, -camOwn, tol)) Add(6, 1);
                if (Near(mv, float2(camOwn.x, -camOwn.y), tol)) Add(7, 1);
                Add(8, Fix(mv.x)); Add(9, Fix(mv.y));
                Add(10, Fix(camOwn.x)); Add(11, Fix(camOwn.y));
                Add(12, Fix(camLast.x)); Add(13, Fix(camLast.y));
                if (Near(mv, -camLast, tol)) Add(14, 1);
                if (player && d >= par.z) {  // what the plain rule would have done to them (1/4 pixels)
                    const float far = min(length((o - (mv + last - own)) * px), 500.0);
                    Add(16, 1);
                    Add(17, (uint)(far * 4.0));
                    if (far > 2.0) Add(18, 1);
                }
                if (tried) Add(19, 1);
                if (found) Add(20, 1);
                if (item) {  // a held item's pixels, and how far the first rule had them
                    const float far = min(length((o - (mv + last - own)) * px), 500.0);
                    Add(21, 1);
                    Add(22, (uint)(far * 4.0));
                    if (far > 2.0) Add(23, 1);
                }
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (check && gi < 32 && gs[gi] != 0) { uint o2; g_stats.InterlockedAdd((info.w - 1) * 128 + gi * 4, gs[gi], o2); }
}
)";
}

// the shader's 56 root values
struct Consts {
    float mLast[12], mBase[12], mOwn[12], mBack[12];
    uint32_t info[4];
    float par[4];
};
static_assert(sizeof(Consts) == 56 * 4, "the constants are the shader's");
inline void Columns(const float m[16], float out[12]) {  // x, y, w of a row-vector matrix as columns (dot products in the shader)
    for (int r = 0; r < 4; ++r) { out[r] = m[r * 4]; out[4 + r] = m[r * 4 + 1]; out[8 + r] = m[r * 4 + 3]; }
}
// a kick's part of them: the eye's projection, its camera now, the last build's camera, the eye's own last camera (camera->world); the
// eye relative to the player's base (cam = E * base) and the base at the own camera's moment - null: not known (the plain rule);
// jitter = the RenderView's jitter translation (NDC): the pixel's sample is its middle minus that
inline bool Fill(Consts* k, const Mat4& P, const Mat4& cur, const Mat4& last, const Mat4& own, const Mat4* E, const Mat4* basePrev, const float jitter[2]) {
    float m[16], w[16];
    if (!warp::ClipToClip(P, cur, last, m)) return false;
    Columns(m, k->mLast);
    if (!warp::ClipToClip(P, last, own, m)) return false;
    Columns(m, k->mOwn);
    if (!warp::ClipToClip(P, own, last, m)) return false;
    Columns(m, k->mBack);
    std::memset(k->mBase, 0, sizeof(k->mBase));
    if (E && basePrev) {
        warp::EyeRec r;
        r.P = P;
        r.cam = cur;
        r.E = *E;
        if (!warp::CaptureMatrices(r, last, *basePrev, w, m)) return false;
        Columns(m, k->mBase);
    }
    k->par[0] = -jitter[0];
    k->par[1] = -jitter[1];
    k->par[2] = warp::DepthOf(P, 2.2f);
    k->par[3] = P.m[3][2];
    return true;
}
constexpr uint32_t kApply = 1, kBase = 2, kPrev = 4, kPlain = 8;

// the shader's cbuffer I (b1): the held items (above)
struct Items {
    float it[24][4];
    uint32_t n[4];
};
static_assert(sizeof(Items) == 400, "the shader's cbuffer I");
constexpr int kMaxItems = 4;
// one held item for an eye's evaluate: its root as drawn now and as drawn for the game's previous pose (world, row vectors: the item's
// points move by rootNow^-1 x rootThen); P the eye's projection, cur its camera now, last the last build's camera, own this eye's own
// last camera (camera->world). False: full, or a matrix not invertible
inline bool AddItem(Items* items, const Mat4& P, const Mat4& cur, const Mat4& last, const Mat4& own, const Mat4& rootNow, const Mat4& rootThen) {
    const uint32_t i = items->n[0];
    if (i >= (uint32_t)kMaxItems) return false;
    warp::D4 invP, invRoot;
    if (!warp::InvD(warp::ToD(P), &invP) || !warp::InvD(warp::ToD(rootNow), &invRoot)) return false;
    const warp::D4 back = warp::MulD(warp::MulD(warp::MulD(invP, warp::ToD(cur)), invRoot), warp::ToD(rootThen));  // clip now -> world then
    const warp::D4 toLast = warp::MulD(warp::MulD(back, warp::RigidInvD(warp::ToD(last))), warp::ToD(P));
    const warp::D4 toOwn = warp::MulD(warp::MulD(back, warp::RigidInvD(warp::ToD(own))), warp::ToD(P));
    float a[16], b[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) { a[r * 4 + c] = (float)toLast.m[r][c]; b[r * 4 + c] = (float)toOwn.m[r][c]; }
    Columns(a, &items->it[i * 6][0]);
    Columns(b, &items->it[i * 6 + 3][0]);
    items->n[0] = i + 1;
    return true;
}
inline void SetInfo(Consts* k, uint32_t w, uint32_t h, uint32_t dw, uint32_t dh, uint32_t flags, uint32_t slotPlus1) {
    k->info[0] = w | h << 16;
    k->info[1] = dw | dh << 16;
    k->info[2] = flags;
    k->info[3] = slotPlus1;
    if (flags & kPlain) k->par[0] = k->par[1] = 0.f;  // (the first rule at the pixel's middle, as it always was)
}

}  // namespace gowvr::stereo::mvfix
