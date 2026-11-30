#pragma once

#include "PhysicsMath.h"

#include <string_view>

namespace scissors::blade
{
    inline constexpr float kHandClearanceMeters = 0.03f;
    inline constexpr float kTipContactRadiusGame = 1.25f;
    inline constexpr float kWithdrawalClearanceGame = 2.0f;

    enum class Family { None, Switchblade, Knife, Machete, ChineseSword, RevolutionarySword, Shishkebab };

    inline Family family(std::uint32_t formId)
    {
        // Fallout4.esm WEAP identities. OneHandSword also includes blunt weapons.
        switch (formId) {
        case 0x000FDC81u: return Family::Switchblade;
        case 0x000913CAu:
        case 0x00062AA3u: return Family::Knife;
        case 0x00033FE0u: return Family::Machete;
        case 0x00147BE4u: return Family::ChineseSword;
        case 0x00143AB5u: return Family::RevolutionarySword;
        case 0x000FA2FBu: return Family::Shishkebab;
        default: return Family::None;
        }
    }

    struct SourceProfile
    {
        Family family;
        std::string_view name;
        RE::NiPoint3 minimum;
        RE::NiPoint3 maximum;
    };

    // nif_mcp measurements of the physical shapes in Fallout4 - Meshes.ba2,
    // Weapons/{Switchblade,Knife,Machete,ChineseOfficerSword,Swords,Shishkebab}.
    // These shapes point along source +Y. Live source transforms retain part
    // offsets and scale (notably the revolutionary sword's 0.799009 scale).
    inline const SourceProfile kSources[] = {
        { Family::Switchblade, "Blade:1", { -0.881348f, -0.479248f, -0.030731f }, { 0.852539f, 11.382813f, 0.113831f } },
        { Family::Switchblade, "SerratedBlade:0", { -0.874512f, -0.367188f, -0.050018f }, { 0.852539f, 11.296875f, 0.135864f } },
        { Family::Knife, "Blade:0", { -1.330078f, -0.484131f, -0.169189f }, { 1.192383f, 14.289063f, 0.281738f } },
        { Family::Knife, "Serration:0", { -1.316406f, -0.490479f, -0.225464f }, { 1.206055f, 14.281250f, 0.225464f } },
        { Family::Knife, "Serration006:0", { -1.316406f, -0.490479f, -0.225464f }, { 1.206055f, 14.281250f, 0.225464f } },
        { Family::Machete, "Blade:1", { -3.617188f, -2.595703f, -0.347900f }, { 2.322266f, 37.125000f, 0.347168f } },
        { Family::Machete, "SerratedBlade:0", { -3.605469f, -2.740234f, -0.348877f }, { 2.351563f, 37.093750f, 0.348389f } },
        { Family::Machete, "SacrificalBlade:0", { -3.751953f, -2.843750f, -0.411621f }, { 4.804688f, 39.531250f, 0.411621f } },
        { Family::ChineseSword, "Blade:0", { -1.362305f, -2.324219f, -0.320557f }, { 1.363281f, 54.593750f, 0.402100f } },
        { Family::ChineseSword, "SerratedBlade:0", { -1.558594f, -2.324219f, -0.320557f }, { 1.559570f, 54.593750f, 0.402344f } },
        { Family::ChineseSword, "SerratedBlade001:2", { -1.452148f, -2.324219f, -0.320557f }, { 1.274414f, 54.593750f, 0.402100f } },
        { Family::ChineseSword, "SerratedBladeShock:0", { -1.558594f, -2.324219f, -0.320557f }, { 1.559570f, 54.593750f, 0.402344f } },
        { Family::RevolutionarySword, "Blade:0", { -1.570313f, -0.590820f, 0.000000f }, { 1.570313f, 58.156250f, 0.928711f } },
        { Family::RevolutionarySword, "SerratedBlade:0", { -1.570313f, -0.590820f, 0.000000f }, { 1.570313f, 58.156250f, 0.928711f } },
        { Family::RevolutionarySword, "Blade003:0", { -5.859375f, -7.214844f, -0.933105f }, { 4.593750f, 52.656250f, 1.674805f } },
        { Family::Shishkebab, "Shishkebab_02:0", { -4.730469f, -12.812500f, -3.660156f }, { 7.269531f, 55.562500f, 3.580078f } },
    };

