#include "BladePenetration.h"
#include "ActiveRagdoll.h"
#include "BladeMeasure.h"
#include "Configuration.h"
#include "Decals.h"
#include "PhysicalMeleePolicy.h"
#include "ShotStumbles.h"
#include "Telemetry.h"
#include <RE/Bethesda/Actor.h>
#include <RPS/Runtime/PhysicsApi.h>
#include <RPS/Runtime/Shape.h>
#include <RPS/Runtime/WorldAccess.h>
#include <chrono>
#include <limits>
#include <spdlog/spdlog.h>

namespace scissors {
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
        // A pushed-in entry still breaks the skin: at least a fifth of the
        // weapon's damage (the deep hit that follows deals the rest).
        constexpr float kEntryMinimumDamageScale=0.2f;
        constexpr float kNaN=std::numeric_limits<float>::quiet_NaN();
        havok::physics::Vector4 havokPoint(const RE::NiPoint3& game,float scale){return {game.x*scale,game.y*scale,game.z*scale,0};}
        RE::NiPoint3 scaled(const RE::NiPoint3& v,float s){return {v.x*s,v.y*s,v.z*s};}
        RE::NiPoint3 sum(const RE::NiPoint3& a,const RE::NiPoint3& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        // BladeStabMode 1: the blade's line holds the wound (blade authority).
        bool bladeAuthority(){return Configuration::instance().tuning(config::Number::BladeStabMode)>=0.5f;}
    }
    bool BladePenetration::resolve(Services& api,const ni::WeaponFrame& frame,blade::Blade& result) {
        result={};
        if(_generation!=frame.generation) {
            _generation=frame.generation;_source=ni::kInvalidBody;_sourceTip={};_sourceAxis={0.0f,1.0f,0.0f};_equippedAt=milliseconds();
            const auto family=blade::family(frame.form);
            if(family!=blade::Family::None) {
                _resistance=blade::resistance(family);
                std::array<ni::WeaponSource,ni::kMaxWeaponSources> sources{};std::uint32_t count=0;
                if(api.native->copyWeaponSources(api.owner,_slot,sources.data(),static_cast<std::uint32_t>(sources.size()),&count)!=Status::Ok)return false;
                count=(std::min)(count,static_cast<std::uint32_t>(sources.size()));
                constexpr rock::api::Point3 direction{0,1,0};
                for(std::uint32_t i=0;i<count;++i) {
                    const auto* profile=blade::sourceProfile(family,sources[i].name);if(!profile)continue;
                    ni::SourceGeometry geometry{};
                    const bool read=api.native->getSourceGeometry(api.owner,_slot,sources[i].body,&direction,&geometry)==Status::Ok&&geometry.valid&&
                        geometry.generation==frame.generation&&geometry.triangleCount&&geometry.boundsLocal.valid;
                    if(!read||!blade::matchesSourceBounds(*profile,fromApi(geometry.boundsLocal.min),fromApi(geometry.boundsLocal.max))) {
                        // A profiled name whose mesh is another (a mod's replacement blade).
                        spdlog::info("BLADE profile: slot={} form={:08X} source='{}' read={} bounds=({:.3f},{:.3f},{:.3f})-({:.3f},{:.3f},{:.3f}) matches no profile",
                            _slot,frame.form,sources[i].name,read,geometry.boundsLocal.min.x,geometry.boundsLocal.min.y,geometry.boundsLocal.min.z,
                            geometry.boundsLocal.max.x,geometry.boundsLocal.max.y,geometry.boundsLocal.max.z);
                        continue;
                    }
                    if(_source!=ni::kInvalidBody){_source=ni::kInvalidBody;break;}
                    _source=sources[i].body;_sourceTip=fromApi(geometry.supportPointLocal);
                }
                spdlog::info("BLADE profile: slot={} form={:08X} generation={:016X} supported={} source={}",_slot,frame.form,frame.generation,_source!=ni::kInvalidBody,_source);
            }
            if(_source==ni::kInvalidBody) {
                // No profile, or a blade mesh no profile matches: the blade
                // measured from its collision sources. Only a point enters him.
                blade::Measured measured{};
                if(native_melee::classifyEquipped(frame.form,_slot)!=native_melee::Owner::Blade||!blade::measure(api,_slot,frame,measured))return false;
                if(!measured.pointed) {
                    spdlog::info("BLADE profile: slot={} form={:08X} generation={:016X} measured source={} has no point; it does not penetrate",_slot,frame.form,frame.generation,measured.source);
                    return false;
                }
                _resistance=blade::resistance(family!=blade::Family::None?family:measured.family);
                _source=measured.source;_sourceTip=measured.tipSource;_sourceAxis=measured.tipAxisSource;
                spdlog::info("BLADE profile: slot={} form={:08X} generation={:016X} measured source={} length={:.1f}",_slot,frame.form,frame.generation,_source,measured.length);
            }
        }
        if(_source==ni::kInvalidBody)return false;
        ni::SourceGeometry geometry{};
        if(api.native->getSourceGeometry(api.owner,_slot,_source,nullptr,&geometry)!=Status::Ok||!geometry.valid||geometry.generation!=frame.generation)return false;
        const auto source=fromApi(geometry.sourceInWeapon);
        result.tipLocal=math::localPointToWorld(source,_sourceTip);
        result.valid=physics_math::isFinitePoint(result.tipLocal)&&blade::normalized(math::localVectorToWorld(source,_sourceAxis),result.axisLocal);
        return result.valid;
    }
    bool BladePenetration::matches(const havok::BodySample& body) const {
        if(_contact.world!=_world||body.identity!=_contact.target)return false;
        // An NPC's limbs move between BipedNoCC (33) and Biped (8) when its
        // ragdoll enters or leaves the world; the body and blade stay.
        const auto layer=body.filter&0x7F;
        return layer==_contact.layer||(penetrable(layer)&&penetrable(_contact.layer));
    }
    bool BladePenetration::target(Services& api,havok::BodySample& body) {
        return _contact.valid&&api.read(_contact.target.body,body)&&matches(body);
    }
    void BladePenetration::contact(Services& api,const ni::Contact& event) {
        if(!_blade.valid||event.weaponSlot!=_slot||event.frame.world!=_world||event.weapon!=_weapon||!penetrable(event.targetLayer)||
            !event.normalValid||!physics_math::isFinitePoint(fromApi(event.pointWorld)))return;
        havok::BodySample targetBody{},weaponBody{};
        if(!api.read(event.target,targetBody)||!api.read(event.weapon,weaponBody)||!targetBody.motionValid||!weaponBody.motionValid)return;
        const auto point=fromApi(event.pointWorld);
        // B&S's impact velocity: the blade's material at the point against the body's.
        const auto a=weaponBody.pointVelocity(point),b=targetBody.pointVelocity(point);
        RE::NiPoint3 impact{a.x-b.x,a.y-b.y,a.z-b.z};
        if(!physics_math::isFinitePoint(impact))return;
        // ROCK's normal points from the target toward the weapon.
        const auto normal=fromApi(event.normalWorld);
        const float closing=-blade::dot(impact,normal);
        const auto time=milliseconds();
        const bool speculative=event.separationValid&&std::isfinite(event.separationGame)&&event.separationGame>physical_melee::kTouchSlopGame;
        if(_contacts.busy.test_and_set(std::memory_order_acquire))return;
        auto& approach=_contacts.approach;
        const bool recent=approach.body==event.target&&time>=approach.milliseconds&&time-approach.milliseconds<=physical_melee::kApproachMs;
        if(speculative) {
            // Not touching yet: remember how fast it came, for the touch.
            if(!recent||closing>approach.closing)approach={event.target,time,closing,impact};else approach.milliseconds=time;
            _contacts.busy.clear(std::memory_order_release);return;
        }
        float struck=closing;
        if(recent&&approach.closing>closing){impact=approach.impact;struck=approach.closing;}
        // The blade stopped on him or bouncing off must not replace the blow
        // that came first: Update reads this once a frame, after every substep.
        if(const auto& kept=_contacts.value;kept.valid&&kept.world==_world&&kept.generation==_generation&&kept.weapon==_weapon&&
            kept.target==targetBody.identity&&time>=kept.milliseconds&&time-kept.milliseconds<=blade::kImpactKeepMs&&kept.closing>=struck) {
            _contacts.busy.clear(std::memory_order_release);return;
        }
        Contact contact{};contact.valid=true;contact.world=_world;contact.generation=_generation;contact.weapon=_weapon;contact.layer=event.targetLayer;
        contact.milliseconds=time;contact.target=targetBody.identity;contact.impact=impact;contact.closing=struck;
        contact.pointLocal=math::worldPointToLocal(targetBody.world,point);
        contact.intoLocal=math::worldVectorToLocal(targetBody.world,RE::NiPoint3{-normal.x,-normal.y,-normal.z});
        _contacts.value=contact;
        _contacts.busy.clear(std::memory_order_release);
    }
    void BladePenetration::release(Services& api,const char* reason) {
        if(engaged()) {
            if(_slider.valid()) {
                // Off the constraint owner thread the framework queues the removal.
                havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
                if(!guard.active()||!api.havok.constraints.retire(guard,_slider))_slider={};
            }
            spdlog::info("BLADE released: slot={} target={} depth={:.1f}gu skin={} reason={}",_slot,_contact.target.body,_reached-_skinGap,_stage>=Stage::Skin,reason);
            if(telemetry::active()) {
                telemetry::Payload p{};p.event=telemetry::Event::BladeRelease;p.index=static_cast<std::uint8_t>(_slot);
                p.surface=telemetry::Surface::Blade;p.weaponForm=_form;p.targetBody=_contact.target.body;p.value[0]=_depth;p.value[1]=_reached-_skinGap;
                std::snprintf(p.label,sizeof(p.label),"%s",reason);
                telemetry::write(_frameIndex,p);
            }
        }
        _depth=_reached=_friction=_skinGap=0;_exitDepth=kNaN;_skinLocal={};
        _stage=Stage::Free;_pushing=_lodgeMarked=_bladeLine=false;_offLine=0;_push={};
        if(_pair){api.native->clearWeaponContactExclusion(api.owner,_slot);_pair=false;}
        _contact={};_contacts.clear();_catch={};_physicsFailed.store(StepFailure::None,std::memory_order_release);
    }
    bool BladePenetration::attach(Services& api,const havok::BodySample& weaponBody,const havok::BodySample& targetBody,const havok::physics::Transform& anchorPose,
        const RE::NiPoint3& pivot,const RE::NiPoint3& axis,float minimumGame,float maximumGame) {
        // The guide follows the target body; the slider joins the weapon to it.
        const auto fail=[&](const char* what){spdlog::warn("BLADE {}: slot={}",what,_slot);_contact={};return false;};
        if(!_anchor.valid()) {
            const RPS::Runtime::Physics::ShapeFactory shapes{api.havok.module()};
            const float s=kAnchorHalfExtentHavok;
            const std::array<havok::physics::Vector4,8> corners{{{-s,-s,-s,0},{s,-s,-s,0},{-s,s,-s,0},{s,s,-s,0},{-s,-s,s,0},{s,-s,s,0},{-s,s,s,0},{s,s,s,0}}};
            auto shape=shapes.buildConvex(corners,kAnchorConvexRadiusHavok);
            if(!shape||!_anchor.create(api.havok,shape.get(),kAnchorFilter,0,targetBody.raw,"SCISSORS_BladeGuide"))return fail("guide creation unavailable");
        }
        if(!_anchor.place(api.havok,anchorPose))return fail("guide placement failed");
        havok::BodySample placed{};
        const auto wanted=havok::toGame(anchorPose,api.havok.havokToGame());
        if(!api.read(_anchor.id(),placed)||physics_math::translationDeltaGameUnits(wanted,placed.world)>0.05f||
            physics_math::rotationDeltaDegrees(wanted,placed.world)>0.5f)return fail("guide readback mismatch");
        const float toHavok=api.havok.gameToHavok();
        havok::physics::PrismaticConstraintInfo slider{};
        slider.bodyAWorld=weaponBody.raw;slider.bodyBWorld=placed.raw;
        slider.worldPivot=havokPoint(pivot,toHavok);slider.worldAxis={axis.x,axis.y,axis.z,0};
        slider.minimumRelativeDistanceHavok=minimumGame*toHavok;slider.maximumRelativeDistanceHavok=maximumGame*toHavok;
        slider.bodyA={_weapon};slider.bodyB={_anchor.id()};
        {
            havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
            auto created=guard.active()?api.havok.constraints.createAdjustablePrismatic(guard,slider):havok::physics::OwnedConstraintCreateResult{};
            if(!created){spdlog::warn("BLADE slider creation unavailable: slot={} error={}",_slot,static_cast<unsigned>(created.error));_contact={};return false;}
            _slider=std::move(created.constraint);
        }
        if(api.native->setWeaponContactExclusion(api.owner,_slot,&_contact.target)!=Status::Ok){release(api,"pair-unavailable");return false;}
        return true;
    }
    bool BladePenetration::resume(Services& api,const ni::WeaponFrame& frame,const RE::NiTransform& physical,const havok::BodySample& weaponBody,float depth) {
        // The same blade taken again where ROCK kept it lodged: it is already
        // through his skin, so the slider picks up at the depth it reached.
        const auto now=milliseconds();
        if(!_lodge.valid||now<_lodge.milliseconds||now-_lodge.milliseconds>kResumeMs){_lodge={};return false;}
        // Only as the hand takes it: a weapon equipped where it was left.
        // Later, the same wound takes a new stab.
        if(frame.form!=_lodge.form||now-_equippedAt>kResumeWindowMs)return false;
        _contact=_lodge.contact;_contact.world=_world;_contact.weapon=_weapon;_contact.generation=_generation;
        havok::BodySample targetBody{};
        if(!target(api,targetBody)){_contact={};_lodge={};return false;}
        const auto seat=math::composeTransforms(targetBody.world,_lodge.weaponInTarget);
        RE::NiPoint3 axis{},seatAxis{};
        if(!blade::axisWorld(_blade,physical,axis)||!blade::axisWorld(_blade,seat,seatAxis)){_contact={};return false;}
        const auto tipError=blade::difference(math::localPointToWorld(physical,_blade.tipLocal),math::localPointToWorld(seat,_blade.tipLocal));
        // Not where it was left: an ordinary weapon now.
        if(blade::dot(tipError,tipError)>4.0f*4.0f||blade::dot(axis,seatAxis)<0.97f){_contact={};return false;}
        const float extent=(std::max)(depth,blade::kWithdrawalClearanceGame+1);
        const auto tip=math::localPointToWorld(physical,_blade.tipLocal);
        // A resumed blade is held on its line through him, whatever the mode.
        if(!attach(api,weaponBody,targetBody,targetBody.raw,tip,axis,-extent-_lodge.reached,depth+_lodge.skinGap-_lodge.reached))return false;
        _bladeLine=false;
        _sliderShift=_lodge.reached;_pair=true;
        _entry=_lodge.entry;_lastTarget=targetBody.world;_reached=_lodge.reached;_friction=0;
        _skinGap=_lodge.skinGap;_exitDepth=_lodge.exitDepth;_skinLocal=_lodge.skinLocal;_entrySpeed=_lodge.entrySpeed;_part=_lodge.part;
        _stage=(std::max)(Stage::Skin,_lodge.stage);_pushing=false;_offLine=0;_push={};
        _physicsFailed.store(StepFailure::None,std::memory_order_release);api.native->activateWeapon(api.owner,_slot);
        spdlog::info("BLADE resumed: slot={} target={} depth={:.1f}gu after={}ms",_slot,_contact.target.body,_reached-_skinGap,now-_lodge.milliseconds);
        _lodge={};
        return true;
    }
    void BladePenetration::retire(Services& api) {
        // Let go while in him: ROCK keeps the loose blade lodged (the mark we
        // sent this frame); remember it for when the hand takes it again.
        if(engaged()&&_lodgeMarked&&_contact.valid) {
            _lodge={true,_form,milliseconds(),_contact,_entry,math::composeTransforms(math::invertTransform(_lastTarget),_lastPhysical),
                _reached,_skinGap,_exitDepth,_entrySpeed,_skinLocal,_part,_stage};
        }
        release(api,"weapon-retired");_anchor.retire(api.havok);_blade={};_world=0;_generation=0;
        _source=_weapon=ni::kInvalidBody;
    }
    void BladePenetration::update(Services& api,const ni::WeaponFrame& frame,ni::WeaponCommand& output,Insertion& insertion) {
        insertion={};
        // Leaving penetration hands the weapon back to ROCK's own drive this frame.
        const auto abandon=[&](const char* reason){spdlog::warn("BLADE abandoned: slot={} {}",_slot,reason);release(api,reason);};
        _frameIndex=frame.frame.sample.frameIndex;_form=frame.form;
        const auto requested=fromApi(frame.requestedWeapon);
        const bool active=engaged();
        // A slider lost outside release() leaves no stage behind.
        if(!active&&_stage>=Stage::Gap)_stage=Stage::Free;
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
        if(!_blade.valid||frame.supportOwnsPose){dropCatch();return;}
        const float depth=frame.primaryGripValid?blade::maximumDepth(_blade,fromApi(frame.primaryGripLocal),_scale,frame.frame.havokToGame):0;
        if(depth<=0){if(active)abandon("grip-depth-unavailable");return;}
        const float extent=(std::max)(depth,blade::kWithdrawalClearanceGame+1);
        const float toHavok=api.havok.gameToHavok();
        const float perMeter=frame.frame.havokToGame>0?frame.frame.havokToGame:1;
        const float delta=frame.frame.deltaSeconds;
        const bool timed=std::isfinite(delta)&&delta>0.000001f&&delta<=0.1f;
        // The slider's travel runs from the tip's first contact: through the
        // gap to the skin, then in until the hand's clearance.
        if(_slider.valid()&&depth!=_depth) {
            havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
            if(!guard.active()||!api.havok.constraints.setPrismaticLimits(guard,_slider,(-extent-_sliderShift)*toHavok,
                (depth+_skinGap-_sliderShift)*toHavok)){abandon("slider-limits-unavailable");return;}
            api.native->activateWeapon(api.owner,_slot);
        }
        _depth=depth;
        havok::BodySample weaponBody{};
        if(!api.read(_weapon,weaponBody)){if(active)abandon("weapon-body-unavailable");return;}
        const auto physical=blade::weaponFromBody(weaponBody.world,_center,_scale);
        havok::BodySample targetBody{};
        bool resumed=false;
        if(!active&&_lodge.valid&&_stage!=Stage::Caught)resumed=resume(api,frame,physical,weaponBody,depth);
        if(resumed) {
            if(!target(api,targetBody)){abandon("target-lost");return;}
        } else if(!active) {
            Contact candidate{};const auto now=milliseconds();
            // The pose that judges the stab: the blade as it is, or as it was caught.
            RE::NiTransform gauge=physical;
            float caughtSpeed=-1.0f;
            if(_stage==Stage::Caught) {
                _contact=_catch.contact;
                if(!target(api,targetBody)){dropCatch();_contact={};return;}
                gauge=math::composeTransforms(targetBody.world,_catch.weaponInTarget);
                RE::NiPoint3 caught{};
                if(!blade::axisWorld(_blade,gauge,caught)){dropCatch();_contact={};return;}
                const auto offset=blade::difference(math::localPointToWorld(requested,_blade.tipLocal),math::localPointToWorld(gauge,_blade.tipLocal));
                const float along=blade::dot(offset,caught);
                const auto side=blade::difference(offset,scaled(caught,along));
                const float slip=std::sqrt(blade::dot(side,side));
                const char* letGo=along<-blade::kCatchBackGame?"drawn-back":!(slip<=blade::kCatchSlipGame)?"off-line":
                    now-_catch.start>blade::kCatchMs?"timeout":nullptr;
                if(letGo) {
                    spdlog::info("BLADE catch released: slot={} target={} reason={} press={:.1f}gu slip={:.1f}gu after={}ms",
                        _slot,_catch.contact.target.body,letGo,along,slip,now-_catch.start);
                    dropCatch();_contact={};return;
                }
                if(along<blade::pressureLead(0.0f)) {
                    // Hold the tip where it met him, nudged on along the blade.
                    auto hold=gauge;hold.translate=sum(hold.translate,scaled(caught,0.3f));
                    output.result=ni::DriveResult::Controlled;output.requestedWeapon=toApi(hold);output.presentation=toApi(physical);
                    return;
                }
                // It enters on the push; it struck him at the speed it arrived with.
                caughtSpeed=std::sqrt(blade::dot(_catch.contact.impact,_catch.contact.impact))/perMeter;
                candidate=_catch.contact;candidate.milliseconds=now;candidate.impact={};dropCatch();
            } else {
                if(_contacts.busy.test_and_set(std::memory_order_acquire))return;
                candidate=_contacts.value;
                _contacts.busy.clear(std::memory_order_release);
                if(!candidate.valid||candidate.world!=_world||candidate.generation!=_generation||candidate.weapon!=_weapon||
                    now<candidate.milliseconds||now-candidate.milliseconds>blade::kImpactKeepMs)return;
                _contact=candidate;if(!target(api,targetBody)){_contact={};return;}
            }
            auto* reference=api.havok.reference(targetBody);
            if(!reference||reference->GetFormType()!=RE::ENUM_FORM_ID::kACHR||reference==RE::PlayerCharacter::GetSingleton()){_contact={};return;}
            const auto& targetPose=targetBody.world;
            const auto point=math::localPointToWorld(targetPose,candidate.pointLocal);
            RE::NiPoint3 into{};
            if(!blade::normalized(math::localVectorToWorld(targetPose,candidate.intoLocal),into)){_contact={};return;}
            auto entry=blade::evaluateEntry(_blade,gauge,requested,point,into,candidate.impact,perMeter);
            const auto notTaken=[&](const char* reason) {
                // Rate-limited: a blade resting on him is a candidate every frame.
                // The first refusal on a body is always logged: it is the stab
                // as it arrived, where later ones are the blade bouncing off.
                if(const auto now=milliseconds();now-_lastRefusalLog>=1000||candidate.target.body!=_lastRefusalBody) {
                    _lastRefusalLog=now;_lastRefusalBody=candidate.target.body;
                    spdlog::info("BLADE entry not taken: slot={} target={} reason={} tipDistance={:.1f}gu normal={:.2f} speed={:.2f}m/s travel={:.2f} press={:.1f}gu pressCos={:.2f}",
                        _slot,candidate.target.body,reason,entry.tipDistance,entry.normalCosine,entry.speedMeters,entry.travelCosine,entry.pressure,entry.pressureCosine);
                }
                _contact={};
            };
            if(!entry.moving&&!entry.catchable){notTaken("motion");return;}
            RE::NiPoint3 axis{};if(!blade::axisWorld(_blade,gauge,axis)){_contact={};return;}
            // The skin along the blade's line, posed as drawn: the shape the
            // tip met can stand off it or lie inside it. Searched only for a
            // stab moving, pressed or catching, since it skins the mesh on the CPU.
            const auto tip=math::localPointToWorld(gauge,_blade.tipLocal);
            auto* root=reference->Get3D();
            decals::Crossing crossing{};
            const auto start=sum(tip,scaled(axis,-blade::kSkinSearchBackGame));
            const float length=blade::kSkinSearchBackGame+blade::kSkinMaximumGapGame+depth+2.0f;
            if(!root||!decals::crossSkin(root,start,axis,length,0.0f,crossing)||!crossing.found) {
                if(!_skinUnavailableLogged&&!root){_skinUnavailableLogged=true;spdlog::warn("BLADE entry: target without 3D; slot={}",_slot);}
                // Which of his meshes the line met, and why none gave a skin.
                if(const auto stamp=milliseconds();root&&(candidate.target.body!=_lastSkinLogBody||stamp-_lastSkinLog>=1000)) {
                    _lastSkinLog=stamp;_lastSkinLogBody=candidate.target.body;
                    const auto* actor=reference->As<RE::Actor>();
                    spdlog::info("BLADE skin search failed: slot={} target={} layer={} form={:08X} dead={} posed={} unreadable={} boundMissed={} boundMiss={:.1f}gu culled={} other={} nearby={} length={:.1f}gu tipDistance={:.1f}gu normal={:.2f} speed={:.2f}m/s travel={:.2f}",
                        _slot,candidate.target.body,candidate.layer,reference->GetFormID(),actor&&actor->IsDead(true),crossing.posed,crossing.unreadable,crossing.boundMissed,crossing.boundMiss,
                        crossing.culled,crossing.other,crossing.nearby,length,entry.tipDistance,entry.normalCosine,entry.speedMeters,entry.travelCosine);
                }
                notTaken("no-skin-on-line");return;
            }
            const float gap=crossing.entry-blade::kSkinSearchBackGame;
            if(gap>blade::kSkinMaximumGapGame){notTaken("skin-too-far");return;}
            if(depth+gap<=0.5f){notTaken("no-room-past-skin");return;}
            // The angle is judged against his skin, not the shape the tip met.
            RE::NiPoint3 skinInto{};
            if(!blade::normalized(scaled(crossing.entryNormal,-1.0f),skinInto)){notTaken("skin-normal");return;}
            entry=blade::evaluateEntry(_blade,gauge,requested,point,skinInto,candidate.impact,perMeter);
            const bool pressed=entry.catchable&&entry.normalCosine>=blade::kEntryNormalCosine;
            if(pressed) {
                // A slow tip on his skin: it catches there while the push builds.
                _catch={candidate,math::composeTransforms(math::invertTransform(targetPose),physical),now};_stage=Stage::Caught;
                spdlog::info("BLADE caught: slot={} target={} speed={:.2f}m/s travel={:.2f} normal={:.2f} press={:.1f}gu skinGap={:.1f}gu",
                    _slot,candidate.target.body,entry.speedMeters,entry.travelCosine,entry.normalCosine,entry.pressure*entry.pressureCosine,gap);
                auto hold=physical;hold.translate=sum(hold.translate,scaled(axis,0.3f));
                output.result=ni::DriveResult::Controlled;output.requestedWeapon=toApi(hold);output.presentation=toApi(physical);
                return;
            }
            if(!entry.accepted){notTaken("skin-angle");return;}
            // Blade authority pins a body the engine simulates (hknp flags: 2
            // dynamic, 4 keyframed). A keyframed limb follows its animation
            // whatever pushes it, so the blade is held on his line instead.
            if(bladeAuthority()&&(targetBody.flags&6)==2) {
                if(api.native->setWeaponContactExclusion(api.owner,_slot,&_contact.target)!=Status::Ok){notTaken("pair-unavailable");return;}
                _bladeLine=true;
            }
            // Otherwise the slider runs from the tip at first contact: out by
            // the withdrawal extent, in through the gap and up to the grip;
            // its axial friction is the resistance once inside the skin.
            else if(!attach(api,weaponBody,targetBody,targetBody.raw,tip,axis,-extent,depth+gap))return;
            _sliderShift=0;
            _pair=true;_entry=math::composeTransforms(math::invertTransform(targetPose),physical);_lastTarget=targetPose;_reached=0;_friction=0;
            _stage=Stage::Gap;_pushing=false;_offLine=0;_push={};
            // The far side is where the blade's line comes out of him within
            // its reach. The last skin it meets is not that when the blade
            // ends inside him: the body under a plate or a coat lies a few
            // units past the entry and would read as a way through.
            _skinGap=gap;_exitDepth=crossing.leaves&&crossing.leave>crossing.entry+0.5f?crossing.leave-crossing.entry:kNaN;
            _skinLocal=math::worldPointToLocal(targetPose,sum(tip,scaled(axis,gap)));
            _entrySpeed=caughtSpeed>=0.0f&&std::isfinite(caughtSpeed)?caughtSpeed:entry.speedMeters;
            const auto* owner=reinterpret_cast<RE::NiAVObject*>(targetBody.identity.ownerNode);
            const std::string_view bone=owner&&owner->name.c_str()?owner->name.c_str():"";
            _part=blade::part(bone);
            _physicsFailed.store(StepFailure::None,std::memory_order_release);api.native->activateWeapon(api.owner,_slot);
            spdlog::info("BLADE entered: slot={} line={} weapon={} target={} layer={} bone={} by={} speed={:.2f}m/s travel={:.2f} normal={:.2f} press={:.1f}gu skinGap={:.1f}gu through={:.1f}gu maximumDepth={:.1f}gu",
                _slot,_bladeLine?"blade":"body",_weapon,_contact.target.body,_contact.layer,bone,entry.impact?"impact":"pressure",entry.speedMeters,entry.travelCosine,entry.normalCosine,
                entry.pressure*entry.pressureCosine,gap,std::isfinite(_exitDepth)?_exitDepth:-1.0f,depth);
            if(telemetry::active()) {
                telemetry::Payload p{};p.event=telemetry::Event::BladeEnter;p.index=static_cast<std::uint8_t>(_slot);
                p.surface=telemetry::Surface::Blade;p.weaponForm=_form;p.actorForm=reference->GetFormID();
                p.targetBody=_contact.target.body;p.targetLayer=_contact.layer;p.value[0]=depth;p.value[1]=gap;
                for(int i=0;i<3;++i)p.point[i]=(&point.x)[i];
                telemetry::write(_frameIndex,p);
            }
        } else if(!target(api,targetBody)){abandon("target-lost");return;}
        else _contact.layer=targetBody.filter&0x7F;
        const auto& targetPose=targetBody.world;
        const float limit=depth+_skinGap;
        auto command=blade::guide(_blade,_entry,targetPose,requested,limit);
        auto actual=blade::guide(_blade,_entry,targetPose,physical,limit);
        // Under blade authority the hand's pose is the command, short of the
        // grip going in, and depth is the tip's past the wound along the
        // blade (plus the gap the slider would have measured from the first
        // contact). woundOff: the wound off the blade's line.
        RE::NiPoint3 woundOff{};
        if(_bladeLine) {
            const auto wound=math::localPointToWorld(targetPose,_skinLocal);
            const auto depthOf=[&](const RE::NiTransform& weapon,RE::NiPoint3& lineAxis,RE::NiPoint3& lineTip) {
                if(!blade::axisWorld(_blade,weapon,lineAxis))return kNaN;
                lineTip=math::localPointToWorld(weapon,_blade.tipLocal);
                return blade::dot(blade::difference(lineTip,wound),lineAxis)+_skinGap;
            };
            RE::NiPoint3 requestedAxis{},requestedTip{},physicalAxis{},physicalTip{};
            command={requested,depthOf(requested,requestedAxis,requestedTip),true};
            const float excess=command.requestedDepth-limit;
            if(excess>0.0f)command.weaponWorld.translate=sum(command.weaponWorld.translate,scaled(requestedAxis,-excess));
            actual={physical,depthOf(physical,physicalAxis,physicalTip),true};
            const auto fromTip=blade::difference(wound,physicalTip);
            woundOff=blade::difference(fromTip,scaled(physicalAxis,blade::dot(fromTip,physicalAxis)));
            command.valid=physics_math::isFiniteTransform(command.weaponWorld)&&std::isfinite(command.requestedDepth)&&std::isfinite(actual.requestedDepth);
        }
        if(!command.valid||!actual.valid){abandon("invalid-guide");return;}
        if(blade::withdrawn(command.requestedDepth,actual.requestedDepth)){release(api,_stage>=Stage::Skin?"withdrawn":"withdrawn-before-skin");return;}
        if(physics_math::translationDeltaGameUnits(requested,physical)>frame.recoveryDistanceGame){abandon("tracking-discontinuity");return;}
        // The physical point, not the controller, decides depth: from the
        // first contact, and past the skin.
        const float reached=actual.requestedDepth;
        const float inSkin=reached-_skinGap;
        RE::NiPoint3 axis{};
        const bool axial=blade::axisWorld(_blade,actual.weaponWorld,axis);
        // Resistance: Blade & Sorcery's damper on the blade's axial speed,
        // in or out, as the slider's axial friction for the next step. Only
        // flesh resists: through the shape's gap and once the tip is back
        // out of the skin, the blade slides free.
        if(timed&&_slider.valid()) {
            const float rate=(reached-_reached)/delta/perMeter;
            const float friction=std::isfinite(rate)&&inSkin>0?(rate>=0?_resistance.in:_resistance.out)*std::abs(rate):0.0f;
            if(std::abs(friction-_friction)>1.0f||(friction==0.0f&&_friction!=0.0f)) {
                havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
                if(guard.active()&&api.havok.constraints.setPrismaticFriction(guard,_slider,friction))_friction=friction;
            }
        }
        // The hand off the blade's line. A stuck blade holds the hand only so
        // far and so long: past the tear-out distance or turn for the tear-out
        // time it comes out, and the deeper it is the more of both it takes
        // (BladePolicy). Short of that, the hand pushes a dynamic limb sideways
        // with a limited force (B&S couples two force-limited drives: the
        // hand's and the creature's pins).
        RE::NiPoint3 lateral{};float lateralDistance=0;
        const float tearDistance=blade::tearOutDistance(inSkin);
        if(axial&&_bladeLine) {
            // The pin could not hold him: the wound off the blade's line past
            // the tear-out distance for kPinTearSeconds.
            lateral=scaled(woundOff,-1.0f);
            lateralDistance=std::sqrt(blade::dot(lateral,lateral));
            const bool off=std::isfinite(lateralDistance)&&lateralDistance>tearDistance;
            _offLine=off?_offLine+(timed?delta:0.0f):0.0f;
            if(_offLine>=blade::kPinTearSeconds) {
                spdlog::info("BLADE pulled off: slot={} target={} wound={:.1f}gu off the blade's line of {:.1f}gu for={:.0f}ms depth={:.1f}gu",
                    _slot,_contact.target.body,lateralDistance,tearDistance,_offLine*1000.0f,inSkin);
                release(api,"pulled-off");return;
            }
        }
        else if(axial) {
            const auto offset=blade::difference(requested.translate,physical.translate);
            const float along=blade::dot(offset,axis);
            lateral={offset.x-axis.x*along,offset.y-axis.y*along,offset.z-axis.z*along};
            lateralDistance=std::sqrt(blade::dot(lateral,lateral));
            RE::NiPoint3 requestedAxis{};
            const bool turned=blade::axisWorld(_blade,requested,requestedAxis)&&blade::dot(requestedAxis,axis)<blade::kTearOutCosine;
            const bool off=(std::isfinite(lateralDistance)&&lateralDistance>tearDistance)||turned;
            _offLine=off?_offLine+(timed?delta:0.0f):0.0f;
            if(_offLine>=blade::tearOutSeconds(inSkin)) {
                spdlog::info("BLADE torn out: slot={} target={} off={:.1f}gu of {:.1f}gu turned={} for={:.0f}ms depth={:.1f}gu",
                    _slot,_contact.target.body,lateralDistance,tearDistance,turned,_offLine*1000.0f,inSkin);
                release(api,"torn-out");return;
            }
        }
        // Past his skin the blade holds him as a hand on a limb does: his
        // balance keeps his root where the wound stays on the hand's blade
        // (stumbles::Runtime::hold), so he neither walks nor runs off it and
        // goes where the blade takes him. Only the hand moves the blade along
        // itself. A hand faster than his feet still tears it out (above).
        if(axial&&inSkin>0&&_stage>=Stage::Skin&&api.balance&&std::isfinite(lateralDistance))
            if(auto* reference=api.havok.reference(targetBody);reference&&reference->GetFormType()==RE::ENUM_FORM_ID::kACHR) {
                auto* actor=static_cast<RE::Actor*>(reference);
                (void)api.balance->hold(actor,_slot==0?stumbles::Holder::BladeRight:stumbles::Holder::BladeLeft,sum(actor->GetPosition(),lateral),{});
            }
        _pushing=false;
        if(axial&&inSkin>0&&(targetBody.flags&6)==2&&std::isfinite(lateralDistance)&&lateralDistance>0.05f) {
            // Under blade authority the physics step pins him (pin).
            if(!_bladeLine) {
                const float force=(std::min)(blade::kPushMaxNewtons,lateralDistance/perMeter*blade::kPushNewtonsPerMeter);
                _push=scaled(lateral,force/lateralDistance);_pushing=true;
            }
            // His limb gives way to the blade as it does to a hand holding it.
            if(auto* reference=api.havok.reference(targetBody);reference&&reference->GetFormType()==RE::ENUM_FORM_ID::kACHR)
                active_ragdoll::giveWay(reference,_contact.target.body,(std::min)(1.0f,lateralDistance/tearDistance));
        }
        const float speed=timed?(std::max)(0.0f,(reached-_reached)/delta):0.0f;
        const auto penetration=blade::penetration(_part);
        const auto skin=math::localPointToWorld(targetPose,_skinLocal);
        const auto event=[&](float scale,const char* kind,native_melee::Phase phase) {
            insertion={_contact.target,skin,axis,scaled(axis,speed),scale,inSkin,phase,true};
            spdlog::info("BLADE {}: slot={} target={} depth={:.1f}gu speed={:.2f}m/s damageScale={:.2f}",kind,_slot,_contact.target.body,inSkin,speed/perMeter,scale);
        };
        // The tip breaking the skin strikes once, as it went in (PhysicalMelee
        // skips it when the stroke's own contact already struck him).
        if(axial&&_stage==Stage::Gap&&inSkin>0) {
            _stage=Stage::Skin;
            event((std::max)(physical_melee::damageScale(physical_melee::Kind::Pierce,_entrySpeed),kEntryMinimumDamageScale),"entry",native_melee::Phase::Entry);
        } else if(axial&&_stage==Stage::Skin&&inSkin>=(std::min)(penetration.deepDepthMeters*perMeter,depth)) {
            _stage=Stage::Deep;event(penetration.deepDamageScale,"deep",native_melee::Phase::Deep);
        } else if(axial&&_stage==Stage::Deep&&std::isfinite(_exitDepth)&&inSkin>=(std::max)(_exitDepth,blade::kSkewerDepthMeters*perMeter)) {
            // Blade & Sorcery's skewer: the tip has left the skin on the far side.
            _stage=Stage::Skewered;event(penetration.skewerDamageScale,"skewer",native_melee::Phase::Skewer);
        }
        _reached=reached;_lastPhysical=physical;
        output.result=ni::DriveResult::Controlled;output.requestedWeapon=toApi(command.weaponWorld);output.presentation=toApi(physical);
        // Past his skin the blade is held by him: let go now and ROCK leaves it
        // lodged in this body instead of dropping it.
        _lodgeMarked=_stage>=Stage::Skin&&inSkin>0;
        if(_lodgeMarked){output.lodged=1;output.lodgeTarget=_contact.target;}
    }
    bool BladePenetration::step(Services& api,const ni::Frame& frame) {
        if(!engaged())return true;
        havok::BodySample body{};
        if(_physicsFailed.load(std::memory_order_acquire)!=StepFailure::None)return false;
        const auto fail=[&](StepFailure failure){_physicsFailed.store(failure,std::memory_order_release);return false;};
        if(frame.world!=_world)return fail(StepFailure::World);
        if(!_contact.valid||!api.read(_contact.target.body,body))return fail(StepFailure::TargetRead);
        if(!matches(body))return fail(StepFailure::TargetIdentity);
        if(!frame.timingValid||frame.timingFallback||!std::isfinite(frame.substepSeconds)||frame.substepSeconds<=0.000001f||frame.substepSeconds>0.25f)return fail(StepFailure::Timing);
        if(physics_math::translationDeltaGameUnits(_lastTarget,body.world)>physics_math::kDivergenceTeleportDistanceGameUnits)return fail(StepFailure::Teleport);
        if(physics_math::rotationDeltaDegrees(_lastTarget,body.world)>90)return fail(StepFailure::Rotation);
        if(_bladeLine) {
            _lastTarget=body.world;
            // A limb that went keyframed (his ragdoll left the world) follows
            // its bone: nothing to pin, and the tear-out judges the rest.
            if((body.flags&6)==2)(void)pin(api,body,frame.substepSeconds);
            return true;
        }
        if(!_anchor.drive(api.havok,body.raw,frame.substepSeconds))return fail(StepFailure::Anchor);
        _lastTarget=body.world;
        // hknp body flags: 2 dynamic, 4 keyframed. A keyframed shape follows its bone.
        if(_pushing&&(body.flags&6)==2&&!push(api,body,frame.substepSeconds))_pushing=false;
        return true;
    }
    bool BladePenetration::push(Services& api,const havok::BodySample& body,float seconds) {
        // The hand's push for this substep, at the wound.
        const auto at=math::localPointToWorld(body.world,_skinLocal);
        const RE::NiPoint3 impulse=scaled(_push,seconds);
        if(!physics_math::isFinitePoint(impulse)||!physics_math::isFinitePoint(at))return false;
        havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
        if(!guard.active())return false;
        const float toHavok=api.havok.gameToHavok();
        return havok::physics::Api{api.havok.module(),api.havok.world()}.applyImpulseAt(guard,havok::physics::BodyId{_contact.target.body},
            {impulse.x,impulse.y,impulse.z,0.0f},havokPoint(at,toHavok));
    }
    bool BladePenetration::pin(Services& api,const havok::BodySample& body,float seconds) {
        havok::BodySample weaponBody{};
        if(!api.read(_weapon,weaponBody)||!weaponBody.motionValid||!body.motionValid)return false;
        const auto physical=blade::weaponFromBody(weaponBody.world,_center,_scale);
        RE::NiPoint3 axis{};
        if(!blade::axisWorld(_blade,physical,axis))return false;
        const auto tip=math::localPointToWorld(physical,_blade.tipLocal);
        const auto wound=math::localPointToWorld(body.world,_skinLocal);
        const auto fromTip=blade::difference(wound,tip);
        const float along=blade::dot(fromTip,axis);
        const auto onLine=sum(tip,scaled(axis,along));       // the blade's point level with the wound
        const float inSkin=-along;                             // the tip's depth past the wound
        const float perMeter=api.havok.havokToGame();
        if(!(perMeter>0.0f)||!(seconds>0.0f))return false;
        // In metres and metres per second: the line's lead on the wound, and
        // the blade's motion at the wound against his.
        const auto lead=scaled(blade::difference(onLine,wound),1.0f/perMeter);
        const auto a=weaponBody.pointVelocity(onLine),b=body.pointVelocity(wound);
        const auto relative=scaled(RE::NiPoint3{a.x-b.x,a.y-b.y,a.z-b.z},1.0f/perMeter);
        const float axial=blade::dot(relative,axis);
        const auto sideways=blade::difference(relative,scaled(axis,axial));
        // Newtons on him: onto the line, and along the blade by its friction
        // once inside the skin (in or out, as the slider's would be).
        auto force=sum(scaled(lead,blade::kPinNewtonsPerMeter),scaled(sideways,blade::kPinNewtonSecondsPerMeter));
        if(inSkin>0.0f)force=sum(force,scaled(axis,(axial>=0.0f?_resistance.in:_resistance.out)*axial));
        const float cap=blade::pinNewtons(inSkin),size=std::sqrt(blade::dot(force,force));
        if(!std::isfinite(size))return false;
        if(size>cap)force=scaled(force,cap/size);
        const auto impulse=scaled(force,seconds);
        havok::physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
        if(!guard.active())return false;
        const float toHavok=api.havok.gameToHavok();
        havok::physics::Api physics{api.havok.module(),api.havok.world()};
        // As hard back on the blade, where it holds him.
        return physics.applyImpulseAt(guard,havok::physics::BodyId{_contact.target.body},{impulse.x,impulse.y,impulse.z,0.0f},havokPoint(wound,toHavok))&&
            physics.applyImpulseAt(guard,havok::physics::BodyId{_weapon},{-impulse.x,-impulse.y,-impulse.z,0.0f},havokPoint(onLine,toHavok));
    }
}
