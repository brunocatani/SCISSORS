#include "ShotStumbles.h"
#include "ActiveRagdoll.h"
#include "Decals.h"
#include <RE/Fallout.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string_view>

namespace scissors::stumbles {
    namespace {
        using namespace std::string_view_literals;
        constexpr float kUnitsPerMetre=70.0f;
        // Push per point of damage on the body, in metres per second, for a
        // ragdoll of kReferenceMass; a heavier body takes less. Game scale,
        // not a bullet's momentum: a 10mm pistol to the chest (49.5 damage
        // on the bench) gives 1.2 m/s, a stagger of about 40 cm.
        constexpr float kSpeedPerDamage=0.024f,kReferenceMass=80.0f;
        // Share of a hit that reaches his balance, by the struck limb: an arm
        // swings on its shoulder, a head on its neck, a leg is knocked from
        // under him.
        constexpr float kArmShare=0.3f,kHeadShare=0.6f,kLegShare=0.8f;
        // A smaller push only jolts the struck limb; a burst pushes him at
        // most this fast (no fall, however many hits).
        constexpr float kMinPushGame=0.12f*kUnitsPerMetre,kMaxPushGame=2.0f*kUnitsPerMetre;
        // The body brakes this hard while his feet catch it: a push of v
        // carries it v^2 / 2a (1.2 m/s: 38 cm in 0.6 s; 2 m/s: 1.05 m).
        constexpr float kBrakeGame=1.9f*kUnitsPerMetre;
        // Support: the line between the ankles, moved forward to the middle
        // of the feet, this wide. A step starts when the body's stopping
        // place lies this far outside it.
        constexpr float kFootForwardGame=4.0f,kSupportRadiusGame=7.0f,kStepMarginGame=2.0f;
        // Stepping: the swing foot lands where the body will be, this share
        // of the way on to where it stops, in his stance, never across the
        // other foot, within reach; feet rest at least kMinWidthGame apart.
        // A fighter's wide stance stays his: squeezing it to a standing width
        // took a 56 cm step on a 0.26 m/s push that moved him 3 cm.
        constexpr float kLeadShare=0.6f,kMinWidthGame=7.0f,kMaxStepGame=45.0f;
        // Faster than this when struck, his feet are mid-stride, not a stance: he
        // settles into a plain one of this width. A stride taken as his stance had
        // him come to rest with his feet a metre apart.
        constexpr float kStrideSpeedGame=40.0f,kPlainWidthGame=16.0f;
        // A step takes 0.2-0.3 s (quicker when pushed harder, longer when
        // longer) and lifts the foot 2.5-8 units; the next starts after
        // kDoubleSupport on both feet.
        constexpr float kStepSeconds=0.30f,kStepSecondsPerSpeed=0.0007f,kMinStepSeconds=0.20f,kStepSecondsPerUnit=0.0015f;
        constexpr float kLiftGame=2.5f,kLiftPerUnit=0.1f,kMaxLiftGame=8.0f,kDoubleSupport=0.05f;
        // Catch steps shorter than kMinStepGame are not taken; feet within
        // kTieGame of each other's travel are as far. Once the body is
        // slower than kSettleSpeedGame, a foot farther than kSettleErrorGame
        // from its standing place beside the body steps there.
        constexpr float kMinStepGame=3.0f,kTieGame=4.0f,kSettleSpeedGame=12.0f,kSettleErrorGame=5.0f;
        // Done: slower than this, both feet down a moment, no recent push.
        constexpr float kStillGame=5.0f,kStillLanding=0.15f,kStillPush=0.3f,kBackstopSeconds=4.0f;
        // The root follows the body (correction gain per second); a body
        // this far ahead of the root has met an obstacle that stops it.
        constexpr float kRootGain=10.0f,kMaxRootGame=250.0f,kBlockedGame=8.0f;
        // A hold (a hand on a limb, a blade in him). His root may stand
        // kHoldSlackGame from where the holder wants it before he is moved:
        // a limb gives that much, and a hand never holds still. Past it the
        // body goes there at kHoldGain per second of the rest, never faster
        // than it can stop again at kHoldAccelGame (so it arrives, without
        // swinging past) nor than a run, plus the speed that place itself
        // moves at; its own velocity changes at most kHoldAccelGame, which is
        // what a yank feels of his weight. A wish lapses kHoldLapseSeconds
        // after the holder last gave it.
        constexpr float kHoldSlackGame=6.0f,kHoldGain=5.0f,kHoldAccelGame=600.0f,kHoldMaxGame=350.0f,kHoldLapseSeconds=0.1f;
        // A blade in him gives nothing: with a hand's slack and gain his root
        // had moved the blade's whole tear-out distance before the hold began
        // to bring it back, so he walked and turned out from under the blade.
        constexpr float kFirmSlackGame=1.5f,kFirmGain=12.0f;
        // The root keeps up with a held body at a run.
        constexpr float kMaxHeldRootGame=420.0f;
        // A held body is taken along at a speed that lasts, so he walks
        // rather than catches a fall. Judged as a fall (a foot moves once the
        // body's stopping place has left his feet, to where a braking body
        // stops) he first moved 0.4-0.6 s after the body, by which time it
        // stood a leg's length ahead of his feet, and then stepped at one
        // fixed 0.36 s beat whatever his speed, his planted foot dragged up
        // to 35 cm. A walk at speed v takes a step every kGaitPeriod at 1 m/s,
        // sooner the faster (by the cube root of the speed, within
        // kGaitMinPeriod and kGaitMaxPeriod), each v x period long, the foot
        // in the air kSwingShare of the period. A foot leaves when his feet
        // would stand, by the time it lands, kGaitTrail of a step (at least
        // kGaitMinTrailGame) behind the body: at once when he is first
        // pulled, and at a walk's rhythm after. It lands kGaitLead of a step
        // ahead of its place beside the body as that will be, at most
        // kGaitReach steps (never over kMaxGaitStepGame, a leg's reach) from
        // the other foot. A foot that leaves late swings up to kUrgentShare
        // quicker, never under kMinSwingSeconds.
        constexpr float kGaitPeriod=0.55f,kGaitMinPeriod=0.30f,kGaitMaxPeriod=0.68f,kSwingShare=0.75f;
        constexpr float kGaitTrail=0.9f,kGaitMinTrailGame=7.0f,kGaitLead=0.6f,kGaitReach=1.3f,kMaxGaitStepGame=78.0f;
        constexpr float kUrgentShare=0.4f,kMinSwingSeconds=0.16f,kMaxSwingSeconds=0.5f,kGaitWait=0.6f;
        // His own walk. A held body's animation is told the pace his root is
        // taken at (active_ragdoll::Steering::walks) once it passes
        // kWalkOnGame, until it falls under kWalkOffGame; slower, it is told
        // he stands, so he neither runs on the spot for his AI nor starts and
        // stops a walk with every tremble of the hand. His animation's legs
        // carry him, and the stepping above rests, while the animation moves
        // him the way he is taken (active_ragdoll::stride): within kCarryTight
        // of his pace to take the legs over, within kCarryLoose to keep them,
        // either for kCarrySwitchSeconds; the plan's share of his legs eases
        // over kLegBlendSeconds. An animation that does not walk that way (an
        // idle that holds him, a pace his walk cannot play, a skeleton with
        // no such clip) leaves the legs to the stepping.
        constexpr float kWalkOnGame=25.0f,kWalkOffGame=12.0f,kCarryTight=0.25f,kCarryLoose=0.45f,kCarrySwitchSeconds=0.15f,kLegBlendSeconds=0.25f;
        constexpr float kWalkReportSeconds=1.0f;
        // No two steps alike: each one's length, time and lift vary by these shares.
        constexpr float kVaryLength=0.12f,kVaryTime=0.1f,kVaryLift=0.25f;
        // A swinging foot leaves toes down and comes in toes up, by up to
        // kToePitch (radians) for a step of kToeStepGame or longer along his
        // facing; a step backward the other way round, a side step flat.
        // The foot peaks early in its swing (kLiftEarly), as a knee lifts it.
        constexpr float kToePitch=0.4f,kToeStepGame=45.0f,kToeLanding=0.6f,kLiftEarly=0.7f;
        // The hips ride highest over the standing foot, mid swing, and this much lower as a foot lands.
        constexpr float kBobGame=1.5f;
        // Turning to face (HeldNpcFacesPlayer): radians per second for each
        // radian off, at most kTurnMax; his feet step back under him once he
        // has turned kStanceTurn from the heading his stance was taken at.
        constexpr float kTurnGain=4.0f,kTurnMax=3.0f,kStanceTurn=0.4f;
        // A push on a held body is a stagger for this long: he does not attack through it.
        constexpr float kHeldStaggerSeconds=1.0f;
        // Pose: blend in fast (the feet start where they stand), out slowly.
        constexpr float kWeightInSeconds=0.08f,kWeightOutSeconds=0.35f;
        // The pelvis sinks while stepping (knees bend), more when faster.
        constexpr float kStandDropGame=1.5f,kStepDropGame=3.0f,kSpeedDropGame=4.0f,kDropSeconds=0.1f;
        // The torso leans the way the body falls from its support (an
        // inverted pendulum of kComHeightGame), and snaps along the push.
        constexpr float kComHeightGame=70.0f,kMaxPendulumLean=0.3f,kMaxLean=0.4f,kLeanSeconds=0.07f;
        constexpr float kWhipPerSpeed=0.22f/100.0f,kMaxWhip=0.35f,kWhipSeconds=0.22f;
        constexpr float kLogPerSecond=6.0f,kLogBurst=12.0f,kDegrees=57.2958f;
        // A torso hit bends him over, by damage, and he straightens over about a second
        // (radians); a head or leg hit does it by a share.
        constexpr float kHunchPerDamage=0.012f,kMaxHunch=0.7f,kHunchHeadShare=0.35f,kHunchLegShare=0.3f,kHunchSeconds=0.7f,kHunchInSeconds=0.09f;
        // A hit leg gives: the pelvis sinks by damage, recovering (game units).
        constexpr float kBucklePerDamage=0.3f,kMaxBuckleGame=14.0f,kBuckleSeconds=0.6f;
        // Arms: how long a hand stays on the wound and a struck arm hangs, and how they ease.
        constexpr float kClutchSeconds=1.2f,kArmDropSeconds=0.9f,kArmInSeconds=0.1f,kArmOutSeconds=0.25f,kTargetSeconds=0.05f;
        // The wrist stops this far off the wound, which lies at most this far off the bone (game units).
        constexpr float kWristOffGame=9.0f,kMaxWoundLeverGame=12.0f;
        // Where the free hand can go, from its own shoulder in his torso's frame (right
        // along the line between his shoulders, forward across it), as shares of the arm's
        // length: in front of the shoulder, neither folded up against it nor at full
        // stretch, and no farther across than his other shoulder. A wound in his back or
        // on his far side was reached for all the same, and the arm went round behind him.
        constexpr float kClutchAhead=0.1f,kClutchNear=0.35f,kClutchFar=0.95f;
        // Model space (scale 1, +x right, +y forward, +z up): a hanging hand, and the free
        // hand out for balance, which grows with how fast he is going.
        constexpr float kHangSide=20.0f,kHangForward=4.0f,kHangHeight=52.0f;
        constexpr float kBalanceSide=36.0f,kBalanceForward=6.0f,kBalanceHeight=78.0f,kBalanceWeight=0.8f,kBalanceSpeedGame=1.0f*kUnitsPerMetre;
        // Authored reactions. A push below kSmallPushGame only jolts the struck
        // limb (RagdollImpacts); from there the game plays its small (about
        // 0.6 s), medium (1.2 s) and large (2 s) reactions. The levels are the
        // game's own stagger levels, which grade how long he is out of the
        // fight, not how far he goes: measured in the game's clips, a rifle
        // grip's small stagger carries him 63 units and its medium 50, the
        // unarmed ones 15 and 84. Unanswered pushes add up to kMaxPendingGame
        // and brake at kBrakeGame, so a burst reaches a higher level than its
        // rounds do alone.
        constexpr float kSmallPushGame=0.35f*kUnitsPerMetre,kMediumPushGame=1.4f*kUnitsPerMetre,kLargePushGame=2.2f*kUnitsPerMetre,kMaxPendingGame=3.0f*kUnitsPerMetre;
        // The clip's travel is turned onto the push's line by at most this
        // (radians): the game's clips go straight back, forward or to a side.
        // The speed he had when struck is carried on and lost within about
        // kCarrySeconds.
        constexpr float kMostSkew=0.87f,kCarrySeconds=0.25f;
        // The values of the graph's cHitReactionBodyPart that the hit reaction
        // behaviour gives a clip set of its own (HitReactionBehavior.hkx: of
        // its body part selector's 24 children all the others are the chest's).
        constexpr std::int32_t kPartTorso=0,kPartHead=1,kPartLeftArm=6,kPartRightArm=8,kPartLeftLeg=10,kPartRightLeg=13;
        // FO4VR 1.2.72, raw disassembly. 140DF7730(actor, level, action, hit)
        // starts an actor's stagger: it stores the level in his process
        // (+0x35C through 140E8FD70) and his graph's staggerMagnitude, runs
        // the action, whose idle tree picks the event by
        // GetActorStaggerDirection and GetActorStaggerMagnitude, and sets his
        // staggered flag (Actor+0x134 bit 10) when the graph took it; the
        // graph's staggerStop clears the flag (StaggeredStopHandler). It reads
        // a hit only for the struck body part (140DF7980, which returns on a
        // null one), so the part is set here instead. The direction is the
        // caller's to set before: 140E52260 stores it in the
        // process (+0x358 through 140E8FD30) and in the graph's
        // staggerDirection and cHitReactionDir, as (his heading - the heading
        // to the attacker) / 2 pi: 0 struck from ahead, 0.25 from his left,
        // 0.5 from behind, 0.75 from his right; cHitReactionDir is its
        // quarter (0 front, 1 left, 2 back, 3 right). Action Limb Critical
        // (default object row 151) is every race's hit reaction
        // (hitReactionStart), chosen in the graph by cHitReactionBodyPart and
        // cHitReactionDir; Action Stagger Start (row 63) is its stagger.
        // 14080DC40 and 14080DC20 set a float and an int variable on the
        // graphs of the holder at Actor+0x48.
        constexpr std::uintptr_t kStaggerStart=0xDF7730,kSetStaggerDirection=0xE8FD30,kSetGraphFloat=0x80DC40,kSetGraphInt=0x80DC20;
        constexpr std::uintptr_t kActorGraphs=0x48,kActorState=0x134,kActorProcess=0x300;
        constexpr std::uint32_t kStaggeredFlag=1u<<10,kStaggerStartRow=63,kLimbCriticalRow=151,kMostStaggerLevel=4;
        using StaggerStart=void(*)(RE::Actor*,std::int32_t,void*,const void*);
        using SetProcessFloat=void(*)(void*,float);
        using SetGraphFloat=bool(*)(void*,const RE::BSFixedString*,float);
        using SetGraphInt=bool(*)(void*,const RE::BSFixedString*,std::int32_t);
        StaggerStart staggerStart{};SetProcessFloat setStaggerDirection{};SetGraphFloat setGraphFloat{};SetGraphInt setGraphInt{};
        // Written at load and when the forms are bound; ready() is read on the hit thread.
        std::atomic<void*> staggerAction{},limbAction{};
        std::atomic<bool> installed{};
        // Which of the two answers a shot (ActiveRagdollAuthoredReactions); read in Update.
        std::atomic<bool> authored{true};
        bool staggered(const RE::Actor* actor) noexcept {
            std::uint32_t flags{};std::memcpy(&flags,reinterpret_cast<const std::byte*>(actor)+kActorState,sizeof(flags));
            return (flags&kStaggeredFlag)!=0;
        }
        std::int32_t partOf(const char* limb) {
            const std::string_view name=limb?limb:"";
            if(name.starts_with("Head"sv)||name.starts_with("Neck"sv))return kPartHead;
            if(name.starts_with("LArm_"sv))return kPartLeftArm;
            if(name.starts_with("RArm_"sv))return kPartRightArm;
            if(name.starts_with("LLeg_"sv))return kPartLeftLeg;
            if(name.starts_with("RLeg_"sv))return kPartRightLeg;
            return kPartTorso;
        }
        constexpr std::size_t kRight=0,kLeft=1;
        constexpr const char* kSideNames[]{"right","left"};

