#pragma once

// The text of every surface paint shader, as SCISSORS compiles it in game
// (SurfacePaint.cpp). A pixel shader is compiled after kBloodAgeing
// (SurfacePaint.h), kPaintCommon and kPaintSurround. No engine types: the
// offline lab compiles the same text.
namespace scissors::surface_paint {
        // ---- Shaders ----
        // The vertex shader repeats the engine's skinned lighting VS
        // (vs0134): eye from the instance, bone rows less the eye's origin,
        // the fourth weight as 1 minus the others, the eye's view-projection
        // from the engine's own camera buffer (b12) and its stereo squeeze and
        // seam distances (b8). It passes the stored (bind) position on, and
        // the ray from the eye to the vertex carried into bind space through
        // the inverse of the vertex's blended bone matrix (holes march it).
        inline constexpr char kVertexShader[]=R"(
cbuffer Camera : register(b12) { float4 camera[77]; };
cbuffer Stereo : register(b8) { float4 stereo; };
// uv: the material's texture offset (xy) and scale (zw), as its lighting shader applies them.
cbuffer Bones : register(b10) { float4 shape; float4 uv; float4 bones[768]; };
struct In { float4 position : POSITION; float4 normal : NORMAL; float4 weights : BLENDWEIGHT; float4 indices : BLENDINDICES; float2 texcoord : TEXCOORD; uint instance : SV_InstanceID; };
struct Out { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; float2 texcoord : TEXCOORD2; float cull : SV_CullDistance; float clip : SV_ClipDistance; };
static const float kFaceGrazing = 0.15;
Out main(In v) {
    Out o;
    uint eye = v.instance & 1;
    int4 row = (int4)(v.indices * 765.01);
    float weight[4] = { v.weights.x, v.weights.y, v.weights.z, 1.0 - saturate(v.weights.x + v.weights.y + v.weights.z) };
    float3 origin = camera[59 + eye].xyz;
    float4 r0 = 0, r1 = 0, r2 = 0;
    [unroll] for (int i = 0; i < 4; ++i) {
        r0 += weight[i] * (bones[row[i]]     - float4(0, 0, 0, origin.x));
        r1 += weight[i] * (bones[row[i] + 1] - float4(0, 0, 0, origin.y));
        r2 += weight[i] * (bones[row[i] + 2] - float4(0, 0, 0, origin.z));
    }
    float3 normal = v.normal.xyz * 2.0 - 1.0;
    float4 p = float4(v.position.xyz, 1.0);
    float4 world = float4(dot(p, r0), dot(p, r1), dot(p, r2), 1.0);
    // shape.x: how far a face's redraw stands off its skin, for its depth
    // only. The pixel stays the skin's own: moved out along the normal, a
    // face's edge left the head's rear part and the body, which take no
    // lift, and the bare skin showed along the seam. The depth is the one a
    // shell shape.x off the skin has on this pixel's own ray: the point drawn
    // back toward the eye by shape.x over the cosine between the ray and the
    // skin's normal. The vanilla face copies are such a shell (Decals.cpp),
    // and seen at an angle a shell lies farther along the ray than its
    // offset: a point lifted along the normal alone went behind them past
    // 35 degrees, so close up the paint sank into the face wherever the skin
    // turned from the eye. kFaceGrazing bounds the draw-back at the silhouette.
    float3 outward = float3(dot(normal, r0.xyz), dot(normal, r1.xyz), dot(normal, r2.xyz));
    float range = max(length(world.xyz), 1e-3);
    float facing = max(abs(dot(normalize(outward), world.xyz)) / range, kFaceGrazing);
    float4 lifted = float4(world.xyz * (1.0 - min(shape.x / facing, 0.5 * range) / range), 1.0);
    uint m = 12 + 4 * eye;
    float4 clip = float4(dot(camera[m], world), dot(camera[m + 1], world), dot(camera[m + 2], world), dot(camera[m + 3], world));
    float2 depth = float2(dot(camera[m + 2], lifted), dot(camera[m + 3], lifted));
    clip.z = depth.x / depth.y * clip.w;
    float side = eye == 0 ? -1.0 : 1.0, shift = eye == 0 ? 0.5 : -0.5;
    o.cull = 1.0; o.clip = 1.0;
    if (stereo.x > 0.0) { float seam = clip.x * side + clip.w; o.cull = seam; o.clip = seam; }
    clip.x = clip.x * (2.0 - stereo.x) * 0.5 - clip.w * shift * stereo.x;
    o.position = clip;
    o.bind = v.position.xyz;
    // world is relative to this eye, so it is the eye-to-vertex ray; the inverse of the rows' 3x3 by cofactors.
    float3 c0 = cross(r1.xyz, r2.xyz), c1 = cross(r2.xyz, r0.xyz), c2 = cross(r0.xyz, r1.xyz);
    o.view = (c0 * world.x + c1 * world.y + c2 * world.z) / dot(r0.xyz, c0);
    // The skin point itself, unlifted, and the parts of its clip z and w (the
    // eye's rows dotted with it, then their constants): both are linear in
    // the point, so they interpolate exactly to the pixel's own (sceneBehind).
    o.eye = world.xyz;
    o.depthOf = float4(dot(camera[m + 2].xyz, world.xyz), camera[m + 2].w, dot(camera[m + 3].xyz, world.xyz), camera[m + 3].w);
    o.texcoord = v.texcoord * uv.zw + uv.xy;
    return o;
}
)";
        // An item's rigid shape (the player's weapon, held or dropped),
        // painted right after the engine's own G-buffer draw of it, takes its
        // world rows from the per-object buffer that draw left bound (b2),
        // not from the shape's world transform: the held weapon's world moves
        // after the engine has filled b2 for the frame, so a redraw from it
        // lands off the drawn blade, and a redraw of a dropped weapon from
        // its world in the G-buffer end pass painted almost nothing once it
        // lay on the ground. Every unskinned
        // G-buffer lighting VS of the VR shader package (2074 and its
        // families, cb2 7 to 18 rows) keeps the world rows in rows 0-2
        // (scale in the 3x3, translation in .w) and composes them with b12's
        // per-eye view-projection less the eye's origin, as this one does, so
        // its pixels and depths are the engine's. Its outputs are the skinned
        // VS's, matched register for register by every paint PS; the stored
        // position is its bind (vertex frame) position, with no lift.
        inline constexpr char kItemVertexShader[]=R"(
