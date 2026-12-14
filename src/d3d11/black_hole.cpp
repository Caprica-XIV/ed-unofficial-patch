#include "black_hole.h"
#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <string>
#include "binding_shadow.h"
#include "black_hole_params.h"
#include "flat_star_glow_math.h"
#include "shader_swap.h"
#include "../common/config.h"
#include "../common/hotkey.h"
#include "../common/log.h"
namespace edvr { namespace {
template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;

// The marker. Issued right after the game's main starfield draw (VS
// C0B1ABC2A17BF31B, thousands of instances), so that draw's VS b0 (cb0[0]
// scale, cb0[1] offset of the star positions) and b1 (the global constants)
// are still bound, and the depth state is the stars'. The game bends a star
// at normalize(position * cb0[0] + cb0[1]) around the lens cb1[74].xyz (same
// cb0) in lens space, rotates it by the rows cb1[64..66], places it at 10x
// that, offsets its billboard corners along cb1[277] (right) and cb1[278]
// (up), and projects with rows cb1[270..273]. cb1[77].x is the hole's angular
// radius, journal Radius / distance (0.1935 at 67.2 km for 13 171 m).
//
// Flights 2026-12-09: -normalize(cb1[74]) without the rotation sat 27.0
// degrees from the HUD target in two eye dumps (00:07); the star layer's cb0
// is the identity (00:16), and its shader applies cb1[64..66] after the bend.
// 00:24: with it, +normalize(R * L) lands within 3 pixels of the HUD target's
// centre in the right eye's dump (-R * L is behind the pilot). One instance a
// slot: 0 (cb1[74], radius cb1[77].x) magenta, 1 (cb1[75], 78.x) cyan.
//
// Mode shadow (BH_MARKER not defined): the shadow of a Schwarzschild hole as a
// static observer at distance D sees it, sin(a) = (3*sqrt(3)/2) * (rs/D) *
// sqrt(1 - rs/D), with rs/D = cb1[77].x, drawn opaque black, plus a thin warm
// photon ring just outside its edge and a faint halo, added to the sky, and
// an accretion disk traced per pixel along the bent light ray (BH_DISK). The
// quad lies in the plane tangent to the hole's direction, so each pixel knows
// its exact angle from the centre (uv = tangent-plane coordinates).
// Mode marker (BH_MARKER defined): the validated test disc of radius rs/D.
const char kHoleHlsl[] = R"HLSL(
cbuffer CB0 : register(b0) { float4 cb0[2]; };
cbuffer CB1 : register(b1) { float4 cb1[280]; };
// The game's projection rows and camera basis sit one register lower since
// game build 337337 (2026-12-09 update): BH_HI is -1 there, 0 before.
#ifndef BH_HI
#define BH_HI 0
#endif
#ifndef BH_RING
#define BH_RING 1.0
#endif
#ifndef BH_HALO
#define BH_HALO 0.05
#endif
// Accretion disk, in units of rs. 0 turns it off.
#ifndef BH_DISK
#define BH_DISK 0.8
#endif
#ifndef BH_DISK_IN
#define BH_DISK_IN 3.0
#endif
#ifndef BH_DISK_OUT
#define BH_DISK_OUT 10.0
#endif
#ifndef BH_DISK_OPACITY
#define BH_DISK_OPACITY 0.95
#endif
// The disk's axis in the star layer's sky-fixed space (it stays put in the world).
#ifndef BH_DISK_NORMAL
#define BH_DISK_NORMAL float3(0.25, 1.0, 0.35)
#endif
#ifndef BH_DISK_STEP
#define BH_DISK_STEP 0.02
#endif
#ifndef BH_DISK_STEPS
#define BH_DISK_STEPS 320
#endif
// The sky behind, seen through the hole's bending: the eye's own picture,
// copied just before this draw, read where each ray really comes from.
// 0 leaves the game's sky alone; between 0 and 1 mixes the two.
#ifndef BH_SKY
#define BH_SKY 1.0
#endif
// Bending (radians) under which the sky is left as the game drew it; it also
// sets how far from the hole the draw reaches (bending ~ 2 rs/D / angle).
#ifndef BH_SKY_PIXEL
#define BH_SKY_PIXEL 4e-4
#endif
// The ray's step once it is far past the disk, where it is all but straight.
#ifndef BH_SKY_STEP
#define BH_SKY_STEP 0.05
#endif
// Impact parameter (rs) past which the bending is the weak-field formula.
// Diagnostic: 1 tints what the bent sky reads from the sky cache, green where
// an eye saw that sky, magenta where a mip filled a hole; and paints red a
// bent pixel left with the game's own unbent pixel for want of any sky.
#ifndef BH_CACHE_TINT
#define BH_CACHE_TINT 0
#endif
// Diagnostic: seconds; 0 off. See ps_main.
#ifndef BH_COPY_VIEW
#define BH_COPY_VIEW 0
#endif
#ifndef BH_COPY_SHIFT
#define BH_COPY_SHIFT 400
#endif
#ifndef BH_COPY_FAR
#define BH_COPY_FAR 1.0e12
#endif
#ifndef BH_WEAK_B
#define BH_WEAK_B 40.0
#endif
// The hole's own disk, from the game's journal or a test preset (b3, bound by
// the draw): x gain, y inner and z outer radius (rs), w colour scale; look.x
// the halo, look.y the inner edge's temperature (K; 0: the warm palette),
// look.z the time (s), look.w 1 when set. Unset (all zero), the macros above apply.
// bhJet: x the polar jets' brightness, y the corona's (already eased for supercruise).
// bhDonor: x the feeding star's surface temperature (K; 0: none), y how much
// of the outer disk takes its colour (experimental.black_hole_donor_tint), z
// the game's radius of the hole (m, the journal's: theta = z / D; 0: unknown).
// bhAxis: xyz the disk's axis, one of its own for each hole (sky-fixed star
// layer space; zero: BH_DISK_NORMAL), w the gas's pace (the clock's scale,
// from the mass; 0: 1).
cbuffer BHP : register(b3) { float4 bhDisk; float4 bhLook; float4 bhJet; float4 bhDonor; float4 bhAxis; };
#ifndef BH_JET
#define BH_JET 0.5
#endif
#ifndef BH_CORONA
#define BH_CORONA 0.3
#endif
// The jets' fall-off length (rs); drawn out to three of it.
#ifndef BH_JET_LEN
#define BH_JET_LEN 22.0
#endif
#define BH_LIVE (bhLook.w > 0.5)
#define JET_GAIN (BH_LIVE ? bhJet.x : BH_JET)
#define CORONA_GAIN (BH_LIVE ? bhJet.y : BH_CORONA)
#define DISK_GAIN (BH_LIVE ? bhDisk.x : BH_DISK)
#define DISK_IN (BH_LIVE ? bhDisk.y : BH_DISK_IN)
#define DISK_OUT (BH_LIVE ? bhDisk.z : BH_DISK_OUT)
#define DISK_HUE (BH_LIVE ? bhDisk.w : 1.0)
#define HALO_GAIN (BH_LIVE ? bhLook.x : BH_HALO)
// The gas's clock (s): the time scaled to the hole's mass (a heavier hole turns slower).
#define BH_CLOCK (bhLook.z * (BH_LIVE && bhAxis.w > 0.0 ? bhAxis.w : 1.0))
#ifdef BH_DEPTH
// The companion star's copy of the eye's linear depth (metres; the sky is far
// past the star). Bound when the draw follows the star's passes.
Texture2D<float> sceneDepth : register(t0);
#ifndef BH_SCENE_NEAR
#define BH_SCENE_NEAR 1.0e7
#endif
#endif
#ifdef BH_OCCLUDE
static const bool kNeedSky = false;   // the re-cover never redraws the sky
#else
static const bool kNeedSky = BH_SKY > 0;
#endif
Texture2D<float3> skyCopy : register(t1);
// The whole sky: the game's sky layers and the star's passes drawn again
// with nothing nearer in front (black_hole.cpp drawWhole). A bent ray's light
// comes from far away, never from behind our ship or the cockpit, so where it
// is bound the bent sky and the sky cache read it instead of the eye's picture,
// with no mask for what is near. Unbound, it has no size.
Texture2D<float3> wholeSky : register(t8);
bool haveWhole() {
    uint w, h;
    wholeSky.GetDimensions(w, h);
    return w > 0;
}
SamplerState skySampler : register(s0);
// The eye's own depth buffer, copied just before the draw (reversed: the sky
// is 0, a thing at distance d is about near / d). Past BH_EYE_NEAR_Z something
// near is there: the cockpit, a ship, a station. Unbound, it reads 0: the sky.
Texture2D<float> eyeDepth : register(t6);
#ifndef BH_EYE_NEAR_Z
#define BH_EYE_NEAR_Z 1e-6
#endif
// Its stencil, and the star's surface pass's stencil test (bhJet.z: reference,
// read mask << 8, function << 16; bhJet.w 1 when it tests): the game masks the
// star out where the cockpit will be drawn, before the cockpit is in the
// eye's picture or depth. Where that test fails the copy shows no sky.
Texture2D<uint2> eyeStencil : register(t7);
bool starCutAt(int2 q) {
    if (bhJet.w < 0.5) return false;
    uint pk = uint(bhJet.z);
    uint mask = (pk >> 8) & 0xFFu, fn = (pk >> 16) & 0xFFu;
    uint r = pk & mask, s = eyeStencil.Load(int3(q, 0)).g & mask;
    bool passes = fn == 1u ? false : fn == 2u ? r < s : fn == 3u ? r == s : fn == 4u ? r <= s :
                fn == 5u ? r > s : fn == 6u ? r != s : fn == 7u ? r >= s : true;
    return !passes;
}
// Something near hides the sky at this pixel of the eye's picture.
bool nearAt(int2 q) {
    bool n = eyeDepth.Load(int3(q, 0)) > BH_EYE_NEAR_Z || starCutAt(q);
#ifdef BH_DEPTH
    n = n || sceneDepth.Load(int3(q, 0)) < BH_SCENE_NEAR;
#endif
    return n;
}
struct V {
    float4 pos : SV_Position;
    float3 ray : TEXCOORD0;                  // this pixel's direction (not normalized), projection space
    nointerpolation float slot : TEXCOORD1;
    nointerpolation float edge : TEXCOORD2;
    nointerpolation float outer : TEXCOORD3;
    nointerpolation float theta : TEXCOORD4;
    nointerpolation float3 d : TEXCOORD5;    // to the hole, projection space
    nointerpolation float3 eu : TEXCOORD6;   // the quad's axes
    nointerpolation float3 ev : TEXCOORD7;
    nointerpolation float3 n : TEXCOORD8;    // disk axis
    nointerpolation float3 b1 : TEXCOORD9;   // a fixed direction in the disk plane
    nointerpolation float3 mx : TEXCOORD10;  // the eye's projection: clip x, y, w of a direction
    nointerpolation float3 my : TEXCOORD11;
    nointerpolation float3 mw : TEXCOORD12;
    nointerpolation float skyOk : TEXCOORD13;   // 0 when no copy of the eye's picture is bound (the draw starts at vertex 4)
    nointerpolation float3 l0 : TEXCOORD14;  // projection space back to the sky-fixed lens space (the sky cache's)
    nointerpolation float3 l1 : TEXCOORD15;
    nointerpolation float3 l2 : TEXCOORD16;
};
// The sky cache: the unbent sky by direction in the sky-fixed lens space, alpha
// 1 where some eye has seen it (black_hole.cpp fills it before each draw, ps_cache).
TextureCube<float4> skyCache : register(t4);
float3 lensToView(float3 x) {
    // The star layer bends its stars in lens space, then rotates them into
    // the projection's space by the rows cb1[64..66] before the x10.
    return float3(dot(cb1[64].xyz, x), dot(cb1[65].xyz, x), dot(cb1[66].xyz, x));
}
V vs_main(uint id : SV_VertexID, uint inst : SV_InstanceID) {
    V o;
    float2 c = float2((id & 1) ? 1.0 : -1.0, (id & 2) ? 1.0 : -1.0);
    float theta = inst == 0 ? cb1[77].x : cb1[78].x;   // rs / D
    float3 L = (inst == 0 ? cb1[74].xyz : cb1[75].xyz) * cb0[0].xyz + cb0[1].xyz;
    bool active = theta > 1e-6 && dot(L, L) > 1e-12;
    float3 d = normalize(lensToView(normalize(L)));
    float3 r0 = float3(cb1[270 + BH_HI].x, cb1[271 + BH_HI].x, cb1[272 + BH_HI].x);
    float3 r1 = float3(cb1[270 + BH_HI].y, cb1[271 + BH_HI].y, cb1[272 + BH_HI].y);
    float3 r2 = float3(cb1[270 + BH_HI].w, cb1[271 + BH_HI].w, cb1[272 + BH_HI].w);
#ifdef BH_MARKER
    float edge = clamp(theta, 0.0005, 1.2);
    float outer = edge;
#else
    float s = 2.5980762 * theta * sqrt(saturate(1.0 - theta));
    float edge = theta >= 1.0 ? 1.5 : asin(min(s, 0.9999));
    float reach = edge * 4.0;                          // the halo fades to zero before this
    if (DISK_GAIN > 0 || CORONA_GAIN > 0) reach = max(reach, atan(1.4 * DISK_OUT * theta) + 0.15);
    if (JET_GAIN > 0) reach = max(reach, atan(3.0 * BH_JET_LEN * theta) + 0.05);
    if (BH_SKY > 0) reach = max(reach, 2.0 * theta / BH_SKY_PIXEL);   // where the sky still moves
    // Past ~70 degrees the quad would cut what it draws: cover the whole eye.
    bool full = reach > 1.2;
#ifdef BH_FULL
    full = true;            // the flare layer's pass: the whole eye, hole or not
#endif
    float outer = full ? 3.2 : reach;
#endif
    float3 u = normalize(cb1[277 + BH_HI].xyz - d * dot(d, cb1[277 + BH_HI].xyz));
    float3 w = cb1[278 + BH_HI].xyz - d * dot(d, cb1[278 + BH_HI].xyz);
    float3 v = normalize(w - u * dot(u, w));
#ifdef BH_MARKER
    float t = tan(outer);
    float3 ray = d + (u * c.x + v * c.y) * t;
    float3 p = 10.0 * ray;
    o.pos = active ? p.x * cb1[270 + BH_HI] + p.y * cb1[271 + BH_HI] + p.z * cb1[272 + BH_HI] + cb1[273 + BH_HI] : float4(0, 0, 0, 1);
#else
    float3 ray, p;
    if (full) {
        // The eye's projection without its depth row: (clip x, y, w) = M p, and
        // a screen point (x, y) looks along M^-1 (x, y, 1), linear across the
        // screen, so the corners' directions interpolate exactly.
        float3 m0 = cross(r1, r2), m1 = cross(r2, r0), m2 = cross(r0, r1);
        ray = (c.x * m0 + c.y * m1 + m2) / dot(r0, m0);
        // The stars' depth for a straight-ahead direction (their z is constant, w ~ 10).
#ifdef BH_FULL
        o.pos = float4(c.x, c.y, cb1[273 + BH_HI].z / 10.0, 1.0);
#else
        o.pos = active ? float4(c.x, c.y, cb1[273 + BH_HI].z / 10.0, 1.0) : float4(0, 0, 0, 1);
#endif
    } else {
        float t = tan(outer);
        ray = d + (u * c.x + v * c.y) * t;
        p = 10.0 * ray;
        o.pos = active ? p.x * cb1[270 + BH_HI] + p.y * cb1[271 + BH_HI] + p.z * cb1[272 + BH_HI] + cb1[273 + BH_HI] : float4(0, 0, 0, 1);
    }
#endif
    o.ray = ray;
    o.slot = inst;
    o.edge = edge;
    o.outer = outer;
    o.theta = theta;
    o.d = d;
    o.eu = u;
    o.ev = v;
    float3 nl = (BH_LIVE && dot(bhAxis.xyz, bhAxis.xyz) > 0.25) ? normalize(bhAxis.xyz) : normalize(BH_DISK_NORMAL);
    float3 bl = normalize(cross(nl, abs(nl.x) < 0.9 ? float3(1, 0, 0) : float3(0, 0, 1)));
    o.n = normalize(lensToView(nl));
    o.b1 = normalize(lensToView(bl));
    o.mx = r0;
    o.my = r1;
    o.mw = r2;
    o.skyOk = (id & 4) ? 0.0 : 1.0;
    // lensToView's rows are a rotation: its transpose takes a direction back.
    o.l0 = cb1[64].xyz;
    o.l1 = cb1[65].xyz;
    o.l2 = cb1[66].xyz;
    return o;
}
// A blackbody's colour, brightest channel 1, linear (Helland's fit to the
// Planckian locus, which holds to 40000 K: past it the colour hardly moves).
float3 blackbody(float T) {
    float t = clamp(T, 1000.0, 40000.0) / 100.0;
    float r = t <= 66.0 ? 1.0 : 1.2929362 * pow(max(t - 60.0, 1.0), -0.1332048);
    float g = t <= 66.0 ? 0.3900816 * log(t) - 0.6318414 : 1.1298909 * pow(max(t - 60.0, 1.0), -0.0755148);
    float b = t >= 66.0 ? 1.0 : (t <= 19.0 ? 0.0 : 0.5432068 * log(t - 10.0) - 1.1962541);
    return pow(saturate(float3(r, g, b)), 2.2);
}
// The gas's pattern at (r, az), turning at the Kepler rate: the inner edge of
)HLSL"
R"HLSL(// a non-spinning hole's disk (3 rs) once every 4 s, a spinning one's closer
// edge faster. Two copies, restarted in turn and crossfaded, so the shear
// never winds the pattern up past a few turns.
float diskPattern(float lr, float az, float r, float time) {
    float w = 1.5707963 * pow(abs(3.0 / r), 1.5);            // rad/s
    float cyc = frac(time / 12.0);
    float a0 = az - w * cyc * 12.0, a1 = az - w * frac(cyc + 0.5) * 12.0 + 1.7;
    float p0 = 0.10 * sin(38.0 * lr + 2.0 * a0) + 0.08 * sin(97.0 * lr - 3.0 * a0);
    float p1 = 0.10 * sin(38.0 * lr + 2.0 * a1) + 0.08 * sin(97.0 * lr - 3.0 * a1);
    float w0 = 1.0 - abs(2.0 * cyc - 1.0);              // copy 0 restarts at cyc 0, copy 1 at 0.5: each unseen then
    return 0.82 + p0 * w0 + p1 * (1.0 - w0);
}
float3 diskColour(float t) {
    // A rough blackbody: deep orange when cool, white, then blue-white when hot.
    float3 c = lerp(float3(1.0, 0.28, 0.06), float3(1.0, 0.86, 0.66), saturate(t * 1.1 - 0.45));
    return lerp(c, float3(0.78, 0.86, 1.0), saturate(t * 1.6 - 1.5));
}
// Follows the ray of this pixel back from the eye around a Schwarzschild hole
// (rs = 1, orbit equation u'' = -u + 1.5 u^2 with u = 1/r), adds what it meets
// each time it crosses the disk plane, front to back, and gives the direction
// it leaves in (esc, escaped = 1), or escaped = 0 when it falls in.
void traceRay(V i, float3 dir, float psi, inout float3 col, inout float trans, out float3 esc, out float escaped) {
    esc = dir;
    escaped = 0.0;
    float th = i.theta;
    float cpsi = dot(dir, i.d);
    float3 across = dir - i.d * cpsi;
    float lq = length(across);
    if (th >= 0.9 || lq < 1e-6) return;
    float b = lq / (th * sqrt(1.0 - th));               // impact parameter, rs
    if (b > BH_WEAK_B && b > 2.0 * DISK_OUT) {
        // Far from the hole: no disk in reach, and the weak-field bending
        // (2 rs/b + 15 pi rs^2 / 16 b^2, the share past the eye for an eye at D).
        if (!kNeedSky) return;
        float bend = 0.5 * (1.0 + cpsi) * (2.0 / b + 2.9452431 / (b * b));
        float3 toward = (i.d - dir * cpsi) / lq;        // across, towards the hole
        esc = dir * cos(bend) + toward * sin(bend);
        escaped = 1.0;
        return;
    }
    float3 e1 = -i.d;                                   // hole to eye
    float3 e2 = across / lq;                            // across, in the ray's plane
    float n1 = dot(e1, i.n), n2 = dot(e2, i.n);
    float3 b2 = cross(i.n, i.b1);
    float u = th;
    float du = th * sqrt(1.0 - th) * cpsi / lq;         // cot of the static observer's angle psi
    float ph = 0.0, gPrev = n1;
    float rimFade = 1.0 - smoothstep(i.outer * 0.85, i.outer, psi);
    const float farU = 1.0 / (1.5 * DISK_OUT);
    // The corona: hot, thin gas in a thick layer over the disk, glowing as
    // the ray crosses it (summed along the path, so the bending shapes it too).
    float sp = 0.0, cp = 1.0;                           // sin, cos of ph
    float3 coronaHue = bhLook.y > 0.0 ? blackbody(bhLook.y * 0.85) : diskColour(1.1 * DISK_HUE);
    float cg = CORONA_GAIN * rimFade;
    // Sampled one step in five (each sample standing for five), on the same
    // steps for every pixel: the GPU runs pixels in groups, and a group pays
    // for any step one of its pixels takes.
    const uint cph = 0u;
    [loop] for (int k = 0; k < BH_DISK_STEPS; k++) {
        // Fine steps near the photon sphere, where the bending is all; longer
        // ones out in the disk, where the light runs nearly straight.
        float h = (kNeedSky && u < farU) ? BH_SKY_STEP : BH_DISK_STEP;
        if (cg > 0.0 && u > farU && (uint(k) + cph) % 5u == 0u) {
            float r = 1.0 / u;
            float z = r * gPrev;                                 // over the disk plane
            float rho2 = max(r * r - z * z, 0.0);
            float H = 0.3 * sqrt(rho2) + 0.3;
            float zz = z * z / (H * H);
            if (zz < 9.0) {
                float rho = sqrt(rho2);                          // off the axis
                float x = DISK_IN / max(rho, DISK_IN);
                float dens = exp(-0.5 * zz) * smoothstep(DISK_IN * 0.6, DISK_IN * 1.2, rho)
                           * smoothstep(DISK_OUT * 1.3, DISK_OUT * 0.5, rho) * x * sqrt(x);
                // Two spiral arms turning slowly with the gas.
                float3 pd = cp * e1 + sp * e2;
                float px_ = dot(pd, i.b1), py_ = dot(pd, b2);
                float q = max(px_ * px_ + py_ * py_, 1e-6);
                float sk, ck;
                sincos(0.45 * rho - 0.8 * BH_CLOCK, sk, ck);
                float arms = 0.7 + 0.3 * (((px_ * px_ - py_ * py_) * ck + 2.0 * px_ * py_ * sk) / q);
                float ds = 5.0 * h * sqrt(du * du + u * u) / (u * u);   // path length, rs
                float em = cg * dens * arms * (1.0 - u) * ds;
                col += trans * coronaHue * (0.15 * em);
                trans *= saturate(1.0 - 0.04 * em);
            }
        }
        float dh = du + 0.5 * h * (-u + 1.5 * u * u);
        float un = u + h * dh;
        float dun = dh + 0.5 * h * (-un + 1.5 * un * un);
        float phn = ph + h;
        float sn, cs;
        sincos(phn, sn, cs);
        float gN = cs * n1 + sn * n2;
        if (DISK_GAIN > 0 && gPrev * gN <= 0.0 && gPrev != gN) {
            float f = gPrev / (gPrev - gN);
            float uh = lerp(u, un, f);
            float r = uh > 0.0 ? 1.0 / uh : 1e9;
            if (r > DISK_IN && r < DISK_OUT) {
                float sh, ch;
                sincos(ph + f * h, sh, ch);
                float3 er = ch * e1 + sh * e2;
                float3 ep = -sh * e1 + ch * e2;
                float duh = lerp(du, dun, f);
                float3 kv = normalize(duh * er - uh * ep);     // the light's way, disk to eye
                float3 vh = normalize(cross(i.n, er));        // the gas's orbit
                float beta = min(sqrt(0.5 / (r - 1.0)), 0.99);
                float gam = rsqrt(1.0 - beta * beta);
                float g = sqrt((1.0 - uh) / (1.0 - th)) / (gam * (1.0 - beta * dot(vh, kv)));
                float x = r / DISK_IN;
                float F = max((1.0 - rsqrt(x)) / (x * x * x), 0.0) / 0.0567;   // thin-disk flux, peak 1
                float lr = log(r);
                float az = atan2(dot(er, b2), dot(er, i.b1));
                float tex = diskPattern(lr, az, r, BH_CLOCK);
                // A hot spot riding the orbit just outside the inner edge, as the flares seen at Sagittarius A*.
                float rh = DISK_IN * 1.4;
                float dA = az - 1.5707963 * pow(abs(3.0 / rh), 1.5) * BH_CLOCK;
                dA = dA - 6.2831853 * floor(dA / 6.2831853 + 0.5);
                tex *= 1.0 + 1.5 * exp(-dA * dA / 0.12) * exp(-((r - rh) * (r - rh)) / (0.09 * rh * rh));
                float fade = smoothstep(DISK_OUT, DISK_OUT * 0.6, r) * smoothstep(DISK_IN, DISK_IN * 1.06, r);
                float al = BH_DISK_OPACITY * fade * rimFade;
                float g2 = g * g;
                // Colour: the gas's temperature (T ~ F^1/4) seen through the shift g, as a blackbody.
                float3 hueC = bhLook.y > 0.0 ? blackbody(bhLook.y * sqrt(sqrt(F)) * g) : diskColour(sqrt(sqrt(F)) * g * DISK_HUE);
                // The outer disk, lit by the feeding star and made of its gas, takes
                // that star's colour (shifted alike), and sends some of its light back.
                float wd = (BH_LIVE && bhDonor.x > 0.0) ? bhDonor.y * smoothstep(DISK_IN * 1.5, DISK_OUT * 0.75, r) : 0.0;
                hueC = lerp(hueC, blackbody(bhDonor.x * g), wd);
                float Fd = max(F, 0.12 * wd);
                col += trans * al * hueC * (DISK_GAIN * Fd * g2 * g2 * tex);
                trans *= 1.0 - al;
                if (trans < 0.01) break;
            }
        }
        if (un <= 0.0) {
            // Gone: where u reaches 0 the ray runs out along e_r, the light's direction at infinity.
            float f = u / (u - un);
            float si, ci;
            sincos(ph + f * h, si, ci);
            esc = ci * e1 + si * e2;
            escaped = 1.0;
            break;
        }
        u = un; du = dun; ph = phn; gPrev = gN; sp = sn; cp = cs;
        if (u >= 1.0) break;                                            // fell in
        if (!kNeedSky && du < 0.0 && u * DISK_OUT < 1.0) break;      // outbound past the disk
    }
}
// The polar jets: two glowing tubes along the disk's axis, widening as they
// go, summed along this pixel's straight line (their bending is left out:
// they reach far past where it shows). The gas runs out at 0.8 c, so the jet
// coming at the eye is beamed bright and blue, the one going away dim and red
// (Doppler factor squared). Knots run outward. `behind` is 1 when the jet lies
// past the hole along the ray, for the shadow and the disk to hide it.
float3 jetLight(V i, float3 dir, float ang, out float behind) {
    behind = 0.0;
    float J = JET_GAIN;
    if (J <= 0.0) return float3(0.0, 0.0, 0.0);
    float D = 1.0 / max(i.theta, 1e-7);                 // eye to hole, rs
    float3 w0 = -i.d * D;                               // the eye, the hole at the origin
    float b = dot(dir, i.n);
    float den = max(1.0 - b * b, 1e-3);
    float dd = dot(dir, w0), e = dot(i.n, w0);
    float t = (b * e - dd) / den;                       // along the ray, to the closest point
    float s = (e - b * dd) / den;                       // along the axis
    if (t <= 0.0) return float3(0.0, 0.0, 0.0);
    float z = abs(s);
    float wd = 0.35 + 0.07 * z;
    float3 q = w0 + dir * t - i.n * s;
    // Brightest at the base, fading smoothly outward: no edge where it stops.
    float zb = z / 6.0;
    float prof = smoothstep(1.0, 2.5, z) / ((1.0 + zb) * sqrt(1.0 + zb)) * (1.0 - smoothstep(0.8 * BH_JET_LEN, 2.6 * BH_JET_LEN, z));
    float cosv = -dot(dir, i.n) * (s >= 0.0 ? 1.0 : -1.0);   // the gas's motion toward the eye
    float dop = 1.0 / (1.6666667 * (1.0 - 0.8 * cosv));   // 0.33 .. 3
    // A gentle shimmer running outward, two incommensurate waves so it never
    // reads as rings, and dying out with distance.
    float zr = z - 5.0 * BH_CLOCK;
    float knots = 1.0 + 0.12 * exp(-z / 15.0) * (sin(0.7 * zr) * sin(1.73 * zr + 1.3));
    float rim = 1.0 - smoothstep(i.outer * 0.85, i.outer, ang);
    float I = 2.2 * J * prof * knots * dop * dop * exp(-0.5 * dot(q, q) / (wd * wd)) * min(rsqrt(den), 4.0) * rim;
    behind = t > D ? 1.0 : 0.0;
    float3 c = lerp(float3(1.0, 0.55, 0.75), float3(0.62, 0.8, 1.0), saturate(dop - 0.2));
    return lerp(c, float3(0.9, 0.95, 1.0), 0.5 * saturate(dop - 1.5)) * I;
}
// What hides the sky behind (the shadow, the disk, the corona and jets over
// them): rgb the colour, a how much it hides. Kept by ps_mrt in a target of
// its own, so a later pass of something far (the star's flares) can be
// covered again by ps_recover, a copy, without tracing anything twice.
static float4 g_hide = float4(0.0, 0.0, 0.0, 0.0);
// Where this pixel's light comes from in the eye's picture (ps_mrt's third
// target, the lens map the flares are added back through): (0, 0), the cleared
// value, for a pixel the draw leaves alone, (0, 1) for one no light reaches.
static float2 g_lens = float2(0.0, 0.0);
float4 ps_main(V i) : SV_Target {
    float3 dir = normalize(i.ray);
    // Angle from the hole's centre, radians; atan2 keeps it exact when tiny.
    float ang = atan2(length(cross(dir, i.d)), dot(dir, i.d));
#ifdef BH_MARKER
    float r = ang / i.edge;
    if (r > 1.0) discard;
    float3 base = i.slot < 0.5 ? float3(1.0, 0.0, 1.0) : float3(0.0, 1.0, 1.0);
    float rim = smoothstep(0.9, 0.97, r);
    float2 q = float2(dot(dir, i.eu), dot(dir, i.ev)) / (dot(dir, i.d) * tan(i.edge));
    float mark = (r < 0.25 && (abs(q.x) < 0.02 || abs(q.y) < 0.02)) ? 1.0 : 0.0;
    return float4(lerp(base, float3(4.0, 4.0, 4.0), max(rim, mark)), 1.0);
#else
    float a = i.edge;
)HLSL"
R"HLSL(    float px = max(fwidth(ang), 1e-6);                  // one pixel, in radians
#if BH_COPY_VIEW > 0 && !defined(BH_OCCLUDE)
    // Diagnostic: in two phases out of three, nothing is bent; the draw
    // shows the copy of the eye's picture, with what tells a
    // pixel near added over it: blue the eye's depth copy, yellow the star's
    // depth copy (t0), red the star's stencil test. A dark cut-out with no
    // colour over it is one the bent sky reads as sky.
    // Three phases of BH_COPY_VIEW seconds: normal, the copy at the pixel, the
    // copy BH_COPY_SHIFT pixels lower (what lies behind the top of the
    // dashboard, which the game draws after us, shown in the sky above it).
    // Cyan: the star's depth copy holds something nearer than BH_COPY_FAR yet
    // past BH_SCENE_NEAR; magenta: the eye's depth is above zero yet under
    // BH_EYE_NEAR_Z. Both are what our test misses and could still cut the star.
    float phase = floor(frac(bhLook.z / (3.0 * BH_COPY_VIEW)) * 3.0);
    if (i.skyOk > 0.5 && BH_LIVE && phase > 0.5) {
        int2 p = int2(i.pos.xy) + (phase > 1.5 ? int2(0, BH_COPY_SHIFT) : int2(0, 0));
        float3 t = float3(0.0, 0.0, 0.0);
        float ez = eyeDepth.Load(int3(p, 0));
        if (ez > BH_EYE_NEAR_Z) t += float3(0.0, 0.0, 1.0);
        else if (ez > 0.0) t += float3(1.0, 0.0, 1.0);
        if (starCutAt(p)) t += float3(1.0, 0.0, 0.0);
#ifdef BH_DEPTH
        float sz = sceneDepth.Load(int3(p, 0));
        if (sz < BH_SCENE_NEAR) t += float3(1.0, 1.0, 0.0);
        else if (sz < BH_COPY_FAR) t += float3(0.0, 1.0, 1.0);
#endif
        // A thin line marks the shifted phase.
        if (phase > 1.5 && abs(i.pos.y - 40.0) < 3.0) t += float3(1.0, 1.0, 1.0);
        g_hide = float4(0.0, 0.0, 0.0, 0.0);
        g_lens = float2(0.0, 1.0);
        return float4(skyCopy.Load(int3(p, 0)) + 0.3 * t, 1.0);
    }
#endif
#ifdef BH_DEPTH
    // Something nearer than the hole stays in front: a ship, a station, a
    // planet, or a neutron star close by that the game draws as a body. With
    // the hole's distance known (its game radius over theta), that is the
    // test; else anything within BH_SCENE_NEAR. Capped short of the sky.
    float nearLimit = (BH_LIVE && bhDonor.z > 0.0) ? min(bhDonor.z / max(i.theta, 1e-12), 1.0e12) : BH_SCENE_NEAR;
    if (sceneDepth.Load(int3(i.pos.xy, 0)) < nearLimit) discard;
#else
    // No copy of the linear depth (the star's surface pass did not run this
    // frame, flight 2026-12-14 22:52): the eye's own depth, copied just before
    // the draw, keeps what is near in front. The game's depth test alone let
    // the hole cover all of a ship but its nearest parts in the external view.
    if (i.skyOk > 0.5 && eyeDepth.Load(int3(i.pos.xy, 0)) > BH_EYE_NEAR_Z) discard;
#endif
    float shadow = 1.0 - smoothstep(a - px, a + px, ang);
    float x = (ang - a * 1.012) / (a * 0.012 + px);     // the photon ring
    float ring = exp(-x * x);
    // Stand-in for lensed light: a soft shoulder plus a long power-law tail.
    float rr = a / max(ang, 1e-6);
    float halo = ang > a ? 0.6 * exp(-(ang - a) / (a * 0.45)) + 0.4 * rr * rr * rr : 0.0;
    float hr = min(a * 4.0, 1.5);                      // the halo's own reach, whatever covers the eye
    halo *= 1.0 - smoothstep(lerp(a, hr, 0.35), hr, ang);
    float glow = ring * BH_RING + halo * HALO_GAIN;
    float3 disk = float3(0.0, 0.0, 0.0);
    float trans = 1.0;
    float3 esc = dir;
    float escaped = 0.0;
#ifdef BH_OCCLUDE
    // Only the shadow and the disk are drawn again: nothing past their reach is traced.
    float diskReach = DISK_GAIN > 0 ? atan(1.4 * DISK_OUT * i.theta) + 0.15 : 0.0;
    if (ang > max(a + 2.0 * px, diskReach)) discard;
#endif
    if (DISK_GAIN > 0 || CORONA_GAIN > 0 || kNeedSky) traceRay(i, dir, ang, disk, trans, esc, escaped);
    // The jets: in front of everything when on the eye's side of the hole,
    // else behind the shadow and the disk.
    float jetBehind;
    float3 jet = jetLight(i, dir, ang, jetBehind);
    jet *= jetBehind > 0.5 ? trans * (1.0 - shadow) : 1.0;
    // One-level dither so a video encoder does not band the soft gradients.
    float dz = (frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
    float3 back = float3(1.0, 0.86, 0.68) * max(glow + dz * step(1e-3, glow), 0.0) * (1.0 - shadow);
#ifdef BH_OCCLUDE
    // Drawn again after a star pass that came late: only where we hide what
    // is behind (the shadow, the dense disk), and replacing it, so a second
    // time changes nothing. The bent sky is not redrawn.
    if (1.0 - trans * (1.0 - shadow) < 0.98) discard;
    return float4(disk + jet + trans * back, 1.0);
#else
    // The bent sky: read where this pixel's light comes from, in the copy of
    // the eye's picture when it shows that sky (sharpest), else in the sky
    // cache, the sky kept by direction from both eyes' recent frames (shared
    // by the eyes, so what one fills the other sees alike).
    float wsky = 0.0;
    float3 lensed = float3(0.0, 0.0, 0.0);
    g_lens = float2(0.0, 1.0);   // no light reaches here: the flares are not added
    if (BH_SKY > 0 && i.skyOk > 0.5 && escaped > 0.0 && shadow < 1.0) {
        float bend = atan2(length(cross(esc, dir)), dot(esc, dir));
        float3 c = float3(dot(esc, i.mx), dot(esc, i.my), dot(esc, i.mw));
        const bool whole = haveWhole();
        float wc = 0.0;            // the copy's share (the whole sky's, when bound)
        float2 uv = float2(0.5, 0.5);
        if (c.z > 1e-6) {
            float2 ndc = c.xy / c.z;
            uv = float2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y);
            float border = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
            wc = saturate(border / 0.04);
            g_lens = clamp(uv, 1.0 / 65535.0, 1.0);
            // Behind a ship or a canopy strut: never bend those into the sky.
            uint dw, dh;
            skyCopy.GetDimensions(dw, dh);
            if (wc > 0.0 && !whole && nearAt(int2(saturate(uv) * float2(dw - 1, dh - 1)))) wc = 0.0;
        }
        float3 fromCopy = wc <= 0.0 ? float3(0.0, 0.0, 0.0) :
                          whole ? wholeSky.SampleLevel(skySampler, saturate(uv), 0) : skyCopy.SampleLevel(skySampler, saturate(uv), 0);
        float wk = 0.0;
        float3 fromCache = float3(0.0, 0.0, 0.0);
        float filled = 0.0;
        if (wc < 1.0) {
            // Unbound, the cache reads zero and the game's own pixel is kept.
            float3 cd = i.l0 * esc.x + i.l1 * esc.y + i.l2 * esc.z;
            float4 k = skyCache.SampleLevel(skySampler, cd, 0);
            // Sky no eye has seen yet (behind the cockpit since the hole came in
            // view): filled from the seen sky around, the coarser mips first
            // holding some. Not the true sky, a smooth guess, never a hole.
            [loop] for (float lv = 1.0; k.a < 0.99 && lv < 10.5; lv += 1.0) {
                float4 m = skyCache.SampleLevel(skySampler, cd, lv);
                if (m.a > 0.05) { k = float4(k.rgb + (1.0 - k.a) * m.rgb / m.a, 1.0); filled = 1.0; }
            }
            wk = (1.0 - wc) * saturate(k.a);
            fromCache = k.rgb / max(k.a, 1e-3);
            // Multiplied only: the sky's own detail stays readable (an added green
            // drowns it once the game's exposure scales the picture up).
            if (BH_CACHE_TINT == 1) fromCache *= filled > 0.5 ? float3(1.6, 0.35, 1.6) : float3(0.35, 1.6, 0.35);
            // 2: a solid colour added, so a black read from the cache shows too.
            if (BH_CACHE_TINT == 2) fromCache = 0.5 * fromCache + (filled > 1.5 ? float3(0.5, 0.3, 0.0) : filled > 0.5 ? float3(0.5, 0.0, 0.5) : float3(0.0, 0.5, 0.0));
        }
        float wsum = wc + wk;
        if (BH_CACHE_TINT && wsum < 0.5 && bend > 2.0 * px) { lensed = float3(0.4, 0.0, 0.0); wsum = 1.0; }
        else if (wsum > 1e-4) lensed = (fromCopy * wc + fromCache * wk) / wsum;
        // Keep the game's own pixel where the bend is under one, or where
        // neither the copy nor the cache has the sky this pixel needs.
        wsky = BH_SKY * saturate(wsum) * smoothstep(0.5 * px, 2.0 * px, bend);
    }
    if (shadow < 1e-3 && glow < 1e-3 && trans > 0.999 && wsky < 1e-3 && dot(jet, 1.0) < 1e-4 && dot(disk, 1.0) < 1e-4) discard;
    g_hide = float4(disk + jet + trans * back, 1.0 - trans * (1.0 - shadow));
    float3 sky = wsky * lensed * (1.0 - shadow);
    // Premultiplied: the disk over the shadow, the glow and the bent sky; the
    // game's sky behind kept by what is left.
    float alpha = 1.0 - trans * (1.0 - shadow) * (1.0 - wsky);
    return float4(disk + jet + dz * step(1e-3, 1.0 - trans) + trans * (back + sky), alpha);
#endif
#endif
}

