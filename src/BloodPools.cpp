#include "BloodPools.h"
#include "Decals.h"
#include "WoundBones.h"
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/BSFixedString.h>
#include <RE/NetImmerse/NiCloningProcess.h>
#include <RE/NetImmerse/NiNode.h>
#include <RE/NetImmerse/NiProperty.h>
#include <ROCK/Collision.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <span>
#include <vector>
#include <spdlog/spdlog.h>

namespace scissors::blood_pools {
    namespace {
        namespace collision=rock::api::collision;
        using Vec=RE::NiPoint3;

        // Engine functions, each checked at load (install). Model loading and
        // cloning as ROCK's loose Molotov flame (LoadModel 141D0DEE0, clone
        // 141C13FF0); vertex and renderer buffers and the main heap as Decals'
        // face copies, checked at the same call sites in the decal builder.
        constexpr std::uintptr_t kLoadModel=0x1D0DEE0,kClone=0x1C13FF0;
        constexpr std::uintptr_t kRenderer=0x6239340;
        constexpr std::uintptr_t kCreateVertexBuffer=0x1D8FE20,kCreateRendererData=0x1D8E620,kReleaseVertexBuffer=0x1D90190;
        constexpr std::uintptr_t kHeap=0x392E400,kHeapState=0x392E880,kHeapInit=0x1B91DD0,kAllocate=0x1B91950;
        // A geometry holds one reference to its renderer data. BSTriShape's
        // destructor (141C37000) releases it through the renderer interface at
        // 145C61848, slot +0x38, and its copy (141C36850) adds one through slot
        // +0x30 and releases the one it replaces; 141C31DA0 stores a geometry's
        // renderer data and the vertex desc at its head.
        constexpr std::uintptr_t kRendererInterface=0x5C61848,kSetRendererData=0x1C31DA0;
        // NiAlphaProperty's constructor (1401DA7A0): flags 0xEC at +0x28 and
        // threshold 0 at +0x2A; BSNiAlphaPropertyTestRefController (14292DA10)
        // writes the threshold at +0x2A too.
        constexpr std::uintptr_t kAlphaProperty=0x1DA7A0;
        constexpr std::size_t kAlphaPropertySize=0x30,kAlphaFlags=0x28;
        // Geometry fields (BSGeometry/BSTriShape, VR).
        constexpr std::size_t kName=0x10,kLocal=0x30,kWorld=0x70,kWorldBound=0xB0,kModelBound=0x160,kAlpha=0x170,kShader=0x178,kRendererData=0x188,
            kTriangles=0x1A0,kVertices=0x1A4;
        // NiNode children (as Decals' walk): IsNode slot +0x20, the array at +0x168, its count at +0x172.
        constexpr std::size_t kChildren=0x168,kChildCount=0x172;
        // BSShaderProperty flags at +0x30. The template's material writes and
        // tests depth, which checks the field before Vertex_Colors and
        // Vertex_Alpha are set on it.
        constexpr std::size_t kShaderFlags=0x30,kFadeNode=0x48;
        // BSLightingShaderProperty's vtable (its constructor, 1427A23B0); slot
        // +0x160 is SetupGeometry(geometry) (1427A2610: sets Vertex_Colors from
        // the geometry's desc, the material's per-geometry state, returns true).
        constexpr std::uintptr_t kLightingShaderVtable=0x30A5C18;constexpr std::size_t kSetupGeometrySlot=0x160;
        constexpr std::uint64_t kVertexAlpha=1ull<<3,kZBufferTest=1ull<<31,kZBufferWrite=1ull<<32,kVertexColors=1ull<<37;
        // Blend source alpha over inverse source alpha, as the vanilla blood decal
        // meshes (GlowingOneBlood01.nif).
        constexpr std::uint16_t kBlendFlags=0x10ED;
        using LoadModel=int(*)(const char*,RE::NiPointer<RE::NiNode>*,const std::uint64_t*);
        using Clone=RE::NiObject*(*)(RE::NiObject*,RE::NiCloningProcess*);
        using CreateVertexBuffer=void*(*)(void*,std::uint32_t*,const void*,std::uint64_t,std::uint64_t);
        using CreateRendererData=void*(*)(void*,void*,std::uint64_t,const void*,std::uint32_t);
        using ReleaseVertexBuffer=void(*)(void*,void*);
        using HeapInit=void(*)(void*,void*);using Allocate=void*(*)(void*,std::size_t,std::uint32_t,bool);
        using SetRendererData=void(*)(void*,void*);using Construct=void*(*)(void*);
        struct Engine {
            LoadModel loadModel{};Clone clone{};CreateVertexBuffer vertexBuffer{};CreateRendererData rendererData{};
            ReleaseVertexBuffer releaseVertexBuffer{};HeapInit heapInit{};Allocate allocate{};SetRendererData setRendererData{};
            Construct alphaProperty{};void* renderer{};void* heap{};std::uint32_t* heapState{};void** rendererInterface{};
        } engine;
        bool ready{};
        template<class T> T& at(void* object,std::size_t offset){return *reinterpret_cast<T*>(static_cast<std::byte*>(object)+offset);}
        template<class T> T vcall(void* object,std::size_t slot){return reinterpret_cast<T(*)(void*)>(at<void**>(object,0)[slot/8])(object);}
        void releaseRendererData(void* data) {
            void* face=*engine.rendererInterface;
            if(face&&data)reinterpret_cast<void(*)(void*,void*)>(at<void**>(face,0)[0x38/8])(face,data);
        }

