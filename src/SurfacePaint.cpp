#include "SurfacePaint.h"
#include "BodyCuts.h"
#include "Configuration.h"
#include "Decals.h"
#include "WorldPaint.h"
#include "HookSites.h"
#include "PhysicalMeleePolicy.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/PlayerCharacter.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESObjectREFRs.h>
#include <RE/Bethesda/BGSTextureSet.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <RE/Bethesda/TESFile.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/NetImmerse/NiTexture.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/Bethesda/BSGeometry.h>
#include <F4SE/Interfaces.h>
#include <REL/Relocation.h>
#include <RPS/Runtime/SavedForm.h>
#include <ROCK/TransformMath.h>
#include <Windows.h>
#include <psapi.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>
#include <string>
#include <spdlog/spdlog.h>

namespace scissors::surface_paint {
    namespace {
        // ---- Engine sites (FO4VR 1.2.72 RVAs; render hook research and its audit) ----
        // The G-buffer end job: its lambda's _Func_impl vtable 30B7D78, whose
        // _Do_call slot (+0x10) holds the thunk 2867C50 (add rcx,8; jmp
        // 2845030); queued once per world frame by the LEA at 2844F1A.
        constexpr std::uintptr_t kGBufferEndSlot=0x30B7D88,kGBufferEndCall=0x2867C50,kGBufferEndQueue=0x2844F1A;
        constexpr std::array<std::uint8_t,7> kQueueBytes{0x48,0x8D,0x05,0x57,0x2E,0x87,0x00};
        constexpr std::array<std::uint8_t,9> kThunkBytes{0x48,0x83,0xC1,0x08,0xE9,0xD7,0xD3,0xFD,0xFF};
        // The context the submission thread draws with ([6235AB0], written at 1D993F6).
        constexpr std::uintptr_t kContext=0x6235AB0,kContextWrite=0x1D993F6;
        // Renderer (LEA at 1DBAA8B): stereo bytes +1/+2; colour RTV at +0xA78 + physical*0x30.
        constexpr std::uintptr_t kRenderer=0x6239340,kRendererLea=0x1DBAA8B;
        constexpr std::uintptr_t kColourRtv=0xA78,kColourStride=0x30;
        constexpr std::uint32_t kColourTargets=145;
        // RendererData ([60F3CE8], read at 1D9B1EC): depth records at +0x2588,
        // stride 0x98, read-only-depth DSVs at +0x28 (raw 1D9B190).
        constexpr std::uintptr_t kRendererData=0x60F3CE8,kRendererDataRead=0x1D9B1EC;
        constexpr std::uintptr_t kDepthArray=0x2588,kDepthStride=0x98,kReadOnlyDepth=0x28,kDepthView=0x88;
        constexpr std::uint32_t kDepthTargets=18;
        // RenderTargetManager maps, logical to physical (read at 1DB9E14 and 1DB9E64).
        constexpr std::uintptr_t kTargetManager=0x38AC010,kColourMap=0x13BC,kDepthMap=0x15FC;
        constexpr std::uintptr_t kColourMapRead=0x1DB9E14,kDepthMapRead=0x1DB9E64;
        constexpr std::array<std::uint8_t,8> kColourMapBytes{0x44,0x8B,0x8C,0x81,0xBC,0x13,0x00,0x00};
        constexpr std::array<std::uint8_t,7> kDepthMapBytes{0x8B,0x8C,0x81,0xFC,0x15,0x00,0x00};
        // The stereo selector the G-buffer bind uses (True Scopes may replace it: call it).
        constexpr std::uintptr_t kSelector=0x1D947D0;
        constexpr std::array<std::uint8_t,5> kSelectorBytes{0x0F,0xB6,0x41,0x04,0xC3};
        constexpr std::uint32_t kAlbedoStereo=0x63,kAlbedoMono=0x1C,kDepthStereo=0x0C,kDepthMono=0x01;
        // The G-buffer's material targets (bound as slots 2 and 3 with albedo
        // at 0). The engine's skinned G-buffer shader (shader package blob
        // 2689) writes, and its scene wetness (cb12[50].x) raises: material .x
        // a wet flag, .z sqrt(0.02 * gloss); specular .y the specular strength
        // from the smoothness map.
        constexpr std::uint32_t kMaterialStereo=0x66,kMaterialMono=0x20,kSpecularStereo=0x67,kSpecularMono=0x21;
        // Geometry (BSGeometry, VR): skin instance, renderer data; skin: bone
        // count +0x38, palette +0xA0 (0x30 per bone), the frame it was
        // computed +0xBC against the frame counter [65A2B48].
        constexpr std::size_t kSkin=0x180,kGeometryRendererData=0x188;
        constexpr std::size_t kSkinBones=0x38,kSkinPalette=0xA0,kSkinFrame=0xBC;
        constexpr std::uintptr_t kFrame=0x65A2B48;
        // Renderer data: vertex holder +0x08; holder: ID3D11Buffer at +0x00,
        // byte offset +0x48 (engine draw 1D8ECA0). The index holder comes from
        // decals::indexSource.
        constexpr std::size_t kVertexHolder=0x08,kHolderOffset=0x48;
        // Vertex desc: nibble 0 stream size / 4, nibble 7 skin data offset / 4; flags from bit 44.
        constexpr std::uint64_t kSkinned=1ull<<50,kFullPrecision=1ull<<54,kHasPosition=1ull<<44,kHasUv=1ull<<45,kHasNormal=1ull<<47;
        // Vanilla blood on a face is a static copy of the face standing
        // FaceWoundLift off the skin (Decals.cpp), drawn in the G-buffer pass.
        // A face's redraw stands that far off too in depth, plus the copy's half
        // precision (a head's stored positions reach ~128 units, where a half
        // steps 0.0625), so its marks and holes stay in front of the copy at
        // every distance.
        constexpr float kFaceCopyMargin=0.05f;
        constexpr std::uint32_t kMaxBones=60;
        // A dynamic shape (FaceGen heads, mouths: BSDynamicTriShape, type byte
        // +0x198 = 4) keeps no position in its static records. The engine binds
        // it as two streams (141DA7420): the static records at slot 0 and its
        // per-frame positions (half4) at slot 1, the buffer at +0x1E0 with its
        // byte offset at +0x1E8 and stride (desc >> 2) & 0x3C, copied from the
        // CPU block when the frame stamp at +0x1B4 is behind the frame counter.
        constexpr std::size_t kShapeType=0x198,kDynamicBuffer=0x1E0,kDynamicOffset=0x1E8,kDynamicFrame=0x1B4;
        constexpr std::uint8_t kDynamicType=4;
        constexpr std::uintptr_t kDynamicBind=0x1DA7420;
        // The stamp test, the buffer for Unmap and for the bind, and the offset.
        constexpr std::array<std::uint8_t,6> kStampBytes{0x39,0x81,0xB4,0x01,0x00,0x00};
        constexpr std::array<std::uint8_t,7> kBufferBytes{0x48,0x8B,0x96,0xE0,0x01,0x00,0x00};
        constexpr std::array<std::uint8_t,7> kBindBufferBytes{0x48,0x8B,0x86,0xE0,0x01,0x00,0x00};
        constexpr std::array<std::uint8_t,6> kOffsetBytes{0x8B,0x86,0xE8,0x01,0x00,0x00};
        bool dynamicShapes{};
        // The first-person accumulator (the player's first-person 3D: the held
        // weapon under its Weapon node) is drawn in the same G-buffer pass,
        // before the world's groups (142844B60: groups 2 and 1 of [146885DE0]
        // with the camera [146885D80], then the world's [146885DD8] with
        // [146885C80], then the G-buffer end job). Whether it renders in the
        // world is the byte [146885CD0], set each frame from the player's graph
        // (140D894D5 through 14284EF70): set, 142844180 copies the world
        // camera's eye frustums into the first-person camera and 142841530
        // gives both passes the full depth range (first person's maximum
        // [14391FDC8] 1.0, the world's minimum [146885D4C] 0); clear, first
        // person is squeezed into depth 0..0.01 with its own frustum, as flat
        // Fallout 4 draws it, where this pass's world camera cannot meet it.
        // The flag is read at 142841928 (CMP byte [rip+disp],0) and written by
        // 14284EF70 (MOV [rip+disp],CL; RET), both checked at load. A dropped
        // weapon is world geometry and is painted either way.
        constexpr std::uintptr_t kFirstPersonInWorld=0x6885CD0,kFirstPersonInWorldRead=0x2841928,kFirstPersonInWorldSet=0x284EF70;
        bool firstPersonGate{};

        // ---- Shaders ----
        // The vertex shader repeats the engine's skinned lighting VS
        // (vs0134): eye from the instance, bone rows less the eye's origin,
        // the fourth weight as 1 minus the others, the eye's view-projection
        // from the engine's own camera buffer (b12) and its stereo squeeze and
        // seam distances (b8). It passes the stored (bind) position on, and
        // the ray from the eye to the vertex carried into bind space through
        // the inverse of the vertex's blended bone matrix (holes march it).
        constexpr char kVertexShader[]=R"(
cbuffer Camera : register(b12) { float4 camera[77]; };
cbuffer Stereo : register(b8) { float4 stereo; };
// uv: the material's texture offset (xy) and scale (zw), as its lighting shader applies them.
cbuffer Bones : register(b10) { float4 bones[180]; float4 shape; float4 uv; };
struct In { float4 position : POSITION; float4 normal : NORMAL; float4 weights : BLENDWEIGHT; float4 indices : BLENDINDICES; float2 texcoord : TEXCOORD; uint instance : SV_InstanceID; };
struct Out { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; float2 texcoord : TEXCOORD2; float cull : SV_CullDistance; float clip : SV_ClipDistance; };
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
    // shape.x: how far a face's redraw stands off its skin along the stored
    // normal, for its depth only. The pixel stays the skin's own: moved out
    // along the normal, a face's edge left the head's rear part and the
    // body, which take no lift, and the bare skin showed along the seam.
    float3 outward = float3(dot(normal, r0.xyz), dot(normal, r1.xyz), dot(normal, r2.xyz));
    float4 lifted = float4(world.xyz + outward * shape.x, 1.0);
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
        // A rigid shape (no skin instance: the player's weapon, held or
        // dropped) as the engine's unskinned lighting VS draws it (vs0099):
        // there the CPU hands it the shape's per-eye world-view-projection
        // (cb2 rows 4 * eye) and its world rows less the eye's origin (cb2
        // 8 + 3 * eye). This one composes the same from the shape's world
        // transform (bones[0..2], scale in the rows, translation in .w, read
        // on the render thread as the engine drew it) and the engine's own
        // per-eye view-projection and origin (b12), so its outputs are the
        // skinned VS's, matched register for register by every paint PS. The
        // stored position is its bind (vertex frame) position; no lift.
        constexpr char kRigidVertexShader[]=R"(
cbuffer Camera : register(b12) { float4 camera[77]; };
cbuffer Stereo : register(b8) { float4 stereo; };
cbuffer Bones : register(b10) { float4 bones[180]; float4 shape; float4 uv; };
struct In { float4 position : POSITION; float2 texcoord : TEXCOORD; uint instance : SV_InstanceID; };
struct Out { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; float2 texcoord : TEXCOORD2; float cull : SV_CullDistance; float clip : SV_ClipDistance; };
Out main(In v) {
    Out o;
    uint eye = v.instance & 1;
    float3 origin = camera[59 + eye].xyz;
    float4 r0 = bones[0] - float4(0, 0, 0, origin.x), r1 = bones[1] - float4(0, 0, 0, origin.y), r2 = bones[2] - float4(0, 0, 0, origin.z);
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
        // The held weapon, drawn right after the engine drew it, with the
        // engine's own per-object buffer still bound (b2, vs0099's layout):
        // its per-eye world-view-projection (rows 4 * eye) and world rows
        // less the eye's origin (rows 8 + 3 * eye), so the marks land on the
        // pixels and depths the engine wrote. The clip z and w parts linear
        // in the eye-relative point (depthOf) are the projection's less its
        // value at the eye (the vertex frame point p0 whose world is the eye).
        constexpr char kHeldVertexShader[]=R"(
cbuffer Stereo : register(b8) { float4 stereo; };
cbuffer Object : register(b2) { float4 object[14]; };
cbuffer Bones : register(b10) { float4 bones[180]; float4 shape; float4 uv; };
struct In { float4 position : POSITION; float2 texcoord : TEXCOORD; uint instance : SV_InstanceID; };
struct Out { float4 position : SV_POSITION; float3 bind : TEXCOORD0; float3 view : TEXCOORD1; float3 eye : TEXCOORD3; float4 depthOf : TEXCOORD4; float2 texcoord : TEXCOORD2; float cull : SV_CullDistance; float clip : SV_ClipDistance; };
Out main(In v) {
    Out o;
    uint eye = v.instance & 1;
    float4 r0 = object[8 + 3 * eye], r1 = object[9 + 3 * eye], r2 = object[10 + 3 * eye];
    float4 p = float4(v.position.xyz, 1.0);
    float4 world = float4(dot(p, r0), dot(p, r1), dot(p, r2), 1.0);
    uint m = 4 * eye;
    float4 clip = float4(dot(object[m], p), dot(object[m + 1], p), dot(object[m + 2], p), dot(object[m + 3], p));
    float3 c0 = cross(r1.xyz, r2.xyz), c1 = cross(r2.xyz, r0.xyz), c2 = cross(r0.xyz, r1.xyz);
    float det = dot(r0.xyz, c0);
    float4 p0 = float4(-(c0 * r0.w + c1 * r1.w + c2 * r2.w) / det, 1.0);
    float zAtEye = dot(object[m + 2], p0), wAtEye = dot(object[m + 3], p0);
    float side = eye == 0 ? -1.0 : 1.0, shift = eye == 0 ? 0.5 : -0.5;
    o.cull = 1.0; o.clip = 1.0;
    if (stereo.x > 0.0) { float seam = clip.x * side + clip.w; o.cull = seam; o.clip = seam; }
    o.depthOf = float4(clip.z - zAtEye, zAtEye, clip.w - wAtEye, wAtEye);
    clip.x = clip.x * (2.0 - stereo.x) * 0.5 - clip.w * shift * stereo.x;
    o.position = clip;
    o.bind = v.position.xyz;
    o.view = (c0 * world.x + c1 * world.y + c2 * world.z) / det;
    o.eye = world.xyz;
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
constexpr char kPaintCommon[]=R"(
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
// A hard surface's film is thin: it dries sooner and cracks from a thinner
// crust. Cloth drinks the blood: it never cracks or flakes.
static const float kThickShare[3] = { 1.0, 1.0, 0.75 };
static const float2 kCrackThick[3] = { float2(0.4, 0.9), float2(0.4, 0.9), float2(0.25, 0.7) };
// Cloth keeps a faint sheen only while the blood is very fresh.
static const float kClothSheenSeconds = 8.0;
uint surfaceClass() { return (count.z >> 2) & 3u; }
// The marks covering a point: blood cover, its freshest blood (life: a
// mark's cover times 1 - stage / 2, kept at its largest, so new blood over
// old shows new) and its thickest (thick), then the stage those give with
// a thick crust's flaking and mottle; and the strongest bruise with its age.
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
struct Marks { float cover, life, thick, stage, flake, mottle, bruise, bruiseAge, sheen, burn, scorch, burnAge, blister; };
Marks marksAt(float3 p, uint cell, float footprint) {
    Marks k = (Marks)0;
    uint first = gridList[2 * cell], listed = gridList[2 * cell + 1];
    uint surface = surfaceClass();
    float rim = (noise(p * 0.7) - 0.5) * 0.6 * kRimShare[surface];
    [branch] if (surface == 1u) rim += (noise(p * kWeave + 5.3) - 0.5) * kWeaveRim;
    for (uint m = 0; m < listed; ++m) {
        uint n = gridList[first + m];
        float4 head = markRows[n * 3], tail = markRows[n * 3 + 1], made = markRows[n * 3 + 2];
        float3 a = head.xyz, ab = tail.xyz - a;
        float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-6));
        float reach = distance(p, a + ab * t);
        float d = reach / head.w;
        float age = clock.x - made.x;
        if (made.y > 3.5) {
            // A coat (kind 4); no kind past it exists. Blood over a blade from
            // its tip (head, round) to where the skin stopped it (tail): cut off
            // there in a clean line wandering by kCoatRagged units, and thinning
            // toward the stop to kCoatTail of its strength.
            if (made.y > 4.5) continue;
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
    if (k.cover > 0.0) {
        k.stage = 2.0 * (1.0 - saturate(k.life / k.cover));
        // Cracks only where a thick crust has formed, never in cloth: one noise of the bind position.
        float crusted = surface == 1u ? 0.0 : smoothstep(1.0, 2.0, k.stage) * smoothstep(kCrackThick[surface].x, kCrackThick[surface].y, k.thick);
        [branch] if (crusted > 0.01) {
            float n = noise(p * kCrackScale + 31.7);
            k.flake = crusted * crackOf(n, footprint);
            k.mottle = crusted * (n - 0.5);
        }
    }
    [branch] if (k.burn > 0.05 && surface == 0u)
        k.blister = smoothstep(0.7, 0.78, noise(p * kBlisterScale + 71.3)) * saturate(2.5 * k.burn - 0.5) * (1.0 - k.scorch) * (1.0 - smoothstep(0.06, 0.15, footprint));
    return k;
}
// The tint blood and bruises multiply a surface's colour by: what is already
// there (skin, the wound decal's hole and runs drawn in the G-buffer pass)
// stays visible. Linear multipliers by stage: fresh a bright red; a set clot
// darker and deeper; a crust a strong dark brown multiplier where thick and
// a warmer, weaker rust where thin, mottled, and lighter along its cracks,
// where it has flaked off.
static const float3 kFreshTint = float3(0.42, 0.05, 0.04);
static const float3 kClotTint = float3(0.22, 0.022, 0.018);
static const float3 kCrustThickTint = float3(0.055, 0.024, 0.018);
static const float3 kCrustThinTint = float3(0.40, 0.15, 0.08);
// Cloth drinks the blood: fresh, it is already kClothDamp of the way to a
// clot's dark red, a damp dark patch, and it dries to a stiff dark brown
// stain at least kClothCrust of the way to a thick crust, wherever it lay.
static const float kClothDamp = 0.5, kClothCrust = 0.7;
// The blood's own multiplier at its stage, before its cover weighs it.
float3 bloodOf(Marks k) {
    BloodAge g = ageOf(k.stage);
    bool cloth = surfaceClass() == 1u;
    float thick = smoothstep(0.25, 0.85, k.thick);
    float3 fresh = kFreshTint;
    if (cloth) { thick = max(thick, kClothCrust); fresh = lerp(kFreshTint, kClotTint, kClothDamp); }
    float3 crust = lerp(kCrustThinTint, kCrustThickTint, thick) * (1.0 + 0.3 * k.mottle);
    return lerp(lerp(fresh, kClotTint, g.clot), crust, g.crust);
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
float3 tintOf(Marks k, uint burnSurface) {
    float3 tint = lerp(float3(1.0, 1.0, 1.0), bloodOf(k), saturate(k.cover) * (1.0 - k.flake)) * lerp(float3(1.0, 1.0, 1.0), bruiseTint(k.bruiseAge), saturate(k.bruise));
    [branch] if (k.burn > 0.0 || k.scorch > 0.0) tint *= burnTint(k, burnSurface);
    return tint;
}
)";
        // An opening's shape and surround, which the hole and hair overlay
        // shaders share; compiled in after kPaintCommon (one raw string may
        // hold no more than the compiler's 16380 characters).
constexpr char kPaintSurround[]=R"(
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
static const float3 kClotLip = float3(0.05, 0.006, 0.004), kCrustLip = float3(0.022, 0.009, 0.006);
static const float3 kScabTint = float3(0.55, 0.85, 0.7);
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
static const float3 kLipColour[5] = { float3(0.010, 0.0015, 0.001), float3(0.20, 0.012, 0.010), float3(0.17, 0.010, 0.008), float3(0.085, 0.006, 0.005), float3(0.07, 0.010, 0.012) };
static const float3 kBandInner[5] = { float3(0.020, 0.004, 0.003), float3(0.24, 0.035, 0.028), float3(0.22, 0.030, 0.024), float3(0.20, 0.05, 0.04), float3(0.16, 0.040, 0.070) };
static const float3 kBandOuter[5] = { float3(0.050, 0.012, 0.009), float3(0.30, 0.09, 0.07), float3(0.28, 0.08, 0.065), float3(0.30, 0.12, 0.10), float3(0.26, 0.10, 0.14) };
static const float3 kSearLip[3] = { float3(0.016, 0.010, 0.007), float3(0.014, 0.011, 0.009), float3(0.022, 0.022, 0.022) };
static const float3 kSearInner[3] = { float3(0.10, 0.050, 0.032), float3(0.09, 0.055, 0.030), float3(0.05, 0.048, 0.046) };
static const float3 kSearOuter[3] = { float3(0.30, 0.09, 0.065), float3(0.26, 0.17, 0.09), float3(0.20, 0.18, 0.16) };
static const float kSearOpacity[3] = { 1.0, 1.0, 0.7 };
static const float3 kPlasmaResidue = float3(0.020, 0.045, 0.022);
static const float kPlasmaGlaze = 0.5, kResidue = 0.6;
bool searedProfile(uint profile) { return profile == 5u || profile == 6u; }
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
    s.colour = lerp(bandColour, lipColour, lipped);
    s.alpha = max(lipped * 0.97, banded);
    return s;
}
)";
        constexpr char kPixelShader[]=R"(
Out main(In i) {
    // The pixel's size in bind space, taken before any discard (speckleAt).
    float footprint = max(length(ddx(i.bind)), length(ddy(i.bind)));
    uint cell;
    if (!cellAt(i.bind, cell)) discard;
    if (gridList[2 * cell + 1] == 0) discard;
    if (clock.w < 0.5 && sceneBehind(i) > kSceneTolerance) discard;
    Marks k = marksAt(i.bind, cell, footprint);
    if (k.cover <= 0.01 && k.bruise <= 0.01 && k.burn <= 0.01 && k.scorch <= 0.01) discard;
    float wet = wetOf(k);
    Out o;
    o.albedo = float4(tintOf(k, surfaceClass()), 1.0);
    // A tight, faint highlight: gloss sqrt(0.02 * power) near power 40, low
    // strength. A broad, strong one (0.55, 0.25) read as a milky white haze.
    o.material = float4(0.0, 0.0, saturate(0.88 * wet), 0.0);
    o.specular = float4(0.0, 0.08 * wet, 0.0, 0.0);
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
        constexpr char kHoleShader[]=R"(
Texture2D meatTexture : register(t0);
Texture2D collarTexture : register(t1);
SamplerState fleshSampler : register(s0);
static const float kFleshTile = 3.0;
// The clot that settles in an ageing cavity and the crust it dries to (linear, before the wall's shadow).
static const float3 kCavityClot = float3(0.05, 0.005, 0.004), kCavityCrust = float3(0.024, 0.009, 0.006);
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
    uint cell;
    if (!cellAt(i.bind, cell)) discard;
    uint first = gridList[2 * (cells.w + cell)], listed = gridList[2 * (cells.w + cell) + 1];
    if (listed == 0) discard;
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
        if (seared) depth *= profile == 5u ? kSearDepth[surface].x : kSearDepth[surface].y;
        float open = across(q0, axis, major, minor, rMajor, rMinor, depth);
        open += (noise(i.bind * 2.5 + k * 7.31) - 0.5) * lay.y;
        // Blood ages on a wound's lip and in its cavity; a cauterised one has none.
        BloodAge g = (BloodAge)0;
        if (!seared) g = bloodAge(clock.x - lay.x, kHoleThickness);
        if (open >= 1.0) {
            float gap = edgeGap(q0, major, minor, rMajor, rMinor, open);
            if (gap > lay.z * kBandReach) continue;
            Surround s = surroundOf(profile, gap, lay.z, i.bind, k, g);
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
        float2 uv = float2(atan2(dot(wall, minor), dot(wall, major)) * 0.5 * (rMajor + rMinor), h) / kFleshTile + k * 0.37;
        // As the wound ages a clot settles from part way down, shadowed as
        // the wall is, and darkens to crust; the fresh film over it dulls.
        float down = saturate(h / depth);
        float3 clot = lerp(kCavityClot, kCavityCrust, g.crust) * (1.0 - 0.85 * down);
        float3 walls = lerp(wallAt(clamp(h, 0.0, depth), depth, i.bind, uv), clot, 0.85 * g.clot * smoothstep(0.15, 0.6, down));
        colour = lerp(walls, float3(0.035, 0.001, 0.001), 0.35 * g.wet);
        wet = max(wet, g.wet);
    }
    if (alpha <= 0.01) discard;
    Out o;
    o.albedo = float4(colour, alpha);
    // The cavity is shadowed flesh: a dull, faint highlight, never the skin's
    // sheen, gone as it crusts; the wet rim keeps a little of the blood's.
    float gloss = inside > 0.0 ? 0.2 * wet : 0.88 * wet, strength = inside > 0.0 ? 0.03 * wet : 0.08 * wet;
    o.material = float4(0.0, 0.0, gloss, alpha);
    o.specular = float4(0.0, strength, 0.0, alpha);
    return o;
}
)";
        // Hair overlays (decals::hairOverlay) are blended into the G-buffer's
        // albedo during the G-buffer pass, writing depth, so they hide the
        // scalp's paint below them; their blood is drawn right after each one
        // (drawHair): the albedo is multiplied by the same tint the skin's
        // takes, and by a dark red where a wound opens under the hair, both
        // weighted by the overlay's own coverage, its diffuse alpha (t0 and s0
        // as its lighting shader left them), so the skin seen between the
        // strands is not tinted twice. Dual-source blending (out = add +
        // albedo x scale, target 0 alone bound) also adds kHairWetRed where the
        // blood is wet, fading through the clot to nothing at the crust; in
        // the albedo it is a trace. The hair itself (decals::hairStrands) takes
        // its blood's own albedo, gloss and specular instead (kStrandShader).
        constexpr char kHairShader[]=R"(
Texture2D hairTexture : register(t0);
SamplerState hairSampler : register(s0);
static const float3 kHairWetRed = float3(0.008, 0.0006, 0.0004);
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
    Marks k = marksAt(i.bind, cell, footprint);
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
            shade = seared ? kSearLip[0] * 3.0 : lerp(lerp(float3(0.06, 0.012, 0.01), float3(0.04, 0.008, 0.007), g.clot), float3(0.03, 0.012, 0.009), g.crust);
            continue;
        }
        float gap = edgeGap(q0, major, minor, rMajor, rMinor, open);
        if (gap > lay.z * kBandReach) continue;
        Surround s = surroundOf(profile, gap, lay.z, i.bind, h, g);
        if (s.alpha > dark) { dark = s.alpha; shade = saturate(s.colour * 3.0); }
    }
    if (k.cover <= 0.01 && k.bruise <= 0.01 && k.burn <= 0.01 && k.scorch <= 0.01 && dark <= 0.01) discard;
    float3 f = tintOf(k, 1u) * lerp(float3(1.0, 1.0, 1.0), shade, dark);
    HairOut o;
    o.scale = float4(lerp(float3(1.0, 1.0, 1.0), f, coverage), 1.0);
    o.add = float4(kHairWetRed * (coverage * saturate(k.cover) * (1.0 - k.flake) * ageOf(k.stage).wet), 0.0);
    return o;
}
)";
        // Hair strands (decals::hairStrands) are drawn alpha tested into the
        // G-buffer, so their blood goes there right after the engine draws
        // each one (drawHair), into its albedo, gloss and specular as the
        // skin's does, and is lit with the hair. A multiply of the albedo
        // would vanish on dark hair, so the blood's own albedo (its tint on
        // skin of kHairSkinAlbedo, the colour it has on skin) replaces the
        // hair's by its cover, kHairMatted at most so the strands still show
        // through a soak; a crust's dark brown hides in black hair as it does.
        // A texel the hair's own alpha test drops (diffuse alpha at t0, s0 as
        // its lighting shader left them, at or under its threshold, count.w
        // of 255) is dropped too, so no blood floats between the strands. The
        // pass's depth is the engine's writable one (no scene depth to read
        // beside it): the shape was drawn this moment, so it is the surface.
        constexpr char kStrandShader[]=R"(