#if !defined(BH_MARKER) && !defined(BH_OCCLUDE)
// The draw into two targets: the eye's picture, and what hides the sky kept
// apart (black_hole.cpp keeps it per eye, cleared before each draw).
struct PSTwo { float4 eye : SV_Target0; float4 hide : SV_Target1; float2 lens : SV_Target2; };
PSTwo ps_mrt(V i) {
    PSTwo o;
    o.eye = ps_main(i);
    o.hide = g_hide;
    o.lens = g_lens;
    return o;
}
#endif
// The cover again, after something far was drawn over the hole (a late star
// pass, the star's flares): the kept colour where it hides the sky whole.
// Drawn with the game's depth buffer and the starfield's depth state, so
// anything nearer drawn since (a ship, the cockpit) stays in front.
Texture2D<float4> heldHide : register(t2);
float4 ps_recover(V i) : SV_Target {
    float4 m = heldHide.Load(int3(i.pos.xy, 0));
    if (m.a < 0.98) discard;
    return float4(m.rgb, 1.0);
}
// The star's flares, drawn by the game into a layer of their own (black_hole.cpp)
// rather than the eye, added back here through the lens: each pixel reads the
// layer where the main draw found its light comes from (the lens map, ps_mrt's
// third target), so the flares bend exactly as the sky does, with the
// stretched arcs and the second image across the hole. The layer is dimmed by
// what hides the sky at this pixel (heldHide.a). Premultiplied: rgb added,
// the eye kept by 1 - alpha (zero for flares that add light).
Texture2D<float4> flareLayer : register(t3);
Texture2D<float2> lensMap : register(t5);
float4 ps_flares(V i) : SV_Target {
    float2 m = lensMap.Load(int3(i.pos.xy, 0));
    if (m.x == 0.0 && m.y == 1.0) discard;   // no light reaches this pixel
    float2 uv = m;
    if (m.x == 0.0 && m.y == 0.0) {          // left alone by the draw: unbent
        uint w, h;
        lensMap.GetDimensions(w, h);
        uv = i.pos.xy / float2(w, h);
    }
    float4 f = flareLayer.SampleLevel(skySampler, uv, 0);
    float k = 1.0 - saturate(heldHide.Load(int3(i.pos.xy, 0)).a);
    if (max(max(f.r, f.g), max(f.b, f.a)) * k < 1e-5) discard;
    return f * k;
}
// The sky cache's fill (black_hole.cpp, before each draw after the star): one
// draw per cube face, its texels' directions taken from the sky-fixed lens
// space into this eye's projection; where the eye's copy shows that direction
// and the depth copy says nothing near hides it, the texel takes its colour.
// Elsewhere the texel keeps what an earlier frame, or the other eye, gave it.
struct VC {
    float4 pos : SV_Position;
    float3 clip : TEXCOORD0;   // clip x, y, w of the texel's direction (linear across a face)
};
float3 cubeDir(uint f, float2 st) {
    // Direct3D's cube faces: s to the right, t down.
    if (f == 0) return float3(1.0, -st.y, -st.x);
    if (f == 1) return float3(-1.0, -st.y, st.x);
    if (f == 2) return float3(st.x, 1.0, st.y);
    if (f == 3) return float3(st.x, -1.0, -st.y);
    if (f == 4) return float3(st.x, -st.y, 1.0);
    return float3(-st.x, -st.y, -1.0);
}
VC vs_cache(uint id : SV_VertexID) {
    VC o;
    float2 c = float2((id & 1) ? 1.0 : -1.0, (id & 2) ? 1.0 : -1.0);
    o.pos = float4(c, 0.0, 1.0);
    float3 d = lensToView(cubeDir(id >> 2, float2(c.x, -c.y)));
    float3 r0 = float3(cb1[270 + BH_HI].x, cb1[271 + BH_HI].x, cb1[272 + BH_HI].x);
    float3 r1 = float3(cb1[270 + BH_HI].y, cb1[271 + BH_HI].y, cb1[272 + BH_HI].y);
    float3 r2 = float3(cb1[270 + BH_HI].w, cb1[271 + BH_HI].w, cb1[272 + BH_HI].w);
    o.clip = float3(dot(d, r0), dot(d, r1), dot(d, r2));
    return o;
}
// The cache's fade (black_hole.cpp fillCache): blended as zero plus what the
// cache holds times the blend factor.
)HLSL"
R"HLSL(float4 ps_zero(VC i) : SV_Target { return float4(0.0, 0.0, 0.0, 0.0); }
float4 ps_cache(VC i) : SV_Target {
    if (i.clip.z <= 1e-6) discard;
    float2 ndc = i.clip.xy / i.clip.z;
    float2 uv = float2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y);
    if (any(uv < 0.002) || any(uv > 0.998)) discard;
    if (haveWhole()) return float4(wholeSky.SampleLevel(skySampler, uv, 0), 1.0);
    // Nothing near within two pixels: the edges of the cockpit blend its
    // colour into sky pixels the depth calls far.
    uint dw, dh;
    skyCopy.GetDimensions(dw, dh);
    int2 q = int2(uv * float2(dw - 1, dh - 1));
    if (nearAt(q) || nearAt(q + int2(2, 0)) || nearAt(q - int2(2, 0)) || nearAt(q + int2(0, 2)) || nearAt(q - int2(0, 2))) discard;
    return float4(skyCopy.SampleLevel(skySampler, uv, 0), 1.0);
})HLSL";

enum Mode { kOff=0, kMarker=1, kShadow=2 };
// Game build 337337 (Steam update of 2026-12-09) dropped one register of the
// global constants between cb1[211] and cb1[269]: the projection rows and the
// camera basis moved down by one (old 270..279 are 269..278), and the shaders
// that read them were recompiled under new hashes. The lens registers
// (cb1[64..66], [74..79]) did not move. Both builds are recognised by the
// starfield's VS hash; hiShift is the move (0 or -1), passed to the shader
// as BH_HI.
constexpr uint64_t kStarfieldVs334925=0xC0B1ABC2A17BF31Bull, kStarfieldVs337337=0x8D086FDD7F5BE29Bull;
constexpr uint64_t kQuadAVs337337=0x0A190932D6A6975Bull, kQuadBVs337337=0x1F148B1E2B0E3584ull,
                   kRingVs337337=0x3424B5F5874AD629ull, kInstancedPs337337=0xEBA3FAA76D616AB6ull;
int hiShift=0;
constexpr UINT kCb0Regs=2, kCb1Regs=279;   // read up to old cb1[278], the camera's up: present in both builds
struct State {
    Ptr<ID3D11VertexShader> vs,vsFull,vsCache;
    Ptr<ID3D11PixelShader> ps, psDepth, psOcc, psRecover, psFlares, psCache, psZero;   // ps and psDepth write two targets (ps_mrt) in shadow mode; psZero: the cache's fade
    Ptr<ID3D11BlendState> blendOpaque, blendPremul, blendTwo;   // blendTwo: premultiplied into the eye, kept as is in the hide target
    Ptr<ID3D11BlendState> blendFade;   // the sky cache's fade: what it holds times the blend factor, colour and alpha
    Ptr<ID3D11RasterizerState> raster;
    Ptr<ID3D11SamplerState> sampler;   // linear, clamped: the bent sky
    // The sky cache (ps_cache): the unbent sky by direction, a cube shared by the eyes (PS t4).
    Ptr<ID3D11Texture2D> cache;Ptr<ID3D11ShaderResourceView> cacheSrv;Ptr<ID3D11RenderTargetView> cacheRtv[6];
    bool cacheFailed=false;uint32_t cacheRevision=~0u;uint64_t cacheFrame=0;unsigned long long cacheFills=0;
    Ptr<ID3D11Buffer> look;            // b3: the disk and halo (black_hole_params.h)
    uint32_t lookRevision=0;           // of the values in it
    uint64_t lookFrame=~0ull;          // the frame the look was last ticked in
    Ptr<ID3D11Buffer> unlensed, zeros;  // the game's cb1 with its own lens switched off; 16 zero bytes
    Ptr<ID3D11Buffer> unlensOrig;       // the game's cb1, put back after the draw
    bool unlensFailed=false, unlensNoted=false;
    int compiledMode=-1;         // the mode the current shaders were compiled for
    int compiledHi=1;            // the hiShift they were compiled for
    bool armed=false, failed=false, noted=false;
    unsigned declined=0;         // bits: reasons already logged
    std::string source;          // text the current shaders were compiled from
    FILETIME stamp{};            // of the hot-reload file at that compile
    ULONGLONG lastCheck=0;
    Ptr<ID3D11Buffer> probe0, probe1;   // staging copies of VS b0 / b1
    bool probePending=false, probeFailed=false;
    ULONGLONG lastProbe=0;
    void* probeTarget=nullptr;   // the eye target the pending copy was taken on
    unsigned long long injected=0;
    // One texel of R32_FLOAT at 3e38: the star's surface pass reads it as its
    // depth copy (t0) when repeated into the whole-star layer, so nothing is
    // nearer than the star and none of it is cut out.
    Ptr<ID3D11ShaderResourceView> farSrv;UINT farW=0,farH=0;bool farFailed=false;
    unsigned long long wholeDraws=0;
} state;
Mode mode=kOff;
bool configured=false;
std::string hlslPath;
bool traceOn=false;   // experimental.black_hole_trace: the draws after the hole, logged

