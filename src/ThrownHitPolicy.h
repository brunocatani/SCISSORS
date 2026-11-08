#pragma once
#include <cmath>
#include <cstdint>

// How hard a thrown object hits. Starting values, not tuned yet.
namespace scissors::thrown_policy {
    // What the object hits with. A gun and a loose object hit as dead weight:
    // a gun's damage number is its bullet's.
    enum class Kind : std::uint8_t { Blade, Melee, Weight };
    inline constexpr const char* name(Kind kind) {
        return kind==Kind::Blade?"blade":kind==Kind::Melee?"melee":"weight";
    }
    inline constexpr float kGamePerMeter=69.99f;
    // Below the floor a drop or a toss does nothing; full damage from a firm
    // throw. Melee's own scale tops out at 3.75 m/s, under almost every throw.
    inline constexpr float kMinimumSpeedMeters=2.5f,kFullSpeedMeters=6.0f;
    // Its motion into the actor's capsule, along the record's normal: an object
    // grazing past is no hit, and neither is one the solver pushes out of the
    // capsule after it was let go inside it, however fast that throws it back.
    inline constexpr float kMinimumClosingMeters=1.0f;
    inline float speedScale(float speedGame) {
        const float meters=std::isfinite(speedGame)?speedGame/kGamePerMeter:0.0f;
        if(meters<kMinimumSpeedMeters)return 0.0f;
        return meters>=kFullSpeedMeters?1.0f:meters/kFullSpeedMeters;
    }
    // Share of the weapon's own damage; dead weight goes by mass (Havok kg).
    inline constexpr float kBladeShare=1.0f,kMeleeShare=0.6f;
    inline constexpr float kWeightDamagePerKg=0.5f,kMinimumWeightDamage=1.0f,kMaximumWeightDamage=15.0f;
    inline float baseDamage(Kind kind,float weaponDamage,float mass) {
        if(kind==Kind::Blade)return weaponDamage*kBladeShare;
        if(kind==Kind::Melee)return weaponDamage*kMeleeShare;
        const float weight=(std::isfinite(mass)?mass:0.0f)*kWeightDamagePerKg;
        return weight<kMinimumWeightDamage?kMinimumWeightDamage:weight>kMaximumWeightDamage?kMaximumWeightDamage:weight;
    }
}
