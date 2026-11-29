#pragma once
#include <ROCK/NativeInteraction.h>
#include <RPS/Runtime/Constraint.h>
#include <RPS/Runtime/GeneratedBody.h>
#include <RPS/Runtime/PhysicsApi.h>
#include <RPS/Runtime/RuntimeModule.h>
#include <RE/NetImmerse/NiTransform.h>
#include <cstdint>
#include <cstring>

namespace RE { class NiCollisionObject; class TESObjectREFR; }

// SCISSORS' own Havok access (ROCK 1.0 stopped proxying body work). Bodies and
// constraints are created and retired only on the thread that runs ROCK's
// NativeInteraction update callback, which owns both framework services.
namespace scissors::havok {
    namespace ni = rock::api::native_interaction;
    namespace physics = RPS::Runtime::Physics;
    inline constexpr std::uint32_t kInvalidBody = ni::kInvalidBody;

    // One live body copied in a single safe epoch. The identity is the same
    // witness ROCK compares for weapon contact exclusion.
    struct BodySample {
        ni::BodyIdentity identity{};
        physics::Transform raw{};   // hknp body transform: Havok units, rotation columns
        RE::NiTransform world{};    // the same pose in game units and Ni stored axes
        std::uint32_t filter{}, flags{};
        std::int32_t island{ -1 };  // deactivation island; -1 when the body is in none
        std::uint16_t material{};
        std::uint8_t motionProperties{};
        bool valid{};
        // The body's motion as the step left it (before this step's solve
        // when read from a contact callback): game units per second,
        // radians per second, and its centre of mass in game units.
        RE::NiPoint3 linearVelocity{}, angularVelocity{}, centerOfMass{};
        bool motionValid{};
        // The velocity of the body's material at a world point, game units per second.
        [[nodiscard]] RE::NiPoint3 pointVelocity(const RE::NiPoint3& point) const {
            const RE::NiPoint3 r{ point.x - centerOfMass.x, point.y - centerOfMass.y, point.z - centerOfMass.z };
            const auto& w = angularVelocity;
            return { linearVelocity.x + w.y * r.z - w.z * r.y, linearVelocity.y + w.z * r.x - w.x * r.z,
                linearVelocity.z + w.x * r.y - w.y * r.x };
        }
    };

