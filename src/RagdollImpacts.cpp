#include "RagdollImpacts.h"
#include "ActiveRagdoll.h"
#include "Decals.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/NetImmerse/NiNode.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace redux::ragdoll_impacts {
    using Vec=RE::NiPoint3;
    // Copied on the hit thread. collision: the collision object the engine
    // says the shot struck (DamageImpactData+0x30), compared with the limbs'
    // own and never read. Point in game units; direction is the shot's travel.
    struct Runtime::Shot {
        const void* actor{};std::uint32_t form{},ammo{};
        std::uintptr_t collision{};
        Vec point{},direction{};
        float damage{};
    };
    namespace {
        namespace physics=havok::physics;
        // Impulse per point of the hit's damage (Havok: kg * m/s), clamped.
        // Real shots carry about this much (a 10 g bullet at 800 m/s: 8); the
        // damage keeps each weapon's own strength.
        constexpr float kImpulsePerDamage=0.3f,kMinImpulse=2.0f,kMaxImpulse=18.0f;
        // A shot fired down would press limbs into the ground: its downward
        // share is halved (PLANCK's rule).
        constexpr float kDownwardShare=0.5f;
        // Without the engine's struck body among the limbs, the struck one is
        // the limb whose bone segment lies nearest the hit, within this reach
        // (Havok units, ~21 game units). The segment runs from the body's
        // origin (its joint) through its centre of mass to as far again.
        constexpr float kStrikeReach=0.3f;
        // The impulse acts at the hit, at most this far off the bone axis, so
        // a hit on a capsule edge or loose armour cannot spin a limb wildly.
        constexpr float kMaxLever=0.12f;
        // Loosening: full strength from this impulse up, never below the
        // floor; bones one and two joints away take these shares; the root
        // (pelvis) at most kRootLoose, so the body stays over its feet.
        constexpr float kFullLooseImpulse=8.0f,kMinLoose=0.35f,kFirstRing=0.6f,kSecondRing=0.3f,kRootLoose=0.5f;
        constexpr std::uint32_t kBipedLayer=8; // active ragdoll limbs
        constexpr std::size_t kQueue=32,kMaxLimbs=active_ragdoll::kMaxRagdollBones,kMaxNodes=512;
        // Detailed shot lines: at most this many per second, in bursts of kDetailBurst.
        constexpr float kDetailPerSecond=4.0f,kDetailBurst=8.0f,kReportSeconds=5.0f;

        std::atomic<bool> enabled{};
        std::mutex queueLock;
        std::array<Runtime::Shot,kQueue> queue{};std::size_t queued{};
        std::atomic<std::uint64_t> received{},overflow{},failures{},noDirection{};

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
        // hknp packs a motion's inverse inertia and mass as the high halves of floats.
        float unpackHalf(std::int16_t packed) {
            const auto bits=static_cast<std::uint32_t>(static_cast<std::uint16_t>(packed))<<16;
            float value{};std::memcpy(&value,&bits,sizeof(value));return value;
        }
        // Closest point to p on the segment a-b.
        Vec closestOnSegment(const Vec& p,const Vec& a,const Vec& b) {
            const auto ab=sub(b,a);const float span=dot(ab,ab);
            const float t=span>1.0e-8f?std::clamp(dot(sub(p,a),ab)/span,0.0f,1.0f):0.0f;
            return add(a,mul(ab,t));
        }

        // One ragdoll body in the actor's 3D: identity from its node, the
        // ragdoll bone of the same name (-1: none), and its live state.
        struct Limb {
            ni::BodyIdentity identity{};
            std::int32_t bone{-1};
            const char* name{};
            Vec origin{},com{};
            float mass{};
            bool live{};
        };
        // The dynamic Biped bodies of the actor's 3D (its active ragdoll).
        std::size_t collect(Services& api,RE::NiAVObject* root,const active_ragdoll::RagdollSkeleton* skeleton,std::array<Limb,kMaxLimbs>& out) {
            std::array<RE::NiAVObject*,kMaxNodes> nodes{};nodes[0]=root;
            std::size_t cursor=0,pending=1,count=0;
            while(cursor<pending&&count<out.size()) {
                auto* node=nodes[cursor++];
                if(auto* collision=node->collisionObject.get()) {
                    havok::BodySample sample{};
                    const auto id=api.havok.resolve(collision);
                    // hknp body flags: 2 dynamic, 4 keyframed.
                    if(id!=havok::kInvalidBody&&api.read(id,sample)&&(sample.flags&6)==2&&(sample.filter&0x7F)==kBipedLayer) {
                        auto& limb=out[count++];limb={};limb.identity=sample.identity;limb.name=node->name.c_str();
                        for(std::uint32_t b=0;skeleton&&limb.name&&b<skeleton->count;++b)
                            if(_stricmp(skeleton->names[b],limb.name)==0){limb.bone=static_cast<std::int32_t>(b);break;}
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
        // The struck bone gives way fully, its neighbours by ring through the
        // skeleton tree; returns the struck bone's strength.
        float loosenAround(const active_ragdoll::RagdollSkeleton& skeleton,std::uint32_t struck,float strength) {
            std::array<std::uint8_t,active_ragdoll::kMaxRagdollBones> ring{};ring.fill(0xFF);ring[struck]=0;
            for(std::uint8_t r=0;r<2;++r)for(std::uint32_t b=0;b<skeleton.count;++b) {
                if(ring[b]!=r)continue;
                const auto parent=skeleton.parents[b];
                const auto next=static_cast<std::uint8_t>(r+1);
                if(parent>=0&&ring[parent]==0xFF)ring[parent]=next;
                for(std::uint32_t c=0;c<skeleton.count;++c)if(skeleton.parents[c]==static_cast<std::int16_t>(b)&&ring[c]==0xFF)ring[c]=next;
            }
            constexpr float kShares[]{1.0f,kFirstRing,kSecondRing};
            for(std::uint32_t b=0;b<skeleton.count;++b) {
                if(ring[b]>2)continue;
                float value=strength*kShares[ring[b]];
                if(skeleton.parents[b]<0)value=(std::min)(value,kRootLoose);
                active_ragdoll::loosen(skeleton.owner,skeleton.count,b,value);
            }
            return skeleton.parents[struck]<0?(std::min)(strength,kRootLoose):strength;
        }
    }

    void enable(bool value) noexcept {
        if(enabled.exchange(value,std::memory_order_acq_rel)!=value)
            try{spdlog::info("Ragdoll shot impacts {}",value?"on":"off");}catch(...){}
    }
    void onHit(RE::Actor* target,float damage,const RE::HitData& data) noexcept {
        // Shots only: a hit with ammunition on an actor whose ragdoll Redux drives.
        if(!enabled.load(std::memory_order_acquire)||!target||!data.ammo||!active_ragdoll::owns(target))return;
        try {
            Runtime::Shot shot{target,target->GetFormID(),data.ammo->GetFormID(),reinterpret_cast<std::uintptr_t>(data.impactData.colObj.get())};
            const auto& impact=data.impactData;
            shot.point={impact.location.x,impact.location.y,impact.location.z};
            shot.damage=std::isfinite(damage)?(std::max)(damage,0.0f):0.0f;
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
        std::scoped_lock lock(queueLock);
        _counts.dropped+=queued;queued=0;
    }
    void Runtime::update(Services& api,const ni::Frame& frame) {
        const float delta=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0.0f;
        _detailBudget=(std::min)(kDetailBurst,_detailBudget+delta*kDetailPerSecond);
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
        if((_report-=delta)>0)return;
        _report=kReportSeconds;
        const auto in=received.exchange(0,std::memory_order_relaxed),full=overflow.exchange(0,std::memory_order_relaxed);
        const auto failed=failures.exchange(0,std::memory_order_relaxed),undirected=noDirection.exchange(0,std::memory_order_relaxed);
        const auto& c=_counts;
        if(in||full||failed||undirected||c.dropped)
            spdlog::info("Ragdoll shots: received={} applied={} missed={} notOwned={} noLimbs={} unmappedBone={} guardFailed={} impulseFailed={} dropped={} noDirection={} queueOverflow={} failures={}",
                in,c.applied,c.missed,c.notOwned,c.noLimbs,c.unmapped,c.guardFailed,c.impulseFailed,c.dropped,undirected,full,failed);
        _counts={};
    }
    void Runtime::process(Services& api,const Shot* const* shots,std::size_t count) {
        const auto* first=shots[0];
        // Update ran first in this callback and keeps only live actors with
        // the same 3D, so an owned pointer is a live actor here.
        if(!active_ragdoll::owns(first->actor)){_counts.notOwned+=count;return;}
        auto* actor=static_cast<RE::Actor*>(const_cast<void*>(first->actor));
        auto* root=actor->GetFormID()==first->form?actor->Get3D():nullptr;
        if(!root){_counts.notOwned+=count;return;}
        active_ragdoll::RagdollSkeleton skeleton{};
        const bool mapped=active_ragdoll::ragdollSkeleton(first->actor,skeleton);
        std::array<Limb,kMaxLimbs> limbs{};
        const auto limbCount=collect(api,root,mapped?&skeleton:nullptr,limbs);
        std::size_t named=0;for(std::size_t i=0;i<limbCount;++i)named+=limbs[i].bone>=0;
        if(!limbCount){_counts.noLimbs+=count;return;}
        if(mapped&&!named&&!_mappingReported) {
            _mappingReported=true;
            spdlog::warn("Ragdoll shots: no ragdoll bone name matches a limb node (actor={:08X} bones={} first={} limbs={} first={}); shots push without loosening",
                first->form,skeleton.count,skeleton.names[0]?skeleton.names[0]:"",limbCount,limbs[0].name?limbs[0].name:"");
        }
        // Logged after the world lock is released.
        struct Detail {const Shot* shot{};const Limb* limb{};bool engineBody{};float impulse{},distance{},loosened{};};
        std::array<Detail,kQueue> details{};std::size_t detailCount=0;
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
                const float inverse=unpackHalf(snapshot.motion.packedInverseInertia[3]);
                limb.mass=std::isfinite(inverse)&&inverse>0.0f?1.0f/inverse:0.0f;
                limb.live=limb.mass>0.0f&&std::isfinite(limb.mass)&&std::isfinite(length(limb.origin))&&std::isfinite(length(limb.com));
            }
            const float toHavok=api.havok.gameToHavok();
            const physics::Api physicsApi{api.havok.module(),api.havok.world()};
            const auto segmentEnd=[](const Limb& limb){return add(limb.origin,mul(sub(limb.com,limb.origin),2.0f));};
            for(std::size_t s=0;s<count;++s) {
                const auto& shot=*shots[s];
                const auto hit=mul(shot.point,toHavok);
                std::size_t best=limbCount;Vec closest{};float distance=kStrikeReach;bool engineBody=false;
                for(std::size_t i=0;shot.collision&&i<limbCount;++i)if(limbs[i].live&&limbs[i].identity.collisionObject==shot.collision) {
                    best=i;engineBody=true;closest=closestOnSegment(hit,limbs[i].origin,segmentEnd(limbs[i]));distance=length(sub(hit,closest));break;
                }
                for(std::size_t i=0;!engineBody&&i<limbCount;++i) {
                    if(!limbs[i].live)continue;
                    const auto point=closestOnSegment(hit,limbs[i].origin,segmentEnd(limbs[i]));
                    const float d=length(sub(hit,point));
                    if(d<distance){distance=d;best=i;closest=point;}
                }
                if(best==limbCount){++_counts.missed;continue;}
                const auto& limb=limbs[best];
                const float magnitude=std::clamp(kImpulsePerDamage*shot.damage,kMinImpulse,kMaxImpulse);
                auto impulse=mul(shot.direction,magnitude);
                if(impulse.z<0.0f)impulse.z*=kDownwardShare;
                auto lever=sub(hit,closest);
                if(const float l=length(lever);l>kMaxLever)lever=mul(lever,kMaxLever/l);
                const auto at=add(closest,lever);
                if(!physicsApi.applyImpulseAt(guard,physics::BodyId{limb.identity.body},{impulse.x,impulse.y,impulse.z,0.0f},{at.x,at.y,at.z,0.0f})) {
                    ++_counts.impulseFailed;continue;
                }
                ++_counts.applied;
                float loosened=0.0f;
                if(mapped&&limb.bone>=0)loosened=loosenAround(skeleton,static_cast<std::uint32_t>(limb.bone),std::clamp(magnitude/kFullLooseImpulse,kMinLoose,1.0f));
                else ++_counts.unmapped;
                if(_detailBudget>=1.0f&&detailCount<details.size()){_detailBudget-=1.0f;details[detailCount++]={&shot,&limb,engineBody,magnitude,distance,loosened};}
            }
        }
        for(std::size_t i=0;i<detailCount;++i) {
            const auto& d=details[i];
            spdlog::info("Ragdoll shot: actor={:08X} limb={} bone={} by={} mass={:.1f}kg impulse={:.1f} deltaV={:.2f}m/s offAxis={:.3f} damage={:.1f} ammo={:08X} loosened={:.2f} limbs={} named={}",
                d.shot->form,d.limb->name?d.limb->name:"",d.limb->bone,d.engineBody?"engine":"nearest",d.limb->mass,d.impulse,d.impulse/d.limb->mass,d.distance,
                d.shot->damage,d.shot->ammo,d.loosened,limbCount,named);
        }
    }
}
