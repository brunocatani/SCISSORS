#include "NpcCollision.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ProcessLists.h>
#include <RE/NetImmerse/NiNode.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstdio>

namespace redux {
    bool NpcCollision::resolveSupplement(Services& api,std::uint32_t body,RE::ActorHandle& actor,ni::BodyIdentity& source) const {
        for(const auto& slot:_actors)for(const auto& limb:slot.limbs)if(slot.form&&limb.enabled&&limb.body.id==body) {
            ni::BodySnapshot live{};
            if(!api.read(limb.source.body,live)||live.identity!=limb.source)return false;
            actor=slot.handle;source=limb.source;return true;
        }
        return false;
    }
    namespace {
        constexpr float kDiscoverySeconds=0.25f,kReachGame=240.0f,kRetainGame=320.0f,kStaleSeconds=0.1f;
        constexpr std::uint32_t kFilter=(0x000Fu<<16)|ni::kPassiveObstacleLayer,kDisabledFilter=kFilter|0x4000;
        float distanceSquared(const RE::NiPoint3& a,const rock::api::Point3& b){const auto d=a-fromApi(b);return d.x*d.x+d.y*d.y+d.z*d.z;}
    }
    void NpcCollision::release(Services& api,Actor& actor) {
        for(auto& limb:actor.limbs){limb.body.retire(api);limb={};}
        actor.handle={};actor.form=0;actor.root=0;
    }
    void NpcCollision::clear(Services& api) {
        for(auto& actor:_actors)release(api,actor);
        _world=0;_discovery=0;_sourceAge=0;_lastActive=_lastPooled=0;
        api.native->setDynamicObstacleLayers(api.owner,0);
    }
    void NpcCollision::scan(Services& api,Actor& actor,RE::NiAVObject* root) {
        for(auto& limb:actor.limbs)limb.seen=false;
        std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;
        std::size_t cursor=0,queued=1;bool truncated=false;
        while(cursor<queued) {
            auto* node=nodes[cursor++];
            if(auto* collision=node->collisionObject.get()) {
                std::uint32_t id=ni::kInvalidBody;ni::BodySnapshot sample{};
                if(api.native->resolveCollisionBody(api.owner,reinterpret_cast<std::uintptr_t>(collision),&id)==Status::Ok&&
                    api.read(id,sample)&&npc::SourceState::from(sample).animatedLimb()) {
                    Limb* found=nullptr;Limb* empty=nullptr;
                    for(auto& limb:actor.limbs){if(limb.source==sample.identity){found=&limb;break;}if(!npc::valid(limb.source)&&!empty)empty=&limb;}
                    if(!found){found=empty;if(found){found->source=sample.identity;const auto* name=node->name.c_str();std::snprintf(found->name.data(),found->name.size(),"%s",name?name:"unnamed");}}
                    if(found)found->seen=true;else truncated=true;
                }
            }
            if(auto* branch=node->IsNode()) {
                const auto& children=branch->GetRuntimeData().children;
                const auto limit=(std::min)(std::size_t(children.size()),nodes.size());truncated|=children.size()>limit;
                for(std::size_t i=0;i<limit;++i)if(auto* child=children[static_cast<std::uint16_t>(i)].get()) {
                    if(queued==nodes.size()){truncated=true;break;}nodes[queued++]=child;
                }
            }
        }
        for(auto& limb:actor.limbs)if(!limb.seen){limb.body.retire(api);limb={};}
        if(truncated&&_logInterval<=0)spdlog::warn("NPC discovery truncated: actor={:08X} nodes={}",actor.form,cursor);
    }
    void NpcCollision::discover(Services& api,const ni::Frame& frame) {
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
            scan(api,*slot,root);
            if(first){std::size_t limbs=0;for(const auto& limb:slot->limbs)limbs+=npc::valid(limb.source);spdlog::info("NPC source discovery: actor={:08X} limbs={}",slot->form,limbs);}
        }
    }
    void NpcCollision::update(Services& api,const ni::Frame& frame) {
        const bool visualize=api.settings.master&&(api.settings.nativeShapes||api.settings.copies);
        if((!api.settings.collision&&!visualize)||!frame.worldReady||!frame.hmdValid||frame.menuBlocked){clear(api);return;}
        if(_world&&_world!=frame.world)clear(api);
        _world=frame.world;_sourceAge=0;
        const auto mask=api.settings.collision?(std::uint64_t{1}<<33)|(std::uint64_t{1}<<ni::kPassiveObstacleLayer):0;
        if(api.native->setDynamicObstacleLayers(api.owner,mask)!=Status::Ok){clear(api);return;}
        _logInterval-=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0;
        _discovery-=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0;
        if(_discovery<=0){discover(api,frame);_discovery=kDiscoverySeconds;}
        std::size_t creates=8;
        for(auto& slot:_actors) {
            if(!slot.form)continue;
            auto actor=slot.handle.get();
            const float distance=actor?distanceSquared(actor->GetPosition(),frame.hmdPosition):INFINITY;
            if(!actor||actor->GetFormID()!=slot.form||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||
                reinterpret_cast<std::uintptr_t>(actor->Get3D())!=slot.root||!std::isfinite(distance)||distance>kRetainGame*kRetainGame){release(api,slot);continue;}
            for(auto& limb:slot.limbs) {
                if(!npc::valid(limb.source))continue;
                if(!api.settings.collision){limb.body.retire(api);limb.enabled=limb.failed=false;continue;}
                ni::BodySnapshot live{};
                if(!api.read(limb.source.body,live)||live.identity!=limb.source) {
                    if(_logInterval<=0)spdlog::warn("NPC source lost: actor={:08X} body={} stage={}",slot.form,limb.source.body,static_cast<unsigned>(live.stage));
                    limb.body.retire(api);limb={};continue;
                }
                const auto source=npc::SourceState::from(live);
                if(!source.animatedLimb()||limb.failed){limb.body.retire(api);limb.enabled=false;continue;}
                if(!source.needsSupplement()||limb.body.valid()||!creates)continue;
                --creates;
                const auto request=npc::makeSupplementBodyRequest(live,kDisabledFilter);
                if(!limb.body.create(api,request)){limb.failed=true;spdlog::warn("NPC collider creation failed: actor={:08X} source={}",slot.form,limb.source.body);}
            }
        }
        std::size_t active=0,pooled=0;for(const auto& slot:_actors)for(const auto& limb:slot.limbs){active+=limb.enabled;pooled+=limb.body.valid();}
        if(_logInterval<=0){if(active!=_lastActive||pooled!=_lastPooled||_driveFailures||_staleSuppressions)
            spdlog::info("NPC collision: active={} pooled={} driveFailures={} timingSuppressions={}",active,pooled,_driveFailures,_staleSuppressions);
            _lastActive=active;_lastPooled=pooled;_driveFailures=_staleSuppressions=0;_logInterval=1.0f;}
    }
    void NpcCollision::step(Services& api,const ni::Frame& frame) {
        if(frame.world!=_world)return;
        const bool timed=frame.timingValid&&!frame.timingFallback&&std::isfinite(frame.substepSeconds)&&frame.substepSeconds>0.000001f&&frame.substepSeconds<=0.25f;
        if(timed)_sourceAge+=frame.substepSeconds;
        const bool fresh=timed&&_sourceAge<=kStaleSeconds;
        for(auto& actor:_actors)for(auto& limb:actor.limbs)if(limb.body.valid()) {
            ni::BodySnapshot source{};
            if(!fresh||limb.failed||!api.read(limb.source.body,source)||!npc::SourceState::from(source).canDrive(limb.source)) {
                if(limb.enabled){if(!fresh)++_staleSuppressions;if(!limb.body.filter(api,kDisabledFilter))limb.failed=true;limb.enabled=false;}continue;
            }
            const bool driven=limb.enabled?limb.body.drive(api,source.world,frame.substepSeconds):limb.body.place(api,fromApi(source.world));
            if(!driven){limb.body.filter(api,kDisabledFilter);limb.enabled=false;limb.failed=true;++_driveFailures;continue;}
            if(!limb.enabled){limb.enabled=limb.body.filter(api,kFilter);if(!limb.enabled){limb.failed=true;++_driveFailures;}}
        }
    }
    void NpcCollision::draw(Services& api,const ni::Frame& frame) {
        if(!api.settings.master||(!api.settings.nativeShapes&&!api.settings.copies)||frame.world!=_world)return;
        constexpr std::array<std::array<float,4>,4> colors{{{0.05f,1,0.95f,0.85f},{0.2f,0.4f,1,0.45f},{1,0.1f,0.75f,0.95f},{0.6f,0.6f,0.6f,0.35f}}};
        std::uint32_t count=0;
        for(const auto& actor:_actors)for(const auto& limb:actor.limbs)if(actor.form&&npc::valid(limb.source)) {
            ni::BodySnapshot source{};if(!api.read(limb.source.body,source)||source.identity!=limb.source)continue;
            const auto add=[&](const ni::BodySnapshot& sample,unsigned color,const char* tag) {
                if(count>=_visuals.size())return;
                auto& value=_visuals[count++];value={};value.identity=sample.identity;
                value.labelOffsetY=color<2?-16.0f:0.0f;
                if(color==1)value.flags|=static_cast<unsigned>(ni::VisualFlag::InactiveSource);
                std::copy(colors[color].begin(),colors[color].end(),value.color);
                if(api.settings.labels){value.flags|=static_cast<unsigned>(ni::VisualFlag::Dimensions);
                    std::snprintf(value.label,sizeof(value.label),"%08X %.22s %s #%u L%u",actor.form,limb.name.data(),tag,sample.identity.body,sample.filter&0x7F);}
            };
            const auto nativePresent=npc::SourceState::from(source).hasNativePresence();
            if(api.settings.nativeShapes)add(source,nativePresent?0:1,nativePresent?"N+":"N-");
            ni::BodySnapshot copy{};
            if(api.settings.copies&&limb.body.valid()&&api.read(limb.body.id,copy)&&copy.identity.shape==limb.source.shape) {
                const bool active=limb.enabled&&!(copy.filter&0x4000)&&npc::SourceState::from(copy).hasNativePresence();
                add(copy,active?2:3,active?"R+":"R-");
            }
        }
        api.native->publishVisuals(api.owner,_visuals.data(),count);
    }
}
