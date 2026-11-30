#pragma once
#include "Services.h"
#include "NpcCollision.h"
#include "BladePolicy.h"
#include "NativeMeleeBridge.h"
#include "PhysicalMeleePolicy.h"
#include "Telemetry.h"
#include <atomic>

namespace scissors {
    // Contact-only melee for one striker: a ROCK weapon slot (0 primary,
    // 1 second weapon) or a hand (0 right, 1 left) that holds no weapon grip.
    // Damage needs the striker's own manifold with an NPC plus tracked motion;
    // proximity never strikes.
    class PhysicalMelee {
    public:
        enum class Striker { Weapon, Hand };
    private:
        enum class Surface { None, Blade, Body, Bash };
        struct Contact {
            ni::BodyIdentity body{};
            std::uintptr_t world{};
            std::uint64_t generation{},frame{},time{};
            // velocity: the impact velocity, game units per second (the striker's
            // point velocity minus the struck body's, or its faster approach).
            RE::NiPoint3 point{},normal{},velocity{};
            float speed{},closing{}; // m/s; closing is NaN without a contact normal.
            float lead{}; // How far the controller carries the striking point past it into him, game units.
            RE::NiPoint3 axis{}; // World, along a profiled blade toward its tip; zero for other strikers.
            telemetry::Surface surface{};
            std::uint32_t layer{};
            blade::Stroke stroke{};
            bool rejected{}; // Recorded only for telemetry; never strikes.
            telemetry::Outcome reason{};
            // m/s: the controller's own speed of the striking point over the
            // tracked window when the contact arrived, and its part into him
            // (NaN without a contact normal or a full window).
            float tracked{},trackedClosing{std::numeric_limits<float>::quiet_NaN()};
            RE::NiPoint3 edge{}; // World, across a profiled blade's edges; zero for other strikers.
            // A profiled blade's travel cosine along its tip axis and the
            // contact's distance down the blade from the tip (game units);
            // NaN for other strikers. Logged with the strike.
            float along{std::numeric_limits<float>::quiet_NaN()},tipGap{std::numeric_limits<float>::quiet_NaN()};
            // Where it landed in the blade source frame, inside the blade test's
            // box or not (NaN for other strikers); for the blade overlay.
            RE::NiPoint3 bladeLocal{std::numeric_limits<float>::quiet_NaN(),0.0f,0.0f};
            // Weapon strikers: the contact in weapon space (NaN otherwise), for the blood it leaves on the weapon.
            RE::NiPoint3 weaponPoint{std::numeric_limits<float>::quiet_NaN(),0.0f,0.0f};
        };
        struct Pending {
            RE::ActorHandle actor{};
            std::uintptr_t root{},node{},collision{};
            std::uint64_t time{},generation{};
            std::uint32_t weapon{};
            RE::NiPoint3 localPoint{},localNormal{},velocity{};
            float speed{},closing{};
            std::uint32_t body{},layer{};
            telemetry::Surface surface{};
            blade::Stroke stroke{};
            float damageScale{};
            native_melee::Phase phase{}; // Deep or Skewer: a blade driven home rather than a stroke's contact.
            float depth{};
            RE::NiPoint3 localEdge{},localAxis{}; // In the struck node's frame, as localNormal.
            std::uint32_t swing{}; // The swing it belongs to; 0 for insertions.
            float along{std::numeric_limits<float>::quiet_NaN()},tipGap{std::numeric_limits<float>::quiet_NaN()}; // As Contact's.
            RE::NiPoint3 weaponPoint{std::numeric_limits<float>::quiet_NaN(),0.0f,0.0f}; // As Contact's.
            float tracked{},trackedClosing{}; // As Contact's, logged with the strike; zero for insertions.
        };
        // One swing across one actor, for Blood to lay a single cut from where
        // it met him to where it left: opened by a strike, extended by every
        // later contact with him (sliding, or striking again within the gap),
        // closed kSwingGapMs after the last contact or kSwingMaxMs after the
        // strike. Points and the latest contact normal (outward) are kept in
        // his root's frame, so his own motion does not stretch the path.
        struct Swing {
            RE::ActorHandle actor{};
            std::uint32_t form{},id{},contacts{};
            RE::NiPoint3 start{},end{},normal{};
            std::uint64_t opened{},last{};
            bool open{};
            bool drawn{}; // A draw cut's: its end follows the edge's slide, not the contact point.
            bool entered{}; // The blade went in where it touched him, without an entry strike (blood::SwingPath).
        };
        // A blade's edge laid on one actor and drawn along him (PhysicalMeleePolicy
        // draw cut): where it first lay and how far and which way it has slid
        // since, in his root's frame, and its latest slide speed (m/s).
        struct Draw {
            std::uint32_t form{};
            std::uint64_t last{};
            float slid{},speed{};
            RE::NiPoint3 start{},travel{};
        };
        struct HitMarker {
            Pending contact{}; // Actor handle and identities only; no retained scene pointers.
            std::uint64_t submittedAt{};
            std::uint32_t worldGeneration{},skeletonGeneration{},providerGeneration{};
        };
        Striker _striker{};
        std::uint32_t _index{};
        std::atomic_flag _queueBusy=ATOMIC_FLAG_INIT;
        std::array<Contact,64> _contacts{};
        std::size_t _contactCount{};
        std::array<Pending,16> _pending{};
        std::size_t _pendingCount{};
        std::array<HitMarker,16> _hitMarkers{};
        // Blade overlay (master visualization, blade strikers): recent contacts
        // in the blade source frame and whether the blade test counted them,
        // the tip's speed along the blade (game units/s) and the latest Havok
        // substep (s). Written in update, drawn in dispatch, as _pending.
        struct Touch {RE::NiPoint3 local{};std::uint64_t time{};bool counted{};};
        std::array<Touch,32> _touches{};std::size_t _nextTouch{};
        float _tipAlong{},_substep{};
        // The contact callback (physics thread) also records off-blade contacts while set.
        std::atomic<bool> _showBlade{};
        std::size_t _nextHitMarker{};
        physical_melee::ContactEpisodes _episodes;
        Swing _swing{};
        Draw _draw{};
        bool _armed{},_previousValid{};
        std::uintptr_t _world{};
        std::uint64_t _generation{}; // Weapon generation; 0 for hands.
        Surface _surface{};
        std::uint32_t _weapon{},_source{ni::kInvalidBody},_form{};
        // _sourceInWeapon: the blade frame (+Y tip, X edge, Z flat) in weapon
        // space, the source's own transform with _bladeInSource composed on
        // (identity for a profiled source, the measured axes otherwise).
        RE::NiTransform _sourceInWeapon{},_bladeInSource{},_previousRequest{},_request{};
        blade::Family _family{};
        bool _pointed{true}; // the blade's end is a point (every profiled blade; a measured one by its taper)
        bool _severs{true};  // long enough to take a limb (a profiled blade by its family's slice rule; a measured one by its reach)
        float _weight{};     // the weapon's weight with its mods; a club of kCrushingWeight bursts a head (physical_melee::crushes)
        RE::NiPoint3 _minimum{},_maximum{},_center{},_hmd{},_hmdDelta{};
        float _scale{1},_delta{},_gamePerMeter{};
        // The tracked window (physical_melee intent): the requested pose as
        // each of the last kStrikerSpeedFrames frames began, with the HMD's
        // travel and the time of that frame. _windowRequest is the oldest of
        // them, _windowHmd and _windowSeconds the sums; no window (zero
        // seconds) until every slot is filled. Written in update, read by the
        // contact callbacks, as _request.
        struct Tracked {RE::NiTransform request{};RE::NiPoint3 hmdDelta{};float seconds{};};
        std::array<Tracked,physical_melee::kStrikerSpeedFrames> _history{};
        std::size_t _historyCount{},_historyNext{};
        RE::NiTransform _windowRequest{};
        RE::NiPoint3 _windowHmd{};
        float _windowSeconds{};
        std::atomic<std::uint64_t> _dropped{},_stationary{},_outside{},_weaponClashes{};        // The latest weapon clash, for the per-second report (game thread).
        std::array<char,32> _clashBone{};std::uint32_t _clashLayer{},_clashActor{};
        std::uint64_t _lastReport{};
        [[nodiscard]] const char* label() const {return _striker==Striker::Weapon?"slot":"hand";}
        Surface resolveSurface(Services&,const ni::WeaponFrame&);
        void track(bool valid,const RE::NiTransform& requested,const RE::NiPoint3& hmd,float delta,float gamePerMeter,float recoveryDistance);
        // A touching contact, or (separation over the slop) an approach only.
        // striker: the physical striking body's sample; impact velocity is
        // its point velocity minus the target's.
        void record(const havok::BodySample& target,const havok::BodySample& striker,std::uintptr_t world,std::uint64_t frame,
            const RE::NiPoint3& point,RE::NiPoint3 normal,const RE::NiPoint3& pointInRequest,std::uint32_t layer,telemetry::Surface surface,
            bool separationValid,float separation,bool rejected=false,telemetry::Outcome reason={},const RE::NiTransform* bladeWorld=nullptr,
            const RE::NiPoint3* bladePoint=nullptr,float substepSeconds=0.0f);
        physical_melee::Approaches<RE::NiPoint3> _approaches;
        void emit(std::uint64_t frameIndex,const Contact&,telemetry::Outcome,std::uint32_t actor,const char* bone) const;
        void drain(Services&,std::uint64_t frameIndex,const NpcCollision&,bool inserted=false);
        void closeSwing(bool publish);
        void drawHits(Services&,const rock::api::core::Snapshot&,std::uint64_t currentTime);
        void drawBlade(Services&,std::uint64_t currentTime);
    public:
        PhysicalMelee(Striker striker,std::uint32_t index):_striker(striker),_index(index){}
        // Weapon strikers: ROCK's weapon callbacks for this slot. inserted:
        // this slot's blade is in a body (BladePenetration::inserted), held by
        // his flesh, so its contacts strike nothing and carry no swing on.
        void contact(Services&,const ni::Contact&);
        void update(Services&,const ni::WeaponFrame&,const NpcCollision&,bool inserted);
        // A blade this slot drove into an NPC body (BladePenetration::Insertion),
        // struck as a pierce after this slot's update in the same weapon callback.
        void insert(Services&,const ni::BodyIdentity& target,const RE::NiPoint3& point,const RE::NiPoint3& axis,const RE::NiPoint3& velocity,float damageScale,
            native_melee::Phase phase,float depth);
        // Hand strikers: hand contacts and the NativeInteraction update.
        void contact(Services&,const ni::HandContact&);
        void update(Services&,const ni::Frame&,const NpcCollision&);
        void retire(); // Only inside ROCK's drained lifecycle callbacks.
        void dispatch(Services&,const rock::api::core::Snapshot&); // Core game callback, outside the native mutation gate.
    };
}
