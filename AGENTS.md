# AGENTS.md — SCISSORS Redux

SCISSORS Redux owns the NPC interactions extracted from ROCK (see the ownership list in the ROCK suite workspace instructions). `MIGRATION_TRACKER.md` holds the live ownership census, remaining work and validation evidence; `README.md` describes current behaviour and controls.

## Identity and paths

- Build target, F4SE registration, DLL and log identity: `SCISSORS_Redux`.
- Deploys `SCISSORS_Redux.dll` and `.pdb` to `F4SE\Plugins`, and `SCISSORS_Redux.esp` and `Textures\SCISSORS_Redux` (the blood art) to the root of the mod folder set by `COPY_PLUGIN_BASE_PATH` in `CMakeUserPresets.json`, with the auto-deploying `custom-fast` preset, `Release`. The deploy copies but never deletes: remove renamed textures from the mod folder by hand.
- Config: `Documents\My Games\Fallout4VR\Mods_Config\SCISSORS_Redux\SCISSORS_Redux.ini` and optional `SCISSORS_Redux_Developer.ini`.

## Rules

- Behaviour starts only from what current ROCK implements, plus explicitly approved additions. Legacy `main_projects/SCISSORS`, which Redux replaces, is a reference for native layouts and for its known failures, never a source of code: re-verify any address or layout it names before use, and never reuse its runtime identity or modify its deployment.
- Redux binds ROCK's major-2 headers from `main_projects/ROCK/include/` (`ROCK_INCLUDE_DIR`) and reaches shared facilities only through ROCK's public interfaces. Never include ROCK-private headers, link its implementation or duplicate its services.
- Redux creates, reads, drives and retires its own NPC bodies and constraints through RPS_Framework (`RPS::Runtime`, consumed from the framework's staged package via `RPSFramework_DIR`). Bodies and constraints are created and retired only on the thread that runs ROCK's NativeInteraction update callback, which owns both framework services; retirement goes through the framework's grace window.
- Weapon state is kept per ROCK weapon slot (0 primary/right equip, 1 secondary/left equip). Every weapon-side call and callback carries its slot.
- Debug drawing goes through RPS UI World Draw (`RPS_UI_SDK_INCLUDE_DIR`); Redux works without RPS UI.
- Redux is the sole authority for its INIs and its Configuration API (2.0, `include/SCISSORS_Redux/Configuration.h`; major 1 is refused). PALM binds `SCISSORS_Redux_GetConfiguration` in `SCISSORS_Redux.dll`; never read ROCK or legacy SCISSORS INIs. Its NPC visualization master is independent of ROCK's.
- The configuration worker is event-driven and has no engine access. Game callbacks consume its atomic snapshot without file I/O. Preserve unrelated INI bytes and create developer overrides only when a value differs from its compiled default.

## Physical melee

- Strikers are each ROCK weapon slot and each hand that holds no weapon grip (ROCK Hands roles). Profiled blades strike only with the blade surface; every other weapon strikes with its whole body (a gun as a native bash); a free hand strikes with palm or fingers as the race's unarmed weapon. Automatic melee and thrown weapons stay native.
- Redux owns admission, striking-surface and motion qualification, contact episodes, actor and limb mapping, NPC weapon-clash exclusion, and the native actor-hit and impact-builder call-site hooks. ROCK owns only the contact publications, including the manifold normal (NativeInteraction `Contact` and `HandContact`).
- Motion qualification and damage scale use closing speed along ROCK's oriented contact normal (-velocity.normal), never total speed, which admits grazes and withdrawals. The scale multiplies HitData health and physical damage in the impact-builder hook, where the engine applies an attack's own multiplier.
- `bPhysicalMelee` is developer-only with compiled default false.
- Never treat a raw proximity selection as physical contact or apply damage inside physics callbacks. Core dispatch revalidates copied identities and holds the node only during the native call, because native damage can dismember it.

## Blood and wounds

- Redux owns blood for every hit on an NPC (`bBloodEffects`, consumer, default on): it hooks the native blood handler's call site, keeps the handler's own vanilla decals and places its own wound and spatter on top of them through the engine's decal manager. Engine facts live in `Docs/SCISSORS_Redux/docs/BloodAndWounds.md`.
- The wound decal is placed on the hit thread, in the same context as the vanilla placement; spatter is simulated and stained only on the game thread through ROCK's `Surfaces` raycast within its per-frame budget.
- After AddDecal, release whatever the record's parent field (+0x68) holds, not the node you set: the skinned walk reassigns it per geometry.
- Blood art is bound by texture-set record in `SCISSORS_Redux.esp`. `tools/build_blood_art.py` merges single-texture families from decal library catalogues and processed-PNG folders (textures, `data/plugin` records, `src/BloodArtCatalogue.h`), chooses which libraries feed each family, and pads body art (needs Pillow, NumPy and DirectXTex texconv); rebuild the plugin from `data/plugin` with Spriggit. Directional art has its motion toward the top of the image; gunshot art bleeds toward the bottom.
- A skinned decal is a cube (one size for texture and depth) that renders only from the upright left-handed frame and turns through the engine's spin; keep its side within the padded art's 24-40 units and centre it back along the projection. World (screen-space) decals need the right-handed frame plus the vanilla spray's depth and angle threshold. Facts and evidence: `BloodAndWounds.md`.
- The native hit can be processed after the strike call returns: the blood handler finds its strike by target and impact location (`native_melee::submitted`), never through state of the submitting call.
- While blood is on, decals are kept: `decals::keepAll` overrides the engine's decal lifetime, count, per-actor and per-frame settings (each checked by its setting name first) and restores the loaded values when blood turns off.
- Faces (FaceGen BSDynamicTriShape) take skinned decals through a static copy of each reached part, built like the engine's dynamic-to-static converter and never attached to the scene. The copy borrows the part's parent only during AddDecal (the decal attaches its mesh only while that parent is in the scene) and stays referenced until the builder has used it. The engine keeps a decal's frame relative to its geometry's world transform and builds it frames later, so the copy carries the head bone's world transform and follows it until then (`decals::followHeads`). Never convert or alter the live part.
- A bullet wound goes where the bullet's line crosses the actor's posed skin (`decals::crossSkin`, the decal builder's own CPU skinning), never at the engine's contact, which lies on a collision capsule; a line through hair alone marks the nearest skin. The crossing reads only buffers with CPU copies, because a GPU readback on the hit thread stalls.
- Kept wounds grow the actor's decal node without bound: every walk over an actor's scene (limbs, bones, parts) skips it with `decals::isDecalNode`.
- All Redux call-site hooks share one trampoline allocated once at load.

## Active ragdoll

- `bActiveRagdoll` (developer, default off) adds human NPCs' own ragdolls to the world through the graph manager and turns on the keyframe hierarchy and powered controls in `hkbRagdollDriver::driveToPose`; native postPhysics maps the simulated pose back. Off restores regular Redux collision. Evidence and plan: `Docs/SCISSORS_Redux/docs/ActiveRagdoll.md`.
- Never call 0x140E62C80 (a knock and ragdoll state transition that sets the movement-gate flag at Actor+0x43C), and never write graph sync, the ragdoll-in-world cache, knock state, movement controllers, pathing or packages. Locomotion and AI stay native.
- Native death, knockdown and get-up ragdolls belong to the engine. Every native add-ragdoll call on an owned graph manager hands the actor back on the calling thread (stop driving, remove Redux's ragdoll, let the native add run); Update then forgets it and re-acquires only after it is back to normal.
- An owned actor keeps native locomotion only through two call-site answers: its movement query sees no ragdoll in the world, and it takes the early (pre-physics) move dispatch, because the graph update of an in-world ragdoll runs inside the physics step and a late move request is lost.
- An owned actor that is placed (moves farther than a walk can between updates) is released with native removal and re-added on its new pose, never dragged.
- The ragdoll's hand hinges cannot twist, and ragdoll bone nodes take their bodies' transforms after the pose is written. Each owned hand node therefore gets the animation's forearm twist in the engine's body-to-node write, measured in postPhysics; the bones below the hands keep their animation pose.
- A live NPC is grabbable only by a dynamic limb of his owned ragdoll (`DirectLiveLimb`); ROCK holds it with the limb's own mass.
- Held-NPC behaviour (`HeldActors.cpp`, PLANCK's on FO4's own systems) reads ROCK's Grab and Hands interfaces in the Update callback. A held NPC is led through his movement controller's planner direct control (`IMovementPlannerDirectControl`, which swaps path following for the Planner Direct Control agent; vanilla never uses it): he walks to keep the held limb where it was relative to his body, PLANCK's keep-offset. FO4's keep-offset agent is a save-load stub. An idle keeps the controller animation-driven (the graph's animation-driven event overrides direct control), so while he is pulled Redux breaks it the way PLANCK does, with the engine's own quiet bump reaction at most once a second; that bump package is the only package change. Redux takes direct control only while a hand holds a calm NPC and releases it on letting go, hostility, knockdown, retire, disconnect and before every save, because the controller saves its movement mode. Knockdowns go through the native push, after ROCK's hold has ended, so the native add hands the actor back. Each engine function's prologue is checked at load. `bHeldNpcCostsActionPoints` (consumer, default on) drains the player's Action Points while holding.
- Our own add, remove and graph-world changes run in ROCK's Update callback. The hooks only compare pointers from the atomic owner table; the driveToPose and postPhysics hooks edit only that call's generator output, and the body-to-node hook edits only the transform it passes for an owned hand node.
