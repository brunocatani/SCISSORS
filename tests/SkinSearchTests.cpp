// The boxed skin searches (src/SkinSearch.h) against a plain walk of every
// triangle from the start of the index list, which is what they replace: the
// same triangle, distance and weights, bit for bit, on a mesh whose index
// order is scattered, that holds triangles twice (equal answers) and
// triangles naming vertices it does not have, posed far from the origin.
#include "SkinSearch.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <random>
#include <vector>

using namespace scissors::skin_search;

namespace {
    struct V {float x,y,z;};
    int failures=0;
    void check(bool ok,const char* what,int line) {
        if(!ok){++failures;if(failures<=20)std::printf("FAILED line %d: %s\n",line,what);}
    }
#define CHECK(condition) check((condition),#condition,__LINE__)
    bool same(float a,float b){return std::memcmp(&a,&b,sizeof(a))==0;}
    bool same(const V& a,const V& b){return same(a.x,b.x)&&same(a.y,b.y)&&same(a.z,b.z);}

    struct Body {std::vector<V> bind,world;std::vector<std::uint16_t> indices;std::uint32_t triangles{};};
    // A lumpy closed tube about 120 units tall, as a body is: 96 x 64 vertices.
    Body makeBody(std::mt19937& random) {
        constexpr int kRings=96,kAround=64;
        Body body;
        for(int r=0;r<kRings;++r)for(int a=0;a<kAround;++a) {
            const float height=120.0f*static_cast<float>(r)/(kRings-1),angle=6.2831853f*static_cast<float>(a)/kAround;
            const float radius=9.0f+4.0f*std::sin(height*0.11f)+1.5f*std::sin(angle*3.0f+height*0.3f);
            body.bind.push_back({radius*std::cos(angle),radius*std::sin(angle),height});
        }
        std::vector<std::array<std::uint16_t,3>> faces;
        for(int r=0;r+1<kRings;++r)for(int a=0;a<kAround;++a) {
            const auto at=[&](int ring,int around){return static_cast<std::uint16_t>(ring*kAround+around%kAround);};
            faces.push_back({at(r,a),at(r,a+1),at(r+1,a)});
            faces.push_back({at(r,a+1),at(r+1,a+1),at(r+1,a)});
        }
        // Some triangles twice, and some that name a vertex the mesh does not have.
        for(int i=0;i<400;++i)faces.push_back(faces[random()%faces.size()]);
        for(int i=0;i<50;++i)faces.push_back({static_cast<std::uint16_t>(random()%body.bind.size()),static_cast<std::uint16_t>(60000),static_cast<std::uint16_t>(random()%body.bind.size())});
        std::shuffle(faces.begin(),faces.end(),random);
        for(const auto& f:faces)body.indices.insert(body.indices.end(),f.begin(),f.end());
        body.triangles=static_cast<std::uint32_t>(faces.size());
        // Posed: bent forward with height, turned and carried far from the origin.
        for(const auto& p:body.bind) {
            const float bend=p.z*0.004f,c=std::cos(bend),s=std::sin(bend);
            const V bent{p.x,p.y*c-p.z*s,p.y*s+p.z*c};
            body.world.push_back({81234.5f+0.8f*bent.x-0.6f*bent.y,-40321.25f+0.6f*bent.x+0.8f*bent.y,5120.75f+bent.z});
        }
        return body;
    }

    // The walks the searches replace.
    bool walkNearest(const Mesh<V>& mesh,const V& point,float reach,Nearest<V>& out) {
        float best=reach*reach;bool found=false;
        for(std::uint32_t t=0;t<mesh.triangles;++t) {
            const auto i0=mesh.indices[t*3],i1=mesh.indices[t*3+1],i2=mesh.indices[t*3+2];
            if(i0>=mesh.world.size()||i1>=mesh.world.size()||i2>=mesh.world.size())continue;
            V weights{};
            const float distance=distanceTo(point,mesh.world[i0],mesh.world[i1],mesh.world[i2],weights);
            if(distance<best){best=distance;found=true;out={distance,t,weights};}
        }
        return found;
    }
    template<class Accept> bool walkCrossings(const Mesh<V>& mesh,const V& start,const V& direction,float length,Crossed& first,Crossed& last,Accept&& accept) {
        bool found=false;
        for(std::uint32_t t=0;t<mesh.triangles;++t) {
            const auto i0=mesh.indices[t*3],i1=mesh.indices[t*3+1],i2=mesh.indices[t*3+2];
            if(i0>=mesh.world.size()||i1>=mesh.world.size()||i2>=mesh.world.size())continue;
            const auto& p0=mesh.world[i0];
            const V e1{mesh.world[i1].x-p0.x,mesh.world[i1].y-p0.y,mesh.world[i1].z-p0.z},e2{mesh.world[i2].x-p0.x,mesh.world[i2].y-p0.y,mesh.world[i2].z-p0.z};
            Crossed hit{};hit.triangle=t;
            if(!crossTriangle(p0,e1,e2,start,direction,length,hit)||!accept(e1,e2))continue;
            if(!found||hit.distance<first.distance)first=hit;
            if(!found||hit.distance>last.distance)last=hit;
            found=true;
        }
        return found;
    }
    bool same(const Crossed& a,const Crossed& b){return a.triangle==b.triangle&&same(a.distance,b.distance)&&same(a.u,b.u)&&same(a.v,b.v);}