cbuffer Camera : register(b12) { float4 camera[77]; };
cbuffer Stereo : register(b8) { float4 stereo; };
cbuffer Object : register(b2) { float4 object[7]; };
cbuffer Bones : register(b10) { float4 shape; float4 uv; float4 bones[768]; };
struct In { float4 position : POSITION; float2 texcoord : TEXCOORD; uint instance : SV_InstanceID; };
struct Out { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; float2 texcoord : TEXCOORD2; float cull : SV_CullDistance; float clip : SV_ClipDistance; };
Out main(In v) {
    Out o;
    uint eye = v.instance & 1;
    float3 origin = camera[59 + eye].xyz;
    float4 r0 = object[0] - float4(0, 0, 0, origin.x), r1 = object[1] - float4(0, 0, 0, origin.y), r2 = object[2] - float4(0, 0, 0, origin.z);
    float4 p = float4(v.position.xyz, 1.0);
    float4 world = float4(dot(p, r0), dot(p, r1), dot(p, r2), 1.0);
    uint m = 12 + 4 * eye;
    float4 clip = float4(dot(camera[m], world), dot(camera[m + 1], world), dot(camera[m + 2], world), dot(camera[m + 3], world));
    float side = eye == 0 ? -1.0 : 1.0, shift = eye == 0 ? 0.5 : -0.5;
    o.cull = 1.0; o.clip = 1.0;
    if (stereo.x > 0.0) { float seam = clip.x * side + clip.w; o.cull = seam; o.clip = seam; }
    clip.x = clip.x * (2.0 - stereo.x) * 0.5 - clip.w * shift * stereo.x;
    o.position = clip;
    o.bind = v.position.xyz;
    float3 c0 = cross(r1.xyz, r2.xyz), c1 = cross(r2.xyz, r0.xyz), c2 = cross(r0.xyz, r1.xyz);
    o.view = (c0 * world.x + c1 * world.y + c2 * world.z) / dot(r0.xyz, c0);
    o.eye = world.xyz;
    o.depthOf = float4(dot(camera[m + 2].xyz, world.xyz), camera[m + 2].w, dot(camera[m + 3].xyz, world.xyz), camera[m + 3].w);
    o.texcoord = v.texcoord * uv.zw + uv.xy;
    return o;
}
)";
        // Every mark is a capsule in bind space (a soak is one of zero length,
        // a run a chain of them) that covers the skin within its radius, its
        // rim broken by value noise in bind space, so a soak never shows a
        // perfect circle and a run's width wanders along it.
        // Fresh blood is wet: it raises the gloss and specular channels the
        // engine's own wetness raises (a MAX blend, never lowering the skin's
        // own), and loses that as it clots and crusts (kBloodAgeing, compiled
        // in ahead of this), its colour going from bright red through a deep
        // clot red to a crust, dark where it was thick and rusty where thin.
        // count.x marks, count.y holes, count.z flags (bit 0 flesh loaded,
        // bit 1 linearise it, bits 2-3 the shape's SurfaceClass), count.w a
        // strand's alpha threshold; clock.x: now, in seconds. Each
        // mark three rows of t5: (start, radius), (end, strength), (made,
        // kind); each hole four rows of t6: (centre, radius across), (axis
        // into the body, depth), (across, radius to the side), (made, ragged,
        // band, profile).
        // A pixel tests only the marks and holes that can reach it: t7 is a
        // grid over the paint's bind-space bounds (grid: origin, cell size;
        // cells: dims, cell count), each cell's mark range (offset, count) at
        // 2 * cell, its hole range at 2 * (cells.w + cell), and the lists they
        // point to in ascending index order, so the result is the full loop's.
        // A pixel outside the grid has no paint.
        // clock.y and clock.z undo the viewport's depth range the scene depth
        // was written with (low, 1 / span) in sceneBehind: the held weapon's
        // first-person pass can write a squeezed range; the G-buffer end pass
        // writes 0..1 (0, 1).
