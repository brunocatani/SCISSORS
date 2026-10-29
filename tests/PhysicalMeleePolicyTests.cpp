#include "PhysicalMeleePolicy.h"
#include <cassert>
#include <limits>
int main() {
    using namespace redux::physical_melee;
    const Admission actual{true,true,true,true,2.0f,20};
    assert(accepts(actual));
    auto near=actual;near.contact=false;near.closingSpeedMeters=20;assert(!accepts(near));
    auto hilt=actual;hilt.strikingSurface=false;assert(!accepts(hilt));
    auto push=actual;push.minimumClosingSpeedMeters=kMinimumHandClosingSpeedMeters;push.closingSpeedMeters=1.0f;assert(!accepts(push));
    auto resting=actual;resting.closingSpeedMeters=0;assert(!accepts(resting));
    auto withdrawing=actual;withdrawing.closingSpeedMeters=-3.0f;assert(!accepts(withdrawing));
    auto stale=actual;stale.ageMs=kMaximumContactAgeMs+1;assert(!accepts(stale));
    auto replaced=actual;replaced.identityCurrent=false;assert(!accepts(replaced));
    auto load=actual;load.worldCurrent=false;assert(!accepts(load));
    auto invalid=actual;invalid.closingSpeedMeters=std::numeric_limits<float>::quiet_NaN();assert(!accepts(invalid));
    assert(damageScale(std::numeric_limits<float>::quiet_NaN())==0&&damageScale(-1.0f)==0);
    assert(damageScale(kFullDamageClosingSpeedMeters)==1.0f);
    assert(damageScale(100.0f)==kMaximumDamageScale);
    ContactEpisodes episodes;
    assert(episodes.visit(100,1,true));
    assert(!episodes.visit(100,1,true)); // Same actor, another limb/manifold.
    assert(!episodes.visit(100,2,true));assert(!episodes.visit(100,3,true));
    assert(episodes.visit(200,3,true)); // A distinct actor actually contacted.
    assert(!episodes.visit(100,4,false));assert(!episodes.visit(100,5,true));
    assert(episodes.visit(100,8,true)); // Separation, then a new contact.
    episodes.clear();assert(!episodes.visit(100,9,false));
    assert(episodes.visit(100,9,true)); // Slow first point must not consume a real stroke.
    assert(!episodes.visit(100,9,true));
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
