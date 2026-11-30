#pragma once
#include "SurfacePaintDraw.h"
#include "Decals.h"
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/NetImmerse/NiSmartPointer.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <spdlog/spdlog.h>

// The game-thread half of surface paint that reads nothing from the engine:
// the paint each shape holds, and laying it (wounds' openings, soaks, bruises,
// flushes, speckles, burns, trails, blood in hair). It finds skin only through
// decals' posed-skin queries and reaches the scene only through the functions
// its owner provides, declared below. SurfacePaint.cpp provides them from the
// game; the offline lab from its own loaded actor, so both lay paint with this
// code.
//
// Like SurfacePaintDraw.h it is a part of the one source file that includes
// it: include it in exactly one translation unit of a program.
namespace scissors::surface_paint {
    namespace {
        // ---- Game-thread paint store ----
        constexpr float kHoleReach=3.0f;        // skin within this of the wound takes its hole
        // Every shape whose skin lies within this of the nearest one's takes the
        // hole too: at the neck the head's seam overlaps the body's.
        constexpr float kHoleSeam=1.5f;
        struct Painted {
            RE::NiPointer<RE::NiAVObject> shape;std::uint32_t actor{};std::string name;std::uint32_t triangles{};
            std::array<Capsule,kMaxMarks> marks{};std::array<std::uint32_t,kMaxMarks> generation{};
            std::size_t count{},next{};std::uint64_t touched{};
            std::array<Hole,kMaxHoles> holes{};std::size_t holeCount{},holeNext{};
            std::uint64_t version{};   // names this paint's state: a new one on every change
            // Names what the paint's cell grid is filed from: a new one on every
            // change but a trail's extension inside its filed box (extend).
            std::uint64_t grid{};
            // The marks a run is stretching now, with the end each was filed
            // at: the grid files such a mark kOpenSlack wider round that end,
            // so its end moves that far without leaving its cells.
            std::array<OpenMark,kOpenMarks> open{};std::uint32_t openCount{};
            HairKind hair{};           // hair: painted right after the engine draws it (drawHair)
            SurfaceClass surface{};    // classOf, when the shape took the slot
            bool plating{};            // power armour (Classed::Power): its openings are damage to the plate
            // An item's paint (the player's weapon) has its key and no actor;
            // rigid: an item's shape, painted after its own draw (kItemVertexShader).
            ItemKey item{};bool rigid{};
            [[nodiscard]] bool player() const;
        };
        constexpr std::uint32_t kPlayerForm=0x14;
        bool Painted::player() const {return item.valid()||actor==kPlayerForm;}
        std::uint64_t versionClock{};
        // Any change: rows and grid are new, and every open trail is filed again at the end it has now.
        void changed(Painted& p) {
            p.version=p.grid=++versionClock;
            for(std::uint32_t i=0;i<p.openCount;++i){const auto& m=p.marks[p.open[i].index];p.open[i].bx=m.bx;p.open[i].by=m.by;p.open[i].bz=m.bz;}
        }
        std::uint64_t paintClock{};
        std::uint32_t markClock{};
        std::array<Painted,kMaxShapes> painted{};
        // Game thread: marks laid on the player's weapon and hands since the last report.
        std::atomic<std::uint32_t> weaponMarks{},handMarks{};
        // Game thread: marks laid on hair since the last report (soaks through
        // it and over wounds, speckles, run trails), read by the render thread's report.
        std::atomic<std::uint32_t> hairSoaks{},hairSpeckles{},hairTrails{},hairSinges{};
        // A slot's paint as the draws read it (SlotData): its marks copied when
        // its version changed since `data` last held it, its holes and open
        // trails when what its grid is filed from did.
        void slotDataOf(const Painted& p,SlotData& data) {
            if(data.version==p.version)return;
            data.marks.assign(p.marks.begin(),p.marks.begin()+static_cast<std::ptrdiff_t>(p.count));
            kindsOf(data);
            if(data.grid!=p.grid) {
                data.holes.assign(p.holes.begin(),p.holes.begin()+static_cast<std::ptrdiff_t>(p.holeCount));
                data.open.assign(p.open.begin(),p.open.begin()+p.openCount);
                data.grid=p.grid;
            }
            data.version=p.version;
        }

