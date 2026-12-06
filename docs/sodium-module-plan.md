# Sodium module — feasibility, implementation and open work

## What was asked

A "Sodium module" for BedrockToolsPlus, referencing <https://modrinth.com/mod/sodium>.

## Honest answer

A literal port is not possible. Sodium is a Minecraft **Java Edition** mod (Fabric / NeoForge / Quilt)
that replaces large parts of the client renderer. Bedrock uses a different, native (C++) renderer and
has no loader for Java mods. The "Sodium" packs published for Bedrock are resource packs, not the same
project.

What *is* possible is a native performance module in this repository, built the same way the existing
modules are: byte-signature hooks into `libminecraftpe.so` plus pure C++ logic. It delivers a
meaningful part of what Sodium is valued for (less work per frame) but it does not replace the
renderer, and no specific FPS number can be promised. Every hook needs on-device testing.

## What is implemented

`src/modules/performance/` (registered in `ModuleRegistry` as **Sodium**):

| File | Role |
| --- | --- |
| `sodium.hpp` / `sodium.cpp` | the module: hooks, game-memory reads, settings, V-Sync |
| `sodium_cull.hpp` | pure culling math (frustum, distance, occlusion); no game memory |
| `tests/sodium_cull_test.cpp` | host tests for the math |
| `tests/sodium_module_test.cpp` | host tests for the glue, driven against fake game memory |

The module hooks `ActorRenderDispatcher::render` — the single entry every entity and block-entity
model (chests, signs, conduits, chalkboards) is drawn through — and skips the call when the actor is

* completely outside the view frustum (`entityCullingFrustum`),
* farther away than `entityCullingDistance` blocks (default 128), or
* hidden behind solid blocks (`occlusionCulling`, off by default; costs ray traversal).

`entityCulling` is the master switch; `entityCullingPlayers` opts other players into distance and
occlusion culling (off by default, because a player behind a wall still has a name tag that shows
through it); `disableVSync` removes the EGL swap-interval cap.

Everything fails open: the local player, anything within 3 blocks of the camera, an actor whose box
or camera cannot be read, a camera that is not the local player's, a missing signature, an exhausted
occlusion budget — all are drawn. The box is grown by 1.25 blocks plus the actor's per-tick
displacement, so a model sticking out of its collision box, a name tag, or a fast arrow is not culled
because the raw box was slightly too small.

## What the binary analysis established

Read-only analysis of the Drive copy (`Minecraft_1.26.66_libminecraftpe`), reassembled from the
64 MiB parts:

| Item | Value |
| --- | --- |
| File | `libminecraftpe.so`, 342,231,392 bytes |
| SHA-256 | `3c24bf3a20471be41449f1e5cd9354c657995468e412d1631d9828b3f3824892` |
| Build ID | `e96ddd68541814923c35460f8b99f27a66c51232` |
| Toolchain | Android NDK r28c, AArch64, stripped |
| `.text` | file offset `0x6834d60`, 215,609,760 bytes (offset == virtual address) |

* `python3 scripts/verify_signatures.py libminecraftpe.so` → `ok=149 ambiguous=0 missing=0 vtable=3
  empty=1`. Every existing pattern resolves exactly once on this build, so the repository's
  1.26.60 signatures are valid for it.
* `ActorRenderDispatcherRender` → `0xab4ec88`. It is the argument-shuffling thunk every caller goes
  through (`mov w6,w5; mov x5,x4; mov x4,x3; adrp/add x3; b 0xab4eca0`); the body spans
  `0xab4e9a0..0xab4edfc`, takes `(dispatcher, renderContext, actor, a3, a4, bool)` and **returns
  void**, so skipping an actor is an early return. There are 14 call sites; the block-entity pass is
  the call at `0xa9fe3d4` inside `0xa9f6b10` (61,400 bytes, with the chest / sign / conduit /
  chalkboard strings). The other call sites are the first-person player and held-item paths, which
  pass the local player and are never culled.
* The Actor vtable on this build (`0x13cf6278`) matches the repository's 1.26.60 comments: slot 70
  (`+0x230`) `0xfd9c0f8` — absent from every Player vtable, i.e. the player test —, slot 83
  (`+0x298`) `0xfda51e0`, slot 108 (`+0x360`) `0xfdaf168`.
* `RenderLevel` (`0xb7a3c80`) reads `[LevelRenderer + 0x430] + 0x614..0x628`, which confirms
  `LevelRenderer::mLevelRendererPlayer = 0x430` and `LevelRendererPlayer::mCamPos = 0x614` for this
  build (the second vector at `+0x620` is subtracted from it and normalised).
* The dispatcher temporarily overwrites the byte at `Actor + 0x18C` with the caller's flag and
  restores it afterwards.

## Not implemented (and why)

* **Cloud / weather pass skipping** — no hook point has been identified yet; it needs more reverse
  engineering before it can be added safely.
* **Chunk mesh rebuild budgeting, render distance override, cheaper lighting** (Tier 2) — the
  signatures exist (`RenderChunkBuilderBuild`, `RenderChunkCoordinatorSetAllDirty`, ...), but the
  scheduling semantics are not understood well enough to change them without risking visible holes
  or stutter.
* **`RenderPotionEffects`** still has no signature definition (independent of this work).

## Added after the first release

