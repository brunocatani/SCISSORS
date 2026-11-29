#include "Blood.h"
#include "BodyCuts.h"
#include "GoreInsides.h"
#include "ActorHits.h"
#include "BloodArtCatalogue.h"
#include "BloodPools.h"
#include "DeathVoices.h"
#include "Decals.h"
#include "NativeMeleeBridge.h"
#include "Profile.h"
#include "BodyRuns.h"
#include "Calibres.h"
#include "SurfacePaint.h"
#include "WeaponBlood.h"
#include "WorldPaint.h"
#include "VanillaBlood.h"
#include "WoundBones.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <RE/Bethesda/TESRace.h>
#include <RE/NetImmerse/NiNode.h>
#include <ROCK/Collision.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <spdlog/spdlog.h>

namespace scissors::blood {
    namespace {
        namespace collision=rock::api::collision;
        using Vec=RE::NiPoint3;
        // The vanilla handler (run first by actor_hits) keeps its own skinned
        // and spray decals; SCISSORS' spatter, and its wound decals where surface
        // paint gives the wound no shape (paints), are placed on top of them.
        // A strike that opens the skin where it lands (not a blade already inside).
        bool opens(native_melee::Phase phase) {
            return phase==native_melee::Phase::Contact||phase==native_melee::Phase::Entry||phase==native_melee::Phase::Draw;
        }
        bool installed{};
        std::atomic<bool> enabled{};
        constexpr float kGamePerMeter=69.99f;
        constexpr float kGravity=9.81f*kGamePerMeter;
        constexpr float kChordSeconds=0.08f,kMaximumFlightSeconds=1.2f;

