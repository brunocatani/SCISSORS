#include "NpcCollision.h"
#include "ActiveRagdoll.h"
#include "ActorKinds.h"
#include "Decals.h"
#include "FittedShapes.h"
#include "PhysicsMath.h"
#include "Profile.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ProcessLists.h>
#include <RE/NetImmerse/NiNode.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstdio>

namespace scissors {
    bool NpcCollision::resolveSupplement(Services& api,std::uint32_t body,RE::ActorHandle& actor,ni::BodyIdentity& source) const {
        for(const auto& slot:_actors)for(const auto& limb:slot.limbs)if(slot.form&&limb.active()&&limb.body.id()==body) {
            havok::BodySample live{};
            if(!api.read(limb.source.body,live)||live.identity!=limb.source)return false;
            actor=slot.handle;source=limb.source;return true;
        }
        // A part's body stands for the limb it is a part of.
        for(const auto& slot:_actors)for(const auto& extra:slot.extras)if(slot.form&&extra.active&&extra.body.id()==body) {
            const auto& limb=slot.limbs[extra.limb];
            havok::BodySample live{};
            if(!npc::valid(limb.source)||!api.read(limb.source.body,live)||live.identity!=limb.source)return false;
            actor=slot.handle;source=limb.source;return true;
        }
        return false;
    }
    void NpcCollision::press(jiggle::Runtime& jiggle) const {
        std::array<jiggle::Touch,jiggle::kMaxTouches> touches{};
        const auto count=jiggle.take(touches);
        for(std::size_t i=0;i<count;++i) {
            const auto& touch=touches[i];
            if(touch.world!=_world)continue;
            for(const auto& slot:_actors)for(const auto& extra:slot.extras)
                if(slot.form&&extra.active&&extra.body.id()==touch.body)jiggle.press(slot.form,extra.bone,touch.into,touch.speed,touch.gap);
        }
    }
    namespace {
        constexpr float kDiscoverySeconds=0.25f,kReachGame=240.0f,kRetainGame=320.0f,kStaleSeconds=0.1f;
        constexpr std::uint32_t kFilter=(ni::kPassiveObstacleGroup<<16)|ni::kPassiveObstacleLayer,kDisabledFilter=kFilter|0x4000;
        // SCISSORS' touch-grab scope ("SCISSPWA"); a target lives this many
        // frames unless the next update sets it again.
        constexpr std::uint64_t kTouchScope=0x5343495353505741ull;
        constexpr std::uint32_t kTouchLeaseFrames=4;
        float distanceSquared(const RE::NiPoint3& a,const rock::api::Point3& b){const auto d=a-fromApi(b);return d.x*d.x+d.y*d.y+d.z*d.z;}
    }
    void NpcCollision::retire(Services& api,Actor::Extra& extra) {
        extra.body.retire(api.havok);extra={};
    }
    void NpcCollision::release(Services& api,Actor& actor) {
        park(actor);
        for(auto& limb:actor.limbs){limb.body.retire(api.havok);limb={};}
        for(auto& extra:actor.extras)retire(api,extra);
        actor.handle={};actor.form=0;actor.root=0;actor.wearing={};actor.heavy=false;
        actor.worn=0;actor.fittedLimbs=0;actor.fittedBuilt=false;actor.fitWait=actor.moved=0;actor.fittedRoot.reset();
    }
    // Keeps a leaving actor's fit (Parked): his shapes move out of the slot
    // before its bodies are retired, which hold their own references.
    void NpcCollision::park(Actor& actor) {
        if(!actor.form||!actor.fittedBuilt||actor.wearing.inArmor||!actor.fittedRoot||reinterpret_cast<std::uintptr_t>(actor.fittedRoot.get())!=actor.root)return;
        Parked* entry=nullptr;
        for(auto& parked:_parked)if(parked.form==actor.form&&parked.handle==actor.handle)entry=&parked;
        if(!entry)for(auto& parked:_parked)if(!entry||parked.used<entry->used)entry=&parked;
        *entry=Parked{};
        entry->handle=actor.handle;entry->form=actor.form;entry->root=std::move(actor.fittedRoot);
        entry->worn=actor.worn;entry->fittedLimbs=actor.fittedLimbs;entry->used=++_parkClock;
        for(std::size_t i=0;i<actor.limbs.size();++i) {
            if(!npc::valid(actor.limbs[i].source))continue;
            entry->limbs[i]={actor.limbs[i].source.ownerNode,std::move(actor.limbs[i].fitted)};
        }
        for(std::size_t i=0;i<actor.extras.size();++i) {
            auto& extra=actor.extras[i];
            if(!extra.shape||extra.limb>=actor.limbs.size())continue;
            entry->parts[i]={std::move(extra.bone),std::move(extra.shape),actor.limbs[extra.limb].source.ownerNode};
        }
    }
    // Gives a newly taken slot its kept fit back, when it is still his.
    bool NpcCollision::unpark(Actor& actor,RE::NiAVObject* root) {
        Parked* entry=nullptr;
        for(auto& parked:_parked)if(parked.form==actor.form&&parked.handle==actor.handle)entry=&parked;
        if(!entry||!entry->form)return false;
        std::size_t known=0;for(const auto& limb:actor.limbs)known+=npc::valid(limb.source);
        // Every limb he has now must be one the fit was made for.
        bool same=entry->root.get()==root&&entry->worn==actor.worn&&entry->fittedLimbs==known;
        std::array<std::size_t,npc::kBodyCapacity> from{};
        for(std::size_t i=0;same&&i<actor.limbs.size();++i) {
            if(!npc::valid(actor.limbs[i].source))continue;
            std::size_t found=entry->limbs.size();
            for(std::size_t j=0;j<entry->limbs.size();++j)if(entry->limbs[j].node&&entry->limbs[j].node==actor.limbs[i].source.ownerNode)found=j;
            same=found<entry->limbs.size();from[i]=found;
        }
        std::array<std::size_t,fitted::kMaxExtras> partLimb{};
        for(std::size_t i=0;same&&i<entry->parts.size();++i) {
            if(!entry->parts[i].shape)continue;
            std::size_t found=actor.limbs.size();
            for(std::size_t j=0;j<actor.limbs.size();++j)if(npc::valid(actor.limbs[j].source)&&actor.limbs[j].source.ownerNode==entry->parts[i].limbNode)found=j;
            same=found<actor.limbs.size();partLimb[i]=found;
        }
        if(!same){*entry=Parked{};return false;}
        std::size_t hulls=0,parts=0;
        for(std::size_t i=0;i<actor.limbs.size();++i) {
            if(!npc::valid(actor.limbs[i].source))continue;
            actor.limbs[i].fitted=std::move(entry->limbs[from[i]].shape);
            hulls+=actor.limbs[i].fitted?1:0;
        }
        for(std::size_t i=0;i<entry->parts.size();++i) {
            if(!entry->parts[i].shape)continue;
            auto& extra=actor.extras[i];
            extra.bone=std::move(entry->parts[i].bone);extra.shape=std::move(entry->parts[i].shape);extra.limb=partLimb[i];
            ++parts;
        }
        actor.fittedRoot=std::move(entry->root);actor.fittedBuilt=true;actor.fittedLimbs=known;actor.fitWait=0;
        *entry=Parked{};
        spdlog::info("NPC shapes kept from his last time in reach: actor={:08X} limbs={} hulls={} own bodies={}",actor.form,known,hulls,parts);
        return true;
    }
    // A kept fit goes once its actor has another 3D, or none.
    void NpcCollision::dropStaleParked() {
        for(auto& parked:_parked) {
            if(!parked.form)continue;
            auto actor=parked.handle.get();
            if(!actor||actor->GetFormID()!=parked.form||actor->IsDeleted()||actor->IsDead(false)||actor->Get3D()!=parked.root.get())parked=Parked{};
        }
    }
    void NpcCollision::fit(Services& api,Actor& actor,RE::NiAVObject* root) {
        const profile::Scope scope{profile::Section::NpcFit};
        LARGE_INTEGER begin{},end{},frequency{};QueryPerformanceCounter(&begin);
        std::array<RE::NiAVObject*,npc::kBodyCapacity> nodes{};
        std::array<RPS::Runtime::Physics::ShapeHandle,npc::kBodyCapacity> shapes{};
        // Evidence for the hulls' frame: a body's frame is taken to be its
        // bone node's, so how far the two stand apart now is reported.
        std::size_t limbs=0;float offset=0,turn=0;
        // A hull stands in for the shape its limb's body carries now (the
        // ragdoll's own, or an earlier hull), so it takes that shape's
        // collision sound material: what touches the limb then sounds as it
        // would on the native shape, where a hull with none is silent.
        std::array<std::uint32_t,npc::kBodyCapacity> sounds{};
        for(std::size_t i=0;i<actor.limbs.size();++i) {
            const auto& source=actor.limbs[i].source;
            havok::BodySample live{};
            limbs+=npc::valid(source);
            if(!npc::valid(source)||!api.read(source.body,live)||live.identity!=source)continue;
            sounds[i]=havok::soundMaterial(source.shape);
            nodes[i]=reinterpret_cast<RE::NiAVObject*>(source.ownerNode);
            offset=(std::max)(offset,physics_math::translationDeltaGameUnits(live.world,nodes[i]->world));
            turn=(std::max)(turn,physics_math::rotationDeltaDegrees(live.world,nodes[i]->world));
        }
        fitted::Report report{};
        std::array<fitted::Extra,fitted::kMaxExtras> extras{};
        fitted::build(api,root,nodes,shapes,extras,report);
        for(std::size_t i=0;i<actor.limbs.size();++i) {
            auto& limb=actor.limbs[i];
            if(sounds[i])havok::setSoundMaterial(shapes[i].get(),sounds[i]);
            limb.fitted=std::move(shapes[i]);
            // A copy made with another shape is made again with this one.
            if(limb.body.valid()){limb.body.retire(api.havok);limb.reset();limb.shape=0;}
        }
        std::string parts;
        for(std::size_t i=0;i<actor.extras.size();++i) {
            auto& extra=actor.extras[i];
            retire(api,extra);
            if(!extras[i].shape)continue;
            if(extras[i].limb<sounds.size()&&sounds[extras[i].limb])havok::setSoundMaterial(extras[i].shape.get(),sounds[extras[i].limb]);
            extra.bone=std::move(extras[i].bone);extra.shape=std::move(extras[i].shape);extra.limb=extras[i].limb;
            parts+=fmt::format(" {}",fitted::name(extra.bone));
        }
        actor.fittedBuilt=true;actor.fittedLimbs=limbs;actor.fitWait=0;actor.fittedRoot=RE::NiPointer<RE::NiAVObject>(root);
        QueryPerformanceCounter(&end);QueryPerformanceFrequency(&frequency);
        spdlog::info("NPC shapes fitted: actor={:08X} limbs={} hulls={} native={} shapes={} vertices={} unowned={} (unread {}) flatBones={} slots nodeless={} limbless={} unbound={} chains={} bulges={} moved={:.2f} bodyFromBone={:.2f} units {:.1f} deg in {:.2f} ms; sound material {:08X}; own bodies ({}):{}",
            actor.form,limbs,report.hulls,report.kept,report.shapes,report.vertices,report.unowned,report.unread,report.rows,report.nodeless,report.limbless,report.unbound,
            report.chains,report.bulges,actor.moved,offset,turn,
            1000.0*static_cast<double>(end.QuadPart-begin.QuadPart)/static_cast<double>(frequency.QuadPart),
            *std::max_element(sounds.begin(),sounds.end()),report.extras,parts);
    }
    void NpcCollision::clear(Services& api,bool inUpdate) {
        profile::supplements.store(0,std::memory_order_relaxed);
        for(auto& actor:_actors)release(api,actor);
        for(auto& parked:_parked)if(parked.form)parked=Parked{};
        _corpses={};_playerInArmor=false;
        _world=0;_discovery=0;_sourceAge=0;_lastActive=_lastPooled=0;_view.reset();
        // Outside Update ROCK refuses the calls; its own retirement already drops
        // the mask, and owner cleanup the touch targets.
        if(inUpdate){api.native->setDynamicObstacleLayers(api.owner,0);clearTouchTargets(api);}
        else {_touchPublished=false;_shells.clear();}
    }
    void NpcCollision::clearTouchTargets(Services& api) {
        if(_touchPublished&&api.touch)(void)api.touch->clearTouchGrabTargetsForScope(api.owner,kTouchScope);
        _touchPublished=false;
    }
    void NpcCollision::publishTouchTargets(Services& api,const ni::Frame& frame) {
        if(!api.touch)return;
        using namespace rock::api::touch;
        const auto& sample=frame.sample;
        std::uint32_t count=0;
        if(sample.worldGeneration&&sample.skeletonGeneration&&sample.providerGeneration)
            for(const auto& actor:_actors) {
                if(!actor.form||!actor.heavy)continue;
                for(std::size_t index=0;index<actor.limbs.size()&&count<_touchTargets.size();++index) {
                    // Only a body that collides and follows him: a latched hand
                    // is let go when his body leaves the list.
                    const auto& limb=actor.limbs[index];
                    if(!limb.active()||!limb.body.valid())continue;
                    auto& target=_touchTargets[count++];target={};
                    target.targetId=(std::uint64_t{actor.form}<<32)|(index+1);target.targetGeneration=limb.generation;
                    target.kind=TouchGrabKind::FixedAnchor;target.bodyId=limb.body.id();target.referenceFormId=actor.form;
                    target.flags=static_cast<std::uint32_t>(TouchGrabTargetFlag::AllowRightHand)|static_cast<std::uint32_t>(TouchGrabTargetFlag::AllowLeftHand)|
                        static_cast<std::uint32_t>(TouchGrabTargetFlag::AllowTwoHands)|static_cast<std::uint32_t>(TouchGrabTargetFlag::MatchKeyframedMotion);
                    target.leaseFrames=kTouchLeaseFrames;
                    target.worldGeneration=sample.worldGeneration;target.skeletonGeneration=sample.skeletonGeneration;target.providerGeneration=sample.providerGeneration;
                }
            }
        // A player in power armor drags a dead wearer as a corpse (CorpseInteraction).
        if(!_playerInArmor&&sample.worldGeneration&&sample.skeletonGeneration&&sample.providerGeneration)
            for(const auto& corpse:_corpses) {
                if(!corpse.form)continue;
                for(std::size_t index=0;index<corpse.count&&count<_touchTargets.size();++index) {
                    // A stale id would name whichever body takes it next.
                    const auto& identity=corpse.bodies[index];
                    havok::BodySample live{};
                    if(!api.read(identity.body,live)||live.identity!=identity)continue;
                    auto& target=_touchTargets[count++];target={};
                    target.targetId=(std::uint64_t{corpse.form}<<32)|(0x100u+index);
                    target.targetGeneration=static_cast<std::uint32_t>(identity.collisionObject^(identity.collisionObject>>32))|1u;
                    target.kind=TouchGrabKind::FixedAnchor;target.bodyId=identity.body;target.referenceFormId=corpse.form;
                    target.flags=static_cast<std::uint32_t>(TouchGrabTargetFlag::AllowRightHand)|static_cast<std::uint32_t>(TouchGrabTargetFlag::AllowLeftHand)|
                        static_cast<std::uint32_t>(TouchGrabTargetFlag::AllowTwoHands)|static_cast<std::uint32_t>(TouchGrabTargetFlag::MatchDynamicMotion);
                    target.leaseFrames=kTouchLeaseFrames;
                    target.worldGeneration=sample.worldGeneration;target.skeletonGeneration=sample.skeletonGeneration;target.providerGeneration=sample.providerGeneration;
                }
            }
        if(!count){clearTouchTargets(api);return;}
        const auto status=api.touch->setTouchGrabTargetsForScope(api.owner,kTouchScope,_touchTargets.data(),count);
        if(status==Status::Ok){_touchPublished=true;_touchFailureLogged=false;return;}
        if(!_touchFailureLogged){_touchFailureLogged=true;spdlog::warn("Heavy actor touch targets refused: status={} targets={}",static_cast<unsigned>(status),count);}
    }
    void NpcCollision::scan(Services& api,Actor& actor,RE::NiAVObject* root,ScanTrace* trace) {
        const profile::Scope scope{profile::Section::NpcScan};
        for(auto& limb:actor.limbs)limb.seen=false;
        std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;
        std::size_t cursor=0,queued=1;bool truncated=false;
        while(cursor<queued) {
            auto* node=nodes[cursor++];
            if(auto* collision=node->collisionObject.get()) {
                havok::BodySample sample{};havok::ReadFailure failure{};
                const auto id=api.havok.resolve(collision,&failure);
                const bool readable=id!=havok::kInvalidBody&&api.havok.read(id,sample,&failure);
                const bool animated=readable&&npc::SourceState::from(sample).animatedLimb();
                if(trace) {
                    ++trace->collisions;
                    if(id==havok::kInvalidBody){if(!trace->resolveFailed++)trace->firstResolve=failure;}
                    else if(!readable){if(!trace->readFailed++)trace->firstRead=failure;}
                    else if(!animated&&!trace->notLimb++){trace->firstFilter=sample.filter;trace->firstFlags=sample.flags;}
                }
                if(animated) {
                    Limb* found=nullptr;Limb* empty=nullptr;
                    for(auto& limb:actor.limbs){if(limb.source==sample.identity){found=&limb;break;}if(!npc::valid(limb.source)&&!empty)empty=&limb;}
                    if(!found){found=empty;if(found){found->source=sample.identity;const auto* name=node->name.c_str();std::snprintf(found->name.data(),found->name.size(),"%s",name?name:"unnamed");}}
                    if(found)found->seen=true;else truncated=true;
                }
            }
            if(auto* branch=node->IsNode()) {
                const auto& children=branch->GetRuntimeData().children;
                const auto limit=(std::min)(std::size_t(children.size()),nodes.size());truncated|=children.size()>limit;
                for(std::size_t i=0;i<limit;++i)if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child)) {
                    if(queued==nodes.size()){truncated=true;break;}nodes[queued++]=child;
                }
            }
        }
        for(auto& limb:actor.limbs)if(!limb.seen){limb.body.retire(api.havok);limb={};}
        if(truncated&&_logInterval<=0)spdlog::warn("NPC discovery truncated: actor={:08X} nodes={}",actor.form,cursor);
    }
    void NpcCollision::discover(Services& api,const ni::Frame& frame) {
        const profile::Scope scope{profile::Section::NpcDiscover};
        struct Candidate {RE::ActorHandle handle{};std::uint32_t form{};float distance{};};
        std::array<Candidate,npc::kActorCapacity> candidates{};std::size_t count=0;
        auto* processes=RE::ProcessLists::GetSingleton();auto* player=RE::PlayerCharacter::GetSingleton();
        if(!processes||!player){for(auto& actor:_actors)release(api,actor);return;}
        const auto& handles=processes->highActorHandles;const auto limit=(std::min)(handles.size(),256u);
        for(decltype(handles.size()) i=0;i<limit;++i) {
            auto actor=handles[i].get();
            if(!actor||actor.get()==player||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||!actor->Get3D())continue;
            const float distance=distanceSquared(actor->GetPosition(),frame.hmdPosition);bool retained=false;
            for(const auto& slot:_actors)retained|=slot.form==actor->GetFormID()&&slot.handle==handles[i];
            const float reach=retained?kRetainGame:kReachGame;
            if(!std::isfinite(distance)||distance>reach*reach)continue;
            std::size_t insert=0;while(insert<count&&candidates[insert].distance<=distance)++insert;
            if(insert==candidates.size())continue;
            if(count<candidates.size())++count;
            for(std::size_t j=count-1;j>insert;--j)candidates[j]=candidates[j-1];
            candidates[insert]={handles[i],actor->GetFormID(),distance};
        }
        for(auto& slot:_actors){bool wanted=false;for(std::size_t i=0;i<count;++i)wanted|=slot.form==candidates[i].form&&slot.handle==candidates[i].handle;if(!wanted)release(api,slot);}
        for(std::size_t i=0;i<count;++i) {
            Actor* slot=nullptr;for(auto& value:_actors)if(value.form==candidates[i].form&&value.handle==candidates[i].handle)slot=&value;
            if(!slot)for(auto& value:_actors)if(!value.form){slot=&value;break;}
            if(!slot)continue;
            auto actor=candidates[i].handle.get();auto* root=actor?actor->Get3D():nullptr;if(!root)continue;
            if(slot->root&&slot->root!=reinterpret_cast<std::uintptr_t>(root))release(api,*slot);
            const bool first=!slot->form;slot->handle=candidates[i].handle;slot->form=candidates[i].form;slot->root=reinterpret_cast<std::uintptr_t>(root);
            ScanTrace trace{};
            scan(api,*slot,root,first?&trace:nullptr);
            // A piece taken off or broken changes that region's hull: its bodies
            // are made again on the next update.
            const auto wearing=power_armor::worn(api,actor.get());
            if(!first&&wearing!=slot->wearing) {
                for(auto& limb:slot->limbs){limb.body.retire(api.havok);limb.reset();limb.shape=0;limb.fitted.reset();}
                for(auto& extra:slot->extras)retire(api,extra);
                slot->fittedBuilt=false;
                spdlog::info("NPC power armor changed: actor={:08X} inArmor={} pieces={:02X}",slot->form,wearing.inArmor,wearing.pieces);
            }
            slot->wearing=wearing;
            // Other clothes, another head or a limb that came or went: his
            // limbs are fitted again.
            std::size_t known=0;for(const auto& limb:slot->limbs)known+=npc::valid(limb.source);
            if(const auto worn=fitted::worn(root);worn!=slot->worn||known!=slot->fittedLimbs){slot->worn=worn;slot->fittedBuilt=false;}
            if(first&&!wearing.inArmor)unpark(*slot,root);
            const auto kind=wearing.inArmor?actor_kinds::Kind::Heavy:actor_kinds::ofRace(actor.get());
            slot->heavy=kind==actor_kinds::Kind::Heavy;
            if(first) {
                std::size_t limbs=0;for(const auto& limb:slot->limbs)limbs+=npc::valid(limb.source);
                spdlog::info("NPC source discovery: actor={:08X} kind={} limbs={} powerArmor={} pieces={:02X} collisions={} resolveFailed={} ({}/{}) readFailed={} ({}/{}) notLimb={} (filter={:08X} flags={:08X})",
                    slot->form,actor_kinds::name(kind),limbs,wearing.inArmor,wearing.pieces,trace.collisions,trace.resolveFailed,havok::toString(trace.firstResolve.stage),trace.firstResolve.status,
                    trace.readFailed,havok::toString(trace.firstRead.stage),trace.firstRead.status,trace.notLimb,trace.firstFilter,trace.firstFlags);
            }
        }
    }
    void NpcCollision::discoverCorpses(Services& api,const ni::Frame& frame) {
        auto* processes=RE::ProcessLists::GetSingleton();auto* player=RE::PlayerCharacter::GetSingleton();
        _playerInArmor=player&&power_armor::inArmor(api,player);
        if(!processes||!player||_playerInArmor){_corpses={};return;}
        struct Candidate {RE::ActorHandle handle{};std::uint32_t form{};float distance{};};
        std::array<Candidate,npc::kActorCapacity> candidates{};std::size_t count=0;
        // A corpse leaves the high process list as it ages; any list can hold one in reach.
        for(const auto* list:{&processes->highActorHandles,&processes->middleHighActorHandles,&processes->middleLowActorHandles,&processes->lowActorHandles}) {
            const auto limit=(std::min)(list->size(),256u);
            for(decltype(list->size()) i=0;i<limit;++i) {
                auto actor=(*list)[i].get();
                if(!actor||actor.get()==player||actor->IsDeleted()||actor->IsDisabled()||!actor->IsDead(false)||!actor->Get3D())continue;
                const float distance=distanceSquared(actor->GetPosition(),frame.hmdPosition);
                if(!std::isfinite(distance)||distance>kReachGame*kReachGame)continue;
                std::size_t insert=0;while(insert<count&&candidates[insert].distance<=distance)++insert;
                if(insert==candidates.size()||!power_armor::inArmor(api,actor.get()))continue;
                if(count<candidates.size())++count;
                for(std::size_t j=count-1;j>insert;--j)candidates[j]=candidates[j-1];
                candidates[insert]={(*list)[i],actor->GetFormID(),distance};
            }
        }
        std::array<Corpse,npc::kActorCapacity> next{};
        for(std::size_t c=0;c<count;++c) {
            auto actor=candidates[c].handle.get();auto* root=actor?actor->Get3D():nullptr;if(!root)continue;
            auto& corpse=next[c];corpse.handle=candidates[c].handle;corpse.form=candidates[c].form;corpse.root=reinterpret_cast<std::uintptr_t>(root);
            // The death ragdoll's dynamic bodies: limbs on Biped, DeadBip or BipedNoCC.
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t cursor=0,queued=1;
            while(cursor<queued&&corpse.count<corpse.bodies.size()) {
                auto* node=nodes[cursor++];
                if(auto* collision=node->collisionObject.get()) {
                    havok::BodySample sample{};const auto id=api.havok.resolve(collision);
                    if(id!=havok::kInvalidBody&&api.havok.read(id,sample)&&(sample.flags&3)==2&&npc::valid(sample.identity)) {
                        const auto layer=sample.filter&0x7F;
                        if(layer==8||layer==32||layer==33)corpse.bodies[corpse.count++]=sample.identity;
                    }
                }
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<children.size()&&queued<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[queued++]=child;
                }
            }
            bool known=false;for(const auto& old:_corpses)known|=old.form==corpse.form&&old.handle==corpse.handle;
            if(!known)spdlog::info("Power armor corpse too heavy to drag: actor={:08X} bodies={}",corpse.form,corpse.count);
        }
        _corpses=next;
    }
    void NpcCollision::update(Services& api,const ni::Frame& frame) {
        if(!api.settings.loaded||!frame.worldReady||!frame.hmdValid||frame.menuBlocked||!api.havok.ready()){clear(api,true);return;}
        if(_world&&_world!=frame.world)clear(api,true);
        _world=frame.world;_sourceAge=0;
        // Biped (8) holds the limbs of active ragdolls (and native
        // knockdowns): hands and weapons push them instead of passing through.
        // DeadBip (32) holds corpses. BipedNoCC (33) holds keyframed native
        // limbs and the ragdolls the engine leaves there (some driven actors
        // have every limb on it). Admitting a layer takes it off ROCK's
        // keyframed hand and weapon rows, so its dynamic limbs are pushed with
        // the tools' real mass instead of being thrown.
        const auto mask=(std::uint64_t{1}<<33)|(std::uint64_t{1}<<32)|(std::uint64_t{1}<<ni::kPassiveObstacleLayer)|(std::uint64_t{1}<<8);
        if(api.native->setDynamicObstacleLayers(api.owner,mask)!=Status::Ok){clear(api,true);return;}
        const float delta=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0;
        _logInterval-=delta;_discovery-=delta;
        if(_discovery<=0){dropStaleParked();discover(api,frame);discoverCorpses(api,frame);_discovery=kDiscoverySeconds;}
        std::size_t creates=8;
        // Skin and bones are read at slightly different moments of a frame,
        // so an NPC is fitted once his bones have moved under kFitStill since
        // the last update, or after kFitWaitSeconds whatever he does. One a frame.
        constexpr float kFitStill=0.35f,kFitWaitSeconds=1.5f;
        bool fits=true;
        for(auto& slot:_actors) {
            if(!slot.form)continue;
            // Evidence for the hulls' frame: they are built in each bone's bind
            // frame and placed at the native body, which bhkNPCollisionObject
            // sets from that bone.
            std::size_t hulls=0;float worstOffset=0,worstTurn=0;
            auto actor=slot.handle.get();
            const float distance=actor?distanceSquared(actor->GetPosition(),frame.hmdPosition):INFINITY;
            if(!actor||actor->GetFormID()!=slot.form||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||
                reinterpret_cast<std::uintptr_t>(actor->Get3D())!=slot.root||!std::isfinite(distance)||distance>kRetainGame*kRetainGame){release(api,slot);continue;}
            if(!slot.wearing.inArmor&&!slot.fittedBuilt) {
                slot.fitWait+=delta;
                if(fits&&(slot.moved<=kFitStill||slot.fitWait>=kFitWaitSeconds)){fits=false;fit(api,slot,actor->Get3D());}
            }
            float moved=0;std::size_t reshaped=0;
            for(auto& limb:slot.limbs) {
                if(!npc::valid(limb.source))continue;
                havok::BodySample live{};
                if(!api.read(limb.source.body,live)||live.identity!=limb.source) {
                    if(_logInterval<=0)spdlog::warn("NPC source lost: actor={:08X} body={}",slot.form,limb.source.body);
                    limb.body.retire(api.havok);limb={};continue;
                }
                {
                    const auto& at=reinterpret_cast<const RE::NiAVObject*>(live.identity.ownerNode)->world.translate;
                    const auto step=at-limb.last;limb.last=at;
                    moved=(std::max)(moved,std::sqrt(step.x*step.x+step.y*step.y+step.z*step.z));
                }
                const auto source=npc::SourceState::from(live);
                // The engine's own limb body, while it is in the world, takes
                // his fitted shape: a driven ragdoll's limbs are what hands,
                // weapons and shots meet. The shape is part of the body's
                // identity, so the source follows it.
                if(const auto own=reinterpret_cast<std::uintptr_t>(limb.fitted.get());own&&live.identity.shape!=own&&source.hasNativePresence()&&
                    api.havok.setBodyShape(limb.source.body,limb.fitted.get(),&active_ragdoll::bodyReshaped)) {
                    limb.source.shape=own;++reshaped;
                }
                if(limb.state==Limb::State::Failed) {
                    // The failed body goes; the limb is tried again once its wait is over.
                    limb.body.retire(api.havok);
                    if((limb.retry-=delta)>0)continue;
                    limb.state=Limb::State::None;
                    spdlog::info("NPC collider retried: actor={:08X} source={} after {} failure(s)",slot.form,limb.source.body,limb.failures);
                }
                if(!source.animatedLimb()){limb.body.retire(api.havok);limb.state=Limb::State::None;continue;}
                if(limb.active()&&limb.failures&&(limb.healthy+=delta)>=Limb::kHealthySeconds)limb.failures=0;
                if(!source.needsSupplement()||limb.body.valid()||!creates)continue;
                --creates;
                // A passive copy of the native limb: his fitted shape (on a
                // power armor wearer the suit's hull; the native shape,
                // retained, where he has neither) and the native material,
                // placed at the native BODY transform, collision off until the
                // substep drive confirms it can follow the source.
                const void* hull=slot.wearing.inArmor?_shells.shape(api,limb.name.data(),slot.wearing):nullptr;
                const void* own=hull?nullptr:limb.fitted.get();
                const bool kept=hull||own;
                const auto* shape=hull?hull:own?own:api.havok.retainShape(live.identity);
                const bool created=shape&&limb.body.create(api.havok,shape,kDisabledFilter,live.material,live.raw,hull?"SCISSORS_PowerArmor":"SCISSORS_Limb");
                if(!kept)havok::Runtime::releaseShape(shape);
                if(!created){limb.fail();spdlog::warn("NPC collider creation failed: actor={:08X} source={}; next try in {:.0f} s",slot.form,limb.source.body,limb.retry);continue;}
                limb.state=Limb::State::Pooled;
                limb.shape=reinterpret_cast<std::uintptr_t>(shape);
                if(!++limb.generation)limb.generation=1;
                if(hull) {
                    ++hulls;
                    if(const auto* node=reinterpret_cast<const RE::NiAVObject*>(live.identity.ownerNode)) {
                        worstOffset=(std::max)(worstOffset,physics_math::translationDeltaGameUnits(live.world,node->world));
                        worstTurn=(std::max)(worstTurn,physics_math::rotationDeltaDegrees(live.world,node->world));
                    }
                }
            }
            if(hulls)spdlog::info("NPC power armor hulls: actor={:08X} created={} pieces={:02X} bodyFromBone={:.2f} units {:.1f} deg",
                slot.form,hulls,slot.wearing.pieces,worstOffset,worstTurn);
            slot.moved=moved;
            if(reshaped)spdlog::info("NPC limb bodies took their fitted shapes: actor={:08X} bodies={}",slot.form,reshaped);
            for(auto& extra:slot.extras) {
                if(!extra.shape)continue;
                // Where its bone stands now; the substep drive takes the body there.
                RE::NiTransform world{};
                extra.placed=fitted::world(extra.bone,world)&&physics_math::isFiniteTransform(world);
                if(!extra.placed)continue;
                extra.target=havok::toHavok(world,api.havok.gameToHavok());
                if(extra.body.valid()||!creates)continue;
                const auto& owner=slot.limbs[extra.limb];
                havok::BodySample live{};
                if(!npc::valid(owner.source)||!api.read(owner.source.body,live)||live.identity!=owner.source)continue;
                --creates;
                extra.active=false;
                if(!extra.body.create(api.havok,extra.shape.get(),kDisabledFilter,live.material,extra.target,"SCISSORS_Part")) {
                    spdlog::warn("NPC part body creation failed: actor={:08X} bone={}; it stays without one",slot.form,fitted::name(extra.bone));
                    retire(api,extra);
                }
            }
        }
        std::size_t active=0,pooled=0;for(const auto& slot:_actors)for(const auto& limb:slot.limbs){active+=limb.active();pooled+=limb.body.valid();}
        profile::supplements.store(static_cast<std::uint32_t>(active),std::memory_order_relaxed);
        if(_logInterval<=0){if(active!=_lastActive||pooled!=_lastPooled||_driveFailures||_staleSuppressions)
            spdlog::info("NPC collision: active={} pooled={} driveFailures={} timingSuppressions={}",active,pooled,_driveFailures,_staleSuppressions);
            _lastActive=active;_lastPooled=pooled;_driveFailures=_staleSuppressions=0;_logInterval=1.0f;}
        publishTouchTargets(api,frame);
    }
    void NpcCollision::step(Services& api,const ni::Frame& frame) {
        if(frame.world!=_world)return;
        const bool timed=frame.timingValid&&!frame.timingFallback&&std::isfinite(frame.substepSeconds)&&frame.substepSeconds>0.000001f&&frame.substepSeconds<=0.25f;
        if(timed)_sourceAge+=frame.substepSeconds;
        const bool fresh=timed&&_sourceAge<=kStaleSeconds;
        for(auto& actor:_actors)for(auto& limb:actor.limbs)if(limb.body.valid()) {
            havok::BodySample source{};
            if(limb.state==Limb::State::Failed)continue; // Update retires it
            const bool on=limb.active();
            if(!fresh||!api.read(limb.source.body,source)||!npc::SourceState::from(source).canDrive(limb.source)) {
                // Not followable this substep: collision off until it is again.
                if(on){if(!fresh)++_staleSuppressions;if(limb.body.filter(api.havok,kDisabledFilter)){limb.state=Limb::State::Pooled;limb.healthy=0;}else limb.fail();}
                continue;
            }
            // The copy follows the native BODY transform verbatim, in Havok form.
            const bool driven=on?limb.body.drive(api.havok,source.raw,frame.substepSeconds):limb.body.place(api.havok,source.raw);
            if(!driven){limb.body.filter(api.havok,kDisabledFilter);limb.fail();++_driveFailures;continue;}
            if(!on){if(limb.body.filter(api.havok,kFilter))limb.state=Limb::State::Active;else{limb.fail();++_driveFailures;}}
        }
        // Parts follow their bone as Update last read it: placed first with
        // collision off, then driven with it on.
        for(auto& actor:_actors)for(auto& extra:actor.extras)if(extra.body.valid()) {
            if(!fresh||!extra.placed) {
                if(extra.active&&extra.body.filter(api.havok,kDisabledFilter))extra.active=false;
                continue;
            }
            const bool driven=extra.active?extra.body.drive(api.havok,extra.target,frame.substepSeconds):extra.body.place(api.havok,extra.target);
            if(!driven){if(extra.body.filter(api.havok,kDisabledFilter))extra.active=false;++_driveFailures;continue;}
            if(!extra.active)extra.active=extra.body.filter(api.havok,kFilter);
        }
    }
    void NpcCollision::draw(Services& api) {
        if(!api.settings.master||(!api.settings.nativeShapes&&!api.settings.copies)||!_world||!api.havok.ready()||
            reinterpret_cast<std::uintptr_t>(api.havok.world())!=_world)return;
        constexpr std::array<ShapeView::Color,4> colors{{{0.05f,1,0.95f,0.85f},{0.2f,0.4f,1,0.45f},{1,0.1f,0.75f,0.95f},{0.6f,0.6f,0.6f,0.35f}}};
        // A limb's parts with bodies of their own (P+ colliding, P- not yet).
        if(api.settings.copies)for(const auto& actor:_actors)for(const auto& extra:actor.extras)if(actor.form&&extra.body.valid()) {
            havok::BodySample part{};
            if(!api.read(extra.body.id(),part))continue;
            const unsigned color=extra.active?2:3;
            _view.add(api.havok,part,colors[color],api.draw);
            if(!api.settings.labels)continue;
            WorldDraw::Text text{};
            std::snprintf(text.text,sizeof(text.text),"%08X %.22s %s #%u",actor.form,fitted::name(extra.bone),extra.active?"P+":"P-",part.identity.body);
            text.anchor[0]=part.world.translate.x;text.anchor[1]=part.world.translate.y;text.anchor[2]=part.world.translate.z;
            std::copy(colors[color].begin(),colors[color].end(),text.color);
            api.draw.texts.push_back(text);
        }
        // Each read takes its own guard; never nest a reader guard (a queued
        // native writer would deadlock it). Shapes stay alive with their bodies.
        for(const auto& actor:_actors)for(const auto& limb:actor.limbs)if(actor.form&&npc::valid(limb.source)) {
            havok::BodySample source{};if(!api.read(limb.source.body,source)||source.identity!=limb.source)continue;
            const auto add=[&](const havok::BodySample& sample,unsigned color,const char* tag) {
                _view.add(api.havok,sample,colors[color],api.draw);
                if(!api.settings.labels)return;
                WorldDraw::Text text{};
                std::snprintf(text.text,sizeof(text.text),"%08X %.22s %s #%u L%u %s",actor.form,limb.name.data(),tag,sample.identity.body,sample.filter&0x7F,_view.dimensions());
                text.anchor[0]=sample.world.translate.x;text.anchor[1]=sample.world.translate.y;text.anchor[2]=sample.world.translate.z;
                text.offsetPixels[1]=color<2?-16.0f:0.0f;
                std::copy(colors[color].begin(),colors[color].end(),text.color);
                api.draw.texts.push_back(text);
            };
            const auto nativePresent=npc::SourceState::from(source).hasNativePresence();
            if(api.settings.nativeShapes)add(source,nativePresent?0:1,nativePresent?"N+":"N-");
            havok::BodySample copy{};
            if(api.settings.copies&&limb.body.valid()&&api.read(limb.body.id(),copy)&&copy.identity.shape==limb.shape) {
                const bool active=limb.active()&&!(copy.filter&0x4000)&&npc::SourceState::from(copy).hasNativePresence();
                // PA: a power armor hull; F: his fitted shape; R: the native shape.
                const bool own=limb.fitted&&limb.shape==reinterpret_cast<std::uintptr_t>(limb.fitted.get());
                const bool hull=!own&&limb.shape!=limb.source.shape;
                add(copy,active?2:3,hull?(active?"PA+":"PA-"):own?(active?"F+":"F-"):(active?"R+":"R-"));
            }
        }
    }
}
