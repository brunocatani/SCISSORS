#include "Blood.h"
#include "BloodArtCatalogue.h"
#include "Decals.h"
#include "NativeMeleeBridge.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <RE/NetImmerse/NiNode.h>
#include <ROCK/Collision.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <spdlog/spdlog.h>

namespace redux::blood {
    namespace {
        namespace collision=rock::api::collision;
        using Vec=RE::NiPoint3;
        // FO4VR 1.2.72 raw disassembly, checked 29 Oct 2026.
        // The vanilla handler keeps its own skinned and spray decals; Redux's
        // wounds and spatter are placed on top of them.
        constexpr std::uintptr_t kHitSite=0xE54376,kHandler=0xDF56F0;    // actor hit processing -> vanilla blood handler
        using Handler=void(*)(RE::Actor*,float,RE::HitData*);
        Handler handler{};
        bool installed{};
        std::atomic<bool> enabled{};
        constexpr float kGamePerMeter=69.99f;
        constexpr float kGravity=9.81f*kGamePerMeter;
        constexpr float kChordSeconds=0.08f,kMaximumFlightSeconds=1.2f;

        Vec add(const Vec& a,const Vec& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        Vec mul(const Vec& a,float s){return {a.x*s,a.y*s,a.z*s};}
        float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        Vec cross(const Vec& a,const Vec& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float length(const Vec& a){return std::sqrt(dot(a,a));}
        bool unit(const Vec& value,Vec& out) {
            const float l=length(value);if(!std::isfinite(l)||l<1.0e-4f)return false;
            out=mul(value,1.0f/l);return true;
        }
        Vec perpendicular(const Vec& n) {
            Vec out{};unit(cross(std::abs(n.z)<0.9f?Vec{0,0,1}:Vec{1,0,0},n),out);return out;
        }
        // xorshift32: spatter shape only, never gameplay state.
        struct Random {
            std::uint32_t state{0x9E3779B9u};
            float next(){state^=state<<13;state^=state>>17;state^=state<<5;return static_cast<float>(state>>8)*(1.0f/16777216.0f);}
            float range(float a,float b){return a+(b-a)*next();}
            std::uint8_t quarter(){return static_cast<std::uint8_t>(next()*4.0f)&3u;}
        };

        enum class Kind : std::uint8_t {Slash,Stab,Blunt,Punch,Bullet};
        // Blood art in SCISSORS_Redux.esp (data/plugin/SCISSORS_Redux): the 2x2
        // blunt atlas (a random quarter) and the single-texture families
        // of BloodArtCatalogue.h (No Subtextures, sub-texture 0xFF). Directional
        // art has its motion toward the top of the image.
        constexpr char kPlugin[]="SCISSORS_Redux.esp";
        enum class Atlas : std::uint8_t {Blunt,Count};
        constexpr std::array<std::uint32_t,static_cast<std::size_t>(Atlas::Count)> kAtlas{0x813};
        using art::Family;
        // Written once on the main thread at game data ready, before any hit;
        // read-only afterwards. Hits use the art only once artBound is set.
        std::array<RE::BGSTextureSet*,static_cast<std::size_t>(Atlas::Count)> atlases{};
        std::array<std::array<RE::BGSTextureSet*,16>,art::kFamilies.size()> singles{};
        std::atomic<bool> artBound{};
        // Canvas ratios are the chosen single's (atlas sizes are the decal's own).
        struct Choice {RE::BGSTextureSet* set{};std::uint8_t subTexture{};float canvasWidth{1.0f},canvasHeight{1.0f};};
        const art::FamilyInfo& info(Family family){return art::kFamilies[static_cast<std::size_t>(family)];}
        float lerp(const float (&range)[2],float t){return range[0]+(range[1]-range[0])*std::clamp(t,0.0f,1.0f);}

        // One hit, copied on the hit thread for the game thread. Velocity is the
        // striker's (or projectile's) travel in game units per second.
        // heavy: a long or heavy edge (machete, sword, Shishkebab, axe) that
        // chops where a knife only cuts.
        // weapon and ammo: the forms the native hit carries, logged with its wound.
        // skin: point lies on the posed skin (a bullet's crossing), not on a
        // collision capsule; exit: where a bullet's line leaves the skin.
        struct Hit {Vec point,outward,velocity,exit,exitOutward;Kind kind{};std::uint32_t target{},weapon{},ammo{};bool heavy{},skin{},exits{};};
        std::mutex queueLock;
        std::array<Hit,32> queue{};std::size_t queued{};
        std::atomic<std::uint64_t> hits{},wounds{},refusedWounds{},overflow{},failures{},vanillaTicks{},woundTicks{};
        // Placed wounds per Kind (Slash, Stab, Blunt, Punch, Bullet).
        std::array<std::atomic<std::uint64_t>,5> kinds{};

        struct Motion {float speed,closing,across;Vec direction,tangent;};
        Motion motion(const Hit& hit) {
            Motion m{};m.speed=length(hit.velocity)/kGamePerMeter;
            m.closing=std::max(0.0f,-dot(hit.velocity,hit.outward))/kGamePerMeter;
            const Vec tangential=sub(hit.velocity,mul(hit.outward,dot(hit.velocity,hit.outward)));
            m.across=length(tangential)/kGamePerMeter;
            if(!unit(hit.velocity,m.direction))m.direction=mul(hit.outward,-1.0f);
            if(!unit(tangential,m.tangent))m.tangent=perpendicular(hit.outward);
            return m;
        }
        Kind classify(const RE::HitData& data,const native_melee::Submitted* strike) {
            if(data.ammo)return Kind::Bullet;
            if(strike&&strike->unarmed)return Kind::Punch;
            const auto* weapon=data.weapon.object?data.weapon.object->As<RE::TESObjectWEAP>():nullptr;
            if(!weapon)return Kind::Punch;
            using Type=RE::WEAPON_TYPE;
            const auto type=weapon->weaponData.type.get();
            if(type==Type::kHandToHand)return Kind::Punch;
            const bool edge=native_melee::classify(weapon->GetFormID())==native_melee::Owner::Blade||type==Type::kOneHandSword||
                type==Type::kOneHandDagger||type==Type::kTwoHandSword||type==Type::kOneHandAxe||type==Type::kTwoHandAxe;
            if(!edge)return Kind::Blunt;
            // A profiled blade knows which of its parts met the body.
            if(strike)switch(strike->stroke) {
            case blade::Stroke::Pierce:return Kind::Stab;
            case blade::Stroke::Slash:return Kind::Slash;
            case blade::Stroke::Flat:return Kind::Blunt;
            default:break;
            }
            // Any other edge cuts: nothing tells its tip from its edge, and a
            // swing meets the collision capsule head-on (closing speed close
            // to its whole speed), which no motion test can tell from a thrust.
            return Kind::Slash;
        }
        bool heavyEdge(const RE::HitData& data) {
            const auto* weapon=data.weapon.object?data.weapon.object->As<RE::TESObjectWEAP>():nullptr;
            if(!weapon)return false;
            using Type=RE::WEAPON_TYPE;
            const auto type=weapon->weaponData.type.get();
            const auto family=blade::family(weapon->GetFormID());
            if(family==blade::Family::Knife||family==blade::Family::Switchblade||type==Type::kOneHandDagger)return false;
            return family!=blade::Family::None||type==Type::kOneHandSword||type==Type::kTwoHandSword||
                type==Type::kOneHandAxe||type==Type::kTwoHandAxe;
        }
        Choice atlas(Atlas which,Random& random){return {atlases[static_cast<std::size_t>(which)],random.quarter()};}
        Choice single(Family family,Random& random) {
            const auto& i=info(family);
            const auto variant=std::min<std::size_t>(i.variants-1u,static_cast<std::size_t>(random.next()*static_cast<float>(i.variants)));
            const auto& ratio=art::kVariants[i.firstVariant+variant];
            return {singles[static_cast<std::size_t>(family)][variant],0xFF,ratio.canvasPerVisibleWidth,ratio.canvasPerVisibleHeight};
        }
        // Side of a square skinned decal whose canvas holds a single-texture mark
        // at fraction t of its family's visible size range.
        float skinSide(Family family,const Choice& choice,float t) {
            const auto& i=info(family);
            return std::max(lerp(i.visibleHeight,t)*choice.canvasHeight,lerp(i.visibleWidth,t)*choice.canvasWidth);
        }
        // Downhill direction on a surface with outward normal n; false when the
        // surface is too flat for blood to run.
        bool downhill(const Vec& n,Vec& out){return std::abs(n.z)<0.85f&&unit(Vec{n.x*n.z,n.y*n.z,n.z*n.z-1.0f},out);}
        constexpr float kSkinLead=6.0f;
        // A mark with no direction turns at random about the projection axis.
        void spin(decals::Placement& p,Random& random) {
            Vec into{},along{};
            if(!unit(p.into,into))return;
            const Vec base=perpendicular(into),side=cross(into,base);
            const float angle=random.next()*6.2831853f;
            along=add(mul(base,std::cos(angle)),mul(side,std::sin(angle)));
            p.along=along;
        }
        // Gunshot art bleeds toward the bottom of the image: it hangs upright,
        // tilted a little at random.
        void upright(decals::Placement& p,Random& random) {
            Vec into{},up{};
            if(!unit(p.into,into)||!unit(sub(Vec{0,0,1},mul(into,dot(Vec{0,0,1},into))),up)){spin(p,random);return;}
            const float angle=(random.next()-0.5f)*0.35f;
            p.along=add(mul(up,std::cos(angle)),mul(cross(into,up),std::sin(angle)));
        }
        decals::Placement skinPlacement(RE::NiAVObject* skin,RE::TESObjectCELL* cell,const Vec& point,const Vec& into,bool onSkin=false) {
            decals::Placement p{};
            // A skinned decal is a cube: the engine reads only the record's +0x8C
            // size, for the texture square and the projection depth alike
            // (geometry decal constructor 14071EA10). A point on the skin centres
            // the box on itself. A contact on a collision capsule lies up to ~10
            // units inside or outside the skin, so the box is centred kSkinLead
            // back along the projection: with the padded body art (at least 24
            // units, tools/build_blood_art.py) it reaches 18 units in front of
            // the contact and 6 behind it.
            p.position=onSkin?point:sub(point,mul(into,kSkinLead));p.into=into;p.skin=skin;p.cell=cell;p.onSurface=onSkin;
            // Blended: the art's graded alpha carries the soft blood around a
            // wound, which an alpha test cuts down to the dark core.
            p.alphaBlend=true;p.shininess=1.0f;p.parallaxScale=1.0f;
            // Every skin partition: the engine's limb bit (DED720 + 1, as DF56F0
            // builds it) leaves head hits undecaled; the projection box keeps
            // the wound local.
            p.bodyParts=0xFFFFFFFEu;
            return p;
        }
        // Skinned sides: deep enough to reach the skin from the capsule hit
        // (see skinPlacement), small enough to stay local; larger boxes span
        // most of a torso and the engine drops them (bench, 29 Oct 2026).
        constexpr float kMinimumSkinSide=24.0f,kMaximumSkinSide=40.0f;
        bool place(decals::Placement& p,const Choice& choice,float side) {
            if(p.skin)side=std::clamp(side,kMinimumSkinSide,kMaximumSkinSide);
            p.textures=choice.set;p.subTexture=choice.subTexture;p.length=side;p.width=side;
            return decals::place(p);
        }
        // Blood running down from an open wound, its source at the wound.
        void bloodRun(decals::Placement p,const Vec& outward,float strength,Random& random) {
            Vec down{};if(!downhill(outward,down))return;
            const auto choice=single(Family::NpcBloodRun,random);
            // Runs of 8-13 units: the padded art's 24-40 skinned sides.
            constexpr float kRun[2]{8.0f,13.0f};
            const float length=lerp(kRun,strength);
            const float side=length*choice.canvasHeight;
            p.position=add(p.position,mul(down,length*0.45f));
            p.along=mul(down,-1.0f); // the art flows toward its bottom
            if(!place(p,choice,side))refusedWounds.fetch_add(1,std::memory_order_relaxed);
        }
        // One line per wound, at most ten a second (hit threads share the window).
        void logWound(const Hit& hit,const decals::Placement& p,float side,bool placed) {
            static std::atomic<std::uint64_t> window{},count{};
            const auto second=GetTickCount64()/1000;
            if(window.exchange(second)!=second)count.store(0);
            if(count.fetch_add(1)>=10)return;
            constexpr const char* kKinds[]{"slash","stab","blunt","punch","bullet"};
            spdlog::info("BLOOD wound {} target={:08X} weapon={:08X} ammo={:08X} side={:.1f} hit=({:.1f},{:.1f},{:.1f}) into=({:.2f},{:.2f},{:.2f}) onSkin={} placed={}",
                kKinds[static_cast<std::size_t>(hit.kind)],hit.target,hit.weapon,hit.ammo,side,hit.point.x,hit.point.y,hit.point.z,p.into.x,p.into.y,p.into.z,hit.skin,placed);
        }
        // Open punctures, so a second stab into the same hole reuses it: a fast
        // thrust strikes on contact and again when driven home, as Blade &
        // Sorcery deals both. Hit threads share the ring.
        struct Hole {std::uint32_t target{};Vec point{};std::uint64_t time{};};
        std::mutex holeLock;
        std::array<Hole,8> holes{};std::size_t nextHole{};
        constexpr float kHoleGame=5.0f;
        constexpr std::uint64_t kHoleMs=2000;
        bool reopens(const Hit& hit) {
            const auto now=GetTickCount64();
            std::scoped_lock lock(holeLock);
            for(auto& hole:holes)if(hole.target==hit.target&&now-hole.time<=kHoleMs&&length(sub(hole.point,hit.point))<=kHoleGame){hole.time=now;return true;}
            holes[nextHole]={hit.target,hit.point,now};nextHole=(nextHole+1)%holes.size();
            return false;
        }
        // The engine reports a bullet's impact on the collision capsule it
        // struck, which can sit well behind the skin (the gap between the chest
        // capsules) or outside it (in the hair). The wound goes where the
        // bullet's line crosses the posed skin instead: entering at the first
        // crossing and leaving at the last one, searched kBulletSearch either
        // side of the impact. A line through hair alone marks the skin nearest
        // to it, within kUnderHair.
        constexpr float kBulletSearch=60.0f;
        constexpr float kUnderHair=10.0f;
        constexpr float kThroughBody=4.0f; // a shorter crossing grazes the skin: no exit wound
        // A melee contact lies on a collision capsule or a Redux shape, up to
        // ~10 units inside or outside the skin; its wound goes where the
        // stroke's line crosses the posed skin, as a bullet's does: a point
        // along its travel, an edge or a blunt face along the contact normal
        // into the body, searched kMeleeSearch either side of the contact.
        constexpr float kMeleeSearch=20.0f;
        void onSkin(RE::Actor& target,Hit& hit,const Vec& direction,float search,bool exits) {
            decals::Crossing crossing{};
            const Vec start=sub(hit.point,mul(direction,search));
            if(!decals::crossSkin(target.Get3D(),start,direction,2.0f*search,kUnderHair,crossing))return;
            if(!crossing.found){hit.point=crossing.nearPoint;hit.outward=crossing.nearNormal;hit.skin=true;return;}
            hit.point=add(start,mul(direction,crossing.entry));hit.outward=crossing.entryNormal;hit.skin=true;
            if(!exits)return;
            hit.exits=crossing.exit-crossing.entry>=kThroughBody;
            hit.exit=add(start,mul(direction,crossing.exit));hit.exitOutward=crossing.exitNormal;
        }
        void onSkin(RE::Actor& target,Hit& hit) {
            Vec direction{};
            if(hit.kind==Kind::Bullet){if(unit(hit.velocity,direction))onSkin(target,hit,direction,kBulletSearch,true);return;}
            if(hit.kind!=Kind::Stab||!unit(hit.velocity,direction))direction=mul(hit.outward,-1.0f);
            onSkin(target,hit,direction,kMeleeSearch,false);
        }
        void wound(RE::Actor& target,const Hit& hit) {
            auto* skin=target.Get3D();auto* cell=target.GetParentCell();
            static thread_local Random random{0x2545F491u};
            if(!skin||!cell||!artBound.load(std::memory_order_acquire)){refusedWounds.fetch_add(1,std::memory_order_relaxed);return;}
            if(hit.kind==Kind::Stab&&reopens(hit))return;
            const auto m=motion(hit);
            // A point or a bullet enters along its travel, so its wound lies where
            // that line meets the skin, as Blade & Sorcery projects its wounds;
            // the contact itself is on the collision capsule, off the skin.
            // Edges and blunt faces mark the surface they press on. A wound found
            // on the skin projects straight into it: along a steep line (a cheek,
            // a temple) the builder keeps only triangles facing against the
            // projection and inside its box, and drops most of the mark.
            const bool driven=hit.kind==Kind::Stab||hit.kind==Kind::Bullet;
            auto p=skinPlacement(skin,cell,hit.point,driven&&!hit.skin?m.direction:mul(hit.outward,-1.0f),hit.skin);
            p.along=m.tangent;
            // Atlas sizes span each record's authored range (the marks fill
            // 20-75% of their cells); singles size from the catalogue.
            Choice choice{};float side{};bool open=false;
            switch(hit.kind) {
            case Kind::Slash:
                if(m.across>=3.0f*m.closing){choice=single(Family::NpcGraze,random);side=skinSide(Family::NpcGraze,choice,(m.across-1.0f)/5.0f);}
                // A heavy edge driven hard chops open, harder still to the bone.
                else if(hit.heavy&&m.closing>=4.5f){choice=single(Family::NpcBoneGash,random);side=skinSide(Family::NpcBoneGash,choice,(m.closing-4.5f)/2.0f);open=true;}
                else if(hit.heavy&&m.closing>=2.5f){choice=single(Family::NpcChop,random);side=skinSide(Family::NpcChop,choice,(m.closing-2.5f)/2.0f);open=true;}
                else{choice=single(Family::NpcCut,random);side=skinSide(Family::NpcCut,choice,(m.across-1.0f)/4.0f);open=true;}
                break;
            case Kind::Stab:choice=single(Family::NpcStab,random);side=skinSide(Family::NpcStab,choice,(m.closing-1.0f)/3.0f);open=true;break;
            case Kind::Blunt:
                // A heavy blow splits the skin; a lighter one bruises and bleeds.
                if(m.closing>=3.5f){choice=single(Family::NpcLaceration,random);side=skinSide(Family::NpcLaceration,choice,(m.closing-3.5f)/4.0f);open=true;}
                else{choice=atlas(Atlas::Blunt,random);side=lerp({24.0f,32.0f},(m.closing-1.0f)/2.5f);spin(p,random);}
                break;
            case Kind::Punch:choice=single(Family::NpcFistBruise,random);side=skinSide(Family::NpcFistBruise,choice,(m.closing-1.5f)/3.0f);spin(p,random);break;
            // Gunshot art carries its own bleeding; no separate run below it.
            default:choice=single(Family::NpcEntry,random);side=skinSide(Family::NpcEntry,choice,random.next());upright(p,random);break;
            }
            const bool placed=place(p,choice,side);
            logWound(hit,p,side,placed);
            if(hit.exits) {
                auto exit=skinPlacement(skin,cell,hit.exit,mul(hit.exitOutward,-1.0f),true);
                upright(exit,random);
                const auto exitChoice=single(Family::NpcExit,random);
                if(place(exit,exitChoice,skinSide(Family::NpcExit,exitChoice,random.next())))wounds.fetch_add(1,std::memory_order_relaxed);
                else refusedWounds.fetch_add(1,std::memory_order_relaxed);
            }
            if(placed) {
                wounds.fetch_add(1,std::memory_order_relaxed);kinds[static_cast<std::size_t>(hit.kind)].fetch_add(1,std::memory_order_relaxed);
                if(open)bloodRun(p,hit.outward,random.next(),random);
            }else refusedWounds.fetch_add(1,std::memory_order_relaxed);
        }
        void hook(RE::Actor* target,float damage,RE::HitData* data) noexcept {
            const bool ours=enabled.load(std::memory_order_acquire)&&target&&data&&target!=RE::PlayerCharacter::GetSingleton();
            LARGE_INTEGER start{},middle{},end{};QueryPerformanceCounter(&start);
            handler(target,damage,data);
            QueryPerformanceCounter(&middle);vanillaTicks.fetch_add(middle.QuadPart-start.QuadPart,std::memory_order_relaxed);
            if(!ours)return;
            try {
                hits.fetch_add(1,std::memory_order_relaxed);
                Hit hit{};
                const auto copy=[](const auto& value){return Vec{value.x,value.y,value.z};};
                hit.point=copy(data->impactData.location);hit.velocity=copy(data->impactData.velocity);
                Vec normal=copy(data->impactData.normal);
                native_melee::Submitted submitted{};
                const auto* strike=native_melee::submitted(target->GetFormID(),hit.point,submitted)?&submitted:nullptr;
                if(strike){normal=strike->normal;hit.velocity=strike->velocity;}
                if(!strike&&length(hit.velocity)<1.0f) {
                    // NPC melee publishes no velocity: the blow travels from the attacker.
                    const auto aggressor=data->aggressor.get();
                    Vec toward{};
                    if(aggressor&&unit(sub(target->GetPosition(),aggressor->GetPosition()),toward))hit.velocity=mul(toward,4.0f*kGamePerMeter);
                }
                if(!unit(normal,hit.outward)&&!unit(mul(hit.velocity,-1.0f),hit.outward))hit.outward={0,0,1};
                if(dot(hit.outward,hit.velocity)>0)hit.outward=mul(hit.outward,-1.0f);
                hit.kind=classify(*data,strike);hit.target=target->GetFormID();hit.heavy=heavyEdge(*data);
                hit.weapon=data->weapon.object?data->weapon.object->GetFormID():0;hit.ammo=data->ammo?data->ammo->GetFormID():0;
                onSkin(*target,hit);
                wound(*target,hit);
                {
                    std::scoped_lock lock(queueLock);
                    if(queued<queue.size())queue[queued++]=hit;else overflow.fetch_add(1,std::memory_order_relaxed);
                }
            }catch(...){failures.fetch_add(1,std::memory_order_relaxed);}
            QueryPerformanceCounter(&end);woundTicks.fetch_add(end.QuadPart-middle.QuadPart,std::memory_order_relaxed);
        }

        // Game thread only below.
        // A cluster drop is the bulk of a heavy blow and stains as a directional
        // spatter cluster instead of a single drop.
        struct Drop {Vec origin,velocity;float t{};double spawn{};float size{};std::uint32_t victim{};bool cluster{};};
        struct Stain {Vec point,normal,velocity;double due{};float size{};std::uint32_t victim{};bool cluster{};};
        std::array<Drop,192> drops{};std::size_t dropCount{};
        std::array<Stain,256> stains{};std::size_t stainCount{};
        Random spatter{};
        std::uint64_t spawned{},casts{},castRefusals{},landed{},placed{},refusedStains{},lost{};
        double lastReport{};
        double seconds(){return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();}
        Vec at(const Drop& d,float t){return {d.origin.x+d.velocity.x*t,d.origin.y+d.velocity.y*t,d.origin.z+d.velocity.z*t-0.5f*kGravity*t*t};}
        Vec velocityAt(const Drop& d,float t){return {d.velocity.x,d.velocity.y,d.velocity.z-kGravity*t};}
        Vec cone(const Vec& axis,float degrees) {
            const Vec u=perpendicular(axis),v=cross(axis,u);
            const float angle=degrees*0.0174533f*std::sqrt(spatter.next()),turn=6.2831853f*spatter.next();
            Vec out{};unit(add(mul(axis,std::cos(angle)),add(mul(u,std::sin(angle)*std::cos(turn)),mul(v,std::sin(angle)*std::sin(turn)))),out);return out;
        }
        void spawn(const Hit& hit,double now) {
            auto* form=RE::TESForm::GetFormByID(hit.target);auto* actor=form?form->As<RE::Actor>():nullptr;
            if(!actor)return;
            const auto m=motion(hit);const Vec& n=hit.outward;
            const auto emit=[&](int count,const Vec& axis,float minimum,float maximum,float spread,const Vec& offset,float small,float large) {
                Vec direction{};if(!unit(axis,direction))return;
                for(int i=0;i<count;++i) {
                    if(dropCount==drops.size()){lost+=static_cast<std::uint64_t>(count-i);return;}
                    drops[dropCount++]={add(hit.point,offset),mul(cone(direction,spread),spatter.range(minimum,maximum)*kGamePerMeter),0.0f,now,
                        spatter.range(small,large),hit.target};
                    ++spawned;
                }
            };
            const float swing=std::min(m.speed,9.0f);
            const std::size_t first=dropCount;
            const bool heavy=(hit.kind==Kind::Blunt&&m.closing>=3.0f)||(hit.kind==Kind::Punch&&m.closing>=4.0f)||hit.kind==Kind::Bullet;
            switch(hit.kind) {
            case Kind::Slash:
                // Cast-off along the cut, then a short outward release.
                emit(std::min(18,static_cast<int>(8+m.across*2)),add(m.tangent,mul(n,0.35f)),0.5f*m.across,1.1f*m.across+0.5f,22.0f,
                    add(mul(n,3.0f),mul(m.tangent,4.0f)),1.2f,3.5f);
                emit(3,n,0.5f,1.5f,40.0f,mul(n,3.0f),1.0f,2.5f);
                break;
            case Kind::Stab:
                emit(4,n,0.4f,1.6f,40.0f,mul(n,3.0f),1.2f,3.0f);
                break;
            case Kind::Blunt:
                // Carried with the blow, plus radial back spatter from the impact.
                emit(std::min(18,static_cast<int>(6+m.closing*3)),add(m.direction,mul(n,0.25f)),0.5f*swing,1.2f*swing+0.5f,25.0f,
                    add(mul(n,3.0f),mul(m.tangent,5.0f)),1.0f,4.0f);
                emit(std::min(6,static_cast<int>(3+m.closing)),n,0.8f,2.5f,50.0f,mul(n,3.0f),0.8f,2.0f);
                break;
            case Kind::Punch:
                emit(std::min(6,static_cast<int>(2+m.closing)),add(m.direction,mul(n,0.4f)),0.4f*swing,0.9f*swing+0.3f,30.0f,mul(n,3.0f),1.0f,2.5f);
                break;
            default:
                // Exit spatter forward of the wound, fine back spatter toward the shooter.
                emit(8,m.direction,3.0f,7.0f,14.0f,mul(m.direction,16.0f),0.8f,2.5f);
                emit(4,n,1.0f,3.0f,40.0f,mul(n,3.0f),0.6f,1.6f);
                break;
            }
            if(heavy&&first<dropCount){drops[first].cluster=true;drops[first].size=std::min(1.0f,m.closing/6.0f+0.3f);}
        }
        collision::WorldRaycastRequest ray(const Vec& start,const Vec& direction,float distance,const rock::api::core::Snapshot& frame,collision::WorldRaycastFilter filter) {
            collision::WorldRaycastRequest request{};
            request.startGame={start.x,start.y,start.z};request.directionGame={direction.x,direction.y,direction.z};
            request.maxDistanceGame=std::min(distance,collision::kMaxRaycastDistanceGame);
            request.worldGeneration=frame.sample.worldGeneration;request.skeletonGeneration=frame.sample.skeletonGeneration;
            request.providerGeneration=frame.sample.providerGeneration;
            request.filter=filter;
            return request;
        }
        // Exit wound of a bullet: cast back along its path from beyond the body;
        // the pick ray stops on the first body, the far side of the victim.
        void castArcs(Services& services,const rock::api::core::Snapshot& frame,std::uint32_t& budget) {
            std::size_t i=0;
            while(i<dropCount&&budget>0) {
                Drop& d=drops[i];
                const float t0=d.t,t1=d.t+kChordSeconds;
                const Vec a=at(d,t0),b=at(d,t1);
                Vec direction{};const float distance=length(sub(b,a));
                if(!unit(sub(b,a),direction)){d=drops[--dropCount];continue;}
                // Drops pass actors, the victim included, and land only on the scene.
                auto request=ray(a,direction,distance,frame,collision::WorldRaycastFilter::Surfaces);
                collision::WorldRaycastResult result{};
                --budget;++casts;
                if(services.collision->queryWorldRaycast(services.owner,&request,&result)!=Status::Ok){++castRefusals;break;}
                const bool normal=(result.flags&static_cast<std::uint32_t>(collision::WorldRaycastResultFlag::NormalValid))!=0;
                if(result.hit&&normal) {
                    const Vec p{result.hitPointGame.x,result.hitPointGame.y,result.hitPointGame.z};
                    const float landing=t0+result.hitFraction*kChordSeconds;
                    if(stainCount<stains.size()) {
                        stains[stainCount++]={p,{result.hitNormalGame.x,result.hitNormalGame.y,result.hitNormalGame.z},velocityAt(d,landing),d.spawn+landing,d.size,d.victim,d.cluster};
                        ++landed;
                    }else ++lost;
                    d=drops[--dropCount];continue;
                }
                d.t=t1;
                if(d.t>kMaximumFlightSeconds){d=drops[--dropCount];++lost;continue;}
                ++i;
            }
        }
        // Forensic stain: a drop striking at angle a leaves an ellipse whose
        // width/length = sin(a), its long axis and tail along the drop's travel.
        // Near-perpendicular drops leave round stains, oblique ones tailed
        // drops, grazing ones streaks.
        void placeStains(double now) {
            const bool bound=artBound.load(std::memory_order_acquire);
            std::uint32_t budget=6;
            for(std::size_t i=0;i<stainCount&&budget>0;) {
                const Stain s=stains[i];
                if(s.due>now){++i;continue;}
                stains[i]=stains[--stainCount];--budget;
                auto* form=RE::TESForm::GetFormByID(s.victim);auto* actor=form?form->As<RE::Actor>():nullptr;
                auto* cell=actor?actor->GetParentCell():nullptr;
                Vec normal{},incoming{};
                if(!bound||!cell||!unit(s.normal,normal)||!unit(s.velocity,incoming)){++refusedStains;continue;}
                const float sine=std::clamp(std::abs(dot(incoming,normal)),0.05f,1.0f);
                Family family{};float width{},length{};
                if(s.cluster) {
                    family=Family::DirectionalCluster;
                    const auto& cluster=info(family);length=lerp(cluster.visibleHeight,s.size);width=lerp(cluster.visibleWidth,s.size);
                }else {
                    family=sine>=0.8f?Family::RoundDrop:sine>=0.3f?Family::TailedDrop:Family::GrazingStreak;
                    const auto& drop=info(family);
                    width=std::clamp(s.size*0.6f,drop.visibleWidth[0],drop.visibleWidth[1]);
                    length=family==Family::RoundDrop?width:std::clamp(width/sine,drop.visibleHeight[0],drop.visibleHeight[1]);
                }
                const auto choice=single(family,spatter);
                decals::Placement p{};
                p.position=s.point;p.into=mul(normal,-1.0f);p.along=incoming;
                p.width=width*choice.canvasWidth;p.length=length*choice.canvasHeight;p.depth=48.0f; // as the vanilla spray: covers the surface's relief
                p.textures=choice.set;p.subTexture=choice.subTexture;
                p.alphaBlend=true;p.shininess=1.0f;p.parallaxScale=1.0f;p.cell=cell;
                if(decals::place(p))++placed;else ++refusedStains;
            }
        }
        double ticksToMicroseconds(std::uint64_t ticks) {
            static const double frequency=[]{LARGE_INTEGER f{};QueryPerformanceFrequency(&f);return static_cast<double>(f.QuadPart);}();
            return static_cast<double>(ticks)*1.0e6/frequency;
        }
        void report(double now,double updateMicroseconds) {
            static double updateTotal{};static std::uint64_t updates{};
            updateTotal+=updateMicroseconds;++updates;
            if(now-lastReport<5.0)return;
            lastReport=now;
            const auto h=hits.exchange(0),w=wounds.exchange(0),rw=refusedWounds.exchange(0),o=overflow.exchange(0),f=failures.exchange(0);
            const auto vanilla=vanillaTicks.exchange(0),ours=woundTicks.exchange(0);
            if(!h&&!spawned&&!placed&&!rw&&!f)return;
            const auto k=[](std::size_t i){return kinds[i].exchange(0);};
            spdlog::info("BLOOD hits={} wounds={} (slash={} stab={} blunt={} punch={} bullet={}) refusedWounds={} drops={} casts={} castRefusals={} landed={} stains={} refusedStains={} lost={} queueOverflow={} failures={} "
                "vanillaHandler={:.1f}us woundPlacement={:.1f}us update={:.1f}us/frame",
                h,w,k(0),k(1),k(2),k(3),k(4),rw,spawned,casts,castRefusals,landed,placed,refusedStains,lost,o,f,ticksToMicroseconds(vanilla),ticksToMicroseconds(ours),
                updates?updateTotal/static_cast<double>(updates):0.0);
            spawned=casts=castRefusals=landed=placed=refusedStains=lost=0;updateTotal=0;updates=0;
        }
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        {
            std::array<std::uint8_t,5> bytes{};std::memcpy(bytes.data(),reinterpret_cast<void*>(base+kHitSite),5);
            std::int32_t offset{};std::memcpy(&offset,bytes.data()+1,4);
            if(bytes[0]!=0xE8||base+kHitSite+5+offset!=base+kHandler){spdlog::error("Blood call-site mismatch at RVA {:X}; blood effects disabled",kHitSite);return false;}
        }
        if(std::memcmp(reinterpret_cast<void*>(base+kHandler),"\x48\x8b\xc4\x4c\x89\x40\x18\x55",8)!=0) {
            spdlog::error("Blood handler preflight failed; blood effects disabled");return false;
        }
        handler=reinterpret_cast<Handler>(base+kHandler);
        try {
            F4SE::GetTrampoline().write_call<5>(base+kHitSite,reinterpret_cast<std::uintptr_t>(&hook));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...) {spdlog::error("Blood hook installation failed; blood effects disabled");return false;}
        installed=true;spdlog::info("Blood hook ready: hit handler verified");return true;
    }
    void enable(bool value) noexcept {
        enabled.store(value&&installed,std::memory_order_release);
        decals::keepAll(value&&installed);
    }
    void bindArt() noexcept {
        try {
            auto* data=RE::TESDataHandler::GetSingleton();
            bool complete=data&&data->LookupModByName(kPlugin);
            std::size_t bound=0;
            const auto lookup=[&](std::uint32_t id) {
                auto* set=complete?data->LookupForm<RE::BGSTextureSet>(id,kPlugin):nullptr;
                if(!set&&complete){spdlog::error("{}: texture set {:06X} missing",kPlugin,id);complete=false;}
                bound+=set?1:0;return set;
            };
            for(std::size_t a=0;a<atlases.size();++a)atlases[a]=lookup(kAtlas[a]);
            for(std::size_t f=0;f<art::kFamilies.size();++f)
                for(std::uint32_t v=0;v<art::kFamilies[f].variants;++v)singles[f][v]=lookup(art::kFamilies[f].first+v);
            artBound.store(complete,std::memory_order_release);
            if(complete)spdlog::info("Blood art bound: {} texture sets from {}",bound,kPlugin);
            else spdlog::error("{} is not active or incomplete; wounds and stains disabled",kPlugin);
        }catch(...){artBound.store(false,std::memory_order_release);}
    }
    void update(Services& services,const rock::api::core::Snapshot& frame) noexcept {
        try {
            LARGE_INTEGER start{},end{};QueryPerformanceCounter(&start);
            const double now=seconds();
            std::array<Hit,32> batch{};std::size_t count{};
            {std::scoped_lock lock(queueLock);count=queued;std::copy_n(queue.begin(),count,batch.begin());queued=0;}
            std::uint32_t budget=services.collision?collision::kMaxRaycastsPerOwnerPerFrame:0u;
            if(enabled.load(std::memory_order_acquire))for(std::size_t i=0;i<count;++i) {
                spawn(batch[i],now);
            }
            else {dropCount=0;stainCount=0;}
            decals::followHeads();
            castArcs(services,frame,budget);
            placeStains(now);
            QueryPerformanceCounter(&end);
            report(now,ticksToMicroseconds(end.QuadPart-start.QuadPart));
        }catch(...){failures.fetch_add(1,std::memory_order_relaxed);}
    }
}
