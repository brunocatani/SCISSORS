#pragma once
#include <algorithm>
#include <cmath>

// Vector and quaternion maths for the active ragdoll's procedural pose, in
// the conventions of Havok's hkQsTransform: quaternions are (x, y, z, w) and
// a bone's model transform is its parent's model transform times its local
// one (translation in the parent's frame, rotation parent * local).
namespace scissors::pose_math {
    struct Vec {float x{},y{},z{};};
    struct Quat {float x{},y{},z{},w{1.0f};};
    struct Transform {Vec t{};Quat q{};};

    inline Vec operator+(Vec a,Vec b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
    inline Vec operator-(Vec a,Vec b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
    inline Vec operator*(Vec a,float s){return {a.x*s,a.y*s,a.z*s};}
    inline float dot(Vec a,Vec b){return a.x*b.x+a.y*b.y+a.z*b.z;}
    inline Vec cross(Vec a,Vec b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
    inline float length(Vec a){return std::sqrt(dot(a,a));}
    inline Vec normalized(Vec a,Vec fallback){const float l=length(a);return l>1.0e-6f?a*(1.0f/l):fallback;}
    inline Vec lerp(Vec a,Vec b,float t){return a+(b-a)*t;}

    inline Quat multiply(Quat a,Quat b) {
        return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,
            a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w,a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z};
    }
    inline Quat conjugate(Quat q){return {-q.x,-q.y,-q.z,q.w};}
    inline Quat normalized(Quat q) {
        const float l=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
        return l>1.0e-6f?Quat{q.x/l,q.y/l,q.z/l,q.w/l}:Quat{};
    }
    inline Vec rotate(Quat q,Vec v) {
        const Vec u{q.x,q.y,q.z};const Vec t=cross(u,v)*2.0f;
        return v+t*q.w+cross(u,t);
    }
    // axis must be a unit vector.
    inline Quat axisAngle(Vec axis,float angle) {
        const float s=std::sin(angle*0.5f);
        return {axis.x*s,axis.y*s,axis.z*s,std::cos(angle*0.5f)};
    }
    // The shortest rotation taking direction a to direction b.
    inline Quat fromTo(Vec a,Vec b) {
        a=normalized(a,{0.0f,0.0f,1.0f});b=normalized(b,{0.0f,0.0f,1.0f});
        const float d=dot(a,b);
        if(d<-0.9999f) {
            Vec axis=cross({1.0f,0.0f,0.0f},a);
            if(length(axis)<1.0e-3f)axis=cross({0.0f,1.0f,0.0f},a);
            return axisAngle(normalized(axis,{0.0f,0.0f,1.0f}),3.14159265f);
        }
        const Vec c=cross(a,b);
        return normalized(Quat{c.x,c.y,c.z,1.0f+d});
    }
    inline Quat slerp(Quat a,Quat b,float t) {
        float d=a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w;
        if(d<0.0f){b={-b.x,-b.y,-b.z,-b.w};d=-d;}
        if(d>0.9995f)return normalized(Quat{a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t,a.w+(b.w-a.w)*t});
        const float angle=std::acos(std::clamp(d,-1.0f,1.0f)),s=std::sin(angle);
        const float wa=std::sin((1.0f-t)*angle)/s,wb=std::sin(t*angle)/s;
        return {a.x*wa+b.x*wb,a.y*wa+b.y*wb,a.z*wa+b.z*wb,a.w*wa+b.w*wb};
    }
    inline Transform compose(const Transform& parent,const Transform& local) {
        return {parent.t+rotate(parent.q,local.t),multiply(parent.q,local.q)};
    }
    // The local rotation that gives a child this model rotation under parent.
    inline Quat localRotation(Quat parentModel,Quat childModel){return normalized(multiply(conjugate(parentModel),childModel));}

    // A leg stretched to this share of its length at most, so the knee
    // never locks straight and the solution stays continuous.
    inline constexpr float kMaxExtension=0.985f;

    // Two-bone leg IK in model space. The thigh, calf and foot transforms
    // are the joints' model transforms (hip, knee, ankle). The knee bends
    // about its own hinge (the plane of the posed leg, or toward the pole
    // when the leg is straight) until the hip-to-ankle distance fits the
    // target, the leg then turns about the hip to reach it, and finally
    // swivels about the hip-to-target line so the knee points along pole,
    // by swivelWeight (0 keeps the posed knee direction). Returns the new
    // model rotations of thigh and calf and the new knee and ankle.
    struct LegSolution {Quat thigh{},calf{};Vec knee{},ankle{};bool clamped{};};
    inline LegSolution solveLeg(const Transform& thigh,const Transform& calf,const Transform& foot,Vec target,Vec pole,float swivelWeight) {
        const Vec hip=thigh.t,knee=calf.t,ankle=foot.t;
        const float upper=length(knee-hip),lower=length(ankle-knee);
        LegSolution out{thigh.q,calf.q,knee,ankle,false};
        if(upper<1.0e-3f||lower<1.0e-3f)return out;
        const float reach=length(target-hip);
        const float wanted=std::clamp(reach,std::fabs(upper-lower)+0.05f*(upper+lower),(upper+lower)*kMaxExtension);
        out.clamped=wanted!=reach;
        const auto interior=[&](float d){return std::acos(std::clamp((upper*upper+lower*lower-d*d)/(2.0f*upper*lower),-1.0f,1.0f));};
        Vec hinge=cross(knee-hip,ankle-knee);
        if(length(hinge)<1.0e-4f*upper*lower)hinge=cross(normalized(knee-hip,{0.0f,0.0f,-1.0f}),pole);
        hinge=normalized(hinge,{1.0f,0.0f,0.0f});
        // Turning the shin about the hinge one way opens the knee, the other
        // closes it; from a straight leg both close it, and the one that puts
        // the knee toward the pole wins.
        const float change=interior(wanted)-interior(length(ankle-hip));
        Quat bend{};Vec bent=ankle;float bestError=1.0e30f,bestSide=-1.0e30f;
        for(const float sign:{1.0f,-1.0f}) {
            const Quat q=axisAngle(hinge,sign*change);
            const Vec a=knee+rotate(q,ankle-knee);
            const float error=std::fabs(length(a-hip)-wanted);
            const Vec line=normalized(a-hip,{0.0f,0.0f,-1.0f});
            const float side=dot((knee-hip)-line*dot(knee-hip,line),pole);
            const bool tie=std::fabs(error-bestError)<1.0e-3f*(upper+lower);
            if(error<bestError-1.0e-3f*(upper+lower)||(tie&&side>bestSide)){bend=q;bent=a;bestError=error;bestSide=side;}
        }
        const Quat aim=fromTo(bent-hip,target-hip);
        Quat swivel{};
        const Vec axis=normalized(target-hip,normalized(knee-hip,{0.0f,0.0f,-1.0f}));
        const Vec aimed=rotate(aim,knee-hip);
        const Vec kneeOff=aimed-axis*dot(aimed,axis),poleOff=pole-axis*dot(pole,axis);
        if(swivelWeight>0.0f&&length(kneeOff)>1.0e-3f&&length(poleOff)>1.0e-3f) {
            const Vec a=normalized(kneeOff,{}),b=normalized(poleOff,{});
            swivel=axisAngle(axis,std::atan2(dot(cross(a,b),axis),dot(a,b))*std::clamp(swivelWeight,0.0f,1.0f));
        }
        const Quat leg=multiply(swivel,aim);
        out.thigh=normalized(multiply(leg,thigh.q));
        out.calf=normalized(multiply(multiply(leg,bend),calf.q));
        out.knee=hip+rotate(leg,knee-hip);
        out.ankle=out.knee+rotate(multiply(leg,bend),ankle-knee);
        return out;
    }
}
