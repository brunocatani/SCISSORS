#include "ShotStumbles.h"
#include "ActiveRagdoll.h"
#include "ActorMovement.h"
#include <RE/Fallout.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <string_view>

namespace redux::stumbles {
    namespace {
        using namespace std::string_view_literals;
        constexpr float kUnitsPerMetre=70.0f;
        // Push per point of damage on the body, in metres per second, for a
        // ragdoll of kReferenceMass; a heavier body takes less. Game scale,
        // not a bullet's momentum: a 10mm pistol to the chest (49.5 damage
        // on the bench) gives 1.2 m/s, a stumble of about half a metre.
        constexpr float kSpeedPerDamage=0.024f,kReferenceMass=80.0f;
        // Share of a hit that reaches his balance, by the struck limb: an arm
        // swings on its shoulder, a head on its neck, a leg is knocked from
        // under him.
        constexpr float kArmShare=0.3f,kHeadShare=0.6f,kLegShare=0.8f;
        // The standing body: centre of mass this high over the feet, which
        // support it this far; it stops within v / w0.
        constexpr float kGravity=9.81f,kComHeight=1.0f,kSupportRadius=0.12f;
        // A push he stands against fades within this time; quick hits add up.
        constexpr float kStandSeconds=0.25f;
        // Stepping brakes the push this hard (m/s^2) until it is this slow.
        constexpr float kStepBrake=1.5f,kStopSpeed=0.15f;
        // The lead walks him the distance the push carried his body: at the
        // push's speed, or faster while he is behind (walking starts late,
        // and an idle first needs its bump: 0.4-0.9 s for held NPCs), up to
        // a run; done within kArrive of it.
        constexpr float kCatchUpRate=3.0f,kMaxLeadSpeed=3.0f,kArrive=0.05f;
        // Hits never knock him down (no fall after a number of shots);
        // a burst pushes him at most this fast, a
        // stumble of at most v^2 / 2a, about 1.3 m.
        constexpr float kMaxPushSpeed=2.0f;
        // Backstop: a stumble still walking this long after its last push
        // ends (logged). Braking from kMaxPushSpeed takes 1.2 s, an idle's
        // bump up to 0.9 s more.
        constexpr float kMaxStepSeconds=3.0f;
        constexpr float kLogPerSecond=6.0f,kLogBurst=12.0f;
        constexpr float kTraceSeconds=0.2f,kDegrees=57.2958f;