inline constexpr char kPaintCommon[]=R"(
cbuffer Stains : register(b11) { uint4 count; float4 clock; float4 grid; uint4 cells; };
StructuredBuffer<float4> markRows : register(t5);
StructuredBuffer<float4> hole : register(t6);
StructuredBuffer<uint> gridList : register(t7);
bool cellAt(float3 p, out uint cell) {
    int3 c = (int3)floor((p - grid.xyz) / grid.w);
    cell = 0;
    if (any(c < 0) || any(c >= (int3)cells.xyz)) return false;
    cell = ((uint)c.z * cells.y + (uint)c.y) * cells.x + (uint)c.x;
    return true;
}
struct Out { float4 albedo : SV_Target0; float4 material : SV_Target1; float4 specular : SV_Target2; };
struct In { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; };
// Paint touches only a pixel where its shape is the surface the engine drew:
// a shape still in the scene but no longer drawn (a destroyed head) passed the
// depth test against whatever lay behind it and painted its outline there.
// t2 is the scene depth (read-only DSV bound beside it). The scene's point on
// this pixel's ray is s times the skin point (the eye is the origin): from
// d = (s a + aw) / (s b + bw), s = (aw - d bw) / (d b - a), exact for the
// eye's own projection whatever its depth direction, and (s - 1) |eye| is how
// far behind the skin, in units along the ray, the drawn surface lies.
// kSceneTolerance covers only what can tell the drawn skin from its redraw:
// the skin point is the unlifted one, so a face's lift and the raster depth
// bias do not enter; the engine's skinning and ours differ by float rounding;
// what remains is the depth target's own quantisation, which grows with the
// square of the distance and stays well under a unit wherever a mark still
// covers a pixel. Anything nearer (the vanilla face copies, decals, whatever
// stands in front) reads as negative and is the depth test's to judge. One
// unit is far under the distance from a head's skin to the floor or wall
// behind it.
Texture2D<float> sceneDepth : register(t2);
static const float kSceneTolerance = 1.0;
float sceneBehind(In i) {
    float d = (sceneDepth.Load(int3(i.position.xy, 0)) - clock.y) * clock.z;
    float s = (i.depthOf.y - d * i.depthOf.w) / (d * i.depthOf.z - i.depthOf.x);
    return (s - 1.0) * length(i.eye);
}
float hash(float3 p) { p = frac(p * 0.3183099 + 0.1); p *= 17.0; return frac(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float noise(float3 x) {
    float3 i = floor(x), f = frac(x); f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(lerp(hash(i), hash(i + float3(1,0,0)), f.x), lerp(hash(i + float3(0,1,0)), hash(i + float3(1,1,0)), f.x), f.y),
                lerp(lerp(hash(i + float3(0,0,1)), hash(i + float3(1,0,1)), f.x), lerp(hash(i + float3(0,1,1)), hash(i + float3(1,1,1)), f.x), f.y), f.z);
}
// A bruise's tint by its age in seconds: a red flush that darkens to purple
// within a minute and settles blue-purple by three (linear colours).
float3 bruiseTint(float age) {
    float3 c = lerp(float3(0.80, 0.45, 0.42), float3(0.55, 0.30, 0.42), smoothstep(10.0, 60.0, age));
    return lerp(c, float3(0.42, 0.30, 0.48), smoothstep(60.0, 180.0, age));
}
// A flush's tint by its age in seconds (mark kind 5, the trauma halo round a
// shot, a stab or a cut): a red, inflamed ring that deepens to a dusky red
// within minutes and stays red. It never takes a bruise's blue-purple: round
// every bullet hole that read as a grey, sooty stain a few minutes on.
float3 flushTint(float age) {
    return lerp(float3(0.84, 0.52, 0.49), float3(0.70, 0.40, 0.38), smoothstep(30.0, 240.0, age));
}
// One droplet of a blood speckle (mark kind 2) at p, from a lattice of
// bind-space cells of `size`: a cell holds a droplet when its hash falls
// under `density`, of radius up to `largest`, centred where it stays inside
// its cell, so a point tests its own cell only and the speckle is a function
// of the bind position alone. footprint, the pixel's size in bind space,
// softens a droplet's edge and fades one smaller than a pixel to its share
// of it, so far droplets do not sparkle.
float droplet(float3 p, float size, float largest, float density, float footprint) {
    float3 c = floor(p / size);
    // One hash decides whether the cell has a droplet and, below density, how big it is.
    float roll = hash(c + 93.1);
    if (roll >= density) return 0.0;
    float r = largest * (0.35 + 0.65 * roll / density);
    float margin = largest / size;
    float3 centre = (c + margin + float3(hash(c), hash(c + 17.3), hash(c + 41.7)) * (1.0 - 2.0 * margin)) * size;
    float d = distance(p, centre);
    return saturate((r - d) / max(footprint, r * 0.35) + 0.5) * saturate(r / max(footprint, 1e-4));
}
// The fine droplets (5 mm cells, up to 1.3 mm across) and the few larger ones
// (19 mm cells, up to 4 mm) that a speckle of this density lays here.
float speckleAt(float3 p, float density, float footprint) {
    return max(droplet(p, 0.35, 0.09, density * 0.8, footprint), droplet(p, 1.3, 0.28, density * 0.25, footprint));
}
// The shape's surface class (count.z bits 2-3, surface_paint::SurfaceClass):
// 0 skin, 1 absorbent (cloth), 2 hard (armour plates). It shapes blood
// marks (kind 0) only; bruises and speckles differ by gloss alone.
// Skin is the reference and its every constant is the one it always had.
// Absorbent: the blood wicks along the weave. A mark's radius grows with its
// age from kWickStart to kWickMax times its own, fast at first and ever
// slower (as the square root of time, capillary spreading), stopping at
// kWickSeconds, a pure function of age; its edge is soft (kEdge) and torn by
// a second, finer noise stretched across bind Z (kWeave), the one extra
// noise. Hard: no patch, only a splash of what landed: kHardShare of the
// radius, never less than kHardSplash nor more than the radius itself, a
// sharp edge and a calmer rim. buildGrid files each mark with this reach.
static const float kWickStart = 1.15, kWickMax = 1.8, kWickSeconds = 30.0;
static const float kHardShare = 0.35, kHardSplash = 0.6;
static const float kEdge[3] = { 3.0, 1.5, 8.0 };
static const float kRimShare[3] = { 1.0, 1.0, 0.4 };
static const float3 kWeave = float3(2.6, 2.6, 1.1);
static const float kWeaveRim = 0.4;
// A hard surface's film is thin: it dries sooner.
static const float kThickShare[3] = { 1.0, 1.0, 0.75 };
// Cloth keeps a faint sheen only while the blood is very fresh.
static const float kClothSheenSeconds = 8.0;
uint surfaceClass() { return (count.z >> 2) & 3u; }
// The marks covering a point: blood cover, its freshest blood (life: a
// mark's cover times 1 - stage / 2, kept at its largest, so new blood over
// old shows new) and its thickest (thick), then the stage those give; and
// the strongest bruise with its age. A crust is drawn whole: flaked along
// crack lines it read as charred, broken skin on a body.
// sheen: the cover of blood still under kClothSheenSeconds old (cloth's gloss).
// footprint: the pixel's size in bind space. A mark's thickness is its
// strength, thinning over the outer half of its radius (a soak's edge, a
// run's faint end), wider than its cover's edge, so a soak dries from its
// rim; a speckle's droplets are thin.
// A burn (kind 3) is heat, never blood: it adds nothing to the blood's cover,
// thickness, stage or sheen. Its heat (burn) falls from the capsule to none at
// its radius, broken by the blood's rim noise; its char (scorch) is a core
// that grows with strength, none up to kCharFrom and kCharReach of the radius
// at full strength, its edge torn by that noise kCharTear times as hard, so a
// flame's char lies in irregular patches. burnAge: the strongest heat's age
// (a skin burn's flush darkens with it; the char never ages). Blisters (skin
// only) are one more noise, kBlisterScale cells a unit, over the heated ring,
// faded before a pixel spans one.
static const float kSpeckleThickness = 0.1;
// A coat is a film on a blade: thinner than a soak (it dries sooner), its stop
// line about a twentieth of a unit sharp, wandering 0.3 units.
static const float kCoatTail = 0.6, kCoatThickness = 0.6, kCoatRagged = 0.3, kCoatLine = 20.0;
static const float kCharFrom = 0.5, kCharReach = 0.6, kCharTear = 1.6, kBlisterScale = 2.4;
// wanted: kBloodMarks (blood, speckles and coats, which cover the surface),
// kTintMarks (bruises, flushes and burns, which tint it) or both. The two are
// drawn apart on a body (kPixelShader the tints, kHoleShader the cover), so
// each passes the other's marks after reading their kind alone.
static const uint kBloodMarks = 1u, kTintMarks = 2u;
struct Marks { float cover, life, thick, stage, bruise, bruiseAge, flush, flushAge, sheen, burn, scorch, burnAge, blister; };
Marks marksAt(float3 p, uint cell, float footprint, uint wanted) {
    Marks k = (Marks)0;
    uint first = gridList[2 * cell], listed = gridList[2 * cell + 1];
    uint surface = surfaceClass();
    float rim = (noise(p * 0.7) - 0.5) * 0.6 * kRimShare[surface];
    [branch] if (surface == 1u) rim += (noise(p * kWeave + 5.3) - 0.5) * kWeaveRim;
    for (uint m = 0; m < listed; ++m) {
        uint n = gridList[first + m];
        float4 made = markRows[n * 3 + 2];
        // Kinds 1, 3 and 5 tint; 0, 2 and 4 are blood.
        uint kind = (uint)(made.y + 0.5);
        if ((wanted & ((kind & 1u) != 0u ? kTintMarks : kBloodMarks)) == 0u) continue;
        float4 head = markRows[n * 3], tail = markRows[n * 3 + 1];
        float3 a = head.xyz, ab = tail.xyz - a;
        float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-6));
        float reach = distance(p, a + ab * t);
        float d = reach / head.w;
        float age = clock.x - made.x;
        if (made.y > 4.5) {
            // A flush (kind 5), the last kind: the inflamed skin round an
            // opening, there at once and a little wider within a minute.
            float f = tail.w * (0.6 + 0.4 * saturate(age / 60.0)) * (1.0 - smoothstep(0.15, 1.0, d + rim * 0.4));
            if (f > k.flush) { k.flush = f; k.flushAge = age; }
            continue;
        }
        if (made.y > 3.5) {
            // A coat (kind 4). Blood over a blade from its tip (head, round)
            // to where the skin stopped it (tail): cut off there in a clean
            // line wandering by kCoatRagged units, and thinning toward the
            // stop to kCoatTail of its strength.
            // A coat of no length is a round splat (a blunt face, a bash).
            float span = length(ab);
            float u = span > 0.01 ? dot(p - a, ab) / (span * span) : 0.0;
            float stop = span > 0.01 ? saturate((1.0 + (noise(p * 3.1 + 11.7) - 0.5) * kCoatRagged / span - u) * span * kCoatLine) : 1.0;
            float c = tail.w * lerp(1.0, kCoatTail, saturate(u)) * stop * saturate((1.0 - d + rim) * kEdge[surface]);
            if (c <= 0.0) continue;
            float thickness = c * kCoatThickness;
            k.cover = max(k.cover, c);
            k.life = max(k.life, c * (1.0 - 0.5 * bloodStage(age, thickness)));
            k.thick = max(k.thick, thickness);
            k.sheen = max(k.sheen, c * (1.0 - saturate(age / kClothSheenSeconds)));
            continue;
        }
        if (made.y > 2.5) {
            // A burn.
            float e = d + rim * 0.5;
            if (e >= 1.0) continue;
            float core = saturate((tail.w - kCharFrom) / (1.0 - kCharFrom)) * kCharReach;
            // The char stays inside the heat that made it, however the noise tears it.
            k.scorch = max(k.scorch, saturate((core - d - rim * kCharTear) * 8.0) * (1.0 - smoothstep(0.5, 0.9, e)));
            float heat = tail.w * (1.0 - smoothstep(0.15, 1.0, e));
            if (heat > k.burn) { k.burn = heat; k.burnAge = age; }
            continue;
        }
        if (made.y > 1.5) {
            // A speckle: blood like any mark, but in droplets that thin to none at its radius.
            if (d >= 1.0) continue;
            float c = speckleAt(p, tail.w * (1.0 - d) * (1.0 - d), footprint);
            if (c <= 0.0) continue;
            k.cover = max(k.cover, c);
            k.life = max(k.life, c * (1.0 - 0.5 * bloodStage(age, kSpeckleThickness)));
            k.thick = max(k.thick, min(c, kSpeckleThickness));
            k.sheen = max(k.sheen, c * (1.0 - saturate(age / kClothSheenSeconds)));
            continue;
        }
        if (made.y > 0.5) {
            // A bruise: soft and mottled, it spreads and deepens over two minutes.
            float grow = 0.35 + 0.65 * saturate(age / 120.0);
            float b = tail.w * grow * (1.0 - smoothstep(0.15, 1.0, d + rim * 0.4)) * (0.75 + 0.5 * noise(p * 1.3));
            if (b > k.bruise) { k.bruise = b; k.bruiseAge = age; }
            continue;
        }
        // Blood: its radius by the surface (above).
        if (surface == 1u) d = reach / (head.w * (kWickStart + (kWickMax - kWickStart) * sqrt(saturate(age / kWickSeconds))));
        else if (surface == 2u) d = reach / min(head.w, max(kHardSplash, head.w * kHardShare));
        float c = tail.w * saturate((1.0 - d + rim) * kEdge[surface]);
        if (c <= 0.0) continue;
        float thickness = tail.w * saturate((1.0 - d + rim) * 2.0) * kThickShare[surface];
        k.cover = max(k.cover, c);
        k.life = max(k.life, c * (1.0 - 0.5 * bloodStage(age, thickness)));
        k.thick = max(k.thick, thickness);
        k.sheen = max(k.sheen, c * (1.0 - saturate(age / kClothSheenSeconds)));
    }
    if (k.cover > 0.0) k.stage = 2.0 * (1.0 - saturate(k.life / k.cover));
    [branch] if (k.burn > 0.05 && surface == 0u)
        k.blister = smoothstep(0.7, 0.78, noise(p * kBlisterScale + 71.3)) * saturate(2.5 * k.burn - 0.5) * (1.0 - k.scorch) * (1.0 - smoothstep(0.06, 0.15, footprint));
    return k;
}
// Blood on a body, a weapon or hair is the palette's own albedo (bloodColour,
// kBloodAgeing) at the marks' stage and thickness, laid over the surface by
// its opacity (bloodOpacity), as world blood is: the red is the same on pale
// skin, dark skin, cloth and steel, and the same as the stain on the floor.
// Cloth drinks the blood: fresh, it is already kClothDamp of the way to a
// clot's dark red, a damp dark patch, and it dries to a stiff dark brown
// stain at least kClothCrust of the way to a thick crust, wherever it lay.
static const float kClothDamp = 0.5, kClothCrust = 0.7;
float3 bloodOf(Marks k) {
    BloodAge g = ageOf(k.stage);
    float thick = smoothstep(0.25, 0.85, k.thick);
    if (surfaceClass() == 1u) { thick = max(thick, kClothCrust); g.clot = kClothDamp + (1.0 - kClothDamp) * g.clot; }
    return bloodColour(g, thick);
}
// How much of the surface the blood hides, from its cover (a mark's strength
// times its edge's ramp): kOpacity.x times the cover, so blood of two thirds
// strength and up hides the surface wholly and only its rim thins out, up to
// kOpacity.y, by surface class. Cloth keeps a trace of its weave.
static const float2 kOpacity[3] = { float2(1.5, 1.0), float2(1.5, 0.94), float2(1.5, 1.0) };
float bloodOpacity(Marks k) {
    float2 o = kOpacity[surfaceClass()];
    return min(saturate(k.cover * o.x), o.y);
}
// The wet look a mark pixel takes, by the surface: skin the blood's own;
// cloth a faint sheen (kClothSheen) of its very fresh blood only; a hard
// surface's thin film a little glossier (kHardGloss).
static const float kClothSheen = 0.35, kHardGloss = 1.15;
float wetOf(Marks k) {
    float wet = ageOf(k.stage).wet;
    uint surface = surfaceClass();
    return surface == 1u ? kClothSheen * k.sheen * wet : k.cover * wet * (surface == 2u ? kHardGloss : 1.0);
}
)";
        // What every paint pixel shader takes after kPaintCommon, in a second
        // string because one raw string may hold no more than the compiler's
        // 16380 characters: the marks' tints, then an opening's shape and
        // surround, which the hole and hair overlay shaders share.