        RE::NiPoint3 flat(const RE::NiPoint3& v){return {v.x,v.y,0.0f};}
        float length(const RE::NiPoint3& v){return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);}
        float dot(const RE::NiPoint3& a,const RE::NiPoint3& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        RE::NiPoint3 unit(const RE::NiPoint3& v){const float l=length(v);return l>1.0e-5f?v*(1.0f/l):RE::NiPoint3{};}
        // FO4 heading: forward = (sin h, cos h), right = (cos h, -sin h).
        RE::NiPoint3 forwardOf(float heading){return {std::sin(heading),std::cos(heading),0.0f};}
        RE::NiPoint3 rightOf(float heading){return {std::cos(heading),-std::sin(heading),0.0f};}
        float sideOf(std::size_t foot){return foot==kRight?1.0f:-1.0f;}
        // A swing foot's travel: it leaves the ground already moving (faster
        // than the body it has fallen behind, so it trails no farther once it
        // has left) and comes to rest on it. Eased in from rest as well, each
        // step was a separate move with a pause at both ends, and the foot
        // fell another 15 units behind the body before it gained on it.
        float eased(float t){t=std::clamp(t,0.0f,1.0f);return 0.6f*t*(2.0f-t)+0.4f*t*t*(3.0f-2.0f*t);}
        // -1..1, the same for the same actor, step and salt.
        float varied(std::uint32_t form,std::uint32_t step,std::uint32_t salt) {
            std::uint32_t h=form*2654435761u^(step+1u)*2246822519u^salt*3266489917u;
            h^=h>>15;h*=2246822519u;h^=h>>13;
            return static_cast<float>(h&0xFFFFu)/32767.5f-1.0f;
        }
        float approach(float value,float target,float delta,float seconds){return value+(target-value)*(1.0f-std::exp(-delta/seconds));}
        // Distance from p to the support (the line between two points), in the ground plane.
        float outside(const RE::NiPoint3& p,const RE::NiPoint3& a,const RE::NiPoint3& b) {
            const auto ab=flat(b-a),ap=flat(p-a);
            const float span=dot(ab,ab);
            const float t=span>1.0e-6f?std::clamp(dot(ap,ab)/span,0.0f,1.0f):0.0f;
            return length(flat(ap-ab*t));
        }
        float share(const char* limb) {
            const std::string_view name=limb?limb:"";
            if(name.starts_with("LArm_"sv)||name.starts_with("RArm_"sv))return kArmShare;
            if(name.starts_with("Head"sv)||name.starts_with("Neck"sv))return kHeadShare;
            if(name.starts_with("LLeg_"sv)||name.starts_with("RLeg_"sv))return kLegShare;
            return 1.0f;
        }
        // Update ran first in this callback and keeps only live actors with
        // the same 3D, so an owned pointer with the same form is a live actor.
        RE::Actor* owned(const void* pointer,std::uint32_t form) {
            if(!active_ragdoll::owns(pointer))return nullptr;
            auto* actor=static_cast<RE::Actor*>(const_cast<void*>(pointer));
            return actor->GetFormID()==form?actor:nullptr;
        }
        // The foot bone nodes of the actor's 3D (right, left): their world
        // translation is the ankle, written from the ragdoll's foot bodies.
        std::array<RE::NiAVObject*,2> ankleNodes(RE::NiAVObject* root) {
            constexpr const char* kNames[]{"RLeg_Foot","LLeg_Foot"};
            std::array<RE::NiAVObject*,2> found{};if(!root)return found;
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t count=1;
            for(std::size_t cursor=0;cursor<count&&(!found[0]||!found[1]);++cursor) {
                auto* node=nodes[cursor];
                if(const auto* name=node->name.c_str())for(std::size_t s=0;s<2;++s)if(!found[s]&&_stricmp(name,kNames[s])==0)found[s]=node;
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<children.size()&&count<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[count++]=child;
                }
            }
            return found;
        }
        RE::NiPoint3 worldOf(const RE::NiAVObject* node){return {node->world.translate.x,node->world.translate.y,node->world.translate.z};}
        RE::NiAVObject* boneNamed(RE::NiAVObject* root,std::string_view wanted) {
            if(!root||wanted.empty())return nullptr;
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t count=1;
            for(std::size_t cursor=0;cursor<count;++cursor) {
                auto* node=nodes[cursor];
                if(const auto* name=node->name.c_str();name&&wanted==name)return node;
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<children.size()&&count<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[count++]=child;
                }
            }
            return nullptr;
        }
    }

    Runtime::Body* Runtime::find(const void* actor,std::uint32_t form) noexcept {
        for(auto& body:_bodies)if(body.actor==actor&&body.form==form)return &body;
        return nullptr;
    }

    bool Runtime::begin(Body& body,RE::Actor* actor,bool legs,const char* cause) noexcept {
        auto* root=actor->Get3D();
        if(!root)return false;
        const auto ankles=ankleNodes(root);
        body.legs=ankles[kRight]&&ankles[kLeft]&&active_ragdoll::poseReady(actor);
        if(legs&&!body.legs)return false;
        const auto position=actor->GetPosition();const float heading=actor->data.angle.z;
        body.root=reinterpret_cast<std::uintptr_t>(root);body.ankles=ankles;
        body.scale=root->world.scale>0.1f&&std::isfinite(root->world.scale)?root->world.scale:1.0f;
        body.centre=flat(position);body.start=body.centre;body.stanceHeading=heading;
        if(!body.legs) {
            body.velocity=flat(active_ragdoll::rootVelocity(actor));
            spdlog::info("Balance taken ({}): actor={:08X} by his root alone, the drive has no pose of his legs",cause,body.form);
            return true;
        }
        float height=0.0f;
        for(std::size_t s=0;s<2;++s){body.feet[s]={};body.feet[s].at=worldOf(ankles[s]);height+=body.feet[s].at.z-position.z;}
        body.ankleHeight=std::clamp(height*0.5f,2.0f,14.0f);
        const auto right=rightOf(heading),forward=forwardOf(heading);
        // He keeps the speed he had: from zero a running NPC stopped dead and
        // slid along the push on planted feet.
        body.velocity=flat(active_ragdoll::rootVelocity(actor));
        const float moving=length(body.velocity);
        if(moving>kMaxPushGame)body.velocity*=kMaxPushGame/moving;
        const bool stride=moving>kStrideSpeedGame;
        for(std::size_t s=0;s<2;++s) {
            const auto offset=flat(body.feet[s].at-body.centre);
            // Feet caught crossed mid-stride come back side by side.
            body.stanceRight[s]=stride?sideOf(s)*kPlainWidthGame*0.5f:sideOf(s)*(std::max)(sideOf(s)*dot(offset,right),kMinWidthGame*0.5f);
            body.stanceForward[s]=stride?0.0f:dot(offset,forward);
            body.feet[s].at.z=position.z+body.ankleHeight;
        }
        body.stanceWidth=stride?kPlainWidthGame:length(flat(body.feet[kRight].at-body.feet[kLeft].at));
        body.stanceSlack=stride?0.0f:outside(body.centre-forward*kFootForwardGame,body.feet[kRight].at,body.feet[kLeft].at);
        body.lastSwing=static_cast<int>(actor->GetFormID()&1u); // uneven: which foot moves first varies by actor
        spdlog::info("Balance taken ({}): actor={:08X} feet {:.0f} units apart, ankles {:.1f} above the root, facing {:.0f}deg, moving {:.2f}m/s",cause,body.form,
            length(flat(body.feet[kRight].at-body.feet[kLeft].at)),body.ankleHeight,heading*kDegrees,moving/kUnitsPerMetre);
        return true;
    }

    void Runtime::end(Body& body,RE::Actor* actor,const char* why) noexcept {
        (void)active_ragdoll::steer(body.actor,nullptr);(void)active_ragdoll::pose(body.actor,nullptr);
        const float moved=actor?length(flat(actor->GetPosition()-body.start)):0.0f;
        spdlog::info("Balance given back: actor={:08X} moved {:.0f}cm in {:.0f}ms, {} steps, peak {:.2f}m/s, {} pushes, foot slip {:.1f}cm, told to walk {:.0f}ms, his own walk carried his legs {:.0f}ms ({})",body.form,
            moved*100.0f/kUnitsPerMetre,body.elapsed*1000.0f,body.steps,body.peak/kUnitsPerMetre,body.pushes,body.slip*100.0f/kUnitsPerMetre,body.walkingSeconds*1000.0f,body.carriedSeconds*1000.0f,why);
        body={};
    }

    void Runtime::react(Body& body,RE::Actor* actor,const char* limb,float damage,const RE::NiPoint3& point,const RE::NiPoint3& along) noexcept {
        const std::string_view name=limb?limb:"";
        const bool rightArm=name.starts_with("RArm_"sv),leftArm=name.starts_with("LArm_"sv);
        const bool head=name.starts_with("Head"sv)||name.starts_with("Neck"sv);
        const bool leg=name.starts_with("LLeg_"sv)||name.starts_with("RLeg_"sv);
        const float bend=rightArm||leftArm?0.0f:head?kHunchHeadShare:leg?kHunchLegShare:1.0f;
        const float give=Configuration::instance().tuning(config::Number::Hunch);
        body.hunchWanted=(std::min)(kMaxHunch,body.hunchWanted+damage*kHunchPerDamage*bend*give);
        if(leg)body.buckle=(std::min)(kMaxBuckleGame,body.buckle+damage*kBucklePerDamage*give);
        if(rightArm||leftArm) {
            const auto arm=rightArm?kRight:kLeft;
            body.armDropped[arm]=true;body.armHold[arm]=kArmDropSeconds;
            if(body.clutchArm==static_cast<int>(arm))body.clutchArm=-1;
        }
        // The free hand: a wound on that arm, or low on the leg, is out of its reach.
        if(leftArm||body.clutchArm>=0||name.ends_with("_Calf"sv)||name.ends_with("_Foot"sv)||name.empty())return;
        const auto roll=((body.form*2654435761u)>>8)^(body.pushes*2246822519u);
        if(static_cast<float>(roll%100u)>=Configuration::instance().tuning(config::Number::ClutchChance)*100.0f)return;
        auto* root=actor->Get3D();
        auto* node=boneNamed(root,name);
        if(!node)return;
        // On the near side of the wound, as seen from where it came, or the hand ends up inside him.
        auto off=point-worldOf(node);
        if(const float lever=length(off);lever>kMaxWoundLeverGame)off*=kMaxWoundLeverGame/lever;
        const auto wrist=worldOf(node)+off-along*kWristOffGame;
        const auto* shoulder=boneNamed(root,"LArm_UpperArm"sv);const auto* other=boneNamed(root,"RArm_UpperArm"sv);
        const auto* elbow=boneNamed(root,"LArm_ForeArm1"sv);const auto* hand=boneNamed(root,"LArm_Hand"sv);
        if(!shoulder||!other||!elbow||!hand)return;
        const auto across=flat(worldOf(other)-worldOf(shoulder));const float width=length(across);
        const float arm=length(worldOf(elbow)-worldOf(shoulder))+length(worldOf(hand)-worldOf(elbow));
        if(!(width>1.0f)||!(arm>1.0f))return;
        const auto right=across*(1.0f/width);const RE::NiPoint3 ahead{-right.y,right.x,0.0f};
        const auto reach=wrist-worldOf(shoulder);const float far=length(reach);
        if(dot(reach,ahead)<kClutchAhead*arm||far<kClutchNear*arm||far>kClutchFar*arm||dot(reach,right)>width)return;
        body.woundNode=node;body.woundLocal=math::worldPointToLocal(node->world,wrist);
        body.clutchArm=static_cast<int>(kLeft);body.armDropped[kLeft]=false;body.armHold[kLeft]=kClutchSeconds;
    }

    bool install() {
        if(installed.load())return true;
        const auto base=REL::Module::get().base();
        struct Site {std::uintptr_t rva;const char* bytes;std::size_t count;const char* what;};
        const Site sites[]{
            {kStaggerStart,"\x48\x89\x5c\x24\x18\x55\x56\x41\x56\x48\x81\xec\xa0\x00\x00\x00",16,"stagger start"},
            {kSetStaggerDirection,"\x48\x8b\x41\x10\x48\x85\xc0\x74\x08\xf3\x0f\x11\x88\x58\x03\x00\x00",17,"stagger direction"},
            {kSetGraphFloat,"\xf3\x0f\x11\x54\x24\x18\x48\x83\xec\x28\x4c\x8d\x44\x24\x40\xe8",16,"graph float"},
            {kSetGraphInt,"\x44\x89\x44\x24\x18\x48\x83\xec\x28\x4c\x8d\x44\x24\x40\xe8",15,"graph int"},
        };
        for(const auto& site:sites)if(std::memcmp(reinterpret_cast<const void*>(base+site.rva),site.bytes,site.count)!=0) {
            spdlog::error("Shot reactions preflight failed at the {} function (RVA {:X}); driven NPCs answer shots with the procedural stagger",site.what,site.rva);return false;
        }
        staggerStart=reinterpret_cast<StaggerStart>(base+kStaggerStart);setStaggerDirection=reinterpret_cast<SetProcessFloat>(base+kSetStaggerDirection);
        setGraphFloat=reinterpret_cast<SetGraphFloat>(base+kSetGraphFloat);setGraphInt=reinterpret_cast<SetGraphInt>(base+kSetGraphInt);
        installed.store(true,std::memory_order_release);spdlog::info("Shot reactions ready: stagger start and its direction and graph setters verified");return true;
    }
    void bindActions() noexcept {
        if(!installed.load())return;
        staggerAction.store(active_ragdoll::defaultAction(kStaggerStartRow,"Action Stagger Start"),std::memory_order_release);
        limbAction.store(active_ragdoll::defaultAction(kLimbCriticalRow,"Action Limb Critical"),std::memory_order_release);
        const bool stagger=staggerAction.load()!=nullptr,limb=limbAction.load()!=nullptr;
        if(stagger&&limb)spdlog::info("Shot reactions bound: the stagger and hit reaction actions");
        else spdlog::warn("Shot reactions: stagger action {}, hit reaction action {}; driven NPCs {}",stagger?"bound":"missing",limb?"bound":"missing",
            stagger?"stagger without hit reactions":"answer shots with the procedural stagger");
    }
    bool ready() noexcept {return installed.load(std::memory_order_acquire)&&staggerAction.load(std::memory_order_acquire)!=nullptr;}
    void authoredReactions(bool value) noexcept {
        // Said once at the start as well, so every session's log names the one that ran.
        static std::atomic<int> told{-1};
        authored.store(value,std::memory_order_release);
        if(const int now=value?1:0;told.exchange(now,std::memory_order_acq_rel)!=now)
            try{spdlog::info("Shot reactions: {}",value?"the game's authored animations, chosen by the push":"the procedural stagger");}catch(...){}
    }

    Runtime::Reaction* Runtime::reaction(const void* actor,std::uint32_t form) noexcept {
        for(auto& slot:_reactions)if(slot.actor==actor&&slot.form==form)return &slot;
        return nullptr;
    }
    void Runtime::drop(Reaction& reaction,const char* why) noexcept {
        if(reaction.playing) {
            (void)active_ragdoll::warp(reaction.actor,nullptr);
            spdlog::info("Shot reaction left: actor={:08X} after {:.0f}ms ({})",reaction.form,reaction.elapsed*1000.0f,why);
        }
        reaction={};
    }

    void Runtime::push(RE::Actor* actor,const RE::NiPoint3& direction,float damage,const char* limb,float bodyMass,const RE::NiPoint3& point,std::uint32_t stagger) noexcept {
        const auto along=unit(flat(direction));
        if(!actor||!(length(along)>0.5f)||(!(damage>0.0f)&&!stagger))return;
        const float mass=bodyMass>1.0f&&std::isfinite(bodyMass)?bodyMass:kReferenceMass;
        const float part=share(limb);
        const float added=damage>0.0f?damage*part*kSpeedPerDamage*kReferenceMass/mass*kUnitsPerMetre*Configuration::instance().tuning(config::Number::StumbleForce):0.0f;
        const auto form=actor->GetFormID();
        const bool byClip=authored.load(std::memory_order_acquire)&&ready();
        auto* body=find(actor,form);
        // The procedural stagger: his balance takes the push and his feet catch it.
        if(!body&&!byClip) {
            if(added<kMinPushGame||active_ragdoll::seated(actor))return;
            for(auto& slot:_bodies)if(!slot.actor){slot={actor,form,actor->GetHandle()};body=&slot;break;}
            if(!body)return;
            if(!begin(*body,actor,true,"shot")) {
                if(_logBudget>=1.0f){_logBudget-=1.0f;spdlog::info("Shot stagger of {:08X} refused: the drive has no full pose of his legs",form);}
                *body={};return;
            }
        }
        // A body with a balance of its own takes the push in it, whichever
        // answers shots: a procedural stagger under way, and a body a hand or a
        // blade holds or let go a moment ago, whose root is the hold's (an
        // authored reaction's own travel would pull against it).
        if(body) {
            body->velocity+=along*added;body->pushed=along;++body->pushes;body->sincePush=0.0f;body->ending=false;
            // The procedural answer to where it landed. A body held by its root alone is only carried along.
            if(body->legs&&!byClip&&damage>0.0f)react(*body,actor,limb,damage,point,along);
            body->whip=(std::min)(kMaxWhip,body->whip+added*kWhipPerSpeed);
            float speed=length(body->velocity);
            // A held body's speed is the hold's to bring back (step).
            const bool capped=!body->held&&speed>kMaxPushGame;
            if(capped){body->velocity*=kMaxPushGame/speed;speed=kMaxPushGame;}
            body->peak=(std::max)(body->peak,speed);
            if(_logBudget>=1.0f) {
                _logBudget-=1.0f;
                spdlog::info("Shot stagger push: actor={:08X} limb={} damage={:.1f} share={:.1f} mass={:.0f}kg +{:.2f}m/s -> {:.2f}m/s{}, stops within {:.0f}cm; hunch {:.2f} buckle {:.0f} clutch {} dropped {}/{}",
                    body->form,limb?limb:"",damage,part,mass,added/kUnitsPerMetre,speed/kUnitsPerMetre,capped?" (capped)":"",speed*speed/(2.0f*kBrakeGame)*100.0f/kUnitsPerMetre,
                    body->hunchWanted,body->buckle,body->clutchArm>=0?kSideNames[body->clutchArm]:"none",body->armDropped[kRight]?"right":"-",body->armDropped[kLeft]?"left":"-");
            }
            return;
        }
        if(active_ragdoll::seated(actor))return;
        auto* answer=reaction(actor,form);
        if(!answer) {
            for(auto& slot:_reactions)if(!slot.actor){slot={actor,form,reinterpret_cast<std::uintptr_t>(actor->Get3D())};answer=&slot;break;}
            if(!answer)return;
        }
        answer->push+=along*added;answer->last=along;++answer->pushes;
        if(const float speed=length(answer->push);speed>kMaxPendingGame)answer->push*=kMaxPendingGame/speed;
        if(added>=answer->strongest){answer->strongest=added;answer->part=partOf(limb);}
        answer->level=(std::max)(answer->level,(std::min)(stagger,kMostStaggerLevel));
        if(_logBudget>=1.0f) {
            _logBudget-=1.0f;
            spdlog::info("Shot push: actor={:08X} limb={} damage={:.1f} share={:.1f} mass={:.0f}kg +{:.2f}m/s -> {:.2f}m/s unanswered, the hit's own stagger level {}{}",
                form,limb?limb:"",damage,part,mass,added/kUnitsPerMetre,length(answer->push)/kUnitsPerMetre,stagger,answer->playing?", a reaction is playing":"");
        }
    }

    void Runtime::answer(Reaction& reaction,RE::Actor* actor,std::uint32_t level) noexcept {
        // Which way he goes: with what he was doing. A runner struck from
        // ahead still falls forward, so a moving body's line is that of its
        // own speed and the push together.
        const auto moving=flat(active_ragdoll::rootVelocity(actor));
        const bool strides=length(moving)>kStrideSpeedGame;
        auto along=unit(strides?moving+reaction.push:reaction.push);
        if(!(length(along)>0.5f))along=reaction.last;
        const float heading=actor->data.angle.z;
        // From where he was struck, as the engine counts it (the constants above).
        float from=std::atan2(dot(along,rightOf(heading)),-dot(along,forwardOf(heading)))/6.2831853f;
        if(from<0.0f)from+=1.0f;
        // A small push is answered from ahead or behind only: unarmed, the game
        // answers a side with its medium stagger whatever the level, which
        // carried him 117 cm and turned him a quarter round for a push of
        // 1 m/s. The warp turns the short clip's travel toward the side.
        const float given=level==1?(from>0.25f&&from<0.75f?0.5f:0.0f):from;
        const auto quarter=static_cast<std::int32_t>(given*4.0f+0.5f)&3;
        static const RE::BSFixedString kDirection{"staggerDirection"},kQuarter{"cHitReactionDir"},kPart{"cHitReactionBodyPart"};
        auto* graphs=reinterpret_cast<std::byte*>(actor)+kActorGraphs;
        void* process{};std::memcpy(&process,reinterpret_cast<const std::byte*>(actor)+kActorProcess,sizeof(process));
        const char* played="refused by the game";
        if(process) {
            setStaggerDirection(process,given);
            (void)setGraphFloat(graphs,&kDirection,given);(void)setGraphInt(graphs,&kQuarter,quarter);(void)setGraphInt(graphs,&kPart,reaction.part);
            // A medium push on a standing body is answered by where it landed:
            // the race's hit reaction for that part and side. The stagger is
            // the answer to everything else, and to a race without one.
            auto* const limb=limbAction.load(std::memory_order_acquire);auto* const stagger=staggerAction.load(std::memory_order_acquire);
            if(level==2&&!strides&&limb){staggerStart(actor,static_cast<std::int32_t>(level),limb,nullptr);if(staggered(actor))played="hit reaction";}
            if(!staggered(actor)&&stagger){staggerStart(actor,static_cast<std::int32_t>(level),stagger,nullptr);if(staggered(actor))played="stagger";}
        }
        const float pushed=length(reaction.push)/kUnitsPerMetre;
        reaction.playing=staggered(actor);
        spdlog::info("Shot reaction: actor={:08X} level {} ({}), struck from {:.0f}deg off his front (the game told {:.2f}, quarter {}), part {}, push {:.2f}m/s in {} hits, moving {:.2f}m/s, the hits' own level {}",
            reaction.form,level,played,from*360.0f,given,quarter,reaction.part,pushed,reaction.pushes,length(moving)/kUnitsPerMetre,reaction.level);
        reaction.push={};reaction.level=0;reaction.strongest=0.0f;reaction.pushes=0;
        if(!reaction.playing)return;
        reaction.along=along;reaction.carry=strides?moving:RE::NiPoint3{};reaction.elapsed=0.0f;reaction.start=flat(actor->GetPosition());
        const active_ragdoll::Warp warp{reaction.along,kMostSkew,reaction.carry,true};
        (void)active_ragdoll::warp(actor,&warp);
    }

    void Runtime::answerPushes(float delta) noexcept {
        for(auto& reaction:_reactions) {
            if(!reaction.actor)continue;
            auto* actor=owned(reaction.actor,reaction.form);
            if(!actor||reinterpret_cast<std::uintptr_t>(actor->Get3D())!=reaction.root){drop(reaction,"no longer an active ragdoll");continue;}
            if(find(reaction.actor,reaction.form)){drop(reaction,"held");continue;}
            const bool down=staggered(actor);
            if(reaction.playing) {
                reaction.elapsed+=delta;
                if(!down) {
                    (void)active_ragdoll::warp(actor,nullptr);reaction.playing=false;
                    spdlog::info("Shot reaction ended: actor={:08X} moved {:.0f}cm in {:.0f}ms",reaction.form,length(flat(actor->GetPosition())-reaction.start)*100.0f/kUnitsPerMetre,reaction.elapsed*1000.0f);
                }
                else {
                    reaction.carry*=std::exp(-delta/kCarrySeconds);
                    const active_ragdoll::Warp warp{reaction.along,kMostSkew,reaction.carry,false};
                    (void)active_ragdoll::warp(actor,&warp);
                }
            }
            if(const float speed=length(reaction.push);speed>0.0f)reaction.push*=(std::max)(0.0f,speed-kBrakeGame*delta)/speed;
            if(reaction.playing)continue;
            const float speed=length(reaction.push);
            // A stagger the game began itself (an explosion, a bash) is his answer
            // to the hits it came with, and a seated actor stays in his furniture.
            const bool busy=down||active_ragdoll::seated(actor);
            if(busy)reaction.level=0;
            const std::uint32_t pushed=speed>=kLargePushGame?3u:speed>=kMediumPushGame?2u:speed>=kSmallPushGame?1u:0u,level=(std::max)(pushed,reaction.level);
            if(level&&!busy)answer(reaction,actor,level);
            else if(!(speed>0.0f))reaction={};
        }
    }

    void Runtime::step(Body& body,const RE::NiPoint3& root,float heading,float delta) noexcept {
        // A body ahead of the root has met what stopped the character
        // controller (a wall, another actor): it loses the speed into it.
        // The root is moved an update after the body, so at a run it trails
        // by two updates' travel without anything in its way.
        const auto ahead=flat(body.centre-root);const float gap=length(ahead),blocked=kBlockedGame+2.0f*length(body.velocity)*delta;
        if(gap>blocked) {
            const auto normal=ahead*(1.0f/gap);const float into=dot(body.velocity,normal);
            if(into>0.0f)body.velocity-=normal*into;
            body.centre=flat(root)+normal*blocked;
        }
        float speed=length(body.velocity);
        if(body.held) {
            // Drawn to where the holders want his root, as fast as that place
            // moves; within the slack he only loses what speed he has.
            const float slack=body.firm?kFirmSlackGame:kHoldSlackGame,gain=body.firm?kFirmGain:kHoldGain;
            const auto off=flat(body.tether-body.centre);const float far=length(off),past=far-slack;
            RE::NiPoint3 wanted{};
            if(past>0.0f) {
                const float closing=(std::min)({past*gain,std::sqrt(2.0f*kHoldAccelGame*past),kHoldMaxGame});
                wanted=off*(closing/far)+body.tetherVelocity*(std::min)(1.0f,past/slack);
                if(const float size=length(wanted);size>kHoldMaxGame)wanted*=kHoldMaxGame/size;
            }
            const auto change=wanted-body.velocity;const float size=length(change),most=kHoldAccelGame*delta;
            body.velocity=size>most?body.velocity+change*(most/size):wanted;
            speed=length(body.velocity);
            body.peak=(std::max)(body.peak,speed);
        }
        else if(speed>0.0f){body.velocity*=(std::max)(0.0f,speed-kBrakeGame*delta)/speed;speed=length(body.velocity);}
        body.centre+=body.velocity*delta;
        if(!body.legs)return;
        // His own walk carries his legs: the feet are where his animation
        // has them, so the stepping starts from there when it takes them back.
        if(body.legShare<=0.0f) {
            for(std::size_t s=0;s<2;++s) {
                auto& foot=body.feet[s];
                if(body.ankles[s]){const auto at=worldOf(body.ankles[s]);foot.at={at.x,at.y,root.z+body.ankleHeight};}
                foot.swinging=false;foot.pitch=0.0f;
            }
            body.sinceLanding=0.0f;body.settled=false;body.settleSteps=0;
            return;
        }
        const auto forward=forwardOf(heading),right=rightOf(heading);
        const auto along=unit(body.velocity);
        // Each foot's place around the body, in his stance.
        const auto inStance=[&](std::size_t foot){return right*body.stanceRight[foot]+forward*body.stanceForward[foot];};
        // A held body's walk at this speed (the gait constants): how often a
        // step comes, how long it is and how long its foot is in the air.
        const float period=std::clamp(kGaitPeriod*std::cbrt(kUnitsPerMetre/(std::max)(speed,1.0f)),kGaitMinPeriod,kGaitMaxPeriod);
        const float stride=speed*period,swingTime=kSwingShare*period;
        // Where the swing foot lands, taking `time` to get there, its step
        // `reach` times its usual length. A held body keeps its speed; a
        // pushed one brakes and the foot lands kLeadShare of the way on to
        // where it stops.
        const auto target=[&](std::size_t foot,float time,float reach) {
            const auto& stance=body.feet[1-foot].at;
            RE::NiPoint3 at{};
            if(body.held)at=body.centre+body.velocity*time+along*(kGaitLead*stride*reach);
            else {
                const float travel=speed>0.0f?(std::min)(time,speed/kBrakeGame):0.0f;
                const float landing=(std::max)(0.0f,speed-kBrakeGame*time);
                at=body.centre+along*(speed*travel-0.5f*kBrakeGame*travel*travel+reach*kLeadShare*landing*landing/(2.0f*kBrakeGame));
            }
            at+=inStance(foot);
            const float across=dot(flat(at-stance),right)*sideOf(foot);
            if(across<kMinWidthGame)at+=right*(sideOf(foot)*(kMinWidthGame-across));
            const auto apart=flat(at-stance);const float far=length(apart);
            const float limit=(std::max)(body.held?std::clamp(kGaitReach*stride,kMaxStepGame,kMaxGaitStepGame):kMaxStepGame,body.stanceWidth);
            if(far>limit)at=flat(stance)+apart*(limit/far);
            at.z=root.z+body.ankleHeight;
            return at;
        };
        // How long the swing takes: a walk's step its share of the period,
        // quicker by how late the foot leaves (0..1); a catch or settling
        // step 0.2-0.3 s by its speed and length. `varies`: this step's own
        // share, -1..1.
        // A walk's step also lands before the other foot, standing meanwhile,
        // has fallen kGaitWait of a step behind its place: his first step
        // from a stand is a quick one, or the second foot waits a whole swing
        // while the body leaves it.
        const auto duration=[&](std::size_t foot,float distance,bool walk,float late,float varies) {
            if(!walk)return (std::clamp(kStepSeconds-kStepSecondsPerSpeed*speed,kMinStepSeconds,kStepSeconds)+kStepSecondsPerUnit*distance)*(1.0f+kVaryTime*varies);
            const float waiting=dot(flat(body.centre+inStance(1-foot)-body.feet[1-foot].at),along);
            const float spare=(kGaitWait*stride-waiting)/(std::max)(speed,1.0f);
            return std::clamp((std::min)(swingTime*(1.0f-kUrgentShare*late)*(1.0f+kVaryTime*varies),spare),kMinSwingSeconds,kMaxSwingSeconds);
        };
        bool swinging=false;
        for(std::size_t s=0;s<2;++s) {
            auto& foot=body.feet[s];
            if(!foot.swinging)continue;
            foot.time+=delta;
            const float t=(std::min)(foot.time/foot.duration,1.0f);
            // A later push or pull moves the landing while the foot is still early in its swing.
            if(t<0.6f){const auto again=target(s,foot.duration-foot.time,foot.reach);foot.to+=(again-foot.to)*(std::min)(1.0f,delta*10.0f);}
            const auto across=foot.from+(foot.to-foot.from)*eased(t);
            foot.at={across.x,across.y,root.z+body.ankleHeight+foot.lift*std::sin(3.14159265f*std::pow(t,kLiftEarly))};
            // Toes down as it leaves, up as it comes in, flat as it lands.
            foot.pitch=foot.toe*(t<0.5f?-std::sin(6.2831853f*t):kToeLanding*std::sin(6.2831853f*(t-0.5f)));
            if(t>=1.0f){foot.at=foot.to;foot.pitch=0.0f;foot.swinging=false;body.sinceLanding=0.0f;++body.steps;}
            else swinging=true;
        }
        if(!swinging)body.sinceLanding+=delta;
        // Ending: a swing in the air still lands, nothing new starts.
        if(body.ending||swinging||body.sinceLanding<kDoubleSupport)return;
        // Falling: the place the body stops (a held one, where it is) lies outside his feet.
        const auto rest=body.held?body.centre:body.centre+along*(speed*speed/(2.0f*kBrakeGame));
        const bool falling=outside(rest-forward*kFootForwardGame,body.feet[kRight].at,body.feet[kLeft].at)>kSupportRadiusGame+kStepMarginGame+body.stanceSlack;
        // Walking with a hold: by the time a foot could land, his feet would
        // stand a step's share behind where they belong round the body.
        float late=0.0f;bool walking=false;
        if(body.held) {
            const auto feet=flat((body.feet[kRight].at+body.feet[kLeft].at)*0.5f),places=(inStance(kRight)+inStance(kLeft))*0.5f;
            const float behind=dot(flat(body.centre+body.velocity*swingTime+places-feet),along),trail=(std::max)(kGaitTrail*stride,kGaitMinTrailGame);
            walking=behind>=trail;
            late=std::clamp((behind-trail)/trail,0.0f,1.0f);
        }
        const auto start=[&](std::size_t foot,const RE::NiPoint3& to,const char* why,bool walk,float reach,float varies) {
            auto& f=body.feet[foot];
            const auto step=flat(to-f.at);const float distance=length(step);
            f.from=f.at;f.to=to;f.time=0.0f;f.reach=reach;f.duration=duration(foot,distance,walk,late,varies);f.swinging=true;
            f.lift=std::clamp(kLiftGame+kLiftPerUnit*distance,kLiftGame,kMaxLiftGame)*(1.0f+kVaryLift*varied(body.form,body.steps,3));
            f.toe=distance>0.0f?kToePitch*(std::min)(distance/kToeStepGame,1.0f)*dot(step,forward)/distance:0.0f;
            body.lastSwing=static_cast<int>(foot);
            if(_logBudget>=1.0f){_logBudget-=1.0f;spdlog::info("Balance step: actor={:08X} {} foot {:.0f}cm in {:.0f}ms at {:.2f}m/s, a step every {:.0f}ms, {:.0f}% late ({})",body.form,kSideNames[foot],
                distance*100.0f/kUnitsPerMetre,f.duration*1000.0f,speed/kUnitsPerMetre,period*1000.0f,late*100.0f,why);}
        };
        if(falling||walking) {
            // The foot farther from where it must land moves; when both are
            // about as far, the one the push leans toward, else the other one
            // than last time. A step that would barely move is not taken.
            const float reach=1.0f+kVaryLength*varied(body.form,body.steps,1),varies=varied(body.form,body.steps,2);
            std::array<RE::NiPoint3,2> to{};std::array<float,2> travel{};
            for(std::size_t s=0;s<2;++s) {
                to[s]=target(s,duration(s,length(flat(target(s,kStepSeconds,reach)-body.feet[s].at)),walking,late,varies),reach);
                travel[s]=length(flat(to[s]-body.feet[s].at));
            }
            std::size_t best=travel[kRight]>travel[kLeft]?kRight:kLeft;
            if(std::fabs(travel[kRight]-travel[kLeft])<kTieGame) {
                const float lateral=dot(along,right);
                best=std::fabs(lateral)>0.3f?(lateral>0.0f?kRight:kLeft):(body.lastSwing==static_cast<int>(kRight)?kLeft:kRight);
            }
            if(travel[best]>=kMinStepGame) {
                start(best,to[best],walking?"walking with the hold":"catching his balance",walking,reach,varies);
                body.settled=false;body.settleSteps=0;
                return;
            }
        }
        // Turned to face (a hold's `face`) with his feet still where they
        // stood: they come back under him.
        if(std::fabs(std::remainder(heading-body.stanceHeading,6.2831853f))>kStanceTurn){body.stanceHeading=heading;body.settled=false;body.settleSteps=0;}
        // Slowing down: each foot comes back to its place in his stance around
        // the body, the one farther from it first, at most one step each.
        if(speed<kSettleSpeedGame&&!body.settled) {
            std::array<RE::NiPoint3,2> place{};std::array<float,2> error{};
            for(std::size_t s=0;s<2;++s) {
                place[s]=body.centre+inStance(s);place[s].z=root.z+body.ankleHeight;
                error[s]=length(flat(place[s]-body.feet[s].at));
            }
            const std::size_t foot=error[kRight]>error[kLeft]?kRight:kLeft;
            if(error[foot]>kSettleErrorGame&&body.settleSteps<2){++body.settleSteps;start(foot,place[foot],"settling",false,1.0f,varied(body.form,body.steps,2));return;}
            body.settled=true;
        }
        // A hand on the wound or an arm hanging finishes before he is himself
        // again. A held body is his until the hold lapses.
        if(!body.held&&speed<kStillGame&&body.sinceLanding>kStillLanding&&body.sincePush>kStillPush&&body.settled&&body.armHold[kRight]<=0.0f&&body.armHold[kLeft]<=0.0f){body.ending=true;body.reason="caught himself";}
    }

    void Runtime::publish(Body& body,RE::Actor* actor,const RE::NiPoint3& root,float heading,const RE::NiPoint3& rootVelocity,float turn,bool attacks,float delta) noexcept {
        body.weight=std::clamp(body.weight+(body.ending?-delta/kWeightOutSeconds:delta/kWeightInSeconds),0.0f,1.0f);
        active_ragdoll::Steering steering{rootVelocity,turn,attacks};
        // His own walk at the pace his root is taken at (the constants above).
        const auto taken=flat(rootVelocity);const float pace=length(taken);
        body.walking=body.held&&(pace>kWalkOnGame||(body.walking&&pace>kWalkOffGame));
        if(body.held){steering.walks=true;if(body.walking)steering.walk=taken;}
        if(!body.legs){(void)active_ragdoll::steer(actor,&steering);return;}
        const float c=std::cos(heading),s=std::sin(heading);
        // Whose legs: his animation's while it moves him the way he is taken.
        RE::NiPoint3 animated{};bool carries=false;
        if(body.walking&&active_ragdoll::stride(actor,animated)) {
            animated={(animated.x*c+animated.y*s)*body.scale,(animated.y*c-animated.x*s)*body.scale,0.0f};
            carries=length(animated-taken)<=(body.carried?kCarryLoose:kCarryTight)*pace;
        }
        if(body.walking)body.walkingSeconds+=delta;
        body.carrySwitch=carries!=body.carried?body.carrySwitch+delta:0.0f;
        if(carries!=body.carried&&(body.carrySwitch>=kCarrySwitchSeconds||!body.walking)) {
            body.carried=carries;body.carrySwitch=0.0f;
            if(_logBudget>=1.0f){_logBudget-=1.0f;spdlog::info("Balance legs: actor={:08X} {}: his animation walks ({:.2f}, {:.2f}) m/s, he is taken at ({:.2f}, {:.2f}) m/s",body.form,
                carries?"his own walk carries them":"the stepping takes them back",animated.x/kUnitsPerMetre,animated.y/kUnitsPerMetre,taken.x/kUnitsPerMetre,taken.y/kUnitsPerMetre);}
        }
        if(body.carried)body.carriedSeconds+=delta;
        else if(body.walking&&!body.walkReported&&body.walkingSeconds>kWalkReportSeconds) {
            body.walkReported=true;
            spdlog::info("Balance legs: actor={:08X} still stepping after {:.1f}s of being told to walk: his animation walks ({:.2f}, {:.2f}) m/s, he is taken at ({:.2f}, {:.2f}) m/s",body.form,
                body.walkingSeconds,animated.x/kUnitsPerMetre,animated.y/kUnitsPerMetre,taken.x/kUnitsPerMetre,taken.y/kUnitsPerMetre);
        }
        body.legShare=std::clamp(body.legShare+(body.carried?-delta:delta)/kLegBlendSeconds,0.0f,1.0f);
        const float speed=length(body.velocity);
        const bool stepping=body.feet[kRight].swinging||body.feet[kLeft].swinging||speed>kSettleSpeedGame;
        body.buckle*=std::exp(-delta/kBuckleSeconds);
        // The hips ride over the standing foot: highest mid swing, lowest as a foot leaves and lands.
        float bob=0.0f;
        for(const auto& foot:body.feet)if(foot.swinging&&foot.duration>0.0f)bob=kBobGame*std::fabs(2.0f*(std::min)(foot.time/foot.duration,1.0f)-1.0f);
        body.drop=approach(body.drop,(stepping?kStepDropGame+kSpeedDropGame*(std::min)(speed/kMaxPushGame,1.0f)+bob:kStandDropGame)+body.buckle,delta,kDropSeconds);
        body.hunchWanted*=std::exp(-delta/kHunchSeconds);
        body.hunch=approach(body.hunch,body.hunchWanted,delta,kHunchInSeconds);
        // Lean: from the support to the body, plus the push's snap.
        const auto forward=forwardOf(heading);
        // A held body walks, each standing foot ahead of him and then behind:
        // his torso stays over both feet, or it would rock with every step.
        RE::NiPoint3 support=(body.feet[kRight].at+body.feet[kLeft].at)*0.5f;
        if(!body.held){if(body.feet[kRight].swinging)support=body.feet[kLeft].at;else if(body.feet[kLeft].swinging)support=body.feet[kRight].at;}
        const auto off=flat(body.centre-(support-forward*kFootForwardGame));
        const float pendulum=(std::min)(std::atan(length(off)/kComHeightGame),kMaxPendulumLean);
        body.whip*=std::exp(-delta/kWhipSeconds);
        auto lean=unit(off)*pendulum+body.pushed*body.whip;
        if(const float size=length(lean);size>kMaxLean)lean*=kMaxLean/size;
        body.leanX=approach(body.leanX,lean.x,delta,kLeanSeconds);body.leanY=approach(body.leanY,lean.y,delta,kLeanSeconds);
        // Model space of his skeleton at the root after this frame's move.
        const auto predicted=root+rootVelocity*delta;
        const float inverse=1.0f/body.scale;
        const auto toModel=[&](const RE::NiPoint3& p) {
            const float dx=p.x-predicted.x,dy=p.y-predicted.y;
            return RE::NiPoint3{(dx*c-dy*s)*inverse,(dx*s+dy*c)*inverse,(p.z-predicted.z)*inverse};
        };
        const float w=body.weight*body.weight*(3.0f-2.0f*body.weight);
        // Arms: a hand on the wound, a struck arm hanging, or the free arm out
        // for balance. A held body walks rather than falls, and the arm may be
        // the one in the hand: it is left to his animation and the hold.
        const float balance=stepping&&!body.held?kBalanceWeight*(std::min)(speed/kBalanceSpeedGame,1.0f):0.0f;
        for(std::size_t arm=0;arm<2;++arm) {
            body.armHold[arm]=(std::max)(0.0f,body.armHold[arm]-delta);
            const bool held=body.armHold[arm]>0.0f;
            const bool clutching=held&&body.clutchArm==static_cast<int>(arm)&&body.woundNode;
            const bool hanging=held&&body.armDropped[arm];
            if(!held){if(body.clutchArm==static_cast<int>(arm))body.clutchArm=-1;body.armDropped[arm]=false;}
            const float side=sideOf(arm);
            float wanted=0.0f;RE::NiPoint3 target=body.handTargets[arm];
            if(clutching){wanted=1.0f;target=toModel(math::localPointToWorld(body.woundNode->world,body.woundLocal));}
            else if(hanging){wanted=0.9f;target={side*kHangSide,kHangForward,kHangHeight};}
            else if(arm==kLeft&&balance>0.0f){wanted=balance;target={side*kBalanceSide,kBalanceForward,kBalanceHeight};}
            body.handTargets[arm]=body.armWeight[arm]>0.01f?body.handTargets[arm]+(target-body.handTargets[arm])*(1.0f-std::exp(-delta/kTargetSeconds)):target;
            body.armWeight[arm]=approach(body.armWeight[arm],wanted,delta,wanted>body.armWeight[arm]?kArmInSeconds:kArmOutSeconds);
        }
        active_ragdoll::PosePlan plan{w,body.drop,(body.leanX*c-body.leanY*s),(body.leanX*s+body.leanY*c),{toModel(body.feet[kRight].at),toModel(body.feet[kLeft].at)},{body.feet[kRight].pitch,body.feet[kLeft].pitch},
            body.hunch,{body.armWeight[kRight],body.armWeight[kLeft]},body.handTargets,body.legShare};
        (void)active_ragdoll::pose(actor,&plan);
        (void)active_ragdoll::steer(actor,&steering);
        // Evidence: how far a planted foot's ragdoll drifts from where it landed.
        if(w>0.99f&&body.legShare>=1.0f)for(std::size_t i=0;i<2;++i)if(!body.feet[i].swinging&&body.ankles[i])
            body.slip=(std::max)(body.slip,length(flat(worldOf(body.ankles[i])-body.feet[i].at)));
    }

    bool Runtime::hold(RE::Actor* actor,Holder holder,const RE::NiPoint3& root,const RE::NiPoint3& velocity,const float* face) noexcept {
        // A seated actor stays in his furniture (PLANCK).
        if(!actor||holder>=Holder::Count||!active_ragdoll::owns(actor)||active_ragdoll::seated(actor))return false;
        if(!std::isfinite(root.x)||!std::isfinite(root.y)||!std::isfinite(velocity.x)||!std::isfinite(velocity.y)||(face&&!std::isfinite(*face)))return false;
        auto* body=find(actor,actor->GetFormID());
        if(!body) {
            for(auto& slot:_bodies)if(!slot.actor){slot={actor,actor->GetFormID(),actor->GetHandle()};body=&slot;break;}
            if(!body)return false;
            if(!begin(*body,actor,false,"hold")){*body={};return false;}
        }
        body->tethers[static_cast<std::size_t>(holder)]={flat(root),flat(velocity),0.0f};
        // The hands say each update whether he turns to a heading; a blade only ever gives one.
        if(face){body->faces=true;body->face=*face;}
        else if(holder==Holder::Hands)body->faces=false;
        // A body on its way out (caught himself, or let go a moment ago) is taken again.
        body->ending=false;
        return true;
    }
    void Runtime::update(const ni::Frame& frame) noexcept {
        if(frame.menuBlocked)return;
        const float delta=std::isfinite(frame.deltaSeconds)?std::clamp(frame.deltaSeconds,0.0f,0.1f):0.0f;
        _logBudget=(std::min)(kLogBurst,_logBudget+delta*kLogPerSecond);
        answerPushes(delta);
        for(auto& body:_bodies) {
            if(!body.actor)continue;
            auto* actor=owned(body.actor,body.form);
            if(!actor||reinterpret_cast<std::uintptr_t>(actor->Get3D())!=body.root){end(body,nullptr,"no longer an active ragdoll");continue;}
            // The holders that still have him, and the mean of what they want.
            RE::NiPoint3 wanted{},wantedVelocity{};float live=0.0f;
            body.firm=false;
            for(std::size_t i=0;i<body.tethers.size();++i) {
                auto& tether=body.tethers[i];
                tether.age+=delta;
                if(tether.age<=kHoldLapseSeconds){wanted+=tether.root;wantedVelocity+=tether.velocity;live+=1.0f;body.firm|=i!=static_cast<std::size_t>(Holder::Hands);}
            }
            const bool was=body.held;
            body.held=live>0.0f;
            if(body.held){body.tether=wanted*(1.0f/live);body.tetherVelocity=wantedVelocity*(1.0f/live);}
            else if(was) {
                // Let go: he keeps the speed he was taken at and catches himself as after a push.
                body.sincePush=0.0f;body.faces=false;
                if(const float speed=length(body.velocity);speed>kMaxPushGame)body.velocity*=kMaxPushGame/speed;
                if(!body.legs){body.ending=true;body.reason="let go";}
            }
            // Taken by his root alone because the drive had no pose of his
            // legs yet: a ragdoll added a moment ago, as when a stab stands a
            // seated NPC up and he is taken again. Once it has, his feet step.
            if(body.held&&!body.legs&&!body.legsTried&&active_ragdoll::poseReady(actor)) {
                body.legsTried=true;
                Body stepping{body.actor,body.form,body.handle};
                if(begin(stepping,actor,true,"hold, his legs now posed")) {
                    stepping.tethers=body.tethers;stepping.tether=body.tether;stepping.tetherVelocity=body.tetherVelocity;
                    stepping.held=true;stepping.faces=body.faces;stepping.face=body.face;stepping.legsTried=true;
                    stepping.elapsed=body.elapsed;stepping.pushes=body.pushes;stepping.sincePush=body.sincePush;stepping.peak=body.peak;stepping.start=body.start;
                    body=stepping;
                }
            }
            const auto root=actor->GetPosition();const float heading=actor->data.angle.z;
            body.elapsed+=delta;body.sincePush+=delta;
            step(body,root,heading,delta);
            if(!body.held&&!body.ending&&body.sincePush>kBackstopSeconds){body.ending=true;body.velocity={};body.reason="backstop: still stepping at the time limit";}
            const auto toCentre=flat(body.centre-root)*kRootGain;
            auto velocity=body.ending?toCentre:body.velocity+toCentre;
            const float fastest=body.held?kMaxHeldRootGame:kMaxRootGame;
            if(const float size=length(velocity);size>fastest)velocity*=fastest/size;
            const float turn=body.held&&body.faces?std::clamp(std::remainder(body.face-heading,6.2831853f)*kTurnGain,-kTurnMax,kTurnMax):0.0f;
            // Held, he fights on, but for the moment a push staggers him.
            const bool attacks=body.held&&(body.pushes==0||body.sincePush>kHeldStaggerSeconds);
            publish(body,actor,root,heading,velocity,turn,attacks,delta);
            if(body.ending&&body.weight<=0.0f)end(body,actor,body.reason?body.reason:"caught himself");
        }
    }
    void Runtime::clear() noexcept {
        for(auto& body:_bodies)if(body.actor)end(body,nullptr,"cleared");
        for(auto& reaction:_reactions)if(reaction.actor)drop(reaction,"cleared");
    }
}
