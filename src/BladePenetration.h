#pragma once
#include "BladePolicy.h"
#include <atomic>

namespace redux {
    class BladePenetration {
        struct Contact {
            ni::BodyIdentity target{};
            std::uintptr_t world{};
            std::uint64_t generation{},milliseconds{};
            std::uint32_t weapon{ni::kInvalidBody};
            RE::NiPoint3 pointLocal{};
            bool valid{};
        };
        // Same nonblocking producer/consumer discipline as the original contact
        // channel. The provider drains callbacks before clear or structural edits.
        struct Channel {
            std::atomic_flag busy=ATOMIC_FLAG_INIT;
            Contact value{};
            void publish(const Contact& contact){if(busy.test_and_set(std::memory_order_acquire))return;value=contact;busy.clear(std::memory_order_release);}
            bool read(Contact& out){if(busy.test_and_set(std::memory_order_acquire))return false;out=value;busy.clear(std::memory_order_release);return out.valid;}
            void clear(){value={};}
        } _contacts;
        std::uint64_t _generation{};
        std::uint32_t _source{ni::kInvalidBody},_weapon{ni::kInvalidBody};
        RE::NiPoint3 _sourceTip{},_center{};
        blade::Blade _blade{};
        std::uintptr_t _world{};
        float _scale{1},_depth{};
        Contact _contact{};
        Body _anchor;
        ni::Resource _slider{};
        bool _pair{},_unavailable{};
        RE::NiTransform _entry{},_lastTarget{};
        std::atomic<bool> _physicsFailed{};
        bool resolve(Services&,const ni::WeaponFrame&,blade::Blade&);
        bool target(Services&,RE::NiTransform&);
        void release(Services&,const char*);
    public:
        void update(Services&,const ni::WeaponFrame&,ni::WeaponCommand&);
        bool step(Services&,const ni::Frame&);
        void contact(Services&,const ni::Contact&);
        void retire(Services&);
    };
}
