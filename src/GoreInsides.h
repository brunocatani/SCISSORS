#pragma once

namespace RE { class Actor; }

// What a crater's gap shows: the game's own gore meshes inside him. The
// models the game throws when a part explodes (HumanBodyPartData 00017AD4:
// the torso's Gore\GoreHumanTorso.nif, organs, ribcage with meat and a lung,
// at its gore bone COM; the neck's Gore\GoreHumanHead01.nif, the skull's
// bloody pieces, at Head) are rigid and authored in his model frame (Z up,
// Y forward) at that bone, so a copy attached to the bone and turned to his
// root's orientation sits where his insides are: hidden while his skin
// is whole, seen through any crater cut out of it (body_cuts). Each copy is
// the model database's (141D0DEE0, archives and cache) cloned (141C13FF0, the
// clone process the CommonFramework uses), its physics stripped (NiAVObject
// +0x100) so nothing falls out, cut down to the part's shapes, scaled a
// little under the skin, attached once per actor and part. It goes with his 3D.
//
// Game thread.
namespace scissors::gore_insides {
    // Head: the skull's pieces; Guts: the torso model's organs; Chest: its ribcage, lung and bones.
    enum class Part {Head,Guts,Chest};
    bool install();
    void prepare() noexcept;    // Data loaded: the models demanded once.
    void place(RE::Actor& actor,Part part) noexcept;
}
