#include "PhysicalMeleePolicy.h"
#include <cassert>
#include <limits>
int main() {
    using namespace scissors::physical_melee;
    const float slash=minimumImpactSpeed(Kind::Slash);
    const Admission actual{true,true,true,true,slash*1.5f,slash*1.2f,20,Kind::Slash,slash*1.5f,slash*1.2f};
    assert(accepts(actual));
    auto near=actual;near.contact=false;assert(!accepts(near));
    auto hilt=actual;hilt.strikingSurface=false;assert(!accepts(hilt));
    auto tap=actual;tap.impactSpeedMeters=tap.closingSpeedMeters=slash*0.9f;assert(!accepts(tap)); // Below the stroke's floor.
    auto stab=tap;stab.kind=Kind::Pierce;assert(accepts(stab)); // The same speed pierces: a tip needs less than an edge.
    auto graze=actual;graze.closingSpeedMeters=slash*kClosingShare*0.5f;assert(!accepts(graze)); // Fast along him, barely into him.
    auto carried=actual;carried.trackedSpeedMeters=0.2f;assert(!accepts(carried)); // Walking or turning a still weapon into someone.
    auto met=actual;met.trackedClosingMeters=0.0f;assert(!accepts(met)); // He moved into a weapon the hand swung elsewhere.
    auto unwindowed=actual;unwindowed.trackedClosingMeters=std::numeric_limits<float>::quiet_NaN();assert(!accepts(unwindowed));
    assert(drawDamageScale(kMinimumDrawSpeedMeters)<=damageScale(Kind::Slash,slash)); // A draw never out-damages a swing.
    auto withdrawing=actual;withdrawing.closingSpeedMeters=-3.0f;assert(!accepts(withdrawing));
    auto stale=actual;stale.ageMs=kMaximumContactAgeMs+1;assert(!accepts(stale));
    auto replaced=actual;replaced.identityCurrent=false;assert(!accepts(replaced));
    auto load=actual;load.worldCurrent=false;assert(!accepts(load));
    auto invalid=actual;invalid.impactSpeedMeters=std::numeric_limits<float>::quiet_NaN();assert(!accepts(invalid));
    assert(damageScale(Kind::Slash,std::numeric_limits<float>::quiet_NaN())==0&&damageScale(Kind::Slash,-1.0f)==0);
    assert(damageScale(Kind::Slash,100.0f)==kMaximumDamageScale);
    assert(drawPressure(0.0f)>drawPressure(2.0f)); // A slow draw needs a harder press.
    // The fastest approach to a body stands in for the slowed touch, only briefly.
    struct V {float x{};};
    Approaches<V> approaches;
    approaches.note(7,1000,4.0f,V{4.0f});approaches.note(7,1010,1.0f,V{1.0f});
    float closing{};V impact{};
    assert(approaches.faster(7,1020,0.5f,closing,impact)&&closing==4.0f);
    assert(!approaches.faster(7,1020,5.0f,closing,impact));
    assert(!approaches.faster(8,1020,0.5f,closing,impact));
    assert(!approaches.faster(7,1010+kApproachMs+1,0.5f,closing,impact));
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
