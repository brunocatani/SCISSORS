#include "BloodHit.h"
#include "Blood.h"
#include "Calibres.h"
#include "VanillaBlood.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <RE/Bethesda/TESRace.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <initializer_list>
#include <vector>
#include <spdlog/spdlog.h>

// Blood's engine half: everything it reads from the game's forms, actors and
// native hits (BloodHit.h's host). Blood.cpp holds the rest.
namespace scissors::blood {
    namespace {
        // Blood art in SCISSORS.esp (data/plugin/SCISSORS): the
        // single-texture families of BloodArtCatalogue.h (No Subtextures,
        // sub-texture 0xFF). Directional art has its motion toward the top of
        // the image.
        constexpr char kPlugin[]="SCISSORS.esp";
        // Written once on the main thread at game data ready, before any hit;
        // read-only afterwards. Hits use the art only once artBound is set.
        std::array<std::array<RE::BGSTextureSet*,16>,art::kFamilies.size()> singles{};
        std::atomic<bool> artBound{};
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
    }

    namespace host {
        RE::NiAVObject* skinOf(RE::Actor& actor) {return actor.Get3D();}
        RE::TESObjectCELL* cellOf(RE::Actor& actor) {return actor.GetParentCell();}
        RE::Actor* actorOf(std::uint32_t form) {
            auto* object=RE::TESForm::GetFormByID(form);
            return object?object->As<RE::Actor>():nullptr;
        }
        RE::Actor* woundable(std::uint32_t form) {
            auto* object=RE::TESForm::GetFormByID(form);auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&!actor->IsDeleted()&&actor->Get3D()?actor:nullptr;
        }
        std::uint32_t formOf(RE::Actor& actor) {return actor.GetFormID();}
        bool dead(RE::Actor& actor) {return actor.IsDead(false);}
        double seconds() {return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();}
        bool player(RE::Actor& actor) {return &actor==RE::PlayerCharacter::GetSingleton();}
        bool bloodless(RE::Actor& target) {
            return raceHas(target.GetVisualsRace(),{Keyword::Robot,Keyword::Synth,Keyword::Turret,Keyword::LibertyPrime});
        }
        bool round(std::uint32_t ammoForm,float& diameter,float& energy) {
            const Round* found=roundOf(ammoForm);
            if(!found)return false;
            diameter=found->diameter;energy=found->energy;return true;
        }
        bool artReady() {return artBound.load(std::memory_order_acquire);}
        RE::BGSTextureSet* art(std::size_t family,std::uint32_t variant) {return singles[family][variant];}
        bool read(RE::Actor& struckActor,RE::HitData& native,float effectDamage,Random& random,Hit& hit,native_melee::Submitted& submitted) {
            auto* target=&struckActor;auto* data=&native;
            const auto copy=[](const auto& value){return Vec{value.x,value.y,value.z};};
            hit.point=copy(data->impactData.location);hit.velocity=copy(data->impactData.velocity);
            Vec normal=copy(data->impactData.normal);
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
            // What another mod said the hit was by its own force (provider::HitNote), else the hit's own number.
            const float dealt=effectDamage>=0.0f?effectDamage:data->healthDamage;
            hit.damage=std::isfinite(dealt)?std::max(0.0f,dealt):0.0f;
            hit.spot=spotOf(static_cast<std::uint32_t>(data->damageLimb.get()));
            hit.handgun=has(data->weapon.object?data->weapon.object->As<RE::TESObjectWEAP>():nullptr,data->weapon.instanceData.get(),{Keyword::Pistol});
            return strike!=nullptr;
        }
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
}
