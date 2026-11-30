#include "Provider.h"
#include <SCISSORS/Actors.h>
#include <SCISSORS/Discovery.h>
#include <SCISSORS/Events.h>
#include <SCISSORS/Hits.h>
#include <Windows.h>
#include <intrin.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

namespace scissors::provider {
    namespace {
        namespace pub=scissors::api;
        using pub::Status;
        using Event=pub::events::Event;
        using Kind=pub::events::Kind;
        using Flag=pub::events::EventFlag;
        constexpr std::uint32_t bit(Flag flag) {return static_cast<std::uint32_t>(flag);}
        pub::Point3 point3(const RE::NiPoint3& p) {return {p.x,p.y,p.z};}
        pub::Hand handOf(std::uint32_t hand) {return hand==0?pub::Hand::Right:pub::Hand::Left;}

        // Events wait here for the frame thread. A frame raises a handful; the
        // queue holds a long menu's or a loading screen's worth, and what does
        // not fit is counted and logged, never grown for.
        constexpr std::size_t kQueue=128;
        struct Tracked {pub::actors::ActorState state{};bool used{};};
        std::mutex lock;                       // queue, states, sequence
        std::array<Event,kQueue> queue{};
        std::size_t queued{};
        std::uint64_t sequence{},droppedEvents{};
        std::array<Tracked,pub::actors::kMaxActors> states{};

        struct Subscriber {std::uint64_t token{};std::uint32_t kindMask{};pub::events::Callback callback{};void* userData{};};
        std::mutex subscriberLock;
        std::array<Subscriber,pub::events::kMaxSubscribers> subscribers{};
        std::uint64_t nextToken{1};

        constexpr std::uint64_t kNoteMs=500;
        struct Note {std::uint32_t target{};RE::NiPoint3 location{};HitNote value{};std::uint64_t time{};bool used{};};
        std::mutex noteLock;
        std::array<Note,16> notes{};

        bool idle(const pub::actors::ActorState& s) {return !s.heldHands&&!s.bladeSlots&&!s.bleeding;}
        // lock held. create: an actor not yet followed takes a free slot, or the
        // one of the idle actor whose state changed longest ago. Null when he is
        // not followed, or every followed actor is held, stabbed or bleeding.
        pub::actors::ActorState* stateOf(std::uint32_t actor,bool create) {
            Tracked* slot{};
            for(auto& t:states)if(t.used&&t.state.actorFormId==actor)return &t.state;
            if(!create)return nullptr;
            for(auto& t:states)if(!t.used){slot=&t;break;}
            if(!slot)for(auto& t:states)if(idle(t.state)&&(!slot||t.state.sequence<slot->state.sequence))slot=&t;
            if(!slot)return nullptr;
            *slot={};slot->used=true;slot->state.actorFormId=actor;
            return &slot->state;
        }
        // follows: the event gives him a state to publish, so he is followed
        // from now on; any other event only changes a state he already has.
        template<class Change> void raise(Event event,bool follows,Change&& change) noexcept {
            if(!event.actorFormId)return;
            try {
                std::scoped_lock guard(lock);
                event.sequence=++sequence;
                if(auto* state=stateOf(event.actorFormId,follows)) {
                    change(*state);state->sequence=event.sequence;
                    // Nothing left to say of him: his slot is free again.
                    if(idle(*state)&&!state->severedParts)for(auto& t:states)if(&t.state==state)t={};
                }
                if(queued<queue.size())queue[queued++]=event;else ++droppedEvents;
            }catch(...){}
        }
        Event make(Kind kind,std::uint32_t actor) {Event e{};e.kind=kind;e.actorFormId=actor;return e;}

