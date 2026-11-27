#include "Jiggle.h"
#include "PhysicsMath.h"
#include "Profile.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ProcessLists.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <immintrin.h>
#include <string_view>

namespace scissors::jiggle {
    namespace {
        constexpr Tissue kBreast{"breast",2.2f,0.28f,1.6f,1.0f};
        constexpr Tissue kButtock{"buttock",3.0f,0.40f,0.9f,0.6f};
        constexpr Tissue kBelly{"belly",2.5f,0.45f,0.7f,0.5f};
        constexpr Tissue kGenital{"genital",1.8f,0.25f,2.5f,1.0f};
        constexpr Tissue kThigh{"thigh",3.5f,0.50f,0.4f,0.4f};
        // Soft-tissue bones are taken by name, unlike the parts that get
        // collision bodies: nothing in a bone's shape says that it is soft,
        // and these names are the convention body meshes, skeleton mods and
        // physics presets share. A skeleton made for physics (ZeX) carries
        // each soft part twice, as siblings: `Breast_L_00`, `Penis_00`,
        // `Butt_L_01` are posed by animations, which write them every
        // frame, and `Breast_CBP_L_00`, `Penis_CBP_00`, `Butt_CBP_L_01` are
        // left alone for physics. Only the `_CBP_` ones swing, and with
        // them the soft bones of the game's own skeleton (`LBreast_skin`,
        // `RButtFat_skin`, `Belly_skin`). An `_OFFSET` bone is a fixed joint
        // inside a chain.
        struct Named {std::string_view part;const Tissue* tissue;};
        constexpr std::array<Named,5> kPhysics{{{"breast",&kBreast},{"butt",&kButtock},{"belly",&kBelly},{"penis",&kGenital},{"thigh",&kThigh}}};
        constexpr std::array<Named,3> kSkin{{{"breast",&kBreast},{"buttfat",&kButtock},{"belly",&kBelly}}};

        constexpr float kStepSeconds=1.0f/240.0f;  // the longest spring step
        constexpr int kMostSteps=24;
        constexpr float kLongestFrame=0.1f;        // past this the swing starts over
        constexpr float kFarthestMove=40.0f;       // a bone placed farther in one update was moved, not animated
        constexpr float kPressSeconds=0.1f;        // a touch counts this long after ROCK last reported it
        constexpr float kFastestPress=150.0f;      // game units a second
        constexpr float kReachGame=2000.0f,kDiscoverySeconds=0.5f,kReportSeconds=5.0f;

        bool contains(std::string_view text,std::string_view part) {
            const auto same=[](char a,char b){return std::tolower(static_cast<unsigned char>(a))==b;};
            return std::search(text.begin(),text.end(),part.begin(),part.end(),same)!=text.end();
        }
        const Tissue* tissueOf(const char* name) {
            if(!name)return nullptr;
            const std::string_view text{name};
            if(contains(text,"offset"))return nullptr;
            if(contains(text,"_cbp_")){for(const auto& named:kPhysics)if(contains(text,named.part))return named.tissue;return nullptr;}
            if(text.size()>5&&contains(text.substr(text.size()-5),"_skin"))for(const auto& named:kSkin)if(contains(text,named.part))return named.tissue;
            return nullptr;
        }
        float dot(const RE::NiPoint3& a,const RE::NiPoint3& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        RE::NiPoint3 sum(const RE::NiPoint3& a,const RE::NiPoint3& b,float scale=1.0f){return {a.x+b.x*scale,a.y+b.y*scale,a.z+b.z*scale};}
        bool sameBytes(const RE::NiTransform& a,const RE::NiTransform& b){return !std::memcmp(&a,&b,sizeof(a));}
        bool readable(const fitted::Placement& at){return physics_math::isFiniteTransform(at.local)&&physics_math::isFiniteTransform(at.parent);}
    }

