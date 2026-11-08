#include "PhysicalMeleePolicy.h"
#include <cassert>
#include <limits>
int main() {
    using namespace scissors::physical_melee;
    const Admission actual{true,true,true,true,2.0f,20,Kind::Melee,2.0f};
    assert(accepts(actual));
    auto near=actual;near.contact=false;near.closingSpeedMeters=20;assert(!accepts(near));
    auto hilt=actual;hilt.strikingSurface=false;assert(!accepts(hilt));
    auto push=actual;push.kind=Kind::Hand;push.closingSpeedMeters=1.0f;assert(!accepts(push));
    auto carried=actual;carried.strikerSpeedMeters=0.2f;assert(!accepts(carried)); // Walking or turning a still weapon into someone.
    auto resting=actual;resting.closingSpeedMeters=0;assert(!accepts(resting));
    auto withdrawing=actual;withdrawing.closingSpeedMeters=-3.0f;assert(!accepts(withdrawing));
    auto stale=actual;stale.ageMs=kMaximumContactAgeMs+1;assert(!accepts(stale));
    auto replaced=actual;replaced.identityCurrent=false;assert(!accepts(replaced));
    auto load=actual;load.worldCurrent=false;assert(!accepts(load));
    auto invalid=actual;invalid.closingSpeedMeters=std::numeric_limits<float>::quiet_NaN();assert(!accepts(invalid));
    assert(damageScale(std::numeric_limits<float>::quiet_NaN())==0&&damageScale(-1.0f)==0);
    assert(damageScale(kFullDamageClosingSpeedMeters)==1.0f);
    assert(damageScale(100.0f)==kMaximumDamageScale);
    // One strike per contact with an actor, judged only as it begins.
    ContactEpisodes episodes;
    assert(episodes.visit(100,1000,true));
    assert(!episodes.visit(100,1010,true)); // Same contact, another limb or manifold.
    assert(episodes.visit(200,1010,true)); // A distinct actor actually contacted.
    assert(!episodes.claim(200,1020)); // A contact whose stroke struck takes no later judgement.
    assert(!episodes.visit(300,2000,false));assert(!episodes.visit(300,2000+kImpactWindowMs+50,true)); // Touched, then pushed harder.
    assert(episodes.visit(100,1010+kSeparationMs+1,true)); // Separation, then a new contact.
    assert(episodes.claim(300,2000+kImpactWindowMs+60)); // The touch then drawn along him, or the blade entering: once.
    assert(!episodes.claim(300,2000+kImpactWindowMs+70));assert(!episodes.visit(300,2000+kImpactWindowMs+80,true));
    episodes.clear();assert(!episodes.visit(100,5000,false));
    assert(episodes.visit(100,5010,true)); // A slow first point inside the window must not consume a real stroke.
    assert(suppressesNative(true,true,true,false));
    assert(!suppressesNative(false,true,true,false));
    assert(!suppressesNative(true,false,true,false)); // NPC attacks.
    assert(!suppressesNative(true,true,false,false)); // Automatic melee stays native.
    assert(!suppressesNative(true,true,true,true)); // Projectile damage path.
    struct Node {const Node* parent{};};
    const Node actor,arm{&actor},pistol{&arm},receiver{&pistol},magazine{&pistol};
    assert(withinEquipmentTree(&receiver,&pistol));
    assert(withinEquipmentTree(&magazine,&pistol));
    assert(!withinEquipmentTree(&arm,&pistol));
    assert(!withinEquipmentTree(&receiver,static_cast<const Node*>(nullptr)));
    Node cycle;cycle.parent=&cycle;assert(!withinEquipmentTree(&cycle,&pistol));
}
