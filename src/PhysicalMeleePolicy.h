#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace scissors::physical_melee {
    // Physical contact owns every player melee hit it can produce: weapons,
    // gun bashes and unarmed strikes. Projectiles and NPC attacks stay native.
    inline bool suppressesNative(bool enabled,bool player,bool physicallyOwned,bool projectile) {
        return enabled&&player&&physicallyOwned&&!projectile;
    }
    template<class Node> bool withinEquipmentTree(const Node* hit,const Node* equipmentRoot) {
        if(!equipmentRoot)return false;
        for(unsigned depth=0;hit&&depth<64;++depth,hit=hit->parent)if(hit==equipmentRoot)return true;
        return false;
    }
    // Motion qualifies a stroke; it never substitutes for a current manifold.
    // The motion that counts is the closing speed: the striker's tracked
    // velocity into the struck surface along the contact normal (-v.n, n from
    // the target toward the striker), at the moment contact begins.
    //
    // As Blade & Sorcery (Damager.TryHit on collision enter, minimum velocity
    // per material) and PLANCK (per-type hit speed thresholds, a hand-speed
    // floor, a per-target cooldown until contact stops), a stroke is judged
    // only in the first kImpactWindowMs of a contact with an actor; touching,
    // resting or pushing afterwards never strikes. A new judgement needs
    // kSeparationMs without contact (PLANCK hitCooldownTimeStoppedColliding).
    //
    // Floors from the user's melee captures (29 Oct 2026), closing speed in
    // the impact window: knife strikes 1.27-9.6 m/s, pistol bashes 2.7-6.5,
    // touches and grazes 0.15-0.9. A gun only bashes when driven hard; a hand
    // must close as fast as a bash (pushes, reaches and touches are not
    // punches): the engine's own VR fist swing (no weapon) takes the gun bash
    // threshold, fGunBashLinearVelocityThreshold:VRInput 200 (140EFE880), and
    // a reach into a standing NPC at 2.1 m/s struck as a punch at 1.5.
    enum class Kind : std::uint8_t { Melee, Bash, Hand };
    inline constexpr float kMinimumMeleeClosingSpeedMeters=1.2f;
    inline constexpr float kMinimumBashClosingSpeedMeters=2.5f;
    inline constexpr float kMinimumHandClosingSpeedMeters=2.5f;
    inline constexpr float minimumClosingSpeed(Kind kind) {
        return kind==Kind::Bash?kMinimumBashClosingSpeedMeters:kind==Kind::Hand?kMinimumHandClosingSpeedMeters:kMinimumMeleeClosingSpeedMeters;
    }
    // PLANCK hitRequiredHandSpeedRoomspace over numControllerVelocitySmoothingFrames:
    // the striker's own mean speed, locomotion removed, so turning or walking
    // a held weapon into someone is not a swing.
    inline constexpr float kMinimumStrikerSpeedMeters=1.0f;
    inline constexpr std::size_t kStrikerSpeedFrames=5;
    inline constexpr std::uint64_t kMaximumContactAgeMs=100;
    inline constexpr std::uint64_t kImpactWindowMs=50;
    inline constexpr std::uint64_t kSeparationMs=200;
    struct Admission {
        bool contact{},strikingSurface{},identityCurrent{},worldCurrent{};
        float closingSpeedMeters{};
        std::uint64_t ageMs{};
        Kind kind{Kind::Melee};
        float strikerSpeedMeters{};
    };
    inline bool accepts(const Admission& a) {
        return a.contact&&a.strikingSurface&&a.identityCurrent&&a.worldCurrent&&
            a.ageMs<=kMaximumContactAgeMs&&std::isfinite(a.closingSpeedMeters)&&
            a.closingSpeedMeters>=minimumClosingSpeed(a.kind)&&
            std::isfinite(a.strikerSpeedMeters)&&a.strikerSpeedMeters>=kMinimumStrikerSpeedMeters;
    }
    // The native damage multiplier of a stroke, applied where the engine
    // applies an attack's own damage multiplier (HitData health and physical
    // damage before resistances, perks and criticals). Full native damage at
    // the closing speed of a firm deliberate swing; a tap at the admission
    // floor does about a third, a hard swing up to half again.
    inline constexpr float kFullDamageClosingSpeedMeters=2.5f;
    inline constexpr float kMaximumDamageScale=1.5f;
    inline float damageScale(float closingSpeedMeters) {
        if(!std::isfinite(closingSpeedMeters)||closingSpeedMeters<=0)return 0;
        const float scale=closingSpeedMeters/kFullDamageClosingSpeedMeters;
        return scale<kMaximumDamageScale?scale:kMaximumDamageScale;
    }
    // A draw cut (a blade's edge laid on the skin and drawn along it, at any
    // speed): the edge faces him (|edge axis . contact normal| at least
    // kEdgeFacing) while the blade slides along his surface at least
    // kMinimumDrawSpeedMeters, for kDrawLengthGame of slide (about 4 cm) in
    // one contact, gaps under kDrawGapMs; each contact step counts at most
    // kDrawStepMs. It strikes once, for half to full damage by slide speed.
    inline constexpr float kEdgeFacing=0.6f;
    inline constexpr float kMinimumDrawSpeedMeters=0.15f;
    inline constexpr float kDrawLengthGame=3.0f;
    inline constexpr std::uint64_t kDrawGapMs=120,kDrawStepMs=50;
    inline float drawDamageScale(float slideSpeedMeters) {
        const float scale=0.5f+(std::isfinite(slideSpeedMeters)?slideSpeedMeters:0.0f);
        return scale<0.5f?0.5f:scale>1.0f?1.0f:scale;
    }
    // One judgement per contact with an actor (any limb), by contact time:
    // a qualified contact within kImpactWindowMs of the contact's start
    // strikes once; the contact ends after kSeparationMs without one.
    class ContactEpisodes {
        struct Slot {std::uint32_t actor{};std::uint64_t first{},last{};bool hit{};};
        std::array<Slot,16> _slots{};
        Slot* find(std::uint32_t actor,std::uint64_t timeMs) {
            Slot* slot=nullptr;
            for(auto& value:_slots) {
                if(value.actor&&timeMs>=value.last&&timeMs-value.last>kSeparationMs)value={};
                if(value.actor==actor)slot=&value;
            }
            if(!slot)for(auto& value:_slots)if(!value.actor){slot=&value;value={actor,timeMs,timeMs,false};break;}
            if(slot&&timeMs>slot->last)slot->last=timeMs;
            return slot;
        }
    public:
        void clear(){_slots={};}
        bool visit(std::uint32_t actor,std::uint64_t timeMs,bool qualified) {
            if(!actor||!timeMs)return false;
            Slot* slot=find(actor,timeMs);
            if(!slot||!qualified||slot->hit||timeMs<slot->first||timeMs-slot->first>kImpactWindowMs)return false;
            slot->hit=true;return true;
        }
        // A judgement later in the contact (a blade's draw cut, or a blade
        // that entered him without a stroke): once per contact, and never
        // after its stroke already struck.
        bool claim(std::uint32_t actor,std::uint64_t timeMs) {
            if(!actor||!timeMs)return false;
            Slot* slot=find(actor,timeMs);
            if(!slot||slot->hit)return false;
            slot->hit=true;return true;
        }
    };
}