        Vec add(const Vec& a,const Vec& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        Vec mul(const Vec& a,float s){return {a.x*s,a.y*s,a.z*s};}
        float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        Vec cross(const Vec& a,const Vec& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        float length(const Vec& a){return std::sqrt(dot(a,a));}
        bool unit(const Vec& value,Vec& out) {
            const float l=length(value);if(!std::isfinite(l)||l<1.0e-4f)return false;
            out=mul(value,1.0f/l);return true;
        }
        Vec perpendicular(const Vec& n) {
            Vec out{};unit(cross(std::abs(n.z)<0.9f?Vec{0,0,1}:Vec{1,0,0},n),out);return out;
        }
        // The part of v lying in the surface with unit normal n, as a unit vector.
        bool onSurface(const Vec& v,const Vec& n,Vec& out){return unit(sub(v,mul(n,dot(v,n))),out);}
        // xorshift32: spatter shape only, never gameplay state.
        struct Random {
            std::uint32_t state{0x9E3779B9u};
            float next(){state^=state<<13;state^=state>>17;state^=state<<5;return static_cast<float>(state>>8)*(1.0f/16777216.0f);}
            float range(float a,float b){return a+(b-a)*next();}
        };

        // Blood art in SCISSORS.esp (data/plugin/SCISSORS): the
        // single-texture families of BloodArtCatalogue.h (No Subtextures,
        // sub-texture 0xFF). Directional art has its motion toward the top of
        // the image.
        constexpr char kPlugin[]="SCISSORS.esp";
        using art::Family;
        // Written once on the main thread at game data ready, before any hit;
        // read-only afterwards. Hits use the art only once artBound is set.
        std::array<std::array<RE::BGSTextureSet*,16>,art::kFamilies.size()> singles{};
        std::atomic<bool> artBound{};
        struct Choice {RE::BGSTextureSet* set{};std::uint8_t subTexture{};float canvasWidth{1.0f},canvasHeight{1.0f};std::uint16_t variant{};};
        const art::FamilyInfo& info(Family family){return art::kFamilies[static_cast<std::size_t>(family)];}
        const char* name(Family family){return art::kFamilyNames[static_cast<std::size_t>(family)];}
        float lerp(const float (&range)[2],float t){return range[0]+(range[1]-range[0])*std::clamp(t,0.0f,1.0f);}

        // What made a wound decides how it looks, as Blade & Sorcery's damager
        // types do: read from the hit's ammo, the weapon's mod-association
        // keywords (ma_*, which survive mods and leveled copies), a creature's
        // unarmed weapon form, and only then the animation type, which alone
        // misleads (the Super Sledge is a two-handed "sword").
        enum class Cause : std::uint8_t {
            Ballistic,Shotgun,Laser,Plasma,Flame,Syringe,Shrapnel,PlasmaBlast,Bloodless,
            Knife,Sword,Machete,Shishkebab,Axe,Ripper,
            Fist,BoxingGlove,Knuckles,PowerFist,Gauntlet,
            LightBlunt,Blunt,Sledge,SuperSledge,GunBash,
            Bite,SmallBite,Scratch,Claw,Pincer,Sting,Crush,HeavyCrush,None};
        constexpr const char* kCauses[]{"ballistic","shotgun","laser","plasma","flame","syringe","shrapnel","plasma blast","bloodless",
            "knife","sword","machete","shishkebab","axe","ripper","fist","boxing glove","knuckles","power fist","gauntlet",
            "light blunt","blunt","sledgehammer","super sledge","gun bash","bite","small bite","scratch","claw","pincer","sting","crush","heavy crush","none"};
        // Rounds (calibres::kRows, Flying BRICKS' registry), resolved at data
        // ready and read-only afterwards: a bullet's diameter and energy, by the
        // vanilla ammunition form or by the projectile form a round fires.
        struct Round {const RE::TESForm* form{};float diameter{},energy{};};
        std::vector<Round> rounds;
        std::atomic<bool> roundsBound{false};
        const Round* roundOf(std::uint32_t ammoForm) {
            if(!ammoForm||!roundsBound.load(std::memory_order_acquire))return nullptr;
            const auto find=[](const RE::TESForm* form)->const Round* {
                const auto it=std::lower_bound(rounds.begin(),rounds.end(),form,[](const Round& r,const RE::TESForm* f){return r.form<f;});
                return it!=rounds.end()&&it->form==form?&*it:nullptr;
            };
            auto* ammo=RE::TESForm::GetFormByID(ammoForm);
            if(!ammo)return nullptr;
            if(const Round* r=find(ammo))return r;
            auto* record=ammo->As<RE::TESAmmo>();
            return record&&record->data.projectile?find(record->data.projectile):nullptr;
        }
        // A shotgun hit is one pellet (00 buck), not the shell's bore, and carries its share of the shell's energy.
        constexpr float kPelletDiameter=0.33f,kPellets=9.0f;
        // Fallout4.esm keywords (KYWD) the classification reads, resolved at data ready.
        enum class Keyword : std::uint8_t {
            Knife,Switchblade,Machete,ChineseSword,RevolutionarySword,Shishkebab,ShishkebabType,Ripper,RipperType,HandySaw,HandyPincher,
            BoxingGlove,Knuckles,PowerFist,DeathclawGauntlet,Baton,WalkingCane,RollingPin,PoolCue,
            BaseballBat,LeadPipe,PipeWrench,TireIron,Board,Sledgehammer,SuperSledge,
            Laser,Plasma,Flamer,Cryolator,GammaGun,Explosive,Grenade,Mine,PlasmaGrenade,PlasmaMine,CryoGrenade,CryoMine,
            PulseGrenade,PulseMine,NukaGrenade,NukaMine,Molotov,
            Robot,Synth,Turret,LibertyPrime,Ghoul,FeralGhoul,Human,Pistol,Count};
        constexpr std::array<std::uint32_t,static_cast<std::size_t>(Keyword::Count)> kKeywords{
            0x187A0B,0x187846,0x187850,0x18782C,0x18783D,0x14EC5B,0x225768,0x188A8F,0x225767,0x0B1D2C,0x0B1D2E,
            0x187A21,0x0E7FB4,0x185D00,0x187A07,0x185D1B,0x185D12,0x185D0F,0x18782A,
            0x184A2D,0x187814,0x187820,0x185D24,0x0E7FB3,0x184A2F,0x0690B0,
            0x092A84,0x092A85,0x148432,0x22575F,0x225762,0x04C922,0x10C415,0x10C414,0x21968D,0x219689,0x21968B,0x219686,
            0x21968E,0x219687,0x21968C,0x219688,0x21A29F,
            0x02CB73,0x10C3CE,0x0B2BF3,0x10D529,0x0EAFB7,0x06B4F2,0x02CB72,0x04A0A0};
        std::array<const RE::BGSKeyword*,static_cast<std::size_t>(Keyword::Count)> keywords{};
        // Fallout4.esm ammunition (AMMO).
        constexpr std::uint32_t kShotgunShell=0x01F673,kFusionCell=0x0C1897,kFusionCore=0x075FE4,kAlienBlaster=0x1025AA,
            kPlasmaCartridge=0x01DBB7,kFlamerFuel=0x0CAC78,kFlare=0x1025AE,kCryoCell=0x18ABE2,kGammaCell=0x0DF279,
            kSyringer=0x18506B,kMissile=0x0CABA3,kMiniNuke=0x0E6B2E;

        // How a wound is drawn: its art family and size (t across the family's
        // visible range), how the art's top is laid on the skin and how its
        // spatter flies.
        // Lay: Motion along the stroke across the skin (cuts, grazes, rakes);
        // Upright, bleeding down (gunshots); Spin, at random (round marks);
        // Edge along the blade's width (a stab's slit); Across the stroke (the
        // split under a bar or a rifle butt lies along it, across its swing).
        enum class Lay : std::uint8_t {Motion,Upright,Spin,Edge,Across};
        enum class Spray : std::uint8_t {Burn,Cut,Stab,Blunt,Punch,Shot};
        constexpr const char* kSprays[]{"burn","cut","stab","blunt","punch","shot"};
        struct Plan {Family family{};float t{};Lay lay{};Spray spray{};bool valid{};};

        // One hit, copied on the hit thread for the game thread. Velocity is the
        // striker's (or projectile's) travel in game units per second.
        // weapon and ammo: the forms the native hit carries, logged with its wound.
        // skin: point lies on the posed skin, not on a collision capsule; exit:
        // where a bullet's line leaves the skin; grazes: a bullet that only
        // skimmed it. range: from the attacker, game units (0: unknown).
        // swing: PhysicalMelee's swing of the strike (0: not SCISSORS' strike).
        // damage: the hit's health damage, which sizes the blood it lets out.
        // prior: blows this target took shortly before this one (melee only), which deepen it.
        // humanHead: his race wears the human head (humans and ghouls, not
        // feral ghouls), the only head whose face blunt blows injure (faceBlow).
        // line, lineDirection, lineToSkin: the stroke's line onSkin searched
        // (its start, unit direction) and how far along it the skin begins (the
        // whole search for a line through hair alone): the hair it crossed
        // first bleeds where it did (surface_paint::throughHair).
        // Where a hit landed, as the engine's body part for it says: what a
        // round has to break there besides flesh (leaves).
        enum class Spot : std::uint8_t {Torso,Head,Limb};
        constexpr const char* kSpots[]{"torso","head","limb"};
        // BGSBodyPartDefs::LIMB_ENUM: the head's parts are 1, 2, 5 and 16
        // (head, eye, second head part, brain), arms 6 to 9, legs 10 to 15.
        constexpr Spot spotOf(std::uint32_t limb) {
            if(limb==1||limb==2||limb==5||limb==16)return Spot::Head;
            return limb>=6&&limb<=15?Spot::Limb:Spot::Torso;
        }
        struct Hit {
            Vec point,outward,velocity,exit,exitOutward,edge,line,lineDirection;float lineToSkin{};
            // spot: the body part struck. handgun: fired from a weapon with
            // the pistol keyword, which sizes a round the registry does not know.
            Spot spot{};bool handgun{};
            Cause cause{};Plan plan{};blade::Stroke stroke{};native_melee::Phase phase{};
            std::uint32_t target{},weapon{},ammo{},swing{},prior{};float depth{},range{},damage{},bladeWidth{},bladeThickness{};
            bool skin{},exits{},grazes{},ghoul{},humanHead{};
            bool stays{}; // a round that had a body to cross and stopped in it (leaves)
            bool unstruck{}; // blood::entered's stab: no hit thread placed its wound
            // The skin it struck is power armour (surface_paint::plating):
            // it marks the plate (plateDamage) and nothing bleeds: no wound
            // decal, spatter, bleeding site, soak, run, pool or weapon blood.
            bool plated{};
        };
        // The round behind a bullet hit: its diameter and energy, a shotgun pellet's share for shells.
        struct Bore {float diameter{},energy{};bool known{};};
        Bore boreOf(const Hit& hit) {
            const Round* round=roundOf(hit.ammo);
            if(!round)return {};
            if(hit.cause==Cause::Shotgun)return {kPelletDiameter,round->energy/kPellets,true};
            return {round->diameter,round->energy,true};
        }
        // Blows build on each other: each earlier blow on the same target
        // within kBlowMemoryMs of the last one makes the next wound larger
        // (kBlowGrowth of its family's size range) and its spatter fuller
        // (kBlowSpatter more drops), up to kBlowsCounted blows.
        constexpr std::uint64_t kBlowMemoryMs=30000;
        constexpr std::uint32_t kBlowsCounted=5;
        constexpr float kBlowGrowth=0.08f,kBlowSpatter=0.15f;
        struct Blows {std::uint32_t target{},count{};std::uint64_t last{};};
        std::mutex blowLock;
        std::array<Blows,16> blows{};
        std::uint32_t priorBlows(std::uint32_t target) {
            const auto now=GetTickCount64();
            std::scoped_lock lock(blowLock);
            Blows* slot=nullptr;
            for(auto& b:blows)if(b.target==target&&now-b.last<=kBlowMemoryMs){slot=&b;break;}
            if(!slot) {
                slot=&blows[0];
                for(auto& b:blows)if(b.last<slot->last)slot=&b; // the stalest slot
                *slot={target,0,now};
            }
            const auto prior=std::min(slot->count,kBlowsCounted);
            ++slot->count;slot->last=now;
            return prior;
        }
        bool melee(Cause cause) {
            switch(cause) {
            case Cause::Ballistic:case Cause::Shotgun:case Cause::Laser:case Cause::Plasma:case Cause::Flame:
            case Cause::Syringe:case Cause::Shrapnel:case Cause::PlasmaBlast:case Cause::Bloodless:case Cause::None:return false;
            default:return true;
            }
        }
        std::mutex queueLock;
        std::array<Hit,32> queue{};std::size_t queued{};
        // wounds: every wound laid, as a decal or by surface paint alone (paintedWounds).
        std::atomic<std::uint64_t> hits{},wounds{},paintedWounds{},refusedWounds{},overflow{},failures{},vanillaTicks{},woundTicks{},bloodless{};
        // Worst single hit in the report window: one slow hit is a hitch the totals hide.
        std::atomic<std::uint64_t> vanillaPeak{},woundPeak{};
        void raise(std::atomic<std::uint64_t>& peak,std::uint64_t value) noexcept {
            for(auto seen=peak.load(std::memory_order_relaxed);value>seen&&!peak.compare_exchange_weak(seen,value,std::memory_order_relaxed););
        }
        // Placed wounds per Spray.
        std::array<std::atomic<std::uint64_t>,6> kinds{};

        struct Motion {float speed,closing,across;Vec direction,tangent;};
        Motion motion(const Hit& hit) {
            Motion m{};m.speed=length(hit.velocity)/kGamePerMeter;
            m.closing=std::max(0.0f,-dot(hit.velocity,hit.outward))/kGamePerMeter;
            const Vec tangential=sub(hit.velocity,mul(hit.outward,dot(hit.velocity,hit.outward)));
            m.across=length(tangential)/kGamePerMeter;
            if(!unit(hit.velocity,m.direction))m.direction=mul(hit.outward,-1.0f);
            if(!unit(tangential,m.tangent))m.tangent=perpendicular(hit.outward);
            return m;
        }
        bool has(const RE::TESObjectWEAP* weapon,const RE::TBO_InstanceData* instance,std::initializer_list<Keyword> list) {
            if(!weapon)return false;
            for(const auto k:list) {
                const auto* keyword=keywords[static_cast<std::size_t>(k)];
                if(keyword&&weapon->HasKeyword(keyword,instance))return true;
            }
            return false;
        }
        bool raceHas(const RE::TESRace* race,std::initializer_list<Keyword> list) {
            if(!race)return false;
            for(const auto k:list) {
                const auto* keyword=keywords[static_cast<std::size_t>(k)];
                if(keyword&&race->HasKeyword(keyword))return true;
            }
            return false;
        }
        Cause creature(std::uint32_t weapon) {
            // Fallout4.esm unarmed weapons of creatures and robots.
            switch(weapon) {
            case 0x0C2C39:case 0x0C2C2B:case 0x0C2C2D:return Cause::Bite;              // vicious dog, Dogmeat, mutant hound
            case 0x0C2C31:case 0x0C2C34:return Cause::SmallBite;                      // mole rat, radroach
            case 0x0C2C2C:case 0x1C403B:case 0x0DF25A:case 0x0DF259:return Cause::Scratch; // feral ghoul, glowing one, assaultron claws
            case 0x0C2C2A:case 0x0C2C38:return Cause::Claw;                           // deathclaw, yao guai
            case 0x0C2C30:case 0x0C2C2E:case 0x0C2C2F:case 0x102796:return Cause::Pincer; // mirelurks
            case 0x0C2C35:case 0x0C2C36:case 0x0C9799:case 0x0C2C28:case 0x0C2C33:return Cause::Sting; // radscorpion, stingwings, bloodbug, radstag
            case 0x0C2C29:case 0x0EB340:case 0x0ED6E4:case 0x1BD15B:case 0x1BD15A:return Cause::Crush; // brahmin, super mutant, gorilla, protectron, assaultron
            case 0x0C2C37:case 0x0C2C32:case 0x1BDDB7:case 0x10FFFD:return Cause::HeavyCrush; // behemoth, power armor, Liberty Prime, sentry bot
            case 0x210B62:case 0x210B63:return Cause::Sword;                          // assaultron blades
            case 0x0C2C27:case 0x0001F4:case 0x23F492:return Cause::Fist;             // human, default, synth
            default:return Cause::None;
            }
        }
        Cause cause(const RE::HitData& data,const native_melee::Submitted* strike) {
            const auto* weapon=data.weapon.object?data.weapon.object->As<RE::TESObjectWEAP>():nullptr;
            const auto* instance=data.weapon.instanceData.get();
            if(data.ammo) {
                switch(data.ammo->GetFormID()) {
                case kShotgunShell:return Cause::Shotgun;
                case kFusionCell:case kFusionCore:case kAlienBlaster:return Cause::Laser;
                case kPlasmaCartridge:return Cause::Plasma;
                case kFlamerFuel:case kFlare:return Cause::Flame;
                case kCryoCell:case kGammaCell:return Cause::Bloodless;
                case kSyringer:return Cause::Syringe;
                case kMissile:case kMiniNuke:return Cause::Shrapnel;
                default:break;
                }
                if(has(weapon,instance,{Keyword::Laser}))return Cause::Laser;
                if(has(weapon,instance,{Keyword::Plasma}))return Cause::Plasma;
                if(has(weapon,instance,{Keyword::Flamer}))return Cause::Flame;
                if(has(weapon,instance,{Keyword::Cryolator,Keyword::GammaGun}))return Cause::Bloodless;
                return Cause::Ballistic;
            }
            if(!weapon||(strike&&strike->unarmed))return Cause::Fist;
            // A blade swung broadside on struck with its flat: a bar's blow, whatever the blade.
            if(strike&&strike->stroke==blade::Stroke::Flat)return Cause::LightBlunt;
            using Type=RE::WEAPON_TYPE;
            const auto type=weapon->weaponData.type.get();
            // Explosions: frost and pulse leave no wound, plasma burns, fire
            // and nuclear blasts scorch, the rest throw shrapnel.
            if(has(weapon,instance,{Keyword::PulseGrenade,Keyword::PulseMine,Keyword::CryoGrenade,Keyword::CryoMine}))return Cause::Bloodless;
            if(has(weapon,instance,{Keyword::PlasmaGrenade,Keyword::PlasmaMine}))return Cause::PlasmaBlast;
            if(has(weapon,instance,{Keyword::Molotov,Keyword::NukaGrenade,Keyword::NukaMine}))return Cause::Flame;
            // A gun without ammunition struck as a club: SCISSORS' bash, or an
            // NPC's; an explosive launcher's hit without ammunition is its blast.
            if(type==Type::kGun)return strike||!has(weapon,instance,{Keyword::Explosive})?Cause::GunBash:Cause::Shrapnel;
            if(type==Type::kGrenade||type==Type::kMine||has(weapon,instance,{Keyword::Explosive,Keyword::Grenade,Keyword::Mine}))return Cause::Shrapnel;
            if(has(weapon,instance,{Keyword::Knife,Keyword::Switchblade}))return Cause::Knife;
            if(has(weapon,instance,{Keyword::ChineseSword,Keyword::RevolutionarySword}))return Cause::Sword;
            if(has(weapon,instance,{Keyword::Machete}))return Cause::Machete;
            if(has(weapon,instance,{Keyword::Shishkebab,Keyword::ShishkebabType}))return Cause::Shishkebab;
            if(has(weapon,instance,{Keyword::Ripper,Keyword::RipperType,Keyword::HandySaw}))return Cause::Ripper;
            if(has(weapon,instance,{Keyword::HandyPincher}))return Cause::Pincer;
            if(has(weapon,instance,{Keyword::BoxingGlove}))return Cause::BoxingGlove;
            if(has(weapon,instance,{Keyword::Knuckles}))return Cause::Knuckles;
            if(has(weapon,instance,{Keyword::PowerFist}))return Cause::PowerFist;
            if(has(weapon,instance,{Keyword::DeathclawGauntlet}))return Cause::Gauntlet;
            if(has(weapon,instance,{Keyword::Baton,Keyword::WalkingCane,Keyword::RollingPin,Keyword::PoolCue}))return Cause::LightBlunt;
            if(has(weapon,instance,{Keyword::BaseballBat,Keyword::LeadPipe,Keyword::PipeWrench,Keyword::TireIron,Keyword::Board}))return Cause::Blunt;
            if(has(weapon,instance,{Keyword::Sledgehammer}))return Cause::Sledge;
            if(has(weapon,instance,{Keyword::SuperSledge}))return Cause::SuperSledge;
            if(const auto animal=creature(weapon->GetFormID());animal!=Cause::None)return animal;
            // A SCISSORS strike names the blade that struck: a mod's blade, or
            // a mod's mesh on a vanilla one, is measured (BladeMeasure) and
            // stabs and cuts like its family, so its wound is that blade's.
            switch(strike&&strike->family!=blade::Family::None?strike->family:blade::family(weapon->GetFormID())) {
            case blade::Family::Knife:case blade::Family::Switchblade:return Cause::Knife;
            case blade::Family::Machete:return Cause::Machete;
            case blade::Family::ChineseSword:case blade::Family::RevolutionarySword:return Cause::Sword;
            case blade::Family::Shishkebab:return Cause::Shishkebab;
            default:break;
            }
            // Other mods' weapons by animation type; an unknown one-handed or
            // two-handed "sword" is a club more often than a blade.
            switch(type) {
            case Type::kHandToHand:return Cause::Fist;
            case Type::kOneHandDagger:return Cause::Knife;
            case Type::kOneHandAxe:case Type::kTwoHandAxe:return Cause::Axe;
            default:return Cause::Blunt;
            }
        }
        // Width across a profiled blade's edges (BladePolicy's measured
        // shapes, at their live scale): a stab's slit is about as long.
        float bladeWidth(std::uint32_t weapon) {
            switch(blade::family(weapon)) {
            case blade::Family::Switchblade:return 1.73f;
            case blade::Family::Knife:return 2.52f;
            case blade::Family::ChineseSword:return 2.72f;
            case blade::Family::RevolutionarySword:return 2.51f; // 3.14 at the sword's 0.8 scale
            case blade::Family::Machete:return 5.94f;
            default:return 3.0f;
            }
        }
        // Where in a family's range a mark of this visible length (its long,
        // upright axis) falls.
        float sized(Family family,float visible) {
            const auto& range=info(family).visibleHeight;
            return range[1]>range[0]?(visible-range[0])/(range[1]-range[0]):0.0f;
        }
        float ramp(float value,float from,float span){return std::clamp((value-from)/span,0.0f,1.0f);}
        // A stab's slit, sized by the blade (the art's mark includes the blood
        // around the slit, about 1.25 times its length).
        Plan stabbed(const Hit& hit,Family family) {
            return {family,sized(family,1.25f*(hit.bladeWidth>0.0f?hit.bladeWidth:bladeWidth(hit.weapon))),Lay::Edge,Spray::Stab,true};
        }
        // Cuts come in four lengths of the same incisions, the longer ones
        // drawn out thinner (tools/build_blood_art.py), because a skinned
        // decal's square only spans 24-40 units: each tier covers 1.67 times
        // its shortest cut.
        constexpr std::array<Family,4> kCutTiers{Family::NpcCut,Family::NpcCutMedium,Family::NpcCutLong,Family::NpcCutXlong};
        // The cut tier and its size for a cut this long on the skin.
        void cutOf(float length,Family& family,float& t) {
            family=kCutTiers.back();
            for(const auto tier:kCutTiers)if(length<=info(tier).visibleHeight[1]){family=tier;break;}
            t=std::clamp(sized(family,length),0.0f,1.0f);
        }
        Plan plan(const Hit& hit,const Motion& m,Random& random) {
            const float hard=m.closing;
            const auto make=[](Family family,float t,Lay lay,Spray spray){return Plan{family,std::clamp(t,0.0f,1.0f),lay,spray,true};};
            // An edge drawn across the skin more than into it only grazes it.
            const bool skims=m.across>=3.0f*std::max(hard,0.1f);
            const auto edged=[&](Family stab,float chop,float bone)->Plan {
                if(hit.stroke==blade::Stroke::Pierce)return stabbed(hit,stab);
                if(skims)return make(Family::NpcGraze,ramp(m.across,1.0f,5.0f),Lay::Motion,Spray::Cut);
                if(hard>=bone)return make(Family::NpcBoneGash,ramp(hard,bone,2.5f),Lay::Motion,Spray::Cut);
                if(hard>=chop)return make(Family::NpcChop,ramp(hard,chop,2.0f),Lay::Motion,Spray::Cut);
                // Without its swing's path a cut's length follows its speed.
                Family family{};float t{};
                cutOf(2.5f+5.5f*std::max(ramp(m.across,1.0f,4.0f),ramp(hard,1.0f,5.0f)),family,t);
                return make(family,t,Lay::Motion,Spray::Cut);
            };
            constexpr float kNever=1.0e9f;
            switch(hit.cause) {
            case Cause::Ballistic:
                if(hit.grazes)return make(Family::NpcGraze,random.next(),Lay::Motion,Spray::Cut);
                return make(hit.ghoul?Family::NpcGhoulEntry:Family::NpcEntry,random.next(),Lay::Upright,Spray::Shot);
            case Cause::Shotgun:
                // The spread opens with range: a scorched crater at the muzzle,
                // a tight cluster within a few metres, a wide spread beyond,
                // single pellet holes far off (each pellet its own hit).
                if(hit.range>0.0f&&hit.range<105.0f)return make(Family::NpcShotgunBlast,random.next(),Lay::Spin,Spray::Shot);
                if(hit.range<350.0f)return make(Family::NpcShotgunCluster,random.next(),Lay::Spin,Spray::Shot);
                if(hit.range<840.0f)return make(Family::NpcShotgunSpread,random.next(),Lay::Spin,Spray::Shot);
                return make(hit.ghoul?Family::NpcGhoulEntry:Family::NpcEntry,0.0f,Lay::Upright,Spray::Shot);
            case Cause::Laser:return make(Family::NpcLaserBurn,random.next(),Lay::Spin,Spray::Burn);
            case Cause::Plasma:return make(Family::NpcPlasmaBurn,random.next()*0.7f,Lay::Spin,Spray::Burn);
            case Cause::PlasmaBlast:return make(Family::NpcPlasmaBurn,0.7f+0.3f*random.next(),Lay::Spin,Spray::Burn);
            case Cause::Flame:return make(Family::NpcFlameBurn,random.next(),Lay::Spin,Spray::Burn);
            case Cause::Syringe:return make(Family::NpcPuncture,0.0f,Lay::Spin,Spray::Burn);
            case Cause::Shrapnel:return make(Family::NpcShotgunSpread,random.next(),Lay::Spin,Spray::Shot);
            case Cause::Bloodless:return {};
            case Cause::Knife:return edged(Family::NpcStabSingle,kNever,kNever);
            case Cause::Sword:case Cause::Shishkebab:return edged(Family::NpcStabDouble,4.5f,kNever);
            case Cause::Machete:return edged(Family::NpcStabSingle,2.5f,5.0f);
            case Cause::Axe:
                if(hit.stroke==blade::Stroke::Pierce)return make(Family::NpcChop,0.0f,Lay::Motion,Spray::Cut);
                return edged(Family::NpcChop,2.0f,4.5f);
            case Cause::Ripper:return make(Family::NpcShred,random.next(),Lay::Motion,Spray::Cut);
            case Cause::Fist:return make(Family::NpcBruise,ramp(hard,1.5f,4.5f),Lay::Spin,Spray::Punch);
            case Cause::BoxingGlove:return make(Family::NpcBruise,0.4f+0.6f*ramp(hard,1.5f,4.5f),Lay::Spin,Spray::Punch);
            case Cause::Knuckles:
                if(hard>=3.0f)return make(Family::NpcKnuckleSplit,ramp(hard,3.0f,3.0f),Lay::Across,Spray::Punch);
                return make(Family::NpcBruise,ramp(hard,1.5f,1.5f),Lay::Spin,Spray::Punch);
            case Cause::PowerFist:
                if(hard>=4.0f)return make(Family::NpcBurst,ramp(hard,4.0f,4.0f),Lay::Spin,Spray::Blunt);
                return make(Family::NpcDeepBruise,ramp(hard,1.0f,3.0f),Lay::Spin,Spray::Punch);
            case Cause::Gauntlet:
                if(hard>=4.5f)return make(Family::NpcClawDeep,ramp(hard,4.5f,3.0f),Lay::Motion,Spray::Cut);
                return make(Family::NpcClawShallow,ramp(hard,1.5f,3.0f),Lay::Motion,Spray::Cut);
            case Cause::LightBlunt:
                if(hard>=5.0f)return make(Family::NpcLaceration,ramp(hard,5.0f,3.0f),Lay::Across,Spray::Blunt);
                return make(Family::NpcBruise,ramp(hard,1.0f,4.0f),Lay::Spin,Spray::Punch);
            case Cause::Blunt:
                if(hard>=4.0f)return make(Family::NpcLaceration,ramp(hard,4.0f,3.0f),Lay::Across,Spray::Blunt);
                if(hard>=2.5f)return make(Family::NpcDeepBruise,ramp(hard,2.5f,1.5f),Lay::Spin,Spray::Blunt);
                return make(Family::NpcBruise,ramp(hard,1.0f,1.5f),Lay::Spin,Spray::Punch);
            case Cause::Sledge:
                if(hard>=3.0f)return make(Family::NpcBurst,ramp(hard,3.0f,3.0f),Lay::Spin,Spray::Blunt);
                return make(Family::NpcDeepBruise,ramp(hard,1.0f,2.0f),Lay::Spin,Spray::Blunt);
            case Cause::SuperSledge:
                if(hard>=5.0f)return make(Family::NpcBoneSplinter,ramp(hard,5.0f,3.0f),Lay::Across,Spray::Blunt);
                if(hard>=2.0f)return make(Family::NpcBurst,ramp(hard,2.0f,3.0f),Lay::Spin,Spray::Blunt);
                return make(Family::NpcDeepBruise,ramp(hard,1.0f,1.0f),Lay::Spin,Spray::Blunt);
            case Cause::GunBash:
                // A bash bruises; only a full-force butt stroke splits the skin
                // (every bash that strikes closes at 2.5 m/s or more).
                if(hard>=6.0f)return make(Family::NpcButtLaceration,ramp(hard,6.0f,4.0f),Lay::Across,Spray::Blunt);
                return make(Family::NpcDeepBruise,ramp(hard,2.5f,3.5f),Lay::Spin,Spray::Punch);
            case Cause::Bite:return make(Family::NpcBite,random.next(),Lay::Spin,Spray::Stab);
            case Cause::SmallBite:return make(Family::NpcSmallBite,random.next(),Lay::Spin,Spray::Stab);
            case Cause::Scratch:return make(Family::NpcClawShallow,0.5f*random.next(),Lay::Motion,Spray::Cut);
            case Cause::Claw:return make(Family::NpcClawDeep,0.4f+0.6f*random.next(),Lay::Motion,Spray::Cut);
            case Cause::Pincer:return make(Family::NpcLaceration,random.next(),Lay::Across,Spray::Blunt);
            case Cause::Sting:return make(Family::NpcPuncture,0.6f+0.4f*random.next(),Lay::Spin,Spray::Stab);
            case Cause::Crush:return make(Family::NpcDeepBruise,random.next(),Lay::Spin,Spray::Blunt);
            case Cause::HeavyCrush:return make(Family::NpcBurst,random.next(),Lay::Spin,Spray::Blunt);
            default:break;
            }
            return {};
        }
        Choice single(Family family,Random& random) {
            const auto& i=info(family);
            const auto variant=std::min<std::size_t>(i.variants-1u,static_cast<std::size_t>(random.next()*static_cast<float>(i.variants)));
            const auto& ratio=art::kVariants[i.firstVariant+variant];
            return {singles[static_cast<std::size_t>(family)][variant],0xFF,ratio.canvasPerVisibleWidth,ratio.canvasPerVisibleHeight,static_cast<std::uint16_t>(i.firstVariant+variant)};
        }
        // Side of a square skinned decal whose canvas holds a single-texture mark
        // at fraction t of its family's visible size range. Upright marks
        // (slits, cuts, rakes, splits) are sized by their length alone, so a
        // cut is as long as its swing whichever variant is drawn.
        float skinSide(Family family,const Choice& choice,float t,bool lengthwise=false) {
            const auto& i=info(family);
            if(lengthwise)return lerp(i.visibleHeight,t)*choice.canvasHeight;
            return std::max(lerp(i.visibleHeight,t)*choice.canvasHeight,lerp(i.visibleWidth,t)*choice.canvasWidth);
        }
        bool lengthwise(Lay lay){return lay==Lay::Motion||lay==Lay::Edge||lay==Lay::Across;}
        constexpr float kSkinLead=6.0f;
        // A mark with no direction turns at random about the projection axis.
        void spin(decals::Placement& p,Random& random) {
            Vec into{},along{};
            if(!unit(p.into,into))return;
            const Vec base=perpendicular(into),side=cross(into,base);
            const float angle=random.next()*6.2831853f;
            along=add(mul(base,std::cos(angle)),mul(side,std::sin(angle)));
            p.along=along;
        }
        // Gunshot art bleeds toward the bottom of the image: it hangs upright,
        // tilted a little at random.
        void upright(decals::Placement& p,Random& random) {
            Vec into{},up{};
            if(!unit(p.into,into)||!unit(sub(Vec{0,0,1},mul(into,dot(Vec{0,0,1},into))),up)){spin(p,random);return;}
            const float angle=(random.next()-0.5f)*0.35f;
            p.along=add(mul(up,std::cos(angle)),mul(cross(into,up),std::sin(angle)));
        }
        decals::Placement skinPlacement(RE::NiAVObject* skin,RE::TESObjectCELL* cell,const Vec& point,const Vec& into,bool onSkin=false) {
            decals::Placement p{};
            // A skinned decal is a cube: the engine reads only the record's +0x8C
            // size, for the texture square and the projection depth alike
            // (geometry decal constructor 14071EA10). A point on the skin centres
            // the box on itself. A contact on a collision capsule lies up to ~10
            // units inside or outside the skin, so the box is centred kSkinLead
            // back along the projection: with the padded body art (at least 24
            // units, tools/build_blood_art.py) it reaches 18 units in front of
            // the contact and 6 behind it.
            p.position=onSkin?point:sub(point,mul(into,kSkinLead));p.into=into;p.skin=skin;p.cell=cell;
            // Blended: the art's graded alpha carries the soft blood around a
            // wound, which an alpha test cuts down to the dark core.
            p.alphaBlend=true;p.shininess=1.0f;p.parallaxScale=1.0f;
            // Every skin partition: the engine's limb bit (DED720 + 1, as DF56F0
            // builds it) leaves head hits undecaled; the projection box keeps
            // the wound local.
            p.bodyParts=0xFFFFFFFEu;
            return p;
        }
        // Skinned sides: deep enough to reach the skin from the capsule hit
        // (see skinPlacement), small enough to stay local; larger boxes span
        // most of a torso and the engine drops them (bench, 29 Oct 2026).
        constexpr float kMinimumSkinSide=24.0f,kMaximumSkinSide=40.0f;
        bool place(decals::Placement& p,const Choice& choice,float side) {
            if(p.skin)side=std::clamp(side,kMinimumSkinSide,kMaximumSkinSide);
            p.textures=choice.set;p.subTexture=choice.subTexture;p.length=side;p.width=side;
            return decals::place(p);
        }
        // One line per wound, at most ten a second (hit threads share the window).
        // painted: surface paint gives the wound its shape and no decal was placed.
        void logWound(const Hit& hit,const decals::Placement& p,float side,const char* art,bool placed,bool painted) {
            static std::atomic<std::uint64_t> window{},count{};
            const auto second=GetTickCount64()/1000;
            if(window.exchange(second)!=second)count.store(0);
            if(count.fetch_add(1)>=10)return;
            spdlog::info("BLOOD wound {} cause={} target={:08X} weapon={:08X} ammo={:08X} side={:.1f} hit=({:.1f},{:.1f},{:.1f}) into=({:.2f},{:.2f},{:.2f}) onSkin={} placed={} painted={}",
                art,kCauses[static_cast<std::size_t>(hit.cause)],hit.target,hit.weapon,hit.ammo,side,hit.point.x,hit.point.y,hit.point.z,p.into.x,p.into.y,p.into.z,hit.skin,placed,painted);
        }
        // Open punctures, so a second stab into the same hole reuses it (a fast
        // thrust strikes on contact and again when driven home, as Blade &
        // Sorcery deals both), and a blade through the body leaves its exit
        // slit across the same way as its entry. Hit threads share the ring.
        struct Hole {std::uint32_t target{};Vec point{},edge{};std::uint64_t time{};};
        std::mutex holeLock;
        std::array<Hole,8> holes{};std::size_t nextHole{};
        constexpr float kHoleGame=5.0f;
        constexpr std::uint64_t kHoleMs=2000,kThroughMs=10000;
        bool reopens(const Hit& hit) {
            const auto now=GetTickCount64();
            std::scoped_lock lock(holeLock);
            for(auto& hole:holes)if(hole.target==hit.target&&now-hole.time<=kHoleMs&&length(sub(hole.point,hit.point))<=kHoleGame){hole.time=now;return true;}
            return false;
        }
        void remember(const Hit& hit,const Vec& edge) {
            std::scoped_lock lock(holeLock);
            holes[nextHole]={hit.target,hit.point,edge,GetTickCount64()};nextHole=(nextHole+1)%holes.size();
        }
        // The latest open puncture's slit direction on this actor.
        bool lastEdge(std::uint32_t target,Vec& edge) {
            const auto now=GetTickCount64();
            std::scoped_lock lock(holeLock);
            const Hole* best{};
            for(const auto& hole:holes)if(hole.target==target&&now-hole.time<=kThroughMs&&(!best||hole.time>best->time))best=&hole;
            if(best)edge=best->edge;
            return best!=nullptr;
        }
        // Repeating weapons (a flamer's stream, a ripper's chain) would stack a
        // mark every hit: one per actor and spot for a while. A shotgun's
        // pellets arrive as separate hits in the same instant; at short range
        // the first one's wound stands for the volley.
        struct Repeat {std::uint32_t target{};Cause cause{};Vec point{};std::uint64_t time{};};
        std::mutex repeatLock;
        std::array<Repeat,8> repeats{};std::size_t nextRepeat{};
        bool repeated(const Hit& hit,std::uint64_t ms,float radius) {
            const auto now=GetTickCount64();
            std::scoped_lock lock(repeatLock);
            for(const auto& r:repeats)if(r.target==hit.target&&r.cause==hit.cause&&now-r.time<=ms&&length(sub(r.point,hit.point))<=radius)return true;
            repeats[nextRepeat]={hit.target,hit.cause,hit.point,now};nextRepeat=(nextRepeat+1)%repeats.size();
            return false;
        }
        bool absorbed(const Hit& hit) {
            switch(hit.cause) {
            case Cause::Flame:return repeated(hit,1200,14.0f);
            case Cause::Ripper:return repeated(hit,350,8.0f);
            case Cause::Shotgun:return hit.range<840.0f&&repeated(hit,150,40.0f);
            default:return false;
            }
        }
        // The engine reports a bullet's impact on the collision capsule it
        // struck, which can sit well behind the skin (the gap between the chest
        // capsules) or outside it (in the hair). The wound goes where the
        // bullet's line crosses the posed skin instead: entering at the first
        // crossing and leaving at the last one, searched kBulletSearch either
        // side of the impact. A line through hair alone marks the skin nearest
        // to it, within kUnderHair.
        constexpr float kBulletSearch=60.0f;
        constexpr float kUnderHair=10.0f;
        constexpr float kThroughBody=4.0f; // a shorter crossing only grazes the skin: no exit wound
        constexpr float kGrazeCosine=0.3f; // ... and one this oblique furrows it
        // A melee contact lies on a collision capsule or a SCISSORS shape, up to
        // ~10 units inside or outside the skin; its wound goes where the
        // stroke's line crosses the posed skin, as a bullet's does: a point
        // along its travel, an edge or a blunt face along the contact normal
        // into the body, searched kMeleeSearch either side of the contact.
        constexpr float kMeleeSearch=20.0f;
        // Whether a hit struck power armour is read from the skin nearest its
        // point: within kPlateReach of a point onSkin put on the skin, within
        // kPlateReachInside of one still on its collision shape (a blade
        // already inside, a hit whose line found no skin).
        constexpr float kPlateReach=3.0f,kPlateReachInside=12.0f;
        std::atomic<std::uint64_t> platedHits{};
        bool crossing(RE::Actor& target,const Vec& from,const Vec& direction,float before,float after,decals::Crossing& out) {
            return decals::crossSkin(target.Get3D(),sub(from,mul(direction,before)),direction,before+after,kUnderHair,out);
        }
        // Whether a round comes out of the body it crossed (onSkin): its reach
        // in flesh against what lies on its line there.
        // - reach: kReachCm x sqrt(energy, ft-lb) / diameter (in), the round's
        //   energy on its frontal area: a .45 15 cm, a 9 mm 19, a 10 mm 23, a
        //   .44 Magnum 26, a 5.56 56, a .308 64, a .50 81. A round the
        //   registry does not know (another mod's) reaches kHandgunReachCm
        //   from a weapon with the pistol keyword and kLongGunReachCm from
        //   any other. Each shot's reach varies by kReachVaries either way:
        //   a round that tumbles or opens up stops sooner.
        // - path: the length of its line through him, skin to skin.
        // - bone, in the flesh it is worth: both walls of the skull through
        //   a head (kSkullCm); up to kTorsoBoneCm of rib, breastbone or spine
        //   through a torso and up to kLimbBoneCm through a limb, by the shot
        //   (it meets bone or passes it).
        // It comes out when its reach covers path and bone: a handgun round
        // stays in a chest or a head and leaves an arm, a neck or a flank; a
        // rifle round leaves anything but a body taken lengthwise. A round
        // that stays in leaves no exit wound, exit spatter, exit bleeding or
        // exit crater (hit.exits is all of them).
        constexpr float kReachCm=0.36f,kReachVaries=0.15f,kHandgunReachCm=19.0f,kLongGunReachCm=55.0f;
        constexpr float kSkullCm=10.0f,kTorsoBoneCm=8.0f,kLimbBoneCm=8.0f;
        std::atomic<std::uint64_t> roundsOut{},roundsIn{};
        bool leaves(const Hit& hit,float pathGame,Random& random) {
            const Bore bore=boreOf(hit);
            const bool sized=bore.known&&bore.diameter>0.0f;
            const float reach=(sized?kReachCm*std::sqrt(std::max(bore.energy,0.0f))/bore.diameter:hit.handgun?kHandgunReachCm:kLongGunReachCm)*
                random.range(1.0f-kReachVaries,1.0f+kReachVaries);
            const float path=pathGame*(100.0f/kGamePerMeter);
            const float bone=hit.spot==Spot::Head?kSkullCm:(hit.spot==Spot::Limb?kLimbBoneCm:kTorsoBoneCm)*random.next();
            const bool out=reach>=path+bone;
            (out?roundsOut:roundsIn).fetch_add(1,std::memory_order_relaxed);
            // One line per round, at most ten a second (hit threads share the window).
            static std::atomic<std::uint64_t> window{},count{};
            const auto second=GetTickCount64()/1000;
            if(window.exchange(second)!=second)count.store(0);
            if(count.fetch_add(1)<10)
                spdlog::info("BLOOD round ammo={:08X} weapon={:08X} sized={} {:.3f}in {:.0f}ft-lb spot={} path={:.1f}cm bone={:.1f}cm reach={:.1f}cm: {}",hit.ammo,hit.weapon,
                    sized?"by its round":hit.handgun?"as a handgun's":"as a long gun's",bore.diameter,bore.energy,
                    kSpots[static_cast<std::size_t>(hit.spot)],path,bone,reach,out?"comes out":"stays in");
            return out;
        }
        void onSkin(RE::Actor& target,Hit& hit,Random& random) {
            Vec direction{};
            const bool shot=hit.cause==Cause::Ballistic||hit.cause==Cause::Shotgun||hit.cause==Cause::Laser||hit.cause==Cause::Plasma||hit.cause==Cause::Syringe;
            const bool along=shot||hit.stroke==blade::Stroke::Pierce;
            if(!along||!unit(hit.velocity,direction))direction=mul(hit.outward,-1.0f);
            const float search=shot?kBulletSearch:kMeleeSearch;
            decals::Crossing c{};
            if(!crossing(target,hit.point,direction,search,search,c))return;
            hit.skin=true;
            const Vec start=sub(hit.point,mul(direction,search));
            hit.line=start;hit.lineDirection=direction;hit.lineToSkin=c.found?c.entry:2.0f*search;
            if(!c.found){hit.point=c.nearPoint;hit.outward=c.nearNormal;return;}
            hit.point=add(start,mul(direction,c.entry));hit.outward=c.entryNormal;
            if(hit.cause!=Cause::Ballistic)return;
            // A crossing shorter than kThroughBody only skims him; a longer
            // one is a body to get through, which not every round does (leaves).
            const bool through=c.exit-c.entry>=kThroughBody;
            hit.grazes=!through&&std::abs(dot(direction,c.entryNormal))<kGrazeCosine;
            hit.exit=add(start,mul(direction,c.exit));hit.exitOutward=c.exitNormal;
            hit.exits=through&&leaves(hit,c.exit-c.entry,random);
            hit.stays=through&&!hit.exits;
        }
        // Lays the art's top on the skin.
        void lay(decals::Placement& p,const Hit& hit,const Plan& plan,const Motion& m,Random& random) {
            Vec into{},along{};
            unit(p.into,into);
            switch(plan.lay) {
            case Lay::Upright:upright(p,random);return;
            case Lay::Spin:spin(p,random);return;
            case Lay::Edge:if(onSurface(hit.edge,into,along)){p.along=along;return;}spin(p,random);return;
            case Lay::Across:if(unit(cross(into,m.tangent),along)){p.along=along;return;}spin(p,random);return;
            default:p.along=m.tangent;return;
            }
        }
        // painted: surface paint gives the wound its shape, so it takes its
        // lay (a stab's slit is remembered by it) but no decal.
        bool woundAt(RE::NiAVObject* skin,RE::TESObjectCELL* cell,const Hit& hit,const Plan& plan,const Vec& point,const Vec& outward,bool onSkin,
            const Motion& m,Random& random,bool painted,decals::Placement& p,float& side) {
            p=skinPlacement(skin,cell,point,mul(outward,-1.0f),onSkin);
            lay(p,hit,plan,m,random);
            side=0.0f;
            if(painted)return false;
            const auto choice=single(plan.family,random);
            side=skinSide(plan.family,choice,plan.t,lengthwise(plan.lay));
            return place(p,choice,side);
        }
        // A blade driven through: where its line comes out of the posed skin
        // within the tip's reach (hit.exit, hit.exitOutward; hit.exits when it
        // does). Only a crossing that leaves him counts (decals::Crossing):
        // the last skin the line met is, with the tip still inside, the body
        // under a plate or a coat, and a slit there is an exit wound of a
        // blade that never came out. Hit thread, before the hit is queued.
        void skewerExit(RE::Actor& target,Hit& hit) {
            Vec axis{};
            if(!unit(mul(hit.outward,-1.0f),axis)||!(hit.depth>0.0f))return;
            decals::Crossing c{};
            if(!crossing(target,hit.point,axis,kMeleeSearch,hit.depth+1.0f,c)||!c.found||!c.leaves||c.leave-c.entry<kThroughBody)return;
            hit.exit=add(sub(hit.point,mul(axis,kMeleeSearch)),mul(axis,c.leave));hit.exitOutward=c.leaveNormal;hit.exits=true;
        }
        // The slit a skewering blade leaves on the far side, across the same
        // way as its entry (lastEdge), as deep as the tip stands past it.
        Hit exitSlit(const Hit& hit) {
            Hit exit=hit;
            exit.point=hit.exit;exit.outward=hit.exitOutward;exit.skin=true;exit.exits=false;
            Vec axis{};
            if(unit(mul(hit.outward,-1.0f),axis))exit.depth=std::max(0.0f,hit.depth-dot(sub(hit.exit,hit.point),axis));
            if(!lastEdge(hit.target,exit.edge))exit.edge={};
            exit.plan=stabbed(exit,hit.cause==Cause::Sword||hit.cause==Cause::Shishkebab?Family::NpcStabDouble:Family::NpcStabSingle);
            return exit;
        }
        // painted: surface paint opens the exit slit (startSites), as it does
        // the entry's, so it takes its lay and no decal.
        void skewered(const Hit& hit,RE::NiAVObject* skin,RE::TESObjectCELL* cell,bool painted,Random& random) {
            if(!hit.exits)return;
            const Hit exit=exitSlit(hit);
            const auto m=motion(exit);
            decals::Placement p{};float side{};
            const bool placed=woundAt(skin,cell,exit,exit.plan,exit.point,exit.outward,true,m,random,painted,p,side);
            logWound(exit,p,side,"exit slit",placed,painted);
            if(!placed&&!painted){refusedWounds.fetch_add(1,std::memory_order_relaxed);return;}
            wounds.fetch_add(1,std::memory_order_relaxed);kinds[static_cast<std::size_t>(Spray::Stab)].fetch_add(1,std::memory_order_relaxed);
            if(painted)paintedWounds.fetch_add(1,std::memory_order_relaxed);
        }
        // Bullet decal sizes from the round: entries over 0.22-0.50 in, exits up to 5000 ft-lb.
        constexpr float kEntryDecalNarrow=0.22f,kEntryDecalWide=0.5f,kExitDecalEnergy=5000.0f;
        // Places a wound where its hit says: on the hit thread, or on the game
        // thread for a cut whose swing path never came. painted: surface
        // paint gives the wound, and a bullet's exit, its shape (paints), so
        // neither takes a decal; both still count as wounds.
        void placeNow(RE::Actor& target,const Hit& hit,bool painted,Random& random) {
            auto* skin=target.Get3D();auto* cell=target.GetParentCell();
            if(!skin||!cell){refusedWounds.fetch_add(1,std::memory_order_relaxed);return;}
            const decals::SkinSession posedOnce; // the wound, its face share and an exit wound cross the same skin
            const auto m=motion(hit);
            decals::Placement p{};float side{};
            const bool placed=woundAt(skin,cell,hit,hit.plan,hit.point,hit.outward,hit.skin,m,random,painted,p,side);
            logWound(hit,p,side,name(hit.plan.family),placed,painted);
            if(hit.plan.lay==Lay::Edge&&(placed||painted))remember(hit,p.along);
            if(hit.exits&&painted){wounds.fetch_add(1,std::memory_order_relaxed);paintedWounds.fetch_add(1,std::memory_order_relaxed);}
            else if(hit.exits) {
                auto exit=skinPlacement(skin,cell,hit.exit,mul(hit.exitOutward,-1.0f),true);
                upright(exit,random);
                const auto exitChoice=single(Family::NpcExit,random);
                const Bore bore=boreOf(hit);
                const float exitSize=bore.known?std::clamp(bore.energy/kExitDecalEnergy,0.0f,1.0f):random.next();
                if(place(exit,exitChoice,skinSide(Family::NpcExit,exitChoice,exitSize)))wounds.fetch_add(1,std::memory_order_relaxed);
                else refusedWounds.fetch_add(1,std::memory_order_relaxed);
            }
            if(placed||painted){wounds.fetch_add(1,std::memory_order_relaxed);kinds[static_cast<std::size_t>(hit.plan.spray)].fetch_add(1,std::memory_order_relaxed);}
            else refusedWounds.fetch_add(1,std::memory_order_relaxed);
            if(painted)paintedWounds.fetch_add(1,std::memory_order_relaxed);
        }
        // Cuts and rakes wait for their swing's path (PhysicalMelee) to be laid
        // from where the swing met him to where it left; a later strike in the
        // same swing adds no second cut. Hit threads add, the game thread
        // places; kSwingWaitMs covers the longest swing (a slow draw cut's
        // 1.5 s) and its close.
        struct Waiting {Hit hit{};std::uint64_t due{};bool used{};};
        std::mutex swingLock;
        std::array<Waiting,8> waiting{};
        std::array<SwingPath,8> paths{};std::size_t pathCount{};
        constexpr std::uint64_t kSwingWaitMs=2000;
        // A swing whose cut waits for its path is carved when the path comes.
        bool carvedLater(const Hit& hit){return hit.swing&&hit.plan.lay==Lay::Motion;}
        // True when the hit's wound waits for its swing (or is a later strike of it).
        bool defer(const Hit& hit) {
            if(!carvedLater(hit))return false;
            std::scoped_lock lock(swingLock);
            for(const auto& w:waiting)if(w.used&&w.hit.swing==hit.swing)return true;
            for(auto& w:waiting)if(!w.used){w={hit,GetTickCount64()+kSwingWaitMs,true};return true;}
            return false; // all waiting: this one is placed as struck
        }
        // One owner per wound shape: where surface paint makes the wound's
        // shape (startSites, game thread), its wound decal would show the same
        // wound a second time, never lined up with it, so it places none.
        // Decided here from what the hit thread knows: the hit lies on his
        // posed skin (paint opens nothing off it), the paint pass is installed
        // and the hit is in the game thread's queue. Shots open holes and
        // their exits, stabs and stings slits, cuts, grazes, rakes and claws
        // grooves, blunt blows and fists bruise (and split), lasers and plasma
        // burn holes and flames char the skin (energyWound). The syringe is
        // never queued: its decal is its only mark. A bite's
        // opening would be a knife's slit (slitOf: no blade bounds), not the
        // teeth, so bites keep their decal. A cut that waits for its swing
        // decides when its path comes (placeAlong, placeSwings); one with its
        // swing set that is placed here found every waiting slot taken and is
        // never carved, so it keeps its decal.
        bool paints(const Hit& hit,bool sent) {
            if(!sent||!hit.skin||!surface_paint::installed())return false;
            switch(hit.plan.spray) {
            case Spray::Shot:case Spray::Blunt:case Spray::Punch:return true;
            case Spray::Burn:return hit.cause!=Cause::Syringe;
            case Spray::Cut:return !carvedLater(hit);
            case Spray::Stab:return hit.cause!=Cause::Bite&&hit.cause!=Cause::SmallBite;
            default:return false;
            }
        }
        // sent: the hit went into the game thread's queue.
        void wound(RE::Actor& target,Hit& hit,bool sent) {
            static thread_local Random random{0x2545F491u};
            if(!target.Get3D()||!target.GetParentCell()||!artBound.load(std::memory_order_acquire)){refusedWounds.fetch_add(1,std::memory_order_relaxed);return;}
            // Power armour takes no wound decal: a wound's art on a plate is
            // flesh on metal. Its cut still waits for its swing, to be
            // scratched along it (placeAlong); the rest is the game thread's (plateDamage).
            if(hit.plated) {
                platedHits.fetch_add(1,std::memory_order_relaxed);
                if(opens(hit.phase)&&hit.plan.valid&&!absorbed(hit))(void)defer(hit);
                return;
            }
            // A blade already inside opens no new hole: past the deep depth it
            // only bleeds, and out through the far side it leaves an exit slit.
            if(hit.phase==native_melee::Phase::Skewer){skewered(hit,target.Get3D(),target.GetParentCell(),sent&&surface_paint::installed(),random);return;}
            if(hit.phase==native_melee::Phase::Deep)return;
            if(!hit.plan.valid||absorbed(hit))return;
            if(hit.plan.lay==Lay::Edge&&reopens(hit))return;
            if(defer(hit))return;
            // A bullet's entry art is as wide as its round within the family's range.
            if(hit.plan.spray==Spray::Shot)if(const Bore bore=boreOf(hit);bore.known)
                hit.plan.t=std::clamp((bore.diameter-kEntryDecalNarrow)/(kEntryDecalWide-kEntryDecalNarrow),0.0f,1.0f);
            placeNow(target,hit,paints(hit,sent),random);
        }
        // Machines and Gen 1-2 synths have no skin or blood.
        bool bloodlessBody(RE::Actor& target) {
            return raceHas(target.GetVisualsRace(),{Keyword::Robot,Keyword::Synth,Keyword::Turret,Keyword::LibertyPrime});
        }
        // A blunt family that splits the skin, as weapon blood reads it.
        bool splits(art::Family family) {
            switch(family) {
            case art::Family::NpcLaceration:case art::Family::NpcButtLaceration:case art::Family::NpcKnuckleSplit:
            case art::Family::NpcBurst:case art::Family::NpcBoneSplinter:return true;
            default:return false;
            }
        }
        // Hit thread: a strike of the player's weapon or bare fist that drew
        // blood, for the weapon or the knuckles. An opening stroke counts when
        // it reached the skin with a wound; a deep or skewering insertion of a
        // blade always, as a stab.
        void weaponWound(const Hit& hit,const native_melee::Submitted& strike) {
            using Phase=native_melee::Phase;
            weapon_blood::Wound w{};
            w.target=hit.target;w.weaponForm=strike.weaponForm;w.slot=strike.weaponSlot;w.swing=hit.swing;
            w.phase=hit.phase;w.depth=hit.depth;w.severity=hit.plan.t;w.point=hit.point;w.mark=strike.mark;
            w.hand=strike.unarmed;
            if(w.hand) {
                // A bare fist: its knuckles, only from a blow that reached the skin.
                if(!opens(hit.phase)||!hit.skin||!hit.plan.valid||(hit.plan.spray!=Spray::Punch&&hit.plan.spray!=Spray::Blunt))return;
                w.kind=weapon_blood::Kind::Blunt;w.split=splits(hit.plan.family);
                weapon_blood::wounded(w);return;
            }
            if(hit.phase==Phase::Deep||hit.phase==Phase::Skewer) {
                if(!strike.mark.blade)return;
                w.kind=weapon_blood::Kind::Stab;
            }else {
                if(!opens(hit.phase)||!hit.skin||!hit.plan.valid)return;
                switch(hit.plan.spray) {
                case Spray::Stab:w.kind=weapon_blood::Kind::Stab;break;
                case Spray::Cut:w.kind=weapon_blood::Kind::Cut;break;
                case Spray::Blunt:case Spray::Punch:w.kind=weapon_blood::Kind::Blunt;w.split=splits(hit.plan.family);break;
                default:return;
                }
            }
            weapon_blood::wounded(w);
        }
        // Hit thread, after the vanilla handler ran.
        void received(RE::Actor* target,RE::HitData* data,std::int64_t vanillaHandlerTicks) noexcept {
            vanillaTicks.fetch_add(static_cast<std::uint64_t>(vanillaHandlerTicks),std::memory_order_relaxed);raise(vanillaPeak,static_cast<std::uint64_t>(vanillaHandlerTicks));
            if(!enabled.load(std::memory_order_acquire)||!target||!data||target==RE::PlayerCharacter::GetSingleton())return;
            LARGE_INTEGER middle{},end{};QueryPerformanceCounter(&middle);
            try {
                hits.fetch_add(1,std::memory_order_relaxed);
                if(bloodlessBody(*target)){bloodless.fetch_add(1,std::memory_order_relaxed);return;}
                // One hit crosses his skin for the wound's place and again for each decal it lays.
                const decals::SkinSession posedOnce;
                static thread_local Random random{0x6C8E9CF5u};
                Hit hit{};
                const auto copy=[](const auto& value){return Vec{value.x,value.y,value.z};};
                hit.point=copy(data->impactData.location);hit.velocity=copy(data->impactData.velocity);
                Vec normal=copy(data->impactData.normal);
                native_melee::Submitted submitted{};
                const auto* strike=native_melee::submitted(target->GetFormID(),hit.point,submitted)?&submitted:nullptr;
                if(strike){normal=strike->normal;hit.velocity=strike->velocity;hit.edge=strike->edge;hit.stroke=strike->stroke;hit.phase=strike->phase;hit.depth=strike->depth;hit.swing=strike->swing;hit.bladeWidth=strike->bladeWidth;hit.bladeThickness=strike->bladeThickness;}
                const auto aggressor=data->aggressor.get();
                // Range across the ground: his position is his feet, a chest
                // hit stands about 105 units above them, and the gun is held
                // near that height, so a straight distance never reads close.
                if(aggressor) {
                    const auto from=aggressor->GetPosition();
                    hit.range=std::hypot(hit.point.x-from.x,hit.point.y-from.y);
                }
                if(!strike&&length(hit.velocity)<1.0f) {
                    // NPC melee publishes no velocity: the blow travels from the
                    // attacker, as hard as a swing goes.
                    Vec toward{};
                    if(aggressor&&unit(sub(target->GetPosition(),aggressor->GetPosition()),toward))hit.velocity=mul(toward,random.range(2.5f,5.5f)*kGamePerMeter);
                }
                if(!unit(normal,hit.outward)&&!unit(mul(hit.velocity,-1.0f),hit.outward))hit.outward={0,0,1};
                // An insertion's normal points back out along the blade, whatever its speed.
                if(hit.phase==native_melee::Phase::Contact&&dot(hit.outward,hit.velocity)>0)hit.outward=mul(hit.outward,-1.0f);
                hit.cause=cause(*data,strike);hit.target=target->GetFormID();
                hit.ghoul=raceHas(target->GetVisualsRace(),{Keyword::Ghoul,Keyword::FeralGhoul});
                hit.humanHead=raceHas(target->GetVisualsRace(),{Keyword::Human,Keyword::Ghoul})&&!raceHas(target->GetVisualsRace(),{Keyword::FeralGhoul});
                hit.weapon=data->weapon.object?data->weapon.object->GetFormID():0;hit.ammo=data->ammo?data->ammo->GetFormID():0;
                hit.damage=std::isfinite(data->healthDamage)?std::max(0.0f,data->healthDamage):0.0f;
                hit.spot=spotOf(static_cast<std::uint32_t>(data->damageLimb.get()));
                hit.handgun=has(data->weapon.object?data->weapon.object->As<RE::TESObjectWEAP>():nullptr,data->weapon.instanceData.get(),{Keyword::Pistol});
                if(opens(hit.phase))onSkin(*target,hit,random);
                else if(hit.phase==native_melee::Phase::Skewer)skewerExit(*target,hit);
                hit.plan=plan(hit,motion(hit),random);
                if(opens(hit.phase)&&!hit.plan.valid)return; // no wound and no blood
                hit.plated=surface_paint::plating(*target,hit.point,opens(hit.phase)&&hit.skin?kPlateReach:kPlateReachInside);
                if(opens(hit.phase)&&melee(hit.cause)) {
                    hit.prior=priorBlows(hit.target);
                    hit.plan.t=std::min(1.0f,hit.plan.t+kBlowGrowth*static_cast<float>(hit.prior));
                }
                // The player's weapon keeps the blood of a wound it opened and
                // of a blade driven deeper, his fist's knuckles theirs (weapon_blood).
                if(strike&&(strike->unarmed||strike->mark.weapon)&&melee(hit.cause)&&!hit.plated)weaponWound(hit,*strike);
                // Queued before its wound is placed: a hit the game thread never
                // takes is not painted, so its wound keeps its decal (paints).
                // The syringe has nothing for the game thread: its decal is its
                // only mark, and it throws no blood.
                bool sent=false;
                if(hit.phase==native_melee::Phase::Skewer||(opens(hit.phase)&&hit.cause!=Cause::Syringe)) {
                    Hit queuedHit=hit;
                    if(hit.phase==native_melee::Phase::Skewer)queuedHit.plan.spray=Spray::Stab;
                    std::scoped_lock lock(queueLock);
                    if(queued<queue.size()){queue[queued++]=queuedHit;sent=true;}else overflow.fetch_add(1,std::memory_order_relaxed);
                }
                wound(*target,hit,sent);
            }catch(...){failures.fetch_add(1,std::memory_order_relaxed);}
            QueryPerformanceCounter(&end);woundTicks.fetch_add(end.QuadPart-middle.QuadPart,std::memory_order_relaxed);raise(woundPeak,static_cast<std::uint64_t>(end.QuadPart-middle.QuadPart));
        }

        // Game thread only below.
        // A cluster drop is the bulk of a heavy blow and stains as a directional
        // spatter cluster instead of a single drop.
        // scene: the Scene id its last chord was tested against; 0 until one is
        // found or made, kNoScene where none could be (the drop is then gone).
        // shown: drawn in flight; a squirt of the game's own spray that died in
        // the air flies on unseen, because the game drew it.
        constexpr std::uint32_t kSceneUnassigned=0,kNoScene=0xFFFFFFFFu;
        struct Drop {Vec origin,velocity;float t{};double spawn{};float size{};std::uint32_t victim{};bool cluster{};std::uint32_t scene{kSceneUnassigned};bool shown{true};};
        // bone: a drop that lands on the body it came from (kOnWorld for the
        // world), kept as a point in that wound bone's frame, so it paints his
        // skin where that part of him is when it lands.
        constexpr std::uint8_t kOnWorld=0xFF;
        struct Stain {Vec point,normal,velocity;double due{};float size{};std::uint32_t victim{};bool cluster{};
            std::uint32_t scene{0xFFFFFFFFu},triangle{};bool shown{true};std::uint8_t bone{kOnWorld};Vec local{};};
        std::array<Drop,1024> drops{};std::size_t dropCount{};
        std::array<Stain,1536> stains{};std::size_t stainCount{};
        Random spatter{};
        std::uint64_t spawned{},sceneless{},landed{},placed{},refusedStains{},lost{};
        double lastReport{};
        double seconds(){return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();}
        Vec at(const Drop& d,float t){return {d.origin.x+d.velocity.x*t,d.origin.y+d.velocity.y*t,d.origin.z+d.velocity.z*t-0.5f*kGravity*t*t};}
        Vec velocityAt(const Drop& d,float t){return {d.velocity.x,d.velocity.y,d.velocity.z-kGravity*t};}
        Vec cone(const Vec& axis,float degrees) {
            const Vec u=perpendicular(axis),v=cross(axis,u);
            const float angle=degrees*0.0174533f*std::sqrt(spatter.next()),turn=6.2831853f*spatter.next();
            Vec out{};unit(add(mul(axis,std::cos(angle)),add(mul(u,std::sin(angle)*std::cos(turn)),mul(v,std::sin(angle)*std::sin(turn)))),out);return out;
        }
        // Chance per wound bone (wound_bones::kBones order) that the wound opens an artery.
        constexpr std::array<float,wound_bones::kBones.size()> kArteryChance{
            0.5f,0.6f,0.4f,0.45f,0.45f,0.35f,   // head, neck, chest, spine2, spine1, pelvis
            0.35f,0.2f,0.2f,0.35f,0.2f,0.2f,    // arms: upper arm, forearm, hand
            0.45f,0.2f,0.2f,0.45f,0.2f,0.2f};   // legs: thigh, calf, foot
        // How much blood a hit throws (TTWVR's spray amount): the vessels
        // under the struck bone, its artery weights over the torso's 0.35,
        // times the earlier blows' fullness; for a shot, also the round's
        // energy, sqrt(energy / 500 ft-lb) (a 10mm about 1.2, a .308 2.5),
        // or the hit's damage without a known round.
        constexpr float kVesselBase=0.35f,kEnergyBase=500.0f,kDamageBase=30.0f;
        float energyOf(const Hit& hit) {
            const Bore bore=boreOf(hit);
            return bore.known?std::clamp(std::sqrt(bore.energy/kEnergyBase),0.6f,4.0f):std::clamp(std::sqrt(hit.damage/kDamageBase),0.6f,3.0f);
        }
        // A shot throws one big splat along its line onto whatever stands
        // behind him, as large as the game's own wall splat (20-40 units):
        // a fast cluster drop whose size grows with the round's energy.
        constexpr float kBackSplatSpeed=11.0f,kBackSplatMin=0.45f,kBackSplatMax=1.6f;
        void spawn(const Hit& hit,double now) {
            auto* form=RE::TESForm::GetFormByID(hit.target);auto* actor=form?form->As<RE::Actor>():nullptr;
            if(!actor)return;
            const auto m=motion(hit);const Vec& n=hit.outward;
            float vessels=1.0f;
            if(wound_bones::Bones bones{};wound_bones::of(*actor,bones))
                vessels=kArteryChance[wound_bones::nearest(bones,{hit.point.x,hit.point.y,hit.point.z})]/kVesselBase;
            const float fuller=(1.0f+kBlowSpatter*static_cast<float>(hit.prior))*vessels;
            const auto emit=[&](int count,const Vec& axis,float minimum,float maximum,float spread,const Vec& offset,float small,float large) {
                Vec direction{};if(!unit(axis,direction))return;
                count=static_cast<int>(std::lround(static_cast<float>(count)*fuller));
                for(int i=0;i<count;++i) {
                    if(dropCount==drops.size()){lost+=static_cast<std::uint64_t>(count-i);return;}
                    drops[dropCount++]={add(hit.point,offset),mul(cone(direction,spread),spatter.range(minimum,maximum)*kGamePerMeter),0.0f,now,
                        spatter.range(small,large),hit.target};
                    ++spawned;
                }
            };
            const float swing=std::min(m.speed,9.0f);
            const std::size_t first=dropCount;
            const bool heavy=(hit.plan.spray==Spray::Blunt&&m.closing>=3.0f)||(hit.plan.spray==Spray::Punch&&m.closing>=4.0f);
            switch(hit.plan.spray) {
            case Spray::Cut:
                // Cast-off along the cut, then a short outward release.
                emit(std::min(30,static_cast<int>(12+m.across*3)),add(m.tangent,mul(n,0.35f)),0.5f*m.across,1.1f*m.across+0.5f,22.0f,
                    add(mul(n,3.0f),mul(m.tangent,4.0f)),1.2f,3.5f);
                emit(5,n,0.5f,1.5f,40.0f,mul(n,3.0f),1.0f,2.5f);
                break;
            case Spray::Stab:
                emit(8,n,0.4f,1.6f,40.0f,mul(n,3.0f),1.2f,3.0f);
                break;
            case Spray::Blunt:
                // Carried with the blow, plus radial back spatter from the impact.
                emit(std::min(28,static_cast<int>(9+m.closing*4)),add(m.direction,mul(n,0.25f)),0.5f*swing,1.2f*swing+0.5f,25.0f,
                    add(mul(n,3.0f),mul(m.tangent,5.0f)),1.0f,4.0f);
                emit(std::min(10,static_cast<int>(4+m.closing*1.5f)),n,0.8f,2.5f,50.0f,mul(n,3.0f),0.8f,2.0f);
                break;
            case Spray::Punch:
                emit(std::min(9,static_cast<int>(3+m.closing*1.5f)),add(m.direction,mul(n,0.4f)),0.4f*swing,0.9f*swing+0.3f,30.0f,mul(n,3.0f),1.0f,2.5f);
                break;
            case Spray::Shot: {
                // Out of the exit along the shot (a round that stays in throws
                // less forward and more back), back toward the shooter, a fine
                // mist, and the big splat behind him.
                const float energy=energyOf(hit);
                // A round that stopped in him (leaves) throws nothing out of
                // his far side, where no wound opened: only the spatter back
                // toward the shooter, and more of it.
                if(hit.stays){emit(std::clamp(static_cast<int>(std::lround(5.0f*energy*1.6f)),3,24),n,1.0f,3.0f,40.0f,mul(n,3.0f),0.6f,1.8f);break;}
                const Vec exitOffset=hit.exits?add(sub(hit.exit,hit.point),mul(m.direction,2.0f)):mul(m.direction,16.0f);
                const float forward=hit.exits?1.0f:0.5f,back=hit.exits?1.0f:1.6f;
                const float speed=std::min(energy,2.0f);
                emit(std::clamp(static_cast<int>(std::lround(14.0f*energy*forward)),5,60),m.direction,2.5f*speed,6.0f*speed,16.0f,exitOffset,0.8f,3.0f);
                emit(std::clamp(static_cast<int>(std::lround(10.0f*energy)),4,40),m.direction,1.0f,3.5f,30.0f,exitOffset,0.3f,0.7f);
                emit(std::clamp(static_cast<int>(std::lround(5.0f*energy*back)),3,24),n,1.0f,3.0f,40.0f,mul(n,3.0f),0.6f,1.8f);
                if(dropCount<drops.size()) {
                    drops[dropCount++]={add(hit.point,exitOffset),mul(cone(m.direction,4.0f),kBackSplatSpeed*kGamePerMeter),0.0f,now,
                        std::clamp(0.35f*energy*forward*std::sqrt(vessels),kBackSplatMin,kBackSplatMax),hit.target,true};
                    ++spawned;
                }else ++lost;
                break;
            }
            default:break; // burns cauterize
            }
            if(heavy&&first<dropCount){drops[first].cluster=true;drops[first].size=std::min(1.0f,m.closing/6.0f+0.3f);}
        }
        // The scene around a burst of blood: ROCK's surface triangles within a
        // radius of where its drops fly (Collision 2.1), gathered once, so they
        // land on them with no raycast per drop per frame. A chord that leaves
        // its scene takes the scene around it, a live one or a new one, and a
        // spot so dense that ROCK truncates its 128-unit scene takes a 64- or a
        // 32-unit one. Scenes are the only way a drop lands: one whose chord
        // no scene can hold (a spot too dense at 32 units, a chord too long
        // for its spot, a refused query) is gone, counted as sceneless. On a
        // raycast each instead, 8 a frame, the drops of a burst hung in the
        // air for over a second and their stains came that late (bench,
        // Diamond City market).
        constexpr float kSceneRadius=collision::kMaxSurfaceTriangleRadiusGame,kSmallestSceneRadius=kSceneRadius/4.0f;
        constexpr double kSceneSeconds=2.0; // longer than any drop flies
        // Triangles are filed in kGridCells cubes a side over the scene's
        // bounds, so a chord tests only the triangles near it.
        constexpr int kGridCells=16;
        constexpr std::size_t kGridRefs=16384;
        struct Scene {
            std::uint32_t id{};Vec centre{};float radius{};double made{};std::uint32_t count{};
            std::array<collision::SurfaceTriangle,collision::kMaxSurfaceTriangles> triangles{};
            bool gridded{};
            std::array<std::uint16_t,kGridCells*kGridCells*kGridCells+1> cellStart{};
            std::array<std::uint16_t,kGridRefs> refs{};
            // Which triangles this chord has tested already (a triangle sits in several cells).
            mutable std::array<std::uint32_t,collision::kMaxSurfaceTriangles> stamp{};mutable std::uint32_t pass{};
        };
        std::array<Scene,16> scenes{};std::uint32_t nextScene{1};
        // Where a scene came back truncated lately: the next one near it starts smaller.
        struct Dense {Vec centre{};float radius{};double made{};};
        std::array<Dense,8> dense{};std::size_t nextDense{};
        std::uint64_t sceneQueries{},sceneRefusals{},sceneTruncated{},sceneLandings{};
        const Scene* sceneOf(std::uint32_t id,double now) {
            if(id==kSceneUnassigned||id==kNoScene)return nullptr;
            for(const auto& s:scenes)if(s.id==id&&now-s.made<kSceneSeconds)return &s;
            return nullptr;
        }
        bool contains(const Scene& s,const Vec& a,const Vec& b){return length(sub(a,s.centre))<s.radius&&length(sub(b,s.centre))<s.radius;}
        Vec vertex(const collision::SurfaceTriangle& t,int i){const auto& c=i==0?t.aGame:(i==1?t.bGame:t.cGame);return {c.x,c.y,c.z};}
        float along(const Vec& v,int axis){return axis==0?v.x:(axis==1?v.y:v.z);}
        int cellOf(float value,float low,float size){return std::clamp(static_cast<int>((value-low)/size),0,kGridCells-1);}
        void buildGrid(Scene& s) {
            const float size=2.0f*s.radius/kGridCells;
            const Vec low=sub(s.centre,Vec{s.radius,s.radius,s.radius});
            int from[3]{},to[3]{};
            const auto range=[&](const collision::SurfaceTriangle& t) {
                for(int k=0;k<3;++k) {
                    const float a=along(vertex(t,0),k),b=along(vertex(t,1),k),c=along(vertex(t,2),k);
                    from[k]=cellOf(std::min({a,b,c}),along(low,k),size);to[k]=cellOf(std::max({a,b,c}),along(low,k),size);
                }
            };
            static std::array<std::uint16_t,kGridCells*kGridCells*kGridCells> fill{};
            fill.fill(0);
            std::size_t total=0;
            for(std::uint32_t i=0;i<s.count;++i) {
                range(s.triangles[i]);
                for(int z=from[2];z<=to[2];++z)for(int y=from[1];y<=to[1];++y)for(int x=from[0];x<=to[0];++x){++fill[(z*kGridCells+y)*kGridCells+x];++total;}
            }
            s.gridded=total<=kGridRefs;
            if(!s.gridded)return;
            s.cellStart[0]=0;
            for(std::size_t c=0;c<fill.size();++c){s.cellStart[c+1]=static_cast<std::uint16_t>(s.cellStart[c]+fill[c]);fill[c]=s.cellStart[c];}
            for(std::uint32_t i=0;i<s.count;++i) {
                range(s.triangles[i]);
                for(int z=from[2];z<=to[2];++z)for(int y=from[1];y<=to[1];++y)for(int x=from[0];x<=to[0];++x)s.refs[fill[(z*kGridCells+y)*kGridCells+x]++]=static_cast<std::uint16_t>(i);
            }
        }
        // A live scene holding the chord from a to b, or a new one around it;
        // kSceneUnassigned when this frame's queries are spent (it asks again
        // next frame), kNoScene when none can hold it.
        std::uint32_t sceneFor(Services& services,const rock::api::core::Snapshot& frame,const Vec& a,const Vec& b,double now) {
            for(const auto& s:scenes)if(s.id&&now-s.made<kSceneSeconds&&contains(s,a,b))return s.id;
            const Vec centre=mul(add(a,b),0.5f);
            const float half=0.5f*length(sub(b,a));
            float radius=kSceneRadius;
            for(const auto& d:dense)if(d.radius>0.0f&&now-d.made<kSceneSeconds&&length(sub(centre,d.centre))<d.radius)radius=std::min(radius,0.5f*d.radius);
            for(;radius>=kSmallestSceneRadius&&half<radius;radius*=0.5f) {
                Scene* slot=&scenes[0];
                for(auto& s:scenes)if(s.made<slot->made)slot=&s;
                collision::SurfaceTrianglesRequest request{};
                request.centreGame={centre.x,centre.y,centre.z};request.radiusGame=radius;
                request.worldGeneration=frame.sample.worldGeneration;request.skeletonGeneration=frame.sample.skeletonGeneration;
                request.providerGeneration=frame.sample.providerGeneration;
                collision::SurfaceTrianglesResult result{};
                const auto status=services.collision->queryWorldSurfaceTriangles(services.owner,&request,slot->triangles.data(),
                    static_cast<std::uint32_t>(slot->triangles.size()),&result);
                if(status==Status::CapacityFull)return kSceneUnassigned;
                ++sceneQueries;
                if(status!=Status::Ok){++sceneRefusals;return kNoScene;}
                if(result.flags&static_cast<std::uint32_t>(collision::SurfaceTrianglesFlag::Truncated)) {
                    ++sceneTruncated;slot->id=0;
                    dense[nextDense]={centre,radius,now};nextDense=(nextDense+1)%dense.size();
                    continue;
                }
                slot->id=nextScene++;if(nextScene==kNoScene)nextScene=1;
                slot->centre=centre;slot->radius=radius;slot->made=now;slot->count=result.count;
                buildGrid(*slot);
                return slot->id;
            }
            return kNoScene;
        }
        // The first scene triangle the segment from a along direction meets
        // within distance (Moller-Trumbore), its normal turned against the travel.
        bool crossScene(const Scene& scene,const Vec& a,const Vec& direction,float distance,float& hit,Vec& normal,std::uint32_t& triangle) {
            bool found=false;hit=distance;
            const auto test=[&](std::uint32_t i) {
                const auto& t=scene.triangles[i];
                const Vec p0{t.aGame.x,t.aGame.y,t.aGame.z},e1=sub(Vec{t.bGame.x,t.bGame.y,t.bGame.z},p0),e2=sub(Vec{t.cGame.x,t.cGame.y,t.cGame.z},p0);
                const Vec p=cross(direction,e2);const float det=dot(e1,p);
                if(std::abs(det)<1.0e-6f)return;
                const float inverse=1.0f/det;const Vec s=sub(a,p0);
                const float u=dot(s,p)*inverse;if(u<0.0f||u>1.0f)return;
                const Vec q=cross(s,e1);const float v=dot(direction,q)*inverse;if(v<0.0f||u+v>1.0f)return;
                const float at=dot(e2,q)*inverse;
                if(at>=0.0f&&at<hit){hit=at;normal={t.normalGame.x,t.normalGame.y,t.normalGame.z};found=true;triangle=i;}
            };
            if(!scene.gridded)for(std::uint32_t i=0;i<scene.count;++i)test(i);
            else {
                if(++scene.pass==0){scene.stamp.fill(0);scene.pass=1;}
                const float size=2.0f*scene.radius/kGridCells;
                const Vec low=sub(scene.centre,Vec{scene.radius,scene.radius,scene.radius}),b=add(a,mul(direction,distance));
                int from[3]{},to[3]{};
                for(int k=0;k<3;++k){from[k]=cellOf(std::min(along(a,k),along(b,k)),along(low,k),size);to[k]=cellOf(std::max(along(a,k),along(b,k)),along(low,k),size);}
                for(int z=from[2];z<=to[2];++z)for(int y=from[1];y<=to[1];++y)for(int x=from[0];x<=to[0];++x) {
                    const int cell=(z*kGridCells+y)*kGridCells+x;
                    for(std::uint32_t r=scene.cellStart[cell];r<scene.cellStart[cell+1];++r) {
                        const std::uint32_t i=scene.refs[r];
                        if(scene.stamp[i]==scene.pass)continue;
                        scene.stamp[i]=scene.pass;test(i);
                    }
                }
            }
            if(found&&dot(normal,direction)>0.0f)normal=mul(normal,-1.0f);
            return found;
        }
        // A big drop landing fast throws a few droplets on along its motion
        // over the surface, lifted off it, which land as a directional splash
        // ahead of the stain. Droplets are too small to splash again, and they
        // leave room in the drop table for the next burst.
        constexpr float kSplashSpeed=1.5f*kGamePerMeter,kSplashSize=1.0f,kSplashCone=25.0f;
        constexpr std::size_t kSplashRoom=32;
        std::uint64_t splashes{};
        void splash(const Vec& point,const Vec& normal,const Vec& impact,float size,std::uint32_t victim,double now,bool shown) {
            const float speed=length(impact);
            if(!shown||speed<kSplashSpeed||size<kSplashSize)return;
            Vec along{};
            if(!unit(sub(impact,mul(normal,dot(impact,normal))),along))return;
            const int count=speed>2.0f*kSplashSpeed?4:2;
            for(int k=0;k<count&&dropCount+kSplashRoom<drops.size();++k) {
                const float lift=spatter.range(25.0f,40.0f)*0.0174533f;
                Vec direction{};
                if(!unit(add(mul(along,std::cos(lift)),mul(normal,std::sin(lift))),direction))continue;
                drops[dropCount++]={add(point,mul(normal,0.2f)),mul(cone(direction,kSplashCone),speed*spatter.range(0.25f,0.4f)),0.0f,now,
                    spatter.range(0.4f,0.8f),victim,false,kSceneUnassigned,shown};
                ++spawned;++splashes;
            }
        }
        // Blood lands on the body it came from as on the world (TTWVR doc 05:
        // a body takes the drop into its paint and may start a run on it, doc
        // 06): a jet whose beat weakens falls onto his chest and legs, a gush
        // onto the skin below the wound. His body is a generous capsule round
        // each limb, from this frame's wound bones, so only a chord passing
        // near a limb is tested against his posed skin (decals::crossSkin).
        // Radii in game units, bones in wound_bones::kBones order; a limb from
        // a bone to itself is a sphere (head, hands, feet).
        struct Limb {std::uint8_t from,to;float radius;};
        constexpr std::array<Limb,22> kLimbs{{
            {0,0,16.0f},{1,0,9.0f},                                     // skull and face, neck
            {2,1,12.0f},{3,2,15.0f},{4,3,15.0f},{5,4,15.0f},            // chest to pelvis
            {2,6,10.0f},{6,7,8.0f},{7,8,6.0f},{8,8,9.0f},               // left shoulder, upper arm, forearm, hand
            {2,9,10.0f},{9,10,8.0f},{10,11,6.0f},{11,11,9.0f},
            {5,12,12.0f},{12,13,10.0f},{13,14,8.0f},{14,14,14.0f},      // left hip, thigh, calf, foot
            {5,15,12.0f},{15,16,10.0f},{16,17,8.0f},{17,17,14.0f}}};
        // A victim's body this frame: looked up once per frame, never kept past it.
        struct BodyProxy {std::uint32_t victim{};RE::Actor* actor{};RE::NiAVObject* root{};wound_bones::Bones bones{};bool valid{};};
        std::array<BodyProxy,8> proxies{};std::size_t proxyCount{};std::uint64_t proxyFrame{},frameNumber{};
        RE::Actor* woundable(std::uint32_t form);
        const BodyProxy* proxyOf(std::uint32_t victim) {
            if(proxyFrame!=frameNumber){proxyCount=0;proxyFrame=frameNumber;}
            for(std::size_t i=0;i<proxyCount;++i)if(proxies[i].victim==victim)return proxies[i].valid?&proxies[i]:nullptr;
            if(proxyCount==proxies.size())return nullptr;
            BodyProxy& p=proxies[proxyCount++];p=BodyProxy{};p.victim=victim;
            p.actor=woundable(victim);
            p.root=p.actor?p.actor->Get3D():nullptr;
            p.valid=p.root&&wound_bones::of(*p.actor,p.bones);
            return p.valid?&p:nullptr;
        }
        // Squared distance between the segments p1-q1 and p2-q2 (Ericson,
        // Real-Time Collision Detection 5.1.9).
        float segmentGap(const Vec& p1,const Vec& q1,const Vec& p2,const Vec& q2) {
            const Vec d1=sub(q1,p1),d2=sub(q2,p2),r=sub(p1,p2);
            const float a=dot(d1,d1),e=dot(d2,d2),f=dot(d2,r);
            float s=0.0f,t=0.0f;
            if(a<=1e-8f){if(e>1e-8f)t=std::clamp(f/e,0.0f,1.0f);}
            else {
                const float c=dot(d1,r);
                if(e<=1e-8f)s=std::clamp(-c/a,0.0f,1.0f);
                else {
                    const float b=dot(d1,d2),denominator=a*e-b*b;
                    s=denominator>1e-8f?std::clamp((b*f-c*e)/denominator,0.0f,1.0f):0.0f;
                    t=(b*s+f)/e;
                    if(t<0.0f){t=0.0f;s=std::clamp(-c/a,0.0f,1.0f);}
                    else if(t>1.0f){t=1.0f;s=std::clamp((b-c)/a,0.0f,1.0f);}
                }
            }
            const Vec gap=sub(add(p1,mul(d1,s)),add(p2,mul(d2,t)));
            return dot(gap,gap);
        }
        bool nearBody(const BodyProxy& body,const Vec& a,const Vec& b) {
            for(const auto& limb:kLimbs) {
                const RE::NiAVObject* from=body.bones[limb.from];const RE::NiAVObject* to=body.bones[limb.to];
                if(from&&to&&segmentGap(a,b,from->world.translate,to->world.translate)<=limb.radius*limb.radius)return true;
            }
            return false;
        }
        // Where the chord from a along direction first meets his posed skin within reach.
        bool crossBody(const BodyProxy& body,const Vec& a,const Vec& direction,float reach,float& hit,Vec& normal) {
            if(!(reach>0.0f)||!nearBody(body,a,add(a,mul(direction,reach))))return false;
            decals::Crossing crossing{};
            if(!decals::crossSkin(body.root,a,direction,reach,0.0f,crossing)||!crossing.found)return false;
            hit=crossing.entry;normal=crossing.entryNormal;
            return true;
        }
        std::uint64_t bodyLandings{},bodyStains{},bodyRuns{},bodyGone{};
        constexpr double kUnseenLagSeconds=0.25;
        std::uint64_t unseenLate{};
        void castArcs(Services& services,const rock::api::core::Snapshot& frame) {
            const double now=seconds();
            // The drops in sight first: they take this frame's scene queries
            // before the unseen ones (the game's squirts flying on).
            // A drop moved into a slot is of either kind: one this pass skips
            // is still ahead of the other pass.
            for(const bool pass:{true,false}) {
            std::size_t i=0;
            while(i<dropCount) {
                Drop& d=drops[i];
                if(d.shown!=pass){++i;continue;}
                // An unseen drop that waited behind the ones in sight would stain
                // where the game's squirt went long after it was seen to go there.
                if(!d.shown&&now-d.spawn-d.t>kUnseenLagSeconds){d=drops[--dropCount];++unseenLate;continue;}
                const float t0=d.t,t1=d.t+kChordSeconds;
                const Vec a=at(d,t0),b=at(d,t1);
                Vec direction{};const float distance=length(sub(b,a));
                if(!unit(sub(b,a),direction)){d=drops[--dropCount];continue;}
                const Scene* scene=sceneOf(d.scene,now);
                if(!scene||!contains(*scene,a,b)) {
                    const std::uint32_t id=sceneFor(services,frame,a,b,now);
                    if(id==kSceneUnassigned){++i;continue;} // this frame's scene queries are spent
                    d.scene=id;scene=sceneOf(id,now);
                }
                // No scene can hold its chord: the drop is gone, with nothing to land on.
                if(!scene){d=drops[--dropCount];++sceneless;continue;}
                bool hit=false;float fraction=1.0f;Vec point{},normal{};std::uint32_t triangle{},landedScene{kNoScene};
                if(float along{};crossScene(*scene,a,direction,distance,along,normal,triangle)) {
                    hit=true;fraction=along/distance;point=add(a,mul(direction,along));++sceneLandings;landedScene=scene->id;
                }
                // His own body, where the chord meets it before the world. The
                // game's squirts (unseen) fly as the game threw them.
                float onBody{};Vec bodyNormal{};
                if(d.shown&&d.victim)
                    if(const BodyProxy* body=proxyOf(d.victim);body&&crossBody(*body,a,direction,hit?fraction*distance:distance,onBody,bodyNormal)) {
                        const float landing=t0+onBody/distance*kChordSeconds;
                        const Vec where=add(a,mul(direction,onBody));
                        const std::size_t bone=wound_bones::nearest(body->bones,where);
                        if(stainCount<stains.size()&&body->bones[bone]) {
                            Stain& s=stains[stainCount++];
                            s={where,bodyNormal,velocityAt(d,landing),d.spawn+landing,d.size,d.victim,false,kNoScene,0,true};
                            s.bone=static_cast<std::uint8_t>(bone);s.local=wound_bones::toLocal(body->bones[bone]->world,where);
                            ++bodyLandings;
                        }else ++lost;
                        d=drops[--dropCount];continue;
                    }
                if(hit) {
                    const float landing=t0+fraction*kChordSeconds;
                    const Vec impact=velocityAt(d,landing);
                    if(stainCount<stains.size()) {
                        stains[stainCount++]={point,normal,impact,d.spawn+landing,d.size,d.victim,d.cluster,landedScene,triangle,d.shown};
                        ++landed;
                    }else ++lost;
                    splash(point,normal,impact,d.size,d.victim,d.spawn+landing,d.shown);
                    d=drops[--dropCount];continue;
                }
                d.t=t1;
                if(d.t>kMaximumFlightSeconds){d=drops[--dropCount];++lost;continue;}
                ++i;
            }
            }
        }
        // The game's own blood squirts (vanilla_blood), followed from frame to
        // frame: each particle's move since the last frame is tested against the
        // scene, and where it crosses a surface it stains, so the game's spray
        // leaves its blood where it is seen to land. A particle has no identity:
        // it is matched by its system and its lifespan (random per particle)
        // within the distance a squirt can move in a frame. One that dies in the
        // air flies on unseen from where it was last tested, with its last
        // velocity, and stains where that arc lands.
        constexpr std::size_t kMaxSquirts=2048; // a power of two: the tables' hash
        constexpr float kSquirtJump=40.0f;
        struct Squirt {std::uintptr_t system{};std::uint32_t key{},scene{};Vec tested{},velocity{};bool alive{},landed{},matched{};};
        std::array<std::array<Squirt,kMaxSquirts>,2> squirtTables{};std::size_t squirtTable{};
        // How many squirts each table holds: an empty one is neither cleared
        // nor scanned, which was half of an idle frame's blood update.
        std::array<std::size_t,2> squirtCounts{};
        void clearSquirts() {
            for(std::size_t t=0;t<squirtTables.size();++t)if(squirtCounts[t]){for(auto& e:squirtTables[t])e={};squirtCounts[t]=0;}
        }
        std::array<vanilla_blood::Particle,kMaxSquirts/2> sampled{};
        std::uint64_t squirtsSeen{},squirtsStained{},squirtsFlownOn{},squirtsBelow{};
        constexpr float kUnderFloor=64.0f; // how far above a squirt a floor's top marks it as under it
        std::size_t slotOf(std::uintptr_t system,std::uint32_t key){return static_cast<std::size_t>(((system>>4)^(key*2654435761u))&(kMaxSquirts-1));}
        void followSquirts(Services& services,const rock::api::core::Snapshot& frame,double now) {
            auto& previous=squirtTables[squirtTable];auto& next=squirtTables[squirtTable^1];
            if(squirtCounts[squirtTable^1]){for(auto& e:next)e={};squirtCounts[squirtTable^1]=0;}
            const std::size_t count=vanilla_blood::sample(sampled);
            for(std::size_t k=0;k<count;++k) {
                const auto& p=sampled[k];
                const Vec position{p.position.x,p.position.y,p.position.z},velocity{p.velocity.x,p.velocity.y,p.velocity.z};
                if(!std::isfinite(dot(position,position)+dot(velocity,velocity)))continue;
                Squirt e{p.system,p.key,kSceneUnassigned,position,velocity,true};
                bool known=false;
                for(std::size_t h=slotOf(p.system,p.key),probe=0;probe<kMaxSquirts&&previous[h].alive;h=(h+1)&(kMaxSquirts-1),++probe) {
                    Squirt& old=previous[h];
                    if(old.matched||old.system!=p.system||old.key!=p.key||length(sub(old.tested,position))>kSquirtJump)continue;
                    old.matched=true;e.scene=old.scene;e.tested=old.tested;e.landed=old.landed;known=true;break;
                }
                if(!known)++squirtsSeen;
                Vec direction{};
                const Vec a=e.tested;
                const float distance=length(sub(position,a));
                if(known&&!e.landed&&unit(sub(position,a),direction)) {
                    const Scene* scene=sceneOf(e.scene,now);
                    if(!scene||!contains(*scene,a,position)){e.scene=sceneFor(services,frame,a,position,now);scene=sceneOf(e.scene,now);}
                    bool tested=false,hit=false;Vec point{},normal{};std::uint32_t triangle{};
                    if(scene) {
                        float at{};tested=true;
                        if(crossScene(*scene,a,direction,distance,at,normal,triangle)){hit=true;point=add(a,mul(direction,at));}
                    }
                    if(hit) {
                        const float size=spatter.range(0.8f,2.0f);
                        if(stainCount<stains.size()){stains[stainCount++]={point,normal,velocity,now,size,0,false,e.scene,triangle,false};++squirtsStained;}
                        else ++lost;
                        e.landed=true;
                    }else if(tested)e.tested=position;
                }
                for(std::size_t h=slotOf(p.system,p.key),probe=0;probe<kMaxSquirts;h=(h+1)&(kMaxSquirts-1),++probe)
                    if(!next[h].alive){next[h]=e;++squirtCounts[squirtTable^1];break;}
            }
            // Gone since the last frame: died in the air (or landed, already stained).
            // One that died where its scene holds no surface, or under a floor
            // (sprayed down out of a body lying on it, as the game draws it),
            // flies on nowhere: on its arc it fell for over a second, and the
            // empty scenes it asked for pushed out the ones the drops in sight used.
            if(squirtCounts[squirtTable])for(const auto& old:previous) {
                if(!old.alive||old.matched||old.landed)continue;
                if(const Scene* scene=sceneOf(old.scene,now);scene&&contains(*scene,old.tested,old.tested)) {
                    float up{};Vec normal{};std::uint32_t triangle{};
                    if(scene->count==0){++squirtsBelow;continue;}
                    if(crossScene(*scene,old.tested,Vec{0.0f,0.0f,1.0f},kUnderFloor,up,normal,triangle)&&scene->triangles[triangle].normalGame.z>0.5f){++squirtsBelow;continue;}
                }
                // Half the table stays for the drops in sight.
                if(dropCount<drops.size()/2){drops[dropCount++]={old.tested,old.velocity,0.0f,now,spatter.range(0.8f,2.0f),0,false,old.scene,false};++squirtsFlownOn;}
                else ++lost;
            }
            squirtTable^=1;
        }
        // Forensic stain: a drop striking at angle a leaves an ellipse whose
        // width/length = sin(a), its long axis and tail along the drop's travel.
        // Near-perpendicular drops leave round stains, oblique ones tailed
        // drops, grazing ones streaks.
        // Runs down walls (TTWVR doc 05, runs on world surfaces): a drop that
        // lands on a steep surface runs down it with the body runs' walker
        // (doc 06 steps and values) over the scene triangles around it, copied
        // because the scene is kept only while drops fly. Its trail is painted
        // by the world pass as drip streaks; it gathers into a drop where the
        // surface levels out or turns into a hollow, and drips off where the
        // surface faces down. Neighbours are the triangles sharing an edge's ends.
        void emitDrop(const Vec& origin,const Vec& velocity,double now,std::uint32_t victim);
        constexpr std::size_t kMaxWallRuns=16,kWallTriangles=128;
        constexpr float kWallRunReach=64.0f,kSteepNormalZ=0.5f,kWallRunSize=1.2f;
        constexpr float kWallRunSpeed=7.0f,kWallRunVolume=12.0f,kWallRunVolumePerSize=6.0f,kWallSegment=2.5f;
        constexpr float kWallLifeMin=4.0f,kWallLifeMax=7.0f;
        struct WallRun {
            bool alive{};std::uint32_t victim{};
            std::array<collision::SurfaceTriangle,kWallTriangles> triangles{};std::uint32_t count{};
            std::uint32_t triangle{};Vec point{},facing{},from{};int entry{-1};
            float volume{},full{},age{},life{},seed{};
        };
        std::array<WallRun,kMaxWallRuns> wallRuns{};
        std::uint64_t wallRunsStarted{},wallRunsLevel{},wallRunsFell{},wallRunsEdge{},wallRunsDone{};
        double lastWallStep{},lastWallReport{};
        constexpr double kLongestWallStep=0.1;
        Vec corner(const collision::SurfaceTriangle& t,int i){return vertex(t,i);}
        float component(const Vec& v,int i){return i==0?v.x:(i==1?v.y:v.z);}
        Vec weightsIn(const Vec& q,const Vec& a,const Vec& b,const Vec& c) {
            const Vec v0=sub(b,a),v1=sub(c,a),v2=sub(q,a);
            const float d00=dot(v0,v0),d01=dot(v0,v1),d11=dot(v1,v1),d20=dot(v2,v0),d21=dot(v2,v1);
            const float denominator=d00*d11-d01*d01;
            if(std::abs(denominator)<1e-12f)return {1.0f,0.0f,0.0f};
            const float v=(d11*d20-d01*d21)/denominator,w=(d00*d21-d01*d20)/denominator;
            return {1.0f-v-w,v,w};
        }
        void startWallRun(const Scene& scene,std::uint32_t triangle,const Vec& point,const Vec& normal,float size,std::uint32_t victim) {
            if(triangle>=scene.count)return;
            WallRun* r=nullptr;
            for(auto& run:wallRuns)if(!run.alive){r=&run;break;}
            if(!r)return;
            *r=WallRun{};
            r->triangles[r->count++]=scene.triangles[triangle];
            for(std::uint32_t i=0;i<scene.count&&r->count<kWallTriangles;++i) {
                if(i==triangle)continue;
                const auto& t=scene.triangles[i];
                for(int k=0;k<3;++k)if(length(sub(corner(t,k),point))<kWallRunReach){r->triangles[r->count++]=t;break;}
            }
            const float seed=spatter.next();
            r->alive=true;r->victim=victim;r->point=r->from=point;r->facing=normal;
            r->volume=r->full=kWallRunVolume+kWallRunVolumePerSize*size;
            r->life=kWallLifeMin+(kWallLifeMax-kWallLifeMin)*seed;r->seed=seed*6.283f;
            ++wallRunsStarted;
        }
        // The triangle across the edge (pj, pk) of triangle `from`, and where its ends are in it.
        int acrossEdge(const WallRun& r,std::uint32_t from,const Vec& pj,const Vec& pk,int& lj,int& lk) {
            const auto same=[](const Vec& a,const Vec& b){return dot(sub(a,b),sub(a,b))<0.05f*0.05f;};
            for(std::uint32_t t=0;t<r.count;++t) {
                if(t==from)continue;
                lj=lk=-1;
                for(int l=0;l<3;++l){const Vec c=corner(r.triangles[t],l);if(same(c,pj))lj=l;else if(same(c,pk))lk=l;}
                if(lj>=0&&lk>=0)return static_cast<int>(t);
            }
            return -1;
        }
        enum class WallEnd {Running,Level,Fell,Edge,Done};
        WallEnd walkWall(WallRun& r,float dt,Vec& fellAt) {
            r.age+=dt;
            if(r.age>=r.life||r.volume<=0.0f)return WallEnd::Done;
            float remaining=-1.0f;
            for(int crossing=0;crossing<=12;++crossing) {
                const auto& t=r.triangles[r.triangle];
                const Vec a=corner(t,0),b=corner(t,1),c=corner(t,2);
                Vec n{t.normalGame.x,t.normalGame.y,t.normalGame.z};
                if(dot(n,r.facing)<0.0f)n=mul(n,-1.0f);
                r.facing=n;
                Vec down=sub(Vec{0.0f,0.0f,-1.0f},mul(n,-n.z));
                const float slope=length(down);
                if(slope<0.08f) {
                    if(n.z>=-0.3f)return WallEnd::Level;
                    fellAt=r.point;return WallEnd::Fell;
                }
                if(remaining<0.0f) {
                    remaining=kWallRunSpeed*dt*std::pow(std::max(0.0f,1.0f-r.age/r.life),1.5f)*(slope<0.3f?slope/0.3f:1.0f);
                    remaining=std::min(remaining,r.volume);
                }
                if(remaining<=0.0f)return WallEnd::Running;
                down=mul(down,1.0f/slope);
                const float phase=3.0f*r.age;
                const float turn=0.06f*std::sin(2.7f*phase+1.9f*r.seed)+0.1f*std::sin(phase+r.seed);
                const Vec course=add(mul(down,std::cos(turn)),mul(cross(n,down),std::sin(turn)));
                const Vec w=weightsIn(r.point,a,b,c),delta=sub(weightsIn(add(r.point,course),a,b,c),w);
                int exit=-1;float toEdge=remaining;
                for(int i=0;i<3;++i) {
                    const float d=component(delta,i);
                    if(d<-1e-7f){const float step=component(w,i)/-d;if(step<toEdge){toEdge=step;exit=i;}}
                }
                if(exit<0){r.point=add(r.point,mul(course,remaining));r.volume-=remaining;return WallEnd::Running;}
                if(exit==r.entry&&toEdge<=1e-4f)return WallEnd::Level; // a hollow
                r.point=add(r.point,mul(course,toEdge));remaining-=toEdge;r.volume-=toEdge;
                if(crossing==12)return WallEnd::Running;
                const int j=(exit+1)%3,k=(exit+2)%3;int lj{},lk{};
                const int next=acrossEdge(r,r.triangle,corner(t,j),corner(t,k),lj,lk);
                if(next<0)return WallEnd::Edge;
                r.triangle=static_cast<std::uint32_t>(next);r.entry=3-lj-lk;
            }
            return WallEnd::Running;
        }
        // The trail since the last mark as one drip streak, thinning as the blood runs out.
        void paintWallTrail(WallRun& r,bool last) {
            const Vec travel=sub(r.point,r.from);
            const float span=length(travel);
            if(span<(last?0.3f:kWallSegment))return;
            const auto choice=single(Family::DripSegment,spatter);
            const auto& family=info(Family::DripSegment);
            const float left=r.full>0.0f?std::clamp(r.volume/r.full,0.0f,1.0f):0.0f;
            world_paint::stain(mul(add(r.point,r.from),0.5f),r.facing,travel,lerp(family.visibleWidth,0.3f+0.7f*left)*choice.canvasWidth,
                span*choice.canvasHeight,choice.variant);
            r.from=r.point;
        }
        void stepWallRuns(double now) {
            const float dt=static_cast<float>(std::clamp(now-lastWallStep,0.0,kLongestWallStep));
            lastWallStep=now;
            if(now-lastWallReport>=5.0&&wallRunsStarted) {
                if(profile::enabled.load(std::memory_order_relaxed))
                    spdlog::info("BLOOD wall runs started={} level={} fell={} edge={} spent={}",wallRunsStarted,wallRunsLevel,wallRunsFell,wallRunsEdge,wallRunsDone);
                wallRunsStarted=wallRunsLevel=wallRunsFell=wallRunsEdge=wallRunsDone=0;lastWallReport=now;
            }
            if(dt<=0.0f)return;
            for(auto& r:wallRuns) {
                if(!r.alive)continue;
                Vec fellAt{};
                const WallEnd end=walkWall(r,dt,fellAt);
                paintWallTrail(r,end!=WallEnd::Running);
                if(end==WallEnd::Running)continue;
                if(end==WallEnd::Level) {
                    // The blood gathers into a drop where it stops.
                    const auto choice=single(Family::RoundDrop,spatter);
                    const float side=lerp(info(Family::RoundDrop).visibleWidth,0.7f);
                    world_paint::stain(r.point,r.facing,Vec{},side*choice.canvasWidth,side*choice.canvasHeight,choice.variant);
                    ++wallRunsLevel;
                }
                else if(end==WallEnd::Fell){emitDrop(fellAt,Vec{0.0f,0.0f,-20.0f},now,r.victim);++wallRunsFell;}
                else if(end==WallEnd::Edge)++wallRunsEdge;
                else ++wallRunsDone;
                r.alive=false;
            }
        }
        // A drop on his body soaks into the skin where it lands, as big as its
        // stain on the world would be, and one big enough runs on down him
        // (body_runs), dripping to the ground where his skin faces down.
        constexpr float kBodyDropRadiusPerSize=0.45f,kBodyDropRadiusMin=0.35f,kBodyDropStrength=0.9f;
        constexpr float kBodyRunSize=1.0f,kBodyRunPerSize=5.0f;
        void paintBody(const Stain& s) {
            auto* actor=woundable(s.victim);
            wound_bones::Bones bones{};
            if(!actor||!wound_bones::of(*actor,bones)||s.bone>=bones.size()||!bones[s.bone]){++bodyGone;return;}
            const Vec point=wound_bones::toWorld(bones[s.bone]->world,s.local);
            surface_paint::soak(*actor,point,std::max(kBodyDropRadiusMin,kBodyDropRadiusPerSize*s.size),kBodyDropStrength);
            ++bodyStains;
            if(s.size>=kBodyRunSize&&body_runs::start(*actor,point,kBodyRunPerSize*s.size,static_cast<std::uint32_t>(spatter.next()*1e6f)))++bodyRuns;
        }
        // The stain is painted by the world pass (world_paint), as TTWVR paints
        // its world blood map, in the family's art chosen as before.
        void placeStains(double now) {
            // Enough for a shotgun blast's hundreds of drops to stain as they land.
            std::uint32_t budget=64;
            for(std::size_t i=0;i<stainCount&&budget>0;) {
                const Stain s=stains[i];
                if(s.due>now){++i;continue;}
                stains[i]=stains[--stainCount];--budget;
                if(s.bone!=kOnWorld){paintBody(s);continue;}
                Vec normal{},incoming{};
                if(!unit(s.normal,normal)||!unit(s.velocity,incoming)){++refusedStains;continue;}
                const float sine=std::clamp(std::abs(dot(incoming,normal)),0.05f,1.0f);
                Family family{};float width{},length{};
                // Drops stain up to half again the art's forensic sizes, and a
                // cluster past 1 grows beyond its family's range (the big splat
                // behind a shot).
                if(s.cluster) {
                    family=Family::DirectionalCluster;
                    const auto& cluster=info(family);const float grow=std::max(1.0f,s.size),t=std::min(1.0f,s.size);
                    length=lerp(cluster.visibleHeight,t)*grow;width=lerp(cluster.visibleWidth,t)*grow;
                }else {
                    family=sine>=0.8f?Family::RoundDrop:sine>=0.3f?Family::TailedDrop:Family::GrazingStreak;
                    const auto& drop=info(family);
                    width=std::clamp(s.size*0.9f,drop.visibleWidth[0],drop.visibleWidth[1]*1.5f);
                    length=family==Family::RoundDrop?width:std::clamp(width/sine,drop.visibleHeight[0],drop.visibleHeight[1]*1.5f);
                }
                const auto choice=single(family,spatter);
                world_paint::stain(s.point,normal,incoming,width*choice.canvasWidth,length*choice.canvasHeight,choice.variant);
                ++placed;
                if(std::abs(normal.z)<kSteepNormalZ&&s.size>=kWallRunSize&&s.scene!=kNoScene)
                    if(const Scene* scene=sceneOf(s.scene,now))startWallRun(*scene,s.triangle,s.point,normal,s.size,s.victim);
            }
        }
        // Cuts carved into the skin (TTWVR doc 07, cuts: lines on the body):
        // the swing's line is read onto the posed skin point by point, the
        // points chain into a cut, and a point that finds no skin, or lies too
        // far from the last, starts a new one, so one swing across two limbs
        // makes two cuts. Each link of the chain is a slit hole
        // (surface_paint::hole) straight into the skin, overlapping the next,
        // narrowing and shallowing toward the cut's ends; the skin beside it
        // soaks. Width, depth and how torn the edge is follow the weapon, and
        // the blow's strength (plan.t, which rises over repeated blows) scales
        // width and depth by 0.7-1.3.
        struct Groove {float halfWidth,depth,ragged,halfLength;};
        Groove grooveOf(Cause cause) {
            switch(cause) {
            case Cause::Knife:return {0.10f,0.9f,0.15f,3.0f};
            case Cause::Sword:case Cause::Machete:case Cause::Shishkebab:return {0.16f,1.4f,0.15f,5.0f};
            case Cause::Axe:return {0.30f,2.2f,0.4f,4.0f};
            case Cause::Ripper:return {0.30f,1.2f,0.8f,4.0f};
            case Cause::Scratch:return {0.06f,0.3f,0.3f,2.5f};
            default:return {0.12f,0.8f,0.5f,3.0f}; // claws, bites and other edges
            }
        }
        constexpr std::size_t kMaxGroovePoints=13;
        constexpr float kGrooveStep=2.0f,kGrooveGap=2.5f,kGrooveOverlap=0.25f,kGrooveEnd=0.35f;
        // A cut's trauma halo (surface_paint::haloAlong): a weak, thin bruise
        // along the whole cut, its radius kGrooveHaloRadius plus
        // kGrooveHaloPerWidth times the cut's half width (0.8-2.1 units). It
        // is one capsule per cut while the cut stays within half that radius
        // of a straight line, so the bruise never leaves the skin where the
        // cut bends round a limb; past that it takes another, and the
        // kGrooveHaloPieces-th runs to the cut's end, widened by how far the
        // cut leaves its line.
        constexpr float kGrooveHaloRadius=0.6f,kGrooveHaloPerWidth=3.0f,kGrooveHaloStrength=0.25f;
        constexpr int kGrooveHaloPieces=3;
        std::uint64_t groovesCut{},grooveLinks{};
        float grooveStrength(const Hit& hit){return 0.7f+0.6f*std::clamp(hit.plan.t,0.0f,1.0f);}
        // How far point p lies from the segment a-b.
        float offLine(const Vec& p,const Vec& a,const Vec& b) {
            const Vec ab=sub(b,a);const float span=dot(ab,ab);
            const float t=span>1e-6f?std::clamp(dot(sub(p,a),ab)/span,0.0f,1.0f):0.0f;
            return length(sub(p,add(a,mul(ab,t))));
        }
        // Carves a groove g, scaled by strength, from `from` to `to` (world, on
        // or near the skin), read along -outward, each link a hole of profile:
        // a cut's slit links take a trauma halo along each cut, a blunt
        // split's none (blunt bruises the blow already). Returns the links
        // carved: none where the line found no skin to cut.
        // plate: the line lies on power armour: the links are scratches in
        // the plate (surface paint draws them so), and nothing soaks or flushes.
        std::size_t carve(RE::Actor& target,const Groove& g,float strength,const Vec& from,const Vec& to,const Vec& outward,surface_paint::HoleProfile profile,bool plate=false) {
            Vec normal{};
            if(!unit(outward,normal))return 0;
            const float span=length(sub(to,from));
            const int samples=std::clamp(static_cast<int>(std::ceil(span/kGrooveStep)),1,static_cast<int>(kMaxGroovePoints)-1)+1;
            const decals::SkinSession posedOnce;
            std::array<Vec,kMaxGroovePoints> points{},normals{};
            std::size_t count=0,links=0;
            const auto lay=[&]() {
                if(count>=2) {
                    ++groovesCut;
                    for(std::size_t i=0;i+1<count;++i) {
                        const Vec a=points[i],b=points[i+1],link=sub(b,a);
                        const float u=(static_cast<float>(i)+0.5f)/static_cast<float>(count-1);
                        const float shape=kGrooveEnd+(1.0f-kGrooveEnd)*std::sin(3.14159265f*u);
                        Vec into{};
                        if(!unit(mul(add(normals[i],normals[i+1]),-1.0f),into))continue;
                        const Vec middle=mul(add(a,b),0.5f);
                        surface_paint::hole(target,middle,into,link,length(link)*0.5f+kGrooveOverlap,g.halfWidth*strength*shape,
                            g.depth*strength*shape,g.ragged,profile);
                        if(!plate)surface_paint::soak(target,middle,1.0f+6.0f*g.halfWidth*strength,0.6f);
                        ++grooveLinks;++links;
                    }
                    if(profile==surface_paint::HoleProfile::Slit&&!plate) {
                        const float radius=kGrooveHaloRadius+kGrooveHaloPerWidth*g.halfWidth*strength;
                        const auto straight=[&](std::size_t a,std::size_t b) {
                            for(std::size_t i=a+1;i<b;++i)if(offLine(points[i],points[a],points[b])>radius*0.5f)return false;
                            return true;
                        };
                        std::size_t start=0;
                        for(int piece=1;start+1<count;++piece) {
                            std::size_t end=start+1;
                            float wide=radius;
                            if(piece<kGrooveHaloPieces)while(end+1<count&&straight(start,end+1))++end;
                            else {
                                end=count-1;
                                for(std::size_t i=start+1;i<end;++i)wide=std::max(wide,radius*0.5f+offLine(points[i],points[start],points[end]));
                            }
                            surface_paint::flushAlong(target,points[start],points[end],wide,kGrooveHaloStrength);
                            start=end;
                        }
                    }
                }
                count=0;
            };
            for(int i=0;i<samples;++i) {
                const float f=samples>1?static_cast<float>(i)/static_cast<float>(samples-1):0.5f;
                const Vec at=add(from,mul(sub(to,from),f));
                decals::Crossing c{};
                if(!crossing(target,at,mul(normal,-1.0f),kMeleeSearch,kMeleeSearch,c)||!c.found){lay();continue;}
                const Vec point=add(at,mul(normal,kMeleeSearch-c.entry));
                if(count>0&&length(sub(point,points[count-1]))>kGrooveGap*std::max(kGrooveStep,span/static_cast<float>(samples-1)))lay();
                points[count]=point;normals[count]=c.entryNormal;++count;
            }
            lay();
            return links;
        }
        // A cut with no swing path: a groove centred where it struck, along the
        // stroke's motion over the skin, as long as its weapon's cut.
        void carveAt(RE::Actor& target,const Hit& hit) {
            if(!hit.skin)return;
            Vec along{};
            if(!onSurface(motion(hit).tangent,hit.outward,along))return;
            const float half=grooveOf(hit.cause).halfLength*grooveStrength(hit);
            carve(target,grooveOf(hit.cause),grooveStrength(hit),sub(hit.point,mul(along,half)),add(hit.point,mul(along,half)),hit.outward,surface_paint::HoleProfile::Slit,hit.plated);
        }
        // Blunt blows (TTWVR doc 07, blunt: cracks and bruises). Every blunt
        // blow bruises; every blunt weapon but bare fists and boxing gloves
        // also splits the skin, in lines across the blow:
        // - severity = clamp(0.15 + 0.04 x earlier blows + 0.25 if heavy +
        //   clamp(damage / 150, 0, 0.25), 0.15, 0.85), heavy being an impact of
        //   kHeavyBlow m/s or more (a VR blow has no power attack);
        // - length = (0.45 r + 0.8) x (severity x 4 + 2.5) x 0.7, r a roll;
        // - a second roll picks the shape: under 0.5 one split, under 0.82 a Y
        //   (two arms from 0.6-0.9 along it, 0.6-1.4 rad off it), else a star
        //   of 4-6 rays from the centre;
        // - the bruise spreads 1.5 + 4 x severity units at strength 0.5 + 0.5 x
        //   severity, except a fist's, which is its print (knuckles).
        // Bruises lie on bare skin only (surface_paint::halo), as the trauma
        // halos do: a blow on clothing or armour leaves no bruise mark.
        constexpr float kHeavyBlow=4.0f;
        std::uint64_t bruisesLaid{},splitsLaid{},knucklePrints{},blackEyes{},noseBleeds{},splitLips{};
        float severityOf(const Hit& hit) {
            const float heavy=motion(hit).closing>=kHeavyBlow?0.25f:0.0f;
            return std::clamp(0.15f+0.04f*static_cast<float>(hit.prior)+heavy+std::clamp(hit.damage/150.0f,0.0f,0.25f),0.15f,0.85f);
        }
        bool fist(Cause cause){return cause==Cause::Fist||cause==Cause::BoxingGlove||cause==Cause::Knuckles||cause==Cause::PowerFist;}
        // A fist's print (a bare fist, brass knuckles, a power fist): a faint,
        // wide flush and a row of knuckle bruises across the punch's motion over
        // the skin, at random for a blow straight in (under kKnuckleSweep m/s
        // along the skin), each a short capsule along the fingers. A human
        // fist is about 3.4 units across its four knuckles, so they sit about
        // kKnuckleSpacing apart; each print spaces them 0.92-1.08 of that,
        // the middle two lead a little and each wanders a little. The little
        // finger's knuckle shows only from kLittleKnuckle severity, smaller
        // and fainter. A boxing glove's padding spreads the blow: only the
        // flush, wider. build (the earlier blows counted, hit.prior over
        // kBlowsCounted) makes each later print darker and wider beside
        // severity's own share: paint keeps the strongest bruise at a pixel,
        // so a blow laid no stronger than the last would leave it as it was.
        // The fifth blow's knuckles reach about 0.85 against the first's 0.5.
        constexpr float kKnuckleSpacing=0.85f,kKnuckleSweep=0.5f,kLittleKnuckle=0.3f;
        void knuckles(RE::Actor& target,const Hit& hit,float severity,float build) {
            const bool glove=hit.cause==Cause::BoxingGlove;
            surface_paint::bruise(target,hit.point,(glove?2.8f:1.8f)+2.5f*severity+1.5f*build,0.25f+0.2f*severity+0.3f*build);
            ++bruisesLaid;
            if(glove)return;
            Vec into{},row{};
            if(!unit(mul(hit.outward,-1.0f),into))return;
            const Motion m=motion(hit);
            if(m.across<kKnuckleSweep||!unit(cross(into,m.tangent),row)) {
                const Vec base=perpendicular(into),side=cross(into,base);
                const float angle=spatter.next()*6.2831853f;
                row=add(mul(base,std::cos(angle)),mul(side,std::sin(angle)));
            }
            const Vec fingers=cross(into,row);
            const int count=severity>=kLittleKnuckle?4:3;
            const float spacing=kKnuckleSpacing*spatter.range(0.92f,1.08f);
            const float radius=0.45f+0.2f*severity+0.2f*build,strength=std::min(1.0f,0.4f+0.3f*severity+0.3f*build);
            for(int k=0;k<count;++k) {
                const float u=static_cast<float>(k)-0.5f*static_cast<float>(count-1);
                const bool little=k==3;
                const float lead=(k==1||k==2?0.12f:0.0f)+spatter.range(-0.08f,0.08f);
                const Vec centre=add(hit.point,add(mul(row,u*spacing+spatter.range(-0.08f,0.08f)),mul(fingers,lead)));
                const float half=spatter.range(0.15f,0.3f)*(little?0.7f:1.0f);
                surface_paint::bruiseAlong(target,sub(centre,mul(fingers,half)),add(centre,mul(fingers,half)),radius*(little?0.85f:1.0f),strength*(little?0.8f:1.0f));
            }
            ++knucklePrints;
        }
        // One line per face injury, at most ten a second.
        void logFace(const Hit& hit,const char* injury,float severity) {
            static std::uint64_t window{},count{};
            const auto second=GetTickCount64()/1000;
            if(window!=second){window=second;count=0;}
            if(++count>10)return;
            spdlog::info("BLOOD face {} cause={} target={:08X} severity={:.2f} prior={} hit=({:.1f},{:.1f},{:.1f})",
                injury,kCauses[static_cast<std::size_t>(hit.cause)],hit.target,severity,hit.prior,hit.point.x,hit.point.y,hit.point.z);
        }
        // Face injuries from blunt blows and fists, on the human head only
        // (hit.humanHead; any other head has none). His skeleton carries no
        // eye, nose or mouth bone: the game's FaceGen heads (FaceGeom NIFs)
        // skin to HEAD, Head_skin and the neck alone, and the skeleton has no
        // face bones. The landmarks are carried on HEAD (wound_bones' Head),
        // in its frame (x up the head, y out of the face, z to his left, as
        // the game's head rigs lie): the rest positions of the game's own face
        // bones (skin_bone_L/R_Eye, L/R_Nostril, C_Nose_Bridge, C_MouthTop and
        // C_MouthBot of BaseMaleHead_faceBones.nif and
        // BaseFemaleHead_faceBones.nif) taken into HEAD's rest frame, the two
        // heads averaged (they differ by about 0.4 units but for the female's
        // lips, 0.65 further out). Each point is laid where it is through the
        // nearest skin (paint, holes and runs all take the skin nearest a
        // point), and the blow must land on the face's bare skin (a mask or a
        // helmet takes it otherwise). Reaches and sizes scale with HEAD.
        // - black eye: within kEyeReach of an eye's centre, any blow: a ring
        //   round the socket and a heavier crescent below it, bruises that
        //   develop as every bruise does, up to full strength;
        // - nosebleed: within kNoseReach of the nose (nostrils to bridge),
        //   from kNoseSeverity: a soak under the nose and a run from below the
        //   nostril nearer the blow, both nostrils from kBothNostrils or after
        //   kBothNostrilsPrior earlier blows, each run kNoseRun + severity and
        //   earlier blows units long;
        // - split lip: within kMouthReach of the mouth, from kLipSeverity: a
        //   short split across the lip nearer the blow (upper or lower, where
        //   along it the blow fell, within the lip's middle), sized for a lip,
        //   and a run from it down the chin.
        // One blow can do all three where it lands between them. A face keeps
        // one nosebleed and one lip run at a time (kFaceRunSeconds, a run's
        // longest life): a blow while one runs only soaks the nose again, or
        // opens its split without a run, and a split within kLipSplitSpacing
        // of the last one is not opened again.
        // HEAD-frame rest points (up, out, left): the eyes' centres, the
        // nostrils, the nose from between the nostrils to the bridge, the
        // mouth's middle and the two lips' (a blow above kMouthMiddle splits
        // the upper lip).
        struct Landmarks {Vec eye[2],nostril[2],nose,bridge,mouth;};
        constexpr float kEyeUp=3.03f,kEyeOut=5.71f,kEyeLeft=2.28f,kNostrilUp=0.10f,kNostrilOut=8.32f,kNostrilLeft=0.66f,kBridgeUp=2.63f,kBridgeOut=7.90f;
        constexpr float kMouthMiddle=-1.85f,kMouthOut=8.05f,kUpperLipUp=-1.56f,kUpperLipOut=8.11f,kLowerLipUp=-2.14f,kLowerLipOut=8.0f,kLipAlong=0.9f;
        constexpr float kEyeReach=2.5f,kNoseReach=1.6f,kMouthReach=2.0f;
        constexpr float kNoseSeverity=0.3f,kBothNostrils=0.5f,kLipSeverity=0.35f;
        constexpr std::uint32_t kBothNostrilsPrior=2;
        constexpr float kNoseRun=8.0f,kNoseRunPerSeverity=12.0f,kNoseRunPerBlow=2.0f,kLipRun=6.0f,kLipRunPerSeverity=8.0f;
        constexpr float kLipSplitSpacing=0.5f,kLipHalfLength=0.3f,kLipHalfLengthPerSeverity=0.25f,kLipHalfWidth=0.05f,kLipDepth=0.35f;
        constexpr double kFaceRunSeconds=7.0;
        struct FaceBleed {std::uint32_t target{};double nose{-1.0e9},lip{-1.0e9},used{};Vec splitAt{};bool splitOpen{};};
        std::array<FaceBleed,8> faceBleeds{};
        FaceBleed& faceBleedOf(std::uint32_t target,double now) {
            FaceBleed* slot=&faceBleeds[0];
            for(auto& f:faceBleeds){if(f.target==target){f.used=now;return f;}if(f.used<slot->used)slot=&f;}
            *slot=FaceBleed{};slot->target=target;slot->used=now;
            return *slot;
        }
        void faceBlow(RE::Actor& target,const Hit& hit,float severity,double now) {
            wound_bones::Bones bones{};
            if(!hit.humanHead||!wound_bones::of(target,bones)||!bones[0])return;
            const auto frame=bones[0]->world;
            const float s=frame.scale>0.0f?frame.scale:1.0f;
            const auto at=[&](float up,float out,float left){return wound_bones::toWorld(frame,Vec{up,out,left});};
            const Landmarks face{{at(kEyeUp,kEyeOut,kEyeLeft),at(kEyeUp,kEyeOut,-kEyeLeft)},{at(kNostrilUp,kNostrilOut,kNostrilLeft),at(kNostrilUp,kNostrilOut,-kNostrilLeft)},
                at(kNostrilUp,kNostrilOut,0.0f),at(kBridgeUp,kBridgeOut,0.0f),at(kMouthMiddle,kMouthOut,0.0f)};
            const float toEye[2]{length(sub(hit.point,face.eye[0])),length(sub(hit.point,face.eye[1]))};
            const float toNose=offLine(hit.point,face.nose,face.bridge),toMouth=length(sub(hit.point,face.mouth));
            const bool eye=std::min(toEye[0],toEye[1])<=kEyeReach*s;
            const bool nose=toNose<=kNoseReach*s&&severity>=kNoseSeverity;
            const bool mouth=toMouth<=kMouthReach*s&&severity>=kLipSeverity;
            if(!eye&&!nose&&!mouth)return;
            {
                // The blow fell on the face's own bare skin.
                const decals::SkinSession posedOnce;
                std::array<decals::BindPoint,8> found{};
                const std::size_t count=decals::bindPoints(target.Get3D(),hit.point,1.0f,decals::Surfaces::Skin,found.data(),found.size());
                const decals::BindPoint* nearest=nullptr;
                for(std::size_t i=0;i<count;++i)if(!nearest||found[i].distance<nearest->distance)nearest=&found[i];
                if(!nearest||!decals::bareSkin(nearest->shape))return;
            }
            const Vec up=wound_bones::directionToWorld(frame,Vec{1.0f,0.0f,0.0f}),out=wound_bones::directionToWorld(frame,Vec{0.0f,1.0f,0.0f});
            const float build=static_cast<float>(hit.prior)/static_cast<float>(kBlowsCounted);
            if(eye) {
                const int side=toEye[0]<=toEye[1]?0:1;
                const float left=side==0?1.0f:-1.0f;
                surface_paint::bruise(target,face.eye[side],(1.5f+0.8f*severity+0.4f*build)*s,std::min(1.0f,0.7f+0.3f*severity+0.2f*build));
                surface_paint::bruiseAlong(target,at(1.9f,6.5f,left*1.4f),at(2.0f,6.1f,left*3.2f),(0.9f+0.5f*severity+0.3f*build)*s,std::min(1.0f,0.85f+0.3f*severity));
                ++blackEyes;logFace(hit,"black eye",severity);
            }
            if(!nose&&!mouth)return;
            FaceBleed& bleed=faceBleedOf(hit.target,now);
            if(nose) {
                const Vec under=add(face.nose,mul(up,-0.45f*s));
                surface_paint::soak(target,under,(0.9f+0.6f*severity)*s,0.85f);
                if(now-bleed.nose>=kFaceRunSeconds) {
                    const bool both=severity>=kBothNostrils||hit.prior>=kBothNostrilsPrior;
                    const int nearer=length(sub(hit.point,face.nostril[0]))<=length(sub(hit.point,face.nostril[1]))?0:1;
                    const float volume=(kNoseRun+kNoseRunPerSeverity*severity+kNoseRunPerBlow*static_cast<float>(hit.prior))*s;
                    for(int n=0;n<2;++n) {
                        if(n!=nearer&&!both)continue;
                        // From the upper lip just below the nostril, which faces out and down, so it runs over the lip.
                        body_runs::start(target,add(face.nostril[n],add(mul(up,-0.4f*s),mul(out,0.1f*s))),volume,static_cast<std::uint32_t>(spatter.next()*1e6f));
                    }
                    bleed.nose=now;
                }
                ++noseBleeds;logFace(hit,"nosebleed",severity);
            }
            if(mouth) {
                const Vec local=wound_bones::toLocal(frame,hit.point);
                const float along=std::clamp(local.z,-kLipAlong,kLipAlong);
                const Vec lip=local.x>=kMouthMiddle?at(kUpperLipUp,kUpperLipOut,along):at(kLowerLipUp,kLowerLipOut,along);
                // A vertical split across the lip, straight into the face.
                if(!bleed.splitOpen||length(sub(lip,bleed.splitAt))>kLipSplitSpacing*s) {
                    surface_paint::hole(target,lip,mul(out,-1.0f),up,(kLipHalfLength+kLipHalfLengthPerSeverity*severity)*s,(kLipHalfWidth+0.04f*severity)*s,(kLipDepth+0.3f*severity)*s,0.4f,surface_paint::HoleProfile::Split);
                    bleed.splitAt=lip;bleed.splitOpen=true;
                }
                if(now-bleed.lip>=kFaceRunSeconds) {
                    body_runs::start(target,lip,(kLipRun+kLipRunPerSeverity*severity)*s,static_cast<std::uint32_t>(spatter.next()*1e6f));
                    bleed.lip=now;
                }
                ++splitLips;logFace(hit,"split lip",severity);
            }
        }
        void blunt(RE::Actor& target,const Hit& hit,double now) {
            const float severity=severityOf(hit);
            if(fist(hit.cause))knuckles(target,hit,severity,static_cast<float>(hit.prior)/static_cast<float>(kBlowsCounted));
            else{surface_paint::bruise(target,hit.point,1.5f+4.0f*severity,0.5f+0.5f*severity);++bruisesLaid;}
            faceBlow(target,hit,severity,now);
            // Only a blow hard enough for its weapon to split the skin (plan)
            // carves a split: a bash or a tap with a bar bruises, and a split
            // carved by every blunt blow read as a blade's cut.
            if(!splits(hit.plan.family))return;
            Vec into{},across{};
            if(!unit(mul(hit.outward,-1.0f),into))return;
            // The split runs across the blow's motion over the skin, or anywhere for a blow straight in.
            if(!unit(cross(into,motion(hit).tangent),across)&&!unit(perpendicular(into),across))return;
            const Vec side=cross(into,across);
            const auto toward=[&](float angle){return add(mul(across,std::cos(angle)),mul(side,std::sin(angle)));};
            const float length=(0.45f*spatter.next()+0.8f)*(severity*4.0f+2.5f)*0.7f;
            const Groove g{0.08f+0.06f*severity,0.5f+0.6f*severity,0.5f,0.0f};
            const float shape=spatter.next();
            const auto line=[&](const Vec& a,const Vec& b){carve(target,g,1.0f,a,b,hit.outward,surface_paint::HoleProfile::Split);};
            if(shape<0.82f) {
                const Vec start=sub(hit.point,mul(across,length*0.5f)),end=add(hit.point,mul(across,length*0.5f));
                line(start,end);
                if(shape>=0.5f) {
                    const float at=0.6f+0.3f*spatter.next(),arm=(1.0f-at)*length;
                    const Vec fork=add(start,mul(across,at*length));
                    line(fork,add(fork,mul(toward(0.6f+0.8f*spatter.next()),arm)));
                    line(fork,add(fork,mul(toward(-(0.6f+0.8f*spatter.next())),arm)));
                }
            }else{
                const int rays=4+static_cast<int>(spatter.next()*2.99f);
                const float turn=6.2831853f/static_cast<float>(rays),offset=spatter.next()*turn;
                for(int r=0;r<rays;++r) {
                    const float angle=offset+turn*static_cast<float>(r)+(spatter.next()-0.5f)*0.5f*turn;
                    line(hit.point,add(hit.point,mul(toward(angle),length*0.5f*(0.6f+0.4f*spatter.next()))));
                }
            }
            ++splitsLaid;
        }
        // A swing this short on the skin is laid as it struck.
        constexpr float kShortestPath=1.5f;
        Random cutting{0x1B873593u};
        // A waiting cut laid along its swing's path across the posed skin: the
        // path's middle found on the skin along the contact normal, the art's
        // top toward where the swing left, its length the path's.
        void placeAlong(RE::Actor& target,const Hit& hit,const SwingPath& path) {
            auto* skin=target.Get3D();auto* cell=target.GetParentCell();
            if(!skin||!cell){refusedWounds.fetch_add(1,std::memory_order_relaxed);return;}
            const decals::SkinSession posedOnce;
            Vec normal{};
            if(!unit(path.normal,normal))normal=hit.outward;
            const Vec middle=mul(add(path.start,path.end),0.5f);
            Hit cut=hit;cut.point=middle;cut.outward=normal;cut.skin=false;
            decals::Crossing c{};
            if(crossing(target,middle,mul(normal,-1.0f),kMeleeSearch,kMeleeSearch,c)) {
                cut.skin=true;
                if(c.found){cut.point=add(middle,mul(normal,kMeleeSearch-c.entry));cut.outward=c.entryNormal;}
                else{cut.point=c.nearPoint;cut.outward=c.nearNormal;}
            }
            const Vec travel=sub(path.end,path.start);
            const float span=length(sub(travel,mul(cut.outward,dot(travel,cut.outward))));
            // Every wound laid along a swing is a cut (Lay::Motion).
            const bool cuts=hit.plan.spray==Spray::Cut&&surface_paint::installed();
            Vec along{};
            if(hit.plated) {
                // Power armour: the swing scratches the plate along its path,
                // or where it struck when it was only a touch; no wound is laid.
                if(!cuts)return;
                if(span<kShortestPath||!onSurface(travel,cut.outward,along)){if(!path.entered)carveAt(target,cut);return;}
                (void)carve(target,grooveOf(cut.cause),grooveStrength(cut),path.start,path.end,cut.outward,surface_paint::HoleProfile::Slit,true);
                return;
            }
            if(span<kShortestPath||!onSurface(travel,cut.outward,along)) {
                // Only a touch. Where the blade then went in, the stab's slit
                // is its wound (blood::entered) and the touch lays no cut.
                if(path.entered)return;
                placeNow(target,hit,cuts&&cut.skin,cutting);carveAt(target,cut);return;
            }
            // The groove follows the swing itself, start to end, read onto the
            // skin point by point, and is the cut's shape (paints): a swing
            // that carved one takes no decal, wherever the path's middle lies;
            // one that found no skin to cut keeps its decal.
            const bool painted=cuts&&carve(target,grooveOf(cut.cause),grooveStrength(cut),path.start,path.end,cut.outward,surface_paint::HoleProfile::Slit)>0;
            Plan plan=hit.plan;
            if(std::find(kCutTiers.begin(),kCutTiers.end(),plan.family)!=kCutTiers.end())cutOf(span,plan.family,plan.t);
            else plan.t=std::clamp(sized(plan.family,span),0.0f,1.0f);
            auto p=skinPlacement(skin,cell,cut.point,mul(cut.outward,-1.0f),cut.skin);
            p.along=along;
            float side{};bool laid{};
            if(!painted) {
                const auto choice=single(plan.family,cutting);
                side=skinSide(plan.family,choice,plan.t,true);
                laid=place(p,choice,side);
            }
            spdlog::info("BLOOD swing cut {} cause={} target={:08X} path={:.1f}gu over {} ms ({} contacts) side={:.1f} at=({:.1f},{:.1f},{:.1f}) along=({:.2f},{:.2f},{:.2f}) onSkin={} placed={} painted={}",
                name(plan.family),kCauses[static_cast<std::size_t>(hit.cause)],hit.target,span,path.milliseconds,path.contacts,side,
                cut.point.x,cut.point.y,cut.point.z,along.x,along.y,along.z,cut.skin,laid,painted);
            if(laid||painted){wounds.fetch_add(1,std::memory_order_relaxed);kinds[static_cast<std::size_t>(plan.spray)].fetch_add(1,std::memory_order_relaxed);}
            else refusedWounds.fetch_add(1,std::memory_order_relaxed);
            if(painted)paintedWounds.fetch_add(1,std::memory_order_relaxed);
        }
        RE::Actor* woundable(std::uint32_t form) {
            auto* object=RE::TESForm::GetFormByID(form);auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&!actor->IsDeleted()&&actor->Get3D()?actor:nullptr;
        }

        // Bleeding sites: a wound that opens the skin keeps bleeding after its
        // hit. An outward gush dies away within kGushSeconds. The wound can
        // also open an artery, with a chance that rises with the vessels under
        // its bone (kArteryChance): a jet that pulses with the heartbeat at
        // full strength for kJetFullSeconds and fades out by kJetEndSeconds,
        // whether or not he dies meanwhile, as the heart beats on for seconds.
        // A corpse dead longer than death_voices' verdict memory (a body shot
        // after the fight) does not jet. The site is kept on the nearest wound
        // bone, so the blood comes from the wound however he moves, and its
        // drops fly and stain like spatter (castArcs). A stump always jets.
        // A jet's stream: aim is the nozzle's direction in the bone's frame,
        // rolled each beat; planes are where this beat's stream lands.
        struct Plane {Vec point{},normal{};};
        struct Site {
            std::uint32_t victim{};std::size_t bone{};Vec local{},normal{};double start{};
            float size{},phase{},gushCarry{};bool jet{};
            std::uint32_t stream{},seq{};Vec aim{};float breakup{},streamCarry{};bool aimed{},predict{};
            double lastPiece{}; // a site outlives its jet until its last stream piece has landed
            std::array<Plane,3> planes{};std::uint32_t planeCount{};
        };
        std::array<Site,32> sites{};std::size_t siteCount{};
        // Arterial streams. TTWVR's jet (doc 06: 1.25 Hz heartbeat, its speed,
        // 14 degree cone and vertical bias, full for 5 s and gone by 10 s) lets
        // its drops go one by one, which reads as scattered drops. Here the
        // jet's nozzle holds one direction for a beat and pushes a stream of
        // pieces along it while the heart pushes: each piece flies its own
        // arc, joined to the one before it (a tube) until the stream breaks
        // into drops 0.10-0.18 s out. Where it breaks up, every third piece
        // goes on as a drop (castArcs), so the jet's stains lie where its
        // stream is seen to land (about TTWVR's 8.46 drops a second at full
        // beat); the other pieces are drawn only and end on the surfaces the
        // beat's arcs reach (cast once per beat at its slowest, middle and
        // peak speed against the burst's scene).
        struct StreamPiece {Vec origin,velocity;double spawn{};float size{},breakup{};std::uint32_t victim{},stream{},seq{};bool alive{};};
        constexpr std::size_t kMaxStreamPieces=512;
        std::array<StreamPiece,kMaxStreamPieces> pieces{};std::size_t nextPiece{};
        std::uint32_t nextStream{1};
        constexpr float kStreamPiecesPerSecond=60.0f,kStreamFlowing=0.05f,kStreamJitter=1.5f,kStreamLinkMax=4.0f;
        constexpr float kBreakupMin=0.10f,kBreakupMax=0.18f,kStreamSeconds=1.2f,kStreamChord=0.04f;
        constexpr std::uint32_t kStreamDropEvery=3;
        std::uint64_t streamPieces{},streamPredictions{};
        constexpr float kGushSeconds=1.1f,kGushDecaySeconds=0.45f,kGushDropsPerSecond=15.0f,kGushCone=25.0f;
        constexpr float kJetFullSeconds=5.0f,kJetEndSeconds=10.0f,kHeartbeatHz=1.25f,kJetCone=14.0f;
        constexpr std::size_t kMaxJets=16;
        constexpr float kSiteLift=0.3f;          // drops leave just above the skin
        constexpr double kLongestSiteStep=0.1;   // a hitch never pours a second of blood at once
        std::uint64_t sitesStarted{},jetsStarted{},sitesLost{};
        // Soaked skin around a wound (surface_paint), game units.
        constexpr float kSoakRadius=3.0f,kSoakPerSize=2.5f,kStumpSoakRadius=8.0f;
        // How far a run from a wound can flow (body_runs), game units.
        constexpr float kRunVolume=14.0f,kRunVolumePerSize=10.0f,kStumpRunVolume=30.0f;
        constexpr int kStumpRuns=3;
        constexpr float kRunDripSpeed=20.0f;     // a drop leaving the skin, game units per second
        double lastRunStep{};
        double lastSiteStep{};
        // The hole a wound opens (surface_paint::hole): a round bullet hole along
        // the shot, a wider one where it leaves, a slit across a stab's blade.
        enum class Opening {Entry,Exit,Stab,None};
        // An entry is the bullet's own width (inches to game units: 2.54 / 1.428,
        // halved for the radius); its exit opens wider and tears more the more
        // energy the round carries through. Without a known round, TTWVR's track
        // (radius 0.20-0.23) grows a little with the damage.
        constexpr float kRadiusPerInch=0.889f,kBulletHole=0.22f,kBulletHolePerSize=0.03f,kBulletDepth=2.5f,kExitDepth=2.0f;
        constexpr float kExitGrowthBase=1.5f,kExitGrowthPerEnergy=1.0f/1500.0f,kExitGrowthMax=6.0f,kExitGrowthUnknown=1.8f;
        constexpr float kEntryRagged=0.25f,kExitRagged=0.6f,kExitRaggedEnergy=3000.0f;
        constexpr float kHoleShown=1.6f;
        // A stab's slit is the blade's section where it went in: as long as the
        // blade is wide at the depth the tip reached, the point widening to full
        // width over a run as long as the blade is wide, and as wide as the
        // blade is thick, the skin closing to half. It goes as deep as the tip
        // (at least kStabDepth, the cavity the shader shows). A blade with no
        // bounds (an NPC's, or a vanilla stab) keeps a knife's slit.
        constexpr float kStabHalfLength=0.8f,kStabHalfWidth=0.15f,kStabDepth=2.0f,kStabNarrowest=0.25f,kStabSkinClose=0.5f;
        struct Slit {float halfLength,halfWidth,depth;};
        Slit slitOf(const Hit& hit) {
            if(!(hit.bladeWidth>0.0f))return {kStabHalfLength,kStabHalfWidth,kStabDepth};
            const float reached=std::max(hit.depth,kStabDepth);
            const float width=hit.bladeWidth*std::clamp(reached/hit.bladeWidth,kStabNarrowest,1.0f);
            return {width*0.5f,std::max(0.05f,hit.bladeThickness*0.5f*kStabSkinClose),reached};
        }
        // The trauma halo (surface_paint::halo: a red flush on bare skin that
        // bruises over minutes) and blood speckle (surface_paint::speckle,
        // fine droplets on every surface) round an opening, sized from the
        // opening's own radius and the round's energy e (energyOf: 0.6-4, a
        // 10mm about 1.2, a .308 2.5):
        // - entry: halo kEntryHaloRadii + kEntryHaloPerEnergy e radii (about
        //   2-6 units), strength rising with e; a light speckle a little wider;
        // - exit: halo and speckle wider and stronger, in the exit's radii;
        // - crater: the widest, in the torn rim's radius;
        // - stab: a small, weak halo past the slit's ends, no speckle.
        // A blade's cut takes a thin halo along it (carve), a blunt split
        // none: its blow's bruise is there already (blunt). Radii are capped
        // (kSurroundLargest) so one mark reaches a bounded share of the
        // shape's paint grid.
        constexpr float kEntryHaloRadii=2.5f,kEntryHaloPerEnergy=1.5f,kEntryHaloMin=1.0f,kEntryHaloMax=6.0f;
        constexpr float kEntrySpeckleRadii=4.0f,kEntrySpecklePerEnergy=2.0f,kEntrySpeckleMin=1.5f,kEntrySpeckleMax=6.0f,kEntrySpeckle=0.3f;
        constexpr float kExitHaloRadii=2.0f,kExitHaloPerEnergy=0.5f,kExitHaloMin=1.5f,kExitHaloMax=8.0f;
        constexpr float kExitSpeckleRadii=3.0f,kExitSpecklePerEnergy=1.0f,kExitSpeckleMin=3.0f,kExitSpeckleMax=10.0f,kExitSpeckle=0.7f;
        constexpr float kCraterHaloRadii=1.6f,kCraterSpeckleRadii=2.0f,kCraterHalo=0.7f,kCraterSpeckle=0.9f;
        constexpr float kStabHaloEnds=1.8f,kStabHaloBase=0.5f,kStabHaloMin=0.8f,kStabHaloMax=3.0f,kStabHalo=0.3f;
        constexpr float kSurroundLargest=12.0f;
        // A shotgun shell's pellets share a surround: the first pellet of a
        // shell on a target lays one sized for the shell (kShellHalo,
        // kShellSpeckle units), and a pellet lays another only farther than
        // kShellSurroundSpread from every one that shell laid, at most
        // kShellSurrounds a shell, so a shell's 8-12 pellets add at most six marks a shape.
        constexpr double kShellSeconds=0.08;     // a shell's pellets land within this
        constexpr float kShellHalo=4.0f,kShellHaloStrength=0.45f,kShellSpeckle=6.0f,kShellSpeckleStrength=0.5f,kShellSurroundSpread=10.0f;
        constexpr int kShellSurrounds=3;
        struct ShellSurround {std::uint32_t target{};double at{};Vec point{};};
        std::array<ShellSurround,16> shellSurrounds{};std::size_t nextShellSurround{};
        bool shellSurround(const Hit& hit,const Vec& point,double now) {
            int laid=0;
            for(const auto& s:shellSurrounds) {
                if(s.target!=hit.target||now-s.at>=kShellSeconds)continue;
                if(length(sub(s.point,point))<kShellSurroundSpread)return false;
                ++laid;
            }
            if(laid>=kShellSurrounds)return false;
            shellSurrounds[nextShellSurround++%shellSurrounds.size()]={hit.target,now,point};
            return true;
        }
        // Hair the stroke's line crossed before the skin, or past an exit,
        // takes a matted soak there as large as the skin's (startSite), and
        // a shot's speckle; the wound itself stays on the skin under it.
        constexpr float kHairSoakStrength=0.85f;
        float hairSoakOf(float size){return kSoakRadius+kSoakPerSize*size;}
        void openHole(RE::Actor& actor,const Hit& hit,Opening opening,const Vec& point,const Vec& outward,float size,double now) {
            if(opening==Opening::None)return;
            Vec into=mul(outward,-1.0f),travel{};
            // A shot or stab goes in along its travel unless it runs nearly along the skin.
            if(opening!=Opening::Exit&&unit(hit.velocity,travel)&&dot(travel,into)>0.25f)into=travel;
            if(opening==Opening::Stab) {
                const Slit slit=slitOf(hit);
                surface_paint::hole(actor,point,into,hit.edge,slit.halfLength,slit.halfWidth,slit.depth,kEntryRagged,surface_paint::HoleProfile::Slit);
                surface_paint::throughHair(actor,hit.line,hit.lineDirection,hit.lineToSkin,hairSoakOf(size),kHairSoakStrength,0.0f,0.0f);
                surface_paint::flush(actor,point,std::clamp(kStabHaloEnds*slit.halfLength+kStabHaloBase,kStabHaloMin,kStabHaloMax),kStabHalo);
                return;
            }
            const Bore bore=boreOf(hit);
            const float e=energyOf(hit);
            // A round's own width is a few millimetres, too small to read as a hole
            // at arm's length in the headset: the opening is shown kHoleShown times wider.
            const float entry=(bore.known?bore.diameter*kRadiusPerInch:kBulletHole+kBulletHolePerSize*size)*kHoleShown;
            if(opening==Opening::Entry) {
                surface_paint::hole(actor,point,into,Vec{},entry,entry,kBulletDepth,kEntryRagged,surface_paint::HoleProfile::BulletEntry);
                const float speckled=hit.cause==Cause::Shotgun?kShellSpeckle*0.5f:std::clamp(entry*(kEntrySpeckleRadii+kEntrySpecklePerEnergy*e),kEntrySpeckleMin,kEntrySpeckleMax);
                surface_paint::throughHair(actor,hit.line,hit.lineDirection,hit.lineToSkin,hairSoakOf(size),kHairSoakStrength,speckled,kEntrySpeckle);
                if(hit.cause==Cause::Shotgun) {
                    if(!shellSurround(hit,point,now))return;
                    surface_paint::flush(actor,point,kShellHalo,kShellHaloStrength);
                    surface_paint::speckle(actor,point,kShellSpeckle,kShellSpeckleStrength);
                    return;
                }
                surface_paint::flush(actor,point,std::clamp(entry*(kEntryHaloRadii+kEntryHaloPerEnergy*e),kEntryHaloMin,kEntryHaloMax),std::clamp(0.25f+0.1f*e,0.25f,0.55f));
                surface_paint::speckle(actor,point,std::clamp(entry*(kEntrySpeckleRadii+kEntrySpecklePerEnergy*e),kEntrySpeckleMin,kEntrySpeckleMax),kEntrySpeckle);
                return;
            }
            const float growth=bore.known?std::clamp(kExitGrowthBase+bore.energy*kExitGrowthPerEnergy,kExitGrowthBase,kExitGrowthMax):kExitGrowthUnknown;
            const float ragged=kEntryRagged+(kExitRagged-kEntryRagged)*(bore.known?std::clamp(bore.energy/kExitRaggedEnergy,0.0f,1.0f):0.3f);
            const float exit=entry*growth;
            surface_paint::hole(actor,point,into,Vec{},exit,exit,kExitDepth,ragged,surface_paint::HoleProfile::BulletExit);
            surface_paint::throughHair(actor,point,hit.lineDirection,kUnderHair,hairSoakOf(size),kHairSoakStrength,
                std::clamp(exit*(kExitSpeckleRadii+kExitSpecklePerEnergy*e),kExitSpeckleMin,kExitSpeckleMax),kExitSpeckle);
            surface_paint::flush(actor,point,std::clamp(exit*(kExitHaloRadii+kExitHaloPerEnergy*e),kExitHaloMin,kExitHaloMax),std::clamp(0.35f+0.1f*e,0.35f,0.65f));
            surface_paint::speckle(actor,point,std::clamp(exit*(kExitSpeckleRadii+kExitSpecklePerEnergy*e),kExitSpeckleMin,kExitSpeckleMax),kExitSpeckle);
        }
        void startSite(const Hit& hit,const Vec& point,const Vec& outward,double now,Opening opening) {
            auto* actor=woundable(hit.target);
            Vec normal{};
            if(!actor||!unit(outward,normal))return;
            const float size=std::clamp(hit.damage/25.0f,0.6f,2.0f);
            // The opening is the wound's shape, which took no decal for it
            // (paints), so it opens whether or not a bleeding site can start:
            // a body without wound bones or with every site taken still has it.
            openHole(*actor,hit,opening,point,normal,size,now);
            wound_bones::Bones bones{};
            if(!wound_bones::of(*actor,bones))return;
            if(siteCount==sites.size()){++sitesLost;return;}
            const std::size_t bone=wound_bones::nearest(bones,point);
            const auto& frame=bones[bone]->world;
            std::size_t jets=0;
            for(std::size_t i=0;i<siteCount;++i)jets+=sites[i].jet?1u:0u;
            const bool beating=!actor->IsDead(false)||death_voices::verdict(hit.target)!=death_voices::Voice::Undecided;
            const bool jet=beating&&jets<kMaxJets&&spatter.next()<kArteryChance[bone];
            sites[siteCount++]={.victim=hit.target,.bone=bone,.local=wound_bones::toLocal(frame,point),.normal=wound_bones::directionToLocal(frame,normal),
                .start=now,.size=size,.phase=spatter.next(),.jet=jet,.stream=nextStream++};
            ++sitesStarted;if(jet)++jetsStarted;
            // The skin around an open wound soaks with its blood, and blood runs down from it.
            surface_paint::soak(*actor,point,kSoakRadius+kSoakPerSize*size,jet?1.0f:0.8f);
            for(int run=0;run<(jet?2:1);++run)
                body_runs::start(*actor,point,kRunVolume+kRunVolumePerSize*size,static_cast<std::uint32_t>(spatter.next()*1e6f));
        }
        // Severed limbs, queued from the strike's thread for the game thread.
        std::mutex stumpLock;
        std::array<std::pair<std::uint32_t,std::uint32_t>,8> severedLimbs{};std::size_t severedCount{};
        std::uint64_t stumpsStarted{};
        // The wound bone (wound_bones::kBones) a severed body part was cut at,
        // by the engine's body-part type: head parts at the head, arm1 at the
        // upper arm, arm2 at the forearm, leg1-3 at the thigh, calf and foot.
        constexpr std::size_t kNoStump=wound_bones::kBones.size();
        std::size_t stumpBone(std::uint32_t limb) {
            switch(limb) {
            case 1:case 2:case 5:case 16:return 0;
            case 6:return 6;case 7:return 7;case 8:return 9;case 9:return 10;
            case 10:return 12;case 11:return 13;case 12:return 14;
            case 13:return 15;case 14:return 16;case 15:return 17;
            default:return kNoStump;
            }
        }
        // The stump lies at the cut bone's origin and faces along its long
        // axis (the node's local X), the way the lost part went.
        void startStump(std::uint32_t target,std::uint32_t limb,double now) {
            const std::size_t bone=stumpBone(limb);
            auto* actor=bone!=kNoStump?woundable(target):nullptr;
            wound_bones::Bones bones{};
            if(!actor||!wound_bones::of(*actor,bones)||!bones[bone])return;
            if(siteCount==sites.size()){++sitesLost;return;}
            sites[siteCount++]={.victim=target,.bone=bone,.local=Vec{0.0f,0.0f,0.0f},.normal=Vec{1.0f,0.0f,0.0f},
                .start=now,.size=2.0f,.phase=spatter.next(),.jet=true,.stream=nextStream++};
            ++sitesStarted;++jetsStarted;++stumpsStarted;
            surface_paint::soak(*actor,bones[bone]->world.translate,kStumpSoakRadius,1.0f);
            for(int run=0;run<kStumpRuns;++run)
                body_runs::start(*actor,bones[bone]->world.translate,kStumpRunVolume,static_cast<std::uint32_t>(spatter.next()*1e6f));
        }
        // Wounds that open the skin bleed: shots, stabs and cuts on the skin
        // (burns cauterize, blows bruise), and a bullet's exit as well.
        // Partial destruction: a round heavy enough (kCraterEnergy ft-lb and
        // up) tears a crater where it leaves him, or where it stays in, and a
        // shotgun blast within kBlastRange one at its entry per shell, its
        // pellets' own holes round it. Sized by the round's energy, or by the
        // blast's range: a painted hole lined with the game's flesh and the
        // skin round it soaked. With CraterMeshCuts the crater also takes the
        // skin and armour out of his mesh (body_cuts::cut: a .308 about 4
        // units across the exit, a .50 7) and the game's gore shows through
        // the gap (gore_insides).
        constexpr float kCraterEnergy=1800.0f,kBlastRange=105.0f;
        bool craterCuts{};
        constexpr float kShellSpread=8.0f;       // a shell's pellets land within kShellSeconds and this of each other
        constexpr float kRimReach=1.25f;         // the torn rim painted past the cut
        struct Crater {std::uint32_t target{};double at{};Vec point{};};
        std::array<Crater,8> recentCraters{};std::size_t nextCrater{};
        std::uint64_t craters{};
        void crater(const Hit& hit,double now) {
            auto* actor=woundable(hit.target);
            if(!actor||!hit.skin)return;
            // cut: the radius taken out of the mesh; the painted rim reaches kRimReach past it.
            float cut{},depth{};Vec point{},outward{};
            if(hit.cause==Cause::Shotgun) {
                if(!(hit.range>0.0f&&hit.range<kBlastRange))return;
                for(const auto& c:recentCraters)if(c.target==hit.target&&now-c.at<kShellSeconds&&length(sub(c.point,hit.point))<kShellSpread)return;
                const float t=hit.range/kBlastRange;
                cut=5.0f-2.0f*t;depth=4.5f-1.5f*t;point=hit.point;outward=hit.outward;
            }else {
                const Bore bore=boreOf(hit);
                if(!bore.known||bore.energy<kCraterEnergy)return;
                const float e=std::sqrt(bore.energy/kEnergyBase);
                cut=std::clamp(1.6f*e,2.5f,7.0f);depth=std::clamp(1.2f*e,2.5f,6.0f);
                point=hit.exits?hit.exit:hit.point;outward=hit.exits?hit.exitOutward:hit.outward;
                if(!hit.exits){cut*=0.7f;depth*=0.8f;}
            }
            recentCraters[nextCrater++%recentCraters.size()]={hit.target,now,hit.point};
            const RE::NiPoint3 at{point.x,point.y,point.z},into{-outward.x,-outward.y,-outward.z};
            const float rim=cut*kRimReach;
            // The rim is painted before the cut, while the skin at its centre is still there to key it to.
            surface_paint::hole(*actor,at,into,{},rim,rim*spatter.range(0.8f,1.0f),depth,0.9f,surface_paint::HoleProfile::Crater);
            surface_paint::soak(*actor,at,rim*2.2f,1.0f);
            surface_paint::flush(*actor,at,std::min(rim*kCraterHaloRadii,kSurroundLargest),kCraterHalo);
            surface_paint::speckle(*actor,at,std::min(rim*kCraterSpeckleRadii,kSurroundLargest),kCraterSpeckle);
            if(craterCuts){body_cuts::cut(*actor,at,into,cut);gore_insides::open(*actor,at,into,cut);}
            ++craters;
        }
        // Energy weapons leave cauterised wounds that never bleed: no bleeding
        // site, soak, run or drop (spawn and bleed give a burn none), and no
        // trauma halo, because the burn laid round each (surface_paint::burn,
        // the red, blistered ring past the hole's own char lip and seared
        // band) is its surround. Radii and depths in game units, against a
        // bullet's entry (radius 0.32-0.57 from a 5.56 to a 10mm, kHoleShown
        // included, 2.5 deep):
        // - laser: a beam's narrow, clean hole, kLaserHole plus
        //   kLaserHolePerDamage a point of damage (0.16-0.30), shallow
        //   (1.0-1.3); its burn ring kLaserRing plus kLaserRingRadii radii
        //   (about 3 units) at kLaserBurn, under the 0.5 a burn's char starts
        //   at: the hole's lip is its char;
        // - plasma: a bolt's wide, melted hole (0.5-0.9), deep (3.5-4.5) and
        //   ragged; its burn about 5.5 units, strong enough to char past the lip;
        // - plasma blast: one large burn, wide and shallow for its width
        //   (1.6-2.4, 2.6-3.0 deep), its burn up to kSurroundLargest.
        // A beam or bolt that crossed hair before the skin singes it along its
        // line. Only a ballistic round's line reports an exit (onSkin), so a
        // beam leaves none. A flame opens nothing: its area burn
        // (surface_paint::flameBurn, kFlameRadius plus kFlameRadiusPerDamage,
        // at kFlameStrength plus kFlameStrengthPerDamage) builds as the stream
        // keeps hitting. Surface classes (cloth, armour, hair) are the paint's.
        constexpr float kLaserHole=0.16f,kLaserHolePerDamage=0.004f,kLaserHoleMax=0.3f,kLaserDepth=1.0f,kLaserDepthPerDamage=0.005f,kLaserDepthMax=1.3f,kLaserRagged=0.08f;
        constexpr float kLaserRing=2.0f,kLaserRingRadii=3.0f,kLaserBurn=0.5f,kLaserSinge=0.8f;
        constexpr float kPlasmaHole=0.5f,kPlasmaHolePerDamage=0.008f,kPlasmaHoleMax=0.9f,kPlasmaDepth=3.5f,kPlasmaDepthPerDamage=0.01f,kPlasmaDepthMax=4.5f,kPlasmaRagged=0.55f;
        constexpr float kPlasmaRing=3.0f,kPlasmaRingRadii=3.5f,kPlasmaBurn=0.85f,kPlasmaSinge=1.6f;
        constexpr float kBlastHole=1.6f,kBlastHolePerDamage=0.008f,kBlastHoleMax=2.4f,kBlastDepth=2.0f,kBlastDepthRadii=0.4f,kBlastRagged=0.8f;
        constexpr float kBlastRing=3.0f,kBlastRingRadii=3.0f,kBlastBurn=0.95f;
        constexpr float kFlameRadius=3.5f,kFlameRadiusPerDamage=0.08f,kFlameRadiusMax=6.0f,kFlameStrength=0.35f,kFlameStrengthPerDamage=0.01f,kFlameStrengthMax=0.6f;
        // Painted this report: energy wounds by cause, and the marks a flame laid and fed (flameBurn).
        std::uint64_t burnsLaser{},burnsPlasma{},burnsFlame{},flameMarks{},flameFed{};
        void energyWound(RE::Actor& actor,const Hit& hit) {
            const float damage=hit.damage;
            if(hit.cause==Cause::Flame) {
                const auto burned=surface_paint::flameBurn(actor,hit.point,std::min(kFlameRadius+kFlameRadiusPerDamage*damage,kFlameRadiusMax),
                    std::min(kFlameStrength+kFlameStrengthPerDamage*damage,kFlameStrengthMax));
                flameMarks+=burned.laid;flameFed+=burned.fed;++burnsFlame;
                return;
            }
            Vec into=mul(hit.outward,-1.0f),travel{};
            // A beam or bolt goes in along its travel unless it runs nearly along the skin.
            if(unit(hit.velocity,travel)&&dot(travel,into)>0.25f)into=travel;
            const bool laser=hit.cause==Cause::Laser,blast=hit.cause==Cause::PlasmaBlast;
            float radius{},side{},depth{},ragged{},ring{},strength{},singe{};
            if(laser) {
                radius=side=std::min(kLaserHole+kLaserHolePerDamage*damage,kLaserHoleMax);depth=std::min(kLaserDepth+kLaserDepthPerDamage*damage,kLaserDepthMax);
                ragged=kLaserRagged;ring=kLaserRing+kLaserRingRadii*radius;strength=kLaserBurn;singe=kLaserSinge;
            }else if(blast) {
                radius=std::min(kBlastHole+kBlastHolePerDamage*damage,kBlastHoleMax);side=radius*spatter.range(0.8f,1.0f);depth=kBlastDepth+kBlastDepthRadii*radius;
                ragged=kBlastRagged;ring=kBlastRing+kBlastRingRadii*radius;strength=kBlastBurn;
            }else {
                radius=side=std::min(kPlasmaHole+kPlasmaHolePerDamage*damage,kPlasmaHoleMax);depth=std::min(kPlasmaDepth+kPlasmaDepthPerDamage*damage,kPlasmaDepthMax);
                ragged=kPlasmaRagged;ring=kPlasmaRing+kPlasmaRingRadii*radius;strength=kPlasmaBurn;singe=kPlasmaSinge;
            }
            surface_paint::hole(actor,hit.point,into,Vec{},radius,side,depth,ragged,laser?surface_paint::HoleProfile::LaserBurn:surface_paint::HoleProfile::PlasmaBurn);
            surface_paint::burn(actor,hit.point,std::min(ring,kSurroundLargest),strength);
            if(singe>0.0f)surface_paint::singeHair(actor,hit.line,hit.lineDirection,hit.lineToSkin,singe,1.0f);
            ++(laser?burnsLaser:burnsPlasma);
        }
        // Power armour: what struck it marks the plate and nothing bleeds. A
        // shot leaves its pit, a stab its slit and a cut its scratch, the
        // openings a wound would take, which surface paint draws on a power
        // armour shape as damage to the metal; an energy hit leaves the soot
        // and pit it leaves on any hard surface. No exit, crater, split or
        // bruise: a round does not leave through the suit, and a blunt blow
        // does not mark it.
        std::uint64_t plateMarks{};
        void plateDamage(const Hit& hit) {
            auto* actor=hit.skin&&hit.phase!=native_melee::Phase::Skewer?woundable(hit.target):nullptr;
            if(!actor)return;
            Vec into=mul(hit.outward,-1.0f),travel{};
            if(unit(hit.velocity,travel)&&dot(travel,into)>0.25f)into=travel;
            switch(hit.plan.spray) {
            case Spray::Burn:if(hit.cause==Cause::Syringe)return;energyWound(*actor,hit);break;
            case Spray::Shot: {
                const Bore bore=boreOf(hit);
                const float entry=(bore.known?bore.diameter*kRadiusPerInch:kBulletHole+kBulletHolePerSize*std::clamp(hit.damage/25.0f,0.6f,2.0f))*kHoleShown;
                surface_paint::hole(*actor,hit.point,into,Vec{},entry,entry,kBulletDepth,kEntryRagged,surface_paint::HoleProfile::BulletEntry);
                break;
            }
            case Spray::Stab: {
                // Teeth leave no blade's slit (paints).
                if(hit.cause==Cause::Bite||hit.cause==Cause::SmallBite)return;
                const Slit slit=slitOf(hit);
                surface_paint::hole(*actor,hit.point,into,hit.edge,slit.halfLength,slit.halfWidth,slit.depth,kEntryRagged,surface_paint::HoleProfile::Slit);
                break;
            }
            case Spray::Cut:if(carvedLater(hit))return;carveAt(*actor,hit);break;
            default:return;
            }
            ++plateMarks;
        }
        void startSites(const Hit& hit,double now) {
            if(hit.plated){plateDamage(hit);return;}
            if(hit.plan.spray==Spray::Burn) {
                if(hit.skin&&hit.cause!=Cause::Syringe)if(auto* actor=woundable(hit.target))energyWound(*actor,hit);
                return;
            }
            if((hit.plan.spray==Spray::Blunt||hit.plan.spray==Spray::Punch)&&hit.skin)if(auto* actor=woundable(hit.target))blunt(*actor,hit,now);
            const bool opens=hit.plan.spray==Spray::Shot||hit.plan.spray==Spray::Stab||hit.plan.spray==Spray::Cut;
            if(hit.phase==native_melee::Phase::Skewer) {
                // The far side of a blade driven through opens and bleeds as its entry did.
                if(hit.exits&&surface_paint::installed()){const Hit exit=exitSlit(hit);startSite(exit,exit.point,exit.outward,now,Opening::Stab);}
                return;
            }
            if(!opens||!hit.skin)return;
            const Opening opening=hit.plan.spray==Spray::Shot?Opening::Entry:(hit.plan.spray==Spray::Stab?Opening::Stab:Opening::None);
            startSite(hit,hit.point,hit.outward,now,opening);
            if(hit.plan.spray==Spray::Cut&&!carvedLater(hit))if(auto* actor=woundable(hit.target))carveAt(*actor,hit);
            if(hit.exits)startSite(hit,hit.exit,hit.exitOutward,now,hit.plan.spray==Spray::Shot?Opening::Exit:Opening::None);
            if(hit.plan.spray==Spray::Shot)crater(hit,now);
        }
        void emitDrop(const Vec& origin,const Vec& velocity,double now,std::uint32_t victim) {
            if(dropCount==drops.size()){++lost;return;}
            drops[dropCount++]={origin,velocity,0.0f,now,spatter.range(1.0f,2.5f),victim};
            ++spawned;
        }
        void bleedSites(double now) {
            const float dt=static_cast<float>(std::clamp(now-lastSiteStep,0.0,kLongestSiteStep));
            lastSiteStep=now;
            // Each victim's bones once this frame.
            struct Body {std::uint32_t victim{};RE::Actor* actor{};wound_bones::Bones bones{};bool valid{};};
            std::array<Body,8> bodies{};std::size_t bodyCount{};
            const auto bodyOf=[&](std::uint32_t victim)->const Body* {
                for(std::size_t i=0;i<bodyCount;++i)if(bodies[i].victim==victim)return &bodies[i];
                if(bodyCount==bodies.size())return nullptr;
                Body& b=bodies[bodyCount++];b.victim=victim;b.actor=woundable(victim);
                b.valid=b.actor&&wound_bones::of(*b.actor,b.bones);
                return &b;
            };
            for(std::size_t i=0;i<siteCount;) {
                Site& s=sites[i];
                const float age=static_cast<float>(now-s.start);
                const Body* body=bodyOf(s.victim);
                const bool jetting=s.jet&&age<kJetEndSeconds;
                RE::NiAVObject* bone=body&&body->valid?body->bones[s.bone]:nullptr;
                if(!bone||(!jetting&&age>=kGushSeconds&&now-s.lastPiece>kStreamSeconds)){s=sites[--siteCount];continue;}
                const Vec point=wound_bones::toWorld(bone->world,s.local);
                Vec normal{};
                if(!unit(wound_bones::directionToWorld(bone->world,s.normal),normal)){s=sites[--siteCount];continue;}
                const Vec origin=add(point,mul(normal,kSiteLift));
                if(age<kGushSeconds) {
                    s.gushCarry+=kGushDropsPerSecond*s.size*std::exp(-age/kGushDecaySeconds)*dt;
                    const float speed=((1.0f-age/kGushSeconds)*1.4f+0.4f)*0.5f*kGamePerMeter;
                    for(;s.gushCarry>=1.0f;s.gushCarry-=1.0f)emitDrop(origin,mul(cone(normal,kGushCone),speed),now,s.victim);
                }
                if(jetting) {
                    const float fade=age<kJetFullSeconds?1.0f:(kJetEndSeconds-age)/(kJetEndSeconds-kJetFullSeconds);
                    const float before=s.phase;
                    s.phase=std::fmod(s.phase+kHeartbeatHz*dt,1.0f);
                    const float beat=std::pow(std::max(0.0f,std::sin(6.2831853f*s.phase)),3.0f);
                    // Each beat the nozzle takes a new direction in the jet's cone, and the stream's landing is cast again.
                    if(!s.aimed||s.phase<before) {
                        Vec aim=cone(normal,kJetCone);aim.z+=spatter.range(-0.1f,0.25f);
                        if(unit(aim,aim)){s.aim=wound_bones::directionToLocal(bone->world,aim);s.aimed=true;s.predict=true;s.planeCount=0;}
                        s.breakup=spatter.range(kBreakupMin,kBreakupMax);
                    }
                    Vec aim{};
                    if(s.aimed&&beat>kStreamFlowing&&unit(wound_bones::directionToWorld(bone->world,s.aim),aim)) {
                        s.streamCarry+=kStreamPiecesPerSecond*dt;
                        const float pushed=std::sqrt(fade)*(beat*1.9f/1.85f+1.3f)*0.5f*kGamePerMeter;
                        for(;s.streamCarry>=1.0f;s.streamCarry-=1.0f) {
                            pieces[nextPiece]={origin,mul(cone(aim,kStreamJitter),pushed),now,1.2f+1.2f*beat*fade,s.breakup,s.victim,s.stream,s.seq++,true};
                            nextPiece=(nextPiece+1)%kMaxStreamPieces;++streamPieces;s.lastPiece=now;
                        }
                    }else s.streamCarry=0.0f;
                }
                ++i;
            }
        }
        // Where a jet's stream lands this beat: its arc at the beat's slowest,
        // middle and peak speed (TTWVR's jet speed) along the nozzle, chord by
        // chord against his own body and the scene around the wound, so a
        // weakening stream ends on him as its drops do. A jet whose scene this
        // frame's queries could not gather asks again next frame.
        void predictStreams(Services& services,const rock::api::core::Snapshot& frame,double now) {
            for(std::size_t i=0;i<siteCount;++i) {
                Site& s=sites[i];
                if(!s.predict||!s.jet)continue;
                auto* actor=woundable(s.victim);
                wound_bones::Bones bones{};
                if(!actor||!wound_bones::of(*actor,bones)||!bones[s.bone]){s.predict=false;continue;}
                const auto& world=bones[s.bone]->world;
                Vec normal{},aim{};
                if(!unit(wound_bones::directionToWorld(world,s.normal),normal)||!unit(wound_bones::directionToWorld(world,s.aim),aim)){s.predict=false;continue;}
                const Vec origin=add(wound_bones::toWorld(world,s.local),mul(normal,kSiteLift));
                const std::uint32_t id=sceneFor(services,frame,origin,origin,now);
                if(id==kSceneUnassigned)continue;
                s.predict=false;s.planeCount=0;
                const Scene* scene=id!=kNoScene?sceneOf(id,now):nullptr;
                const BodyProxy* body=proxyOf(s.victim);
                if(!scene&&!body)continue;
                const float age=static_cast<float>(now-s.start);
                const float fade=age<kJetFullSeconds?1.0f:std::max(0.0f,(kJetEndSeconds-age)/(kJetEndSeconds-kJetFullSeconds));
                for(const float beat:{0.0f,0.5f,1.0f}) {
                    const Drop arc{origin,mul(aim,std::sqrt(fade)*(beat*1.9f/1.85f+1.3f)*0.5f*kGamePerMeter)};
                    for(float t=0.0f;t<kStreamSeconds;t+=kStreamChord) {
                        const Vec a=at(arc,t),b=at(arc,t+kStreamChord);
                        Vec direction{};Vec n{};std::uint32_t triangle{};
                        if(!unit(sub(b,a),direction))break;
                        if(scene&&length(sub(b,scene->centre))>=scene->radius)break;
                        const float span=length(sub(b,a));
                        float hit=span;
                        bool ends=scene&&crossScene(*scene,a,direction,span,hit,n,triangle);
                        float onBody{};Vec bodyNormal{};
                        if(body&&crossBody(*body,a,direction,hit,onBody,bodyNormal)){hit=onBody;n=bodyNormal;ends=true;}
                        if(ends){s.planes[s.planeCount++]={add(a,mul(direction,hit)),n};break;}
                    }
                }
                ++streamPredictions;
            }
        }
        // The stream's pieces in flight: each ends on the first of its beat's
        // landing surfaces it passes (its start in front of the surface, it
        // behind), or when it has flown kStreamSeconds.
        const Site* siteOfStream(std::uint32_t stream) {
            for(std::size_t i=0;i<siteCount;++i)if(sites[i].stream==stream)return &sites[i];
            return nullptr;
        }
        Vec pieceAt(const StreamPiece& p,float t){return {p.origin.x+p.velocity.x*t,p.origin.y+p.velocity.y*t,p.origin.z+p.velocity.z*t-0.5f*kGravity*t*t};}
        void stepStreams(double now) {
            for(auto& p:pieces) {
                if(!p.alive)continue;
                const float t=static_cast<float>(now-p.spawn);
                if(t>kStreamSeconds){p.alive=false;continue;}
                const Vec here=pieceAt(p,t);
                if(t>=p.breakup&&p.seq%kStreamDropEvery==0&&dropCount<drops.size()) {
                    drops[dropCount++]={here,Vec{p.velocity.x,p.velocity.y,p.velocity.z-kGravity*t},0.0f,now,p.size,p.victim};
                    ++spawned;p.alive=false;continue;
                }
                const Site* s=siteOfStream(p.stream);
                if(!s)continue;
                for(std::uint32_t k=0;k<s->planeCount;++k) {
                    const Plane& plane=s->planes[k];
                    if(dot(sub(p.origin,plane.point),plane.normal)>0.0f&&dot(sub(here,plane.point),plane.normal)<0.0f){p.alive=false;break;}
                }
            }
        }
        // The pieces to draw: each joined to the piece of its stream emitted
        // just before it while both are young enough not to have broken up.
        std::size_t streamDrops(double now,blood_pools::AirborneDrop* out,std::size_t room) {
            std::size_t count=0;
            for(std::size_t k=0;k<kMaxStreamPieces&&count<room;++k) {
                const std::size_t i=(nextPiece+k)%kMaxStreamPieces; // oldest first
                const StreamPiece& p=pieces[i];
                if(!p.alive)continue;
                const float t=static_cast<float>(now-p.spawn);
                const Vec here=pieceAt(p,t);
                blood_pools::AirborneDrop d{here,Vec{p.velocity.x,p.velocity.y,p.velocity.z-kGravity*t},p.size,p.victim};
                if(t<p.breakup)
                    for(std::size_t back=1;back<=16;++back) {
                        const StreamPiece& q=pieces[(i+kMaxStreamPieces-back)%kMaxStreamPieces];
                        if(!q.alive||q.stream!=p.stream)continue;
                        if(q.seq+1==p.seq) {
                            const float tq=static_cast<float>(now-q.spawn);
                            const Vec there=pieceAt(q,tq);
                            if(tq<q.breakup&&length(sub(here,there))<kStreamLinkMax){d.tail=there;d.linked=true;}
                        }
                        break;
                    }
                out[count++]=d;
            }
            return count;
        }
        // The blood a wound lets out into the pool he leaves once he lies
        // still: by its damage, less for blows that seldom open the skin.
        void bleed(const Hit& hit) {
            constexpr float kShare[]{0.0f,0.8f,0.9f,0.3f,0.1f,1.0f}; // by Spray: burn, cut, stab, blunt, punch, shot
            const float share=kShare[static_cast<std::size_t>(hit.plan.spray)];
            auto* actor=share>0.0f?woundable(hit.target):nullptr;
            if(!actor)return;
            const float volume=share*std::clamp(20.0f+hit.damage*3.5f,30.0f,220.0f);
            blood_pools::wounded(*actor,hit.point,volume);
            if(hit.exits)blood_pools::wounded(*actor,hit.exit,volume*0.6f);
        }
        // A stab blood::entered queued: no hit thread placed its wound, so it
        // is placed here (its slit is paint's, or a decal without paint).
        // False when it lays nothing: a machine, or a stab back into an open slit.
        constexpr float kEnteredDamage=30.0f; // sizes its bleeding as a blade's entry strike does
        bool layUnstruck(const Hit& hit) {
            auto* actor=woundable(hit.target);
            if(!actor||!actor->GetParentCell()||bloodlessBody(*actor)||!artBound.load(std::memory_order_acquire)||reopens(hit))return false;
            placeNow(*actor,hit,surface_paint::installed(),cutting);
            return true;
        }
        void placeSwings(bool on) {
            std::array<std::pair<Hit,SwingPath>,8> laid{};std::size_t laidCount{};
            std::array<Hit,8> due{};std::size_t dueCount{};
            {
                std::scoped_lock lock(swingLock);
                const auto now=GetTickCount64();
                for(std::size_t i=0;i<pathCount;++i)
                    for(auto& w:waiting)if(w.used&&w.hit.swing==paths[i].swing){laid[laidCount++]={w.hit,paths[i]};w={};break;}
                pathCount=0;
                for(auto& w:waiting)if(w.used&&(now>=w.due||!on)){due[dueCount++]=w.hit;w={};}
            }
            if(!on||!artBound.load(std::memory_order_acquire))return;
            for(std::size_t i=0;i<laidCount;++i)if(auto* actor=woundable(laid[i].first.target))placeAlong(*actor,laid[i].first,laid[i].second);
            // A swing whose path never came is carved where it struck (carveAt, on the skin only).
            for(std::size_t i=0;i<dueCount;++i)if(auto* actor=woundable(due[i].target)) {
                const bool carved=due[i].plan.spray==Spray::Cut&&due[i].skin&&surface_paint::installed();
                if(!due[i].plated)placeNow(*actor,due[i],carved,cutting);
                if(due[i].plan.spray==Spray::Cut)carveAt(*actor,due[i]);
            }
        }
        // The update's sections, for the report: where a hit frame's time goes.
        enum class Part {Hits,Paint,Swings,Arcs,Streams,Drawn,Sites,Runs,Spawn,Pools,Start,Count};
        std::array<double,static_cast<std::size_t>(Part::Count)> partTotal{},partPeak{};
        struct PartTimer {
            Part part;LARGE_INTEGER start{};
            explicit PartTimer(Part p):part(p){QueryPerformanceCounter(&start);}
            ~PartTimer();
        };
        double ticksToMicroseconds(std::uint64_t ticks);
        PartTimer::~PartTimer() {
            LARGE_INTEGER end{};QueryPerformanceCounter(&end);
            const double us=ticksToMicroseconds(static_cast<std::uint64_t>(end.QuadPart-start.QuadPart));
            auto& total=partTotal[static_cast<std::size_t>(part)];auto& peak=partPeak[static_cast<std::size_t>(part)];
            total+=us;peak=std::max(peak,us);
        }
        double ticksToMicroseconds(std::uint64_t ticks) {
            static const double frequency=[]{LARGE_INTEGER f{};QueryPerformanceFrequency(&f);return static_cast<double>(f.QuadPart);}();
            return static_cast<double>(ticks)*1.0e6/frequency;
        }
        void report(double now,double updateMicroseconds,double poolMicroseconds) {
            static double updateTotal{},updatePeak{},poolTotal{},poolPeak{};static std::uint64_t updates{};
            updateTotal+=updateMicroseconds;updatePeak=std::max(updatePeak,updateMicroseconds);poolTotal+=poolMicroseconds;poolPeak=std::max(poolPeak,poolMicroseconds);++updates;
            if(now-lastReport<5.0)return;
            lastReport=now;
            const auto h=hits.exchange(0),w=wounds.exchange(0),pw=paintedWounds.exchange(0),rw=refusedWounds.exchange(0),o=overflow.exchange(0),f=failures.exchange(0),b=bloodless.exchange(0);
            const auto vanilla=vanillaTicks.exchange(0),ours=woundTicks.exchange(0),vPeak=vanillaPeak.exchange(0),wPeak=woundPeak.exchange(0);
            const double frames=updates?static_cast<double>(updates):1.0;
            // A lost hit is told to everyone; the counts and times are the developer profiler's (DebugProfile).
            if(o||f)spdlog::warn("Blood: {} hits were dropped by a full queue and {} failed in the last 5 s",o,f);
            const auto skin=decals::takeSkinTimes();
            const bool quiet=!profile::enabled.load(std::memory_order_relaxed)||
                (!h&&!spawned&&!squirtsSeen&&!placed&&!rw&&!f&&!sitesStarted&&!groovesCut&&!bruisesLaid&&!noseBleeds&&!splitLips&&!burnsLaser&&!burnsPlasma&&!burnsFlame&&poolPeak<1.0);
            if(!quiet) {
                const auto k=[](std::size_t i){return kinds[i].exchange(0);};
                spdlog::info("BLOOD hits={} bloodless={} plated={} plateMarks={} roundsOut={} roundsIn={} wounds={} ({}={} {}={} {}={} {}={} {}={} {}={}) painted={} refusedWounds={} grooves={} grooveLinks={} bruises={} splits={} knucklePrints={} blackEyes={} nosebleeds={} splitLips={} craters={} burnsPainted: laser={} plasma={} flame={} (flameMarks={} flameFed={}) streamPieces={} streamCasts={} splashes={} squirts={} squirtStains={} squirtsFlownOn={} squirtsBelow={} squirtsLate={} bleedingSites={} arterial={} stumps={} sitesLost={} bleedingNow={} "
                    "drops={} scenes={} sceneRefusals={} sceneTruncated={} sceneLandings={} sceneless={} landed={} stains={} refusedStains={} bodyLandings={} bodyStains={} bodyRuns={} bodyGone={} lost={} queueOverflow={} failures={} "
"vanillaHandler={:.1f}us(max {:.1f}) woundPlacement={:.1f}us(max {:.1f}) update={:.1f}us/frame(max {:.1f}) pools={:.1f}us/frame(max {:.1f}) "
                    "parts: hits={:.1f}(max {:.1f}) paint={:.1f}(max {:.1f}) swings={:.1f}(max {:.1f}) arcs={:.1f}(max {:.1f}) streams={:.1f}(max {:.1f}) drawn={:.1f}(max {:.1f}) sites={:.1f}(max {:.1f}) runs={:.1f}(max {:.1f}) spawn={:.1f}(max {:.1f}) pools={:.1f}(max {:.1f}) start={:.1f}(max {:.1f})us/frame",
                    h,b,platedHits.exchange(0),std::exchange(plateMarks,0),roundsOut.exchange(0),roundsIn.exchange(0),w,kSprays[0],k(0),kSprays[1],k(1),kSprays[2],k(2),kSprays[3],k(3),kSprays[4],k(4),kSprays[5],k(5),pw,rw,groovesCut,grooveLinks,bruisesLaid,splitsLaid,knucklePrints,blackEyes,noseBleeds,splitLips,craters,burnsLaser,burnsPlasma,burnsFlame,flameMarks,flameFed,streamPieces,streamPredictions,splashes,squirtsSeen,squirtsStained,squirtsFlownOn,squirtsBelow,unseenLate,sitesStarted,jetsStarted,stumpsStarted,sitesLost,siteCount,
                    spawned,sceneQueries,sceneRefusals,sceneTruncated,sceneLandings,sceneless,landed,placed,refusedStains,bodyLandings,bodyStains,bodyRuns,bodyGone,lost,o,f,
                    ticksToMicroseconds(vanilla),ticksToMicroseconds(vPeak),ticksToMicroseconds(ours),ticksToMicroseconds(wPeak),updateTotal/frames,updatePeak,poolTotal/frames,poolPeak,
                    partTotal[0]/frames,partPeak[0],partTotal[1]/frames,partPeak[1],partTotal[2]/frames,partPeak[2],partTotal[3]/frames,partPeak[3],partTotal[4]/frames,partPeak[4],partTotal[5]/frames,partPeak[5],partTotal[6]/frames,partPeak[6],partTotal[7]/frames,partPeak[7],partTotal[8]/frames,partPeak[8],partTotal[9]/frames,partPeak[9],partTotal[10]/frames,partPeak[10]);
                spdlog::info("BLOOD skinning: meshes={} vertices={} readBack={:.1f}us skin={:.1f}us decode={:.1f}us (5 s, every thread)",
                    skin.meshes,skin.vertices,ticksToMicroseconds(skin.readBack),ticksToMicroseconds(skin.skin),ticksToMicroseconds(skin.decode));
            }
            spawned=sceneless=landed=placed=refusedStains=lost=0;bodyLandings=bodyStains=bodyRuns=bodyGone=0;groovesCut=grooveLinks=bruisesLaid=splitsLaid=knucklePrints=blackEyes=noseBleeds=splitLips=craters=burnsLaser=burnsPlasma=burnsFlame=flameMarks=flameFed=streamPieces=streamPredictions=splashes=0;squirtsSeen=squirtsStained=squirtsFlownOn=squirtsBelow=unseenLate=0;sitesStarted=jetsStarted=stumpsStarted=sitesLost=0;sceneQueries=sceneRefusals=sceneTruncated=sceneLandings=0;updateTotal=updatePeak=poolTotal=poolPeak=0;updates=0;partTotal={};partPeak={};
        }
    }
    bool install() {
        if(installed)return true;
        if(!actor_hits::installed()){spdlog::error("Blood effects disabled: the actor hit hook is unavailable");return false;}
        installed=true;spdlog::info("Blood ready on the actor hit hook");
        if(blood_pools::install())spdlog::info("Blood pools ready to pour");
        return true;
    }
    void onHit(RE::Actor* target,RE::HitData* data,std::int64_t vanillaHandlerTicks) noexcept {
        received(target,data,vanillaHandlerTicks);
    }
    void clearSession() noexcept {
        {std::scoped_lock lock(queueLock);queued=0;}
        {std::scoped_lock lock(swingLock);waiting={};pathCount=0;}
        dropCount=0;stainCount=0;siteCount=0;
        for(auto& p:pieces)p.alive=false;
        for(auto& s:scenes)s.id=0;
        clearSquirts();
        surface_paint::clearSession();
        weapon_blood::clearSession();
        body_cuts::clearSession();
        body_runs::clear();
        world_paint::clearSession();
        for(auto& r:wallRuns)r.alive=false;
        {std::scoped_lock lock(stumpLock);severedCount=0;}
        blood_pools::clearSession();
    }
    void swingPath(const SwingPath& path) noexcept {
        std::scoped_lock lock(swingLock);
        if(pathCount<paths.size())paths[pathCount++]=path;
    }
    void entered(const Entered& stab) noexcept {
        if(!enabled.load(std::memory_order_acquire))return;
        Vec into{};
        if(!unit(stab.into,into))return;
        Hit hit{};
        hit.target=stab.target;hit.weapon=stab.weapon;hit.point=stab.point;hit.outward=mul(into,-1.0f);hit.edge=stab.edge;
        hit.velocity=mul(into,kGamePerMeter); // a pierce's travel is along the blade
        hit.stroke=blade::Stroke::Pierce;hit.phase=native_melee::Phase::Entry;
        hit.bladeWidth=stab.bladeWidth;hit.bladeThickness=stab.bladeThickness;hit.damage=kEnteredDamage;
        hit.skin=true;hit.unstruck=true;
        switch(stab.family) {
        case blade::Family::Machete:hit.cause=Cause::Machete;break;
        case blade::Family::ChineseSword:case blade::Family::RevolutionarySword:hit.cause=Cause::Sword;break;
        case blade::Family::Shishkebab:hit.cause=Cause::Shishkebab;break;
        default:hit.cause=Cause::Knife;break;
        }
        hit.plan=stabbed(hit,hit.cause==Cause::Sword||hit.cause==Cause::Shishkebab?Family::NpcStabDouble:Family::NpcStabSingle);
        std::scoped_lock lock(queueLock);
        if(queued<queue.size())queue[queued++]=hit;else overflow.fetch_add(1,std::memory_order_relaxed);
    }
    void severed(std::uint32_t target,std::uint32_t limb) noexcept {
        if(!enabled.load(std::memory_order_acquire))return;
        std::scoped_lock lock(stumpLock);
        if(severedCount<severedLimbs.size())severedLimbs[severedCount++]={target,limb};
    }
    bool bladed(const RE::TESObjectWEAP* weapon,const RE::TBO_InstanceData* instance) noexcept {
        if(!weapon)return false;
        if(has(weapon,instance,{Keyword::Knife,Keyword::Switchblade,Keyword::ChineseSword,Keyword::RevolutionarySword,Keyword::Machete,
            Keyword::Shishkebab,Keyword::ShishkebabType,Keyword::Ripper,Keyword::RipperType,Keyword::HandySaw}))return true;
        if(blade::family(weapon->GetFormID())!=blade::Family::None)return true;
        using Type=RE::WEAPON_TYPE;
        const auto type=weapon->weaponData.type.get();
        return type==Type::kOneHandDagger||type==Type::kOneHandAxe||type==Type::kTwoHandAxe;
    }
    void enable(bool value) noexcept {
        enabled.store(value&&installed,std::memory_order_release);
        decals::keepAll(value&&installed);
    }
    void enableCraterCuts(bool value) noexcept {craterCuts=value;}
    void bindArt() noexcept {
        try {
            auto* data=RE::TESDataHandler::GetSingleton();
            bool complete=data&&data->LookupModByName(kPlugin);
            std::size_t bound=0;
            const auto lookup=[&](std::uint32_t id) {
                auto* set=complete?data->LookupForm<RE::BGSTextureSet>(id,kPlugin):nullptr;
                if(!set&&complete){spdlog::error("{}: texture set {:06X} missing",kPlugin,id);complete=false;}
                bound+=set?1:0;return set;
            };
            for(std::size_t f=0;f<art::kFamilies.size();++f)
                for(std::uint32_t v=0;v<art::kFamilies[f].variants;++v)singles[f][v]=lookup(art::kFamilies[f].first+v);
            // Fallout4.esm keywords; a missing one only leaves its weapons to the
            // next rule (animation type), so binding goes on without it.
            for(std::size_t k=0;k<kKeywords.size();++k) {
                auto* form=RE::TESForm::GetFormByID(kKeywords[k]);
                keywords[k]=form?form->As<RE::BGSKeyword>():nullptr;
                if(!keywords[k])spdlog::warn("Blood: Fallout4.esm keyword {:06X} missing; its weapons fall back to their animation type",kKeywords[k]);
            }
            // Rounds of plugins not loaded are skipped; a bullet whose round is
            // unknown keeps the damage-sized wound.
            if(!roundsBound.load(std::memory_order_acquire)&&data) {
                for(const auto& row:calibres::kRows) {
                    const RE::TESForm* form=data->LookupModByName(row.plugin)?data->LookupForm(row.local,row.plugin):nullptr;
                    if(form)rounds.push_back({form,row.diameterInches,row.energyFtLb});
                }
                std::sort(rounds.begin(),rounds.end(),[](const Round& a,const Round& b){return a.form<b.form;});
                rounds.erase(std::unique(rounds.begin(),rounds.end(),[](const Round& a,const Round& b){return a.form==b.form;}),rounds.end());
                roundsBound.store(true,std::memory_order_release);
                spdlog::info("Blood: {} of {} rounds sized by their calibre",rounds.size(),calibres::kRows.size());
            }
            vanilla_blood::bind();
            artBound.store(complete,std::memory_order_release);
            if(complete)spdlog::info("Blood art bound: {} texture sets from {}",bound,kPlugin);
            else spdlog::error("{} is not active or incomplete; wounds and stains disabled",kPlugin);
        }catch(...){artBound.store(false,std::memory_order_release);}
    }
    void update(Services& services,const rock::api::core::Snapshot& frame) noexcept {
        try {
            LARGE_INTEGER start{},end{};QueryPerformanceCounter(&start);
            const double now=seconds();
            ++frameNumber;
            // Every mesh is skinned once for this frame, not once for each wound,
            // hole, soak, run, bleeding site and drop near a body that reads it:
            // the pose cannot change inside one update.
            const decals::SkinSession posedOnce;
            std::array<Hit,32> batch{};std::size_t count{};
            {std::scoped_lock lock(queueLock);count=queued;std::copy_n(queue.begin(),count,batch.begin());queued=0;}
            std::uint32_t budget=services.collision?collision::kMaxRaycastsPerOwnerPerFrame:0u;
            if(enabled.load(std::memory_order_acquire)) {
                const PartTimer timing{Part::Hits};
                for(std::size_t i=0;i<count;++i) {
                    // No hit thread saw an unstruck stab: whether it went into power armour is read here.
                    if(batch[i].unstruck)if(auto* actor=woundable(batch[i].target))batch[i].plated=surface_paint::plating(*actor,batch[i].point,kPlateReach);
                    if(!batch[i].plated) {
                        if(batch[i].unstruck&&!layUnstruck(batch[i]))continue;
                        {const PartTimer t{Part::Spawn};spawn(batch[i],now);}
                        {const PartTimer t{Part::Pools};bleed(batch[i]);}
                    }
                    {const PartTimer t{Part::Start};startSites(batch[i],now);}
                }
                std::array<std::pair<std::uint32_t,std::uint32_t>,8> cut{};std::size_t cuts{};
                {std::scoped_lock lock(stumpLock);cuts=severedCount;std::copy_n(severedLimbs.begin(),cuts,cut.begin());severedCount=0;}
                for(std::size_t i=0;i<cuts;++i)startStump(cut[i].first,cut[i].second,now);
                {const PartTimer sitesTiming{Part::Sites};bleedSites(now);}
                // Runs that fall off the skin where it faces down drip into the
                // world, from just below it, so the drop does not land at once
                // where it left.
                std::array<body_runs::Fall,8> falls{};
                const float runStep=static_cast<float>(std::clamp(now-lastRunStep,0.0,kLongestSiteStep));
                lastRunStep=now;
                std::size_t fell{};
                {const PartTimer runsTiming{Part::Runs};fell=body_runs::update(runStep,falls.data(),falls.size());}
                for(std::size_t i=0;i<fell;++i)emitDrop(add(falls[i].point,Vec{0.0f,0.0f,-kSiteLift}),Vec{0.0f,0.0f,-kRunDripSpeed},now,falls[i].victim);
            }
            else {dropCount=0;stainCount=0;siteCount=0;for(auto& p:pieces)p.alive=false;clearSquirts();surface_paint::clearSession();body_cuts::clearSession();body_runs::clear();world_paint::clearSession();for(auto& r:wallRuns)r.alive=false;}
            {
                const PartTimer timing{Part::Paint};
                body_cuts::update();
                weapon_blood::update(services);
                surface_paint::restore();
                surface_paint::publish();
                world_paint::publish();
            }
            {const PartTimer timing{Part::Swings};placeSwings(enabled.load(std::memory_order_acquire));decals::followHeads();}
            {const PartTimer timing{Part::Arcs};castArcs(services,frame);if(enabled.load(std::memory_order_acquire))followSquirts(services,frame,seconds());}
            {const PartTimer timing{Part::Streams};predictStreams(services,frame,now);stepStreams(now);}
            // Every drop in the air, drawn where it is now, and the streams.
            // castArcs runs ahead of the flight (a chord a frame), so a drop
            // is drawn at its real age, never past its tested arc, and one
            // whose landing is already found is drawn from its stain, backward
            // along its arc from where and how it lands, until it lands. A
            // splash droplet waits for its drop to land.
            {
                const PartTimer timing{Part::Drawn};
                static std::array<blood_pools::AirborneDrop,drops.size()+stains.size()+kMaxStreamPieces> airborne{};std::size_t flying{};
                for(std::size_t i=0;i<dropCount&&flying<airborne.size();++i) {
                    const Drop& d=drops[i];
                    const float age=static_cast<float>(now-d.spawn);
                    if(age<0.0f||!d.shown)continue;
                    const float t=std::min(age,d.t);
                    airborne[flying++]={at(d,t),velocityAt(d,t),d.size,d.victim};
                }
                for(std::size_t i=0;i<stainCount&&flying<airborne.size();++i) {
                    const Stain& s=stains[i];
                    const float before=static_cast<float>(s.due-now);
                    if(!(before>0.0f)||before>kMaximumFlightSeconds||!s.shown)continue;
                    const Vec position{s.point.x-s.velocity.x*before,s.point.y-s.velocity.y*before,s.point.z-s.velocity.z*before-0.5f*kGravity*before*before};
                    const Vec velocity{s.velocity.x,s.velocity.y,s.velocity.z+kGravity*before};
                    airborne[flying++]={position,velocity,s.size,s.victim};
                }
                flying+=streamDrops(now,airborne.data()+flying,airborne.size()-flying);
                blood_pools::drawDrops(std::span<const blood_pools::AirborneDrop>(airborne.data(),flying));
            }
            {const profile::Scope staining{profile::Section::BloodStains};placeStains(now);stepWallRuns(now);}
            LARGE_INTEGER pools{};QueryPerformanceCounter(&pools);
            blood_pools::update(services,frame,budget,enabled.load(std::memory_order_acquire));
            QueryPerformanceCounter(&end);
            report(now,ticksToMicroseconds(end.QuadPart-start.QuadPart),ticksToMicroseconds(end.QuadPart-pools.QuadPart));
        }catch(...){failures.fetch_add(1,std::memory_order_relaxed);}
    }
}
