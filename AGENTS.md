# AGENTS.md — SCISSORS Redux

SCISSORS Redux owns the NPC interactions extracted from ROCK (see the ownership list in the ROCK suite workspace instructions). `MIGRATION_TRACKER.md` holds the live ownership census, remaining work and validation evidence; `README.md` describes current behaviour and controls.

## Identity and paths

- Build target, F4SE registration, DLL and log identity: `SCISSORS_Redux`.
- Deploys `SCISSORS_Redux.dll` and `.pdb` only to `F4SE\Plugins` under the mod folder set by `COPY_PLUGIN_BASE_PATH` in `CMakeUserPresets.json`, with the auto-deploying `custom-fast` preset, `Release`.
- Config: `Documents\My Games\Fallout4VR\Mods_Config\SCISSORS_Redux\SCISSORS_Redux.ini` and optional `SCISSORS_Redux_Developer.ini`.

## Rules

- Behaviour starts only from what current ROCK implements, plus explicitly approved additions. Legacy `main_projects/SCISSORS` is excluded: never inspect it, copy it, reuse its runtime identity or modify its deployment.
- Until the ROCK 1.0 adaptation, Redux reaches shared facilities only through ROCK's public, independently negotiated APIs, currently bound from `my_frameworks_and_sdks/RPS_SDK`. Never include ROCK-private headers, link its implementation or duplicate its services.
- The ROCK 1.0 adaptation: Redux creates, reads and retires its own NPC bodies and constraints and reads Havok directly (RPS_Framework's static runtime may supply shared mechanics), draws debug shapes through RPS UI Framework, binds ROCK's major-2 headers from `main_projects/ROCK/include/`, and publishes its Configuration contract from `include/SCISSORS_Redux/` in this repository.
- Redux is the sole authority for its INIs and its Configuration API. PALM binds `SCISSORS_Redux_GetConfiguration` in `SCISSORS_Redux.dll`; never read ROCK or legacy SCISSORS INIs. Its NPC visualization master is independent of ROCK's.
- The configuration worker is event-driven and has no engine access. Game callbacks consume its atomic snapshot without file I/O. Preserve unrelated INI bytes and create developer overrides only when a value differs from its compiled default.

## Physical blade melee

- Redux owns admission, blade-surface and motion qualification, contact episodes, actor and limb mapping, NPC weapon-clash exclusion, and the native actor-hit and impact-builder call-site hooks. ROCK owns only the shared manifold-normal publication (NativeInteraction 1.1).
- Keep the NativeInteraction 1.0 records and table prefix frozen. Configuration 1.0 keeps its original six keys; 1.1 negotiates `bPhysicalBladeMelee` (developer-only, compiled default false).
- Never treat a raw proximity selection as physical contact or apply damage inside physics callbacks. Core dispatch revalidates copied identities and holds the node only during the native call, because native damage can dismember it.

## Pending API rework

When work on SCISSORS Redux's API starts, rework it the way ROCK's 1.0 reset did (master `AGENTS.md`, section 15):

- Move the public headers into `include/SCISSORS_Redux/`, self-contained, with `kMajor`/`kMinor` in each interface header and one page per interface in `docs/api/`. Drop every SDK copy and bind other providers from their own `include/` directories.
- Squash every earlier version and minor of each interface into exactly 2.0. Every request for a major-1 version fails closed: discovery returns a logged unsupported-version status and never a table.
- Whatever is not carried into the squashed version is deleted with its code, tests and docs. No code or behaviour is kept to serve an older version: it is either in the new version or dead.
- Configuration 1.0 and 1.1 become one version, including `bPhysicalBladeMelee`.
- Update `providers/SCISSORS_Redux.toml` in the API release registry (headers, `headers_ready = true`) and run `check.py`.
