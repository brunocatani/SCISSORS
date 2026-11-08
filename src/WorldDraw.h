#pragma once
#include <RPS_UI_Framework/WorldDraw.h>
#include <cstdint>
#include <vector>

namespace scissors {
    // SCISSORS' RPS UI World Draw consumer, game thread only. Modules append to
    // the frame batch; flush publishes it once per frame. SCISSORS works without
    // RPS UI; it only loses its debug drawing.
    class WorldDraw {
    public:
        using Line = rpsui::api::world_draw::Line;
        using Sphere = rpsui::api::world_draw::Sphere;
        using Text = rpsui::api::world_draw::Text;
        std::vector<Line> lines;
        std::vector<Sphere> spheres;
        std::vector<Text> texts;

        void begin() { lines.clear(); spheres.clear(); texts.clear(); }
        // Publishes the batch for the next two rendered frames; an empty batch clears.
        void flush();

    private:
        bool bind();
        const rpsui::api::world_draw::Api* _api{};
        std::uint64_t _owner{};
        std::uint32_t _retry{};
        bool _published{}, _absentLogged{}, _refusalLogged{};
    };
}
