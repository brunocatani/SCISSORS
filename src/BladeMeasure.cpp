#include "BladeMeasure.h"
#include <array>
#include <cmath>
#include <spdlog/spdlog.h>

namespace scissors::blade {
    namespace {
        RE::NiPoint3 axis(int index,float sign){RE::NiPoint3 a{};(&a.x)[index]=sign;return a;}
        RE::NiPoint3 cross(const RE::NiPoint3& a,const RE::NiPoint3& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        // Bounds of a box along a signed source axis.
        void along(const RE::NiPoint3& minimum,const RE::NiPoint3& maximum,const RE::NiPoint3& direction,float& low,float& high) {
            for(int k=0;k<3;++k)if((&direction.x)[k]!=0.0f) {
                const bool positive=(&direction.x)[k]>0.0f;
                low=positive?(&minimum.x)[k]:-(&maximum.x)[k];high=positive?(&maximum.x)[k]:-(&minimum.x)[k];return;
            }
        }
    }
    bool measure(Services& api,std::uint32_t slot,const ni::WeaponFrame& frame,Measured& result) {
        result={};
        std::array<ni::WeaponSource,ni::kMaxWeaponSources> sources{};std::uint32_t count{};
        if(api.native->copyWeaponSources(api.owner,slot,sources.data(),static_cast<std::uint32_t>(sources.size()),&count)!=Status::Ok)return false;
        count=(std::min)(count,static_cast<std::uint32_t>(sources.size()));
        const RE::NiPoint3 grip=frame.primaryGripValid?fromApi(frame.primaryGripLocal):RE::NiPoint3{};
        const float clearance=kHandClearanceMeters*(frame.frame.havokToGame>0.0f?frame.frame.havokToGame:69.99f);
        const float tilt=kPointProbeDegrees*0.017453293f;
        for(std::uint32_t i=0;i<count;++i) {
            const auto body=sources[i].body;
            const auto support=[&](const RE::NiPoint3& direction,ni::SourceGeometry& geometry) {
                const rock::api::Point3 asked{direction.x,direction.y,direction.z};
                return api.native->getSourceGeometry(api.owner,slot,body,&asked,&geometry)==Status::Ok&&geometry.valid&&
                    geometry.generation==frame.generation&&geometry.boundsLocal.valid;
            };
            ni::SourceGeometry geometry{};
            if(!support(RE::NiPoint3{0,0,1},geometry))continue;
            const auto sourceInWeapon=fromApi(geometry.sourceInWeapon);
            const float scale=sourceInWeapon.scale>0.0f?sourceInWeapon.scale:1.0f;
            const auto minimum=fromApi(geometry.boundsLocal.min),maximum=fromApi(geometry.boundsLocal.max);
            const RE::NiPoint3 extent=maximum-minimum;
            int longest=0,thinnest=0;
            for(int k=1;k<3;++k){if((&extent.x)[k]>(&extent.x)[longest])longest=k;if((&extent.x)[k]<(&extent.x)[thinnest])thinnest=k;}
            if(longest==thinnest)continue;
            const int across=3-longest-thinnest;
            // The tip is the end of the long axis away from the grip.
            const auto gripSource=math::worldPointToLocal(sourceInWeapon,grip);
            const float g=(&gripSource.x)[longest];
            const float sign=(&maximum.x)[longest]-g>=g-(&minimum.x)[longest]?1.0f:-1.0f;
            const float length=(sign>0.0f?(&maximum.x)[longest]-g:g-(&minimum.x)[longest])*scale;
            if(!(length>=kShortestBlade))continue;
            const auto tipAxis=axis(longest,sign),edgeAxis=axis(across,1.0f);
            if(!support(tipAxis,geometry))continue;
            const auto tip=fromApi(geometry.supportPointLocal);
            // The corner each probe slides to: how far to the side of the tip, and how far back along the blade.
            const float width=(&extent.x)[across]*scale;
            float lateral[2]{},back[2]{};bool probed=true;
            for(int side=0;side<2&&probed;++side) {
                ni::SourceGeometry probe{};
                const RE::NiPoint3 direction=tipAxis*std::cos(tilt)+edgeAxis*((side?-1.0f:1.0f)*std::sin(tilt));
                probed=support(direction,probe);
                const auto offset=fromApi(probe.supportPointLocal)-tip;
                lateral[side]=std::abs(dot(offset,edgeAxis))*scale;back[side]=-dot(offset,tipAxis)*scale;
            }
            // Along a square end the tip's own support point is one of its corners, so the span is between the two probes'.
            const float span=lateral[0]+lateral[1];
            const bool narrow=span<=kPointShare*width,tapered=lateral[0]<=back[0]&&lateral[1]<=back[1];
            const bool pointed=probed&&width>0.0f&&(narrow||tapered);
            const float thickness=(&extent.x)[thinnest]*scale;
            const bool flat=width>0.0f&&thickness<=kFlatShare*width;
            spdlog::info("BLADE measured: slot={} form={:08X} source='{}' length={:.1f} width={:.1f} thickness={:.2f} tip span={:.2f} corners=({:.2f} side {:.2f} back, {:.2f} side {:.2f} back) pointed={} flat={}",
                slot,frame.form,sources[i].name,length,width,thickness,span,lateral[0],back[0],lateral[1],back[1],pointed,flat);
            // A club's bar or handle: neither a point nor a blade's section.
            if(!pointed&&!flat)continue;
            // The blade is the source reaching farthest past the grip; a pointed one wins a near tie.
            if(result.source!=ni::kInvalidBody&&length+(pointed?kPointPreference:0.0f)<=result.length+(result.pointed?kPointPreference:0.0f))continue;
            Measured m{};
            m.source=body;m.length=length;m.pointed=pointed;m.family=length<kSwordLength?Family::Knife:Family::ChineseSword;
            m.tipSource=tip;m.tipAxisSource=tipAxis;
            const auto flatAxis=cross(edgeAxis,tipAxis);
            m.bladeInSource.rotate.MakeIdentity();m.bladeInSource.translate={};m.bladeInSource.scale=1.0f;
            const RE::NiPoint3 rows[3]{edgeAxis,tipAxis,flatAxis};
            for(int r=0;r<3;++r)for(int c=0;c<3;++c)m.bladeInSource.rotate.entry[r][c]=(&rows[r].x)[c];
            for(int r=0;r<3;++r)along(minimum,maximum,rows[r],(&m.minimum.x)[r],(&m.maximum.x)[r]);
            m.minimum.y=(std::max)(m.minimum.y,dot(gripSource,tipAxis)+clearance/scale);
            if(m.minimum.y>=m.maximum.y)continue;
            result=m;
        }
        return result.source!=ni::kInvalidBody;
    }
}