        float length(const RE::NiPoint3& v){return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);}
        float omega(){return std::sqrt(kGravity/kComHeight);}
        float share(const char* limb) {
            const std::string_view name=limb?limb:"";
            if(name.starts_with("LArm_"sv)||name.starts_with("RArm_"sv))return kArmShare;
            if(name.starts_with("Head"sv)||name.starts_with("Neck"sv))return kHeadShare;
            if(name.starts_with("LLeg_"sv)||name.starts_with("RLeg_"sv))return kLegShare;
            return 1.0f;
        }
        // FO4 heading: forward = (sin h, cos h).
        float headingOf(const RE::NiPoint3& v){return std::atan2(v.x,v.y);}
        // Update ran first in this callback and keeps only live actors with
        // the same 3D, so an owned pointer with the same form is a live actor.
        RE::Actor* owned(const void* pointer,std::uint32_t form) {
            if(!active_ragdoll::owns(pointer))return nullptr;
            auto* actor=static_cast<RE::Actor*>(const_cast<void*>(pointer));
            return actor->GetFormID()==form?actor:nullptr;
        }
        RE::Actor* loaded(const RE::ObjectRefHandle& handle,std::uint32_t form) {
            const auto object=handle.get();
            auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&actor->GetFormID()==form&&!actor->IsDeleted()?actor:nullptr;
        }
    }

    Runtime::Body* Runtime::find(const void* actor,std::uint32_t form) noexcept {
        for(auto& body:_bodies)if(body.actor==actor&&body.form==form)return &body;
        return nullptr;
    }
    void Runtime::end(Body& body,RE::Actor* actor,const char* why) noexcept {
        if(body.stepping) {
            movement::release(body.form,actor,movement::Owner::Stumble);
            const float moved=actor?length(RE::NiPoint3{actor->GetPosition().x-body.start.x,actor->GetPosition().y-body.start.y,0.0f}):0.0f;
            spdlog::info("Shot stumble ended: actor={:08X} stepped {:.0f}cm of {:.0f}cm in {:.0f}ms, peak {:.2f}m/s, {} pushes ({})",body.form,
                moved*100.0f/kUnitsPerMetre,length(body.owed)*100.0f,body.elapsed*1000.0f,body.peak,body.pushes,why);
        }
        body={};
    }

    void Runtime::push(RE::Actor* actor,const RE::NiPoint3& direction,float damage,const char* limb,float bodyMass) noexcept {
        RE::NiPoint3 along{direction.x,direction.y,0.0f};const float size=length(along);
        if(!actor||!(size>1.0e-3f)||!(damage>0.0f))return;
        along*=1.0f/size;
        auto* body=find(actor,actor->GetFormID());
        if(!body)for(auto& slot:_bodies)if(!slot.actor){slot={actor,actor->GetFormID(),actor->GetHandle()};body=&slot;break;}
        if(!body)return;
        const float mass=bodyMass>1.0f&&std::isfinite(bodyMass)?bodyMass:kReferenceMass;
        const float part=share(limb);
        const float added=damage*part*kSpeedPerDamage*kReferenceMass/mass;
        body->velocity+=along*added;++body->pushes;body->sincePush=0.0f;
        float speed=length(body->velocity);
        const bool capped=speed>kMaxPushSpeed;
        if(capped){body->velocity*=kMaxPushSpeed/speed;speed=kMaxPushSpeed;}
        body->peak=(std::max)(body->peak,speed);
        if(_logBudget>=1.0f) {
            _logBudget-=1.0f;
            spdlog::info("Shot stumble push: actor={:08X} limb={} damage={:.1f} share={:.1f} mass={:.0f}kg +{:.2f}m/s -> {:.2f}m/s{}, stops within {:.0f}cm (support {:.0f}cm){}",
                body->form,limb?limb:"",damage,part,mass,added,speed,capped?" (capped)":"",speed/omega()*100.0f,kSupportRadius*100.0f,body->stepping?", stepping":"");
        }
    }

    void Runtime::update(const ni::Frame& frame,bool enabled) noexcept {
        if(!enabled){clear();return;}
        if(frame.menuBlocked)return;
        const float delta=std::isfinite(frame.deltaSeconds)?std::clamp(frame.deltaSeconds,0.0f,0.1f):0.0f;
        _logBudget=(std::min)(kLogBurst,_logBudget+delta*kLogPerSecond);
        const float stepSpeed=kSupportRadius*omega();
        for(auto& body:_bodies) {
            if(!body.actor)continue;
            auto* actor=owned(body.actor,body.form);
            if(!actor){end(body,loaded(body.handle,body.form),"no longer an active ragdoll");continue;}
            const float speed=length(body.velocity);
            if(!body.stepping) {
                if(speed>stepSpeed&&!active_ragdoll::seated(actor)) {
                    body.stepping=true;body.elapsed=0.0f;body.facing=actor->data.angle.z;
                    const auto root=actor->GetPosition();body.start={root.x,root.y,0.0f};
                    body.sampled=body.start;body.sampleIn=0.0f;
                } else {
                    // He stands against it.
                    body.velocity*=std::exp(-delta/kStandSeconds);
                    if(length(body.velocity)<0.01f)body={};
                    continue;
                }
            }
            body.elapsed+=delta;body.sincePush+=delta;
            // The push carries his body on while the steps brake it.
            body.owed+=body.velocity*delta;
            if(speed>0.0f)body.velocity*=(std::max)(0.0f,speed-kStepBrake*delta)/speed;
            // How far he still has to walk along it.
            const auto root=actor->GetPosition();
            const RE::NiPoint3 moved{(root.x-body.start.x)/kUnitsPerMetre,(root.y-body.start.y)/kUnitsPerMetre,0.0f};
            const float owed=length(body.owed);
            const auto along=owed>1.0e-4f?body.owed*(1.0f/owed):RE::NiPoint3{};
            const float behind=owed-(moved.x*along.x+moved.y*along.y);
            if(speed<kStopSpeed&&behind<kArrive){end(body,actor,"caught himself");continue;}
            if(body.sincePush>kMaxStepSeconds){end(body,actor,"backstop: still walking at the time limit");continue;}
            const float walk=std::clamp((std::max)(speed,behind*kCatchUpRate),0.0f,kMaxLeadSpeed);
            const float heading=owed>1.0e-4f?headingOf(body.owed):headingOf(body.velocity);
            const float asked=behind>0.0f||speed>=kStopSpeed?walk*kUnitsPerMetre:0.0f;
            if(!movement::lead(actor,movement::Owner::Stumble,heading,asked,&body.facing)) {
                spdlog::info("Shot stumble of {:08X} not led: a hand holds him or he has no NPC movement controller",body.form);
                body={};continue;
            }
            // Evidence for what moves him: the lead's request against his
            // ground speed and direction, his controller's movement state
            // (8 = led) and hostility, a few times a second.
            if((body.sampleIn-=delta)<=0.0f&&_logBudget>=1.0f) {
                _logBudget-=1.0f;
                const float span=kTraceSeconds-body.sampleIn;
                const RE::NiPoint3 step{root.x-body.sampled.x,root.y-body.sampled.y,0.0f};
                const float ground=span>0.0f?length(step)/span:0.0f;
                spdlog::info("Shot stumble trace: actor={:08X} t={:.0f}ms asked={:.0f}u/s heading={:.0f}deg ground={:.0f}u/s moving={:.0f}deg facing={:.0f}deg behind={:.0f}cm state={} hostile={}",
                    body.form,body.elapsed*1000.0f,asked,heading*kDegrees,ground,length(step)>0.5f?headingOf(step)*kDegrees:0.0f,actor->data.angle.z*kDegrees,
                    behind*100.0f,movement::movementState(actor),actor->GetHostileToActor(RE::PlayerCharacter::GetSingleton()));
                body.sampled={root.x,root.y,0.0f};body.sampleIn=kTraceSeconds;
            }
        }
    }
    void Runtime::clear() noexcept {
        for(auto& body:_bodies)if(body.actor)end(body,loaded(body.handle,body.form),"stumbles off");
    }
}