inline constexpr char kPaintSurround[]=R"(
// A burn's multiplier (linear) by surface class, which hair shaders give as
// cloth's (a singe, no blisters): skin a red, heat-flushed burn that darkens
// to a dusky red-brown over minutes (kBurnAgedBy), pale blisters in it and
// black-brown char at its core; cloth a brown singe round its char; hard
// armour a faint heat stain round black soot. Never wet: no gloss is raised.
static const float3 kBurnFlush[3] = { float3(0.80, 0.36, 0.30), float3(0.55, 0.40, 0.27), float3(0.72, 0.68, 0.64) };
static const float3 kBurnAged = float3(0.55, 0.24, 0.20), kBlisterTint = float3(0.95, 0.80, 0.62);
static const float2 kBurnAgedBy = float2(30.0, 300.0);
static const float3 kCharTint[3] = { float3(0.050, 0.032, 0.024), float3(0.040, 0.030, 0.024), float3(0.075, 0.072, 0.070) };
float3 burnTint(Marks k, uint surface) {
    float3 flush = kBurnFlush[surface];
    if (surface == 0u) flush = lerp(lerp(flush, kBurnAged, smoothstep(kBurnAgedBy.x, kBurnAgedBy.y, k.burnAge)), kBlisterTint, k.blister);
    return lerp(lerp(float3(1.0, 1.0, 1.0), flush, saturate(k.burn)), kCharTint[surface], saturate(k.scorch));
}
// What bruises, flushes and burns multiply the surface's colour by; blood is not a tint (bloodOf).
float3 tintOf(Marks k, uint burnSurface) {
    float3 tint = lerp(float3(1.0, 1.0, 1.0), bruiseTint(k.bruiseAge), saturate(k.bruise));
    [branch] if (k.flush > 0.0) tint *= lerp(float3(1.0, 1.0, 1.0), flushTint(k.flushAge), saturate(k.flush));
    [branch] if (k.burn > 0.0 || k.scorch > 0.0) tint *= burnTint(k, burnSurface);
    return tint;
}
// A hole's elliptical cone, narrowing to 55% at its depth: below 1 inside.
float across(float3 q, float3 axis, float3 major, float3 minor, float rMajor, float rMinor, float depth) {
    float x = dot(q, major) / rMajor, y = dot(q, minor) / rMinor;
    return sqrt(x * x + y * y) / (1.0 - 0.45 * saturate(dot(q, axis) / depth));
}
// How far past an opening's edge a point lies, in game units: its normalised
// radius past the edge (open - 1, ragged included) times the opening's own
// radius in the point's direction round the axis. A band measured in radii
// would be a hair across a slit and long past its ends; this is as wide
// everywhere round it.
float edgeGap(float3 q, float3 major, float3 minor, float rMajor, float rMinor, float open) {
    float x = dot(q, major), y = dot(q, minor);
    return (open - 1.0) * length(float2(x, y)) / max(length(float2(x / rMajor, y / rMinor)), 1e-3);
}
// The damaged skin round an opening, by what made it (row 3 .w,
// HoleProfile: bullet entry, bullet exit, crater, slit, split): a torn lip
// at the edge, kLipShare of the band wide and wandering by kLipUneven,
// darkest and wet; past it the band (row 3 .z, game units) from its inner to
// its outer colour, fading into the skin with a mottled edge torn by
// kBandTear. Nothing shows past kBandReach bands (buildGrid's reach). Linear
// colours. The entry is the reference: a tight collar nearly black at the
// edge. Exits and craters are everted and torn: a wide, uneven raw red lip.
// A slit has a thin wet dark-red lip and almost no band; a split's edges are
// bruised and swollen, dull red-purple. Ageing (g, the hole's own, of
// kHoleThickness: a wound's blood lies thick) shifts the profile's colours
// without replacing them: the lip darkens toward a clot, then a dark crust,
// never lighter than its own colour, so an entry's collar stays nearly black;
// the band dries toward a darker, browner scab; the wet look dulls with the
// blood's.
static const float kHoleThickness = 0.85;
static const float3 kClotLip = kBloodClotThick, kCrustLip = kBloodCrustThick * 0.5;
// The scab darkens a band and keeps its red: green and blue kept above red
// (0.55, 0.85, 0.7) turned a split's red-purple band grey.
static const float3 kScabTint = float3(0.62, 0.66, 0.55);
static const float kBandReach = 1.5;
// Energy wounds (profiles 5 laser, 6 plasma) are cauterised: no blood ages on
// them (their caller passes no BloodAge), and their colours follow the
// surface class: on skin a char lip, black-brown, then a seared band from
// cooked brown to a heat red that fades into the burn mark laid round it; on
// cloth a char lip and a singed brown band; on hard armour a soot lip and a
// faint heat stain. Plasma's lip is melted to a glaze (kPlasmaGlaze, gloss
// with no wet look and no ageing) and carries a faint green residue in
// patches (kPlasmaResidue, albedo only). A value past the last profile (a
// corrupted save) draws as a bullet's entry.
static const uint kProfiles = 7;
static const float kLipShare[7] = { 0.35, 0.55, 0.5, 0.5, 0.3, 0.4, 0.55 };
static const float kLipUneven[7] = { 0.3, 0.9, 1.0, 0.4, 0.5, 0.15, 0.8 };
static const float kBandTear[7] = { 0.0, 0.45, 0.6, 0.1, 0.2, 0.1, 0.4 };
static const float kBandOpacity[7] = { 0.95, 0.8, 0.85, 0.35, 0.65, 0.85, 0.9 };
// A lip that is raw and bleeding (exit, crater, slit) is the palette's fresh blood; an entry's collar and a split's bruised edge are skin.
static const float3 kLipColour[5] = { float3(0.010, 0.0015, 0.001), kBloodFreshThin, kBloodFreshThin * 0.92, kBloodFreshThick * 0.7, float3(0.07, 0.010, 0.012) };
static const float3 kBandInner[5] = { float3(0.020, 0.004, 0.003), float3(0.24, 0.035, 0.028), float3(0.22, 0.030, 0.024), float3(0.20, 0.05, 0.04), float3(0.16, 0.040, 0.070) };
static const float3 kBandOuter[5] = { float3(0.050, 0.012, 0.009), float3(0.30, 0.09, 0.07), float3(0.28, 0.08, 0.065), float3(0.30, 0.12, 0.10), float3(0.26, 0.10, 0.14) };
static const float3 kSearLip[3] = { float3(0.016, 0.010, 0.007), float3(0.014, 0.011, 0.009), float3(0.022, 0.022, 0.022) };
static const float3 kSearInner[3] = { float3(0.10, 0.050, 0.032), float3(0.09, 0.055, 0.030), float3(0.05, 0.048, 0.046) };
static const float3 kSearOuter[3] = { float3(0.30, 0.09, 0.065), float3(0.26, 0.17, 0.09), float3(0.20, 0.18, 0.16) };
static const float kSearOpacity[3] = { 1.0, 1.0, 0.7 };
static const float3 kPlasmaResidue = float3(0.020, 0.045, 0.022);
static const float kPlasmaGlaze = 0.5, kResidue = 0.6;
bool searedProfile(uint profile) { return profile == 5u || profile == 6u; }
// Power armour (count.z bit 4): an opening there is damage to the plate, never
// a wound. Nothing of it bleeds, ages or shows flesh, whatever its profile: a
// bullet leaves a shallow pit and a blade a scratch (kPlateDepth of the
// opening's depth) of bare gouged steel, bright at the rim where the paint is
// off (kPlateBare) and dark at the bottom (kPlateDark), inside a ring
// kPlateBand of the profile's band wide: paint chipped to the primer
// (kPlatePrimer), then a scuff (kPlateScuff) fading into the paint. Bare steel
// shines (kPlateShine, gloss with no wet look). An energy wound keeps hard
// armour's soot and pit.
bool plated() { return (count.z & 16u) != 0u; }
static const float3 kPlateBare = float3(0.42, 0.41, 0.39), kPlatePrimer = float3(0.050, 0.048, 0.046), kPlateScuff = float3(0.16, 0.155, 0.15), kPlateDark = float3(0.012, 0.012, 0.012);
static const float kPlateBand = 0.5, kPlateOpacity = 0.75, kPlateShine = 0.55, kPlateDepth = 0.2;
struct Surround { float3 colour; float alpha, wet; };
Surround surroundOf(uint profile, float gap, float band, float3 p, uint k, BloodAge g) {
    Surround s;
    profile = profile < kProfiles ? profile : 0u;
    uint bled = min(profile, 4u), surface = surfaceClass();
    bool seared = searedProfile(profile);
    // Two noises: the band's mottle, which also sets the lip's width, and a finer one that tears both.
    float mottle = noise(p * 6.0 + k * 3.1) - 0.5;
    float tear = (noise(p * 9.0 + k * 1.7) - 0.5) * kBandTear[profile];
    float t = saturate(gap / band + mottle * 0.3 + tear);
    float lip = band * kLipShare[profile] * (1.0 + mottle * kLipUneven[profile]);
    float lipped = 1.0 - smoothstep(0.6, 1.0, gap / max(lip, 1e-3) + tear);
    float banded = (1.0 - smoothstep(0.35, 1.0, t)) * kBandOpacity[profile];
    float3 lipColour = min(kLipColour[bled], lerp(lerp(kLipColour[bled], kClotLip, 0.5 * g.clot), kCrustLip, 0.75 * g.crust));
    float3 bandColour = lerp(kBandInner[bled], kBandOuter[bled], smoothstep(0.0, 0.7, t)) * lerp(float3(1.0, 1.0, 1.0), kScabTint, 0.5 * (g.clot + g.crust));
    // The lip is wet; the band keeps a dull sheen (a wet gloss lit abraded skin orange).
    s.wet = g.wet * max(lipped * 0.55, banded * 0.25);
    if (seared) {
        lipColour = kSearLip[surface];
        if (profile == 6u) lipColour = lerp(lipColour, kPlasmaResidue, kResidue * saturate(0.5 + 2.0 * mottle));
        bandColour = lerp(kSearInner[surface], kSearOuter[surface], smoothstep(0.0, 0.7, t));
        banded *= kSearOpacity[surface];
        s.wet = profile == 6u ? kPlasmaGlaze * lipped : 0.0;
    }
    else if (plated()) {
        lipColour = kPlateBare * (1.0 + 0.4 * mottle);
        bandColour = lerp(kPlatePrimer, kPlateScuff, smoothstep(0.0, 0.7, t));
        banded *= kPlateOpacity;
        s.wet = kPlateShine * lipped;
    }
    s.colour = lerp(bandColour, lipColour, lipped);
    s.alpha = max(lipped * 0.97, banded);
    return s;
}
)";
        inline constexpr char kPixelShader[]=R"(
