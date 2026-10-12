#include "BladePenetration.h"
#include <RE/Bethesda/Actor.h>
#include <chrono>
#include <spdlog/spdlog.h>

namespace redux {
    namespace {
        std::uint64_t milliseconds(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
    }
    bool BladePenetration::resolve(Services& api,const ni::WeaponFrame& frame,blade::Blade& result) {
        result={};
        if(_generation!=frame.generation) {
            _generation=frame.generation;_source=ni::kInvalidBody;_sourceTip={};_unavailable=false;
            const auto family=blade::family(frame.form);if(family==blade::Family::None)return false;
            std::array<ni::WeaponSource,ni::kMaxWeaponSources> sources{};std::uint32_t count=0;
            if(api.native->copyWeaponSources(api.owner,sources.data(),static_cast<std::uint32_t>(sources.size()),&count)!=Status::Ok)return false;
            constexpr rock::api::Point3 direction{0,1,0};
            for(std::uint32_t i=0;i<count;++i) {
                const auto* profile=blade::sourceProfile(family,sources[i].name);if(!profile)continue;
                ni::SourceGeometry geometry{};
                if(api.native->getSourceGeometry(api.owner,sources[i].body,&direction,&geometry)!=Status::Ok||!geometry.valid||
                    geometry.generation!=frame.generation||!geometry.triangleCount||!geometry.boundsLocal.valid||
                    !blade::matchesSourceBounds(*profile,fromApi(geometry.boundsLocal.min),fromApi(geometry.boundsLocal.max)))continue;
                if(_source!=ni::kInvalidBody){_source=ni::kInvalidBody;break;}
                _source=sources[i].body;_sourceTip=fromApi(geometry.supportPointLocal);
            }
            spdlog::info("BLADE profile: form={:08X} generation={:016X} supported={} source={}",frame.form,frame.generation,_source!=ni::kInvalidBody,_source);
        }
        if(_source==ni::kInvalidBody)return false;
        ni::SourceGeometry geometry{};
        if(api.native->getSourceGeometry(api.owner,_source,nullptr,&geometry)!=Status::Ok||!geometry.valid||geometry.generation!=frame.generation)return false;
        const auto source=fromApi(geometry.sourceInWeapon);
        result.tipLocal=math::localPointToWorld(source,_sourceTip);
        result.valid=physics_math::isFinitePoint(result.tipLocal)&&blade::normalized(math::localVectorToWorld(source,RE::NiPoint3{0,1,0}),result.axisLocal);
        return result.valid;
    }
    bool BladePenetration::target(Services& api,RE::NiTransform& pose) {
        ni::BodySnapshot snapshot{};
        if(!_contact.valid||_contact.world!=_world||!api.read(_contact.target.body,snapshot)||snapshot.identity!=_contact.target||(snapshot.filter&0x7F)!=33)return false;
        pose=fromApi(snapshot.world);return true;
    }
    void BladePenetration::contact(Services& api,const ni::Contact& event) {
        if(!_blade.valid||event.frame.world!=_world||event.weapon!=_weapon||event.targetLayer!=33||!physics_math::isFinitePoint(fromApi(event.pointWorld)))return;
        ni::BodySnapshot targetBody{};
        if(!api.read(event.target,targetBody))return;
        Contact contact{};contact.valid=true;contact.world=_world;contact.generation=_generation;contact.weapon=_weapon;
        contact.milliseconds=milliseconds();contact.target=targetBody.identity;
        contact.pointLocal=math::worldPointToLocal(fromApi(targetBody.world),fromApi(event.pointWorld));
        _contacts.publish(contact);
    }
    void BladePenetration::release(Services& api,const char* reason) {
        if(_slider){api.native->destroySlider(api.owner,_slider);_slider=0;spdlog::info("BLADE released: target={} reason={}",_contact.target.body,reason);}
        _depth=0;
        if(_pair){api.native->clearWeaponContactExclusion(api.owner);_pair=false;}
        _contact={};_contacts.clear();_physicsFailed.store(false,std::memory_order_release);
    }
    void BladePenetration::retire(Services& api) {
        release(api,"weapon-retired");_anchor.retire(api);_blade={};_world=0;_generation=0;
        _source=_weapon=ni::kInvalidBody;_unavailable=false;
    }
    void BladePenetration::update(Services& api,const ni::WeaponFrame& frame,ni::WeaponCommand& output) {
        const auto requestRetire=[&](const char* reason){spdlog::warn("BLADE retirement requested: {}",reason);output.result=ni::DriveResult::RetireWeapon;};
        if(!api.settings.penetration||!api.settings.collision) {
            if(_slider){requestRetire("disabled");return;}
            if(_blade.valid||_anchor.valid())retire(api);return;
        }
        if(_generation==frame.generation&&_source==ni::kInvalidBody&&!_slider)return;
        blade::Blade next{};const bool supported=resolve(api,frame,next);const bool active=_slider!=0;
        if(!supported&&!_blade.valid&&!active)return;
        std::uint32_t ownsPair=0;
        if(active)api.native->hasWeaponContactExclusion(api.owner,&_contact.target,&ownsPair);
        if(active&&(frame.frame.world!=_world||!supported||frame.supportOwnsPose||_physicsFailed.load(std::memory_order_acquire)||!ownsPair||
            blade::dot(next.axisLocal,_blade.axisLocal)<0.999f||blade::dot(blade::difference(next.tipLocal,_blade.tipLocal),blade::difference(next.tipLocal,_blade.tipLocal))>0.01f)) {
            requestRetire("source-or-target-invalid");return;
        }
        _blade=next;_world=frame.frame.world;_weapon=frame.body;_scale=frame.requestedWeapon.scale;_center=fromApi(frame.centerWeaponLocal);
        if(!_blade.valid||frame.supportOwnsPose||_unavailable)return;
        const float depth=frame.primaryGripValid?blade::maximumDepth(_blade,fromApi(frame.primaryGripLocal),_scale,frame.frame.havokToGame):0;
        if(depth<=0){if(active)requestRetire("grip-depth-unavailable");return;}
        const float extent=(std::max)(depth,blade::kWithdrawalClearanceGame+1);
        if(active&&depth!=_depth) {
            if(api.native->setSliderLimits(api.owner,_slider,-extent,extent)!=Status::Ok){requestRetire("slider-limits-unavailable");return;}
            api.native->activateWeapon(api.owner);
        }
        _depth=depth;
        ni::BodySnapshot weaponBody{};
        if(!api.read(_weapon,weaponBody)){if(active)requestRetire("weapon-body-unavailable");return;}
        const auto physical=blade::weaponFromBody(fromApi(weaponBody.world),_center,_scale);
        const auto requested=fromApi(frame.requestedWeapon);RE::NiTransform targetPose{};
        if(!active) {
            Contact candidate{};const auto now=milliseconds();
            if(!_contacts.read(candidate)||!candidate.valid||candidate.world!=_world||candidate.generation!=_generation||candidate.weapon!=_weapon||
                now<candidate.milliseconds||now-candidate.milliseconds>100)return;
            _contact=candidate;if(!target(api,targetPose))return;
            std::uintptr_t nativeReference=0;
            if(api.native->resolveBodyReference(api.owner,_contact.target.body,&nativeReference)!=Status::Ok)return;
            auto* reference=reinterpret_cast<RE::TESObjectREFR*>(nativeReference);
            if(!reference||reference->GetFormType()!=RE::ENUM_FORM_ID::kACHR||reference==RE::PlayerCharacter::GetSingleton())return;
            const auto point=math::localPointToWorld(targetPose,candidate.pointLocal);
            if(!blade::evaluateEntry(_blade,physical,requested,point).accepted)return;
            _unavailable=true;
            if(!_anchor.valid()) {
                ni::BodyCreate create{};create.privateAnchor=1;create.poseBasis=ni::PoseBasis::BodyStoredAxes;create.pose=toApi(targetPose);
                std::snprintf(create.name,sizeof(create.name),"SCISSORS_Redux_BladeGuide");
                if(!_anchor.create(api,create)){spdlog::warn("BLADE guide creation unavailable");return;}
            }
            if(!_anchor.place(api,targetPose)){spdlog::warn("BLADE guide placement failed");return;}
            ni::BodySnapshot anchorPose{};
            if(!api.read(_anchor.id,anchorPose)||physics_math::translationDeltaGameUnits(targetPose,fromApi(anchorPose.world))>0.05f||
                physics_math::rotationDeltaDegrees(targetPose,fromApi(anchorPose.world))>0.5f){spdlog::warn("BLADE guide readback mismatch");return;}
            RE::NiPoint3 axis{};if(!blade::axisWorld(_blade,physical,axis))return;
            ni::SliderCreate slider{};slider.bodyA=_weapon;slider.anchor=_anchor.resource;
            slider.bodyWorld=weaponBody.world;slider.anchorWorld=toApi(targetPose);
            slider.pivotWorld=toApi(math::localPointToWorld(physical,_blade.tipLocal));slider.axisWorld=toApi(axis);
            slider.minimumGame=-extent;slider.maximumGame=extent;
            if(api.native->createSlider(api.owner,&slider,&_slider)!=Status::Ok){spdlog::warn("BLADE slider creation unavailable");return;}
            if(api.native->setWeaponContactExclusion(api.owner,&_contact.target)!=Status::Ok){release(api,"pair-unavailable");return;}
            _pair=true;_entry=math::composeTransforms(math::invertTransform(targetPose),physical);_lastTarget=targetPose;
            _physicsFailed.store(false,std::memory_order_release);_unavailable=false;api.native->activateWeapon(api.owner);
            spdlog::info("BLADE entered: weapon={} target={} maximumDepth={}gu",_weapon,_contact.target.body,depth);
        } else if(!target(api,targetPose)){requestRetire("target-lost");return;}
        const auto command=blade::guide(_blade,_entry,targetPose,requested,depth);
        const auto actual=blade::guide(_blade,_entry,targetPose,physical,depth);
        if(!command.valid||!actual.valid){requestRetire("invalid-guide");return;}
        if(blade::withdrawn(command.requestedDepth,actual.requestedDepth)){release(api,"withdrawn");return;}
        if(physics_math::translationDeltaGameUnits(requested,physical)>frame.recoveryDistanceGame){requestRetire("tracking-discontinuity");return;}
        output.result=ni::DriveResult::Controlled;output.requestedWeapon=toApi(command.weaponWorld);output.presentation=toApi(physical);
    }
    bool BladePenetration::step(Services& api,const ni::Frame& frame) {
        if(!_slider)return true;
        RE::NiTransform pose{};
        if(_physicsFailed.load(std::memory_order_acquire)||frame.world!=_world||!target(api,pose)||!frame.timingValid||frame.timingFallback||
            !std::isfinite(frame.substepSeconds)||frame.substepSeconds<=0.000001f||frame.substepSeconds>0.25f||
            physics_math::translationDeltaGameUnits(_lastTarget,pose)>physics_math::kDivergenceTeleportDistanceGameUnits||
            physics_math::rotationDeltaDegrees(_lastTarget,pose)>90||!_anchor.drive(api,toApi(pose),frame.substepSeconds)) {
            _physicsFailed.store(true,std::memory_order_release);return false;
        }
        _lastTarget=pose;return true;
    }
}
