#include "ShapeView.h"
#include <RE/Havok/hknpShape.h>
#include <RPS/Runtime/Memory.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <limits>

namespace scissors {
    namespace {
        // hknp layouts as ROCK's collider view decodes them (DebugBodyOverlay.cpp).
        constexpr std::uintptr_t kCapsuleVertexA=0x50,kCapsuleVertexB=0x60;
        constexpr std::uintptr_t kScaledInner=0x30,kScaledScale=0x40,kScaledTranslation=0x50;
        constexpr std::uintptr_t kCompoundSlots=0x60,kCompoundCount=0x68,kSlotStride=0x80;
        constexpr std::uintptr_t kSlotTransform=0x00,kSlotScale=0x40,kSlotShape=0x50,kSlotInactive=0x60;
        constexpr int kMaxDepth=4;
        constexpr std::int32_t kMaxCompoundChildren=64;
        // Hull faces are found by testing vertex triples, which grows as n^4;
        // larger hulls draw their bounds box instead.
        constexpr std::size_t kMaxHullVertices=48;
        constexpr std::size_t kMaxCachedHulls=128;
        constexpr float kPlaneEpsilon=0.0005f; // Havok units

        template<class T> bool read(std::uintptr_t address,T& value){return RPS::Runtime::Memory::read(reinterpret_cast<const void*>(address),value);}
        bool readVector(std::uintptr_t address,float (&value)[4]) {
            return RPS::Runtime::Memory::copyFrom(reinterpret_cast<const void*>(address),value,sizeof(value))&&
                std::isfinite(value[0])&&std::isfinite(value[1])&&std::isfinite(value[2]);
        }
        struct V {float x,y,z;};
        V sub(V a,V b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        V cross(V a,V b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
    }

    ShapeView::Vec ShapeView::world(const Affine& f,const Vec& p) const {
        const auto& c=f.column;
        return {(f.origin.x+c[0].x*p.x+c[1].x*p.y+c[2].x*p.z)*_havokToGame,
                (f.origin.y+c[0].y*p.x+c[1].y*p.y+c[2].y*p.z)*_havokToGame,
                (f.origin.z+c[0].z*p.x+c[1].z*p.y+c[2].z*p.z)*_havokToGame};
    }
    void ShapeView::line(const Affine& f,const Vec& a,const Vec& b,const Color& color,WorldDraw& draw) const {
        const auto start=world(f,a),end=world(f,b);
        WorldDraw::Line value{};
        value.start[0]=start.x;value.start[1]=start.y;value.start[2]=start.z;
        value.end[0]=end.x;value.end[1]=end.y;value.end[2]=end.z;
        std::copy(color.begin(),color.end(),value.color);
        draw.lines.push_back(value);
    }
    void ShapeView::sphere(const Affine& f,const Vec& center,float radius,const Color& color,WorldDraw& draw) const {
        // Non-uniform scale: the mean column length approximates the radius.
        const auto length=[](const Vec& v){return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);};
        const float scale=(length(f.column[0])+length(f.column[1])+length(f.column[2]))/3.0f;
        const auto c=world(f,center);
        WorldDraw::Sphere value{};
        value.center[0]=c.x;value.center[1]=c.y;value.center[2]=c.z;value.radius=radius*scale*_havokToGame;
        std::copy(color.begin(),color.end(),value.color);value.fill=rpsui::api::world_draw::Fill::Wire;
        draw.spheres.push_back(value);
    }