    // hknp packs a motion's inverse inertia (0-2) and inverse mass (3) as the
    // high halves of floats (MotionState::packedInverseInertia).
    inline float unpackHalf(std::int16_t packed) {
        const auto bits = static_cast<std::uint32_t>(static_cast<std::uint16_t>(packed)) << 16;
        float value{};
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    // NiStoredAxes row i is hknp body column i (ROCK TransformMath
    // hknpBodyColumnsToNiStoredAxes); translation scales between units.
    inline RE::NiTransform toGame(const physics::Transform& raw, float havokToGame) {
        RE::NiTransform result{};
        const physics::Vector4* columns[3]{ &raw.column0, &raw.column1, &raw.column2 };
        for (int row = 0; row < 3; ++row) {
            result.rotate.entry[row][0] = columns[row]->x;
            result.rotate.entry[row][1] = columns[row]->y;
            result.rotate.entry[row][2] = columns[row]->z;
            result.rotate.entry[row][3] = 0;
        }
        result.translate = { raw.translation.x * havokToGame, raw.translation.y * havokToGame, raw.translation.z * havokToGame };
        result.scale = 1;
        return result;
    }
    inline physics::Transform toHavok(const RE::NiTransform& world, float gameToHavok) {
        physics::Transform result{};
        physics::Vector4* columns[3]{ &result.column0, &result.column1, &result.column2 };
        for (int row = 0; row < 3; ++row)
            *columns[row] = { world.rotate.entry[row][0], world.rotate.entry[row][1], world.rotate.entry[row][2], 0 };
        result.translation = { world.translate.x * gameToHavok, world.translate.y * gameToHavok, world.translate.z * gameToHavok, 1 };
        return result;
    }

    // Where a body read or collision resolve stopped; status is the
    // framework's CollisionBodyResolveStatus for the Resolve stage.
    struct ReadFailure {
        enum class Stage : std::uint8_t { None, Unbound, Guard, Snapshot, SceneOwner, Resolve, Mismatch };
        Stage stage{ Stage::None };
        std::uint8_t status{};
    };
    [[nodiscard]] const char* toString(ReadFailure::Stage stage);

    class Runtime {
    public:
        // Load time: detect the executable and verify every native entry used directly.
        bool initialize();
        // ROCK's update callback: binds the step's world, creating the
        // services on first use. A world change drops the old constraint service.
        bool bind(std::uintptr_t world, std::uintptr_t bhkWorld, float gameToHavok, float havokToGame);
        // ROCK's retire callback, after every module retired what it holds.
        void retireWorld();
        // Each preCollide: the previous physics step has completed.
        void completedStep();

        [[nodiscard]] bool ready() const { return _bound; }
        [[nodiscard]] void* world() const { return _world; }
        [[nodiscard]] void* bhkWorld() const { return _bhkWorld; }
        [[nodiscard]] float gameToHavok() const { return _gameToHavok; }
        [[nodiscard]] float havokToGame() const { return _havokToGame; }
        [[nodiscard]] const RPS::Runtime::RuntimeModule& module() const { return _module; }

        bool read(std::uint32_t body, BodySample& out, ReadFailure* failure = nullptr) const;
        // Adds one Havok reference to the source body's shape while the body
        // still matches identity, in one read epoch. Release with releaseShape.
        const void* retainShape(const ni::BodyIdentity& identity) const;
        static void releaseShape(const void* shape);
        // Gives a body in the world another shape through the engine's own
        // hknpWorld::setBodyShape (14153AC70, the entry ROCK's loose weapon
        // collision uses): it rebuilds the body's caches and bounds and moves
        // the engine's shape reference from the old shape to the new one, so
        // the body keeps the new shape alive; mass and motion are untouched.
        // False, with nothing changed, when that entry or the engine's shape
        // reference counting (14386601E) is not what this build knows.
        // `reshaped` runs after the change with the world's write lock still
        // held, for whoever identifies the body by its shape. Update thread.
        using Reshaped=void(*)(std::uint32_t body,std::uintptr_t was,std::uintptr_t now) noexcept;
        bool setBodyShape(std::uint32_t body,const void* shape,Reshaped reshaped) const;
        std::uint32_t resolve(const RE::NiCollisionObject* collision, ReadFailure* failure = nullptr) const;
        RE::TESObjectREFR* reference(const BodySample& body) const;
        // Native bhkNPCollisionObject::DriveToKeyFrame; keyframed bodies only.
        bool driveToKeyFrame(void* collisionObject, const physics::Transform& target, float seconds) const;

        physics::GeneratedBodyService bodies;
        physics::ConstraintService constraints;

    private:
        RPS::Runtime::RuntimeModule _module{};
        void* _world{};
        void* _bhkWorld{};
        float _gameToHavok{}, _havokToGame{};
        bool _initialized{}, _bound{};
    };

    // A shape's collision sound material: the id of the game material
    // (BGSMaterialType) the engine's impact sounds play for whatever touches
    // it. The human ragdoll's limb shapes are "Skin"; a shape SCISSORS builds
    // has none, and a body with none is silent. Zero when it has none or
    // cannot be read. The shape must be alive.
    [[nodiscard]] std::uint32_t soundMaterial(std::uintptr_t shape) noexcept;
    // Gives a shape SCISSORS built that material, before any body uses it.
    void setSoundMaterial(void* shape, std::uint32_t material) noexcept;

    // A keyframed body SCISSORS owns. Retirement goes through the framework's
    // grace window, so no physics reader sees freed native objects.
    class OwnedBody {
    public:
        bool create(Runtime& runtime, const void* shape, std::uint32_t filter, std::uint16_t material,
            const physics::Transform& pose, const char* name);
        void retire(Runtime& runtime);
        bool place(Runtime& runtime, const physics::Transform& pose);
        bool drive(Runtime& runtime, const physics::Transform& pose, float seconds);
        bool filter(Runtime& runtime, std::uint32_t value);
        [[nodiscard]] bool valid() const { return _body.valid(); }
        [[nodiscard]] std::uint32_t id() const { return _body.valid() ? _body.bodyId().value : kInvalidBody; }
        [[nodiscard]] void* collisionObject() const { return _body.collisionObject(); }

    private:
        physics::GeneratedBody _body;
    };
}
