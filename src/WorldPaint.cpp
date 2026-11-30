#include "WorldPaint.h"
#include "Profile.h"
#include "SurfacePaint.h"
#include <RE/Bethesda/PlayerCharacter.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <RE/Bethesda/TESFile.h>
#include <F4SE/Interfaces.h>
#include <RPS/Runtime/SavedForm.h>
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <spdlog/spdlog.h>

namespace scissors::world_paint {
    namespace {
        // ---- Tuning (TTWVR doc 04 where it gives numbers) ----
        // A pixel walks every stain filed in its cube, so the cube sets the
        // pass's cost where blood gathers: at TTWVR's 0.508 m, 68 hits put
        // thousands of stains in the cubes at a victim's feet and the pass took
        // 3-4 ms. A quarter of that leaves tens per cube there; a stain is
        // filed only where its own rectangle reaches (file), about three cubes
        // on average.
        constexpr float kCube=35.5549f/4.0f;
        constexpr std::size_t kMaxStains=32768;      // the oldest gives way past this (a hundred shotgun blasts)
        constexpr std::size_t kTableSize=131072;     // cube slots (power of two), room for every kept stain's cubes
        constexpr std::size_t kNodes=262144;         // list nodes, a ring: eight cubes for every kept stain
        constexpr std::uint32_t kProbes=16;
        constexpr std::uint32_t kNoNode=0xFFFFFFFFu;
        // A stain shows on the drawn surface within this of its plane, and of
        // its half size for a big one; a pool within it of its ground. The
        // plane is the collision surface the drop landed on, which can lie a
        // few units off what is drawn: the Quick Test Cell's floor is drawn 1-3
        // units below its collision (bench trace), where a 1-unit tolerance hid
        // every small drop.
        constexpr float kSameSurface=4.0f,kSameSurfacePerHalf=0.35f;
        constexpr const char* kArtPath="Data\\Textures\\SCISSORS\\Blood\\world_stains.dds";

        // ---- Shaders ----
        // The pass draws boxes, never the whole screen: one round every block
        // of kBlockCubes cubes a side that holds a kept stain and one round
        // every pool, per eye, into that eye's half of the double-wide target
        // (the whole target when mono). A full-screen draw cost every pixel of
        // both eyes a depth read, a position and a table probe for the rest of
        // a playthrough once a worldspace held one stain (0.27 to 4.85 ms of
        // GPU a frame); boxes cost the pixels blood can be near. A box per
        // cube was no better: 20491 stains made 5600 of them, whose vertices
        // alone cost 0.22 ms a frame with no blood in view, and seen along a
        // floor they lay a dozen deep over each pixel (bench).
        // Every pixel is still shaded once, by the same arithmetic: a pixel is
        // a pool box's when that pool is the first whose box holds its
        // surface point, and that box runs the whole flow (the pixel's cube
        // through the table, then every pool); any other pixel is its block's
        // box's, which runs the stains alone, since no pool can show outside
        // its box. Boxes are drawn larger than they are (a quarter unit and
        // two thousandths of their distance), so rounding at a silhouette
        // never loses a pixel, and overlap as they like: the owner test
        // decides. A box shows its faces turned away from the eye (all six
        // from inside): a ray through a box leaves it through one of those,
        // so one box covers a pixel once, from outside or inside, whatever
        // the winding, and the eye being close to it cuts nothing away.
        // The vertex shader inverts the eye's view-projection (the camera
        // rows the engine's own shaders use, b12) and hands it to the pixel
        // shader with the eye's origin relative to the stains' anchor.
        // item: a block's x, y, z (its cubes' divided by counts.z, rounded
        // down) and a one, or for a pool's box its index and a zero there.
        constexpr char kCommon[]=R"(
cbuffer World : register(b11) { float4 anchor; float4 target; float4 clock; uint4 table; float4 surface; uint4 counts; };
struct Pool { float4 origin; float4 shape; float4 ground; };   // origin: world, cell size; shape: age, grid, first cell; ground: its lowest and highest ground height
static const float kPoolSlack = 0.01;   // over the rounding of a ground height between its grid points
struct VOut {
    float4 position : SV_POSITION;
    nointerpolation float4 i0 : TEXCOORD0; nointerpolation float4 i1 : TEXCOORD1;
    nointerpolation float4 i2 : TEXCOORD2; nointerpolation float4 i3 : TEXCOORD3;
    nointerpolation float4 origin : TEXCOORD4;
    nointerpolation uint4 item : TEXCOORD5;
    float edge : SV_ClipDistance0;
};
)";
        constexpr char kVertexShader[]=R"(
cbuffer Camera : register(b12) { float4 camera[77]; };
float4x4 inverse4(float4x4 m) {
    float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2], a03 = m[0][3];
    float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2], a13 = m[1][3];
    float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2], a23 = m[2][3];
    float a30 = m[3][0], a31 = m[3][1], a32 = m[3][2], a33 = m[3][3];
    float b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10, b02 = a00 * a13 - a03 * a10;
    float b03 = a01 * a12 - a02 * a11, b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
    float b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30, b08 = a20 * a33 - a23 * a30;
    float b09 = a21 * a32 - a22 * a31, b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
    float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    return float4x4(
        a11 * b11 - a12 * b10 + a13 * b09, a02 * b10 - a01 * b11 - a03 * b09, a31 * b05 - a32 * b04 + a33 * b03, a22 * b04 - a21 * b05 - a23 * b03,
        a12 * b08 - a10 * b11 - a13 * b07, a00 * b11 - a02 * b08 + a03 * b07, a32 * b02 - a30 * b05 - a33 * b01, a20 * b05 - a22 * b02 + a23 * b01,
        a10 * b10 - a11 * b08 + a13 * b06, a01 * b08 - a00 * b10 - a03 * b06, a30 * b04 - a31 * b02 + a33 * b00, a21 * b02 - a20 * b04 - a23 * b00,
        a11 * b07 - a10 * b09 - a12 * b06, a00 * b09 - a01 * b07 + a02 * b06, a31 * b01 - a30 * b03 - a32 * b00, a20 * b03 - a21 * b01 + a22 * b00) / det;
}
StructuredBuffer<int4> blocks : register(t0);   // the blocks to draw
StructuredBuffer<Pool> pools : register(t1);
// 36 vertices a box (six faces of two triangles), the blocks first, then the
// pools, each once per eye.
VOut main(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    static const float2 corner[6] = { float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1) };
    VOut o;
    bool stereo = target.z > 0.0;
    uint eyes = stereo ? 2 : 1;
    uint eye = instance % eyes, index = instance / eyes;
    // The box, relative to the anchor as the pixel shader's positions are.
    float3 low, high;
    if (index < counts.x) {
        int4 block = blocks[index];
        float span = anchor.w * float(counts.z);
        low = float3(block.xyz) * span - anchor.xyz;
        high = low + span;
        o.item = uint4(asuint(block.xyz), 1);
    } else {
        uint which = index - counts.x;
        Pool pool = pools[which];
        float reach = (pool.shape.y - 1.0) * 0.5 * pool.origin.w;
        float3 centre = pool.origin.xyz - anchor.xyz;
        low = centre + float3(-reach, -reach, pool.ground.x - surface.x - kPoolSlack);
        high = centre + float3(reach, reach, pool.ground.y + surface.x + kPoolSlack);
        o.item = uint4(which, 0, 0, 0);
    }
    uint m = 12 + 4 * eye;
    float4x4 viewProjection = float4x4(camera[m], camera[m + 1], camera[m + 2], camera[m + 3]);
    float4x4 inv = inverse4(viewProjection);
    float3 eyeAt = camera[59 + eye].xyz - anchor.xyz;
    float pad = 0.25 + 0.002 * distance(eyeAt, (low + high) * 0.5);
    low -= pad; high += pad;
    uint face = vertex / 6, axis = face / 2;
    bool farSide = (face & 1) != 0;
    float side = farSide ? 1.0 : 0.0;
    float2 c = corner[vertex % 6];
    float3 t = axis == 0 ? float3(side, c.x, c.y) : (axis == 1 ? float3(c.y, side, c.x) : float3(c.x, c.y, side));
    float3 at = lerp(low, high, t);
    // A face is drawn when it is turned away from the eye: the eye on the box's side of its plane.
    float eyeAlong = axis == 0 ? eyeAt.x : (axis == 1 ? eyeAt.y : eyeAt.z);
    float lowAlong = axis == 0 ? low.x : (axis == 1 ? low.y : low.z), highAlong = axis == 0 ? high.x : (axis == 1 ? high.y : high.z);
    bool seen = farSide ? eyeAlong < highAlong : eyeAlong > lowAlong;
    float4 clip = mul(viewProjection, float4(at - eyeAt, 1.0));
    float edge = 1.0;
    if (stereo) {
        // The eye's view into its half of the target, cut at the half's inner edge.
        edge = eye == 0 ? clip.w - clip.x : clip.w + clip.x;
        clip.x = (eye == 0 ? clip.x - clip.w : clip.x + clip.w) * 0.5;
    }
    if (!seen) { clip = float4(0.0, 0.0, 0.0, 1.0); edge = 1.0; }   // no area
    o.position = clip; o.edge = edge;
    o.i0 = inv[0]; o.i1 = inv[1]; o.i2 = inv[2]; o.i3 = inv[3];
    o.origin = float4(eyeAt, eye);
    return o;
}
)";
        // Per pixel: the doc 04 flow. Stain art is a BC3 array: colour in rgb
        // (sRGB values), and in alpha how much of each texel the mark covers,
        // true at every mip (tools/build_world_stains.py). Sampled over the
        // pixel's footprint, it is the share of the pixel the stain covers, so
        // a drop far off still darkens its pixel. An alpha test of the art's
        // own blurred alpha lost small drops with distance: a 1-2 cm drop seen
        // from 2-3 m samples about mip 6, where none of its art passed it.
        constexpr char kPixelShader[]=R"(