    const ShapeView::Hull* ShapeView::hull(std::uintptr_t address,const std::vector<Vec>& support,float radius) {
        for(const auto& cached:_hulls)if(cached.shape==address&&cached.support.size()==support.size()&&
            std::equal(support.begin(),support.end(),cached.support.begin(),[](const Vec& a,const Vec& b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}))
            return &cached;
        if(_hulls.size()==kMaxCachedHulls)_hulls.erase(_hulls.begin());
        Hull built{address,support,support,{}};
        // Convex radius: move each support vertex out from the centroid (ROCK's approximation).
        V centroid{};for(const auto& v:support){centroid.x+=v.x;centroid.y+=v.y;centroid.z+=v.z;}
        const float n=static_cast<float>(support.size());centroid={centroid.x/n,centroid.y/n,centroid.z/n};
        for(auto& v:built.inflated) {
            const V d=sub({v.x,v.y,v.z},centroid);const float l=std::sqrt(dot(d,d));
            if(radius>0&&l>1e-6f){v.x+=d.x/l*radius;v.y+=d.y/l*radius;v.z+=d.z/l*radius;}
        }
        // Face outlines: every supporting plane through three vertices; its
        // coplanar vertices sorted by angle form one polygon.
        const auto& points=support;const auto count=points.size();
        std::vector<std::pair<V,float>> planes;
        const auto addEdge=[&](std::uint16_t a,std::uint16_t b) {
            if(a>b)std::swap(a,b);
            if(std::find(built.edges.begin(),built.edges.end(),std::pair{a,b})==built.edges.end())built.edges.emplace_back(a,b);
        };
        for(std::size_t i=0;i+2<count;++i)for(std::size_t j=i+1;j+1<count;++j)for(std::size_t k=j+1;k<count;++k) {
            const V a{points[i].x,points[i].y,points[i].z};
            V normal=cross(sub({points[j].x,points[j].y,points[j].z},a),sub({points[k].x,points[k].y,points[k].z},a));
            const float length=std::sqrt(dot(normal,normal));if(length<1e-9f)continue;
            normal={normal.x/length,normal.y/length,normal.z/length};
            bool positive=false,negative=false;
            for(const auto& p:points){const float side=dot(sub({p.x,p.y,p.z},a),normal);positive|=side>kPlaneEpsilon;negative|=side<-kPlaneEpsilon;if(positive&&negative)break;}
            if(positive&&negative)continue;
            if(positive)normal={-normal.x,-normal.y,-normal.z};
            const float offset=dot(normal,a);
            if(std::any_of(planes.begin(),planes.end(),[&](const auto& plane){return dot(plane.first,normal)>0.999f&&std::abs(plane.second-offset)<=kPlaneEpsilon;}))continue;
            planes.emplace_back(normal,offset);built.planes.push_back({{normal.x,normal.y,normal.z},offset});
            std::vector<std::uint16_t> face;V center{};
            for(std::size_t p=0;p<count;++p)if(std::abs(dot(normal,{points[p].x,points[p].y,points[p].z})-offset)<=kPlaneEpsilon) {
                face.push_back(static_cast<std::uint16_t>(p));center.x+=points[p].x;center.y+=points[p].y;center.z+=points[p].z;
            }
            if(face.size()<3)continue;
            const float m=static_cast<float>(face.size());center={center.x/m,center.y/m,center.z/m};
            const V reference=std::abs(normal.z)<0.9f?V{0,0,1}:V{0,1,0};
            V tangent=cross(reference,normal);const float tl=std::sqrt(dot(tangent,tangent));tangent={tangent.x/tl,tangent.y/tl,tangent.z/tl};
            const V bitangent=cross(normal,tangent);
            std::sort(face.begin(),face.end(),[&](std::uint16_t l,std::uint16_t r) {
                const V dl=sub({points[l].x,points[l].y,points[l].z},center),dr=sub({points[r].x,points[r].y,points[r].z},center);
                return std::atan2(dot(dl,bitangent),dot(dl,tangent))<std::atan2(dot(dr,bitangent),dot(dr,tangent));
            });
            for(std::size_t e=0;e<face.size();++e)addEdge(face[e],face[(e+1)%face.size()]);
        }
        _hulls.push_back(std::move(built));
        return &_hulls.back();
    }

