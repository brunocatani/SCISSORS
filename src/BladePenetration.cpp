#include "BladePenetration.h"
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
        havok::physics::Vector4 havokPoint(const RE::NiPoint3& game,float scale){return {game.x*scale,game.y*scale,game.z*scale,0};}
    }
    bool BladePenetration::resolve(Services& api,const ni::WeaponFrame& frame,blade::Blade& result) {
        result={};
        if(_generation!=frame.generation) {
            _generation=frame.generation;_source=ni::kInvalidBody;_sourceTip={};_unavailable=false;
            const auto family=blade::family(frame.form);if(family==blade::Family::None)return false;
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
        return _contact.valid&&_contact.world==_world&&api.read(_contact.target.body,body)&&body.identity==_contact.target&&(body.filter&0x7F)==33;
    }
    void BladePenetration::contact(Services& api,const ni::Contact& event) {
        if(!_blade.valid||event.weaponSlot!=_slot||event.frame.world!=_world||event.weapon!=_weapon||event.targetLayer!=33||
            !physics_math::isFinitePoint(fromApi(event.pointWorld)))return;
        havok::BodySample targetBody{};
        if(!api.read(event.target,targetBody))return;
        Contact contact{};contact.valid=true;contact.world=_world;contact.generation=_generation;contact.weapon=_weapon;
        contact.milliseconds=milliseconds();contact.target=targetBody.identity;
        contact.pointLocal=math::worldPointToLocal(targetBody.world,fromApi(event.pointWorld));
        _contacts.publish(contact);
    }
    void BladePenetration::release(Services& api,const char* reason) {
        if(_slider.valid()) {
            // Off the constraint owner thread the framework queues the removal.
            havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
            if(!guard.active()||!api.havok.constraints.retire(guard,_slider))_slider={};
            spdlog::info("BLADE released: slot={} target={} reason={}",_slot,_contact.target.body,reason);
            if(telemetry::active()) {
                telemetry::Payload p{};p.event=telemetry::Event::BladeRelease;p.index=static_cast<std::uint8_t>(_slot);
                p.surface=telemetry::Surface::Blade;p.weaponForm=_form;p.targetBody=_contact.target.body;p.value[0]=_depth;
                std::snprintf(p.label,sizeof(p.label),"%s",reason);
                telemetry::write(_frameIndex,p);
            }
        }
        _depth=_reached=0;_inserted=false;
        if(_pair){api.native->clearWeaponContactExclusion(api.owner,_slot);_pair=false;}
        _contact={};_contacts.clear();_physicsFailed.store(false,std::memory_order_release);
    }
    void BladePenetration::retire(Services& api) {
        release(api,"weapon-retired");_anchor.retire(api.havok);_blade={};_world=0;_generation=0;
        _source=_weapon=ni::kInvalidBody;_unavailable=false;
    }
    void BladePenetration::update(Services& api,const ni::WeaponFrame& frame,ni::WeaponCommand& output,Insertion& insertion) {
        insertion={};
        // Leaving penetration hands the weapon back to ROCK's own drive this frame.
        const auto abandon=[&](const char* reason){spdlog::warn("BLADE abandoned: slot={} {}",_slot,reason);release(api,reason);};
        _frameIndex=frame.frame.sample.frameIndex;_form=frame.form;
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
        if(active&&(frame.frame.world!=_world||!supported||frame.supportOwnsPose||_physicsFailed.load(std::memory_order_acquire)||!ownsPair||
            blade::dot(next.axisLocal,_blade.axisLocal)<0.999f||blade::dot(blade::difference(next.tipLocal,_blade.tipLocal),blade::difference(next.tipLocal,_blade.tipLocal))>0.01f)) {
            abandon("source-or-target-invalid");return;
        }
        _blade=next;_world=frame.frame.world;_weapon=frame.body;_scale=frame.requestedWeapon.scale;_center=fromApi(frame.centerWeaponLocal);
        if(!_blade.valid||frame.supportOwnsPose||_unavailable)return;
        const float depth=frame.primaryGripValid?blade::maximumDepth(_blade,fromApi(frame.primaryGripLocal),_scale,frame.frame.havokToGame):0;
        if(depth<=0){if(active)abandon("grip-depth-unavailable");return;}
        const float extent=(std::max)(depth,blade::kWithdrawalClearanceGame+1);
        const float toHavok=api.havok.gameToHavok();
        if(active&&depth!=_depth) {
            havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
            if(!guard.active()||!api.havok.constraints.setPrismaticLimits(guard,_slider,-extent*toHavok,extent*toHavok)){abandon("slider-limits-unavailable");return;}
            api.native->activateWeapon(api.owner,_slot);
        }
        _depth=depth;
        havok::BodySample weaponBody{};
        if(!api.read(_weapon,weaponBody)){if(active)abandon("weapon-body-unavailable");return;}
        const auto physical=blade::weaponFromBody(weaponBody.world,_center,_scale);
        const auto requested=fromApi(frame.requestedWeapon);
        havok::BodySample targetBody{};
        if(!active) {
            Contact candidate{};const auto now=milliseconds();
            if(!_contacts.read(candidate)||!candidate.valid||candidate.world!=_world||candidate.generation!=_generation||candidate.weapon!=_weapon||
                now<candidate.milliseconds||now-candidate.milliseconds>100)return;
            _contact=candidate;if(!target(api,targetBody))return;
            auto* reference=api.havok.reference(targetBody);
            if(!reference||reference->GetFormType()!=RE::ENUM_FORM_ID::kACHR||reference==RE::PlayerCharacter::GetSingleton())return;
            const auto& targetPose=targetBody.world;
            const auto point=math::localPointToWorld(targetPose,candidate.pointLocal);
            if(!blade::evaluateEntry(_blade,physical,requested,point).accepted)return;
            _unavailable=true;
            if(!_anchor.valid()) {
                const RPS::Runtime::Physics::ShapeFactory shapes{api.havok.module()};
                const float s=kAnchorHalfExtentHavok;
                const std::array<havok::physics::Vector4,8> corners{{{-s,-s,-s,0},{s,-s,-s,0},{-s,s,-s,0},{s,s,-s,0},{-s,-s,s,0},{s,-s,s,0},{-s,s,s,0},{s,s,s,0}}};
                auto shape=shapes.buildConvex(corners,kAnchorConvexRadiusHavok);
                if(!shape||!_anchor.create(api.havok,shape.get(),kAnchorFilter,0,targetBody.raw,"SCISSORS_Redux_BladeGuide")){spdlog::warn("BLADE guide creation unavailable: slot={}",_slot);return;}
            }
            if(!_anchor.place(api.havok,targetBody.raw)){spdlog::warn("BLADE guide placement failed: slot={}",_slot);return;}
            havok::BodySample anchorPose{};
            if(!api.read(_anchor.id(),anchorPose)||physics_math::translationDeltaGameUnits(targetPose,anchorPose.world)>0.05f||
                physics_math::rotationDeltaDegrees(targetPose,anchorPose.world)>0.5f){spdlog::warn("BLADE guide readback mismatch: slot={}",_slot);return;}
            RE::NiPoint3 axis{};if(!blade::axisWorld(_blade,physical,axis))return;
            havok::physics::PrismaticConstraintInfo slider{};
            slider.bodyAWorld=weaponBody.raw;slider.bodyBWorld=anchorPose.raw;
            slider.worldPivot=havokPoint(math::localPointToWorld(physical,_blade.tipLocal),toHavok);slider.worldAxis={axis.x,axis.y,axis.z,0};
            slider.minimumRelativeDistanceHavok=-extent*toHavok;slider.maximumRelativeDistanceHavok=extent*toHavok;
            slider.bodyA={_weapon};slider.bodyB={_anchor.id()};
            {
                havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
                auto created=guard.active()?api.havok.constraints.createAdjustablePrismatic(guard,slider):havok::physics::OwnedConstraintCreateResult{};
                if(!created){spdlog::warn("BLADE slider creation unavailable: slot={} error={}",_slot,static_cast<unsigned>(created.error));return;}
                _slider=std::move(created.constraint);
            }
            if(api.native->setWeaponContactExclusion(api.owner,_slot,&_contact.target)!=Status::Ok){release(api,"pair-unavailable");return;}
            _pair=true;_entry=math::composeTransforms(math::invertTransform(targetPose),physical);_lastTarget=targetPose;_reached=0;_inserted=false;
            _physicsFailed.store(false,std::memory_order_release);_unavailable=false;api.native->activateWeapon(api.owner,_slot);
            spdlog::info("BLADE entered: slot={} weapon={} target={} maximumDepth={}gu",_slot,_weapon,_contact.target.body,depth);
            if(telemetry::active()) {
                telemetry::Payload p{};p.event=telemetry::Event::BladeEnter;p.index=static_cast<std::uint8_t>(_slot);
                p.surface=telemetry::Surface::Blade;p.weaponForm=_form;p.actorForm=reference->GetFormID();
                p.targetBody=_contact.target.body;p.targetLayer=33;p.value[0]=depth;
                for(int i=0;i<3;++i)p.point[i]=(&point.x)[i];
                telemetry::write(_frameIndex,p);
            }
        } else if(!target(api,targetBody)){abandon("target-lost");return;}
        const auto& targetPose=targetBody.world;
        const auto command=blade::guide(_blade,_entry,targetPose,requested,depth);
        const auto actual=blade::guide(_blade,_entry,targetPose,physical,depth);
        if(!command.valid||!actual.valid){abandon("invalid-guide");return;}
        if(blade::withdrawn(command.requestedDepth,actual.requestedDepth)){release(api,"withdrawn");return;}
        if(physics_math::translationDeltaGameUnits(requested,physical)>frame.recoveryDistanceGame){abandon("tracking-discontinuity");return;}
        // The physical point, not the controller, decides when the blade is home.
        const float reached=actual.requestedDepth;
        RE::NiPoint3 axis{};
        if(!_inserted&&reached>=(std::min)(blade::kInsertionDepthMeters*frame.frame.havokToGame,blade::kInsertionReachFraction*depth)&&
            blade::axisWorld(_blade,actual.weaponWorld,axis)) {
            const float delta=frame.frame.deltaSeconds;
            const float speed=std::isfinite(delta)&&delta>0.000001f?(std::max)(0.0f,(reached-_reached)/delta):0.0f;
            insertion={_contact.target,math::localPointToWorld(targetPose,_contact.pointLocal),axis,{axis.x*speed,axis.y*speed,axis.z*speed},true};
            _inserted=true;
            spdlog::info("BLADE inserted: slot={} target={} depth={:.1f}gu speed={:.2f}m/s",_slot,_contact.target.body,reached,
                speed/(frame.frame.havokToGame>0?frame.frame.havokToGame:1));
        }
        _reached=reached;
        output.result=ni::DriveResult::Controlled;output.requestedWeapon=toApi(command.weaponWorld);output.presentation=toApi(physical);
    }
    bool BladePenetration::step(Services& api,const ni::Frame& frame) {
        if(!_slider.valid())return true;
        havok::BodySample body{};
        if(_physicsFailed.load(std::memory_order_acquire)||frame.world!=_world||!target(api,body)||!frame.timingValid||frame.timingFallback||
            !std::isfinite(frame.substepSeconds)||frame.substepSeconds<=0.000001f||frame.substepSeconds>0.25f||
            physics_math::translationDeltaGameUnits(_lastTarget,body.world)>physics_math::kDivergenceTeleportDistanceGameUnits||
            physics_math::rotationDeltaDegrees(_lastTarget,body.world)>90||!_anchor.drive(api.havok,body.raw,frame.substepSeconds)) {
            _physicsFailed.store(true,std::memory_order_release);return false;
        }
        _lastTarget=body.world;return true;
    }
}