    inline const SourceProfile* sourceProfile(Family weaponFamily, std::string_view name)
    {
        // A part attached by a weapon mod can carry a numeric suffix in the
        // scene that its NIF does not ("Blade:0-000" for RevBlade.nif's
        // "Blade:0"): the profile is the NIF's shape.
        if (const auto dash = name.rfind('-'); dash != std::string_view::npos && dash + 1 < name.size() &&
            name.find_first_not_of("0123456789", dash + 1) == std::string_view::npos) {
            name = name.substr(0, dash);
        }
        for (const auto& source : kSources) {
            if (source.family == weaponFamily && source.name == name) return &source;
        }
        return nullptr;
    }

    inline bool matchesSourceBounds(const SourceProfile& source, const RE::NiPoint3& minimum,
        const RE::NiPoint3& maximum)
    {
        // First/third person tessellation differs by at most 0.053 gu here.
        const auto close = [](const RE::NiPoint3& a, const RE::NiPoint3& b) {
            return physics_math::isFinitePoint(a) &&
                std::abs(a.x - b.x) <= 0.06f && std::abs(a.y - b.y) <= 0.06f && std::abs(a.z - b.z) <= 0.06f;
        };
        return close(minimum, source.minimum) && close(maximum, source.maximum);
    }

    struct Blade
    {
        RE::NiPoint3 tipLocal{};
        RE::NiPoint3 axisLocal{};
        bool valid{ false };
    };

    inline RE::NiTransform weaponFromBody(const RE::NiTransform& bodyWorld,
        const RE::NiPoint3& centerWeaponLocal, float weaponScale)
    {
        // This input is the BODY array, not the MOTION quaternion adapter used
        // by DynamicWeaponCollision's general sample. BODY axes are already
        // stored in the same row convention as localPointToWorld.
        RE::NiTransform result = bodyWorld;
        result.scale = weaponScale;
        const auto centerOffset = math::localVectorToWorld(result, centerWeaponLocal);
        result.translate.x -= centerOffset.x;
        result.translate.y -= centerOffset.y;
        result.translate.z -= centerOffset.z;
        return result;
    }