Out main(In i) {
    // The pixel's size in bind space, taken before any discard (speckleAt).
    float footprint = max(length(ddx(i.bind)), length(ddy(i.bind)));
    uint cell;
    if (!cellAt(i.bind, cell)) discard;
    if (gridList[2 * cell + 1] == 0) discard;
    if (sceneBehind(i) > kSceneTolerance) discard;
    // The tints alone: bruises, flushes and burns multiply the surface's
    // colour and are never wet. Blood covers it in the draw that follows (kHoleShader).
    Marks k = marksAt(i.bind, cell, footprint, kTintMarks);
    if (k.bruise <= 0.01 && k.flush <= 0.01 && k.burn <= 0.01 && k.scorch <= 0.01) discard;
    Out o;
    o.albedo = float4(tintOf(k, surfaceClass()), 1.0);
    o.material = float4(0.0, 0.0, 0.0, 0.0);
    o.specular = float4(0.0, 0.0, 0.0, 0.0);
    return o;
}
)";
        // A wound's opening (TTWVR's raymarched cavity, doc 03 step 7): an
        // elliptical cone into the body, narrowing to 55% at its depth. A
        // fragment inside the opening marches the view ray down the cavity in
        // 14 steps until it meets the wall or the bottom, and shows the wall
        // at that depth: torn skin, fat, muscle, then dark, darker the deeper
        // (1 - 0.85 depth / max), so the opening reads as a hole. Around it
        // lies its surround (surroundOf, by the hole's profile): the torn lip
        // and the abraded or bruised band past it, measured in game units
        // from the edge (edgeGap). The colour, gloss and specular replace the
        // skin's (alpha blend): the cavity is matte, the fresh lip wet.
        // The walls take the game's own flesh where it loaded (count.z bit 0):
        // the meat cap's texture below the fat, the collar's (the fat and
        // torn edge of a stump) in the fat layer, wrapped round the cavity
        // (u by angle round its axis, v by depth, kFleshTile units a tile).
        // Bit 1: the textures' views are not sRGB, so they are linearised.
        // Energy wounds (laser and plasma profiles) take no flesh texture, no
        // clot and no wet film: their walls are char and cooked flesh
        // (searedAt), matte but for plasma's glaze at the rim.
        inline constexpr char kHoleShader[]=R"(
