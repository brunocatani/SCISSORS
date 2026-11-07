#include "BladePenetration.h"
#include "PhysicalMeleePolicy.h"
#include "Telemetry.h"
#include <RE/Bethesda/Actor.h>
#include <RPS/Runtime/Shape.h>
#include <RPS/Runtime/WorldAccess.h>
#include <chrono>
#include <spdlog/spdlog.h>

namespace redux {
    namespace {
        std::uint64_t milliseconds(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
        // The guide anchor never touches anything: noncollidable layer 15 with
        // the no-collide bit, as ROCK's private anchors were.
        constexpr std::uint32_t kAnchorFilter=(0x000Bu<<16)|15u|0x4000u;
        constexpr float kAnchorHalfExtentHavok=0.0125f,kAnchorConvexRadiusHavok=0.001f;
        // NPC bodies a blade enters: native BipedNoCC limb shapes (33) and
        // ragdoll limbs (8 or 33, active ragdolls and native knockdowns).
        // 33 keyframed native limbs, 8 an active ragdoll's limbs, 32 a corpse's.
        bool penetrable(std::uint32_t layer){return layer==33||layer==8||layer==32;}
        // A stabbed dynamic limb closes this share of its distance from the
        // blade's requested line each physics step, at most this fast: the
        // limb follows the hand with weight instead of snapping to it.
        constexpr float kDragGain=0.35f,kDragMaxSpeedHavok=3.0f;
        // A pressed-in entry still breaks the skin: at least a fifth of the
        // weapon's damage (the deep hit that follows deals the rest).
        constexpr float kEntryMinimumDamageScale=0.2f;
        havok::physics::Vector4 havokPoint(const RE::NiPoint3& game,float scale){return {game.x*scale,game.y*scale,game.z*scale,0};}
    }
    bool BladePenetration::resolve(Services& api,const ni::WeaponFrame& frame,blade::Blade& result) {
        result={};
        if(_generation!=frame.generation) {
            _generation=frame.generation;_source=ni::kInvalidBody;_sourceTip={};_unavailable=false;
            const auto family=blade::family(frame.form);if(family==blade::Family::None)return false;
            _resistance=blade::resistance(family);
            std::array<ni::WeaponSource,ni::kMaxWeaponSources> sources{};std::uint32_t count=0;
            if(api.native->copyWeaponSources(api.owner,_slot,sources.data(),static_cast<std::uint32_t>(sources.size()),&count)!=Status::Ok)return false;
            count=(std::min)(count,static_cast<std::uint32_t>(sources.size()));
            constexpr rock::api::Point3 direction{0,1,0};
            for(std::uint32_t i=0;i<count;++i) {
                const auto* profile=blade::sourceProfile(family,sources[i].name);if(!profile)continue;
                ni::SourceGeometry geometry{};
                if(api.native->getSourceGeometry(api.owner,_slot,sources[i].body,&direction,&geometry)!=Status::Ok||!geometry.valid||
                    geometry.generation!=frame.generation||!geometry.triangleCount||!geometry.boundsLocal.valid||
                    !blade::matchesSourceBounds(*profile,fromApi(geometry.boundsLocal.min),fromApi(geometry.boundsLocal.max)))continue;
                if(_source!=ni::kInvalidBody){_source=ni::kInvalidBody;break;}
                _source=sources[i].body;_sourceTip=fromApi(geometry.supportPointLocal);
            }
            spdlog::info("BLADE profile: slot={} form={:08X} generation={:016X} supported={} source={}",_slot,frame.form,frame.generation,_source!=ni::kInvalidBody,_source);
        }
        if(_source==ni::kInvalidBody)return false;
        ni::SourceGeometry geometry{};
        if(api.native->getSourceGeometry(api.owner,_slot,_source,nullptr,&geometry)!=Status::Ok||!geometry.valid||geometry.generation!=frame.generation)return false;
        const auto source=fromApi(geometry.sourceInWeapon);
        result.tipLocal=math::localPointToWorld(source,_sourceTip);
        result.valid=physics_math::isFinitePoint(result.tipLocal)&&blade::normalized(math::localVectorToWorld(source,RE::NiPoint3{0,1,0}),result.axisLocal);
        return result.valid;
    }
    bool BladePenetration::target(Services& api,havok::BodySample& body) {
        if(!_contact.valid||_contact.world!=_world||!api.read(_contact.target.body,body)||body.identity!=_contact.target)return false;
        // An NPC's limbs move between BipedNoCC (33) and Biped (8) when its
        // ragdoll enters or leaves the world; the body and blade stay.
        const auto layer=body.filter&0x7F;
        return layer==_contact.layer||(penetrable(layer)&&penetrable(_contact.layer));
    }
    void BladePenetration::contact(Services& api,const ni::Contact& event) {
        if(!_blade.valid||event.weaponSlot!=_slot||event.frame.world!=_world||event.weapon!=_weapon||!penetrable(event.targetLayer)||
            !event.normalValid||!physics_math::isFinitePoint(fromApi(event.pointWorld)))return;
        havok::BodySample targetBody{};
        if(!api.read(event.target,targetBody))return;
        // ROCK's normal points from the target toward the weapon.
        const auto normal=fromApi(event.normalWorld);
        Contact contact{};contact.valid=true;contact.world=_world;contact.generation=_generation;contact.weapon=_weapon;contact.layer=event.targetLayer;
        contact.milliseconds=milliseconds();contact.target=targetBody.identity;
        contact.pointLocal=math::worldPointToLocal(targetBody.world,fromApi(event.pointWorld));
        contact.intoLocal=math::worldVectorToLocal(targetBody.world,RE::NiPoint3{-normal.x,-normal.y,-normal.z});
        _contacts.publish(contact);
    }
    void BladePenetration::release(Services& api,const char* reason) {
        if(_slider.valid()) {
            // Off the constraint owner thread the framework queues the removal.
            havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
            if(!guard.active()||!api.havok.constraints.retire(guard,_slider))_slider={};
            spdlog::info("BLADE released: slot={} target={} depth={:.1f}gu reason={}",_slot,_contact.target.body,_reached,reason);
            if(telemetry::active()) {
                telemetry::Payload p{};p.event=telemetry::Event::BladeRelease;p.index=static_cast<std::uint8_t>(_slot);
                p.surface=telemetry::Surface::Blade;p.weaponForm=_form;p.targetBody=_contact.target.body;p.value[0]=_depth;
                std::snprintf(p.label,sizeof(p.label),"%s",reason);
                telemetry::write(_frameIndex,p);
            }
        }
        _depth=_reached=_friction=0;_deep=_skewered=_drag=_entryPending=false;
        if(_pair){api.native->clearWeaponContactExclusion(api.owner,_slot);_pair=false;}
        _contact={};_contacts.clear();_physicsFailed.store(StepFailure::None,std::memory_order_release);
    }
    void BladePenetration::retire(Services& api) {
        release(api,"weapon-retired");_anchor.retire(api.havok);_blade={};_world=0;_generation=0;
        _source=_weapon=ni::kInvalidBody;_unavailable=false;_previousValid=false;_shapes.reset();
    }
    void BladePenetration::update(Services& api,const ni::WeaponFrame& frame,ni::WeaponCommand& output,Insertion& insertion) {
        insertion={};
        // Leaving penetration hands the weapon back to ROCK's own drive this frame.
        const auto abandon=[&](const char* reason){spdlog::warn("BLADE abandoned: slot={} {}",_slot,reason);release(api,reason);};
        _frameIndex=frame.frame.sample.frameIndex;_form=frame.form;
        // Motion history for the impact test, kept every frame so a skipped
        // frame never reads as a fast stroke.
        const auto requested=fromApi(frame.requestedWeapon);const auto hmd=fromApi(frame.frame.hmdPosition);
        const auto previousRequest=_previousRequest;const auto previousHmd=_previousHmd;const bool history=_previousValid;
        _previousRequest=requested;_previousHmd=hmd;
        _previousValid=frame.frame.hmdValid&&physics_math::isFiniteTransform(requested)&&physics_math::isFinitePoint(hmd);
        const bool active=_slider.valid();
        if(!api.settings.penetration||!api.settings.collision||!api.havok.ready()) {
            if(active){abandon("disabled");return;}
            if(_blade.valid||_anchor.valid())retire(api);return;
        }
        if(_generation==frame.generation&&_source==ni::kInvalidBody&&!active)return;
        blade::Blade next{};const bool supported=resolve(api,frame,next);
        if(!supported&&!_blade.valid&&!active)return;
        std::uint32_t ownsPair=0;
        if(active)api.native->hasWeaponContactExclusion(api.owner,_slot,&_contact.target,&ownsPair);
        // ROCK keeps an exclusion only while the target keeps the layer it was
        // published on; a limb whose ragdoll enters or leaves the world moves
        // between 33 and 8. The same body is excluded again on its new layer.
        if(active&&!ownsPair) {
            havok::BodySample live{};
            if(target(api,live)) {
                const auto layer=live.filter&0x7F;
                api.native->clearWeaponContactExclusion(api.owner,_slot);
                if(api.native->setWeaponContactExclusion(api.owner,_slot,&_contact.target)==Status::Ok) {
                    spdlog::info("BLADE exclusion renewed: slot={} target={} layer {}->{}",_slot,_contact.target.body,_contact.layer,layer);
                    _contact.layer=layer;ownsPair=1;
                } else _pair=false;
            }
        }
        if(active) {
            constexpr const char* kStepFailures[]{"","physics-world","physics-target-read","physics-target-identity","physics-timing","physics-teleport","physics-rotation","physics-anchor"};
            const auto failure=_physicsFailed.load(std::memory_order_acquire);
            const char* reason=frame.frame.world!=_world?"world-changed":!supported?"blade-unsupported":frame.supportOwnsPose?"support-owns-pose":
                failure!=StepFailure::None?kStepFailures[static_cast<std::size_t>(failure)]:!ownsPair?"contact-exclusion-lost":
                blade::dot(next.axisLocal,_blade.axisLocal)<0.999f||blade::dot(blade::difference(next.tipLocal,_blade.tipLocal),blade::difference(next.tipLocal,_blade.tipLocal))>0.01f?"blade-geometry-changed":nullptr;
            if(reason){abandon(reason);return;}
        }
        _blade=next;_world=frame.frame.world;_weapon=frame.body;_scale=frame.requestedWeapon.scale;_center=fromApi(frame.centerWeaponLocal);
        if(!_blade.valid||frame.supportOwnsPose||_unavailable)return;
        const float depth=frame.primaryGripValid?blade::maximumDepth(_blade,fromApi(frame.primaryGripLocal),_scale,frame.frame.havokToGame):0;
        if(depth<=0){if(active)abandon("grip-depth-unavailable");return;}
        const float extent=(std::max)(depth,blade::kWithdrawalClearanceGame+1);
        const float toHavok=api.havok.gameToHavok();
        const float perMeter=frame.frame.havokToGame>0?frame.frame.havokToGame:1;
        const float delta=frame.frame.deltaSeconds;
        const bool timed=std::isfinite(delta)&&delta>0.000001f&&delta<=0.1f;
        if(active&&depth!=_depth) {
            havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
            if(!guard.active()||!api.havok.constraints.setPrismaticLimits(guard,_slider,-extent*toHavok,depth*toHavok)){abandon("slider-limits-unavailable");return;}
            api.native->activateWeapon(api.owner,_slot);
        }
        _depth=depth;
        havok::BodySample weaponBody{};
        if(!api.read(_weapon,weaponBody)){if(active)abandon("weapon-body-unavailable");return;}
        const auto physical=blade::weaponFromBody(weaponBody.world,_center,_scale);
        havok::BodySample targetBody{};
        if(!active) {
            Contact candidate{};const auto now=milliseconds();
            if(!_contacts.read(candidate)||!candidate.valid||candidate.world!=_world||candidate.generation!=_generation||candidate.weapon!=_weapon||
                now<candidate.milliseconds||now-candidate.milliseconds>100)return;
            _contact=candidate;if(!target(api,targetBody)){_contact={};return;}
            auto* reference=api.havok.reference(targetBody);
            if(!reference||reference->GetFormType()!=RE::ENUM_FORM_ID::kACHR||reference==RE::PlayerCharacter::GetSingleton()){_contact={};return;}
            const auto& targetPose=targetBody.world;
            const auto point=math::localPointToWorld(targetPose,candidate.pointLocal);
            RE::NiPoint3 into{};
            if(!blade::normalized(math::localVectorToWorld(targetPose,candidate.intoLocal),into)){_contact={};return;}
            // The tip's tracked travel this frame, head translation removed.
            RE::NiPoint3 tipVelocity{};
            if(history&&timed) {
                const auto tipNow=math::localPointToWorld(requested,_blade.tipLocal),before=math::localPointToWorld(previousRequest,_blade.tipLocal);
                tipVelocity={(tipNow.x-before.x-(hmd.x-previousHmd.x))/delta,(tipNow.y-before.y-(hmd.y-previousHmd.y))/delta,(tipNow.z-before.z-(hmd.z-previousHmd.z))/delta};
                if(!physics_math::isFinitePoint(tipVelocity))tipVelocity={};
            }
            const auto entry=blade::evaluateEntry(_blade,physical,requested,point,into,tipVelocity,perMeter);
            if(!entry.accepted){_contact={};return;}
            _unavailable=true;
            if(!_anchor.valid()) {
                const RPS::Runtime::Physics::ShapeFactory shapes{api.havok.module()};
                const float s=kAnchorHalfExtentHavok;
                const std::array<havok::physics::Vector4,8> corners{{{-s,-s,-s,0},{s,-s,-s,0},{-s,s,-s,0},{s,s,-s,0},{-s,-s,s,0},{s,-s,s,0},{-s,s,s,0},{s,s,s,0}}};
                auto shape=shapes.buildConvex(corners,kAnchorConvexRadiusHavok);
                if(!shape||!_anchor.create(api.havok,shape.get(),kAnchorFilter,0,targetBody.raw,"SCISSORS_Redux_BladeGuide")){spdlog::warn("BLADE guide creation unavailable: slot={}",_slot);_contact={};return;}
            }
            if(!_anchor.place(api.havok,targetBody.raw)){spdlog::warn("BLADE guide placement failed: slot={}",_slot);_contact={};return;}
            havok::BodySample anchorPose{};
            if(!api.read(_anchor.id(),anchorPose)||physics_math::translationDeltaGameUnits(targetPose,anchorPose.world)>0.05f||
                physics_math::rotationDeltaDegrees(targetPose,anchorPose.world)>0.5f){spdlog::warn("BLADE guide readback mismatch: slot={}",_slot);_contact={};return;}
            RE::NiPoint3 axis{};if(!blade::axisWorld(_blade,physical,axis)){_contact={};return;}
            // The slider runs from the tip at entry: out by the withdrawal
            // extent, in up to the grip; its axial friction is the resistance.
            havok::physics::PrismaticConstraintInfo slider{};
            slider.bodyAWorld=weaponBody.raw;slider.bodyBWorld=anchorPose.raw;
            slider.worldPivot=havokPoint(math::localPointToWorld(physical,_blade.tipLocal),toHavok);slider.worldAxis={axis.x,axis.y,axis.z,0};
            slider.minimumRelativeDistanceHavok=-extent*toHavok;slider.maximumRelativeDistanceHavok=depth*toHavok;
            slider.bodyA={_weapon};slider.bodyB={_anchor.id()};
            {
                havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
                auto created=guard.active()?api.havok.constraints.createAdjustablePrismatic(guard,slider):havok::physics::OwnedConstraintCreateResult{};
                if(!created){spdlog::warn("BLADE slider creation unavailable: slot={} error={}",_slot,static_cast<unsigned>(created.error));_contact={};return;}
                _slider=std::move(created.constraint);
            }
            if(api.native->setWeaponContactExclusion(api.owner,_slot,&_contact.target)!=Status::Ok){release(api,"pair-unavailable");return;}
            _pair=true;_entry=math::composeTransforms(math::invertTransform(targetPose),physical);_lastTarget=targetPose;_reached=0;_friction=0;
            _deep=_skewered=_drag=false;_entryWeaponLocal=math::worldPointToLocal(physical,point);
            _entryPending=true;_entrySpeed=entry.speedMeters;
            const auto* owner=reinterpret_cast<RE::NiAVObject*>(targetBody.identity.ownerNode);
            const std::string_view bone=owner&&owner->name.c_str()?owner->name.c_str():"";
            _part=blade::part(bone);
            _physicsFailed.store(StepFailure::None,std::memory_order_release);_unavailable=false;api.native->activateWeapon(api.owner,_slot);
            spdlog::info("BLADE entered: slot={} weapon={} target={} layer={} bone={} by={} speed={:.2f}m/s travel={:.2f} normal={:.2f} pressure={:.1f}gu maximumDepth={:.1f}gu",
                _slot,_weapon,_contact.target.body,_contact.layer,bone,entry.impact?"impact":"pressure",entry.speedMeters,entry.travelCosine,entry.normalCosine,entry.pressure,depth);
            if(telemetry::active()) {
                telemetry::Payload p{};p.event=telemetry::Event::BladeEnter;p.index=static_cast<std::uint8_t>(_slot);
                p.surface=telemetry::Surface::Blade;p.weaponForm=_form;p.actorForm=reference->GetFormID();
                p.targetBody=_contact.target.body;p.targetLayer=_contact.layer;p.value[0]=depth;
                for(int i=0;i<3;++i)p.point[i]=(&point.x)[i];
                telemetry::write(_frameIndex,p);
            }
        } else if(!target(api,targetBody)){abandon("target-lost");return;}
        else _contact.layer=targetBody.filter&0x7F;
        const auto& targetPose=targetBody.world;
        const auto command=blade::guide(_blade,_entry,targetPose,requested,depth);
        const auto actual=blade::guide(_blade,_entry,targetPose,physical,depth);
        if(!command.valid||!actual.valid){abandon("invalid-guide");return;}
        if(blade::withdrawn(command.requestedDepth,actual.requestedDepth)){release(api,"withdrawn");return;}
        if(physics_math::translationDeltaGameUnits(requested,physical)>frame.recoveryDistanceGame){abandon("tracking-discontinuity");return;}
        // The physical point, not the controller, decides depth.
        const float reached=actual.requestedDepth;
        // Resistance: Blade & Sorcery's damper on the blade's axial speed,
        // in or out, as the slider's axial friction for the next step.
        if(timed) {
            const float rate=(reached-_reached)/delta/perMeter;
            // Only flesh resists: once the tip is back out of the entry, the
            // blade slides free until it clears and releases.
            const float friction=std::isfinite(rate)&&reached>0?(rate>=0?_resistance.in:_resistance.out)*std::abs(rate):0.0f;
            if(std::abs(friction-_friction)>1.0f) {
                havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
                if(guard.active()&&api.havok.constraints.setPrismaticFriction(guard,_slider,friction))_friction=friction;
            }
        }
        RE::NiPoint3 axis{};
        const bool axial=blade::axisWorld(_blade,actual.weaponWorld,axis);
        // The limb does not hold the blade: the hand carries the entry point
        // and the next physics steps pull the limb after it.
        _drag=axial;
        if(_drag){_dragTarget=math::localPointToWorld(requested,_entryWeaponLocal);_dragAxis=axis;}
        const float speed=timed?(std::max)(0.0f,(reached-_reached)/delta):0.0f;
        const auto penetration=blade::penetration(_part);
        const auto event=[&](float scale,const char* kind,native_melee::Phase phase) {
            insertion={_contact.target,math::localPointToWorld(targetPose,_contact.pointLocal),axis,{axis.x*speed,axis.y*speed,axis.z*speed},scale,reached,phase,true};
            spdlog::info("BLADE {}: slot={} target={} depth={:.1f}gu speed={:.2f}m/s damageScale={:.2f}",kind,_slot,_contact.target.body,reached,speed/perMeter,scale);
        };
        // A slow or pressed-in entry strikes as it went in (PhysicalMelee
        // skips it when the stroke's own contact already struck him).
        if(axial&&_entryPending) {
            _entryPending=false;event((std::max)(physical_melee::damageScale(_entrySpeed),kEntryMinimumDamageScale),"entry",native_melee::Phase::Entry);
        } else if(axial&&!_deep&&reached>=(std::min)(penetration.deepDepthMeters*perMeter,depth)) {
            _deep=true;event(penetration.deepDamageScale,"deep",native_melee::Phase::Deep);
        } else if(axial&&_deep&&!_skewered&&reached>=blade::kSkewerDepthMeters*perMeter&&
            !_shapes.contains(api.havok,targetBody,math::localPointToWorld(actual.weaponWorld,_blade.tipLocal))) {
            // Blade & Sorcery's skewer: the tip has left the body on the far side.
            _skewered=true;event(penetration.skewerDamageScale,"skewer",native_melee::Phase::Skewer);
        }
        _reached=reached;
        output.result=ni::DriveResult::Controlled;output.requestedWeapon=toApi(command.weaponWorld);output.presentation=toApi(physical);
    }
    bool BladePenetration::step(Services& api,const ni::Frame& frame) {
        if(!_slider.valid())return true;
        havok::BodySample body{};
        if(_physicsFailed.load(std::memory_order_acquire)!=StepFailure::None)return false;
        const auto fail=[&](StepFailure failure){_physicsFailed.store(failure,std::memory_order_release);return false;};
        if(frame.world!=_world)return fail(StepFailure::World);
        if(!_contact.valid||!api.read(_contact.target.body,body))return fail(StepFailure::TargetRead);
        if(!target(api,body))return fail(StepFailure::TargetIdentity);
        if(!frame.timingValid||frame.timingFallback||!std::isfinite(frame.substepSeconds)||frame.substepSeconds<=0.000001f||frame.substepSeconds>0.25f)return fail(StepFailure::Timing);
        if(physics_math::translationDeltaGameUnits(_lastTarget,body.world)>physics_math::kDivergenceTeleportDistanceGameUnits)return fail(StepFailure::Teleport);
        if(physics_math::rotationDeltaDegrees(_lastTarget,body.world)>90)return fail(StepFailure::Rotation);
        if(!_anchor.drive(api.havok,body.raw,frame.substepSeconds))return fail(StepFailure::Anchor);
        _lastTarget=body.world;
        // hknp body flags: 2 dynamic, 4 keyframed. A keyframed shape follows its bone.
        if(_drag&&(body.flags&6)==2&&!drag(api,body,frame.substepSeconds))_drag=false;
        return true;
    }
    bool BladePenetration::drag(Services& api,const havok::BodySample& body,float seconds) {
        const float toHavok=api.havok.gameToHavok();
        const auto current=math::localPointToWorld(body.world,_contact.pointLocal);
        auto error=blade::difference(_dragTarget,current);
        const float along=blade::dot(error,_dragAxis);
        // Along the axis the blade slides; only the sideways error drags.
        error={error.x-_dragAxis.x*along,error.y-_dragAxis.y*along,error.z-_dragAxis.z*along};
        RE::NiPoint3 drive{error.x*toHavok*kDragGain/seconds,error.y*toHavok*kDragGain/seconds,error.z*toHavok*kDragGain/seconds};
        const float speed=std::sqrt(blade::dot(drive,drive));
        if(!std::isfinite(speed))return false;
        if(speed>kDragMaxSpeedHavok){const float s=kDragMaxSpeedHavok/speed;drive={drive.x*s,drive.y*s,drive.z*s};}
        havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
        if(!guard.active())return false;
        const havok::physics::BodyId id{_contact.target.body};
        const auto snapshot=havok::physics::snapshotBodyDuringSafeEpoch(api.havok.world(),id);
        if(!snapshot.valid||!snapshot.motion.valid||snapshot.body.bodyId.value!=id.value)return false;
        // The blade holds the limb across its axis: the sideways velocity is
        // replaced, motion along the blade and spin stay.
        const auto& v=snapshot.motion.linearVelocity;
        const float vAlong=v.x*_dragAxis.x+v.y*_dragAxis.y+v.z*_dragAxis.z;
        const havok::physics::Vector4 linear{_dragAxis.x*vAlong+drive.x,_dragAxis.y*vAlong+drive.y,_dragAxis.z*vAlong+drive.z,0};
        return havok::physics::Api{api.havok.module(),api.havok.world()}.setVelocityDeferred(guard,id,linear,snapshot.motion.angularVelocity);
    }
}