        // ---- What the owner provides ----
        // Seconds on the paint clock, which every mark's and hole's age is counted from.
        float paintClockNow();
        // The 3D whose skin a hit on the actor is searched in, and his body's
        // (the player's is his third-person body, never his first-person skeleton).
        RE::NiAVObject* skinOf(RE::Actor& actor);
        RE::NiAVObject* bodyOf(RE::Actor& actor);
        // The paint slot of a shape of the actor, taken and classified when it has none.
        Painted* slotFor(RE::Actor& actor,RE::NiAVObject* shape);
        // Hair is painted at its own draw: without that it takes no blood.
        bool hairTakesBlood();

        using P=RE::NiPoint3;
        P cross3(const P& a,const P& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float dot3(const P& a,const P& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        bool unit3(P& v){const float l=std::sqrt(dot3(v,v));if(!(l>1e-6f))return false;v={v.x/l,v.y/l,v.z/l};return true;}
        // A world direction carried into the shape's bind space through the
        // posed triangle's own frame (its two edges and normal, posed and
        // stored), which is the skinning there.
        bool toBind(const decals::PosedShape& posed,std::uint32_t triangle,const P& world,P& out) {
            if(static_cast<std::size_t>(triangle)*3+2>=posed.indices.size())return false;
            const std::uint16_t* v=&posed.indices[static_cast<std::size_t>(triangle)*3];
            if(v[0]>=posed.world.size()||v[1]>=posed.world.size()||v[2]>=posed.world.size())return false;
            const auto edge=[](const P& a,const P& b){return P{b.x-a.x,b.y-a.y,b.z-a.z};};
            const P w1=edge(posed.world[v[0]],posed.world[v[1]]),w2=edge(posed.world[v[0]],posed.world[v[2]]);
            const P b1=edge(posed.bind[v[0]],posed.bind[v[1]]),b2=edge(posed.bind[v[0]],posed.bind[v[2]]);
            P wn=cross3(w1,w2),bn=cross3(b1,b2);
            if(!unit3(wn)||!unit3(bn))return false;
            const float det=dot3(w1,cross3(w2,wn));
            if(std::fabs(det)<1e-9f)return false;
            const float c1=dot3(world,cross3(w2,wn))/det,c2=dot3(world,cross3(wn,w1))/det,c3=dot3(world,cross3(w1,w2))/det;
            out={b1.x*c1+b2.x*c2+bn.x*c3,b1.y*c1+b2.y*c2+bn.y*c3,b1.z*c1+b2.z*c2+bn.z*c3};
            return unit3(out);
        }
    }

    void hole(RE::Actor& actor,const RE::NiPoint3& point,const RE::NiPoint3& into,const RE::NiPoint3& across,float radiusAcross,float radiusSide,float depth,float ragged,HoleProfile profile) noexcept {
        if(!installed()||!(radiusAcross>0.0f)||!(radiusSide>0.0f)||!(depth>0.0f))return;
        try {
            auto* root=skinOf(actor);
            if(!root)return;
            const decals::SkinSession posedOnce;
            std::array<decals::BindPoint,16> found{};
            // Overlays lying on the skin take the hole too; the skin decides
            // where it opens. Strands stand off it and cover the opening: they
            // take its blood (soak), never a cavity.
            const std::size_t count=decals::bindPoints(root,point,kHoleReach,decals::Surfaces::SkinAndHair,found.data(),found.size());
            const decals::BindPoint* nearest=nullptr;
            for(std::size_t i=0;i<count;++i)
                if(!decals::hair(found[i].shape)&&(!nearest||found[i].distance<nearest->distance))nearest=&found[i];
            if(!nearest)return;
            for(std::size_t i=0;i<count;++i) {
                const auto& one=found[i];
                if(one.distance>nearest->distance+kHoleSeam||decals::hairStrands(one.shape))continue;
                decals::PosedShape posed{};
                if(!decals::posedShape(one.shape,posed))continue;
                P axis{},major{};
                if(!toBind(posed,one.triangle,into,axis))continue;
                if(!toBind(posed,one.triangle,across,major))major=P{};
                const float along=dot3(major,axis);
                major={major.x-axis.x*along,major.y-axis.y*along,major.z-axis.z*along};
                if(!unit3(major)) {
                    major=cross3(axis,std::fabs(axis.z)<0.9f?P{0.0f,0.0f,1.0f}:P{1.0f,0.0f,0.0f});
                    if(!unit3(major))continue;
                }
                Painted* slot=slotFor(actor,one.shape);
                const std::size_t index=slot->holeCount<kMaxHoles?slot->holeCount++:slot->holeNext%kMaxHoles;
                ++slot->holeNext;
                const auto& c=one.bind;
                slot->holes[index]={c.x,c.y,c.z,radiusAcross,axis.x,axis.y,axis.z,depth,major.x,major.y,major.z,radiusSide,paintClockNow(),ragged,
                    bandOf(profile,radiusAcross,radiusSide),profile};
            }
        }catch(...){spdlog::error("Surface paint: opening a wound failed");}
    }

    namespace {
        Mark markOf(RE::Actor& actor,RE::NiAVObject* shape,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength,MarkKind kind) {
            if(!installed()||!shape||!(radius>0.0f))return {};
            Painted* slot=slotFor(actor,shape);
            const std::size_t index=slot->count<kMaxMarks?slot->count++:slot->next%kMaxMarks;
            ++slot->next;
            slot->marks[index]={from.x,from.y,from.z,radius,to.x,to.y,to.z,std::clamp(strength,0.0f,1.0f),paintClockNow(),static_cast<float>(kind)};
            if(++markClock==0)++markClock;
            slot->generation[index]=markClock;
            return {static_cast<std::uint32_t>(slot-painted.data()),static_cast<std::uint32_t>(index),markClock};
        }
        // Marks on every body shape of `surfaces` within radius of point. The
        // mark is a ball of that radius round the point, and a shape whose
        // skin lies `distance` from the point is cut by it in a disc of
        // radius sqrt(radius^2 - distance^2) round its nearest point, fainter
        // the farther it lies: laid at the full radius there, a wound on one
        // part painted a whole patch on every sleeve, hand, thigh or lock of
        // hair that came within its radius. A disc under kSpreadSmallest is not laid.
        constexpr float kSpreadSmallest=0.25f;
        void spread(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength,MarkKind kind,decals::Surfaces surfaces) {
            auto* root=skinOf(actor);
            if(!root)return;
            std::array<decals::BindPoint,16> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,radius,surfaces,found.data(),found.size());
            }
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                const float cut=std::sqrt(std::max(0.0f,radius*radius-hit.distance*hit.distance));
                if(cut<kSpreadSmallest)continue;
                if(markOf(actor,hit.shape,hit.bind,hit.bind,cut,strength*cut/radius,kind).generation&&surfaces==decals::Surfaces::SkinAndHair&&decals::hair(hit.shape))
                    ++(kind==MarkKind::Speckle?hairSpeckles:kind==MarkKind::Burn?hairSinges:hairSoaks);
            }
        }
    }

    Mark mark(RE::Actor& actor,RE::NiAVObject* shape,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept {
        try{return markOf(actor,shape,from,to,radius,strength,MarkKind::Blood);}catch(...){return {};}
    }

    void extend(const Mark& handle,const RE::NiPoint3& to,float strength) noexcept {
        if(!handle.generation||handle.slot>=kMaxShapes||handle.index>=kMaxMarks)return;
        auto& p=painted[handle.slot];
        if(!p.shape||p.generation[handle.index]!=handle.generation)return;
        auto& m=p.marks[handle.index];
        m.bx=to.x;m.by=to.y;m.bz=to.z;m.strength=std::clamp(strength,0.0f,1.0f);m.made=paintClockNow();
        // Within its filed box only the marks' rows change (OpenMark).
        OpenMark* open=nullptr;
        for(std::uint32_t i=0;i<p.openCount&&!open;++i)if(p.open[i].index==handle.index&&p.open[i].generation==handle.generation)open=&p.open[i];
        if(open&&std::fabs(m.bx-open->bx)<=kOpenSlack&&std::fabs(m.by-open->by)<=kOpenSlack&&std::fabs(m.bz-open->bz)<=kOpenSlack){p.version=++versionClock;return;}
        if(!open&&p.openCount<p.open.size())p.open[p.openCount++]={handle.index,handle.generation};
        changed(p);
    }

    namespace {
        // Hair stands off the skin: FaceGen hairlines about 1 unit, a full
        // head's strands a few units in layered cards, buns and long hair
        // farther. A line along the skin's outward normal from just under it
        // meets all of it within kHairStand.
        constexpr float kHairUnder=0.25f,kHairStand=12.0f;
        // Blood on the skin reaches only hair that lies on it there: a shape
        // whose innermost layer stands farther than this off the skin point
        // (long hair hanging beside a cheek, a shoulder or the chest) is not
        // touching it and takes nothing.
        constexpr float kHairLies=2.5f;
        // Overlays lie up to about 1 unit off the skin (vanilla FaceGen heads):
        // one the normal's line misses is taken within this of the skin point.
        constexpr float kHairReach=1.5f;
        // A run wicks into hair along its strands, wider than its trail on skin.
        constexpr float kHairWick=1.5f;
        // The skin's outward normal at a bind point, as posed now: the posed
        // triangle's, turned to agree with the stored normals (skin triangles
        // wind out of the body where the shape stores none).
        bool outwardAt(const decals::BindPoint& at,P& out) {
            decals::PosedShape posed{};
            if(!decals::posedShape(at.shape,posed)||static_cast<std::size_t>(at.triangle)*3+2>=posed.indices.size())return false;
            const std::uint16_t* v=&posed.indices[static_cast<std::size_t>(at.triangle)*3];
            if(v[0]>=posed.world.size()||v[1]>=posed.world.size()||v[2]>=posed.world.size())return false;
            const auto edge=[](const P& a,const P& b){return P{b.x-a.x,b.y-a.y,b.z-a.z};};
            out=cross3(edge(posed.world[v[0]],posed.world[v[1]]),edge(posed.world[v[0]],posed.world[v[2]]));
            if(posed.normals.size()==posed.bind.size()) {
                const P facing=cross3(edge(posed.bind[v[0]],posed.bind[v[1]]),edge(posed.bind[v[0]],posed.bind[v[2]]));
                const auto& a=posed.normals[v[0]];const auto& b=posed.normals[v[1]];const auto& c=posed.normals[v[2]];
                if(dot3(facing,P{a.x+b.x+c.x,a.y+b.y+c.y,a.z+b.z+c.z})<0.0f)out={-out.x,-out.y,-out.z};
            }
            return unit3(out);
        }
        // The hair over a skin point (world) along its outward normal, from the
        // skin, at most `capacity` shapes, nearest the skin first.
        std::size_t hairOver(RE::NiAVObject* root,const P& point,const P& outward,decals::HairCrossing* out,std::size_t capacity) {
            const P start{point.x-outward.x*kHairUnder,point.y-outward.y*kHairUnder,point.z-outward.z*kHairUnder};
            std::size_t count=decals::crossHair(root,start,outward,kHairStand+kHairUnder,out,capacity);
            count=static_cast<std::size_t>(std::remove_if(out,out+count,[](const decals::HairCrossing& c){return c.first>kHairUnder+kHairLies;})-out);
            std::sort(out,out+count,[](const decals::HairCrossing& a,const decals::HairCrossing& b){return a.first<b.first;});
            return count;
        }
        // A soak through the hair over a skin point: on each hair shape the
        // outward normal crosses, one capsule from its innermost layer to its
        // outermost, so every card between them takes it.
        void soakHairOver(RE::Actor& actor,RE::NiAVObject* root,const P& point,float radius,float strength) {
            std::array<decals::BindPoint,8> found{};
            const std::size_t count=decals::bindPoints(root,point,kHoleReach,decals::Surfaces::Skin,found.data(),found.size());
            const decals::BindPoint* nearest=nullptr;
            for(std::size_t i=0;i<count;++i)if(!nearest||found[i].distance<nearest->distance)nearest=&found[i];
            P outward{};
            if(!nearest||!outwardAt(*nearest,outward))return;
            std::array<decals::HairCrossing,kHairLayers> over{};
            const std::size_t layers=hairOver(root,point,outward,over.data(),over.size());
            for(std::size_t i=0;i<layers;++i)
                if(markOf(actor,over[i].shape,over[i].firstBind,over[i].lastBind,radius,strength,MarkKind::Blood).generation)++hairSoaks;
        }
    }

    void hairTrail(RE::Actor& actor,HairTrail& open,const RE::NiPoint3& from,const RE::NiPoint3& to,const RE::NiPoint3& outward,float radius,float strength) noexcept {
        try {
            auto* root=skinOf(actor);
            P normal=outward;
            if(!installed()||!hairTakesBlood()||!root||!(radius>0.0f)){open={};return;}
            const bool along=unit3(normal);
            const decals::SkinSession posedOnce;
            // Where the trail lies on each hair shape over the skin point: the
            // shape's outermost crossing of the outward normal (its visible
            // top), or else an overlay's nearest point within kHairReach.
            struct Lay {RE::NiAVObject* shape{};P bind{};};
            using Lays=std::array<Lay,kHairLayers>;
            const auto layOver=[&](const RE::NiPoint3& point,Lays& lays)->std::size_t {
                std::size_t count=0;
                std::array<decals::HairCrossing,kHairLayers> over{};
                const std::size_t layers=along?hairOver(root,point,normal,over.data(),over.size()):0;
                for(std::size_t i=0;i<layers;++i)lays[count++]={over[i].shape,over[i].lastBind};
                if(count)return count;
                std::array<decals::BindPoint,16> found{};
                const std::size_t nearby=decals::bindPoints(root,point,kHairReach,decals::Surfaces::HairOverlay,found.data(),found.size());
                const decals::BindPoint* best=nullptr;
                for(std::size_t i=0;i<nearby;++i)if(!best||found[i].distance<best->distance)best=&found[i];
                if(best)lays[count++]={best->shape,best->bind};
                return count;
            };
            Lays heads{},tails{};
            const std::size_t count=layOver(to,heads);
            std::size_t tailCount=0;bool tailsRead=false;
            HairTrail next{};
            for(std::size_t i=0;i<count;++i) {
                // Still the same mark on this shape: it stretches to the head.
                bool extended=false;
                for(const auto& m:open) {
                    if(!m.generation||m.slot>=kMaxShapes||m.index>=kMaxMarks)continue;
                    const auto& p=painted[m.slot];
                    if(p.shape.get()!=heads[i].shape||p.generation[m.index]!=m.generation)continue;
                    extend(m,heads[i].bind,strength);next[i]=m;extended=true;break;
                }
                if(extended)continue;
                if(!tailsRead){tailCount=layOver(from,tails);tailsRead=true;}
                P tail=heads[i].bind;
                for(std::size_t j=0;j<tailCount;++j)if(tails[j].shape==heads[i].shape){tail=tails[j].bind;break;}
                next[i]=markOf(actor,heads[i].shape,tail,heads[i].bind,radius*kHairWick,strength,MarkKind::Blood);
                if(next[i].generation)++hairTrails;
            }
            open=next;
        }catch(...){open={};}
    }

    void soak(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!installed())return;
        try {
            spread(actor,point,radius,strength,MarkKind::Blood,decals::Surfaces::SkinAndHair);
            auto* root=skinOf(actor);
            if(hairTakesBlood()&&root){const decals::SkinSession posedOnce;soakHairOver(actor,root,point,radius,strength);}
        }catch(...){spdlog::error("Surface paint: soaking a wound failed");}
    }

    namespace {
        // A line's mark on each hair shape it crosses within length of start,
        // from its first crossing to its last (a soak or a singe), and a
        // speckle at the first where speckleRadius is above zero.
        void acrossHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength,MarkKind kind,float speckleRadius,float speckleStrength) {
            auto* root=skinOf(actor);
            if(!root)return;
            const decals::SkinSession posedOnce;
            std::array<decals::HairCrossing,kHairLayers> crossed{};
            const std::size_t count=decals::crossHair(root,start,direction,length,crossed.data(),crossed.size());
            for(std::size_t i=0;i<count;++i) {
                const auto& c=crossed[i];
                if(markOf(actor,c.shape,c.firstBind,c.lastBind,radius,strength,kind).generation)++(kind==MarkKind::Burn?hairSinges:hairSoaks);
                if(speckleRadius>0.0f&&markOf(actor,c.shape,c.firstBind,c.firstBind,speckleRadius,speckleStrength,MarkKind::Speckle).generation)++hairSpeckles;
            }
        }
    }

    void throughHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength,float speckleRadius,float speckleStrength) noexcept {
        if(!installed()||!hairTakesBlood()||!(radius>0.0f)||!(length>0.0f))return;
        try{acrossHair(actor,start,direction,length,radius,strength,MarkKind::Blood,speckleRadius,speckleStrength);}
        catch(...){spdlog::error("Surface paint: laying blood through hair failed");}
    }

    void singeHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength) noexcept {
        if(!installed()||!hairTakesBlood()||!(radius>0.0f)||!(length>0.0f))return;
        try{acrossHair(actor,start,direction,length,radius,strength,MarkKind::Burn,0.0f,0.0f);}
        catch(...){spdlog::error("Surface paint: singeing hair failed");}
    }

    namespace {
        // One capsule of `kind` from `from` to `to` (world, on the skin) on every bare-skin shape both ends reach.
        void bareSkinAlong(RE::Actor& actor,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength,MarkKind kind) {
            auto* root=skinOf(actor);
            if(!root)return;
            const decals::SkinSession posedOnce;
            std::array<decals::BindPoint,16> starts{},ends{};
            const std::size_t first=decals::bindPoints(root,from,radius,decals::Surfaces::BareSkin,starts.data(),starts.size());
            const std::size_t last=decals::bindPoints(root,to,radius,decals::Surfaces::BareSkin,ends.data(),ends.size());
            for(std::size_t i=0;i<first;++i)
                for(std::size_t j=0;j<last;++j)
                    if(ends[j].shape==starts[i].shape){markOf(actor,starts[i].shape,starts[i].bind,ends[j].bind,radius,strength,kind);break;}
        }
    }

    void bruise(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!installed())return;
        try{spread(actor,point,radius,strength,MarkKind::Bruise,decals::Surfaces::BareSkin);}catch(...){spdlog::error("Surface paint: laying a bruise failed");}
    }

    void bruiseAlong(RE::Actor& actor,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept {
        if(!installed()||!(radius>0.0f))return;
        try{bareSkinAlong(actor,from,to,radius,strength,MarkKind::Bruise);}catch(...){spdlog::error("Surface paint: laying a bruise failed");}
    }

    void flush(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!installed())return;
        try{spread(actor,point,radius,strength,MarkKind::Flush,decals::Surfaces::BareSkin);}catch(...){spdlog::error("Surface paint: laying a trauma flush failed");}
    }

    void flushAlong(RE::Actor& actor,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept {
        if(!installed()||!(radius>0.0f))return;
        try{bareSkinAlong(actor,from,to,radius,strength,MarkKind::Flush);}catch(...){spdlog::error("Surface paint: laying a trauma flush failed");}
    }

    void speckle(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!installed())return;
        try{spread(actor,point,radius,strength,MarkKind::Speckle,decals::Surfaces::SkinAndHair);}catch(...){spdlog::error("Surface paint: laying a blood speckle failed");}
    }

    void burn(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        if(!installed())return;
        try{spread(actor,point,radius,strength,MarkKind::Burn,decals::Surfaces::SkinAndHair);}catch(...){spdlog::error("Surface paint: laying a burn failed");}
    }

    namespace {
        // A flame stream hits a body many times a second, and each hit laying
        // its own mark would fill the shape's 1024 with one burst. A hit
        // feeds the burn nearest it on each shape (any age: a later burst
        // over an old burn builds on it) when it lies within kFlameMerge of
        // their two radii from that burn's capsule: kFlameFeed more strength
        // (the char core grows from 0.5), kFlameGrow more radius up to
        // kFlameRadiusMax, the capsule's nearer end moved onto a hit beyond
        // its ends and half a radius out (at most kFlameLengthMax long), and
        // its flush fresh again. Farther away it lays a new burn where it
        // hit: burns that close together merge, so a stream cannot pile them
        // up, and a hit never feeds a burn on another part of the body.
        constexpr float kFlameMerge=0.75f,kFlameFeed=0.06f,kFlameGrow=0.25f,kFlameRadiusMax=10.0f,kFlameLengthMax=14.0f;
        P sub3(const P& a,const P& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        P along3(const P& from,const P& to,float most) {
            P d=sub3(to,from);const float l=std::sqrt(dot3(d,d));
            if(!(l>most))return to;
            return {from.x+d.x*most/l,from.y+d.y*most/l,from.z+d.z*most/l};
        }
        // Feeds one burn with a hit at q (bind space), reached 0..1.
        void feed(Capsule& k,const P& q,float radius,float reached,float now) {
            const P a{k.ax,k.ay,k.az},b{k.bx,k.by,k.bz},ab=sub3(b,a);
            const float span=dot3(ab,ab),t=span>1e-6f?dot3(sub3(q,a),ab)/span:0.5f;
            const P on{a.x+ab.x*std::clamp(t,0.0f,1.0f),a.y+ab.y*std::clamp(t,0.0f,1.0f),a.z+ab.z*std::clamp(t,0.0f,1.0f)};
            const P off=sub3(q,on);
            if(dot3(off,off)>0.25f*k.radius*k.radius) {
                if(t>=0.5f){const P e=along3(a,q,kFlameLengthMax);k.bx=e.x;k.by=e.y;k.bz=e.z;}
                else{const P e=along3(b,q,kFlameLengthMax);k.ax=e.x;k.ay=e.y;k.az=e.z;}
            }
            k.strength=std::min(1.0f,k.strength+kFlameFeed*reached);
            k.radius=std::min(kFlameRadiusMax,std::max(k.radius,radius)+kFlameGrow*reached);
            k.made=now;
        }
    }

    Burned flameBurn(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept {
        Burned out{};
        if(!installed()||!(radius>0.0f))return out;
        try {
            auto* root=skinOf(actor);
            if(!root)return out;
            std::array<decals::BindPoint,16> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,radius,decals::Surfaces::SkinAndHair,found.data(),found.size());
            }
            const float now=paintClockNow();
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                // The flame's ball cuts this shape in a smaller disc the farther its skin lies (spread).
                const float cut=std::sqrt(std::max(0.0f,radius*radius-hit.distance*hit.distance));
                if(cut<kSpreadSmallest)continue;
                const float reached=cut/radius;
                Painted* slot=slotFor(actor,hit.shape);
                Capsule* nearest=nullptr;float closest=0.0f;
                for(std::size_t m=0;m<slot->count;++m) {
                    auto& k=slot->marks[m];
                    if(k.kind<2.5f||k.kind>3.5f)continue;
                    const P a{k.ax,k.ay,k.az},ab=sub3(P{k.bx,k.by,k.bz},a);
                    const float span=dot3(ab,ab),t=span>1e-6f?std::clamp(dot3(sub3(hit.bind,a),ab)/span,0.0f,1.0f):0.0f;
                    const P off=sub3(hit.bind,P{a.x+ab.x*t,a.y+ab.y*t,a.z+ab.z*t});
                    const float share=std::sqrt(dot3(off,off))/(k.radius+cut);
                    if(!nearest||share<closest){nearest=&k;closest=share;}
                }
                if(nearest&&closest<=kFlameMerge) {
                    feed(*nearest,hit.bind,cut,reached,now);changed(*slot);++out.fed;
                    continue;
                }
                if(markOf(actor,hit.shape,hit.bind,hit.bind,cut,strength*reached,MarkKind::Burn).generation) {
                    ++out.laid;
                    if(decals::hair(hit.shape))++hairSinges;
                }
            }
        }catch(...){spdlog::error("Surface paint: laying a flame burn failed");}
        return out;
    }

    std::size_t handSoak(RE::Actor& player,const RE::NiPoint3& point,float reach,float radius,float strength) noexcept {
        if(!installed()||!(reach>0.0f)||!(radius>0.0f))return 0;
        try {
            auto* root=bodyOf(player);
            if(!root)return 0;
            std::array<decals::BindPoint,8> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,reach,decals::Surfaces::Skin,found.data(),found.size());
            }
            std::size_t laid{};
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                const float reached=std::clamp(1.0f-hit.distance/reach,0.3f,1.0f);
                if(markOf(player,hit.shape,hit.bind,hit.bind,radius,strength*reached,MarkKind::Blood).generation)++laid;
            }
            handMarks.fetch_add(static_cast<std::uint32_t>(laid),std::memory_order_relaxed);
            return laid;
        }catch(...){spdlog::error("Surface paint: laying blood on the player's hands failed");return 0;}
    }
    float wetBloodAt(RE::Actor& actor,const RE::NiPoint3& point,float reach) noexcept {
        try {
            auto* root=skinOf(actor);
            if(!root||!(reach>0.0f))return 0.0f;
            std::array<decals::BindPoint,8> found{};
            std::size_t count{};
            {
                const decals::SkinSession posedOnce;
                count=decals::bindPoints(root,point,reach,decals::Surfaces::Skin,found.data(),found.size());
            }
            // Wet: kBloodAgeing's thick blood is fresh 75 s; an opening bleeds
            // until a thick crust would have formed, 480 s.
            constexpr float kWetSeconds=75.0f,kOpenSeconds=480.0f;
            const float now=paintClockNow();
            float wet=0.0f;
            for(std::size_t i=0;i<count;++i) {
                const auto& hit=found[i];
                const Painted* slot=nullptr;
                for(const auto& p:painted)if(p.shape.get()==hit.shape){slot=&p;break;}
                if(!slot)continue;
                const P& q=hit.bind;
                for(std::size_t m=0;m<slot->count;++m) {
                    const auto& k=slot->marks[m];
                    if(k.kind>0.5f&&k.kind<1.5f)continue;   // a bruise is not blood
                    if(k.kind>2.5f&&k.kind<3.5f)continue;   // nor is a burn
                    if(k.kind>4.5f)continue;                // nor a flush
                    const float age=now-k.made;
                    if(age<0.0f||age>kWetSeconds)continue;
                    const P ab{k.bx-k.ax,k.by-k.ay,k.bz-k.az},aq{q.x-k.ax,q.y-k.ay,q.z-k.az};
                    const float span=dot3(ab,ab);
                    const float t=span>1e-8f?std::clamp(dot3(aq,ab)/span,0.0f,1.0f):0.0f;
                    const P d{aq.x-ab.x*t,aq.y-ab.y*t,aq.z-ab.z*t};
                    if(dot3(d,d)>1.69f*k.radius*k.radius)continue;
                    wet=std::max(wet,k.strength*(1.0f-age/kWetSeconds));
                }
                for(std::size_t h=0;h<slot->holeCount;++h) {
                    const auto& o=slot->holes[h];
                    if(o.profile==HoleProfile::LaserBurn||o.profile==HoleProfile::PlasmaBurn)continue;
                    const float age=now-o.made;
                    if(age<0.0f||age>kOpenSeconds)continue;
                    const P d{q.x-o.cx,q.y-o.cy,q.z-o.cz};
                    const float r=std::max(o.rAcross,o.rSide)+o.band;
                    if(dot3(d,d)>r*r)continue;
                    wet=std::max(wet,1.0f-age/kOpenSeconds);
                }
            }
            return wet;
        }catch(...){return 0.0f;}
    }

}