Texture2D meatTexture : register(t0);
Texture2D collarTexture : register(t1);
SamplerState fleshSampler : register(s0);
static const float kFleshTile = 3.0;
// The clot that settles in an ageing cavity and the crust it dries to (linear, before the wall's shadow).
static const float3 kCavityClot = kBloodClotThick, kCavityCrust = kBloodCrustThick * 0.5;
// The fresh film over a cavity's walls: thick blood in the cavity's shadow.
static const float3 kCavityFilm = kBloodFreshThick * 0.3;
float3 linearOf(float3 c) { return (count.z & 2u) ? pow(abs(c), 2.2) : c; }
float3 wallAt(float h, float depth, float3 p, float2 uv) {
    float grain = noise(p * 4.0);
    // Linear colours: the albedo target stores sRGB and converts on write.
    float3 skin = float3(0.34, 0.11, 0.073), fat = float3(0.40, 0.22, 0.09), muscle = float3(0.21, 0.007, 0.006), dark = float3(0.010, 0.001, 0.001);
    if (count.z & 1u) {
        fat = linearOf(collarTexture.SampleLevel(fleshSampler, uv, 0).rgb);
        muscle = linearOf(meatTexture.SampleLevel(fleshSampler, uv, 0).rgb);
    }
    float3 c = lerp(skin, fat, smoothstep(0.05, 0.12, h + grain * 0.04));
    c = lerp(c, muscle, smoothstep(0.18, 0.3, h + grain * 0.06));
    c = lerp(c, dark, smoothstep(1.1, 1.68, h));
    // The wall lies in the cavity's shadow, which the skin's normal does not know.
    return c * 0.4 * (1.0 - 0.85 * saturate(h / depth));
}
// An energy wound's wall (searedProfile): cauterised, never the game's raw
// meat and never wet: char at the lip grading to cooked grey-brown flesh
// (plasma's char runs deeper, kCharredWall), dark at the bottom; on cloth and
// hard armour char to dark, no flesh. Shadowed as wallAt's. On hard armour the
// cavity is a shallow pit (kSearDepth, of the hole's depth: laser, plasma).
static const float3 kWallChar = float3(0.018, 0.011, 0.008), kWallCooked = float3(0.15, 0.085, 0.060), kWallDark = float3(0.006, 0.004, 0.003);
static const float2 kCharredWall[2] = { float2(0.08, 0.3), float2(0.2, 0.5) };
static const float2 kSearDepth[3] = { float2(1.0, 1.0), float2(1.0, 1.0), float2(0.25, 0.35) };
float3 searedAt(float h, float depth, float3 p, uint profile, uint surface) {
    float u = saturate(h / depth);
    float2 charred = kCharredWall[profile - 5u];
    float3 c = lerp(kWallChar, surface == 0u ? kWallCooked : kWallChar * 1.5, smoothstep(charred.x, charred.y, u + noise(p * 4.0) * 0.08));
    c = lerp(c, kWallDark, smoothstep(0.6, 1.0, u));
    return c * 0.5 * (1.0 - 0.8 * u);
}
Out main(In i) {
    // The pixel's size in bind space, taken before any discard (speckleAt).
    float footprint = max(length(ddx(i.bind)), length(ddy(i.bind)));
    uint cell;
    if (!cellAt(i.bind, cell)) discard;
    uint first = gridList[2 * (cells.w + cell)], listed = gridList[2 * (cells.w + cell) + 1];
    uint marked = gridList[2 * cell + 1];
    if (listed == 0 && marked == 0) discard;
    if (sceneBehind(i) > kSceneTolerance) discard;
    float3 v = normalize(i.view);
    float alpha = 0.0, wet = 0.0, inside = 0.0;
    float3 colour = float3(0, 0, 0);
    uint surface = surfaceClass();
    for (uint m = 0; m < listed; ++m) {
        uint k = gridList[first + m];
        float3 centre = hole[k * 4].xyz, axis = hole[k * 4 + 1].xyz, major = hole[k * 4 + 2].xyz;
        float rMajor = hole[k * 4].w, depth = hole[k * 4 + 1].w, rMinor = hole[k * 4 + 2].w;
        float3 minor = cross(axis, major);
        float3 q0 = i.bind - centre;
        // Only the skin at the hole opens: elsewhere on the body (the far side
        // of a shot, on the same line) the hole's cone does not reach.
        if (abs(dot(q0, axis)) > max(rMajor, rMinor) + 0.3) continue;
        float4 lay = hole[k * 4 + 3];
        uint profile = (uint)(lay.w + 0.5);
        bool seared = searedProfile(profile);
        // Power armour: the plate is pitted or scratched, nothing opens into flesh (plated).
        bool plate = plated() && !seared;
        if (seared) depth *= profile == 5u ? kSearDepth[surface].x : kSearDepth[surface].y;
        if (plate) depth *= kPlateDepth;
        float open = across(q0, axis, major, minor, rMajor, rMinor, depth);
        open += (noise(i.bind * 2.5 + k * 7.31) - 0.5) * lay.y;
        // Blood ages on a wound's lip and in its cavity; a cauterised one and a plate's have none.
        BloodAge g = (BloodAge)0;
        if (!seared && !plate) g = bloodAge(clock.x - lay.x, kHoleThickness);
        float band = plate ? lay.z * kPlateBand : lay.z;
        if (open >= 1.0) {
            float gap = edgeGap(q0, major, minor, rMajor, rMinor, open);
            if (gap > band * kBandReach) continue;
            Surround s = surroundOf(profile, gap, band, i.bind, k, g);
            if (s.alpha > alpha) { alpha = s.alpha; colour = s.colour; wet = max(wet, s.wet); }
            continue;
        }
        float along = dot(v, axis);
        float h = 0.0;
        float3 wall = q0;
        if (along > 0.05) {
            float3 stepRay = v * (depth / 14.0 / along);
            float3 q = q0; float previous = open; h = depth; wall = q0 + v * (depth / along);
            [loop] for (int s = 1; s <= 14; ++s) {
                q += stepRay;
                float e = across(q, axis, major, minor, rMajor, rMinor, depth);
                if (e >= 1.0) {
                    float f = saturate((1.0 - previous) / max(e - previous, 1e-4));
                    wall = q - stepRay * (1.0 - f);
                    h = dot(wall, axis);
                    break;
                }
                previous = e;
            }
        }
        alpha = 1.0;
        inside = 1.0;
        if (seared) {
            // Dry, but for plasma's glaze down from the rim.
            colour = searedAt(clamp(h, 0.0, depth), depth, i.bind, profile, surface);
            if (profile == 6u) wet = max(wet, kPlasmaGlaze * (1.0 - smoothstep(0.0, 0.3, saturate(h / depth))));
            continue;
        }
        if (plate) {
            // Gouged steel, streaked: bright under the rim, dark at the bottom.
            float down = saturate(h / depth);
            colour = lerp(kPlateBare, kPlateDark, smoothstep(0.1, 0.8, down + (noise(i.bind * 9.0 + k * 2.3) - 0.5) * 0.3));
            wet = max(wet, kPlateShine * (1.0 - down));
            continue;
        }
        float2 uv = float2(atan2(dot(wall, minor), dot(wall, major)) * 0.5 * (rMajor + rMinor), h) / kFleshTile + k * 0.37;
        // As the wound ages a clot settles from part way down, shadowed as
        // the wall is, and darkens to crust; the fresh film over it dulls.
        float down = saturate(h / depth);
        float3 clot = lerp(kCavityClot, kCavityCrust, g.crust) * (1.0 - 0.85 * down);
        float3 walls = lerp(wallAt(clamp(h, 0.0, depth), depth, i.bind, uv), clot, 0.85 * g.clot * smoothstep(0.15, 0.6, down));
        colour = lerp(walls, kCavityFilm, 0.35 * g.wet);
        wet = max(wet, g.wet);
    }
    // The cavity is shadowed flesh: a dull, faint highlight, never the skin's
    // sheen, gone as it crusts; the wet rim keeps a little of the blood's.
    float gloss = inside > 0.0 ? 0.2 * wet : 0.88 * wet, strength = inside > 0.0 ? 0.03 * wet : 0.08 * wet;
    // Blood covers the surface under the openings and their surrounds: the
    // palette's albedo by its opacity, wherever an opening does not hide it.
    // Wet blood is a tight, faint highlight (gloss sqrt(0.02 * power) near
    // power 40, low strength; a broad, strong one read as a milky white
    // haze), and dried blood is matte: it takes the surface's gloss with it.
    float under = 0.0, bloodWet = 0.0;
    float3 blood = float3(0, 0, 0);
    [branch] if (marked != 0 && alpha < 0.995) {
        Marks k = marksAt(i.bind, cell, footprint, kBloodMarks);
        under = bloodOpacity(k) * (1.0 - alpha);
        blood = bloodOf(k);
        bloodWet = wetOf(k);
    }
    float total = alpha + under;
    if (total <= 0.01) discard;
    Out o;
    o.albedo = float4((colour * alpha + blood * under) / total, total);
    o.material = float4(0.0, 0.0, (gloss * alpha + saturate(0.88 * bloodWet) * under) / total, total);
    o.specular = float4(0.0, (strength * alpha + 0.08 * bloodWet * under) / total, 0.0, total);
    return o;
}
)";
        // Hair overlays (decals::hairOverlay) are blended into the G-buffer's
        // albedo during the G-buffer pass, writing depth, so they hide the
        // scalp's paint below them; their blood is drawn right after each one
        // (drawHair): the albedo is multiplied by the tints the skin's takes
        // (bruises, burns), and by a dark red where a wound opens under the
        // hair, and then covered by the blood's own albedo by its opacity, as
        // skin is, all weighted by the overlay's own coverage, its diffuse
        // alpha (t0 and s0 as its lighting shader left them), so the skin
        // seen between the strands is not painted twice. Dual-source blending
        // does both at once (out = add + albedo x scale, target 0 alone
        // bound). The hair itself (decals::hairStrands) takes its blood's
        // albedo, gloss and specular instead (kStrandShader).
        inline constexpr char kHairShader[]=R"(
