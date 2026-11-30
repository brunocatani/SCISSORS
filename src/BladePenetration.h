#pragma once
#include "BladePolicy.h"
#include "NativeMeleeBridge.h"
#include "Services.h"
#include <atomic>

namespace scissors {
    // Blade penetration for one weapon slot (0 right equip, 1 left equip), as
    // Blade & Sorcery's pierce damagers, measured against the actor's posed
    // skin rather than his collision shapes: a tip that strikes or is pushed
    // hard into an NPC body (SCISSORS' NPC shapes, layer 33, or ragdoll limbs,
    // layer 8 or 32) slides along its own axis through the gap between shape
    // and skin, enters at the skin, then moves inside against axial friction
    // that grows with speed, deals deep damage once past the part's deep
    // depth and skewer damage once the tip leaves the skin on the far side.
    // Inside, the blade is held on his line: the hand pushes a stabbed
    // dynamic limb with a limited force, and a hand pulled too far off the
    // blade's line tears it out instead of following.
    class BladePenetration {
    public:
        // A pierce damage event: the struck body, the point on his skin, the
        // blade axis into it, the tip velocity (game units per second), the
        // native hit scale, the tip's depth past the skin (game units) and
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
            // The tip's impact velocity (its point velocity minus the body's),
            // game units per second, world; or the faster approach before it.
            RE::NiPoint3 impact{};
            // That impact's speed into the body along the contact normal.
            float closing{};
            bool valid{};
        };
        // The fastest speculative approach of this blade to one body
        // (ROCK's contact separation over the slop): the solver slows the
        // blade before the shapes meet, so a touch inherits it.
        struct Approach {std::uint32_t body{ni::kInvalidBody};std::uint64_t milliseconds{};float closing{};RE::NiPoint3 impact{};};
        // Nonblocking producer/consumer channel; ROCK drains callbacks before
        // clear or structural edits.
        struct Channel {
            std::atomic_flag busy=ATOMIC_FLAG_INIT;
            Contact value{};
            Approach approach{};
            void clear(){value={};approach={};}
        } _contacts;
        std::uint32_t _slot{};
        std::uint64_t _generation{},_frameIndex{};
        std::uint32_t _form{};
        std::uint32_t _source{ni::kInvalidBody},_weapon{ni::kInvalidBody};
        // The tip and the blade's direction toward it in the source's space
        // (+Y for a profiled source, the measured axis otherwise).
        RE::NiPoint3 _sourceTip{},_sourceAxis{0.0f,1.0f,0.0f},_center{};
        blade::Blade _blade{};
        std::uintptr_t _world{};
        float _scale{1},_depth{},_reached{},_friction{};
        Contact _contact{};
        havok::OwnedBody _anchor;
        havok::physics::OwnedConstraint _slider;
        // Where the blade stands with the body it met; it only moves forward
        // until release. Free and Caught have no slider, the rest have one
        // (_slider). Skin, Deep and Skewered have each dealt their strike.
        enum class Stage : std::uint8_t {
            Free,     // contacts are judged
            Caught,   // a slow tip held where it met him while the push builds (_catch)
            Gap,      // sliding between the collision shape and the skin
            Skin,     // the tip is past the skin
            Deep,     // past the body part's deep depth
            Skewered  // the tip has left the skin on the far side
        };
        Stage _stage{Stage::Free};
        bool engaged() const {return _slider.valid();}
        // The hand's tip last frame, for its own speed behind a stopped blade.
        RE::NiPoint3 _handTip{};
        std::uint64_t _handTipFrame{};
        // What one stab did, for its release report: the blade's line, the
        // wound and the hand's tip as it went in (world), the deepest the
        // tip stood and the hand asked for past the skin, and what else of
        // him the blade still met while in the one body it is excluded from
        // (_inside, read by contact on the physics threads).
        RE::NiPoint3 _entryAxis{},_entryWound{},_entryHandTip{};
        float _peak{},_asked{};
        // The NPC the Events interface was told this blade is in; 0 for none.
        std::uint32_t _toldActor{};
        // Where the blade pins a living NPC it is in: his root and heading as
        // the tip broke his skin, the blade's level direction then (zero for
        // a blade nearer upright than level) and how far along it the guard
        // has pushed him since. Set on the first hold of a stab.
        struct Pin {bool valid{};RE::NiPoint3 root{},axis{};float heading{},pushed{};} _pin;
        // The hand's blade against the blade in him as it went in, radians; negative until read.
        float _entryTurn{-1.0f};
        std::uint64_t _enteredAt{};
        std::atomic<std::uint32_t> _inside{ni::kInvalidBody},_others{0},_otherBody{ni::kInvalidBody};
        void opened(const RE::NiPoint3& axis,const RE::NiPoint3& wound,const RE::NiPoint3& handTip);
        // ROCK holds this slot's weapon contact exclusion for the target.
        bool _pair{};
        // Takes that exclusion, and with it every actor layer: his other
        // limbs and SCISSORS' own shapes on him stopped a blade that was free
        // of the one body it entered, at the skin or a few units in, and
        // shoved him off it. The blade passes any other NPC meanwhile too.
        bool exclude(Services&);
        // The skin along the blade's line at entry: where it lies past the
        // tip's first contact (game units, positive when the shape stood off
        // the skin), the entry point in the body's frame, and how far past
        // the entry the line leaves the skin again (the far side; NaN when it
        // does not within the blade's reach).
        float _skinGap{},_exitDepth{};
        RE::NiPoint3 _skinLocal{};
        float _entrySpeed{};
        blade::Part _part{};
        blade::Resistance _resistance{};
        RE::NiTransform _entry{},_lastTarget{};
        // How long the hand has been off the blade's line past the tear-out
        // distance or turn, in seconds.
        float _offLine{};
        // The hand's push on a stabbed dynamic limb for the next physics
        // steps: force (Havok newtons) and where it acts in the body's frame.
        RE::NiPoint3 _push{};
        bool _pushing{};
        // A slow tip-first touch held where it met him while the hand's push
        // builds (BladePolicy kCatchMs): the contact, the weapon in the
        // struck body's frame at that moment and when. Meaningful in Stage::Caught.
        struct Catch {Contact contact{};RE::NiTransform weaponInTarget{};std::uint64_t start{};} _catch;
        void dropCatch() {_catch={};if(_stage==Stage::Caught)_stage=Stage::Free;}
        // The slider's zero, measured from the first contact along the blade:
        // 0 for an entry, the depth already reached for a resumed blade.
        float _sliderShift{};
        RE::NiTransform _lastPhysical{};
        // A blade let go while in him (ROCK keeps it lodged: WeaponCommand
        // lodged): where it was, so taking it again resumes inside him rather
        // than striking or colliding. Kept kResumeMs.
        struct Lodge {
            bool valid{};
            std::uint32_t form{};
            std::uint64_t milliseconds{};
            Contact contact{};
            RE::NiTransform entry{},weaponInTarget{};
            float reached{},skinGap{},exitDepth{},entrySpeed{};
            RE::NiPoint3 skinLocal{};
            blade::Part part{};
            Stage stage{Stage::Skin}; // Skin or further: a blade is lodged only past the skin
        } _lodge;
        static constexpr std::uint64_t kResumeMs=600000,kResumeWindowMs=500;
        // This frame's command carried the lodge mark; when the weapon then
        // retires, ROCK has lodged it.
        bool _lodgeMarked{};
        std::uint64_t _equippedAt{};
        // anchorPose: where the guide starts, the struck body's pose.
        bool attach(Services&,const havok::BodySample& weapon,const havok::BodySample& target,const havok::physics::Transform& anchorPose,
            const RE::NiPoint3& pivot,const RE::NiPoint3& axis,float minimumGame,float maximumGame);
        bool resume(Services&,const ni::WeaponFrame&,const RE::NiTransform& physical,const havok::BodySample& weapon,float depth);
        bool _skinUnavailableLogged{};
        std::uint64_t _lastRefusalLog{};std::uint32_t _lastRefusalBody{};
        // The failed skin search last logged: once per body, then once a second.
        std::uint64_t _lastSkinLog{};std::uint32_t _lastSkinLogBody{};
        // Why the physics step gave up the slider (0 = it did not), for the release log.
        enum class StepFailure : std::uint8_t { None, World, TargetRead, TargetIdentity, Timing, Teleport, Rotation, Anchor };
        std::atomic<StepFailure> _physicsFailed{StepFailure::None};
        bool resolve(Services&,const ni::WeaponFrame&,blade::Blade&);
        // The contact's body, read live, still the one the blade met (target), or
        // an already read sample of it (matches).
        bool target(Services&,havok::BodySample&);
        bool matches(const havok::BodySample&) const;
        bool push(Services&,const havok::BodySample&,float seconds);
        // Events: the tip is past this actor's skin (a new stab, or a lodged blade taken again).
        void told(Services&,const havok::BodySample& target,const RE::NiPoint3& wound,bool resumed);
        // lodged: the hand let go and the blade stays in him as a loose weapon.
        void release(Services&,const char*,bool lodged=false);
    public:
        explicit BladePenetration(std::uint32_t slot):_slot(slot){}
        // The blade is in a body: past its collision shape on the slider.
        [[nodiscard]] bool inserted() const {return _stage>=Stage::Gap;}
        // Reports at most one damage event per frame: entry, deep, then skewer.
        void update(Services&,const ni::WeaponFrame&,ni::WeaponCommand&,Insertion&);
        bool step(Services&,const ni::Frame&);
        void contact(Services&,const ni::Contact&);
        void retire(Services&);
    };
}