        Status SCISSORS_CALL subscribe(const pub::events::Subscription* subscription,std::uint64_t* outToken) noexcept {
            if(!subscription||!outToken)return Status::InvalidArgument;
            if(subscription->size!=sizeof(pub::events::Subscription)||subscription->version!=1)return Status::InvalidSize;
            if(!subscription->callback||!subscription->kindMask||!subscription->modName[0]||
                !std::memchr(subscription->modName,0,sizeof(subscription->modName)))return Status::InvalidArgument;
            try {
                std::scoped_lock guard(subscriberLock);
                for(auto& s:subscribers)if(!s.token) {
                    s={nextToken++,subscription->kindMask,subscription->callback,subscription->userData};*outToken=s.token;
                    spdlog::info("Events: '{}' subscribed (kinds {:X})",subscription->modName,subscription->kindMask);
                    return Status::Ok;
                }
                spdlog::warn("Events: '{}' refused, {} subscribers already",subscription->modName,subscribers.size());
            }catch(...){}
            return Status::CapacityFull;
        }
        Status SCISSORS_CALL unsubscribe(std::uint64_t token) noexcept {
            if(!token)return Status::InvalidArgument;
            try {
                std::scoped_lock guard(subscriberLock);
                for(auto& s:subscribers)if(s.token==token){s={};return Status::Ok;}
            }catch(...){}
            return Status::NotFound;
        }
        Status SCISSORS_CALL getActorState(std::uint32_t actor,pub::actors::ActorState* out) noexcept {
            if(!out||!actor)return Status::InvalidArgument;
            if(out->size!=sizeof(pub::actors::ActorState)||out->version!=1)return Status::InvalidSize;
            try {
                std::scoped_lock guard(lock);
                for(const auto& t:states)if(t.used&&t.state.actorFormId==actor){*out=t.state;return Status::Ok;}
            }catch(...){}
            *out={};out->actorFormId=actor;return Status::Ok;
        }
        Status SCISSORS_CALL copyActorStates(pub::actors::ActorState* out,std::uint32_t maximum,std::uint32_t* outCount) noexcept {
            if(!outCount||(maximum&&!out))return Status::InvalidArgument;
            *outCount=0;
            for(std::uint32_t i=0;i<maximum;++i)if(out[i].size!=sizeof(pub::actors::ActorState)||out[i].version!=1)return Status::InvalidSize;
            try {
                std::scoped_lock guard(lock);
                for(const auto& t:states)if(t.used&&*outCount<maximum)out[(*outCount)++]=t.state;
            }catch(...){}
            return Status::Ok;
        }
        Status SCISSORS_CALL noteHit(const pub::hits::HitNote* note) noexcept {
            if(!note)return Status::InvalidArgument;
            if(note->size!=sizeof(pub::hits::HitNote)||note->version!=1)return Status::InvalidSize;
            const bool effect=note->flags&static_cast<std::uint32_t>(pub::hits::HitFlag::EffectDamage);
            if(!note->targetFormId||!std::isfinite(note->location.x)||!std::isfinite(note->location.y)||!std::isfinite(note->location.z)||
                (effect&&!(std::isfinite(note->effectDamage)&&note->effectDamage>=0.0f)))return Status::InvalidArgument;
            const auto now=GetTickCount64();
            try {
                std::scoped_lock guard(noteLock);
                // A free or expired slot, else the oldest: a note nobody took is a hit SCISSORS never saw.
                Note* slot{};
                for(auto& n:notes)if(!n.used||now-n.time>kNoteMs){slot=&n;break;}
                if(!slot)for(auto& n:notes)if(!slot||n.time<slot->time)slot=&n;
                *slot={note->targetFormId,{note->location.x,note->location.y,note->location.z},
                    {(note->flags&static_cast<std::uint32_t>(pub::hits::HitFlag::NoWound))!=0,effect,effect?note->effectDamage:0.0f},now,true};
            }catch(...){}
            return Status::Ok;
        }