Texture2D hairTexture : register(t0);
SamplerState hairSampler : register(s0);
// A wound's opening under the hair, as a tint of the lit colour: thick blood by its stage.
static const float3 kHairOpenFresh = kBloodFreshThick * 0.5, kHairOpenClot = kBloodClotThick * 0.6, kHairOpenCrust = kBloodCrustThick * 0.6;
// The vertex outputs in their order up to texcoord, so the registers match.
struct HairIn { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; float2 texcoord : TEXCOORD2; };
struct HairOut { float4 add : SV_Target0; float4 scale : SV_Target1; };
HairOut main(HairIn i) {
    float footprint = max(length(ddx(i.bind)), length(ddy(i.bind)));
    uint cell;
    if (!cellAt(i.bind, cell)) discard;
    float coverage = hairTexture.Sample(hairSampler, i.texcoord).a;
    if (coverage <= 0.01) discard;
    // Blood, speckles and bruises (kinds 0-2) as on the skin; the trauma
    // halo is laid on bare skin only, so it reaches no overlay. A burn (kind
    // 3) singes the hair: cloth's brown and char, never blisters.
    Marks k = marksAt(i.bind, cell, footprint, kBloodMarks | kTintMarks);
    k.blister = 0.0;
    // A wound's opening and its surround, as the hole pass shapes them: the
    // strongest one here, as a tint of the lit colour (the surround's albedo
    // over a skin albedo of about a third).
    float dark = 0.0;
    float3 shade = float3(1.0, 1.0, 1.0);
    uint first = gridList[2 * (cells.w + cell)], listed = gridList[2 * (cells.w + cell) + 1];
    for (uint m = 0; m < listed; ++m) {
        uint h = gridList[first + m];
        float3 centre = hole[h * 4].xyz, axis = hole[h * 4 + 1].xyz, major = hole[h * 4 + 2].xyz;
        float rMajor = hole[h * 4].w, depth = hole[h * 4 + 1].w, rMinor = hole[h * 4 + 2].w;
        float3 q0 = i.bind - centre, minor = cross(axis, major);
        if (abs(dot(q0, axis)) > max(rMajor, rMinor) + 0.3) continue;
        float4 lay = hole[h * 4 + 3];
        uint profile = (uint)(lay.w + 0.5);
        bool seared = searedProfile(profile);
        float open = across(q0, axis, major, minor, rMajor, rMinor, depth) + (noise(i.bind * 2.5 + h * 7.31) - 0.5) * lay.y;
        // The hole's age, as the hole pass takes it: the opening's red darkens
        // to a clot, then a brown-black crust; a cauterised opening is char.
        BloodAge g = (BloodAge)0;
        if (!seared) g = bloodAge(clock.x - lay.x, kHoleThickness);
        if (open < 1.0) {
            dark = 1.0;
            shade = seared ? kSearLip[0] * 3.0 : lerp(lerp(kHairOpenFresh, kHairOpenClot, g.clot), kHairOpenCrust, g.crust);
            continue;
        }
        float gap = edgeGap(q0, major, minor, rMajor, rMinor, open);
        if (gap > lay.z * kBandReach) continue;
        Surround s = surroundOf(profile, gap, lay.z, i.bind, h, g);
        if (s.alpha > dark) { dark = s.alpha; shade = saturate(s.colour * 3.0); }
    }
    if (k.cover <= 0.01 && k.bruise <= 0.01 && k.burn <= 0.01 && k.scorch <= 0.01 && dark <= 0.01) discard;
    float3 f = tintOf(k, 1u) * lerp(float3(1.0, 1.0, 1.0), shade, dark);
    // The blood covers the overlay as it covers skin: out = blood x covered + albedo x tint x (1 - covered).
    float covered = coverage * bloodOpacity(k);
    HairOut o;
    o.scale = float4(lerp(float3(1.0, 1.0, 1.0), f, coverage) * (1.0 - covered), 1.0);
    o.add = float4(bloodOf(k) * covered, 0.0);
    return o;
}
)";
        // Hair strands (decals::hairStrands) are drawn alpha tested into the
        // G-buffer, so their blood goes there right after the engine draws
        // each one (drawHair), into its albedo, gloss and specular as the
        // skin's does, and is lit with the hair. The blood's own albedo
        // (bloodOf, the palette's colour) replaces the hair's by its opacity,
        // as on skin, kHairMatted of it at most so the strands still show
        // through a soak; a crust's dark brown hides in black hair as it does.
        // A texel the hair's own alpha test drops (diffuse alpha at t0, s0 as
        // its lighting shader left them, at or under its threshold, count.w
        // of 255) is dropped too, so no blood floats between the strands. The
        // pass's depth is the engine's writable one (no scene depth to read
        // beside it): the shape was drawn this moment, so it is the surface.
        inline constexpr char kStrandShader[]=R"(
