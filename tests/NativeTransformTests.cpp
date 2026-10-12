#include <format>
#include <RE/Fallout.h>
#include <ROCK/NativeInteraction.h>
#include <ROCK/TransformMath.h>
#include "NpcCollisionSource.h"
#include "MeleeHitVisualization.h"
#include <cassert>
#include <cmath>
#include <limits>

int main() {
    namespace ni=rock::api::native_interaction;
    namespace math=rock::transform_math;
    static_assert(sizeof(RE::NiMatrix3)==48);
    auto native=math::makeIdentityTransform<RE::NiTransform>();
    // Non-symmetric orthonormal axes expose transpose and padded-row mistakes.
    const float rows[3][3]{{0,-1,0},{0,0,-1},{1,0,0}};
    for(int r=0;r<3;++r) {
        for(int c=0;c<3;++c)native.rotate.entry[r][c]=rows[r][c];
        native.rotate.entry[r][3]=std::numeric_limits<float>::quiet_NaN();
    }
    native.translate={128,-31,5};native.scale=0.75f;
    const auto packed=ni::packTransform(native);
    for(int r=0;r<3;++r)for(int c=0;c<3;++c)assert(packed.rotate[r*3+c]==rows[r][c]);
    const auto restored=ni::unpackTransform<RE::NiTransform>(packed);
    for(int r=0;r<3;++r) {
        for(int c=0;c<3;++c)assert(restored.rotate.entry[r][c]==rows[r][c]);
        assert(restored.rotate.entry[r][3]==0);
    }
    assert(restored.scale==native.scale&&restored.translate==native.translate);
    const RE::NiPoint3 local{3,-7,11};
    const auto before=math::localPointToWorld(native,local);
    const auto after=math::localPointToWorld(restored,local);
    assert(before==after);
    const auto roundtrip=math::worldPointToLocal(restored,after);
    assert(std::abs(roundtrip.x-local.x)<0.0001f&&std::abs(roundtrip.y-local.y)<0.0001f&&std::abs(roundtrip.z-local.z)<0.0001f);

    // Native BODY axes, including a quarter turn and a compound 30/60-degree
    // rotation. Asymmetric local endpoints expose the actual displaced geometry;
    // checking only body origins or an identity rotation cannot catch this bug.
    constexpr float rootThreeOverTwo=0.866025403784f;
    const float bodyAxes[][3][3]{
        {{1,0,0},{0,1,0},{0,0,1}},
        {{0,1,0},{-1,0,0},{0,0,1}},
        {{0.5f,rootThreeOverTwo,0},{-0.75f,0.433012701892f,0.5f},{0.433012701892f,-0.25f,rootThreeOverTwo}}
    };
    const RE::NiPoint3 shapePoints[]{{2,3,17},{-4,11,-2},{0,5,0}};
    unsigned exposedTransposes=0;
    for(const auto& axes:bodyAxes) {
        auto sourcePose=math::makeIdentityTransform<RE::NiTransform>();
        sourcePose.translate={123,-47,81};
        for(int r=0;r<3;++r)for(int c=0;c<3;++c)sourcePose.rotate.entry[r][c]=axes[r][c];
        ni::BodySnapshot source{};source.world=ni::packTransform(sourcePose);
        const auto request=redux::npc::makeSupplementBodyRequest(source,ni::kPassiveObstacleLayer|0x4000u);
        auto copyPose=ni::unpackTransform<RE::NiTransform>(request.pose);
        // Interpret the request using the public provider's two real conversion
        // primitives, as both its placement and keyframe-drive paths do.
        copyPose.rotate=request.poseBasis==ni::PoseBasis::BodyStoredAxes?
            math::niStoredAxesToHknpBodyColumns(copyPose.rotate):math::niRowsToHavokColumns(copyPose.rotate);
        assert(copyPose.translate==sourcePose.translate);
        auto transposed=sourcePose;transposed.rotate=math::niRowsToHavokColumns(sourcePose.rotate);
        for(const auto& point:shapePoints) {
            const RE::NiPoint3 expected{
                123+axes[0][0]*point.x+axes[1][0]*point.y+axes[2][0]*point.z,
                -47+axes[0][1]*point.x+axes[1][1]*point.y+axes[2][1]*point.z,
                81+axes[0][2]*point.x+axes[1][2]*point.y+axes[2][2]*point.z};
            const auto placed=math::localPointToWorld(copyPose,point);
            assert(std::abs(placed.x-expected.x)<0.0001f&&std::abs(placed.y-expected.y)<0.0001f&&std::abs(placed.z-expected.z)<0.0001f);
            const auto wrong=math::localPointToWorld(transposed,point);
            if(std::abs(wrong.x-expected.x)+std::abs(wrong.y-expected.y)+std::abs(wrong.z-expected.z)>1)++exposedTransposes;
        }
    }
    assert(exposedTransposes>0);

    // Hit glyphs must follow the struck bone, including its scale and the
    // engine's stored-axis convention. The normal has direction, not position
    // or bone scale, and the arrow begins at the unshifted damage point.
    namespace hit=redux::melee_visualization;
    hit::Lines lines{};
    native.scale=2;
    assert(hit::build(native,local,{0,1,0},lines));
    const auto near=[](float actual,float expected){assert(std::abs(actual-expected)<0.0001f);};
    const auto checkPoint=[&](const float* actual,const RE::NiPoint3& expected) {
        near(actual[0],expected.x);near(actual[1],expected.y);near(actual[2],expected.z);
    };
    checkPoint(lines[3].startGame,{150,-37,19});
    checkPoint(lines[3].endGame,{150,-37,11});
    for(std::size_t i=0;i<3;++i) {
        near((lines[i].startGame[0]+lines[i].endGame[0])*0.5f,150);
        near((lines[i].startGame[1]+lines[i].endGame[1])*0.5f,-37);
        near((lines[i].startGame[2]+lines[i].endGame[2])*0.5f,19);
    }
    auto animated=math::makeIdentityTransform<RE::NiTransform>();
    animated.translate={-10,20,30};animated.scale=0.5f;
    assert(hit::build(animated,local,{0,7,0},lines));
    checkPoint(lines[3].startGame,{-8.5f,16.5f,35.5f});
    checkPoint(lines[3].endGame,{-8.5f,24.5f,35.5f});
    for(const auto& line:lines)for(int axis=0;axis<3;++axis) {
        assert(std::isfinite(line.startGame[axis]));assert(std::isfinite(line.endGame[axis]));
    }
    assert(!hit::build(animated,local,{0,0,0},lines));
    assert(!hit::build(animated,{std::numeric_limits<float>::quiet_NaN(),0,0},{0,1,0},lines));
    animated.rotate.entry[0][0]=std::numeric_limits<float>::quiet_NaN();
    assert(!hit::build(animated,local,{0,1,0},lines));
}
