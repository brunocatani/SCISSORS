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
    // Floors on flesh (B&S DamageModifier rows for Flesh, tiered weapons):
    // a pierce 1 m/s (PierceFine), a slash 3 m/s (SlashWeak, Slash, SlashAxe);
    // a blunt melee weapon 2 m/s (B&S blunt rows run 1-6 by weight); a gun
    // only bashes when driven hard and a hand must close as fast as a bash:
    // the engine's own VR fist swing takes the gun bash threshold,
    // fGunBashLinearVelocityThreshold:VRInput 200 (140EFE880).
    // The closing part must carry at least kClosingShare of the floor, so a
    // fast graze along him is not a blow.
    enum class Kind : std::uint8_t { Pierce, Slash, Blunt, Bash, Hand };
    inline constexpr float minimumImpactSpeed(Kind kind) {
        switch(kind) {
        case Kind::Pierce:return 1.0f;
        case Kind::Slash:return 3.0f;
        case Kind::Blunt:return 2.0f;
        default:return 2.5f;
        }
    }
    inline constexpr float kClosingShare=0.5f;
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
        float impactSpeedMeters{},closingSpeedMeters{};
        std::uint64_t ageMs{};
        Kind kind{Kind::Blunt};
        float strikerSpeedMeters{};
    };
    inline bool accepts(const Admission& a) {
        const float floor=minimumImpactSpeed(a.kind);
        return a.contact&&a.strikingSurface&&a.identityCurrent&&a.worldCurrent&&
            a.ageMs<=kMaximumContactAgeMs&&std::isfinite(a.impactSpeedMeters)&&std::isfinite(a.closingSpeedMeters)&&
            a.impactSpeedMeters>=floor&&a.closingSpeedMeters>=floor*kClosingShare&&
            std::isfinite(a.strikerSpeedMeters)&&a.strikerSpeedMeters>=kMinimumStrikerSpeedMeters;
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
    // A draw cut (a blade's edge laid on the skin and drawn along it): the
    // edge faces him (|edge axis . contact normal| at least kEdgeFacing) and
    // touches, the blade slides along his surface at least
    // kMinimumDrawSpeedMeters, and the hand presses it in, as B&S's slash
    // pressure (TryHitByPressure) needs more force the slower the edge moves:
    // the controller at least drawPressure(speed) past the edge into him,
    // over kDrawLengthGame of slide (about 6 cm) in one contact, gaps under
    // kDrawGapMs; each contact step counts at most kDrawStepMs. It strikes
    // once, for half to full damage by slide speed.
    inline constexpr float kEdgeFacing=0.6f;
    inline constexpr float kMinimumDrawSpeedMeters=0.3f;
    inline constexpr float kDrawLengthGame=4.0f;
    inline constexpr std::uint64_t kDrawGapMs=120,kDrawStepMs=50;
    inline float drawPressure(float slideSpeedMeters) {
        const float t=std::isfinite(slideSpeedMeters)?(slideSpeedMeters-0.3f)/0.7f:0.0f;
        const float c=t<0.0f?0.0f:t>1.0f?1.0f:t;
        return 4.0f+(1.5f-4.0f)*c;
    }
    inline float drawDamageScale(float slideSpeedMeters) {
        const float scale=0.5f+(std::isfinite(slideSpeedMeters)?slideSpeedMeters:0.0f)*0.5f;
        return scale<0.5f?0.5f:scale>1.0f?1.0f:scale;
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