        constexpr pub::events::Api kEvents{&subscribe,&unsubscribe};
        constexpr pub::actors::Api kActors{&getActorState,&copyActorStates};
        constexpr pub::hits::Api kHits{&noteHit};
        struct Published {pub::InterfaceDescriptorV1 descriptor;const char* name;};
        const std::array kPublished{
            Published{{sizeof(pub::InterfaceDescriptorV1),pub::InterfaceId::Events,pub::events::kMajor,pub::events::kMinor,sizeof(kEvents),0,&kEvents},"Events"},
            Published{{sizeof(pub::InterfaceDescriptorV1),pub::InterfaceId::Actors,pub::actors::kMajor,pub::actors::kMinor,sizeof(kActors),0,&kActors},"Actors"},
            Published{{sizeof(pub::InterfaceDescriptorV1),pub::InterfaceId::Hits,pub::hits::kMajor,pub::hits::kMinor,sizeof(kHits),0,&kHits},"Hits"},
        };
        // Every refusal names the DLL that asked, so a mod built for other
        // headers is found from the log. Probing callers cannot flood it.
        void logRefusal(void* caller,std::uint32_t id,std::uint32_t major,std::uint32_t minor,std::uint32_t bytes,Status status) noexcept {
            static std::atomic<std::uint32_t> logged{};
            if(logged.fetch_add(1,std::memory_order_relaxed)>=16)return;
            try {
                std::string name{"unknown module"};
                HMODULE module{};wchar_t path[MAX_PATH]{};
                if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,static_cast<LPCWSTR>(caller),&module)&&
                    GetModuleFileNameW(module,path,MAX_PATH))name=std::filesystem::path(path).filename().string();
                spdlog::error("SCISSORS API request refused: {} asked for interface {} version {}.{} ({} table bytes), status={}. It was built for other SCISSORS headers",
                    name,id,major,minor,bytes,static_cast<unsigned>(status));
            }catch(...){}
        }
    }

    void held(std::uint32_t actor,std::uint32_t hand,std::int32_t bodyPart) noexcept {
        auto e=make(Kind::Held,actor);e.hand=handOf(hand);e.bodyPart=bodyPart;
        raise(e,true,[&](auto& s){s.heldHands|=1u<<(hand&1u);});
    }
    void released(std::uint32_t actor,std::uint32_t hand) noexcept {
        auto e=make(Kind::Released,actor);e.hand=handOf(hand);
        raise(e,false,[&](auto& s){s.heldHands&=~(1u<<(hand&1u));});
    }
    void bladeEntered(std::uint32_t actor,std::uint32_t weaponSlot,std::uint32_t weaponForm,std::int32_t bodyPart,const RE::NiPoint3& wound,bool resumed) noexcept {
        auto e=make(Kind::BladeEntered,actor);e.weaponSlot=weaponSlot;e.sourceFormId=weaponForm;e.bodyPart=bodyPart;e.point=point3(wound);
        if(resumed)e.flags|=bit(Flag::Resumed);
        raise(e,true,[&](auto& s){s.bladeSlots|=1u<<(weaponSlot&31u);});
    }
    void bladeLeft(std::uint32_t actor,std::uint32_t weaponSlot,std::uint32_t weaponForm,float deepest,bool lodged) noexcept {
        auto e=make(Kind::BladeLeft,actor);e.weaponSlot=weaponSlot;e.sourceFormId=weaponForm;e.value=deepest;
        if(lodged)e.flags|=bit(Flag::Lodged);
        raise(e,false,[&](auto& s){s.bladeSlots&=~(1u<<(weaponSlot&31u));});
    }
    void struck(std::uint32_t actor,std::int32_t bodyPart,const RE::NiPoint3& point,float damage,std::uint32_t weaponForm,std::uint32_t striker,bool unarmed) noexcept {
        auto e=make(Kind::Struck,actor);e.bodyPart=bodyPart;e.point=point3(point);e.value=damage;e.sourceFormId=weaponForm;
        if(unarmed){e.hand=handOf(striker);e.flags|=bit(Flag::Unarmed);}else e.weaponSlot=striker;
        raise(e,false,[](auto&){});
    }
    void thrownHit(std::uint32_t actor,std::int32_t bodyPart,const RE::NiPoint3& point,float damage,std::uint32_t itemForm) noexcept {
        auto e=make(Kind::ThrownHit,actor);e.bodyPart=bodyPart;e.point=point3(point);e.value=damage;e.sourceFormId=itemForm;
        raise(e,false,[](auto&){});
    }
    void severed(std::uint32_t actor,std::int32_t bodyPart,bool alive) noexcept {
        auto e=make(Kind::Severed,actor);e.bodyPart=bodyPart;
        if(alive)e.flags|=bit(Flag::Alive);
        raise(e,true,[&](auto& s){if(bodyPart>=0&&bodyPart<32)s.severedParts|=1u<<bodyPart;});
    }
    void bleedingStarted(std::uint32_t actor,std::int32_t bodyPart,float seconds) noexcept {
        auto e=make(Kind::BleedingStarted,actor);e.bodyPart=bodyPart;e.value=seconds;
        raise(e,true,[](auto& s){s.bleeding=1;});
    }
    void bleedingEnded(std::uint32_t actor,bool died) noexcept {
        auto e=make(Kind::BleedingEnded,actor);
        if(died)e.flags|=bit(Flag::Died);
        raise(e,false,[](auto& s){s.bleeding=0;});
    }
    void knockedDown(std::uint32_t actor,float force) noexcept {
        auto e=make(Kind::KnockedDown,actor);e.value=force;
        raise(e,false,[](auto&){});
    }

    void dispatch() noexcept {
        std::array<Event,kQueue> events;std::size_t count{};std::uint64_t dropped{};
        std::array<Subscriber,pub::events::kMaxSubscribers> listeners;
        try {
            {
                std::scoped_lock guard(lock);
                if(!queued&&!droppedEvents)return;
                count=queued;std::copy_n(queue.begin(),count,events.begin());queued=0;
                dropped=droppedEvents;droppedEvents=0;
            }
            {std::scoped_lock guard(subscriberLock);listeners=subscribers;}
            if(dropped)spdlog::warn("Events: {} events were not delivered, more than {} waited for one frame",dropped,kQueue);
        }catch(...){return;}
        for(std::size_t i=0;i<count;++i)for(const auto& s:listeners)
            if(s.token&&(s.kindMask&pub::events::maskOf(events[i].kind)))s.callback(&events[i],s.userData);
    }
    void clearSession() noexcept {
        try {
            {std::scoped_lock guard(lock);queued=0;droppedEvents=0;states={};}
            std::scoped_lock guard(noteLock);notes={};
        }catch(...){}
    }
    bool takeHitNote(std::uint32_t target,const RE::NiPoint3& location,HitNote& note) noexcept {
        const auto now=GetTickCount64();
        try {
            std::scoped_lock guard(noteLock);
            Note* best{};
            for(auto& n:notes) {
                const float dx=n.location.x-location.x,dy=n.location.y-location.y,dz=n.location.z-location.z;
                if(!n.used||n.target!=target||now-n.time>kNoteMs||!(dx*dx+dy*dy+dz*dz<=0.25f))continue;
                if(!best||n.time<best->time)best=&n;
            }
            if(!best)return false;
            note=best->value;*best={};return true;
        }catch(...){return false;}
    }
}

extern "C" __declspec(dllexport) scissors::api::Status SCISSORS_CALL SCISSORSAPI_QueryInterfaceV1(scissors::api::InterfaceId interfaceId,std::uint32_t exactMajor,
    std::uint32_t minimumMinor,std::uint32_t minimumTableBytes,const scissors::api::InterfaceDescriptorV1** outDescriptor) noexcept {
    using scissors::api::Status;
    if(!outDescriptor)return Status::InvalidArgument;
    *outDescriptor=nullptr;
    Status status=Status::UnknownInterface;
    for(const auto& entry:scissors::provider::kPublished) {
        const auto& d=entry.descriptor;
        if(d.interfaceId!=interfaceId)continue;
        status=d.major!=exactMajor?Status::UnsupportedMajor:d.minor<minimumMinor?Status::UnsupportedMinor:d.tableByteSize<minimumTableBytes?Status::TableTooSmall:Status::Ok;
        if(status==Status::Ok){*outDescriptor=&d;return status;}
        break;
    }
    scissors::provider::logRefusal(_ReturnAddress(),static_cast<std::uint32_t>(interfaceId),exactMajor,minimumMinor,minimumTableBytes,status);
    return status;
}