bool readFile(const std::string& path, std::string& out, FILETIME& stamp){
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if(!GetFileAttributesExA(path.c_str(),GetFileExInfoStandard,&fa))return false;
    stamp=fa.ftLastWriteTime;
    HANDLE h=CreateFileA(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    DWORD size=GetFileSize(h,nullptr),got=0;bool ok=size!=INVALID_FILE_SIZE && size<(1u<<20);
    if(ok){out.resize(size);ok=ReadFile(h,out.data(),size,&got,nullptr) && got==size;}
    CloseHandle(h);return ok;
}

// Pick the source (hot-reload file when set and readable, else the built-in
// text) and compile both stages when it changed. Polled at most once a second.
void refreshShaders(ID3D11DeviceContext* ctx){
    ULONGLONG now=GetTickCount64();
    const bool have=state.vs && state.ps;
    const bool modeChanged=state.compiledMode!=static_cast<int>(mode) || state.compiledHi!=hiShift;
    if(have && !modeChanged && now-state.lastCheck<1000)return;
    state.lastCheck=now;
    std::string text;FILETIME stamp{};const char* origin="built-in";
    if(!hlslPath.empty()){
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if(have && !modeChanged && GetFileAttributesExA(hlslPath.c_str(),GetFileExInfoStandard,&fa) &&
           CompareFileTime(&fa.ftLastWriteTime,&state.stamp)==0)return;
        if(readFile(hlslPath,text,stamp))origin="file";
    }
    if(text.empty())text.assign(kHoleHlsl,sizeof(kHoleHlsl)-1);
    if(have && !modeChanged && text==state.source){state.stamp=stamp;return;}
    // BH_MARKER selects the test disc; without it, the shadow and the ring.
    const char* hi=hiShift<0?"-1":"0";
    const SwapMacro marker[]={{"BH_MARKER","1"},{"BH_HI",hi},{nullptr,nullptr}};
    const SwapMacro plain[]={{"BH_HI",hi},{nullptr,nullptr}};
    const SwapMacro* macros=mode==kMarker?marker:plain;
    Ptr<ID3D11VertexShader> vs,vsFull,vsCache;Ptr<ID3D11PixelShader> ps,psDepth,psOcc,psRecover,psFlares,psCache,psZero;
    // Shadow mode draws into the eye and a target of its own (ps_mrt): what
    // hides the sky, copied back over a later far pass (ps_recover).
    const char* entry=mode==kMarker?"ps_main":"ps_mrt";
    vs.Attach(shaderSwapCompileVs(ctx,text.data(),text.size(),"vs_main","black_hole_vs",macros,"black hole"));
    if(vs)ps.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),entry,"black_hole_ps",macros,"black hole"));
    // After the star: tested against its depth copy (BH_DEPTH), and the
    // re-cover for a late star pass (BH_OCCLUDE). Either may be missing.
    if(vs && ps && mode==kShadow){
        const SwapMacro depth[]={{"BH_DEPTH","1"},{"BH_HI",hi},{nullptr,nullptr}};
        const SwapMacro occ[]={{"BH_DEPTH","1"},{"BH_OCCLUDE","1"},{"BH_HI",hi},{nullptr,nullptr}};
        psDepth.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),entry,"black_hole_ps_depth",depth,"black hole"));
        psRecover.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),"ps_recover","black_hole_ps_recover",plain,"black hole"));
        // The star's flares, taken into a layer and added back through the lens.
        const SwapMacro full[]={{"BH_FULL","1"},{"BH_HI",hi},{nullptr,nullptr}};
        vsFull.Attach(shaderSwapCompileVs(ctx,text.data(),text.size(),"vs_main","black_hole_vs_full",full,"black hole"));
        psFlares.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),"ps_flares","black_hole_ps_flares",plain,"black hole"));
        psOcc.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),"ps_main","black_hole_ps_occlude",occ,"black hole"));
        // The sky cache's fill, tested against the star's depth copy.
        vsCache.Attach(shaderSwapCompileVs(ctx,text.data(),text.size(),"vs_cache","black_hole_vs_cache",plain,"black hole"));
        psCache.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),"ps_cache","black_hole_ps_cache",depth,"black hole"));
        psZero.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),"ps_zero","black_hole_ps_zero",plain,"black hole"));
    }
    state.source=text;state.stamp=stamp;state.compiledMode=static_cast<int>(mode);state.compiledHi=hiShift;
    if(vs && ps){
        state.vs=vs;state.ps=ps;state.psDepth=psDepth;state.psOcc=psOcc;state.psRecover=psRecover;state.vsFull=vsFull;state.psFlares=psFlares;state.vsCache=vsCache;state.psCache=psCache;state.psZero=psZero;state.failed=false;
        Log::get().note("black hole: %s shaders compiled from %s%s%s, for game build %s.",mode==kMarker?"marker":"shadow",origin,
            *origin=='f'?" ":"",*origin=='f'?hlslPath.c_str():"",hiShift<0?"337337 (camera registers one lower)":"334925");
    } else if(!have){
        state.failed=true;   // nothing usable: nothing is drawn
        Log::get().note("black hole: shader compile failed (%s); nothing is drawn.",origin);
    } else {
        Log::get().note("black hole: recompile of %s failed; keeping the previous shaders.",origin);
    }
}

// The fixed states: no culling; opaque for the marker, premultiplied for the
// shadow (colour added, the sky behind kept by 1 - alpha). The depth state
// stays the game's (the stars': tested, not written).
bool makeStates(ID3D11DeviceContext* ctx){
    if(state.blendOpaque && state.blendPremul && state.blendTwo && state.raster && state.sampler)return true;
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
    D3D11_BLEND_DESC bd{};bd.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_BLEND_DESC pd=bd;auto& rt=pd.RenderTarget[0];
    rt.BlendEnable=TRUE;rt.SrcBlend=D3D11_BLEND_ONE;rt.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;rt.BlendOp=D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha=D3D11_BLEND_ONE;rt.DestBlendAlpha=D3D11_BLEND_INV_SRC_ALPHA;rt.BlendOpAlpha=D3D11_BLEND_OP_ADD;
    D3D11_BLEND_DESC td=pd;td.IndependentBlendEnable=TRUE;td.RenderTarget[1].BlendEnable=FALSE;td.RenderTarget[1].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
    td.RenderTarget[2]=td.RenderTarget[1];   // the lens map, kept as is too
    if(!state.blendFade){   // optional: without it the cache keeps what it saw until it is emptied
        D3D11_BLEND_DESC fd{};auto& f=fd.RenderTarget[0];f.BlendEnable=TRUE;f.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
        f.SrcBlend=f.SrcBlendAlpha=D3D11_BLEND_ZERO;f.DestBlend=f.DestBlendAlpha=D3D11_BLEND_BLEND_FACTOR;f.BlendOp=f.BlendOpAlpha=D3D11_BLEND_OP_ADD;
        if(FAILED(dev->CreateBlendState(&fd,&state.blendFade)))state.blendFade.Reset();
    }
    D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;
    D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;sd.ComparisonFunc=D3D11_COMPARISON_NEVER;
    return SUCCEEDED(dev->CreateBlendState(&bd,&state.blendOpaque)) && SUCCEEDED(dev->CreateBlendState(&pd,&state.blendPremul)) && SUCCEEDED(dev->CreateBlendState(&td,&state.blendTwo)) &&
           SUCCEEDED(dev->CreateRasterizerState(&rd,&state.raster)) && SUCCEEDED(dev->CreateSamplerState(&sd,&state.sampler));
}

// Where lens slot `s` lands on screen with these constants, as the marker's
// VS computes it: normalized device coordinates, or false when behind the eye.
bool slotNdc(const float* c0, const float* c1, int s, float& x, float& y, float& w){
    const float* lens=c1+4*(74+s);
    float L[3];for(int k=0;k<3;++k)L[k]=lens[k]*c0[k]+c0[4+k];
    float n=std::sqrt(L[0]*L[0]+L[1]*L[1]+L[2]*L[2]);if(n<1e-6f)return false;
    float R[3];for(int k=0;k<3;++k){const float* row=c1+4*(64+k);R[k]=(row[0]*L[0]+row[1]*L[1]+row[2]*L[2])/n;}
    float m=std::sqrt(R[0]*R[0]+R[1]*R[1]+R[2]*R[2]);if(m<1e-6f)return false;
    float p[3];for(int k=0;k<3;++k)p[k]=10.0f*R[k]/m;
    float clip[4];
    const int v=4*(270+hiShift);
    for(int k=0;k<4;++k)clip[k]=p[0]*c1[v+k]+p[1]*c1[v+4+k]+p[2]*c1[v+8+k]+c1[v+12+k];
    w=clip[3];if(w<=1e-6f)return false;
    x=clip[0]/w;y=clip[1]/w;return true;
}

