#include "Decals.h"
#include "BodyCuts.h"
#include "HookSites.h"
#include "Configuration.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RPS/Runtime/Memory.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <atomic>
#include <cstring>
#include <mutex>
#include <optional>
#include <spdlog/spdlog.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace scissors::decals {
    namespace {
        // FO4VR 1.2.72 raw disassembly, checked 29 Oct 2026.
        constexpr std::uintptr_t kConstruct=0x18D2D0;   // decal record constructor (writes +0x00..+0xE1)
        constexpr std::uintptr_t kAdd=0x186D60;         // AddDecal(manager, record, force, out)
        constexpr std::uintptr_t kManager=0x5936740;    // BGSDecalManager* global (MOV RCX,[...] at 3A1CF1)
        constexpr std::uintptr_t kRandom=0x1B95900;     // random angle used for every decal roll
        constexpr std::uintptr_t kSkinRotation=0x71EAC8;// skinned geometry decal ctor: CALL random -> +0xC4
        // The record the engine fills on the stack before AddDecal. Only the
        // fields below are written; the constructor sets every other one.
        struct alignas(16) Record {
            std::array<std::byte,0xF0> bytes{};
            template<class T> void set(std::size_t offset,const T& value) {std::memcpy(bytes.data()+offset,&value,sizeof(T));}
            void vector(std::size_t offset,const RE::NiPoint3& value) {const float v[4]{value.x,value.y,value.z,0.0f};std::memcpy(bytes.data()+offset,v,sizeof(v));}
        };
        using Construct=void*(*)(Record*);
        using Add=void(*)(void*,Record*,bool,void*);
        using Random=float(*)();
        Construct construct{};Add add{};Random random{};void** manager{};
        // What the rotation call site reached: the engine's roll or another plugin's detour.
        Random rotationCallee{};
        bool installed{};
        // Degrees between surface and projection a world decal still covers;
        // the vanilla blood spray's impact data uses 85.
        constexpr float kWorldAngleThreshold=85.0f;
        // A decal's lifetime (BSTempEffect +0x10, from the 14071C860 argument):
        // past it a world decal fades for a second and a skinned one retires.
        // About four months of play.
        constexpr float kKeptSeconds=1.0e7f;
        // INI settings the decal manager reads at each use; the value is at
        // +8 of each Setting and its "name:section" pointer at +16.
        struct Limit {std::uintptr_t value;const char* name;std::uint32_t kept;std::uint32_t loaded{};};
        std::uint32_t bits(float value){std::uint32_t result{};std::memcpy(&result,&value,sizeof(result));return result;}
        std::array limits{
            // Lifetime of every skinned decal (188AF0 passes it to 71EA10).
            Limit{0x36FEC30,"fDecalLifetime:Display",bits(kKeptSeconds)},
            // Per-actor skinned decals before the oldest goes (187CB0 compares
            // the decal node's 16-bit count).
            Limit{0x36FEC00,"uMaxSkinDecalPerActor:Decals",0xFFFFu},
            // Skinned decals in the world before the oldest goes (192C94).
            Limit{0x36FEC18,"uMaxSkinDecals:Decals",0xFFFFFFFFu},
            // World decal ring; 186F80 reserves its whole size up front.
            Limit{0x36FEBE8,"uMaxDecals:Decals",16384u},
            // Skinned decals built per frame; the pending queue holds 128.
            Limit{0x36FEBD0,"iMaxSkinDecalsPerFrame:Display",128u},
            // World decals added per frame (186D60).
            Limit{0x36FEBB8,"iMaxDecalsPerFrame:Display",0x7FFFFFFFu},
        };
        bool kept{},limitsBroken{};
        // Set only around a synchronous AddDecal on this thread: the skinned
        // path constructs its geometry decal inside that call (188AF0 -> 71EA10).
        thread_local const float* rotation{};
        // The first spin the engine rolled in this thread's current skinned
        // walk, which a vanilla decal's face share reuses.
        thread_local bool rolled{};thread_local float rolledSpin{};
        float skinRotation() noexcept {
            if(const auto* value=rotation)return *value;
            const float value=rotationCallee();
            if(!rolled){rolled=true;rolledSpin=value;}
            return value;
        }
        // SCISSORS' own placement while its AddDecal runs on this thread.
        thread_local const Placement* placing{};
        // Blood on (keepAll): skinned decals cover faces.
        std::atomic<bool> coverFaces{};
        // Native bytes, or another plugin's detour there: SCISSORS only reads these.
        template<std::size_t N> bool prefix(std::uintptr_t base,std::uintptr_t rva,const std::array<std::uint8_t,N>& expected) {
            return hook_sites::callable(base+rva,expected);
        }
        // A call to `target`, or one another plugin redirected: either way the
        // site witnesses which function the engine calls there.
        bool call(std::uintptr_t base,std::uintptr_t site,std::uintptr_t target) {
            return static_cast<bool>(RPS::Runtime::HookChain::resolveCall(base+site,base+target));
        }
        RE::NiPoint3 cross(const RE::NiPoint3& a,const RE::NiPoint3& b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float dot(const RE::NiPoint3& a,const RE::NiPoint3& b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
        bool unit(RE::NiPoint3 value,RE::NiPoint3& out) {
            const float length=std::sqrt(dot(value,value));
            if(!std::isfinite(length)||length<1.0e-5f)return false;
            out={value.x/length,value.y/length,value.z/length};return true;
        }
        // The frame a skinned decal renders from, written as a record's rows
        // +0x00..+0x2C: left-handed, its top (`up`) world up projected onto the
        // surface, row 2 the projection (bench galleries, 29 Oct 2026);
        // orientation goes through the engine's spin instead. False for a
        // zero projection.
        bool uprightFrame(std::byte* rows,const RE::NiPoint3& projection,RE::NiPoint3& up,RE::NiPoint3& across) {
            RE::NiPoint3 into{};
            if(!unit(projection,into))return false;
            const RE::NiPoint3 world{0,0,1};
            if(!unit(RE::NiPoint3{world.x-into.x*dot(world,into),world.y-into.y*dot(world,into),world.z-into.z*dot(world,into)},up))up={1,0,0};
            across=cross(up,into);
            const auto top=cross(across,into);
            const float values[12]{across.x,across.y,across.z,0.0f,top.x,top.y,top.z,0.0f,into.x,into.y,into.z,0.0f};
            std::memcpy(rows,values,sizeof(values));
            return true;
        }
        bool lea(std::uintptr_t base,std::uintptr_t site,std::uintptr_t target) {
            std::array<std::uint8_t,7> bytes{};std::memcpy(bytes.data(),reinterpret_cast<void*>(base+site),7);
            std::int32_t offset{};std::memcpy(&offset,bytes.data()+3,4);
            return bytes[0]==0x48&&bytes[1]==0x8d&&bytes[2]==0x0d&&base+site+7+offset==base+target;
        }

        // BGSDecalNode vtable. Its constructor (140192730) stores it at +0, and
        // its GetRTTI slot (+0x10, 1401933A0) returns the RTTI 187CB0 matches
        // when it picks the actor's decal node among the fade node's children.
        constexpr std::uintptr_t kDecalNodeVtable=0x2C923B8;
        constexpr std::uintptr_t kDecalNodeRtti=0x5936748;
        std::uintptr_t decalNodeVtable() noexcept {
            static const std::uintptr_t verified=[]()->std::uintptr_t {
                const auto base=REL::Module::get().base();
                const auto relative=[base](std::uintptr_t site,std::size_t length)->std::uintptr_t {
                    std::int32_t offset{};std::memcpy(&offset,reinterpret_cast<const void*>(base+site+length-4),4);
                    return base+site+length+offset;
                };
                std::uintptr_t rttiSlot{};std::memcpy(&rttiSlot,reinterpret_cast<const void*>(base+kDecalNodeVtable+0x10),8);
                const bool valid=prefix(base,0x192756,std::array<std::uint8_t,3>{0x48,0x8d,0x05})&&relative(0x192756,7)==base+kDecalNodeVtable&&
                    rttiSlot==base+0x1933A0&&prefix(base,0x1933A0,std::array<std::uint8_t,3>{0x48,0x8d,0x05})&&
                    prefix(base,0x1933A7,std::array<std::uint8_t,1>{0xc3})&&relative(0x1933A0,7)==base+kDecalNodeRtti&&
                    prefix(base,0x187D16,std::array<std::uint8_t,3>{0x4c,0x8d,0x2d})&&relative(0x187D16,7)==base+kDecalNodeRtti;
                if(!valid)spdlog::error("Decal node identity preflight failed; scene walks include wound decals");
                return valid?base+kDecalNodeVtable:0;
            }();
            return verified;
        }

        // BSLightingShaderProperty's vtable, stored by its constructor
        // (1427A23B0: LEA RAX,[vtable] at 1427A23C2). Its flags (+0x30) set
        // bits by index through 14278EDA0 (31 depth test, 32 depth write).
        constexpr std::uintptr_t kLightingShaderVtable=0x30A5C18,kLightingShaderStore=0x27A23C2;
        constexpr std::size_t kShaderFlags=0x30,kAlphaFlags=0x28;
        constexpr std::uint64_t kPaletteTint=1ull<<4,kHairTint=1ull<<18;
        std::uintptr_t lightingShaderVtable() noexcept {
            static const std::uintptr_t verified=[]()->std::uintptr_t {
                const auto base=REL::Module::get().base();
                std::int32_t offset{};std::memcpy(&offset,reinterpret_cast<const void*>(base+kLightingShaderStore+3),4);
                const bool valid=prefix(base,kLightingShaderStore,std::array<std::uint8_t,3>{0x48,0x8d,0x05})&&
                    base+kLightingShaderStore+7+offset==base+kLightingShaderVtable;
                if(!valid)spdlog::error("Lighting shader identity preflight failed; hair overlays take no blood");
                return valid?base+kLightingShaderVtable:0;
            }();
            return verified;
        }
        // The lighting shader's material (property +0x58: SetMaterial 14278EF20
        // releases the old one there and stores the new) is built from the
        // property's flags (142792CC0): face (bit 10) takes
        // BSLightingShaderMaterialFace, else skin tint (bit 21) takes
        // BSLightingShaderMaterialSkinTint. Their vtables, stored by each
        // constructor and destructor (Face 14280F140 / 14280F190, SkinTint
        // 14280F650 / 14280F690), report features 4 and 5 (14280F410,
        // 14280F7D0). In the vanilla BGSMs human, child and ghoul bodies and
        // hands set skin tint, their heads and super mutants' FaceGen heads
        // face; outfits, armour and the super mutant body (the creature
        // template) set neither.
        constexpr std::size_t kShaderMaterial=0x58;
        constexpr std::uintptr_t kFaceMaterialVtable=0x30B62B8,kFaceMaterialStore=0x280F14E;
        constexpr std::uintptr_t kSkinTintMaterialVtable=0x30B6358,kSkinTintMaterialStore=0x280F65E;
        struct SkinMaterials {std::uintptr_t face{},skinTint{};};
        SkinMaterials skinMaterials() noexcept {
            static const SkinMaterials verified=[]()->SkinMaterials {
                const auto base=REL::Module::get().base();
                const auto stores=[&](std::uintptr_t site,std::uintptr_t vtable) {
                    std::int32_t offset{};std::memcpy(&offset,reinterpret_cast<const void*>(base+site+3),4);
                    return prefix(base,site,std::array<std::uint8_t,3>{0x48,0x8d,0x05})&&base+site+7+offset==base+vtable;
                };
                const bool valid=stores(kFaceMaterialStore,kFaceMaterialVtable)&&stores(kSkinTintMaterialStore,kSkinTintMaterialVtable);
                if(!valid){spdlog::error("Skin material identity preflight failed; wounds lay no trauma halo");return {};}
                return {base+kFaceMaterialVtable,base+kSkinTintMaterialVtable};
            }();
            return verified;
        }

        // Faces. FaceGen heads, mouths and eyes are BSDynamicTriShape: their
        // positions live in a separate block the facial animation rewrites
        // (half4 in a 12-byte stride, under the shape's spinlock) and their
        // static vertex records carry none. The skinned decal walk (14018E190)
        // skips them, and the decal builder (14071F0D0) could not use them: its
        // CPU skinner (141DB2BE0) reads half4 positions at the start of each
        // static record. A face decal therefore goes to a static copy of the
        // part, built the way the engine's own dynamic-to-static converter
        // (141DB5A30) builds one, but without taking the part's renderer data:
        // the current positions in front of each static record, the part's
        // indices, segment data and skin instance, and its shader property (the
        // walk finds the actor's decal node through its fade node, 187CB0).
        // The built decal shares the part's skin instance, so the head and neck
        // bones carry it; it keeps the expression of the moment it was made.
        // Raw disassembly.
        constexpr std::uintptr_t kRenderer=0x6239340;      // renderer singleton passed to every buffer call
        constexpr std::uintptr_t kHeap=0x392E400,kHeapState=0x392E880; // main heap and its init state (2 = ready)
        constexpr std::uintptr_t kHeapInit=0x1B91DD0,kAllocate=0x1B91950;
        constexpr std::uintptr_t kVertexDesc=0x1C31DE0;    // geometry -> renderer data's vertex desc
        constexpr std::uintptr_t kReadBack=0x1D90640,kReleaseReadBack=0x1D907B0; // CPU vertex and index blocks
        constexpr std::uintptr_t kLockDynamic=0x1C43BA0,kUnlockDynamic=0x1C43BD0;
        constexpr std::uintptr_t kCreateVertexBuffer=0x1D8FE20,kCreateRendererData=0x1D8E620,kReleaseVertexBuffer=0x1D90190;
        constexpr std::uintptr_t kSubIndexTriShape=0x1D56860; // (this, rendererData, desc, vertices, triangles, segments)
        constexpr std::uintptr_t kSetName=0x1C16C20,kSetSkin=0x1C31C80;
        // Geometry fields (BSGeometry/BSTriShape, VR).
        constexpr std::size_t kWorld=0x70,kWorldBound=0xB0,kAlpha=0x170,kShader=0x178,kSkin=0x180,kRendererData=0x188,
            kDesc=0x190,kTriangles=0x1A0,kVertices=0x1A4;
        constexpr std::uint64_t kHasPosition=1ull<<44,kHasNormal=1ull<<47,kEyeData=1ull<<52;
        using HeapInit=void(*)(void*,void*);using Allocate=void*(*)(void*,std::size_t,std::uint32_t,bool);
        using VertexDesc=std::uint64_t(*)(void*);
        using ReadBack=std::uintptr_t*(*)(void*,void*,bool);using ReleaseReadBack=void(*)(void*,std::uintptr_t*);
        using LockDynamic=std::byte*(*)(void*);using UnlockDynamic=void(*)(void*);
        using CreateVertexBuffer=void*(*)(void*,std::uint32_t*,const void*,std::uint64_t,std::uint64_t);
        using CreateRendererData=void*(*)(void*,void*,std::uint64_t,const void*,std::uint32_t);
        using ReleaseVertexBuffer=void(*)(void*,void*);
        using SubIndexTriShape=void*(*)(void*,void*,std::uint64_t,std::uint16_t,std::uint32_t,std::uint32_t);
        using SetName=void(*)(void*,const void*);using SetSkin=void(*)(void*,void*);
        // Skin crossings: the decal builder's own CPU pose of a mesh (14071F0D0
        // reads the geometry back, then skins it with the current frame's bones).
        // Every readback ends in 141D9FE20(vertex holder, index holder), which
        // copies from the holders' CPU copies or else stalls on a GPU readback.
        constexpr std::uintptr_t kReadBackIndices=0x1D90660,kSkinOnCpu=0x1DB2BE0,kFrame=0x65A2B48;
        using ReadBackIndices=std::uintptr_t*(*)(void*,void*,bool);
        // (geometry, positions out, normals out or null, frame, readback): one
        // float4 per vertex each, positions relative to the world translation.
        // A dynamic shape's positions come from its locked dynamic block.
        using SkinOnCpu=void(*)(void*,float*,float*,std::uint32_t,std::uintptr_t*);
        struct Engine {
            HeapInit heapInit{};Allocate allocate{};VertexDesc vertexDesc{};ReadBack readBack{};ReleaseReadBack releaseReadBack{};
            LockDynamic lock{};UnlockDynamic unlock{};CreateVertexBuffer vertexBuffer{};CreateRendererData rendererData{};
            ReleaseVertexBuffer releaseVertexBuffer{};SubIndexTriShape subIndexTriShape{};SetName setName{};SetSkin setSkin{};
            ReadBackIndices readBackIndices{};SkinOnCpu skinOnCpu{};const std::uint32_t* frame{};
            void* renderer{};void* heap{};std::uint32_t* heapState{};
        } engine;
        bool faces{};
        template<class T> T& at(void* object,std::size_t offset){return *reinterpret_cast<T*>(static_cast<std::byte*>(object)+offset);}
        template<class T> T vcall(void* object,std::size_t slot){return reinterpret_cast<T(*)(void*)>(at<void**>(object,0)[slot/8])(object);}
        // The converter's static vertex desc (141DB5A30): VF_VERTEX on, full
        // precision and the dynamic stride off, the stride and every present
        // attribute's offset moved 8 bytes back for the half4 position.
        std::uint64_t staticDesc(std::uint64_t desc) {
            auto result=(desc&0xBFBFFFFFFFFFFF00ull)|kHasPosition|((((desc&0xFull)*4+8)>>2)&0xF);
            for(unsigned k=0;k<9;++k) {
                const auto present=(1ull<<(45+k))|(1ull<<(55+k));
                const unsigned shift=8+4*k;
                if(result&present)result=(result&~(0xFull<<shift))|(((((result>>shift)&0xF)*4+8)>>2)<<shift);
            }
            return result;
        }
        // Half floats: the dynamic block's positions (141C43C80 writes half4).
        float fromHalf(std::uint16_t h) {
            const std::uint32_t sign=(h&0x8000u)<<16,exponent=(h>>10)&0x1Fu,mantissa=h&0x3FFu;
            if(exponent==0)return (sign?-1.0f:1.0f)*static_cast<float>(mantissa)*(1.0f/16777216.0f);
            const std::uint32_t bits=exponent==31?sign|0x7F800000u|(mantissa<<13):sign|((exponent+112)<<23)|(mantissa<<13);
            float value{};std::memcpy(&value,&bits,4);return value;
        }
        std::uint16_t toHalf(float value) {
            std::uint32_t bits{};std::memcpy(&bits,&value,4);
            const std::uint16_t sign=static_cast<std::uint16_t>((bits>>16)&0x8000u);
            const int exponent=static_cast<int>((bits>>23)&0xFFu)-112;
            if(exponent<=0)return sign;
            if(exponent>=31)return static_cast<std::uint16_t>(sign|0x7C00u);
            const std::uint32_t rounded=(bits&0x7FFFFFu)+0x1000u; // round to nearest
            if(rounded&0x800000u)return exponent+1>=31?static_cast<std::uint16_t>(sign|0x7C00u):static_cast<std::uint16_t>(sign|((exponent+1)<<10));
            return static_cast<std::uint16_t>(sign|(exponent<<10)|(rounded>>13));
        }
        // A face mark has the face's own vertices, so it lies at exactly the
        // face's depth, and the face (drawn after it) wins those ties in whole
        // triangles: the mark shows full of angular holes, even on a still
        // face (bench, 30 Oct 2026). The copy therefore stands off the skin
        // along each vertex normal (the record's UBYTE4 normal, bind space) by
        // the developer INI's FaceWoundLift, the same everywhere: a smaller
        // lift where the skin turns away brings the holes back there.
        // Which face triangles a wound covers. The decal builder (14071F0D0,
        // 140721790, 140721230) keeps every whole triangle that faces the
        // projection and overlaps the texture square, at any depth: it computes
        // each vertex's depth and never tests it, and its only angle limit is
        // one vertex normal within ~87 degrees of the projection (|n.d| > 0.05).
        // On a face that paints separate pieces wherever the face turns back
        // toward the shot: the nostril, the fold beside the nose, the lip. A
        // face copy therefore keeps the skin connected to the wound: triangles
        // the builder keeps (facing the projection, the body's rule too, so
        // marks match at the neck seam; any steeper cut leaves straight-edged
        // holes) inside the square's circle, reached across shared edges from those
        // within kOnFace of the wound's skin point, or, when the wound lies on
        // the body, from those within `seam` of it, so a wound by the neck runs
        // on across the head mesh's seam. The rest become degenerate (one index
        // three times: no area, so the builder's facing test drops them),
        // which keeps the part's segment ranges valid.
        struct Cover {RE::NiPoint3 into{},surface{};float side{},seam{};};
        constexpr float kOnFace=1.5f;
        RE::NiPoint3 difference(const RE::NiPoint3& a,const RE::NiPoint3& b) {return {a.x-b.x,a.y-b.y,a.z-b.z};}
        // A face part read back and posed as now, relative to the wound's skin
        // point (the builder's steps, 14071F0D0). Owns its readback.
        struct Posed {
            void* part{};std::uintptr_t* blocks{};const std::uint16_t* indices{};std::uint32_t triangles{};
            std::vector<RE::NiPoint3> points;
            Posed()=default;Posed(const Posed&)=delete;Posed& operator=(const Posed&)=delete;
            Posed(Posed&& other) noexcept:part(other.part),blocks(std::exchange(other.blocks,nullptr)),indices(other.indices),triangles(other.triangles),points(std::move(other.points)) {}
            ~Posed(){if(blocks)engine.releaseReadBack(engine.renderer,blocks);}
        };
        // One mesh as the decal builder poses it now: world positions and the
        // index list it draws with. CPU skinning is what a wound costs, and one
        // hit asks for the same meshes several times (the wound's crossing, the
        // face cover's centre, each face part's pose, an exit wound), so while a
        // SkinSession is open on a thread each mesh is posed once there. The
        // pose cannot change inside one synchronous call chain, so the answers
        // are the ones a fresh pose would give. `usable` false: a mesh that
        // cannot be read without the GPU, remembered so it is not asked again.
        // bind: each vertex's stored position (the skin's bind space, which the
        // skinning shader reads), decoded from the CPU copy (block 5).
        struct SkinnedMesh {
            void* mesh{};void* rendererData{};std::uint16_t vertices{};bool usable{};std::uint32_t triangles{};
            mutable float longestEdge{-1.0f};   // posed, found on the first search of this pose
            std::vector<RE::NiPoint3> world,bind,normals;std::vector<std::uint16_t> indices;
        };
        constexpr std::uint64_t kFullPrecision=1ull<<54;
        float halfToFloat(std::uint16_t h) {
            const std::uint32_t sign=(h&0x8000u)<<16,exponent=(h>>10)&0x1Fu,mantissa=h&0x3FFu;
            std::uint32_t bits{};
            if(exponent==0)bits=mantissa?0:sign; // subnormal halves are far below a vertex's precision
            else if(exponent==31)bits=sign|0x7F800000u|(mantissa<<13);
            else bits=sign|((exponent+112)<<23)|(mantissa<<13);
            if(exponent==0&&mantissa){const float value=static_cast<float>(mantissa)*5.9604645e-8f;return sign?-value:value;}
            float out{};std::memcpy(&out,&bits,4);return out;
        }
        // Stored positions at vertex offset 0: half4 (xyz, bitangent.x) or float4 at full precision.
        // Stored normals (when the desc has them) at nibble 4 * 4: unorm bytes, n = b / 255 * 2 - 1.
        void decodeNormals(const std::byte* vertices,std::uint64_t desc,std::uint16_t count,std::vector<RE::NiPoint3>& normals) {
            const std::size_t stride=static_cast<std::size_t>(desc&0xF)*4;
            normals.clear();
            if(vertices&&(desc&kHasNormal)) {
                const std::size_t offset=static_cast<std::size_t>((desc>>16)&0xF)*4;
                if(offset+3<stride) {
                    normals.resize(count);
                    for(std::size_t i=0;i<count;++i) {
                        const auto* n=reinterpret_cast<const std::uint8_t*>(vertices+i*stride+offset);
                        normals[i]={n[0]/127.5f-1.0f,n[1]/127.5f-1.0f,n[2]/127.5f-1.0f};
                    }
                }
            }
        }
        bool decodeBind(const std::byte* vertices,std::uint64_t desc,std::uint16_t count,std::vector<RE::NiPoint3>& bind,std::vector<RE::NiPoint3>& normals) {
            const std::size_t stride=static_cast<std::size_t>(desc&0xF)*4;
            normals.clear();
            if(!vertices||!(desc&kHasPosition)||stride<8)return false;
            decodeNormals(vertices,desc,count,normals);
            bind.resize(count);
            for(std::size_t i=0;i<count;++i) {
                const std::byte* v=vertices+i*stride;
                if(desc&kFullPrecision) {float p[3];std::memcpy(p,v,12);bind[i]={p[0],p[1],p[2]};}
                else {std::uint16_t h[3];std::memcpy(h,v,6);bind[i]={halfToFloat(h[0]),halfToFloat(h[1]),halfToFloat(h[2])};}
                if(!std::isfinite(bind[i].x)||!std::isfinite(bind[i].y)||!std::isfinite(bind[i].z))return false;
            }
            return true;
        }
        // A dynamic shape's stored positions: the half4 records of its locked
        // dynamic block (the shader reads them as POSITION). FaceGen writes the
        // current expression there, so a mark keyed to them moves a little
        // with the face's expression.
        bool decodeDynamic(void* mesh,const std::byte* records,std::uint64_t desc,std::uint16_t count,std::vector<RE::NiPoint3>& bind,std::vector<RE::NiPoint3>& normals) {
            const std::size_t stride=static_cast<std::size_t>(at<std::uint64_t>(mesh,kDesc)>>2)&0x3C;
            if(stride<8||!vcall<void*>(mesh,0x58))return false;
            decodeNormals(records,desc,count,normals);
            bind.resize(count);
            bool finite=true;
            const auto* positions=engine.lock(mesh);
            if(positions)for(std::size_t i=0;i<count&&finite;++i) {
                std::uint16_t h[3];std::memcpy(h,positions+i*stride,6);
                bind[i]={halfToFloat(h[0]),halfToFloat(h[1]),halfToFloat(h[2])};
                finite=std::isfinite(bind[i].x)&&std::isfinite(bind[i].y)&&std::isfinite(bind[i].z);
            }
            engine.unlock(mesh);
            return positions&&finite;
        }
        struct SkinCache {std::uint32_t sessions{};std::size_t used{};std::vector<SkinnedMesh> entries;};
        std::atomic<std::uint64_t> skinMeshes{},skinVertices{},skinReadBack{},skinSkin{},skinDecode{};
        std::uint64_t ticksNow(){LARGE_INTEGER t{};QueryPerformanceCounter(&t);return static_cast<std::uint64_t>(t.QuadPart);}
        // A static mesh's stored vertices, normals and drawn index list never
        // change, while its pose does every frame: each thread keeps the
        // decoded copies of the meshes it posed last (kStoredMeshes, least
        // recently used goes), keyed by mesh, renderer data, vertex count and
        // format and the index list it draws (a cut or dismembered shape's
        // own buffer is a new key). FaceGen parts are never kept: their
        // stored positions carry the face's expression.
        constexpr std::size_t kStoredMeshes=48;
        struct StoredMesh {
            void* mesh{};void* rendererData{};void* indexSource{};std::uint16_t vertices{};std::uint32_t triangles{};std::uint64_t desc{},used{};
            std::vector<RE::NiPoint3> bind,normals;std::vector<std::uint16_t> indices;
        };
        struct MeshStore {std::vector<StoredMesh> meshes;std::uint64_t clock{};};
        MeshStore& meshStore() {thread_local MeshStore store;return store;}
        StoredMesh* storedMesh(void* mesh,void* rendererData,void* indexSource,std::uint16_t vertices,std::uint32_t triangles,std::uint64_t desc) {
            auto& store=meshStore();
            for(auto& m:store.meshes)
                if(m.mesh==mesh&&m.rendererData==rendererData&&m.indexSource==indexSource&&m.vertices==vertices&&m.triangles==triangles&&m.desc==desc){
                    m.used=++store.clock;return &m;
                }
            return nullptr;
        }
        StoredMesh& storeMesh() {
            auto& store=meshStore();
            if(store.meshes.size()<kStoredMeshes)return store.meshes.emplace_back();
            return *std::min_element(store.meshes.begin(),store.meshes.end(),[](const StoredMesh& a,const StoredMesh& b){return a.used<b.used;});
        }
        SkinCache& skinCache() {thread_local SkinCache cache;return cache;}
        // A buffer holder 141D9FE20 copies from without the GPU: CPU copy kept
        // (+0x8) and not pending (+0x4C).
        bool onCpu(void* holder) {return holder&&at<void*>(holder,0x8)&&!at<std::uint8_t>(holder,0x4C);}
        // The builder's steps (14071F0D0): read the mesh back, take the custom
        // index buffer a dismembered sub-index shape draws with (+0x200, its
        // count at +0x1C0 of the +0x68 cast), skin on the CPU. Meshes without
        // CPU copies are skipped: reading them back would stall the hit thread
        // on the GPU. The pointer holds until the next call on this thread.
        const SkinnedMesh* skinnedMesh(void* mesh) {
            auto& cache=skinCache();
            const auto vertices=at<std::uint16_t>(mesh,kVertices);
            void* rendererData=at<void*>(mesh,kRendererData);
            if(!vertices||!rendererData)return nullptr;
            if(!cache.sessions)cache.used=0;
            for(std::size_t i=0;i<cache.used;++i) {
                const auto& known=cache.entries[i];
                if(known.mesh==mesh&&known.rendererData==rendererData&&known.vertices==vertices)return known.usable?&known:nullptr;
            }
            if(cache.used==cache.entries.size())cache.entries.emplace_back();
            auto& entry=cache.entries[cache.used++];
            entry.mesh=mesh;entry.rendererData=rendererData;entry.vertices=vertices;entry.usable=false;entry.triangles=0;entry.longestEdge=-1.0f;
            if(!onCpu(at<void*>(rendererData,0x8))||!onCpu(at<void*>(rendererData,0x10)))return nullptr;
            void* customBuffer=vcall<void*>(mesh,0x200);
            void* subIndex=vcall<void*>(mesh,0x68);
            const bool custom=customBuffer&&subIndex;
            if(custom&&!onCpu(customBuffer))return nullptr;
            const auto t0=ticksNow();
            auto* blocks=engine.readBack(engine.renderer,rendererData,true);
            if(!blocks)return nullptr;
            auto* customBlocks=custom?engine.readBackIndices(engine.renderer,customBuffer,true):nullptr;
            const auto t1=ticksNow();
            skinReadBack+=t1-t0;++skinMeshes;skinVertices+=vertices;
            const auto* indexBlocks=custom?customBlocks:blocks;
            const std::uint32_t triangles=custom?at<std::uint32_t>(subIndex,0x1C0)/3:at<std::uint32_t>(mesh,kTriangles);
            const auto* indices=indexBlocks&&indexBlocks[0]==0?reinterpret_cast<const std::uint16_t*>(indexBlocks[6]):nullptr;
            if(indices&&blocks[0]==0&&blocks[5]&&triangles) {
                const auto desc=engine.vertexDesc(mesh);
                void* indexSource=custom?customBuffer:rendererData;
                const StoredMesh* known=(desc&kHasPosition)?storedMesh(mesh,rendererData,indexSource,vertices,triangles,desc):nullptr;
                thread_local std::vector<float> positions;
                positions.resize(static_cast<std::size_t>(vertices)*4);
                engine.skinOnCpu(mesh,positions.data(),nullptr,*engine.frame,blocks);
                const auto t2=ticksNow();skinSkin+=t2-t1;
                const auto& origin=at<RE::NiPoint3>(mesh,kWorld+0x30);
                entry.world.resize(vertices);
                for(std::size_t i=0;i<vertices;++i)entry.world[i]={positions[i*4]+origin.x,positions[i*4+1]+origin.y,positions[i*4+2]+origin.z};
                entry.triangles=triangles;entry.usable=true;
                if(known) {
                    entry.indices=known->indices;entry.bind=known->bind;entry.normals=known->normals;
                }
                else {
                    entry.indices.assign(indices,indices+static_cast<std::size_t>(triangles)*3);
                    const auto* records=reinterpret_cast<const std::byte*>(blocks[5]);
                    const bool decoded=(desc&kHasPosition)?decodeBind(records,desc,vertices,entry.bind,entry.normals):
                        decodeDynamic(mesh,records,desc,vertices,entry.bind,entry.normals);
                    if(!decoded){entry.bind.clear();entry.normals.clear();}
                    else if(desc&kHasPosition) {
                        auto& slot=storeMesh();
                        slot.mesh=mesh;slot.rendererData=rendererData;slot.indexSource=indexSource;slot.vertices=vertices;slot.triangles=triangles;
                        slot.desc=desc;slot.used=++meshStore().clock;slot.bind=entry.bind;slot.normals=entry.normals;slot.indices=entry.indices;
                    }
                }
                skinDecode+=ticksNow()-t2;
            }
            if(customBlocks)engine.releaseReadBack(engine.renderer,customBlocks);
            engine.releaseReadBack(engine.renderer,blocks);
            return entry.usable?&entry:nullptr;
        }
        // The pose's longest triangle edge, found once per pose: the searches
        // below skip every triangle with no corner that close to what they seek.
        float longestEdgeOf(const SkinnedMesh& mesh) {
            if(mesh.longestEdge>=0.0f)return mesh.longestEdge;
            const auto& world=mesh.world;
            const std::size_t count=world.size();
            const auto* indices=mesh.indices.data();
            float longest=0.0f;
            for(std::size_t t=0;t<mesh.triangles;++t) {
                const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
                if(i0>=count||i1>=count||i2>=count)continue;
                const RE::NiPoint3 e0{world[i1].x-world[i0].x,world[i1].y-world[i0].y,world[i1].z-world[i0].z};
                const RE::NiPoint3 e1{world[i2].x-world[i1].x,world[i2].y-world[i1].y,world[i2].z-world[i1].z};
                const RE::NiPoint3 e2{world[i0].x-world[i2].x,world[i0].y-world[i2].y,world[i0].z-world[i2].z};
                longest=std::max({longest,e0.x*e0.x+e0.y*e0.y+e0.z*e0.z,e1.x*e1.x+e1.y*e1.y+e1.z*e1.z,e2.x*e2.x+e2.y*e2.y+e2.z*e2.z});
            }
            mesh.longestEdge=std::sqrt(longest);
            return mesh.longestEdge;
        }
        // A mesh this thread's open session has already posed, or null.
        const SkinnedMesh* posedInSession(void* mesh,std::uint16_t vertices) {
            auto& cache=skinCache();
            if(!cache.sessions)return nullptr;
            for(std::size_t i=0;i<cache.used;++i) {
                const auto& known=cache.entries[i];
                if(known.mesh==mesh&&known.rendererData==at<void*>(mesh,kRendererData)&&known.vertices==vertices&&known.usable)return &known;
            }
            return nullptr;
        }
        bool pose(void* part,const RE::NiPoint3& surface,Posed& posed) {
            const auto desc=engine.vertexDesc(part);
            const auto vertices=at<std::uint16_t>(part,kVertices);const auto triangles=at<std::uint32_t>(part,kTriangles);
            void* renderer=at<void*>(part,kRendererData);
            if(desc&kHasPosition||!renderer||!vertices||!triangles||!(desc&0xF))return false;
            if((static_cast<std::uint32_t>(at<std::uint64_t>(part,kDesc)>>2)&0x3C)<8)return false;
            posed.blocks=engine.readBack(engine.renderer,renderer,true);
            if(!posed.blocks||!posed.blocks[5])return false;
            posed.indices=reinterpret_cast<const std::uint16_t*>(posed.blocks[0]==0?posed.blocks[6]:static_cast<std::uint32_t>(posed.blocks[4])+posed.blocks[5]);
            if(!posed.indices)return false;
            posed.part=part;posed.triangles=triangles;
            if(const auto* known=posedInSession(part,vertices)) {
                posed.points.resize(vertices);
                for(std::size_t i=0;i<vertices;++i)posed.points[i]={known->world[i].x-surface.x,known->world[i].y-surface.y,known->world[i].z-surface.z};
                return true;
            }
            thread_local std::vector<float> skinned;
            skinned.resize(static_cast<std::size_t>(vertices)*4);
            engine.skinOnCpu(part,skinned.data(),nullptr,*engine.frame,posed.blocks);
            const auto& origin=at<RE::NiPoint3>(part,kWorld+0x30);
            posed.points.resize(vertices);
            for(std::size_t i=0;i<vertices;++i)
                posed.points[i]={skinned[i*4]+origin.x-surface.x,skinned[i*4+1]+origin.y-surface.y,skinned[i*4+2]+origin.z-surface.z};
            return true;
        }
        // The part's index list with the triangles the wound does not cover
        // made degenerate (see Cover), seeded within `seed` of the skin point;
        // false when it covers none.
        bool selectCovered(const Posed& posed,const Cover& cover,float seed,std::vector<std::uint16_t>& covered) {
            const auto& points=posed.points;
            const auto vertices=static_cast<std::uint32_t>(points.size());
            const std::size_t count=posed.triangles;
            covered.assign(posed.indices,posed.indices+count*3);
            constexpr std::uint8_t kOut=0,kFacing=1,kCovered=2;
            thread_local std::vector<std::uint8_t> state;state.assign(count,kOut);
            thread_local std::vector<float> nearest;nearest.assign(count,0.0f);
            const float circle=cover.side*0.71f;
            for(std::size_t t=0;t<count;++t) {
                const auto i0=covered[t*3],i1=covered[t*3+1],i2=covered[t*3+2];
                if(i0>=vertices||i1>=vertices||i2>=vertices)continue;
                const auto &p0=points[i0],&p1=points[i1],&p2=points[i2];
                // Outward normal (v1-v0)x(v2-v0), as the builder's facing test.
                const auto n=cross(difference(p1,p0),difference(p2,p0));
                const float area=std::sqrt(dot(n,n));
                if(!std::isfinite(area)||area<=0.0f||dot(n,cover.into)>=0.0f)continue;
                const RE::NiPoint3 centre{(p0.x+p1.x+p2.x)/3.0f,(p0.y+p1.y+p2.y)/3.0f,(p0.z+p1.z+p2.z)/3.0f};
                const float along=dot(centre,cover.into);
                if(dot(centre,centre)-along*along>circle*circle)continue;
                state[t]=kFacing;nearest[t]=std::sqrt(std::min({dot(p0,p0),dot(p1,p1),dot(p2,p2)}));
            }
            // Edges join across UV seams too: vertices are welded by position.
            thread_local std::unordered_map<std::uint64_t,std::uint32_t> welds;welds.clear();
            thread_local std::vector<std::uint32_t> weldOf;weldOf.assign(vertices,UINT32_MAX);
            const auto weld=[&](std::uint16_t i) {
                if(weldOf[i]==UINT32_MAX) {
                    const auto grid=[](float v){return static_cast<std::uint64_t>(std::llround(v*64.0f)+(1ll<<20))&0x1FFFFFu;};
                    const auto& p=points[i];
                    weldOf[i]=welds.try_emplace(grid(p.x)<<42|grid(p.y)<<21|grid(p.z),static_cast<std::uint32_t>(welds.size())).first->second;
                }
                return weldOf[i];
            };
            const auto edge=[&](std::size_t t,int e) {
                const auto a=weld(covered[t*3+e]),b=weld(covered[t*3+(e+1)%3]);
                return a<b?std::uint64_t{a}<<32|b:std::uint64_t{b}<<32|a;
            };
            // Per edge, a list of the facing triangles' half-edges along it.
            thread_local std::unordered_map<std::uint64_t,std::uint32_t> firstHalf;firstHalf.clear();
            thread_local std::vector<std::uint32_t> nextHalf;nextHalf.assign(count*3,UINT32_MAX);
            thread_local std::vector<std::uint32_t> queue;queue.clear();
            for(std::size_t t=0;t<count;++t) {
                if(state[t]!=kFacing)continue;
                for(int e=0;e<3;++e) {
                    const auto half=static_cast<std::uint32_t>(t*3+e);
                    const auto [slot,added]=firstHalf.try_emplace(edge(t,e),half);
                    if(!added){nextHalf[half]=slot->second;slot->second=half;}
                }
                if(nearest[t]<=seed){state[t]=kCovered;queue.push_back(static_cast<std::uint32_t>(t));}
            }
            while(!queue.empty()) {
                const std::size_t t=queue.back();queue.pop_back();
                for(int e=0;e<3;++e) {
                    const auto found=firstHalf.find(edge(t,e));
                    for(auto half=found==firstHalf.end()?UINT32_MAX:found->second;half!=UINT32_MAX;half=nextHalf[half]) {
                        const std::size_t other=half/3;
                        if(state[other]==kFacing){state[other]=kCovered;queue.push_back(static_cast<std::uint32_t>(other));}
                    }
                }
            }
            bool any=false;
            for(std::size_t t=0;t<count;++t) {
                if(state[t]==kCovered)any=true;else covered[t*3+1]=covered[t*3+2]=covered[t*3];
            }
            return any;
        }
        // A static copy of a posed part carrying the given triangles, holding
        // one reference; null when it cannot be built.
        RE::NiPointer<RE::NiAVObject> staticCopy(const Posed& posed,const std::vector<std::uint16_t>& covered) {
            void* part=posed.part;
            const auto desc=engine.vertexDesc(part);
            const auto vertices=at<std::uint16_t>(part,kVertices);const auto triangles=posed.triangles;
            const std::uint32_t stride=static_cast<std::uint32_t>(desc&0xF)*4,copyStride=stride+8;
            const std::uint32_t dynamicStride=static_cast<std::uint32_t>(at<std::uint64_t>(part,kDesc)>>2)&0x3C;
            if(vertices!=posed.points.size()||covered.size()!=static_cast<std::size_t>(triangles)*3)return {};
            const auto* records=reinterpret_cast<const std::byte*>(posed.blocks[5]);
            const auto copyDesc=staticDesc(desc);
            void* rendererData{};
            {
                std::vector<std::byte> copy(static_cast<std::size_t>(vertices)*copyStride);
                const float lift=Configuration::instance().tuning(config::Number::FaceWoundLift);
                const bool normals=(desc&kHasNormal)!=0&&lift>0.0f;
                const std::uint32_t normalOffset=static_cast<std::uint32_t>((desc>>16)&0xF)*4;
                const auto* positions=engine.lock(part);
                if(positions) {
                    for(std::size_t i=0;i<vertices;++i) {
                        std::memcpy(copy.data()+i*copyStride,positions+i*dynamicStride,8);
                        std::memcpy(copy.data()+i*copyStride+8,records+i*stride,stride);
                        if(normals) {
                            auto* half=reinterpret_cast<std::uint16_t*>(copy.data()+i*copyStride);
                            const auto* normal=reinterpret_cast<const std::uint8_t*>(records+i*stride+normalOffset);
                            for(int axis=0;axis<3;++axis)
                                half[axis]=toHalf(fromHalf(half[axis])+(static_cast<float>(normal[axis])*(2.0f/255.0f)-1.0f)*lift);
                        }
                    }
                }
                engine.unlock(part);
                std::uint32_t bytes=static_cast<std::uint32_t>(copy.size());
                if(void* buffer=positions?engine.vertexBuffer(engine.renderer,&bytes,copy.data(),0,copyDesc):nullptr) {
                    rendererData=engine.rendererData(engine.renderer,buffer,copyDesc,covered.data(),triangles*3);
                    engine.releaseVertexBuffer(engine.renderer,buffer);
                }
            }
            if(!rendererData)return {};
            if(*engine.heapState!=2)engine.heapInit(engine.heap,engine.heapState);
            void* memory=engine.allocate(engine.heap,0x1D0,0x10,true);
            if(!memory)return {};
            RE::NiPointer<RE::NiAVObject> shape{static_cast<RE::NiAVObject*>(engine.subIndexTriShape(memory,rendererData,copyDesc,vertices,triangles,0))};
            void* copy=shape.get();
            // SetSegmentData (+0x1F8) references the part's segments, as the converter does.
            reinterpret_cast<void(*)(void*,void*)>(at<void**>(copy,0)[0x1F8/8])(copy,vcall<void*>(part,0x1F0));
            engine.setSkin(copy,at<void*>(part,kSkin));
            auto*& shader=at<RE::NiRefObject*>(copy,kShader);
            if(auto* own=at<RE::NiRefObject*>(part,kShader))own->IncRefCount();
            if(shader)shader->DecRefCount();
            shader=at<RE::NiRefObject*>(part,kShader);
            engine.setName(copy,static_cast<std::byte*>(part)+0x10);
            // World transform and bound: the builder copies the source's world
            // transform onto the decal and skins with its translation.
            std::memcpy(static_cast<std::byte*>(copy)+kWorld,static_cast<std::byte*>(part)+kWorld,0x50);
            return shape;
        }
        // A face part that can take a decal: a dynamic, skinned, opaque shape
        // (hair, lashes and eye wetness are alpha tested and the walk skips
        // them) without eye data, whose bound reaches the decal.
        bool facePart(void* object,const RE::NiPoint3& position,float reach) {
            if(!vcall<void*>(object,0x50)||!vcall<void*>(object,0x58))return false;
            if(!at<void*>(object,kSkin)||at<void*>(object,kAlpha)||!at<void*>(object,kRendererData)||!vcall<void*>(object,0x1F0))return false;
            if(engine.vertexDesc(object)&(kHasPosition|kEyeData))return false;
            const auto& bound=at<std::array<float,4>>(object,kWorldBound);
            const RE::NiPoint3 offset{position.x-bound[0],position.y-bound[1],position.z-bound[2]};
            return std::isfinite(bound[3])&&bound[3]>0.0f&&std::sqrt(dot(offset,offset))<=bound[3]+reach;
        }
        void findFaceParts(void* object,const RE::NiPoint3& position,float reach,std::vector<void*>& found,int depth) {
            if(!object||depth>16||found.size()>=8||isDecalNode(static_cast<const RE::NiAVObject*>(object)))return;
            if(facePart(object,position,reach)){found.push_back(object);return;}
            if(void* node=vcall<void*>(object,0x20)) {
                auto** children=at<void**>(node,0x168);
                const auto count=at<std::uint16_t>(node,0x172);
                for(std::uint16_t i=0;children&&i<count;++i)findFaceParts(children[i],position,reach,found,depth+1);
            }
        }
        // Where a line crosses one skinned mesh as currently posed: the nearest
        // and farthest triangle hits within [0, length].
        void crossMesh(void* mesh,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing) {
            const auto* skinned=skinnedMesh(mesh);
            if(!skinned){++crossing.unreadable;return;}
            ++crossing.posed;
            {
                const std::uint32_t vertices=skinned->vertices,triangles=skinned->triangles;
                const auto* indices=skinned->indices.data();
                const auto point=[&](std::uint16_t i)->const RE::NiPoint3&{return skinned->world[i];};
                const auto minus=[](const RE::NiPoint3& a,const RE::NiPoint3& b){return RE::NiPoint3{a.x-b.x,a.y-b.y,a.z-b.z};};
                // A triangle the segment crosses has every corner within its
                // longest edge of the segment: only triangles with such a corner
                // are tested, for the same crossings.
                thread_local std::vector<std::uint8_t> byLine;
                byLine.resize(vertices);
                const float edge=longestEdgeOf(*skinned),edge2=edge*edge;
                for(std::uint32_t i=0;i<vertices;++i) {
                    const auto rel=minus(point(static_cast<std::uint16_t>(i)),start);
                    const float along=std::clamp(dot(rel,direction),0.0f,length);
                    const RE::NiPoint3 aside{rel.x-direction.x*along,rel.y-direction.y*along,rel.z-direction.z*along};
                    byLine[i]=dot(aside,aside)<=edge2;
                }
                for(std::uint32_t t=0;t<triangles;++t) {
                    const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
                    if(i0>=vertices||i1>=vertices||i2>=vertices)continue;
                    if(!(byLine[i0]|byLine[i1]|byLine[i2]))continue;
                    const auto p0=point(i0),e1=minus(point(i1),p0),e2=minus(point(i2),p0);
                    // Moller-Trumbore, both faces.
                    const auto pv=cross(direction,e2);const float det=dot(e1,pv);
                    if(std::abs(det)<1.0e-8f)continue;
                    const float inverse=1.0f/det;const auto s=minus(start,p0);
                    const float u=dot(s,pv)*inverse;if(u<0.0f||u>1.0f)continue;
                    const auto q=cross(s,e1);const float v=dot(direction,q)*inverse;if(v<0.0f||u+v>1.0f)continue;
                    const float distance=dot(e2,q)*inverse;if(distance<0.0f||distance>length)continue;
                    RE::NiPoint3 normal{};if(!unit(cross(e1,e2),normal))continue;
                    if(dot(normal,direction)>0.0f)normal={-normal.x,-normal.y,-normal.z}; // against the line
                    if(!crossing.found||distance<crossing.entry){crossing.entry=distance;crossing.entryNormal=normal;}
                    if(!crossing.found||distance>crossing.exit){crossing.exit=distance;crossing.exitNormal={-normal.x,-normal.y,-normal.z};}
                    crossing.found=true;
                }
                // The vertex nearest the line, for a line that crosses no skin.
                std::uint32_t nearest=vertices;float best=crossing.nearby?crossing.nearDistance*crossing.nearDistance:reach*reach;
                for(std::uint32_t i=0;!crossing.found&&best>0.0f&&i<vertices;++i) {
                    const auto rel=minus(point(static_cast<std::uint16_t>(i)),start);const float along=dot(rel,direction);
                    if(along<0.0f||along>length)continue;
                    const RE::NiPoint3 aside{rel.x-direction.x*along,rel.y-direction.y*along,rel.z-direction.z*along};
                    const float d2=dot(aside,aside);
                    if(d2<best){best=d2;nearest=i;}
                }
                if(nearest<vertices) {
                    // Outward normal: skin triangles wind (v1-v0)x(v2-v0) out of
                    // the body (bench: forehead and scalp, 29 Oct 2026).
                    RE::NiPoint3 sum{};
                    for(std::uint32_t t=0;t<triangles;++t) {
                        const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
                        if(i0!=nearest&&i1!=nearest&&i2!=nearest)continue;
                        if(i0>=vertices||i1>=vertices||i2>=vertices)continue;
                        const auto p0=point(i0);const auto n=cross(minus(point(i1),p0),minus(point(i2),p0));
                        sum={sum.x+n.x,sum.y+n.y,sum.z+n.z};
                    }
                    RE::NiPoint3 normal{};
                    if(unit(sum,normal)){crossing.nearby=true;crossing.nearDistance=std::sqrt(best);crossing.nearPoint=point(static_cast<std::uint16_t>(nearest));crossing.nearNormal=normal;}
                }
            }
        }
        // The meshes of an actor a line can cross: skinned, opaque geometry
        // (hair, lashes and eye wetness are alpha tested) without eye data,
        // whose bound the line passes. FaceGen parts are posed live.
        void crossTree(void* object,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing,int depth) {
            if(!object||depth>16||isDecalNode(static_cast<const RE::NiAVObject*>(object)))return;
            if(at<std::uint64_t>(object,0x108)&1){++crossing.culled;return;} // app culled
            if(void* node=vcall<void*>(object,0x20)) {
                auto** children=at<void**>(node,0x168);
                const auto count=at<std::uint16_t>(node,0x172);
                for(std::uint16_t i=0;children&&i<count;++i)crossTree(children[i],start,direction,length,reach,crossing,depth+1);
                return;
            }
            if(!vcall<void*>(object,0x50)||!at<void*>(object,kSkin)||at<void*>(object,kAlpha)){++crossing.other;return;}
            const auto desc=engine.vertexDesc(object);
            if(desc&kEyeData||(!(desc&kHasPosition)&&!vcall<void*>(object,0x58))){++crossing.other;return;}
            const auto& bound=at<std::array<float,4>>(object,kWorldBound);
            const RE::NiPoint3 offset{bound[0]-start.x,bound[1]-start.y,bound[2]-start.z};
            const float along=dot(offset,direction);
            const RE::NiPoint3 aside{offset.x-direction.x*along,offset.y-direction.y*along,offset.z-direction.z*along};
            const float radius=bound[3]+reach;
            if(!std::isfinite(radius)||dot(aside,aside)>radius*radius) {
                ++crossing.boundMissed;
                const float miss=std::sqrt(dot(aside,aside))-radius;
                if(std::isfinite(miss)&&(crossing.boundMiss<0.0f||miss<crossing.boundMiss))crossing.boundMiss=miss;
                return;
            }
            crossMesh(object,start,direction,length,reach,crossing);
        }
        // Copies stay referenced until the decal builder has used them (the
        // queue drops a decal whose geometry no one else holds, 140187E00). The
        // queue builds two decals a frame and every bullet queues up to six
        // face copies, so the ring holds many.
        struct Kept {RE::NiPointer<RE::NiAVObject> copy,head;};
        std::mutex keptLock;
        std::array<Kept,128> faceCopies{};std::size_t nextKept{};
        void keep(RE::NiPointer<RE::NiAVObject> copy,RE::NiPointer<RE::NiAVObject> head) {
            Kept oldest;
            {
                std::scoped_lock lock(keptLock);
                oldest=std::move(faceCopies[nextKept]);faceCopies[nextKept]={std::move(copy),std::move(head)};nextKept=(nextKept+1)%faceCopies.size();
            }
        }
        // A face copy carries the head bone's world rotation and translation
        // (VR NiAVObject +0x70: rotate rows, then translate at +0xA0).
        void followHead(void* copy,void* head) {std::memcpy(static_cast<std::byte*>(copy)+kWorld,static_cast<std::byte*>(head)+kWorld,0x3C);}
        // The skeleton's head bone, which carries the face.
        void* findHead(void* object,int depth) {
            if(!object||depth>32||isDecalNode(static_cast<const RE::NiAVObject*>(object)))return nullptr;
            void* node=vcall<void*>(object,0x20);
            if(!node)return nullptr;
            const char* name=reinterpret_cast<RE::BSFixedString*>(static_cast<std::byte*>(object)+0x10)->c_str();
            if(name&&_stricmp(name,"Head")==0)return object;
            auto** children=at<void**>(node,0x168);const auto count=at<std::uint16_t>(node,0x172);
            for(std::uint16_t i=0;children&&i<count;++i)if(void* head=findHead(children[i],depth+1))return head;
            return nullptr;
        }
        // Every skinned decal, vanilla or SCISSORS', takes its face share in the
        // subtree walk AddDecal (140186D60) calls for a skinned record:
        // 14018BE70(root, args) at 140186E78, args on AddDecal's stack (the
        // record pointer, then the walk's counter and flags). After the walk
        // has decaled the body, each face part's copy is walked with the same
        // record (frame +0x00, position +0x30, projection +0x40, side +0x8C,
        // read by 14071EA10) and the same spin, so the marks meet at seams.
        constexpr std::uintptr_t kSkinnedWalk=0x18BE70,kSkinnedWalkSite=0x186E78;
        constexpr std::size_t kRecordBytes=0xE8,kWalkArgs=0x18;
        using SkinnedWalk=std::uint64_t(*)(void*,void*);
        SkinnedWalk skinnedWalk{};
        // What AddDecal's walk call site reached: the engine's walk or another plugin's detour.
        SkinnedWalk walkCallee{};
        void coverFacesOf(void* root,const Record& record,const std::array<std::byte,kWalkArgs>& args,float spin) {
            RE::NiPoint3 position{},direction{},into{};float side{};
            std::memcpy(&position,record.bytes.data()+0x30,sizeof(position));
            std::memcpy(&direction,record.bytes.data()+0x40,sizeof(direction));
            std::memcpy(&side,record.bytes.data()+0x8C,sizeof(side));
            if(!unit(direction,into)||!std::isfinite(side)||side<=0.0f)return;
            // The centre's crossing and each part's pose below ask for the same face meshes.
            const SkinSession session;
            // Face parts the decal cube can reach.
            std::vector<void*> parts;findFaceParts(root,position,side*0.87f,parts,0);
            if(parts.empty())return;
            RE::NiPointer<RE::NiAVObject> head{static_cast<RE::NiAVObject*>(findHead(root,0))};
            if(!head)return;
            Cover cover{};cover.into=into;cover.side=side;cover.surface=position;
            cover.seam=Configuration::instance().tuning(config::Number::FaceWoundSeam);
            {
                // The skin under the decal's centre: where its projection line
                // first meets the actor's skin. A contact on a collision capsule
                // lies up to ~16 units before the skin (Blood.cpp skinPlacement).
                constexpr float kBefore=12.0f,kSearch=32.0f;
                const RE::NiPoint3 start{position.x-into.x*kBefore,position.y-into.y*kBefore,position.z-into.z*kBefore};
                Crossing centre{};
                if(crossSkin(static_cast<RE::NiAVObject*>(root),start,into,kSearch,0.0f,centre)&&centre.found)
                    cover.surface={start.x+into.x*centre.entry,start.y+into.y*centre.entry,start.z+into.z*centre.entry};
            }
            std::vector<Posed> posed;posed.reserve(parts.size());
            bool onFace=false;
            for(void* part:parts) {
                Posed one{};
                if(!pose(part,cover.surface,one))continue;
                for(const auto& p:one.points)if(dot(p,p)<=kOnFace*kOnFace){onFace=true;break;}
                posed.push_back(std::move(one));
            }
            // A face wound starts at the hit; a body wound enters the head mesh
            // near it, across the seam.
            const float seed=onFace?kOnFace:cover.seam;
            if(!(seed>0.0f))return;
            std::vector<std::uint16_t> covered;
            for(const auto& part:posed) {
                if(!selectCovered(part,cover,seed,covered))continue;
                auto copy=staticCopy(part,covered);
                if(!copy)continue;
                // The decal keeps its frame relative to its geometry's world
                // transform (14071EA10) and is built frames later, with that
                // transform and the pose of the moment (1407205D0, 141DB2BE0).
                // A skinned part's own world transform is the actor's root, so
                // a head that turns in its hit reaction meanwhile would carry
                // the face away from the frame: the copy takes the head bone's
                // transform instead and follows it until it is built.
                followHead(copy.get(),head.get());
                // The decal takes the source's parent (+0x28) with a reference
                // and attaches its mesh only while that parent is in the scene
                // (14071EA10, 1407202B0). The copy borrows the part's parent for
                // the walk only; it is never one of the parent's children.
                at<void*>(copy.get(),0x28)=at<void*>(part.part,0x28);
                // The walk reassigns the record's +0x68 to each decaled
                // geometry, releasing the previous one: hold the copy there and
                // release whatever it holds afterwards, as AddDecal's callers do.
                Record face=record;
                copy->IncRefCount();
                RE::NiAVObject* target=copy.get();face.set(0x68,target);
                auto faceArgs=args;
                const Record* pointer=&face;std::memcpy(faceArgs.data(),&pointer,sizeof(pointer));
                const float* previous=rotation;rotation=&spin;
                skinnedWalk(copy.get(),faceArgs.data());
                rotation=previous;
                RE::NiAVObject* held{};std::memcpy(&held,face.bytes.data()+0x68,sizeof(held));
                if(held)held->DecRefCount();
                at<void*>(copy.get(),0x28)=nullptr;
                keep(std::move(copy),head);
            }
        }
        std::uint64_t walkSkinned(void* root,void* args) {
            const Record* source{};std::memcpy(&source,args,sizeof(source));
            // Only vanilla decals take face copies: SCISSORS' own wounds are
            // opened on faces by surface paint, which a copy standing off the
            // skin would hide close up (the copy wins the depth test within a
            // few metres, where the paint pass's bias no longer covers its lift).
            const bool faced=faces&&root&&source&&!placing&&coverFaces.load(std::memory_order_acquire);
            Record record{};std::array<std::byte,kWalkArgs> saved{};
            // The walk rewrites the record's +0x68 and can drop the caller's
            // reference to the root (the actor's scene still holds it).
            RE::NiPointer<RE::NiAVObject> held{faced?static_cast<RE::NiAVObject*>(root):nullptr};
            if(faced){std::memcpy(record.bytes.data(),source,kRecordBytes);std::memcpy(saved.data(),args,kWalkArgs);}
            // The vanilla blood handler's skinned records project their texture
            // along row 2, which it sets across its own projection (+0x40, the
            // hit direction; bench record dump, 30 Oct 2026): on skin facing the
            // shot the texture runs edge-on and lands as sideways streaks cut by
            // triangle edges. While blood is on they take the upright frame
            // along their projection that SCISSORS' marks use, keeping the
            // engine's random spin, so they land as splats on body and face.
            if(faced) {
                RE::NiPoint3 projection{},up{},across{};
                std::memcpy(&projection,reinterpret_cast<const std::byte*>(source)+0x40,sizeof(projection));
                (void)uprightFrame(const_cast<std::byte*>(reinterpret_cast<const std::byte*>(source)),projection,up,across);
            }
            rolled=false;
            const auto result=walkCallee(root,args);
            if(faced) {
                try {
                    const float spin=rotation?*rotation:rolled?rolledSpin:random();
                    coverFacesOf(root,record,saved,spin);
                }catch(...) {}
            }
            return result;
        }
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        if(!prefix(base,kConstruct,std::array<std::uint8_t,12>{0x33,0xd2,0x89,0x51,0x60,0x48,0x89,0x91,0xbc,0,0,0})||
           !prefix(base,kAdd,std::array<std::uint8_t,15>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18})||
           !prefix(base,kRandom,std::array<std::uint8_t,4>{0x48,0x83,0xec,0x28})||
           // 1403A1CE0: the engine's own load of the manager global.
           !prefix(base,0x3A1CF1,std::array<std::uint8_t,7>{0x48,0x8b,0x0d,0x48,0x4a,0x59,0x05})||
           !call(base,kSkinRotation,kRandom)||
           // The rotation result is stored at geometry decal +0xC4.
           !prefix(base,kSkinRotation+5,std::array<std::uint8_t,10>{0x33,0xd2,0xf3,0x0f,0x11,0x83,0xc4,0,0,0})) {
            spdlog::error("Decal binary preflight failed; blood decals disabled");return false;
        }
        construct=reinterpret_cast<Construct>(base+kConstruct);add=reinterpret_cast<Add>(base+kAdd);
        random=reinterpret_cast<Random>(base+kRandom);manager=reinterpret_cast<void**>(base+kManager);
        rotationCallee=reinterpret_cast<Random>(hook_sites::callee(base+kSkinRotation,base+kRandom,"Decals"));
        try {
            F4SE::GetTrampoline().write_call<5>(base+kSkinRotation,reinterpret_cast<std::uintptr_t>(&skinRotation));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...) {spdlog::error("Decal rotation hook failed; blood decals disabled");return false;}
        installed=true;
        // Face decals: each entry point is checked at its call sites in the
        // engine's dynamic-to-static converter (141DB5A30) and decal builder
        // (14071F0D0).
        faces=call(base,0x1DB5AA2,kVertexDesc)&&call(base,0x1DB5B53,kReadBack)&&call(base,0x1DB5F2B,kReleaseReadBack)&&
            call(base,0x1DB5E83,kLockDynamic)&&call(base,0x1DB5F1A,kUnlockDynamic)&&
            call(base,0x1DB5F4F,kCreateVertexBuffer)&&call(base,0x71F7A8,kCreateVertexBuffer)&&
            call(base,0x71F7C9,kCreateRendererData)&&call(base,0x71F7DB,kReleaseVertexBuffer)&&
            call(base,0x1DB5E16,kAllocate)&&call(base,0x71F811,kAllocate)&&call(base,0x1DB5DFC,kHeapInit)&&
            call(base,0x1DB5E48,kSubIndexTriShape)&&call(base,0x71F85C,kSubIndexTriShape)&&
            call(base,0x1DB601F,kSetName)&&call(base,0x1DB5F99,kSetSkin)&&
            call(base,0x71F20F,kSkinOnCpu)&&call(base,0x1DB2AC9,kSkinOnCpu)&&call(base,0x71F3BC,kReadBackIndices)&&
            // MOV R9D,[frame] before the builder's skinning call.
            prefix(base,0x71F1F3,std::array<std::uint8_t,3>{0x44,0x8b,0x0d})&&
            base+0x71F1F3+7+*reinterpret_cast<const std::int32_t*>(base+0x71F1F6)==base+kFrame&&
            lea(base,0x1DB5B3B,kRenderer)&&lea(base,0x71F795,kRenderer)&&lea(base,0x1DB5E0F,kHeap)&&lea(base,0x71F7FC,kHeap)&&
            // CMP dword [heap state],2 before the builder's allocation.
            prefix(base,0x71F7E0,std::array<std::uint8_t,3>{0x83,0x3d,0x99})&&
            base+0x71F7E0+7+*reinterpret_cast<const std::int32_t*>(base+0x71F7E2)==base+kHeapState&&
            // AddDecal's call to the skinned subtree walk, after its record +0x68 test.
            call(base,kSkinnedWalkSite,kSkinnedWalk)&&prefix(base,0x186E20,std::array<std::uint8_t,5>{0x48,0x83,0x7a,0x68,0x00});
        if(faces) {
            engine.heapInit=reinterpret_cast<HeapInit>(base+kHeapInit);engine.allocate=reinterpret_cast<Allocate>(base+kAllocate);
            engine.vertexDesc=reinterpret_cast<VertexDesc>(base+kVertexDesc);
            engine.readBack=reinterpret_cast<ReadBack>(base+kReadBack);engine.releaseReadBack=reinterpret_cast<ReleaseReadBack>(base+kReleaseReadBack);
            engine.lock=reinterpret_cast<LockDynamic>(base+kLockDynamic);engine.unlock=reinterpret_cast<UnlockDynamic>(base+kUnlockDynamic);
            engine.vertexBuffer=reinterpret_cast<CreateVertexBuffer>(base+kCreateVertexBuffer);
            engine.rendererData=reinterpret_cast<CreateRendererData>(base+kCreateRendererData);
            engine.releaseVertexBuffer=reinterpret_cast<ReleaseVertexBuffer>(base+kReleaseVertexBuffer);
            engine.subIndexTriShape=reinterpret_cast<SubIndexTriShape>(base+kSubIndexTriShape);
            engine.setName=reinterpret_cast<SetName>(base+kSetName);engine.setSkin=reinterpret_cast<SetSkin>(base+kSetSkin);
            engine.renderer=reinterpret_cast<void*>(base+kRenderer);engine.heap=reinterpret_cast<void*>(base+kHeap);
            engine.heapState=reinterpret_cast<std::uint32_t*>(base+kHeapState);
            engine.readBackIndices=reinterpret_cast<ReadBackIndices>(base+kReadBackIndices);
            engine.skinOnCpu=reinterpret_cast<SkinOnCpu>(base+kSkinOnCpu);engine.frame=reinterpret_cast<const std::uint32_t*>(base+kFrame);
            skinnedWalk=reinterpret_cast<SkinnedWalk>(base+kSkinnedWalk);
            walkCallee=reinterpret_cast<SkinnedWalk>(hook_sites::callee(base+kSkinnedWalkSite,base+kSkinnedWalk,"Decals"));
            try {
                F4SE::GetTrampoline().write_call<5>(base+kSkinnedWalkSite,reinterpret_cast<std::uintptr_t>(&walkSkinned));
                FlushInstructionCache(GetCurrentProcess(),nullptr,0);
            }catch(...) {faces=false;spdlog::error("Decal walk hook failed; wounds skip faces");}
        }else spdlog::error("Face decal preflight failed; wounds skip faces");
        return true;
    }
    void keepAll(bool on) noexcept {
        coverFaces.store(on,std::memory_order_release);
        if(on==kept||limitsBroken)return;
        try {
            const auto base=REL::Module::get().base();
            if(on) {
                for(const auto& limit:limits) {
                    const char* name{};std::memcpy(&name,reinterpret_cast<void*>(base+limit.value+8),sizeof(name));
                    if(!name||std::strcmp(name,limit.name)!=0) {
                        limitsBroken=true;spdlog::error("Decal setting {} not found at RVA {:X}; decals keep the INI limits",limit.name,limit.value);return;
                    }
                }
                for(auto& limit:limits) {
                    auto* value=reinterpret_cast<std::uint32_t*>(base+limit.value);
                    limit.loaded=*value;*value=limit.kept;
                }
                spdlog::info("Decals kept: no lifetime, count, per-actor or per-frame limit");
            }else {
                for(const auto& limit:limits)*reinterpret_cast<std::uint32_t*>(base+limit.value)=limit.loaded;
                spdlog::info("Decal limits restored to the INI values");
            }
            kept=on;
        }catch(...) {limitsBroken=true;}
    }
    static bool addTo(const Placement& p,RE::NiAVObject* root) noexcept {
        try {
            if(!installed||!p.textures||!p.cell||!*manager)return false;
            RE::NiPoint3 into{},along{};
            if(!unit(p.into,into))return false;
            // Project the texture's vertical axis onto the surface plane.
            if(!unit(RE::NiPoint3{p.along.x-into.x*dot(p.along,into),p.along.y-into.y*dot(p.along,into),p.along.z-into.z*dot(p.along,into)},along)) {
                const RE::NiPoint3 helper=std::abs(into.z)<0.9f?RE::NiPoint3{0,0,1}:RE::NiPoint3{1,0,0};
                if(!unit(cross(helper,into),along))return false;
            }
            Record record;construct(&record);
            // Row 2 is the projection axis (into the surface), row 1 the texture's
            // vertical. World (screen-space) decals need the right-handed frame
            // the engine builds (row0 x row1 = row2, record dumps of the vanilla
            // spray). Skinned decals render only from the left-handed frame
            // whose top is world up projected onto the surface; any other top
            // drops them (bench galleries, 29 Oct 2026). They turn `along` with
            // the engine's own spin instead (+0xC4 of the geometry decal).
            float spin=0.0f;
            if(p.skin) {
                RE::NiPoint3 up{},across{};
                if(!uprightFrame(record.bytes.data(),into,up,across))return false;
                spin=std::atan2(dot(along,across),dot(along,up));
            }else {
                record.vector(0x00,cross(along,into));record.vector(0x10,along);record.vector(0x20,into);
            }
            record.vector(0x30,p.position);record.vector(0x40,into);
            record.set(0x78,p.textures);
            // Width spans row 0, length row 1; a skinned decal scales by +0x8C alone.
            record.set(0x8C,p.skin?p.length:p.width);record.set(0x90,p.length);record.set(0x94,p.depth);
            record.set(0x98,p.cell);record.set(0xA0,p.parallaxScale);record.set(0xB0,p.shininess);
            if(!p.skin) {
                record.set(0xB4,kWorldAngleThreshold);
                record.set(0xDC,kKeptSeconds); // world decal lifetime (14018D200 passes it to 14071C860)
            }
            record.set(0xB8,0.0f); // no merging with nearby decals: stains overlap
            record.set(0xBC,p.colour[0]);record.set(0xC0,p.colour[1]);record.set(0xC4,p.colour[2]);
            record.set(0xC8,p.bodyParts);record.set(0xCC,p.subTexture);
            record.set(0xCE,static_cast<std::uint8_t>(p.parallax));record.set(0xCF,static_cast<std::uint8_t>(p.alphaTest));
            record.set(0xD0,static_cast<std::uint8_t>(p.alphaBlend));record.set(0xD1,static_cast<std::uint8_t>(p.multiplicative));
            record.set(0xD2,p.parallaxPasses);
            // +0x68 is an NiPointer the caller owns. The skinned walk (14018E190)
            // reassigns it to each decaled geometry, releasing the previous
            // value, so release whatever it holds afterwards, as the vanilla
            // callers do (140D64840, 140DF56F0).
            if(root)root->IncRefCount();
            record.set(0x68,root);
            rotation=p.skin?&spin:nullptr;
            add(*manager,&record,false,nullptr);
            rotation=nullptr;
            RE::NiAVObject* held{};std::memcpy(&held,record.bytes.data()+0x68,sizeof(held));
            if(held)held->DecRefCount();
            return true;
        }catch(...) {rotation=nullptr;return false;}
    }
    bool place(const Placement& p) noexcept {
        // A skinned placement's face share follows inside AddDecal (walkSkinned).
        placing=&p;
        const bool placed=addTo(p,p.skin);
        placing=nullptr;
        return placed;
    }
    void followHeads() noexcept {
        std::scoped_lock lock(keptLock);
        for(const auto& entry:faceCopies)if(entry.copy&&entry.head)followHead(entry.copy.get(),entry.head.get());
    }
    SkinTimes takeSkinTimes() noexcept {
        return {skinMeshes.exchange(0),skinVertices.exchange(0),skinReadBack.exchange(0),skinSkin.exchange(0),skinDecode.exchange(0)};
    }
    SkinSession::SkinSession() noexcept {++skinCache().sessions;}
    SkinSession::~SkinSession() {auto& cache=skinCache();if(!--cache.sessions)cache.used=0;}
    bool crossSkin(RE::NiAVObject* skin,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing) noexcept {
        crossing={};
        RE::NiPoint3 along{};
        if(!faces||!skin||!unit(direction,along)||!(length>0.0f))return false;
        try {crossTree(skin,start,along,length,reach,crossing,0);}catch(...) {crossing={};}
        if(crossing.found)crossing.nearby=false;
        return crossing.found||crossing.nearby;
    }
    namespace {
        // Closest point of triangle abc to p (Ericson, Real-Time Collision
        // Detection 5.1.5) as barycentric weights.
        RE::NiPoint3 closestWeights(const RE::NiPoint3& p,const RE::NiPoint3& a,const RE::NiPoint3& b,const RE::NiPoint3& c) {
            const auto ab=difference(b,a),ac=difference(c,a),ap=difference(p,a);
            const float d1=dot(ab,ap),d2=dot(ac,ap);
            if(d1<=0.0f&&d2<=0.0f)return {1,0,0};
            const auto bp=difference(p,b);const float d3=dot(ab,bp),d4=dot(ac,bp);
            if(d3>=0.0f&&d4<=d3)return {0,1,0};
            const float vc=d1*d4-d3*d2;
            if(vc<=0.0f&&d1>=0.0f&&d3<=0.0f){const float v=d1/(d1-d3);return {1-v,v,0};}
            const auto cp=difference(p,c);const float d5=dot(ab,cp),d6=dot(ac,cp);
            if(d6>=0.0f&&d5<=d6)return {0,0,1};
            const float vb=d5*d2-d1*d6;
            if(vb<=0.0f&&d2>=0.0f&&d6<=0.0f){const float w=d2/(d2-d6);return {1-w,0,w};}
            const float va=d3*d6-d5*d4;
            if(va<=0.0f&&(d4-d3)>=0.0f&&(d5-d6)>=0.0f){const float w=(d4-d3)/((d4-d3)+(d5-d6));return {0,1-w,w};}
            const float denominator=1.0f/(va+vb+vc);const float v=vb*denominator,w=vc*denominator;
            return {1-v-w,v,w};
        }
        struct BindOut {BindPoint* points{};std::size_t capacity{},count{};Surfaces surfaces{Surfaces::Skin};};
        void bindTree(void* object,const RE::NiPoint3& point,float reach,BindOut& out,int depth) {
            if(!object||depth>16||out.count==out.capacity||isDecalNode(static_cast<const RE::NiAVObject*>(object)))return;
            if(at<std::uint64_t>(object,0x108)&1)return; // app culled
            if(void* node=vcall<void*>(object,0x20)) {
                auto** children=at<void**>(node,0x168);
                const auto count=at<std::uint16_t>(node,0x172);
                for(std::uint16_t i=0;children&&i<count;++i)bindTree(children[i],point,reach,out,depth+1);
                return;
            }
            if(!vcall<void*>(object,0x50)||!at<void*>(object,kSkin))return;
            // Asked for hair overlays alone, every other shape is passed before it is posed.
            if(out.surfaces==Surfaces::HairOverlay){if(!hairOverlay(static_cast<const RE::NiAVObject*>(object)))return;}
            else if(at<void*>(object,kAlpha)&&!(out.surfaces==Surfaces::SkinAndHair&&hair(static_cast<const RE::NiAVObject*>(object))))return;
            if(out.surfaces==Surfaces::BareSkin&&!bareSkin(static_cast<const RE::NiAVObject*>(object)))return;
            // FaceGen parts (dynamic, positions in their dynamic block) count too.
            const auto desc=engine.vertexDesc(object);
            if(desc&kEyeData||(!(desc&kHasPosition)&&!vcall<void*>(object,0x58)))return;
            const auto& bound=at<std::array<float,4>>(object,kWorldBound);
            const RE::NiPoint3 offset{bound[0]-point.x,bound[1]-point.y,bound[2]-point.z};
            if(!std::isfinite(bound[3])||dot(offset,offset)>(bound[3]+reach)*(bound[3]+reach))return;
            const auto* mesh=skinnedMesh(object);
            if(!mesh||mesh->bind.size()!=mesh->world.size())return;
            const auto& world=mesh->world;
            const std::size_t vertexCount=world.size();
            const auto* indices=mesh->indices.data();
            // A point of a triangle within reach has every corner within reach
            // plus the triangle's longest edge, so only triangles with a corner
            // that near are searched: the same answer for a fraction of the work.
            thread_local std::vector<std::uint8_t> inReach;
            inReach.resize(vertexCount);
            const float limit=reach+longestEdgeOf(*mesh),limit2=limit*limit;
            bool anyNear=false;
            for(std::size_t i=0;i<vertexCount;++i) {
                const auto d=difference(world[i],point);
                inReach[i]=dot(d,d)<=limit2;anyNear|=inReach[i]!=0;
            }
            if(!anyNear)return;
            float best=reach*reach;std::size_t bestTriangle=SIZE_MAX;RE::NiPoint3 weights{};
            for(std::size_t t=0;t<mesh->triangles;++t) {
                const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
                if(i0>=vertexCount||i1>=vertexCount||i2>=vertexCount)continue;
                if(!(inReach[i0]|inReach[i1]|inReach[i2]))continue;
                const auto &a=world[i0],&b=world[i1],&c=world[i2];
                // The triangle's box first: no point of it is nearer than its box,
                // so a box past the best so far is skipped with the same answer.
                const auto gap=[](float p,float u,float v,float w){
                    const float low=std::min({u,v,w}),high=std::max({u,v,w});
                    return p<low?low-p:(p>high?p-high:0.0f);
                };
                const float gx=gap(point.x,a.x,b.x,c.x),gy=gap(point.y,a.y,b.y,c.y),gz=gap(point.z,a.z,b.z,c.z);
                if(gx*gx+gy*gy+gz*gz>=best)continue;
                const auto w=closestWeights(point,a,b,c);
                const RE::NiPoint3 q{a.x*w.x+b.x*w.y+c.x*w.z,a.y*w.x+b.y*w.y+c.y*w.z,a.z*w.x+b.z*w.y+c.z*w.z};
                const auto d=difference(q,point);const float distance=dot(d,d);
                if(distance<best){best=distance;bestTriangle=t;weights=w;}
            }
            if(bestTriangle==SIZE_MAX)return;
            const auto &a=mesh->bind[mesh->indices[bestTriangle*3]],&b=mesh->bind[mesh->indices[bestTriangle*3+1]],&c=mesh->bind[mesh->indices[bestTriangle*3+2]];
            out.points[out.count++]={static_cast<RE::NiAVObject*>(object),
                {a.x*weights.x+b.x*weights.y+c.x*weights.z,a.y*weights.x+b.y*weights.y+c.y*weights.z,a.z*weights.x+b.z*weights.y+c.z*weights.z},std::sqrt(best),
                static_cast<std::uint32_t>(bestTriangle),weights};
        }
    }
    bool posedShape(RE::NiAVObject* shape,PosedShape& out) noexcept {
        if(!faces||!shape)return false;
        try {
            const auto* mesh=skinnedMesh(shape);
            if(!mesh||mesh->bind.size()!=mesh->world.size())return false;
            out.world=mesh->world;out.bind=mesh->bind;out.normals=mesh->normals;
            out.indices=std::span<const std::uint16_t>(mesh->indices.data(),static_cast<std::size_t>(mesh->triangles)*3);
            return true;
        }catch(...) {return false;}
    }
    std::size_t skinBones(const RE::NiAVObject* shape,RE::NiAVObject** out,std::size_t capacity,const RE::NiTransform** worlds) noexcept {
        namespace memory=RPS::Runtime::Memory;
        static const bool layout=[] {
            constexpr std::array<std::uint8_t,6> expected{0x48,0x8B,0xC1,0x8B,0x49,0x10};
            std::array<std::uint8_t,6> live{};
            const bool valid=memory::copyFrom(reinterpret_cast<const void*>(REL::Module::get().base()+0x2888E0),live.data(),live.size())&&live==expected;
            if(!valid)spdlog::error("Native skin count ABI mismatch; skin bone reads disabled");
            return valid;
        }();
        if(!layout||!shape||!out||!capacity)return 0;
        const auto* geometry=const_cast<RE::NiAVObject*>(shape)->IsGeometry();
        const void* skin{};RE::NiAVObject** bones{};std::uint32_t count{};
        if(!geometry||!memory::read(reinterpret_cast<const std::byte*>(geometry)+kSkin,skin)||!skin||
            !memory::read(static_cast<const std::byte*>(skin)+0x10,bones)||!memory::read(static_cast<const std::byte*>(skin)+0x20,count)||
            !bones||!count||count>capacity||!memory::copyFrom(bones,out,count*sizeof(out[0])))return 0;
        if(worlds) {
            const RE::NiTransform** source{};
            if(!memory::read(static_cast<const std::byte*>(skin)+0x28,source)||!source||!memory::copyFrom(source,worlds,count*sizeof(worlds[0])))return 0;
        }
        return count;
    }
    bool skinInfluences(RE::NiAVObject* shape,std::vector<Influence>& out) noexcept {
        out.clear();
        if(!faces||!shape)return false;
        try {
            constexpr std::uint64_t kSkinned=1ull<<50;
            if(!vcall<void*>(shape,0x50)||!at<void*>(shape,kSkin))return false;
            const auto desc=engine.vertexDesc(shape);
            const std::size_t stride=static_cast<std::size_t>(desc&0xF)*4,offset=static_cast<std::size_t>((desc>>28)&0xF)*4;
            const auto vertices=at<std::uint16_t>(shape,kVertices);
            void* rendererData=at<void*>(shape,kRendererData);
            if(!(desc&kSkinned)||!vertices||!rendererData||offset+12>stride||!onCpu(at<void*>(rendererData,0x8)))return false;
            auto* blocks=engine.readBack(engine.renderer,rendererData,true);
            if(!blocks)return false;
            const auto* records=blocks[0]==0?reinterpret_cast<const std::byte*>(blocks[5]):nullptr;
            if(records) {
                out.resize(vertices);
                for(std::size_t i=0;i<vertices;++i) {
                    const std::byte* skin=records+i*stride+offset;
                    std::uint16_t halves[4];std::memcpy(halves,skin,8);
                    for(int k=0;k<4;++k){const float w=halfToFloat(halves[k]);out[i].weight[k]=std::isfinite(w)&&w>0.0f?w:0.0f;}
                    std::memcpy(out[i].bone.data(),skin+8,4);
                }
            }
            engine.releaseReadBack(engine.renderer,blocks);
            return records!=nullptr;
        }catch(...) {out.clear();return false;}
    }
    IndexSource indexSource(RE::NiAVObject* shape) noexcept {
        if(!faces||!shape)return {};
        try {
            // A cut FaceGen shape draws the list its crater left.
            {void* holder{};std::uint32_t count{};if(body_cuts::indexFor(shape,holder,count))return {holder,count};}
            void* rendererData=at<void*>(shape,kRendererData);
            if(!rendererData)return {};
            void* custom=vcall<void*>(shape,0x200);void* subIndex=vcall<void*>(shape,0x68);
            if(custom&&subIndex)return {custom,at<std::uint32_t>(subIndex,0x1C0)};
            return {at<void*>(rendererData,0x10),at<std::uint32_t>(shape,kTriangles)*3};
        }catch(...) {return {};}
    }
    std::size_t bindPoints(RE::NiAVObject* skin,const RE::NiPoint3& point,float reach,Surfaces surfaces,BindPoint* out,std::size_t capacity) noexcept {
        if(!faces||!skin||!out||!capacity||!(reach>0.0f))return 0;
        BindOut result{out,capacity,0,surfaces};
        try {bindTree(skin,point,reach,result,0);}catch(...) {return 0;}
        return result.count;
    }
    namespace {
        // A hair shape's alpha property flags (NiAlphaProperty +0x28: bit 0
        // blends, bit 9 tests), or nullopt when the shape is not hair: skinned,
        // drawn by the lighting shader with the hair palette or hair tint, an
        // alpha property, no eye data.
        constexpr std::uint16_t kAlphaBlends=1,kAlphaTests=1u<<9;
        std::optional<std::uint16_t> hairAlpha(const RE::NiAVObject* shape) {
            if(!faces||!shape)return std::nullopt;
            try {
                auto* object=const_cast<RE::NiAVObject*>(shape);
                if(!vcall<void*>(object,0x50)||!at<void*>(object,kSkin))return std::nullopt;
                void* alpha=at<void*>(object,kAlpha);void* shader=at<void*>(object,kShader);
                const auto vtable=lightingShaderVtable();
                if(!alpha||!shader||!vtable||at<std::uintptr_t>(shader,0)!=vtable)return std::nullopt;
                if(engine.vertexDesc(object)&kEyeData)return std::nullopt;
                if(!(at<std::uint64_t>(shader,kShaderFlags)&(kPaletteTint|kHairTint)))return std::nullopt;
                return at<std::uint16_t>(alpha,kAlphaFlags);
            }catch(...){return std::nullopt;}
        }
    }
    bool hairOverlay(const RE::NiAVObject* shape) noexcept {
        const auto flags=hairAlpha(shape);
        return flags&&(*flags&kAlphaBlends);
    }
    bool hairStrands(const RE::NiAVObject* shape) noexcept {
        const auto flags=hairAlpha(shape);
        return flags&&!(*flags&kAlphaBlends)&&(*flags&kAlphaTests);
    }
    bool hair(const RE::NiAVObject* shape) noexcept {
        const auto flags=hairAlpha(shape);
        return flags&&(*flags&(kAlphaBlends|kAlphaTests));
    }
    namespace {
        struct HairOut {HairCrossing* crossings{};std::size_t capacity{},count{};};
        // One hair shape's first and last crossing of the line, posed as now,
        // each carried into its bind space by the triangle's barycentrics.
        void crossHairMesh(void* object,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,HairOut& out) {
            const auto* mesh=skinnedMesh(object);
            if(!mesh||mesh->bind.size()!=mesh->world.size())return;
            const auto& world=mesh->world;
            const std::uint32_t vertices=mesh->vertices,triangles=mesh->triangles;
            const auto* indices=mesh->indices.data();
            thread_local std::vector<std::uint8_t> byLine;
            byLine.resize(vertices);
            const float edge=longestEdgeOf(*mesh),edge2=edge*edge;
            for(std::uint32_t i=0;i<vertices;++i) {
                const auto rel=difference(world[i],start);
                const float along=std::clamp(dot(rel,direction),0.0f,length);
                const RE::NiPoint3 aside{rel.x-direction.x*along,rel.y-direction.y*along,rel.z-direction.z*along};
                byLine[i]=dot(aside,aside)<=edge2;
            }
            struct Hit {float distance{};std::uint32_t triangle{};float u{},v{};};
            Hit first{},last{};bool found=false;
            for(std::uint32_t t=0;t<triangles;++t) {
                const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
                if(i0>=vertices||i1>=vertices||i2>=vertices||!(byLine[i0]|byLine[i1]|byLine[i2]))continue;
                const auto& p0=world[i0];const auto e1=difference(world[i1],p0),e2=difference(world[i2],p0);
                // Moller-Trumbore, both faces: hair cards are two-sided.
                const auto pv=cross(direction,e2);const float det=dot(e1,pv);
                if(std::abs(det)<1.0e-8f)continue;
                const float inverse=1.0f/det;const auto s=difference(start,p0);
                const float u=dot(s,pv)*inverse;if(u<0.0f||u>1.0f)continue;
                const auto q=cross(s,e1);const float v=dot(direction,q)*inverse;if(v<0.0f||u+v>1.0f)continue;
                const float distance=dot(e2,q)*inverse;if(distance<0.0f||distance>length)continue;
                if(!found||distance<first.distance)first={distance,t,u,v};
                if(!found||distance>last.distance)last={distance,t,u,v};
                found=true;
            }
            if(!found)return;
            const auto bindOf=[&](const Hit& h) {
                const auto &a=mesh->bind[indices[h.triangle*3]],&b=mesh->bind[indices[h.triangle*3+1]],&c=mesh->bind[indices[h.triangle*3+2]];
                const float w=1.0f-h.u-h.v;
                return RE::NiPoint3{a.x*w+b.x*h.u+c.x*h.v,a.y*w+b.y*h.u+c.y*h.v,a.z*w+b.z*h.u+c.z*h.v};
            };
            out.crossings[out.count++]={static_cast<RE::NiAVObject*>(object),first.distance,last.distance,bindOf(first),bindOf(last)};
        }
        void crossHairTree(void* object,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,HairOut& out,int depth) {
            if(!object||depth>16||out.count==out.capacity||isDecalNode(static_cast<const RE::NiAVObject*>(object)))return;
            if(at<std::uint64_t>(object,0x108)&1)return; // app culled
            if(void* node=vcall<void*>(object,0x20)) {
                auto** children=at<void**>(node,0x168);
                const auto count=at<std::uint16_t>(node,0x172);
                for(std::uint16_t i=0;children&&i<count;++i)crossHairTree(children[i],start,direction,length,out,depth+1);
                return;
            }
            if(!hair(static_cast<const RE::NiAVObject*>(object)))return;
            const auto desc=engine.vertexDesc(object);
            if(!(desc&kHasPosition)&&!vcall<void*>(object,0x58))return;
            const auto& bound=at<std::array<float,4>>(object,kWorldBound);
            const RE::NiPoint3 offset{bound[0]-start.x,bound[1]-start.y,bound[2]-start.z};
            const float along=dot(offset,direction);
            const RE::NiPoint3 aside{offset.x-direction.x*along,offset.y-direction.y*along,offset.z-direction.z*along};
            if(!std::isfinite(bound[3])||dot(aside,aside)>bound[3]*bound[3])return;
            crossHairMesh(object,start,direction,length,out);
        }
    }
    std::size_t crossHair(RE::NiAVObject* skin,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,HairCrossing* out,std::size_t capacity) noexcept {
        RE::NiPoint3 along{};
        if(!faces||!skin||!out||!capacity||!unit(direction,along)||!(length>0.0f))return 0;
        HairOut result{out,capacity,0};
        try {crossHairTree(skin,start,along,length,result,0);}catch(...) {return 0;}
        return result.count;
    }
    bool bareSkin(const RE::NiAVObject* shape) noexcept {
        if(!faces||!shape)return false;
        try {
            auto* object=const_cast<RE::NiAVObject*>(shape);
            if(!vcall<void*>(object,0x50)||!at<void*>(object,kSkin))return false;
            void* shader=at<void*>(object,kShader);
            const auto vtable=lightingShaderVtable();const auto materials=skinMaterials();
            if(!shader||!vtable||!materials.face||at<std::uintptr_t>(shader,0)!=vtable)return false;
            void* material=at<void*>(shader,kShaderMaterial);
            if(!material)return false;
            const auto kind=at<std::uintptr_t>(material,0);
            return kind==materials.face||kind==materials.skinTint;
        }catch(...){return false;}
    }
    bool faceGenShape(const RE::NiAVObject* shape) noexcept {
        try {return faces&&shape&&vcall<void*>(const_cast<RE::NiAVObject*>(shape),0x50)&&!(engine.vertexDesc(const_cast<RE::NiAVObject*>(shape))&kHasPosition);}catch(...){return false;}
    }
    bool isDecalNode(const RE::NiAVObject* object) noexcept {
        const auto vtable=decalNodeVtable();
        return object&&vtable&&*reinterpret_cast<const std::uintptr_t*>(object)==vtable;
    }
}
