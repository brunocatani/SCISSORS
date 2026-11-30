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
    // The motion that counts is Blade & Sorcery's impact velocity
    // (CollisionHandler.CalculateImpactVelocity): the physical striker's
    // velocity at the contact point minus the struck body's velocity there,
    // as the bodies moved into the contact. Its part into the struck surface
    // along the contact normal (-v.n, n from the target toward the striker)
    // is the closing speed. The tracked controller only gates intent below.
    //
    // As B&S (Damager.TryHit on collision enter, minimum velocity per
    // material) and PLANCK (a hand-speed floor, a per-target cooldown until
    // contact stops), a stroke is judged only in the first kImpactWindowMs of
    // a contact with an actor; touching, resting or pushing afterwards never
    // strikes. A new judgement needs kSeparationMs without touching him.
    //
    // A contact is a touch only when the shapes meet: Havok publishes
    // manifolds ahead of fast motion, before they do (ROCK's separationGame).
    // Such a speculative contact never strikes or opens a contact; it is the
    // approach, whose impact velocity a touch within kApproachMs takes when
    // faster, because the solver has already slowed the striker by the time
    // the shapes meet.
    inline constexpr float kTouchSlopGame=0.5f;
    inline constexpr std::uint64_t kApproachMs=80;
    //
    // Floors on flesh, in impact speed. A stroke is a swing, never a touch:
    // a hand moving a weapon about does 1 to 2 m/s, and the deliberate
    // strokes logged in play landed at 3.7 to 10.5 m/s for slashes and 5.7
    // to 22 for pistol bashes. A tip needs least (2 m/s), an edge a swing
    // (4), a club's face or a blade's flat 3, and a gun or a bare hand,
    // which are no weapons, 3.5. Blade & Sorcery's own floors (pierce 1,
    // slash 3) let a blade carried into someone at arm's pace cut him.
    // The closing part must carry at least kClosingShare of the floor, so a
    // fast graze along him is not a blow.
    enum class Kind : std::uint8_t { Pierce, Slash, Blunt, Bash, Hand };
    inline constexpr float minimumImpactSpeed(Kind kind) {
        switch(kind) {
        case Kind::Pierce:return 2.0f;
        case Kind::Slash:return 4.0f;
        case Kind::Blunt:return 3.0f;
        default:return 3.5f;
        }
    }
    inline constexpr float kClosingShare=0.7f;
    // Intent: the controller's own travel of the striking point over the last
    // kStrikerSpeedFrames frames, locomotion removed, must reach the stroke's
    // floor and close on him by the same share. The physical impact alone is
    // not a swing: an NPC who walks, turns or swings a limb into a held
    // weapon, or a ragdoll limb springing back against it, meets it at speed
    // while the hand does nothing. The point is the one that struck, never
    // the grip: a turn of the wrist moves a blade's end and hardly the hand.
    inline constexpr std::size_t kStrikerSpeedFrames=5;
    inline constexpr std::uint64_t kMaximumContactAgeMs=100;
    inline constexpr std::uint64_t kImpactWindowMs=50;
    inline constexpr std::uint64_t kSeparationMs=200;
    struct Admission {
        bool contact{},strikingSurface{},identityCurrent{},worldCurrent{};
        float impactSpeedMeters{},closingSpeedMeters{};
        std::uint64_t ageMs{};
        Kind kind{Kind::Blunt};
        // The controller's own speed of the striking point, and its part into him.
        float trackedSpeedMeters{},trackedClosingMeters{};
    };
    inline bool accepts(const Admission& a) {
        const float floor=minimumImpactSpeed(a.kind);
        return a.contact&&a.strikingSurface&&a.identityCurrent&&a.worldCurrent&&
            a.ageMs<=kMaximumContactAgeMs&&std::isfinite(a.impactSpeedMeters)&&std::isfinite(a.closingSpeedMeters)&&
            a.impactSpeedMeters>=floor&&a.closingSpeedMeters>=floor*kClosingShare&&
            std::isfinite(a.trackedSpeedMeters)&&std::isfinite(a.trackedClosingMeters)&&
            a.trackedSpeedMeters>=floor&&a.trackedClosingMeters>=floor*kClosingShare;
    }
    // The native damage multiplier of a stroke, applied where the engine
    // applies an attack's own damage multiplier (HitData health and physical
    // damage before resistances, perks and criticals). Half at the stroke's
    // floor, full at twice it, up to half again for very hard strokes, as
    // B&S's velocity damage curves rise with impact speed.
    inline constexpr float kMaximumDamageScale=1.5f;
    inline float damageScale(Kind kind,float impactSpeedMeters) {
        if(!std::isfinite(impactSpeedMeters)||impactSpeedMeters<=0)return 0;
        const float scale=impactSpeedMeters/(2.0f*minimumImpactSpeed(kind));
        return scale<kMaximumDamageScale?scale:kMaximumDamageScale;
    }
    // A crushing blow: a club heavy enough to burst a skull, swung hard onto a
    // head, takes it as a long blade's slash does. Heavy is the weapon's own
    // weight (its record's, with its mods), because the game's data tells a
    // sledgehammer from a baseball bat by nothing else that a mod's weapon
    // also carries: the Super Sledge and the sledgehammer share their impact
    // set and every keyword but their mod slots'. Fallout4.esm: Super Sledge
    // 20, sledgehammer 12, baseball bat 3; only the first crushes.
    inline constexpr float kCrushingWeight=16.0f;
    inline constexpr float kCrushingSpeedMeters=9.0f;
    inline bool crushes(float weaponWeight,float closingSpeedMeters) {
        return std::isfinite(weaponWeight)&&std::isfinite(closingSpeedMeters)&&weaponWeight>=kCrushingWeight&&closingSpeedMeters>=kCrushingSpeedMeters;
    }
    // A draw cut (a blade's edge laid on the skin and drawn along it): the
    // edge faces him (|edge axis . contact normal| at least kEdgeFacing) and
    // touches, the blade slides along his surface at least
    // kMinimumDrawSpeedMeters with the controller itself moving it that fast,
    // and the hand presses it in, as B&S's slash pressure (TryHitByPressure)
    // needs more force the slower the edge moves: the controller at least
    // drawPressure(speed) past the edge into him, over kDrawLengthGame of
    // slide (about 11 cm) in one contact, gaps under kDrawGapMs; each contact
    // step counts at most kDrawStepMs. It strikes once, for what a stroke of
    // its slide speed deals, a quarter of the weapon's damage at least and
    // three quarters at most: a slow draw never out-damages a swing.
    inline constexpr float kEdgeFacing=0.6f;
    inline constexpr float kMinimumDrawSpeedMeters=0.75f;
    inline constexpr float kDrawLengthGame=8.0f;
    inline constexpr std::uint64_t kDrawGapMs=120,kDrawStepMs=50;
    inline float drawPressure(float slideSpeedMeters) {
        const float t=std::isfinite(slideSpeedMeters)?slideSpeedMeters-kMinimumDrawSpeedMeters:0.0f;
        const float c=t<0.0f?0.0f:t>1.0f?1.0f:t;
        return 5.0f+(2.5f-5.0f)*c;
    }
    inline float drawDamageScale(float slideSpeedMeters) {
        const float scale=damageScale(Kind::Slash,slideSpeedMeters);
        return scale<0.25f?0.25f:scale>0.75f?0.75f:scale;
    }
    // The fastest approach of a striker toward each body it has just come
    // near: speculative contacts (not yet touching), by body, kept
    // kApproachMs. Physics threads only, under the striker's queue flag.
    template<class Vector> class Approaches {
        struct Entry {std::uint32_t body{0x7FFFFFFF};std::uint64_t time{};float closing{};Vector impact{};};
        std::array<Entry,8> _entries{};std::size_t _next{};
    public:
        void clear(){_entries={};_next=0;}
        void note(std::uint32_t body,std::uint64_t timeMs,float closing,const Vector& impact) {
            for(auto& entry:_entries)if(entry.body==body) {
                if(timeMs<entry.time||timeMs-entry.time>kApproachMs||closing>entry.closing)entry={body,timeMs,closing,impact};
                else entry.time=timeMs;
                return;
            }
            _entries[_next]={body,timeMs,closing,impact};_next=(_next+1)%_entries.size();
        }
        // The approach to this body within kApproachMs, if it closed faster than `closing`.
        bool faster(std::uint32_t body,std::uint64_t timeMs,float closing,float& outClosing,Vector& outImpact) const {
            for(const auto& entry:_entries)if(entry.body==body&&timeMs>=entry.time&&timeMs-entry.time<=kApproachMs&&entry.closing>closing) {
                outClosing=entry.closing;outImpact=entry.impact;return true;
            }
            return false;
        }
    };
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