// Four times a second: copy VS b0 and b1 to staging, and on a later matched
// draw map them without waiting and log the lens registers. Never stalls.
void probeConstants(ID3D11DeviceContext* ctx, ID3D11Buffer* cb0, ID3D11Buffer* cb1, void* target){
    if(state.probeFailed)return;
    if(state.probePending){
        D3D11_MAPPED_SUBRESOURCE m0{},m1{};
        HRESULT h0=ctx->Map(state.probe0.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m0);
        if(h0==DXGI_ERROR_WAS_STILL_DRAWING)return;
        if(FAILED(h0)){state.probeFailed=true;return;}
        HRESULT h1=ctx->Map(state.probe1.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m1);
        if(h1==DXGI_ERROR_WAS_STILL_DRAWING){ctx->Unmap(state.probe0.Get(),0);return;}
        if(FAILED(h1)){ctx->Unmap(state.probe0.Get(),0);state.probeFailed=true;return;}
        const float* a=static_cast<const float*>(m0.pData);const float* b=static_cast<const float*>(m1.pData);
        auto r=[b](int i){return b+4*(i>=270?i+hiShift:i);};   // the old build's numbers
        Log::get().note("black hole: probe target %p cb0=(%g %g %g)(%g %g %g) cb1[72]=(%g %g %g %g) [74]=(%g %g %g %g) [75]=(%g %g %g %g) [76]=(%g %g %g %g)",
            state.probeTarget,a[0],a[1],a[2],a[4],a[5],a[6],
            r(72)[0],r(72)[1],r(72)[2],r(72)[3],r(74)[0],r(74)[1],r(74)[2],r(74)[3],
            r(75)[0],r(75)[1],r(75)[2],r(75)[3],r(76)[0],r(76)[1],r(76)[2],r(76)[3]);
        Log::get().note("black hole: probe [77]=(%g %g %g %g) [78]=(%g %g %g %g) [79]=(%g %g %g %g) [84]=(%g %g %g %g) [275]=(%g %g %g) [278]=(%g %g %g)",
            r(77)[0],r(77)[1],r(77)[2],r(77)[3],r(78)[0],r(78)[1],r(78)[2],r(78)[3],
            r(79)[0],r(79)[1],r(79)[2],r(79)[3],r(84)[0],r(84)[1],r(84)[2],r(84)[3],
            r(275)[0],r(275)[1],r(275)[2],r(278)[0],r(278)[1],r(278)[2]);
        // The eye's projection rows and camera basis, so a pixel of an eye
        // dump taken at this moment can be turned back into a direction.
        Log::get().note("black hole: probe vp [270]=(%.7g %.7g %.7g %.7g) [271]=(%.7g %.7g %.7g %.7g) [272]=(%.7g %.7g %.7g %.7g) [273]=(%.7g %.7g %.7g %.7g)",
            r(270)[0],r(270)[1],r(270)[2],r(270)[3],r(271)[0],r(271)[1],r(271)[2],r(271)[3],
            r(272)[0],r(272)[1],r(272)[2],r(272)[3],r(273)[0],r(273)[1],r(273)[2],r(273)[3]);
        Log::get().note("black hole: probe basis [277]=(%.7g %.7g %.7g %.7g) [278]=(%.7g %.7g %.7g %.7g) [276]=(%.7g %.7g %.7g %.7g) [125]=(%.7g %.7g %.7g %.7g) [74]=(%.7g %.7g %.7g)",
            r(277)[0],r(277)[1],r(277)[2],r(277)[3],r(278)[0],r(278)[1],r(278)[2],r(278)[3],
            r(276)[0],r(276)[1],r(276)[2],r(276)[3],r(125)[0],r(125)[1],r(125)[2],r(125)[3],
            r(74)[0],r(74)[1],r(74)[2]);
        Log::get().note("black hole: probe lens rotation [64]=(%.7g %.7g %.7g) [65]=(%.7g %.7g %.7g) [66]=(%.7g %.7g %.7g)",
            r(64)[0],r(64)[1],r(64)[2],r(65)[0],r(65)[1],r(65)[2],r(66)[0],r(66)[1],r(66)[2]);
        for(int s=0;s<2;++s){
            float x=0,y=0,w=0;
            if(slotNdc(a,b,s,x,y,w))Log::get().note("black hole: probe slot %d on screen at ndc (%.4f, %.4f), w %.4g; %llu markers drawn so far.",s,x,y,w,state.injected);
            else Log::get().note("black hole: probe slot %d not in front of the eye (or empty); %llu markers drawn so far.",s,state.injected);
        }
        ctx->Unmap(state.probe1.Get(),0);ctx->Unmap(state.probe0.Get(),0);
        state.probePending=false;
        return;
    }
    ULONGLONG now=GetTickCount64();
    if(now-state.lastProbe<250)return;   // 4 a second: close enough to an eye dump's instant
    D3D11_BUFFER_DESC d0{},d1{};cb0->GetDesc(&d0);cb1->GetDesc(&d1);
    if(d0.ByteWidth<kCb0Regs*16 || d1.ByteWidth<kCb1Regs*16)return;
    if(!state.probe0){
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);
        D3D11_BUFFER_DESC sd{};sd.Usage=D3D11_USAGE_STAGING;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        sd.ByteWidth=kCb0Regs*16;
        if(FAILED(dev->CreateBuffer(&sd,nullptr,&state.probe0))){state.probeFailed=true;return;}
        sd.ByteWidth=kCb1Regs*16;
        if(FAILED(dev->CreateBuffer(&sd,nullptr,&state.probe1))){state.probeFailed=true;return;}
    }
    D3D11_BOX b0{0,0,0,kCb0Regs*16,1,1},b1{0,0,0,kCb1Regs*16,1,1};
    ctx->CopySubresourceRegion(state.probe0.Get(),0,0,0,0,cb0,0,&b0);
    ctx->CopySubresourceRegion(state.probe1.Get(),0,0,0,0,cb1,0,&b1);
    state.lastProbe=now;state.probePending=true;state.probeTarget=target;
}
// The game's own lens, switched off for its sky layers. Each of the shaders
// below pushes the stars (and the galaxy's glow) out of a disc of radius
// cb1[77].x / [78].x round the lens slots cb1[74] / [75], and two of them
// also pull the ones around it outwards, with strength cb1[74].w / [75].w;
// all of them draw the secondary images themselves. The bent sky lenses the
// eye's picture again: the game's emptied disc became a dark Einstein ring
// (flight 2026-12-09 18:47, at sqrt(2 rs/D), as the physics puts it). The
// draw runs with a copy of cb1 whose four values are zero, which turns every
// part of the game's lens off (slot 3, cb1[79], is all zeros in flight and
// takes the same path); the lens registers stay where they are in both builds.
bool unlensVs(uint64_t vs){
    switch(vs){
    case 0xC0B1ABC2A17BF31Bull: case 0x8D086FDD7F5BE29Bull:   // the main starfield (334925, 337337)
    case 0x538F3A41816B4707ull: case 0xD672C79D149BA449ull:   // the small instanced layer
    case 0x00335B6F7B68B3EEull: case 0x01745153E2901CBBull: case 0x09B30E8B163379D5ull: case 0x4688D6C4F1EE3A27ull:
    case 0x59F9D1121243A3EFull: case 0x7EA8C7BA556F984Full: case 0x89E9EA8731B41871ull: case 0x94E601720309E35Dull:
    case 0xB35CDE3517121763ull: case 0xBF43DB9575CE648Cull:
        return true;
    default: return false;
    }
}
bool unlensBegin(ID3D11DeviceContext* ctx){
    state.unlensOrig.Reset();
    if(state.unlensFailed || mode!=kShadow || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
    ID3D11RenderTargetView* rtv=nullptr;ctx->OMGetRenderTargets(1,&rtv,nullptr);
    UINT w=0,h=0;
    if(rtv){
        Ptr<ID3D11Resource> res;rtv->GetResource(&res);Ptr<ID3D11Texture2D> tex;
        if(SUCCEEDED(res.As(&tex))){D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);w=td.Width;h=td.Height;}
        rtv->Release();
    }
    if(w<512 || h<512)return false;   // an eye's picture only: reflections and maps keep the game's lens
    Ptr<ID3D11Buffer> cb1;ctx->VSGetConstantBuffers(1,1,&cb1);
    if(!cb1)return false;
    D3D11_BUFFER_DESC d{};cb1->GetDesc(&d);
    if(d.ByteWidth<80*16)return false;
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
    if(state.unlensed){D3D11_BUFFER_DESC u{};state.unlensed->GetDesc(&u);if(u.ByteWidth!=d.ByteWidth)state.unlensed.Reset();}
    if(!state.unlensed){
        D3D11_BUFFER_DESC u{};u.ByteWidth=d.ByteWidth;u.Usage=D3D11_USAGE_DEFAULT;u.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        if(FAILED(dev->CreateBuffer(&u,nullptr,&state.unlensed))){state.unlensFailed=true;return false;}
    }
    if(!state.zeros){
        D3D11_BUFFER_DESC z{};z.ByteWidth=16;z.Usage=D3D11_USAGE_DEFAULT;z.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        const float zero[4]{};D3D11_SUBRESOURCE_DATA init{zero,0,0};
        if(FAILED(dev->CreateBuffer(&z,&init,&state.zeros))){state.unlensFailed=true;return false;}
    }
    ctx->CopyResource(state.unlensed.Get(),cb1.Get());
    const D3D11_BOX four{0,0,0,4,1,1};
    const UINT at[4]={74*16+12,75*16+12,77*16,78*16};   // [74].w, [75].w, [77].x, [78].x
    for(UINT o:at)ctx->CopySubresourceRegion(state.unlensed.Get(),0,o,0,0,state.zeros.Get(),0,&four);
    ID3D11Buffer* b=state.unlensed.Get();ctx->VSSetConstantBuffers(1,1,&b);
    state.unlensOrig=cb1;
    if(!state.unlensNoted){state.unlensNoted=true;Log::get().note("black hole: the game's own lens is switched off in its sky layers (eye targets), so the bent sky lenses an unbent sky.");}
    return true;
}
void unlensEnd(ID3D11DeviceContext* ctx){
    if(!state.unlensOrig)return;
    ID3D11Buffer* b=state.unlensOrig.Get();ctx->VSSetConstantBuffers(1,1,&b);
    state.unlensOrig.Reset();
}
}
namespace detail{bool g_blackHoleOn=false;}
bool blackHoleUnlensMatches(){
    return mode==kShadow && !state.failed && !state.unlensFailed && unlensVs(bindingShaderHash(BindSlot::Vs));
}
void blackHoleUnlensBegin(ID3D11DeviceContext* ctx){unlensBegin(ctx);}
void blackHoleUnlensEnd(ID3D11DeviceContext* ctx){unlensEnd(ctx);}
// The game's far draws made after the hole that it should bend like the solar
// flares (experimental.black_hole_far_draws: vertex shader hashes): drawn into
// the flare layer and added back through the lens. Up to 8.
uint64_t farDraws[8]{};int farDrawN=0;
// The game's draws into an eye before its starfield in the frame (the galaxy's
// glow; experimental.black_hole_sky_draws), drawn again into the whole-sky
// layer: listed vertex or pixel shaders, or all of them with "auto". Each is
// logged once (up to 24) whatever the list.
uint64_t skyDraws[8]{};int skyDrawN=0;bool skyDrawsAll=false;
// Draws ahead of a listed far draw that cut near things out of what it shows
// (the jets drawn small first; experimental.black_hole_far_depth_draws): in a
// frame the hole is drawn, their single-channel float views read far.
uint64_t farDepthDraws[8]{};int farDepthN=0;
// The draws that copy the scene into the jets' glow (the bloom's source;
// experimental.black_hole_glow_from_whole): in a frame with the hole, their
// eye-sized colour views read the whole-sky layer instead, so the glow holds
// no shape of the cockpit or a ship for the lens to bend. Views logged once.
uint64_t glowWholeDraws[8]{};int glowWholeN=0;
unsigned glowWholeSlots[8]{};   // per listed hash, the PS view slots swapped (a "HASH:2:3" entry), 0xFF when none named
// The slots after each hash in a list ("HASH:t" pairs, t a view slot 0..7).
void parseSlots(const std::string& list,unsigned* slots,int most){
    int n=0;
    for(size_t at=0;at<list.size() && n<most;){
        const size_t start=list.find_first_of("0123456789abcdefABCDEF",at);
        if(start==std::string::npos)break;
        size_t end=list.find_first_not_of("0123456789abcdefABCDEF",start);
        if(end==std::string::npos)end=list.size();
        if(end-start!=16){at=end;continue;}
        unsigned m=0;
        while(end+1<list.size() && list[end]==':' && list[end+1]>='0' && list[end+1]<='7'){m|=1u<<(list[end+1]-'0');end+=2;}
        slots[n++]=m?m:0xFFu;at=end;
    }
}
struct { bool on=false; ID3D11ShaderResourceView* game[8]{}; bool noted=false,refusedNoted=false; } glowWhole;
// What those draws read (identity only): the glow the jets are drawn into
// first. Each draw into it is logged once; with experimental.black_hole_glow_no_depth
// it goes in with no depth view in a frame with the hole, so near things cut
// no shape out of it (the layer goes back tested against the starfield's depth).
void* glowSources[4]{};int glowSourceN=0;bool glowNoDepth=false;
struct { uint64_t vs[24]{},ps[24]{}; int n=0; } glowSeen;
struct { bool on=false; ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{}; ID3D11DepthStencilView* dsv=nullptr; } glowSwap;
struct { uint64_t vs[24]{},ps[24]{}; int n=0; } skySeen;
bool farDraw(uint64_t vs){for(int k=0;k<farDrawN;++k)if(farDraws[k]==vs)return true;return false;}
// Listed far draws split by distance (experimental.black_hole_far_split): the
// glare pass draws one sprite per light in one call (the neutron star's and the
// ship's own lights alike), each hidden by its vertex shader when the linear
// depth it reads at VS t0 (metres) is nearer than its light. Read through
// min(depth, black_hole_far_split_m), only the lights nearer than that show:
// those are taken back out of the bent layer and drawn into the eye unbent.
uint64_t farSplit[8]{};int farSplitN=0;float farSplitM=1.0e6f;
unsigned long long splitClamps=0,splitUnbent=0,splitNoDepth=0;   // the tally's counts
float sceneMaskM=0.0f;unsigned long long sceneMasks=0,sceneMaskNoDepth=0;   // black_hole_scene_mask_m; masks drawn, swaps left without a depth view
void splitProbeLog(ID3D11DeviceContext* ctx);   // defined with the split, further down
bool farSplitBound(){
    const uint64_t v=bindingShaderHash(BindSlot::Vs),p=bindingShaderHash(BindSlot::Ps);
    for(int k=0;k<farSplitN;++k)if(farSplit[k]==v||farSplit[k]==p)return true;
    return false;
}
// A listed hash may name the vertex or the pixel shader (a full-screen pass is told by its pixel shader).
bool farDrawBound(uint64_t vs){return farDraw(vs) || farDraw(bindingShaderHash(BindSlot::Ps));}
// Vertex shader hashes (16 hex digits each) in a setting, up to `most`.
int parseHashes(const std::string& list,uint64_t* got,int most){
    int n=0;
    for(size_t at=0;at<list.size() && n<most;){
        const size_t start=list.find_first_of("0123456789abcdefABCDEF",at);
        if(start==std::string::npos)break;
        size_t end=list.find_first_not_of("0123456789abcdefABCDEF",start);
        if(end==std::string::npos)end=list.size();
        if(end-start==16)got[n++]=std::strtoull(list.substr(start,16).c_str(),nullptr,16);
        at=end;
    }
    return n;
}
// Diagnostic (experimental.black_hole_hide_cycle): the listed vertex shaders'
// draws into an eye are hidden one at a time (colour writes off), 5 s each,
// then 5 s with none; each change is logged, so a capture's time says which
// draw was missing from it. "auto": the list is the vertex shaders seen
// drawing into a target other than an eye after the hole in the same frame
// (each logged once when found), hidden on any target. "auto:<VS>": the
// pixel shaders that VS is drawn with after the hole, on any target.
// "auto:eye": the pixel shaders drawn into an eye after the hole.
struct { uint64_t vs[32]{}; int n=0; int shown=-2; uint64_t shownVs=0; bool autoOn=false; uint64_t byPs=0; bool eyePs=false; } hideCycle;   // byPs: auto:<VS>, the list is that VS's pixel shaders; eyePs: auto:eye, the pixel shaders drawn into an eye
// Diagnostic (experimental.black_hole_step): every pair of vertex and pixel
// shader drawn while the hole is up, on any target, is a step, numbered as it
// is first seen (up to 256, each logged once). The next and previous keys
// (black_hole_step_next / _prev) move along them; the step reached is hidden
// (colour writes off) wherever it draws, and left out of the hole's own
// layers, until the next press. Step 0 hides nothing. Each move is logged, so
// a capture's time says which draw was missing from it.
struct StepPair{uint64_t vs=0,ps=0;};
struct {
    bool on=false;StepPair seen[256];int n=0;int at=0;   // at: 0 = nothing hidden, k = seen[k-1]
    Hotkey next,prev;std::string nextText,prevText;uint64_t polled=~0ull;
} step;
bool stepHides(uint64_t vs,uint64_t ps){return step.on && step.at>0 && step.at<=step.n && step.seen[step.at-1].vs==vs && step.seen[step.at-1].ps==ps;}
void stepTarget(void* target,char* out,size_t size){
    D3D11_TEXTURE2D_DESC td{};Ptr<ID3D11Texture2D> tex;
    if(target && SUCCEEDED(static_cast<ID3D11Resource*>(target)->QueryInterface(IID_PPV_ARGS(&tex))))tex->GetDesc(&td);
    snprintf(out,size,"%ux%u format %u",td.Width,td.Height,unsigned(td.Format));
}
void stepSay(){
    if(step.at==0)Log::get().note("black hole step 0 of %d: hiding nothing.",step.n);
    else Log::get().note("black hole step %d of %d: hiding VS %016llX PS %016llX.",step.at,step.n,
        (unsigned long long)step.seen[step.at-1].vs,(unsigned long long)step.seen[step.at-1].ps);
}
void stepPoll(uint64_t frame){
    if(!step.on || frame==step.polled)return;
    step.polled=frame;
    const bool n=step.next.pressed(),p=step.prev.pressed();
    if(n==p)return;
    step.at=n?(step.at>=step.n?0:step.at+1):(step.at<=0?step.n:step.at-1);
    stepSay();
}
uint64_t hiddenNow(){
    if(!hideCycle.n)return 0;
    const int k=int((GetTickCount64()/5000)%ULONGLONG(hideCycle.n+1));
    const uint64_t at=k<hideCycle.n?hideCycle.vs[k]:0;
    if(k!=hideCycle.shown || at!=hideCycle.shownVs){
        hideCycle.shown=k;hideCycle.shownVs=at;
        if(k<hideCycle.n)Log::get().note("black hole hide cycle: hiding %016llX (%d of %d).",(unsigned long long)hideCycle.vs[k],k+1,hideCycle.n);
        else Log::get().note("black hole hide cycle: hiding nothing.");
    }
    return k<hideCycle.n?hideCycle.vs[k]:0;
}
void blackHoleConfigure(Config& cfg){
    std::string value=cfg.getString("experimental.black_hole_lens","shadow");
    Mode want=value=="marker"?kMarker:value=="shadow"?kShadow:kOff;
    const bool unknown=want==kOff && value!="off";
    std::string path=cfg.getString("experimental.black_hole_hlsl","");
    if(!configured || want!=mode || path!=hlslPath)
        Log::get().note("black hole: %s%s%s%s%s.",want==kMarker?"test marker on the game's lens slots":want==kShadow?"shadow and photon ring on the game's lens slots":"off",
            unknown?" (experimental.black_hole_lens = \"":"",unknown?value.c_str():"",unknown?"\" is none of shadow, off, marker)":"",
            path.empty()?"":(std::string(", hot-reload file ")+path).c_str());
    if(path!=hlslPath){state.lastCheck=0;state.stamp=FILETIME{};state.source.clear();state.failed=false;}
    const bool trace=cfg.getBool("experimental.black_hole_trace",false);
    if(trace!=traceOn)Log::get().note("black hole: trace %s (experimental.black_hole_trace): %s.",trace?"on":"off",
        trace?"every 5 s, the draws an eye gets after the hole, as role, VS hash, PS low 16 bits, * into the eye, + blended, d depth bound":"no draw list");
    traceOn=trace;
    {
        const std::string list=cfg.getString("experimental.black_hole_far_draws","");
        uint64_t got[8]{};const int n=parseHashes(list,got,8);
        if(n!=farDrawN || memcmp(got,farDraws,sizeof got)!=0){
            memcpy(farDraws,got,sizeof got);farDrawN=n;
            Log::get().note("black hole: far draws bent like the solar flares (experimental.black_hole_far_draws): %d%s%s.",n,n?", ":"",n?list.c_str():"");
        }
        {
            const std::string fd=cfg.getString("experimental.black_hole_far_depth_draws","");
            uint64_t g[8]{};const int n=parseHashes(fd,g,8);
            const bool nd=cfg.getBool("experimental.black_hole_glow_no_depth",false);
            if(nd!=glowNoDepth){glowNoDepth=nd;Log::get().note("black hole: draws into the jets' glow %s (experimental.black_hole_glow_no_depth).",nd?"go in with no depth view in a frame with the hole":"keep their depth view");}
            if(n!=farDepthN || memcmp(g,farDepthDraws,sizeof g)!=0){
                memcpy(farDepthDraws,g,sizeof g);farDepthN=n;
                Log::get().note("black hole: draws that read far depth in a frame with the hole (experimental.black_hole_far_depth_draws): %d%s%s.",n,n?", ":"",n?fd.c_str():"");
            }
        }
        {
            const std::string gw=cfg.getString("experimental.black_hole_glow_from_whole","");
            uint64_t g[8]{};const int n=parseHashes(gw,g,8);
            unsigned sl[8]{};parseSlots(gw,sl,8);
            if(n!=glowWholeN || memcmp(g,glowWholeDraws,sizeof g)!=0 || memcmp(sl,glowWholeSlots,sizeof sl)!=0){
                memcpy(glowWholeDraws,g,sizeof g);glowWholeN=n;memcpy(glowWholeSlots,sl,sizeof sl);glowWhole.noted=false;
                Log::get().note("black hole: draws whose scene views read the whole sky in a frame with the hole (experimental.black_hole_glow_from_whole): %d%s%s.",n,n?", ":"",n?gw.c_str():"");
            }
        }
        {
            const std::string fs=cfg.getString("experimental.black_hole_far_split","");
            uint64_t g[8]{};const int n=parseHashes(fs,g,8);
            const float m=cfg.getFloat("experimental.black_hole_far_split_m",1.0e6f);
            if(n!=farSplitN || memcmp(g,farSplit,sizeof g)!=0 || m!=farSplitM){
                memcpy(farSplit,g,sizeof g);farSplitN=n;farSplitM=m>0.0f?m:1.0e6f;
                Log::get().note("black hole: listed far draws split by distance (experimental.black_hole_far_split): %d%s%s; lights nearer than %g m drawn unbent.",n,n?", ":"",n?fs.c_str():"",double(farSplitM));
            }
        }
        {
            const float m=cfg.getFloat("experimental.black_hole_scene_mask_m",0.0f);
            if(m!=sceneMaskM){sceneMaskM=m;Log::get().note("black hole: glow_from_whole views %s (experimental.black_hole_scene_mask_m).",
                m>0.0f?"keep the game's picture where the eye's linear depth is past the distance, the whole sky nearer":"read the whole sky everywhere");
                if(m>0.0f)Log::get().note("black hole: scene mask distance %g.",double(m));}
        }
        const std::string sky=cfg.getString("experimental.black_hole_sky_draws","");
        uint64_t sg[8]{};const bool all=sky.find("auto")!=std::string::npos;const int sn=all?0:parseHashes(sky,sg,8);
        if(all!=skyDrawsAll || sn!=skyDrawN || memcmp(sg,skyDraws,sizeof sg)!=0){
            memcpy(skyDraws,sg,sizeof sg);skyDrawN=sn;skyDrawsAll=all;
            Log::get().note("black hole: draws into an eye before its starfield drawn again into the whole sky (experimental.black_hole_sky_draws): %s%s.",
                all?"all":sn?"":"none",(!all && sn)?sky.c_str():"");
        }
        {
            const bool on=cfg.getBool("experimental.black_hole_step",false);
            const std::string nt=cfg.getString("experimental.black_hole_step_next","CTRL+SHIFT+N"),pt=cfg.getString("experimental.black_hole_step_prev","CTRL+SHIFT+P");
            if(nt!=step.nextText){step.nextText=nt;step.next.setBinding(nt.c_str());}
            if(pt!=step.prevText){step.prevText=pt;step.prev.setBinding(pt.c_str());}
            if(on!=step.on){step.on=on;step.at=0;
                Log::get().note("black hole step (experimental.black_hole_step): %s; next %s%s, previous %s%s.",on?"on, each pair of shaders drawn while the hole is up is a step, hidden while it is reached":"off",
                    nt.c_str(),step.next.bound()?"":" (binds nothing)",pt.c_str(),step.prev.bound()?"":" (binds nothing)");}
        }
        const std::string cycle=cfg.getString("experimental.black_hole_hide_cycle","");
        const bool autoCycle=cycle.rfind("auto",0)==0;
        const bool eyePs=cycle=="auto:eye";
        uint64_t byPs=0;if(autoCycle && !eyePs && cycle.size()>5 && cycle[4]==':')byPs=strtoull(cycle.c_str()+5,nullptr,16);
        uint64_t hc[32]{};const int hn=autoCycle?0:parseHashes(cycle,hc,32);
        if(autoCycle!=hideCycle.autoOn || byPs!=hideCycle.byPs || eyePs!=hideCycle.eyePs || (!autoCycle && (hn!=hideCycle.n || memcmp(hc,hideCycle.vs,sizeof hc)!=0))){
            memcpy(hideCycle.vs,hc,sizeof hc);hideCycle.n=hn;hideCycle.shown=-2;hideCycle.shownVs=0;hideCycle.autoOn=autoCycle;hideCycle.byPs=byPs;hideCycle.eyePs=eyePs;
            if(eyePs)Log::get().note("black hole hide cycle (experimental.black_hole_hide_cycle): auto, the pixel shaders drawn into an eye after the hole, hidden one at a time for 5 s each as they are found.");
            else if(byPs)Log::get().note("black hole hide cycle (experimental.black_hole_hide_cycle): auto, the pixel shaders VS %016llX is drawn with after the hole, hidden one at a time for 5 s each as they are found.",(unsigned long long)byPs);
            else if(autoCycle)Log::get().note("black hole hide cycle (experimental.black_hole_hide_cycle): auto, the draws into other targets after the hole, hidden one at a time for 5 s each as they are found.");
            else Log::get().note("black hole hide cycle (experimental.black_hole_hide_cycle): %d draws, hidden one at a time for 5 s each in the eyes.",hn);
        }
    }
    configured=true;mode=want;hlslPath=path;
    detail::g_blackHoleOn=mode!=kOff;
}
bool blackHoleMatches(char kind,uint32_t count,uint32_t instances){
    if(mode==kOff || state.failed || !blackHoleShape(kind,count,instances))return false;
    const uint64_t vs=bindingShaderHash(BindSlot::Vs);
    if(vs!=kStarfieldVs334925 && vs!=kStarfieldVs337337)return false;
    const int shift=vs==kStarfieldVs337337?-1:0;
    if(shift!=hiShift){
        hiShift=shift;
        Log::get().note("black hole: starfield of game build %s; the camera registers are read %s.",
            shift<0?"337337":"334925",shift<0?"one lower (cb1[269..277])":"at cb1[270..278]");
    }
    return true;
}
// Before the game's draw: only decide whether the marker follows it.
void blackHoleBegin(ID3D11DeviceContext* ctx){
    state.armed=false;
    if(!ctx || mode==kOff || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    ID3D11RenderTargetView* targets[8]{};ctx->OMGetRenderTargets(8,targets,nullptr);
    UINT w=0,h=0;
    if(targets[0]){
        Ptr<ID3D11Resource> res;targets[0]->GetResource(&res);Ptr<ID3D11Texture2D> tex;
        if(SUCCEEDED(res.As(&tex))){D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);w=td.Width;h=td.Height;}
    }
    for(auto* t:targets)if(t)t->Release();
    // Each reason a matched draw gets no marker is logged once, so a flight
    // where nothing shows says why.
    auto decline=[&](unsigned bit,const char* why){
        if(!(state.declined&bit)){state.declined|=bit;Log::get().note("black hole: main star draw left alone (%ux%u): %s. Logged once.",w,h,why);}
    };
    if(w<512 || h<512){decline(1,"not an eye target");return;}
    Ptr<ID3D11Buffer> cb0,cb1;ctx->VSGetConstantBuffers(0,1,&cb0);ctx->VSGetConstantBuffers(1,1,&cb1);
    if(!cb0 || !cb1){decline(2,"VS b0 or b1 not bound");return;}
    D3D11_BUFFER_DESC d0{},d1{};cb0->GetDesc(&d0);cb1->GetDesc(&d1);
    if(d0.ByteWidth<kCb0Regs*16 || d1.ByteWidth<kCb1Regs*16){decline(4,"VS b0/b1 smaller than the lens registers");return;}
    refreshShaders(ctx);
    if(!state.vs || !state.ps){decline(8,"no compiled marker shaders");return;}
    if(!makeStates(ctx)){state.failed=true;decline(16,"state creation failed");return;}
    state.armed=true;
    unlensBegin(ctx);   // the starfield itself draws without the game's lens
}
namespace {
// One eye target's wait for the companion star (black_hole.h, blackHoleAfterDraw).
constexpr int kHist=16;
struct Eye {
    void* target=nullptr;                 // identity only, never dereferenced
    Ptr<ID3D11Buffer> c0,c1;              // copies of the starfield draw's VS b0 / b1
    Ptr<ID3D11DepthStencilState> dss;UINT ref=0;   // and its depth state
    Ptr<ID3D11DepthStencilView> starDsv;  // and its depth view: a listed far draw's layer goes back tested against it
    Ptr<ID3D11ShaderResourceView> depth;  // the star's copy of this eye's linear depth (its surface pass, PS t0)
    Ptr<ID3D11Texture2D> sky;Ptr<ID3D11ShaderResourceView> skySrv;   // the eye's picture just before our draw (PS t1)
    bool skyFailed=false;
    // The eye's own depth buffer just before our draw (PS t6): what is near, the cockpit included.
    Ptr<ID3D11Texture2D> zc;Ptr<ID3D11ShaderResourceView> zcSrv,zsSrv;bool zcFailed=false;   // zsSrv: its stencil (PS t7), when it has one
    // What hides the sky (ps_mrt's second target): copied back over a later far pass (ps_recover).
    Ptr<ID3D11Texture2D> hide;Ptr<ID3D11RenderTargetView> hideRtv;Ptr<ID3D11ShaderResourceView> hideSrv;
    bool hideFailed=false,hideValid=false;   // hideValid: written by this frame's draw
    // The lens map (ps_mrt's third target): where each pixel's light comes from, for the flares (PS t5).
    Ptr<ID3D11Texture2D> lens;Ptr<ID3D11RenderTargetView> lensRtv;Ptr<ID3D11ShaderResourceView> lensSrv;
    bool dssTests=false;
    // The star's flares, drawn into a layer of their own and added back through the lens (kFlares).
    Ptr<ID3D11Texture2D> flare;Ptr<ID3D11RenderTargetView> flareRtv;Ptr<ID3D11ShaderResourceView> flareSrv;
    Ptr<ID3D11RenderTargetView> flareEyeRtv;Ptr<ID3D11DepthStencilView> flareEyeDsv;   // where they were going: added back there
    UINT flareW=0,flareH=0;
    bool flareFailed=false,flarePending=false;
    // The whole sky (PS t8): the game's sky layers and the star's passes drawn
    // again with nothing nearer in front. A bent ray's light comes from far
    // away along its own path, never from behind our ship or the cockpit, so
    // the bent sky reads it here rather than the eye's picture.
    Ptr<ID3D11Texture2D> whole;Ptr<ID3D11RenderTargetView> wholeRtv;Ptr<ID3D11ShaderResourceView> wholeSrv;
    bool wholeFailed=false;uint64_t wholeFrame=~0ull;   // the frame it was last cleared in
    void* depthRes=nullptr;               // the star's linear depth copy (identity only): replaced by the far depth in a replay
    uint64_t flareFrame=~0ull;            // the frame the layer was last cleared in
                  // the starfield's depth state tests depth: a copy back keeps nearer things in front
    uint64_t frame=0;                     // the frame of its last starfield draw
    int seen=0,last=0;                    // star passes after the starfield this frame; how many the draw waits for
    int hist[kHist]{};int histN=0,histAt=0;   // the passes of recent frames: the draw waits for the fewest
    char prevRole=0;
    bool pending=false,drawn=false,copied=false;
    char seq[17]{};int seqN=0;            // this frame's passes, for the log
    char lastSeq[17]{};
};
Eye eyes[2];
unsigned eyeNext=0;
Eye* holeEye=nullptr;   // the eye the hole was last drawn into
Eye* starEye=nullptr;   // the eye whose starfield was drawn last
bool redirectNoted=false;
bool offEyeNoted=false;
struct { unsigned long long atStars=0,afterStar=0,missed=0,recovers=0,flares=0,flaresOnEye=0,flareRecovers=0,flareNoDepth=0,flareLayered=0,flareAdded=0,flareMissed=0,farDraws=0,farLayered=0,beforeHole=0,skyBefore=0,farDepthSwaps=0,farDepthUpstream=0,glowNoDepth=0,glowWhole=0,glowWholeRefused=0,noWhole=0; ULONGLONG lastLog=0; bool earlyNoted=false,depthNoted=false,hideNoted=false,dssNoted=false; } tally;

Eye* eyeFor(void* target,bool create){
    if(!target)return nullptr;
    for(auto& e:eyes)if(e.target==target)return &e;
    if(!create)return nullptr;
    Eye& e=eyes[eyeNext];eyeNext^=1u;e=Eye{};e.target=target;return &e;
}
// Which pass of a star this draw is, as a letter for the log: S surface,
// I instanced, A and B the halo quads, C the arcs, R the ring; 0 for none.
char starRole(uint64_t vs){
    uint64_t want=0;char role=0;
    // Build 337337 recompiled the halos' and the ring's VS and the instanced
    // pass's PS (they read the moved registers); the rest kept their hashes.
    uint64_t alt=0;
    if(vs==kFlatStarSurfaceVs){want=kFlatStarSurfacePs;role='S';}
    else if(vs==kFlatStarInstancedVs){want=kFlatStarInstancedPs;alt=kInstancedPs337337;role='I';}
    else if(vs==kFlatStarQuadAVs || vs==kQuadAVs337337){want=kFlatStarQuadAPs;role='A';}
    else if(vs==kFlatStarQuadBVs || vs==kQuadBVs337337){want=kFlatStarQuadBPs;role='B';}
    else if(vs==kFlatStarArcsVs){want=kFlatStarArcsPs;role='C';}
    else if(vs==kFlatStarRingVs || vs==kRingVs337337){want=kFlatStarRingPs;role='R';}
    else return 0;
    const uint64_t ps=bindingShaderHash(BindSlot::Ps);
    return ps==want || (alt && ps==alt)?role:0;
}
bool copyConstants(ID3D11DeviceContext* ctx,Eye& e,ID3D11Buffer* cb0,ID3D11Buffer* cb1){
    if(!e.c0 || !e.c1){
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
        D3D11_BUFFER_DESC bd{};bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        bd.ByteWidth=kCb0Regs*16;if(FAILED(dev->CreateBuffer(&bd,nullptr,&e.c0)))return false;
        bd.ByteWidth=kCb1Regs*16;if(FAILED(dev->CreateBuffer(&bd,nullptr,&e.c1))){e.c0.Reset();return false;}
    }
    D3D11_BOX b0{0,0,0,kCb0Regs*16,1,1},b1{0,0,0,kCb1Regs*16,1,1};
    ctx->CopySubresourceRegion(e.c0.Get(),0,0,0,0,cb0,0,&b0);
    ctx->CopySubresourceRegion(e.c1.Get(),0,0,0,0,cb1,0,&b1);
    return true;
}
bool sameSize(ID3D11Resource* a,ID3D11Resource* b){
    Ptr<ID3D11Texture2D> ta,tb;
    if(!a || !b || FAILED(a->QueryInterface(IID_PPV_ARGS(&ta))) || FAILED(b->QueryInterface(IID_PPV_ARGS(&tb))))return false;
    D3D11_TEXTURE2D_DESC da{},db{};ta->GetDesc(&da);tb->GetDesc(&db);
    return da.Width==db.Width && da.Height==db.Height;
}
// Copy the bound eye target (the subresource its view names) into the eye's
// own texture, which the shader reads as the sky to bend. False when it
// cannot (multisampled, not a 2D view), and then the sky is left alone.
bool copySky(ID3D11DeviceContext* ctx,Eye& e){
    if(e.skyFailed)return false;
    ID3D11RenderTargetView* rtv=nullptr;ctx->OMGetRenderTargets(1,&rtv,nullptr);
    if(!rtv)return false;
    D3D11_RENDER_TARGET_VIEW_DESC vd{};rtv->GetDesc(&vd);
    Ptr<ID3D11Resource> res;rtv->GetResource(&res);rtv->Release();
    Ptr<ID3D11Texture2D> tex;
    if(!res || FAILED(res.As(&tex)))return false;
    D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);
    UINT mip=0,slice=0;
    if(vd.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D)mip=vd.Texture2D.MipSlice;
    else if(vd.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DARRAY){mip=vd.Texture2DArray.MipSlice;slice=vd.Texture2DArray.FirstArraySlice;}
    else {e.skyFailed=true;Log::get().note("black hole: the eye target's view is not 2D (%u); the sky is not bent.",unsigned(vd.ViewDimension));return false;}
    if(td.SampleDesc.Count!=1){e.skyFailed=true;Log::get().note("black hole: the eye target is multisampled; the sky is not bent.");return false;}
    const UINT w=(std::max)(1u,td.Width>>mip),h=(std::max)(1u,td.Height>>mip);
    D3D11_TEXTURE2D_DESC have{};if(e.sky)e.sky->GetDesc(&have);
    if(!e.sky || have.Width!=w || have.Height!=h || have.Format!=td.Format){
        e.sky.Reset();e.skySrv.Reset();
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
        D3D11_TEXTURE2D_DESC cd{};cd.Width=w;cd.Height=h;cd.MipLevels=1;cd.ArraySize=1;cd.Format=td.Format;
        cd.SampleDesc.Count=1;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};sd.Format=vd.Format;sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sd.Texture2D.MipLevels=1;
        if(FAILED(dev->CreateTexture2D(&cd,nullptr,&e.sky)) || FAILED(dev->CreateShaderResourceView(e.sky.Get(),&sd,&e.skySrv))){
            e.sky.Reset();e.skySrv.Reset();e.skyFailed=true;
            Log::get().note("black hole: no copy of the eye target (%ux%u, format %u, view %u); the sky is not bent.",w,h,unsigned(td.Format),unsigned(vd.Format));
            return false;
        }
        Log::get().note("black hole: the sky is bent from a copy of the eye target (%ux%u, format %u).",w,h,unsigned(td.Format));
    }
    ctx->CopySubresourceRegion(e.sky.Get(),0,0,0,0,tex.Get(),D3D11CalcSubresource(mip,slice,td.MipLevels),nullptr);
    return true;
}
// What the star's surface pass had bound (its PS t0 and the depth view), kept
// as bare addresses to compare with our draw's; never dereferenced. Logged a
// few times (both eyes) to find what cuts the star out where nothing near is
// in the depth our draw reads.
struct { void* t0=nullptr; void* dsv=nullptr; int starNotes=0, drawNotes=0; } starBind;
// A texture behind a view, for the log: its address, size, mips and format.
void describeTex(ID3D11Resource* res,char* out,size_t n){
    Ptr<ID3D11Texture2D> tex;
    if(!res || FAILED(res->QueryInterface(IID_PPV_ARGS(&tex)))){snprintf(out,n,"%p (not a 2D texture)",static_cast<void*>(res));return;}
    D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);
    snprintf(out,n,"%p %ux%u mips %u format %u",static_cast<void*>(res),td.Width,td.Height,td.MipLevels,unsigned(td.Format));
}
// Copy the bound depth buffer (the game's, reversed: the sky is 0) into the
// eye's own texture, which the shader reads to tell the sky from anything near
// where a bent ray's light comes from. The star's linear depth copy lacks parts
// of the cockpit (its ornaments, at times its struts). False when it cannot.
bool copyEyeDepth(ID3D11DeviceContext* ctx,Eye& e){
    if(e.zcFailed)return false;
    ID3D11DepthStencilView* dsv=nullptr;ctx->OMGetRenderTargets(0,nullptr,&dsv);
    if(!dsv)return false;
    Ptr<ID3D11Resource> res;dsv->GetResource(&res);dsv->Release();
    Ptr<ID3D11Texture2D> tex;
    if(!res || FAILED(res.As(&tex)))return false;
    D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);
    DXGI_FORMAT view=DXGI_FORMAT_UNKNOWN;
    switch(td.Format){
        case DXGI_FORMAT_R32G8X24_TYPELESS:view=DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;break;
        case DXGI_FORMAT_R32_TYPELESS:view=DXGI_FORMAT_R32_FLOAT;break;
        case DXGI_FORMAT_R24G8_TYPELESS:view=DXGI_FORMAT_R24_UNORM_X8_TYPELESS;break;
        case DXGI_FORMAT_R16_TYPELESS:view=DXGI_FORMAT_R16_UNORM;break;
        default:break;
    }
    if(view==DXGI_FORMAT_UNKNOWN || td.SampleDesc.Count!=1 || td.ArraySize!=1){
        e.zcFailed=true;
        Log::get().note("black hole: the eye's depth buffer cannot be copied (format %u, %u samples, %u slices); a bent ray's sky is told by the star's depth copy alone.",
            unsigned(td.Format),td.SampleDesc.Count,td.ArraySize);
        return false;
    }
    D3D11_TEXTURE2D_DESC have{};if(e.zc)e.zc->GetDesc(&have);
    if(!e.zc || have.Width!=td.Width || have.Height!=td.Height || have.Format!=td.Format || have.MipLevels!=td.MipLevels){
        e.zc.Reset();e.zcSrv.Reset();
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
        // A depth-stencil resource is copied only into another: bound as one too
        // (never set as a target here), or CopyResource does nothing.
        D3D11_TEXTURE2D_DESC cd=td;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DEPTH_STENCIL;cd.CPUAccessFlags=0;cd.MiscFlags=0;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};sd.Format=view;sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sd.Texture2D.MipLevels=1;
        if(FAILED(dev->CreateTexture2D(&cd,nullptr,&e.zc)) || FAILED(dev->CreateShaderResourceView(e.zc.Get(),&sd,&e.zcSrv))){
            e.zc.Reset();e.zcSrv.Reset();e.zsSrv.Reset();e.zcFailed=true;
            Log::get().note("black hole: no copy of the eye's depth buffer (%ux%u, format %u); a bent ray's sky is told by the star's depth copy alone.",td.Width,td.Height,unsigned(td.Format));
            return false;
        }
        // Its stencil too, where the format has one: the star's cut-out for the cockpit.
        DXGI_FORMAT sv=td.Format==DXGI_FORMAT_R32G8X24_TYPELESS?DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:td.Format==DXGI_FORMAT_R24G8_TYPELESS?DXGI_FORMAT_X24_TYPELESS_G8_UINT:DXGI_FORMAT_UNKNOWN;
        e.zsSrv.Reset();
        if(sv!=DXGI_FORMAT_UNKNOWN){D3D11_SHADER_RESOURCE_VIEW_DESC ss=sd;ss.Format=sv;if(FAILED(dev->CreateShaderResourceView(e.zc.Get(),&ss,&e.zsSrv)))e.zsSrv.Reset();}
        Log::get().note("black hole: the eye's depth buffer is copied before each draw (%ux%u, format %u, stencil %s): a bent ray whose light comes from behind the cockpit, a ship or a station reads the sky cache instead.",
            td.Width,td.Height,unsigned(td.Format),e.zsSrv?"read too":"none");
    }
    ctx->CopyResource(e.zc.Get(),tex.Get());
    if(starBind.drawNotes<4){
        ++starBind.drawNotes;
        Ptr<ID3D11Resource> sd;if(e.depth)e.depth->GetResource(&sd);
        char a[160],b[160];describeTex(tex.Get(),a,sizeof a);describeTex(sd.Get(),b,sizeof b);
        D3D11_VIEWPORT vp{};UINT vpn=1;ctx->RSGetViewports(&vpn,&vp);
        Log::get().note("black hole: our draw copies depth view %s (%s the star pass's), reads the star's depth copy %s (%s the star pass's t0), viewport %.0f,%.0f %.0fx%.0f.",
            a,res.Get()==starBind.dsv?"the same as":"NOT",b,sd.Get()==starBind.t0?"the same as":"NOT",
            vp.TopLeftX,vp.TopLeftY,vp.Width,vp.Height);
    }
    return true;
}
// The eye's hide target (ps_mrt's second): the size of the bound eye target's
// view, half floats. False when it cannot be had; the draw then writes the eye
// alone and a later far pass is re-covered by tracing again (ps_main, BH_OCCLUDE).
bool ensureHide(ID3D11DeviceContext* ctx,Eye& e){
    if(e.hideFailed)return false;
    ID3D11RenderTargetView* rtv=nullptr;ctx->OMGetRenderTargets(1,&rtv,nullptr);
    if(!rtv)return false;
    D3D11_RENDER_TARGET_VIEW_DESC vd{};rtv->GetDesc(&vd);
    Ptr<ID3D11Resource> res;rtv->GetResource(&res);rtv->Release();
    Ptr<ID3D11Texture2D> tex;
    if(!res || FAILED(res.As(&tex)))return false;
    D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);
    UINT mip=0;
    if(vd.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D)mip=vd.Texture2D.MipSlice;
    else if(vd.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DARRAY)mip=vd.Texture2DArray.MipSlice;
    else {e.hideFailed=true;return false;}
    if(td.SampleDesc.Count!=1){e.hideFailed=true;return false;}
    const UINT w=(std::max)(1u,td.Width>>mip),h=(std::max)(1u,td.Height>>mip);
    D3D11_TEXTURE2D_DESC have{};if(e.hide)e.hide->GetDesc(&have);
    if(!e.hide || have.Width!=w || have.Height!=h){
        e.hide.Reset();e.hideRtv.Reset();e.hideSrv.Reset();e.lens.Reset();e.lensRtv.Reset();e.lensSrv.Reset();
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
        D3D11_TEXTURE2D_DESC cd{};cd.Width=w;cd.Height=h;cd.MipLevels=1;cd.ArraySize=1;cd.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        cd.SampleDesc.Count=1;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        // The lens map beside it: two 16-bit fractions of the picture, a pixel's 1/29 at this size.
        D3D11_TEXTURE2D_DESC ld=cd;ld.Format=DXGI_FORMAT_R16G16_UNORM;
        if(FAILED(dev->CreateTexture2D(&cd,nullptr,&e.hide)) || FAILED(dev->CreateRenderTargetView(e.hide.Get(),nullptr,&e.hideRtv)) ||
           FAILED(dev->CreateShaderResourceView(e.hide.Get(),nullptr,&e.hideSrv)) ||
           FAILED(dev->CreateTexture2D(&ld,nullptr,&e.lens)) || FAILED(dev->CreateRenderTargetView(e.lens.Get(),nullptr,&e.lensRtv)) ||
           FAILED(dev->CreateShaderResourceView(e.lens.Get(),nullptr,&e.lensSrv))){
            e.hide.Reset();e.hideRtv.Reset();e.hideSrv.Reset();e.lens.Reset();e.lensRtv.Reset();e.lensSrv.Reset();e.hideFailed=true;
            Log::get().note("black hole: no hide target (%ux%u); a far pass drawn over the hole is covered again by tracing it again.",w,h);
            return false;
        }
        if(!tally.hideNoted){tally.hideNoted=true;
            Log::get().note("black hole: what hides the sky is kept apart (%ux%u, half floats), so a far pass drawn later over the hole (a late star pass, the star's flares) is covered again by a copy.",w,h);}
    }
    return true;
}
// The star's surface pass's stencil test, packed for b3 bhJet.zw (noteStarStencil).
struct { bool have=false,noted=false; float packed=0,enabled=0; } starStencil;
// The journal's or a preset's disk and halo into b3, when they changed. Zeros
// (no look) leave the shader on its built-in values.
void updateLook(ID3D11DeviceContext* ctx){
    const BlackHoleLook& k=blackHoleLookTick();
    if(!state.look){
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return;
        D3D11_BUFFER_DESC bd{};bd.ByteWidth=80;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        const float zero[20]{};D3D11_SUBRESOURCE_DATA init{zero,0,0};
        if(FAILED(dev->CreateBuffer(&bd,&init,&state.look)))return;
        state.lookRevision=0;
    }
    // Every frame: the clock turns the disk.
    state.lookRevision=k.revision;
    static const ULONGLONG start=GetTickCount64();
    const float seconds=float((GetTickCount64()-start)%3600000ull)/1000.0f;
    const float v[20]={k.gain,k.rin,k.rout,k.hue,k.halo,k.tIn,seconds,k.valid?1.0f:0.0f,k.jet,k.corona*k.fog,starStencil.packed,starStencil.enabled,
                       k.valid?k.donorT:0.0f,k.donorTint,k.valid?k.holeRadius:0.0f,0.0f,
                       k.axis[0],k.axis[1],k.axis[2],k.valid?k.clock:0.0f};
    ctx->UpdateSubresource(state.look.Get(),0,nullptr,v,0,0);
}
// The sky cache: a cube of 1024 texels a face, half floats, alpha 1 where an
// eye has seen the sky, with its mips (64 MB together): regenerated after each
// fill, they let the shader fill a hole (sky no eye has seen yet, behind the
// cockpit) from the sky around it. Made once; false when it cannot be.
constexpr UINT kCacheSize=1024;
bool ensureCache(ID3D11DeviceContext* ctx){
    if(state.cacheFailed)return false;
    if(state.cache)return true;
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
    D3D11_TEXTURE2D_DESC cd{};cd.Width=cd.Height=kCacheSize;cd.MipLevels=0;cd.ArraySize=6;cd.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    cd.SampleDesc.Count=1;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    cd.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE|D3D11_RESOURCE_MISC_GENERATE_MIPS;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};sd.Format=cd.Format;sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURECUBE;sd.TextureCube.MipLevels=UINT(-1);
    bool ok=SUCCEEDED(dev->CreateTexture2D(&cd,nullptr,&state.cache)) && SUCCEEDED(dev->CreateShaderResourceView(state.cache.Get(),&sd,&state.cacheSrv));
    for(UINT f=0;ok && f<6;++f){
        D3D11_RENDER_TARGET_VIEW_DESC rd{};rd.Format=cd.Format;rd.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rd.Texture2DArray.MipSlice=0;rd.Texture2DArray.FirstArraySlice=f;rd.Texture2DArray.ArraySize=1;
        ok=SUCCEEDED(dev->CreateRenderTargetView(state.cache.Get(),&rd,&state.cacheRtv[f]));
    }
    if(!ok){
        state.cache.Reset();state.cacheSrv.Reset();for(auto& r:state.cacheRtv)r.Reset();state.cacheFailed=true;
        Log::get().note("black hole: no sky cache; a bent ray whose sky is hidden or off the eye's picture keeps the game's own pixel.");
        return false;
    }
    const FLOAT zero[4]={0,0,0,0};for(auto& r:state.cacheRtv)ctx->ClearRenderTargetView(r.Get(),zero);
    Log::get().note("black hole: sky cache made (a cube, %u texels a face, half floats, with mips, %u MB): the sky each eye sees past the cockpit, kept by direction and shared by both eyes, for bent rays whose sky is hidden or off the picture; sky no eye has seen yet is filled from the sky around it.",
        kCacheSize,unsigned(kCacheSize*kCacheSize*6ull*8ull*4ull/3ull>>20));
    return true;
}
// Fill the cache from this eye: the eye's copy (PS t1), the star's depth copy
// (PS t0), the starfield's constants (VS b1) and the sampler are bound by
// issue(). Emptied for a new hole or after ten seconds without a fill.
// The fade every 8th fill: about 18 fades a second at 70 fps in two eyes, so
// sky unseen for 3 s keeps half of itself.
constexpr float kCacheFade=0.987f;
void fillCache(ID3D11DeviceContext* ctx,BlackHoleDrawInstanced draw,uint64_t frame){
    const FLOAT zero[4]={0,0,0,0};
    if(state.cacheRevision!=state.lookRevision || frame-state.cacheFrame>900){
        for(auto& r:state.cacheRtv)ctx->ClearRenderTargetView(r.Get(),zero);
        state.cacheRevision=state.lookRevision;
    }
    state.cacheFrame=frame;
    ID3D11RenderTargetView* grtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* gdsv=nullptr;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,&gdsv);
    D3D11_VIEWPORT gvp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT gvpn=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetViewports(&gvpn,gvp);
    ctx->VSSetShader(state.vsCache.Get(),nullptr,0);
    const FLOAT ones[4]={1,1,1,1};
    D3D11_VIEWPORT vp{0,0,float(kCacheSize),float(kCacheSize),0,1};ctx->RSSetViewports(1,&vp);
    // Every 8th fill, what the cache holds fades (premultiplied: colour and
    // alpha alike), so sky no eye has seen again for a few seconds gives way to
    // the mips' fill from the sky around as it is now. Sky seen since is
    // written whole again below. What it saw behind a ship or the cockpit at
    // another exposure, or another light, no longer shows as their dark
    // silhouette bent round the hole (flight 2026-12-13 10:19).
    if(state.blendFade && state.psZero && state.cacheFills%8==0){
        ctx->PSSetShader(state.psZero.Get(),nullptr,0);
        const FLOAT fade[4]={kCacheFade,kCacheFade,kCacheFade,kCacheFade};ctx->OMSetBlendState(state.blendFade.Get(),fade,0xFFFFFFFFu);
        for(UINT f=0;f<6;++f){
            ID3D11RenderTargetView* r=state.cacheRtv[f].Get();
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&r,nullptr,1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
            draw(ctx,4,1,f*4u,0);
        }
    }
    ctx->PSSetShader(state.psCache.Get(),nullptr,0);
    ctx->OMSetBlendState(state.blendOpaque.Get(),ones,0xFFFFFFFFu);
    for(UINT f=0;f<6;++f){
        ID3D11RenderTargetView* r=state.cacheRtv[f].Get();
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&r,nullptr,1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        draw(ctx,4,1,f*4u,0);   // vs_cache reads the face from the vertex id
    }
    ++state.cacheFills;
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,gdsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    for(auto* r:grtv)if(r)r->Release();
    if(gdsv)gdsv->Release();
    if(gvpn)ctx->RSSetViewports(gvpn,gvp);
    // Once the faces are no longer bound as targets. Premultiplied (alpha 0 where
    // unseen), so a mip's rgb / a is the seen sky around.
    ctx->GenerateMips(state.cacheSrv.Get());
}
// The far depth (state.farSrv), the eye's size. False when it cannot be made.
// The size of the eye: a pass that loads its depth at the pixel (Load, not a
// sampler) reads 0 outside a single texel, which hides what it draws.
bool ensureFar(ID3D11DeviceContext* ctx,UINT w,UINT h){
    if(state.farSrv && state.farW==w && state.farH==h)return true;
    if(state.farFailed)return false;
    state.farSrv.Reset();
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);
    std::vector<float> farDepth(size_t(w)*h,3.0e38f);D3D11_SUBRESOURCE_DATA init{farDepth.data(),w*4,0};
    D3D11_TEXTURE2D_DESC td{};td.Width=w;td.Height=h;td.MipLevels=1;td.ArraySize=1;td.Format=DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_IMMUTABLE;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    Ptr<ID3D11Texture2D> tex;
    if(!dev || FAILED(dev->CreateTexture2D(&td,&init,&tex)) || FAILED(dev->CreateShaderResourceView(tex.Get(),nullptr,&state.farSrv))){
        state.farSrv.Reset();state.farFailed=true;
        Log::get().note("black hole: no far depth (%ux%u); a bent ray whose light comes from the star behind a ship or the cockpit reads the sky cache alone.",w,h);
        return false;
    }
    state.farW=w;state.farH=h;
    return true;
}
// The eye's whole-sky layer, the size of the eye target, half floats.
bool ensureWhole(ID3D11DeviceContext* ctx,Eye& e,ID3D11Texture2D* target){
    if(e.wholeFailed)return false;
    D3D11_TEXTURE2D_DESC td{};target->GetDesc(&td);
    D3D11_TEXTURE2D_DESC have{};if(e.whole)e.whole->GetDesc(&have);
    if(e.whole && have.Width==td.Width && have.Height==td.Height)return true;
    e.whole.Reset();e.wholeRtv.Reset();e.wholeSrv.Reset();
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);
    D3D11_TEXTURE2D_DESC wd{};wd.Width=td.Width;wd.Height=td.Height;wd.MipLevels=1;wd.ArraySize=1;