    inline float dot(const RE::NiPoint3& a, const RE::NiPoint3& b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    inline RE::NiPoint3 difference(const RE::NiPoint3& a, const RE::NiPoint3& b)
    {
        return { a.x - b.x, a.y - b.y, a.z - b.z };
    }

    inline bool normalized(const RE::NiPoint3& value, RE::NiPoint3& result)
    {
        const float lengthSquared = dot(value, value);
        if (!std::isfinite(lengthSquared) || lengthSquared < 0.000001f) return false;
        const float inverseLength = 1.0f / std::sqrt(lengthSquared);
        result = { value.x * inverseLength, value.y * inverseLength, value.z * inverseLength };
        return true;
    }

    // How a profiled blade met a body, from the striking point's velocity in
    // the blade source frame (+Y toward the tip, X across the edges, Z through
    // the flats), as Blade & Sorcery's damagers test their own axes:
    // - Pierce: travel within kPierceCone of the tip axis, contact on the tip.
    // - Flat: travel within 45 degrees of the flats' normal, the blade
    //   swung broadside on (B&S's slash needs its edge leading within the
    //   same angle). It is a blunt blow with a bar of steel: it bruises,
    //   and never cuts, severs or draws.
    // - Slash: every other blade contact, the edge leading.
    enum class Stroke : std::uint8_t { Unknown, Pierce, Slash, Flat };
    inline constexpr float kPierceCosine = 0.819f; // cos 35 degrees
    inline constexpr float kFlatCosine = 0.707f;   // cos 45 degrees
    inline constexpr float kTipZoneGame = 2.5f;    // the tip's last 3.5 cm

    // A thrust's tip passes the surface during the Havok substep before its
    // contact is reported, so the contact lies further down the blade by the
    // substep's travel along it (a 9 m/s thrust is about 10 units in a 1/60 s
    // substep; the user's thrusts closing faster than about 4.5 m/s all
    // missed the tip zone, 1 Nov 2026): the tip zone grows by that travel.
    inline float tipReach(const RE::NiPoint3& velocityLocal, float substepSeconds)
    {
        const float travel = velocityLocal.y * substepSeconds;
        return kTipZoneGame + (std::isfinite(travel) && travel > 0.0f ? travel : 0.0f);
    }

    inline Stroke stroke(const RE::NiPoint3& velocityLocal, const RE::NiPoint3& pointLocal, float tipY, float substepSeconds)
    {
        const float speed = std::sqrt(dot(velocityLocal, velocityLocal));
        if (!std::isfinite(speed) || speed < 1.0e-3f || !std::isfinite(pointLocal.y)) return Stroke::Unknown;
        const float along = velocityLocal.y / speed;
        if (along >= kPierceCosine && pointLocal.y >= tipY - tipReach(velocityLocal, substepSeconds)) return Stroke::Pierce;
        if (std::abs(velocityLocal.z) / speed >= kFlatCosine) return Stroke::Flat;
        return Stroke::Slash;
    }

    inline bool axisWorld(const Blade& blade, const RE::NiTransform& weapon, RE::NiPoint3& result)
    {
        return blade.valid && physics_math::isFiniteTransform(weapon) &&
            normalized(math::localVectorToWorld(weapon, blade.axisLocal), result);
    }

    inline float maximumDepth(const Blade& blade, const RE::NiPoint3& gripLocal,
        float weaponScale, float gameUnitsPerMeter)
    {
        RE::NiPoint3 axis{};
        if (!blade.valid || !physics_math::isFinitePoint(blade.tipLocal) ||
            !physics_math::isFinitePoint(gripLocal) ||
            !std::isfinite(weaponScale) || weaponScale <= 0.0f ||
            !std::isfinite(gameUnitsPerMeter) || gameUnitsPerMeter <= 0.0f ||
            !normalized(blade.axisLocal, axis)) return 0.0f;
        const float depth = dot(difference(blade.tipLocal, gripLocal), axis) * weaponScale -
            kHandClearanceMeters * gameUnitsPerMeter;
        return std::isfinite(depth) ? (std::max)(0.0f, depth) : 0.0f;
    }

    // Blade & Sorcery's pierce entry (Damager.TryHit and TryHitByPressure,
    // DaggerPierce/SwordPierce tiers, flesh modifier): the tip meets the
    // surface with its axis within 70 degrees of the surface normal (B&S's
    // maxNormalAngle is 60; thrusts 61 to 66 degrees off a posed skin's
    // triangle were refused), and either the impact (the tip's velocity
    // against the body's) travels within the 35-degree pierce cone at
    // kEntryMinimumSpeedMeters or more (a thrust; B&S's 1 m/s let a tip
    // carried into him at arm's pace go in), or the hand pushes the stopped
    // tip on hard enough (pressure entry).
    // The surface is his skin where the blade's line crosses it: the
    // collision shape the tip met only nominates the stab (`moving`), since
    // its curve is not the skin's. The tip zone allows for the blade's tip
    // brushing a shape that stands off the skin.
    inline constexpr float kEntryNormalCosine = 0.342f;
    inline constexpr float kEntryMinimumSpeedMeters = 2.0f;
    inline constexpr float kEntryTipZoneGame = 6.0f;   // contact on the tip's last 8 cm

    // B&S's penetrationPressureForceCurve (DaggerPierce, SwordPierce): the
    // push a pressure entry needs falls steeply with the tip's speed, 5 still,
    // 1.5 at 0.5 m/s, 0.25 at 1 m/s. ROCK's weapon motor pushes harder the
    // farther the controller leads the stopped blade, so the same curve is
    // that lead along the blade, game units: a still tip needs a firm push
    // (about 8.5 cm), a moving one less. Nothing holds a real hand back, so
    // a hand that only keeps moving after the tip has touched him leads it
    // by a few centimetres without pushing at all: the push asked for is
    // twice that. The catch (below) holds a slow tip on a rounded body while
    // the push builds.
    // The push is the hand's lead along the stopped blade, and the speed the
    // faster of the tip's and the hand's own along it. The body the tip met
    // has already turned the blade and slid it aside, so the hand's offset is
    // never asked to point along the blade (every off-angle push was refused
    // by that); the hand need only stay within kPressSlipGame of the blade's
    // line and kPressTurnCosine of its direction, short of what would tear
    // the blade straight out again.
    inline constexpr float kPressSlipGame = 8.0f;
    inline constexpr float kPressTurnCosine = 0.766f; // cos 40 degrees
    inline float pressureLead(float axialSpeedMeters)
    {
        const float s = std::isfinite(axialSpeedMeters) ? (std::max)(0.0f, axialSpeedMeters) : 0.0f;
        if (s <= 0.5f) return 6.0f + (3.0f - 6.0f) * (s / 0.5f);
        if (s <= 1.0f) return 3.0f + (1.5f - 3.0f) * ((s - 0.5f) / 0.5f);
        return 1.5f;
    }

    struct Entry
    {
        float tipDistance{ 0.0f };
        float normalCosine{ 0.0f };    // blade axis against the surface normal into the body
        float speedMeters{ 0.0f };     // tip impact speed
        float travelCosine{ 0.0f };    // impact direction against the blade axis
        float lead{ 0.0f };            // the hand's tip past the stopped tip along the blade, game units
        float slip{ 0.0f };            // and off the blade's line
        float aligned{ 0.0f };         // the hand's blade against the stopped blade (cosine)
        bool impact{ false };
        bool pressed{ false };
        bool moving{ false };   // tip zone and impact or press: worth finding the skin for
        bool accepted{ false }; // and the blade faces the surface
        bool catchable{ false }; // a slow tip-first touch with the hand behind it: the tip catches (below)
    };

    // A slow tip-first touch catches: a rigid tip on a rounded collision
    // shape skates off it within a frame or two, long before the hand's push
    // builds, where a real tip digs into skin. While caught, the blade is
    // held where the tip met him (ROCK's force-limited drive), for at most
    // kCatchMs, until the hand's lead along it reaches the pressure entry
    // for the hand's speed; it lets go when the hand draws back past
    // kCatchBackGame or moves kCatchSlipGame off the blade's line. It takes
    // the hand at least kCatchLeadGame behind the tip.
    inline constexpr std::uint64_t kCatchMs = 600;
    inline constexpr float kCatchBackGame = 1.0f;
    inline constexpr float kCatchSlipGame = 4.0f;
    inline constexpr float kCatchLeadGame = 0.5f;
    inline constexpr float kCatchStillMeters = 0.2f;

    // normalIntoBody: unit surface normal pointing into the struck body.
    // impact: the tip's velocity against the body's, game units per second.
    // handVelocity: the hand's own tip travel, game units per second.
    inline Entry evaluateEntry(const Blade& blade, const RE::NiTransform& physicalWeapon,
        const RE::NiTransform& requestedWeapon, const RE::NiPoint3& contact, const RE::NiPoint3& normalIntoBody,
        const RE::NiPoint3& impact, float gameUnitsPerMeter, const RE::NiPoint3& handVelocity = {})
    {
        Entry result{};
        RE::NiPoint3 axis{};
        if (!axisWorld(blade, physicalWeapon, axis) || !physics_math::isFiniteTransform(requestedWeapon) ||
            !physics_math::isFinitePoint(contact) || !physics_math::isFinitePoint(normalIntoBody) ||
            !physics_math::isFinitePoint(impact) || !physics_math::isFinitePoint(handVelocity) ||
            !std::isfinite(gameUnitsPerMeter) || gameUnitsPerMeter <= 0.0f) return result;
        const auto tip = math::localPointToWorld(physicalWeapon, blade.tipLocal);
        const auto contactError = difference(tip, contact);
        result.tipDistance = std::sqrt(dot(contactError, contactError));
        result.normalCosine = dot(axis, normalIntoBody);
        const float speed = std::sqrt(dot(impact, impact));
        result.speedMeters = speed / gameUnitsPerMeter;
        result.travelCosine = speed > 1.0e-3f ? dot(impact, axis) / speed : 0.0f;
        const auto offset = difference(math::localPointToWorld(requestedWeapon, blade.tipLocal), tip);
        result.lead = dot(offset, axis);
        const RE::NiPoint3 side{ offset.x - axis.x * result.lead, offset.y - axis.y * result.lead, offset.z - axis.z * result.lead };
        result.slip = std::sqrt(dot(side, side));
        RE::NiPoint3 handAxis{};
        result.aligned = axisWorld(blade, requestedWeapon, handAxis) ? dot(handAxis, axis) : 0.0f;
        result.impact = result.speedMeters >= kEntryMinimumSpeedMeters && result.travelCosine >= kPierceCosine;
        const float axialSpeed = (std::max)(result.speedMeters * (std::max)(0.0f, result.travelCosine),
            dot(handVelocity, axis) / gameUnitsPerMeter);
        const bool behind = result.aligned >= kPressTurnCosine;
        result.pressed = behind && result.slip <= kPressSlipGame && result.lead >= pressureLead(axialSpeed);
        const bool tipFirst = std::isfinite(result.tipDistance) && std::isfinite(result.travelCosine) &&
            std::isfinite(result.lead) && std::isfinite(result.slip) && result.tipDistance <= kEntryTipZoneGame;
        result.moving = tipFirst && (result.impact || result.pressed);
        result.accepted = result.moving && std::isfinite(result.normalCosine) && result.normalCosine >= kEntryNormalCosine;
        result.catchable = !result.moving && tipFirst &&
            (result.speedMeters < kCatchStillMeters || result.travelCosine >= kPierceCosine) &&
            behind && result.lead >= kCatchLeadGame && result.slip <= kCatchSlipGame;
        return result;
    }

    // The skin along the blade's line: how far past the tip's first contact
    // it may lie for the blade to pass the shape's gap (a fat capsule stands
    // about 8-10 units off the skin), and how far behind the tip the search
    // starts (a thin capsule lets the tip into the skin before contact).
    inline constexpr float kSkinSearchBackGame = 12.0f;
    inline constexpr float kSkinMaximumGapGame = 12.0f;

    // A blade leaves him by being drawn back along itself (withdrawn). The
    // hand off the blade's line tears it out only when it stays past the
    // tear-out distance, or turned kTearOutTurn further off the blade than it
    // stood when the blade went in (an impact turns the blade before it
    // enters, and that much is not the hand's wrench), for the tear-out
    // time, and both grow with the tip's depth past his
    // skin: a tip barely in is flicked out, a blade well in stays through his
    // flinch, his step and his fall (Blade & Sorcery lets a blade wobble at
    // the skin and locks it as it goes deeper). In seconds, never frames:
    // three 90 Hz frames tore out every stab of a session within 0.3 s,
    // because the stabbed limb moves under the blade faster than that.
    // Short of the tear, the hand pushes a dynamic limb with up to
    // kPushMaxNewtons, kPushNewtonsPerMeter of lateral lead, against his own
    // motors: enough to carry the stabbed limb with the blade (150 N at
    // 1500 N/m let him carry the blade instead).
    inline constexpr float kTearOutGame = 8.0f;             // at the skin, about 11 cm
    inline constexpr float kTearOutGamePerDepth = 1.5f;     // more per game unit of depth
    inline constexpr float kTearOutSeconds = 0.12f;         // at the skin
    inline constexpr float kTearOutSecondsPerDepth = 0.05f; // more per game unit of depth
    inline constexpr float kTearOutMaximumSeconds = 0.75f;
    inline constexpr float kTearOutCosine = 0.766f; // cos 40 degrees
    inline constexpr float kTearOutTurn = 0.698f;   // 40 degrees, radians
    inline constexpr float kPushNewtonsPerMeter = 5000.0f;
    inline constexpr float kPushMaxNewtons = 500.0f;
    // depthGame: the tip's depth past the skin, game units (negative before it).
    inline float tearOutDistance(float depthGame)
    {
        return kTearOutGame + kTearOutGamePerDepth * (std::isfinite(depthGame) ? (std::max)(0.0f, depthGame) : 0.0f);
    }
    inline float tearOutSeconds(float depthGame)
    {
        const float depth = std::isfinite(depthGame) ? (std::max)(0.0f, depthGame) : 0.0f;
        return (std::min)(kTearOutMaximumSeconds, kTearOutSeconds + kTearOutSecondsPerDepth * depth);
    }

    // A pressed entry never starts where the tear-out would end it at once.
    static_assert(kPressSlipGame <= kTearOutGame && kPressTurnCosine >= kTearOutCosine);

    // A stab's first touch is its impact; the contacts that follow within
    // this time are the blade stopped or bouncing off him, and never replace
    // a touch of the same body that closed faster. Also how long a contact
    // stays a candidate for entry.
    inline constexpr std::uint64_t kImpactKeepMs = 100;

    // A slash severs the limb it lands on as Blade & Sorcery's slice
    // (Damager.TryHit, CheckSlice): an impact at least the weapon's
    // dismembermentMinVelocity, with the cut crossing the limb, so the bone's
    // axis lies across the blade's length (|bone . blade| under `along`) and
    // across its edge (|bone . edge| under `across`). B&S states both limits
    // in degrees and tests them as dot products against degrees / 90.
    // ChopperSlash1H 9 m/s, 45 and 90 degrees; SaberSlash1H 12, 40 and 90;
    // SwordSlash1H 12, 35 and 90.
    // A knife or a switchblade has no rule: a blade that short passes
    // through no limb or neck, however fast it is swung (B&S's DaggerSlash
    // slices at 13 m/s). Neither does a measured blade under
    // kSeveringLength (BladeMeasure.h).
    struct SliceRule { float speedMeters; float across; float along; };
    inline SliceRule sliceRule(Family weaponFamily)
    {
        switch (weaponFamily) {
        case Family::Machete: return { 9.0f, 45.0f / 90.0f, 1.0f };
        case Family::ChineseSword:
        case Family::RevolutionarySword: return { 12.0f, 40.0f / 90.0f, 1.0f };
        case Family::Shishkebab: return { 12.0f, 35.0f / 90.0f, 1.0f };
        default: return { 0.0f, 0.0f, 0.0f };
        }
    }
    // boneAxis, bladeAxis, edgeAxis: unit world directions of the struck
    // bone (its local X, the ragdoll capsules' long axis), the blade toward
    // its tip and across its edges.
    inline bool severs(Family weaponFamily, Stroke cut, float impactMeters, const RE::NiPoint3& boneAxis,
        const RE::NiPoint3& bladeAxis, const RE::NiPoint3& edgeAxis)
    {
        const auto rule = sliceRule(weaponFamily);
        if (cut != Stroke::Slash || rule.speedMeters <= 0.0f || !std::isfinite(impactMeters) || impactMeters < rule.speedMeters)
            return false;
        const float along = std::abs(dot(boneAxis, bladeAxis)), across = std::abs(dot(boneAxis, edgeAxis));
        return std::isfinite(along) && std::isfinite(across) && along < rule.along + 1.0e-4f && across < rule.across;
    }

    // The held blade's axial dampers, N per m/s: the slider's axial friction
    // is the damper times the blade's axial speed, so resistance grows with
    // speed. A fifth of Blade & Sorcery's (DaggerPierce 500 in and 250 out,
    // SwordPierce 1000 and 500), which are sized for its hand joints: ROCK's
    // weapon drive holds a blade with about 500 N per kilogram, so those
    // stopped it near 1 m/s under a hand thrusting at 3 to 5, and logged
    // stabs sank a third as deep as the hand went.
    struct Resistance { float in; float out; };
    inline Resistance resistance(Family weaponFamily)
    {
        return weaponFamily == Family::Switchblade || weaponFamily == Family::Knife ? Resistance{ 100.0f, 50.0f } :
            Resistance{ 200.0f, 100.0f };
    }

    // Blade & Sorcery's human ragdoll parts: a pierce past the part's deep
    // depth deals its deep damage once, and a tip leaving the body on the far
    // side (skewer, past 5 cm) deals skewer damage once. Scales multiply one
    // native hit of the weapon: head and neck stabs are lethal (x32).
    enum class Part : std::uint8_t { Head, Neck, Torso, Limb, Extremity };
    struct PartPenetration { float deepDepthMeters; float deepDamageScale; float skewerDamageScale; };
    inline constexpr float kSkewerDepthMeters = 0.05f;
    inline Part part(std::string_view bone)
    {
        const auto has = [&](std::string_view text) { return bone.find(text) != std::string_view::npos; };
        if (has("Head") || has("HEAD")) return Part::Head;
        if (has("Neck") || has("NECK")) return Part::Neck;
        if (has("Hand") || has("Foot") || has("Finger") || has("Toe")) return Part::Extremity;
        if (has("Arm") || has("Leg") || has("Thigh") || has("Calf") || has("Clavicle")) return Part::Limb;
        return Part::Torso;
    }
    inline PartPenetration penetration(Part bodyPart)
    {
        switch (bodyPart) {
        case Part::Head: return { 0.04f, 32.0f, 4.0f };
        case Part::Neck: return { 0.02f, 32.0f, 4.0f };
        case Part::Torso: return { 0.10f, 2.0f, 3.0f };
        case Part::Limb: return { 0.10f, 0.5f, 0.5f };
        default: return { 0.04f, 0.25f, 0.25f };
        }
    }

    struct Guide
    {
        RE::NiTransform weaponWorld{};
        float requestedDepth{ 0.0f };
        bool valid{ false };
    };

    // The captured orientation and entry point belong to the struck BODY,
    // so turning the controller cannot redirect the blade inside the actor.
    inline Guide guide(const Blade& blade, const RE::NiTransform& entryWeaponInTarget,
        const RE::NiTransform& targetWorld, const RE::NiTransform& requestedWeapon, float maximumDepthGame)
    {
        Guide result{};
        if (!std::isfinite(maximumDepthGame) || maximumDepthGame <= 0.0f ||
            !physics_math::isFiniteTransform(entryWeaponInTarget) ||
            !physics_math::isFiniteTransform(targetWorld) ||
            !physics_math::isFiniteTransform(requestedWeapon)) return result;
        result.weaponWorld = math::composeTransforms(targetWorld, entryWeaponInTarget);
        RE::NiPoint3 axis{};
        if (!axisWorld(blade, result.weaponWorld, axis)) return result;
        const auto entryTip = math::localPointToWorld(result.weaponWorld, blade.tipLocal);
        const auto requestedTip = math::localPointToWorld(requestedWeapon, blade.tipLocal);
        result.requestedDepth = dot(difference(requestedTip, entryTip), axis);
        if (!std::isfinite(result.requestedDepth)) return result;
        // Outward the hand leads as far as the slider's own limit, so the drive
        // pulls the blade out with the hand's full lead and the release
        // clearance is crossed at once, never crept toward.
        const float withdrawal = (std::max)(maximumDepthGame, kWithdrawalClearanceGame + 1.0f);
        const float depth = std::clamp(result.requestedDepth, -withdrawal, maximumDepthGame);
        result.weaponWorld.translate.x += axis.x * depth;
        result.weaponWorld.translate.y += axis.y * depth;
        result.weaponWorld.translate.z += axis.z * depth;
        result.valid = physics_math::isFiniteTransform(result.weaponWorld);
        return result;
    }

    inline bool withdrawn(float requestedDepth, float actualDepth)
    {
        return std::isfinite(requestedDepth) && std::isfinite(actualDepth) &&
            requestedDepth <= -kWithdrawalClearanceGame && actualDepth <= -kWithdrawalClearanceGame;
    }
}
