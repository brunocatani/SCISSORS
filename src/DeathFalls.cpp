#include "DeathFalls.h"
#include "DeathVoices.h"
#include "Decals.h"
#include <RE/Fallout.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>

namespace scissors::death_falls {
    namespace {
        namespace physics=havok::physics;
        using Vec=RE::NiPoint3;
        // Ragdoll bodies by their node's name; the spine nodes are upper case.
        constexpr const char* kPartNames[Runtime::kParts]{"COM","SPINE1","SPINE2","Chest","Neck","Head","RLeg_Thigh","LLeg_Thigh","RLeg_Calf","LLeg_Calf","RLeg_Foot","LLeg_Foot",
            "RArm_UpperArm","LArm_UpperArm","RArm_ForeArm1","LArm_ForeArm1","RArm_Hand","LArm_Hand"};
        // Each part's parent along the skeleton, for paired impulses.
        constexpr std::array<std::size_t,Runtime::kParts> kParent{Runtime::kParts,Runtime::Pelvis,Runtime::Spine1,Runtime::Spine2,Runtime::Chest,Runtime::Neck,
            Runtime::Pelvis,Runtime::Pelvis,Runtime::ThighR,Runtime::ThighL,Runtime::CalfR,Runtime::CalfL,
            Runtime::Chest,Runtime::Chest,Runtime::UpperR,Runtime::UpperL,Runtime::ForeR,Runtime::ForeL};
        constexpr float kGravity=9.81f;
        // A hit noticed before the death is confirmed, or a dead ragdoll that never turns up.
        constexpr float kUnconfirmedSeconds=0.5f,kWaitSeconds=1.0f;
        // The fall: how long the support lasts and how much of his weight it carries at first.
        constexpr float kFallSecondsMin=1.0f,kFallSecondsMax=1.5f,kSupportMin=0.7f,kSupportMax=0.9f;
        // Running deaths carry their speed into the ground (m/s).
        constexpr float kCatchSpeed=4.0f,kCatchRange=4.0f;
        // Torso over the feet: acceleration per metre off and per m/s, cap.
        constexpr float kUprightMin=0.5f,kUprightMax=0.8f,kUprightKp=30.0f,kUprightKd=7.0f,kUprightCap=15.0f;
        // Knees forward as the support fades (m/s^2).
        constexpr float kKneeStart=2.0f,kKneeEnd=14.0f;
        // Down: the pelvis this low over the ground the feet stood on.
        constexpr float kDownHeight=0.38f;
        // A hand on its way: acceleration per metre off and per m/s, cap. Bodies share the arm's weight.
        constexpr float kReachKp=70.0f,kReachKd=11.0f,kReachCap=70.0f;
        // How long after he is down the clutch and the spasms fade.
        constexpr float kDyingSecondsMin=2.0f,kDyingSecondsMax=5.0f;
        // The free hand braces toward the fall once he leans this far (radians).
        constexpr float kBraceLean=0.45f,kBraceFull=0.9f;
        // Spasms: time between them and the speed they give a limb.
        constexpr float kSpasmGapMin=0.2f,kSpasmGapMax=0.7f,kSpasmSpeedMin=0.8f,kSpasmSpeedMax=2.2f;
        // The killing hit: impulse per point of damage for a 4 kg body, by the square root of its mass, as a live hit but less.
        constexpr float kPushPerDamage=0.12f,kMinPush=1.0f,kMaxPush=8.0f,kReferenceMass=4.0f,kMaxScaledPush=20.0f;
        // Hit this hard, no fight at all; a head shot gets almost none.
        constexpr float kOverwhelmDamage=120.0f,kHeadFallSeconds=0.3f,kHeadSupport=0.3f;
        // A throw: the whole body this much faster along the hit than he was moving (m/s),
        // looked for this long into the fall, because it can arrive a few frames after the first.
        constexpr float kThrowSpeed=1.5f,kThrowSeconds=0.3f;
        constexpr float kWoundReach=0.45f,kTraceSeconds=0.1f;
        // The struggle: how long each kind of death fights (s) and how hard (share of full effort).
        constexpr float kLoudSecondsMin=6.0f,kLoudSecondsMax=14.0f,kQuietSecondsMin=3.0f,kQuietSecondsMax=7.0f,kLoudEffort=1.0f,kQuietEffort=0.65f;
        // Bouts of effort and the rests between them (s); rests grow as his life runs out. Below this life only twitches are left.
        constexpr float kBoutMin=0.7f,kBoutMax=1.8f,kRestMin=0.25f,kRestMax=0.9f,kTwitchLife=0.2f;
        // Muscle drives: acceleration per metre off and per m/s, cap (m/s^2), at full effort.
        constexpr float kLegKp=35.0f,kLegKd=7.0f,kLegCap=30.0f,kPedalKp=45.0f,kPedalCap=40.0f,kPedalPeriod=1.1f;
        constexpr float kHeadKp=35.0f,kHeadKd=7.0f,kHeadCap=30.0f,kRiseKp=20.0f,kRiseKd=6.0f,kRiseCap=12.0f;
        constexpr float kArmKp=60.0f,kArmKd=10.0f,kArmCap=50.0f,kCrawlPull=5.0f,kCrawlGrip=0.12f;
        enum class Action : std::uint8_t {Curl,Pedal,Rise,Roll,Crawl,Count};
        constexpr const char* kActions[]{"curl","pedal","rise","roll","crawl"};
        // How often each bout is chosen: loud deaths writhe and kick, quiet ones fight for breath.
        constexpr std::array<float,5> kLoudWeights{0.30f,0.25f,0.10f,0.20f,0.15f},kQuietWeights{0.25f,0.10f,0.35f,0.20f,0.10f};
        std::atomic<bool> tracing{};

        Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        Vec add(const Vec& a,const Vec& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        Vec mul(const Vec& a,float s){return {a.x*s,a.y*s,a.z*s};}
        float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        float length(const Vec& a){return std::sqrt(dot(a,a));}
        Vec cross(const Vec& a,const Vec& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        Vec unit(const Vec& a,const Vec& fallback){const float l=length(a);return l>1.0e-4f&&std::isfinite(l)?mul(a,1.0f/l):fallback;}
        Vec toVec(const physics::Vector4& v){return {v.x,v.y,v.z};}
        float unpackHalf(std::int16_t packed) {
            const auto bits=static_cast<std::uint32_t>(static_cast<std::uint16_t>(packed))<<16;
            float value{};std::memcpy(&value,&bits,sizeof(value));return value;
        }
        std::uint32_t nextRandom(std::uint32_t& state) {
            auto x=state?state:0x9E3779B9u;
            x^=x<<13;x^=x>>17;x^=x<<5;
            return state=x;
        }
        float between(std::uint32_t& state,float low,float high){return low+(high-low)*(static_cast<float>(nextRandom(state)&0xFFFF)/65535.0f);}
        bool arm(std::size_t part){return part>=Runtime::UpperR&&part<=Runtime::HandL;}
        bool rightSide(std::size_t part){return part==Runtime::UpperR||part==Runtime::ForeR||part==Runtime::HandR;}
        // What a hand can reach and would hold.
        bool clutchable(std::size_t part){return part<=Runtime::Neck||part==Runtime::ThighR||part==Runtime::ThighL||part==Runtime::UpperR||part==Runtime::UpperL||part==Runtime::ForeR||part==Runtime::ForeL;}
        struct Sample {Vec at{},velocity{};bool live{};};
    }

    void trace(bool on) noexcept {tracing.store(on,std::memory_order_relaxed);}
    Runtime::Fall* Runtime::find(std::uint32_t form) noexcept {
        for(auto& fall:_falls)if(fall.stage!=Stage::Free&&fall.form==form)return &fall;
        return nullptr;
    }
    Runtime::Fall* Runtime::claim(RE::ObjectRefHandle handle,std::uint32_t form) noexcept {
        if(auto* fall=find(form))return fall;
        for(auto& fall:_falls) {
            if(fall.stage!=Stage::Free)continue;
            fall={};fall.handle=handle;fall.form=form;fall.stage=Stage::Waiting;
            fall.random=form*2654435761u^static_cast<std::uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
            return &fall;
        }
        return nullptr;
    }
    void Runtime::died(RE::ObjectRefHandle handle,std::uint32_t form,const RE::NiPoint3& rootVelocity) noexcept {
        if(auto* fall=claim(handle,form)){fall->confirmed=true;fall->walked=rootVelocity;}
    }
    void Runtime::hit(RE::ObjectRefHandle handle,std::uint32_t form,const RE::NiPoint3& point,const RE::NiPoint3& direction,float damage) noexcept {
        auto* fall=claim(handle,form);
        if(!fall)return;
        fall->point=point;fall->direction=direction;fall->damage=(std::max)(fall->stage==Stage::Waiting?fall->damage:0.0f,damage);fall->hasHit=true;fall->pushed=false;
    }
    void Runtime::clear() noexcept {_falls={};}

    bool Runtime::collect(Services& api,Fall& fall,RE::NiAVObject* root) {
        std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t pending=1;
        std::size_t found=0;
        fall.bodies={};
        for(std::size_t cursor=0;cursor<pending&&found<kParts;++cursor) {
            auto* node=nodes[cursor];
            if(auto* collision=node->collisionObject.get();collision&&node->name.c_str()) {
                for(std::size_t part=0;part<kParts;++part) {
                    if(fall.bodies[part].present||_stricmp(node->name.c_str(),kPartNames[part])!=0)continue;
                    havok::BodySample sample{};
                    const auto id=api.havok.resolve(collision);
                    // hknp body flags: 2 dynamic, 4 keyframed.
                    if(id!=havok::kInvalidBody&&api.read(id,sample)&&(sample.flags&6)==2){fall.bodies[part].identity=sample.identity;fall.bodies[part].present=true;++found;}
                    break;
                }
            }
            if(auto* branch=node->IsNode()) {
                const auto& children=branch->GetRuntimeData().children;
                for(std::size_t i=0;i<children.size()&&pending<nodes.size();++i)
                    if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[pending++]=child;
            }
        }
        return fall.bodies[Pelvis].present&&fall.bodies[Chest].present&&fall.bodies[FootR].present&&fall.bodies[FootL].present;
    }

    void Runtime::update(Services& api,const ni::Frame& frame) {
        if(frame.menuBlocked)return;
        bool any=false;for(const auto& fall:_falls)any|=fall.stage!=Stage::Free;
        if(!any)return;
        if(!frame.worldReady||!api.havok.ready()||reinterpret_cast<std::uintptr_t>(api.havok.world())!=frame.world){clear();return;}
        const float delta=std::isfinite(frame.deltaSeconds)?std::clamp(frame.deltaSeconds,0.0f,0.05f):0.0f;
        if(delta<=0.0f)return;
        const float toHavok=api.havok.gameToHavok();

        // Start what is ready, outside the lock: a walk over his scene and body reads.
        for(auto& fall:_falls) {
            if(fall.stage!=Stage::Waiting)continue;
            fall.waited+=delta;
            if(!fall.confirmed&&fall.waited>kUnconfirmedSeconds){fall={};continue;}
            auto object=fall.handle.get();
            auto* actor=object?object->As<RE::Actor>():nullptr;
            if(!actor||actor->GetFormID()!=fall.form||actor->IsDeleted()||fall.waited>kWaitSeconds){fall={};continue;}
            auto* root=actor->Get3D();
            if(!fall.confirmed||!root||!actor->IsDead(false)||!collect(api,fall,root))continue;
            fall.root=reinterpret_cast<std::uintptr_t>(root);
            const float heading=actor->data.angle.z;fall.forward={std::sin(heading),std::cos(heading),0.0f};
            const float hold=Configuration::instance().tuning(config::Number::DeathSupport);
            fall.fallSeconds=between(fall.random,kFallSecondsMin,kFallSecondsMax)*hold;
            fall.support=(std::min)(between(fall.random,kSupportMin,kSupportMax)*hold,1.0f);
            fall.upright=(std::min)(between(fall.random,kUprightMin,kUprightMax)*hold,1.0f);
            fall.dyingSeconds=between(fall.random,kDyingSecondsMin,kDyingSecondsMax);
            fall.spasm=between(fall.random,0.0f,1.0f)<Configuration::instance().tuning(config::Number::DeathSpasmChance)?1.0f:0.0f;
            fall.nextSpasm=between(fall.random,kSpasmGapMin,kSpasmGapMax);
            fall.stage=Stage::Falling;
        }

        // A hand on him ends the fall: he is the player's to move, and these impulses would fight the hold.
        std::array<std::uint32_t,2> held{};
        if(api.grab)for(std::size_t i=0;i<held.size();++i) {
            rock::api::grab::HandInteractionState state{};
            if(api.grab->getHandInteractionState(api.owner,i==0?rock::api::Hand::Right:rock::api::Hand::Left,&state)==rock::api::Status::Ok&&
                (state.flags&static_cast<std::uint32_t>(rock::api::grab::HandInteractionFlag::Valid))&&state.phase==rock::api::grab::HandInteractionPhase::Holding)held[i]=state.targetFormId;
        }

        // Logged after the world lock is released.
        struct Line {std::uint32_t form{};const char* what{};const char* wound{};const char* hand{};float a{},b{},c{};};
        std::array<Line,8> lines{};std::size_t lineCount=0;
        struct Trace {std::uint32_t form{};float at{},pelvis{},chest{},lean{},fall{},speed{},mass{},whole{},alongShot{},limbs{};};
        std::array<Trace,8> traces{};std::size_t traceCount=0;
        const auto say=[&](const Fall& fall,const char* what,float a,float b,float c) {
            if(lineCount<lines.size())lines[lineCount++]={fall.form,what,fall.wound<kParts?kPartNames[fall.wound]:"none",fall.grip<kParts?kPartNames[fall.grip]:"none",a,b,c};
        };
        {
        physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
        if(!guard.active())return;
        const physics::Api bodies{api.havok.module(),api.havok.world()};
        for(auto& fall:_falls) {
            if(fall.stage!=Stage::Falling&&fall.stage!=Stage::Down)continue;
            if(fall.form==held[0]||fall.form==held[1]){say(fall,"ended: a hand holds him",fall.elapsed,0.0f,0.0f);fall={};continue;}
            auto object=fall.handle.get();
            auto* actor=object?object->As<RE::Actor>():nullptr;
            if(!actor||actor->GetFormID()!=fall.form||reinterpret_cast<std::uintptr_t>(actor->Get3D())!=fall.root||!actor->IsDead(false)){say(fall,"ended: the actor changed",fall.elapsed,0.0f,0.0f);fall={};continue;}
            // Read back by identity; a severed limb simply drops out.
            std::array<Sample,kParts> s{};
            float mass=0.0f;
            for(std::size_t part=0;part<kParts;++part) {
                auto& body=fall.bodies[part];
                if(!body.present)continue;
                const auto snapshot=physics::snapshotBodyDuringSafeEpoch(api.havok.world(),physics::BodyId{body.identity.body});
                const bool same=snapshot.valid&&snapshot.motion.valid&&snapshot.body.bodyId.value==body.identity.body&&snapshot.body.motionIndex==body.identity.motion&&
                    snapshot.body.shapeAddress==body.identity.shape&&snapshot.body.userDataAddress==body.identity.collisionObject&&(snapshot.body.flags&6)==2;
                if(!same){body.present=false;continue;}
                const float inverse=unpackHalf(snapshot.motion.packedInverseInertia[3]);
                body.mass=std::isfinite(inverse)&&inverse>0.0f?1.0f/inverse:0.0f;
                if(!(body.mass>0.0f)){body.present=false;continue;}
                s[part]={toVec(snapshot.motion.position),toVec(snapshot.motion.linearVelocity),true};
                mass+=body.mass;
            }
            if(!s[Pelvis].live||!s[Chest].live){say(fall,"ended: pelvis or chest gone",fall.elapsed,0.0f,0.0f);fall={};continue;}
            const auto push=[&](std::size_t part,const Vec& impulse) {
                if(part>=kParts||!s[part].live||!std::isfinite(length(impulse)))return;
                (void)bodies.applyImpulseAt(guard,physics::BodyId{fall.bodies[part].identity.body},{impulse.x,impulse.y,impulse.z,0.0f},{s[part].at.x,s[part].at.y,s[part].at.z,0.0f});
            };
            // Paired: the arm or leg moves against the body it hangs from, like a muscle.
            const auto paired=[&](std::size_t part,std::size_t against,const Vec& impulse){push(part,impulse);push(against,mul(impulse,-1.0f));};

            if(fall.elapsed==0.0f) {
                // Ground: where his feet stood when the fall began.
                fall.ground=(std::min)(s[FootR].live?s[FootR].at.z:s[Pelvis].at.z,s[FootL].live?s[FootL].at.z:s[Pelvis].at.z)-0.08f;
            }
            // The killing hit, and any hit after it.
            if(fall.hasHit) {
                const auto hit=mul(fall.point,toHavok);
                std::size_t nearest=kParts;float best=kWoundReach;
                for(std::size_t part=0;part<kParts;++part) {
                    if(!s[part].live)continue;
                    const float d=length(sub(hit,s[part].at));
                    if(d<best){best=d;nearest=part;}
                }
                const bool first=fall.wound==kParts;
                if(first) {
                    fall.wound=nearest<kParts?nearest:Chest;
                    if(fall.wound==Head||fall.wound==Neck){fall.fallSeconds=kHeadFallSeconds;fall.support*=kHeadSupport;fall.upright*=kHeadSupport;}
                    if(fall.damage>=kOverwhelmDamage)fall.support=0.0f;
                    if(fall.wound!=Head&&clutchable(fall.wound)&&between(fall.random,0.0f,1.0f)<Configuration::instance().tuning(config::Number::DeathClutchChance)) {
                        float nearestHand=1.0e6f;
                        for(const std::size_t hand:{std::size_t{HandR},std::size_t{HandL}}) {
                            if(!s[hand].live||(arm(fall.wound)&&rightSide(fall.wound)==rightSide(hand)))continue;
                            const float d=length(sub(s[hand].at,s[fall.wound].at));
                            if(d<nearestHand){nearestHand=d;fall.grip=hand;}
                        }
                    }
                    say(fall,"began",fall.damage,fall.support,fall.fallSeconds);
                }
                if(!fall.pushed&&nearest<kParts) {
                    const float strength=std::clamp(kPushPerDamage*fall.damage,kMinPush,kMaxPush);
                    const float magnitude=(std::min)(strength*std::sqrt(fall.bodies[nearest].mass/kReferenceMass),kMaxScaledPush);
                    auto impulse=mul(fall.direction,magnitude);
                    if(impulse.z<0.0f)impulse.z*=0.5f;
                    push(nearest,impulse);
                }
                fall.pushed=true;fall.hasHit=false;
            }
            fall.elapsed+=delta;
            const auto up=unit(sub(s[Chest].at,s[Pelvis].at),{0.0f,0.0f,1.0f});
            const float lean=std::acos(std::clamp(up.z,-1.0f,1.0f));
            const float t=std::clamp(fall.elapsed/(std::max)(fall.fallSeconds,0.05f),0.0f,1.0f);
            // The whole body's own speed, and the line of the last hit.
            Vec momentum{};
            for(std::size_t part=0;part<kParts;++part)if(s[part].live)momentum=add(momentum,mul(s[part].velocity,fall.bodies[part].mass));
            const Vec whole=mul(momentum,mass>0.0f?1.0f/mass:0.0f);
            const Vec hitLine=unit({fall.direction.x,fall.direction.y,0.0f},{});
            // Evidence under telemetry: how the support holds him up.
            if(tracing.load(std::memory_order_relaxed)&&(fall.nextTrace-=delta)<=0.0f) {
                fall.nextTrace=kTraceSeconds;
                // The fastest hand or foot against the pelvis: how much he moves on his own.
                float limbs=0.0f;
                for(const std::size_t end:{std::size_t{HandR},std::size_t{HandL},std::size_t{FootR},std::size_t{FootL}})
                    if(s[end].live)limbs=(std::max)(limbs,length(sub(s[end].velocity,s[Pelvis].velocity)));
                if(traceCount<traces.size())traces[traceCount++]={fall.form,fall.elapsed,s[Pelvis].at.z-fall.ground,s[Chest].at.z-fall.ground,lean,s[Pelvis].velocity.z,std::hypot(s[Pelvis].velocity.x,s[Pelvis].velocity.y),mass,
                    std::hypot(whole.x,whole.y),dot(whole,hitLine),limbs};
            }
            // See DeathFalls.h: most of a thrown body's speed goes back, the same on every body.
            if(!fall.throwTaken&&fall.wound<kParts&&fall.elapsed<kThrowSeconds&&fall.damage<kOverwhelmDamage) {
                const Vec walked=mul({fall.walked.x,fall.walked.y,0.0f},toHavok);
                const float thrown=dot(sub(whole,walked),hitLine);
                if(thrown>kThrowSpeed) {
                    const float taken=thrown*(1.0f-std::clamp(Configuration::instance().tuning(config::Number::DeathThrow),0.0f,1.0f));
                    for(std::size_t part=0;part<kParts;++part) {
                        if(!s[part].live)continue;
                        push(part,mul(hitLine,-taken*fall.bodies[part].mass));
                        s[part].velocity=add(s[part].velocity,mul(hitLine,-taken));
                    }
                    fall.throwTaken=true;
                    say(fall,"throw taken back",thrown,taken,fall.elapsed);
                }
            }

            if(fall.stage==Stage::Falling) {
                Vec feet{};float feetCount=0.0f;
                for(const std::size_t foot:{std::size_t{FootR},std::size_t{FootL}})if(s[foot].live){feet=add(feet,s[foot].at);feetCount+=1.0f;}
                if(feetCount>0.0f)feet=mul(feet,1.0f/feetCount);else feet=s[Pelvis].at;
                const float speed=std::hypot(s[Pelvis].velocity.x,s[Pelvis].velocity.y);
                const float help=1.0f-std::clamp((speed-kCatchSpeed)/kCatchRange,0.0f,1.0f);
                const float left=1.0f-t;
                // Support: of his weight, under the pelvis and chest.
                const float carry=fall.support*left*help*mass*kGravity*delta;
                push(Pelvis,{0.0f,0.0f,carry*0.6f});push(Chest,{0.0f,0.0f,carry*0.4f});
                // Over the feet.
                const auto uprightOf=[&](std::size_t part,float share) {
                    if(!s[part].live)return;
                    const float strength=fall.upright*left*help*share;
                    Vec accel{(feet.x-s[part].at.x)*kUprightKp-s[part].velocity.x*kUprightKd,(feet.y-s[part].at.y)*kUprightKp-s[part].velocity.y*kUprightKd,0.0f};
                    if(const float size=length(accel);size>kUprightCap)accel=mul(accel,kUprightCap/size);
                    push(part,mul(accel,strength*fall.bodies[part].mass*delta));
                };
                uprightOf(Chest,1.0f);uprightOf(Pelvis,0.7f);uprightOf(Spine2,0.7f);
                // Knees: forward as the support fades, against the pelvis and feet.
                if(fall.support>0.0f) {
                    const float accel=kKneeStart+(kKneeEnd-kKneeStart)*t;
                    const auto knee=[&](std::size_t thigh,std::size_t calf,std::size_t foot) {
                        if(!s[thigh].live||!s[calf].live)return;
                        const auto impulse=mul(fall.forward,accel*(fall.bodies[thigh].mass+fall.bodies[calf].mass)*delta);
                        push(calf,mul(impulse,0.5f));push(thigh,mul(impulse,0.5f));
                        push(Pelvis,mul(impulse,-0.6f));push(foot,mul(impulse,-0.4f));
                    };
                    knee(ThighR,CalfR,FootR);knee(ThighL,CalfL,FootL);
                }
            }
            // Each hand on the way somewhere carries its arm's weight, paid by the chest.
            const auto reach=[&](std::size_t hand,const Vec& target,const Vec& targetVelocity,std::size_t against,float strength) {
                if(!s[hand].live||!(strength>0.0f))return;
                const std::size_t fore=kParent[hand],upper=kParent[fore];
                float armMass=fall.bodies[hand].mass;
                for(const std::size_t part:{fore,upper})if(s[part].live)armMass+=fall.bodies[part].mass;
                Vec accel=sub(mul(sub(target,s[hand].at),kReachKp),mul(sub(s[hand].velocity,targetVelocity),kReachKd));
                if(const float size=length(accel);size>kReachCap)accel=mul(accel,kReachCap/size);
                paired(hand,against,mul(accel,strength*armMass*delta));
                for(const std::size_t part:{hand,fore,upper})if(s[part].live)paired(part,Chest,{0.0f,0.0f,strength*fall.bodies[part].mass*kGravity*delta});
            };
            const float fade=fall.stage==Stage::Down?1.0f-std::clamp((fall.elapsed-fall.downAt)/fall.dyingSeconds,0.0f,1.0f):1.0f;
            if(fall.grip<kParts&&fall.wound<kParts&&s[fall.wound].live)
                reach(fall.grip,s[fall.wound].at,s[fall.wound].velocity,fall.wound,fade);
            if(fall.stage==Stage::Falling&&fall.support>0.0f&&lean>kBraceLean) {
                const float strength=std::clamp((lean-kBraceLean)/(kBraceFull-kBraceLean),0.0f,1.0f);
                const auto fallsTo=unit({s[Chest].at.x-s[Pelvis].at.x,s[Chest].at.y-s[Pelvis].at.y,0.0f},fall.forward);
                for(const std::size_t hand:{std::size_t{HandR},std::size_t{HandL}}) {
                    if(hand==fall.grip)continue;
                    const float side=rightSide(hand)?1.0f:-1.0f;
                    const Vec across{fallsTo.y*side,-fallsTo.x*side,0.0f};
                    const auto target=add(add(s[Chest].at,mul(fallsTo,0.35f)),add(mul(across,0.2f),{0.0f,0.0f,-0.25f}));
                    reach(hand,target,s[Chest].velocity,Chest,strength);
                }
            }
            if(fall.stage==Stage::Falling) {
                const bool low=s[Pelvis].at.z-fall.ground<kDownHeight;
                if(low||t>=1.0f) {
                    fall.stage=Stage::Down;fall.downAt=fall.elapsed;
                    say(fall,low?"down":"support gone",fall.elapsed,s[Pelvis].at.z-fall.ground,lean);
                    // How he dies decides whether and how long he fights it (DeathFalls.h).
                    using death_voices::Voice;
                    auto voice=death_voices::verdict(fall.form);
                    if(voice==Voice::Undecided) {
                        voice=fall.damage>=kOverwhelmDamage||fall.wound==Head?Voice::Silent:
                            fall.wound==Neck||fall.wound==Chest||fall.wound==Spine2?Voice::Quiet:Voice::Loud;
                    }
                    fall.voice=static_cast<std::uint8_t>(voice);
                    const bool loud=voice==Voice::Loud;
                    fall.fights=fall.spasm>0.0f&&(loud||voice==Voice::Quiet)?(loud?kLoudEffort:kQuietEffort):0.0f;
                    if(fall.fights>0.0f) {
                        fall.dyingSeconds=loud?between(fall.random,kLoudSecondsMin,kLoudSecondsMax):between(fall.random,kQuietSecondsMin,kQuietSecondsMax);
                        fall.rest=between(fall.random,0.1f,0.5f);
                        say(fall,loud?"fights death (loud)":"fights death (quiet)",fall.dyingSeconds,fall.fights,static_cast<float>(voice));
                    }
                }
            } else {
                if(fade<=0.0f){say(fall,"still",fall.elapsed,s[Pelvis].at.z-fall.ground,lean);fall={};continue;}
                const float life=fade;
                if(fall.fights>0.0f&&life>kTwitchLife) {
                    // His own frame: along the spine, his right, his belly, and toward his head along the ground.
                    const Vec Z{0.0f,0.0f,1.0f};
                    const Vec spine=unit(sub(s[Chest].at,s[Pelvis].at),Z);
                    const Vec fallback=unit(cross(spine,Z),{1.0f,0.0f,0.0f});
                    Vec across=fallback;
                    if(s[UpperR].live&&s[UpperL].live)across=sub(s[UpperR].at,s[UpperL].at);
                    else if(s[ThighR].live&&s[ThighL].live)across=sub(s[ThighR].at,s[ThighL].at);
                    const Vec right=unit(sub(across,mul(spine,dot(across,spine))),fallback);
                    const Vec front=cross(spine,right);
                    const Vec ahead=unit({spine.x,spine.y,0.0f},fall.forward);
                    const Vec& P=s[Pelvis].at;const Vec& C=s[Chest].at;
                    const auto massOf=[&](std::size_t part){return part<kParts&&s[part].live?fall.bodies[part].mass:0.0f;};
                    const auto chainOf=[&](std::size_t end){return massOf(end)+massOf(kParent[end])+0.5f*massOf(kParent[kParent[end]]);};
                    // A muscle: pulls a part toward a target, damped against what it hangs from, paid by it.
                    const auto drive=[&](std::size_t part,const Vec& target,std::size_t against,float carried,float kp,float kd,float cap,float strength) {
                        if(part>=kParts||against>=kParts||!s[part].live||!s[against].live||!(strength>0.0f)||!(carried>0.0f))return;
                        Vec accel=sub(mul(sub(target,s[part].at),kp),mul(sub(s[part].velocity,s[against].velocity),kd));
                        if(const float size=length(accel);size>cap)accel=mul(accel,cap/size);
                        paired(part,against,mul(accel,strength*carried*delta));
                    };
                    // A raised part's weight, carried by what it hangs from.
                    const auto lift=[&](std::size_t part,std::size_t against,float strength) {
                        if(part<kParts&&against<kParts&&s[part].live&&s[against].live)paired(part,against,{0.0f,0.0f,strength*fall.bodies[part].mass*kGravity*delta});
                    };
                    const auto liftArm=[&](std::size_t hand,float strength){for(std::size_t p=hand,i=0;i<3&&p<kParts;++i,p=kParent[p])lift(p,Chest,strength);};
                    if(fall.boutLeft<=0.0f&&(fall.rest-=delta)<=0.0f) {
                        const auto& weights=static_cast<death_voices::Voice>(fall.voice)==death_voices::Voice::Loud?kLoudWeights:kQuietWeights;
                        float pick=between(fall.random,0.0f,1.0f);std::size_t chosen=0;
                        for(;chosen+1<weights.size()&&pick>weights[chosen];++chosen)pick-=weights[chosen];
                        fall.action=static_cast<std::uint8_t>(chosen);
                        fall.boutLength=fall.boutLeft=between(fall.random,kBoutMin,kBoutMax);
                        fall.side=between(fall.random,0.0f,1.0f)<0.5f?-1.0f:1.0f;
                        fall.phase=0.0f;fall.pulling=false;
                        fall.crawlHand=fall.grip==HandR?HandL:fall.grip==HandL?HandR:fall.side>0.0f?HandR:HandL;
                        if(tracing.load(std::memory_order_relaxed))say(fall,kActions[chosen],fall.boutLength,life,fall.fights);
                    }
                    if(fall.boutLeft>0.0f) {
                        fall.boutLeft-=delta;fall.phase+=delta;
                        const float envelope=std::sin(3.14159265f*std::clamp(1.0f-fall.boutLeft/fall.boutLength,0.0f,1.0f));
                        const float effort=fall.fights*std::sqrt(life)*envelope;
                        struct Leg {std::size_t thigh,calf,foot;float sign;};
                        constexpr std::array<Leg,2> legs{Leg{ThighR,CalfR,FootR,1.0f},Leg{ThighL,CalfL,FootL,-1.0f}};
                        switch(static_cast<Action>(fall.action)) {
                        case Action::Curl:
                            // Knees drawn up to the belly, head down over it.
                            for(const auto& leg:legs) {
                                drive(leg.calf,add(P,add(mul(front,0.40f),add(mul(spine,0.05f),mul(right,0.12f*leg.sign)))),Pelvis,massOf(leg.calf)+massOf(leg.foot),kLegKp,kLegKd,kLegCap,effort);
                                drive(leg.foot,add(P,add(mul(front,0.22f),add(mul(spine,-0.30f),mul(right,0.12f*leg.sign)))),Pelvis,massOf(leg.foot),kLegKp,kLegKd,kLegCap,effort*0.6f);
                            }
                            drive(Head,add(C,add(mul(spine,0.18f),mul(front,0.15f))),Chest,massOf(Head),kHeadKp,kHeadKd,kHeadCap,effort*0.5f);
                            break;
                        case Action::Pedal:
                            // The legs kick out and draw back in turn.
                            for(const auto& leg:legs) {
                                const float bend=0.5f+0.5f*std::sin(6.2831853f/kPedalPeriod*fall.phase+(leg.sign>0.0f?0.0f:3.14159265f));
                                const Vec out=add(P,add(mul(spine,-0.85f),add(mul(front,0.05f),mul(right,0.12f*leg.sign))));
                                const Vec in=add(P,add(mul(front,0.35f),add(mul(spine,-0.30f),mul(right,0.12f*leg.sign))));
                                drive(leg.foot,add(out,mul(sub(in,out),bend)),Pelvis,chainOf(leg.foot),kPedalKp,kLegKd,kPedalCap,effort);
                            }
                            break;
                        case Action::Rise:
                            // Chest and head up, the free hands propped under the shoulders.
                            drive(Chest,add(P,add(mul(Z,0.35f),mul(ahead,0.22f))),Pelvis,massOf(Chest)+massOf(Spine2)+massOf(Neck)+massOf(Head),kRiseKp,kRiseKd,kRiseCap,effort*0.6f);
                            drive(Head,add(C,add(mul(Z,0.22f),mul(ahead,0.10f))),Chest,massOf(Head),kHeadKp,kHeadKd,kHeadCap,effort);
                            lift(Head,Chest,effort);
                            for(const std::size_t hand:{std::size_t{HandR},std::size_t{HandL}}) {
                                if(hand==fall.grip)continue;
                                const std::size_t upper=kParent[kParent[hand]];
                                if(!s[upper].live)continue;
                                drive(hand,add(s[upper].at,add(mul(Z,-0.35f),add(mul(right,0.10f*(rightSide(hand)?1.0f:-1.0f)),mul(ahead,0.05f)))),Chest,chainOf(hand),kArmKp,kArmKd,kArmCap,effort*0.8f);
                            }
                            break;
                        case Action::Roll: {
                            // The far knee and hand cross over, and his weight follows them onto his side.
                            const auto& leg=fall.side>0.0f?legs[1]:legs[0];
                            drive(leg.calf,add(P,add(mul(front,0.35f),add(mul(right,0.25f*fall.side),mul(Z,0.10f)))),Pelvis,massOf(leg.calf)+massOf(leg.foot),kLegKp,kLegKd,kLegCap,effort);
                            lift(leg.calf,Pelvis,effort*0.5f);
                            const std::size_t hand=fall.side>0.0f?HandL:HandR;
                            if(hand!=fall.grip) {
                                drive(hand,add(C,add(mul(right,0.30f*fall.side),add(mul(front,0.18f),mul(Z,0.05f)))),Chest,chainOf(hand),kArmKp,kArmKd,kArmCap,effort);
                                liftArm(hand,effort);
                            }
                            break;
                        }
                        case Action::Crawl: {
                            // One hand reaches out along the ground ahead of him, plants and drags him toward it.
                            const std::size_t hand=fall.crawlHand;
                            const std::size_t upper=hand<kParts?kParent[kParent[hand]]:kParts;
                            if(hand==fall.grip||hand>=kParts||!s[hand].live||!s[upper].live)break;
                            if(!fall.pulling) {
                                Vec target=add(s[upper].at,add(mul(ahead,0.55f),mul(right,0.10f*(rightSide(hand)?1.0f:-1.0f))));
                                target.z=fall.ground+0.08f;
                                drive(hand,target,Chest,chainOf(hand),kArmKp,kArmKd,kArmCap,effort);
                                liftArm(hand,effort*0.7f);
                                if(length(sub(s[hand].at,target))<kCrawlGrip||fall.phase>0.5f*fall.boutLength)fall.pulling=true;
                            } else {
                                const Vec toward=unit({s[hand].at.x-C.x,s[hand].at.y-C.y,0.0f},ahead);
                                paired(Chest,hand,mul(add(toward,{0.0f,0.0f,0.3f}),kCrawlPull*effort*(massOf(Chest)+massOf(Spine2)+massOf(Spine1))*delta));
                            }
                            break;
                        }
                        default:break;
                        }
                        if(fall.boutLeft<=0.0f)fall.rest=between(fall.random,kRestMin,kRestMax)/(std::max)(life,0.3f);
                    }
                }
                // Spasms: a limb kicks against what it hangs from, fading; after a struggle, only his last twitches.
                else if(fall.spasm>0.0f&&fall.fights>0.0f&&(fall.nextSpasm-=delta)<=0.0f) {
                    fall.nextSpasm=between(fall.random,kSpasmGapMin,kSpasmGapMax)/(std::max)(fade,0.3f);
                    constexpr std::array<std::size_t,10> kLimbs{HandR,HandL,ForeR,ForeL,FootR,FootL,CalfR,CalfL,ThighR,ThighL};
                    const auto limb=kLimbs[nextRandom(fall.random)%kLimbs.size()];
                    if(s[limb].live&&s[kParent[limb]].live) {
                        const auto kick=unit({between(fall.random,-1.0f,1.0f),between(fall.random,-1.0f,1.0f),between(fall.random,0.2f,1.0f)},{0.0f,0.0f,1.0f});
                        paired(limb,kParent[limb],mul(kick,between(fall.random,kSpasmSpeedMin,kSpasmSpeedMax)*fade*fall.bodies[limb].mass));
                    }
                }
            }
        }
        }
        for(std::size_t i=0;i<traceCount;++i)
            spdlog::info("Death fall trace: actor={:08X} t={:.2f} pelvis={:.2f}m chest={:.2f}m lean={:.0f}deg falling={:.2f}m/s across={:.2f}m/s whole={:.2f}m/s alongShot={:.2f}m/s mass={:.0f}kg limbs={:.2f}m/s",traces[i].form,traces[i].at,traces[i].pelvis,traces[i].chest,traces[i].lean*57.2958f,traces[i].fall,traces[i].speed,traces[i].whole,traces[i].alongShot,traces[i].mass,traces[i].limbs);
        for(std::size_t i=0;i<lineCount;++i)
            spdlog::info("Death fall {}: actor={:08X} wound={} hand={} ({:.2f} {:.2f} {:.2f})",lines[i].what,lines[i].form,lines[i].wound,lines[i].hand,lines[i].a,lines[i].b,lines[i].c);
    }
}