    struct Tally {std::uint64_t nearestFound{},crossed{},runsMet{},runsAsked{};};
    void compare(const Body& body,const Mesh<V>& mesh,std::mt19937& random,Tally& tally) {
        std::vector<Box> boxes;
        boxRuns(mesh,boxes);
        std::uniform_real_distribution<float> unit(-1.0f,1.0f);
        const auto direction=[&] {
            for(;;) {
                const V d{unit(random),unit(random),unit(random)};
                const float l=std::sqrt(d.x*d.x+d.y*d.y+d.z*d.z);
                if(l>0.1f&&l<=1.0f)return V{d.x/l,d.y/l,d.z/l};
            }
        };
        const auto onSkin=[&]{return body.world[random()%body.world.size()];};
        const auto all=[](const V&,const V&){return true;};
        const auto some=[](const V& e1,const V& e2){return e1.x*e2.y-e1.y*e2.x>0.0f;};
        for(int i=0;i<3000;++i) {
            // A point up to 5 units off the skin, or now and then far from it.
            const V at=onSkin(),off=direction();
            const float away=i%10==0?40.0f:5.0f*std::fabs(unit(random));
            const V point{at.x+off.x*away,at.y+off.y*away,at.z+off.z*away};
            for(const float reach:{0.5f,3.0f,6.0f}) {
                Nearest<V> walked{},searched{};
                const bool expected=walkNearest(mesh,point,reach,walked);
                CHECK(nearest(mesh,std::span<const Box>(boxes),point,reach,searched)==expected);
                if(expected) {
                    ++tally.nearestFound;
                    CHECK(searched.triangle==walked.triangle);CHECK(same(searched.distance2,walked.distance2));CHECK(same(searched.weights,walked.weights));
                }
            }
            // A line through the body, a short chord beside the skin, and a line along an axis.
            V start{},along{};float length{};
            if(i%3==0){along=direction();start={at.x-along.x*45.0f,at.y-along.y*45.0f,at.z-along.z*45.0f};length=90.0f;}
            else if(i%3==1){along=direction();start=point;length=6.0f;}
            else {along=i%2?V{0.0f,0.0f,1.0f}:V{1.0f,0.0f,0.0f};start={at.x-along.x*30.0f,at.y-along.y*30.0f,at.z-along.z*30.0f};length=60.0f;}
            for(int filtered=0;filtered<2;++filtered) {
                Crossed walkedFirst{},walkedLast{},first{},last{};
                const bool expected=filtered?walkCrossings(mesh,start,along,length,walkedFirst,walkedLast,some):walkCrossings(mesh,start,along,length,walkedFirst,walkedLast,all);
                const bool found=filtered?crossings(mesh,std::span<const Box>(boxes),start,along,length,first,last,some):crossings(mesh,std::span<const Box>(boxes),start,along,length,first,last,all);
                CHECK(found==expected);
                if(expected){++tally.crossed;CHECK(same(first,walkedFirst));CHECK(same(last,walkedLast));}
            }
            if(i%3==1) {
                const Line line(start,along,length);
                for(const auto& box:boxes)tally.runsMet+=line.meets(box)?1:0;
                tally.runsAsked+=boxes.size();
            }
        }
    }
}

int main() {
    std::mt19937 random(7u);
    const Body body=makeBody(random);
    std::vector<std::uint32_t> order;
    searchOrder<V>(body.bind,body.indices,order);
    // A permutation of every triangle.
    std::vector<std::uint32_t> sorted=order;
    std::sort(sorted.begin(),sorted.end());
    CHECK(sorted.size()==body.triangles);
    for(std::uint32_t t=0;t<sorted.size();++t)CHECK(sorted[t]==t);

    Tally ordered{},plain{};
    compare(body,Mesh<V>{body.world,body.indices,body.triangles,order},random,ordered);
    compare(body,Mesh<V>{body.world,body.indices,body.triangles,{}},random,plain);
    // The comparisons above compared something.
    CHECK(ordered.nearestFound>3000);CHECK(ordered.crossed>2000);CHECK(plain.nearestFound>3000);CHECK(plain.crossed>2000);
    // The search order is what makes the boxes worth having: a short chord
    // meets a small part of its runs, and far fewer than in a scattered order.
    const double met=static_cast<double>(ordered.runsMet)/static_cast<double>(ordered.runsAsked);
    const double scattered=static_cast<double>(plain.runsMet)/static_cast<double>(plain.runsAsked);
    std::printf("chord meets %.2f%% of runs in search order, %.2f%% in a scattered order\n",met*100.0,scattered*100.0);
    CHECK(met<0.05);CHECK(met*5.0<scattered);
    if(failures){std::printf("%d checks failed\n",failures);return 1;}
    std::printf("skin searches match the plain walk\n");
    return 0;
}