        Vec add(const Vec& a,const Vec& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        Vec mul(const Vec& a,float s){return {a.x*s,a.y*s,a.z*s};}
        float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        Vec cross(const Vec& a,const Vec& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        Vec normalized(const Vec& v,const Vec& otherwise) {
            const float l=std::sqrt(dot(v,v));return std::isfinite(l)&&l>1.0e-5f?mul(v,1.0f/l):otherwise;
        }
        float smoothstep(float a,float b,float x){const float t=std::clamp((x-a)/(b-a),0.0f,1.0f);return t*t*(3.0f-2.0f*t);}
        std::uint16_t toHalf(float value) {
            std::uint32_t bits{};std::memcpy(&bits,&value,4);
            const std::uint16_t sign=static_cast<std::uint16_t>((bits>>16)&0x8000u);
            const int exponent=static_cast<int>((bits>>23)&0xFFu)-112;
            if(exponent<=0)return sign;
            if(exponent>=31)return static_cast<std::uint16_t>(sign|0x7C00u);
            const std::uint32_t rounded=(bits&0x7FFFFFu)+0x1000u;
            if(rounded&0x800000u)return exponent+1>=31?static_cast<std::uint16_t>(sign|0x7C00u):static_cast<std::uint16_t>(sign|((exponent+1)<<10));
            return static_cast<std::uint16_t>(sign|(exponent<<10)|(rounded>>13));
        }
        std::uint8_t unitByte(float v){return static_cast<std::uint8_t>(std::lround(std::clamp(v*0.5f+0.5f,0.0f,1.0f)*255.0f));}
        double seconds(){return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();}
        // xorshift32: the look of a pool only.
        struct Random {
            std::uint32_t state{0x7F4A7C15u};
            float next(){state^=state<<13;state^=state>>17;state^=state<<5;return static_cast<float>(state>>8)*(1.0f/16777216.0f);}
        };

        // The bones a wound is carried on (wound_bones), so it bleeds from where
        // his body lies once he is still, wherever the fall took it.
        using wound_bones::Bones;using wound_bones::kBones;
        constexpr std::size_t kTorsoBone=wound_bones::kTorso;
        bool bonesOf(RE::Actor& actor,Bones& bones){return wound_bones::of(actor,bones);}
        Vec toWorld(const RE::NiTransform& frame,const Vec& local){return wound_bones::toWorld(frame,local);}
        Vec toLocal(const RE::NiTransform& frame,const Vec& world){return wound_bones::toLocal(frame,world);}
        // The fade node his drawn shapes fade with (their material's +0x48):
        // the culler keeps its fade current every frame he is in view.
        void* fadeNodeOf(void* object,int depth) {
            if(!object||depth>40||decals::isDecalNode(static_cast<const RE::NiAVObject*>(object)))return nullptr;
            if(vcall<void*>(object,0x50)) {
                void* shader=at<void*>(object,kShader);
                return shader?at<void*>(shader,kFadeNode):nullptr;
            }
            if(void* node=vcall<void*>(object,0x20)) {
                auto** children=at<void**>(node,kChildren);
                const auto count=at<std::uint16_t>(node,kChildCount);
                for(std::uint16_t i=0;children&&i<count;++i)if(void* fade=fadeNodeOf(children[i],depth+1))return fade;
            }
            return nullptr;
        }

        // Volumes are cubic game units: a litre is about 343.
        constexpr float kMaximumVolume=1000.0f;   // what one body lets out, about 2.9 litres
        constexpr float kBleedSeconds=18.0f;      // time constant of a wound's flow once he lies still
        constexpr float kStillSpeed=1.2f;         // torso units per check that count as lying still
        // A body killed outright hangs in his last pose for a moment before
        // the engine's death ragdoll drops him, so the pool waits for both.
        constexpr double kDeadSeconds=3.0,kStillSeconds=1.0,kCheckSeconds=0.2;
        // A body that moves off within this long of its pool starting was
        // still falling: the pool goes and starts again where he comes to rest.
        constexpr float kRestartSeconds=3.0f;
        struct Wound {std::int8_t bone{-1};Vec offset{};float volume{};};
        struct Victim {
            std::uint32_t form{};std::array<Wound,12> wounds{};std::size_t count{};float volume{};
            Vec torso{};double stillSince{},deadSince{},nextCheck{},lastWound{};bool pooled{};
        };
        std::array<Victim,16> victims{};

        // The pool grid: kGrid points kCell apart, sampled by kSamples rays a side.
        constexpr int kGrid=40;constexpr float kCell=3.6f;
        constexpr float kHalf=kCell*(kGrid-1)*0.5f;
        constexpr int kSamples=15;constexpr float kSpacing=kCell*(kGrid-1)/(kSamples-1);
        constexpr float kRayAbove=48.0f,kRayBelow=120.0f;
        // Ground more than this above the torso is furniture or a step he lies by.
        constexpr float kAboveTorso=12.0f;
        // A step of more than this between samples is kept as a step, not a slope.
        constexpr float kStep=4.0f;
        // Blood film: a cell passes blood on only above its film (surface
        // tension holds about 2-3 mm on flat ground), so a pool stops at about
        // its volume over the film and a trail stays where a stream ran.
        constexpr float kFilm=0.16f,kIso=0.06f;
        constexpr float kFlowRate=4.0f;           // share of the movable blood that moves per second
        // Steps and rebuilds at 45 Hz, every second frame at 90: at 10 Hz the
        // spreading edge visibly stepped (in game). The flow share is
        // kFlowRate * dt, so the spread per second is the same at any step.
        constexpr float kStepSeconds=1.0f/45.0f;
        constexpr float kRoughness=0.06f;         // smooth unevenness of the ground, units
        constexpr double kBuildSeconds=kStepSeconds*0.9,kSettledBuildSeconds=15.0,kDarkenSeconds=300.0,kLongestSimulation=240.0;
        constexpr std::size_t kMaxPools=8;
        // Rebuilds are what pools cost (about 100 us each, 90 of them the outline mesh; a step is
        // 5 us), so the simulation keeps its 45 Hz everywhere and only the redraw is scheduled:
        // at most kBuildsPerFrame a frame, the most overdue first, at 45 Hz within kNearGame of
        // the headset, kMidSeconds out to kMidGame and kFarSeconds beyond, and not at all while
        // the pool is off screen (it is redrawn first as it comes back into view).
        constexpr std::size_t kBuildsPerFrame=2;
        constexpr float kNearGame=400.0f,kMidGame=1000.0f;
        constexpr double kMidSeconds=1.0/20.0,kFarSeconds=1.0/8.0;
        // Half the widest headset view plus margin; a pool this close is always on screen.
        constexpr float kViewHalfAngle=1.31f,kAlwaysVisibleGame=150.0f;
        struct View {Vec position{},forward{};bool valid{};};
        constexpr float kDropDistance=8000.0f;
        enum class Ground : std::uint8_t {Floor,Wall,Void};

        struct Source {int cell{};float volume{};float released{};};
        struct Pool {
            std::uint32_t victim{};Vec origin{};Vec torso{};
            std::array<float,kSamples*kSamples> sampleZ{};std::array<Ground,kSamples*kSamples> sampleKind{};int sampled{};
            std::array<float,kGrid*kGrid> ground{},depth{},film{},change{};
            std::array<Ground,kGrid*kGrid> kind{};std::array<Vec,kGrid*kGrid> normal{};
            std::array<Source,16> sources{};std::size_t sourceCount{};
            double created{},simulationStart{},lastBuild{},quietSince{};float clock{},accumulated{};
            float movedSinceBuild{},dripped{},poured{};
            bool simulating{},settled{},sourcesStopped{};
            // Set by advance() when a redraw is wanted; overdue is how far past its interval it is.
            bool buildWanted{};double overdue{};
            std::uint32_t builds{},vertices{},triangles{};float radius{};
            // fade: the corpse's fade node, which the pool's material fades
            // with (a plain pointer in the material, so held here; declared
            // first, released last). body: the corpse 3D it was taken from.
            RE::NiPointer<RE::NiNode> fade;RE::NiAVObject* body{};
            // shape: the drawn shape (none before the first build); retired:
            // the one it replaced, out of the scene, held one build longer.
            RE::NiPointer<RE::NiAVObject> shape,retired;RE::NiPointer<RE::NiNode> parent;bool attached{};
            Pool()=default;Pool(const Pool&)=delete;Pool& operator=(const Pool&)=delete;
            ~Pool() {
                if(parent&&shape&&shape->parent==parent.get()){RE::NiPointer<RE::NiAVObject> detached;parent->DetachChild(shape.get(),detached);}
            }
        };
        std::array<std::unique_ptr<Pool>,kMaxPools> pools{};
        // model: the loaded template; blueprint: its shape once prepared, which each pool copies.
        RE::NiPointer<RE::NiNode> model;RE::NiPointer<RE::NiAVObject> blueprint;bool blueprintFailed{};
        Random random{};
        std::uint64_t steps{},builds{},refused{},frames{},hidden{},deferred{};
        double simulationMicroseconds{},buildMicroseconds{},meshMicroseconds{},frameMicroseconds{},worstFrameMicroseconds{},lastReport{};

        // The template shape: its material (Materials/SCISSORS/BloodPool.bgsm)
        // is the vanilla blood puddle's (wet, screen-space reflections, a
        // decal's depth bias) with SCISSORS' surface texture. It gains vertex
        // colours and alpha, and an alpha property that blends, once.
        bool prepareBlueprint() {
            if(blueprint)return true;
            if(blueprintFailed)return false;
            blueprintFailed=true;
            const std::uint64_t flags[2]{0,0x2D};
            if(engine.loadModel("Data/Meshes/SCISSORS/BloodPool.nif",&model,flags)!=0||!model){
                spdlog::error("Blood pools disabled: Meshes/SCISSORS/BloodPool.nif did not load");return false;
            }
            void* shape{};
            auto** children=at<void**>(model.get(),kChildren);
            const auto count=at<std::uint16_t>(model.get(),kChildCount);
            for(std::uint16_t i=0;children&&i<count&&!shape;++i)if(children[i]&&vcall<void*>(children[i],0x50))shape=children[i];
            void* shader=shape?at<void*>(shape,kShader):nullptr;
            if(!shader){spdlog::error("Blood pools disabled: BloodPool.nif holds no shaded shape");return false;}
            auto& shaderFlags=at<std::uint64_t>(shader,kShaderFlags);
            if((shaderFlags&(kZBufferTest|kZBufferWrite))!=(kZBufferTest|kZBufferWrite)){
                spdlog::error("Blood pools disabled: the pool material's flags {:016X} are not where expected",shaderFlags);return false;
            }
            // Vertex_Colors follows each mesh's desc (SetupGeometry); its alpha is used too.
            shaderFlags|=kVertexAlpha;
            if(!at<void*>(shape,kAlpha)) {
                if(*engine.heapState!=2)engine.heapInit(engine.heap,engine.heapState);
                void* memory=engine.allocate(engine.heap,kAlphaPropertySize,0x10,true);
                if(!memory){spdlog::error("Blood pools disabled: no memory for the pool's alpha property");return false;}
                auto* alpha=static_cast<RE::NiRefObject*>(engine.alphaProperty(memory));
                at<std::uint16_t>(alpha,kAlphaFlags)=kBlendFlags;
                alpha->IncRefCount();
                at<RE::NiRefObject*>(shape,kAlpha)=alpha;
            }
            blueprint.reset(static_cast<RE::NiAVObject*>(shape));
            blueprintFailed=false;
            spdlog::info("Blood pools ready: template shape '{}', material flags {:016X}, material {}, desc {:016X}, alpha {:04X}",at<RE::BSFixedString>(shape,kName).c_str(),shaderFlags,
                at<void*>(shader,0x58),at<std::uint64_t>(shape,0x190),at<std::uint16_t>(at<void*>(shape,kAlpha),kAlphaFlags));
            return true;
        }

        // Smooth value noise on a lattice of `cells` a side over the grid.
        struct Noise {
            std::array<float,13*13> values{};int cells{};
            void seed(int lattice){cells=lattice;for(int i=0;i<(cells+1)*(cells+1);++i)values[i]=random.next()*2.0f-1.0f;}
            float at(float u,float v) const {
                const float x=u*cells,y=v*cells;
                const int ix=std::clamp(static_cast<int>(x),0,cells-1),iy=std::clamp(static_cast<int>(y),0,cells-1);
                const float fx=smoothstep(0,1,x-ix),fy=smoothstep(0,1,y-iy);
                const auto value=[&](int a,int b){return values[b*(cells+1)+a];};
                const float bottom=value(ix,iy)+(value(ix+1,iy)-value(ix,iy))*fx,top=value(ix,iy+1)+(value(ix+1,iy+1)-value(ix,iy+1))*fx;
                return bottom+(top-bottom)*fy;
            }
        };
        Vec gridPoint(int x,int y){return {-kHalf+x*kCell,-kHalf+y*kCell,0.0f};}
        int cellAt(const Pool& pool,const Vec& world) {
            const int x=static_cast<int>(std::lround((world.x-pool.origin.x+kHalf)/kCell)),y=static_cast<int>(std::lround((world.y-pool.origin.y+kHalf)/kCell));
            return x>=0&&y>=0&&x<kGrid&&y<kGrid?y*kGrid+x:-1;
        }
        // The nearest floor cell within a few cells of a world point, or -1.
        int floorNear(const Pool& pool,const Vec& world) {
            const int x0=std::clamp(static_cast<int>(std::lround((world.x-pool.origin.x+kHalf)/kCell)),0,kGrid-1);
            const int y0=std::clamp(static_cast<int>(std::lround((world.y-pool.origin.y+kHalf)/kCell)),0,kGrid-1);
            int best=-1;int bestDistance=1<<30;
            for(int y=std::max(0,y0-4);y<=std::min(kGrid-1,y0+4);++y)
                for(int x=std::max(0,x0-4);x<=std::min(kGrid-1,x0+4);++x) {
                    const int d=(x-x0)*(x-x0)+(y-y0)*(y-y0);
                    if(pool.kind[y*kGrid+x]==Ground::Floor&&d<bestDistance){best=y*kGrid+x;bestDistance=d;}
                }
            return best;
        }
        void addSource(Pool& pool,const Vec& world,float volume) {
            const int cell=floorNear(pool,world);
            if(cell<0||volume<=0.0f)return;
            for(std::size_t i=0;i<pool.sourceCount;++i)if(pool.sources[i].cell==cell){pool.sources[i].volume+=volume;return;}
            if(pool.sourceCount<pool.sources.size())pool.sources[pool.sourceCount++]={cell,volume,0.0f};
            else pool.sources[pool.sourceCount-1].volume+=volume;
        }

        // The sampled ground as the grid's heightfield: each point takes its
        // nearest sample's kind; floor heights blend the floor samples around
        // it unless they differ by a step, which stays a step.
        void buildGround(Pool& pool,const Victim& victim,const Bones& bones) {
            Noise rough{},coarse{},filmNoise{};rough.seed(12);coarse.seed(4);filmNoise.seed(7);
            for(int y=0;y<kGrid;++y)for(int x=0;x<kGrid;++x) {
                const int i=y*kGrid+x;
                const float u=(x*kCell)/kSpacing,v=(y*kCell)/kSpacing;
                const int sx=std::clamp(static_cast<int>(u),0,kSamples-2),sy=std::clamp(static_cast<int>(v),0,kSamples-2);
                const float fx=u-sx,fy=v-sy;
                const int corners[4]{sy*kSamples+sx,sy*kSamples+sx+1,(sy+1)*kSamples+sx,(sy+1)*kSamples+sx+1};
                const float weights[4]{(1-fx)*(1-fy),fx*(1-fy),(1-fx)*fy,fx*fy};
                int nearest=0;for(int c=1;c<4;++c)if(weights[c]>weights[nearest])nearest=c;
                pool.kind[i]=pool.sampleKind[corners[nearest]];
                if(pool.kind[i]!=Ground::Floor){pool.ground[i]=0.0f;continue;}
                const float reference=pool.sampleZ[corners[nearest]];
                float sum=0,weight=0;
                for(int c=0;c<4;++c)
                    if(pool.sampleKind[corners[c]]==Ground::Floor&&std::abs(pool.sampleZ[corners[c]]-reference)<=kStep){sum+=pool.sampleZ[corners[c]]*weights[c];weight+=weights[c];}
                const float gu=static_cast<float>(x)/(kGrid-1),gv=static_cast<float>(y)/(kGrid-1);
                pool.ground[i]=sum/weight-pool.origin.z+kRoughness*(0.65f*rough.at(gu,gv)+0.35f*coarse.at(gu,gv));
                pool.film[i]=kFilm*(1.0f+0.3f*filmNoise.at(gu,gv));
            }
            for(int y=0;y<kGrid;++y)for(int x=0;x<kGrid;++x) {
                const int i=y*kGrid+x;
                const auto height=[&](int ax,int ay){
                    ax=std::clamp(ax,0,kGrid-1);ay=std::clamp(ay,0,kGrid-1);const int j=ay*kGrid+ax;
                    return pool.kind[j]==Ground::Floor&&std::abs(pool.ground[j]-pool.ground[i])<=kStep?pool.ground[j]:pool.ground[i];
                };
                pool.normal[i]=normalized({(height(x-1,y)-height(x+1,y))/(2*kCell),(height(x,y-1)-height(x,y+1))/(2*kCell),1.0f},{0,0,1});
            }
            pool.depth.fill(0.0f);
            for(std::size_t w=0;w<victim.count;++w) {
                const auto& wound=victim.wounds[w];
                auto* bone=wound.bone>=0?bones[static_cast<std::size_t>(wound.bone)]:nullptr;
                if(bone)addSource(pool,toWorld(bone->world,wound.offset),wound.volume);
            }
        }

        // One step of the film: sources pour, then every cell above its film
        // passes part of what it may move to its lower neighbours, in
        // proportion to how much lower each stands; at most what would level
        // them, so the step never overshoots. Blood running into a void drips
        // away; walls and the grid's edge hold it.
        float step(Pool& pool,float dt) {
            const float before=pool.clock;pool.clock+=dt;
            if(!pool.sourcesStopped)
                for(std::size_t s=0;s<pool.sourceCount;++s) {
                    auto& source=pool.sources[s];
                    const float out=source.volume*(std::exp(-before/kBleedSeconds)-std::exp(-pool.clock/kBleedSeconds));
                    source.released+=out;pool.poured+=out;
                    pool.depth[source.cell]+=out/(kCell*kCell);
                }
            pool.change.fill(0.0f);
            const float share=std::min(1.0f,kFlowRate*dt);
            constexpr int dx[4]{1,-1,0,0},dy[4]{0,0,1,-1};
            for(int y=0;y<kGrid;++y)for(int x=0;x<kGrid;++x) {
                const int i=y*kGrid+x;
                if(pool.kind[i]!=Ground::Floor||pool.depth[i]<=pool.film[i])continue;
                const float level=pool.ground[i]+pool.depth[i];
                float lower[4]{};float sum=0;int n=0;
                for(int k=0;k<4;++k) {
                    const int nx=x+dx[k],ny=y+dy[k];
                    if(nx<0||ny<0||nx>=kGrid||ny>=kGrid)continue;
                    const int j=ny*kGrid+nx;
                    if(pool.kind[j]==Ground::Wall)continue;
                    const float other=pool.kind[j]==Ground::Void?pool.ground[i]-kStep*4:pool.ground[j]+pool.depth[j];
                    if(other<level){lower[k]=level-other;sum+=lower[k];++n;}
                }
                if(n==0)continue;
                const float moving=std::min(pool.depth[i]-pool.film[i],sum/static_cast<float>(n+1))*share;
                for(int k=0;k<4;++k) {
                    if(lower[k]<=0)continue;
                    const float part=moving*lower[k]/sum;
                    pool.change[(y+dy[k])*kGrid+x+dx[k]]+=part;pool.change[i]-=part;
                }
            }
            float moved=0;
            for(int i=0;i<kGrid*kGrid;++i) {
                if(pool.change[i]==0.0f)continue;
                moved+=std::abs(pool.change[i]);
                if(pool.kind[i]==Ground::Void){pool.dripped+=pool.change[i]*kCell*kCell;continue;}
                pool.depth[i]=std::max(0.0f,pool.depth[i]+pool.change[i]);
            }
            return moved*0.5f*kCell*kCell;
        }

        // The pool's outline: marching triangles over the grid at the iso
        // depth, so its edge moves smoothly between grid points as blood
        // arrives. Thin blood is lighter and lets the ground through; thick
        // blood is darker, and it all darkens as it dries.
        #pragma pack(push,1)
        struct PackedVertex {
            std::uint16_t position[3],bitangentX;std::uint16_t uv[2];
            std::uint8_t normal[3],bitangentY;std::uint8_t tangent[3],bitangentZ;std::uint8_t color[4];
        };
        #pragma pack(pop)
        static_assert(sizeof(PackedVertex)==24);
        // Half positions, UVs, normals, tangents and colours: stride 24, UV at
        // 8, normal at 12, tangent at 16, colour at 20 (the desc's 4-byte units).
        constexpr std::uint64_t kDesc=(0x3Bull<<44)|(5ull<<24)|(4ull<<20)|(3ull<<16)|(2ull<<8)|6ull;
        struct Mesh {
            std::vector<PackedVertex> vertices;std::vector<std::uint16_t> indices;
            std::array<int,kGrid*kGrid> point{},right{},up{},diagonal{};
            float radius{};
        };
        Mesh mesh{};
        int vertex(Mesh& m,const Pool& pool,int a,int b,float t,float age) {
            const auto& pa=pool;
            const int ax=a%kGrid,ay=a/kGrid,bx=b%kGrid,by=b/kGrid;
            const float groundA=pa.kind[a]==Ground::Floor?pa.ground[a]:pa.ground[b];
            const float groundB=pa.kind[b]==Ground::Floor?pa.ground[b]:pa.ground[a];
            const float d=pa.depth[a]+(pa.depth[b]-pa.depth[a])*t;
            const Vec p{-kHalf+(ax+(bx-ax)*t)*kCell,-kHalf+(ay+(by-ay)*t)*kCell,groundA+(groundB-groundA)*t+0.12f+std::min(d,0.8f)*0.6f+1.0f}; // TEMPORARY: lift above the ground rays' floor, under test
            const Vec n=normalized(add(mul(pa.normal[a],1.0f-t),mul(pa.normal[b],t)),{0,0,1});
            const Vec bitangent=normalized(sub(Vec{1,0,0},mul(n,n.x)),{1,0,0});
            const Vec tangent=cross(bitangent,n);
            const float shade=(1.0f-0.2f*smoothstep(kFilm,kFilm*4.0f,d))*(1.0f-0.45f*std::clamp(age/static_cast<float>(kDarkenSeconds),0.0f,1.0f));
            const float alpha=0.85f+0.15f*smoothstep(kIso,kFilm*1.4f,d);
            PackedVertex v{};
            v.position[0]=toHalf(p.x);v.position[1]=toHalf(p.y);v.position[2]=toHalf(p.z);v.bitangentX=toHalf(bitangent.x);
            v.uv[0]=toHalf(p.x/64.0f+0.5f);v.uv[1]=toHalf(0.5f-p.y/64.0f);
            v.normal[0]=unitByte(n.x);v.normal[1]=unitByte(n.y);v.normal[2]=unitByte(n.z);v.bitangentY=unitByte(bitangent.y);
            v.tangent[0]=unitByte(tangent.x);v.tangent[1]=unitByte(tangent.y);v.tangent[2]=unitByte(tangent.z);v.bitangentZ=unitByte(bitangent.z);
            const auto c=static_cast<std::uint8_t>(std::lround(255.0f*shade));
            v.color[0]=v.color[1]=v.color[2]=c;v.color[3]=static_cast<std::uint8_t>(std::lround(255.0f*alpha));
            m.radius=std::max(m.radius,std::sqrt(dot(p,p)));
            m.vertices.push_back(v);
            return static_cast<int>(m.vertices.size()-1);
        }
        int pointVertex(Mesh& m,const Pool& pool,int a,float age) {
            if(m.point[a]<0)m.point[a]=vertex(m,pool,a,a,0.0f,age);
            return m.point[a];
        }
        int edgeVertex(Mesh& m,const Pool& pool,int a,int b,float va,float vb,float age) {
            const int low=std::min(a,b),high=std::max(a,b);
            int& slot=high-low==1?m.right[low]:high-low==kGrid?m.up[low]:m.diagonal[low];
            if(slot<0)slot=vertex(m,pool,a,b,va/(va-vb),age);
            return slot;
        }
        void buildMesh(const Pool& pool,float age) {
            mesh.vertices.clear();mesh.indices.clear();mesh.radius=0;
            mesh.point.fill(-1);mesh.right.fill(-1);mesh.up.fill(-1);mesh.diagonal.fill(-1);
            const auto value=[&](int i){return pool.kind[i]==Ground::Floor?pool.depth[i]-kIso:-1.0f;};
            const auto clip=[&](int a,int b,int c) {
                const int corners[3]{a,b,c};const float values[3]{value(a),value(b),value(c)};
                if(values[0]<=0&&values[1]<=0&&values[2]<=0)return;
                int polygon[4];int count=0;
                for(int e=0;e<3;++e) {
                    const int u=e,v=(e+1)%3;
                    if(values[u]>0)polygon[count++]=pointVertex(mesh,pool,corners[u],age);
                    if((values[u]>0)!=(values[v]>0))polygon[count++]=edgeVertex(mesh,pool,corners[u],corners[v],values[u],values[v],age);
                }
                for(int k=1;k+1<count;++k) {
                    mesh.indices.push_back(static_cast<std::uint16_t>(polygon[0]));
                    mesh.indices.push_back(static_cast<std::uint16_t>(polygon[k]));
                    mesh.indices.push_back(static_cast<std::uint16_t>(polygon[k+1]));
                }
            };
            for(int y=0;y+1<kGrid;++y)for(int x=0;x+1<kGrid;++x) {
                const int p00=y*kGrid+x,p10=p00+1,p01=p00+kGrid,p11=p01+1;
                clip(p00,p10,p11);clip(p00,p11,p01);
            }
        }
        // The pool's frame relative to its parent node, so it lies at its
        // origin, upright and unscaled in the world.
        void place(Pool& pool) {
            const auto& frame=pool.parent->world;
            const float s=frame.scale!=0.0f?frame.scale:1.0f;
            auto& local=at<RE::NiTransform>(pool.shape.get(),kLocal);
            local.rotate=frame.rotate.Transpose();
            local.translate=toLocal(frame,pool.origin);
            local.scale=1.0f/s;
        }
        // Every frame: the corpse root turns and shifts as his ragdoll settles
        // and when he is moved, so the pool's local frame is renewed from his
        // root's current world frame, and its world frame and bound are set
        // flat at its origin for whichever comes first, the render or the
        // engine's own update of his subtree (bench: placed only on rebuilds,
        // the pool tilted with the body).
        void anchor(Pool& pool) {
            place(pool);
            void* shape=pool.shape.get();
            auto& world=at<RE::NiTransform>(shape,kWorld);
            world.rotate.MakeIdentity();world.translate={pool.origin.x,pool.origin.y,pool.origin.z};world.scale=1.0f;
            at<std::array<float,4>>(shape,kWorldBound)={pool.origin.x,pool.origin.y,pool.origin.z,at<std::array<float,4>>(shape,kModelBound)[3]};
        }
        // A copy of the template shape, independent of it and of every other.
        RE::NiPointer<RE::NiAVObject> copyShape() {
            RE::NiCloningProcess cloning{};
            cloning.copyType=RE::NiCloningProcess::CopyType::kCopyExact;
            cloning.scale={1.0f,1.0f,1.0f};
            RE::NiPointer<RE::NiObject> copy{engine.clone(blueprint.get(),&cloning)};
            void* shape=copy?vcall<void*>(copy.get(),0x50):nullptr;
            if(!shape||shape==blueprint.get()||static_cast<RE::NiAVObject*>(shape)->parent||!at<void*>(shape,kShader))return {};
            return RE::NiPointer<RE::NiAVObject>{static_cast<RE::NiAVObject*>(shape)};
        }
        // Every build is a new shape holding the new mesh, as the engine's own
        // decal builder makes one per decal (14071F0D0): a drawn shape whose
        // mesh is swapped keeps drawing its first mesh (in game: the first
        // build's few hexagons, until a hit on the corpse made the engine
        // redo his geometry; marking the shader's cached pass stale was not
        // enough). The new shape goes in before the old comes out, and the
        // old is held until the next build, past any frame that drew it.
        // A fresh copy of the template shape holding this mesh, faded with
        // `fade`; null when the copy or the renderer refuses it.
        RE::NiPointer<RE::NiAVObject> upload(const std::vector<PackedVertex>& vertices,const std::vector<std::uint16_t>& indices,float radius,void* fade) {
            auto fresh=copyShape();
            if(!fresh)return {};
            std::uint32_t bytes=static_cast<std::uint32_t>(vertices.size()*sizeof(PackedVertex));
            void* data{};
            if(void* buffer=engine.vertexBuffer(engine.renderer,&bytes,vertices.data(),0,kDesc)) {
                data=engine.rendererData(engine.renderer,buffer,kDesc,indices.data(),static_cast<std::uint32_t>(indices.size()));
                engine.releaseVertexBuffer(engine.renderer,buffer);
            }
            if(!data)return {};
            void* shape=fresh.get();
            void* old=at<void*>(shape,kRendererData);
            engine.setRendererData(shape,data);
            at<std::uint32_t>(shape,kTriangles)=static_cast<std::uint32_t>(indices.size()/3);
            at<std::uint16_t>(shape,kVertices)=static_cast<std::uint16_t>(vertices.size());
            if(old)releaseRendererData(old);
            at<std::array<float,4>>(shape,kModelBound)={0.0f,0.0f,0.0f,radius+1.0f};
            void* shader=at<void*>(shape,kShader);
            // The lighting shader multiplies every pass's alpha by its fade
            // node's current fade (+0x1E0, a decal's +0x1E4; 1427A3250), which
            // the culler updates only on fade nodes it processes; the copy's
            // material still names the template's root, never in the scene.
            // The mesh fades with the body it hangs under.
            at<void*>(shader,kFadeNode)=fade;
            // The loader sets a material up for its geometry (vertex colours
            // from the desc, the material's per-geometry state); a built mesh
            // gets the same call.
            if(at<std::uintptr_t>(shader,0)==REL::Module::get().base()+kLightingShaderVtable)
                reinterpret_cast<bool(*)(void*,void*)>(at<void**>(shader,0)[kSetupGeometrySlot/8])(shader,shape);
            return fresh;
        }
        bool show(Pool& pool) {
            if(mesh.indices.empty()||mesh.vertices.size()>0xFFFF)return true;
            auto fresh=upload(mesh.vertices,mesh.indices,mesh.radius,pool.fade.get());
            if(!fresh){++refused;return false;}
            pool.retired=pool.shape;
            pool.shape=fresh;
            pool.parent->AttachChild(pool.shape.get(),false);
            if(pool.retired&&pool.retired->parent==pool.parent.get()){RE::NiPointer<RE::NiAVObject> detached;pool.parent->DetachChild(pool.retired.get(),detached);}
            pool.attached=true;
            anchor(pool);
            pool.radius=mesh.radius;
            pool.vertices=static_cast<std::uint32_t>(mesh.vertices.size());pool.triangles=static_cast<std::uint32_t>(mesh.indices.size()/3);
            ++pool.builds;
            return true;
        }

        Victim* victimOf(std::uint32_t form,bool create) {
            Victim* free{};Victim* oldest{};
            for(auto& v:victims) {
                if(v.form==form)return &v;
                if(!v.form&&!free)free=&v;
                if(v.form&&(!oldest||v.lastWound<oldest->lastWound))oldest=&v;
            }
            if(!create)return nullptr;
            Victim* slot=free?free:oldest;
            *slot=Victim{};slot->form=form;
            return slot;
        }
        Pool* poolOf(std::uint32_t form) {
            for(auto& p:pools)if(p&&p->victim==form)return p.get();
            return nullptr;
        }
        RE::Actor* actorOf(std::uint32_t form) {
            auto* object=RE::TESForm::GetFormByID(form);auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&!actor->IsDeleted()&&!actor->IsDisabled()&&actor->Get3D()?actor:nullptr;
        }

        // A still corpse starts its pool: a grid centred among his torso and
        // wounds, a copy of the template, and the parent node his cell's 3D
        // gives (the node above his own root's parent, appended after its
        // fixed children).
        void start(Victim& victim,RE::Actor& actor,const Bones& bones,double now) {
            victim.pooled=true;
            if(victim.count==0||victim.volume<=0.0f)return;
            auto* root=actor.Get3D();
            // The pool hangs under his own root, the only place it is drawn:
            // the static scene (his cell's nodes, ObjectLODRoot) is culled by
            // precomputed visibility that never sees a node added later (bench
            // render probe: no pass-builder call under any of them). anchor()
            // holds it flat on the floor each frame however the body turns.
            auto* parent=root?static_cast<RE::NiNode*>(vcall<void*>(root,0x20)):nullptr;
            if(!parent){++refused;return;}
            void* fade=fadeNodeOf(root,0);
            if(!fade){++refused;spdlog::warn("Blood pool for {:08X} skipped: his body has no drawn shape to fade with",victim.form);return;}
            // Each build hangs a copy of the template shape alone under him:
            // the culler draws a fade node's flattened geometry list (geomArray)
            // instead of walking its children, so a mesh under a copied model
            // root is never visited (bench render probe: no pass-builder call).
            if(!copyShape()){++refused;spdlog::warn("Blood pool for {:08X} skipped: the template copy is not independent",victim.form);return;}
            std::size_t slot=0;
            for(std::size_t i=0;i<pools.size();++i){if(!pools[i]){slot=i;break;}if(pools[i]->created<pools[slot]->created)slot=i;}
            auto pool=std::make_unique<Pool>();
            pool->victim=victim.form;pool->created=now;
            pool->fade.reset(static_cast<RE::NiNode*>(fade));pool->body=root;
            pool->parent.reset(parent);
            const Vec torso=bones[kTorsoBone]->world.translate;
            Vec centre=torso;float weight=1.0f;
            for(std::size_t w=0;w<victim.count;++w) {
                auto* bone=victim.wounds[w].bone>=0?bones[static_cast<std::size_t>(victim.wounds[w].bone)]:nullptr;
                if(bone){centre=add(centre,toWorld(bone->world,victim.wounds[w].offset));weight+=1.0f;}
            }
            centre=mul(centre,1.0f/weight);
            pool->origin={centre.x,centre.y,torso.z};pool->torso=torso;
            spdlog::info("Blood pool started for {:08X}: {} wounds, {:.0f} units^3 (~{:.2f} l), parent '{}' at ({:.1f},{:.1f},{:.1f})",
                victim.form,victim.count,victim.volume,victim.volume/343.0f,parent->name.c_str(),centre.x,centre.y,torso.z);
            pools[slot]=std::move(pool);
        }
        // Rays down from above the torso height, a few a frame, before the
        // blood starts: the body is already still and blood takes that long.
        void sample(Services& services,const rock::api::core::Snapshot& frame,Pool& pool,std::uint32_t& raycasts) {
            constexpr int kTotal=kSamples*kSamples;
            while(pool.sampled<kTotal&&raycasts>0) {
                const int i=pool.sampled,sx=i%kSamples,sy=i/kSamples;
                collision::WorldRaycastRequest request{};
                request.startGame={pool.origin.x-kHalf+sx*kSpacing,pool.origin.y-kHalf+sy*kSpacing,pool.torso.z+kRayAbove};
                request.directionGame={0.0f,0.0f,-1.0f};request.maxDistanceGame=kRayAbove+kRayBelow;
                request.worldGeneration=frame.sample.worldGeneration;request.skeletonGeneration=frame.sample.skeletonGeneration;
                request.providerGeneration=frame.sample.providerGeneration;
                request.filter=collision::WorldRaycastFilter::Surfaces;
                collision::WorldRaycastResult result{};
                --raycasts;
                if(services.collision->queryWorldRaycast(services.owner,&request,&result)!=Status::Ok){raycasts=0;return;}
                const bool normal=(result.flags&static_cast<std::uint32_t>(collision::WorldRaycastResultFlag::NormalValid))!=0;
                if(!result.hit)pool.sampleKind[i]=Ground::Void;
                else if(!normal||result.hitNormalGame.z<0.4f||result.hitPointGame.z>pool.torso.z+kAboveTorso)pool.sampleKind[i]=Ground::Wall;
                else pool.sampleKind[i]=Ground::Floor;
                pool.sampleZ[i]=result.hitPointGame.z;
                ++pool.sampled;
            }
        }
        // The ground height under the grid centre becomes the origin's height.
        bool begin(Pool& pool,double now) {
            float best=1.0e9f;float height=pool.torso.z-12.0f;
            for(int i=0;i<kSamples*kSamples;++i) {
                if(pool.sampleKind[i]!=Ground::Floor)continue;
                const float dx=static_cast<float>(i%kSamples)-(kSamples-1)*0.5f,dy=static_cast<float>(i/kSamples)-(kSamples-1)*0.5f;
                if(dx*dx+dy*dy<best){best=dx*dx+dy*dy;height=pool.sampleZ[i];}
            }
            pool.origin.z=height;
            Victim* victim=victimOf(pool.victim,false);auto* actor=actorOf(pool.victim);
            Bones bones{};
            if(!victim||!actor||!bonesOf(*actor,bones))return false;
            buildGround(pool,*victim,bones);
            if(pool.sourceCount==0)return false;
            pool.simulating=true;pool.simulationStart=now;pool.quietSince=now;
            return true;
        }
        void report(double now) {
            if(now-lastReport<5.0)return;
            lastReport=now;
            std::size_t active=0,shown=0;std::uint32_t triangles=0;
            for(const auto& p:pools)if(p){++active;if(p->attached){++shown;triangles+=p->triangles;}}
            if(!active&&!steps&&!builds&&!refused)return;
            float radius=0.0f;for(const auto& p:pools)if(p&&p->attached)radius=std::max(radius,p->radius);
            const auto each=[](double total,std::uint64_t count){return count?total/static_cast<double>(count):0.0;};
            spdlog::info("BLOOD pools={} shown={} triangles={} radius={:.1f} steps={} ({:.1f}us each) builds={} ({:.1f}us each: mesh {:.1f}, shape {:.1f}) "
                "frames={} ({:.1f}us each, worst {:.1f}) offScreen={} deferred={} refused={}",active,shown,triangles,radius,steps,each(simulationMicroseconds,steps),builds,
                each(buildMicroseconds,builds),each(meshMicroseconds,builds),each(buildMicroseconds-meshMicroseconds,builds),
                frames,each(frameMicroseconds,frames),worstFrameMicroseconds,hidden,deferred,refused);
            steps=builds=refused=frames=hidden=deferred=0;simulationMicroseconds=buildMicroseconds=meshMicroseconds=frameMicroseconds=worstFrameMicroseconds=0;
        }
        double microsecondsSince(const LARGE_INTEGER& start) {
            static const double frequency=[]{LARGE_INTEGER f{};QueryPerformanceFrequency(&f);return static_cast<double>(f.QuadPart);}();
            LARGE_INTEGER end{};QueryPerformanceCounter(&end);
            return static_cast<double>(end.QuadPart-start.QuadPart)*1.0e6/frequency;
        }
        void drop(std::unique_ptr<Pool>& pool,const char* why) {
            spdlog::info("Blood pool for {:08X} removed ({}): poured {:.0f} units^3, dripped {:.0f}, {} builds",pool->victim,why,pool->poured,pool->dripped,pool->builds);
            pool.reset();
        }
        // The redraw interval for a pool seen from the headset, or a negative value while it is off screen.
        double redrawInterval(const Pool& pool,const View& view) {
            if(!view.valid)return kBuildSeconds;
            const Vec toward=sub(pool.origin,view.position);
            const float distance=std::sqrt(dot(toward,toward));
            if(distance>kAlwaysVisibleGame) {
                const float facing=std::clamp(dot(toward,view.forward)/distance,-1.0f,1.0f);
                const float reach=std::asin(std::min(1.0f,(kHalf+kAlwaysVisibleGame)/distance));
                if(std::acos(facing)>kViewHalfAngle+reach)return -1.0;
            }
            return distance<=kNearGame?kBuildSeconds:distance<=kMidGame?kMidSeconds:kFarSeconds;
        }
        void advance(Services& services,const rock::api::core::Snapshot& frame,std::unique_ptr<Pool>& owner,std::uint32_t& raycasts,double now,float frameSeconds,const Vec& player,
            const View& view) {
            Pool& pool=*owner;pool.buildWanted=false;
            if(pool.attached&&pool.shape->parent!=pool.parent.get()){drop(owner,"its cell unloaded");return;}
            if(dot(sub(pool.origin,player),sub(pool.origin,player))>kDropDistance*kDropDistance){drop(owner,"far away");return;}
            // A rebuilt corpse 3D (after the death fall, on a reload) leaves the
            // old one out of the scene: the pool moves to the new root and
            // fades with its fade node.
            if(auto* actor=actorOf(pool.victim)) {
                auto* body=actor->Get3D();
                auto* node=body&&body!=pool.body?static_cast<RE::NiNode*>(vcall<void*>(body,0x20)):nullptr;
                if(void* fade=node?fadeNodeOf(body,0):nullptr) {
                    if(pool.attached) {
                        RE::NiPointer<RE::NiAVObject> detached;
                        if(pool.shape->parent==pool.parent.get())pool.parent->DetachChild(pool.shape.get(),detached);
                        if(void* shader=at<void*>(pool.shape.get(),kShader))at<void*>(shader,kFadeNode)=fade;
                        node->AttachChild(pool.shape.get(),false);
                    }
                    pool.parent.reset(node);
                    pool.fade.reset(static_cast<RE::NiNode*>(fade));pool.body=body; // the material names the new one before the old is released
                }
            }
            // A body carried off stops pouring here; one still falling starts
            // again where he comes to rest. One whose 3D is briefly gone (the
            // engine rebuilds a corpse's 3D after the death fall) keeps pouring.
            if(!pool.settled&&!pool.sourcesStopped) {
                Bones bones{};
                if(auto* actor=actorOf(pool.victim);actor&&bonesOf(*actor,bones)) {
                    const Vec moved=sub(bones[kTorsoBone]->world.translate,pool.torso);
                    if(dot(moved,moved)>25.0f*25.0f) {
                        if(!pool.simulating||pool.clock<kRestartSeconds) {
                            if(Victim* victim=victimOf(pool.victim,false)){victim->pooled=false;victim->stillSince=0;}
                            drop(owner,"his body was still falling");return;
                        }
                        pool.sourcesStopped=true;
                        spdlog::info("Blood pool for {:08X} stops pouring: his body moved {:.0f} units",pool.victim,std::sqrt(dot(moved,moved)));
                    }
                }
            }
            if(!pool.simulating&&!pool.settled) {
                if(!services.collision){drop(owner,"no raycasts");return;}
                sample(services,frame,pool,raycasts);
                if(pool.sampled<kSamples*kSamples)return;
                if(!begin(pool,now)){drop(owner,"no floor under his wounds");return;}
            }
            const float age=static_cast<float>(now-pool.simulationStart);
            if(pool.simulating) {
                LARGE_INTEGER start{};QueryPerformanceCounter(&start);
                pool.accumulated=std::min(pool.accumulated+frameSeconds,kStepSeconds*3.0f);
                while(pool.accumulated>=kStepSeconds) {
                    pool.accumulated-=kStepSeconds;
                    const float moved=step(pool,kStepSeconds);
                    pool.movedSinceBuild+=moved;++steps;
                    if(moved>0.01f)pool.quietSince=now;
                }
                simulationMicroseconds+=microsecondsSince(start);
                const bool poured=pool.sourcesStopped||pool.clock>kBleedSeconds*4.0f;
                if((poured&&now-pool.quietSince>2.0)||age>kLongestSimulation) {
                    pool.simulating=false;pool.settled=true;pool.lastBuild=0.0;
                    spdlog::info("Blood pool for {:08X} settled after {:.1f}s: poured {:.0f} units^3, dripped {:.0f}",pool.victim,age,pool.poured,pool.dripped);
                }
            }
            const double interval=pool.simulating?redrawInterval(pool,view):kSettledBuildSeconds;
            if(interval<0.0){++hidden;return;}
            const bool due=pool.simulating?now-pool.lastBuild>=interval&&pool.movedSinceBuild>0.02f
                :now-pool.lastBuild>=interval&&age<kDarkenSeconds+kSettledBuildSeconds;
            if(!due)return;
            pool.buildWanted=true;pool.overdue=(now-pool.lastBuild)/interval;
        }
        void redraw(std::unique_ptr<Pool>& owner,double now) {
            Pool& pool=*owner;pool.buildWanted=false;
            const float age=static_cast<float>(now-pool.simulationStart);
            LARGE_INTEGER start{};QueryPerformanceCounter(&start);
            buildMesh(pool,age);
            meshMicroseconds+=microsecondsSince(start);
            const bool shown=show(pool);
            buildMicroseconds+=microsecondsSince(start);++builds;
            pool.lastBuild=now;pool.movedSinceBuild=0;
            if(!shown){drop(owner,"renderer data refused");return;}
            // The new shape is placed before it is drawn, as advance's anchor did for the old one.
            if(pool.attached)anchor(pool);
        }

        // Drops in flight: one shape per victim under his root, rebuilt every
        // frame. fade is declared first so it is released last, as a pool's.
        struct DropShape {
            std::uint32_t victim{};RE::NiPointer<RE::NiNode> fade,parent;
            RE::NiPointer<RE::NiAVObject> shape,retired;Vec origin{};float radius{};
            DropShape()=default;DropShape(const DropShape&)=delete;DropShape& operator=(const DropShape&)=delete;
            ~DropShape() {
                for(auto* held:{shape.get(),retired.get()})
                    if(parent&&held&&held->parent==parent.get()){RE::NiPointer<RE::NiAVObject> detached;parent->DetachChild(held,detached);}
            }
        };
        constexpr std::size_t kDropVictims=4;
        std::array<std::unique_ptr<DropShape>,kDropVictims> dropShapes{};
        std::vector<PackedVertex> dropVertices;std::vector<std::uint16_t> dropIndices;
        std::uint64_t dropBuilds{},dropsDrawn{},dropsRefused{};
        // A drop's body: an octahedron along its travel, longer the faster it
        // flies (the streak one frame of motion leaves), thicker the bigger it is.
        constexpr float kDropLengthPerSize=0.15f,kDropLengthPerSpeed=0.004f,kDropShortest=0.25f,kDropLongest=2.5f;
        constexpr float kDropWidthPerSize=0.06f,kDropThinnest=0.06f,kDropThickest=0.25f;
        void addDrop(const AirborneDrop& d,const Vec& origin,float& radius) {
            const Vec centre=sub(d.position,origin);
            const float speed=std::sqrt(dot(d.velocity,d.velocity));
            const Vec axis=normalized(d.velocity,{0.0f,0.0f,1.0f});
            const Vec side=normalized(cross(std::abs(axis.z)<0.9f?Vec{0,0,1}:Vec{1,0,0},axis),{1,0,0});
            const Vec other=cross(axis,side);
            const float half=std::clamp(kDropLengthPerSize*d.size+kDropLengthPerSpeed*speed,kDropShortest,kDropLongest);
            const float width=std::clamp(kDropWidthPerSize*d.size,kDropThinnest,kDropThickest);
            const Vec tips[6]{mul(axis,half),mul(axis,-half),mul(side,width),mul(other,width),mul(side,-width),mul(other,-width)};
            const auto first=static_cast<std::uint16_t>(dropVertices.size());
            for(const auto& tip:tips) {
                const Vec p=add(centre,tip);const Vec n=normalized(tip,axis);
                const Vec bitangent=normalized(cross(n,std::abs(n.z)<0.9f?Vec{0,0,1}:Vec{1,0,0}),{1,0,0});
                const Vec tangent=cross(bitangent,n);
                PackedVertex v{};
                v.position[0]=toHalf(p.x);v.position[1]=toHalf(p.y);v.position[2]=toHalf(p.z);v.bitangentX=toHalf(bitangent.x);
                v.uv[0]=toHalf(0.5f);v.uv[1]=toHalf(0.5f);
                v.normal[0]=unitByte(n.x);v.normal[1]=unitByte(n.y);v.normal[2]=unitByte(n.z);v.bitangentY=unitByte(bitangent.y);
                v.tangent[0]=unitByte(tangent.x);v.tangent[1]=unitByte(tangent.y);v.tangent[2]=unitByte(tangent.z);v.bitangentZ=unitByte(bitangent.z);
                v.color[0]=v.color[1]=v.color[2]=200;v.color[3]=255;
                dropVertices.push_back(v);
                radius=std::max(radius,std::sqrt(dot(p,p)));
            }
            // Both windings, so the body shows whatever the material culls.
            constexpr std::uint16_t kFaces[8][3]{{0,2,3},{0,3,4},{0,4,5},{0,5,2},{1,3,2},{1,4,3},{1,5,4},{1,2,5}};
            for(const auto& f:kFaces) {
                dropIndices.insert(dropIndices.end(),{static_cast<std::uint16_t>(first+f[0]),static_cast<std::uint16_t>(first+f[1]),static_cast<std::uint16_t>(first+f[2])});
                dropIndices.insert(dropIndices.end(),{static_cast<std::uint16_t>(first+f[0]),static_cast<std::uint16_t>(first+f[2]),static_cast<std::uint16_t>(first+f[1])});
            }
        }
        // Places a shape's frame at origin, upright and unscaled in the world,
        // under its parent (as a pool's place and anchor).
        void anchorAt(void* shape,const RE::NiNode& parent,const Vec& origin,float radius) {
            const auto& frame=parent.world;
            const float s=frame.scale!=0.0f?frame.scale:1.0f;
            auto& local=at<RE::NiTransform>(shape,kLocal);
            local.rotate=frame.rotate.Transpose();local.translate=toLocal(frame,origin);local.scale=1.0f/s;
            auto& world=at<RE::NiTransform>(shape,kWorld);
            world.rotate.MakeIdentity();world.translate={origin.x,origin.y,origin.z};world.scale=1.0f;
            at<std::array<float,4>>(shape,kWorldBound)={origin.x,origin.y,origin.z,radius+1.0f};
        }
        void buildDrops(DropShape& d,std::span<const AirborneDrop> drops) {
            dropVertices.clear();dropIndices.clear();
            Vec origin{};std::size_t count{};
            for(const auto& drop:drops)if(drop.victim==d.victim){origin=add(origin,drop.position);++count;}
            if(!count)return;
            origin=mul(origin,1.0f/static_cast<float>(count));
            float radius{};
            for(const auto& drop:drops)if(drop.victim==d.victim&&dropVertices.size()+6<=0xFFFF)addDrop(drop,origin,radius);
            auto fresh=upload(dropVertices,dropIndices,radius,d.fade.get());
            if(!fresh){++dropsRefused;return;}
            d.retired=d.shape;d.shape=fresh;d.origin=origin;d.radius=radius;
            d.parent->AttachChild(d.shape.get(),false);
            if(d.retired&&d.retired->parent==d.parent.get()){RE::NiPointer<RE::NiAVObject> detached;d.parent->DetachChild(d.retired.get(),detached);}
            anchorAt(d.shape.get(),*d.parent,origin,radius);
            ++dropBuilds;dropsDrawn+=count;
        }
        // A victim's drop shape, made on his first drops.
        DropShape* dropShapeOf(std::uint32_t victim) {
            for(auto& d:dropShapes)if(d&&d->victim==victim)return d.get();
            auto* actor=actorOf(victim);
            auto* root=actor?actor->Get3D():nullptr;
            auto* parent=root?static_cast<RE::NiNode*>(vcall<void*>(root,0x20)):nullptr;
            void* fade=parent?fadeNodeOf(root,0):nullptr;
            if(!fade)return nullptr;
            for(auto& d:dropShapes)if(!d) {
                d=std::make_unique<DropShape>();
                d->victim=victim;d->fade.reset(static_cast<RE::NiNode*>(fade));d->parent.reset(parent);
                return d.get();
            }
            return nullptr;
        }
    }

    void drawDrops(std::span<const AirborneDrop> drops) noexcept {
        try {
            // Shapes of victims with no drops in flight go.
            for(auto& d:dropShapes)
                if(d&&std::none_of(drops.begin(),drops.end(),[&](const AirborneDrop& drop){return drop.victim==d->victim;}))d.reset();
            static double lastDropReport{},dropMicroseconds{};
            const double now=seconds();
            if(now-lastDropReport>=5.0&&(dropBuilds||dropsRefused)) {
                spdlog::info("BLOOD drops in flight: builds={} ({:.1f}us each) drops drawn={} refused={}",dropBuilds,
                    dropBuilds?dropMicroseconds/static_cast<double>(dropBuilds):0.0,dropsDrawn,dropsRefused);
                dropBuilds=dropsDrawn=dropsRefused=0;dropMicroseconds=0;lastDropReport=now;
            }
            if(!ready||!blueprint||drops.empty())return;
            LARGE_INTEGER start{};QueryPerformanceCounter(&start);
            for(const auto& drop:drops)(void)dropShapeOf(drop.victim);
            for(auto& d:dropShapes)if(d)buildDrops(*d,drops);
            dropMicroseconds+=microsecondsSince(start);
        }catch(...){++dropsRefused;}
    }


    bool install() noexcept {
        try {
            const auto base=REL::Module::get().base();
            const auto prefix=[&](std::uintptr_t rva,std::span<const std::uint8_t> bytes){return std::memcmp(reinterpret_cast<const void*>(base+rva),bytes.data(),bytes.size())==0;};
            const auto rel32=[&](std::uintptr_t site,std::size_t operand,std::size_t length){std::int32_t value{};std::memcpy(&value,reinterpret_cast<const void*>(base+site+operand),4);return base+site+length+value;};
            const auto call=[&](std::uintptr_t site,std::uintptr_t target){return *reinterpret_cast<const std::uint8_t*>(base+site)==0xE8&&rel32(site,1,5)==base+target;};
            // LEA reg,[rip+disp] (any register, REX.W).
            const auto lea=[&](std::uintptr_t site,std::uintptr_t target){
                const auto* p=reinterpret_cast<const std::uint8_t*>(base+site);
                return p[0]==0x48&&p[1]==0x8D&&(p[2]&0xC7)==0x05&&rel32(site,3,7)==base+target;
            };
            // MOV RCX,[rip+disp] to the renderer interface, then MOV RAX,[RCX]; CALL [RAX+slot].
            const auto interfaceCall=[&](std::uintptr_t site,std::uint8_t slot){
                return prefix(site,std::array<std::uint8_t,3>{0x48,0x8B,0x0D})&&rel32(site,3,7)==base+kRendererInterface&&
                    prefix(site+7,std::array<std::uint8_t,6>{0x48,0x8B,0x01,0xFF,0x50,slot});
            };
            const bool valid=
                prefix(kLoadModel,std::array<std::uint8_t,27>{0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x30,0x48,0x8B,0xDA,0x48,0x8D,0x54,0x24,0x20,0x48,0xC7,0x44,0x24,0x20,0,0,0,0})&&
                prefix(kClone,std::array<std::uint8_t,30>{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B,0x01,0x48,0x8B,0xFA,0x48,0x8B,0xF1,0xFF,0x90,0xE0,0,0,0})&&
                call(0x71F7A8,kCreateVertexBuffer)&&call(0x71F7C9,kCreateRendererData)&&call(0x71F7DB,kReleaseVertexBuffer)&&
                lea(0x71F795,kRenderer)&&call(0x71F811,kAllocate)&&call(0x1DB5DFC,kHeapInit)&&lea(0x71F7FC,kHeap)&&
                // CMP dword [heap state],2 before the builder's allocation.
                prefix(0x71F7E0,std::array<std::uint8_t,3>{0x83,0x3D,0x99})&&rel32(0x71F7E0,2,7)==base+kHeapState&&
                prefix(kSetRendererData,std::array<std::uint8_t,24>{0x48,0x89,0x91,0x88,0x01,0,0,0x48,0x85,0xD2,0x74,0x0A,0x48,0x8B,0x02,0x48,0x89,0x81,0x90,0x01,0,0,0xF3,0xC3})&&
                interfaceCall(0x1C37025,0x38)&&interfaceCall(0x1C3687A,0x30)&&interfaceCall(0x1C36893,0x38)&&
                // PUSH RBX; SUB RSP,0x20; MOV RBX,RCX; CALL NiProperty's constructor; then flags 0xEC and threshold 0.
                prefix(kAlphaProperty,std::array<std::uint8_t,10>{0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xD9,0xE8})&&
                prefix(kAlphaProperty+0x18,std::array<std::uint8_t,13>{0xB8,0xEC,0,0,0,0x66,0x89,0x43,0x28,0xC6,0x43,0x2A,0x00});
            if(!valid){spdlog::error("Blood pool binary preflight failed; blood pools disabled");return false;}
            engine.loadModel=reinterpret_cast<LoadModel>(base+kLoadModel);engine.clone=reinterpret_cast<Clone>(base+kClone);
            engine.vertexBuffer=reinterpret_cast<CreateVertexBuffer>(base+kCreateVertexBuffer);
            engine.rendererData=reinterpret_cast<CreateRendererData>(base+kCreateRendererData);
            engine.releaseVertexBuffer=reinterpret_cast<ReleaseVertexBuffer>(base+kReleaseVertexBuffer);
            engine.heapInit=reinterpret_cast<HeapInit>(base+kHeapInit);engine.allocate=reinterpret_cast<Allocate>(base+kAllocate);
            engine.setRendererData=reinterpret_cast<SetRendererData>(base+kSetRendererData);
            engine.alphaProperty=reinterpret_cast<Construct>(base+kAlphaProperty);
            engine.renderer=reinterpret_cast<void*>(base+kRenderer);engine.heap=reinterpret_cast<void*>(base+kHeap);
            engine.heapState=reinterpret_cast<std::uint32_t*>(base+kHeapState);
            engine.rendererInterface=reinterpret_cast<void**>(base+kRendererInterface);
            ready=true;
            return true;
        }catch(...){spdlog::error("Blood pool preflight failed; blood pools disabled");return false;}
    }

    void wounded(RE::Actor& actor,const RE::NiPoint3& point,float volume) noexcept {
        if(!ready||volume<=0.0f)return;
        try {
            Bones bones{};
            const auto form=actor.GetFormID();
            if(!bonesOf(actor,bones)){spdlog::warn("Blood pool wound on {:08X} skipped: his skeleton has no {}",form,kBones[kTorsoBone]);return;}
            Victim* victim=victimOf(form,true);
            const float room=std::max(0.0f,kMaximumVolume-victim->volume);
            volume=std::min(volume,room);
            if(volume<=0.0f)return;
            victim->volume+=volume;victim->lastWound=seconds();
            const std::size_t nearest=wound_bones::nearest(bones,point);
            const Vec toBone=sub(point,bones[nearest]->world.translate);const float best=dot(toBone,toBone);
            const Vec offset=toLocal(bones[nearest]->world,point);
            spdlog::info("Blood pool wound on {:08X}: {} at {:.1f} units, {:.0f} units^3 (body {:.0f}){}",form,kBones[nearest],std::sqrt(best),volume,victim->volume,
                victim->pooled?", into his pool":"");
            // A corpse already pouring takes the new wound into its pool.
            if(victim->pooled) {
                if(Pool* pool=poolOf(form);pool&&pool->simulating&&!pool->sourcesStopped) {
                    // The new blood starts at the pool's clock: scale it so its
                    // remaining release equals the wound's volume.
                    const float remaining=std::exp(-pool->clock/kBleedSeconds);
                    if(remaining>0.05f)addSource(*pool,point,volume/remaining);
                }
                return;
            }
            for(std::size_t w=0;w<victim->count;++w) {
                auto& wound=victim->wounds[w];
                if(wound.bone==static_cast<std::int8_t>(nearest)&&dot(sub(wound.offset,offset),sub(wound.offset,offset))<4.0f*4.0f){wound.volume+=volume;return;}
            }
            if(victim->count<victim->wounds.size())victim->wounds[victim->count++]={static_cast<std::int8_t>(nearest),offset,volume};
            else victim->wounds[victim->count-1].volume+=volume;
        }catch(...){++refused;}
    }

    void prepare() noexcept {
        try{if(ready)prepareBlueprint();}catch(...){spdlog::error("Blood pool template failed to load; blood pools disabled");}
    }

    void clearSession() noexcept {
        try {
            for(auto& p:pools)if(p)drop(p,"a game was loaded");
            victims.fill(Victim{});
            for(auto& d:dropShapes)d.reset();
        }catch(...){++refused;}
    }
    void update(Services& services,const rock::api::core::Snapshot& frame,std::uint32_t& raycasts,bool enabled) noexcept {
        try {
            if(!ready)return;
            const double now=seconds();
            static double last=now;
            const float frameSeconds=static_cast<float>(std::clamp(now-last,0.0,0.1));last=now;
            if(!enabled) {
                for(auto& p:pools)if(p)drop(p,"blood off");
                victims.fill(Victim{});
                for(auto& d:dropShapes)d.reset();
                return;
            }
            LARGE_INTEGER frameStart{};QueryPerformanceCounter(&frameStart);
            auto* player=RE::PlayerCharacter::GetSingleton();
            const Vec here=player?player->GetPosition():Vec{};
            // Corpses lying still start pouring.
            for(auto& victim:victims) {
                if(!victim.form||victim.pooled||now<victim.nextCheck)continue;
                victim.nextCheck=now+kCheckSeconds;
                auto* actor=actorOf(victim.form);
                if(!actor){victim=Victim{};continue;}
                if(!actor->IsDead(false)){victim.stillSince=victim.deadSince=0;continue;}
                if(victim.deadSince==0)victim.deadSince=now;
                Bones bones{};
                if(!bonesOf(*actor,bones))continue; // his 3D can be rebuilt after the fall
                const Vec torso=bones[kTorsoBone]->world.translate;
                const Vec moved=sub(torso,victim.torso);victim.torso=torso;
                if(dot(moved,moved)>kStillSpeed*kStillSpeed||victim.stillSince==0){victim.stillSince=now;continue;}
                if(now-victim.stillSince<kStillSeconds||now-victim.deadSince<kDeadSeconds)continue;
                spdlog::info("Blood pool: {:08X} lies still at ({:.1f},{:.1f},{:.1f})",victim.form,torso.x,torso.y,torso.z);
                if(!blueprint){victim.pooled=true;continue;} // prepare() found no template at data ready
                start(victim,*actor,bones,now);
            }
            View view{};
            if(auto* hmd=player?player->vrNodes.hmdNode:nullptr) {
                const auto& row=hmd->world.rotate.entry[1]; // a node's rows are its axes in world space; +Y looks ahead
                view={hmd->world.translate,Vec{row[0],row[1],row[2]},true};
            }
            for(auto& pool:pools) {
                if(pool)advance(services,frame,pool,raycasts,now,frameSeconds,here,view);
                if(pool&&pool->attached)anchor(*pool);
            }
            for(std::size_t built=0;built<kBuildsPerFrame;++built) {
                std::unique_ptr<Pool>* next=nullptr;
                for(auto& pool:pools)if(pool&&pool->buildWanted&&(!next||pool->overdue>(*next)->overdue))next=&pool;
                if(!next)break;
                redraw(*next,now);
            }
            for(auto& pool:pools)if(pool&&pool->buildWanted){pool->buildWanted=false;++deferred;}
            if(std::any_of(pools.begin(),pools.end(),[](const auto& p){return p!=nullptr;})) {
                const double spent=microsecondsSince(frameStart);
                frameMicroseconds+=spent;worstFrameMicroseconds=std::max(worstFrameMicroseconds,spent);++frames;
            }
            report(now);
        }catch(...){++refused;}
    }
}