    void Body::put(Bone& bone) {
        fitted::Placement now{};
        // Only where the engine still holds what was written here.
        if(bone.wrote&&fitted::placement(bone.at,now)&&now.identity==bone.identity&&sameBytes(now.local,bone.written))
            (void)fitted::place(bone.at,bone.rest,bone.identity);
        bone={};
    }
    void Body::release() {
        for(std::size_t i=0;i<_count;++i)put(_bones[i]);
        _count=0;
    }
    std::size_t Body::find(RE::NiAVObject* root) {
        release();
        RE::NiPointer<RE::NiAVObject> tree;
        const auto rows=fitted::bones(root,tree);
        std::array<std::int32_t,kMaxBones> above{};
        for(std::int32_t row=0;row<rows&&_count<_bones.size();++row) {
            fitted::Anchor at{tree,row};
            const auto* tissue=tissueOf(fitted::name(at));
            fitted::Placement now{};
            if(!tissue||!fitted::placement(at,now)||!readable(now))continue;
            above[_count]=now.parentRow;
            auto& bone=_bones[_count++];bone={};
            bone.at=std::move(at);bone.identity=now.identity;bone.tissue=tissue;bone.rest=now.local;
        }
        // A chain (five breast bones, six of a penis) swings link on link,
        // so each link takes its share of the tissue's travel and throw and
        // the whole chain moves as far as a single bone would. A bone's
        // parent lies before it in the array, as the engine's own update
        // needs.
        std::array<std::uint8_t,kMaxBones> top{},depth{},length{};
        for(std::size_t i=0;i<_count;++i) {
            top[i]=static_cast<std::uint8_t>(i);
            std::int32_t up=above[i];
            for(int hops=0;up>=0&&hops<64;++hops) {
                std::size_t taken=0;
                while(taken<i&&_bones[taken].at.row!=up)++taken;
                if(taken<i) {
                    if(_bones[taken].tissue==_bones[i].tissue){top[i]=top[taken];depth[i]=static_cast<std::uint8_t>(depth[taken]+1);}
                    break;
                }
                fitted::Placement higher{};
                if(!fitted::placement({tree,up},higher))break;
                up=higher.parentRow;
            }
            length[top[i]]=(std::max)(length[top[i]],static_cast<std::uint8_t>(depth[i]+1));
        }
        for(std::size_t i=0;i<_count;++i)_bones[i].share=1.0f/static_cast<float>(length[top[i]]);
        return _count;
    }
    std::string Body::names() const {
        std::string result;
        for(std::size_t i=0;i<_count;++i){if(i)result+=' ';result+=fitted::name(_bones[i].at);}
        return result;
    }
    void Body::press(const fitted::Anchor& at,const RE::NiPoint3& into,float speed,float gap) {
        const float size=std::sqrt(dot(into,into));
        if(!(size>0.0001f)||!std::isfinite(size)||!std::isfinite(speed)||!std::isfinite(gap))return;
        for(std::size_t i=0;i<_count;++i) {
            auto& bone=_bones[i];
            if(!fitted::same(bone.at,at))continue;
            // Of several touches between two updates, the one that leaves
            // the part the least room counts.
            constexpr float kPerSecond=90.0f;
            if(bone.pressSeconds>=kPressSeconds&&bone.pressSpeed-bone.pressGap*kPerSecond>=speed-gap*kPerSecond)return;
            bone.into={into.x/size,into.y/size,into.z/size};
            bone.pressSpeed=speed;bone.pressGap=gap;bone.pressSeconds=kPressSeconds;
            return;
        }
    }
    void Body::update(float delta,Report& report) {
        if(!(delta>0)||!std::isfinite(delta))return;
        for(std::size_t i=0;i<_count;) {
            auto& bone=_bones[i];
            fitted::Placement now{};
            if(!fitted::placement(bone.at,now)||now.identity!=bone.identity||!readable(now)) {
                // The row holds another bone now, or none: nothing of this
                // one is left to put back.
                ++report.lost;
                if(i!=--_count)bone=std::move(_bones[_count]);
                _bones[_count]={};
                continue;
            }
            const bool kept=bone.wrote&&sameBytes(now.local,bone.written);
            if(bone.wrote&&!kept) {
                bone.rest=now.local;
                if(!report.rewritten++)std::snprintf(report.rewrittenBone.data(),report.rewrittenBone.size(),"%s",fitted::name(bone.at));
            }
            const auto& tissue=*bone.tissue;
            const float travel=tissue.travel*bone.share,follow=tissue.follow*bone.share;
            const RE::NiPoint3 place=math::localPointToWorld(now.parent,bone.rest.translate);
            // What the skeleton's own update made of the last write: the
            // bone stands off its unswung place by the offset asked for
            // when the engine carried the write to the world.
            if(RE::NiTransform world{};kept&&fitted::world(bone.at,world)) {
                const auto off=sum(world.translate,place,-1.0f);
                report.applied=(std::max)(report.applied,std::sqrt(dot(off,off)));
                report.asked=(std::max)(report.asked,std::sqrt(dot(bone.offset,bone.offset)));
            }
            const auto moved=sum(place,bone.place,-1.0f);
            ++report.updates;
            if(bone.started&&moved.x==0&&moved.y==0&&moved.z==0)++report.still;
            if(!bone.started||delta>kLongestFrame||dot(moved,moved)>kFarthestMove*kFarthestMove) {
                bone.started=true;bone.paced=false;bone.pace={};bone.offset={};bone.speed={};
            } else {
                // The bone's change of pace throws the tissue the other way;
                // its first pace is no change.
                const RE::NiPoint3 pace{moved.x/delta,moved.y/delta,moved.z/delta};
                if(bone.paced)bone.speed=sum(bone.speed,sum(pace,bone.pace,-1.0f),-follow);
                bone.pace=pace;bone.paced=true;
                const bool pressed=bone.pressSeconds>0;
                // A part closes on the hand no faster than the hand lets it:
                // by what is left of the gap, and by the hand's own speed.
                const float least=pressed?std::clamp(bone.pressSpeed-bone.pressGap/delta,-kFastestPress,kFastestPress):0.0f;
                const float omega=6.2831853f*tissue.hertz;
                const int steps=std::clamp(static_cast<int>(std::ceil(delta/kStepSeconds)),1,kMostSteps);
                const float step=delta/static_cast<float>(steps);
                for(int s=0;s<steps;++s) {
                    bone.speed=sum(bone.speed,sum(bone.offset,bone.speed,2.0f*tissue.damping/omega),-omega*omega*step);
                    if(pressed) {
                        const float along=dot(sum(bone.pace,bone.speed),bone.into);
                        if(along<least)bone.speed=sum(bone.speed,bone.into,least-along);
                    }
                    bone.offset=sum(bone.offset,bone.speed,step);
                }
                if(pressed) {
                    ++report.pushed;
                    // Until ROCK reports the hand again it is taken to rest
                    // on the part where it is.
                    bone.pressSeconds-=delta;bone.pressSpeed=0;bone.pressGap=0;
                }
                if(const float reach=std::sqrt(dot(bone.offset,bone.offset));reach>travel) {
                    const RE::NiPoint3 out{bone.offset.x/reach,bone.offset.y/reach,bone.offset.z/reach};
                    bone.offset={out.x*travel,out.y*travel,out.z*travel};
                    if(const float leaving=dot(bone.speed,out);leaving>0)bone.speed=sum(bone.speed,out,-leaving);
                }
            }
            bone.place=place;
            report.farthest=(std::max)(report.farthest,std::sqrt(dot(bone.offset,bone.offset)));
            auto local=bone.rest;
            const RE::NiPoint3 shift=math::worldVectorToLocal(now.parent,bone.offset);
            local.translate=sum(local.translate,shift);
            if(physics_math::isFiniteTransform(local)&&fitted::place(bone.at,local,bone.identity)){bone.written=local;bone.wrote=true;}
            ++report.bones;++i;
        }
    }

