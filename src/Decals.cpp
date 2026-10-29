#include "Decals.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <Windows.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <spdlog/spdlog.h>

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
        installed=true;return true;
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
    bool place(const Placement& p) noexcept {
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
            if(p.skin)p.skin->IncRefCount();
            record.set(0x68,p.skin);
            rotation=p.skin?&spin:nullptr;
            add(*manager,&record,false,nullptr);
            rotation=nullptr;
            RE::NiAVObject* held{};std::memcpy(&held,record.bytes.data()+0x68,sizeof(held));
            if(held)held->DecRefCount();
            return true;
        }catch(...) {rotation=nullptr;return false;}
    }
}
