#include "PhysicalMelee.h"
#include "BladePolicy.h"
#include "NativeMeleeBridge.h"
#include "MeleeHitVisualization.h"
#include <RE/NetImmerse/NiNode.h>
#include <RE/NetImmerse/NiCollisionObject.h>
#include <chrono>
#include <spdlog/spdlog.h>

namespace redux {
    namespace {
        std::uint64_t now(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
        // Re-resolve an identity from the live scene tree; never dereference a
        // queued pointer. Bounded like NPC limb discovery, including child count.
        RE::NiAVObject* findNode(RE::NiAVObject* root,std::uintptr_t identity) {
            if(!root)return nullptr;
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t count=1;
            for(std::size_t cursor=0;cursor<count;++cursor) {
                auto* node=nodes[cursor];if(reinterpret_cast<std::uintptr_t>(node)==identity)return node;
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<(std::min)(std::size_t(children.size()),nodes.size())&&count<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get())nodes[count++]=child;
                }
            }
            return nullptr;
        }
    }
    void PhysicalMelee::retire() {
        _armed=_previousValid=false;_world=0;_generation=0;_source=ni::kInvalidBody;
        _contactCount=_pendingCount=0;_episodes.clear();
        _hitMarkers={};_nextHitMarker=0;
    }
    bool PhysicalMelee::resolveBlade(Services& api,const ni::WeaponFrame& frame) {
        const auto family=blade::family(frame.form);if(family==blade::Family::None)return false;
        if(_generation!=frame.generation) {
            _source=ni::kInvalidBody;std::array<ni::WeaponSource,ni::kMaxWeaponSources> sources{};std::uint32_t count{};
            if(api.native->copyWeaponSources(api.owner,_slot,sources.data(),static_cast<std::uint32_t>(sources.size()),&count)!=Status::Ok)return false;
            count=(std::min)(count,static_cast<std::uint32_t>(sources.size()));
            constexpr rock::api::Point3 direction{0,1,0};
            for(std::uint32_t i=0;i<count;++i) {
                const auto* profile=blade::sourceProfile(family,sources[i].name);if(!profile)continue;
                ni::SourceGeometry geometry{};
                if(api.native->getSourceGeometry(api.owner,_slot,sources[i].body,&direction,&geometry)!=Status::Ok||!geometry.valid||
                    geometry.generation!=frame.generation||!geometry.boundsLocal.valid||
                    !blade::matchesSourceBounds(*profile,fromApi(geometry.boundsLocal.min),fromApi(geometry.boundsLocal.max)))continue;
                if(_source!=ni::kInvalidBody){_source=ni::kInvalidBody;break;}
                _source=sources[i].body;_minimum=fromApi(geometry.boundsLocal.min);_maximum=fromApi(geometry.boundsLocal.max);
            }
            _generation=frame.generation;
            spdlog::info("PHYSICAL_MELEE source: slot={} weapon={:08X} generation={} blade={} supported={}",_slot,frame.form,_generation,_source,_source!=ni::kInvalidBody);
        }
        if(_source==ni::kInvalidBody)return false;
        ni::SourceGeometry geometry{};
        if(api.native->getSourceGeometry(api.owner,_slot,_source,nullptr,&geometry)!=Status::Ok||!geometry.valid||geometry.generation!=frame.generation)return false;
        _sourceInWeapon=fromApi(geometry.sourceInWeapon);return physics_math::isFiniteTransform(_sourceInWeapon);
    }
    void PhysicalMelee::contact(Services& api,const ni::Contact& event) {
        if(!_armed||!_previousValid||event.weaponSlot!=_slot||event.frame.world!=_world||event.weapon!=_weapon||
            (event.targetLayer!=33&&event.targetLayer!=ni::kPassiveObstacleLayer)||!event.normalValid)return;
        havok::BodySample body{},weapon{};
        if(!api.read(event.target,body)||!api.read(event.weapon,weapon))return;
        const auto point=fromApi(event.pointWorld);
        const auto physical=blade::weaponFromBody(weapon.world,_center,_scale);
        if(!physics_math::isFinitePoint(point)||!physics_math::isFiniteTransform(physical))return;
        const auto pointWeapon=math::worldPointToLocal(physical,point);
        const auto local=math::worldPointToLocal(_sourceInWeapon,pointWeapon);
        // The manifold already proves collision. This small boundary allowance
        // classifies the contacted blade versus its guard/handle, never proximity.
        constexpr float boundary=blade::kTipContactRadiusGame;
        if(local.x<_minimum.x-boundary||local.x>_maximum.x+boundary||local.y<_minimum.y-boundary||
            local.y>_maximum.y+boundary||local.z<_minimum.z-boundary||local.z>_maximum.z+boundary) {
            _outside.fetch_add(1,std::memory_order_relaxed);return;
        }
        const auto previous=math::localPointToWorld(_previousRequest,pointWeapon);
        const auto requested=math::localPointToWorld(_request,pointWeapon);
        const RE::NiPoint3 velocity{(requested.x-previous.x-_hmdDelta.x)/_delta,
            (requested.y-previous.y-_hmdDelta.y)/_delta,(requested.z-previous.z-_hmdDelta.z)/_delta};
        if(!physics_math::isFinitePoint(velocity))return;
        const float speed=std::sqrt(blade::dot(velocity,velocity))/_gamePerMeter;
        auto normal=fromApi(event.normalWorld);
        if(blade::dot(normal,velocity)>0)normal={-normal.x,-normal.y,-normal.z};
        Contact sample{body.identity,event.frame.world,_generation,event.frame.sample.frameIndex,now(),point,normal,velocity,speed};
        if(_queueBusy.test_and_set(std::memory_order_acquire)){_dropped.fetch_add(1,std::memory_order_relaxed);return;}
        if(_contactCount<_contacts.size())_contacts[_contactCount++]=sample;else _dropped.fetch_add(1,std::memory_order_relaxed);
        _queueBusy.clear(std::memory_order_release);
    }
    void PhysicalMelee::update(Services& api,const ni::WeaponFrame& frame,const NpcCollision& npcs) {
        if(!api.settings.physicalMelee||!api.settings.collision||!frame.frame.worldReady||frame.frame.menuBlocked||
            !frame.frame.hmdValid||frame.frame.world!=_world||frame.generation!=_generation) {
            retire();_world=frame.frame.world;
        }
        if(!api.settings.physicalMelee||!api.settings.collision||!frame.frame.worldReady||frame.frame.menuBlocked||!frame.frame.hmdValid)return;
        // WeaponUpdate drains native callbacks; no producer can touch this batch.
        const auto currentTime=now();const auto count=_contactCount;_contactCount=0;
        for(std::size_t i=0;i<count;++i) {
            const auto& contact=_contacts[i];
            if(contact.world!=_world||contact.generation!=frame.generation||currentTime<contact.time||currentTime-contact.time>physical_melee::kMaximumContactAgeMs)continue;
            havok::BodySample live{};if(!api.read(contact.body.body,live)||live.identity!=contact.body)continue;
            RE::ActorHandle handle{};ni::BodyIdentity source=contact.body;
            if((live.filter&0x7f)==ni::kPassiveObstacleLayer) {
                if(!npcs.resolveSupplement(api,contact.body.body,handle,source))continue;
            } else {
                auto* ref=api.havok.reference(live);
                if(!ref||ref->GetFormType()!=RE::ENUM_FORM_ID::kACHR)continue;
                handle=static_cast<RE::Actor*>(ref);
            }
            auto actor=handle.get();auto* root=actor?actor->Get3D():nullptr;
            if(!actor||actor.get()==RE::PlayerCharacter::GetSingleton()||actor->IsDead(false)||actor->IsDeleted()||actor->IsDisabled()||!root)continue;
            auto* node=findNode(root,source.ownerNode);
            if(!node||reinterpret_cast<std::uintptr_t>(node->collisionObject.get())!=source.collisionObject||!physics_math::isFiniteTransform(node->world))continue;
            // A blocked weapon clash must not consume the actor's flesh-hit
            // latch: the blade can subsequently slide onto an actual limb.
            if(native_melee::isWeaponContact(actor.get(),node)){_weaponClashes.fetch_add(1,std::memory_order_relaxed);continue;}
            const bool qualified=physical_melee::accepts({true,true,true,true,contact.speed,currentTime-contact.time});
            if(!qualified)_stationary.fetch_add(1,std::memory_order_relaxed);
            if(!_episodes.visit(actor->GetFormID(),frame.frame.sample.frameIndex,qualified))continue;
            if(_pendingCount==_pending.size()){_dropped.fetch_add(1,std::memory_order_relaxed);continue;}
            auto& pending=_pending[_pendingCount++];pending={handle,reinterpret_cast<std::uintptr_t>(root),source.ownerNode,source.collisionObject,
                contact.time,frame.generation,frame.form,math::worldPointToLocal(node->world,contact.point),
                math::worldVectorToLocal(node->world,contact.normal),contact.velocity};
        }
        _armed=resolveBlade(api,frame);_weapon=frame.body;_center=fromApi(frame.centerWeaponLocal);_scale=frame.requestedWeapon.scale;
        _delta=frame.frame.deltaSeconds;_gamePerMeter=frame.frame.havokToGame;
        const auto requested=fromApi(frame.requestedWeapon);
        const auto hmd=fromApi(frame.frame.hmdPosition);
        const bool history=_previousValid;
        _previousRequest=_request;_request=requested;
        _hmdDelta=blade::difference(hmd,_hmd);_hmd=hmd;
        const bool sampleValid=_armed&&std::isfinite(_delta)&&_delta>0.000001f&&_delta<=0.1f&&
            std::isfinite(_gamePerMeter)&&_gamePerMeter>0&&physics_math::isFiniteTransform(requested);
        // Tracked blade motion qualifies intent even when the solver has stopped
        // the physical blade. It NEVER creates a hit without that blade's real
        // manifold. Remove HMD translation so locomotion alone is not a swing.
        _previousValid=sampleValid;
        _armed=sampleValid&&history&&physics_math::translationDeltaGameUnits(_previousRequest,_request)<=frame.recoveryDistanceGame;
    }
    void PhysicalMelee::drawHits(Services& api,const rock::api::core::Snapshot& frame,std::uint64_t currentTime) {
        if(!api.settings.master)_hitMarkers={};
        const auto& generation=frame.sample;
        for(auto& marker:_hitMarkers) {
            if(!marker.submittedAt)continue;
            if(currentTime<marker.submittedAt||currentTime-marker.submittedAt>=melee_visualization::kLifetimeMs||
                marker.worldGeneration!=generation.worldGeneration||marker.skeletonGeneration!=generation.skeletonGeneration||
                marker.providerGeneration!=generation.providerGeneration) {marker={};continue;}
            const auto& contact=marker.contact;
            auto actor=contact.actor.get();auto* root=actor?actor->Get3D():nullptr;
            // Death alone does not retire a marker; detachment, root replacement
            // or lost actor identity does. Never dereference a saved node address.
            if(!actor||actor->IsDeleted()||actor->IsDisabled()||reinterpret_cast<std::uintptr_t>(root)!=contact.root) {marker={};continue;}
            auto* node=findNode(root,contact.node);
            melee_visualization::Lines geometry{};
            if(!node||reinterpret_cast<std::uintptr_t>(node->collisionObject.get())!=contact.collision||
                !melee_visualization::build(node->world,contact.localPoint,contact.localNormal,geometry)) {marker={};continue;}
            api.draw.lines.insert(api.draw.lines.end(),geometry.begin(),geometry.end());
        }
    }
    void PhysicalMelee::dispatch(Services& api,const rock::api::core::Snapshot& frame) {
        const auto currentTime=now();
        const bool gameReady=frame.providerReady&&frame.frikSkeletonReady&&!frame.menuBlocking&&!frame.configBlocking;
        if(!gameReady||!api.settings.physicalMelee||!api.settings.collision) {
            _pendingCount=0;_hitMarkers={};drawHits(api,frame,currentTime);return;
        }
        for(std::size_t i=0;i<_pendingCount;++i) {
            const auto& pending=_pending[i];
            if(currentTime<pending.time||currentTime-pending.time>physical_melee::kMaximumContactAgeMs||pending.generation!=_generation)continue;
            auto actor=pending.actor.get();auto* root=actor?actor->Get3D():nullptr;
            if(!actor||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||reinterpret_cast<std::uintptr_t>(root)!=pending.root)continue;
            auto* node=findNode(root,pending.node);
            if(!node||reinterpret_cast<std::uintptr_t>(node->collisionObject.get())!=pending.collision||!physics_math::isFiniteTransform(node->world))continue;
            // Native damage can dismember/detach this node before returning.
            // Keep it alive only for this synchronous dispatch and its log.
            const RE::NiPointer<RE::NiAVObject> nodeOwner{node};
            native_melee::Strike strike{actor.get(),node,math::localPointToWorld(node->world,pending.localPoint),
                math::localVectorToWorld(node->world,pending.localNormal),pending.velocity,pending.weapon,_slot};
            RE::NiPoint3 normal{};
            if(!blade::normalized(strike.normal,normal))continue;
            strike.normal=normal;
            const bool submitted=native_melee::apply(strike);
            if(submitted&&api.settings.master) {
                _hitMarkers[_nextHitMarker]={pending,currentTime,frame.sample.worldGeneration,frame.sample.skeletonGeneration,frame.sample.providerGeneration};
                _nextHitMarker=(_nextHitMarker+1)%_hitMarkers.size();
            }
            spdlog::info("PHYSICAL_MELEE contact strike: slot={} submitted={} weapon={:08X} target={:08X} bone={} position=({:.2f},{:.2f},{:.2f})",
                _slot,submitted,pending.weapon,actor->GetFormID(),node->name.c_str(),strike.point.x,strike.point.y,strike.point.z);
        }
        _pendingCount=0;
        drawHits(api,frame,currentTime);
        if(currentTime-_lastReport>=1000) {
            _lastReport=currentTime;
            const auto dropped=_dropped.exchange(0),stationary=_stationary.exchange(0),outside=_outside.exchange(0);
            const auto clashes=_weaponClashes.exchange(0);
            if(dropped||stationary||outside||clashes)spdlog::info("PHYSICAL_MELEE contacts: slot={} slow={} nonBlade={} weaponClash={} overflow={}",_slot,stationary,outside,clashes,dropped);
        }
    }
}
