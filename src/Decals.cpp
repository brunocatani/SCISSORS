#include "Decals.h"
#include "Configuration.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <Windows.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <spdlog/spdlog.h>
#include <vector>

namespace redux::decals {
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
        float skinRotation() noexcept {if(const auto* value=rotation)return *value;return random();}
        template<std::size_t N> bool prefix(std::uintptr_t base,std::uintptr_t rva,const std::array<std::uint8_t,N>& expected) {
            return std::memcmp(reinterpret_cast<void*>(base+rva),expected.data(),N)==0;
        }
        bool call(std::uintptr_t base,std::uintptr_t site,std::uintptr_t target) {
            std::array<std::uint8_t,5> bytes{};std::memcpy(bytes.data(),reinterpret_cast<void*>(base+site),5);
            std::int32_t offset{};std::memcpy(&offset,bytes.data()+1,4);
            return bytes[0]==0xE8&&base+site+5+offset==base+target;
        }
        RE::NiPoint3 cross(const RE::NiPoint3& a,const RE::NiPoint3& b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float dot(const RE::NiPoint3& a,const RE::NiPoint3& b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
        bool unit(RE::NiPoint3 value,RE::NiPoint3& out) {
            const float length=std::sqrt(dot(value,value));
            if(!std::isfinite(length)||length<1.0e-5f)return false;
            out={value.x/length,value.y/length,value.z/length};return true;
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
        // Raw disassembly, Docs/SCISSORS_Redux/docs/HeadDecalResearch.md.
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
        // A face wound is built on a copy of the face as it is at the hit, but
        // the live face keeps animating (snarls, speech): where the skin moves
        // (nose, lips, cheeks) the decal's triangles would sink under it and
        // show in pieces. The copy therefore stands off the skin along each
        // vertex normal (the record's UBYTE4 normal, bind space) by the
        // developer INI's fFaceWoundLift, which hides expression movement up
        // to that distance.
        // Which face triangles a wound covers. The decal builder (14071F0D0,
        // 140721790, 140721230) keeps every whole triangle that faces the
        // projection and overlaps the texture square, at any depth: it computes
        // each vertex's depth and never tests it, and its only angle limit is
        // one vertex normal within ~87 degrees of the projection (|n.d| > 0.05).
        // On a face that paints the nostril, the fold beside the nose and the
        // lip behind a nose hit, stretched by 1/cos of their angle. A face copy
        // therefore keeps only the triangles within `depth` of the wound's skin
        // along the projection that face it within the angle whose cosine is
        // `cosine`; the rest become degenerate (one index three times: no area,
        // so the builder's facing test drops them), which keeps the part's
        // segment ranges valid. Without a known skin depth only the angle holds.
        struct Cover {RE::NiPoint3 into{},surface{};bool depthKnown{};float depth{},cosine{};};
        // Marks the triangles a wound does not cover (see Cover) on the part as
        // posed now; false when it covers none.
        bool selectCovered(void* part,std::uintptr_t* blocks,std::uint16_t vertices,const Cover& cover,std::vector<std::uint16_t>& indices) {
            thread_local std::vector<float> posed;
            posed.resize(static_cast<std::size_t>(vertices)*4);
            engine.skinOnCpu(part,posed.data(),nullptr,*engine.frame,blocks);
            const auto& origin=at<RE::NiPoint3>(part,kWorld+0x30);
            const auto point=[&](std::uint16_t i){return RE::NiPoint3{posed[i*4]+origin.x,posed[i*4+1]+origin.y,posed[i*4+2]+origin.z};};
            const auto minus=[](const RE::NiPoint3& a,const RE::NiPoint3& b){return RE::NiPoint3{a.x-b.x,a.y-b.y,a.z-b.z};};
            const auto inBand=[&](const RE::NiPoint3& p){return !cover.depthKnown||std::abs(dot(minus(p,cover.surface),cover.into))<=cover.depth;};
            bool any=false;
            for(std::size_t t=0;t+2<indices.size();t+=3) {
                const auto i0=indices[t],i1=indices[t+1],i2=indices[t+2];
                bool covered=i0<vertices&&i1<vertices&&i2<vertices;
                if(covered) {
                    const auto p0=point(i0),p1=point(i1),p2=point(i2);
                    // Outward normal (v1-v0)x(v2-v0), as the builder's facing test.
                    const auto n=cross(minus(p1,p0),minus(p2,p0));
                    const float area=std::sqrt(dot(n,n));
                    covered=std::isfinite(area)&&area>0.0f&&-dot(n,cover.into)>=cover.cosine*area&&inBand(p0)&&inBand(p1)&&inBand(p2);
                }
                if(covered)any=true;else indices[t+1]=indices[t+2]=indices[t];
            }
            return any;
        }
        // A static copy of one dynamic part carrying the triangles the wound
        // covers, holding one reference; null when the part is not a usable
        // face part or the wound covers none of it.
        RE::NiPointer<RE::NiAVObject> staticCopy(void* part,const Cover& cover) {
            const auto desc=engine.vertexDesc(part);
            const auto vertices=at<std::uint16_t>(part,kVertices);const auto triangles=at<std::uint32_t>(part,kTriangles);
            void* renderer=at<void*>(part,kRendererData);
            if(desc&kHasPosition||!renderer||!vertices||!triangles)return {};
            const std::uint32_t stride=static_cast<std::uint32_t>(desc&0xF)*4,copyStride=stride+8;
            const std::uint32_t dynamicStride=static_cast<std::uint32_t>(at<std::uint64_t>(part,kDesc)>>2)&0x3C;
            if(!stride||dynamicStride<8)return {};
            auto* blocks=engine.readBack(engine.renderer,renderer,true);
            if(!blocks)return {};
            const auto* records=reinterpret_cast<const std::byte*>(blocks[5]);
            const auto* indices=reinterpret_cast<const std::uint16_t*>(blocks[0]==0?blocks[6]:static_cast<std::uint32_t>(blocks[4])+blocks[5]);
            const auto copyDesc=staticDesc(desc);
            void* rendererData{};
            std::vector<std::uint16_t> covered;
            if(records&&indices)covered.assign(indices,indices+static_cast<std::size_t>(triangles)*3);
            if(records&&indices&&selectCovered(part,blocks,vertices,cover,covered)) {
                std::vector<std::byte> copy(static_cast<std::size_t>(vertices)*copyStride);
                const float lift=configuration().faceWoundLift();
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
            engine.releaseReadBack(engine.renderer,blocks);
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
        // A buffer holder 141D9FE20 copies from without the GPU: CPU copy kept
        // (+0x8) and not pending (+0x4C).
        bool onCpu(void* holder) {return holder&&at<void*>(holder,0x8)&&!at<std::uint8_t>(holder,0x4C);}
        // Where a line crosses one skinned mesh as currently posed: the nearest
        // and farthest triangle hits within [0, length]. The builder's steps
        // (14071F0D0): read the mesh back, take the custom index buffer a
        // dismembered sub-index shape draws with (+0x200, its count at +0x1C0 of
        // the +0x68 cast), skin on the CPU. Meshes without CPU copies are
        // skipped: reading them back would stall the hit thread on the GPU.
        void crossMesh(void* mesh,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing) {
            const auto vertices=at<std::uint16_t>(mesh,kVertices);
            void* rendererData=at<void*>(mesh,kRendererData);
            if(!vertices||!rendererData||!onCpu(at<void*>(rendererData,0x8))||!onCpu(at<void*>(rendererData,0x10)))return;
            void* customBuffer=vcall<void*>(mesh,0x200);
            void* subIndex=vcall<void*>(mesh,0x68);
            const bool custom=customBuffer&&subIndex;
            if(custom&&!onCpu(customBuffer))return;
            auto* blocks=engine.readBack(engine.renderer,rendererData,true);
            if(!blocks)return;
            auto* customBlocks=custom?engine.readBackIndices(engine.renderer,customBuffer,true):nullptr;
            const auto* indexBlocks=custom?customBlocks:blocks;
            const std::uint32_t triangles=custom?at<std::uint32_t>(subIndex,0x1C0)/3:at<std::uint32_t>(mesh,kTriangles);
            const auto* indices=indexBlocks&&indexBlocks[0]==0?reinterpret_cast<const std::uint16_t*>(indexBlocks[6]):nullptr;
            if(indices&&blocks[0]==0&&blocks[5]&&triangles) {
                thread_local std::vector<float> positions;
                positions.resize(static_cast<std::size_t>(vertices)*4);
                engine.skinOnCpu(mesh,positions.data(),nullptr,*engine.frame,blocks);
                const auto& origin=at<RE::NiPoint3>(mesh,kWorld+0x30);
                const auto point=[&](std::uint16_t i){return RE::NiPoint3{positions[i*4]+origin.x,positions[i*4+1]+origin.y,positions[i*4+2]+origin.z};};
                const auto minus=[](const RE::NiPoint3& a,const RE::NiPoint3& b){return RE::NiPoint3{a.x-b.x,a.y-b.y,a.z-b.z};};
                for(std::uint32_t t=0;t<triangles;++t) {
                    const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
                    if(i0>=vertices||i1>=vertices||i2>=vertices)continue;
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
                for(std::uint32_t i=0;!crossing.found&&i<vertices;++i) {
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
            if(customBlocks)engine.releaseReadBack(engine.renderer,customBlocks);
            engine.releaseReadBack(engine.renderer,blocks);
        }
        // The meshes of an actor a line can cross: skinned, opaque geometry
        // (hair, lashes and eye wetness are alpha tested) without eye data,
        // whose bound the line passes. FaceGen parts are posed live.
        void crossTree(void* object,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing,int depth) {
            if(!object||depth>16||isDecalNode(static_cast<const RE::NiAVObject*>(object)))return;
            if(at<std::uint64_t>(object,0x108)&1)return; // app culled
            if(void* node=vcall<void*>(object,0x20)) {
                auto** children=at<void**>(node,0x168);
                const auto count=at<std::uint16_t>(node,0x172);
                for(std::uint16_t i=0;children&&i<count;++i)crossTree(children[i],start,direction,length,reach,crossing,depth+1);
                return;
            }
            if(!vcall<void*>(object,0x50)||!at<void*>(object,kSkin)||at<void*>(object,kAlpha))return;
            const auto desc=engine.vertexDesc(object);
            if(desc&kEyeData||(!(desc&kHasPosition)&&!vcall<void*>(object,0x58)))return;
            const auto& bound=at<std::array<float,4>>(object,kWorldBound);
            const RE::NiPoint3 offset{bound[0]-start.x,bound[1]-start.y,bound[2]-start.z};
            const float along=dot(offset,direction);
            const RE::NiPoint3 aside{offset.x-direction.x*along,offset.y-direction.y*along,offset.z-direction.z*along};
            const float radius=bound[3]+reach;
            if(!std::isfinite(radius)||dot(aside,aside)>radius*radius)return;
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
            base+0x71F7E0+7+*reinterpret_cast<const std::int32_t*>(base+0x71F7E2)==base+kHeapState;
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
        }else spdlog::error("Face decal preflight failed; wounds skip faces");
        return true;
    }
    void keepAll(bool on) noexcept {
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
                RE::NiPoint3 up{};
                const RE::NiPoint3 world{0,0,1};
                if(!unit(RE::NiPoint3{world.x-into.x*dot(world,into),world.y-into.y*dot(world,into),world.z-into.z*dot(world,into)},up))up={1,0,0};
                const RE::NiPoint3 across=cross(up,into);
                record.vector(0x00,across);record.vector(0x10,cross(across,into));record.vector(0x20,into);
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
        if(!addTo(p,p.skin))return false;
        if(p.skin&&faces) {
            try {
                // Face parts the decal cube (side p.length) can reach.
                std::vector<void*> parts;findFaceParts(p.skin,p.position,p.length*0.87f,parts,0);
                RE::NiPointer<RE::NiAVObject> head{parts.empty()?nullptr:static_cast<RE::NiAVObject*>(findHead(p.skin,0))};
                Cover cover{};
                if(!head||!unit(p.into,cover.into))return true;
                cover.depth=configuration().faceWoundDepth();
                cover.cosine=std::cos(configuration().faceWoundAngle()*0.017453292f);
                if(p.onSurface){cover.surface=p.position;cover.depthKnown=true;}
                else {
                    // The skin under the wound's centre: where its projection line
                    // first meets a face part. A placement off a collision contact
                    // sits up to ~16 units before the skin (Blood.cpp skinPlacement).
                    constexpr float kBefore=12.0f,kSearch=32.0f;
                    const RE::NiPoint3 start{p.position.x-cover.into.x*kBefore,p.position.y-cover.into.y*kBefore,p.position.z-cover.into.z*kBefore};
                    Crossing centre{};
                    for(void* part:parts)crossMesh(part,start,cover.into,kSearch,0.0f,centre);
                    if(centre.found) {
                        cover.surface={start.x+cover.into.x*centre.entry,start.y+cover.into.y*centre.entry,start.z+cover.into.z*centre.entry};
                        cover.depthKnown=true;
                    }
                }
                for(void* part:parts) {
                    auto copy=staticCopy(part,cover);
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
                    // the call only; it is never one of the parent's children.
                    at<void*>(copy.get(),0x28)=at<void*>(part,0x28);
                    addTo(p,copy.get());
                    at<void*>(copy.get(),0x28)=nullptr;
                    keep(std::move(copy),head);
                }
            }catch(...) {}
        }
        return true;
    }
    void followHeads() noexcept {
        std::scoped_lock lock(keptLock);
        for(const auto& entry:faceCopies)if(entry.copy&&entry.head)followHead(entry.copy.get(),entry.head.get());
    }
    bool crossSkin(RE::NiAVObject* skin,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing) noexcept {
        crossing={};
        RE::NiPoint3 along{};
        if(!faces||!skin||!unit(direction,along)||!(length>0.0f))return false;
        try {crossTree(skin,start,along,length,reach,crossing,0);}catch(...) {crossing={};}
        if(crossing.found)crossing.nearby=false;
        return crossing.found||crossing.nearby;
    }
    bool isDecalNode(const RE::NiAVObject* object) noexcept {
        const auto vtable=decalNodeVtable();
        return object&&vtable&&*reinterpret_cast<const std::uintptr_t*>(object)==vtable;
    }
}
