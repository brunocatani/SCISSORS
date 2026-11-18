#pragma once

namespace RE { class Actor; class NiPoint3; }

// What a crater's gap shows: the game's own gore meshes inside him, the
// models the game throws when a part explodes (HumanBodyPartData 00017AD4).
// Each is authored in one bone's own frame: Gore\GoreHumanTorso.nif in
// SPINE1's (its root rotation is exactly SPINE1's rest rotation in the
// skeleton's model space, so it only turns the pieces into that space), and
// Gore\GoreHumanHead01.nif in HEAD's (identity root, eyes along +Y). A copy
// attached to that bone with an identity root therefore keeps its pieces where
// his insides are and moves with him: organs over the belly, the lower spine
// and pelvis meat, the ribs and lung up the chest; the skull's pieces, jaw and
// eyes in the head.
//
// The copy is the model database's (141D0DEE0, archives and cache) cloned
// (141C13FF0, the clone process the CommonFramework uses), its physics
// stripped (NiAVObject +0x100), scaled about its pieces' centre a little under
// the skin, and every piece hidden (app culled). A crater shows only the
// pieces it reaches: its point, pushed in by its radius, is taken into the
// bone's frame as he stands now and tested against each piece's rest bound
// (BSGeometry modelBound) in that frame, so a gut shot shows the guts, not the
// ribcage. One copy per actor and model, found again by its name; it goes with
// his 3D.
//
// Game thread.
namespace scissors::gore_insides {
    bool install();
    void prepare() noexcept;    // Data loaded: the models demanded once and their pieces mapped.
    void open(RE::Actor& actor,const RE::NiPoint3& at,const RE::NiPoint3& into,float radius) noexcept;
}
