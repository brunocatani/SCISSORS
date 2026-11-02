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
        // Faster than this no step catches him: he falls.
        constexpr float kFallSpeed=2.6f;
        // Backstop: a stumble still walking this long after its last push
        // ends (logged). Braking from kFallSpeed takes 1.6 s, an idle's bump
        // up to 0.9 s more.
        constexpr float kMaxStepSeconds=3.0f;
        // Backstop: a knocked-down actor the engine has not taken by then
        // (still an active ragdoll) can be pushed again (logged).
        constexpr float kFallenSeconds=2.0f;
        constexpr float kLogPerSecond=4.0f,kLogBurst=8.0f;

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
        if(!body||body->fallen)return;
        const float mass=bodyMass>1.0f&&std::isfinite(bodyMass)?bodyMass:kReferenceMass;
        const float part=share(limb);
        const float added=damage*part*kSpeedPerDamage*kReferenceMass/mass;
        body->velocity+=along*added;++body->pushes;body->sincePush=0.0f;
        const float speed=length(body->velocity);
        body->peak=(std::max)(body->peak,speed);
        const bool falls=speed>kFallSpeed;
        if(_logBudget>=1.0f||falls) {
            _logBudget=(std::max)(0.0f,_logBudget-1.0f);
            spdlog::info("Shot stumble push: actor={:08X} limb={} damage={:.1f} share={:.1f} mass={:.0f}kg +{:.2f}m/s -> {:.2f}m/s, stops within {:.0f}cm (support {:.0f}cm){}",
                body->form,limb?limb:"",damage,part,mass,added,speed,speed/omega()*100.0f,kSupportRadius*100.0f,falls?", falls":body->stepping?", stepping":"");
        }
        if(!falls)return;
        // No step catches him: the native knockdown, pushed from behind the motion.
        const auto self=actor->GetPosition();const auto away=body->velocity*(1.0f/speed);
        const RE::NiPoint3 from{self.x-away.x*100.0f,self.y-away.y*100.0f,self.z};
        const float force=std::clamp((speed-kFallSpeed)*2.0f+1.0f,1.0f,4.0f);
        if(body->stepping){movement::release(body->form,actor,movement::Owner::Stumble);body->stepping=false;}
        const bool knocked=movement::knockDown(actor,from,force);
        spdlog::info("Shot stumble fall: actor={:08X} at {:.2f}m/s after {} pushes, knockdown force={:.1f}{}",body->form,speed,body->pushes,force,knocked?"":" (no process: not knocked)");
        if(!knocked){*body={};return;}
        body->fallen=true;body->elapsed=0.0f;body->velocity={};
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
            if(body.fallen) {
                // The knockdown's native ragdoll hands him back: done.
                if(!actor){body={};continue;}
                if((body.elapsed+=delta)>kFallenSeconds){spdlog::info("Shot stumble: {:08X} still an active ragdoll {:.0f}s after his knockdown (backstop: pushes count again)",body.form,kFallenSeconds);body={};}
                continue;
            }
            if(!actor){end(body,loaded(body.handle,body.form),"no longer an active ragdoll");continue;}
            const float speed=length(body.velocity);
            if(!body.stepping) {
                if(speed>stepSpeed&&!active_ragdoll::seated(actor)) {
                    body.stepping=true;body.elapsed=0.0f;body.facing=actor->data.angle.z;
                    const auto root=actor->GetPosition();body.start={root.x,root.y,0.0f};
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
            if(!movement::lead(actor,movement::Owner::Stumble,heading,behind>0.0f||speed>=kStopSpeed?walk*kUnitsPerMetre:0.0f,&body.facing)) {
                spdlog::info("Shot stumble of {:08X} not led: a hand holds him or he has no NPC movement controller",body.form);
                body={};continue;
            }
        }
    }
    void Runtime::clear() noexcept {
        for(auto& body:_bodies)if(body.actor)end(body,loaded(body.handle,body.form),"stumbles off");
    }
}