wd.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    wd.SampleDesc.Count=1;wd.Usage=D3D11_USAGE_DEFAULT;wd.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    if(td.SampleDesc.Count!=1 || !dev || FAILED(dev->CreateTexture2D(&wd,nullptr,&e.whole)) ||
       FAILED(dev->CreateRenderTargetView(e.whole.Get(),nullptr,&e.wholeRtv)) || FAILED(dev->CreateShaderResourceView(e.whole.Get(),nullptr,&e.wholeSrv))){
        e.whole.Reset();e.wholeRtv.Reset();e.wholeSrv.Reset();e.wholeFailed=true;
        Log::get().note("black hole: no whole-sky layer (%ux%u, %u samples); the bent sky reads the eye's picture and the sky cache.",
            td.Width,td.Height,td.SampleDesc.Count);
        return false;
    }
    Log::get().note("black hole: the sky layers and the star's passes are drawn again into a whole-sky layer (%ux%u), with nothing nearer in front: the bent sky reads it, so no ship or cockpit shows bent round the hole.",
        td.Width,td.Height);
    return true;
}
// Right after a sky layer or a star pass, with its state still bound: the same
// draw again into the eye's whole-sky layer, with no depth view and the star's
// linear depth copy (wherever the pass reads it, and t0 for the surface pass)
// the far depth, so nothing nearer cuts it. Cleared at the first such draw of
// the eye's frame; the game's targets and views go back.
}
ID3D11ShaderResourceView* farOfSize(ID3D11DeviceContext* ctx,UINT w,UINT h,float value=3.0e38f);   // defined further down, outside the anonymous namespace
namespace{
bool skyDepthNoted=false;
// skyDraw: a draw from before the starfield (black_hole_sky_draws, the galaxy's
// glow): it leaves near things out by reading the depth, so there the eye's
// depth buffer reads 0 (far, reversed) and any other eye-sized single-channel
// float view 3e38 (far, linear).
void drawWhole(ID3D11DeviceContext* ctx,Eye& e,uint64_t frame,BlackHoleReplay replay,ID3D11Resource* target,bool farT0,bool skyDraw=false){
    if(!replay || mode!=kShadow || !target)return;
    if(stepHides(bindingShaderHash(BindSlot::Vs),bindingShaderHash(BindSlot::Ps)))return;   // the step reached is left out of the hole's layers too
    Ptr<ID3D11Texture2D> tex;
    if(FAILED(target->QueryInterface(IID_PPV_ARGS(&tex))) || !ensureWhole(ctx,e,tex.Get()))return;
    {D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);if(!ensureFar(ctx,td.Width,td.Height))return;}
    if(e.wholeFrame!=frame){
        const FLOAT zero[4]={0,0,0,0};ctx->ClearRenderTargetView(e.wholeRtv.Get(),zero);
        e.wholeFrame=frame;
    }
    ID3D11RenderTargetView* grtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* gdsv=nullptr;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,&gdsv);
    constexpr UINT kViews=8;
    ID3D11ShaderResourceView* gsrv[kViews]{};ctx->PSGetShaderResources(0,kViews,gsrv);
    ID3D11ShaderResourceView* use[kViews]{};bool swapped=false;
    void* eyeDepthRes=nullptr;Ptr<ID3D11Resource> eyeDepthKeep;
    if(skyDraw && e.starDsv){e.starDsv->GetResource(&eyeDepthKeep);eyeDepthRes=eyeDepthKeep.Get();}
    char views[256]{};int at=0;
    for(UINT k=0;k<kViews;++k){
        use[k]=gsrv[k];
        bool depth=k==0 && farT0;
        if(!depth && gsrv[k] && e.depthRes){Ptr<ID3D11Resource> r;gsrv[k]->GetResource(&r);depth=r.Get()==e.depthRes;}
        if(depth){use[k]=state.farSrv.Get();swapped=true;continue;}
        if(!skyDraw || !gsrv[k])continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};gsrv[k]->GetDesc(&d);
        Ptr<ID3D11Resource> r;gsrv[k]->GetResource(&r);Ptr<ID3D11Texture2D> t;D3D11_TEXTURE2D_DESC td{};
        if(r && SUCCEEDED(r.As(&t)))t->GetDesc(&td);
        const char* how="kept";
        if(eyeDepthRes && r.Get()==eyeDepthRes){if(auto* f=farOfSize(ctx,td.Width,td.Height,0.0f)){use[k]=f;swapped=true;how="eye depth, far 0";}}
        else if((d.Format==DXGI_FORMAT_R32_FLOAT||d.Format==DXGI_FORMAT_R16_FLOAT) && d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D && td.Width==e.flareW && td.Height==e.flareH && e.flareW){
            if(auto* f=farOfSize(ctx,td.Width,td.Height)){use[k]=f;swapped=true;how="linear, far 3e38";}
        }
        at+=snprintf(views+at,sizeof(views)-at,"%s t%u %u %ux%u %s",at?",":"",k,unsigned(d.Format),td.Width,td.Height,how);
    }
    if(skyDraw && !skyDepthNoted){skyDepthNoted=true;
        Log::get().note("black hole: a draw from before the starfield into the whole sky (VS %016llX, PS %016llX): views%s%s.",(unsigned long long)bindingShaderHash(BindSlot::Vs),
            (unsigned long long)bindingShaderHash(BindSlot::Ps),at?" ":" none",views);}
    ID3D11RenderTargetView* w=e.wholeRtv.Get();
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&w,nullptr,1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    if(swapped)ctx->PSSetShaderResources(0,kViews,use);
    replay(ctx);
    ++state.wholeDraws;
    if(swapped)ctx->PSSetShaderResources(0,kViews,gsrv);
    for(auto* s:gsrv)if(s)s->Release();
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,gdsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    for(auto* r:grtv)if(r)r->Release();
    if(gdsv)gdsv->Release();
}
// The star's surface pass hides the star where its PS t0 (sampled at s2, at
// the screen position its VS computes) is nearer than the star. Its bindings:
// the depth copy, the sampler, the depth view, the target and the viewport.
void noteStarBindings(ID3D11DeviceContext* ctx){
    ID3D11ShaderResourceView* srv=nullptr;ctx->PSGetShaderResources(0,1,&srv);
    Ptr<ID3D11Resource> t0;if(srv){srv->GetResource(&t0);srv->Release();}
    ID3D11RenderTargetView* rtv=nullptr;ID3D11DepthStencilView* dsv=nullptr;ctx->OMGetRenderTargets(1,&rtv,&dsv);
    Ptr<ID3D11Resource> rt,ds;
    if(rtv){rtv->GetResource(&rt);rtv->Release();}
    if(dsv){dsv->GetResource(&ds);dsv->Release();}
    starBind.t0=t0.Get();starBind.dsv=ds.Get();
    if(starBind.starNotes>=4)return;
    ++starBind.starNotes;
    ID3D11SamplerState* s2=nullptr;ctx->PSGetSamplers(2,1,&s2);
    D3D11_SAMPLER_DESC sd{};if(s2){s2->GetDesc(&sd);s2->Release();}
    D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT vpn=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetViewports(&vpn,vp);
    char a[160],b[160],c[160];
    describeTex(t0.Get(),a,sizeof a);describeTex(ds.Get(),b,sizeof b);describeTex(rt.Get(),c,sizeof c);
    Log::get().note("black hole: the star's surface pass binds t0 %s, sampler s2 %s (filter 0x%X, address %u), depth view %s, target %s, viewport %.0f,%.0f %.0fx%.0f (%u viewports).",
        a,s2?"set":"none",unsigned(sd.Filter),unsigned(sd.AddressU),b,c,vpn?vp[0].TopLeftX:0.0f,vpn?vp[0].TopLeftY:0.0f,vpn?vp[0].Width:0.0f,vpn?vp[0].Height:0.0f,vpn);
}
// The star's surface pass's stencil test (its depth state and reference): the
// game masks the star out where the cockpit will be drawn, before the cockpit
// is in the eye's picture or depth. The shader repeats this test on the copy of
// the eye's stencil, so a bent ray never reads that cut-out as sky (b3 bhJet.zw).
void noteStarStencil(ID3D11DeviceContext* ctx){
    Ptr<ID3D11DepthStencilState> dss;UINT ref=0;ctx->OMGetDepthStencilState(&dss,&ref);
    D3D11_DEPTH_STENCIL_DESC dd{};if(dss)dss->GetDesc(&dd);
    const bool on=dss && dd.StencilEnable && dd.FrontFace.StencilFunc!=D3D11_COMPARISON_ALWAYS;
    starStencil.have=true;starStencil.enabled=on?1.0f:0.0f;
    starStencil.packed=float((ref&0xFFu)|(unsigned(dd.StencilReadMask)<<8)|(unsigned(dd.FrontFace.StencilFunc)<<16));
    if(!starStencil.noted){starStencil.noted=true;
        Log::get().note("black hole: the star's surface pass: stencil %s (reference 0x%02X, read mask 0x%02X, function %u front / %u back), depth %s (function %u); %s.",
            dss&&dd.StencilEnable?"on":"off",ref&0xFFu,unsigned(dd.StencilReadMask),unsigned(dd.FrontFace.StencilFunc),unsigned(dd.BackFace.StencilFunc),
            dss&&dd.DepthEnable?"tested":"not tested",unsigned(dd.DepthFunc),
            on?"a bent ray whose light comes from where this test fails reads the sky cache":"the eye's stencil is not used");}
    noteStarBindings(ctx);
}
enum Pass { kPlain=0, kAfterStar=1, kRecover=2, kFlares=3 };   // kFlares: the flare layer added back through the lens (ps_flares)
// Our draw (one instance per lens slot), everything it changes put back. With
// `e`, the starfield's constants and depth state come from the eye's copies,
// and after the star the star's depth copy is tested (kAfterStar) or the
// opaque part alone is drawn again over a late star pass (kRecover).
void issue(ID3D11DeviceContext* ctx,BlackHoleDrawInstanced draw,Eye* e,Pass pass){
    const bool recover=pass==kRecover;
    ID3D11PixelShader* pixel=state.ps.Get();
    // A re-cover copies the kept hide target when this frame's draw wrote it;
    // else it traces the opaque part again (BH_OCCLUDE), as before.
    const bool copyBack=recover && e && e->hideValid && e->hideSrv && state.psRecover;
    const bool withDepth=e && e->depth && pass!=kPlain && !copyBack;
    if(withDepth)pixel=(recover?state.psOcc:state.psDepth).Get();
    if(copyBack)pixel=state.psRecover.Get();
    // The flare layer: the whole eye (vs_main with BH_FULL), into the eye target
    // the flares were taken from, with the depth view they were drawn with.
    const bool flares=pass==kFlares;
    if(flares){
        if(!e || !state.vsFull || !state.psFlares || !e->flareSrv || !e->hideSrv || !e->lensSrv || !e->flareEyeRtv)return;
        pixel=state.psFlares.Get();
    }
    if(!pixel)return;
    // Shadow mode writes what hides the sky into the eye's hide target too (ps_mrt).
    const bool two=mode==kShadow && !recover && !flares && e && state.blendTwo && ensureHide(ctx,*e);
    const bool useCopies=e && pass!=kPlain;
    // The bent sky reads a copy of the eye's picture taken now; without one the
    // draw starts at vertex 4, which tells the shader to leave the sky alone.
    const bool withSky=e && !recover && !flares && mode==kShadow && state.sampler && copySky(ctx,*e);
    ID3D11Buffer* gcb[2]{};ID3D11DepthStencilState* gdss=nullptr;UINT gref=0;ID3D11ShaderResourceView* gsrv=nullptr;
    ID3D11Buffer* glook[2]{};
    const bool withLook=state.look!=nullptr;
    if(withLook){
        ctx->VSGetConstantBuffers(3,1,&glook[0]);ctx->PSGetConstantBuffers(3,1,&glook[1]);
        ID3D11Buffer* b=state.look.Get();ctx->VSSetConstantBuffers(3,1,&b);ctx->PSSetConstantBuffers(3,1,&b);
    }
    ID3D11ShaderResourceView* gsky=nullptr;ID3D11SamplerState* gsamp=nullptr;
    if(withSky){
        ctx->PSGetShaderResources(1,1,&gsky);ctx->PSGetSamplers(0,1,&gsamp);
        ID3D11ShaderResourceView* s=e->skySrv.Get();ctx->PSSetShaderResources(1,1,&s);
        ID3D11SamplerState* sp=state.sampler.Get();ctx->PSSetSamplers(0,1,&sp);
    }
    if(useCopies){
        ctx->VSGetConstantBuffers(0,2,gcb);ctx->OMGetDepthStencilState(&gdss,&gref);
        ID3D11Buffer* mine[2]={e->c0.Get(),e->c1.Get()};
        ctx->VSSetConstantBuffers(0,2,mine);ctx->OMSetDepthStencilState(e->dss.Get(),e->ref);
    }
    if(withDepth){ctx->PSGetShaderResources(0,1,&gsrv);ID3D11ShaderResourceView* d=e->depth.Get();ctx->PSSetShaderResources(0,1,&d);}
    ID3D11ShaderResourceView* gheld=nullptr;
    if(copyBack){ctx->PSGetShaderResources(2,1,&gheld);ID3D11ShaderResourceView* hs=e->hideSrv.Get();ctx->PSSetShaderResources(2,1,&hs);}
    ID3D11ShaderResourceView* gfl[2]{};ID3D11ShaderResourceView* glens=nullptr;ID3D11SamplerState* gfs=nullptr;
    D3D11_VIEWPORT gvp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT gvpn=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ID3D11RenderTargetView* grtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* gdsv=nullptr;
    if(flares){
        ctx->PSGetShaderResources(2,2,gfl);ctx->PSGetSamplers(0,1,&gfs);
        ID3D11ShaderResourceView* mine[2]={e->hideSrv.Get(),e->flareSrv.Get()};ctx->PSSetShaderResources(2,2,mine);
        ctx->PSGetShaderResources(5,1,&glens);ID3D11ShaderResourceView* ls=e->lensSrv.Get();ctx->PSSetShaderResources(5,1,&ls);
        ID3D11SamplerState* sp=state.sampler.Get();ctx->PSSetSamplers(0,1,&sp);
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,&gdsv);
        ctx->RSGetViewports(&gvpn,gvp);
        ID3D11RenderTargetView* eye=e->flareEyeRtv.Get();
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&eye,e->flareEyeDsv.Get(),1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        D3D11_VIEWPORT vp{0,0,float(e->flareW),float(e->flareH),0,1};ctx->RSSetViewports(1,&vp);
    }
    if(two){
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,&gdsv);
        const FLOAT zero[4]={0,0,0,0};ctx->ClearRenderTargetView(e->hideRtv.Get(),zero);ctx->ClearRenderTargetView(e->lensRtv.Get(),zero);
        ID3D11RenderTargetView* three[3]={grtv[0],e->hideRtv.Get(),e->lensRtv.Get()};
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(3,three,gdsv,3,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    }
    Ptr<ID3D11VertexShader> vs;ID3D11ClassInstance* vsc[256]{};UINT vsn=256;ctx->VSGetShader(&vs,vsc,&vsn);
    Ptr<ID3D11PixelShader> ps;ID3D11ClassInstance* psc[256]{};UINT psn=256;ctx->PSGetShader(&ps,psc,&psn);
    Ptr<ID3D11GeometryShader> gs;ID3D11ClassInstance* gsc[256]{};UINT gsn=256;ctx->GSGetShader(&gs,gsc,&gsn);
    Ptr<ID3D11InputLayout> layout;ctx->IAGetInputLayout(&layout);
    D3D11_PRIMITIVE_TOPOLOGY topo{};ctx->IAGetPrimitiveTopology(&topo);
    Ptr<ID3D11BlendState> blend;FLOAT factors[4]{};UINT mask=0;ctx->OMGetBlendState(&blend,factors,&mask);
    Ptr<ID3D11RasterizerState> raster;ctx->RSGetState(&raster);

    ctx->VSSetShader((flares?state.vsFull:state.vs).Get(),nullptr,0);
    ctx->PSSetShader(pixel,nullptr,0);
    ctx->GSSetShader(nullptr,nullptr,0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const FLOAT ones[4]={1,1,1,1};
    ctx->OMSetBlendState((two?state.blendTwo:mode==kMarker?state.blendOpaque:state.blendPremul).Get(),ones,0xFFFFFFFFu);
    ctx->RSSetState(state.raster.Get());
    // The sky cache: filled from this eye after the star (its depth copy says what
    // is near), then read by the draw where the eye's copy lacks the sky.
    ID3D11ShaderResourceView* gcache=nullptr;ID3D11ShaderResourceView* gz=nullptr;
    // The eye's depth buffer, copied now: what is near where a bent ray comes from (PS t6).
    const bool withZ=withSky && copyEyeDepth(ctx,*e);
    ID3D11ShaderResourceView* gzs=nullptr;
    // The whole sky, when this eye's sky layers were drawn into it this frame (PS t8).
    ID3D11ShaderResourceView* gwhole=nullptr;
    const bool withWhole=withSky && e->wholeSrv && e->wholeFrame==e->frame;
    if(withSky && !withWhole && pass!=kPlain)++tally.noWhole;
    if(withWhole){ctx->PSGetShaderResources(8,1,&gwhole);ID3D11ShaderResourceView* ws=e->wholeSrv.Get();ctx->PSSetShaderResources(8,1,&ws);}
    if(withZ){
        ctx->PSGetShaderResources(6,1,&gz);ID3D11ShaderResourceView* z=e->zcSrv.Get();ctx->PSSetShaderResources(6,1,&z);
        ctx->PSGetShaderResources(7,1,&gzs);ID3D11ShaderResourceView* zs=e->zsSrv.Get();ctx->PSSetShaderResources(7,1,&zs);
    }
    const bool withCache=withSky && ensureCache(ctx);
    if(withCache){
        // Filled from the whole sky only: the eye's picture holds the glow of a
        // ship's lights, which writes no depth, and the cache keeps what it gets
        // (flight 2026-12-14 13:03: a green light's ghost no hidden draw removed).
        if(withDepth && withWhole && pass==kAfterStar && state.vsCache && state.psCache){
            fillCache(ctx,draw,e->frame);
            ctx->VSSetShader(state.vs.Get(),nullptr,0);ctx->PSSetShader(pixel,nullptr,0);
            ctx->OMSetBlendState((two?state.blendTwo:state.blendPremul).Get(),ones,0xFFFFFFFFu);
        }
        ctx->PSGetShaderResources(4,1,&gcache);ID3D11ShaderResourceView* cs=state.cacheSrv.Get();ctx->PSSetShaderResources(4,1,&cs);
    }
    if(flares)draw(ctx,4,1,4u,0);
    else draw(ctx,4,2,withSky?0u:4u,0);
    ++state.injected;
    if(withCache){ctx->PSSetShaderResources(4,1,&gcache);if(gcache)gcache->Release();}
    if(withZ){ctx->PSSetShaderResources(6,1,&gz);if(gz)gz->Release();ctx->PSSetShaderResources(7,1,&gzs);if(gzs)gzs->Release();}
    if(withWhole){ctx->PSSetShaderResources(8,1,&gwhole);if(gwhole)gwhole->Release();}
    if(flares){
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,gdsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        for(auto* r:grtv)if(r)r->Release();
        if(gdsv)gdsv->Release();
        if(gvpn)ctx->RSSetViewports(gvpn,gvp);
        ctx->PSSetShaderResources(2,2,gfl);for(auto* s:gfl)if(s)s->Release();
        ctx->PSSetShaderResources(5,1,&glens);if(glens)glens->Release();
        ctx->PSSetSamplers(0,1,&gfs);if(gfs)gfs->Release();
    }
    if(two){
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,gdsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        for(auto* r:grtv)if(r)r->Release();
        if(gdsv)gdsv->Release();
        e->hideValid=true;
    }
    if(copyBack){ctx->PSSetShaderResources(2,1,&gheld);if(gheld)gheld->Release();}

    ctx->RSSetState(raster.Get());
    ctx->OMSetBlendState(blend.Get(),factors,mask);
    ctx->IASetPrimitiveTopology(topo);
    ctx->IASetInputLayout(layout.Get());
    ctx->GSSetShader(gs.Get(),gsc,gsn);
    ctx->PSSetShader(ps.Get(),psc,psn);
    ctx->VSSetShader(vs.Get(),vsc,vsn);
    for(UINT i=0;i<vsn;++i)if(vsc[i])vsc[i]->Release();
    for(UINT i=0;i<psn;++i)if(psc[i])psc[i]->Release();
    for(UINT i=0;i<gsn;++i)if(gsc[i])gsc[i]->Release();
    if(withDepth){ctx->PSSetShaderResources(0,1,&gsrv);if(gsrv)gsrv->Release();}
    if(withSky){ctx->PSSetShaderResources(1,1,&gsky);ctx->PSSetSamplers(0,1,&gsamp);if(gsky)gsky->Release();if(gsamp)gsamp->Release();}
    if(withLook){
        ctx->VSSetConstantBuffers(3,1,&glook[0]);ctx->PSSetConstantBuffers(3,1,&glook[1]);
        for(auto* b:glook)if(b)b->Release();
    }
    if(useCopies){
        ctx->OMSetDepthStencilState(gdss,gref);ctx->VSSetConstantBuffers(0,2,gcb);
        if(gdss)gdss->Release();
        for(auto* b:gcb)if(b)b->Release();
    }
}
void* boundTarget(ID3D11DeviceContext* ctx){
    ID3D11RenderTargetView* rtv=nullptr;ctx->OMGetRenderTargets(1,&rtv,nullptr);
    void* target=nullptr;
    if(rtv){Ptr<ID3D11Resource> res;rtv->GetResource(&res);target=res.Get();rtv->Release();}
    return target;
}
}
namespace detail{bool g_blackHoleWaiting=false;}