* **Entity budget, Auto Performance, FPS cap** (`sodium_adaptive.hpp`) — no new hook: the budget
  is a second distance limit applied inside the dispatcher detour, the frame cap sleeps in
  `onFrame`, and the controller only moves the distance limit and the budget.
* **Particle density** (`sodium_particles.hpp`) — two new hook points, both render passes that are
  handed a list of what to draw and only read it:
  * `ParticleEngine::render` at `0xb0ca158` (`ParticleEngineRender`), called from the two particle
    lambdas in `RenderLevel` (`0xb7f5744`, `0xb7f5758`) and one more lambda (`0xb7f69c4`). It walks
    `[engine+0x00, engine+0x08)`, 0x38-byte entries whose first word is the particle pointer, and
    reads one more pointer at `engine+0x28`.
  * The particle system's inner render pass at `0xb05d2dc` (`ParticleSystemRender`), called once
    from `0xb060ed4`. `list+0x10` is the batch, `batch+0x00` the owner of the index array, and
    `[owner+0x18, owner+0x20)` the array of 8-byte pool indices (`pool + index * 0xb4`); the pass
    reads the first index before it starts looping and adds `(end - begin) >> 3` to a statistics
    counter.
  * The module copies the particles it keeps and calls the original with a copy of the list header,
    so no game memory is written.

## Why entity culling did nothing on 1.26.66 (fixed)

The first release hooked the wrong overload of `ActorRenderDispatcher::render`, and no test on
a device had caught it. The signature resolved to `0xab4ec88`, a five-argument thunk
(`render(dispatcher, context, actor, Vec3 const&, double const*, bool)`) that shuffles its
arguments and branches into the real function body at `0xab4eca0`. On 1.26.66 the world's
entity pass never calls that thunk:

* `LevelRendererPlayer::renderEntities` (vtable index 6 of `LevelRendererPlayer`,
  `LevelRendererCamera`, `LevelRendererShadowCamera` and `LevelRendererCameraListeners`, body
  at `0xb7a83b0`) calls `0xb7ef014` → the entity loop at `0xb7f047c`, which calls the
  four-argument overload `render(dispatcher, context, actor, bool)` at `0xab508d0` for every
  actor in the render list (`0xb7f2ac4`), and that overload calls the body `0xab4eca0`
  directly (`0xab509b8`).
* The thunk's callers are `HudPlayerRenderer`, `LivePlayerRenderer`, `EnchantingBookRenderer`,
  `ActorPortraitRenderer`, `SkullBlockRenderer` and a few helpers — none of them the world's
  entity pass.

So the detour only ever saw players (which are exempt by default) and a few block-entity
models: nothing was culled, and the entity budget never counted the mobs around the player.
The body at `0xab4eca0` is the single choke point both overloads reach
(`render(dispatcher, context, actor, origin, renderOffset, extra, flag)`), so the signature now
describes it and the detour forwards all seven arguments.

The second fragility was the view direction. It came from the local player's rotation and was
only trusted once `VanillaCameraAPI::getPerspective` (vtable index 9, `0x8a3eadc`) had been
observed; until then the frustum test was switched off. `LevelRenderer::renderLevel` itself
reads `[LevelRenderer + 0x430] + 0x614` (camera position) and `+0x620` (the point the camera
looks at) and normalises the difference into its view vector, so the module now uses that
direction (`sodium::viewDirection`) and only falls back to the rotation when the two points
are too close to define one.

Two more fail-safes came out of the same investigation: the camera now falls back to
`ClientInstance::current()->levelRenderer()` whenever the render hook has not published a
renderer (not only when the hook is missing), and the per-frame counters also roll over from
the frame event when `renderLevel` has not run for 250 ms, so a missing render hook can no
longer turn the entity budget into a permanent one. `onInit` logs which hooks were installed
and, while culling is on, `onFrame` logs the culled/drawn counters every two seconds under the
`Sodium` logcat tag.

## Known limits

* Occlusion culling samples 15 points on the actor's box. An actor visible only through a gap
  narrower than the sample spacing can be hidden; leaves may count as solid. It is therefore off by
  default and never applies to other players unless explicitly enabled.
* The view direction comes from the camera position and the point the camera looks at, as
  `LevelRenderer::renderLevel` reads them; the local player's rotation (reversed in the
  third-person-front view) is only the fallback. A camera that is not the local player's is
  detected by distance and disables culling. The entity pass of the shadow camera goes through
  the same dispatcher, so an actor outside the player's view is not drawn into the shadow map
  either.
* `disableVSync` raises the frame rate at the cost of heat and battery life.

## Workflow used

1. `tools/libminecraftpe_parts_colab.ipynb` splits the library into 64 MiB parts on Drive (read-only),
   because the Drive connector cannot download a 342 MB file in one piece.
2. The parts are reassembled and the whole-file SHA-256 is checked.
3. `python3 scripts/verify_signatures.py libminecraftpe.so` checks every existing signature against
   that exact build.
4. Hook targets are located (RTTI → vtable → virtual functions; call sites for non-virtual ones) and
   confirmed against the repository's offsets.
5. The module is implemented under `src/modules/performance/` with host unit tests
   (`./scripts/run_tests.sh`), registered in `ModuleRegistry`, and built for Android with xmake.
6. **Still to do:** on-device testing by the maintainer — each option verified individually, starting
   with the conservative defaults.