Texture2D strandTexture : register(t0);
SamplerState strandSampler : register(s0);
static const float kHairMatted = 0.85;
// A burn (kind 3) singes the strands: where it outweighs the blood their
// albedo goes to a singed dark brown (kSingedHair) and to char (kCharredHair)
// at its core, by the same kHairMatted at most, and is never wet.
static const float3 kSingedHair = float3(0.06, 0.035, 0.02), kCharredHair = float3(0.012, 0.009, 0.007);
struct StrandIn { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; float2 texcoord : TEXCOORD2; };
Out main(StrandIn i) {
    float footprint = max(length(ddx(i.bind)), length(ddy(i.bind)));
    float coverage = strandTexture.Sample(strandSampler, i.texcoord).a;
    uint cell;
    if (!cellAt(i.bind, cell)) discard;
    if (gridList[2 * cell + 1] == 0) discard;
    if (coverage * 255.0 <= (float)count.w) discard;
    Marks k = marksAt(i.bind, cell, footprint, kBloodMarks | kTintMarks);
    float matted = kHairMatted * bloodOpacity(k);
    float singed = kHairMatted * saturate(k.scorch + 0.6 * k.burn);
    if (matted <= 0.01 && singed <= 0.01) discard;
    float wet = singed > matted ? 0.0 : k.cover * ageOf(k.stage).wet;
    Out o;
    o.albedo = singed > matted ? float4(lerp(kSingedHair, kCharredHair, saturate(k.scorch)), singed) : float4(bloodOf(k), matted);
    o.material = float4(0.0, 0.0, 0.88 * wet, 0.0);
    o.specular = float4(0.0, 0.08 * wet, 0.0, 0.0);
    return o;
}
)";
        // The inside of a cut shape (body_cuts): its triangles drawn again, the
        // faces turned away from the eye only (the game's meshes wind
        // counter-clockwise, so under this pass's clockwise front those are
        // the ones SV_IsFrontFace calls front), pulled a hair toward the camera, so what shows through a
        // crater's gap is flesh: the skin is drawn two-sided, so the engine has
        // already drawn the far wall's inner face there, as skin. It is written
        // as the engine's skinned G-buffer shader writes a surface, every
        // channel of its six targets (CSAH's reconstruction, Lighting.hlsl,
        // DXBC-verified outputs): depth; albedo, the game's meat on two planes
        // of the bind position, shadowed, alpha 0; the normal facing the eye
        // with a meaty wobble (view space, n.xy / sqrt(8 - 8 n.z) + 0.5);
        // material (feature flag 0, specular power / 255,
        // sqrt(roughness * 0.02), saturate(power)); the secondary normal, the
        // same normal, alpha 1/255; no emission; no motion.
        inline constexpr char kInteriorShader[]=R"(
Texture2D meatTexture : register(t0);
SamplerState fleshSampler : register(s0);
static const float kInteriorTile = 3.0;
struct Interior { float4 albedo : SV_Target0; float2 normal : SV_Target1; float4 material : SV_Target2; float4 secondary : SV_Target3; float4 emissive : SV_Target4; float2 motion : SV_Target5; };
float3 interiorLinear(float3 c) { return (count.z & 2u) ? pow(abs(c), 2.2) : c; }
Interior main(In i, bool front : SV_IsFrontFace) {
    if (!front) discard;
    float3 p = i.bind;
    float3 meat = float3(0.21, 0.007, 0.006);
    if (count.z & 1u) {
        float3 a = interiorLinear(meatTexture.SampleLevel(fleshSampler, p.xy / kInteriorTile, 0).rgb);
        float3 b = interiorLinear(meatTexture.SampleLevel(fleshSampler, p.yz / kInteriorTile + 0.37, 0).rgb);
        meat = lerp(a, b, 0.5);
    }
    Interior o;
    o.albedo = float4(meat * (0.3 + 0.3 * noise(p * 0.8)), 0.0);
    float2 tilt = (float2(noise(p * 1.7), noise(p * 1.7 + 11.3)) - 0.5) * 0.6;
    float3 n = normalize(float3(tilt, -1.0));
    o.normal = n.xy / sqrt(8.0 - 8.0 * n.z) + 0.5;
    o.material = float4(0.0, 8.0 / 255.0, 0.2, 1.0);
    o.secondary = float4(n, 1.0 / 255.0);
    o.emissive = 0.0;
    o.motion = 0.0;
    return o;
}
)";
}
