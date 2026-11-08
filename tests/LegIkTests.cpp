// Two-bone leg IK (src/PoseMath.h) on the human skeleton's leg as dumped
// from a live raider's hkaSkeleton reference pose (bench, 2 Nov 2026): COM
// 68.91 over Root, hips 6.62 to each side of the pelvis, thigh 31.60 and
// calf 31.94 along each bone's local +x. The drive writes the solution's
// rotations as local rotations, so the solved rotations must reproduce the
// solved joints from those local offsets.
#include "PoseMath.h"
#include <cassert>
#include <cmath>
#include <cstdio>

using namespace scissors::pose_math;

namespace {
    constexpr float kThigh=31.60f,kCalf=31.94f,kHipHeight=68.91f,kHipSide=6.62f;
    constexpr float kTolerance=0.01f;

    bool near(Vec a,Vec b,float tolerance=kTolerance){return length(a-b)<tolerance;}
    bool near(Quat a,Quat b) {
        const float d=std::fabs(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w);
        return d>1.0f-1.0e-5f;
    }

    struct Leg {Transform thigh,calf,foot;};
    // Bones point along local +x; a rotation taking +x to the bone's direction.
    Leg makeLeg(Vec hip,Vec kneeDirection,Vec shinDirection) {
        Leg leg{};
        leg.thigh={hip,fromTo({1.0f,0.0f,0.0f},kneeDirection)};
        const Vec knee=hip+normalized(kneeDirection,{})*kThigh;
        leg.calf={knee,fromTo({1.0f,0.0f,0.0f},shinDirection)};
        leg.foot={knee+normalized(shinDirection,{})*kCalf,{}};
        return leg;
    }
    // The joints the written rotations produce: knee from the thigh's
    // rotation and the calf's local offset, ankle from the calf's.
    void checkConsistent(const Leg& leg,const LegSolution& s) {
        assert(near(leg.thigh.t+rotate(s.thigh,{kThigh,0.0f,0.0f}),s.knee));
        assert(near(s.knee+rotate(s.calf,{kCalf,0.0f,0.0f}),s.ankle));
        assert(std::fabs(length(s.knee-leg.thigh.t)-kThigh)<kTolerance);
        assert(std::fabs(length(s.ankle-s.knee)-kCalf)<kTolerance);
    }
    const Vec kForward{0.0f,1.0f,0.0f};

    void reachesTarget() {
        // A slightly bent standing leg (idle), stepping back and lower.
        const Leg leg=makeLeg({kHipSide,0.0f,kHipHeight},{0.0f,0.1f,-1.0f},{0.0f,-0.1f,-1.0f});
        const Vec target{kHipSide+2.0f,-25.0f,12.0f};
        const auto s=solveLeg(leg.thigh,leg.calf,leg.foot,target,kForward,1.0f);
        assert(!s.clamped);
        assert(near(s.ankle,target));
        checkConsistent(leg,s);
        // The knee bends forward (toward the pole), not backward.
        const Vec line=normalized(s.ankle-leg.thigh.t,{});
        const Vec off=(s.knee-leg.thigh.t)-line*dot(s.knee-leg.thigh.t,line);
        assert(dot(off,kForward)>0.0f);
    }
    void straightLegBendsTowardPole() {
        // A straight leg has no hinge plane: the knee must still go forward.
        const Leg leg=makeLeg({kHipSide,0.0f,kHipHeight},{0.0f,0.0f,-1.0f},{0.0f,0.0f,-1.0f});
        const Vec target{kHipSide,0.0f,kHipHeight-50.0f};
        const auto s=solveLeg(leg.thigh,leg.calf,leg.foot,target,kForward,1.0f);
        assert(near(s.ankle,target));
        checkConsistent(leg,s);
        assert(s.knee.y>1.0f);
    }
    void outOfReachClamps() {
        const Leg leg=makeLeg({kHipSide,0.0f,kHipHeight},{0.0f,0.1f,-1.0f},{0.0f,-0.1f,-1.0f});
        const Vec target{kHipSide,-80.0f,0.0f};
        const auto s=solveLeg(leg.thigh,leg.calf,leg.foot,target,kForward,1.0f);
        assert(s.clamped);
        checkConsistent(leg,s);
        // Stretched to the cap, along the line to the target.
        assert(std::fabs(length(s.ankle-leg.thigh.t)-(kThigh+kCalf)*kMaxExtension)<kTolerance);
        assert(dot(normalized(s.ankle-leg.thigh.t,{}),normalized(target-leg.thigh.t,{}))>0.9999f);
    }
    void unchangedTargetKeepsPose() {
        // Blend start: the target is the posed ankle and the swivel weight
        // is zero, so nothing may move (no pop when the reaction begins).
        const Leg leg=makeLeg({-kHipSide,2.0f,kHipHeight},{0.15f,0.2f,-1.0f},{0.05f,-0.15f,-1.0f});
        const auto s=solveLeg(leg.thigh,leg.calf,leg.foot,leg.foot.t,{-0.2f,1.0f,0.0f},0.0f);
        assert(near(s.thigh,leg.thigh.q)&&near(s.calf,leg.calf.q));
        assert(near(s.ankle,leg.foot.t)&&near(s.knee,leg.calf.t));
    }
    void continuousAlongAStep() {
        // A swing from behind to in front: the knee never flips and the
        // thigh turns smoothly (no frame-to-frame jump).
        const Leg leg=makeLeg({kHipSide,0.0f,kHipHeight},{0.0f,0.1f,-1.0f},{0.0f,-0.1f,-1.0f});
        Quat previous{};bool first=true;
        for(int i=0;i<=40;++i) {
            const float t=static_cast<float>(i)/40.0f;
            const Vec target{kHipSide,-25.0f+50.0f*t,8.0f+6.0f*std::sin(3.14159265f*t)};
            const auto s=solveLeg(leg.thigh,leg.calf,leg.foot,target,kForward,1.0f);
            checkConsistent(leg,s);
            const Vec line=normalized(s.ankle-leg.thigh.t,{});
            const Vec off=(s.knee-leg.thigh.t)-line*dot(s.knee-leg.thigh.t,line);
            assert(dot(off,kForward)>0.0f);
            if(!first) {
                const float d=std::fabs(previous.x*s.thigh.x+previous.y*s.thigh.y+previous.z*s.thigh.z+previous.w*s.thigh.w);
                assert(2.0f*std::acos(std::fmin(d,1.0f))<0.2f); // under 11.5 degrees per 1/40 of the swing
            }
            previous=s.thigh;first=false;
        }
    }
}

int main() {
    reachesTarget();
    straightLegBendsTowardPole();
    outOfReachClamps();
    unchangedTargetKeepsPose();
    continuousAlongAStep();
    std::puts("LegIkTests passed");
    return 0;
}
