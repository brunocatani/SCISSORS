#pragma once
#include <RPSUIWorldDrawApi.h>
#include <cstdint>
#include <vector>

namespace redux {
    // Redux's RPS UI World Draw consumer, game thread only. Modules append to
    // the frame batch; flush publishes it once per frame. Redux works without
    // RPS UI; it only loses its debug drawing.
    class WorldDraw {
    public:
        using Line = rpsui::sdk::WorldLineV1;
        using Sphere = rpsui::sdk::WorldSphereV1;
        using Text = rpsui::sdk::WorldTextV1;
        std::vector<Line> lines;
        std::vector<Sphere> spheres;
        std::vector<Text> texts;

        void begin() { lines.clear(); spheres.clear(); texts.clear(); }
        // Publishes the batch for the next two rendered frames; an empty batch clears.
        void flush();

    private:
        bool bind();
        const rpsui::sdk::WorldDrawApiV1* _api{};
        std::uint64_t _owner{};
        std::uint32_t _retry{};
        bool _published{}, _absentLogged{}, _refusalLogged{};
    };
}