    bool ShapeView::shape(std::uintptr_t address,const Affine& f,const Color& color,WorldDraw& draw,int depth) {
        if(!address||depth>kMaxDepth)return false;
        auto* native=reinterpret_cast<RE::hknpShape*>(address);
        const auto type=static_cast<int>(native->GetType());
        float radius{};if(!read(address+offsetof(RE::hknpShape,convexRadius),radius)||!std::isfinite(radius)||radius<0)return false;
        switch(type) {
        case 0: case 1: case 4: {
            const int vertexCount=native->GetNumberOfSupportVertices();
            if(vertexCount<3||vertexCount>256)return false;
            alignas(16) std::array<float,256*4> buffer{};
            const auto* raw=reinterpret_cast<const float*>(native->GetSupportVertices(reinterpret_cast<RE::hkcdVertex*>(buffer.data()),vertexCount));
            if(!raw)return false;
            std::vector<Vec> support;support.reserve(static_cast<std::size_t>(vertexCount));
            for(int i=0;i<vertexCount;++i){const Vec v{raw[i*4],raw[i*4+1],raw[i*4+2]};if(!std::isfinite(v.x)||!std::isfinite(v.y)||!std::isfinite(v.z))return false;support.push_back(v);}
            if(type==4)support.resize(3);
            if(support.size()>kMaxHullVertices) {
                // Bounds box, orange: a proxy, not the hull itself.
                Vec lo{FLT_MAX,FLT_MAX,FLT_MAX},hi{-FLT_MAX,-FLT_MAX,-FLT_MAX};
                for(const auto& v:support){lo={(std::min)(lo.x,v.x-radius),(std::min)(lo.y,v.y-radius),(std::min)(lo.z,v.z-radius)};hi={(std::max)(hi.x,v.x+radius),(std::max)(hi.y,v.y+radius),(std::max)(hi.z,v.z+radius)};}
                constexpr Color orange{1.0f,0.55f,0.1f,0.9f};
                for(int a=0;a<8;++a)for(int axis=0;axis<3;++axis)if(!(a&(1<<axis))) {
                    const int b=a|(1<<axis);
                    line(f,{a&1?hi.x:lo.x,a&2?hi.y:lo.y,a&4?hi.z:lo.z},{b&1?hi.x:lo.x,b&2?hi.y:lo.y,b&4?hi.z:lo.z},orange,draw);
                }
                std::snprintf(_dimensions.data(),_dimensions.size(),"BOX %.1fx%.1fx%.1f",(hi.x-lo.x)*_havokToGame,(hi.y-lo.y)*_havokToGame,(hi.z-lo.z)*_havokToGame);
                return true;
            }
            const auto* cached=hull(address,support,radius);
            for(const auto& [a,b]:cached->edges)line(f,cached->inflated[a],cached->inflated[b],color,draw);
            std::snprintf(_dimensions.data(),_dimensions.size(),"HULL %zu",support.size());
            return true;
        }
        case 2:
            sphere(f,{},radius,color,draw);
            std::snprintf(_dimensions.data(),_dimensions.size(),"R %.1f",radius*_havokToGame);
            return true;
        case 3: {
            float a[4]{},b[4]{};
            if(!readVector(address+kCapsuleVertexA,a)||!readVector(address+kCapsuleVertexB,b))return false;
            const Vec start{a[0],a[1],a[2]},end{b[0],b[1],b[2]};
            sphere(f,start,radius,color,draw);sphere(f,end,radius,color,draw);
            const V axis=sub({end.x,end.y,end.z},{start.x,start.y,start.z});const float length=std::sqrt(dot(axis,axis));
            if(length>1e-6f) {
                const V u{axis.x/length,axis.y/length,axis.z/length};
                V side=cross(std::abs(u.z)<0.9f?V{0,0,1}:V{1,0,0},u);const float sl=std::sqrt(dot(side,side));side={side.x/sl,side.y/sl,side.z/sl};
                const V up=cross(u,side);
                for(const V o:{side,up,V{-side.x,-side.y,-side.z},V{-up.x,-up.y,-up.z}})
                    line(f,{start.x+o.x*radius,start.y+o.y*radius,start.z+o.z*radius},{end.x+o.x*radius,end.y+o.y*radius,end.z+o.z*radius},color,draw);
            }
            std::snprintf(_dimensions.data(),_dimensions.size(),"R %.1f L %.1f",radius*_havokToGame,(length+2*radius)*_havokToGame);
            return true;
        }
        case 7: case 8: {
            std::uintptr_t slots{};std::int32_t count{};
            if(!read(address+kCompoundSlots,slots)||!read(address+kCompoundCount,count)||!slots||count<=0||count>kMaxCompoundChildren)return false;
            bool any=false;
            for(std::int32_t i=0;i<count;++i) {
                const auto slot=slots+static_cast<std::uintptr_t>(i)*kSlotStride;
                std::uint8_t inactive{};std::uintptr_t child{};float m[16]{},s[4]{};
                if(!read(slot+kSlotInactive,inactive)||inactive||!read(slot+kSlotShape,child)||!child||
                    !RPS::Runtime::Memory::copyFrom(reinterpret_cast<const void*>(slot+kSlotTransform),m,sizeof(m))||!readVector(slot+kSlotScale,s))continue;
                // Child: hkTransform columns at 0/4/8, translation at 12; then its scale.
                Affine c{};
                for(int column=0;column<3;++column) {
                    const Vec local{m[column*4]*s[column],m[column*4+1]*s[column],m[column*4+2]*s[column]};
                    c.column[column]={f.column[0].x*local.x+f.column[1].x*local.y+f.column[2].x*local.z,
                        f.column[0].y*local.x+f.column[1].y*local.y+f.column[2].y*local.z,
                        f.column[0].z*local.x+f.column[1].z*local.y+f.column[2].z*local.z};
                }
                const Vec t{m[12],m[13],m[14]};
                c.origin={f.origin.x+f.column[0].x*t.x+f.column[1].x*t.y+f.column[2].x*t.z,
                    f.origin.y+f.column[0].y*t.x+f.column[1].y*t.y+f.column[2].y*t.z,
                    f.origin.z+f.column[0].z*t.x+f.column[1].z*t.y+f.column[2].z*t.z};
                any|=shape(child,c,color,draw,depth+1);
            }
            if(any)std::snprintf(_dimensions.data(),_dimensions.size(),"COMPOUND %d",count);
            return any;
        }
        case 11: {
            std::uintptr_t inner{};float s[4]{},t[4]{};
            if(!read(address+kScaledInner,inner)||!readVector(address+kScaledScale,s)||!readVector(address+kScaledTranslation,t))return false;
            Affine c=f;
            for(int column=0;column<3;++column){c.column[column].x*=s[column];c.column[column].y*=s[column];c.column[column].z*=s[column];}
            c.origin={f.origin.x+f.column[0].x*t[0]+f.column[1].x*t[1]+f.column[2].x*t[2],
                f.origin.y+f.column[0].y*t[0]+f.column[1].y*t[1]+f.column[2].y*t[2],
                f.origin.z+f.column[0].z*t[0]+f.column[1].z*t[1]+f.column[2].z*t[2]};
            return shape(inner,c,color,draw,depth+1);
        }
        default:
            return false;
        }
    }

