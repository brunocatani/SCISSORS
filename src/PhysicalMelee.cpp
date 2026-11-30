#include "PhysicalMelee.h"
#include "BladeMeasure.h"
#include "BladePolicy.h"
#include "Blood.h"
#include "Decals.h"
#include "NativeMeleeBridge.h"
#include "MeleeHitVisualization.h"
#include "BladeVisualization.h"
#include "WeaponBlood.h"
#include <ROCK/Hands.h>
#include <RE/NetImmerse/NiNode.h>
#include <RE/NetImmerse/NiCollisionObject.h>
#include <chrono>
#include <limits>
#include <spdlog/spdlog.h>

namespace scissors {
    namespace {
        // SCISSORS' NPC shapes (33, and passive obstacles for its supplements)
        // and ragdoll limbs (8: active ragdolls and native knockdowns, which
        // ROCK reports only while ActiveRagdoll asks for them).
        // 32: a corpse's limbs. A dead actor takes strikes like a live one, for his wounds and severing.
        bool strikable(std::uint32_t layer){return layer==33||layer==8||layer==32||layer==ni::kPassiveObstacleLayer;}
        std::uint64_t now(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
        // A swing stays open this long after its last contact (a blade bouncing
        // off and back within one stroke) and at most this long in all.
        constexpr std::uint64_t kSwingGapMs=200,kSwingMaxMs=700,kDrawnSwingMaxMs=1500;
        // Strike log labels by native_melee::Phase.
        constexpr std::array<const char*,5> kPhases{"contact","deep insertion","skewer insertion","entry insertion","draw cut"};
        // Swing identities, shared by every striker (they all update on ROCK's
        // update thread; atomic for the hit thread's reads through Blood).
        std::atomic<std::uint32_t> nextSwing{1};
        // A tracked hand that jumps further than this in one physics frame was
        // repositioned (teleport, recentring), not swung.
        constexpr float kHandRecoveryDistanceGame=30.0f;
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
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[count++]=child;
                }
            }
            return nullptr;
        }
    }
    void PhysicalMelee::retire() {
        _armed=_previousValid=false;_world=0;_generation=0;_source=ni::kInvalidBody;_surface=Surface::None;_form=0;_family=blade::Family::None;
        _contactCount=_pendingCount=0;_episodes.clear();_approaches.clear();closeSwing(false);_draw={};
        _historyCount=_historyNext=0;_windowSeconds=0;
        _hitMarkers={};_nextHitMarker=0;
        _touches={};_nextTouch=0;_tipAlong=0;
    }
    PhysicalMelee::Surface PhysicalMelee::resolveSurface(Services& api,const ni::WeaponFrame& frame) {
        if(!frame.form)return Surface::None;
        if(_generation!=frame.generation||_form!=frame.form) {
            _generation=frame.generation;_form=frame.form;_source=ni::kInvalidBody;
            const auto owner=native_melee::classifyEquipped(frame.form,_index);
            _surface=owner==native_melee::Owner::Native?Surface::None:owner==native_melee::Owner::Bash?Surface::Bash:Surface::Body;
            const auto family=owner==native_melee::Owner::Blade?blade::family(frame.form):blade::Family::None;
            _family=family;_pointed=true;_severs=true;_weight=native_melee::equippedWeight(frame.form,_index);_bladeInSource={};_bladeInSource.rotate.MakeIdentity();_bladeInSource.scale=1.0f;
            if(family!=blade::Family::None) {
                std::array<ni::WeaponSource,ni::kMaxWeaponSources> sources{};std::uint32_t count{};
                if(api.native->copyWeaponSources(api.owner,_index,sources.data(),static_cast<std::uint32_t>(sources.size()),&count)!=Status::Ok)count=0;
                count=(std::min)(count,static_cast<std::uint32_t>(sources.size()));
                constexpr rock::api::Point3 direction{0,1,0};
                for(std::uint32_t i=0;i<count;++i) {
                    const auto* profile=blade::sourceProfile(family,sources[i].name);if(!profile)continue;
                    ni::SourceGeometry geometry{};
                    if(api.native->getSourceGeometry(api.owner,_index,sources[i].body,&direction,&geometry)!=Status::Ok||!geometry.valid||
                        geometry.generation!=frame.generation||!geometry.boundsLocal.valid||
                        !blade::matchesSourceBounds(*profile,fromApi(geometry.boundsLocal.min),fromApi(geometry.boundsLocal.max)))continue;
                    if(_source!=ni::kInvalidBody){_source=ni::kInvalidBody;break;}
                    _source=sources[i].body;_minimum=fromApi(geometry.boundsLocal.min);_maximum=fromApi(geometry.boundsLocal.max);
                }
            }
            if(owner==native_melee::Owner::Blade&&_source==ni::kInvalidBody) {
                // No profile, or a blade mesh no profile matches (a mod's
                // replacement blade): the blade measured from its sources,
                // which slashes whatever its end and pierces only with a point.
                blade::Measured measured{};
                if(blade::measure(api,_index,frame,measured)) {
                    _source=measured.source;_family=family!=blade::Family::None?family:measured.family;_pointed=measured.pointed;
                    _severs=measured.length>=blade::kSeveringLength;
                    _bladeInSource=measured.bladeInSource;_minimum=measured.minimum;_maximum=measured.maximum;
                }
            }
            // A weapon none of whose sources is a blade (a club, a hammer)
            // strikes with its whole body.
            if(_source!=ni::kInvalidBody)_surface=Surface::Blade;
            spdlog::info("PHYSICAL_MELEE source: slot={} weapon={:08X} generation={} surface={} blade={} pointed={} severs={} weight={:.1f} crushes={}",_index,frame.form,_generation,
                _surface==Surface::Blade?"blade":_surface==Surface::Body?"body":_surface==Surface::Bash?"bash":"native",_source,_pointed,
                _surface==Surface::Blade&&_severs&&blade::sliceRule(_family).speedMeters>0.0f,_weight,
                _surface==Surface::Body&&_weight>=physical_melee::kCrushingWeight);
        }
        if(_surface!=Surface::Blade)return _surface;
        ni::SourceGeometry geometry{};
        if(api.native->getSourceGeometry(api.owner,_index,_source,nullptr,&geometry)!=Status::Ok||!geometry.valid||geometry.generation!=frame.generation)return Surface::None;
        _sourceInWeapon=math::composeTransforms(fromApi(geometry.sourceInWeapon),_bladeInSource);
        return physics_math::isFiniteTransform(_sourceInWeapon)?Surface::Blade:Surface::None;
    }
    void PhysicalMelee::track(bool valid,const RE::NiTransform& requested,const RE::NiPoint3& hmd,float delta,float gamePerMeter,float recoveryDistance) {
        _delta=delta;_gamePerMeter=gamePerMeter;
        const bool history=_previousValid;
        _previousRequest=_request;_request=requested;
        _hmdDelta=blade::difference(hmd,_hmd);_hmd=hmd;
        const bool sampleValid=valid&&std::isfinite(_delta)&&_delta>0.000001f&&_delta<=0.1f&&
            std::isfinite(_gamePerMeter)&&_gamePerMeter>0&&physics_math::isFiniteTransform(requested)&&physics_math::isFinitePoint(hmd);
        // Tracked motion qualifies intent even when the solver has stopped the
        // physical striker. It NEVER creates a hit without that striker's real
        // manifold. HMD translation is removed so locomotion alone is not a swing.
        _previousValid=sampleValid;
        _armed=sampleValid&&history&&physics_math::translationDeltaGameUnits(_previousRequest,_request)<=recoveryDistance;
        // The tracked window: where the controller held the striker
        // kStrikerSpeedFrames frames ago, and the HMD's travel (locomotion)
        // and the time since. record() reads any striking point's own
        // motion from it.
        if(!_armed){_historyCount=_historyNext=0;_windowSeconds=0;return;}
        _history[_historyNext]={_previousRequest,_hmdDelta,_delta};
        _historyNext=(_historyNext+1)%_history.size();_historyCount=(std::min)(_historyCount+1,_history.size());
        _windowSeconds=0;
        if(_historyCount<_history.size())return;
        // A full ring's next slot is its oldest.
        _windowRequest=_history[_historyNext].request;_windowHmd={};
        float seconds{};
        for(const auto& frame:_history) {
            _windowHmd={_windowHmd.x+frame.hmdDelta.x,_windowHmd.y+frame.hmdDelta.y,_windowHmd.z+frame.hmdDelta.z};seconds+=frame.seconds;
        }
        _windowSeconds=std::isfinite(seconds)&&physics_math::isFinitePoint(_windowHmd)?seconds:0.0f;
    }
    void PhysicalMelee::emit(std::uint64_t frameIndex,const Contact& contact,telemetry::Outcome outcome,std::uint32_t actor,const char* bone) const {
        if(!telemetry::active())return;
        telemetry::Payload p{};
        p.event=telemetry::Event::Contact;p.striker=_striker==Striker::Weapon?telemetry::Striker::Weapon:telemetry::Striker::Hand;
        p.index=static_cast<std::uint8_t>(_index);p.outcome=outcome;p.surface=contact.surface;
        p.weaponForm=_striker==Striker::Weapon?_form:0u;p.actorForm=actor;p.targetBody=contact.body.body;p.targetLayer=contact.layer;
        const float perMeter=_gamePerMeter>0?_gamePerMeter:1;
        for(int i=0;i<3;++i){p.point[i]=(&contact.point.x)[i];p.normal[i]=(&contact.normal.x)[i];p.velocity[i]=(&contact.velocity.x)[i]/perMeter;}
        p.speed=contact.speed;
        if(bone)std::snprintf(p.label,sizeof(p.label),"%s",bone);
        telemetry::write(frameIndex,p);
    }
    void PhysicalMelee::record(const havok::BodySample& target,const havok::BodySample& striker,std::uintptr_t world,std::uint64_t frame,
        const RE::NiPoint3& point,RE::NiPoint3 normal,const RE::NiPoint3& pointInRequest,std::uint32_t layer,telemetry::Surface surface,
        bool separationValid,float separation,bool rejected,telemetry::Outcome reason,const RE::NiTransform* bladeWorld,const RE::NiPoint3* bladePoint,
        float substepSeconds) {
        // B&S's impact velocity: the striker's material at the point against
        // the struck body's there, as both moved into this step. Without both
        // motions there is no measured stroke: fail closed.
        if(!striker.motionValid||!target.motionValid||!(_gamePerMeter>0))return;
        const auto a=striker.pointVelocity(point),b=target.pointVelocity(point);
        RE::NiPoint3 velocity{a.x-b.x,a.y-b.y,a.z-b.z};
        if(!physics_math::isFinitePoint(velocity))return;
        // ROCK orients the normal from the target toward the striker; its sign
        // is what separates a stroke into the body from a withdrawal.
        RE::NiPoint3 unit{};
        const bool hasNormal=blade::normalized(normal,unit);
        float closing=hasNormal?-blade::dot(velocity,unit)/_gamePerMeter:std::numeric_limits<float>::quiet_NaN();
        const auto time=now();
        const bool speculative=separationValid&&std::isfinite(separation)&&separation>physical_melee::kTouchSlopGame;
        if(_queueBusy.test_and_set(std::memory_order_acquire)){_dropped.fetch_add(1,std::memory_order_relaxed);return;}
        if(speculative) {
            // Not touching yet: only the approach, for the touch that follows.
            if(!rejected&&hasNormal)_approaches.note(target.identity.body,time,closing,velocity);
            _queueBusy.clear(std::memory_order_release);return;
        }
        // The solver slows a striker as the shapes meet: the touch keeps its
        // approach's impact when that closed faster.
        if(!rejected&&hasNormal) {
            float faster{};RE::NiPoint3 impact{};
            if(_approaches.faster(target.identity.body,time,closing,faster,impact)){closing=faster;velocity=impact;}
        }
        _queueBusy.clear(std::memory_order_release);
        const float speed=std::sqrt(blade::dot(velocity,velocity))/_gamePerMeter;
        // How far the controller carries this point of the striker past it,
        // into him: the hand's press.
        const auto requested=math::localPointToWorld(_request,pointInRequest);
        const float lead=hasNormal&&physics_math::isFinitePoint(requested)?-blade::dot(blade::difference(requested,point),unit):0.0f;
        // The controller's own motion of this point over the tracked window,
        // locomotion removed: the swing, whatever his body or the solver did.
        float tracked=0.0f,trackedClosing=std::numeric_limits<float>::quiet_NaN();
        if(_windowSeconds>0.0f&&physics_math::isFinitePoint(requested)) {
            const auto before=math::localPointToWorld(_windowRequest,pointInRequest);
            const RE::NiPoint3 travel{requested.x-before.x-_windowHmd.x,requested.y-before.y-_windowHmd.y,requested.z-before.z-_windowHmd.z};
            const float perSecond=1.0f/(_windowSeconds*_gamePerMeter);
            const float moved=std::sqrt(blade::dot(travel,travel))*perSecond;
            if(std::isfinite(moved)){tracked=moved;if(hasNormal)trackedClosing=-blade::dot(travel,unit)*perSecond;}
        }
        const auto bladeVelocity=bladeWorld?math::worldVectorToLocal(*bladeWorld,velocity):RE::NiPoint3{};
        // A blade with no point never pierces: a thrust with its square end is a cut with that end's edge.
        auto stroke=bladeWorld&&bladePoint?blade::stroke(bladeVelocity,*bladePoint,_maximum.y,substepSeconds):blade::Stroke::Unknown;
        if(stroke==blade::Stroke::Pierce&&!_pointed)stroke=blade::Stroke::Slash;
        // The blade source's X axis lies across its edges (a stab's slit runs
        // along it), its Y axis toward the tip.
        RE::NiPoint3 edge{},axis{};
        if(!bladeWorld||!blade::normalized(math::localVectorToWorld(*bladeWorld,RE::NiPoint3{1.0f,0.0f,0.0f}),edge))edge={};
        if(!bladeWorld||!blade::normalized(math::localVectorToWorld(*bladeWorld,RE::NiPoint3{0.0f,1.0f,0.0f}),axis))axis={};
        Contact sample{};
        sample.body=target.identity;sample.world=world;sample.generation=_generation;sample.frame=frame;sample.time=time;
        sample.point=point;sample.normal=unit;sample.velocity=velocity;sample.speed=speed;sample.closing=closing;
        sample.lead=std::isfinite(lead)?lead:0.0f;sample.axis=axis;sample.surface=surface;sample.layer=layer;sample.stroke=stroke;
        sample.rejected=rejected;sample.reason=reason;sample.tracked=tracked;sample.trackedClosing=trackedClosing;sample.edge=edge;
        if(bladePoint)sample.bladeLocal=*bladePoint;
        if(_striker==Striker::Weapon)sample.weaponPoint=pointInRequest;
        if(bladeWorld&&bladePoint) {
            const float bladeSpeed=std::sqrt(blade::dot(bladeVelocity,bladeVelocity));
            sample.along=bladeSpeed>1.0e-3f?bladeVelocity.y/bladeSpeed:0.0f;sample.tipGap=_maximum.y-bladePoint->y;
        }
        if(_queueBusy.test_and_set(std::memory_order_acquire)){_dropped.fetch_add(1,std::memory_order_relaxed);return;}
        if(_contactCount<_contacts.size())_contacts[_contactCount++]=sample;else _dropped.fetch_add(1,std::memory_order_relaxed);
        _queueBusy.clear(std::memory_order_release);
    }
    void PhysicalMelee::contact(Services& api,const ni::Contact& event) {
        if(_striker!=Striker::Weapon||!_armed||!_previousValid||event.weaponSlot!=_index||event.frame.world!=_world||event.weapon!=_weapon||
            !strikable(event.targetLayer)||!event.normalValid)return;
        havok::BodySample body{},weapon{};
        if(!api.read(event.target,body)||!api.read(event.weapon,weapon))return;
        const auto point=fromApi(event.pointWorld);
        const auto physical=blade::weaponFromBody(weapon.world,_center,_scale);
        if(!physics_math::isFinitePoint(point)||!physics_math::isFiniteTransform(physical))return;
        const auto pointWeapon=math::worldPointToLocal(physical,point);
        RE::NiPoint3 local{};
        if(_surface==Surface::Blade) {
            local=math::worldPointToLocal(_sourceInWeapon,pointWeapon);
            // The manifold already proves collision. This small boundary allowance
            // classifies the contacted blade versus its guard/handle, never proximity.
            constexpr float boundary=blade::kTipContactRadiusGame;
            if(local.x<_minimum.x-boundary||local.x>_maximum.x+boundary||local.y<_minimum.y-boundary||
                local.y>_maximum.y+boundary||local.z<_minimum.z-boundary||local.z>_maximum.z+boundary) {
                _outside.fetch_add(1,std::memory_order_relaxed);
                if(telemetry::active()||_showBlade.load(std::memory_order_acquire))record(body,weapon,event.frame.world,event.frame.sample.frameIndex,point,
                    fromApi(event.normalWorld),pointWeapon,event.targetLayer,telemetry::Surface::Blade,event.separationValid!=0,event.separationGame,
                    true,telemetry::Outcome::OffSurface,nullptr,&local);
                return;
            }
        }
        const bool edged=_surface==Surface::Blade;
        const auto bladeWorld=edged?math::composeTransforms(physical,_sourceInWeapon):RE::NiTransform{};
        record(body,weapon,event.frame.world,event.frame.sample.frameIndex,point,fromApi(event.normalWorld),pointWeapon,event.targetLayer,
            edged?telemetry::Surface::Blade:telemetry::Surface::Body,event.separationValid!=0,event.separationGame,false,{},
            edged?&bladeWorld:nullptr,edged?&local:nullptr,event.frame.substepSeconds>0.0f?event.frame.substepSeconds:_delta);
    }
    void PhysicalMelee::contact(Services& api,const ni::HandContact& event) {
        if(_striker!=Striker::Hand||!_armed||!_previousValid||event.hand!=_index||event.frame.world!=_world||
            !strikable(event.targetLayer)||!event.normalValid)return;
        // Palm and fingers strike; the forearm only blocks.
        const bool forearm=event.part==ni::HandPart::Forearm;
        if(forearm){_outside.fetch_add(1,std::memory_order_relaxed);if(!telemetry::active())return;}
        havok::BodySample body{},hand{};
        if(!api.read(event.target,body)||!api.read(event.handBody,hand))return;
        const auto point=fromApi(event.pointWorld);
        if(!physics_math::isFinitePoint(point))return;
        const auto surface=forearm?telemetry::Surface::Forearm:event.part==ni::HandPart::Palm?telemetry::Surface::Palm:telemetry::Surface::Finger;
        record(body,hand,event.frame.world,event.frame.sample.frameIndex,point,fromApi(event.normalWorld),math::worldPointToLocal(_request,point),
            event.targetLayer,surface,event.separationValid!=0,event.separationGame,forearm,telemetry::Outcome::Forearm);
    }
    void PhysicalMelee::drain(Services& api,std::uint64_t frameIndex,const NpcCollision& npcs,bool inserted) {
        // Update callbacks drain native callbacks; no producer can touch this batch.
        const auto currentTime=now();const auto count=_contactCount;_contactCount=0;
        using physical_melee::Kind;
        // A blade strikes as its stroke (its flat as a blunt blow), every other melee weapon blunt.
        const auto kindOf=[&](const Contact& contact) {
            if(_striker==Striker::Hand)return Kind::Hand;
            if(_surface==Surface::Bash)return Kind::Bash;
            if(_surface!=Surface::Blade||contact.stroke==blade::Stroke::Flat)return Kind::Blunt;
            return contact.stroke==blade::Stroke::Pierce?Kind::Pierce:Kind::Slash;
        };
        const float perMeter=_gamePerMeter>0?_gamePerMeter:1;
        using Outcome=telemetry::Outcome;
        for(std::size_t i=0;i<count;++i) {
            const auto& contact=_contacts[i];
            if(contact.world!=_world||contact.generation!=_generation||currentTime<contact.time||currentTime-contact.time>physical_melee::kMaximumContactAgeMs) {
                emit(frameIndex,contact,Outcome::Stale,0,nullptr);continue;
            }
            // A blade in a body is held by it: what its edges and flats touch
            // on the way (his other limbs, the shapes round the wound) is no
            // stroke, and carries no swing or draw cut on.
            if(inserted&&!contact.rejected){emit(frameIndex,contact,Outcome::Latched,0,nullptr);continue;}
            if(_showBlade.load(std::memory_order_relaxed)&&std::isfinite(contact.bladeLocal.x)) {
                _touches[_nextTouch]={contact.bladeLocal,contact.time,contact.reason!=Outcome::OffSurface};_nextTouch=(_nextTouch+1)%_touches.size();
            }
            havok::BodySample live{};
            if(!api.read(contact.body.body,live)||live.identity!=contact.body){emit(frameIndex,contact,Outcome::Unresolved,0,nullptr);continue;}
            RE::ActorHandle handle{};ni::BodyIdentity source=contact.body;
            if((live.filter&0x7f)==ni::kPassiveObstacleLayer) {
                if(!npcs.resolveSupplement(api,contact.body.body,handle,source)){emit(frameIndex,contact,Outcome::Unresolved,0,nullptr);continue;}
            } else {
                auto* ref=api.havok.reference(live);
                if(!ref||ref->GetFormType()!=RE::ENUM_FORM_ID::kACHR){emit(frameIndex,contact,Outcome::Unresolved,0,nullptr);continue;}
                handle=static_cast<RE::Actor*>(ref);
            }
            auto actor=handle.get();auto* root=actor?actor->Get3D():nullptr;
            if(!actor||actor.get()==RE::PlayerCharacter::GetSingleton()||actor->IsDeleted()||actor->IsDisabled()||!root) {
                emit(frameIndex,contact,Outcome::Unresolved,actor?actor->GetFormID():0u,nullptr);continue;
            }
            auto* node=findNode(root,source.ownerNode);
            if(!node||reinterpret_cast<std::uintptr_t>(node->collisionObject.get())!=source.collisionObject||!physics_math::isFiniteTransform(node->world)) {
                emit(frameIndex,contact,Outcome::Unresolved,actor->GetFormID(),nullptr);continue;
            }
            const auto* bone=node->name.c_str();
            // A palm or finger on him, struck or not, can take his blood (weapon_blood).
            if(_striker==Striker::Hand&&!contact.rejected)weapon_blood::handTouch(actor->GetFormID(),contact.point,_index);
            if(contact.rejected){emit(frameIndex,contact,contact.reason,actor->GetFormID(),bone);continue;}
            // A blocked weapon clash must not consume the actor's flesh-hit
            // latch: the striker can subsequently slide onto an actual limb.
            if(native_melee::isWeaponContact(actor.get(),node)) {
                _weaponClashes.fetch_add(1,std::memory_order_relaxed);
                std::snprintf(_clashBone.data(),_clashBone.size(),"%s",bone?bone:"");_clashLayer=contact.layer;_clashActor=actor->GetFormID();
                emit(frameIndex,contact,Outcome::WeaponClash,actor->GetFormID(),bone);continue;
            }
            if(!std::isfinite(contact.closing)){emit(frameIndex,contact,Outcome::NoNormal,actor->GetFormID(),bone);continue;}
            const auto kind=kindOf(contact);
            // A tip-first stroke strikes where it breaks his skin (BladePenetration's
            // entry), never where it met his collision shape.
            const bool stab=kind==Kind::Pierce&&api.settings.penetration;
            const bool qualified=!stab&&physical_melee::accepts({true,true,true,true,contact.speed,contact.closing,currentTime-contact.time,kind,
                contact.tracked,contact.trackedClosing});
            if(!qualified)_stationary.fetch_add(1,std::memory_order_relaxed);
            const auto local=math::worldPointToLocal(root->world,contact.point);
            const auto localNormal=math::worldVectorToLocal(root->world,contact.normal);
            // A blade's slide along his skin while its edge faces him (a draw
            // cut's travel), in his root's frame.
            RE::NiPoint3 slide{};
            if(_striker==Striker::Weapon&&_surface==Surface::Blade) {
                using namespace physical_melee;
                if(_draw.form!=actor->GetFormID()||contact.time<_draw.last||contact.time-_draw.last>kDrawGapMs)_draw={actor->GetFormID(),contact.time,0.0f,0.0f,local,{}};
                const float seconds=static_cast<float>((std::min)(contact.time-_draw.last,kDrawStepMs))/1000.0f;
                const auto& v=contact.velocity;const auto& n=contact.normal;const float into=blade::dot(v,n);
                const RE::NiPoint3 along{v.x-n.x*into,v.y-n.y*into,v.z-n.z*into};
                const float speed=std::sqrt(blade::dot(along,along))/perMeter;
                // Only an edge the hand itself draws along him, pressed in, cuts
                // as it slides (B&S slash pressure): his own motion along a
                // still blade is no draw.
                if(seconds>0.0f&&std::abs(blade::dot(n,contact.edge))>=kEdgeFacing&&speed>=kMinimumDrawSpeedMeters&&
                    contact.tracked>=kMinimumDrawSpeedMeters&&contact.lead>=drawPressure(speed)) {
                    slide=math::worldVectorToLocal(root->world,RE::NiPoint3{along.x*seconds,along.y*seconds,along.z*seconds});
                    _draw.slid+=speed*perMeter*seconds;_draw.speed=speed;
                    _draw.travel={_draw.travel.x+slide.x,_draw.travel.y+slide.y,_draw.travel.z+slide.z};
                }
                _draw.last=contact.time;
            }
            // Every contact with the swing's actor carries its path on, struck
            // or not; a drawn swing goes as far as the edge slid.
            const bool sameSwing=_swing.open&&_swing.form==actor->GetFormID()&&contact.time>=_swing.last&&contact.time-_swing.last<=kSwingGapMs;
            if(sameSwing) {
                _swing.end=_swing.drawn?RE::NiPoint3{_swing.end.x+slide.x,_swing.end.y+slide.y,_swing.end.z+slide.z}:local;
                _swing.normal=localNormal;_swing.last=contact.time;++_swing.contacts;
            }
            const auto queue=[&](blade::Stroke stroke,float closing,float damageScale,native_melee::Phase phase) {
                _pending[_pendingCount++]={handle,reinterpret_cast<std::uintptr_t>(root),source.ownerNode,source.collisionObject,
                    contact.time,_generation,_striker==Striker::Weapon?_form:0u,math::worldPointToLocal(node->world,contact.point),
                    math::worldVectorToLocal(node->world,contact.normal),contact.velocity,contact.speed,closing,contact.body.body,contact.layer,
                    contact.surface,stroke,damageScale,phase,0.0f,math::worldVectorToLocal(node->world,contact.edge),
                    math::worldVectorToLocal(node->world,contact.axis),_swing.id,contact.along,contact.tipGap,contact.weaponPoint,
                    contact.tracked,contact.trackedClosing};
            };
            if(!_episodes.visit(actor->GetFormID(),contact.time,qualified)) {
                // An edge drawn far enough along him cuts once, however slowly.
                const bool draws=_draw.form==actor->GetFormID()&&_draw.slid>=physical_melee::kDrawLengthGame&&_pendingCount<_pending.size()&&
                    _episodes.claim(actor->GetFormID(),contact.time);
                if(!draws){emit(frameIndex,contact,qualified?Outcome::Latched:Outcome::Slow,actor->GetFormID(),bone);continue;}
                emit(frameIndex,contact,Outcome::Struck,actor->GetFormID(),bone);
                closeSwing(true);
                const RE::NiPoint3 end{_draw.start.x+_draw.travel.x,_draw.start.y+_draw.travel.y,_draw.start.z+_draw.travel.z};
                _swing={handle,actor->GetFormID(),nextSwing.fetch_add(1,std::memory_order_relaxed),1,_draw.start,end,localNormal,contact.time,contact.time,true,true};
                queue(blade::Stroke::Slash,_draw.speed,physical_melee::drawDamageScale(_draw.speed),native_melee::Phase::Draw);
                continue;
            }
            if(_pendingCount==_pending.size()) {
                _dropped.fetch_add(1,std::memory_order_relaxed);emit(frameIndex,contact,Outcome::Overflow,actor->GetFormID(),bone);continue;
            }
            emit(frameIndex,contact,Outcome::Struck,actor->GetFormID(),bone);
            // A strike while his swing is open strikes again within the same swing.
            if(!sameSwing) {
                closeSwing(true);
                _swing={handle,actor->GetFormID(),nextSwing.fetch_add(1,std::memory_order_relaxed),1,local,local,localNormal,contact.time,contact.time,true,false};
            }
            queue(contact.stroke,contact.speed,physical_melee::damageScale(kind,contact.speed),native_melee::Phase::Contact);
        }
        // A drawn cut stays open as long as the edge keeps sliding on him.
        if(_swing.open&&(currentTime-_swing.last>kSwingGapMs||currentTime-_swing.opened>(_swing.drawn?kDrawnSwingMaxMs:kSwingMaxMs)))closeSwing(true);
    }
    void PhysicalMelee::closeSwing(bool publish) {
        if(!_swing.open)return;
        const auto swing=_swing;_swing={};
        if(!publish)return;
        auto actor=swing.actor.get();auto* root=actor?actor->Get3D():nullptr;
        if(!actor||actor->GetFormID()!=swing.form||!root||!physics_math::isFiniteTransform(root->world))return;
        blood::swingPath({swing.id,swing.form,swing.contacts,math::localPointToWorld(root->world,swing.start),math::localPointToWorld(root->world,swing.end),
            math::localVectorToWorld(root->world,swing.normal),swing.last-swing.opened,swing.entered});
    }
    void PhysicalMelee::insert(Services& api,const ni::BodyIdentity& target,const RE::NiPoint3& point,const RE::NiPoint3& axis,const RE::NiPoint3& velocity,float damageScale,
        native_melee::Phase phase,float depth) {
        if(_striker!=Striker::Weapon||_surface!=Surface::Blade||!_previousValid)return;
        havok::BodySample live{};
        if(!api.read(target.body,live)||live.identity!=target)return;
        auto* ref=api.havok.reference(live);
        if(!ref||ref->GetFormType()!=RE::ENUM_FORM_ID::kACHR)return;
        const RE::ActorHandle handle{static_cast<RE::Actor*>(ref)};
        auto actor=handle.get();auto* root=actor?actor->Get3D():nullptr;
        if(!actor||actor.get()==RE::PlayerCharacter::GetSingleton()||actor->IsDeleted()||actor->IsDisabled()||!root)return;
        auto* node=findNode(root,target.ownerNode);
        if(!node||reinterpret_cast<std::uintptr_t>(node->collisionObject.get())!=target.collisionObject||!physics_math::isFiniteTransform(node->world))return;
        if(_pendingCount==_pending.size()){_dropped.fetch_add(1,std::memory_order_relaxed);return;}
        const auto time=now();
        const float perMeter=_gamePerMeter>0?_gamePerMeter:1;
        const float speed=std::sqrt(blade::dot(velocity,velocity))/perMeter;
        // The slit lies across the blade's edges, as the requested blade holds them.
        RE::NiPoint3 edge{};
        if(!blade::normalized(math::localVectorToWorld(math::composeTransforms(_request,_sourceInWeapon),RE::NiPoint3{1.0f,0.0f,0.0f}),edge))edge={};
        if(phase==native_melee::Phase::Entry) {
            // An entry strikes only when no stroke of this contact struck him:
            // a tip that touched as a slash and was then pushed in has dealt
            // its blow. Its wound is still a stab's, which no hit will bring
            // Blood now, so Blood is told of it (blood::entered).
            const bool strikes=_episodes.claim(actor->GetFormID(),time);
            // The blade is in him: a swing still open on him ends where it
            // went in. Left open, the blade's own contacts inside him carried
            // the swing on, and a stab ended as a long cut across its slit.
            if(_swing.open&&_swing.form==actor->GetFormID()){_swing.entered=!strikes;closeSwing(true);}
            if(!strikes) {
                const float scale=_sourceInWeapon.scale>0.0f?_sourceInWeapon.scale:1.0f;
                blood::entered({actor->GetFormID(),_form,point,axis,edge,(_maximum.x-_minimum.x)*scale,(_maximum.z-_minimum.z)*scale,_family});
                return;
            }
        }
        _pending[_pendingCount++]={handle,reinterpret_cast<std::uintptr_t>(root),target.ownerNode,target.collisionObject,time,_generation,_form,
            math::worldPointToLocal(node->world,point),math::worldVectorToLocal(node->world,RE::NiPoint3{-axis.x,-axis.y,-axis.z}),velocity,speed,speed,
            target.body,live.filter&0x7f,telemetry::Surface::Blade,blade::Stroke::Pierce,damageScale,phase,depth,math::worldVectorToLocal(node->world,edge),
            math::worldVectorToLocal(node->world,axis)};
        // The entry in weapon space, through the requested weapon as the slit's edge is.
        _pending[_pendingCount-1].weaponPoint=math::worldPointToLocal(_request,point);
    }
    void PhysicalMelee::update(Services& api,const ni::WeaponFrame& frame,const NpcCollision& npcs,bool inserted) {
        const bool ready=api.settings.loaded&&frame.frame.worldReady&&!frame.frame.menuBlocked&&frame.frame.hmdValid;
        if(!ready||frame.frame.world!=_world||frame.generation!=_generation){retire();_world=frame.frame.world;}
        if(!ready)return;
        drain(api,frame.frame.sample.frameIndex,npcs,inserted);
        // _surface keeps the weapon's class; this frame strikes only when its
        // surface (and, for a blade, the edge geometry) is current.
        const auto surface=resolveSurface(api,frame);_weapon=frame.body;_center=fromApi(frame.centerWeaponLocal);_scale=frame.requestedWeapon.scale;
        track(surface!=Surface::None,fromApi(frame.requestedWeapon),fromApi(frame.frame.hmdPosition),frame.frame.deltaSeconds,
            frame.frame.havokToGame,frame.recoveryDistanceGame);
        // The overlay's tip zone: the tip's tracked speed along the blade, as
        // the contact's own stroke test measures it.
        _showBlade.store(api.settings.master&&surface==Surface::Blade,std::memory_order_release);
        _substep=frame.frame.substepSeconds>0.0f?frame.frame.substepSeconds:_delta;_tipAlong=0;
        if(surface==Surface::Blade&&_armed) {
            const auto now=math::composeTransforms(_request,_sourceInWeapon),before=math::composeTransforms(_previousRequest,_sourceInWeapon);
            const RE::NiPoint3 tip{0.0f,_maximum.y,0.0f};
            const auto a=math::localPointToWorld(now,tip),b=math::localPointToWorld(before,tip);
            const RE::NiPoint3 velocity{(a.x-b.x-_hmdDelta.x)/_delta,(a.y-b.y-_hmdDelta.y)/_delta,(a.z-b.z-_hmdDelta.z)/_delta};
            const float along=math::worldVectorToLocal(now,velocity).y;
            _tipAlong=std::isfinite(along)?along:0.0f;
        }
    }
    void PhysicalMelee::update(Services& api,const ni::Frame& frame,const NpcCollision& npcs) {
        const bool ready=api.settings.loaded&&frame.worldReady&&!frame.menuBlocked&&frame.hmdValid&&api.hands;
        if(!ready||frame.world!=_world){retire();_world=frame.world;}
        if(!ready)return;
        drain(api,frame.sample.frameIndex,npcs);
        namespace hands=rock::api::hands;
        hands::HandFrame hand{};hands::Roles roles{};
        const bool read=api.hands->getHandFrame(api.owner,_index==0?rock::api::Hand::Right:rock::api::Hand::Left,&hand)==Status::Ok&&
            (hand.flags&static_cast<std::uint32_t>(hands::HandFrameFlag::Valid))&&api.hands->getRoles(api.owner,&roles)==Status::Ok;
        // A hand on a weapon grip strikes through that weapon's slot instead.
        const auto& role=_index==0?roles.right:roles.left;
        track(read&&role.role==hands::HandRole::None,fromApi(hand.transform),fromApi(frame.hmdPosition),frame.deltaSeconds,
            frame.havokToGame,kHandRecoveryDistanceGame);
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
    void PhysicalMelee::drawBlade(Services& api,std::uint64_t currentTime) {
        if(!api.settings.master||_striker!=Striker::Weapon||_surface!=Surface::Blade||_weapon==ni::kInvalidBody||!api.havok.ready()||
            reinterpret_cast<std::uintptr_t>(api.havok.world())!=_world){_touches={};return;}
        // The weapon body as the contact test reads it, not the requested pose.
        havok::BodySample weapon{};
        if(!api.read(_weapon,weapon))return;
        const auto physical=blade::weaponFromBody(weapon.world,_center,_scale);
        if(!physics_math::isFiniteTransform(physical)||!physics_math::isFiniteTransform(_sourceInWeapon))return;
        const auto bladeWorld=math::composeTransforms(physical,_sourceInWeapon);
        namespace view=blade_visualization;
        constexpr float m=blade::kTipContactRadiusGame;
        view::box(bladeWorld,_minimum-RE::NiPoint3{m,m,m},_maximum+RE::NiPoint3{m,m,m},view::kMargin,api.draw.lines);
        view::box(bladeWorld,_minimum,_maximum,view::kBlade,api.draw.lines);
        auto tipLow=_minimum;
        tipLow.y=(std::max)(_minimum.y,_maximum.y-blade::tipReach(RE::NiPoint3{0.0f,_tipAlong,0.0f},_substep));
        view::box(bladeWorld,tipLow,_maximum,view::kTip,api.draw.lines);
        for(auto& touch:_touches) {
            if(!touch.time)continue;
            if(currentTime<touch.time||currentTime-touch.time>view::kTouchLifetimeMs){touch={};continue;}
            view::cross(bladeWorld,touch.local,touch.counted?view::kCounted:view::kIgnored,api.draw.lines);
        }
    }
    void PhysicalMelee::dispatch(Services& api,const rock::api::core::Snapshot& frame) {
        const auto currentTime=now();
        const bool gameReady=frame.providerReady&&frame.frikSkeletonReady&&!frame.menuBlocking&&!frame.configBlocking;
        if(!gameReady||!api.settings.loaded) {
            _pendingCount=0;_hitMarkers={};_touches={};drawHits(api,frame,currentTime);return;
        }
        for(std::size_t i=0;i<_pendingCount;++i) {
            const auto& pending=_pending[i];
            if(currentTime<pending.time||currentTime-pending.time>physical_melee::kMaximumContactAgeMs||pending.generation!=_generation)continue;
            auto actor=pending.actor.get();auto* root=actor?actor->Get3D():nullptr;
            if(!actor||actor->IsDeleted()||actor->IsDisabled()||reinterpret_cast<std::uintptr_t>(root)!=pending.root)continue;
            auto* node=findNode(root,pending.node);
            if(!node||reinterpret_cast<std::uintptr_t>(node->collisionObject.get())!=pending.collision||!physics_math::isFiniteTransform(node->world))continue;
            // Native damage can dismember/detach this node before returning.
            // Keep it alive only for this synchronous dispatch and its log.
            const RE::NiPointer<RE::NiAVObject> nodeOwner{node};
            // The struck bone's long axis: its local X (row 0 holds it in world).
            RE::NiPoint3 bone{},bladeAxis{},edgeAxis{};
            const bool axes=blade::normalized(RE::NiPoint3{node->world.rotate.entry[0][0],node->world.rotate.entry[0][1],node->world.rotate.entry[0][2]},bone)&&
                blade::normalized(math::localVectorToWorld(node->world,pending.localAxis),bladeAxis)&&
                blade::normalized(math::localVectorToWorld(node->world,pending.localEdge),edgeAxis);
            // The family whose slice rule this weapon severs by: none for a
            // measured blade too short to take a limb.
            const auto slicing=pending.weapon!=_form?blade::family(pending.weapon):_severs?_family:blade::Family::None;
            native_melee::Strike strike{actor.get(),node,math::localPointToWorld(node->world,pending.localPoint),
                math::localVectorToWorld(node->world,pending.localNormal),pending.velocity,pending.weapon,_index,_striker==Striker::Hand,
                pending.damageScale,pending.stroke,
                pending.phase==native_melee::Phase::Contact&&axes&&
                    blade::severs(slicing,pending.stroke,pending.closing,bone,bladeAxis,edgeAxis),
                math::localVectorToWorld(node->world,pending.localEdge),pending.phase,pending.depth,pending.swing};
            // A club's blow (never a gun's bash, a hand or a blade's flat): the bridge bursts the head if that is what it struck.
            strike.crush=_striker==Striker::Weapon&&_surface==Surface::Body&&pending.weapon==_form&&
                pending.phase==native_melee::Phase::Contact&&physical_melee::crushes(_weight,pending.closing);
            // The blade's bounds (profile or measured): X across the edges, Z
            // through the flats, at the source's own scale (a mod's blade
            // modelled at half scale left a slit twice its width).
            if(pending.surface==telemetry::Surface::Blade&&pending.weapon==_form) {
                const float scale=_sourceInWeapon.scale>0.0f?_sourceInWeapon.scale:1.0f;
                strike.bladeWidth=(_maximum.x-_minimum.x)*scale;strike.bladeThickness=(_maximum.z-_minimum.z)*scale;strike.family=_family;
            }
            // Where the weapon met him, in weapon space, and its blade's centre
            // line there, for the blood the wound leaves on it.
            if(_striker==Striker::Weapon&&pending.weapon==_form&&physics_math::isFinitePoint(pending.weaponPoint)) {
                auto& mark=strike.mark;
                mark.weapon=true;mark.contact=pending.weaponPoint;
                RE::NiPoint3 axis{},edge{};
                if(_surface==Surface::Blade&&physics_math::isFiniteTransform(_sourceInWeapon)&&
                    blade::normalized(math::localVectorToWorld(_sourceInWeapon,RE::NiPoint3{0.0f,1.0f,0.0f}),axis)&&
                    blade::normalized(math::localVectorToWorld(_sourceInWeapon,RE::NiPoint3{1.0f,0.0f,0.0f}),edge)) {
                    const float midX=0.5f*(_minimum.x+_maximum.x),midZ=0.5f*(_minimum.z+_maximum.z);
                    mark.blade=true;mark.axis=axis;mark.edge=edge;
                    mark.tip=math::localPointToWorld(_sourceInWeapon,RE::NiPoint3{midX,_maximum.y,midZ});
                    const float scale=_sourceInWeapon.scale;
                    mark.length=(_maximum.y-_minimum.y)*scale;mark.width=(_maximum.x-_minimum.x)*scale;mark.thickness=(_maximum.z-_minimum.z)*scale;
                }
            }
            // A slash fast enough to sever is rare: log how the cut lay across the bone.
            if(const auto rule=blade::sliceRule(slicing);pending.phase==native_melee::Phase::Contact&&
                pending.stroke==blade::Stroke::Slash&&rule.speedMeters>0.0f&&pending.closing>=rule.speedMeters)
                spdlog::info("PHYSICAL_MELEE slice: slot={} bone={} speed={:.2f}m/s boneAlongBlade={:.2f} (under {:.2f}) boneAlongEdge={:.2f} (under {:.2f}) severs={}",
                    _index,node->name.c_str(),pending.closing,axes?std::abs(blade::dot(bone,bladeAxis)):-1.0f,rule.along,
                    axes?std::abs(blade::dot(bone,edgeAxis)):-1.0f,rule.across,strike.sever);
            RE::NiPoint3 normal{};
            if(!blade::normalized(strike.normal,normal))continue;
            strike.normal=normal;
            native_melee::Damage damage{};
            const bool submitted=native_melee::apply(strike,&damage);
            if(telemetry::active()) {
                telemetry::Payload p{};
                p.event=telemetry::Event::Strike;p.striker=_striker==Striker::Weapon?telemetry::Striker::Weapon:telemetry::Striker::Hand;
                p.index=static_cast<std::uint8_t>(_index);p.surface=pending.surface;p.submitted=submitted;
                p.weaponForm=pending.weapon;p.actorForm=actor->GetFormID();p.targetBody=pending.body;p.targetLayer=pending.layer;
                const float perMeter=_gamePerMeter>0?_gamePerMeter:1;
                for(int axis=0;axis<3;++axis){p.point[axis]=(&strike.point.x)[axis];p.normal[axis]=(&strike.normal.x)[axis];p.velocity[axis]=(&pending.velocity.x)[axis]/perMeter;}
                p.speed=pending.speed;p.value[0]=damage.weapon;p.value[1]=damage.limb;
                std::snprintf(p.label,sizeof(p.label),"%s",node->name.c_str());
                telemetry::write(frame.sample.frameIndex,p);
            }
            if(submitted&&api.settings.master) {
                _hitMarkers[_nextHitMarker]={pending,currentTime,frame.sample.worldGeneration,frame.sample.skeletonGeneration,frame.sample.providerGeneration};
                _nextHitMarker=(_nextHitMarker+1)%_hitMarkers.size();
            }
            constexpr const char* kStrokes[]{"none","pierce","slash","flat"};
            spdlog::info("PHYSICAL_MELEE {} strike: {}={} submitted={} weapon={:08X} target={:08X} bone={} stroke={} along={:.2f} tipGap={:.1f}gu speed={:.2f}m/s position=({:.2f},{:.2f},{:.2f}) closing={:.2f}m/s hand={:.2f}m/s handClosing={:.2f}m/s damageScale={:.2f} damage={:.1f}/{:.1f}",
                kPhases[static_cast<std::size_t>(pending.phase)],label(),_index,submitted,pending.weapon,actor->GetFormID(),node->name.c_str(),kStrokes[static_cast<std::size_t>(pending.stroke)],
                pending.along,pending.tipGap,
                std::sqrt(blade::dot(pending.velocity,pending.velocity))/(_gamePerMeter>0?_gamePerMeter:1),strike.point.x,strike.point.y,strike.point.z,
                pending.closing,pending.tracked,pending.trackedClosing,strike.damageScale,damage.weapon,damage.limb);
        }
        _pendingCount=0;
        drawHits(api,frame,currentTime);
        drawBlade(api,currentTime);
        if(currentTime-_lastReport>=1000) {
            _lastReport=currentTime;
            const auto dropped=_dropped.exchange(0),stationary=_stationary.exchange(0),outside=_outside.exchange(0);
            const auto clashes=_weaponClashes.exchange(0);
            if(dropped||stationary||outside||clashes)spdlog::info("PHYSICAL_MELEE contacts: {}={} slow={} offSurface={} weaponClash={} (last actor={:08X} layer={} bone={}) overflow={}",
                label(),_index,stationary,outside,clashes,_clashActor,_clashLayer,_clashBone.data(),dropped);
        }
    }
}
