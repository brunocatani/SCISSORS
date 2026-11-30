#include "RagdollImpacts.h"
#include "ActiveRagdoll.h"
#include "BulletForce.h"
#include "Decals.h"
#include "NativeMeleeBridge.h"
#include "ThrownHits.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/NetImmerse/NiNode.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>

namespace scissors::ragdoll_impacts {
    using Vec=RE::NiPoint3;
    // Copied on the hit thread. collision: the collision object the engine
    // says the shot struck (DamageImpactData+0x30), compared with the limbs'
    // own and never read. Point in game units; direction is the shot's travel.
    struct Runtime::Shot {
        const void* actor{};std::uint32_t form{},ammo{};
        std::uintptr_t collision{};
        Vec point{},direction{};
        float damage{};
        std::uint32_t stagger{}; // the stagger level the hit carries itself (HitData +0xAC)
        RE::ObjectRefHandle handle{};
        bool close{}; // no projectile: a blow, whose reported point may lie well off any limb
        // What the engine's own impact push does with this round (Projectile 0x141050CE0,
        // 0x14105A780): the force it uses (BulletForce), or nothing when the projectile has
        // an explosion without its bit 7 and the record lacks alt trigger.
        float recordForce{-1.0f};
        std::uint32_t explosion{};
        bool enginePushes{};
    };
    namespace {
        namespace physics=havok::physics;
        // Impulse per point of the hit's damage (Havok: kg * m/s), clamped,
        // for a body of kReferenceMass; heavier bodies take more by the square
        // root of their mass, so a torso, chained to
        // ~45 kg of body, still visibly gives way (at a flat 15 the chest moved
        // 1.4 cm). The damage keeps each weapon's strength.
        constexpr float kImpulsePerDamage=0.3f,kMinImpulse=2.0f,kMaxImpulse=18.0f,kReferenceMass=4.0f,kMaxScaledImpulse=40.0f;
        // A shot fired down would press limbs into the ground: its downward
        // share is halved (PLANCK's rule).
        constexpr float kDownwardShare=0.5f;
        // Without the engine's struck body among the limbs, the struck one is
        // the limb whose bone segment lies nearest the hit, within this reach
        // (Havok units, ~21 game units). The segment runs from the body's
        // origin (its joint) through its centre of mass to as far again.
        constexpr float kStrikeReach=0.3f,kCloseReach=1.0f;
        // A hit weaker than this moves nothing (a blocked or glancing one).
        constexpr float kMinDamage=1.0f;
        // The impulse acts at the hit, at most this far off the bone axis, so
        // a hit on a capsule edge or loose armour cannot spin a limb wildly.
        constexpr float kMaxLever=0.12f;
        // And no hit turns a body faster than this (rad/s): the torque's lever counts from the
        // centre of mass, so a hit at a 2 kg hand's wrist spun it at 343 rad/s, a flick no hit gives.
        constexpr float kMaxSpin=25.0f;
        // Loosening: full strength from this (unscaled) impulse up, never
        // below the floor; bones one and two joints away take these shares,
        // since their motors otherwise absorb the push; the root (pelvis) at
        // most kRootLoose, so the body stays over its feet.
        constexpr float kFullLooseImpulse=8.0f,kMinLoose=0.35f,kFirstRing=1.0f,kSecondRing=0.7f,kThirdRing=0.5f,kRootLoose=0.5f;
        // The rest of the body flinches: a hit that moved one limb and left the
        // others to their animation read as a puppet's. Feet stay firm, or he slides.
        constexpr float kFlinchShare=0.3f;
        constexpr std::uint32_t kStruckRecoverMs=800,kFlinchRecoverMs=550;
        // The hit also shoves the bodies around the struck one, by rings of joints,
        // as a share of the speed it gave the struck body.
        constexpr std::array<float,4> kShoveShares{0.0f,0.4f,0.2f,0.1f};
        constexpr float kMaxShoveSpeed=4.0f;
        // A body this low over his root is on the floor: nothing presses it down (game units).
        constexpr float kFloorBodyGame=25.0f;
        constexpr std::size_t kQueue=32,kMaxLimbs=active_ragdoll::kMaxRagdollBones,kMaxNodes=512;
        // Detailed shot lines: at most this many per second, in bursts of kDetailBurst.
        constexpr float kDetailPerSecond=4.0f,kDetailBurst=8.0f,kReportSeconds=5.0f;
        // How long a struck limb is followed after its shot.
        constexpr float kFollowSeconds=0.6f,kCentimetresPerGameUnit=100.0f/69.99f;

