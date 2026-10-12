#include <format>
#include <RE/Fallout.h>
#include <ROCK/NativeInteraction.h>
#include <ROCK/TransformMath.h>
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
}