struct Stain { float4 centre; float4 normal; float4 along; float4 look; };
Texture2D<float> depth : register(t0);
StructuredBuffer<Stain> stains : register(t1);
StructuredBuffer<uint4> cells : register(t2);
StructuredBuffer<uint3> nodes : register(t3);     // stain record, next node, stain sequence
Texture2DArray art : register(t4);
StructuredBuffer<Pool> pools : register(t5);
StructuredBuffer<float2> poolCells : register(t6); // film depth less the iso level, ground height
SamplerState artSampler : register(s0);
struct Out { float4 albedo : SV_Target0; float4 material : SV_Target1; float4 specular : SV_Target2; };
float3 positionAt(int2 px, VOut v) {
    float d = depth.Load(int3(px, 0));
    float xt = (px.x + 0.5) / target.x * 2.0 - 1.0;
    float s = target.z, shift = v.origin.w < 0.5 ? 0.5 : -0.5;
    float x = s > 0.0 ? (xt + shift * s) * 2.0 / (2.0 - s) : xt;
    float y = 1.0 - (px.y + 0.5) / target.y * 2.0;
    float4 h = mul(float4x4(v.i0, v.i1, v.i2, v.i3), float4(x, y, d, 1.0));
    return h.xyz / h.w + v.origin.xyz;
}
uint hashOf(int3 c) { return (uint(c.x) * 73856093u) ^ (uint(c.y) * 19349663u) ^ (uint(c.z) * 83492791u); }
// Value noise in a stain's or a pool's own plane (game units), for a thick crust's cracks.
float crackHash(float2 c) { c = frac(c * 0.3183099 + 0.1); c *= 17.0; return frac(c.x * c.y * (c.x + c.y)); }
float crackNoise(float2 x) {
    float2 i = floor(x), f = frac(x); f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(crackHash(i), crackHash(i + float2(1, 0)), f.x), lerp(crackHash(i + float2(0, 1)), crackHash(i + float2(1, 1)), f.x), f.y);
}
// Stains age as body blood (kBloodAgeing), their thickness the stain's own:
// its smaller half size (a small round drop or a drip line thin, a big splat
// or cluster thick, kStainThinHalf to kStainThickHalf game units), thinned
// toward its rim by its own uv radius. Never the sampled coverage, which is
// filtered by distance and is only how much of the pixel the stain covers:
// a drop would change stage as the player walked up to it. A crust's
// cracks sit in the stain's own plane, seeded by its world centre, so the
// same stain cracks alike in both eyes and across a load.
// Stains and pools take blood's one palette (bloodColour, kBloodAgeing) at
// their stage and thickness, so they are the red of each other and of the
// blood on bodies. A stain's art gives only its shading: its red over the
// art's mean red (kStainArtRed: the world stain families' covered texels
// average 0.034 to 0.045 linear, sRGB 58,7,0, which drawn as the albedo was
// nearly black beside a pool), kept within kStainShade. A pool is thicker
// than any stain: its edge takes the palette at kPoolBody.x and its deep
// middle at its thickest. Albedo, not a multiplier: world blood replaces
// the surface's colour by its coverage. Pools age by kPoolThickness (film
// depth), so they clot and crust last, from their thin edge inward.
static const float kStainThinHalf = 0.4, kStainThickHalf = 3.0;   // smaller half size (units): thin at or below, thick at or above
static const float kStainEdgeThinning = 0.6;                       // thickness lost from 40% of the stain's radius out to its rim
static const float kStainArtRed = 0.04;
static const float2 kStainShade = float2(0.7, 1.2);
static const float2 kPoolThickness = float2(0.6, 1.5);   // a pool's edge, its deep middle
static const float2 kPoolBody = float2(0.5, 1.0);        // the palette's thickness at a pool's edge and in its deep middle
Out main(VOut v) {
    int2 px = int2(v.position.xy);
    float3 p = positionAt(px, v);
    float3 pdx = ddx(p), pdy = ddy(p);
    int3 cube = int3(floor((p + anchor.xyz) / anchor.w));
    // Whose pixel: the first pool whose box holds the point, else its cube's
    // block (kCommon). The box is the vertex shader's, less its padding: across,
    // the pool's own grid test below; in height, every ground it has.
    uint owner = 0xFFFFFFFFu;
    [loop] for (uint b = 0; b < table.z; ++b) {
        Pool boxed = pools[b];
        float3 bq = p + (anchor.xyz - boxed.origin.xyz);
        float2 bat = bq.xy / boxed.origin.w + (boxed.shape.y - 1.0) * 0.5;
        if (any(bat < 0.0) || any(bat > boxed.shape.y - 1.0)) continue;
        if (bq.z < boxed.ground.x - surface.x - kPoolSlack || bq.z > boxed.ground.y + surface.x + kPoolSlack) continue;
        owner = b; break;
    }
    bool pooled = v.item.w == 0;
    if (pooled) { if (owner != v.item.x) discard; }
    else if (owner != 0xFFFFFFFFu || any(int3(floor(float3(cube) / float(counts.z))) != asint(v.item.xyz))) discard;
    uint slot = hashOf(cube) & table.x;
    uint4 entry = uint4(0, 0, 0, 0);
    bool found = false;
    [loop] for (uint k = 0; k < table.y; ++k) {
        entry = cells[(slot + k) & table.x];
        if (entry.w == 0) break;
        if (all(asint(entry.xyz) == cube)) { found = true; break; }
    }
    if (!found && !pooled) discard;
    float keep = 1.0, wet = 0.0;
    float3 colour = float3(0, 0, 0);
    // A thick crust's share of the pixel, and where in its own plane (with
    // its seed) the one that shows most of it lies: the cracks' one noise.
    float crusted = 0.0, crustMost = 0.0;
    float2 crackAt = float2(0, 0);
    if (found) {
    // The surface's facing, found for the first stain whose plane the pixel
    // lies on: four more depth reads, which most pixels of a cube that holds
    // stains (on another surface, or all gone) never need.
    float3 n = float3(0, 0, 1);
    bool faced = false;
    // The cube's list, newest stain first. Sequences fall along a list; one
    // that does not, or is older than the oldest kept stain (table.w), is a
    // node reused or a stain gone, and the list ends there.
    uint node = entry.w - 1, newer = 0xFFFFFFFFu;
    [loop] for (uint i = 0; i < 4095u && node != 0xFFFFFFFFu; ++i) {
        uint3 nd = nodes[node];
        if (nd.z >= newer || nd.z < table.w) break;
        newer = nd.z; node = nd.y;
        Stain s = stains[nd.x];
        float3 d = p - s.centre.xyz;
        float halfWidth = s.centre.w, halfLength = s.normal.w;
        // The same surface: near the stain's plane and facing as it does.
        if (abs(dot(d, s.normal.xyz)) > max(surface.x, surface.y * max(halfWidth, halfLength))) continue;
        if (!faced) {
            // From the smaller neighbour step on each axis.
            float3 l = positionAt(px - int2(1, 0), v), r = positionAt(px + int2(1, 0), v);
            float3 u = positionAt(px - int2(0, 1), v), b = positionAt(px + int2(0, 1), v);
            float3 sx = length(r - p) < length(p - l) ? r - p : p - l;
            float3 sy = length(b - p) < length(p - u) ? b - p : p - u;
            n = normalize(cross(sx, sy));
            faced = true;
        }
        if (abs(dot(n, s.normal.xyz)) < 0.6) continue;
        float3 across = cross(s.normal.xyz, s.along.xyz);
        float2 uv = float2(dot(d, across) / halfWidth, dot(d, s.along.xyz) / halfLength);
        if (any(abs(uv) > 1.0)) continue;
        float2 st = float2(uv.x * 0.5 + 0.5, 0.5 - uv.y * 0.5);
        float2 gx = float2(dot(pdx, across) / halfWidth, -dot(pdx, s.along.xyz) / halfLength) * 0.5;
        float2 gy = float2(dot(pdy, across) / halfWidth, -dot(pdy, s.along.xyz) / halfLength) * 0.5;
        float4 texel = art.SampleGrad(artSampler, float3(st, s.along.w), gx, gy);
        float a = texel.a * s.look.y;
        float thickness = smoothstep(kStainThinHalf, kStainThickHalf, min(halfWidth, halfLength)) * (1.0 - kStainEdgeThinning * smoothstep(0.4, 1.0, length(uv)));
        BloodAge g = bloodAge(clock.x - s.look.x, thickness);
        float shade = clamp(pow(saturate(texel.r), 2.2) / kStainArtRed, kStainShade.x, kStainShade.y);
        float thick = smoothstep(0.3, 0.9, thickness);
        colour += keep * a * shade * bloodColour(g, thickness);
        wet = max(wet, a * g.wet);
        float shown = keep * a * g.crust * thick;
        crusted += shown;
        if (shown > crustMost) { crustMost = shown; crackAt = uv * float2(halfWidth, halfLength) + frac(dot(s.centre.xyz + anchor.xyz, float3(0.0123, 0.0171, 0.0079))) * 37.0; }
        keep *= 1.0 - a;
        if (keep < 0.002) break;
    }
    }
    // Pools: the film sampled between its grid points, on its own ground, its
    // edge where the depth crosses the iso level, one pixel wide (doc 04).
    // Thin blood is lighter, thick darker, and it ages as stains do, its
    // thickness from the film's depth, so its edge crusts first.
    float footprint = max(length(pdx), length(pdy));
    [loop] for (uint pi = 0; pooled && pi < table.z && keep >= 0.002; ++pi) {
        Pool pool = pools[pi];
        float3 q = p + (anchor.xyz - pool.origin.xyz);
        float g = pool.shape.y, cell = pool.origin.w;
        float2 at = q.xy / cell + (g - 1.0) * 0.5;
        if (any(at < 0.0) || any(at > g - 1.0)) continue;
        int2 i0 = min(int2(floor(at)), int(g) - 2);
        float2 f = at - i0;
        uint first = (uint)pool.shape.z + (uint)i0.y * (uint)g + (uint)i0.x;
        float2 c00 = poolCells[first], c10 = poolCells[first + 1], c01 = poolCells[first + (uint)g], c11 = poolCells[first + (uint)g + 1];
        float2 c = lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
        if (abs(q.z - c.y) > surface.x) continue;
        float slope = max(abs(c10.x - c00.x), abs(c01.x - c00.x)) / cell;
        float a = saturate(c.x / max(slope * footprint, 1e-4) + 0.5);
        if (a <= 0.0) continue;
        float depthHere = c.x + 0.06;
        float deep = smoothstep(0.06, 0.4, depthHere);
        BloodAge aged = bloodAge(pool.shape.x, lerp(kPoolThickness.x, kPoolThickness.y, deep));
        a *= 0.85 + 0.15 * smoothstep(0.06, 0.224, depthHere);
        colour += keep * a * bloodColour(aged, lerp(kPoolBody.x, kPoolBody.y, deep)) * (1.0 - 0.2 * smoothstep(0.16, 0.64, depthHere));
        wet = max(wet, a * aged.wet);
        float shown = keep * a * aged.crust * deep;
        crusted += shown;
        if (shown > crustMost) { crustMost = shown; crackAt = q.xy + frac(dot(pool.origin.xy, float2(0.0123, 0.0171))) * 37.0; }
        keep *= 1.0 - a;
    }
    float cover = 1.0 - keep;
    if (cover <= 0.004) discard;
    // A thick crust is mottled and flakes along its cracks, where the
    // surface shows through: one noise, only where crust shows.
    float share = saturate(crusted / cover);
    [branch] if (share > 0.01) {
        float n = crackNoise(crackAt * kCrackScale + 31.7);
        colour *= 1.0 + 0.3 * share * (n - 0.5);
        cover *= 1.0 - share * crackOf(n, footprint);
    }
    Out o;
    o.albedo = float4(colour / (1.0 - keep), cover);
    o.material = float4(0.0, 0.0, 0.88 * wet, 0.0);
    o.specular = float4(0.0, 0.08 * wet, 0.0, 0.0);
    return o;
}
)";

        // ---- Game-thread store ----
        struct Record {float centre[4];float normal[4];float along[4];float look[4];}; // shader's Stain
        static_assert(sizeof(Record)==64);
        // sequence: the order stains were laid in (from 1), which lists and the floor below go by.
        struct Kept {RE::NiPoint3 point,normal,along;float halfWidth{},halfLength{};std::uint16_t layer{};float made{};std::uint32_t space{};std::uint32_t sequence{};};
        std::vector<Kept> kept;std::size_t keptNext{};
        std::vector<Kept> staged;   // read from the co-save, adopted by the next publish
        std::uint32_t nextSequence{1};
        // A kept stain as the co-save holds it: its age instead of its time on this session's clock.
        struct Saved {float point[3],normal[3],along[3],halfWidth,halfLength;std::uint32_t layer;float age;std::uint32_t space;};
        static_assert(sizeof(Saved)==56);
        const std::uint64_t clockStart=GetTickCount64();
        float clockNow(){return static_cast<float>(GetTickCount64()-clockStart)/1000.0f;}
        // The hash grid of the player's space, kept up to date stain by stain
        // on the game thread: each cube a list of its stains, newest first,
        // through a ring of nodes. Nothing is ever taken out of a list:
        // stains and nodes are both rings, so a gone stain is older than the
        // oldest kept one (the floor) and a reused node breaks its old list's
        // falling sequences, and the shader stops at either. Laying a stain
        // costs only its own cubes; the grid is built whole only for a new
        // space, a load, a session clear or the render thread's new buffers.
        struct Node {std::uint32_t record,next,sequence;};
        static_assert(sizeof(Node)==12);
        using Cell=std::array<std::uint32_t,4>;  // cube x, y, z; its newest node + 1 (0: empty)
        // A block of kBlockCubes cubes a side: its x, y, z (a cube's divided
        // by kBlockCubes, rounded down). Four cubes are TTWVR's 0.508 m: a
        // floor's blood takes one layer of blocks, a few boxes over a pixel
        // seen along it.
        using Block=std::array<std::int32_t,4>;
        constexpr std::int32_t kBlockCubes=4;
        constexpr std::size_t kBlockSlots=kTableSize*2; // power of two; a listed cell holds one block, so the held ones fill at most half
        struct Grid {
            std::uint32_t space{};RE::NiPoint3 anchor{};
            std::vector<Cell> cells;std::vector<std::uint32_t> cellNewest; // the newest sequence filed in each cell
            std::vector<std::uint32_t> nodeSequence;std::size_t nextNode{};
            std::uint32_t shown{};                                        // kept stains of this space
            // live: every cell a stain was filed in (listed), less those whose
            // newest stain is gone, taken out when the floor has moved
            // (liveFloor: where it stood then).
            std::vector<std::uint32_t> live;std::vector<std::uint8_t> listed;
            std::uint32_t liveFloor{};
            // The blocks the pass draws a box for (drawn): those a listed cell
            // lies in. Each has an entry found by its key (linear probes from
            // its hash) counting its listed cells. An entry is never taken
            // out, so no probe chain breaks: a block whose cells have all left
            // keeps its entry at count 0 and leaves only `drawn`, and the
            // table is built again from `live` when three quarters are used.
            struct Blocks {
                std::vector<std::uint64_t> key;        // 0: free
                std::vector<std::uint32_t> count,at;   // its listed cells; its place in drawn (kNoNode: not drawn)
                std::vector<Block> drawn;std::vector<std::uint32_t> slotOf; // each drawn block's entry
                std::size_t used{};bool dirty{};
            } blocks;
        } cubes;
        Block blockOf(const Cell& cell) {
            const auto part=[](std::uint32_t value){const auto c=static_cast<std::int32_t>(value);return (c-(c<0?kBlockCubes-1:0))/kBlockCubes;};
            return {part(cell[0]),part(cell[1]),part(cell[2]),0};
        }
        void resetBlocks() {
            auto& t=cubes.blocks;
            t.key.assign(kBlockSlots,0);t.count.assign(kBlockSlots,0);t.at.assign(kBlockSlots,kNoNode);
            t.drawn.clear();t.slotOf.clear();t.used=0;t.dirty=true;
        }
        // The block's entry, made when it has none.
        std::size_t blockEntry(const Block& b) {
            auto& t=cubes.blocks;
            const auto bits=[](std::int32_t v){return static_cast<std::uint64_t>(static_cast<std::uint32_t>(v)&0x1FFFFFu);};
            const std::uint64_t key=(std::uint64_t{1}<<63)|(bits(b[0])<<42)|(bits(b[1])<<21)|bits(b[2]);
            std::size_t i=static_cast<std::size_t>((key*0x9E3779B97F4A7C15ull)>>40)&(kBlockSlots-1);
            while(t.key[i]&&t.key[i]!=key)i=(i+1)&(kBlockSlots-1);
            if(!t.key[i]){t.key[i]=key;++t.used;}
            return i;
        }
        // A cell newly listed, or no longer: its block is drawn while it has any.
        void holdBlock(const Cell& cell) {
            auto& t=cubes.blocks;
            const Block b=blockOf(cell);const auto i=blockEntry(b);
            if(t.count[i]++)return;
            t.at[i]=static_cast<std::uint32_t>(t.drawn.size());
            t.drawn.push_back(b);t.slotOf.push_back(static_cast<std::uint32_t>(i));t.dirty=true;
        }
        void dropBlock(const Cell& cell) {
            auto& t=cubes.blocks;
            const auto i=blockEntry(blockOf(cell));
            if(!t.count[i]||--t.count[i])return;
            // The last drawn block takes its place.
            const auto at=t.at[i];
            t.drawn[at]=t.drawn.back();t.slotOf[at]=t.slotOf.back();t.at[t.slotOf[at]]=at;
            t.drawn.pop_back();t.slotOf.pop_back();t.at[i]=kNoNode;t.dirty=true;
        }
        bool gridDue{true};
        // What the render thread still has to copy into its buffers, in order:
        // the whole grid first when `full`, then single records, nodes and cells.
        struct Changes {
            bool fresh{},full{};float anchor[3]{};std::uint32_t floor{},shown{};
            std::vector<Record> allRecords;std::vector<Node> allNodes;std::vector<Cell> allCells;
            std::vector<std::uint32_t> recordAt;std::vector<Record> records;
            std::vector<std::uint32_t> nodeAt;std::vector<Node> nodes;
            std::vector<std::uint32_t> cellAt;std::vector<Cell> cells;
            // The blocks to draw, whole, whenever the list changed (blocksSent).
            bool blocksSent{};std::vector<Block> blocks;
            void reset() {
                fresh=full=blocksSent=false;allRecords.clear();allNodes.clear();allCells.clear();
                recordAt.clear();records.clear();nodeAt.clear();nodes.clear();cellAt.clear();cells.clear();blocks.clear();
            }
        };
        Changes outgoing;   // game thread: since the last publish
        // Thread model: publish appends `outgoing` to `handed` and render
        // swaps `handed` out, each under handLock for that append or swap
        // only. renderNeedsGrid: render made its buffers (game thread sends the whole grid).
        std::mutex handLock;Changes handed;
        std::atomic<bool> renderNeedsGrid{false},anyStains{false};
        // The render thread makes its shaders and buffers on the first frame
        // after install (loaded) and takes a whole grid on the frame after it
        // is handed over (gridWaiting: under handLock), with nothing to draw:
        // done at the first stain instead, the 7 MB of grid and the stain art
        // made that frame 36 ms long (bench, 20.6 ms of it this pass's GPU time).
        std::atomic<bool> loaded{false},gridWaiting{false};
        std::atomic<float> publishedClock{0.0f};
        std::uint64_t versionClock{};
        std::uint64_t laid{},dropped{},rebuilds{},overfull{};
        // Pools: the newest film of each slot; published with their own
        // version, every frame one changed (a pool moves at 45 Hz).
        constexpr int kMaxPoolGrid=40;
        struct PoolRecord {float origin[4];float shape[4];float ground[4];};   // the shader's Pool
        static_assert(sizeof(PoolRecord)==48);
        struct PoolState {bool active{};RE::NiPoint3 origin{};float cell{},age{};int grid{};std::uint32_t space{};std::vector<std::array<float,2>> cells;};
        std::array<PoolState,kMaxPools> poolStates{};
        bool poolsDirty{};
        struct PoolSnapshot {std::vector<PoolRecord> records;std::vector<std::array<float,2>> cells;std::uint64_t version{};};
        std::array<PoolSnapshot,2> poolSnapshots{};
        std::atomic<std::uint32_t> poolsPublished{0};
        void buildPools(PoolSnapshot& out,std::uint32_t space) {
            out.records.clear();out.cells.clear();
            for(const auto& state:poolStates) {
                if(!state.active||state.space!=space||state.cells.empty())continue;
                // Its lowest and highest ground: the height of the box the pass draws it in.
                float lowest=state.cells[0][1],highest=lowest;
                for(const auto& cell:state.cells){lowest=std::min(lowest,cell[1]);highest=std::max(highest,cell[1]);}
                PoolRecord r{{state.origin.x,state.origin.y,state.origin.z,state.cell},
                    {state.age,static_cast<float>(state.grid),static_cast<float>(out.cells.size()),0.0f},{lowest,highest,0.0f,0.0f}};
                out.records.push_back(r);
                out.cells.insert(out.cells.end(),state.cells.begin(),state.cells.end());
            }
            out.version=++versionClock;
        }

        std::uint32_t hashOf(std::int32_t x,std::int32_t y,std::int32_t z) {
            return (static_cast<std::uint32_t>(x)*73856093u)^(static_cast<std::uint32_t>(y)*19349663u)^(static_cast<std::uint32_t>(z)*83492791u);
        }
        std::uint32_t spaceOfPlayer() {
            auto* player=RE::PlayerCharacter::GetSingleton();
            auto* cell=player?player->GetParentCell():nullptr;
            if(!cell)return 0;
            if(cell->IsInterior())return cell->GetFormID();
            return cell->worldSpace?cell->worldSpace->GetFormID():cell->GetFormID();
        }
        // The oldest kept stain's sequence: anything older is gone.
        std::uint32_t floorOf() {
            if(kept.empty())return nextSequence;
            return kept.size()<kMaxStains?kept.front().sequence:kept[keptNext].sequence;
        }
        // Positions relative to the grid's anchor (the player when it was
        // built) for the shader's precision.
        Record recordOf(const Kept& k) {
            const auto& a=cubes.anchor;
            Record r{};
            r.centre[0]=k.point.x-a.x;r.centre[1]=k.point.y-a.y;r.centre[2]=k.point.z-a.z;r.centre[3]=k.halfWidth;
            r.normal[0]=k.normal.x;r.normal[1]=k.normal.y;r.normal[2]=k.normal.z;r.normal[3]=k.halfLength;
            r.along[0]=k.along.x;r.along[1]=k.along.y;r.along[2]=k.along.z;r.along[3]=static_cast<float>(k.layer);
            r.look[0]=k.made;r.look[1]=1.0f;
            return r;
        }
        // Files the stain kept at `index` at the head of every cube it
        // reaches. A cube's cell is found within kProbes of its hash slot
        // (the shader's probes); a cell whose newest stain is gone is taken
        // over by a new cube, since every cell stays non-empty and no probe
        // chain breaks. whole: building the grid (no single changes recorded).
        void file(std::uint32_t index,bool whole) {
            const Kept& k=kept[index];
            const std::uint32_t floor=floorOf();
            // The box the shader accepts a pixel in: the rectangle across and
            // along the stain, and its plane's tolerance along the normal.
            const RE::NiPoint3 across{k.normal.y*k.along.z-k.normal.z*k.along.y,k.normal.z*k.along.x-k.normal.x*k.along.z,k.normal.x*k.along.y-k.normal.y*k.along.x};
            const float plane=std::max(kSameSurface,kSameSurfacePerHalf*std::max(k.halfWidth,k.halfLength));
            const auto reach=[&](float a,float l,float n){return std::fabs(a)*k.halfWidth+std::fabs(l)*k.halfLength+std::fabs(n)*plane+0.5f;};
            const float rx=reach(across.x,k.along.x,k.normal.x),ry=reach(across.y,k.along.y,k.normal.y),rz=reach(across.z,k.along.z,k.normal.z);
            const auto low=[&](float v,float r){return static_cast<std::int32_t>(std::floor((v-r)/kCube));};
            const auto high=[&](float v,float r){return static_cast<std::int32_t>(std::floor((v+r)/kCube));};
            for(auto x=low(k.point.x,rx);x<=high(k.point.x,rx);++x)
                for(auto y=low(k.point.y,ry);y<=high(k.point.y,ry);++y)
                    for(auto z=low(k.point.z,rz);z<=high(k.point.z,rz);++z) {
                        const Cell key{static_cast<std::uint32_t>(x),static_cast<std::uint32_t>(y),static_cast<std::uint32_t>(z),0};
                        const std::uint32_t slot=hashOf(x,y,z)&(kTableSize-1);
                        std::size_t at=kTableSize,free=kTableSize;
                        for(std::uint32_t probe=0;probe<kProbes;++probe) {
                            const std::size_t i=(slot+probe)&(kTableSize-1);
                            const Cell& c=cubes.cells[i];
                            if(!c[3]){if(free==kTableSize)free=i;break;}
                            if(c[0]==key[0]&&c[1]==key[1]&&c[2]==key[2]){at=i;break;}
                            if(free==kTableSize&&cubes.cellNewest[i]<floor)free=i;
                        }
                        if(at==kTableSize) {
                            if(free==kTableSize){++overfull;continue;}
                            at=free;
                            // A listed cell taken over goes to its new cube's block.
                            if(cubes.listed[at]){dropBlock(cubes.cells[at]);holdBlock(key);}
                            cubes.cells[at]=key;
                        }
                        Cell& cell=cubes.cells[at];
                        // The cell's old head, unless its node went to a newer stain since.
                        std::uint32_t next=kNoNode;
                        if(cell[3]&&cubes.nodeSequence[cell[3]-1]==cubes.cellNewest[at])next=cell[3]-1;
                        const auto node=static_cast<std::uint32_t>(cubes.nextNode);
                        if(cubes.nodeSequence[node]>=floor)++overfull; // a kept stain's oldest cube gives way
                        cubes.nextNode=(cubes.nextNode+1)%kNodes;
                        const Node n{index,next,k.sequence};
                        cubes.nodeSequence[node]=k.sequence;
                        cell[3]=node+1;cubes.cellNewest[at]=k.sequence;
                        if(!cubes.listed[at]){cubes.listed[at]=1;cubes.live.push_back(static_cast<std::uint32_t>(at));holdBlock(cell);}
                        if(whole)outgoing.allNodes[node]=n;
                        else {
                            outgoing.nodeAt.push_back(node);outgoing.nodes.push_back(n);
                            outgoing.cellAt.push_back(static_cast<std::uint32_t>(at));outgoing.cells.push_back(cell);
                        }
                    }
        }
        // The whole grid of `space` from the kept stains, oldest first, so
        // each cube's list ends newest first; replaces whatever is outgoing.
        void rebuild(std::uint32_t space) {
            auto* player=RE::PlayerCharacter::GetSingleton();
            cubes.space=space;cubes.anchor=player?player->GetPosition():RE::NiPoint3{};
            cubes.cells.assign(kTableSize,Cell{});cubes.cellNewest.assign(kTableSize,0);
            cubes.nodeSequence.assign(kNodes,0);cubes.nextNode=0;cubes.shown=0;
            cubes.listed.assign(kTableSize,0);cubes.live.clear();resetBlocks();
            outgoing.reset();outgoing.full=true;
            outgoing.allRecords.assign(kMaxStains,Record{});outgoing.allNodes.assign(kNodes,Node{0,kNoNode,0});
            const std::size_t n=kept.size(),first=n<kMaxStains?0:keptNext;
            for(std::size_t m=0;m<n;++m) {
                const auto i=static_cast<std::uint32_t>((first+m)%n);
                if(kept[i].space!=space)continue;
                outgoing.allRecords[i]=recordOf(kept[i]);
                file(i,true);
                ++cubes.shown;
            }
            outgoing.allCells=cubes.cells;
            ++rebuilds;
        }

        // ---- Render-thread state ----
        std::vector<char> artFile;
        ID3DBlob* vertexCode{};ID3DBlob* pixelCode{};
        struct Resources {
            bool tried{},ready{};
            ID3D11VertexShader* vs{};ID3D11PixelShader* ps{};ID3D11Buffer* constants{};
            ID3D11Buffer* stainBuffer{};ID3D11Buffer* cellBuffer{};ID3D11Buffer* nodeBuffer{};
            ID3D11ShaderResourceView* stainView{};ID3D11ShaderResourceView* cellView{};ID3D11ShaderResourceView* nodeView{};
            // The blocks to draw, one box each (kCommon).
            ID3D11Buffer* blockBuffer{};ID3D11ShaderResourceView* blockView{};std::uint32_t blockCount{};
            float anchor[3]{};std::uint32_t floor{};
            ID3D11Texture2D* art{};ID3D11ShaderResourceView* artView{};ID3D11SamplerState* sampler{};
            ID3D11Buffer* poolBuffer{};ID3D11Buffer* poolCellBuffer{};ID3D11ShaderResourceView* poolView{};ID3D11ShaderResourceView* poolCellView{};
            std::uint64_t poolsUploaded{};std::uint32_t poolCount{};
            ID3D11BlendState* blend{};ID3D11DepthStencilState* noDepth{};ID3D11RasterizerState* raster{};
            std::uint32_t stainCount{};
        } gpu;
        std::uint64_t frames{},drawn{},failures{},lastReport{};

        template<class T> void release(T*& p){if(p){p->Release();p=nullptr;}}
        // changing: rewritten whole every upload (Map discard); otherwise the
        // grid's buffers, written in parts (UpdateSubresource with a box).
        bool structured(ID3D11Device* device,UINT stride,UINT count,ID3D11Buffer*& buffer,ID3D11ShaderResourceView*& view,bool changing=true) {
            D3D11_BUFFER_DESC desc{};desc.ByteWidth=stride*count;desc.Usage=changing?D3D11_USAGE_DYNAMIC:D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            desc.CPUAccessFlags=changing?D3D11_CPU_ACCESS_WRITE:0u;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.StructureByteStride=stride;
            if(FAILED(device->CreateBuffer(&desc,nullptr,&buffer)))return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_UNKNOWN;v.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;v.Buffer.NumElements=count;
            return SUCCEEDED(device->CreateShaderResourceView(buffer,&v,&view));
        }
        // The stain array from world_stains.dds: a DX10 header naming BC3 and
        // the array size, then every layer's mips in order.
        bool createArt(ID3D11Device* device) {
            const auto* data=reinterpret_cast<const std::uint8_t*>(artFile.data());
            if(artFile.size()<148||std::memcmp(data,"DDS ",4)!=0||std::memcmp(data+84,"DX10",4)!=0)return false;
            std::uint32_t height{},width{},mips{},format{},layers{};
            std::memcpy(&height,data+12,4);std::memcpy(&width,data+16,4);std::memcpy(&mips,data+28,4);
            std::memcpy(&format,data+128,4);std::memcpy(&layers,data+140,4);
            if(format!=DXGI_FORMAT_BC3_UNORM||!width||!height||!layers||!mips||mips>16)return false;
            std::vector<D3D11_SUBRESOURCE_DATA> sub;sub.reserve(static_cast<std::size_t>(layers)*mips);
            std::size_t offset=148;
            for(std::uint32_t layer=0;layer<layers;++layer)for(std::uint32_t mip=0;mip<mips;++mip) {
                const std::uint32_t w=std::max(1u,width>>mip),h=std::max(1u,height>>mip);
                const std::size_t pitch=static_cast<std::size_t>(std::max(1u,(w+3)/4))*16,size=pitch*std::max(1u,(h+3)/4);
                if(offset+size>artFile.size())return false;
                sub.push_back({data+offset,static_cast<UINT>(pitch),0});
                offset+=size;
            }
            D3D11_TEXTURE2D_DESC desc{};desc.Width=width;desc.Height=height;desc.MipLevels=mips;desc.ArraySize=layers;
            desc.Format=DXGI_FORMAT_BC3_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_IMMUTABLE;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            if(FAILED(device->CreateTexture2D(&desc,sub.data(),&gpu.art)))return false;
            if(FAILED(device->CreateShaderResourceView(gpu.art,nullptr,&gpu.artView)))return false;
            artFile.clear();artFile.shrink_to_fit();
            return true;
        }
        bool create(ID3D11Device* device) {
            gpu.tried=true;
            if(!vertexCode||!pixelCode)return false;
            if(FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(),vertexCode->GetBufferSize(),nullptr,&gpu.vs))||
                FAILED(device->CreatePixelShader(pixelCode->GetBufferPointer(),pixelCode->GetBufferSize(),nullptr,&gpu.ps)))return false;
            D3D11_BUFFER_DESC constants{};constants.ByteWidth=96;constants.Usage=D3D11_USAGE_DYNAMIC;constants.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            constants.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
            if(FAILED(device->CreateBuffer(&constants,nullptr,&gpu.constants)))return false;
            if(!structured(device,sizeof(Record),kMaxStains,gpu.stainBuffer,gpu.stainView,false)||
                !structured(device,sizeof(Cell),kTableSize,gpu.cellBuffer,gpu.cellView,false)||
                !structured(device,sizeof(Node),kNodes,gpu.nodeBuffer,gpu.nodeView,false)||
                !structured(device,sizeof(Block),kTableSize,gpu.blockBuffer,gpu.blockView)||
                !structured(device,sizeof(PoolRecord),kMaxPools,gpu.poolBuffer,gpu.poolView)||
                !structured(device,8,static_cast<UINT>(kMaxPools*kMaxPoolGrid*kMaxPoolGrid),gpu.poolCellBuffer,gpu.poolCellView))return false;
            if(!createArt(device)){spdlog::error("World paint: the stain art could not be made into a texture");return false;}
            D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_ANISOTROPIC;sampler.MaxAnisotropy=8;
            sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
            if(FAILED(device->CreateSamplerState(&sampler,&gpu.sampler)))return false;
            // Albedo: the blood's colour over the surface by its coverage;
            // material and specular: MAX of the wet gloss and strength, as on bodies.
            D3D11_BLEND_DESC blend{};blend.IndependentBlendEnable=TRUE;
            auto& albedo=blend.RenderTarget[0];
            albedo.BlendEnable=TRUE;albedo.SrcBlend=D3D11_BLEND_SRC_ALPHA;albedo.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;albedo.BlendOp=D3D11_BLEND_OP_ADD;
            albedo.SrcBlendAlpha=D3D11_BLEND_ZERO;albedo.DestBlendAlpha=D3D11_BLEND_ONE;albedo.BlendOpAlpha=D3D11_BLEND_OP_ADD;
            albedo.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED|D3D11_COLOR_WRITE_ENABLE_GREEN|D3D11_COLOR_WRITE_ENABLE_BLUE;
            for(int slot=1;slot<3;++slot) {
                auto& wet=blend.RenderTarget[slot];
                wet.BlendEnable=TRUE;wet.SrcBlend=D3D11_BLEND_ONE;wet.DestBlend=D3D11_BLEND_ONE;wet.BlendOp=D3D11_BLEND_OP_MAX;
                wet.SrcBlendAlpha=D3D11_BLEND_ONE;wet.DestBlendAlpha=D3D11_BLEND_ONE;wet.BlendOpAlpha=D3D11_BLEND_OP_MAX;
            }
            blend.RenderTarget[1].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_BLUE;
            blend.RenderTarget[2].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_GREEN;
            if(FAILED(device->CreateBlendState(&blend,&gpu.blend)))return false;
            D3D11_DEPTH_STENCIL_DESC depth{};depth.DepthEnable=FALSE;depth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;depth.DepthFunc=D3D11_COMPARISON_ALWAYS;
            if(FAILED(device->CreateDepthStencilState(&depth,&gpu.noDepth)))return false;
            D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.DepthClipEnable=FALSE;
            if(FAILED(device->CreateRasterizerState(&raster,&gpu.raster)))return false;
            gpu.ready=true;renderNeedsGrid.store(true,std::memory_order_release);
            return true;
        }
        // The grid's changes in the order they were made, consecutive elements in one copy.
        template<class T> void put(ID3D11DeviceContext* c,ID3D11Buffer* buffer,const std::vector<std::uint32_t>& at,const std::vector<T>& data) {
            for(std::size_t i=0;i<at.size();) {
                std::size_t j=i+1;
                while(j<at.size()&&at[j]==at[j-1]+1)++j;
                const D3D11_BOX box{static_cast<UINT>(at[i]*sizeof(T)),0,0,static_cast<UINT>((at[j-1]+1)*sizeof(T)),1,1};
                c->UpdateSubresource(buffer,0,&box,&data[i],0,0);
                i=j;
            }
        }
        template<class T> bool upload(ID3D11DeviceContext* c,ID3D11Buffer* buffer,const T* data,std::size_t bytes) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if(FAILED(c->Map(buffer,0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
            if(bytes)std::memcpy(mapped.pData,data,bytes);
            c->Unmap(buffer,0);return true;
        }
        Changes taken;   // render thread: what it took from handed, kept for its capacity
        void applyChanges(ID3D11DeviceContext* c) {
            {std::scoped_lock lock(handLock);std::swap(taken,handed);if(taken.full)gridWaiting.store(false,std::memory_order_release);}
            if(!taken.fresh)return;
            if(taken.full) {
                c->UpdateSubresource(gpu.stainBuffer,0,nullptr,taken.allRecords.data(),0,0);
                c->UpdateSubresource(gpu.nodeBuffer,0,nullptr,taken.allNodes.data(),0,0);
                c->UpdateSubresource(gpu.cellBuffer,0,nullptr,taken.allCells.data(),0,0);
                std::copy_n(taken.anchor,3,gpu.anchor);
            }
            put(c,gpu.stainBuffer,taken.recordAt,taken.records);
            put(c,gpu.nodeBuffer,taken.nodeAt,taken.nodes);
            put(c,gpu.cellBuffer,taken.cellAt,taken.cells);
            // A list that did not go up leaves no box drawn until the next one does.
            if(taken.blocksSent)gpu.blockCount=upload(c,gpu.blockBuffer,taken.blocks.data(),taken.blocks.size()*sizeof(Block))?static_cast<std::uint32_t>(taken.blocks.size()):(++failures,0u);
            gpu.floor=taken.floor;gpu.stainCount=taken.shown;
            taken.reset();
        }
        void report() {
            const auto now=GetTickCount64();
            if(now-lastReport<5000)return;
            lastReport=now;
            // A failed draw is told to everyone; the counts are the developer profiler's (DebugProfile).
            if(failures)spdlog::warn("World paint: {} draws failed in the last 5 s; that blood was not drawn",failures);
            if(profile::enabled.load(std::memory_order_relaxed)&&(drawn||failures||laid))
                spdlog::info("WORLD_PAINT laid={} dropped={} rebuilds={} overfull={} stainsShown={} blockBoxes={} poolBoxes={} framesDrawn={} failures={}",
                    laid,dropped,rebuilds,overfull,gpu.stainCount,gpu.blockCount,gpu.poolCount,drawn,failures);
            laid=dropped=rebuilds=overfull=drawn=failures=0;
        }
        bool compile(const char* body,const char* name,const char* target,ID3DBlob*& code) {
            // Blood ages as on bodies: surface paint's one definition of the stages.
            std::string text(kCommon);text+=surface_paint::kBloodAgeing;text+=body;
            ID3DBlob* errors{};
            const HRESULT result=D3DCompile(text.data(),text.size(),name,nullptr,nullptr,"main",target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
            if(FAILED(result))spdlog::error("World paint: {} did not compile: {}",name,errors?static_cast<const char*>(errors->GetBufferPointer()):"no message");
            release(errors);
            return SUCCEEDED(result);
        }
    }

    bool install() noexcept {
        try {
            std::ifstream file(kArtPath,std::ios::binary);
            if(!file){spdlog::error("World paint: {} is missing; world blood stays off",kArtPath);return false;}
            artFile.assign(std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>());
            if(!compile(kVertexShader,"SCISSORS world paint VS","vs_5_0",vertexCode)||!compile(kPixelShader,"SCISSORS world paint PS","ps_5_0",pixelCode))return false;
            kept.reserve(kMaxStains);
            spdlog::info("World paint: stain art read ({} bytes)",artFile.size());
            loaded.store(true,std::memory_order_release);
            return true;
        }catch(...){spdlog::error("World paint: install failed");return false;}
    }

    void stain(const RE::NiPoint3& point,const RE::NiPoint3& normal,const RE::NiPoint3& travel,float width,float length,std::uint16_t layer) noexcept {
        try {
            if(!vertexCode||!(width>0.0f)||!(length>0.0f)){++dropped;return;}
            const std::uint32_t space=spaceOfPlayer();
            const float n=std::sqrt(normal.x*normal.x+normal.y*normal.y+normal.z*normal.z);
            if(!space||n<1e-4f){++dropped;return;}
            const RE::NiPoint3 up{normal.x/n,normal.y/n,normal.z/n};
            // The art's top along the travel within the surface, else any direction in it.
            RE::NiPoint3 along{travel.x,travel.y,travel.z};
            const float into=along.x*up.x+along.y*up.y+along.z*up.z;
            along={along.x-up.x*into,along.y-up.y*into,along.z-up.z*into};
            float a=std::sqrt(along.x*along.x+along.y*along.y+along.z*along.z);
            if(a<1e-3f) {
                along=std::fabs(up.z)<0.9f?RE::NiPoint3{-up.y,up.x,0.0f}:RE::NiPoint3{0.0f,-up.z,up.y};
                a=std::sqrt(along.x*along.x+along.y*along.y+along.z*along.z);
            }
            along={along.x/a,along.y/a,along.z/a};
            const Kept k{point,up,along,width*0.5f,length*0.5f,layer,clockNow(),space,nextSequence++};
            std::uint32_t index{};
            if(kept.size()<kMaxStains){index=static_cast<std::uint32_t>(kept.size());kept.push_back(k);}
            else {
                index=static_cast<std::uint32_t>(keptNext);
                if(kept[index].space==cubes.space&&cubes.shown)--cubes.shown;
                kept[index]=k;keptNext=(keptNext+1)%kMaxStains;
            }
            ++laid;
            if(!gridDue&&space==cubes.space) {
                outgoing.recordAt.push_back(index);outgoing.records.push_back(recordOf(k));
                file(index,false);
                ++cubes.shown;
            }
        }catch(...){++dropped;}
    }

    std::size_t stainsNear(const RE::NiPoint3& centre,float radius,Near* out,std::size_t capacity) noexcept {
        if(!out||!capacity||!(radius>0.0f)||kept.empty())return 0;
        const std::uint32_t space=spaceOfPlayer();
        if(!space)return 0;
        const float now=clockNow();
        // kept is a ring once full: the newest stain is the one before keptNext.
        const std::size_t size=kept.size(),newest=size<kMaxStains?size-1:(keptNext+size-1)%size;
        std::size_t written{};
        for(std::size_t i=0;i<size&&written<capacity;++i) {
            const Kept& k=kept[(newest+size-i)%size];
            if(k.space!=space)continue;
            const RE::NiPoint3 d{k.point.x-centre.x,k.point.y-centre.y,k.point.z-centre.z};
            if(d.x*d.x+d.y*d.y+d.z*d.z>radius*radius)continue;
            out[written++]={k.point,k.normal,k.halfWidth,k.halfLength,std::max(0.0f,now-k.made)};
        }
        return written;
    }

    void publish() noexcept {
        try {
            if(!staged.empty()) {
                for(auto k:staged) {
                    k.sequence=nextSequence++;
                    if(kept.size()<kMaxStains)kept.push_back(k);
                    else {kept[keptNext]=k;keptNext=(keptNext+1)%kMaxStains;}
                }
                staged.clear();gridDue=true;
            }
            const std::uint32_t space=spaceOfPlayer();
            const bool newSpace=space!=cubes.space;
            if(renderNeedsGrid.exchange(false,std::memory_order_acq_rel)||newSpace)gridDue=true;
            if(gridDue){rebuild(space);gridDue=false;}
            // Cells whose newest stain has gone leave the list, and a changed list is sent whole.
            if(const auto floor=floorOf();floor!=cubes.liveFloor) {
                cubes.liveFloor=floor;
                const auto gone=std::remove_if(cubes.live.begin(),cubes.live.end(),[&](std::uint32_t at) {
                    if(cubes.cellNewest[at]>=floor)return false;
                    cubes.listed[at]=0;dropBlock(cubes.cells[at]);return true;
                });
                cubes.live.erase(gone,cubes.live.end());
            }
            if(cubes.blocks.used>kBlockSlots/4*3){resetBlocks();for(const auto at:cubes.live)holdBlock(cubes.cells[at]);}
            if(cubes.blocks.dirty){outgoing.blocks=cubes.blocks.drawn;outgoing.blocksSent=true;cubes.blocks.dirty=false;}
            outgoing.fresh=true;outgoing.floor=floorOf();outgoing.shown=cubes.shown;
            outgoing.anchor[0]=cubes.anchor.x;outgoing.anchor[1]=cubes.anchor.y;outgoing.anchor[2]=cubes.anchor.z;
            {
                std::scoped_lock lock(handLock);
                if(outgoing.full||!handed.fresh){std::swap(handed,outgoing);if(handed.full)gridWaiting.store(true,std::memory_order_release);}
                else if(handed.nodeAt.size()+outgoing.nodeAt.size()>kNodes)gridDue=true; // the render thread fell far behind: send it whole
                else {
                    const auto append=[](auto& to,const auto& from){to.insert(to.end(),from.begin(),from.end());};
                    append(handed.recordAt,outgoing.recordAt);append(handed.records,outgoing.records);
                    append(handed.nodeAt,outgoing.nodeAt);append(handed.nodes,outgoing.nodes);
                    append(handed.cellAt,outgoing.cellAt);append(handed.cells,outgoing.cells);
                    if(outgoing.blocksSent){std::swap(handed.blocks,outgoing.blocks);handed.blocksSent=true;}
                    handed.floor=outgoing.floor;handed.shown=outgoing.shown;
                }
            }
            outgoing.reset();
            anyStains.store(cubes.shown>0,std::memory_order_release);
            publishedClock.store(clockNow(),std::memory_order_release);
            if(poolsDirty||newSpace) {
                const auto pc=poolsPublished.load(std::memory_order_relaxed);
                buildPools(poolSnapshots[pc^1u],space);
                poolsPublished.store(pc^1u,std::memory_order_release);
                poolsDirty=false;
            }
        }catch(...){}
    }

    // WPNT version 2: a u32 count of spaces, each a saved form (plugin and
    // local ID, RPS SavedForm), then a u32 count of stains, each a Saved whose
    // `space` is an index into that table. No other version is read.
    namespace {
        namespace saved_forms=RPS::Runtime::SavedForms;
        using SavedFormDirectory=saved_forms::EngineFormDirectory<RE::TESDataHandler,RE::TESForm>;
        constexpr std::uint32_t kRecordVersion=2;
    }
    void save(const F4SE::SerializationInterface& io) noexcept {
        try {
            const float now=clockNow();
            auto* handler=RE::TESDataHandler::GetSingleton();
            if(!handler){spdlog::error("World paint: no data handler; world blood is not saved");return;}
            const SavedFormDirectory directory{*handler};
            // The spaces in first-seen order; a stain whose space names no loaded plugin is not saved.
            std::vector<std::uint32_t> spaceIds;std::vector<saved_forms::SavedForm> spaces;std::vector<std::uint32_t> unsavable;
            const auto indexOf=[&](std::uint32_t space)->std::optional<std::uint32_t> {
                for(std::size_t i=0;i<spaceIds.size();++i)if(spaceIds[i]==space)return static_cast<std::uint32_t>(i);
                if(std::find(unsavable.begin(),unsavable.end(),space)!=unsavable.end())return std::nullopt;
                auto saved=saved_forms::save(space,directory);
                if(!saved){unsavable.push_back(space);spdlog::warn("World paint: space {:08X} names no loaded plugin; its stains are not saved",space);return std::nullopt;}
                spaceIds.push_back(space);spaces.push_back(std::move(*saved));
                return static_cast<std::uint32_t>(spaceIds.size()-1);
            };
            // Oldest first, so a load that overflows keeps the newest.
            std::vector<Saved> stains;stains.reserve(kept.size());
            for(std::size_t n=0;n<kept.size();++n) {
                const auto& k=kept[(keptNext+n)%kept.size()];
                const auto index=indexOf(k.space);
                if(!index)continue;
                stains.push_back({{k.point.x,k.point.y,k.point.z},{k.normal.x,k.normal.y,k.normal.z},{k.along.x,k.along.y,k.along.z},
                    k.halfWidth,k.halfLength,k.layer,now-k.made,*index});
            }
            if(!io.OpenRecord('WPNT',kRecordVersion)){spdlog::error("World paint: the co-save refused its record; world blood is not saved");return;}
            const auto write=[&](const void* data,std::uint32_t bytes){return io.WriteRecordData(data,bytes);};
            const auto spaceCount=static_cast<std::uint32_t>(spaces.size()),count=static_cast<std::uint32_t>(stains.size());
            bool written=io.WriteRecordData(spaceCount);
            for(const auto& space:spaces)written=written&&saved_forms::write(space,write);
            written=written&&io.WriteRecordData(count)&&(stains.empty()||io.WriteRecordData(stains.data(),count*static_cast<std::uint32_t>(sizeof(Saved))));
            if(!written){spdlog::error("World paint: the co-save refused the stains; world blood is not saved");return;}
            spdlog::info("World paint: saved {} stains in {} spaces (version {})",count,spaceCount,kRecordVersion);
        }catch(...){spdlog::error("World paint: saving the stains failed");}
    }
    void load(const F4SE::SerializationInterface& io,std::uint32_t version,std::uint32_t remaining) noexcept {
        try {
            staged.clear();
            if(version!=kRecordVersion){spdlog::warn("World paint: stain record version {} is not read",version);return;}
            const float now=clockNow();
            // Every read stays within the record.
            const auto get=[&](auto& value) {
                if(sizeof(value)>remaining)return false;
                const auto got=io.ReadRecordData(&value,static_cast<std::uint32_t>(sizeof(value)));remaining-=got;return got==sizeof(value);
            };
            // The space table, resolved once per space; empty where it did not resolve.
            std::vector<std::optional<std::uint32_t>> spaces;
            {
                auto* handler=RE::TESDataHandler::GetSingleton();
                std::uint32_t spaceCount{};
                if(!handler||!get(spaceCount)||spaceCount>kMaxStains){spdlog::warn("World paint: stain record unreadable");return;}
                const SavedFormDirectory directory{*handler};
                const auto raw=[&](void* data,std::uint32_t bytes){return io.ReadRecordData(data,bytes);};
                spaces.reserve(spaceCount);
                for(std::uint32_t i=0;i<spaceCount;++i) {
                    const auto space=saved_forms::read(raw,remaining);
                    if(!space){spdlog::warn("World paint: stain record cut short in its spaces");return;}
                    const auto resolved=saved_forms::resolve(*space,directory);
                    if(resolved||resolved.status==saved_forms::Status::None) {spaces.push_back(resolved.formID);continue;}
                    spdlog::info("World paint: stains in {} {:06X} dropped: {}",space->file,space->id,saved_forms::statusName(resolved.status));
                    spaces.push_back(std::nullopt);
                }
            }
            std::uint32_t count{};
            if(!get(count))return;
            staged.reserve(std::min<std::size_t>(count,kMaxStains));
            std::size_t gone{};
            for(std::uint32_t i=0;i<count;++i) {
                Saved s{};
                if(!get(s))break;
                const auto space=s.space<spaces.size()?spaces[s.space]:std::nullopt;
                if(!space){++gone;continue;}
                staged.push_back({{s.point[0],s.point[1],s.point[2]},{s.normal[0],s.normal[1],s.normal[2]},{s.along[0],s.along[1],s.along[2]},
                    s.halfWidth,s.halfLength,static_cast<std::uint16_t>(s.layer),now-s.age,*space});
            }
            if(staged.size()>kMaxStains)staged.erase(staged.begin(),staged.end()-static_cast<std::ptrdiff_t>(kMaxStains));
            spdlog::info("World paint: loaded {} stains (version {}; {} in spaces no longer in the game)",staged.size(),version,gone);
        }catch(...){staged.clear();spdlog::error("World paint: loading the stains failed");}
    }
    void revert() noexcept {staged.clear();}

    void clearSession() noexcept {
        // Already clear: this runs every frame while blood is off, and a grid
        // marked due is rebuilt and published again each time.
        if(kept.empty()&&std::none_of(poolStates.begin(),poolStates.end(),[](const PoolState& state){return state.active;}))return;
        kept.clear();keptNext=0;gridDue=true;
        for(auto& state:poolStates)state=PoolState{};
        poolsDirty=true;
    }

    void pool(std::size_t slot,const RE::NiPoint3& origin,std::span<const float> depth,std::span<const float> ground,int grid,float cell,float age) noexcept {
        try {
            if(slot>=kMaxPools||grid<2||grid>kMaxPoolGrid||depth.size()!=static_cast<std::size_t>(grid*grid)||ground.size()!=depth.size())return;
            auto& state=poolStates[slot];
            state.active=true;state.origin=origin;state.cell=cell;state.age=age;state.grid=grid;state.space=spaceOfPlayer();
            state.cells.resize(depth.size());
            for(std::size_t i=0;i<depth.size();++i)state.cells[i]={depth[i],ground[i]};
            poolsDirty=true;
        }catch(...){++dropped;}
    }

    void removePool(std::size_t slot) noexcept {
        if(slot<kMaxPools&&poolStates[slot].active){poolStates[slot]=PoolState{};poolsDirty=true;}
    }

    bool pending() noexcept {
        if(anyStains.load(std::memory_order_acquire)||!poolSnapshots[poolsPublished.load(std::memory_order_acquire)].records.empty())return true;
        // Nothing to draw, but its objects to make or a whole grid to take (loaded).
        return loaded.load(std::memory_order_acquire)&&(!gpu.tried||(gpu.ready&&gridWaiting.load(std::memory_order_acquire)));
    }

    void render(const Frame& frame) noexcept {
        __try {
            [&]() {
                ++frames;
                auto* c=frame.context;
                const auto& pools=poolSnapshots[poolsPublished.load(std::memory_order_acquire)];
                if(!frame.depth||!frame.width||!frame.height)return;
                if(!gpu.tried&&!create(frame.device))spdlog::error("World paint: creating its shaders and buffers failed; world blood is off");
                if(!gpu.ready)return;
                applyChanges(c);
                if(!gpu.stainCount&&pools.records.empty())return;
                if(gpu.poolsUploaded!=pools.version) {
                    if(!upload(c,gpu.poolBuffer,pools.records.data(),pools.records.size()*sizeof(PoolRecord))||
                        !upload(c,gpu.poolCellBuffer,pools.cells.data(),pools.cells.size()*8)){++failures;return;}
                    gpu.poolsUploaded=pools.version;gpu.poolCount=static_cast<std::uint32_t>(pools.records.size());
                }
                // A box for every block and every pool, each once per eye.
                const std::uint32_t boxes=gpu.blockCount+gpu.poolCount;
                if(!boxes)return;
                const struct {float anchor[4];float target[4];float clock[4];std::uint32_t table[4];float surface[4];std::uint32_t counts[4];} constants{
                    {gpu.anchor[0],gpu.anchor[1],gpu.anchor[2],kCube},
                    {static_cast<float>(frame.width),static_cast<float>(frame.height),frame.stereo?1.0f:0.0f,0.0f},
                    {publishedClock.load(std::memory_order_acquire),0.0f,0.0f,0.0f},
                    {static_cast<std::uint32_t>(kTableSize-1),kProbes,gpu.poolCount,gpu.floor},
                    {kSameSurface,kSameSurfacePerHalf,0.0f,0.0f},
                    {gpu.blockCount,gpu.poolCount,static_cast<std::uint32_t>(kBlockCubes),0u}};
                static_assert(sizeof(constants)==96);
                if(!upload(c,gpu.constants,&constants,sizeof(constants))){++failures;return;}
                D3D11_VIEWPORT viewport{0.0f,0.0f,static_cast<float>(frame.width),static_cast<float>(frame.height),0.0f,1.0f};
                c->RSSetViewports(1,&viewport);
                c->OMSetRenderTargets(3,frame.targets,nullptr);
                c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.noDepth,0);c->RSSetState(gpu.raster);
                c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                c->VSSetShader(gpu.vs,nullptr,0);c->PSSetShader(gpu.ps,nullptr,0);
                c->VSSetConstantBuffers(11,1,&gpu.constants);c->PSSetConstantBuffers(11,1,&gpu.constants);
                ID3D11ShaderResourceView* views[7]{frame.depth,gpu.stainView,gpu.cellView,gpu.nodeView,gpu.artView,gpu.poolView,gpu.poolCellView};
                c->PSSetShaderResources(0,7,views);c->PSSetSamplers(0,1,&gpu.sampler);
                // The vertex shader reads the boxes; what the engine had bound there goes back.
                ID3D11ShaderResourceView* engineViews[2]{};
                c->VSGetShaderResources(0,2,engineViews);
                ID3D11ShaderResourceView* boxViews[2]{gpu.blockView,gpu.poolView};
                c->VSSetShaderResources(0,2,boxViews);
                c->DrawInstanced(36,boxes*(frame.stereo?2u:1u),0,0);
                c->VSSetShaderResources(0,2,engineViews);
                for(auto*& view:engineViews)release(view);
                ID3D11ShaderResourceView* none[7]{};
                c->PSSetShaderResources(0,7,none);
                ++drawn;
            }();
        }__except(EXCEPTION_EXECUTE_HANDLER){++failures;}
        report();
    }
}
