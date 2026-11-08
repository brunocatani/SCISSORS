#pragma once
#include "Havok.h"
#include "WorldDraw.h"
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace scissors {
    // Live NPC collision shapes decoded with the hknp layouts ROCK's collider
    // view uses: spheres, capsules, convex hulls (cached faces), compounds and
    // scaled convex shapes. add() draws wire views for RPS UI; contains()
    // tests a point against the shape. Game thread; shapes are read through
    // fault-tolerant memory copies.
    class ShapeView {
    public:
        using Color = std::array<float,4>;
        void reset() { _hulls.clear(); }
        // Appends the body's shape. Returns false for an unsupported shape.
        bool add(const havok::Runtime& runtime, const havok::BodySample& body, const Color& color, WorldDraw& draw);
        // Whether a world point (game units) is inside the body's shape; false
        // for unsupported geometry.
        bool contains(const havok::Runtime& runtime, const havok::BodySample& body, const RE::NiPoint3& pointGame);
        // Size text in game units for the last shape add() drew.
        [[nodiscard]] const char* dimensions() const { return _dimensions.data(); }

        struct Vec { float x{}, y{}, z{}; };
        // world = origin + column0*x + column1*y + column2*z, Havok units.
        struct Affine { Vec column[3]{ {1,0,0}, {0,1,0}, {0,0,1} }; Vec origin{}; };

    private:
        struct Hull {
            std::uintptr_t shape{};
            std::vector<Vec> support;   // as read, Havok units: the cache key
            std::vector<Vec> inflated;  // support moved out by the convex radius
            std::vector<std::pair<std::uint16_t,std::uint16_t>> edges;
            std::vector<std::pair<Vec,float>> planes; // outward unit normal and offset, shape-local
        };
        bool shape(std::uintptr_t address, const Affine& frame, const Color& color, WorldDraw& draw, int depth);
        const Hull* hull(std::uintptr_t address, const std::vector<Vec>& support, float radius);
        void line(const Affine& frame, const Vec& a, const Vec& b, const Color& color, WorldDraw& draw) const;
        void sphere(const Affine& frame, const Vec& center, float radius, const Color& color, WorldDraw& draw) const;
        Vec world(const Affine& frame, const Vec& local) const;
        bool inside(std::uintptr_t address, const Affine& frame, const Vec& pointHavok, int depth);

        float _havokToGame{};
        std::vector<Hull> _hulls;
        std::array<char,48> _dimensions{};
    };
}