        // HitData, FO4VR 1.2.72 raw disassembly. The armor step (around 141044899) scales
        // the physical damage at +0x98 by the armor curve, stores what that took off at
        // +0xA4 and takes it from the health damage at +0x90; the typed damage's share
        // goes to +0xA8 (141044EB6). The hit processing reads the stagger magnitude at
        // +0xAC and the flags at +0xC4 (140E53566, 140E535D4).
        static_assert(offsetof(RE::HitData,resistedPhysicalDamage)==0xA4&&offsetof(RE::HitData,resistedTypedDamage)==0xA8&&offsetof(RE::HitData,flags)==0xC4);
        std::atomic<bool> enabled{},pushing{},stumbling{};
        std::mutex queueLock;
        std::array<Runtime::Shot,kQueue> queue{};std::size_t queued{};
        std::atomic<std::uint64_t> received{},overflow{},failures{},noDirection{},bladeHeld{};

        Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        Vec add(const Vec& a,const Vec& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        Vec mul(const Vec& a,float s){return {a.x*s,a.y*s,a.z*s};}
        float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        float length(const Vec& a){return std::sqrt(dot(a,a));}
        bool unit(const Vec& value,Vec& out) {
            const float l=length(value);if(!std::isfinite(l)||l<1.0e-4f)return false;
            out=mul(value,1.0f/l);return true;
        }
        Vec toVec(const physics::Vector4& v){return {v.x,v.y,v.z};}
        using havok::unpackHalf;
        // Closest point to p on the segment a-b.
        Vec closestOnSegment(const Vec& p,const Vec& a,const Vec& b) {
            const auto ab=sub(b,a);const float span=dot(ab,ab);
            const float t=span>1.0e-8f?std::clamp(dot(sub(p,a),ab)/span,0.0f,1.0f):0.0f;
            return add(a,mul(ab,t));
        }

        // One ragdoll body in the actor's 3D: identity from its node, the
        // ragdoll bone whose body it is (-1: none), and its live state.
        struct Limb {
            ni::BodyIdentity identity{};
            std::int32_t bone{-1};
            const char* name{};
            Vec origin{},com{};
            float mass{},inverseInertia{}; // the largest of its three axes
            float speedBefore{};
            bool live{};
        };
        // The dynamic bodies of the actor's 3D that are his ragdoll's limbs, each
        // matched to its bone through the ragdoll's own body map. Without the map
        // every dynamic body counts and a shot pushes without loosening.
        std::size_t collect(Services& api,RE::NiAVObject* root,const active_ragdoll::RagdollSkeleton* skeleton,std::array<Limb,kMaxLimbs>& out) {
            std::array<RE::NiAVObject*,kMaxNodes> nodes{};nodes[0]=root;
            std::size_t cursor=0,pending=1,count=0;
            while(cursor<pending&&count<out.size()) {
                auto* node=nodes[cursor++];
                if(auto* collision=node->collisionObject.get()) {
                    havok::BodySample sample{};
                    const auto id=api.havok.resolve(collision);
                    // hknp body flags: 2 dynamic, 4 keyframed.
                    if(id!=havok::kInvalidBody&&api.read(id,sample)&&(sample.flags&6)==2) {
                        std::int32_t bone=-1;
                        for(std::uint32_t b=0;skeleton&&b<skeleton->count;++b)
                            if(skeleton->bodies[b]==sample.identity.body){bone=static_cast<std::int32_t>(b);break;}
                        if(!skeleton||bone>=0) {
                            auto& limb=out[count++];limb={};limb.identity=sample.identity;limb.name=node->name.c_str();limb.bone=bone;
                        }
                    }
                }
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<children.size()&&pending<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[pending++]=child;
                }
            }
            return count;
        }
        // Joints from the struck bone along the skeleton tree, up to three (0xFF: farther).
        using Rings=std::array<std::uint8_t,active_ragdoll::kMaxRagdollBones>;
        Rings ringsAround(const active_ragdoll::RagdollSkeleton& skeleton,std::uint32_t struck) {
            Rings ring{};ring.fill(0xFF);ring[struck]=0;
            for(std::uint8_t r=0;r<3;++r)for(std::uint32_t b=0;b<skeleton.count;++b) {
                if(ring[b]!=r)continue;
                const auto parent=skeleton.parents[b];
                const auto next=static_cast<std::uint8_t>(r+1);
                if(parent>=0&&ring[parent]==0xFF)ring[parent]=next;
                for(std::uint32_t c=0;c<skeleton.count;++c)if(skeleton.parents[c]==static_cast<std::int16_t>(b)&&ring[c]==0xFF)ring[c]=next;
            }
            return ring;
        }
        bool isFoot(const char* name){return name&&std::strstr(name,"_Foot");}
        // The struck bone gives way fully, its neighbours by ring through the
        // skeleton tree, the rest of the body a little; returns the struck bone's strength.
        float loosenAround(const active_ragdoll::RagdollSkeleton& skeleton,const Rings& ring,const std::array<Limb,kMaxLimbs>& limbs,std::size_t limbCount,std::uint32_t struck,float strength) {
            constexpr float kShares[]{1.0f,kFirstRing,kSecondRing,kThirdRing};
            for(std::uint32_t b=0;b<skeleton.count;++b) {
                const bool near=ring[b]<=3;
                if(!near) {
                    bool foot=false;
                    for(std::size_t i=0;i<limbCount;++i)foot|=limbs[i].bone==static_cast<std::int32_t>(b)&&isFoot(limbs[i].name);
                    if(foot)continue;
                }
                float value=strength*(near?kShares[ring[b]]:kFlinchShare*Configuration::instance().tuning(config::Number::Flinch));
                if(skeleton.parents[b]<0)value=(std::min)(value,kRootLoose);
                active_ragdoll::loosen(skeleton.owner,skeleton.count,b,value,ring[b]<=1?kStruckRecoverMs:kFlinchRecoverMs);
            }
            return skeleton.parents[struck]<0?(std::min)(strength,kRootLoose):strength;
        }
    }

