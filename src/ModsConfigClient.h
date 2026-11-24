#pragma once

// SCISSORS' client of Mods Config FO4 VR's native API. ModsConfigFO4Api.h beside
// it is Mods Config's own client header, copied as is: refresh it from Mods
// Config's src/api/ when its API grows, never edit it.
//
// The client connects under "SCISSORS", the modName of SCISSORS' config spec
// (data/mod/ModsConfigFO4/Config/SCISSORS/spec.json). Each change of a `live`
// setting becomes a preview in Configuration, published at once without
// writing a file; its Discard and the menu closing end it, and a Save ends
// every preview with the read of the files it wrote. The modVersion state
// gives the page its version line. Without Mods Config nothing is called and
// SCISSORS reads only its files.
//
// Threads: Mods Config calls on the game's main thread; connect runs there at
// F4SE's kPostLoad.
namespace scissors::mods_config_client {
    void connect() noexcept;
}
