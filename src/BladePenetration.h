#pragma once
#include "BladePolicy.h"
#include <atomic>

namespace redux {
    // Blade penetration for one weapon slot (0 right equip, 1 left equip).
    class BladePenetration {
        struct Contact {
            ni::BodyIdentity target{};
            std::uintptr_t world{};
            std::uint64_t generation{},milliseconds{};
            std::uint32_t weapon{ni::kInvalidBody};
            RE::NiPoint3 pointLocal{};
            bool valid{};
        };
        // Nonblocking producer/consumer channel; ROCK drains callbacks before
        // clear or structural edits.
        struct Channel {
            std::atomic_flag busy=ATOMIC_FLAG_INIT;
            Contact value{};
            void publish(const Contact& contact){if(busy.test_and_set(std::memory_order_acquire))return;value=contact;busy.clear(std::memory_order_release);}
            bool read(Contact& out){if(busy.test_and_set(std::memory_order_acquire))return false;out=value;busy.clear(std::memory_order_release);return out.valid;}
            void clear(){value={};}
        } _contacts;
        std::uint32_t _slot{};
        std::uint64_t _generation{},_frameIndex{};
        std::uint32_t _form{};
        std::uint32_t _source{ni::kInvalidBody},_weapon{ni::kInvalidBody};
        RE::NiPoint3 _sourceTip{},_center{};
        blade::Blade _blade{};
        std::uintptr_t _world{};
        float _scale{1},_depth{};
        Contact _contact{};
        havok::OwnedBody _anchor;
        havok::physics::OwnedConstraint _slider;
        bool _pair{},_unavailable{};
        RE::NiTransform _entry{},_lastTarget{};
        std::atomic<bool> _physicsFailed{};
        bool resolve(Services&,const ni::WeaponFrame&,blade::Blade&);
        bool target(Services&,havok::BodySample&);
        void release(Services&,const char*);
    public:
        explicit BladePenetration(std::uint32_t slot):_slot(slot){}
        void update(Services&,const ni::WeaponFrame&,ni::WeaponCommand&);
        bool step(Services&,const ni::Frame&);
        void contact(Services&,const ni::Contact&);
        void retire(Services&);
    };
}