    namespace {
        // The shape-local point of a world point: solves columns * q = point - origin.
        bool toLocal(const float (&m)[3][3],const float (&origin)[3],const float (&point)[3],float (&out)[3]) {
            const auto determinant=[](const float (&n)[3][3]) {
                return n[0][0]*(n[1][1]*n[2][2]-n[2][1]*n[1][2])-n[1][0]*(n[0][1]*n[2][2]-n[2][1]*n[0][2])+n[2][0]*(n[0][1]*n[1][2]-n[1][1]*n[0][2]);
            };
            const float det=determinant(m);
            if(!std::isfinite(det)||std::abs(det)<1e-12f)return false;
            const float d[3]{point[0]-origin[0],point[1]-origin[1],point[2]-origin[2]};
            for(int c=0;c<3;++c) {
                float n[3][3];
                for(int i=0;i<3;++i)for(int r=0;r<3;++r)n[i][r]=i==c?d[r]:m[i][r];
                out[c]=determinant(n)/det;
            }
            return std::isfinite(out[0])&&std::isfinite(out[1])&&std::isfinite(out[2]);
        }
        ShapeView::Affine childFrame(const ShapeView::Affine& f,const float (&m)[16],const float (&s)[4]) {
            ShapeView::Affine c{};
            for(int column=0;column<3;++column) {
                const float lx=m[column*4]*s[column],ly=m[column*4+1]*s[column],lz=m[column*4+2]*s[column];
                c.column[column]={f.column[0].x*lx+f.column[1].x*ly+f.column[2].x*lz,
                    f.column[0].y*lx+f.column[1].y*ly+f.column[2].y*lz,f.column[0].z*lx+f.column[1].z*ly+f.column[2].z*lz};
            }
            c.origin={f.origin.x+f.column[0].x*m[12]+f.column[1].x*m[13]+f.column[2].x*m[14],
                f.origin.y+f.column[0].y*m[12]+f.column[1].y*m[13]+f.column[2].y*m[14],
                f.origin.z+f.column[0].z*m[12]+f.column[1].z*m[13]+f.column[2].z*m[14]};
            return c;
        }
    }
    bool ShapeView::inside(std::uintptr_t address,const Affine& f,const Vec& p,int depth) {
        if(!address||depth>kMaxDepth)return false;
        auto* native=reinterpret_cast<RE::hknpShape*>(address);
        const auto type=static_cast<int>(native->GetType());
        float radius{};if(!read(address+offsetof(RE::hknpShape,convexRadius),radius)||!std::isfinite(radius)||radius<0)return false;
        if(type==7||type==8) {
            std::uintptr_t slots{};std::int32_t count{};
            if(!read(address+kCompoundSlots,slots)||!read(address+kCompoundCount,count)||!slots||count<=0||count>kMaxCompoundChildren)return false;
            for(std::int32_t i=0;i<count;++i) {
                const auto slot=slots+static_cast<std::uintptr_t>(i)*kSlotStride;
                std::uint8_t inactive{};std::uintptr_t child{};float m[16]{},s[4]{};
                if(!read(slot+kSlotInactive,inactive)||inactive||!read(slot+kSlotShape,child)||!child||
                    !RPS::Runtime::Memory::copyFrom(reinterpret_cast<const void*>(slot+kSlotTransform),m,sizeof(m))||!readVector(slot+kSlotScale,s))continue;
                if(inside(child,childFrame(f,m,s),p,depth+1))return true;
            }
            return false;
        }
        if(type==11) {
            std::uintptr_t inner{};float s[4]{},t[4]{};
            if(!read(address+kScaledInner,inner)||!readVector(address+kScaledScale,s)||!readVector(address+kScaledTranslation,t))return false;
            Affine c=f;
            for(int column=0;column<3;++column){c.column[column].x*=s[column];c.column[column].y*=s[column];c.column[column].z*=s[column];}
            c.origin={f.origin.x+f.column[0].x*t[0]+f.column[1].x*t[1]+f.column[2].x*t[2],
                f.origin.y+f.column[0].y*t[0]+f.column[1].y*t[1]+f.column[2].y*t[2],f.origin.z+f.column[0].z*t[0]+f.column[1].z*t[1]+f.column[2].z*t[2]};
            return inside(inner,c,p,depth+1);
        }
        const float m[3][3]{{f.column[0].x,f.column[0].y,f.column[0].z},{f.column[1].x,f.column[1].y,f.column[1].z},{f.column[2].x,f.column[2].y,f.column[2].z}};
        const float origin[3]{f.origin.x,f.origin.y,f.origin.z},point[3]{p.x,p.y,p.z};
        float q[3]{};
        if(!toLocal(m,origin,point,q))return false;
        switch(type) {
        case 0: case 1: {
            const int vertexCount=native->GetNumberOfSupportVertices();
            if(vertexCount<4||vertexCount>static_cast<int>(kMaxHullVertices))return false;
            alignas(16) std::array<float,256*4> buffer{};
            const auto* raw=reinterpret_cast<const float*>(native->GetSupportVertices(reinterpret_cast<RE::hkcdVertex*>(buffer.data()),vertexCount));
            if(!raw)return false;
            std::vector<Vec> support;support.reserve(static_cast<std::size_t>(vertexCount));
            for(int i=0;i<vertexCount;++i){const Vec v{raw[i*4],raw[i*4+1],raw[i*4+2]};if(!std::isfinite(v.x)||!std::isfinite(v.y)||!std::isfinite(v.z))return false;support.push_back(v);}
            const auto* cached=hull(address,support,radius);
            if(cached->planes.size()<4)return false;
            // Inside every face plane pushed out by the convex radius.
            for(const auto& [normal,offset]:cached->planes)if(normal.x*q[0]+normal.y*q[1]+normal.z*q[2]-offset>radius)return false;
            return true;
        }
        case 2: return q[0]*q[0]+q[1]*q[1]+q[2]*q[2]<=radius*radius;
        case 3: {
            float a[4]{},b[4]{};
            if(!readVector(address+kCapsuleVertexA,a)||!readVector(address+kCapsuleVertexB,b))return false;
            const V axis{b[0]-a[0],b[1]-a[1],b[2]-a[2]},rel{q[0]-a[0],q[1]-a[1],q[2]-a[2]};
            const float lengthSquared=dot(axis,axis);
            const float t=lengthSquared>1e-12f?std::clamp(dot(rel,axis)/lengthSquared,0.0f,1.0f):0.0f;
            const V offset{rel.x-axis.x*t,rel.y-axis.y*t,rel.z-axis.z*t};
            return dot(offset,offset)<=radius*radius;
        }
        default:
            return false;
        }
    }
    bool ShapeView::contains(const havok::Runtime& runtime,const havok::BodySample& body,const RE::NiPoint3& pointGame) {
        const float toHavok=runtime.gameToHavok();
        if(!body.valid||!std::isfinite(toHavok)||toHavok<=0||!std::isfinite(pointGame.x)||!std::isfinite(pointGame.y)||!std::isfinite(pointGame.z))return false;
        Affine frame{};
        frame.column[0]={body.raw.column0.x,body.raw.column0.y,body.raw.column0.z};
        frame.column[1]={body.raw.column1.x,body.raw.column1.y,body.raw.column1.z};
        frame.column[2]={body.raw.column2.x,body.raw.column2.y,body.raw.column2.z};
        frame.origin={body.raw.translation.x,body.raw.translation.y,body.raw.translation.z};
        return inside(body.identity.shape,frame,{pointGame.x*toHavok,pointGame.y*toHavok,pointGame.z*toHavok},0);
    }

    bool ShapeView::add(const havok::Runtime& runtime,const havok::BodySample& body,const Color& color,WorldDraw& draw) {
        _havokToGame=runtime.havokToGame();_dimensions[0]='\0';
        Affine frame{};
        frame.column[0]={body.raw.column0.x,body.raw.column0.y,body.raw.column0.z};
        frame.column[1]={body.raw.column1.x,body.raw.column1.y,body.raw.column1.z};
        frame.column[2]={body.raw.column2.x,body.raw.column2.y,body.raw.column2.z};
        frame.origin={body.raw.translation.x,body.raw.translation.y,body.raw.translation.z};
        if(shape(body.identity.shape,frame,color,draw,0))return true;
        // Unsupported geometry: a red marker at the body origin.
        constexpr Color red{1.0f,0.1f,0.1f,0.9f};
        sphere(frame,{},2.0f/_havokToGame,red,draw);
        std::snprintf(_dimensions.data(),_dimensions.size(),"UNSUPPORTED");
        return false;
    }
}