    void enable(bool hits,bool pushes) noexcept {
        enabled.store(hits,std::memory_order_release);
        const bool value=hits&&pushes;
        if(pushing.exchange(value,std::memory_order_acq_rel)!=value)
            try{spdlog::info("Ragdoll shot impacts {}",value?"on":"off");}catch(...){}
    }
    void enableStumbles(bool value) noexcept {
        if(stumbling.exchange(value,std::memory_order_acq_rel)!=value)
            try{spdlog::info("Ragdoll shot stumbles {}",value?"on":"off");}catch(...){}
    }
    bool answersStagger(const RE::Actor* target,const RE::HitData& data) noexcept {
        using Flag=RE::HitData::Flag;
        return target&&pushing.load(std::memory_order_acquire)&&stumbling.load(std::memory_order_acquire)&&
            data.flags.none(Flag::kBash,Flag::kTimedBash)&&active_ragdoll::owns(target)&&!active_ragdoll::seated(target);
    }
    void onHit(RE::Actor* target,float damage,const RE::HitData& data) noexcept {
        // Every hit on an actor whose ragdoll SCISSORS drives, and on a dead actor:
        // the kill hands him back on this thread, so his killing shot may find him
        // no longer owned, and it is what his fall starts from. A throw's collision
        // object is the object's own, so its struck limb is the one nearest the hit.
        if(!enabled.load(std::memory_order_acquire)||!target||!std::isfinite(damage)||(!active_ragdoll::owns(target)&&!target->IsDead(false)))return;
        // What the hit carried, not what got through: armor keeps a round out of him, not
        // its push. The same round gave a bare chest 48.4 and a plated one 4.8, a tenth of
        // the reaction and no stagger at all.
        const float resisted=data.resistedPhysicalDamage+data.resistedTypedDamage;
        if(std::isfinite(resisted)&&resisted>0.0f)damage+=resisted;
        if(damage<kMinDamage)return;
        try {
            Runtime::Shot shot{target,target->GetFormID(),data.ammo?data.ammo->GetFormID():0u,reinterpret_cast<std::uintptr_t>(data.impactData.colObj.get())};
            const auto& impact=data.impactData;
            shot.point={impact.location.x,impact.location.y,impact.location.z};
            shot.damage=damage*Configuration::instance().tuning(config::Number::ReactionStrength);
            if(!(shot.damage>0.0f))return;
            shot.handle=target->GetHandle();
            // The level the game would have staggered him at, which answersStagger kept from it.
            shot.stagger=answersStagger(target,data)?static_cast<std::uint32_t>((std::max)(0,static_cast<std::int32_t>(data.stagger.underlying()))):0u;
            shot.close=!data.ammo&&!thrown_hits::isThrown(data);
            // A blade going into him (entry, deep, skewer) moves him through
            // the blade itself (BladePenetration's slider and push); a shove
            // sized by its damage would throw the limb off the blade.
            if(native_melee::Submitted strike{};shot.close&&native_melee::submitted(shot.form,shot.point,strike)&&
                (strike.phase==native_melee::Phase::Entry||strike.phase==native_melee::Phase::Deep||strike.phase==native_melee::Phase::Skewer)) {
                bladeHeld.fetch_add(1,std::memory_order_relaxed);return;
            }
            if(const auto* projectile=data.ammo?data.ammo->data.projectile:nullptr) {
                const auto* explosion=projectile->data.explosionType;
                shot.recordForce=bullet_force::effectiveForce(data.ammo,projectile);
                shot.explosion=explosion?explosion->GetFormID():0u;
                shot.enginePushes=!explosion||(explosion->data.flags&0x80u)||(projectile->data.flags&0x4u);
            }
            if(!unit({impact.velocity.x,impact.velocity.y,impact.velocity.z},shot.direction)) {
                // No travel published: the shot came from the shooter.
                const auto aggressor=data.aggressor.get();
                if(!aggressor||!unit(sub(shot.point,aggressor->GetPosition()),shot.direction)){noDirection.fetch_add(1,std::memory_order_relaxed);return;}
            }
            received.fetch_add(1,std::memory_order_relaxed);
            std::scoped_lock lock(queueLock);
            if(queued<queue.size())queue[queued++]=shot;else overflow.fetch_add(1,std::memory_order_relaxed);
        }catch(...){failures.fetch_add(1,std::memory_order_relaxed);}
    }

