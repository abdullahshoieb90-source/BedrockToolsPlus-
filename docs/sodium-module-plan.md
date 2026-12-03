# Sodium module — feasibility and plan

## What was asked

A "Sodium module" for BedrockToolsPlus, referencing <https://modrinth.com/mod/sodium>.

## Honest answer

A literal port is not possible. Sodium is a Minecraft **Java Edition** mod (Fabric / NeoForge / Quilt)
that replaces large parts of the client renderer. Bedrock uses a different, native (C++) renderer and
has no loader for Java mods. The "Sodium" packs published for Bedrock are resource packs, not the same
project.

What *is* possible is a native performance module in this repository, built the same way the existing
modules are: byte-signature hooks into `libminecraftpe.so` plus pure C++ logic. It can deliver a
meaningful part of what Sodium is valued for (less work per frame, fewer stutters) but it does not
replace the renderer and no specific FPS number can be promised. Every hook needs on-device testing.

## What is already known about the library

From the read-only artifacts in the Drive folder `Minecraft_1.26.66_libminecraftpe`:

| Item | Value |
| --- | --- |
| File | `libminecraftpe.so`, 342,231,392 bytes |
| Build ID | `e96ddd68541814923c35460f8b99f27a66c51232` |
| Toolchain | Android NDK r28c, AArch64, stripped |
| `.text` | file offset `0x6834d60`, 215,609,760 bytes (offset == virtual address) |
| Dynamic symbols | 91,693 entries, 79,315 defined functions |

The exported symbols belong to bundled third-party code (V8, WebRTC, Cohtml, Renoir, ...). The game
classes themselves (`LevelRenderer`, `ActorRenderDispatcher`, `RenderChunkCoordinator`, ...) are **not**
exported, so they can only be reached through byte signatures — which is exactly how the repository
resolves functions today.

RTTI type names are present in `.rodata` (`13LevelRenderer`, `21ActorRenderDispatcher`,
`22RenderChunkCoordinator`, `12GameRenderer`, `17MinecraftGraphics`, ...). They are the entry point for
locating vtables and virtual functions once the raw library is available.

## Findings to act on

1. **Version mismatch to confirm.** `levimod.json` targets `1.26.60.X`; the Drive folder is named
   `Minecraft_1.26.66_libminecraftpe`. The existing signatures have not been checked against that build.
   `scripts/verify_signatures.py` answers this in one run.
2. **`RenderPotionEffects` has no signature definition.** The enum value exists in
   `include/bedrocktools/memory/Signatures.hpp` and `EffectDisplay` resolves it, but
   `src/core/memory/Signatures.cpp` never defines it, so `resolve()` always returns 0 and the hook that
   hides the vanilla potion bar is never installed. This is independent of the Sodium work.
3. Signatures already defined but unused by the main mod and relevant here:
   `ActorRenderDispatcherRender`, `RenderChunkBuilderBuild`, `RenderChunkCoordinatorSetAllDirty`,
   `RenderChunkCoordinatorOnBrightnessChanged`, `BlockOccluderUpdateRenderFace`,
   `BlockTessellatorPipelineUseNewTessellation`, `BlockSourceIsSolidBlockingBlock`.

## Planned scope

### Tier 1 — safe, self-contained optimizations

Each one is an independent toggle, fails open (does nothing) when its signature is missing, and never
changes gameplay or sends anything to the server.

- **Entity frustum culling** — skip drawing actors outside the camera frustum.
- **Entity distance culling** — configurable radius per group (players / mobs / items).
- **Entity occlusion culling** — voxel rays from the camera to the actor box, reusing the sampler in
  `src/modules/visual/hitrange_geometry.hpp` (`sightRayHitsSolid`); results cached per frame.
- **Block-entity and particle budgets** — cap expensive draws per frame.
- **Cloud / weather pass skipping.**
- **V-Sync and frame pacing** — `eglSwapInterval` through the existing `eglSwapBuffers` hook.

### Tier 2 — deeper renderer work (higher risk, needs more reverse engineering)

- **Chunk mesh rebuild budgeting / prioritization** (`RenderChunkBuilder::build`).
- **Render distance override** independent of the game option.
- **Cheaper lighting / ambient occlusion during tessellation.**

### Out of scope

- Replacing the chunk renderer, the shader pipeline or the graphics API (what Sodium does on Java).
- Anything that changes game rules or is observable by a server.

## Workflow

1. `tools/libminecraftpe_parts_colab.ipynb` splits the library into 64 MiB parts on Drive (read-only;
   SHA-256 verified), because the Drive connector cannot download a 342 MB file in one piece.
2. The parts are reassembled and verified against the manifest.
3. `python3 scripts/verify_signatures.py libminecraftpe.so` checks every existing signature against
   that exact build.
4. New hook targets are located (RTTI → vtable → virtual functions; call sites for non-virtual ones),
   turned into unique byte patterns, and added to `Signatures.cpp`.
5. The module is implemented under `src/modules/performance/` with host unit tests for the pure logic,
   registered in `ModuleRegistry`, and built for Android with xmake.
6. On-device testing by the maintainer: each optimization is verified individually, starting disabled
   by default where the risk is not fully understood.
