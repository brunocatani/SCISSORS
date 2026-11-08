#pragma once
#include "BladePolicy.h"
#include "NativeMeleeBridge.h"
#include "ShapeView.h"
#include <atomic>

namespace scissors {
    // Blade penetration for one weapon slot (0 right equip, 1 left equip), as
    // Blade & Sorcery's pierce damagers: a tip that strikes or presses into an
    // NPC body (SCISSORS' NPC shapes, layer 33, or ragdoll limbs, layer 8) slides
    // along its own axis inside it, against axial friction that grows with
    // speed, deals deep damage once past the part's deep depth and skewer
    // damage once the tip leaves the far side. A stabbed ragdoll limb is
    // dragged across the blade's axis toward the hand.
    class BladePenetration {
    public:
        // A pierce damage event: the struck body, the entry point on it, the
        // blade axis into it, the tip velocity (game units per second), the
        // native hit scale, the tip's depth past the entry (game units) and
        // which event it is (entry, deep or skewer).
        struct Insertion {
            ni::BodyIdentity target{};
            RE::NiPoint3 point{},axis{},velocity{};
            float damageScale{},depth{};
            native_melee::Phase phase{};
            bool valid{};
        };
    private:
        struct Contact {
            ni::BodyIdentity target{};
            std::uintptr_t world{};
            std::uint64_t generation{},milliseconds{};
            std::uint32_t weapon{ni::kInvalidBody},layer{};
            RE::NiPoint3 pointLocal{},intoLocal{}; // contact and surface normal into the body, in the body's frame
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
        float _scale{1},_depth{},_reached{},_friction{};
        Contact _contact{};
        havok::OwnedBody _anchor;
        havok::physics::OwnedConstraint _slider;
        bool _pair{},_unavailable{},_deep{},_skewered{};
        // The entry is reported once, on the frame after it, as a strike
        // when no stroke struck him (a slow or pressed-in stab).
        bool _entryPending{};
        float _entrySpeed{};
        blade::Part _part{};
        blade::Resistance _resistance{};
        RE::NiTransform _entry{},_lastTarget{};
        // Ragdoll drag: the entry point in the weapon frame, and where the
        // requested weapon carries it this frame (game units, world).
        RE::NiPoint3 _entryWeaponLocal{},_dragTarget{},_dragAxis{};
        bool _drag{};
        // The previous frame's requested weapon and head position: the tip's
        // impact velocity with locomotion removed.
        RE::NiTransform _previousRequest{};
        RE::NiPoint3 _previousHmd{};
        bool _previousValid{};
        ShapeView _shapes;
        // Why the physics step gave up the slider (0 = it did not), for the release log.
        enum class StepFailure : std::uint8_t { None, World, TargetRead, TargetIdentity, Timing, Teleport, Rotation, Anchor };
        std::atomic<StepFailure> _physicsFailed{StepFailure::None};
        bool resolve(Services&,const ni::WeaponFrame&,blade::Blade&);
        bool target(Services&,havok::BodySample&);
        bool drag(Services&,const havok::BodySample&,float seconds);
        void release(Services&,const char*);
    public:
        explicit BladePenetration(std::uint32_t slot):_slot(slot){}
        // Reports at most one damage event per frame: entry, deep, then skewer.
        void update(Services&,const ni::WeaponFrame&,ni::WeaponCommand&,Insertion&);
        bool step(Services&,const ni::Frame&);
        void contact(Services&,const ni::Contact&);
        void retire(Services&);
    };
}
