#include "BodyRuns.h"
#include "Decals.h"
#include "Profile.h"
#include "SurfacePaint.h"
#include <RE/Bethesda/Actor.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>
#include <spdlog/spdlog.h>

namespace scissors::body_runs {
    namespace {
        using P=RE::NiPoint3;
        P add(const P& a,const P& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        P sub(const P& a,const P& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        P mul(const P& a,float s){return {a.x*s,a.y*s,a.z*s};}
        float dot(const P& a,const P& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        P cross(const P& a,const P& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float length(const P& a){return std::sqrt(dot(a,a));}
        float& component(P& p,int i){return i==0?p.x:(i==1?p.y:p.z);}
        float component(const P& p,int i){return i==0?p.x:(i==1?p.y:p.z);}
        P blend(const P& a,const P& b,const P& c,const P& w){return add(add(mul(a,w.x),mul(b,w.y)),mul(c,w.z));}
        // Barycentric weights of q in the plane of abc.
        P weightsOf(const P& q,const P& a,const P& b,const P& c) {
            const P v0=sub(b,a),v1=sub(c,a),v2=sub(q,a);
            const float d00=dot(v0,v0),d01=dot(v0,v1),d11=dot(v1,v1),d20=dot(v2,v0),d21=dot(v2,v1);
            const float denominator=d00*d11-d01*d01;
            if(std::fabs(denominator)<1e-12f)return {1.0f,0.0f,0.0f};
            const float v=(d11*d20-d01*d21)/denominator,w=(d00*d21-d01*d20)/denominator;
            return {1.0f-v-w,v,w};
        }

        // ---- Tuning (TTWVR doc 06 where it gives numbers) ----
        constexpr float kStartReach=6.0f;          // skin within this of the wound takes the run
        constexpr float kSpeed=7.0f;               // game units per second on steep skin
        constexpr float kStopSlope=0.08f,kSlowSlope=0.3f,kFacesUp=-0.3f;
        constexpr float kAgeExponent=1.5f;         // speed falls as (1 - age/lifetime)^k
        constexpr float kLifeMin=4.0f,kLifeMax=7.0f;
        constexpr float kRadiusThin=0.2f,kRadiusFull=0.42f; // trail half-width, game units
        constexpr float kStrengthThin=0.65f,kStrengthFull=1.0f;
        constexpr float kPoolGrowth=2.5f;          // a run that pools leaves a blob this many widths wide
        constexpr float kMarkLongest=3.0f,kMarkBendCos=0.985f; // a new trail mark after 3 units or a 10 degree bend
        constexpr int kMaxCrossings=12;            // edges one run may cross in one frame
        constexpr std::size_t kMaxRuns=24;
        // How a run flows on its shape's surface (surface_paint::SurfaceClass,
        // in its order): speed and the volume a unit of travel spends, and its
        // trail's width and strength, each a factor of the skin's. Cloth drinks
        // the run: it creeps, spends its volume two and a half times as fast
        // (about 40% of the skin's length) and leaves a wider, fainter trail,
        // which the marks shader then wicks wider still. On a hard surface the
        // blood beads: faster, keeping its volume longer, a thin trail.
        struct Flow {float speed,spend,radius,strength;};
        constexpr std::array<Flow,3> kFlows{{{1.0f,1.0f,1.0f,1.0f},{0.6f,2.5f,1.25f,0.55f},{1.3f,0.8f,0.7f,1.0f}}};

        // ---- Shape topology: each triangle's neighbour across each edge ----
        // Vertices are welded by bind position (UV seams split them), so a
        // run crosses seams. flip: the triangle's winding faces into the body
        // (judged against the stored normals in bind space).
        struct Topology {
            const void* shape{};std::size_t indices{},vertices{};std::uint64_t used{};
            std::vector<std::uint32_t> welded;std::vector<std::int32_t> neighbour;std::vector<std::uint8_t> flip;
        };
        // One for every shape a run can be on at once: with fewer, runs on more
        // shapes than slots evicted each other every frame, and a miss sorts
        // every vertex and edge of the shape.
        std::array<Topology,kMaxRuns> topologies{};
        std::uint64_t topologyClock{};
        void build(Topology& t,const decals::PosedShape& posed) {
            const std::size_t vertices=posed.bind.size(),triangles=posed.indices.size()/3;
            struct Key {std::int64_t x,y,z;std::uint32_t vertex;};
            std::vector<Key> keys(vertices);
            for(std::size_t i=0;i<vertices;++i) {
                const auto& b=posed.bind[i];
                keys[i]={std::llround(b.x*100.0f),std::llround(b.y*100.0f),std::llround(b.z*100.0f),static_cast<std::uint32_t>(i)};
            }
            std::sort(keys.begin(),keys.end(),[](const Key& a,const Key& b){return std::tie(a.x,a.y,a.z)<std::tie(b.x,b.y,b.z);});
            t.welded.assign(vertices,0);
            std::uint32_t id=0;
            for(std::size_t i=0;i<vertices;++i) {
                if(i&&std::tie(keys[i].x,keys[i].y,keys[i].z)!=std::tie(keys[i-1].x,keys[i-1].y,keys[i-1].z))++id;
                t.welded[keys[i].vertex]=id;
            }
            t.flip.assign(triangles,0);
            std::vector<std::pair<std::uint64_t,std::uint32_t>> edges;edges.reserve(triangles*3);
            for(std::size_t tri=0;tri<triangles;++tri) {
                const std::uint16_t* v=&posed.indices[tri*3];
                if(v[0]>=vertices||v[1]>=vertices||v[2]>=vertices)continue;
                if(!posed.normals.empty()) {
                    const P facing=cross(sub(posed.bind[v[1]],posed.bind[v[0]]),sub(posed.bind[v[2]],posed.bind[v[0]]));
                    const P stored=add(add(posed.normals[v[0]],posed.normals[v[1]]),posed.normals[v[2]]);
                    t.flip[tri]=dot(facing,stored)<0.0f?1:0;
                }
                for(std::uint32_t e=0;e<3;++e) {
                    const std::uint32_t a=t.welded[v[(e+1)%3]],b=t.welded[v[(e+2)%3]];
                    if(a==b)continue;
                    edges.emplace_back((static_cast<std::uint64_t>(std::min(a,b))<<32)|std::max(a,b),static_cast<std::uint32_t>(tri*3+e));
                }
            }
            std::sort(edges.begin(),edges.end());
            t.neighbour.assign(triangles*3,-1);
            for(std::size_t i=0;i+1<edges.size();) {
                std::size_t j=i+1;
                while(j<edges.size()&&edges[j].first==edges[i].first)++j;
                // Two triangles share a manifold edge; on a non-manifold edge the first two pair.
                if(j-i>=2) {
                    t.neighbour[edges[i].second]=static_cast<std::int32_t>(edges[i+1].second/3);
                    t.neighbour[edges[i+1].second]=static_cast<std::int32_t>(edges[i].second/3);
                }
                i=j;
            }
        }
        const Topology& topologyFor(const void* shape,const decals::PosedShape& posed) {
            for(auto& t:topologies)if(t.shape==shape&&t.indices==posed.indices.size()&&t.vertices==posed.bind.size()){t.used=++topologyClock;return t;}
            Topology* slot=&topologies[0];
            for(auto& t:topologies)if(t.used<slot->used)slot=&t;
            slot->shape=shape;slot->indices=posed.indices.size();slot->vertices=posed.bind.size();slot->used=++topologyClock;
            build(*slot,posed);
            return *slot;
        }

        // ---- Runs ----
        enum class End {Level,Hollow,Fell,Edge,TimeUp,Spent,Gone,Unreadable,Flat,Count};
        constexpr std::array<const char*,static_cast<std::size_t>(End::Count)> kEndNames{
            "level","hollow","fell","edge","timeUp","spent","gone","unreadable","flat"};
        struct Run {
            bool alive{};std::uint32_t victim{};RE::NiPointer<RE::NiAVObject> shape;
            std::uint32_t triangle{};P weights{};int entryEdge{-1};
            float volume{},full{},age{},life{},seed{};
            surface_paint::Mark open{};P openStart{},openDirection{},head{};bool directed{};
            // On a FaceGen part hair can lie over the trail: the trail's copy
            // on it (surface_paint::hairTrail), the head in world space and the
            // skin's outward normal there.
            bool onHead{};surface_paint::HairTrail hairOpen{};P world{},outward{};
            Flow flow{kFlows[0]};   // by its shape's surface class
        };
        std::array<Run,kMaxRuns> runs{};
        std::uint64_t started{},refused{},walked{},crossings{};
        std::array<std::uint64_t,kFlows.size()> startedOn{};   // runs started, by surface class
        std::array<std::uint64_t,static_cast<std::size_t>(End::Count)> ended{};
        double slowestMs{};
        // The hair's share of the report's time: frames a run spent on a head
        // and what laying its trail on the hair over it cost (ticks).
        std::uint64_t headFrames{};std::int64_t hairTicks{};
        std::uint64_t lastReport{};

        float fraction(const Run& r){return r.full>0.0f?std::clamp(r.volume/r.full,0.0f,1.0f):0.0f;}
        float radiusOf(const Run& r){return (kRadiusThin+(kRadiusFull-kRadiusThin)*fraction(r))*r.flow.radius;}
        float strengthOf(const Run& r){return (kStrengthThin+(kStrengthFull-kStrengthThin)*fraction(r))*r.flow.strength;}
        RE::Actor* actorOf(std::uint32_t form) {
            auto* object=RE::TESForm::GetFormByID(form);auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&!actor->IsDeleted()&&actor->Get3D()?actor:nullptr;
        }
        P bindHead(const Run& r,const decals::PosedShape& posed) {
            const std::uint16_t* v=&posed.indices[r.triangle*3];
            return blend(posed.bind[v[0]],posed.bind[v[1]],posed.bind[v[2]],r.weights);
        }
        P worldHead(const Run& r,const decals::PosedShape& posed) {
            const std::uint16_t* v=&posed.indices[r.triangle*3];
            return blend(posed.world[v[0]],posed.world[v[1]],posed.world[v[2]],r.weights);
        }
        // The skin's outward normal at the run's triangle, as posed now.
        P outwardOf(const Run& r,const decals::PosedShape& posed,const Topology& topology) {
            const std::uint16_t* v=&posed.indices[r.triangle*3];
            if(v[0]>=posed.world.size()||v[1]>=posed.world.size()||v[2]>=posed.world.size())return {};
            const P n=cross(sub(posed.world[v[1]],posed.world[v[0]]),sub(posed.world[v[2]],posed.world[v[0]]));
            const float l=length(n);
            return l>1e-6f?mul(n,(topology.flip[r.triangle]?-1.0f:1.0f)/l):P{};
        }
        // The trail: the open mark stretches to the head until it is long or
        // the run bends, then a new mark starts where the head was.
        void paintTrail(Run& r,RE::Actor& actor,const P& next,const P& worldNext,const P& outward) {
            const P span=sub(next,r.openStart);const float reach=length(span);
            if(!r.directed&&reach>0.3f){r.openDirection=mul(span,1.0f/reach);r.directed=true;}
            const bool bent=r.directed&&reach>0.3f&&dot(mul(span,1.0f/reach),r.openDirection)<kMarkBendCos;
            const bool fresh=reach>kMarkLongest||bent;
            if(fresh) {
                r.open=surface_paint::mark(actor,r.shape.get(),r.head,next,radiusOf(r),strengthOf(r));
                r.openStart=r.head;r.directed=false;
            }
            else surface_paint::extend(r.open,next,strengthOf(r));
            if(r.onHead) {
                if(fresh)r.hairOpen={};
                LARGE_INTEGER begin{},end{};QueryPerformanceCounter(&begin);
                surface_paint::hairTrail(actor,r.hairOpen,r.world,worldNext,outward,radiusOf(r),strengthOf(r));
                QueryPerformanceCounter(&end);hairTicks+=end.QuadPart-begin.QuadPart;++headFrames;
            }
            r.head=next;r.world=worldNext;r.outward=outward;
        }
        void finish(Run& r,End why,RE::Actor* actor) {
            if(actor&&(why==End::Level||why==End::Hollow)) {
                surface_paint::mark(*actor,r.shape.get(),r.head,r.head,radiusOf(r)*kPoolGrowth,strengthOf(r));
                if(r.onHead){surface_paint::HairTrail pool{};surface_paint::hairTrail(*actor,pool,r.world,r.world,r.outward,radiusOf(r)*kPoolGrowth,strengthOf(r));}
            }
            ++ended[static_cast<std::size_t>(why)];
            r=Run{};
        }
        // One frame of one run (doc 06 steps 1-8). Returns how it ended, or Count while it runs on.
        End walk(Run& r,const decals::PosedShape& posed,const Topology& topology,float dt,P& fellAt) {
            const std::size_t triangles=posed.indices.size()/3;
            r.age+=dt;
            if(r.age>=r.life)return End::TimeUp;
            float remaining=-1.0f;
            for(int crossing=0;crossing<=kMaxCrossings;++crossing) {
                if(r.triangle>=triangles)return End::Unreadable;
                const std::uint16_t* v=&posed.indices[r.triangle*3];
                if(v[0]>=posed.world.size()||v[1]>=posed.world.size()||v[2]>=posed.world.size())return End::Unreadable;
                const P &a=posed.world[v[0]],&b=posed.world[v[1]],&c=posed.world[v[2]];
                P normal=cross(sub(b,a),sub(c,a));
                const float area=length(normal);
                if(area<1e-6f)return End::Flat;
                normal=mul(normal,(topology.flip[r.triangle]?-1.0f:1.0f)/area);
                const P gravity{0.0f,0.0f,-1.0f};
                P downhill=sub(gravity,mul(normal,dot(gravity,normal)));
                const float slope=length(downhill);
                const P here=blend(a,b,c,r.weights);
                if(slope<kStopSlope) {
                    if(normal.z>=kFacesUp)return End::Level;
                    fellAt=here;return End::Fell;
                }
                if(remaining<0.0f) {
                    // This frame's distance, from the slope where the run is now.
                    remaining=kSpeed*r.flow.speed*dt*std::pow(std::max(0.0f,1.0f-r.age/r.life),kAgeExponent)*(slope<kSlowSlope?slope/kSlowSlope:1.0f);
                    remaining=std::min(remaining,r.volume/r.flow.spend);
                }
                if(remaining<=0.0f)return End::Count;
                downhill=mul(downhill,1.0f/slope);
                // Meander: two incommensurate sines turn the course about the normal.
                const float phase=3.0f*r.age;
                const float turn=0.06f*std::sin(2.7f*phase+1.9f*r.seed)+0.1f*std::sin(phase+r.seed);
                const P side=cross(normal,downhill);
                const P course=add(mul(downhill,std::cos(turn)),mul(side,std::sin(turn)));
                const P delta=sub(weightsOf(add(here,course),a,b,c),r.weights);
                int exit=-1;float toEdge=remaining;
                for(int i=0;i<3;++i) {
                    const float d=component(delta,i);
                    if(d<-1e-7f) {
                        const float s=component(r.weights,i)/-d;
                        if(s<toEdge){toEdge=s;exit=i;}
                    }
                }
                if(exit<0) {
                    r.weights=add(r.weights,mul(delta,remaining));
                    r.volume-=remaining*r.flow.spend;
                    return End::Count;
                }
                // The course leaves at once through the edge it came in by: the skin
                // turns uphill past that edge, a hollow where blood collects.
                if(exit==r.entryEdge&&toEdge<=1e-4f)return End::Hollow;
                r.weights=add(r.weights,mul(delta,toEdge));
                component(r.weights,exit)=0.0f;
                const float sum=r.weights.x+r.weights.y+r.weights.z;
                if(sum>1e-6f)r.weights=mul(r.weights,1.0f/sum);
                remaining-=toEdge;r.volume-=toEdge*r.flow.spend;
                if(crossing==kMaxCrossings)return End::Count;
                const std::int32_t next=topology.neighbour[r.triangle*3+exit];
                if(next<0)return End::Edge;
                // Carry the crossing point into the neighbour by the edge's welded ends.
                const int j=(exit+1)%3,k=(exit+2)%3;
                const std::uint32_t wj=topology.welded[v[j]],wk=topology.welded[v[k]];
                const std::uint16_t* n=&posed.indices[static_cast<std::size_t>(next)*3];
                int lj=-1,lk=-1;
                for(int l=0;l<3;++l) {
                    if(n[l]>=topology.welded.size())return End::Unreadable;
                    if(topology.welded[n[l]]==wj)lj=l;
                    else if(topology.welded[n[l]]==wk)lk=l;
                }
                if(lj<0||lk<0)return End::Edge;
                P carried{};
                component(carried,lj)=component(r.weights,j);component(carried,lk)=component(r.weights,k);
                r.weights=carried;r.entryEdge=3-lj-lk;r.triangle=static_cast<std::uint32_t>(next);
                ++crossings;
            }
            return End::Count;
        }
        void report() {
            const auto now=GetTickCount64();
            if(now-lastReport<5000)return;
            lastReport=now;
            // The developer profiler's (DebugProfile).
            if(profile::enabled.load(std::memory_order_relaxed)&&(started||walked)) {
                std::string ends;
                for(std::size_t i=0;i<ended.size();++i)if(ended[i])ends+=fmt::format(" {}={}",kEndNames[i],ended[i]);
                LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
                spdlog::info("BODY_RUNS started={} (skin={} cloth={} hard={}) refused={} runFrames={} headFrames={} hairMs={:.2f} crossings={} slowestMs={:.3f} ended:{}",
                    started,startedOn[0],startedOn[1],startedOn[2],refused,walked,headFrames,1000.0*static_cast<double>(hairTicks)/static_cast<double>(frequency.QuadPart),crossings,slowestMs,ends);
            }
            started=refused=walked=crossings=headFrames=0;hairTicks=0;startedOn.fill(0);ended.fill(0);slowestMs=0.0;
        }
    }

    bool start(RE::Actor& actor,const RE::NiPoint3& point,float volume,std::uint32_t seed) noexcept {
        try {
            auto* root=actor.Get3D();
            Run* slot=nullptr;
            for(auto& r:runs)if(!r.alive){slot=&r;break;}
            if(!root||!slot||!(volume>0.0f)){++refused;return false;}
            const decals::SkinSession posedOnce;
            std::array<decals::BindPoint,8> found{};
            const std::size_t count=decals::bindPoints(root,point,kStartReach,decals::Surfaces::Skin,found.data(),found.size());
            const decals::BindPoint* nearest=nullptr;
            for(std::size_t i=0;i<count;++i)if(!nearest||found[i].distance<nearest->distance)nearest=&found[i];
            if(!nearest){++refused;return false;}
            Run r{};
            r.alive=true;r.victim=actor.GetFormID();r.shape.reset(nearest->shape);
            r.triangle=nearest->triangle;r.weights=nearest->weights;
            r.volume=r.full=volume;
            // Life and meander differ per run, from its seed.
            const float spread=static_cast<float>(seed%1000u)/999.0f;
            r.life=kLifeMin+(kLifeMax-kLifeMin)*spread;r.seed=static_cast<float>(seed%6283u)/1000.0f;
            r.head=r.openStart=nearest->bind;
            const auto surface=static_cast<std::size_t>(surface_paint::surfaceOf(actor,nearest->shape));
            r.flow=kFlows[surface];++startedOn[surface];
            r.open=surface_paint::mark(actor,nearest->shape,r.head,r.head,radiusOf(r),strengthOf(r));
            r.onHead=decals::faceGenShape(nearest->shape);r.world=point;
            if(r.onHead) {
                decals::PosedShape posed{};
                if(decals::posedShape(nearest->shape,posed)&&static_cast<std::size_t>(r.triangle)*3+2<posed.indices.size())
                    r.outward=outwardOf(r,posed,topologyFor(nearest->shape,posed));
                surface_paint::hairTrail(actor,r.hairOpen,point,point,r.outward,radiusOf(r),strengthOf(r));
            }
            *slot=std::move(r);
            ++started;
            return true;
        }catch(...){++refused;return false;}
    }

    std::size_t update(float dt,Fall* falls,std::size_t capacity) noexcept {
        std::size_t fallen=0;
        try {
            if(!(dt>0.0f)){report();return 0;}
            LARGE_INTEGER begin{},end{},frequency{};QueryPerformanceCounter(&begin);
            const decals::SkinSession posedOnce;
            for(auto& r:runs) {
                if(!r.alive)continue;
                auto* actor=actorOf(r.victim);
                if(!actor||!r.shape||!r.shape->parent){finish(r,End::Gone,nullptr);continue;}
                decals::PosedShape posed{};
                if(!decals::posedShape(r.shape.get(),posed)||posed.indices.size()<3){finish(r,End::Unreadable,actor);continue;}
                const auto& topology=topologyFor(r.shape.get(),posed);
                P fellAt{};
                End why=walk(r,posed,topology,dt,fellAt);
                ++walked;
                if(r.triangle<posed.indices.size()/3)paintTrail(r,*actor,bindHead(r,posed),worldHead(r,posed),outwardOf(r,posed,topology));
                if(why==End::Count&&r.volume<=0.0f)why=End::Spent;
                if(why==End::Fell&&fallen<capacity)falls[fallen++]={fellAt,r.victim};
                if(why!=End::Count)finish(r,why,actor);
            }
            // The frame's whole cost: posing each shape a run is on, and the walks.
            QueryPerformanceCounter(&end);QueryPerformanceFrequency(&frequency);
            slowestMs=std::max(slowestMs,1000.0*static_cast<double>(end.QuadPart-begin.QuadPart)/static_cast<double>(frequency.QuadPart));
        }catch(...){spdlog::error("Body runs: a run's walk failed");}
        report();
        return fallen;
    }

    void clear() noexcept {
        for(auto& r:runs)r=Run{};
        for(auto& t:topologies)t=Topology{};
    }
}