Texture2D strandTexture : register(t0);
SamplerState strandSampler : register(s0);
static const float3 kHairSkinAlbedo = float3(0.6, 0.45, 0.38);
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
    Marks k = marksAt(i.bind, cell, footprint);
    float matted = kHairMatted * saturate(k.cover) * (1.0 - k.flake);
    float singed = kHairMatted * saturate(k.scorch + 0.6 * k.burn);
    if (matted <= 0.01 && singed <= 0.01) discard;
    float wet = singed > matted ? 0.0 : k.cover * ageOf(k.stage).wet;
    Out o;
    o.albedo = singed > matted ? float4(lerp(kSingedHair, kCharredHair, saturate(k.scorch)), singed) : float4(bloodOf(k) * kHairSkinAlbedo, matted);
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
        constexpr char kInteriorShader[]=R"(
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

        // ---- Game-thread paint store ----
        // A shape keeps its last kMaxMarks marks; a new one past that replaces
        // the oldest. The caps are wide enough that a fight does not reach
        // them: the game's own decals are kept without limit (decals::keepAll). generation names each mark's write, so a run's handle to
        // a mark that was replaced (or a shape that was cleared) does nothing.
        constexpr std::size_t kMaxShapes=64,kMaxMarks=1024;
        // made: seconds on the paint clock when the blood was laid (or last fed).
        // kind (MarkKind, stored as a float as the shader reads it): 0 blood;
        // 1 a bruise (develops with age, never wet); 2 a speckle (blood in
        // fine droplets, thinning to none at its radius); 3 a burn (heat,
        // never blood: a flush, blisters and char, never wet); 4 a coat (blood
        // on a blade from its tip to a clean stop line, weapons only).
        enum class MarkKind : std::uint32_t {Blood,Bruise,Speckle,Burn,Coat};
        struct Capsule {float ax,ay,az,radius;float bx,by,bz,strength;float made,kind;};
        const std::uint64_t clockStart=GetTickCount64();
        float paintClockNow(){return static_cast<float>(GetTickCount64()-clockStart)/1000.0f;}
        // A hole in the shape's bind space: centre on the skin, unit axis into
        // the body, unit `across` perpendicular to it, the two radii and depth.
        // A long slash's groove takes up to 12 of them, beside the shots.
        constexpr std::size_t kMaxHoles=256;
        // The cell grid of a shape's paint (buildGrid): a body painted head to
        // toe gets cells of about 5 units, in 256 KB of lists.
        constexpr float kGridCellsPerAxis=24.0f,kGridCellMin=2.0f;
        constexpr std::size_t kGridEntries=65536;
        constexpr float kHoleReach=3.0f;        // skin within this of the wound takes its hole
        // Every shape whose skin lies within this of the nearest one's takes the
        // hole too: at the neck the head's seam overlaps the body's.
        constexpr float kHoleSeam=1.5f;
        // ragged: how far the opening's edge wanders, in radii (torn exits
        // more); band: how far its surround reaches past the edge, game units
        // (bandOf); profile: what made it (surroundOf).
        struct Hole {float cx,cy,cz,rAcross;float ax,ay,az,depth;float mx,my,mz,rSide;float made,ragged,band;HoleProfile profile;};
        // The surround's band, in game units from the opening's edge (the lip
        // is a share of it, kLipShare). An entry's abrasion collar is one
        // radius wide, the look it always had; an exit's and a crater's torn
        // rim a third of the radius; a slit's and a split's follow the blade's
        // or the split's width (radiusSide), never its length, since their
        // edge is measured across them as past their ends (edgeGap). A
        // laser's char lip and seared band reach well past its narrow hole
        // (0.3 + 1.4 radii: 0.65 units round a 0.25 one); plasma's past its
        // wide one (0.35 + 0.9 radii: 1 unit round a 0.7 bolt hole, 2 round a
        // blast's 1.8). The burn mark laid round each reaches farther.
        float bandOf(HoleProfile profile,float rAcross,float rSide) {
            const float big=std::max(rAcross,rSide),narrow=std::min(rAcross,rSide);
            switch(profile) {
            case HoleProfile::BulletEntry:return big;
            case HoleProfile::BulletExit:return 0.3f*big+0.15f;
            case HoleProfile::Crater:return 0.3f*big;
            case HoleProfile::Slit:return 0.12f+0.6f*narrow;
            case HoleProfile::Split:return 0.3f+1.5f*narrow;
            case HoleProfile::LaserBurn:return 0.3f+1.4f*big;
            case HoleProfile::PlasmaBurn:return 0.35f+0.9f*big;
            }
            return big;
        }
        // A profile read from a save that names none of these (a corrupted
        // value) is a bullet's entry, as the shader draws it.
        constexpr std::uint32_t kLastProfile=static_cast<std::uint32_t>(HoleProfile::PlasmaBurn);
        constexpr float kBandReach=1.5f; // kPaintCommon's: nothing of a surround shows past this many bands
        // Hair is painted at its own draw, by its kind (decals::hairOverlay,
        // decals::hairStrands): an overlay into the G-buffer's albedo, strands into its albedo, gloss and specular.
        enum class HairKind : std::uint8_t {None,Overlay,Strands};
        HairKind hairKindOf(const RE::NiAVObject* shape) {
            return decals::hairOverlay(shape)?HairKind::Overlay:decals::hairStrands(shape)?HairKind::Strands:HairKind::None;
        }
        struct Painted {
            RE::NiPointer<RE::NiAVObject> shape;std::uint32_t actor{};std::string name;std::uint32_t triangles{};
            std::array<Capsule,kMaxMarks> marks{};std::array<std::uint32_t,kMaxMarks> generation{};
            std::size_t count{},next{};std::uint64_t touched{};
            std::array<Hole,kMaxHoles> holes{};std::size_t holeCount{},holeNext{};
            std::uint64_t version{};   // names this paint's state: a new one on every change
            HairKind hair{};           // hair: painted right after the engine draws it (drawHair)
            SurfaceClass surface{};    // classOf, when the shape took the slot
            // The flame burst on this shape (flameBurn): its last hit on the
            // paint clock and the burns it laid. Never saved: a burst is seconds.
            float flameLast{-1.0e9f};std::uint32_t flameLaid{};
            // An item's paint (the player's weapon) has its key and no actor;
            // rigid: drawn with its world transform (kRigidVertexShader).
            ItemKey item{};bool rigid{};
            [[nodiscard]] bool player() const;
        };
        constexpr std::uint32_t kPlayerForm=0x14;
        bool Painted::player() const {return item.valid()||actor==kPlayerForm;}
        std::uint64_t versionClock{};
        void changed(Painted& p){p.version=++versionClock;}
        // Paint whose shape left the scene, kept by actor (or item), shape
        // name and triangle count until that shape is in the scene again; the
        // oldest gives way past kMaxArchived. Item paint keeps its own
        // archive (kMaxItemArchived), so a fight's bodies never push a
        // holstered weapon's blood out. staged: read from the co-save,
        // adopted by the next restore.
        struct Stored {std::uint32_t actor{};std::string name;std::uint32_t triangles{};std::vector<Capsule> marks;std::vector<Hole> holes;ItemKey item{};};
        constexpr std::size_t kMaxArchived=1024,kMaxItemArchived=256;
        constexpr std::size_t kRestoresPerPass=16;
        constexpr float kRestoreSeconds=0.25f;
        std::vector<Stored> archive,staged,itemArchive,itemStaged;
        std::size_t restoreNext{},itemRestoreNext{};float lastRestore{-1.0f};
        std::uint32_t trianglesOf(RE::NiAVObject* shape) {
            auto* tri=shape?shape->IsTriShape():nullptr;
            return tri?tri->GetTriShapeRuntimeData().numTriangles:0u;
        }
        void archiveOf(const Painted& p) {
            if(!p.shape||(!p.count&&!p.holeCount))return;
            Stored s{p.actor,p.name,p.triangles,{p.marks.begin(),p.marks.begin()+static_cast<std::ptrdiff_t>(p.count)},
                {p.holes.begin(),p.holes.begin()+static_cast<std::ptrdiff_t>(p.holeCount)},p.item};
            auto& kept=p.item.valid()?itemArchive:archive;
            if(kept.size()>=(p.item.valid()?kMaxItemArchived:kMaxArchived))kept.erase(kept.begin());
            kept.push_back(std::move(s));
        }
        // Kept paint into a slot, after whatever it already holds.
        void adopt(Painted& slot,const Stored& s) {
            for(const auto& m:s.marks) {
                const std::size_t index=slot.count<kMaxMarks?slot.count++:slot.next%kMaxMarks;
                ++slot.next;slot.marks[index]=m;slot.generation[index]=0;
            }
            for(const auto& h:s.holes) {
                const std::size_t index=slot.holeCount<kMaxHoles?slot.holeCount++:slot.holeNext%kMaxHoles;
                ++slot.holeNext;slot.holes[index]=h;
            }
            changed(slot);
        }
        bool same(const Stored& s,std::uint32_t actor,const std::string& name,std::uint32_t triangles) {
            return s.actor==actor&&s.triangles==triangles&&s.name==name;
        }
        std::uint64_t paintClock{};
        std::uint32_t markClock{};
        std::array<Painted,kMaxShapes> painted{};
        // One frame's draw list, written by publish, read by the hook. A slot's
        // marks and holes are copied into a snapshot only when its version has
        // changed since that snapshot last held it, and the render thread
        // uploads them to the slot's own buffers only then.
        struct DrawShape {
            RE::NiAVObject* shape{};void* indexHolder{};std::uint32_t indexCount{};bool cut{};
            std::uint32_t slot{},count{},holeCount{};std::uint64_t version{};
            char name[48]{};   // trace: the shape's name, copied on the game thread
            // Hair: its kind, its material's texture offset and scale, and strands' alpha test threshold (of 255).
            HairKind hair{};float uv[4]{0.0f,0.0f,1.0f,1.0f};std::uint32_t threshold{};
            SurfaceClass surface{};    // the slot's, for the shader (count.z bits 2-3) and the grid's reach
            // rigid: drawn from its world transform; firstPerson: under the
            // player's first-person 3D, drawn by the engine's first-person
            // accumulator, and painted right after that draw (drawHeld).
            bool rigid{},firstPerson{};
            RE::NiPoint3 publishedAt{};   // trace: the shape's world translation as published (game thread)
        };
        // Trace (scalp wounds), render thread: each holed slot's draws this
        // report, and why the others were skipped.
        struct SlotTrace {char name[48]{};std::uint32_t drawn{},missing{},frame{},format{},dynamicStamp{},buffers{};};
        std::array<SlotTrace,kMaxShapes> slotTraces{};
        struct SlotData {std::uint64_t version{};std::vector<Capsule> marks;std::vector<Hole> holes;};
        // hair and held: the indices into shapes of the hair and of the held
        // weapon's shapes, which the G-buffer end pass skips: each is painted
        // right after the engine draws it.
        struct Snapshot {
            std::array<DrawShape,kMaxShapes> shapes{};std::uint32_t count{};float clock{};std::array<SlotData,kMaxShapes> slots{};
            std::array<std::uint32_t,kMaxShapes> hair{};std::uint32_t hairCount{};
            std::array<std::uint32_t,kMaxShapes> held{};std::uint32_t heldCount{};
        };
        std::array<Snapshot,2> snapshots{};
        std::atomic<std::uint32_t> published{0};

        // ---- Render-thread state ----
        using DoCall=void(*)(void*);
        using Selector=std::uint8_t(*)(void*);
        DoCall gbufferEnd{};
        Selector selector{};
        std::uintptr_t base{};
        ID3DBlob* vertexCode{};ID3DBlob* rigidCode{};ID3DBlob* heldCode{};ID3DBlob* pixelCode{};ID3DBlob* holeCode{};ID3DBlob* interiorCode{};ID3DBlob* hairCode{};ID3DBlob* strandCode{};
        struct Resources {
            bool tried{},ready{};
            ID3D11VertexShader* vs{};ID3D11VertexShader* rigidVs{};ID3D11VertexShader* heldVs{};ID3D11PixelShader* ps{};ID3D11PixelShader* holePs{};ID3D11BlendState* holeBlend{};
            ID3D11PixelShader* interiorPs{};ID3D11BlendState* interiorBlend{};ID3D11DepthStencilState* interiorDepth{};ID3D11RasterizerState* interiorRaster{};
            ID3D11PixelShader* hairPs{};ID3D11BlendState* hairBlend{};ID3D11PixelShader* strandPs{};ID3D11BlendState* strandBlend{};
            ID3D11Buffer* bones{};ID3D11Buffer* stains{};
            // grid: the cell grid of the slot's paint (kPaintCommon), its header for the constant buffer.
            struct SlotBuffers {
                ID3D11Buffer* marks{};ID3D11ShaderResourceView* markView{};ID3D11Buffer* holes{};ID3D11ShaderResourceView* holeView{};
                ID3D11Buffer* grid{};ID3D11ShaderResourceView* gridView{};float origin[4]{};std::uint32_t dims[4]{};
                std::uint64_t version{};
            };
            std::array<SlotBuffers,kMaxShapes> slots{};
            ID3D11BlendState* blend{};ID3D11DepthStencilState* depth{};ID3D11RasterizerState* raster{};
            ID3D11SamplerState* fleshSampler{};
            // Trace (item pixels): redraws that write nothing, one without the depth test.
            ID3D11BlendState* noWrite{};ID3D11DepthStencilState* noDepthTest{};
            struct Layout {std::uint64_t key{};ID3D11InputLayout* layout{};};
            std::array<Layout,24> layouts{};
        } gpu;
        std::uint64_t calls{},painting{},shapesDrawn{},shapesStale{},unresolved{},faults{},lastReport{},interiorsDrawn{};
        // Hair overlays and strands painted after their own draw, and draws of
        // one passed over (not the pass its kind is painted in).
        std::uint64_t hairDrawn{},strandsDrawn{},hairPassed{},hairFaults{};
        // Item (weapon) shapes drawn, the held weapon's engine draws passed
        // over (not into the G-buffer and the scene depth: its shadow and
        // depth passes), and the pixels their marks wrote (an occlusion query
        // round each item draw, read back frames later; held: the held
        // weapon's share).
        std::uint64_t weaponShapesDrawn{},weaponPassSkipped{},weaponPixels{},heldPixels{};
        // Trace (held weapon), render thread: its shapes' engine draws seen
        // after they were drawn, by site, on another thread, into the
        // G-buffer, with the scene's writable or read-only depth or another
        // depth bound, with the camera buffers bound; the last viewport depth
        // range and first-person flag; the camera buffer against the G-buffer
        // end's; how far the shape moved between publish and draw.
        struct HeldTrace {std::uint64_t seen{},viaPass{},viaRecord{},gbuffer{},writableDepth{},readOnlyDepth{},otherDepth{},noDepth{},camera{},
            sameCamera{},noObject{};float minDepth{-1.0f},maxDepth{-1.0f},moved{};std::uint32_t flag{0xFF};char name[48]{};} heldTrace;
        std::atomic<std::uint64_t> heldOffThread{};
        ID3D11Buffer* gbufferCamera{};   // trace: b12 as bound at the last G-buffer end (compared only, never used)
        float gbufferMinDepth{-1.0f},gbufferMaxDepth{-1.0f};   // trace: the G-buffer end's viewport depth range
        // Game thread: marks laid on the player's weapon and hands since the last report.
        std::atomic<std::uint32_t> weaponMarks{},handMarks{};
        // Game thread: marks laid on hair since the last report (soaks through
        // it and over wounds, speckles, run trails), read by the render thread's report.
        std::atomic<std::uint32_t> hairSoaks{},hairSpeckles{},hairTrails{},hairSinges{};
        // Why a painted shape took its surface class (classOf); the report
        // counts the slots classified since the last one by reason (game
        // thread writes). Unowned: no worn item holds the shape, or no biped
        // data: cloth, the default.
        enum class Classed : std::uint8_t {Skin,NakedSkin,Cloth,Unowned,Power,Plate,Helmet,Count};
        std::array<std::atomic<std::uint32_t>,static_cast<std::size_t>(Classed::Count)> classed{};
        // The pass's GPU time, world and bodies apart (timestamp queries read
        // back a few frames later without waiting; a slot still in flight is
        // skipped that frame).
        struct GpuTimer {ID3D11Query* disjoint{};ID3D11Query* at[3]{};bool issued{};};
        std::array<GpuTimer,4> timers{};std::size_t nextTimer{};
        double worldGpu{},worldGpuPeak{},bodiesGpu{},bodiesGpuPeak{};std::uint64_t gpuSamples{};
        void readTimer(ID3D11DeviceContext* c,GpuTimer& t) {
            if(!t.issued)return;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};UINT64 stamp[3]{};
            if(c->GetData(t.disjoint,&clock,sizeof(clock),D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)return;
            for(int k=0;k<3;++k)if(c->GetData(t.at[k],&stamp[k],sizeof(UINT64),D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)return;
            t.issued=false;
            if(clock.Disjoint||!clock.Frequency)return;
            const double world=static_cast<double>(stamp[1]-stamp[0])*1000.0/static_cast<double>(clock.Frequency);
            const double bodies=static_cast<double>(stamp[2]-stamp[1])*1000.0/static_cast<double>(clock.Frequency);
            worldGpu+=world;bodiesGpu+=bodies;worldGpuPeak=std::max(worldGpuPeak,world);bodiesGpuPeak=std::max(bodiesGpuPeak,bodies);++gpuSamples;
        }
        // What a query counted: an item draw (dropped or held), and the trace's
        // redraws of it without the depth test (cover) or without the scene
        // depth test (noScene), which write nothing.
        // heldWorldCamera: the held marks drawn again (writing nothing) from the
        // world camera (b12) and the shape's world, as before the engine's b2.
        enum class Counted : std::uint8_t {Dropped,Held,DroppedCover,DroppedNoScene,HeldCover,HeldNoScene,HeldWorldCamera,Count};
        // Trace (held weapon): b2 and b12 as bound at a held draw, read back every 5 s.
        ID3D11Buffer* traceStaging{};std::uint64_t lastBufferTrace{};
        std::array<std::uint64_t,static_cast<std::size_t>(Counted::Count)> tracePixels{};
        struct PixelQuery {ID3D11Query* query{};bool issued{};Counted kind{};};
        std::array<PixelQuery,48> pixelQueries{};std::size_t nextPixelQuery{};
        void readPixels(ID3D11DeviceContext* c,PixelQuery& q) {
            if(!q.issued)return;
            UINT64 pixels{};
            if(c->GetData(q.query,&pixels,sizeof(pixels),D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)return;
            q.issued=false;
            if(q.kind==Counted::Dropped||q.kind==Counted::Held)weaponPixels+=pixels;
            if(q.kind==Counted::Held)heldPixels+=pixels;
            tracePixels[static_cast<std::size_t>(q.kind)]+=pixels;
        }
        // One item draw's pixels: a free query round it, or none this time
        // (the next one still in flight).
        PixelQuery* beginPixels(ID3D11DeviceContext* c,Counted kind) {
            auto& q=pixelQueries[nextPixelQuery];
            readPixels(c,q);
            if(q.issued)return nullptr;
            nextPixelQuery=(nextPixelQuery+1)%pixelQueries.size();
            q.kind=kind;c->Begin(q.query);
            return &q;
        }
        void endPixels(ID3D11DeviceContext* c,PixelQuery* q){if(q){c->End(q->query);q->issued=true;}}
        // This frame's targets: the three the marks draw into, the G-buffer's
        // normal target and the writable scene depth (record +0x08, beside the
        // read-only view at +0x28) for the inside of cut shapes.
        constexpr std::uint32_t kNormalStereo=0x64,kNormalMono=0x1D;
        constexpr std::size_t kWritableDepth=0x08;
        // The emissive and motion vector targets (slots 4 and 5) as the engine bound them.
        // sceneDepth: the depth's shader view, read by the marks and holes
        // (kSceneDepthSlot) beside the read-only DSV, never beside the writable one.
        struct Pass {ID3D11RenderTargetView* targets[3]{};ID3D11RenderTargetView* normal{};ID3D11RenderTargetView* emissive{};ID3D11RenderTargetView* motion{};
            ID3D11DepthStencilView* depth{};ID3D11DepthStencilView* readOnly{};ID3D11ShaderResourceView* sceneDepth{};} pass;
        // t2: free in every paint shader (flesh t0/t1, hair diffuse t0, paint data t5-t7) and among the views SavedState puts back (t0-t7).
        constexpr UINT kSceneDepthSlot=2;

        // ---- The game's flesh textures ----
        // Fallout4.esm's human meat cap (MeatCapHumanBaseRed01, 000B3438:
        // Gore\MeatcapGore01) and collar (MeatCollarHumanBaseRed, 000B30B2:
        // Gore\MeatCollar01) texture sets. BGSTextureSet's BSTextureSet part
        // (+0x68, vtable 142CC85E8 in its constructor 1404ABDE0) loads a slot's
        // texture through vfunc 0x2D (1404ACA50: "Data\Textures\" + the slot's
        // file, through the texture loader 1427F5520). An NiTexture keeps its
        // renderer texture at +0x38 (its destructor 141C24180 releases it there
        // through the renderer), whose first field is the shader view.
        constexpr std::uint32_t kMeatSet=0x0B3438,kCollarSet=0x0B30B2;
        constexpr std::size_t kGetTextureSlot=0x2D,kRendererTexture=0x38;
        constexpr std::uintptr_t kGetTexture=0x4ACA50;
        RE::NiPointer<RE::NiTexture> meatTexture,collarTexture;
        std::atomic<RE::NiTexture*> meatShown{},collarShown{};
        // Render thread: the views last checked, and what the check found.
        struct FleshViews {ID3D11ShaderResourceView* meat{};ID3D11ShaderResourceView* collar{};bool checked{},usable{},linearise{};};
        FleshViews flesh{};
        HMODULE d3d11{};MODULEINFO d3d11Image{};

        template<class T> T& at(const void* object,std::size_t offset){return *reinterpret_cast<T*>(reinterpret_cast<std::uintptr_t>(object)+offset);}
        std::uintptr_t rel32(std::uintptr_t site,std::size_t operand,std::size_t length) {
            std::int32_t value{};std::memcpy(&value,reinterpret_cast<const void*>(site+operand),4);
            return site+length+value;
        }
        bool bytesAt(std::uintptr_t rva,const std::uint8_t* bytes,std::size_t count) {
            return std::memcmp(reinterpret_cast<const void*>(base+rva),bytes,count)==0;
        }
        bool stereo(){return selector(reinterpret_cast<void*>(base+kRenderer))!=0;}
        ID3D11RenderTargetView* colourView(std::uint32_t logical) {
            const auto physical=at<std::uint32_t>(reinterpret_cast<void*>(base+kTargetManager),kColourMap+logical*4);
            if(physical>=kColourTargets)return nullptr;
            return at<ID3D11RenderTargetView*>(reinterpret_cast<void*>(base+kRenderer),kColourRtv+physical*kColourStride);
        }
        void* depthRecord(bool stereoView) {
            const auto physical=at<std::uint32_t>(reinterpret_cast<void*>(base+kTargetManager),kDepthMap+(stereoView?kDepthStereo:kDepthMono)*4);
            const auto data=at<std::uintptr_t>(reinterpret_cast<void*>(base+kRendererData),0);
            if(physical>=kDepthTargets||!data)return nullptr;
            return reinterpret_cast<void*>(data+kDepthArray+physical*kDepthStride);
        }
        ID3D11DepthStencilView* readOnlyDepth(bool stereoView) {
            void* record=depthRecord(stereoView);
            return record?at<ID3D11DepthStencilView*>(record,kReadOnlyDepth):nullptr;
        }
        // The scene depth's shader view (record +0x88), which the world pass reads.
        ID3D11ShaderResourceView* depthView(bool stereoView) {
            void* record=depthRecord(stereoView);
            return record?at<ID3D11ShaderResourceView*>(record,kDepthView):nullptr;
        }

        template<class T> void release(T*& p){if(p){p->Release();p=nullptr;}}
        bool create(ID3D11Device* device) {
            gpu.tried=true;
            if(!vertexCode||!rigidCode||!heldCode||!pixelCode||!holeCode||!interiorCode||!hairCode||!strandCode)return false;
            if(FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(),vertexCode->GetBufferSize(),nullptr,&gpu.vs))||
                FAILED(device->CreateVertexShader(rigidCode->GetBufferPointer(),rigidCode->GetBufferSize(),nullptr,&gpu.rigidVs))||
                FAILED(device->CreateVertexShader(heldCode->GetBufferPointer(),heldCode->GetBufferSize(),nullptr,&gpu.heldVs))||
                FAILED(device->CreatePixelShader(pixelCode->GetBufferPointer(),pixelCode->GetBufferSize(),nullptr,&gpu.ps))||
                FAILED(device->CreatePixelShader(holeCode->GetBufferPointer(),holeCode->GetBufferSize(),nullptr,&gpu.holePs))||
                FAILED(device->CreatePixelShader(interiorCode->GetBufferPointer(),interiorCode->GetBufferSize(),nullptr,&gpu.interiorPs))||
                FAILED(device->CreatePixelShader(hairCode->GetBufferPointer(),hairCode->GetBufferSize(),nullptr,&gpu.hairPs))||
                FAILED(device->CreatePixelShader(strandCode->GetBufferPointer(),strandCode->GetBufferSize(),nullptr,&gpu.strandPs)))return false;
            D3D11_BUFFER_DESC buffer{};buffer.Usage=D3D11_USAGE_DYNAMIC;buffer.BindFlags=D3D11_BIND_CONSTANT_BUFFER;buffer.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
            buffer.ByteWidth=182*16;
            if(FAILED(device->CreateBuffer(&buffer,nullptr,&gpu.bones)))return false;
            buffer.ByteWidth=4*16;
            if(FAILED(device->CreateBuffer(&buffer,nullptr,&gpu.stains)))return false;
            for(auto& slot:gpu.slots) {
                const auto rows=[&](UINT count,UINT stride,ID3D11Buffer*& out,ID3D11ShaderResourceView*& view)->bool {
                    D3D11_BUFFER_DESC b{};b.Usage=D3D11_USAGE_DYNAMIC;b.BindFlags=D3D11_BIND_SHADER_RESOURCE;b.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
                    b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;b.StructureByteStride=stride;b.ByteWidth=count*stride;
                    if(FAILED(device->CreateBuffer(&b,nullptr,&out)))return false;
                    D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_UNKNOWN;v.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;v.Buffer.NumElements=count;
                    return SUCCEEDED(device->CreateShaderResourceView(out,&v,&view));
                };
                if(!rows(static_cast<UINT>(3*kMaxMarks),16,slot.marks,slot.markView)||!rows(static_cast<UINT>(4*kMaxHoles),16,slot.holes,slot.holeView)||
                    !rows(static_cast<UINT>(kGridEntries),4,slot.grid,slot.gridView))return false;
            }
            D3D11_BLEND_DESC blend{};auto& target=blend.RenderTarget[0];
            // Multiply: albedo * tint.
            target.BlendEnable=TRUE;target.SrcBlend=D3D11_BLEND_ZERO;target.DestBlend=D3D11_BLEND_SRC_COLOR;target.BlendOp=D3D11_BLEND_OP_ADD;
            target.SrcBlendAlpha=D3D11_BLEND_ZERO;target.DestBlendAlpha=D3D11_BLEND_ONE;target.BlendOpAlpha=D3D11_BLEND_OP_ADD;
            target.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED|D3D11_COLOR_WRITE_ENABLE_GREEN|D3D11_COLOR_WRITE_ENABLE_BLUE;
            // Material and specular: MAX, only the gloss and the specular strength. The wet
            // flag (.x) is left alone: setting it blew the blood out white under the sky.
            blend.IndependentBlendEnable=TRUE;
            for(int slot=1;slot<3;++slot) {
                auto& wetTarget=blend.RenderTarget[slot];
                wetTarget.BlendEnable=TRUE;wetTarget.SrcBlend=D3D11_BLEND_ONE;wetTarget.DestBlend=D3D11_BLEND_ONE;wetTarget.BlendOp=D3D11_BLEND_OP_MAX;
                wetTarget.SrcBlendAlpha=D3D11_BLEND_ONE;wetTarget.DestBlendAlpha=D3D11_BLEND_ONE;wetTarget.BlendOpAlpha=D3D11_BLEND_OP_MAX;
            }
            blend.RenderTarget[1].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_BLUE;
            blend.RenderTarget[2].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_GREEN;
            if(FAILED(device->CreateBlendState(&blend,&gpu.blend)))return false;
            // Holes replace the skin's colour, gloss and specular (alpha blend).
            target.SrcBlend=D3D11_BLEND_SRC_ALPHA;target.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
            for(int slot=1;slot<3;++slot) {
                auto& holeTarget=blend.RenderTarget[slot];
                holeTarget.SrcBlend=D3D11_BLEND_SRC_ALPHA;holeTarget.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;holeTarget.BlendOp=D3D11_BLEND_OP_ADD;
            }
            if(FAILED(device->CreateBlendState(&blend,&gpu.holeBlend)))return false;
            D3D11_DEPTH_STENCIL_DESC depth{};depth.DepthEnable=TRUE;depth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;depth.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
            if(FAILED(device->CreateDepthStencilState(&depth,&gpu.depth)))return false;
            {
                D3D11_DEPTH_STENCIL_DESC none{};none.DepthEnable=FALSE;none.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;none.DepthFunc=D3D11_COMPARISON_ALWAYS;
                if(FAILED(device->CreateDepthStencilState(&none,&gpu.noDepthTest)))return false;
                D3D11_BLEND_DESC silent{};silent.IndependentBlendEnable=TRUE;
                for(auto& t:silent.RenderTarget)t.RenderTargetWriteMask=0;
                if(FAILED(device->CreateBlendState(&silent,&gpu.noWrite)))return false;
            }
            // Pulled a hair toward the camera, so the redrawn skin passes the depth it wrote.
            D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.DepthClipEnable=TRUE;
            raster.DepthBias=-64;raster.SlopeScaledDepthBias=-1.0f;
            if(FAILED(device->CreateRasterizerState(&raster,&gpu.raster)))return false;
            D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
            if(FAILED(device->CreateSamplerState(&sampler,&gpu.fleshSampler)))return false;
            // The inside of a cut: every channel of the six targets written, not blended.
            D3D11_BLEND_DESC inside{};inside.IndependentBlendEnable=TRUE;
            for(auto& t:inside.RenderTarget)t.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
            if(FAILED(device->CreateBlendState(&inside,&gpu.interiorBlend)))return false;
            // Hair overlays: the wet red plus the lit colour times the tint
            // (dual source, so drawn with the lit target alone bound).
            D3D11_BLEND_DESC hair{};
            hair.RenderTarget[0].BlendEnable=TRUE;hair.RenderTarget[0].SrcBlend=D3D11_BLEND_ONE;hair.RenderTarget[0].DestBlend=D3D11_BLEND_SRC1_COLOR;
            hair.RenderTarget[0].BlendOp=D3D11_BLEND_OP_ADD;hair.RenderTarget[0].SrcBlendAlpha=D3D11_BLEND_ZERO;hair.RenderTarget[0].DestBlendAlpha=D3D11_BLEND_ONE;
            hair.RenderTarget[0].BlendOpAlpha=D3D11_BLEND_OP_ADD;
            hair.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED|D3D11_COLOR_WRITE_ENABLE_GREEN|D3D11_COLOR_WRITE_ENABLE_BLUE;
            if(FAILED(device->CreateBlendState(&hair,&gpu.hairBlend)))return false;
            // Hair strands: the albedo blends to the blood's (alpha), gloss and specular rise as the marks' do.
            blend.RenderTarget[0].SrcBlend=D3D11_BLEND_SRC_ALPHA;blend.RenderTarget[0].DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
            for(int slot=1;slot<3;++slot) {
                auto& wetTarget=blend.RenderTarget[slot];
                wetTarget.SrcBlend=D3D11_BLEND_ONE;wetTarget.DestBlend=D3D11_BLEND_ONE;wetTarget.BlendOp=D3D11_BLEND_OP_MAX;
            }
            if(FAILED(device->CreateBlendState(&blend,&gpu.strandBlend)))return false;
            D3D11_DEPTH_STENCIL_DESC insideDepth{};insideDepth.DepthEnable=TRUE;insideDepth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;insideDepth.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
            if(FAILED(device->CreateDepthStencilState(&insideDepth,&gpu.interiorDepth)))return false;
            // Pulled toward the camera as the marks are, so it wins over the inner face the engine drew there.
            D3D11_RASTERIZER_DESC insideRaster{};insideRaster.FillMode=D3D11_FILL_SOLID;insideRaster.CullMode=D3D11_CULL_NONE;insideRaster.DepthClipEnable=TRUE;
            insideRaster.DepthBias=-64;insideRaster.SlopeScaledDepthBias=-1.0f;
            if(FAILED(device->CreateRasterizerState(&insideRaster,&gpu.interiorRaster)))return false;
            D3D11_QUERY_DESC query{};
            for(auto& t:timers) {
                query.Query=D3D11_QUERY_TIMESTAMP_DISJOINT;
                if(FAILED(device->CreateQuery(&query,&t.disjoint)))return false;
                query.Query=D3D11_QUERY_TIMESTAMP;
                for(auto*& q:t.at)if(FAILED(device->CreateQuery(&query,&q)))return false;
            }
            query.Query=D3D11_QUERY_OCCLUSION;
            for(auto& q:pixelQueries)if(FAILED(device->CreateQuery(&query,&q.query)))return false;
            gpu.ready=true;
            return true;
        }
        // The input layout for a vertex desc: position, skin weights and indices.
        // A dynamic shape's position is slot 1's half4 (its desc reuses the
        // full precision bit for "position in the dynamic stream").
        // rigid: position and texture coordinates only, for kRigidVertexShader.
        ID3D11InputLayout* layoutFor(ID3D11Device* device,std::uint64_t desc,bool dynamic,bool rigid) {
            // A shape without stored normals reads its first bytes as one; its lift is 0.
            const UINT normal=(desc&kHasNormal)?static_cast<UINT>((desc>>16)&0xF)*4:0u;
            // Texture coordinates (half2 at nibble 2 * 4); only the hair pass reads them.
            const UINT texcoord=(desc&kHasUv)?static_cast<UINT>((desc>>8)&0xF)*4:0u;
            const std::uint64_t key=(desc&0xF)|(((desc>>28)&0xF)<<4)|(dynamic?1ull<<8:(desc&kFullPrecision))|(rigid?1ull<<9:0ull)|(static_cast<std::uint64_t>(normal)<<12)|
                (static_cast<std::uint64_t>(texcoord)<<20);
            for(const auto& l:gpu.layouts)if(l.layout&&l.key==key)return l.layout;
            if(rigid) {
                const D3D11_INPUT_ELEMENT_DESC elements[2]{
                    {"POSITION",0,(desc&kFullPrecision)?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R16G16B16A16_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
                    {"TEXCOORD",0,DXGI_FORMAT_R16G16_FLOAT,0,texcoord,D3D11_INPUT_PER_VERTEX_DATA,0}};
                for(auto& l:gpu.layouts)if(!l.layout) {
                    if(FAILED(device->CreateInputLayout(elements,2,rigidCode->GetBufferPointer(),rigidCode->GetBufferSize(),&l.layout)))return nullptr;
                    l.key=key;return l.layout;
                }
                return nullptr;
            }
            const UINT skin=static_cast<UINT>((desc>>28)&0xF)*4;
            const D3D11_INPUT_ELEMENT_DESC elements[5]{
                {"POSITION",0,!dynamic&&(desc&kFullPrecision)?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R16G16B16A16_FLOAT,dynamic?1u:0u,0,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"NORMAL",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,normal,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"BLENDWEIGHT",0,DXGI_FORMAT_R16G16B16A16_FLOAT,0,skin,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"BLENDINDICES",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,skin+8,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"TEXCOORD",0,DXGI_FORMAT_R16G16_FLOAT,0,texcoord,D3D11_INPUT_PER_VERTEX_DATA,0}};
            for(auto& l:gpu.layouts)if(!l.layout) {
                if(FAILED(device->CreateInputLayout(elements,5,vertexCode->GetBufferPointer(),vertexCode->GetBufferSize(),&l.layout)))return nullptr;
                l.key=key;return l.layout;
            }
            return nullptr;
        }

        // Every binding the pass changes, put back exactly: the engine skips
        // rebinding what it believes is still bound.
        struct SavedState {
            ID3D11DeviceContext* c;
            ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* dsv{};
            ID3D11BlendState* blend{};FLOAT factor[4]{};UINT mask{};
            ID3D11DepthStencilState* depth{};UINT stencilRef{};ID3D11RasterizerState* raster{};
            ID3D11InputLayout* layout{};D3D11_PRIMITIVE_TOPOLOGY topology{};
            ID3D11Buffer* vb[2]{};UINT stride[2]{},offset[2]{};ID3D11Buffer* ib{};DXGI_FORMAT ibFormat{};UINT ibOffset{};
            ID3D11VertexShader* vs{};ID3D11PixelShader* ps{};ID3D11GeometryShader* gs{};ID3D11HullShader* hs{};ID3D11DomainShader* ds{};
            ID3D11Buffer* vsCb[2]{};ID3D11Buffer* psCb{};
            ID3D11ShaderResourceView* psViews[8]{};ID3D11SamplerState* psSampler{};
            D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT viewportCount{D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE};
            explicit SavedState(ID3D11DeviceContext* context):c(context) {
                c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rtv,&dsv);
                c->OMGetBlendState(&blend,factor,&mask);c->OMGetDepthStencilState(&depth,&stencilRef);c->RSGetState(&raster);
                c->IAGetInputLayout(&layout);c->IAGetPrimitiveTopology(&topology);c->IAGetVertexBuffers(0,2,vb,stride,offset);
                c->IAGetIndexBuffer(&ib,&ibFormat,&ibOffset);
                c->VSGetShader(&vs,nullptr,nullptr);c->PSGetShader(&ps,nullptr,nullptr);c->GSGetShader(&gs,nullptr,nullptr);
                c->HSGetShader(&hs,nullptr,nullptr);c->DSGetShader(&ds,nullptr,nullptr);
                c->VSGetConstantBuffers(10,2,vsCb);c->PSGetConstantBuffers(11,1,&psCb);
                c->PSGetShaderResources(0,8,psViews);c->PSGetSamplers(0,1,&psSampler);c->RSGetViewports(&viewportCount,viewports);
            }
            ~SavedState() {
                c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rtv,dsv);
                c->OMSetBlendState(blend,factor,mask);c->OMSetDepthStencilState(depth,stencilRef);c->RSSetState(raster);
                c->IASetInputLayout(layout);c->IASetPrimitiveTopology(topology);c->IASetVertexBuffers(0,2,vb,stride,offset);
                c->IASetIndexBuffer(ib,ibFormat,ibOffset);
                c->VSSetShader(vs,nullptr,0);c->PSSetShader(ps,nullptr,0);c->GSSetShader(gs,nullptr,0);c->HSSetShader(hs,nullptr,0);c->DSSetShader(ds,nullptr,0);
                c->VSSetConstantBuffers(10,2,vsCb);c->PSSetConstantBuffers(11,1,&psCb);
                c->PSSetShaderResources(0,8,psViews);c->PSSetSamplers(0,1,&psSampler);c->RSSetViewports(viewportCount,viewports);
                for(auto*& v:psViews)release(v);
                release(psSampler);
                for(auto*& v:rtv)release(v);
                release(dsv);release(blend);release(depth);release(raster);release(layout);release(vb[0]);release(vb[1]);release(ib);
                release(vs);release(ps);release(gs);release(hs);release(ds);release(vsCb[0]);release(vsCb[1]);release(psCb);
            }
            SavedState(const SavedState&)=delete;SavedState& operator=(const SavedState&)=delete;
        };

        // kPaintCommon's blood reach by surface class: on cloth a mark grows to
        // kWickMax radii and its rim (both noises, kWeaveRim) carries it 1.5
        // of those; on a hard surface it splashes kHardShare of its radius,
        // no less than kHardSplash and no more than the radius, its calmer rim
        // (0.4 of the skin's) 1.12 of it.
        constexpr float kWickMax=1.8f,kClothRimReach=1.5f,kHardShare=0.35f,kHardSplash=0.6f,kHardRimReach=1.12f;
        float bloodReach(SurfaceClass surface,float radius) {
            switch(surface) {
            case SurfaceClass::Absorbent:return kClothRimReach*kWickMax*radius;
            case SurfaceClass::Hard:return kHardRimReach*std::min(radius,std::max(kHardSplash,radius*kHardShare));
            default:return 1.3f*radius;
            }
        }
        // The cell grid of a slot's paint (kPaintCommon), built when its paint
        // changes. A mark reaches 1.3 radii past its capsule (the blood's noisy
        // rim; on cloth and hard surfaces bloodReach), a bruise 1.15 (1.12), a
        // speckle its radius and a burn, which never wicks, 1.3 (its heat ends
        // where its radius plus half the rim noise, cloth's weave included,
        // does); a hole the
        // sphere round its centre holding the shader's depth test (largest
        // radius + 0.3) and its ragged opening and surround (largest radius *
        // (1 + ragged / 2) + band * kBandReach). Cells
        // start at kGridCellsPerAxis along the longest side, no smaller than
        // kGridCellMin, and grow until the lists fit kGridEntries.
        struct PaintBox {float lo[3]{},hi[3]{};};
        struct GridScratch {std::vector<PaintBox> boxes;std::vector<std::uint32_t> list;} gridScratch;
        void buildGrid(const SlotData& paint,SurfaceClass surface,Resources::SlotBuffers& slot) {
            auto& boxes=gridScratch.boxes;auto& list=gridScratch.list;
            boxes.clear();list.clear();
            for(const auto& k:paint.marks) {
                const float r=k.kind>2.5f?1.3f*k.radius:k.kind>1.5f?k.radius:k.kind>0.5f?1.15f*k.radius:bloodReach(surface,k.radius);
                boxes.push_back({{std::min(k.ax,k.bx)-r,std::min(k.ay,k.by)-r,std::min(k.az,k.bz)-r},{std::max(k.ax,k.bx)+r,std::max(k.ay,k.by)+r,std::max(k.az,k.bz)+r}});
            }
            for(const auto& h:paint.holes) {
                const float big=std::max(h.rAcross,h.rSide),deep=big+0.3f,wide=big*(1.0f+0.5f*std::fabs(h.ragged))+h.band*kBandReach;
                const float r=std::sqrt(deep*deep+wide*wide)+0.1f;
                boxes.push_back({{h.cx-r,h.cy-r,h.cz-r},{h.cx+r,h.cy+r,h.cz+r}});
            }
            std::fill(std::begin(slot.dims),std::end(slot.dims),0u);
            if(boxes.empty()){list.assign(4,0u);return;}
            float lo[3]{boxes[0].lo[0],boxes[0].lo[1],boxes[0].lo[2]},hi[3]{boxes[0].hi[0],boxes[0].hi[1],boxes[0].hi[2]};
            for(const auto& b:boxes)for(int a=0;a<3;++a){lo[a]=std::min(lo[a],b.lo[a]);hi[a]=std::max(hi[a],b.hi[a]);}
            const float longest=std::max({hi[0]-lo[0],hi[1]-lo[1],hi[2]-lo[2]});
            float size=std::max(kGridCellMin,longest/kGridCellsPerAxis);
            std::uint32_t dims[3]{};std::size_t cells{};
            const auto span=[&](const PaintBox& b,int a,std::uint32_t& first,std::uint32_t& last) {
                const auto index=[&](float v){return static_cast<std::uint32_t>(std::clamp(std::floor((v-lo[a])/size),0.0f,static_cast<float>(dims[a]-1)));};
                first=index(b.lo[a]);last=index(b.hi[a]);
            };
            const auto covered=[&](const PaintBox& b)->std::size_t {
                std::uint32_t f[3],l[3];for(int a=0;a<3;++a)span(b,a,f[a],l[a]);
                return static_cast<std::size_t>(l[0]-f[0]+1)*(l[1]-f[1]+1)*(l[2]-f[2]+1);
            };
            for(;;size*=1.5f) {
                for(int a=0;a<3;++a)dims[a]=static_cast<std::uint32_t>(std::floor((hi[a]-lo[a])/size))+1u;
                cells=static_cast<std::size_t>(dims[0])*dims[1]*dims[2];
                std::size_t entries=4*cells;
                for(const auto& b:boxes)entries+=covered(b);
                if(entries<=kGridEntries||cells==1)break;
            }
            // Ranges first (marks, then holes), each cell's list in ascending index order.
            list.assign(4*cells,0u);
            const std::size_t marks=paint.marks.size();
            const auto each=[&](std::size_t item,auto&& visit) {
                std::uint32_t f[3],l[3];for(int a=0;a<3;++a)span(boxes[item],a,f[a],l[a]);
                for(auto z=f[2];z<=l[2];++z)for(auto y=f[1];y<=l[1];++y)for(auto x=f[0];x<=l[0];++x)
                    visit((static_cast<std::size_t>(z)*dims[1]+y)*dims[0]+x);
            };
            for(std::size_t i=0;i<boxes.size();++i)each(i,[&](std::size_t cell){++list[2*((i<marks?0:cells)+cell)+1];});
            std::uint32_t offset=static_cast<std::uint32_t>(4*cells);
            for(std::size_t r=0;r<2*cells;++r){list[2*r]=offset;offset+=list[2*r+1];list[2*r+1]=0;}
            list.resize(offset);
            for(std::size_t i=0;i<boxes.size();++i) {
                const auto index=static_cast<std::uint32_t>(i<marks?i:i-marks);
                each(i,[&](std::size_t cell){auto* range=&list[2*((i<marks?0:cells)+cell)];list[range[0]+range[1]++]=index;});
            }
            slot.origin[0]=lo[0];slot.origin[1]=lo[1];slot.origin[2]=lo[2];slot.origin[3]=size;
            slot.dims[0]=dims[0];slot.dims[1]=dims[1];slot.dims[2]=dims[2];slot.dims[3]=static_cast<std::uint32_t>(cells);
        }
        template<class T> bool upload(ID3D11DeviceContext* c,ID3D11Buffer* buffer,const T* data,std::size_t bytes) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if(FAILED(c->Map(buffer,0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
            std::memcpy(mapped.pData,data,bytes);c->Unmap(buffer,0);return true;
        }
        // Bone rows (180), the redraw's lift, and the material's texture transform.
        using BoneRows=std::array<float,182*4>;
        // Binds one painted shape, skinned this frame, for its draws: its
        // palette, marks, holes and grid, stains and vertex streams. False when
        // it cannot be drawn this frame. hair: no lift (the overlay is
        // the surface in front). depth: the viewport's depth range the scene
        // depth was written with (sceneBehind undoes it), low and 1 / span.
        // skipScene (trace): the marks PS passes over its scene depth test (clock.w).
        struct DepthRange {float low{0.0f},scale{1.0f};bool skipScene{};};
        bool bindShape(ID3D11DeviceContext* c,ID3D11Device* device,const DrawShape& d,const std::array<SlotData,kMaxShapes>& slotData,float now,bool hair,BoneRows& rows,
            DepthRange depth={}) {
            void* skin=at<void*>(d.shape,kSkin);
            void* data=at<void*>(d.shape,kGeometryRendererData);
            auto& trace=slotTraces[d.slot];std::memcpy(trace.name,d.name,sizeof(trace.name));
            const auto desc=*reinterpret_cast<const std::uint64_t*>(reinterpret_cast<std::uintptr_t>(d.shape)+0x190);
            std::uint32_t bones{};const void* palette{};bool dynamic{};
            if(d.rigid) {
                // A rigid shape keeps its stored positions; it has no skin to be current.
                if(!data){++shapesStale;++trace.missing;return false;}
                if((desc&kSkinned)||!(desc&kHasPosition)){++shapesStale;++trace.format;return false;}
            }else {
                if(!skin||!data){++shapesStale;++trace.missing;return false;}
                bones=at<std::uint32_t>(skin,kSkinBones);
                palette=at<void*>(skin,kSkinPalette);
                if(!palette||bones==0||bones>kMaxBones||at<std::uint32_t>(skin,kSkinFrame)!=at<std::uint32_t>(reinterpret_cast<void*>(base+kFrame),0)){++shapesStale;++trace.frame;return false;}
                dynamic=!(desc&kHasPosition)&&at<std::uint8_t>(d.shape,kShapeType)==kDynamicType;
                if(!(desc&kSkinned)||(!(desc&kHasPosition)&&!(dynamic&&dynamicShapes))){++shapesStale;++trace.format;return false;}
            }
            ID3D11Buffer* positions{};UINT positionStride{},positionOffset{};
            if(dynamic) {
                // Its positions are this frame's once the engine has drawn it this frame.
                positions=at<ID3D11Buffer*>(d.shape,kDynamicBuffer);
                positionStride=static_cast<UINT>(desc>>2)&0x3C;positionOffset=at<std::uint32_t>(d.shape,kDynamicOffset);
                if(!positions||positionStride<8||at<std::uint32_t>(d.shape,kDynamicFrame)!=at<std::uint32_t>(reinterpret_cast<void*>(base+kFrame),0)){++shapesStale;++trace.dynamicStamp;return false;}
            }
            // The triangles the engine draws: a dismembered shape's index
            // source leaves the hidden parts out, so no mark is drawn where a
            // severed limb was.
            void* vertexHolder=at<void*>(data,kVertexHolder);void* indexHolder=d.indexHolder;
            auto* vb=vertexHolder?at<ID3D11Buffer*>(vertexHolder,0):nullptr;auto* ib=indexHolder?at<ID3D11Buffer*>(indexHolder,0):nullptr;
            auto* layout=layoutFor(device,desc,dynamic,d.rigid);
            if(!vb||!ib||!d.indexCount||!layout){++shapesStale;++trace.buffers;return false;}
            rows.fill(0.0f);
            if(d.rigid) {
                // Its world transform, read on this thread as the engine's own
                // draw of it reads it: scaled rotation rows with the translation
                // in .w, the skinned palette's row layout.
                const auto& world=d.shape->world;
                for(int r=0;r<3;++r) {
                    for(int column=0;column<3;++column)rows[r*4+column]=world.rotate.entry[r][column]*world.scale;
                    rows[r*4+3]=(&world.translate.x)[r];
                }
                for(int i=0;i<12;++i)if(!std::isfinite(rows[i])){++shapesStale;++trace.frame;return false;}
            }else std::memcpy(rows.data(),palette,static_cast<std::size_t>(bones)*48);
            rows[180*4]=!hair&&dynamic&&(desc&kHasNormal)?Configuration::instance().tuning(config::Number::FaceWoundLift)+kFaceCopyMargin:0.0f;
            std::memcpy(&rows[181*4],d.uv,sizeof(d.uv));
            if(!upload(c,gpu.bones,rows.data(),sizeof(rows)))return false;
            // The slot's marks and holes, uploaded when they changed.
            auto& slotGpu=gpu.slots[d.slot];
            if(slotGpu.version!=d.version) {
                const auto& paint=slotData[d.slot];
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if(FAILED(c->Map(slotGpu.marks,0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
                auto* m=static_cast<float*>(mapped.pData);
                for(const auto& k:paint.marks) {
                    const float row[12]{k.ax,k.ay,k.az,k.radius,k.bx,k.by,k.bz,k.strength,k.made,k.kind,0.0f,0.0f};
                    std::memcpy(m,row,sizeof(row));m+=12;
                }
                c->Unmap(slotGpu.marks,0);
                if(FAILED(c->Map(slotGpu.holes,0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
                auto* h=static_cast<float*>(mapped.pData);
                for(const auto& k:paint.holes) {
                    const float row[16]{k.cx,k.cy,k.cz,k.rAcross,k.ax,k.ay,k.az,k.depth,k.mx,k.my,k.mz,k.rSide,k.made,k.ragged,k.band,static_cast<float>(k.profile)};
                    std::memcpy(h,row,sizeof(row));h+=16;
                }
                c->Unmap(slotGpu.holes,0);
                buildGrid(paint,d.surface,slotGpu);
                if(!upload(c,slotGpu.grid,gridScratch.list.data(),gridScratch.list.size()*sizeof(std::uint32_t)))return false;
                slotGpu.version=d.version;
            }
            struct {std::uint32_t count[4];float clock[4];float grid[4];std::uint32_t cells[4];} cb{};
            cb.count[0]=d.count;cb.count[1]=d.holeCount;cb.count[3]=d.threshold;
            cb.count[2]=(flesh.usable?1u:0u)|(flesh.usable&&flesh.linearise?2u:0u)|(static_cast<std::uint32_t>(d.surface)<<2);
            cb.clock[0]=now;cb.clock[1]=depth.low;cb.clock[2]=depth.scale;cb.clock[3]=depth.skipScene?1.0f:0.0f;
            std::memcpy(cb.grid,slotGpu.origin,sizeof(cb.grid));std::memcpy(cb.cells,slotGpu.dims,sizeof(cb.cells));
            if(!upload(c,gpu.stains,&cb,sizeof(cb)))return false;
            ID3D11ShaderResourceView* paintViews[3]{slotGpu.markView,slotGpu.holeView,slotGpu.gridView};
            c->PSSetShaderResources(5,3,paintViews);
            const UINT stride=static_cast<UINT>(desc&0xF)*4,offset=at<std::uint32_t>(vertexHolder,kHolderOffset);
            c->IASetInputLayout(layout);
            ID3D11Buffer* streams[2]{vb,positions};const UINT strides[2]{stride,positionStride},offsets[2]{offset,positionOffset};
            c->IASetVertexBuffers(0,dynamic?2u:1u,streams,strides,offsets);
            c->IASetIndexBuffer(ib,DXGI_FORMAT_R16_UINT,at<std::uint32_t>(indexHolder,kHolderOffset));
            return true;
        }
        // One painted shape in the G-buffer pass: a cut's inside, then marks, then holes.
        bool drawShape(ID3D11DeviceContext* c,ID3D11Device* device,const DrawShape& d,const std::array<SlotData,kMaxShapes>& slotData,UINT instances,float now,
            DepthRange depth={}) {
            BoneRows rows{};
            if(!bindShape(c,device,d,slotData,now,false,rows,depth))return false;
            auto& trace=slotTraces[d.slot];
            // A cut shape's inside first, unlifted: it writes
            // depth, and a lift toward the camera would carry its skin
            // past the scene depth.
            if(d.cut&&pass.normal&&pass.emissive&&pass.motion&&pass.depth) {
                const float lift=rows[180*4];
                rows[180*4]=0.0f;
                if(upload(c,gpu.bones,rows.data(),sizeof(rows))) {
                    // It writes the depth the marks read: their view leaves first and comes back after.
                    ID3D11ShaderResourceView* noDepth[1]{};
                    c->PSSetShaderResources(kSceneDepthSlot,1,noDepth);
                    ID3D11RenderTargetView* six[6]{pass.targets[0],pass.normal,pass.targets[1],pass.targets[2],pass.emissive,pass.motion};
                    c->OMSetRenderTargets(6,six,pass.depth);
                    c->OMSetBlendState(gpu.interiorBlend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.interiorDepth,0);c->RSSetState(gpu.interiorRaster);
                    ID3D11ShaderResourceView* meat[1]{flesh.usable?flesh.meat:nullptr};
                    c->PSSetShaderResources(0,1,meat);c->PSSetSamplers(0,1,&gpu.fleshSampler);
                    c->PSSetShader(gpu.interiorPs,nullptr,0);
                    c->DrawIndexedInstanced(d.indexCount,instances,0,0,0);
                    ++interiorsDrawn;
                    c->OMSetRenderTargets(3,pass.targets,pass.readOnly);
                    c->PSSetShaderResources(kSceneDepthSlot,1,&pass.sceneDepth);
                    c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.depth,0);c->RSSetState(gpu.raster);
                    c->PSSetShader(gpu.ps,nullptr,0);
                }
                rows[180*4]=lift;
                if(!upload(c,gpu.bones,rows.data(),sizeof(rows)))return false;
            }
            // Marks multiply the skin first, then holes are cut through them.
            if(d.count)c->DrawIndexedInstanced(d.indexCount,instances,0,0,0);
            if(d.holeCount) {
                ID3D11ShaderResourceView* views[2]{flesh.usable?flesh.meat:nullptr,flesh.usable?flesh.collar:nullptr};
                c->PSSetShaderResources(0,2,views);c->PSSetSamplers(0,1,&gpu.fleshSampler);
                c->PSSetShader(gpu.holePs,nullptr,0);c->OMSetBlendState(gpu.holeBlend,nullptr,0xFFFFFFFF);
                c->DrawIndexedInstanced(d.indexCount,instances,0,0,0);
                c->PSSetShader(gpu.ps,nullptr,0);c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);
            }
            ++shapesDrawn;++trace.drawn;
            return true;
        }
        // Trace (item pixels): an item's marks drawn again, writing nothing,
        // once without the depth test and once without the scene depth test,
        // so the report tells marks off the drawn surface from a depth or
        // scene depth rejection. Leaves the marks' blend and depth states bound.
        void traceItem(ID3D11DeviceContext* c,ID3D11Device* device,const DrawShape& d,const std::array<SlotData,kMaxShapes>& slotData,UINT instances,float now,
            DepthRange depth,bool held) {
            c->OMSetBlendState(gpu.noWrite,nullptr,0xFFFFFFFF);
            c->OMSetDepthStencilState(gpu.noDepthTest,0);
            auto* cover=beginPixels(c,held?Counted::HeldCover:Counted::DroppedCover);
            (void)drawShape(c,device,d,slotData,instances,now,depth);
            endPixels(c,cover);
            c->OMSetDepthStencilState(gpu.depth,0);
            depth.skipScene=true;
            auto* noScene=beginPixels(c,held?Counted::HeldNoScene:Counted::DroppedNoScene);
            (void)drawShape(c,device,d,slotData,instances,now,depth);
            endPixels(c,noScene);
            c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);
        }

        // A texture's shader view, once the engine has made it (it streams in).
        ID3D11ShaderResourceView* viewOf(RE::NiTexture* texture) {
            if(!texture)return nullptr;
            const auto* renderer=*reinterpret_cast<void* const*>(reinterpret_cast<std::uintptr_t>(texture)+kRendererTexture);
            return renderer?*reinterpret_cast<ID3D11ShaderResourceView* const*>(renderer):nullptr;
        }
        // A view is used only if its vtable lies in d3d11.dll and it views a
        // 2D texture; whether it reads as sRGB decides the linearising.
        bool plausibleView(ID3D11ShaderResourceView* view,bool& srgb) {
            const auto table=*reinterpret_cast<const std::uintptr_t*>(view);
            const auto start=reinterpret_cast<std::uintptr_t>(d3d11Image.lpBaseOfDll);
            if(!start||table<start||table>=start+d3d11Image.SizeOfImage)return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{};view->GetDesc(&desc);
            if(desc.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D)return false;
            srgb=desc.Format==DXGI_FORMAT_BC1_UNORM_SRGB||desc.Format==DXGI_FORMAT_BC2_UNORM_SRGB||desc.Format==DXGI_FORMAT_BC3_UNORM_SRGB||
                desc.Format==DXGI_FORMAT_BC7_UNORM_SRGB||desc.Format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB||desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            return true;
        }
        bool guardedViews(ID3D11ShaderResourceView*& meat,ID3D11ShaderResourceView*& collar) {
            __try {meat=viewOf(meatShown.load(std::memory_order_acquire));collar=viewOf(collarShown.load(std::memory_order_acquire));return true;}
            __except(EXCEPTION_EXECUTE_HANDLER){meat=collar=nullptr;return false;}
        }
        bool guardedCheck(ID3D11ShaderResourceView* meat,ID3D11ShaderResourceView* collar,bool& meatSrgb,bool& collarSrgb) {
            __try {return plausibleView(meat,meatSrgb)&&plausibleView(collar,collarSrgb);}
            __except(EXCEPTION_EXECUTE_HANDLER){return false;}
        }
        void refreshFlesh() {
            ID3D11ShaderResourceView* meat{};ID3D11ShaderResourceView* collar{};
            (void)guardedViews(meat,collar);
            if(meat==flesh.meat&&collar==flesh.collar&&flesh.checked)return;
            flesh={meat,collar,true,false,false};
            if(!meat||!collar)return;
            bool meatSrgb{},collarSrgb{};
            flesh.usable=guardedCheck(meat,collar,meatSrgb,collarSrgb);
            flesh.linearise=!meatSrgb;
            if(flesh.usable)spdlog::info("Surface paint: wound cavities use the game's flesh textures ({})",meatSrgb?"sRGB":"linearised");
            else spdlog::warn("Surface paint: the flesh textures' views did not check out; cavities keep flat colours");
        }
        void paint() {
            ++calls;
            const auto& frame=snapshots[published.load(std::memory_order_acquire)];
            auto* c=at<ID3D11DeviceContext*>(reinterpret_cast<void*>(base+kContext),0);
            const bool stereoView=stereo();
            ID3D11RenderTargetView* targets[3]{};
            if(c) {
                targets[0]=colourView(stereoView?kAlbedoStereo:kAlbedoMono);
                targets[1]=colourView(stereoView?kMaterialStereo:kMaterialMono);
                targets[2]=colourView(stereoView?kSpecularStereo:kSpecularMono);
            }
            if(!targets[0]||!targets[1]||!targets[2]){++unresolved;return;}
            // Still the G-buffer: albedo at slot 0, material at 2, specular at 3.
            ID3D11RenderTargetView* bound[6]{};
            c->OMGetRenderTargets(6,bound,nullptr);
            const bool gbuffer=bound[0]==targets[0]&&bound[2]==targets[1]&&bound[3]==targets[2];
            // The normal target at slot 1, for the inside of cut shapes.
            auto* normal=colourView(stereoView?kNormalStereo:kNormalMono);
            pass.normal=normal&&bound[1]==normal?normal:nullptr;
            // Kept alive by the engine as its own targets; used only during this pass.
            pass.emissive=bound[4];pass.motion=bound[5];
            for(auto*& view:bound)release(view);
            if(!gbuffer){++unresolved;return;}
            const bool world=world_paint::pending();
            if(!frame.count&&!world)return;
            ID3D11Device* device{};c->GetDevice(&device);
            if(!device){++unresolved;return;}
            if(!gpu.tried&&!create(device))spdlog::error("Surface paint: creating its shaders and states failed; bodies are not painted");
            auto* depth=readOnlyDepth(stereoView);
            void* depthTarget=depthRecord(stereoView);
            pass.depth=depthTarget?at<ID3D11DepthStencilView*>(depthTarget,kWritableDepth):nullptr;pass.readOnly=depth;pass.sceneDepth=depthView(stereoView);
            pass.targets[0]=targets[0];pass.targets[1]=targets[1];pass.targets[2]=targets[2];
            ID3D11Buffer* camera[1]{};ID3D11Buffer* stereoFlag[1]{};
            c->VSGetConstantBuffers(12,1,camera);c->VSGetConstantBuffers(8,1,stereoFlag);
            const bool cameraBound=camera[0]&&stereoFlag[0];
            gbufferCamera=camera[0];
            release(camera[0]);release(stereoFlag[0]);
            if(gpu.ready&&depth&&pass.sceneDepth&&cameraBound) {
                ++painting;
                SavedState saved(c);
                const auto* renderer=reinterpret_cast<const std::uint8_t*>(base+kRenderer);
                const UINT instances=renderer[1]&&renderer[2]?2u:1u;
                GpuTimer& timer=timers[nextTimer];
                readTimer(c,timer);
                const bool timing=!timer.issued;
                if(timing){c->Begin(timer.disjoint);c->End(timer.at[0]);}
                if(world) {
                    // Blood on the world first, then the bodies' marks over it.
                    world_paint::Frame w{};
                    w.context=c;w.device=device;w.targets[0]=targets[0];w.targets[1]=targets[1];w.targets[2]=targets[2];
                    w.depth=depthView(stereoView);w.stereo=instances==2;
                    ID3D11Resource* resource{};targets[0]->GetResource(&resource);
                    if(resource) {
                        D3D11_TEXTURE2D_DESC desc{};static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
                        w.width=desc.Width;w.height=desc.Height;resource->Release();
                    }
                    c->GSSetShader(nullptr,nullptr,0);c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);
                    world_paint::render(w);
                    c->RSSetViewports(saved.viewportCount,saved.viewports);
                }
                if(timing)c->End(timer.at[1]);
                c->OMSetRenderTargets(3,targets,depth);
                c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.depth,0);c->RSSetState(gpu.raster);
                c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                c->VSSetShader(gpu.vs,nullptr,0);c->PSSetShader(gpu.ps,nullptr,0);
                c->GSSetShader(nullptr,nullptr,0);c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);
                ID3D11Buffer* ours[2]{gpu.bones,gpu.stains};
                c->VSSetConstantBuffers(10,2,ours);c->PSSetConstantBuffers(11,1,&gpu.stains);
                // Read beside the read-only DSV bound above; taken off again before
                // SavedState binds the engine's (writable) depth back.
                c->PSSetShaderResources(kSceneDepthSlot,1,&pass.sceneDepth);
                refreshFlesh();
                // The scene depth was written through the viewport's depth range: sceneBehind undoes it.
                D3D11_VIEWPORT viewport[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT viewports=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
                c->RSGetViewports(&viewports,viewport);
                const DepthRange range=viewports>0&&viewport[0].MaxDepth>viewport[0].MinDepth?
                    DepthRange{viewport[0].MinDepth,1.0f/(viewport[0].MaxDepth-viewport[0].MinDepth)}:DepthRange{};
                if(viewports>0){gbufferMinDepth=viewport[0].MinDepth;gbufferMaxDepth=viewport[0].MaxDepth;}
                for(std::uint32_t i=0;i<frame.count;++i)if(frame.shapes[i].hair==HairKind::None&&!frame.shapes[i].rigid)drawShape(c,device,frame.shapes[i],frame.slots,instances,frame.clock,range);
                // Items after the bodies, with the rigid VS, each under an
                // occlusion query whose pixels the report gives. The held
                // weapon is first-person geometry, painted right after the
                // engine draws it (drawHeld).
                bool rigidBound=false;
                for(std::uint32_t i=0;i<frame.count;++i) {
                    const auto& d=frame.shapes[i];
                    if(d.hair!=HairKind::None||!d.rigid||d.firstPerson)continue;
                    if(!rigidBound){c->VSSetShader(gpu.rigidVs,nullptr,0);rigidBound=true;}
                    auto* counting=beginPixels(c,Counted::Dropped);
                    if(drawShape(c,device,d,frame.slots,instances,frame.clock,range))++weaponShapesDrawn;
                    endPixels(c,counting);
                    traceItem(c,device,d,frame.slots,instances,frame.clock,range,false);
                }
                ID3D11ShaderResourceView* noDepth[1]{};
                c->PSSetShaderResources(kSceneDepthSlot,1,noDepth);
                if(timing){c->End(timer.at[2]);c->End(timer.disjoint);timer.issued=true;}
                nextTimer=(nextTimer+1)%timers.size();
            }else ++unresolved;
            device->Release();
        }
        void report() {
            const auto now=GetTickCount64();
            if(now-lastReport<5000)return;
            lastReport=now;
            if(!painting&&!unresolved&&!faults)return;
            const double samples=gpuSamples?static_cast<double>(gpuSamples):1.0;
            const auto took=[](Classed c){return classed[static_cast<std::size_t>(c)].exchange(0);};
            spdlog::info("SURFACE_PAINT frames={} painted={} shapesDrawn={} interiorsDrawn={} hairDrawn={} strandsDrawn={} hairPassed={} hairFaults={} hairSoaks={} hairSpeckles={} hairTrails={} hairSinges={} "
                "classed: skin={} nakedSkin={} cloth={} unowned={} power={} plate={} helmet={} handMarks={} weaponMarks={} weaponShapesDrawn={} weaponPassSkipped={} weaponPixels={} heldPixels={} "
                "shapesStale={} unresolved={} faults={} gpuWorld={:.3f}ms(max {:.3f}) gpuBodies={:.3f}ms(max {:.3f}) gpuSamples={}",
                calls,painting,shapesDrawn,interiorsDrawn,hairDrawn,strandsDrawn,hairPassed,hairFaults,hairSoaks.exchange(0),hairSpeckles.exchange(0),hairTrails.exchange(0),hairSinges.exchange(0),
                took(Classed::Skin),took(Classed::NakedSkin),took(Classed::Cloth),took(Classed::Unowned),took(Classed::Power),took(Classed::Plate),took(Classed::Helmet),
                handMarks.exchange(0),weaponMarks.exchange(0),weaponShapesDrawn,weaponPassSkipped,weaponPixels,heldPixels,
                shapesStale,unresolved,faults,worldGpu/samples,worldGpuPeak,bodiesGpu/samples,bodiesGpuPeak,gpuSamples);
            calls=painting=shapesDrawn=shapesStale=unresolved=interiorsDrawn=hairDrawn=strandsDrawn=hairPassed=hairFaults=0;weaponShapesDrawn=weaponPassSkipped=weaponPixels=heldPixels=0;worldGpu=worldGpuPeak=bodiesGpu=bodiesGpuPeak=0.0;gpuSamples=0;
            const auto& h=heldTrace;const auto offThread=heldOffThread.exchange(0);
            if(h.seen||offThread)
                spdlog::info("HELD_TRACE shape='{}' seen={} viaPass={} viaRecord={} offThread={} gbuffer={} writableDepth={} readOnlyDepth={} otherDepth={} noDepth={} camera={} sameCameraAsGBufferEnd={} "
                    "viewportDepth={:.4f}..{:.4f} firstPersonFlag={} movedSincePublish={:.3f} noObjectBuffer={}",h.name,h.seen,h.viaPass,h.viaRecord,offThread,h.gbuffer,h.writableDepth,h.readOnlyDepth,h.otherDepth,h.noDepth,
                    h.camera,h.sameCamera,h.minDepth,h.maxDepth,h.flag,h.moved,h.noObject);
            heldTrace=HeldTrace{};
            {
                const auto px=[](Counted k){return tracePixels[static_cast<std::size_t>(k)];};
                if(px(Counted::DroppedCover)||px(Counted::HeldCover)||px(Counted::DroppedNoScene)||px(Counted::HeldNoScene))
                    spdlog::info("ITEM_TRACE pixels: dropped={} cover={} noSceneTest={}; held={} cover={} noSceneTest={} worldCamera={}; gbufferViewportDepth={:.4f}..{:.4f}",
                        px(Counted::Dropped),px(Counted::DroppedCover),px(Counted::DroppedNoScene),px(Counted::Held),px(Counted::HeldCover),px(Counted::HeldNoScene),
                        px(Counted::HeldWorldCamera),gbufferMinDepth,gbufferMaxDepth);
                tracePixels={};
            }
            // Trace (scalp wounds): frame = not skinned this frame (not rendered);
            // dynamicStamp = a FaceGen shape's positions not refreshed this frame.
            for(auto& t:slotTraces) {
                if(t.drawn||t.missing||t.frame||t.format||t.dynamicStamp||t.buffers)
                    spdlog::info("PAINT_TRACE draws shape='{}' drawn={} frame={} dynamicStamp={} format={} missing={} buffers={}",
                        t.name,t.drawn,t.frame,t.dynamicStamp,t.format,t.missing,t.buffers);
                t=SlotTrace{};
            }
        }
        bool guardedPaint() {
            __try {paint();return true;}
            __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
        }
        // The thread that runs the paint pass, the one D3D11 context's thread.
        std::atomic<std::uint32_t> paintThread{};
        void gbufferEndHook(void* job) {
            paintThread.store(GetCurrentThreadId(),std::memory_order_relaxed);
            gbufferEnd(job);
            if(!guardedPaint())++faults;
            report();
        }

        // ---- Hair ----
        // A pass's geometry is drawn one of two ways: immediately, by
        // 1428909C0(pass, argument), or, for nearly every pass and every hair
        // shape seen, from its cached command record (the record replay
        // further down). Hair is painted right after either draw.
        // 1428909C0 draws the geometry at pass +0x18. Its seven sites, each reached through
        // what was there. The three in 142891AF0, 142891BB0 and 142891C20 call
        // it between the pass shader's SetupGeometry (+0x48) and
        // RestoreGeometry (+0x50), so the overlay's textures and targets are
        // still bound when it returns. The four in 142845820, 1428458A0 and
        // 14284AFE0 follow a shader setup called directly (142920DA0,
        // 1429214E0: a light's colour, radius and type into its constant
        // buffers) with no RestoreGeometry: deferred light volumes, never a
        // hair shape, hooked because the draw is the same function. Two of
        // them are tail jumps (rcx the pass and rdx the argument, set as at
        // the calls; the frame popped, so the jump enters the draw as a call
        // would, its return going to their caller): they stay jumps, and the
        // hook, entered by the jump, calls the draw and returns to that caller.
        constexpr std::uintptr_t kPassDraw=0x28909C0;
        enum class SiteKind : std::uint8_t {Call,Jump};
        struct PassDrawSite {std::uintptr_t rva;SiteKind kind;};
        constexpr std::array<PassDrawSite,7> kPassDrawSites{{{0x2891B77,SiteKind::Call},{0x2891BF8,SiteKind::Call},{0x2891C86,SiteKind::Call},
            {0x2845854,SiteKind::Call},{0x284588A,SiteKind::Jump},{0x28458D2,SiteKind::Jump},{0x284B31B,SiteKind::Call}}};
        constexpr std::size_t kPassGeometry=0x18;
        using PassDraw=void(*)(void*,void*);
        std::array<PassDraw,kPassDrawSites.size()> passDraws{};
        // What a site reaches: a call through hook_sites (the draw, or another
        // plugin's detour); a tail jump only as the engine wrote it (E9 to the
        // draw). Zero, logged with the site, when it does not verify.
        std::uintptr_t passDrawCallee(const PassDrawSite& site) {
            const auto at=base+site.rva;
            if(site.kind==SiteKind::Call) {
                const auto callee=hook_sites::callee(at,base+kPassDraw,"Surface paint");
                if(!callee)spdlog::error("Surface paint: the pass draw call at {:X} did not verify",site.rva);
                return callee;
            }
            if(*reinterpret_cast<const std::uint8_t*>(at)==0xE9&&rel32(at,1,5)==base+kPassDraw)return base+kPassDraw;
            spdlog::error("Surface paint: the pass draw tail jump at {:X} did not verify",site.rva);
            return 0;
        }
        // Cached record replay. 1428AA8D0(group, flag, context) walks a pass
        // group's batches: [group+0x08] the batch end indices (int32), +0x18
        // their count, +0x20 the records, [group]+0x3D0 the passes. A batch
        // whose first record is null draws passes[i] immediately (142891040,
        // which reaches 1428909C0); any other is replayed by 141D97AA0, which
        // binds each record's states, constant buffers and shader views and
        // draws it through one of four calls (141DA51E0 twice, 141DA4C40,
        // 141DA4FA0: DrawIndexed or DrawIndexedInstanced), leaving that state
        // bound. records[i] was built from passes[i] (both paths index the two
        // arrays alike), so a replayed record's geometry is passes[i] +0x18.
        // The group is taken at 1428AA8D0's three calls (in 1428AAB20,
        // 1428AABA0, 1428AABE0) and its arrays read at each of the four
        // draws, never as the replay starts: the replay first has its pass
        // list rebuild its cache when it changed (1428AAD50 on [group],
        // 1428B0C40), which can replace the records and batches. Records draw
        // in array order, so the lookup only moves forward. 141D97AA0's other
        // caller, 1428AAF00, has no reference in the image.
        constexpr std::uintptr_t kReplayGroup=0x28AA8D0;
        constexpr std::array<std::uintptr_t,3> kReplayGroupSites{0x28AAB61,0x28AABC7,0x28AAC0C};
        struct RecordDrawSite {std::uintptr_t rva,native;};
        constexpr std::array<RecordDrawSite,4> kRecordDrawSites{{{0x1D988FC,0x1DA51E0},{0x1D98913,0x1DA4C40},{0x1D98931,0x1DA51E0},{0x1D98948,0x1DA4FA0}}};
        constexpr std::size_t kGroupBatchEnds=0x08,kGroupBatches=0x18,kGroupRecords=0x20,kGroupPasses=0x3D0;
        using ReplayGroup=void(*)(void*,std::uintptr_t,void*);
        using RecordDraw=void(*)(void*,void*,void*);
        std::array<ReplayGroup,kReplayGroupSites.size()> replayGroups{};
        std::array<RecordDraw,kRecordDrawSites.size()> recordDraws{};
        // The group being replayed on the paint thread (written and read only
        // there, for the length of its replay call), the records array its
        // lookup last saw and how far its records have been drawn.
        struct Replay {void* group{};void* const* records{};std::uint32_t cursor{};};
        Replay replay{};
        struct GroupArrays {void* const* passes{};void* const* records{};std::uint32_t count{};};
        GroupArrays arraysOf(void* group) {
            const auto* g=static_cast<const std::byte*>(group);
            const void* owner=*reinterpret_cast<void* const*>(g);
            const auto* ends=*reinterpret_cast<const std::int32_t* const*>(g+kGroupBatchEnds);
            const auto batches=*reinterpret_cast<const std::uint32_t*>(g+kGroupBatches);
            auto* const* records=*reinterpret_cast<void* const* const*>(g+kGroupRecords);
            if(!owner||!ends||!batches||!records)return {};
            auto* const* passes=*reinterpret_cast<void* const* const*>(static_cast<const std::byte*>(owner)+kGroupPasses);
            const std::int32_t count=ends[batches-1];
            if(!passes||count<=0)return {};
            return {passes,records,static_cast<std::uint32_t>(count)};
        }
        // Whether the published frame holds hair or the held weapon, so other draws pass at once.
        std::atomic<bool> drawsWaiting{};bool hairHooked{};
        // One hair shape's blood, right after the engine drew it into the
        // G-buffer (albedo at 0, material at 2, specular at 3, as the paint
        // pass checks): an overlay's into the albedo, strands' into all three.
        // Its other draws (shadow and depth passes without a colour target)
        // are passed over.
        void drawHair(const DrawShape& d,const Snapshot& frame) {
            auto* c=at<ID3D11DeviceContext*>(reinterpret_cast<void*>(base+kContext),0);
            if(!c||!gpu.ready)return;
            const bool stereoView=stereo();
            ID3D11RenderTargetView* bound[4]{};ID3D11DepthStencilView* depth{};
            c->OMGetRenderTargets(4,bound,&depth);
            auto* albedo=colourView(stereoView?kAlbedoStereo:kAlbedoMono);
            ID3D11RenderTargetView* targets[3]{bound[0]};
            UINT count=1;
            bool scene=depth&&albedo&&bound[0]==albedo;
            if(d.hair==HairKind::Strands) {
                targets[1]=colourView(stereoView?kMaterialStereo:kMaterialMono);targets[2]=colourView(stereoView?kSpecularStereo:kSpecularMono);
                scene=scene&&targets[1]&&bound[2]==targets[1]&&targets[2]&&bound[3]==targets[2];
                count=3;
            }
            ID3D11Buffer* camera[1]{};ID3D11Buffer* stereoFlag[1]{};
            if(scene){c->VSGetConstantBuffers(12,1,camera);c->VSGetConstantBuffers(8,1,stereoFlag);scene=camera[0]&&stereoFlag[0];}
            release(camera[0]);release(stereoFlag[0]);
            ID3D11Device* device{};
            if(scene)c->GetDevice(&device);
            if(device) {
                SavedState saved(c);
                // Dual-source blending takes target 0 alone; strands write the G-buffer's three as the paint pass does.
                c->OMSetRenderTargets(count,targets,depth);
                c->OMSetBlendState(d.hair==HairKind::Strands?gpu.strandBlend:gpu.hairBlend,nullptr,0xFFFFFFFF);
                c->OMSetDepthStencilState(gpu.depth,0);c->RSSetState(gpu.raster);
                c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                c->VSSetShader(gpu.vs,nullptr,0);c->PSSetShader(d.hair==HairKind::Strands?gpu.strandPs:gpu.hairPs,nullptr,0);
                c->GSSetShader(nullptr,nullptr,0);c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);
                ID3D11Buffer* ours[2]{gpu.bones,gpu.stains};
                c->VSSetConstantBuffers(10,2,ours);c->PSSetConstantBuffers(11,1,&gpu.stains);
                BoneRows rows{};
                if(bindShape(c,device,d,frame.slots,frame.clock,true,rows)) {
                    const auto* renderer=reinterpret_cast<const std::uint8_t*>(base+kRenderer);
                    c->DrawIndexedInstanced(d.indexCount,renderer[1]&&renderer[2]?2u:1u,0,0,0);
                    ++(d.hair==HairKind::Strands?strandsDrawn:hairDrawn);
                }
            }else ++hairPassed;
            for(auto*& view:bound)release(view);
            release(depth);
            if(device)device->Release();
        }
        // One held weapon shape's blood, right after the engine's first-person
        // accumulator drew it into the G-buffer, with that draw's own camera
        // and stereo buffers (b12, b8) and viewport still bound: the
        // first-person pass has its own eye frustums and depth range, which a
        // redraw in the G-buffer end pass under the world camera cannot meet.
        // The held VS takes the transform from the engine's per-object buffer
        // (b2) as that draw left it, so the marks land where the engine drew
        // the shape; a buffer too small for its rows is not drawn over. The marks test the depth through the scene's
        // read-only view with the scene depth beside it, so only a draw with
        // the scene's own depth bound is painted; its viewport's depth range
        // is handed to sceneBehind. Other draws of the shape (shadow and
        // depth passes) are passed over.
        // Trace (held weapon): b2's rows 0-3 and 8-10 (eye 0) and b12's eye 0
        // view-projection (12-15) and origin (59) as bound at a held draw,
        // beside the shape's world, so the engine's transform can be compared
        // with the one composed from the world camera.
        void traceBuffers(ID3D11DeviceContext* c,ID3D11Buffer* object,ID3D11Buffer* camera,const DrawShape& d) {
            const auto now=GetTickCount64();
            if(now-lastBufferTrace<5000)return;
            lastBufferTrace=now;
            if(!traceStaging) {
                ID3D11Device* device{};c->GetDevice(&device);
                if(!device)return;
                D3D11_BUFFER_DESC desc{};desc.ByteWidth=2*1280;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                const auto made=device->CreateBuffer(&desc,nullptr,&traceStaging);device->Release();
                if(FAILED(made))return;
            }
            D3D11_BUFFER_DESC objectDesc{},cameraDesc{};object->GetDesc(&objectDesc);camera->GetDesc(&cameraDesc);
            const D3D11_BOX objectBox{0,0,0,std::min(objectDesc.ByteWidth,1280u),1,1},cameraBox{0,0,0,std::min(cameraDesc.ByteWidth,1280u),1,1};
            c->CopySubresourceRegion(traceStaging,0,0,0,0,object,0,&objectBox);
            c->CopySubresourceRegion(traceStaging,0,1280,0,0,camera,0,&cameraBox);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if(FAILED(c->Map(traceStaging,0,D3D11_MAP_READ,0,&mapped)))return;
            const auto* o=static_cast<const float*>(mapped.pData);const auto* k=o+320;
            const auto row=[](const float* r){return fmt::format("({:.4f},{:.4f},{:.4f},{:.4f})",r[0],r[1],r[2],r[3]);};
            const auto& w=d.shape->world;
            spdlog::info("HELD_TRACE buffers: b2 bytes={} wvp0={} {} {} {} world0={} {} {}; b12 bytes={} vp0={} {} {} {} origin0={}; shape world t=({:.2f},{:.2f},{:.2f}) r0=({:.4f},{:.4f},{:.4f}) s={:.3f}",
                objectDesc.ByteWidth,row(o),row(o+4),row(o+8),row(o+12),row(o+32),row(o+36),row(o+40),
                cameraDesc.ByteWidth,row(k+48),row(k+52),row(k+56),row(k+60),cameraDesc.ByteWidth>=60*16?row(k+236):std::string{},
                w.translate.x,w.translate.y,w.translate.z,w.rotate.entry[0][0],w.rotate.entry[0][1],w.rotate.entry[0][2],w.scale);
            c->Unmap(traceStaging,0);
        }
        void drawHeld(const DrawShape& d,const Snapshot& frame,bool viaRecord) {
            auto* c=at<ID3D11DeviceContext*>(reinterpret_cast<void*>(base+kContext),0);
            if(!c||!gpu.ready)return;
            auto& t=heldTrace;
            ++t.seen;++(viaRecord?t.viaRecord:t.viaPass);std::memcpy(t.name,d.name,sizeof(t.name));
            if(firstPersonGate)t.flag=at<std::uint8_t>(reinterpret_cast<void*>(base+kFirstPersonInWorld),0);
            const auto& at3=d.shape->world.translate;
            t.moved=std::max(t.moved,std::sqrt((at3.x-d.publishedAt.x)*(at3.x-d.publishedAt.x)+(at3.y-d.publishedAt.y)*(at3.y-d.publishedAt.y)+(at3.z-d.publishedAt.z)*(at3.z-d.publishedAt.z)));
            const bool stereoView=stereo();
            ID3D11RenderTargetView* bound[4]{};ID3D11DepthStencilView* depth{};
            c->OMGetRenderTargets(4,bound,&depth);
            ID3D11RenderTargetView* targets[3]{colourView(stereoView?kAlbedoStereo:kAlbedoMono),colourView(stereoView?kMaterialStereo:kMaterialMono),
                colourView(stereoView?kSpecularStereo:kSpecularMono)};
            const bool gbuffer=targets[0]&&targets[1]&&targets[2]&&bound[0]==targets[0]&&bound[2]==targets[1]&&bound[3]==targets[2];
            void* record=depthRecord(stereoView);
            auto* writable=record?at<ID3D11DepthStencilView*>(record,kWritableDepth):nullptr;
            auto* readOnly=readOnlyDepth(stereoView);auto* sceneDepth=depthView(stereoView);
            const bool sceneDepthBound=depth&&(depth==writable||depth==readOnly);
            if(gbuffer)++t.gbuffer;
            ++(!depth?t.noDepth:depth==writable?t.writableDepth:depth==readOnly?t.readOnlyDepth:t.otherDepth);
            ID3D11Buffer* camera[1]{};ID3D11Buffer* stereoFlag[1]{};
            c->VSGetConstantBuffers(12,1,camera);c->VSGetConstantBuffers(8,1,stereoFlag);
            // The engine's per-object buffer (b2): the held VS reads its 14 rows.
            ID3D11Buffer* object[1]{};
            c->VSGetConstantBuffers(2,1,object);
            D3D11_BUFFER_DESC objectDesc{};
            if(object[0])object[0]->GetDesc(&objectDesc);
            const bool objectBound=object[0]&&objectDesc.ByteWidth>=14*16;
            if(!objectBound)++t.noObject;
            const bool cameraBound=camera[0]&&stereoFlag[0]&&objectBound;
            if(cameraBound)++t.camera;
            if(camera[0]&&camera[0]==gbufferCamera)++t.sameCamera;
            if(cameraBound)traceBuffers(c,object[0],camera[0],d);
            release(camera[0]);release(stereoFlag[0]);release(object[0]);
            D3D11_VIEWPORT viewport[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT viewports=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            c->RSGetViewports(&viewports,viewport);
            const bool range=viewports>0&&viewport[0].MaxDepth>viewport[0].MinDepth;
            if(viewports>0){t.minDepth=viewport[0].MinDepth;t.maxDepth=viewport[0].MaxDepth;}
            ID3D11Device* device{};
            if(gbuffer&&sceneDepthBound&&cameraBound&&range&&readOnly&&sceneDepth)c->GetDevice(&device);
            if(device) {
                SavedState saved(c);
                c->OMSetRenderTargets(3,targets,readOnly);
                c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.depth,0);c->RSSetState(gpu.raster);
                c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                c->VSSetShader(gpu.heldVs,nullptr,0);c->PSSetShader(gpu.ps,nullptr,0);
                c->GSSetShader(nullptr,nullptr,0);c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);
                ID3D11Buffer* ours[2]{gpu.bones,gpu.stains};
                c->VSSetConstantBuffers(10,2,ours);c->PSSetConstantBuffers(11,1,&gpu.stains);
                c->PSSetShaderResources(kSceneDepthSlot,1,&sceneDepth);
                const auto* renderer=reinterpret_cast<const std::uint8_t*>(base+kRenderer);
                const UINT eyes=renderer[1]&&renderer[2]?2u:1u;
                const DepthRange heldRange{viewport[0].MinDepth,1.0f/(viewport[0].MaxDepth-viewport[0].MinDepth)};
                auto* counting=beginPixels(c,Counted::Held);
                if(drawShape(c,device,d,frame.slots,eyes,frame.clock,heldRange))++weaponShapesDrawn;
                endPixels(c,counting);
                traceItem(c,device,d,frame.slots,eyes,frame.clock,heldRange,true);
                {
                    // Trace: the same marks from the world camera and the shape's world.
                    c->OMSetBlendState(gpu.noWrite,nullptr,0xFFFFFFFF);c->VSSetShader(gpu.rigidVs,nullptr,0);
                    auto* world=beginPixels(c,Counted::HeldWorldCamera);
                    (void)drawShape(c,device,d,frame.slots,eyes,frame.clock,heldRange);
                    endPixels(c,world);
                    c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);
                }
                // The depth's view leaves before the engine's writable depth goes back.
                ID3D11ShaderResourceView* noDepth[1]{};
                c->PSSetShaderResources(kSceneDepthSlot,1,noDepth);
            }else ++weaponPassSkipped;
            for(auto*& view:bound)release(view);
            release(depth);
            if(device)device->Release();
        }
        // The geometry the engine has just drawn: a published hair or held
        // weapon shape's blood goes over it.
        void afterGeometryDraw(const void* geometry,bool viaRecord) {
            const auto& frame=snapshots[published.load(std::memory_order_acquire)];
            for(std::uint32_t i=0;i<frame.hairCount;++i) {
                const auto& d=frame.shapes[frame.hair[i]];
                if(d.shape==geometry){drawHair(d,frame);return;}
            }
            for(std::uint32_t i=0;i<frame.heldCount;++i) {
                const auto& d=frame.shapes[frame.held[i]];
                if(d.shape==geometry){drawHeld(d,frame,viaRecord);return;}
            }
        }
        void afterPassDraw(void* renderPass) {
            const auto* geometry=*reinterpret_cast<void* const*>(static_cast<std::byte*>(renderPass)+kPassGeometry);
            if(GetCurrentThreadId()!=paintThread.load(std::memory_order_relaxed)) {
                // Trace: a held weapon shape drawn on another thread.
                const auto& frame=snapshots[published.load(std::memory_order_acquire)];
                for(std::uint32_t i=0;i<frame.heldCount;++i)if(frame.shapes[frame.held[i]].shape==geometry)heldOffThread.fetch_add(1,std::memory_order_relaxed);
                return;
            }
            afterGeometryDraw(geometry,false);
        }
        bool guardedAfterPassDraw(void* renderPass) {
            __try {afterPassDraw(renderPass);return true;}
            __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
        }
        // A replayed record's pass, found from where the last one was.
        void afterRecordDraw(const void* record) {
            const GroupArrays now=arraysOf(replay.group);
            if(!now.records)return;
            if(now.records!=replay.records){replay.records=now.records;replay.cursor=0;}
            std::uint32_t i=replay.cursor;
            while(i<now.count&&now.records[i]!=record)++i;
            if(i>=now.count)return;
            replay.cursor=i+1;
            afterGeometryDraw(*reinterpret_cast<void* const*>(static_cast<const std::byte*>(now.passes[i])+kPassGeometry),true);
        }
        bool guardedAfterRecordDraw(const void* record) {
            __try {afterRecordDraw(record);return true;}
            __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
        }
        // Entered by a site's call or tail jump alike: it draws, then returns
        // where the draw itself would have.
        template<std::size_t N> void passDraw(void* renderPass,void* argument) {
            passDraws[N](renderPass,argument);
            if(drawsWaiting.load(std::memory_order_relaxed)&&renderPass&&!guardedAfterPassDraw(renderPass))++hairFaults;
        }
        // At 1428AA8D0's calls: the group its record draws come from.
        template<std::size_t N> void replayGroup(void* group,std::uintptr_t flag,void* context) {
            if(GetCurrentThreadId()!=paintThread.load(std::memory_order_relaxed)){replayGroups[N](group,flag,context);return;}
            const Replay outer=replay;
            replay=Replay{group};
            replayGroups[N](group,flag,context);
            replay=outer;
        }
        template<std::size_t N> void recordDraw(void* renderer,void* record,void* state) {
            recordDraws[N](renderer,record,state);
            if(!drawsWaiting.load(std::memory_order_relaxed)||!record||GetCurrentThreadId()!=paintThread.load(std::memory_order_relaxed)||!replay.group)return;
            if(!guardedAfterRecordDraw(record))++hairFaults;
        }
        template<std::size_t... N> std::array<std::uintptr_t,sizeof...(N)> passDrawHooks(std::index_sequence<N...>) {
            return {reinterpret_cast<std::uintptr_t>(&passDraw<N>)...};
        }
        template<std::size_t... N> std::array<std::uintptr_t,sizeof...(N)> replayGroupHooks(std::index_sequence<N...>) {
            return {reinterpret_cast<std::uintptr_t>(&replayGroup<N>)...};
        }
        template<std::size_t... N> std::array<std::uintptr_t,sizeof...(N)> recordDrawHooks(std::index_sequence<N...>) {
            return {reinterpret_cast<std::uintptr_t>(&recordDraw<N>)...};
        }
        bool compile(const char* source,std::size_t length,const char* name,const char* target,ID3DBlob*& code) {
            ID3DBlob* errors{};
            // Pixel shaders share blood's ageing (kBloodAgeing), the paint
            // constant buffer and helpers (kPaintCommon) and the openings'
            // surround (kPaintSurround); what a shader does not call compiles out.
            std::string text=target[0]=='p'?std::string(kBloodAgeing)+kPaintCommon+kPaintSurround:std::string();
            text.append(source,length);
            const HRESULT result=D3DCompile(text.data(),text.size(),name,nullptr,nullptr,"main",target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
            if(FAILED(result)) {
                spdlog::error("Surface paint: {} did not compile: {}",name,errors?static_cast<const char*>(errors->GetBufferPointer()):"no message");
                release(errors);return false;
            }
            release(errors);return true;
        }
    }

    bool install() noexcept {
        try {
            base=REL::Module::get().base();
            const auto callee=hook_sites::slotCallee(base+kGBufferEndSlot,base+kGBufferEndCall,"Surface paint");
            const bool valid=callee&&bytesAt(kGBufferEndQueue,kQueueBytes.data(),kQueueBytes.size())&&
                rel32(base+kGBufferEndQueue,3,7)==base+kGBufferEndSlot-0x10&&
                bytesAt(kGBufferEndCall,kThunkBytes.data(),kThunkBytes.size())&&
                // MOV [rip+disp],RAX to the context global.
                bytesAt(kContextWrite,std::array<std::uint8_t,3>{0x48,0x89,0x05}.data(),3)&&rel32(base+kContextWrite,3,7)==base+kContext&&
                // LEA RAX,[rip+disp] to the Renderer.
                bytesAt(kRendererLea,std::array<std::uint8_t,3>{0x48,0x8D,0x05}.data(),3)&&rel32(base+kRendererLea,3,7)==base+kRenderer&&
                // MOV RAX,[rip+disp] from the RendererData global.
                bytesAt(kRendererDataRead,std::array<std::uint8_t,3>{0x48,0x8B,0x05}.data(),3)&&rel32(base+kRendererDataRead,3,7)==base+kRendererData&&
                bytesAt(kColourMapRead,kColourMapBytes.data(),kColourMapBytes.size())&&
                bytesAt(kDepthMapRead,kDepthMapBytes.data(),kDepthMapBytes.size())&&
                hook_sites::callable(base+kSelector,kSelectorBytes);
            if(!valid){spdlog::error("Surface paint binary preflight failed; surface paint is off");return false;}
            if(!compile(kVertexShader,sizeof(kVertexShader)-1,"SCISSORS paint VS","vs_5_0",vertexCode)||
                !compile(kRigidVertexShader,sizeof(kRigidVertexShader)-1,"SCISSORS rigid paint VS","vs_5_0",rigidCode)||
                !compile(kHeldVertexShader,sizeof(kHeldVertexShader)-1,"SCISSORS held paint VS","vs_5_0",heldCode)||
                !compile(kPixelShader,sizeof(kPixelShader)-1,"SCISSORS paint PS","ps_5_0",pixelCode)||
                !compile(kHoleShader,sizeof(kHoleShader)-1,"SCISSORS hole PS","ps_5_0",holeCode)||
                !compile(kInteriorShader,sizeof(kInteriorShader)-1,"SCISSORS interior PS","ps_5_0",interiorCode)||
                !compile(kHairShader,sizeof(kHairShader)-1,"SCISSORS hair PS","ps_5_0",hairCode)||
                !compile(kStrandShader,sizeof(kStrandShader)-1,"SCISSORS strand PS","ps_5_0",strandCode))return false;
            dynamicShapes=bytesAt(kDynamicBind+0x1A,kStampBytes.data(),kStampBytes.size())&&bytesAt(kDynamicBind+0x84,kBufferBytes.data(),kBufferBytes.size())&&
                bytesAt(kDynamicBind+0xC8,kOffsetBytes.data(),kOffsetBytes.size())&&bytesAt(kDynamicBind+0xEB,kBindBufferBytes.data(),kBindBufferBytes.size());
            if(!dynamicShapes)spdlog::error("Surface paint: the dynamic shape stream did not verify; heads are not painted");
            // CMP byte [rip+disp],0 in the depth range setup, and MOV [rip+disp],CL; RET, its setter.
            firstPersonGate=bytesAt(kFirstPersonInWorldRead,std::array<std::uint8_t,2>{0x80,0x3D}.data(),2)&&
                rel32(base+kFirstPersonInWorldRead,2,7)==base+kFirstPersonInWorld&&at<std::uint8_t>(reinterpret_cast<void*>(base+kFirstPersonInWorldRead),6)==0&&
                bytesAt(kFirstPersonInWorldSet,std::array<std::uint8_t,2>{0x88,0x0D}.data(),2)&&rel32(base+kFirstPersonInWorldSet,2,6)==base+kFirstPersonInWorld&&
                at<std::uint8_t>(reinterpret_cast<void*>(base+kFirstPersonInWorldSet),6)==0xC3;
            if(!firstPersonGate)spdlog::error("Surface paint: the first-person-in-world flag did not verify; the held weapon is not painted");
            gbufferEnd=reinterpret_cast<DoCall>(callee);
            selector=reinterpret_cast<Selector>(base+kSelector);
            const auto hook=reinterpret_cast<std::uintptr_t>(&gbufferEndHook);
            REL::safe_write(base+kGBufferEndSlot,&hook,sizeof(hook));
            spdlog::info("Surface paint: G-buffer end hook installed");
            // Hair: every pass-draw site and every record replay site, or none
            // (hair drawn through a site left out would hide its blood again).
            std::array<std::uintptr_t,kPassDrawSites.size()> callees{};
            std::array<std::uintptr_t,kReplayGroupSites.size()> groupCallees{};
            std::array<std::uintptr_t,kRecordDrawSites.size()> recordCallees{};
            bool sites=true;
            for(std::size_t i=0;i<kPassDrawSites.size();++i)sites=(callees[i]=passDrawCallee(kPassDrawSites[i]))!=0&&sites;
            for(std::size_t i=0;i<kReplayGroupSites.size();++i) {
                groupCallees[i]=hook_sites::callee(base+kReplayGroupSites[i],base+kReplayGroup,"Surface paint");
                if(!groupCallees[i]){spdlog::error("Surface paint: the pass group replay call at {:X} did not verify",kReplayGroupSites[i]);sites=false;}
            }
            for(std::size_t i=0;i<kRecordDrawSites.size();++i) {
                recordCallees[i]=hook_sites::callee(base+kRecordDrawSites[i].rva,base+kRecordDrawSites[i].native,"Surface paint");
                if(!recordCallees[i]){spdlog::error("Surface paint: the record draw call at {:X} did not verify",kRecordDrawSites[i].rva);sites=false;}
            }
            if(sites) {
                const auto hooks=passDrawHooks(std::make_index_sequence<kPassDrawSites.size()>{});
                const auto groupHooks=replayGroupHooks(std::make_index_sequence<kReplayGroupSites.size()>{});
                const auto recordHooks=recordDrawHooks(std::make_index_sequence<kRecordDrawSites.size()>{});
                for(std::size_t i=0;i<kPassDrawSites.size();++i)passDraws[i]=reinterpret_cast<PassDraw>(callees[i]);
                for(std::size_t i=0;i<kReplayGroupSites.size();++i)replayGroups[i]=reinterpret_cast<ReplayGroup>(groupCallees[i]);
                for(std::size_t i=0;i<kRecordDrawSites.size();++i)recordDraws[i]=reinterpret_cast<RecordDraw>(recordCallees[i]);
                auto& trampoline=F4SE::GetTrampoline();
                for(std::size_t i=0;i<kPassDrawSites.size();++i) {
                    const auto at=base+kPassDrawSites[i].rva;
                    if(kPassDrawSites[i].kind==SiteKind::Call)trampoline.write_call<5>(at,hooks[i]);
                    else trampoline.write_branch<5>(at,hooks[i]);
                }
                for(std::size_t i=0;i<kReplayGroupSites.size();++i)trampoline.write_call<5>(base+kReplayGroupSites[i],groupHooks[i]);
                for(std::size_t i=0;i<kRecordDrawSites.size();++i)trampoline.write_call<5>(base+kRecordDrawSites[i].rva,recordHooks[i]);
                FlushInstructionCache(GetCurrentProcess(),nullptr,0);
                hairHooked=true;
                spdlog::info("Surface paint: pass draw and record replay hooks installed; hair takes blood");
            }else spdlog::error("Surface paint: no hair draw hook installed; hair hides the blood under it");
            return true;
        }catch(...){spdlog::error("Surface paint preflight failed; surface paint is off");return false;}
    }
    bool installed() noexcept {return gbufferEnd!=nullptr;}

    void loadFlesh() noexcept {
        try {
            if(!gbufferEnd||meatTexture)return;
            d3d11=GetModuleHandleW(L"d3d11.dll");
            if(!d3d11||!GetModuleInformation(GetCurrentProcess(),d3d11,&d3d11Image,sizeof(d3d11Image))){spdlog::warn("Surface paint: d3d11.dll not found; cavities keep flat colours");return;}
            auto* data=RE::TESDataHandler::GetSingleton();
            auto* meatSet=data?data->LookupForm<RE::BGSTextureSet>(kMeatSet,"Fallout4.esm"):nullptr;
            auto* collarSet=data?data->LookupForm<RE::BGSTextureSet>(kCollarSet,"Fallout4.esm"):nullptr;
            if(!meatSet||!collarSet){spdlog::warn("Surface paint: the meat cap texture sets are missing; cavities keep flat colours");return;}
            using GetTexture=void(*)(RE::BSTextureSet*,std::uint32_t,RE::NiPointer<RE::NiTexture>*,bool);
            const auto load=[&](RE::BGSTextureSet* form,RE::NiPointer<RE::NiTexture>& out)->bool {
                auto* set=static_cast<RE::BSTextureSet*>(form);
                const auto slot=(*reinterpret_cast<std::uintptr_t* const*>(set))[kGetTextureSlot];
                if(slot!=base+kGetTexture)return false;
                reinterpret_cast<GetTexture>(slot)(set,static_cast<std::uint32_t>(RE::BSShaderProperty::TextureTypeEnum::kBase),&out,true);
                return static_cast<bool>(out);
            };
            if(!load(meatSet,meatTexture)||!load(collarSet,collarTexture)) {
                meatTexture.reset();collarTexture.reset();
                spdlog::warn("Surface paint: the texture set's loader did not verify or loaded nothing; cavities keep flat colours");return;
            }
            meatShown.store(meatTexture.get(),std::memory_order_release);collarShown.store(collarTexture.get(),std::memory_order_release);
            spdlog::info("Surface paint: the game's meat cap and collar textures requested for wound cavities");
        }catch(...){spdlog::error("Surface paint: loading the flesh textures failed; cavities keep flat colours");}
    }

    namespace {
        // The shape's paint, made on its first mark; the shape painted
        // longest ago gives way when every slot is taken.
        // A hair overlay's material texture offset and scale (BSShaderMaterial
        // +0x0C and +0x14: its constructor 14282E0C0 sets the scale to 1, its
        // CopyMembers 14282E2B0 copies both pairs), through its lighting
        // shader property (+0x178) and that property's material (+0x58).
        // False when they cannot be read or are not plausible.
        bool textureTransform(RE::NiAVObject* shape,float (&uv)[4]) {
            void* shader=at<void*>(shape,0x178);
            void* material=shader?at<void*>(shader,0x58):nullptr;
            if(!material)return false;
            std::memcpy(uv,static_cast<std::byte*>(material)+0x0C,sizeof(float)*4);
            for(const float v:uv)if(!std::isfinite(v)||std::fabs(v)>64.0f)return false;
            return std::fabs(uv[2])>1e-4f&&std::fabs(uv[3])>1e-4f;
        }
        // An alpha tested shape's threshold, of 255: NiAlphaProperty (geometry
        // +0x170) +0x2A, beside its flags at +0x28 (its factory 141C2A910
        // writes both, its clone 141C2A670 copies both).
        std::uint32_t alphaThreshold(RE::NiAVObject* shape) {
            void* alpha=at<void*>(shape,0x170);
            return alpha?at<std::uint8_t>(alpha,0x2A):0u;
        }
        // ---- What blood does on a shape (SurfaceClass) ----
        // The material cannot tell cloth from armour: across the vanilla BGSMs
        // of outfits, leathers, combat, metal, synth, raider and power armour
        // (DOCS_STORAGE/SCISSORS/26-11-2026/W5_materials) specular colour,
        // strength and smoothness are 1 almost everywhere (the real values are
        // per texel, in the _s map), and environment mapping is on for vault
        // suits, raider and road leathers as for every plate. The worn item
        // can: Fallout 4's layering puts armour plates in the [A] torso, arm
        // and leg slots (41-45, biped entries 11-15) and clothing in the body
        // slot (33, entry 3) and the under-armour slots; an outfit that takes
        // [A] slots to block armour (Hancock's, BOD2 0xF808) also takes 33,
        // while every plate checked (combat, leather, synth torso, BOD2 0x800)
        // takes its [A] slot alone. Leather armour pieces are plates by that
        // rule and hard: boiled, lacquered and studded leather sheds blood as
        // plates do; leather jackets and coats are outfits and absorbent.
        // Power armour pieces and frames carry ArmorTypePower. Helmets share
        // their slots with hats, so only the plate families' helmet keywords
        // (ma_armor_Combat_Helmet, _Metal_, _Synth_) make one hard.
        // The shape's item is the biped entry whose attached model (partClone)
        // holds it, the BIPOBJECT owner and clone contract the melee bridge
        // and corpse equipment read. An item the actor does not carry is his
        // skin (the race's or his own naked body: a creature, a super mutant),
        // which bleeds as skin always did.
        constexpr std::uint32_t kArmorTypePower=0x0004D8A1;
        constexpr std::array<std::uint32_t,3> kPlateHelmets{0x0019B812,0x002267E2,0x0019D3E7};
        constexpr std::size_t kBodySlot=3,kPlateFirst=11,kPlateLast=15;
        SurfaceClass classOf(Classed reason) {
            switch(reason) {
            case Classed::Skin:case Classed::NakedSkin:return SurfaceClass::Skin;
            case Classed::Power:case Classed::Plate:case Classed::Helmet:return SurfaceClass::Hard;
            default:return SurfaceClass::Absorbent;
            }
        }
        bool carried(RE::Actor& actor,const RE::TESForm* item) {
            const auto* list=actor.inventoryList;
            if(!list)return false;
            for(const auto& entry:list->data)if(entry.object==item)return true;
            return false;
        }
        Classed reasonOf(RE::Actor& actor,RE::NiAVObject* shape) {
            if(!shape||decals::hair(shape)||decals::bareSkin(shape))return Classed::Skin;
            const auto biped=actor.GetBiped();
            if(!biped) {
                static bool logged=false;
                if(!logged){logged=true;spdlog::warn("Surface paint: an actor without biped data; his clothing and armour take blood as cloth");}
                return Classed::Unowned;
            }
            const RE::TESObjectARMO* armor=nullptr;
            for(const auto& part:biped->object)
                if(part.parent.object&&physical_melee::withinEquipmentTree(shape,part.partClone.get())){armor=part.parent.object->As<RE::TESObjectARMO>();break;}
            if(!armor)return Classed::Unowned;
            if(armor->HasKeywordID(kArmorTypePower))return Classed::Power;
            const auto holds=[&](std::size_t slot){return biped->object[slot].parent.object==armor;};
            bool plate=false;
            for(std::size_t slot=kPlateFirst;slot<=kPlateLast;++slot)plate=plate||holds(slot);
            if(plate&&!holds(kBodySlot))return Classed::Plate;
            for(const auto keyword:kPlateHelmets)if(armor->HasKeywordID(keyword))return Classed::Helmet;
            return carried(actor,armor)?Classed::Cloth:Classed::NakedSkin;
        }
        // A slot's class, counted for the report.
        SurfaceClass classOf(RE::Actor& actor,RE::NiAVObject* shape) {
            const Classed reason=reasonOf(actor,shape);
            ++classed[static_cast<std::size_t>(reason)];
            return classOf(reason);
        }
        // A free slot for a new shape, or the one to give up (archived, then
        // cleared). The player's paint holds at most kPlayerSlots slots: at
        // that share a new player shape gives up his own least recently
        // touched one; under it, and for every NPC shape, a full table gives
        // up the least recently touched NPC slot, never one of his. NPC
        // shapes keep the other 48 slots whatever he holds.
        Painted* takeSlot(bool player) {
            std::size_t held{};
            for(const auto& p:painted)if(p.shape&&p.player())++held;
            const bool ownShare=player&&held>=kPlayerSlots;
            if(!ownShare)for(auto& p:painted)if(!p.shape)return &p;
            Painted* slot=nullptr;
            for(auto& p:painted)if(p.shape&&p.player()==ownShare&&(!slot||p.touched<slot->touched))slot=&p;
            archiveOf(*slot);
            *slot=Painted{};
            return slot;
        }
        // An actor's body 3D. The player's is his third-person 3D (FRIK's body:
        // his hands, gloves and sleeves): in VR his Get3D() is the first-person
        // skeleton, which holds the weapon and the Pip-Boy but no body.
        RE::NiAVObject* bodyOf(RE::Actor& actor) {
            return actor.GetFormID()==kPlayerForm?actor.Get3D(false):actor.Get3D();
        }
        Painted* slotFor(RE::Actor& actor,RE::NiAVObject* shape) {
            Painted* slot=nullptr;
            for(auto& p:painted)if(p.shape.get()==shape){slot=&p;break;}
            if(!slot)slot=takeSlot(actor.GetFormID()==kPlayerForm);
            if(!slot->shape) {
                slot->shape.reset(shape);slot->actor=actor.GetFormID();slot->hair=hairKindOf(shape);slot->surface=classOf(actor,shape);
                slot->name=shape->name.c_str()?shape->name.c_str():"";slot->triangles=trianglesOf(shape);
                // The paint this shape had before it left the scene.
                for(std::size_t i=0;i<archive.size();++i)
                    if(same(archive[i],slot->actor,slot->name,slot->triangles)){adopt(*slot,archive[i]);archive.erase(archive.begin()+static_cast<std::ptrdiff_t>(i));break;}
            }
            slot->touched=++paintClock;changed(*slot);
            return slot;
        }

        // ---- Items (game thread) ----
        // held: the key and first-person Weapon node weapon_blood last gave.
        ItemKey heldKey{};RE::NiPointer<RE::NiAVObject> heldRoot;
        bool sameItem(const Stored& s,const ItemKey& key,const std::string& name,std::uint32_t triangles) {
            return s.item==key&&s.triangles==triangles&&s.name==name;
        }
        // Where an item's 3D is now: the held weapon's Weapon node, or a
        // dropped reference's own 3D (its base must be the item's weapon);
        // nothing for an item in a container.
        RE::NiAVObject* itemRoot(const ItemKey& key) {
            if(!key.valid())return nullptr;
            if(key==heldKey)return heldRoot.get();
            if(key.unique||key.owner==kPlayerForm)return nullptr;
            auto* form=RE::TESForm::GetFormByID(key.owner);
            auto* reference=form?form->As<RE::TESObjectREFR>():nullptr;
            if(!reference||reference->IsDeleted()||reference->IsDisabled())return nullptr;
            const auto* object=reference->GetObjectReference();
            if(!object||object->GetFormID()!=key.weapon)return nullptr;
            return reference->Get3D();
        }
        // A rigid shape the engine draws from stored positions: a BSTriShape
        // with no skin, no alpha property and its positions in its own records.
        constexpr std::size_t kAlphaProperty=0x170,kVertexDesc=0x190;
        bool rigidShape(RE::NiAVObject* object) {
            if(!object||!object->IsTriShape()||at<void*>(object,kSkin)||at<void*>(object,kAlphaProperty))return false;
            if(at<std::uint8_t>(object,kShapeType)==kDynamicType)return false;
            const auto desc=at<std::uint64_t>(object,kVertexDesc);
            return (desc&kHasPosition)&&!(desc&kSkinned)&&at<void*>(object,kGeometryRendererData);
        }
        // Whether shape hangs under root (and nothing on the way is hidden).
        bool under(RE::NiAVObject* shape,RE::NiAVObject* root) {
            int hops=0;
            for(RE::NiAVObject* node=shape;node&&hops<32;node=node->parent,++hops) {
                if(node->GetAppCulled())return false;
                if(node==root)return true;
            }
            return false;
        }
        bool playerShareFull() {
            std::size_t held{};
            for(const auto& p:painted)if(p.shape&&p.player())++held;
            return held>=kPlayerSlots;
        }
        // The slot of an item's shape: its own, or a new one (the item's kept
        // paint of the shape adopted). Null when the shape is another item's.
        Painted* itemSlotFor(const ItemKey& key,RE::NiAVObject* shape) {
            for(auto& p:painted)if(p.shape.get()==shape) {
                if(p.item!=key)return nullptr;
                p.touched=++paintClock;changed(p);return &p;
            }
            Painted* slot=takeSlot(true);
            slot->shape.reset(shape);slot->item=key;slot->rigid=true;slot->surface=SurfaceClass::Hard;
            slot->name=shape->name.c_str()?shape->name.c_str():"";slot->triangles=trianglesOf(shape);
            for(std::size_t i=0;i<itemArchive.size();++i)
                if(sameItem(itemArchive[i],key,slot->name,slot->triangles)){adopt(*slot,itemArchive[i]);itemArchive.erase(itemArchive.begin()+static_cast<std::ptrdiff_t>(i));break;}
            slot->touched=++paintClock;changed(*slot);
            return slot;
        }
        // A shape's frame in root's, composed from the local transforms between
        // them. The held weapon's Weapon node is placed by ROCK during the
        // frame, and its world can run ahead of the worlds the engine has
        // carried down to its shapes: the two worlds put a strike 40-50 units
        // off the blade it struck, while the locals always agree.
        bool shapeInRoot(RE::NiAVObject* root,RE::NiAVObject* shape,RE::NiTransform& out) {
            RE::NiTransform t=shape->local;
            int hops=0;
            for(RE::NiAVObject* node=shape->parent;node&&hops<32;node=node->parent,++hops) {
                if(node==root){out=t;return true;}
                t=rock::transform_math::composeTransforms(node->local,t);
            }
            return false;
        }
        // A rigid shape near a segment, with the segment and reach in its vertex frame.
        struct RigidHit {RE::NiAVObject* shape{};RE::NiPoint3 from{},to{};float reach{};};
        // Every rigid shape under root whose model bound reaches the segment
        // within reach (all in root's frame).
        void rigidNear(RE::NiAVObject* root,const RE::NiPoint3& from,const RE::NiPoint3& to,float reach,std::array<RigidHit,32>& out,std::size_t& count) {
            std::array<RE::NiAVObject*,256> nodes{};nodes[0]=root;std::size_t queued=1;
            for(std::size_t cursor=0;cursor<queued;++cursor) {
                auto* object=nodes[cursor];
                if(object->GetAppCulled())continue;
                if(auto* node=object->IsNode()) {
                    for(auto& child:node->GetRuntimeData().children)if(child&&queued<nodes.size()&&!decals::isDecalNode(child.get()))nodes[queued++]=child.get();
                    continue;
                }
                if(!rigidShape(object)||count==out.size())continue;
                auto* geometry=object->IsGeometry();
                RE::NiTransform frame{};
                if(!geometry||!shapeInRoot(root,object,frame)||!(frame.scale>1e-4f)||!std::isfinite(frame.scale))continue;
                RigidHit hit{object,rock::transform_math::worldPointToLocal(frame,from),rock::transform_math::worldPointToLocal(frame,to),reach/frame.scale};
                const auto& bound=geometry->modelBound;
                const RE::NiPoint3 c{bound.center.x,bound.center.y,bound.center.z},ab{hit.to.x-hit.from.x,hit.to.y-hit.from.y,hit.to.z-hit.from.z};
                const float span=ab.x*ab.x+ab.y*ab.y+ab.z*ab.z;
                const float t=span>1e-8f?std::clamp(((c.x-hit.from.x)*ab.x+(c.y-hit.from.y)*ab.y+(c.z-hit.from.z)*ab.z)/span,0.0f,1.0f):0.0f;
                const RE::NiPoint3 q{hit.from.x+ab.x*t-c.x,hit.from.y+ab.y*t-c.y,hit.from.z+ab.z*t-c.z};
                const float limit=bound.fRadius+hit.reach;
                if(std::isfinite(bound.fRadius)&&q.x*q.x+q.y*q.y+q.z*q.z<=limit*limit)out[count++]=hit;
            }
        }
        // A world point in a shape's vertex frame (its world transform undone, scale included).
        RE::NiPoint3 intoShape(const RE::NiTransform& world,const RE::NiPoint3& p) {
            const RE::NiPoint3 d{p.x-world.translate.x,p.y-world.translate.y,p.z-world.translate.z};
            const auto& m=world.rotate.entry;
            const float inverse=1.0f/world.scale;
            return {(m[0][0]*d.x+m[1][0]*d.y+m[2][0]*d.z)*inverse,(m[0][1]*d.x+m[1][1]*d.y+m[2][1]*d.z)*inverse,(m[0][2]*d.x+m[1][2]*d.y+m[2][2]*d.z)*inverse};
        }
        using P=RE::NiPoint3;
        P cross3(const P& a,const P& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float dot3(const P& a,const P& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        bool unit3(P& v){const float l=std::sqrt(dot3(v,v));if(!(l>1e-6f))return false;v={v.x/l,v.y/l,v.z/l};return true;}
        // A world direction carried into the shape's bind space through the
        // posed triangle's own frame (its two edges and normal, posed and
        // stored), which is the skinning there.
        bool toBind(const decals::PosedShape& posed,std::uint32_t triangle,const P& world,P& out) {
            if(static_cast<std::size_t>(triangle)*3+2>=posed.indices.size())return false;
            const std::uint16_t* v=&posed.indices[static_cast<std::size_t>(triangle)*3];
            if(v[0]>=posed.world.size()||v[1]>=posed.world.size()||v[2]>=posed.world.size())return false;
            const auto edge=[](const P& a,const P& b){return P{b.x-a.x,b.y-a.y,b.z-a.z};};
            const P w1=edge(posed.world[v[0]],posed.world[v[1]]),w2=edge(posed.world[v[0]],posed.world[v[2]]);
            const P b1=edge(posed.bind[v[0]],posed.bind[v[1]]),b2=edge(posed.bind[v[0]],posed.bind[v[2]]);
            P wn=cross3(w1,w2),bn=cross3(b1,b2);
            if(!unit3(wn)||!unit3(bn))return false;
            const float det=dot3(w1,cross3(w2,wn));
            if(std::fabs(det)<1e-9f)return false;
            const float c1=dot3(world,cross3(w2,wn))/det,c2=dot3(world,cross3(wn,w1))/det,c3=dot3(world,cross3(w1,w2))/det;
            out={b1.x*c1+b2.x*c2+bn.x*c3,b1.y*c1+b2.y*c2+bn.y*c3,b1.z*c1+b2.z*c2+bn.z*c3};
            return unit3(out);
        }
        // Trace (scalp wounds): the geometry round a wound and what paint made
        // of each; alpha and shader flags tell an overlay's blending and depth
        // write. At most ten lines a second.
        void traceWound(RE::NiAVObject& root,const RE::NiPoint3& point,float nearest) {
            static std::uint64_t window{},lines{};
            const auto second=GetTickCount64()/1000;
            if(window!=second){window=second;lines=0;}
            if(++lines>10)return;
            constexpr std::array<const char*,8> kOutcomes{"taken","culled","notSkinned","alpha","eyeData","noPositions","unreadable","far"};
            std::array<decals::ShapeNote,24> notes{};
            const std::size_t count=decals::noteShapes(&root,point,kHoleReach+6.0f,notes.data(),notes.size());
            std::string text;
            for(std::size_t i=0;i<count;++i) {
                const auto& n=notes[i];
                const char* name=n.shape->name.c_str();
                text+=fmt::format(" [{} {} d={:.2f}{}{} shader={:016X}]",name?name:"?",kOutcomes[static_cast<std::size_t>(n.outcome)],n.distance,
                    n.dynamic?" dynamic":"",n.hasAlpha?fmt::format(" alpha={:04X}",n.alphaFlags):std::string(),n.shaderFlags);
            }
            spdlog::info("PAINT_TRACE wound at=({:.1f},{:.1f},{:.1f}) nearestSkin={:.2f} shapes={}:{}",point.x,point.y,point.z,nearest,count,text);
        }
    }

    void hole(RE::Actor& actor,const RE::NiPoint3& point,const RE::NiPoint3& into,const RE::NiPoint3& across,float radiusAcross,float radiusSide,float depth,float ragged,HoleProfile profile) noexcept {
        if(!gbufferEnd||!(radiusAcross>0.0f)||!(radiusSide>0.0f)||!(depth>0.0f))return;
        try {
            auto* root=actor.Get3D();
            if(!root)return;
            const decals::SkinSession posedOnce;
            std::array<decals::BindPoint,16> found{};
            // Overlays lying on the skin take the hole too; the skin decides
            // where it opens. Strands stand off it and cover the opening: they
            // take its blood (soak), never a cavity.
            const std::size_t count=decals::bindPoints(root,point,kHoleReach,decals::Surfaces::SkinAndHair,found.data(),found.size());
            const decals::BindPoint* nearest=nullptr;
            for(std::size_t i=0;i<count;++i)
                if(!decals::hair(found[i].shape)&&(!nearest||found[i].distance<nearest->distance))nearest=&found[i];
            traceWound(*root,point,nearest?nearest->distance:-1.0f);
            if(!nearest)return;
            for(std::size_t i=0;i<count;++i) {
                const auto& one=found[i];
                if(one.distance>nearest->distance+kHoleSeam||decals::hairStrands(one.shape))continue;
                decals::PosedShape posed{};
                if(!decals::posedShape(one.shape,posed))continue;
                P axis{},major{};
                if(!toBind(posed,one.triangle,into,axis))continue;
                if(!toBind(posed,one.triangle,across,major))major=P{};
                const float along=dot3(major,axis);
                major={major.x-axis.x*along,major.y-axis.y*along,major.z-axis.z*along};
                if(!unit3(major)) {
                    major=cross3(axis,std::fabs(axis.z)<0.9f?P{0.0f,0.0f,1.0f}:P{1.0f,0.0f,0.0f});
                    if(!unit3(major))continue;
                }
                Painted* slot=slotFor(actor,one.shape);
                const std::size_t index=slot->holeCount<kMaxHoles?slot->holeCount++:slot->holeNext%kMaxHoles;
                ++slot->holeNext;
                const auto& c=one.bind;
                slot->holes[index]={c.x,c.y,c.z,radiusAcross,axis.x,axis.y,axis.z,depth,major.x,major.y,major.z,radiusSide,paintClockNow(),ragged,
                    bandOf(profile,radiusAcross,radiusSide),profile};
            }
        }catch(...){spdlog::error("Surface paint: opening a wound failed");}
    }

    namespace {
        Mark markOf(RE::Actor& actor,RE::NiAVObject* shape,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength,MarkKind kind) {
            if(!gbufferEnd||!shape||!(radius>0.0f))return {};
            Painted* slot=slotFor(actor,shape);
            const std::size_t index=slot->count<kMaxMarks?slot->count++:slot->next%kMaxMarks;
            ++slot->next;
            slot->marks[index]={from.x,from.y,from.z,radius,to.x,to.y,to.z,std::clamp(strength,0.0f,1.0f),paintClockNow(),static_cast<float>(kind)};
            if(++markClock==0)++markClock;
            slot->generation[index]=markClock;
            return {static_cast<std::uint32_t>(slot-painted.data()),static_cast<std::uint32_t>(index),markClock};
        }
        // Marks on every body shape of `surfaces` within radius of point, thinning away from the skin.
        void spread(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength,MarkKind kind,decals::Surfaces surfaces) {
            auto* root=actor.Get3D();
            if(!root)return;
            std::array<decals::BindPoint,16> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,radius,surfaces,found.data(),found.size());
            }
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                const float reached=std::clamp(1.0f-hit.distance/radius,0.3f,1.0f);
                if(markOf(actor,hit.shape,hit.bind,hit.bind,radius,strength*reached,kind).generation&&surfaces==decals::Surfaces::SkinAndHair&&decals::hair(hit.shape))
                    ++(kind==MarkKind::Speckle?hairSpeckles:kind==MarkKind::Burn?hairSinges:hairSoaks);
            }
        }
    }

    Mark mark(RE::Actor& actor,RE::NiAVObject* shape,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept {
        try{return markOf(actor,shape,from,to,radius,strength,MarkKind::Blood);}catch(...){return {};}
    }

    SurfaceClass surfaceOf(RE::Actor& actor,RE::NiAVObject* shape) noexcept {
        try {
            for(const auto& p:painted)if(p.shape&&p.shape.get()==shape)return p.surface;
            return classOf(reasonOf(actor,shape));
        }catch(...){return SurfaceClass::Absorbent;}
    }

    void extend(const Mark& handle,const RE::NiPoint3& to,float strength) noexcept {
        if(!handle.generation||handle.slot>=kMaxShapes||handle.index>=kMaxMarks)return;
        auto& p=painted[handle.slot];
        if(!p.shape||p.generation[handle.index]!=handle.generation)return;
        auto& m=p.marks[handle.index];changed(p);
        m.bx=to.x;m.by=to.y;m.bz=to.z;m.strength=std::clamp(strength,0.0f,1.0f);m.made=paintClockNow();
    }

    namespace {
        // Hair stands off the skin: FaceGen hairlines about 1 unit, a full
        // head's strands a few units in layered cards, buns and long hair
        // farther. A line along the skin's outward normal from just under it
        // meets all of it within kHairStand.
        constexpr float kHairUnder=0.25f,kHairStand=12.0f;
        // Overlays lie up to about 1 unit off the skin (vanilla FaceGen heads):
        // one the normal's line misses is taken within this of the skin point.
        constexpr float kHairReach=1.5f;
        // A run wicks into hair along its strands, wider than its trail on skin.
        constexpr float kHairWick=1.5f;
        // The skin's outward normal at a bind point, as posed now: the posed
        // triangle's, turned to agree with the stored normals (skin triangles
        // wind out of the body where the shape stores none).
        bool outwardAt(const decals::BindPoint& at,P& out) {
            decals::PosedShape posed{};
            if(!decals::posedShape(at.shape,posed)||static_cast<std::size_t>(at.triangle)*3+2>=posed.indices.size())return false;
            const std::uint16_t* v=&posed.indices[static_cast<std::size_t>(at.triangle)*3];
            if(v[0]>=posed.world.size()||v[1]>=posed.world.size()||v[2]>=posed.world.size())return false;
            const auto edge=[](const P& a,const P& b){return P{b.x-a.x,b.y-a.y,b.z-a.z};};
            out=cross3(edge(posed.world[v[0]],posed.world[v[1]]),edge(posed.world[v[0]],posed.world[v[2]]));
            if(posed.normals.size()==posed.bind.size()) {
                const P facing=cross3(edge(posed.bind[v[0]],posed.bind[v[1]]),edge(posed.bind[v[0]],posed.bind[v[2]]));
                const auto& a=posed.normals[v[0]];const auto& b=posed.normals[v[1]];const auto& c=posed.normals[v[2]];
                if(dot3(facing,P{a.x+b.x+c.x,a.y+b.y+c.y,a.z+b.z+c.z})<0.0f)out={-out.x,-out.y,-out.z};
            }
            return unit3(out);
        }
        // The hair over a skin point (world) along its outward normal, from the
        // skin, at most `capacity` shapes, nearest the skin first.
        std::size_t hairOver(RE::NiAVObject* root,const P& point,const P& outward,decals::HairCrossing* out,std::size_t capacity) {
            const P start{point.x-outward.x*kHairUnder,point.y-outward.y*kHairUnder,point.z-outward.z*kHairUnder};
            const std::size_t count=decals::crossHair(root,start,outward,kHairStand+kHairUnder,out,capacity);
            std::sort(out,out+count,[](const decals::HairCrossing& a,const decals::HairCrossing& b){return a.first<b.first;});
            return count;
        }
        // A soak through the hair over a skin point: on each hair shape the
        // outward normal crosses, one capsule from its innermost layer to its
        // outermost, so every card between them takes it.
        void soakHairOver(RE::Actor& actor,RE::NiAVObject* root,const P& point,float radius,float strength) {
            std::array<decals::BindPoint,8> found{};
            const std::size_t count=decals::bindPoints(root,point,kHoleReach,decals::Surfaces::Skin,found.data(),found.size());
            const decals::BindPoint* nearest=nullptr;
            for(std::size_t i=0;i<count;++i)if(!nearest||found[i].distance<nearest->distance)nearest=&found[i];
            P outward{};
            if(!nearest||!outwardAt(*nearest,outward))return;
            std::array<decals::HairCrossing,kHairLayers> over{};
            const std::size_t layers=hairOver(root,point,outward,over.data(),over.size());
            for(std::size_t i=0;i<layers;++i)
                if(markOf(actor,over[i].shape,over[i].firstBind,over[i].lastBind,radius,strength,MarkKind::Blood).generation)++hairSoaks;
        }
    }

    void hairTrail(RE::Actor& actor,HairTrail& open,const RE::NiPoint3& from,const RE::NiPoint3& to,const RE::NiPoint3& outward,float radius,float strength) noexcept {
        try {
            auto* root=actor.Get3D();
            P normal=outward;
            if(!gbufferEnd||!hairHooked||!root||!(radius>0.0f)){open={};return;}
            const bool along=unit3(normal);
            const decals::SkinSession posedOnce;
            // Where the trail lies on each hair shape over the skin point: the
            // shape's outermost crossing of the outward normal (its visible
            // top), or else an overlay's nearest point within kHairReach.
            struct Lay {RE::NiAVObject* shape{};P bind{};};
            using Lays=std::array<Lay,kHairLayers>;
            const auto layOver=[&](const RE::NiPoint3& point,Lays& lays)->std::size_t {
                std::size_t count=0;
                std::array<decals::HairCrossing,kHairLayers> over{};
                const std::size_t layers=along?hairOver(root,point,normal,over.data(),over.size()):0;
                for(std::size_t i=0;i<layers;++i)lays[count++]={over[i].shape,over[i].lastBind};
                if(count)return count;
                std::array<decals::BindPoint,16> found{};
                const std::size_t nearby=decals::bindPoints(root,point,kHairReach,decals::Surfaces::SkinAndHair,found.data(),found.size());
                const decals::BindPoint* best=nullptr;
                for(std::size_t i=0;i<nearby;++i)if(decals::hairOverlay(found[i].shape)&&(!best||found[i].distance<best->distance))best=&found[i];
                if(best)lays[count++]={best->shape,best->bind};
                return count;
            };
            Lays heads{},tails{};
            const std::size_t count=layOver(to,heads);
            std::size_t tailCount=0;bool tailsRead=false;
            HairTrail next{};
            for(std::size_t i=0;i<count;++i) {
                // Still the same mark on this shape: it stretches to the head.
                bool extended=false;
                for(const auto& m:open) {
                    if(!m.generation||m.slot>=kMaxShapes||m.index>=kMaxMarks)continue;
                    const auto& p=painted[m.slot];
                    if(p.shape.get()!=heads[i].shape||p.generation[m.index]!=m.generation)continue;
                    extend(m,heads[i].bind,strength);next[i]=m;extended=true;break;
                }
                if(extended)continue;
                if(!tailsRead){tailCount=layOver(from,tails);tailsRead=true;}
                P tail=heads[i].bind;
                for(std::size_t j=0;j<tailCount;++j)if(tails[j].shape==heads[i].shape){tail=tails[j].bind;break;}
                next[i]=markOf(actor,heads[i].shape,tail,heads[i].bind,radius*kHairWick,strength,MarkKind::Blood);
                if(next[i].generation)++hairTrails;
            }
            open=next;
        }catch(...){open={};}
    }

    void soak(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!gbufferEnd)return;
        try {
            spread(actor,point,radius,strength,MarkKind::Blood,decals::Surfaces::SkinAndHair);
            auto* root=actor.Get3D();
            if(hairHooked&&root){const decals::SkinSession posedOnce;soakHairOver(actor,root,point,radius,strength);}
        }catch(...){spdlog::error("Surface paint: soaking a wound failed");}
    }

    namespace {
        // A line's mark on each hair shape it crosses within length of start,
        // from its first crossing to its last (a soak or a singe), and a
        // speckle at the first where speckleRadius is above zero.
        void acrossHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength,MarkKind kind,float speckleRadius,float speckleStrength) {
            auto* root=actor.Get3D();
            if(!root)return;
            const decals::SkinSession posedOnce;
            std::array<decals::HairCrossing,kHairLayers> crossed{};
            const std::size_t count=decals::crossHair(root,start,direction,length,crossed.data(),crossed.size());
            for(std::size_t i=0;i<count;++i) {
                const auto& c=crossed[i];
                if(markOf(actor,c.shape,c.firstBind,c.lastBind,radius,strength,kind).generation)++(kind==MarkKind::Burn?hairSinges:hairSoaks);
                if(speckleRadius>0.0f&&markOf(actor,c.shape,c.firstBind,c.firstBind,speckleRadius,speckleStrength,MarkKind::Speckle).generation)++hairSpeckles;
            }
        }
    }

    void throughHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength,float speckleRadius,float speckleStrength) noexcept {
        if(!gbufferEnd||!hairHooked||!(radius>0.0f)||!(length>0.0f))return;
        try{acrossHair(actor,start,direction,length,radius,strength,MarkKind::Blood,speckleRadius,speckleStrength);}
        catch(...){spdlog::error("Surface paint: laying blood through hair failed");}
    }

    void singeHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength) noexcept {
        if(!gbufferEnd||!hairHooked||!(radius>0.0f)||!(length>0.0f))return;
        try{acrossHair(actor,start,direction,length,radius,strength,MarkKind::Burn,0.0f,0.0f);}
        catch(...){spdlog::error("Surface paint: singeing hair failed");}
    }

    void halo(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!gbufferEnd)return;
        try{spread(actor,point,radius,strength,MarkKind::Bruise,decals::Surfaces::BareSkin);}catch(...){spdlog::error("Surface paint: laying a trauma halo failed");}
    }

    void haloAlong(RE::Actor& actor,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept {
        if(!gbufferEnd||!(radius>0.0f))return;
        try {
            auto* root=actor.Get3D();
            if(!root)return;
            const decals::SkinSession posedOnce;
            std::array<decals::BindPoint,16> starts{},ends{};
            const std::size_t first=decals::bindPoints(root,from,radius,decals::Surfaces::BareSkin,starts.data(),starts.size());
            const std::size_t last=decals::bindPoints(root,to,radius,decals::Surfaces::BareSkin,ends.data(),ends.size());
            for(std::size_t i=0;i<first;++i)
                for(std::size_t j=0;j<last;++j)
                    if(ends[j].shape==starts[i].shape){markOf(actor,starts[i].shape,starts[i].bind,ends[j].bind,radius,strength,MarkKind::Bruise);break;}
        }catch(...){spdlog::error("Surface paint: laying a trauma halo failed");}
    }

    void speckle(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!gbufferEnd)return;
        try{spread(actor,point,radius,strength,MarkKind::Speckle,decals::Surfaces::SkinAndHair);}catch(...){spdlog::error("Surface paint: laying a blood speckle failed");}
    }

    void burn(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!gbufferEnd)return;
        try{spread(actor,point,radius,strength,MarkKind::Burn,decals::Surfaces::SkinAndHair);}catch(...){spdlog::error("Surface paint: laying a burn failed");}
    }

    namespace {
        // A flame stream hits a body many times a second, and each hit laying
        // its own mark would fill the shape's 1024 with one burst. A hit
        // feeds the burn nearest it on each shape (any age: a later burst
        // over an old burn builds on it) when it lies within kFlameMerge of
        // their two radii from that burn's capsule: kFlameFeed more strength
        // (the char core grows from 0.5), kFlameGrow more radius up to
        // kFlameRadiusMax, the capsule's nearer end moved onto a hit beyond
        // its ends and half a radius out (at most kFlameLengthMax long), and
        // its flush fresh again. Farther away it lays a new burn, at most
        // kFlameBurstMarks in one burst on the shape (its flame hits less than
        // kFlameBurstGap apart); past them every hit feeds the nearest burn.
        constexpr float kFlameMerge=0.75f,kFlameFeed=0.06f,kFlameGrow=0.25f,kFlameRadiusMax=10.0f,kFlameLengthMax=14.0f,kFlameBurstGap=1.5f;
        constexpr std::uint32_t kFlameBurstMarks=4;
        P sub3(const P& a,const P& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        P along3(const P& from,const P& to,float most) {
            P d=sub3(to,from);const float l=std::sqrt(dot3(d,d));
            if(!(l>most))return to;
            return {from.x+d.x*most/l,from.y+d.y*most/l,from.z+d.z*most/l};
        }
        // Feeds one burn with a hit at q (bind space), reached 0..1.
        void feed(Capsule& k,const P& q,float radius,float reached,float now) {
            const P a{k.ax,k.ay,k.az},b{k.bx,k.by,k.bz},ab=sub3(b,a);
            const float span=dot3(ab,ab),t=span>1e-6f?dot3(sub3(q,a),ab)/span:0.5f;
            const P on{a.x+ab.x*std::clamp(t,0.0f,1.0f),a.y+ab.y*std::clamp(t,0.0f,1.0f),a.z+ab.z*std::clamp(t,0.0f,1.0f)};
            const P off=sub3(q,on);
            if(dot3(off,off)>0.25f*k.radius*k.radius) {
                if(t>=0.5f){const P e=along3(a,q,kFlameLengthMax);k.bx=e.x;k.by=e.y;k.bz=e.z;}
                else{const P e=along3(b,q,kFlameLengthMax);k.ax=e.x;k.ay=e.y;k.az=e.z;}
            }
            k.strength=std::min(1.0f,k.strength+kFlameFeed*reached);
            k.radius=std::min(kFlameRadiusMax,std::max(k.radius,radius)+kFlameGrow*reached);
            k.made=now;
        }
    }

    Burned flameBurn(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        Burned out{};
        if(!gbufferEnd||!(radius>0.0f))return out;
        try {
            auto* root=actor.Get3D();
            if(!root)return out;
            std::array<decals::BindPoint,16> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,radius,decals::Surfaces::SkinAndHair,found.data(),found.size());
            }
            const float now=paintClockNow();
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                const float reached=std::clamp(1.0f-hit.distance/radius,0.3f,1.0f);
                Painted* slot=slotFor(actor,hit.shape);
                if(now-slot->flameLast>kFlameBurstGap)slot->flameLaid=0;
                slot->flameLast=now;
                Capsule* nearest=nullptr;float closest=0.0f;
                for(std::size_t m=0;m<slot->count;++m) {
                    auto& k=slot->marks[m];
                    if(k.kind<2.5f||k.kind>3.5f)continue;
                    const P a{k.ax,k.ay,k.az},ab=sub3(P{k.bx,k.by,k.bz},a);
                    const float span=dot3(ab,ab),t=span>1e-6f?std::clamp(dot3(sub3(hit.bind,a),ab)/span,0.0f,1.0f):0.0f;
                    const P off=sub3(hit.bind,P{a.x+ab.x*t,a.y+ab.y*t,a.z+ab.z*t});
                    const float share=std::sqrt(dot3(off,off))/(k.radius+radius);
                    if(!nearest||share<closest){nearest=&k;closest=share;}
                }
                if(nearest&&(closest<=kFlameMerge||slot->flameLaid>=kFlameBurstMarks)) {
                    feed(*nearest,hit.bind,radius,reached,now);changed(*slot);++out.fed;
                    continue;
                }
                if(slot->flameLaid>=kFlameBurstMarks)continue;
                if(markOf(actor,hit.shape,hit.bind,hit.bind,radius,strength*reached,MarkKind::Burn).generation) {
                    ++slot->flameLaid;++out.laid;
                    if(decals::hair(hit.shape))++hairSinges;
                }
            }
        }catch(...){spdlog::error("Surface paint: laying a flame burn failed");}
        return out;
    }

    void heldItem(const ItemKey& key,RE::NiAVObject* root) noexcept {
        heldKey=key.valid()&&root?key:ItemKey{};
        heldRoot.reset(heldKey.valid()?root:nullptr);
    }
    std::size_t coatItem(const ItemKey& key,RE::NiAVObject* root,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength,bool coat) noexcept {
        if(!gbufferEnd||!key.valid()||!root||!(radius>0.0f))return 0;
        try {
            std::array<RigidHit,32> shapes{};std::size_t count{};
            rigidNear(root,from,to,radius,shapes,count);
            std::size_t laid{};
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=shapes[i];
                auto* shape=hit.shape;
                Painted* slot=itemSlotFor(key,shape);
                {
                    // Trace (weapon blood): the mark in the shape's frame against its model bound, and
                    // how far root's world composed with the locals lies from the shape's own world.
                    RE::NiTransform frame{};(void)shapeInRoot(root,shape,frame);
                    const auto composed=rock::transform_math::composeTransforms(root->world,frame);
                    const float dx=composed.translate.x-shape->world.translate.x,dy=composed.translate.y-shape->world.translate.y,dz=composed.translate.z-shape->world.translate.z;
                    const auto& bound=shape->IsGeometry()->modelBound;
                    spdlog::info("WEAPON_TRACE coat: '{}' slot={} from=({:.2f},{:.2f},{:.2f}) to=({:.2f},{:.2f},{:.2f}) radius={:.2f} modelBound=({:.2f},{:.2f},{:.2f}) r={:.2f} coat={} worldsApart={:.2f}",
                        shape->name.c_str()?shape->name.c_str():"",slot!=nullptr,hit.from.x,hit.from.y,hit.from.z,hit.to.x,hit.to.y,hit.to.z,hit.reach,
                        bound.center.x,bound.center.y,bound.center.z,bound.fRadius,coat,std::sqrt(dx*dx+dy*dy+dz*dz));
                }
                if(!slot)continue;
                const auto& a=hit.from;const auto& b=hit.to;
                const std::size_t index=slot->count<kMaxMarks?slot->count++:slot->next%kMaxMarks;
                ++slot->next;
                slot->marks[index]={a.x,a.y,a.z,hit.reach,b.x,b.y,b.z,std::clamp(strength,0.0f,1.0f),paintClockNow(),
                    static_cast<float>(coat?MarkKind::Coat:MarkKind::Blood)};
                if(++markClock==0)++markClock;
                slot->generation[index]=markClock;
                ++laid;
            }
            return laid;
        }catch(...){spdlog::error("Surface paint: laying blood on an item failed");return 0;}
    }
    void rekeyItem(const ItemKey& from,const ItemKey& to) noexcept {
        if(!from.valid()||!to.valid()||from==to)return;
        // The live slots go back to the archive under the new key: the 3D
        // they were on belongs to the old identity (the held model of a
        // dropped weapon), and the new one's 3D takes them from there.
        for(auto& p:painted)if(p.shape&&p.item==from){p.item=to;archiveOf(p);p=Painted{};changed(p);}
        for(auto* kept:{&itemArchive,&itemStaged})for(auto& s:*kept)if(s.item==from)s.item=to;
    }
    bool itemPainted(const ItemKey& key) noexcept {
        if(!key.valid())return false;
        for(const auto& p:painted)if(p.shape&&p.item==key)return true;
        for(const auto* kept:{&itemArchive,&itemStaged})for(const auto& s:*kept)if(s.item==key)return true;
        return false;
    }
    std::size_t droppedItems(std::uint32_t weapon,ItemKey* out,std::size_t capacity) noexcept {
        std::size_t found{};
        const auto note=[&](const ItemKey& key) {
            if(key.weapon!=weapon||key.unique||!key.valid()||key.owner==kPlayerForm)return;
            for(std::size_t i=0;i<std::min(found,capacity);++i)if(out[i]==key)return;
            if(found<capacity)out[found]=key;
            ++found;
        };
        for(const auto& p:painted)if(p.shape)note(p.item);
        for(const auto* kept:{&itemArchive,&itemStaged})for(const auto& s:*kept)note(s.item);
        return found;
    }
    void countWeaponMarks(std::uint32_t marks) noexcept {weaponMarks.fetch_add(marks,std::memory_order_relaxed);}
    std::size_t handSoak(RE::Actor& player,const RE::NiPoint3& point,float reach,float radius,float strength) noexcept {
        if(!gbufferEnd||!(reach>0.0f)||!(radius>0.0f))return 0;
        try {
            auto* root=bodyOf(player);
            if(!root)return 0;
            std::array<decals::BindPoint,8> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,reach,decals::Surfaces::Skin,found.data(),found.size());
            }
            std::size_t laid{};
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                const float reached=std::clamp(1.0f-hit.distance/reach,0.3f,1.0f);
                if(markOf(player,hit.shape,hit.bind,hit.bind,radius,strength*reached,MarkKind::Blood).generation)++laid;
            }
            static std::uint64_t lastTrace{};
            if(const auto now=GetTickCount64();now-lastTrace>=2000) {
                // Trace (hand blood): the player's geometry near the point, third and first person, and what bindPoints made of it.
                lastTrace=now;
                auto* pc=RE::PlayerCharacter::GetSingleton();
                RE::NiAVObject* firstPerson=pc&&static_cast<RE::Actor*>(pc)==&player?pc->firstPerson3D.get():nullptr;
                spdlog::info("HAND_TRACE soak: point=({:.1f},{:.1f},{:.1f}) found={} laid={} root='{}' firstPerson='{}'",point.x,point.y,point.z,count,laid,
                    root->name.c_str()?root->name.c_str():"",firstPerson&&firstPerson->name.c_str()?firstPerson->name.c_str():"");
                for(RE::NiAVObject* tree:{static_cast<RE::NiAVObject*>(root),firstPerson}) {
                    if(!tree)continue;
                    std::array<decals::ShapeNote,16> notes{};
                    std::size_t noted{};
                    {const decals::SkinSession posedOnce;noted=decals::noteShapes(tree,point,40.0f,notes.data(),notes.size());}
                    for(std::size_t i=0;i<noted;++i)
                        spdlog::info("HAND_TRACE   {} '{}' outcome={} distance={:.2f} dynamic={}",tree==root?"3rd":"1st",
                            notes[i].shape&&notes[i].shape->name.c_str()?notes[i].shape->name.c_str():"",static_cast<int>(notes[i].outcome),notes[i].distance,notes[i].dynamic);
                }
            }
            handMarks.fetch_add(static_cast<std::uint32_t>(laid),std::memory_order_relaxed);
            return laid;
        }catch(...){spdlog::error("Surface paint: laying blood on the player's hands failed");return 0;}
    }
    float wetBloodAt(RE::Actor& actor,const RE::NiPoint3& point,float reach) noexcept {
        try {
            auto* root=actor.Get3D();
            if(!root||!(reach>0.0f))return 0.0f;
            std::array<decals::BindPoint,8> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,reach,decals::Surfaces::Skin,found.data(),found.size());
            }
            // Wet: kBloodAgeing's thick blood is fresh 75 s; an opening bleeds
            // until a thick crust would have formed, 480 s.
            constexpr float kWetSeconds=75.0f,kOpenSeconds=480.0f;
            const float now=paintClockNow();
            float wet=0.0f;
            // Trace (hand blood): slots and marks the bind points met, the nearest blood's reach and age.
            std::size_t slots{},marks{};float nearest=1e9f,nearestRadius{},nearestAge{};
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                const Painted* slot=nullptr;
                for(const auto& p:painted)if(p.shape.get()==hit.shape){slot=&p;break;}
                if(!slot)continue;
                ++slots;marks+=slot->count;
                const P& q=hit.bind;
                for(std::size_t m=0;m<slot->count;++m) {
                    const auto& k=slot->marks[m];
                    if(k.kind>0.5f&&k.kind<1.5f)continue;   // a bruise is not blood
                    if(k.kind>2.5f&&k.kind<3.5f)continue;   // nor is a burn
                    const float age=now-k.made;
                    const P ab{k.bx-k.ax,k.by-k.ay,k.bz-k.az},aq{q.x-k.ax,q.y-k.ay,q.z-k.az};
                    const float span=dot3(ab,ab);
                    const float t=span>1e-8f?std::clamp(dot3(aq,ab)/span,0.0f,1.0f):0.0f;
                    const P d{aq.x-ab.x*t,aq.y-ab.y*t,aq.z-ab.z*t};
                    if(const float r=std::sqrt(dot3(d,d));r<nearest){nearest=r;nearestRadius=k.radius;nearestAge=age;}
                    if(age<0.0f||age>kWetSeconds)continue;
                    if(dot3(d,d)>1.69f*k.radius*k.radius)continue;
                    wet=std::max(wet,k.strength*(1.0f-age/kWetSeconds));
                }
                for(std::size_t h=0;h<slot->holeCount;++h) {
                    const auto& o=slot->holes[h];
                    if(o.profile==HoleProfile::LaserBurn||o.profile==HoleProfile::PlasmaBurn)continue;
                    const float age=now-o.made;
                    if(age<0.0f||age>kOpenSeconds)continue;
                    const P d{q.x-o.cx,q.y-o.cy,q.z-o.cz};
                    const float r=std::max(o.rAcross,o.rSide)+o.band;
                    if(dot3(d,d)>r*r)continue;
                    wet=std::max(wet,1.0f-age/kOpenSeconds);
                }
            }
            static std::uint64_t lastTrace{};
            if(const auto tick=GetTickCount64();tick-lastTrace>=1000) {
                lastTrace=tick;
                spdlog::info("HAND_TRACE wet: actor={:08X} point=({:.1f},{:.1f},{:.1f}) bindPoints={} paintedSlots={} marks={} nearestBlood={:.2f} radius={:.2f} age={:.1f}s wet={:.2f}",
                    actor.GetFormID(),point.x,point.y,point.z,count,slots,marks,nearest,nearestRadius,nearestAge,wet);
            }
            return wet;
        }catch(...){return 0.0f;}
    }

    void publish() noexcept {
        try {
            // A shape left the scene (his 3D was rebuilt or unloaded), or an
            // item's shape is no longer under that item's 3D or is hidden: its paint goes.
            for(auto& p:painted) {
                if(!p.shape)continue;
                const bool gone=!p.shape->parent||(p.item.valid()&&!under(p.shape.get(),itemRoot(p.item)));
                if(gone){archiveOf(p);p=Painted{};changed(p);}
            }
            const auto writing=published.load(std::memory_order_relaxed)^1u;
            auto& next=snapshots[writing];
            next.count=0;next.hairCount=0;next.heldCount=0;next.clock=paintClockNow();
            for(const auto& p:painted) {
                if(!p.shape||(!p.count&&!p.holeCount))continue;
                const auto source=decals::indexSource(p.shape.get());
                if(!source.holder||!source.count)continue;
                float uv[4]{0.0f,0.0f,1.0f,1.0f};
                const bool hair=p.hair!=HairKind::None,held=p.rigid&&p.item.valid()&&p.item==heldKey;
                if(hair&&(!hairHooked||!textureTransform(p.shape.get(),uv)))continue;
                // Both are painted after their own draw, through the same hooks.
                if(held&&!hairHooked)continue;
                if(hair)next.hair[next.hairCount++]=next.count;
                if(held)next.held[next.heldCount++]=next.count;
                auto& d=next.shapes[next.count++];
                d.hair=p.hair;d.surface=p.surface;std::memcpy(d.uv,uv,sizeof(uv));d.threshold=p.hair==HairKind::Strands?alphaThreshold(p.shape.get()):0u;
                d.shape=p.shape.get();d.indexHolder=source.holder;d.indexCount=source.count;d.cut=body_cuts::isCut(d.shape);
                d.rigid=p.rigid;d.firstPerson=held;d.publishedAt=p.shape->world.translate;
                d.slot=static_cast<std::uint32_t>(&p-painted.data());d.version=p.version;
                d.count=static_cast<std::uint32_t>(p.count);d.holeCount=static_cast<std::uint32_t>(p.holeCount);
                std::snprintf(d.name,sizeof(d.name),"%s",p.name.c_str());
                auto& data=next.slots[d.slot];
                if(data.version!=p.version) {
                    data.marks.assign(p.marks.begin(),p.marks.begin()+static_cast<std::ptrdiff_t>(p.count));
                    data.holes.assign(p.holes.begin(),p.holes.begin()+static_cast<std::ptrdiff_t>(p.holeCount));
                    data.version=p.version;
                }
            }
            published.store(writing,std::memory_order_release);
            drawsWaiting.store(next.hairCount!=0||next.heldCount!=0,std::memory_order_relaxed);
        }catch(...){}
    }

    void clearSession() noexcept {
        for(auto& p:painted){p=Painted{};changed(p);}
        archive.clear();restoreNext=0;itemArchive.clear();itemRestoreNext=0;
        snapshots[0].count=snapshots[1].count=0;
    }

    namespace {
        // Kept item paint back onto its item's 3D (held or dropped), as body
        // paint below; only into a free slot or an NPC's, never past the
        // player's share, so two of his shapes cannot evict each other.
        void restoreItems() {
            if(!itemStaged.empty()) {
                for(auto& s:itemStaged)itemArchive.push_back(std::move(s));
                itemStaged.clear();
                if(itemArchive.size()>kMaxItemArchived)itemArchive.erase(itemArchive.begin(),itemArchive.end()-static_cast<std::ptrdiff_t>(kMaxItemArchived));
            }
            const std::size_t n=itemArchive.size();
            if(!n)return;
            // Found first, then taken: itemSlotFor adopts (and erases) the entry it matches.
            std::array<std::pair<ItemKey,RE::NiAVObject*>,kRestoresPerPass> found{};std::size_t count{};
            for(std::size_t k=0;k<std::min(n,kRestoresPerPass);++k) {
                const Stored& s=itemArchive[(itemRestoreNext+k)%n];
                auto* root=itemRoot(s.item);
                if(!root)continue;
                auto* shape=root->GetObjectByName(RE::BSFixedString(s.name.c_str()));
                if(!rigidShape(shape)||trianglesOf(shape)!=s.triangles||!under(shape,root))continue;
                bool taken=false;
                for(const auto& p:painted)if(p.shape.get()==shape){taken=true;break;}
                for(std::size_t j=0;j<count;++j)taken=taken||found[j].second==shape;
                if(!taken)found[count++]={s.item,shape};
            }
            itemRestoreNext=(itemRestoreNext+kRestoresPerPass)%n;
            for(std::size_t j=0;j<count&&!playerShareFull();++j)(void)itemSlotFor(found[j].first,found[j].second);
        }
    }
    void restore() noexcept {
        try {
            if(!staged.empty()) {
                for(auto& s:staged)archive.push_back(std::move(s));
                staged.clear();
                if(archive.size()>kMaxArchived)archive.erase(archive.begin(),archive.end()-static_cast<std::ptrdiff_t>(kMaxArchived));
            }
            const float now=paintClockNow();
            if(now-lastRestore<kRestoreSeconds)return;
            lastRestore=now;
            restoreItems();
            if(archive.empty())return;
            const std::size_t n=archive.size();
            std::vector<std::size_t> done;
            for(std::size_t k=0;k<std::min(n,kRestoresPerPass);++k) {
                const std::size_t i=(restoreNext+k)%n;
                const Stored& s=archive[i];
                auto* form=RE::TESForm::GetFormByID(s.actor);
                auto* actor=form?form->As<RE::Actor>():nullptr;
                auto* root=actor&&!actor->IsDeleted()?bodyOf(*actor):nullptr;
                if(!root)continue;
                auto* shape=root->GetObjectByName(RE::BSFixedString(s.name.c_str()));
                if(!shape||!shape->parent||trianglesOf(shape)!=s.triangles)continue;
                Painted* slot=nullptr;
                for(auto& p:painted)if(p.shape.get()==shape){slot=&p;break;}
                if(!slot)for(auto& p:painted)if(!p.shape){slot=&p;break;}
                if(!slot)break;
                if(!slot->shape){slot->shape.reset(shape);slot->actor=s.actor;slot->name=s.name;slot->triangles=s.triangles;slot->touched=++paintClock;slot->hair=hairKindOf(shape);slot->surface=classOf(*actor,shape);}
                adopt(*slot,s);
                done.push_back(i);
            }
            restoreNext=(restoreNext+kRestoresPerPass)%n;
            std::sort(done.rbegin(),done.rend());
            for(const auto i:done)archive.erase(archive.begin()+static_cast<std::ptrdiff_t>(i));
        }catch(...){spdlog::error("Surface paint: restoring kept paint failed");}
    }

    namespace {
        namespace saved_forms=RPS::Runtime::SavedForms;
        using SavedFormDirectory=saved_forms::EngineFormDirectory<RE::TESDataHandler,RE::TESForm>;
        constexpr std::uint32_t kNameMax=255;
        // BPNT version 2 stores marks and holes as they are. Version 1 stored
        // a hole without its profile and with a collar in radii where the
        // band is now (HoleV1); a speckle (mark kind 2) is new in version 2
        // but leaves the mark's layout as it was, as do the burn (kind 3) and
        // the energy profiles (LaserBurn, PlasmaBurn), new values in the same
        // fields, which no earlier save holds. A kind or profile a save holds
        // that names none (a corrupted value) is read as blood or a bullet's
        // entry (readable). Version 3 stores the actor as a saved form (plugin
        // and local ID, RPS SavedForm) instead of a raw form ID, which F4SE
        // cannot remap for light plugins; the rest of an entry is version 2's.
        constexpr std::uint32_t kRecordVersion=3,kRecordVersionRawActor=2;
        // Entries dropped on a load are named one by one up to this many.
        constexpr std::size_t kDroppedLogLines=8;
        struct HoleV1 {float cx,cy,cz,rAcross;float ax,ay,az,depth;float mx,my,mz,rSide;float made,ragged,collar;};
        static_assert(sizeof(Capsule)==40&&sizeof(Hole)==64&&sizeof(HoleV1)==60,"the co-save stores marks and holes as they are");
        // A version 1 hole's profile, from the collar and ragged edge its
        // caller gave each kind: entries a collar of 1, exits 0.3, crater
        // rims 0.3 with a ragged edge of 0.9; slits, cut links and blunt
        // splits all 0.2, which cannot be told apart and become slits.
        Hole fromV1(const HoleV1& h) {
            const HoleProfile profile=h.collar>0.6f?HoleProfile::BulletEntry:h.collar>0.25f?(h.ragged>0.85f?HoleProfile::Crater:HoleProfile::BulletExit):HoleProfile::Slit;
            return {h.cx,h.cy,h.cz,h.rAcross,h.ax,h.ay,h.az,h.depth,h.mx,h.my,h.mz,h.rSide,h.made,h.ragged,bandOf(profile,h.rAcross,h.rSide),profile};
        }
        void readable(Stored& s) {
            for(auto& m:s.marks) {
                const float kind=std::round(m.kind);
                m.kind=kind>=0.0f&&kind<=static_cast<float>(MarkKind::Burn)?kind:0.0f;
            }
            for(auto& h:s.holes)if(static_cast<std::uint32_t>(h.profile)>kLastProfile)h.profile=HoleProfile::BulletEntry;
        }
    }
    void save(const F4SE::SerializationInterface& io) noexcept {
        try {
            const float now=paintClockNow();
            std::vector<Stored> all;
            for(const auto& p:painted)if(p.shape&&(p.count||p.holeCount)&&!p.item.valid())
                all.push_back({p.actor,p.name,p.triangles,{p.marks.begin(),p.marks.begin()+static_cast<std::ptrdiff_t>(p.count)},
                    {p.holes.begin(),p.holes.begin()+static_cast<std::ptrdiff_t>(p.holeCount)}});
            for(const auto& s:archive)all.push_back(s);
            auto* handler=RE::TESDataHandler::GetSingleton();
            if(!handler){spdlog::error("Surface paint: no data handler; body paint is not saved");return;}
            const SavedFormDirectory directory{*handler};
            std::vector<saved_forms::SavedForm> actors;actors.reserve(all.size());
            std::size_t unsaved{};
            for(std::size_t i=0;i<all.size();) {
                if(auto actor=saved_forms::save(all[i].actor,directory)) {actors.push_back(std::move(*actor));++i;continue;}
                if(unsaved++<kDroppedLogLines)spdlog::warn("Surface paint: actor {:08X} names no loaded plugin; its paint is not saved",all[i].actor);
                all.erase(all.begin()+static_cast<std::ptrdiff_t>(i));
            }
            if(!io.OpenRecord('BPNT',kRecordVersion)){spdlog::error("Surface paint: the co-save refused its record; body paint is not saved");return;}
            const auto write=[&](const void* data,std::uint32_t bytes){return io.WriteRecordData(data,bytes);};
            const auto count=static_cast<std::uint32_t>(all.size());
            io.WriteRecordData(count);
            std::size_t marksSaved{},holesSaved{};
            for(std::size_t i=0;i<all.size();++i) {
                auto& s=all[i];
                const auto length=static_cast<std::uint32_t>(std::min<std::size_t>(s.name.size(),kNameMax));
                if(!saved_forms::write(actors[i],write)){spdlog::error("Surface paint: the co-save refused an actor; body paint is not saved");return;}
                io.WriteRecordData(s.triangles);io.WriteRecordData(length);
                io.WriteRecordData(s.name.data(),length);
                marksSaved+=s.marks.size();holesSaved+=s.holes.size();
                // Ages, not times on this session's clock.
                for(auto& m:s.marks)m.made=now-m.made;
                for(auto& h:s.holes)h.made=now-h.made;
                const auto marks=static_cast<std::uint32_t>(s.marks.size()),holes=static_cast<std::uint32_t>(s.holes.size());
                io.WriteRecordData(marks);io.WriteRecordData(s.marks.data(),marks*static_cast<std::uint32_t>(sizeof(Capsule)));
                io.WriteRecordData(holes);io.WriteRecordData(s.holes.data(),holes*static_cast<std::uint32_t>(sizeof(Hole)));
            }
            spdlog::info("Surface paint: saved the paint of {} shapes ({} marks, {} holes, version {})",count,marksSaved,holesSaved,kRecordVersion);
        }catch(...){spdlog::error("Surface paint: saving body paint failed");}
    }
    void load(const F4SE::SerializationInterface& io,std::uint32_t version,std::uint32_t remaining) noexcept {
        try {
            staged.clear();
            if(version!=1&&version!=kRecordVersionRawActor&&version!=kRecordVersion){spdlog::warn("Surface paint: body paint record version {} is not read",version);return;}
            auto* handler=RE::TESDataHandler::GetSingleton();
            if(version==kRecordVersion&&!handler){spdlog::error("Surface paint: no data handler; body paint is not loaded");return;}
            const float now=paintClockNow();
            // Every read stays within the record.
            const auto read=[&](void* data,std::uint32_t bytes)->std::uint32_t {
                if(bytes>remaining)return 0;
                const auto got=io.ReadRecordData(data,bytes);remaining-=got;return got;
            };
            const auto get=[&](auto& value){return read(&value,sizeof(value))==sizeof(value);};
            // SavedForm's reader keeps `remaining` itself.
            const auto raw=[&](void* data,std::uint32_t bytes){return io.ReadRecordData(data,bytes);};
            std::uint32_t count{};
            if(!get(count))return;
            std::size_t dropped{},marksLoaded{},holesLoaded{};
            for(std::uint32_t i=0;i<count;++i) {
                Stored s{};std::uint32_t length{},marks{},holes{};
                std::optional<saved_forms::SavedForm> actor;
                if(version==kRecordVersion) {
                    actor=saved_forms::read(raw,remaining);
                    if(!actor)break;
                }else if(!get(s.actor))break;
                if(!get(s.triangles)||!get(length)||length>kNameMax)break;
                s.name.resize(length);
                if(read(s.name.data(),length)!=length||!get(marks)||marks>kMaxMarks)break;
                s.marks.resize(marks);
                if(read(s.marks.data(),marks*static_cast<std::uint32_t>(sizeof(Capsule)))!=marks*sizeof(Capsule))break;
                if(!get(holes)||holes>kMaxHoles)break;
                if(version==1) {
                    std::vector<HoleV1> old(holes);
                    if(read(old.data(),holes*static_cast<std::uint32_t>(sizeof(HoleV1)))!=holes*sizeof(HoleV1))break;
                    s.holes.reserve(holes);
                    for(const auto& h:old)s.holes.push_back(fromV1(h));
                }else {
                    s.holes.resize(holes);
                    if(read(s.holes.data(),holes*static_cast<std::uint32_t>(sizeof(Hole)))!=holes*sizeof(Hole))break;
                }
                if(actor) {
                    const auto resolved=saved_forms::resolve(*actor,SavedFormDirectory{*handler});
                    if(!resolved) {
                        if(dropped++<kDroppedLogLines)spdlog::info("Surface paint: paint of {} {:06X} dropped: {}",actor->file,actor->id,saved_forms::statusName(resolved.status));
                        continue;
                    }
                    s.actor=resolved.formID;
                }else {
                    const auto remapped=io.ResolveFormID(s.actor);
                    if(!remapped){++dropped;continue;}
                    s.actor=*remapped;
                }
                readable(s);
                for(auto& m:s.marks)m.made=now-m.made;
                for(auto& h:s.holes)h.made=now-h.made;
                marksLoaded+=s.marks.size();holesLoaded+=s.holes.size();
                staged.push_back(std::move(s));
            }
            spdlog::info("Surface paint: loaded the paint of {} shapes ({} marks, {} holes, version {}; {} of actors no longer in the game)",
                staged.size(),marksLoaded,holesLoaded,version,dropped);
        }catch(...){staged.clear();spdlog::error("Surface paint: loading body paint failed");}
    }
    void revert() noexcept {staged.clear();itemStaged.clear();}

    // WBLD version 1: a count, then per shape the weapon and the owner as
    // saved forms, the ExtraUniqueID (u32), the triangle count, the name
    // (u32 length, at most 255 bytes) and the marks (u32 count, Capsules with
    // ages). Items take no holes. A kind past the coat is read as a coat.
    namespace {constexpr std::uint32_t kItemRecordVersion=1;}
    void saveItems(const F4SE::SerializationInterface& io) noexcept {
        try {
            const float now=paintClockNow();
            std::vector<Stored> all;
            for(const auto& p:painted)if(p.shape&&p.count&&p.item.valid())
                all.push_back({0,p.name,p.triangles,{p.marks.begin(),p.marks.begin()+static_cast<std::ptrdiff_t>(p.count)},{},p.item});
            for(const auto& s:itemArchive)all.push_back(s);
            if(all.empty())return;
            auto* handler=RE::TESDataHandler::GetSingleton();
            if(!handler){spdlog::error("Surface paint: no data handler; weapon paint is not saved");return;}
            const SavedFormDirectory directory{*handler};
            struct Forms {saved_forms::SavedForm weapon,owner;};
            std::vector<Forms> forms;forms.reserve(all.size());
            std::size_t unsaved{};
            for(std::size_t i=0;i<all.size();) {
                auto weapon=saved_forms::save(all[i].item.weapon,directory);auto owner=saved_forms::save(all[i].item.owner,directory);
                if(weapon&&owner){forms.push_back({std::move(*weapon),std::move(*owner)});++i;continue;}
                if(unsaved++<kDroppedLogLines)spdlog::warn("Surface paint: weapon {:08X} of {:08X} names no loaded plugin; its paint is not saved",all[i].item.weapon,all[i].item.owner);
                all.erase(all.begin()+static_cast<std::ptrdiff_t>(i));
            }
            if(!io.OpenRecord('WBLD',kItemRecordVersion)){spdlog::error("Surface paint: the co-save refused its record; weapon paint is not saved");return;}
            const auto write=[&](const void* data,std::uint32_t bytes){return io.WriteRecordData(data,bytes);};
            io.WriteRecordData(static_cast<std::uint32_t>(all.size()));
            std::size_t marksSaved{};
            for(std::size_t i=0;i<all.size();++i) {
                auto& s=all[i];
                if(!saved_forms::write(forms[i].weapon,write)||!saved_forms::write(forms[i].owner,write)){spdlog::error("Surface paint: the co-save refused a weapon; weapon paint is not saved");return;}
                const auto length=static_cast<std::uint32_t>(std::min<std::size_t>(s.name.size(),kNameMax));
                io.WriteRecordData(s.item.unique);io.WriteRecordData(s.triangles);io.WriteRecordData(length);io.WriteRecordData(s.name.data(),length);
                for(auto& m:s.marks)m.made=now-m.made;
                const auto marks=static_cast<std::uint32_t>(s.marks.size());
                io.WriteRecordData(marks);io.WriteRecordData(s.marks.data(),marks*static_cast<std::uint32_t>(sizeof(Capsule)));
                marksSaved+=marks;
            }
            spdlog::info("Surface paint: saved the paint of {} weapon shapes ({} marks, version {})",all.size(),marksSaved,kItemRecordVersion);
        }catch(...){spdlog::error("Surface paint: saving weapon paint failed");}
    }
    void loadItems(const F4SE::SerializationInterface& io,std::uint32_t version,std::uint32_t remaining) noexcept {
        try {
            itemStaged.clear();
            if(version!=kItemRecordVersion){spdlog::warn("Surface paint: weapon paint record version {} is not read",version);return;}
            auto* handler=RE::TESDataHandler::GetSingleton();
            if(!handler){spdlog::error("Surface paint: no data handler; weapon paint is not loaded");return;}
            const float now=paintClockNow();
            const auto read=[&](void* data,std::uint32_t bytes)->std::uint32_t {
                if(bytes>remaining)return 0;
                const auto got=io.ReadRecordData(data,bytes);remaining-=got;return got;
            };
            const auto get=[&](auto& value){return read(&value,sizeof(value))==sizeof(value);};
            const auto raw=[&](void* data,std::uint32_t bytes){return io.ReadRecordData(data,bytes);};
            std::uint32_t count{};
            if(!get(count))return;
            std::size_t dropped{},marksLoaded{};
            const SavedFormDirectory directory{*handler};
            for(std::uint32_t i=0;i<count;++i) {
                auto weapon=saved_forms::read(raw,remaining);
                if(!weapon)break;
                auto owner=saved_forms::read(raw,remaining);
                if(!owner)break;
                Stored s{};std::uint32_t length{},marks{};
                if(!get(s.item.unique)||!get(s.triangles)||!get(length)||length>kNameMax)break;
                s.name.resize(length);
                if(read(s.name.data(),length)!=length||!get(marks)||marks>kMaxMarks)break;
                s.marks.resize(marks);
                if(read(s.marks.data(),marks*static_cast<std::uint32_t>(sizeof(Capsule)))!=marks*sizeof(Capsule))break;
                const auto weaponForm=saved_forms::resolve(*weapon,directory),ownerForm=saved_forms::resolve(*owner,directory);
                if(!weaponForm||!ownerForm) {
                    if(dropped++<kDroppedLogLines)spdlog::info("Surface paint: paint of weapon {} {:06X} dropped: {}",weapon->file,weapon->id,
                        saved_forms::statusName(weaponForm?ownerForm.status:weaponForm.status));
                    continue;
                }
                s.item.weapon=weaponForm.formID;s.item.owner=ownerForm.formID;
                for(auto& m:s.marks) {
                    const float kind=std::round(m.kind);
                    m.kind=kind>=0.0f&&kind<=static_cast<float>(MarkKind::Coat)?kind:static_cast<float>(MarkKind::Coat);
                    m.made=now-m.made;
                }
                marksLoaded+=s.marks.size();
                itemStaged.push_back(std::move(s));
            }
            spdlog::info("Surface paint: loaded the paint of {} weapon shapes ({} marks, version {}; {} no longer in the game)",itemStaged.size(),marksLoaded,version,dropped);
        }catch(...){itemStaged.clear();spdlog::error("Surface paint: loading weapon paint failed");}
    }
}