    void Runtime::clear() noexcept {
        {std::scoped_lock lock(queueLock);_counts.dropped+=queued;queued=0;}
        _stumbles.clear();_falls.clear();
    }
    void Runtime::follow(Services& api,float delta) {
        for(auto& response:_responses) {
            if(!response.active)continue;
            response.elapsed+=delta;
            const auto turn=response.turning?active_ragdoll::watched(response.owner):active_ragdoll::Turn{};
            if(response.turning&&turn.peak>response.turnPeak){response.turnPeak=turn.peak;response.turnPeakAt=response.elapsed;}
            const auto end=[&](const char* why) {
                if(response.turning)
                    spdlog::info("Ragdoll shot response: actor={:08X} limb={} loosened={:.2f} turn peak={:.1f}deg at {:.0f}ms now={:.1f}deg; moved peak={:.1f}cm at {:.0f}ms {}",
                        response.form,response.limb.data(),response.loosened,response.turnPeak,response.turnPeakAt*1000.0f,turn.now,
                        response.peak*kCentimetresPerGameUnit,response.peakAt*1000.0f,why);
                else spdlog::info("Ragdoll shot response: actor={:08X} limb={} loosened={:.2f} moved peak={:.1f}cm at {:.0f}ms {}",response.form,response.limb.data(),
                    response.loosened,response.peak*kCentimetresPerGameUnit,response.peakAt*1000.0f,why);
                response={};
            };
            // Owned means Update kept this live actor with the same 3D this update.
            auto* actor=active_ragdoll::owns(response.actor)?static_cast<RE::Actor*>(const_cast<void*>(response.actor)):nullptr;
            auto* root=actor&&actor->GetFormID()==response.form?actor->Get3D():nullptr;
            havok::BodySample body{};
            if(!root||reinterpret_cast<std::uintptr_t>(root)!=response.root||!api.read(response.identity.body,body)||body.identity!=response.identity) {
                end("(followed until the ragdoll was released)");continue;
            }
            const auto local=math::worldPointToLocal(root->world,body.world.translate);
            const float moved=length(sub(local,response.start));
            if(moved>response.peak){response.peak=moved;response.peakAt=response.elapsed;}
            if(response.elapsed>=kFollowSeconds)
                end(fmt::format("end={:.1f}cm after {:.0f}ms",moved*kCentimetresPerGameUnit,response.elapsed*1000.0f).c_str());
        }
    }
    void Runtime::update(Services& api,const ni::Frame& frame) {
        const float delta=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0.0f;
        _detailBudget=(std::min)(kDetailBurst,_detailBudget+delta*kDetailPerSecond);
        follow(api,delta);
        _stumbles.update(frame);
        std::array<active_ragdoll::Death,active_ragdoll::kMaxDeaths> deaths{};
        const auto died=active_ragdoll::takeDeaths(deaths);
        const bool falling=enabled.load(std::memory_order_acquire);
        for(std::size_t i=0;i<died&&falling;++i)_falls.died(deaths[i].handle,deaths[i].form);
        std::array<Shot,kQueue> batch{};std::size_t count{};
        {std::scoped_lock lock(queueLock);count=queued;std::copy_n(queue.begin(),count,batch.begin());queued=0;}
        if(count&&(!enabled.load(std::memory_order_acquire)||!frame.worldReady||frame.menuBlocked||!api.havok.ready()||
            reinterpret_cast<std::uintptr_t>(api.havok.world())!=frame.world)){_counts.dropped+=count;count=0;}
        // Each actor's shots together: its limbs are collected once per update.
        std::array<bool,kQueue> done{};
        for(std::size_t i=0;i<count;++i) {
            if(done[i])continue;
            std::array<const Shot*,kQueue> shots{};std::size_t mine=0;
            for(std::size_t j=i;j<count;++j)if(!done[j]&&batch[j].actor==batch[i].actor&&batch[j].form==batch[i].form){done[j]=true;shots[mine++]=&batch[j];}
            process(api,shots.data(),mine);
        }
        if(falling)_falls.update(api,frame);else _falls.clear();
        if((_report-=delta)>0)return;
        _report=kReportSeconds;
        const auto in=received.exchange(0,std::memory_order_relaxed),full=overflow.exchange(0,std::memory_order_relaxed);
        const auto failed=failures.exchange(0,std::memory_order_relaxed),undirected=noDirection.exchange(0,std::memory_order_relaxed);
        const auto held=bladeHeld.exchange(0,std::memory_order_relaxed);
        const auto& c=_counts;
        if(in||full||failed||undirected||held||c.dropped)
            spdlog::info("Ragdoll shots: received={} applied={} missed={} notOwned={} noLimbs={} unmappedBone={} guardFailed={} impulseFailed={} dropped={} noDirection={} bladeInsertions={} queueOverflow={} failures={}",
                in,c.applied,c.missed,c.notOwned,c.noLimbs,c.unmapped,c.guardFailed,c.impulseFailed,c.dropped,undirected,held,full,failed);
        _counts={};_skeletonReported=0;
    }
    void Runtime::process(Services& api,const Shot* const* shots,std::size_t count) {
        const auto* first=shots[0];
        // Update ran first in this callback and keeps only live actors with
        // the same 3D, so an owned pointer is a live actor here. A dead owner (one who
        // died seated keeps SCISSORS' ragdoll, limp) takes his shots as any corpse: a
        // live hit's push and shoves would throw a body nothing holds.
        if(!active_ragdoll::owns(first->actor)||static_cast<RE::Actor*>(const_cast<void*>(first->actor))->IsDead(false)) {
            for(std::size_t s=0;s<count;++s)_falls.hit(shots[s]->handle,shots[s]->form,shots[s]->point,shots[s]->direction,shots[s]->damage);
            _counts.notOwned+=count;return;
        }
        // Without ActiveRagdollShotImpacts a living NPC's hits push nothing; they were queued only for the fall above.
        if(!pushing.load(std::memory_order_acquire))return;
        auto* actor=static_cast<RE::Actor*>(const_cast<void*>(first->actor));
        auto* root=actor->GetFormID()==first->form?actor->Get3D():nullptr;
        if(!root){_counts.notOwned+=count;return;}
        active_ragdoll::RagdollSkeleton skeleton{};
        const bool mapped=active_ragdoll::ragdollSkeleton(first->actor,skeleton);
        if(!mapped&&skeleton.stage!=active_ragdoll::SkeletonStage::NotOwned) {
            const auto bit=1u<<static_cast<std::uint32_t>(skeleton.stage);
            if(!(_skeletonReported&bit)) {
                _skeletonReported|=bit;
                spdlog::warn("Ragdoll shots: ragdoll skeleton unavailable at stage '{}' (actor={:08X} interfaceVtable={:X} count={} bone={} parent={}); shots push without loosening",
                    active_ragdoll::toString(skeleton.stage),first->form,skeleton.vtable,skeleton.rawCount,skeleton.badBone,skeleton.badParent);
            }
        }
        std::array<Limb,kMaxLimbs> limbs{};
        const auto limbCount=collect(api,root,mapped?&skeleton:nullptr,limbs);
        std::size_t matched=0;for(std::size_t i=0;i<limbCount;++i)matched+=limbs[i].bone>=0;
        if(!limbCount){_counts.noLimbs+=count;return;}
        // Every bone's body is one of the actor's limb bodies when the map is read right.
        std::size_t bodied=0;for(std::uint32_t b=0;mapped&&b<skeleton.count;++b)bodied+=skeleton.bodies[b]!=active_ragdoll::kNoRagdollBody;
        if(mapped&&matched!=bodied&&!_mappingReported) {
            _mappingReported=true;
            spdlog::warn("Ragdoll shots: the ragdoll's bone map names {} bodies but his 3D holds {} of them (actor={:08X} bone0={} limb0={})",
                bodied,matched,first->form,skeleton.bodies[0],limbs[0].identity.body);
        }
        // Logged after the world lock is released.
        // speed/spin: the body right after the impulse (Havok units/s, rad/s).
        // before: the body as this shot reached it, the engine's own push already on it.
        struct Detail {const Shot* shot{};const Limb* limb{};bool engineBody{};float impulse{},distance{},loosened{},speed{},spin{},before{};};
        std::array<Detail,kQueue> details{};std::size_t detailCount=0;
        // Applied shots, for the balance pushes after the lock, and those that
        // reached no limb but carry a stagger of their own.
        std::array<std::pair<const Shot*,const Limb*>,kQueue> pushed{};std::size_t pushCount=0;
        float bodyMass=0.0f;
        {
            physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
            if(!guard.active()){_counts.guardFailed+=count;return;}
            for(std::size_t i=0;i<limbCount;++i) {
                auto& limb=limbs[i];
                const auto snapshot=physics::snapshotBodyDuringSafeEpoch(api.havok.world(),physics::BodyId{limb.identity.body});
                const auto& body=snapshot.body;
                limb.live=snapshot.valid&&snapshot.motion.valid&&body.bodyId.value==limb.identity.body&&body.motionIndex==limb.identity.motion&&
                    body.shapeAddress==limb.identity.shape&&body.userDataAddress==limb.identity.collisionObject&&(body.flags&6)==2;
                if(!limb.live)continue;
                limb.origin=toVec(body.transform.translation);limb.com=toVec(snapshot.motion.position);
                limb.speedBefore=length(toVec(snapshot.motion.linearVelocity));
                const float inverse=unpackHalf(snapshot.motion.packedInverseInertia[3]);
                limb.mass=std::isfinite(inverse)&&inverse>0.0f?1.0f/inverse:0.0f;
                limb.inverseInertia=(std::max)({unpackHalf(snapshot.motion.packedInverseInertia[0]),unpackHalf(snapshot.motion.packedInverseInertia[1]),unpackHalf(snapshot.motion.packedInverseInertia[2])});
                limb.live=limb.mass>0.0f&&std::isfinite(limb.mass)&&std::isfinite(limb.inverseInertia)&&std::isfinite(length(limb.origin))&&std::isfinite(length(limb.com));
                if(limb.live)bodyMass+=limb.mass;
            }
            const float toHavok=api.havok.gameToHavok();
            const physics::Api physicsApi{api.havok.module(),api.havok.world()};
            const auto segmentEnd=[](const Limb& limb){return add(limb.origin,mul(sub(limb.com,limb.origin),2.0f));};
            for(std::size_t s=0;s<count;++s) {
                const auto& shot=*shots[s];
                const auto hit=mul(shot.point,toHavok);
                std::size_t best=limbCount;Vec closest{};float distance=shot.close?kCloseReach:kStrikeReach;bool engineBody=false;
                for(std::size_t i=0;shot.collision&&i<limbCount;++i)if(limbs[i].live&&limbs[i].identity.collisionObject==shot.collision) {
                    best=i;engineBody=true;closest=closestOnSegment(hit,limbs[i].origin,segmentEnd(limbs[i]));distance=length(sub(hit,closest));break;
                }
                for(std::size_t i=0;!engineBody&&i<limbCount;++i) {
                    if(!limbs[i].live)continue;
                    const auto point=closestOnSegment(hit,limbs[i].origin,segmentEnd(limbs[i]));
                    const float d=length(sub(hit,point));
                    if(d<distance){distance=d;best=i;closest=point;}
                }
                if(best==limbCount){++_counts.missed;if(shot.stagger)pushed[pushCount++]={&shot,nullptr};continue;}
                const auto& limb=limbs[best];
                const float strength=std::clamp(kImpulsePerDamage*shot.damage,kMinImpulse,kMaxImpulse);
                const float magnitude=(std::min)(strength*std::sqrt(limb.mass/kReferenceMass),kMaxScaledImpulse);
                auto impulse=mul(shot.direction,magnitude);
                const float rootHeight=root->world.translate.z*toHavok,floorHeight=kFloorBodyGame*toHavok;
                const auto downward=[&](const Limb& body){return body.com.z-rootHeight<floorHeight?0.0f:kDownwardShare;};
                if(impulse.z<0.0f)impulse.z*=downward(limb);
                auto lever=sub(hit,closest);
                if(const float l=length(lever);l>kMaxLever)lever=mul(lever,kMaxLever/l);
                auto at=add(closest,lever);
                if(const float reach=length(sub(at,limb.com)),most=kMaxSpin/(magnitude*limb.inverseInertia);limb.inverseInertia>0.0f&&reach>most)
                    at=add(limb.com,mul(sub(at,limb.com),most/reach));
                if(!physicsApi.applyImpulseAt(guard,physics::BodyId{limb.identity.body},{impulse.x,impulse.y,impulse.z,0.0f},{at.x,at.y,at.z,0.0f})) {
                    ++_counts.impulseFailed;continue;
                }
                ++_counts.applied;
                pushed[pushCount++]={&shot,&limb};
                float loosened=0.0f;
                if(mapped&&limb.bone>=0) {
                    const auto struck=static_cast<std::uint32_t>(limb.bone);
                    const auto rings=ringsAround(skeleton,struck);
                    loosened=loosenAround(skeleton,rings,limbs,limbCount,struck,std::clamp(strength/kFullLooseImpulse,kMinLoose,1.0f));
                    const float speed=(std::min)(magnitude/limb.mass,kMaxShoveSpeed);
                    for(std::size_t i=0;i<limbCount;++i) {
                        const auto& other=limbs[i];
                        if(i==best||!other.live||other.bone<0)continue;
                        const auto ring=rings[static_cast<std::size_t>(other.bone)];
                        if(ring>=kShoveShares.size())continue;
                        auto shove=mul(shot.direction,speed*kShoveShares[ring]*other.mass);
                        if(shove.z<0.0f)shove.z*=downward(other);
                        (void)physicsApi.applyImpulseAt(guard,physics::BodyId{other.identity.body},{shove.x,shove.y,shove.z,0.0f},{other.com.x,other.com.y,other.com.z,0.0f});
                    }
                }
                else ++_counts.unmapped;
                // postPhysics watches one bone per actor: the newest shot takes it.
                for(auto& response:_responses)if(response.active&&response.actor==first->actor)response.turning=false;
                for(auto& response:_responses) {
                    if(response.active)continue;
                    response={first->actor,first->form,limb.identity};
                    std::snprintf(response.limb.data(),response.limb.size(),"%s",limb.name?limb.name:"");
                    response.root=reinterpret_cast<std::uintptr_t>(root);
                    response.start=math::worldPointToLocal(root->world,mul(limb.origin,api.havok.havokToGame()));
                    response.loosened=loosened;response.active=true;
                    response.owner=skeleton.owner;response.turning=mapped&&limb.name&&active_ragdoll::watch(skeleton.owner,limb.name);
                    break;
                }
                if(_detailBudget>=1.0f&&detailCount<details.size()) {
                    _detailBudget-=1.0f;
                    const auto after=physics::snapshotBodyDuringSafeEpoch(api.havok.world(),physics::BodyId{limb.identity.body});
                    const auto& motion=after.motion;
                    details[detailCount++]={&shot,&limb,engineBody,magnitude,distance,loosened,length(toVec(motion.linearVelocity)),length(toVec(motion.angularVelocity)),limb.speedBefore};
                }
            }
        }
        for(std::size_t i=0;i<detailCount;++i) {
            const auto& d=details[i];
            // The engine's push on a body of this mass: its gameplay settings times the record's force.
            const auto setting=[](std::uintptr_t rva){return *reinterpret_cast<const float*>(REL::Offset(rva).address());};
            const float minMass=setting(0x3754190),share=setting(0x3754148)*(d.limb->mass<minMass?d.limb->mass/minMass:1.0f);
            const float enginePush=d.shot->enginePushes?setting(0x3754118)*share*d.shot->recordForce:0.0f;
            spdlog::info("Ragdoll shot: actor={:08X} limb={} bone={} by={} mass={:.1f}kg impulse={:.1f} deltaV={:.2f}m/s before={:.2f} speed={:.2f} spin={:.1f} offAxis={:.3f} damage={:.1f} ammo={:08X} recordForce={:.1f} explosion={:08X} enginePush={:.1f} loosened={:.2f} limbs={} mapped={}",
                d.shot->form,d.limb->name?d.limb->name:"",d.limb->bone,d.engineBody?"engine":"nearest",d.limb->mass,d.impulse,d.impulse/d.limb->mass,d.before,d.speed,d.spin,
                d.distance,d.shot->damage,d.shot->ammo,d.shot->recordForce,d.shot->explosion,enginePush,d.loosened,limbCount,matched);
        }
        for(std::size_t i=0;i<pushCount&&stumbling.load(std::memory_order_acquire);++i) {
            const auto* limb=pushed[i].second;
            _stumbles.push(actor,pushed[i].first->direction,limb?pushed[i].first->damage:0.0f,limb?limb->name:nullptr,bodyMass,pushed[i].first->point,pushed[i].first->stagger);
        }
    }
}