    void Runtime::release(Actor& actor) {
        actor.body.release();
        actor.handle={};actor.form=0;actor.root=0;
    }
    void Runtime::clear() {
        for(auto& actor:_actors)release(actor);
        _world=0;_discovery=0;_report=0;_seen={};
    }
    void Runtime::touched(const Services& api,const ni::HandContact& event) {
        // Only a part's body can carry soft tissue, and those are SCISSORS' own.
        if(event.targetLayer!=ni::kPassiveObstacleLayer||!event.normalValid)return;
        const auto normal=fromApi(event.normalWorld);const auto point=fromApi(event.pointWorld);
        if(!physics_math::isFinitePoint(normal)||!physics_math::isFinitePoint(point))return;
        // ROCK's normal points from the touched body to the hand.
        Touch touch{event.frame.world,event.target,{-normal.x,-normal.y,-normal.z},0.0f,event.separationValid?event.separationGame:0.0f};
        havok::BodySample hand{};
        if(api.read(event.handBody,hand)&&hand.motionValid)touch.speed=dot(hand.pointVelocity(point),touch.into);
        if(_touchBusy.test_and_set(std::memory_order_acquire))return;
        if(_touchCount<_touches.size())_touches[_touchCount++]=touch;
        _touchBusy.clear(std::memory_order_release);
    }
    std::size_t Runtime::take(std::array<Touch,kMaxTouches>& out) {
        // A physics thread holds the flag for one copy.
        while(_touchBusy.test_and_set(std::memory_order_acquire))_mm_pause();
        const auto count=_touchCount;
        std::copy_n(_touches.begin(),count,out.begin());
        _touchCount=0;
        _touchBusy.clear(std::memory_order_release);
        return count;
    }
    void Runtime::press(std::uint32_t form,const fitted::Anchor& bone,const RE::NiPoint3& into,float speed,float gap) {
        for(auto& actor:_actors)if(actor.form==form){actor.body.press(bone,into,speed,gap);return;}
    }
    void Runtime::discover(const ni::Frame& frame) {
        struct Candidate {RE::ActorHandle handle{};std::uint32_t form{};float distance{};RE::NiAVObject* root{};};
        std::array<Candidate,kMaxActors> candidates{};std::size_t count=0;
        auto* processes=RE::ProcessLists::GetSingleton();auto* player=RE::PlayerCharacter::GetSingleton();
        if(processes&&player) {
            const auto& handles=processes->highActorHandles;const auto limit=(std::min)(handles.size(),256u);
            const auto eye=fromApi(frame.hmdPosition);
            for(decltype(handles.size()) i=0;i<limit;++i) {
                auto actor=handles[i].get();
                if(!actor||actor.get()==player||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false))continue;
                auto* root=actor->Get3D();
                if(!root)continue;
                const auto away=sum(actor->GetPosition(),eye,-1.0f);
                const float distance=dot(away,away);
                if(!std::isfinite(distance)||distance>kReachGame*kReachGame)continue;
                std::size_t insert=0;while(insert<count&&candidates[insert].distance<=distance)++insert;
                if(insert==candidates.size())continue;
                if(count<candidates.size())++count;
                for(std::size_t j=count-1;j>insert;--j)candidates[j]=candidates[j-1];
                candidates[insert]={handles[i],actor->GetFormID(),distance,root};
            }
        }
        const auto holds=[](const Actor& slot,const Candidate& candidate) {
            return slot.form==candidate.form&&slot.handle==candidate.handle&&slot.root==reinterpret_cast<std::uintptr_t>(candidate.root);
        };
        for(auto& slot:_actors) {
            if(!slot.form)continue;
            bool wanted=false;for(std::size_t i=0;i<count;++i)wanted|=holds(slot,candidates[i]);
            if(!wanted)release(slot);
        }
        for(std::size_t i=0;i<count;++i) {
            Actor* slot=nullptr;
            for(auto& value:_actors)if(holds(value,candidates[i]))slot=&value;
            if(slot)continue;
            for(auto& value:_actors)if(!value.form){slot=&value;break;}
            if(!slot)break;
            slot->handle=candidates[i].handle;slot->form=candidates[i].form;slot->root=reinterpret_cast<std::uintptr_t>(candidates[i].root);
            if(const auto found=slot->body.find(candidates[i].root);found&&profile::enabled.load(std::memory_order_relaxed))spdlog::info("Soft tissue taken: actor={:08X} bones={} ({})",slot->form,found,slot->body.names());
        }
    }
    void Runtime::update(const ni::Frame& frame) {
        if(!frame.worldReady||!frame.hmdValid){clear();return;}
        if(_world&&_world!=frame.world)clear();
        _world=frame.world;
        // Behind a menu the game stands still and so do the bones.
        if(frame.menuBlocked)return;
        const float delta=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0;
        if((_discovery-=delta)<=0){discover(frame);_discovery=kDiscoverySeconds;}
        Report now{};
        for(auto& slot:_actors) {
            if(!slot.form)continue;
            auto actor=slot.handle.get();
            if(!actor||actor->GetFormID()!=slot.form||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||
                reinterpret_cast<std::uintptr_t>(actor->Get3D())!=slot.root){release(slot);continue;}
            slot.body.update(delta,now);
        }
        _seen.bones=(std::max)(_seen.bones,now.bones);_seen.lost+=now.lost;_seen.pushed+=now.pushed;
        _seen.farthest=(std::max)(_seen.farthest,now.farthest);
        _seen.asked=(std::max)(_seen.asked,now.asked);_seen.applied=(std::max)(_seen.applied,now.applied);
        if(!_seen.rewritten)_seen.rewrittenBone=now.rewrittenBone;
        _seen.rewritten+=now.rewritten;_seen.updates+=now.updates;_seen.still+=now.still;
        if((_report-=delta)>0)return;
        _report=kReportSeconds;
        if(profile::enabled.load(std::memory_order_relaxed)&&(_seen.bones||_seen.lost))spdlog::info("SOFT_TISSUE bones={} farthest={:.2f} asked={:.2f} applied={:.2f} rewritten={} ({}) still={}/{} pressed={} lost={}",
            _seen.bones,_seen.farthest,_seen.asked,_seen.applied,_seen.rewritten,_seen.rewritten?_seen.rewrittenBone.data():"none",_seen.still,_seen.updates,
            _seen.pushed,_seen.lost);
        _seen={};
    }
}