// After the game's starfield draw, its constants and depth state still bound.
// The shadow is drawn at once unless the companion star was drawn after the
// starfield in this eye in each of the last 16 frames: then copies of what it
// needs are kept and it is drawn after the fewest star passes any of those
// frames had (blackHoleAfterDraw), so a frame with fewer never goes without.
// The trace (experimental.black_hole_trace): every 5 s, in the eye the hole
// was just drawn into, the draws that follow it until the next frame or 120
// are seen. Tells which of the game's draws land over the hole after it (a
// neutron star's body, glare and beams, say), to cover or bend them too.
struct { ULONGLONG last=0; bool on=false; void* target=nullptr; uint64_t frame=0; int n=0,part=0; char text[1000]{}; size_t at=0; } trace;
void traceFlush(bool end,const char* why){
    if(trace.at)Log::get().note("black hole: trace frame %llu part %d%s%s: %s",(unsigned long long)trace.frame,trace.part,end?", end: ":"",end?why:"",trace.text);
    else if(end)Log::get().note("black hole: trace frame %llu part %d, end: %s",(unsigned long long)trace.frame,trace.part,why);
    ++trace.part;trace.at=0;trace.text[0]=0;
    if(end)trace.on=false;
}
void traceNote(ID3D11DeviceContext* ctx,uint64_t vs,char role,bool particle){
    const uint64_t ps=bindingShaderHash(BindSlot::Ps);
    const bool onEye=boundTarget(ctx)==trace.target;
    Ptr<ID3D11BlendState> bs;FLOAT f[4]{};UINT m=0;ctx->OMGetBlendState(&bs,f,&m);
    bool blended=false;if(bs){D3D11_BLEND_DESC d{};bs->GetDesc(&d);blended=d.RenderTarget[0].BlendEnable!=0;}
    ID3D11DepthStencilView* dsv=nullptr;ID3D11RenderTargetView* rtv=nullptr;ctx->OMGetRenderTargets(1,&rtv,&dsv);
    const bool depth=dsv!=nullptr;if(dsv)dsv->Release();if(rtv)rtv->Release();
    trace.at+=std::snprintf(trace.text+trace.at,sizeof(trace.text)-trace.at,"%s%c%016llX/%04X%s%s%s",trace.at?" ":"",
        role?role:(particle?'p':'-'),(unsigned long long)vs,unsigned(ps&0xFFFF),onEye?"*":"",blended?"+":"",depth?"d":"");
    if(++trace.n>=120){traceFlush(true,"120 draws");return;}
    if(trace.n%20==0)traceFlush(false,"");
}
void blackHoleEnd(ID3D11DeviceContext* ctx, BlackHoleDrawInstanced draw, uint64_t frame){
    unlensEnd(ctx);     // the game's own cb1 back before anything reads it
    if(!state.armed || !draw)return;
    state.armed=false;
    if(mode==kShadow && state.lookFrame!=frame){state.lookFrame=frame;updateLook(ctx);}
    Ptr<ID3D11Buffer> cb0,cb1;ctx->VSGetConstantBuffers(0,1,&cb0);ctx->VSGetConstantBuffers(1,1,&cb1);
    void* target=boundTarget(ctx);
    Eye* e=nullptr;
    bool now=true;
    if(mode==kShadow && cb0 && cb1 && (e=eyeFor(target,true))!=nullptr){
        if(e->pending)++tally.missed;   // last frame's wait never ended: nothing was drawn in this eye then
        const int prev=frame-e->frame<=1?e->seen:0;
        e->hist[e->histAt]=prev;e->histAt=(e->histAt+1)%kHist;if(e->histN<kHist)++e->histN;
        int fewest=prev;for(int k=0;k<e->histN;++k)fewest=e->hist[k]<fewest?e->hist[k]:fewest;
        e->last=fewest;
        memcpy(e->lastSeq,e->seq,sizeof(e->seq));
        e->seen=0;e->seqN=0;e->seq[0]=0;e->prevRole=0;e->frame=frame;e->pending=false;e->drawn=false;e->hideValid=false;
        starEye=e;
        e->copied=copyConstants(ctx,*e,cb0.Get(),cb1.Get());
        if(e->copied){
            e->dss.Reset();ctx->OMGetDepthStencilState(&e->dss,&e->ref);
            {ID3D11RenderTargetView* sr=nullptr;ID3D11DepthStencilView* sd=nullptr;ctx->OMGetRenderTargets(1,&sr,&sd);if(sr)sr->Release();e->starDsv.Reset();e->starDsv.Attach(sd);}
            D3D11_DEPTH_STENCIL_DESC dd{};if(e->dss)e->dss->GetDesc(&dd);
            e->dssTests=e->dss && dd.DepthEnable;
            if(!tally.dssNoted){tally.dssNoted=true;
                Log::get().note("black hole: the starfield's depth state: %s (function %u, writes %s); a cover copied back over a far pass %s.",
                    e->dss?(dd.DepthEnable?"tested":"not tested"):"the default",unsigned(dd.DepthFunc),dd.DepthWriteMask?"on":"off",
                    e->dssTests?"is tested against the game's depth buffer, so nearer things stay in front":"would not be tested, so the star's flares are left as drawn");}
        }
        if(e->last>0 && e->copied){e->pending=true;now=false;}
        detail::g_blackHoleWaiting=true;
    }
    if(now){issue(ctx,draw,e,kPlain);++tally.atStars;if(e){e->drawn=true;holeEye=e;}
        if(e && traceOn && !trace.on && GetTickCount64()-trace.last>=5000){
            trace.last=GetTickCount64();trace.on=true;trace.target=target;trace.frame=frame;trace.n=0;trace.part=0;trace.at=0;trace.text[0]=0;
        }}
    if(!state.noted){state.noted=true;Log::get().note("black hole: first draw on an eye target, after the game's starfield draw; game state restored after each.");}
    const ULONGLONG t=GetTickCount64();
    if(t-tally.lastLog>=60000){
        tally.lastLog=t;
        splitProbeLog(ctx);
        Log::get().note("black hole: draws at the starfield %llu, after the companion star %llu, waits that never ended %llu, re-covers after a late star pass %llu; eye waits for %d / %d passes, last frame's passes \"%s\" / \"%s\", depth copy %s / %s; solar flare draws %llu, on an eye target %llu, into the flare layer %llu (layer added back %llu, lost to a frame's end %llu), else covered again over the hole %llu, skipped without a depth buffer %llu; sky cache fills %llu; listed far draws %llu, into the flare layer %llu; other far draws before the hole into the whole sky %llu; draws before the starfield into it %llu; listed far draws reading far depth %llu; far-depth draws %llu; glow draws with no depth view %llu; glow draws from the whole sky %llu (left as they are %llu); hole draws without this frame's whole sky %llu; glare split by distance %llu, near lights drawn unbent %llu, split with no light depth %llu; scene masks %llu, scene views with no depth to mask by %llu.",
            tally.atStars,tally.afterStar,tally.missed,tally.recovers,eyes[0].last,eyes[1].last,eyes[0].lastSeq,eyes[1].lastSeq,
            eyes[0].depth?"held":"none",eyes[1].depth?"held":"none",tally.flares,tally.flaresOnEye,tally.flareLayered,tally.flareAdded,tally.flareMissed,tally.flareRecovers,tally.flareNoDepth,state.cacheFills,tally.farDraws,tally.farLayered,tally.beforeHole,tally.skyBefore,tally.farDepthSwaps,tally.farDepthUpstream,tally.glowNoDepth,tally.glowWhole,tally.glowWholeRefused,tally.noWhole,splitClamps,splitUnbent,splitNoDepth,sceneMasks,sceneMaskNoDepth);
    }
    if(cb0 && cb1 && mode==kMarker)probeConstants(ctx,cb0.Get(),cb1.Get(),target);   // the camera registers: a marker check's, not every flight's
}
// The star's solar flare billboards (particle_fix.cpp kFlareVs): drawn after
// the hole, far behind it, and tested only against what is nearer.
constexpr uint64_t kSolarFlareVs=0x06DFDD62A0DF8791ull;
// What the game draws after the star's flares, once every 30 s in one eye:
// the draws that follow the first flare until 40 are seen or the eye's next
// starfield, each as its shader (low 16 bits), F for a flare, * when it draws
// into that eye. Says where a layer of the flares could be bent and added.
struct { ULONGLONG last=0; bool on=false; void* target=nullptr; uint64_t frame=0; int n=0; int flares=0; char text[900]{}; size_t at=0; } order;
void orderFlush(const char* why){
    if(!order.on)return;
    order.on=false;
    Log::get().note("black hole: draws after the first solar flare in an eye (frame %llu, %d flares among them; %s): %s.",
        (unsigned long long)order.frame,order.flares,why,order.text);
}
void orderNote(uint64_t vs,bool flare,bool onEye){
    if(!order.on)return;
    if(order.at+24<sizeof(order.text))
        order.at+=std::snprintf(order.text+order.at,sizeof(order.text)-order.at,"%s%s%04X%s",order.n?" ":"",flare?"F":"",unsigned(vs&0xFFFF),onEye?"*":"");
    ++order.n;if(flare)++order.flares;
    if(order.n>=40)orderFlush("40 draws");
}
uint64_t g_particleVs=0;   // blackHoleNoteParticleVs: the draw in flight, taken by the next blackHoleAfterDraw
// A flare draw sent into the eye's flare layer: what to put back after it.
struct {
    bool on=false;Eye* e=nullptr;
    ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* dsv=nullptr;
    Ptr<ID3D11BlendState> blend;FLOAT factors[4]{};UINT mask=0;
    bool listed=false;   // a listed far draw (black_hole_far_draws), not a solar flare
    ID3D11ShaderResourceView* gameSrv[8]{};bool srvSwapped=false;   // its PS views, when its linear depth was swapped for the far one
} redirect;
// The layer's blend, from the flare's own: its colour blend kept; its alpha
// made the coverage when the flare blends over (1 - source alpha), else kept
// at zero so the layer adds light.
struct { ID3D11BlendState* from=nullptr;Ptr<ID3D11BlendState> to; } blendCache[4];
unsigned blendNext=0;bool blendNoted=false;
ID3D11BlendState* layerBlend(ID3D11DeviceContext* ctx,ID3D11BlendState* game){
    for(auto& c:blendCache)if(c.to && c.from==game)return c.to.Get();
    D3D11_BLEND_DESC d{};
    if(game)game->GetDesc(&d);
    else d.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
    auto& r=d.RenderTarget[0];
    if(!blendNoted){blendNoted=true;
        Log::get().note("black hole: the star's flares blend %s (source %u, destination %u, op %u); they are drawn into a layer of their own and added back through the lens.",
            r.BlendEnable?"on":"off",unsigned(r.SrcBlend),unsigned(r.DestBlend),unsigned(r.BlendOp));}
    const bool over=r.BlendEnable && r.DestBlend==D3D11_BLEND_INV_SRC_ALPHA;
    if(!r.BlendEnable){r.BlendEnable=TRUE;r.SrcBlend=D3D11_BLEND_ONE;r.DestBlend=D3D11_BLEND_ZERO;r.BlendOp=D3D11_BLEND_OP_ADD;}
    r.SrcBlendAlpha=over?D3D11_BLEND_ONE:D3D11_BLEND_ZERO;r.DestBlendAlpha=over?D3D11_BLEND_INV_SRC_ALPHA:D3D11_BLEND_ONE;
    r.BlendOpAlpha=D3D11_BLEND_OP_ADD;r.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
    d.IndependentBlendEnable=FALSE;d.AlphaToCoverageEnable=FALSE;
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return nullptr;
    auto& slot=blendCache[blendNext++%4];slot.to.Reset();slot.from=nullptr;
    if(FAILED(dev->CreateBlendState(&d,&slot.to)))return nullptr;
    slot.from=game;return slot.to.Get();
}
bool ensureFlare(ID3D11DeviceContext* ctx,Eye& e,ID3D11RenderTargetView* eyeRtv){
    if(e.flareFailed || !eyeRtv)return false;
    D3D11_RENDER_TARGET_VIEW_DESC vd{};eyeRtv->GetDesc(&vd);
    Ptr<ID3D11Resource> res;eyeRtv->GetResource(&res);Ptr<ID3D11Texture2D> tex;
    if(!res || FAILED(res.As(&tex)))return false;
    D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);
    UINT mip=vd.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D?vd.Texture2D.MipSlice:vd.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DARRAY?vd.Texture2DArray.MipSlice:0;
    if(td.SampleDesc.Count!=1){e.flareFailed=true;return false;}
    const UINT w=(std::max)(1u,td.Width>>mip),h=(std::max)(1u,td.Height>>mip);
    if(!e.flare || e.flareW!=w || e.flareH!=h){
        e.flare.Reset();e.flareRtv.Reset();e.flareSrv.Reset();
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return false;
        D3D11_TEXTURE2D_DESC cd{};cd.Width=w;cd.Height=h;cd.MipLevels=1;cd.ArraySize=1;cd.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        cd.SampleDesc.Count=1;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(dev->CreateTexture2D(&cd,nullptr,&e.flare)) || FAILED(dev->CreateRenderTargetView(e.flare.Get(),nullptr,&e.flareRtv)) ||
           FAILED(dev->CreateShaderResourceView(e.flare.Get(),nullptr,&e.flareSrv))){
            e.flare.Reset();e.flareRtv.Reset();e.flareSrv.Reset();e.flareFailed=true;
            Log::get().note("black hole: no flare layer (%ux%u); the star's flares are covered where the hole hides the sky, not bent.",w,h);
            return false;
        }
        e.flareW=w;e.flareH=h;e.flareFrame=~0ull;
    }
    return true;
}
// Before a particle billboard draw (vscreen, ahead of the billboard fix's
// swap): the game's shader noted, and a star's flare drawn over a hole this
// frame is sent into the eye's flare layer instead of the eye.
bool g_skyOffered=false;   // set by blackHoleSkyDrawn, taken by the same draw's blackHoleAfterDraw: a sky layer is not drawn into the whole sky twice
void blackHoleSkyDrawn(ID3D11DeviceContext* ctx,uint64_t frame,BlackHoleReplay replay){
    g_skyOffered=true;
    if(!ctx || !replay || mode!=kShadow || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    ID3D11RenderTargetView* rtv=nullptr;ctx->OMGetRenderTargets(1,&rtv,nullptr);
    if(!rtv)return;
    Ptr<ID3D11Resource> targetRes;rtv->GetResource(&targetRes);rtv->Release();
    Eye* e=eyeFor(targetRes.Get(),false);   // the eyes are known from their starfield draws: other targets keep their sky
    if(!e)return;
    drawWhole(ctx,*e,frame,replay,targetRes.Get(),false);
}
// The split (black_hole_far_split): its own small shaders (not hot-reloaded).
constexpr char kSplitHlsl[]=
    "Texture2D<float> gameDepth:register(t0);Texture2D<float> limit:register(t1);\n"
    "float4 vs_tri(uint id:SV_VertexID):SV_Position{float2 u=float2((id<<1)&2,id&2);return float4(u*float2(2,-2)+float2(-1,1),0,1);}\n"
    "float ps_clamp(float4 p:SV_Position):SV_Target{int3 q=int3(p.xy,0);return min(gameDepth.Load(q),limit.Load(int3(0,0,0)));}\n";
struct {
    Ptr<ID3D11VertexShader> vs;Ptr<ID3D11PixelShader> ps;bool failed=false;
    Ptr<ID3D11Texture2D> tex;Ptr<ID3D11RenderTargetView> rtv;Ptr<ID3D11ShaderResourceView> srv;UINT w=0,h=0;
    Ptr<ID3D11BlendState> sub;ID3D11BlendState* subFrom=nullptr;   // the layer's blend, reverse-subtracting
    bool pending=false;Eye* e=nullptr;Ptr<ID3D11BlendState> layerBlend;   // set at redirectEnd for the next blackHoleAfterDraw
    bool noted=false;
    // The lights' distances measured (diagnostic): the draw issued again with no
    // target through min(depth, each distance in turn), samples counted.
    Ptr<ID3D11Query> q[9];bool busy[9]{};unsigned long long samples[9]{},draws[9]{};int next=0;
    Ptr<ID3D11Texture2D> junk;Ptr<ID3D11RenderTargetView> junkRtv;UINT junkW=0,junkH=0;   // the probe's target: with none bound the counts were not to be trusted (flight 21:42)
} split;
constexpr float kSplitProbeM[9]={0.0f,10.0f,100.0f,1.0e3f,1.0e4f,1.0e5f,1.0e6f,1.0e7f,1.0e9f};   // slot 0: the game's own depth
void splitPoll(ID3D11DeviceContext* ctx){
    for(int k=0;k<9;++k){
        if(!split.busy[k] || !split.q[k])continue;
        UINT64 n=0;
        if(ctx->GetData(split.q[k].Get(),&n,sizeof n,D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK){split.samples[k]+=n;++split.draws[k];split.busy[k]=false;}
    }
}
void splitProbeLog(ID3D11DeviceContext* ctx){
    splitPoll(ctx);
    if(!split.draws[0])return;
    char b[512]{};int at=0;
    for(int k=0;k<9;++k)at+=snprintf(b+at,sizeof(b)-at,"%s%s%g m %.0f",k?", ":"",k?"":"all (game depth) ",double(kSplitProbeM[k]),split.draws[k]?double(split.samples[k])/double(split.draws[k]):-1.0);
    Log::get().note("black hole: glare samples a draw, lights nearer than: %s.",b);
}
// One full-screen triangle with our pixel shader into rt (w x h), reading
// in[0..n) (n <= 4) at PS t0..; the game's state around it put back.
void fullPass(ID3D11DeviceContext* ctx,ID3D11PixelShader* ps,ID3D11RenderTargetView* rt,UINT w,UINT h,ID3D11ShaderResourceView* const* in,UINT n){
    // The game's state around one full-screen triangle.
    Ptr<ID3D11VertexShader> gvs;Ptr<ID3D11PixelShader> gps;Ptr<ID3D11GeometryShader> ggs;Ptr<ID3D11HullShader> ghs;Ptr<ID3D11DomainShader> gds;
    ID3D11ClassInstance* vci[256]{};ID3D11ClassInstance* pci[256]{};ID3D11ClassInstance* gci[256]{};UINT vcn=256,pcn=256,gcn=256;
    ctx->VSGetShader(&gvs,vci,&vcn);ctx->PSGetShader(&gps,pci,&pcn);ctx->GSGetShader(&ggs,gci,&gcn);ctx->HSGetShader(&ghs,nullptr,nullptr);ctx->DSGetShader(&gds,nullptr,nullptr);
    Ptr<ID3D11InputLayout> gil;ctx->IAGetInputLayout(&gil);D3D11_PRIMITIVE_TOPOLOGY gtp{};ctx->IAGetPrimitiveTopology(&gtp);
    Ptr<ID3D11RasterizerState> grs;ctx->RSGetState(&grs);
    D3D11_VIEWPORT gvp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT gvpn=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;ctx->RSGetViewports(&gvpn,gvp);
    Ptr<ID3D11BlendState> gbs;FLOAT gbf[4]{};UINT gbm=0;ctx->OMGetBlendState(&gbs,gbf,&gbm);
    Ptr<ID3D11DepthStencilState> gdss;UINT gref=0;ctx->OMGetDepthStencilState(&gdss,&gref);
    ID3D11RenderTargetView* grtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* gdsv=nullptr;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,&gdsv);
    ID3D11ShaderResourceView* gsrv[4]{};ctx->PSGetShaderResources(0,n,gsrv);
    ctx->VSSetShader(split.vs.Get(),nullptr,0);ctx->PSSetShader(ps,nullptr,0);ctx->GSSetShader(nullptr,nullptr,0);
    ctx->HSSetShader(nullptr,nullptr,0);ctx->DSSetShader(nullptr,nullptr,0);
    ctx->IASetInputLayout(nullptr);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->RSSetState(nullptr);D3D11_VIEWPORT vp{0,0,float(w),float(h),0,1};ctx->RSSetViewports(1,&vp);
    ctx->OMSetBlendState(nullptr,nullptr,0xFFFFFFFFu);ctx->OMSetDepthStencilState(nullptr,0);
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&rt,nullptr,1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    ctx->PSSetShaderResources(0,n,in);
    ctx->Draw(3,0);
    ctx->PSSetShaderResources(0,n,gsrv);for(auto* v:gsrv)if(v)v->Release();
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,gdsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    for(auto* v:grtv)if(v)v->Release();
    if(gdsv)gdsv->Release();
    ctx->OMSetDepthStencilState(gdss.Get(),gref);ctx->OMSetBlendState(gbs.Get(),gbf,gbm);
    if(gvpn)ctx->RSSetViewports(gvpn,gvp);
    ctx->RSSetState(grs.Get());ctx->IASetPrimitiveTopology(gtp);ctx->IASetInputLayout(gil.Get());
    ctx->HSSetShader(ghs.Get(),nullptr,0);ctx->DSSetShader(gds.Get(),nullptr,0);
    ctx->GSSetShader(ggs.Get(),gci,gcn);ctx->PSSetShader(gps.Get(),pci,pcn);ctx->VSSetShader(gvs.Get(),vci,vcn);
    for(UINT i=0;i<vcn;++i)if(vci[i])vci[i]->Release();
    for(UINT i=0;i<pcn;++i)if(pci[i])pci[i]->Release();
    for(UINT i=0;i<gcn;++i)if(gci[i])gci[i]->Release();
}
// min(the game's linear depth at VS t0, the split distance), the depth's size. Null when it cannot be made.
ID3D11ShaderResourceView* splitClamp(ID3D11DeviceContext* ctx,ID3D11ShaderResourceView* game,float limitM){
    if(split.failed || !game)return nullptr;
    Ptr<ID3D11Resource> r;game->GetResource(&r);Ptr<ID3D11Texture2D> t;
    if(!r || FAILED(r.As(&t)))return nullptr;
    D3D11_TEXTURE2D_DESC gd{};t->GetDesc(&gd);
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return nullptr;
    if(!split.vs){
        split.vs.Attach(shaderSwapCompileVs(ctx,kSplitHlsl,sizeof(kSplitHlsl)-1,"vs_tri","black_hole_split_vs",nullptr,"black hole"));
        split.ps.Attach(shaderSwapCompilePs(ctx,kSplitHlsl,sizeof(kSplitHlsl)-1,"ps_clamp","black_hole_split_ps",nullptr,"black hole"));
        if(!split.vs || !split.ps){split.failed=true;Log::get().note("black hole: the split's shaders did not compile: the listed glare is bent whole.");return nullptr;}
    }
    if(!split.rtv || split.w!=gd.Width || split.h!=gd.Height){
        split.tex.Reset();split.rtv.Reset();split.srv.Reset();
        D3D11_TEXTURE2D_DESC td{};td.Width=gd.Width;td.Height=gd.Height;td.MipLevels=1;td.ArraySize=1;td.Format=DXGI_FORMAT_R32_FLOAT;
        td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(dev->CreateTexture2D(&td,nullptr,&split.tex)) || FAILED(dev->CreateRenderTargetView(split.tex.Get(),nullptr,&split.rtv)) ||
           FAILED(dev->CreateShaderResourceView(split.tex.Get(),nullptr,&split.srv))){
            split.tex.Reset();split.rtv.Reset();split.srv.Reset();split.failed=true;
            Log::get().note("black hole: no split depth (%ux%u): the listed glare is bent whole.",gd.Width,gd.Height);return nullptr;
        }
        split.w=gd.Width;split.h=gd.Height;
    }
    ID3D11ShaderResourceView* lim=farOfSize(ctx,1,1,limitM);
    if(!lim)return nullptr;
    if(!split.noted){split.noted=true;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};game->GetDesc(&vd);
        Log::get().note("black hole: the glare's light depth (VS t0) is %ux%u format %u (view %u); read through min(depth, %g m), only nearer lights show.",
            gd.Width,gd.Height,unsigned(gd.Format),unsigned(vd.Format),double(farSplitM));}
    ID3D11ShaderResourceView* in[2]={game,lim};
    fullPass(ctx,split.ps.Get(),split.rtv.Get(),gd.Width,gd.Height,in,2);
    ++splitClamps;
    return split.srv.Get();
}
// The scene the jets' passes read, with what is near taken out
// (black_hole_scene_mask_m): where the eye's linear depth is nearer than that
// distance (the cockpit, the ship), the whole sky instead; elsewhere the
// game's own picture, the jets in it.
constexpr char kMaskHlsl[]=
    "Texture2D<float3> sceneIn:register(t0);Texture2D<float3> wholeIn:register(t1);Texture2D<float> depthIn:register(t2);Texture2D<float> maskLimit:register(t3);\n"
    "float4 ps_mask(float4 p:SV_Position):SV_Target{int3 q=int3(p.xy,0);return float4(depthIn.Load(q)<maskLimit.Load(int3(0,0,0))?wholeIn.Load(q):sceneIn.Load(q),1);}\n";
