#pragma once
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

// Searches of one posed mesh's triangles: the triangle nearest a point, and
// where a segment crosses the mesh. A search answers exactly what a walk of
// the whole index list from its start answers (the first of equal answers is
// the lowest triangle index), but tests only the triangles near what it seeks:
// the triangles are boxed in runs of kRun along a search order, and a run
// whose box the search cannot reach is passed.
//
// The order is a mesh's own, made once from its stored positions (searchOrder):
// its triangles sorted along a Morton curve of their centres, so a run's
// triangles lie together on the body however it is posed. In the index list's
// own order such boxes pruned nothing: CBBE's 22454-triangle body left a
// drop's 6-unit chord about 1000 triangles to test either way, and 114 in
// this order. A mesh without one is searched in index order.
//
// P is any point with float x, y and z. No engine types: tests/SkinSearchTests.cpp
// holds these against the plain walk.
namespace scissors::skin_search {
    constexpr std::uint32_t kRun=16;
    struct Box {float low[3],high[3];};
    // world: the posed positions. indices: the drawn index list, three a
    // triangle; a triangle naming a vertex past `world` is never read.
    template<class P> struct Mesh {
        std::span<const P> world;std::span<const std::uint16_t> indices;std::uint32_t triangles{};std::span<const std::uint32_t> order;
        [[nodiscard]] std::uint32_t at(std::uint32_t place) const {return order.empty()?place:order[place];}
    };
    namespace detail {
        template<class P> P minus(const P& a,const P& b){return P{a.x-b.x,a.y-b.y,a.z-b.z};}
        template<class P> float dot(const P& a,const P& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        template<class P> P cross(const P& a,const P& b){return P{a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
    }

    // A stable radix sort of each triangle's Morton code, 10 bits an axis over
    // the stored positions' bounds: triangles of one code keep index order.
    template<class P> void searchOrder(std::span<const P> bind,std::span<const std::uint16_t> indices,std::vector<std::uint32_t>& order) {
        const std::size_t triangles=indices.size()/3,vertices=bind.size();
        order.resize(triangles);
        for(std::size_t t=0;t<triangles;++t)order[t]=static_cast<std::uint32_t>(t);
        if(!triangles||!vertices)return;
        P low=bind[0],high=bind[0];
        for(const auto& p:bind) {
            low=P{std::min(low.x,p.x),std::min(low.y,p.y),std::min(low.z,p.z)};
            high=P{std::max(high.x,p.x),std::max(high.y,p.y),std::max(high.z,p.z)};
        }
        // A third of the scale: the code is of the three corners' sum.
        const auto scale=[](float from,float to){return to>from?341.0f/(to-from):0.0f;};
        const float sx=scale(low.x,high.x),sy=scale(low.y,high.y),sz=scale(low.z,high.z);
        const auto spread=[](std::uint32_t v) {
            v=(v|(v<<16))&0x030000FFu;v=(v|(v<<8))&0x0300F00Fu;v=(v|(v<<4))&0x030C30C3u;return (v|(v<<2))&0x09249249u;
        };
        const auto cell=[](float v){return static_cast<std::uint32_t>(std::clamp(v,0.0f,1023.0f));};
        thread_local std::vector<std::uint32_t> codes,other;
        codes.resize(triangles);other.resize(triangles);
        for(std::size_t t=0;t<triangles;++t) {
            const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
            if(i0>=vertices||i1>=vertices||i2>=vertices){codes[t]=0;continue;}
            const auto &a=bind[i0],&b=bind[i1],&c=bind[i2];
            codes[t]=spread(cell((a.x+b.x+c.x-3.0f*low.x)*sx))|(spread(cell((a.y+b.y+c.y-3.0f*low.y)*sy))<<1)|(spread(cell((a.z+b.z+c.z-3.0f*low.z)*sz))<<2);
        }
        for(const std::uint32_t shift:{0u,10u,20u}) {
            std::array<std::uint32_t,1025> count{};
            for(const auto t:order)++count[((codes[t]>>shift)&1023u)+1];
            for(std::size_t i=0;i<1024;++i)count[i+1]+=count[i];
            for(const auto t:order)other[count[(codes[t]>>shift)&1023u]++]=t;
            order.swap(other);
        }
    }

    // The posed box of each run of kRun triangles in search order. A run with
    // no readable triangle has an empty box (low over high).
    template<class P> void boxRuns(const Mesh<P>& mesh,std::vector<Box>& boxes) {
        const std::size_t count=mesh.world.size();
        boxes.resize((mesh.triangles+kRun-1)/kRun);
        for(std::uint32_t run=0;run<boxes.size();++run) {
            Box box{{FLT_MAX,FLT_MAX,FLT_MAX},{-FLT_MAX,-FLT_MAX,-FLT_MAX}};
            for(std::uint32_t place=run*kRun,end=std::min(mesh.triangles,place+kRun);place<end;++place) {
                const std::uint32_t t=mesh.at(place);
                const auto i0=mesh.indices[t*3],i1=mesh.indices[t*3+1],i2=mesh.indices[t*3+2];
                if(i0>=count||i1>=count||i2>=count)continue;
                for(const auto i:{i0,i1,i2}) {
                    const float p[3]{mesh.world[i].x,mesh.world[i].y,mesh.world[i].z};
                    for(int a=0;a<3;++a){box.low[a]=std::min(box.low[a],p[a]);box.high[a]=std::max(box.high[a],p[a]);}
                }
            }
            boxes[run]=box;
        }
    }

    // Closest point of triangle abc to p (Ericson, Real-Time Collision
    // Detection 5.1.5) as barycentric weights.
    template<class P> P closestWeights(const P& p,const P& a,const P& b,const P& c) {
        using namespace detail;
        const auto ab=minus(b,a),ac=minus(c,a),ap=minus(p,a);
        const float d1=dot(ab,ap),d2=dot(ac,ap);
        if(d1<=0.0f&&d2<=0.0f)return P{1,0,0};
        const auto bp=minus(p,b);const float d3=dot(ab,bp),d4=dot(ac,bp);
        if(d3>=0.0f&&d4<=d3)return P{0,1,0};
        const float vc=d1*d4-d3*d2;
        if(vc<=0.0f&&d1>=0.0f&&d3<=0.0f){const float v=d1/(d1-d3);return P{1-v,v,0};}
        const auto cp=minus(p,c);const float d5=dot(ab,cp),d6=dot(ac,cp);
        if(d6>=0.0f&&d5<=d6)return P{0,0,1};
        const float vb=d5*d2-d1*d6;
        if(vb<=0.0f&&d2>=0.0f&&d6<=0.0f){const float w=d2/(d2-d6);return P{1-w,0,w};}
        const float va=d3*d6-d5*d4;
        if(va<=0.0f&&(d4-d3)>=0.0f&&(d5-d6)>=0.0f){const float w=(d4-d3)/((d4-d3)+(d5-d6));return P{0,1-w,w};}
        const float denominator=1.0f/(va+vb+vc);const float v=vb*denominator,w=vc*denominator;
        return P{1-v-w,v,w};
    }
    // The squared distance from `point` to triangle abc, with the weights of its nearest point.
    template<class P> float distanceTo(const P& point,const P& a,const P& b,const P& c,P& weights) {
        weights=closestWeights(point,a,b,c);
        const P q{a.x*weights.x+b.x*weights.y+c.x*weights.z,a.y*weights.x+b.y*weights.y+c.y*weights.z,a.z*weights.x+b.z*weights.y+c.z*weights.z};
        const auto d=detail::minus(q,point);
        return detail::dot(d,d);
    }

    // The triangle nearest `point`, nearer than `reach`: its squared distance,
    // index and the weights of its nearest point. No point of a run's
    // triangles is nearer than the run's box, nor of a triangle than its own,
    // so a box past the best so far is passed with the same answer.
    template<class P> struct Nearest {float distance2{};std::uint32_t triangle{};P weights{};};
    template<class P> bool nearest(const Mesh<P>& mesh,std::span<const Box> boxes,const P& point,float reach,Nearest<P>& out) {
        const auto gap=[](float p,float low,float high){return p<low?low-p:(p>high?p-high:0.0f);};
        const std::size_t count=mesh.world.size();
        float best=reach*reach;bool found=false;
        for(std::uint32_t run=0;run<boxes.size();++run) {
            const auto& box=boxes[run];
            const float bx=gap(point.x,box.low[0],box.high[0]),by=gap(point.y,box.low[1],box.high[1]),bz=gap(point.z,box.low[2],box.high[2]);
            if(bx*bx+by*by+bz*bz>best)continue;
            for(std::uint32_t place=run*kRun,end=std::min(mesh.triangles,place+kRun);place<end;++place) {
                const std::uint32_t t=mesh.at(place);
                const auto i0=mesh.indices[t*3],i1=mesh.indices[t*3+1],i2=mesh.indices[t*3+2];
                if(i0>=count||i1>=count||i2>=count)continue;
                const auto &a=mesh.world[i0],&b=mesh.world[i1],&c=mesh.world[i2];
                const float gx=gap(point.x,std::min({a.x,b.x,c.x}),std::max({a.x,b.x,c.x})),gy=gap(point.y,std::min({a.y,b.y,c.y}),std::max({a.y,b.y,c.y})),
                    gz=gap(point.z,std::min({a.z,b.z,c.z}),std::max({a.z,b.z,c.z}));
                if(gx*gx+gy*gy+gz*gz>best)continue;
                P weights{};
                const float distance=distanceTo(point,a,b,c,weights);
                if(distance<best||(found&&distance==best&&t<out.triangle)){best=distance;found=true;out=Nearest<P>{distance,t,weights};}
            }
        }
        return found;
    }

    // Where the segment from `start` along the unit `direction` for `length`
    // crosses triangle (p0, p0+e1, p0+e2), either face (Moller-Trumbore): the
    // distance along it and the crossing's weights of the second and third corner.
    struct Crossed {float distance{};std::uint32_t triangle{};float u{},v{};};
    template<class P> bool crossTriangle(const P& p0,const P& e1,const P& e2,const P& start,const P& direction,float length,Crossed& hit) {
        using namespace detail;
        const auto pv=cross(direction,e2);const float det=dot(e1,pv);
        if(std::abs(det)<1.0e-8f)return false;
        const float inverse=1.0f/det;const auto s=minus(start,p0);
        const float u=dot(s,pv)*inverse;if(u<0.0f||u>1.0f)return false;
        const auto q=cross(s,e1);const float v=dot(direction,q)*inverse;if(v<0.0f||u+v>1.0f)return false;
        const float distance=dot(e2,q)*inverse;if(distance<0.0f||distance>length)return false;
        hit.distance=distance;hit.u=u;hit.v=v;
        return true;
    }
    // A segment for the box test. meets: whether it passes within kBoxPad of
    // the box. The pad is far over the rounding of these products and of the
    // triangle test at any world coordinate, so no run with a triangle the
    // segment crosses is passed; an axis the segment moves along by less than
    // a millionth of its length is judged by its start alone.
    constexpr float kBoxPad=0.1f;
    struct Line {
        float start[3],inverse[3],length;bool level[3];
        template<class P> Line(const P& from,const P& direction,float reach):start{from.x,from.y,from.z},length(reach) {
            const float along[3]{direction.x,direction.y,direction.z};
            for(int a=0;a<3;++a){level[a]=std::abs(along[a])<1.0e-6f;inverse[a]=level[a]?0.0f:1.0f/along[a];}
        }
        [[nodiscard]] bool meets(const Box& box) const {
            if(box.low[0]>box.high[0])return false;
            float first=0.0f,last=length;
            for(int a=0;a<3;++a) {
                const float low=box.low[a]-kBoxPad,high=box.high[a]+kBoxPad;
                if(level[a]){if(start[a]<low||start[a]>high)return false;continue;}
                float t0=(low-start[a])*inverse[a],t1=(high-start[a])*inverse[a];
                if(t0>t1)std::swap(t0,t1);
                first=std::max(first,t0);last=std::min(last,t1);
                if(first>last)return false;
            }
            return true;
        }
    };
    // The mesh's nearest and farthest crossing of the segment, among the
    // triangles `accept(e1, e2)` (their two edges from the first corner) lets count.
    template<class P,class Accept> bool crossings(const Mesh<P>& mesh,std::span<const Box> boxes,const P& start,const P& direction,float length,
        Crossed& first,Crossed& last,Accept&& accept) {
        const std::size_t count=mesh.world.size();
        const Line line(start,direction,length);
        bool found=false;
        for(std::uint32_t run=0;run<boxes.size();++run) {
            if(!line.meets(boxes[run]))continue;
            for(std::uint32_t place=run*kRun,end=std::min(mesh.triangles,place+kRun);place<end;++place) {
                const std::uint32_t t=mesh.at(place);
                const auto i0=mesh.indices[t*3],i1=mesh.indices[t*3+1],i2=mesh.indices[t*3+2];
                if(i0>=count||i1>=count||i2>=count)continue;
                const auto& p0=mesh.world[i0];const auto e1=detail::minus(mesh.world[i1],p0),e2=detail::minus(mesh.world[i2],p0);
                Crossed hit{};hit.triangle=t;
                if(!crossTriangle(p0,e1,e2,start,direction,length,hit)||!accept(e1,e2))continue;
                if(!found||hit.distance<first.distance||(hit.distance==first.distance&&t<first.triangle))first=hit;
                if(!found||hit.distance>last.distance||(hit.distance==last.distance&&t<last.triangle))last=hit;
                found=true;
            }
        }
        return found;
    }
}