struct {
    Ptr<ID3D11PixelShader> ps;bool failed=false;
    Ptr<ID3D11Texture2D> tex;Ptr<ID3D11RenderTargetView> rtv;Ptr<ID3D11ShaderResourceView> srv;UINT w=0,h=0;
    bool noted=false;
} sceneMask;
// The masked scene for one draw's view, or null (the caller keeps the game's).
ID3D11ShaderResourceView* maskedScene(ID3D11DeviceContext* ctx,ID3D11ShaderResourceView* scene,ID3D11ShaderResourceView* whole,ID3D11ShaderResourceView* depth,UINT w,UINT h){
    if(sceneMask.failed || !scene || !whole || !depth || sceneMaskM<=0.0f)return nullptr;
    if(!split.vs)split.vs.Attach(shaderSwapCompileVs(ctx,kSplitHlsl,sizeof(kSplitHlsl)-1,"vs_tri","black_hole_split_vs",nullptr,"black hole"));
    if(!sceneMask.ps)sceneMask.ps.Attach(shaderSwapCompilePs(ctx,kMaskHlsl,sizeof(kMaskHlsl)-1,"ps_mask","black_hole_mask_ps",nullptr,"black hole"));
    if(!split.vs || !sceneMask.ps){sceneMask.failed=true;Log::get().note("black hole: the scene mask's shaders did not compile: the jets' scene is left as it is.");return nullptr;}
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return nullptr;
    if(!sceneMask.rtv || sceneMask.w!=w || sceneMask.h!=h){
        sceneMask.tex.Reset();sceneMask.rtv.Reset();sceneMask.srv.Reset();
        D3D11_TEXTURE2D_DESC td{};td.Width=w;td.Height=h;td.MipLevels=1;td.ArraySize=1;td.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(dev->CreateTexture2D(&td,nullptr,&sceneMask.tex)) || FAILED(dev->CreateRenderTargetView(sceneMask.tex.Get(),nullptr,&sceneMask.rtv)) ||
           FAILED(dev->CreateShaderResourceView(sceneMask.tex.Get(),nullptr,&sceneMask.srv))){
            sceneMask.tex.Reset();sceneMask.rtv.Reset();sceneMask.srv.Reset();sceneMask.failed=true;
            Log::get().note("black hole: no scene mask (%ux%u): the jets' scene is left as it is.",w,h);return nullptr;
        }
        sceneMask.w=w;sceneMask.h=h;
    }
    ID3D11ShaderResourceView* lim=farOfSize(ctx,1,1,sceneMaskM);
    if(!lim)return nullptr;
    // Our draw needs the game's vertex stage out of the way: split.vs.
    ID3D11ShaderResourceView* in[4]={scene,whole,depth,lim};
    fullPass(ctx,sceneMask.ps.Get(),sceneMask.rtv.Get(),w,h,in,4);
    ++sceneMasks;
    return sceneMask.srv.Get();
}
// The layer's blend, reverse-subtracting: what the near lights added taken back out.
ID3D11BlendState* splitSubtract(ID3D11DeviceContext* ctx,ID3D11BlendState* from){
    if(!from)return nullptr;
    if(split.sub && split.subFrom==from)return split.sub.Get();
    D3D11_BLEND_DESC d{};from->GetDesc(&d);
    d.RenderTarget[0].BlendOp=D3D11_BLEND_OP_REV_SUBTRACT;d.RenderTarget[0].BlendOpAlpha=D3D11_BLEND_OP_REV_SUBTRACT;
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);split.sub.Reset();split.subFrom=nullptr;
    if(!dev || FAILED(dev->CreateBlendState(&d,&split.sub)))return nullptr;
    split.subFrom=from;return split.sub.Get();
}
// After the listed draw went into the layer (blackHoleAfterDraw, the game's state
// back): issued again reading the clamped depth, once into the layer subtracting,
// once into the game's own target as the game drew it.
void splitNear(ID3D11DeviceContext* ctx,BlackHoleReplay replay){
    Eye* e=split.e;split.e=nullptr;
    Ptr<ID3D11BlendState> lb=std::move(split.layerBlend);
    if(!replay || !e || !e->flareRtv)return;
    ID3D11ShaderResourceView* g0=nullptr;ctx->VSGetShaderResources(0,1,&g0);
    if(!g0){++splitNoDepth;return;}
    ID3D11ShaderResourceView* c=splitClamp(ctx,g0,farSplitM);
    if(!c){g0->Release();return;}
    ctx->VSSetShaderResources(0,1,&c);
    if(ID3D11BlendState* sb=splitSubtract(ctx,lb.Get())){
        ID3D11RenderTargetView* grtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* gdsv=nullptr;
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,&gdsv);
        Ptr<ID3D11BlendState> gbs;FLOAT gbf[4]{};UINT gbm=0;ctx->OMGetBlendState(&gbs,gbf,&gbm);
        ID3D11RenderTargetView* layer=e->flareRtv.Get();
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&layer,nullptr,1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetBlendState(sb,gbf,gbm);
        replay(ctx);
        ctx->OMSetBlendState(gbs.Get(),gbf,gbm);
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,gdsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        for(auto* v:grtv)if(v)v->Release();
        if(gdsv)gdsv->Release();
        replay(ctx);   // into the eye, unbent
        ++splitUnbent;
        // The probe: one distance a draw, into a target of ours nothing reads.
        splitPoll(ctx);
        const int k=split.next;split.next=(split.next+1)%9;
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);
        if(!split.q[k] && dev){D3D11_QUERY_DESC qd{D3D11_QUERY_OCCLUSION,0};dev->CreateQuery(&qd,&split.q[k]);}
        ID3D11ShaderResourceView* pc=k==0?g0:splitClamp(ctx,g0,kSplitProbeM[k]);
        if(split.q[k] && !split.busy[k] && pc){
            ctx->VSSetShaderResources(0,1,&pc);
            ID3D11RenderTargetView* grtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* gdsv=nullptr;
            ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,&gdsv);
            ID3D11RenderTargetView* none[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
            D3D11_TEXTURE2D_DESC ed{};
            if(grtv[0]){Ptr<ID3D11Resource> r;grtv[0]->GetResource(&r);Ptr<ID3D11Texture2D> t;if(r && SUCCEEDED(r.As(&t)))t->GetDesc(&ed);}
            if(ed.Width && (!split.junkRtv || split.junkW!=ed.Width || split.junkH!=ed.Height) && dev){
                split.junk.Reset();split.junkRtv.Reset();
                D3D11_TEXTURE2D_DESC td{};td.Width=ed.Width;td.Height=ed.Height;td.MipLevels=1;td.ArraySize=1;td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
                td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_RENDER_TARGET;
                if(SUCCEEDED(dev->CreateTexture2D(&td,nullptr,&split.junk)) && SUCCEEDED(dev->CreateRenderTargetView(split.junk.Get(),nullptr,&split.junkRtv))){split.junkW=ed.Width;split.junkH=ed.Height;}
                else{split.junk.Reset();split.junkRtv.Reset();}
            }
            none[0]=split.junkRtv.Get();
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,none,nullptr,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
            ctx->Begin(split.q[k].Get());split.busy[k]=true;
            replay(ctx);
            ctx->End(split.q[k].Get());
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,grtv,gdsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
            for(auto* v:grtv)if(v)v->Release();
            if(gdsv)gdsv->Release();
        }
    }
    ctx->VSSetShaderResources(0,1,&g0);g0->Release();
}
// The draw about to be issued into the flare layer instead of the eye, when it
// lands in an eye after the hole this frame; redirectEnd puts the eye back.
void redirectBegin(ID3D11DeviceContext* ctx,uint64_t frame,bool listed){
    ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* dsv=nullptr;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rtv,&dsv);
    auto drop=[&]{for(auto*& r:rtv)if(r){r->Release();r=nullptr;}if(dsv){dsv->Release();dsv=nullptr;}};
    void* target=nullptr;
    if(rtv[0]){Ptr<ID3D11Resource> res;rtv[0]->GetResource(&res);target=res.Get();}
    Eye* e=eyeFor(target,false);
    // A listed far draw into a target of the eye's size that is not the eye
    // (a layer the game adds to the eye later): bent with the eye whose hole
    // was just drawn, and added back into that target.
    if(!e && listed && holeEye && holeEye->hide && rtv[0]){
        Ptr<ID3D11Resource> res;rtv[0]->GetResource(&res);Ptr<ID3D11Texture2D> tex;D3D11_TEXTURE2D_DESC td{},hd{};
        holeEye->hide->GetDesc(&hd);
        if(res && SUCCEEDED(res.As(&tex))){tex->GetDesc(&td);
            if(td.Width==hd.Width && td.Height==hd.Height){
                e=holeEye;
                if(!offEyeNoted){offEyeNoted=true;Log::get().note("black hole: a listed far draw (VS %016llX) goes into a %ux%u target (format %u) that is not an eye: bent with the eye whose hole was just drawn.",
                    (unsigned long long)bindingShaderHash(BindSlot::Vs),td.Width,td.Height,unsigned(td.Format));}
            }
        }
    }
    // A listed far draw may have no depth buffer (a full-screen pass): the layer goes back untested.
    if(!e || e->frame!=frame || !e->drawn || !e->copied || !e->hideValid || (!listed && (!e->dssTests || !dsv)) ||
       !state.vsFull || !state.psFlares || !state.sampler || !ensureFlare(ctx,*e,rtv[0])){drop();return;}
    Ptr<ID3D11BlendState> gb;FLOAT f[4]{};UINT m=0;ctx->OMGetBlendState(&gb,f,&m);
    ID3D11BlendState* lb=layerBlend(ctx,gb.Get());
    if(!lb){drop();return;}
    split.pending=listed && farSplitN && farSplitBound();
    if(split.pending){split.e=e;split.layerBlend=lb;}
    if(e->flareFrame!=frame){const FLOAT zero[4]={0,0,0,0};ctx->ClearRenderTargetView(e->flareRtv.Get(),zero);e->flareFrame=frame;}
    // A listed far draw (the neutron star's jets and glare, full-screen passes)
    // goes into the layer with no depth view: the game's depth would cut the
    // shapes of near things out of it, and the lens would move those holes
    // off the things. The layer goes back tested against the starfield's depth
    // view instead, so near things stay in front.
    e->flareEyeRtv=rtv[0];e->flareEyeDsv=listed?e->starDsv.Get():dsv;
    if(listed && !redirectNoted){
        redirectNoted=true;
        Ptr<ID3D11DepthStencilState> ds;UINT dr=0;ctx->OMGetDepthStencilState(&ds,&dr);D3D11_DEPTH_STENCIL_DESC dd{};if(ds)ds->GetDesc(&dd);
        char views[256]{};int at=0;
        ID3D11ShaderResourceView* sv[8]{};ctx->PSGetShaderResources(0,8,sv);
        for(int k=0;k<8;++k){
            unsigned fmt=0;if(sv[k]){D3D11_SHADER_RESOURCE_VIEW_DESC d{};sv[k]->GetDesc(&d);fmt=unsigned(d.Format);sv[k]->Release();}
            at+=snprintf(views+at,sizeof(views)-at,"%s t%d %u",k?",":"",k,fmt);
        }
        Log::get().note("black hole: a listed far draw (VS %016llX, PS %016llX) into the layer without its depth view (%s; depth test %s, function %u, stencil %s); its views:%s; back tested against the starfield's depth view (%s).",
            (unsigned long long)bindingShaderHash(BindSlot::Vs),(unsigned long long)bindingShaderHash(BindSlot::Ps),dsv?"it had one":"it had none",
            dd.DepthEnable?"on":"off",unsigned(dd.DepthFunc),dd.StencilEnable?"on":"off",views,e->starDsv?"held":"none");
    }
    redirect.on=true;redirect.e=e;redirect.listed=listed;
    for(int k=0;k<D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;++k)redirect.rtv[k]=rtv[k];
    redirect.dsv=dsv;redirect.blend=gb;memcpy(redirect.factors,f,sizeof(f));redirect.mask=m;
    ID3D11RenderTargetView* layer=e->flareRtv.Get();
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&layer,listed?nullptr:dsv,1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    // Its linear depth (an eye-sized R32_FLOAT view, t0 for the jets' pass)
    // read as far everywhere: the pass cuts near things out by reading it, not
    // by a depth test.
    if(listed){
        ID3D11ShaderResourceView* sv[8]{};ctx->PSGetShaderResources(0,8,sv);
        ID3D11ShaderResourceView* use[8]{};bool any=false;
        for(int k=0;k<8;++k){
            use[k]=sv[k];if(!sv[k])continue;
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};sv[k]->GetDesc(&d);
            if(d.Format!=DXGI_FORMAT_R32_FLOAT || d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D)continue;
            Ptr<ID3D11Resource> r;sv[k]->GetResource(&r);Ptr<ID3D11Texture2D> t;
            if(!r || FAILED(r.As(&t)))continue;
            D3D11_TEXTURE2D_DESC td{};t->GetDesc(&td);
            if(td.Width!=e->flareW || td.Height!=e->flareH || !ensureFar(ctx,td.Width,td.Height))continue;
            use[k]=state.farSrv.Get();any=true;
        }
        if(any){ctx->PSSetShaderResources(0,8,use);memcpy(redirect.gameSrv,sv,sizeof sv);redirect.srvSwapped=true;++tally.farDepthSwaps;}
        else for(auto* v:sv)if(v)v->Release();
    }
    ctx->OMSetBlendState(lb,f,m);
}
void blackHoleNoteParticleVs(ID3D11DeviceContext* ctx,uint64_t vs,uint64_t frame){
    g_particleVs=vs;
    const bool listed=vs!=kSolarFlareVs && farDraw(vs);
    if((vs!=kSolarFlareVs && !listed) || mode!=kShadow || !ctx || redirect.on || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    redirectBegin(ctx,frame,listed);
}
struct { bool on=false; Ptr<ID3D11BlendState> game; FLOAT f[4]{}; UINT m=0; ID3D11BlendState* from=nullptr; Ptr<ID3D11BlendState> none; } hiding;
// In the hide cycle, FFFFFFFFFFFFFFFF stands for every indirect draw.
constexpr uint64_t kAllIndirect=~0ull;
// Auto hide cycle: a draw into a target that is not an eye, after the hole
// was drawn this frame, adds its vertex shader to the cycle (logged once).
void autoCycleNote(ID3D11DeviceContext* ctx,uint64_t frame,bool indirect,uint64_t vs,uint64_t key,void* target){
    if(!target || hideCycle.n>=32)return;
    if(hideCycle.eyePs?!eyeFor(target,false):(!hideCycle.byPs && eyeFor(target,false)))return;
    if(hideCycle.byPs && vs!=hideCycle.byPs)return;
    bool after=false;for(auto& ee:eyes)after=after||(ee.drawn && ee.frame==frame);
    if(!after)return;
    for(int k=0;k<hideCycle.n;++k)if(hideCycle.vs[k]==key)return;
    hideCycle.vs[hideCycle.n++]=key;
    D3D11_TEXTURE2D_DESC td{};Ptr<ID3D11Texture2D> tex;
    if(SUCCEEDED(static_cast<ID3D11Resource*>(target)->QueryInterface(IID_PPV_ARGS(&tex))))tex->GetDesc(&td);
    Ptr<ID3D11BlendState> bs;FLOAT bf[4]{};UINT m=0;ctx->OMGetBlendState(&bs,bf,&m);D3D11_BLEND_DESC bd{};if(bs)bs->GetDesc(&bd);
    Log::get().note("black hole hide cycle: found %016llX (PS %016llX)%s into %ux%u format %u%s, blend %s (%u,%u); %d in the cycle.",(unsigned long long)vs,
        (unsigned long long)bindingShaderHash(BindSlot::Ps),indirect?" indirect":"",td.Width,td.Height,unsigned(td.Format),eyeFor(target,false)?" (an eye)":"",
        bs&&bd.RenderTarget[0].BlendEnable?"on":"off",unsigned(bd.RenderTarget[0].SrcBlend),unsigned(bd.RenderTarget[0].DestBlend),hideCycle.n);
}
// Far depth of any size (the eye's comes from ensureFar): a few kept.
struct FarOfSize{UINT w=0,h=0;float v=0;Ptr<ID3D11ShaderResourceView> srv;};
FarOfSize farSizes[6];
ID3D11ShaderResourceView* farOfSize(ID3D11DeviceContext* ctx,UINT w,UINT h,float value){
    for(auto& f:farSizes)if(f.srv && f.w==w && f.h==h && f.v==value)return f.srv.Get();
    FarOfSize* slot=&farSizes[0];for(auto& f:farSizes)if(!f.srv){slot=&f;break;}
    Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);if(!dev)return nullptr;
    std::vector<float> v(size_t(w)*h,value);D3D11_SUBRESOURCE_DATA init{v.data(),w*4,0};
    D3D11_TEXTURE2D_DESC td{};td.Width=w;td.Height=h;td.MipLevels=1;td.ArraySize=1;td.Format=DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_IMMUTABLE;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    Ptr<ID3D11Texture2D> tex;slot->srv.Reset();
    if(FAILED(dev->CreateTexture2D(&td,&init,&tex)) || FAILED(dev->CreateShaderResourceView(tex.Get(),nullptr,&slot->srv))){slot->srv.Reset();return nullptr;}
    slot->w=w;slot->h=h;slot->v=value;return slot->srv.Get();
}
struct { bool on=false; ID3D11ShaderResourceView* game[8]{}; uint64_t noted[8]{}; int notedN=0; } farDepthSwap;
void farDepthBegin(ID3D11DeviceContext* ctx,uint64_t frame){
    // Once a hole was drawn, whatever the frame counter says: it does not follow
    // the eyes' passes, and these passes come before the hole in their eye's frame.
    (void)frame;
    if(!farDepthN || farDepthSwap.on || !holeEye || !holeEye->drawn)return;
    const uint64_t vs=bindingShaderHash(BindSlot::Vs),ps=bindingShaderHash(BindSlot::Ps);
    bool listed=false;for(int k=0;k<farDepthN;++k)listed=listed||farDepthDraws[k]==vs||farDepthDraws[k]==ps;
    if(!listed)return;
    ID3D11ShaderResourceView* sv[8]{};ctx->PSGetShaderResources(0,8,sv);
    ID3D11ShaderResourceView* use[8]{};bool any=false;char views[256]{};int at=0;
    for(int k=0;k<8;++k){
        use[k]=sv[k];unsigned fmt=0;UINT w=0,h=0;
        if(sv[k]){
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};sv[k]->GetDesc(&d);fmt=unsigned(d.Format);
            Ptr<ID3D11Resource> r;sv[k]->GetResource(&r);Ptr<ID3D11Texture2D> t;
            if(r && SUCCEEDED(r.As(&t))){D3D11_TEXTURE2D_DESC td{};t->GetDesc(&td);w=td.Width;h=td.Height;}
            const bool single=d.Format==DXGI_FORMAT_R32_FLOAT||d.Format==DXGI_FORMAT_R16_FLOAT;
            if(single && d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D && w){
                if(ID3D11ShaderResourceView* f=farOfSize(ctx,w,h)){use[k]=f;any=true;}
            }
        }
        at+=snprintf(views+at,sizeof(views)-at,"%s t%d %u %ux%u",k?",":"",k,fmt,w,h);
    }
    for(int k=0;k<8;++k){
        if(!sv[k])continue;
        Ptr<ID3D11Resource> r;sv[k]->GetResource(&r);void* id=r.Get();
        if(!id || eyeFor(id,false))continue;
        bool have=false;for(int j=0;j<glowSourceN;++j)have=have||glowSources[j]==id;
        if(!have && glowSourceN<4){glowSources[glowSourceN++]=id;
            Log::get().note("black hole: the far-depth draw (PS %016llX) reads t%d, a target that is not an eye: its draws are logged as the jets' glow.",(unsigned long long)ps,k);}
    }
    bool noted=false;for(int k=0;k<farDepthSwap.notedN;++k)noted=noted||farDepthSwap.noted[k]==ps;
    if(!noted && farDepthSwap.notedN<8){
        farDepthSwap.noted[farDepthSwap.notedN++]=ps;
        Log::get().note("black hole: a far-depth draw (VS %016llX, PS %016llX): views%s; %s.",(unsigned long long)vs,(unsigned long long)ps,views,any?"its single-channel float views read far":"none it could read far");
    }
    if(any){ctx->PSSetShaderResources(0,8,use);memcpy(farDepthSwap.game,sv,sizeof sv);farDepthSwap.on=true;++tally.farDepthUpstream;}
    else for(auto* v:sv)if(v)v->Release();
}
void glowBegin(ID3D11DeviceContext* ctx,uint64_t frame){
    if(!glowSourceN || glowSwap.on)return;
    ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* dsv=nullptr;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rtv,&dsv);
    auto drop=[&]{for(auto*& r:rtv)if(r){r->Release();r=nullptr;}if(dsv){dsv->Release();dsv=nullptr;}};
    void* id=nullptr;if(rtv[0]){Ptr<ID3D11Resource> r;rtv[0]->GetResource(&r);id=r.Get();}
    bool glow=false;for(int j=0;j<glowSourceN;++j)glow=glow||(id && glowSources[j]==id);
    if(!glow){drop();return;}
    const uint64_t vs=bindingShaderHash(BindSlot::Vs),ps=bindingShaderHash(BindSlot::Ps);
    bool known=false;for(int k=0;k<glowSeen.n;++k)known=known||(glowSeen.vs[k]==vs && glowSeen.ps[k]==ps);
    if(!known && glowSeen.n<24){
        glowSeen.vs[glowSeen.n]=vs;glowSeen.ps[glowSeen.n]=ps;++glowSeen.n;
        Ptr<ID3D11DepthStencilState> ds;UINT dr=0;ctx->OMGetDepthStencilState(&ds,&dr);D3D11_DEPTH_STENCIL_DESC dd{};if(ds)ds->GetDesc(&dd);
        Ptr<ID3D11BlendState> bs;FLOAT bf[4]{};UINT m=0;ctx->OMGetBlendState(&bs,bf,&m);D3D11_BLEND_DESC bd{};if(bs)bs->GetDesc(&bd);
        Log::get().note("black hole: a draw into the jets' glow: VS %016llX, PS %016llX, blend %s (%u,%u), depth view %s, depth test %s (function %u, writes %s), stencil %s.",
            (unsigned long long)vs,(unsigned long long)ps,bs&&bd.RenderTarget[0].BlendEnable?"on":"off",unsigned(bd.RenderTarget[0].SrcBlend),unsigned(bd.RenderTarget[0].DestBlend),
            dsv?"bound":"none",dd.DepthEnable?"on":"off",unsigned(dd.DepthFunc),dd.DepthWriteMask?"on":"off",dd.StencilEnable?"on":"off");
    }
    if(!glowNoDepth || !dsv || !holeEye || holeEye->frame!=frame || !holeEye->drawn){drop();return;}
    memcpy(glowSwap.rtv,rtv,sizeof rtv);glowSwap.dsv=dsv;glowSwap.on=true;++tally.glowNoDepth;
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rtv,nullptr,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
}
void glowEnd(ID3D11DeviceContext* ctx){
    if(!glowSwap.on)return;
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,glowSwap.rtv,glowSwap.dsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    for(auto*& r:glowSwap.rtv)if(r){r->Release();r=nullptr;}
    if(glowSwap.dsv){glowSwap.dsv->Release();glowSwap.dsv=nullptr;}
    glowSwap.on=false;
}
void glowWholeBegin(ID3D11DeviceContext* ctx,uint64_t frame){
    if(!glowWholeN || glowWhole.on)return;
    const uint64_t vs=bindingShaderHash(BindSlot::Vs),ps=bindingShaderHash(BindSlot::Ps);
    bool listed=false;unsigned slots=0;for(int k=0;k<glowWholeN;++k)if(glowWholeDraws[k]==vs||glowWholeDraws[k]==ps){listed=true;slots|=glowWholeSlots[k];}
    if(!listed)return;
    // The last starfield's eye, its whole sky filled with that starfield: the
    // frame counter does not follow the eyes' passes (flight 2026-12-14 12:57,
    // every copy refused), and far sky is the same in both eyes.
    (void)frame;
    const char* why=!starEye?"no eye yet":!starEye->wholeSrv?"no whole sky":starEye->wholeFrame!=starEye->frame?"the whole sky is not its starfield's":nullptr;
    if(why){if(!glowWhole.refusedNoted){glowWhole.refusedNoted=true;Log::get().note("black hole: a glow draw from the whole sky (PS %016llX) left as it is: %s.",(unsigned long long)ps,why);}++tally.glowWholeRefused;return;}
    ID3D11ShaderResourceView* sv[8]{};ctx->PSGetShaderResources(0,8,sv);
    // The eye: the one whose linear depth this draw reads (else the last starfield's).
    ID3D11ShaderResourceView* depthView=nullptr;Eye* pe=starEye;
    for(int k=0;k<8 && !depthView;++k){
        if(!sv[k])continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};sv[k]->GetDesc(&d);
        if(d.Format!=DXGI_FORMAT_R32_FLOAT || d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D)continue;
        depthView=sv[k];
        Ptr<ID3D11Resource> r;sv[k]->GetResource(&r);
        for(auto& ee:eyes)if(ee.depth && ee.wholeSrv){Ptr<ID3D11Resource> er;ee.depth->GetResource(&er);if(er.Get()==r.Get())pe=&ee;}
    }
    Eye& e=*pe;
    D3D11_TEXTURE2D_DESC wd{};{Ptr<ID3D11Resource> r;e.wholeSrv->GetResource(&r);Ptr<ID3D11Texture2D> t;if(r && SUCCEEDED(r.As(&t)))t->GetDesc(&wd);}
    ID3D11ShaderResourceView* use[8]{};bool any=false;char views[320]{};int at=0;
    for(int k=0;k<8;++k){
        use[k]=sv[k];if(!sv[k])continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};sv[k]->GetDesc(&d);
        Ptr<ID3D11Resource> r;sv[k]->GetResource(&r);Ptr<ID3D11Texture2D> t;D3D11_TEXTURE2D_DESC td{};
        if(r && SUCCEEDED(r.As(&t)))t->GetDesc(&td);
        const bool single=d.Format==DXGI_FORMAT_R32_FLOAT||d.Format==DXGI_FORMAT_R16_FLOAT||d.Format==DXGI_FORMAT_R24_UNORM_X8_TYPELESS||d.Format==DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS||d.Format==DXGI_FORMAT_R16_UNORM;
        const bool scene=(slots>>k&1u) && !single && d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D && td.Width==wd.Width && td.Height==wd.Height;
        if(scene){
            if(sceneMaskM>0.0f){
                ID3D11ShaderResourceView* m=depthView?maskedScene(ctx,sv[k],e.wholeSrv.Get(),depthView,td.Width,td.Height):nullptr;
                if(m){use[k]=m;any=true;}else if(!depthView)++sceneMaskNoDepth;
            }
            else{use[k]=e.wholeSrv.Get();any=true;}
        }
        at+=snprintf(views+at,sizeof(views)-at,"%s t%d %u %ux%u%s",at?",":"",k,unsigned(d.Format),td.Width,td.Height,scene?(sceneMaskM>0.0f?" -> masked by depth":" -> whole sky"):"");
    }
    if(!glowWhole.noted){glowWhole.noted=true;
        Log::get().note("black hole: a glow draw from the whole sky (VS %016llX, PS %016llX): views %s.",(unsigned long long)vs,(unsigned long long)ps,at?views:"none");}
    if(any){ctx->PSSetShaderResources(0,8,use);memcpy(glowWhole.game,sv,sizeof sv);glowWhole.on=true;++tally.glowWhole;}
    else for(auto* v:sv)if(v)v->Release();
}
void glowWholeEnd(ID3D11DeviceContext* ctx){
    if(!glowWhole.on)return;
    ctx->PSSetShaderResources(0,8,glowWhole.game);
    for(auto*& v:glowWhole.game)if(v){v->Release();v=nullptr;}
    glowWhole.on=false;
}
void farDepthEnd(ID3D11DeviceContext* ctx){
    if(!farDepthSwap.on)return;
    ctx->PSSetShaderResources(0,8,farDepthSwap.game);
    for(auto*& v:farDepthSwap.game)if(v){v->Release();v=nullptr;}
    farDepthSwap.on=false;
}
// Diagnostic: the jets' chain, by resource identity (40 lines once a hole was
// drawn): each watched pass's target and pixel-shader views, the eyes marked.
struct { int n=0; } chainSeen;
void chainRes(ID3D11Resource* r,char* out,size_t cap){
    if(!r){snprintf(out,cap,"-");return;}
    D3D11_TEXTURE2D_DESC td{};Ptr<ID3D11Texture2D> t;
    if(SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&t))))t->GetDesc(&td);
    const char* mark="";
    for(auto& e:eyes){if(e.target==r)mark=" EYE";else if(e.sky && e.sky.Get()==t.Get())mark=" our-sky-copy";else if(e.whole && e.whole.Get()==t.Get())mark=" our-whole";else if(e.flare && e.flare.Get()==t.Get())mark=" our-layer";}
    snprintf(out,cap,"%p %ux%u f%u%s",(void*)r,td.Width,td.Height,unsigned(td.Format),mark);
}
void chainNote(ID3D11DeviceContext* ctx){
    if(chainSeen.n>=40 || !holeEye)return;
    static const uint64_t kWatch[]={0x9824338EB04110B5ull,0x30F73C5E4A94DB52ull,0xDE3602618E7E7F7Eull,0x0E0C65DA118310E0ull,0x1344A274D89F3F0Eull,0x912477AEF6958379ull};
    const uint64_t ps=bindingShaderHash(BindSlot::Ps);
    bool w=false;for(auto h:kWatch)w=w||h==ps;
    if(!w)return;
    ++chainSeen.n;
    char line[1400]{};int at=0;char b[96];
    ID3D11RenderTargetView* rtv=nullptr;ctx->OMGetRenderTargets(1,&rtv,nullptr);
    Ptr<ID3D11Resource> rr;if(rtv){rtv->GetResource(&rr);rtv->Release();}
    chainRes(rr.Get(),b,sizeof b);
    at+=snprintf(line+at,sizeof(line)-at,"PS %016llX into %s; reads",(unsigned long long)ps,b);
    ID3D11ShaderResourceView* sv[8]{};ctx->PSGetShaderResources(0,8,sv);
    for(int k=0;k<8;++k){
        if(!sv[k])continue;
        Ptr<ID3D11Resource> r;sv[k]->GetResource(&r);sv[k]->Release();
        chainRes(r.Get(),b,sizeof b);
        at+=snprintf(line+at,sizeof(line)-at," t%d %s;",k,b);
    }
    Log::get().note("black hole chain %d: %s",chainSeen.n,line);
}
bool beforeDraw(ID3D11DeviceContext* ctx,uint64_t frame,bool indirect){
    if(ctx && ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE)chainNote(ctx);
    if(step.on && ctx && !hiding.on && ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE && holeEye){
        stepPoll(frame);
        const uint64_t vs=g_particleVs?g_particleVs:bindingShaderHash(BindSlot::Vs),ps=bindingShaderHash(BindSlot::Ps);
        bool known=false;for(int k=0;k<step.n && !known;++k)known=step.seen[k].vs==vs && step.seen[k].ps==ps;
        void* target=boundTarget(ctx);
        if(!known && step.n<256){
            step.seen[step.n].vs=vs;step.seen[step.n].ps=ps;++step.n;
            char t[64];stepTarget(target,t,sizeof t);
            Ptr<ID3D11BlendState> bs;FLOAT bf[4]{};UINT m=0;ctx->OMGetBlendState(&bs,bf,&m);D3D11_BLEND_DESC bd{};if(bs)bs->GetDesc(&bd);
            Log::get().note("black hole step %d found: VS %016llX PS %016llX%s into %s%s, blend %s (%u,%u).",step.n,(unsigned long long)vs,(unsigned long long)ps,
                indirect?" indirect":"",t,eyeFor(target,false)?" (an eye)":"",bs&&bd.RenderTarget[0].BlendEnable?"on":"off",unsigned(bd.RenderTarget[0].SrcBlend),unsigned(bd.RenderTarget[0].DestBlend));
        }
        if(stepHides(vs,ps) && target){
            ctx->OMGetBlendState(&hiding.game,hiding.f,&hiding.m);
            if(!hiding.none || hiding.from!=hiding.game.Get()){
                D3D11_BLEND_DESC bd{};if(hiding.game)hiding.game->GetDesc(&bd);
                for(auto& t:bd.RenderTarget)t.RenderTargetWriteMask=0;
                Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);hiding.none.Reset();
                if(dev)dev->CreateBlendState(&bd,&hiding.none);
                hiding.from=hiding.game.Get();
            }
            if(hiding.none){ctx->OMSetBlendState(hiding.none.Get(),hiding.f,hiding.m);hiding.on=true;return true;}
            hiding.game.Reset();
        }
    }
    if(ctx && mode==kShadow && ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE){farDepthBegin(ctx,frame);glowBegin(ctx,frame);glowWholeBegin(ctx,frame);}
    if((hideCycle.n || hideCycle.autoOn) && ctx && !hiding.on && ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE){
        const uint64_t vs=g_particleVs?g_particleVs:bindingShaderHash(BindSlot::Vs);
        void* target=boundTarget(ctx);
        const uint64_t key=hideCycle.eyePs?bindingShaderHash(BindSlot::Ps):hideCycle.byPs?(vs==hideCycle.byPs?bindingShaderHash(BindSlot::Ps):0):vs;
        if(hideCycle.autoOn)autoCycleNote(ctx,frame,indirect,vs,key,target);
        const uint64_t h=hiddenNow();
        if(h && (key==h || (indirect && h==kAllIndirect)) && (hideCycle.autoOn || eyeFor(target,false))){
            ctx->OMGetBlendState(&hiding.game,hiding.f,&hiding.m);
            if(!hiding.none || hiding.from!=hiding.game.Get()){
                D3D11_BLEND_DESC bd{};if(hiding.game)hiding.game->GetDesc(&bd);
                for(auto& t:bd.RenderTarget)t.RenderTargetWriteMask=0;
                Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);hiding.none.Reset();
                if(dev)dev->CreateBlendState(&bd,&hiding.none);
                hiding.from=hiding.game.Get();
            }
            if(hiding.none){ctx->OMSetBlendState(hiding.none.Get(),hiding.f,hiding.m);hiding.on=true;}
            else hiding.game.Reset();
            return true;
        }
    }
    if(!farDrawN || mode!=kShadow || !ctx || redirect.on || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
    if(!farDrawBound(bindingShaderHash(BindSlot::Vs)))return false;
    redirectBegin(ctx,frame,true);
    return true;
}
void blackHoleBeforeDraw(ID3D11DeviceContext* ctx,uint64_t frame){beforeDraw(ctx,frame,false);}
// Diagnostic: each vertex shader of an indirect draw into an eye while the hole
// is up, said once (up to 24), since no other count sees these draws.
struct { uint64_t vs[24]{}; int n=0; } indirectSeen;
void blackHoleBeforeIndirect(ID3D11DeviceContext* ctx,uint64_t frame){
    if(!ctx || mode!=kShadow || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    void* target=boundTarget(ctx);
    const uint64_t vs=bindingShaderHash(BindSlot::Vs);
    bool known=false;for(int k=0;k<indirectSeen.n;++k)known=known||indirectSeen.vs[k]==vs;
    if(!known && indirectSeen.n<24 && eyeFor(target,false)){
        indirectSeen.vs[indirectSeen.n++]=vs;
        Ptr<ID3D11BlendState> bs;FLOAT bf[4]{};UINT m=0;ctx->OMGetBlendState(&bs,bf,&m);D3D11_BLEND_DESC bd{};if(bs)bs->GetDesc(&bd);
        Log::get().note("black hole: an indirect draw into an eye: VS %016llX, PS %016llX, blend %s (%u,%u).",(unsigned long long)vs,
            (unsigned long long)bindingShaderHash(BindSlot::Ps),bs&&bd.RenderTarget[0].BlendEnable?"on":"off",unsigned(bd.RenderTarget[0].SrcBlend),unsigned(bd.RenderTarget[0].DestBlend));
    }
    beforeDraw(ctx,frame,true);
}
// After it: the eye's own targets and blend back; the layer is added back at
// the next draw seen this frame (the flares come in one run).
bool justLayered=false;   // set by redirectEnd, taken by the next blackHoleAfterDraw
bool redirectEnd(ID3D11DeviceContext* ctx){
    if(!redirect.on)return false;
    justLayered=true;
    redirect.on=false;
    if(redirect.srvSwapped){
        ctx->PSSetShaderResources(0,8,redirect.gameSrv);
        for(auto*& v:redirect.gameSrv)if(v){v->Release();v=nullptr;}
        redirect.srvSwapped=false;
    }
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,redirect.rtv,redirect.dsv,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
    ctx->OMSetBlendState(redirect.blend.Get(),redirect.factors,redirect.mask);
    for(auto*& r:redirect.rtv)if(r){r->Release();r=nullptr;}
    if(redirect.dsv){redirect.dsv->Release();redirect.dsv=nullptr;}
    redirect.blend.Reset();
    if(redirect.e){redirect.e->flarePending=true;++(redirect.listed?tally.farLayered:tally.flareLayered);}
    redirect.e=nullptr;
    return true;
}
// The particle draw is over (vscreen, the billboard fix's End): always paired
// with the note, so the eye gets its targets back even when no after-draw follows.
void blackHoleParticleDrawn(ID3D11DeviceContext* ctx){if(ctx)redirectEnd(ctx);}
// The game's own issue done (vscreen): the eye's targets back if a listed far draw went into the layer.
void blackHoleDrawIssued(ID3D11DeviceContext* ctx){
    if(!ctx)return;
    if(hiding.on){ctx->OMSetBlendState(hiding.game.Get(),hiding.f,hiding.m);hiding.game.Reset();hiding.on=false;}
    // In the reverse of their begins: the redirect's own view swap saved the
    // views the begins above it had put in.
    redirectEnd(ctx);
    glowWholeEnd(ctx);
    glowEnd(ctx);
    farDepthEnd(ctx);
}
void blackHoleAfterDraw(ID3D11DeviceContext* ctx, BlackHoleDrawInstanced draw, uint64_t frame, BlackHoleReplay replay){
    if(mode!=kShadow || !ctx || !draw){if(ctx)redirectEnd(ctx);justLayered=false;return;}
    redirectEnd(ctx);
    const bool layered=justLayered;justLayered=false;
    if(split.pending){split.pending=false;if(layered)splitNear(ctx,replay);else{split.e=nullptr;split.layerBlend.Reset();}}
    // The flare layer, added back once the flares' run is over: at the first
    // other draw seen; a frame that ends first loses it (counted).
    if(!layered){
        for(auto& ee:eyes){
            if(!ee.flarePending)continue;
            ee.flarePending=false;
            if(ee.flareFrame==frame && ee.frame==frame){issue(ctx,draw,&ee,kFlares);++tally.flareAdded;ee.flareFrame=~0ull;}   // added once: a later run starts it clear
            else ++tally.flareMissed;
        }
    }
    const uint64_t noted=g_particleVs;g_particleVs=0;
    const uint64_t vsHash=noted?noted:bindingShaderHash(BindSlot::Vs);
    const char role=noted?0:starRole(vsHash);
    const bool listed=!role && vsHash!=kSolarFlareVs && (noted?farDraw(vsHash):farDrawBound(vsHash));
    if(listed)++tally.farDraws;
    const bool flare=!role && (vsHash==kSolarFlareVs || listed);
    if(order.on){
        if(frame!=order.frame)orderFlush("the next frame began");
        else orderNote(vsHash,flare,boundTarget(ctx)==order.target);
    }
    if(trace.on){
        if(frame!=trace.frame)traceFlush(true,"the next frame began");
        else traceNote(ctx,vsHash,role,noted!=0);
    }
    const bool skyOffered=g_skyOffered;g_skyOffered=false;
    // Before the eye's starfield this frame: the galaxy's glow and whatever
    // else the game draws into the eye first (black_hole_sky_draws).
    if(!role && !flare && !skyOffered && ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE){
        ID3D11RenderTargetView* r=nullptr;ID3D11DepthStencilView* dv=nullptr;ctx->OMGetRenderTargets(1,&r,&dv);
        const bool withDsv=dv!=nullptr;if(dv)dv->Release();
        Ptr<ID3D11Resource> res;if(r){r->GetResource(&res);r->Release();}
        Eye* pe=res?eyeFor(res.Get(),false):nullptr;
        if(pe && pe->frame!=frame){
            const uint64_t ps=bindingShaderHash(BindSlot::Ps);
            bool known=false;for(int k=0;k<skySeen.n;++k)known=known||(skySeen.vs[k]==vsHash && skySeen.ps[k]==ps);
            if(!known && skySeen.n<24){
                skySeen.vs[skySeen.n]=vsHash;skySeen.ps[skySeen.n]=ps;++skySeen.n;
                Ptr<ID3D11BlendState> bs;FLOAT bf[4]{};UINT m=0;ctx->OMGetBlendState(&bs,bf,&m);D3D11_BLEND_DESC bd{};if(bs)bs->GetDesc(&bd);
                Log::get().note("black hole: a draw into an eye before its starfield: VS %016llX, PS %016llX, blend %s (%u,%u), depth view %s.",
                    (unsigned long long)vsHash,(unsigned long long)ps,bs&&bd.RenderTarget[0].BlendEnable?"on":"off",
                    unsigned(bd.RenderTarget[0].SrcBlend),unsigned(bd.RenderTarget[0].DestBlend),withDsv?"bound":"none");
            }
            bool listed=skyDrawsAll;for(int k=0;k<skyDrawN;++k)listed=listed||skyDraws[k]==vsHash||skyDraws[k]==ps;
            if(listed){drawWhole(ctx,*pe,frame,replay,res.Get(),false,true);++tally.skyBefore;}
            return;
        }
    }
    // Any other draw into an eye between its starfield and the hole is far,
    // part of the sky (a neutron star's plumes, its glow): into the whole sky
    // too, or the bent sky, which reads that layer, loses it round the hole
    // and the draw covers it there. The sky layers came in by blackHoleSkyDrawn.
    if(!role && !flare && !skyOffered && (eyes[0].pending || eyes[1].pending) && ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE){
        ID3D11RenderTargetView* r=nullptr;ctx->OMGetRenderTargets(1,&r,nullptr);
        Ptr<ID3D11Resource> res;if(r){r->GetResource(&res);r->Release();}
        Eye* pe=eyeFor(res.Get(),false);
        if(pe && pe->pending && pe->frame==frame){drawWhole(ctx,*pe,frame,replay,res.Get(),false);++tally.beforeHole;}
        return;
    }
    if((!role && !flare) || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    ID3D11RenderTargetView* rtv=nullptr;ID3D11DepthStencilView* dsv=nullptr;ctx->OMGetRenderTargets(1,&rtv,&dsv);
    const bool haveDsv=dsv!=nullptr;if(dsv)dsv->Release();
    Ptr<ID3D11Resource> targetRes;void* target=nullptr;
    if(rtv){rtv->GetResource(&targetRes);target=targetRes.Get();rtv->Release();}
    if(flare && !listed)++tally.flares;
    Eye* e=eyeFor(target,false);
    if(!e)return;
    if(mode==kMarker && flare && !order.on && e->frame==frame && GetTickCount64()-order.last>=30000){
        order.last=GetTickCount64();order.on=true;order.target=target;order.frame=frame;order.n=0;order.flares=0;order.at=0;order.text[0]=0;
        orderNote(vsHash,true,true);
    }
    if(flare && layered)return;   // in the layer: nothing reached the eye
    if(flare){
        // A flare over the hole this frame: the kept cover copied back where
        // it hides the sky, behind anything nearer in the game's depth buffer.
        if(!listed)++tally.flaresOnEye;
        if(e->frame!=frame || !e->drawn || !e->copied || !e->hideValid)return;
        if(!haveDsv || !e->dssTests){++tally.flareNoDepth;return;}
        issue(ctx,draw,e,kRecover);++tally.flareRecovers;
        return;
    }
    if(e->frame!=frame){
        // A star pass in this eye before its starfield this frame: the tally
        // from one starfield to the next would then count it. Said once.
        if(!tally.earlyNoted && e->frame+1==frame){tally.earlyNoted=true;Log::get().note("black hole: a star pass (%c) came before the starfield in an eye this frame; it is not counted.",role);}
        return;
    }
    if(role=='R' && e->prevRole!='A' && e->prevRole!='B')return;   // the drives' smoke, not the star's ring
    e->prevRole=role;++e->seen;
    drawWhole(ctx,*e,frame,replay,targetRes.Get(),role=='S');   // every pass of the star into the whole sky
    if(e->seqN<16){e->seq[e->seqN++]=role;e->seq[e->seqN]=0;}
    if(role=='S'){
        noteStarStencil(ctx);
        // The surface pass samples the eye's linear depth at t0, to hide the
        // star behind ships: the same copy hides our draw behind them.
        ID3D11ShaderResourceView* srv=nullptr;ctx->PSGetShaderResources(0,1,&srv);
        Ptr<ID3D11Resource> res;if(srv)srv->GetResource(&res);
        if(srv && sameSize(res.Get(),targetRes.Get())){
            e->depth.Attach(srv);srv=nullptr;e->depthRes=res.Get();
            if(!tally.depthNoted){
                tally.depthNoted=true;D3D11_SHADER_RESOURCE_VIEW_DESC sd{};e->depth->GetDesc(&sd);
                Log::get().note("black hole: using the star's depth copy (format %u) to hide the draw behind ships.",unsigned(sd.Format));
            }
        }
        if(srv)srv->Release();
    }
    // The ring (R) is in every sequence seen ("AIBR" without the surface in view, "SAIBRC" with it):
    // drawing at it at the latest means a frame that loses passes never goes without; a later
    // pass (the arcs) gets the re-cover.
    if(e->pending && (e->seen>=e->last || role=='R')){
        issue(ctx,draw,e,kAfterStar);e->pending=false;e->drawn=true;holeEye=e;++tally.afterStar;
        if(traceOn && !trace.on && GetTickCount64()-trace.last>=5000){
            trace.last=GetTickCount64();trace.on=true;trace.target=target;trace.frame=frame;trace.n=0;trace.part=0;trace.at=0;trace.text[0]=0;
        }
    } else if(e->drawn && e->copied && e->depth && state.psOcc){
        issue(ctx,draw,e,kRecover);++tally.recovers;
    }
}
void blackHoleShutdown(){blackHoleLookShutdown();for(auto*& r:redirect.rtv)if(r){r->Release();r=nullptr;}if(redirect.dsv){redirect.dsv->Release();redirect.dsv=nullptr;}redirect.on=false;redirect.e=nullptr;redirect.blend.Reset();for(auto& c:blendCache){c.to.Reset();c.from=nullptr;}state=State{};for(auto& e:eyes)e=Eye{};tally={};holeEye=nullptr;starEye=nullptr;for(auto& f:farSizes)f=FarOfSize{};glowSourceN=0;chainSeen.n=0;split.junkRtv.Reset();split.junk.Reset();sceneMask=decltype(sceneMask){};for(auto& q:split.q)q.Reset();split=decltype(split){};detail::g_blackHoleWaiting=false;}
}
